/* The bake: a character description to a skinned mesh with morph targets,
 * materials and textures.
 *
 *   1. Target weights from the parameters (piecewise linear around each
 *      default; the macro corners from presentation, age, muscle and fat),
 *      gated: anatomy targets only when allowed and loaded.
 *      Expression targets and, with live_morphs, the non-skeletal shape
 *      targets stay out of the rest mesh and become morph targets.
 *   2. Rest positions: template + weighted deltas, summed per vertex over a
 *      vertex-major copy of the targets in a fixed order (the base's, so
 *      bakers share it; the hidden helper vertices are summed too, never
 *      rendered). An edit only
 *      re-sums the vertices its changed targets touch, which gives exactly
 *      the bytes a full bake would.
 *   3. Uniform scale: the height over the young adult's of the body's
 *      presentation (average build), so age and build change the stature
 *      as the base's corners do; skeleton from the summed joint deltas.
 *   4. Parts: eyes, teeth and tongue, hair and facial hair, garments (with
 *      the underwear cover where anatomy is not baked), glasses, hearing
 *      aids, prostheses, limb-difference caps and the anatomy part, each
 *      skinned to the skeleton. Attachments are authored on the template
 *      and bound to it, so they follow every body; garments are then
 *      pushed out of the body by layer.
 *   5. Output: vertex arrays (glTF-style JOINTS_0/WEIGHTS_0), triangles
 *      grouped by material, sparse morph targets (expressions transferred
 *      onto bound attachments, jaw shapes moving teeth and tongue),
 *      materials and RGBA8 textures. Each category is hashed so updates
 *      report exactly what changed.
 *
 * With a job system (kly_char_baker_set_jobs) the push-out, the morph
 * targets and the output hashes run on its workers; each splits into
 * pieces that read nothing another writes and are merged in a fixed
 * order, so any number of workers gives the bytes of the calling thread
 * alone. */
#include "character_internal.h"
#include "kly/char_anim.h"
#include "kly/fs.h"
#include "kly/job.h"
#include "kly/log.h"
#include "kly/math.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

typedef KlyVec(KlyVec3) V3Vec;
typedef KlyVec(uint8_t) KeyBytes;
/* a triangle's UV terms for its tangent (compute_tangents) */
typedef struct TanTri {
    KlyVec2 u1, u2;
    float r;
    bool skip;
} TanTri;
typedef KlyVec(KlyCharMorph) MorphVec;
/* A crease vertex on the rest body: where the crease push starts (u0:
 * where its binding puts it before the push-out for the hair cap and
 * facial hair, the bake's place for garments), the push's result there
 * (r0) and what it read (crease_push). */
typedef struct CreaseRest {
    KlyVec3 u0, r0;
    CreasePath path;
} CreaseRest;

/* One morph target built on its own (a parallel morph stage): its morph
 * and sparse arrays, appended to the result in target order. */
typedef struct MorphSink {
    MorphVec m;
    U32Vec idx;
    V3Vec pos, nrm;
    const struct MorphCache *hit; /* the morph is this cache's output (idx, pos, nrm unused) */
    uint32_t base;                /* where its entries go in the bake's arrays */
} MorphSink;
/* Dense morph scratch of one chunk of targets beyond the first (whose
 * scratch is the baker's s_ arrays); left cleared by every target. */
typedef struct MorphChunk {
    KlyVec3 *dw, *dn, *fcross, *ro, *rn;
    uint8_t *in_s, *in_r, *fmark, *rm, *bmark;
    uint32_t out_cap;
    CreaseDisp *cd;
} MorphChunk;
#define MORPH_CHUNKS 8

/* The parts placed from the body (eyes, teeth and tongue, limb caps,
 * prostheses, glasses, hearing aids, the anatomy part): which generator
 * made which parts of this bake and with what, so a live shape can place
 * them again on the body it displaces (live_rigid). */
enum { RG_EYES, RG_MOUTH, RG_CAP, RG_PROSTHESIS, RG_GLASSES, RG_HEARING, RG_GENITAL };
typedef struct RigidGen {
    uint8_t kind;
    int8_t limb, cut;
    int32_t arg;
    float farg;
    uint32_t first, count; /* its parts in KlyCharBaker.parts */
    U32Vec far;            /* RG_CAP: the first corner of each removed face of its limb */
} RigidGen;
#define RIGID_GEN_MAX (4 + 2 * KLY_CHAR_LIMB_COUNT)
/* Bound attachments pushed out of the body that live shapes carry (the
 * garments by kind, then the hair cap and facial hair). */
#define FOLLOW_HAIR KLY_CHAR_GARMENT_COUNT
#define FOLLOW_FACIAL (KLY_CHAR_GARMENT_COUNT + 1)
#define FOLLOW_LOCKS (KLY_CHAR_GARMENT_COUNT + 2)        /* the hair's lock cards (bound, not pushed out) */
#define FOLLOW_FACIAL_LOCKS (KLY_CHAR_GARMENT_COUNT + 3) /* facial hair's */
#define FOLLOW_TIPS (KLY_CHAR_GARMENT_COUNT + 4)         /* the hair's small locks (left out far away) */
#define FOLLOW_COUNT (KLY_CHAR_GARMENT_COUNT + 5)

#define BAKE_JOINT_MAX 256 /* the standard skeleton, the hair rig and the parts' bones (KLY_CHAR_JOINT_MAX) */
#define BAKE_COLLIDER_MAX 32
#define BAKE_HAIR_STRAND_MAX ((128 - J_COUNT) / HAIR_BONES) /* the hair rig's guides */
#define BAKE_STRAND_MAX 32      /* strands: the hair rig's, then the parts' chains (the secondary motion's) */
_Static_assert(BAKE_JOINT_MAX <= KLY_CHAR_JOINT_MAX, "bake joints");
_Static_assert(BAKE_HAIR_STRAND_MAX + 2 * CHAR_PART_MAX <= BAKE_STRAND_MAX, "strand room");

/* A part drawn by this bake (a mirrored part twice): its entry in the
 * bake's parts (part_of), its side (1: the mirror image), its CharPart and
 * its first bone (joint index) and bone count. */
typedef struct PartInst {
    uint32_t slot;
    uint8_t side;
    int32_t part;
    uint32_t joint0, nbone;
} PartInst;
/* An output morph's target that is a part's parameter (morph_target):
 * the tag, the part's entry << 4, the parameter. */
#define PART_TARGET_TAG 0x80000000u

/* Painted textures: skin, eyes, clothes (every garment), hair (shells,
 * tubes, the bun). */
enum { TEX_SKIN, TEX_EYES, TEX_CLOTH, TEX_HAIR, TEX_COUNT };

/* A limb's tube bend correctives (the elbow's, the knee's or the forward
 * raise's samples, in order), cached by a hash of exactly what they are made from: each
 * sample's shape (td, crease, gain, spread) and corrective. */
#define BEND_LIMBS 3 /* per side: the elbow, the knee, the forward raise */
#define BEND_CHAINS (2 * BEND_LIMBS)
#define BEND_CHAIN_MAX 8
typedef struct BendChain {
    uint64_t key;
    bool valid;
    bool quick_made; /* made at the table's blend (an interactive bake's: the refinement fits it) */
    uint32_t n, c[BEND_CHAIN_MAX];
    float shape[BEND_CHAIN_MAX][4];
    KlyVec3 *d[BEND_CHAIN_MAX];
} BendChain;

struct KlyCharBaker {
    const CharBase *b;
    bool baked;
    /* the limb tube correctives left at their default shapes (the
     * importer's fit, char_bend_fit_table, makes its own) */
    bool no_fit;
    uint8_t *vdom; /* each body vertex's strongest bone (a twist bone's parent; 0xff none) */
    /* the elbows' and knees' correctives (the left's first), and whether
     * the last made them unfitted (an interactive bake's: the refinement
     * fits them) */
    BendChain bchain[BEND_CHAINS];
    bool bend_quick;
    /* what the chains' fits read, without the ground lift (bend_frame) */
    struct KlyCharBaker *bview;
    /* the chains made on a worker from the rest on (bend_chains_job) */
    KlyJobCounter bend_counter;
    bool bend_started, bend_job_quick;
    /* the other tube correctives' moves (the hips', the shoulder's other
     * raises': not fitted), made beside the chains */
    KlyVec3 *bend_own[CHAR_BEND_COUNT];
    /* (the frame's) each tube corrective's quads its sections may cross
     * before their distance from the joint, and their classes
     * (tube_sec_init; template constant) */
    uint32_t *secq[CHAR_BEND_COUNT], secn[CHAR_BEND_COUNT];
    uint8_t *seccl[CHAR_BEND_COUNT];
    /* the morphs before the ones a refinement makes again */
    uint32_t tail_start;
    /* the last update's macro corners' factors (the bend table's blend) */
    float mf[MACRO_AXES][4];
    KlyCharacter desc;
    uint32_t ntt; /* targets the per-target arrays cover (the base's then) */
    float *w;     /* rest weight per target */
    float *wl;    /* live weight per target (live morphs) */
    uint8_t *live;
    float *w_prev;
    KlyVec3 *pu; /* nv + nh: the helpers are summed too */
    KlyVec3 ju[J_COUNT], lu[L_COUNT];
    KlyVec3 ju_ng[J_COUNT]; /* ju before the ground lift and the posture */
    float eu;
    float ground_prev; /* the last update's */
    float ground; /* (unscaled) lift that keeps the feet (or a shoe's soles) on the floor: in ju and lu, added to pu when scaled */
    /* posture: the spine, neck and head turned about +X at their joints
     * (rest pose, skeletal: in ju and lu, applied to pu when scaled) */
    float posture, posture_prev;
    bool posture_on;
    KlyVec3 ppiv[5];
    KlyQuat prot[5];
    KlyVec3 *pw, *nw; /* pw: nv + nh, nw: nv */
    KlyVec3 *n0;      /* the template's vertex normals (nv; made when a blended part first needs them) */
    KlyVec3 *fx; /* per face: its normal on pw (area weighted, from the diagonals: nw's sums) */
    KlyVec3 jw[J_COUNT], lw[L_COUNT];
    float scale;
    uint32_t *gr_start, *gr_list; /* welded -> render vertices */
    /* the bend correctives' welded vertices (those on a bone that turns or
     * the one it turns against) and the turning bones' share of each,
     * per corrective from bend_start (template constant) */
    uint32_t bend_start[CHAR_BEND_COUNT + 1];
    uint32_t *bend_v;
    float *bend_w;
    uint8_t *face_removed;
    uint8_t *face_drawn; /* 0: removed or under wear (the drawn body; the push-out sees the body under wear) */
    int8_t *leg_side;  /* +1 / -1 for vertices only on the left / right leg's faces */
    uint8_t *vpart;    /* body part of each welded vertex (colliders) */
    BodyParts bparts;  /* and the vertices of each part */
    /* caches */
    CharAttach hair;
    uint64_t hair_key;
    bool hair_ok, hair_valid;
    HairRig rig;
    uint64_t rig_key;
    bool rig_ok, rig_valid;
    CharAttach facial;
    int facial_key;
    bool facial_ok, facial_valid;
    CharAttach locks, flocks, tips; /* sculpted locks: the hair's (key hair_key), facial hair's (facial_key), small ones */
    /* the growth direction (template) of each vertex of the hair cap and
     * facial hair (zero: none, the atlas strip's tubes and knots), and
     * this bake's first output vertex of their parts (UINT32_MAX: none):
     * their tangents run along it (compute_tangents) */
    uint64_t locks_key;
    const HairSculpt *sculpt; /* the hair's sculpted forms (key sculpt_key; the base's, held in sculpt_held) */
    struct SculptShared *sculpt_held;
    uint64_t sculpt_key;
    bool sculpt_valid;
    int flocks_key;
    bool locks_ok, locks_valid, flocks_ok, flocks_valid, tips_ok, tips_valid;
    uint64_t tips_key;
    CharAttach garment[KLY_CHAR_GARMENT_COUNT];
    /* over replace parts: each garment cut round their holes (holes; the
     * garment's attachment this bake where garment_cut_on) */
    CharAttach garment_cut[KLY_CHAR_GARMENT_COUNT];
    bool garment_cut_on[KLY_CHAR_GARMENT_COUNT];
    uint64_t garment_cut_hash[KLY_CHAR_GARMENT_COUNT];
    /* what garment_cut[g] was made from (holes_gen << 32 | garment_gen[g];
     * 0: nothing), whether it cut anything and its hash then */
    uint64_t garment_cut_key[KLY_CHAR_GARMENT_COUNT], garment_cut_h[KLY_CHAR_GARMENT_COUNT];
    bool garment_cut_res[KLY_CHAR_GARMENT_COUNT];
    uint32_t garment_gen[KLY_CHAR_GARMENT_COUNT]; /* +1 whenever garment[g] is made again */
    CharHoles *holes;
    /* what holes were made from (part_holes): the rings and the removed
     * faces' marks (NULL: none made); +1 whenever they are made again */
    U32Vec holes_rings;
    uint8_t *holes_rm;
    uint32_t holes_gen;
    uint32_t garment_rank[KLY_CHAR_GARMENT_COUNT];
    bool garment_valid[KLY_CHAR_GARMENT_COUNT], garment_ok[KLY_CHAR_GARMENT_COUNT];
    int32_t garment_part[KLY_CHAR_GARMENT_COUNT]; /* index in parts this bake, -1 = not worn */
    /* the attachments that follow live shapes pushed out of the body (the
     * garments, the hair cap, facial hair, their locks; FOLLOW_*): their
     * part this bake */
    int32_t follow_part[FOLLOW_COUNT];
    CharTexel *gbuf;
    uint32_t gbuf_size;
    /* the painted textures (TEX_*), each kept while its inputs (key) are
     * the last bake's; hashes of the base colour, normal and ORM levels */
    CharMaps tex[TEX_COUNT];
    uint64_t tex_key[TEX_COUNT], tex_hash[TEX_COUNT][3];
    bool tex_valid[TEX_COUNT];
    /* the output textures' indices by material map (-1 = none) */
    int32_t ti[TEX_COUNT][3];
    CharPartVec parts;
    PushCache push;
    CharShoeCache shoe_fit; /* the shoes' fits, kept while what they read is the same */
    /* each morph target's ring (the vertices whose normals it changes) and
     * normal deltas, computed once on the template */
    struct MorphCache *mcache;
    uint32_t mcache_count;
    KlyVec3 *pw_mn;   /* body positions of the last update */
    /* body positions the morph targets were last made on (a full bake, a
     * landed refinement: interactive bakes make none) and the builds'
     * generations: mt_gen the latest begun, mt_base_gen the one pw_mt is
     * (a target's caches made by a build after it, one dropped before it
     * landed, are not taken) */
    KlyVec3 *pw_mt;
    uint8_t *mt_moved; /* per welded vertex: moved since pw_mt (this update) */
    bool mt_all;
    uint32_t mt_gen, mt_base_gen;
    /* morph scratch kept between bakes (every target leaves it cleared) */
    KlyVec3 *s_dw, *s_dn, *s_fcross, *s_ro, *s_rn;
    uint8_t *s_in_s, *s_in_r, *s_fmark, *s_rm, *s_bmark;
    uint32_t *s_part_of;
    uint32_t s_out_cap;
    CreaseDisp *s_cd;
    KlyVec(struct CreaseRest) crest; /* per crease vertex of this bake */
    uint8_t *mn_moved; /* per welded vertex: moved since the last update (this one) */
    bool mn_all;
    /* output storage */
    KlyVec(KlyVec3) o_pos, o_nrm;
    KlyVec(KlyVec3) o_cor;     /* centres of rotation (char_centers.c) */
    KlyVec(KlyVec4) o_tan;
    KlyVec(KlyVec2) o_uv;
    KlyVec(KlyVec4) o_vcol;  /* vertex colours (the hair shader's data) */
    KlyVec(KlyVec3) o_dir;   /* strand directions for the tangents (zero: none) */
    KlyVec(CharSkinW) o_skin;
    uint16_t (*o_j)[4];
    float (*o_w)[4];
    uint32_t o_jcap;
    KlyVec(uint32_t) o_idx;
    KlyVec(KlySubmesh) o_sub;
    KlyVec(KlyCharLodSubmesh) o_lod;
    uint32_t o_nidx; /* the submeshes' indices (the levels of detail's follow) */
    KlyCharJoint o_joints[BAKE_JOINT_MAX];
    char joint_names[BAKE_JOINT_MAX - J_COUNT][24];
    HairJoint hj[BAKE_JOINT_MAX - J_COUNT];
    KlyVec3 gp[BAKE_STRAND_MAX * HAIR_PTS]; /* the hair rig's guide points */
    uint32_t joint_count;
    KlyCharCollider o_col[BAKE_COLLIDER_MAX];
    uint32_t ncol;
    KlyCharStrand o_strand[BAKE_STRAND_MAX];
    uint32_t nstrand;
    MorphVec o_morph;
    U32Vec o_midx;
    V3Vec o_mpos, o_mnrm;
    V3Vec o_mtan; /* the live shapes' tangent deltas on the hair (morph_tangents) */
    MorphChunk mchunk[MORPH_CHUNKS - 1];
    MorphSink *msink;
    uint32_t msink_cap;
    KlyVec(uint64_t) morder; /* the morph tasks by cost */
    /* the expressions' and correctives' layout in the morph arrays the
     * last bake left (chunks_end): per task its key, first entry and
     * entry count; pl_end: where they end */
    KlyVec(uint64_t) pl_key;
    KlyVec(uint32_t) pl_base, pl_count;
    uint32_t pl_end;
    bool pl_valid;
    /* the morph arrays' block hashes as the last hash stage left them, and
     * the blocks written since (mh_valid false: all of them) */
    KlyVec(uint64_t) mh_blk[3];
    KlyVec(uint64_t) hash_blk; /* the other arrays' block hashes (scratch) */
    KlyVec(uint8_t) mh_dirty[3];
    bool mh_valid;
    KlyCharMaterial o_mat[MAT_COUNT];
    char mat_names[MAT_COUNT][64];
    KlyCharTexture o_tex[KLY_CHAR_MAX_TEXTURES];
    KlyCharBake out;
    uint64_t h[6];
    uint64_t h3_arrays;          /* morph hash without the weights */
    U32Vec morph_target; /* output morph -> target */
    uint8_t *live_prev;
    KlyCharBakeOptions opt_prev;
    uint32_t tex_prev;
    KlyJobSystem *jobs; /* optional: stages run on its threads, same bytes */
    /* an interactive bake's refinement: the crease corrections of the live
     * shapes left out (pending), built into the r_ arrays (on a job when
     * started in the background), then swapped in */
    bool pending, r_running;
    _Atomic bool r_cancel;
    KlyJobCounter r_counter;
    uint32_t *part_first, part_first_cap, out_nv;
    /* the live garment corrective's pushed garments, for these weights */
    CharPartVec lp_parts;
    PushCache lp_push; /* its push-out's (what didn't move since keeps its result) */
    int32_t lp_of[FOLLOW_COUNT];
    KlyVec(float) lp_w;
    bool lp_valid, lp_any;
    MorphVec r_morph;
    uint32_t r_tail_start; /* (its morph targets') */
    U32Vec r_midx, r_target;
    V3Vec r_mpos, r_mnrm;
    uint64_t layout_key; /* the output vertex layout (layout_key) */
    /* live shapes and the hair rig (live_rigs) */
    uint32_t strand_part_first, strand_part_count; /* the strand parts in parts */
    uint32_t strand_v0, strand_vn;                 /* and their output vertices */
    struct LiveRig *lrig;      /* per live target, in target order */
    uint32_t lrig_count, lrig_cap;
    int32_t *lrig_of;          /* target -> lrig index, -1 = not live */
    struct LiveRigScratch *lrs; /* per chunk */
    uint32_t lrs_count;
    /* garments in creases re-pushed at weight edits (crease_repush): the
     * output vertices, their garment and index in it, the morphs moving
     * each (rp_start ranges of rp_m / rp_d), the rest positions made */
    U32Vec rp_o, rp_g, rp_i, rp_start, rp_m;
    V3Vec rp_d, rp_rest;
    bool rp_valid;
    bool scale_same;   /* this update's scale is the last one's (morph_cache_keep) */
    uint32_t bind_gen; /* +1 whenever an attachment's or the strand rig's bindings are made again */
    RigidGen rgen[RIGID_GEN_MAX];
    uint32_t nrgen;
    /* face live shapes kept across re-bakes (face_key): per target whether
     * it is one (face_t, for face_n targets), the face region's vertices
     * (face_v), this bake's morph and rig keys and the last ones, their
     * generations (+1 whenever a key changes) and whether no vertex of the
     * region (or a guide's root) moved since the last update (head_still) */
    uint8_t *face_t;
    uint32_t face_n;
    U32Vec face_v;
    KeyBytes fk, fk_prev, rk, rk_prev;
    /* the tangents' sums and each triangle's UV terms, for the indices and
     * UVs they were made from (compute_tangents) */
    V3Vec tan_sum;
    U32Vec tan_idx;
    KlyVec(KlyVec2) tan_uv;
    KlyVec(TanTri) tan_tri;
    U32Vec tan_vstart, tan_vlist; /* each vertex's triangles (not skipped), ascending */
    /* the morph stage's bind index (ms_begin), kept with what it was made
     * from: each bound or strand part's place, kind and bindings */
    uint32_t *bi_start, *bi_list;
    uint64_t bi_hash;
    KlyVec(uint8_t) bi_from;
    bool bi_valid;
    uint32_t fk_gen, rk_gen;
    bool head_still;
    /* the wear library and the items read from it (wcache: every item worn
     * since the library was set, its file and textures), this bake's items
     * in drawing order (their entries, tints and output textures: diffuse,
     * normal) and their key (a change makes the bindings again) */
    const KlyCharLibrary *lib;
    bool lib_reset; /* the library changed: the next update is a full one */
    KlyVec(struct WearCache) wcache;
    uint32_t wear_n;
    uint32_t wear_of[CHAR_WEAR_MAX];
    KlyVec3 wear_tint[CHAR_WEAR_MAX];
    int32_t wear_ti[CHAR_WEAR_MAX][2];
    char wear_tex_names[CHAR_WEAR_MAX][2][64];
    uint64_t wear_key;
    /* worn hair's and eyebrows' diffuse in the character's hair colour
     * (wear_hair_colour), per item in drawing order, and what made it */
    KlyCharBytes wear_recol[CHAR_WEAR_MAX];
    uint64_t wear_recol_key[CHAR_WEAR_MAX], wear_recol_hash[CHAR_WEAR_MAX];
    /* the system eyelashes' texture (at lashes_size; tried once per size) */
    CharMaps lashes;
    uint64_t lashes_hash;
    uint32_t lashes_size;
    bool lashes_ok;
    int32_t lashes_ti;
    /* the parts read from the library (pcache: every part used since the
     * library was set, its file, NULL if it didn't load or its rings
     * aren't in the base), this bake's in the description's order (their
     * entries, parameters and colours), whether their parameters are live
     * morphs, their key (a change makes the bindings again) and morph
     * names */
    KlyVec(struct PartCache) pcache;
    uint32_t part_n;
    uint32_t part_of[CHAR_PART_MAX];
    float part_par[CHAR_PART_MAX][KLY_CHAR_PART_PARAMS];
    KlyVec3 part_color[CHAR_PART_MAX];
    bool part_live;
    uint64_t part_key;
    char part_morph_names[CHAR_PART_MAX][KLY_CHAR_PART_PARAMS][KLY_CHAR_PART_ID_MAX + KLY_CHAR_PART_PARAM_NAME_MAX + 8];
    PartInst pinst[2 * CHAR_PART_MAX];
    uint32_t pinst_n;
    /* the sides of each part a limb difference takes away (bit 1 << side):
     * a replace part with a cut on its far side isn't drawn there */
    uint8_t part_off[CHAR_PART_MAX];
    uint32_t part_joint0; /* the parts' first bone (after the hair rig's) */
    /* the parts' joint overrides: which standard joints moved, their tails */
    bool jovr_on[J_COUNT];
    KlyVec3 jovr_tail[J_COUNT];
    KlyVec3 jovr_delta[J_COUNT]; /* the head's move from the body's joint */
};

/* A wear item read from the library: its file (NULL: it didn't load),
 * and its textures at tex_size (each tried once per size; a map with no
 * texels: none), whether the base colour has see-through texels. */
typedef struct WearCache {
    char id[KLY_CHAR_WEAR_ID_MAX];
    CharWear *w;
    /* w cut round the holes of holes_gen cut_gen (0: not made; NULL:
     * nothing cut) */
    CharWear *cut;
    uint32_t cut_gen;
    uint32_t tex_size;
    CharMaps maps; /* albedo, normal */
    uint32_t size[2][3]; /* each's width, height and levels */
    uint64_t hash[2];
    bool alpha;
} WearCache;

/* A part read from the library: its file (NULL: it didn't load, or a ring
 * it replaces isn't in the base) and its rings (RING_*, -1: none). */
typedef struct PartCache {
    char id[KLY_CHAR_PART_ID_MAX];
    CharPartFile *f;
    int8_t ring[KLY_CHAR_PART_RINGS_MAX];
} PartCache;

static void part_cache_free(KlyCharBaker *bk) {
    kly_vec_foreach(PartCache, e, &bk->pcache) char_part_free(e->f);
    kly_vec_free(&bk->pcache);
    bk->part_n = 0;
    bk->pinst_n = 0;
}

static void wear_cache_free(KlyCharBaker *bk) {
    kly_vec_foreach(WearCache, e, &bk->wcache) {
        char_wear_free(e->w);
        char_wear_free(e->cut);
        char_maps_free(&e->maps);
    }
    kly_vec_free(&bk->wcache);
    bk->wear_n = 0;
}

static void live_rig_free(KlyCharBaker *bk);

/* Garment g's attachment this bake (cut round replace parts' holes). */
static const CharAttach *garment_attach(const KlyCharBaker *bk, int g) {
    return bk->garment_cut_on[g] ? &bk->garment_cut[g] : &bk->garment[g];
}

static const CharAttach *follow_attach(const KlyCharBaker *bk, int a) {
    return a < KLY_CHAR_GARMENT_COUNT ? garment_attach(bk, a)
           : a == FOLLOW_HAIR         ? &bk->hair
           : a == FOLLOW_FACIAL       ? &bk->facial
           : a == FOLLOW_LOCKS        ? &bk->locks
           : a == FOLLOW_TIPS         ? &bk->tips
                                      : &bk->flocks;
}

/* The attachment a bound part of this bake was evaluated from (NULL: none). */
static const CharAttach *part_attach(const KlyCharBaker *bk, uint32_t pi) {
    for (int a = 0; a < FOLLOW_COUNT; ++a)
        if (bk->follow_part[a] == (int32_t)pi) return follow_attach(bk, a);
    return NULL;
}

typedef struct MorphCache {
    KlyVec(uint32_t) ring;
    KlyVec(KlyVec3) dn;     /* normal deltas on the template */
    KlyVec(uint32_t) ring2; /* every vertex the ring's normals read */
    KlyVec(uint32_t) rfaces; /* every face around the ring, ascending */
    KlyVec(KlyVec3) dnb;    /* normal deltas on the last baked body */
    uint32_t dnb_mgen;      /* (the morph build that made them, mt_gen) */
    bool dnb_valid;
    /* an expression's or corrective's plan (plan_morph): the output
     * vertices it may move, ascending, each with the welded vertex of the
     * ring it is (a body vertex) or UINT32_MAX (a bound part's, moved
     * through its binding); made once per bind index (plan_key) */
    KlyVec(uint32_t) plan_o, plan_v;
    uint64_t plan_key;
    bool plan_valid;
    /* a pair corrective's (pair_small) plan of its own, its normal deltas
     * the template's: per output vertex the support entry its delta is
     * (UINT32_MAX: none) and its normal delta; sbound: it moves bound part
     * vertices (then the general plan above is used) */
    KlyVec(uint32_t) splan_o, splan_src;
    KlyVec(KlyVec3) splan_dn;
    uint64_t splan_key;
    bool splan_valid, sbound;
    /* an expression's or corrective's last output (c_idx, c_pos, c_nrm),
     * with what it read: the scale (c_scale bits), the bind index and
     * bindings (c_bind, c_gen) and the body vertices whose positions it
     * read (c_reads: the ring's normals, the bindings of the bound vertices
     * it moved); while none of them changed, a re-bake takes it as it is */
    KlyVec(uint32_t) c_idx, c_reads;
    KlyVec(KlyVec3) c_pos, c_nrm;
    uint64_t c_bind;
    uint32_t c_scale, c_gen, c_mgen;
    uint64_t c_jaw; /* a jaw expression's: morph_jaw_key */
    bool c_valid;
    /* a face live shape's (face_t) last morph before its crease
     * corrections (f_idx with f_pos, f_nrm: the output vertices marked and
     * their deltas), under face key generation f_gen and bind index f_bind,
     * with the body vertices it read (f_reads: the ring's normals, the
     * bound vertices' bindings) and the bound vertices' places it read
     * (f_bo, f_bpos: their pushed-out rest, live_push); and its strand rig
     * and collider deltas (r_*: a LiveRig's, under generation r_gen) */
    KlyVec(uint32_t) f_idx, f_reads, f_bo;
    KlyVec(KlyVec3) f_pos, f_nrm, f_bpos;
    uint64_t f_bind;
    uint32_t f_gen, f_mgen;
    bool f_valid;
    KlyVec(KlyVec3) r_joints, r_strand;
    KlyVec(KlyCharCollider) r_cols;
    uint32_t r_gen;
    bool r_valid, r_any_joint, r_any_col, r_strands;
} MorphCache;

static void morph_chunk_free(MorphChunk *c) {
    kly_free(c->dw);
    kly_free(c->dn);
    kly_free(c->fcross);
    kly_free(c->ro);
    kly_free(c->rn);
    kly_free(c->in_s);
    kly_free(c->in_r);
    kly_free(c->fmark);
    kly_free(c->rm);
    kly_free(c->bmark);
    crease_disp_free(c->cd);
    memset(c, 0, sizeof *c);
}

static void morph_cache_free(KlyCharBaker *bk) {
    for (uint32_t i = 0; i < bk->mcache_count; ++i) {
        kly_vec_free(&bk->mcache[i].ring);
        kly_vec_free(&bk->mcache[i].dn);
        kly_vec_free(&bk->mcache[i].ring2);
        kly_vec_free(&bk->mcache[i].rfaces);
        kly_vec_free(&bk->mcache[i].dnb);
        kly_vec_free(&bk->mcache[i].plan_o);
        kly_vec_free(&bk->mcache[i].splan_o);
        kly_vec_free(&bk->mcache[i].splan_src);
        kly_vec_free(&bk->mcache[i].splan_dn);
        kly_vec_free(&bk->mcache[i].plan_v);
        kly_vec_free(&bk->mcache[i].c_idx);
        kly_vec_free(&bk->mcache[i].c_reads);
        kly_vec_free(&bk->mcache[i].c_pos);
        kly_vec_free(&bk->mcache[i].c_nrm);
        kly_vec_free(&bk->mcache[i].f_idx);
        kly_vec_free(&bk->mcache[i].f_reads);
        kly_vec_free(&bk->mcache[i].f_bo);
        kly_vec_free(&bk->mcache[i].f_pos);
        kly_vec_free(&bk->mcache[i].f_nrm);
        kly_vec_free(&bk->mcache[i].f_bpos);
        kly_vec_free(&bk->mcache[i].r_joints);
        kly_vec_free(&bk->mcache[i].r_strand);
        kly_vec_free(&bk->mcache[i].r_cols);
    }
    kly_free(bk->mcache);
    bk->mcache = NULL;
    bk->mcache_count = 0;
}

static int cmp_u64_desc(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x > y ? -1 : x < y;
}

static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

/* ---- creation ---- */

/* Normal deltas of every target, on the template: the change of the
 * smooth vertex normal around the target's support when its deltas are
 * applied to the default body. Normals don't scale with stature, and the
 * shading change of an expression or live shape barely depends on the
 * body it is on, so every bake reuses these (bakes stay a pure function of
 * the description, and a slider edit never recomputes them). */
static void build_morph_normals(KlyCharBaker *bk) {
    const CharBase *b = bk->b;
    KlyVec3 *n0 = kly_alloc(sizeof(KlyVec3) * b->nv), *dw = kly_calloc(b->nv, sizeof(KlyVec3));
    char_vertex_normals(b->nv, b->v0, b->nf, b->quads, n0);
    uint8_t *in_s = kly_calloc(b->nv, 1), *in_r = kly_calloc(b->nv, 1), *fmark = kly_calloc(b->nf, 1);
    uint8_t *in2 = kly_calloc(b->nv, 1);
    KlyVec(uint32_t) faces = { 0 };
    for (uint32_t t = 0; t < bk->ntt; ++t) {
        const CharTarget *tg = &b->targets[t];
        MorphCache *mc = &bk->mcache[t];
        for (uint32_t i = 0; i < tg->nb; ++i) {
            uint32_t v = b->t_idx.data[tg->first + i];
            dw[v] = b->t_d.data[tg->first + i];
            in_s[v] = 1;
        }
        kly_vec_clear(&faces);
        for (uint32_t i = 0; i < tg->nb; ++i) {
            uint32_t v = b->t_idx.data[tg->first + i];
            for (uint32_t k = b->vf_start[v]; k < b->vf_start[v + 1]; ++k) {
                uint32_t f = b->vf_list[k];
                if (fmark[f]) continue;
                fmark[f] = 1;
                kly_vec_push(&faces, f);
                for (int c = 0; c < 4; ++c) {
                    uint32_t u = b->quads[4 * f + c];
                    if (!in_r[u]) {
                        in_r[u] = 1;
                        kly_vec_push(&mc->ring, u);
                    }
                }
            }
        }
        for (uint32_t i = 0; i < mc->ring.len; ++i) {
            uint32_t v = mc->ring.data[i];
            KlyVec3 acc = kly_v3(0, 0, 0);
            for (uint32_t k = b->vf_start[v]; k < b->vf_start[v + 1]; ++k) {
                const uint32_t *q = &b->quads[4 * b->vf_list[k]];
                KlyVec3 p[4];
                for (int c = 0; c < 4; ++c) p[c] = in_s[q[c]] ? kly_v3_add(b->v0[q[c]], dw[q[c]]) : b->v0[q[c]];
                acc = kly_v3_add(acc, kly_v3_cross(kly_v3_sub(p[2], p[0]), kly_v3_sub(p[3], p[1])));
            }
            kly_vec_push(&mc->dn, kly_v3_sub(kly_v3_norm(acc), n0[v]));
        }
        /* ring2: the corners of every face around the ring; rfaces: those faces */
        for (uint32_t i = 0; i < mc->ring.len; ++i) {
            uint32_t v = mc->ring.data[i];
            for (uint32_t k = b->vf_start[v]; k < b->vf_start[v + 1]; ++k) {
                uint32_t f = b->vf_list[k];
                if (fmark[f] != 2) {
                    fmark[f] = 2;
                    kly_vec_push(&mc->rfaces, f);
                }
            }
            for (uint32_t k = b->vf_start[v]; k < b->vf_start[v + 1]; ++k)
                for (int c = 0; c < 4; ++c) {
                    uint32_t u = b->quads[4 * b->vf_list[k] + c];
                    if (in2[u]) continue;
                    in2[u] = 1;
                    kly_vec_push(&mc->ring2, u);
                }
        }
        for (uint32_t i = 0; i < mc->ring2.len; ++i) in2[mc->ring2.data[i]] = 0;
        for (uint32_t i = 0; i < mc->rfaces.len; ++i) fmark[mc->rfaces.data[i]] = 0;
        if (mc->rfaces.len > 1) qsort(mc->rfaces.data, mc->rfaces.len, sizeof(uint32_t), cmp_u32);
        for (uint32_t i = 0; i < mc->ring.len; ++i) in_r[mc->ring.data[i]] = 0;
        for (uint32_t i = 0; i < faces.len; ++i) fmark[faces.data[i]] = 0;
        for (uint32_t i = 0; i < tg->nb; ++i) {
            uint32_t v = b->t_idx.data[tg->first + i];
            dw[v] = kly_v3(0, 0, 0);
            in_s[v] = 0;
        }
    }
    kly_vec_free(&faces);
    kly_free(n0);
    kly_free(dw);
    kly_free(in_s);
    kly_free(in_r);
    kly_free(fmark);
    kly_free(in2);
}

/* +1 / -1 for vertices whose faces are all on the left / right leg or
 * foot, 0 for the rest. */
static int8_t *leg_sides(const CharBase *b) {
    uint8_t *m = kly_calloc(b->nv ? b->nv : 1, 1); /* bit 0: a left leg face, 1: a right, 2: another */
    for (uint32_t f = 0; f < b->nf; ++f) {
        int g = b->ftag[f].part;
        uint8_t bit = g == G_LEG_L || g == G_FOOT_L ? 1 : g == G_LEG_R || g == G_FOOT_R ? 2 : 4;
        for (int k = 0; k < 4; ++k) m[b->quads[4 * f + k]] |= bit;
    }
    int8_t *s = kly_calloc(b->nv ? b->nv : 1, 1);
    for (uint32_t v = 0; v < b->nv; ++v) s[v] = (int8_t)(m[v] == 1 ? 1 : m[v] == 2 ? -1 : 0);
    kly_free(m);
    return s;
}

/* The per-target arrays for the base's targets (again when files added
 * targets to it). */
static void build_transposed(KlyCharBaker *bk) {
    const CharBase *b = bk->b;
    bk->ntt = b->ntt;
    kly_free(bk->w);
    kly_free(bk->wl);
    kly_free(bk->live);
    kly_free(bk->w_prev);
    bk->w = kly_calloc(bk->ntt + 1, sizeof(float));
    bk->wl = kly_calloc(bk->ntt + 1, sizeof(float));
    bk->live = kly_calloc(bk->ntt + 1, 1);
    bk->w_prev = kly_calloc(bk->ntt + 1, sizeof(float));
    kly_free(bk->live_prev);
    bk->live_prev = kly_calloc(bk->ntt + 1, 1);
    morph_cache_free(bk);
    bk->mcache = kly_calloc(bk->ntt + 1, sizeof(MorphCache));
    bk->mcache_count = bk->ntt;
    build_morph_normals(bk);
    bk->baked = false;
}

/* A body vertex's strongest bone (a twist bone counts as its parent's;
 * -1 none), as the bends' sections class their quads. */
static int vert_dom(const CharBase *b, uint32_t v) {
    int best = 0;
    for (int m = 1; m < 4; ++m)
        if (b->sw[v][m] > b->sw[v][best]) best = m;
    int32_t j = b->sj[v][best];
    if (j >= 0 && J_IS_TWIST(j)) j = char_joint_parent[j];
    return j >= 0 && j < 0xff ? j : -1;
}

KlyCharBaker *kly_char_baker_create(const KlyCharBase *kb) {
    if (!kb) return NULL;
    KlyCharBaker *bk = KLY_NEW(KlyCharBaker);
    bk->b = (const CharBase *)kb;
    const CharBase *b = bk->b;
    char_shoe_cache_init(&bk->shoe_fit);
    kly_char_init(&bk->desc);
    bk->pu = kly_alloc(sizeof(KlyVec3) * (b->nv + b->nh));
    bk->pw = kly_alloc(sizeof(KlyVec3) * (b->nv + b->nh));
    bk->nw = kly_alloc(sizeof(KlyVec3) * b->nv);
    bk->fx = kly_alloc(sizeof(KlyVec3) * (b->nf ? b->nf : 1));
    bk->face_removed = kly_calloc(b->nf, 1);
    bk->face_drawn = kly_calloc(b->nf ? b->nf : 1, 1);
    bk->leg_side = leg_sides(b);
    bk->vpart = kly_alloc(b->nv ? b->nv : 1);
    memset(bk->vpart, 0xff, b->nv);
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int k = 0; k < 4; ++k) {
            uint32_t v = b->quads[4 * f + k];
            if (bk->vpart[v] == 0xff || b->ftag[f].part < bk->vpart[v]) bk->vpart[v] = b->ftag[f].part;
        }
    body_parts_build(b, bk->vpart, &bk->bparts);
    bk->vdom = kly_alloc(b->nv ? b->nv : 1);
    for (uint32_t v = 0; v < b->nv; ++v) bk->vdom[v] = vert_dom(b, v);
    bk->gr_start = kly_calloc(b->nv + 1, sizeof(uint32_t));
    for (uint32_t r = 0; r < b->nr; ++r) bk->gr_start[b->r_geo[r] + 1]++;
    for (uint32_t v = 0; v < b->nv; ++v) bk->gr_start[v + 1] += bk->gr_start[v];
    bk->gr_list = kly_alloc(sizeof(uint32_t) * (b->nr ? b->nr : 1));
    uint32_t *fill = kly_calloc(b->nv, sizeof(uint32_t));
    for (uint32_t r = 0; r < b->nr; ++r) bk->gr_list[bk->gr_start[b->r_geo[r]] + fill[b->r_geo[r]]++] = r;
    kly_free(fill);
    build_transposed(bk);
    U32Vec bv = { 0 };
    KlyVec(float) bw = { 0 };
    for (uint32_t c = 0; c < CHAR_BEND_COUNT; ++c) {
        CharBend bd;
        char_bend(c, &bd);
        bk->bend_start[c] = bv.len;
        for (uint32_t v = 0; v < b->nv; ++v) {
            if (b->vfixed[v]) continue;
            float W = 0, Wf = 0;
            for (int k = 0; k < 4; ++k) {
                if (b->sw[v][k] <= 0) continue;
                if (char_joint_below(b->sj[v][k], bd.root)) W += b->sw[v][k];
                else if (b->sj[v][k] == bd.frame) Wf += b->sw[v][k];
            }
            if (W <= 0 && Wf <= 0) continue;
            kly_vec_push(&bv, v);
            kly_vec_push(&bw, W > 1 ? 1.0f : W);
        }
    }
    bk->bend_start[CHAR_BEND_COUNT] = bv.len;
    bk->bend_v = bv.data;
    bk->bend_w = bw.data;
    return bk;
}

static void refine_stop(KlyCharBaker *bk);

void kly_char_baker_destroy(KlyCharBaker *bk) {
    if (!bk) return;
    refine_stop(bk);
    char_shoe_cache_free(&bk->shoe_fit);
    for (int i = 0; i < BEND_CHAINS; ++i)
        for (uint32_t k = 0; k < BEND_CHAIN_MAX; ++k) kly_free(bk->bchain[i].d[k]);
    kly_free(bk->vdom);
    kly_char_fini(&bk->desc);
    kly_free(bk->w);
    kly_free(bk->wl);
    kly_free(bk->live);
    kly_free(bk->w_prev);
    kly_free(bk->pu);
    kly_free(bk->pw_mn);
    kly_free(bk->pw_mt);
    kly_free(bk->mt_moved);
    kly_free(bk->s_dw);
    kly_free(bk->s_dn);
    kly_free(bk->s_fcross);
    kly_free(bk->s_ro);
    kly_free(bk->s_rn);
    kly_free(bk->s_in_s);
    kly_free(bk->s_in_r);
    kly_free(bk->s_fmark);
    kly_free(bk->s_rm);
    kly_free(bk->s_bmark);
    kly_free(bk->s_part_of);
    crease_disp_free(bk->s_cd);
    kly_vec_free(&bk->crest);
    kly_free(bk->mn_moved);
    kly_free(bk->pw);
    kly_free(bk->nw);
    kly_free(bk->n0);
    kly_free(bk->fx);
    kly_free(bk->gr_start);
    kly_free(bk->gr_list);
    kly_free(bk->bend_v);
    kly_free(bk->bend_w);
    kly_free(bk->face_removed);
    kly_free(bk->face_drawn);
    kly_free(bk->leg_side);
    if (bk->bview) {
        kly_free(bk->bview->pw);
        for (uint32_t c = 0; c < CHAR_BEND_COUNT; ++c) kly_free(bk->bview->secq[c]), kly_free(bk->bview->seccl[c]);
    }
    kly_free(bk->bview);
    for (uint32_t c = 0; c < CHAR_BEND_COUNT; ++c) kly_free(bk->bend_own[c]);
    kly_free(bk->vpart);
    kly_free(bk->bparts.list);
    hair_rig_free(&bk->rig);
    live_rig_free(bk);
    attach_free(&bk->hair);
    attach_free(&bk->facial);
    attach_free(&bk->locks);
    attach_free(&bk->flocks);
    attach_free(&bk->tips);
    hair_sculpt_release(bk->sculpt_held);
    for (int g = 0; g < KLY_CHAR_GARMENT_COUNT; ++g) attach_free(&bk->garment[g]), attach_free(&bk->garment_cut[g]);
    char_holes_free(bk->holes);
    kly_vec_free(&bk->holes_rings);
    kly_free(bk->holes_rm);
    kly_free(bk->gbuf);
    for (int t = 0; t < TEX_COUNT; ++t) char_maps_free(&bk->tex[t]);
    wear_cache_free(bk);
    part_cache_free(bk);
    char_maps_free(&bk->lashes);
    for (uint32_t k = 0; k < CHAR_WEAR_MAX; ++k) kly_vec_free(&bk->wear_recol[k]);
    for (uint32_t i = 0; i < bk->parts.len; ++i) part_free(&bk->parts.data[i]);
    kly_vec_free(&bk->parts);
    for (uint32_t i = 0; i < RIGID_GEN_MAX; ++i) kly_vec_free(&bk->rgen[i].far);
    push_cache_free(&bk->push);
    push_cache_free(&bk->lp_push);
    kly_vec_free(&bk->rp_o);
    kly_vec_free(&bk->rp_g);
    kly_vec_free(&bk->rp_i);
    kly_vec_free(&bk->rp_start);
    kly_vec_free(&bk->rp_m);
    kly_vec_free(&bk->rp_d);
    kly_vec_free(&bk->rp_rest);
    morph_cache_free(bk);
    kly_free(bk->face_t);
    kly_vec_free(&bk->face_v);
    kly_vec_free(&bk->fk);
    kly_vec_free(&bk->fk_prev);
    kly_vec_free(&bk->rk);
    kly_vec_free(&bk->rk_prev);
    kly_vec_free(&bk->tan_sum);
    kly_vec_free(&bk->tan_idx);
    kly_vec_free(&bk->tan_uv);
    kly_vec_free(&bk->tan_tri);
    kly_vec_free(&bk->tan_vstart);
    kly_vec_free(&bk->tan_vlist);
    kly_free(bk->bi_start);
    kly_free(bk->bi_list);
    kly_vec_free(&bk->bi_from);
    kly_free(bk->live_prev);
    kly_vec_free(&bk->morph_target);
    kly_vec_free(&bk->o_pos);
    kly_vec_free(&bk->o_nrm);
    kly_vec_free(&bk->o_cor);
    kly_vec_free(&bk->o_tan);
    kly_vec_free(&bk->o_uv);
    kly_vec_free(&bk->o_vcol);
    kly_vec_free(&bk->o_dir);
    kly_vec_free(&bk->o_skin);
    kly_free(bk->o_j);
    kly_free(bk->o_w);
    kly_vec_free(&bk->o_idx);
    kly_vec_free(&bk->o_sub);
    kly_vec_free(&bk->o_lod);
    kly_vec_free(&bk->o_morph);
    kly_vec_free(&bk->o_midx);
    kly_vec_free(&bk->o_mpos);
    kly_vec_free(&bk->o_mnrm);
    kly_vec_free(&bk->o_mtan);
    for (int c = 0; c < MORPH_CHUNKS - 1; ++c) morph_chunk_free(&bk->mchunk[c]);
    for (uint32_t i = 0; i < bk->msink_cap; ++i) {
        kly_vec_free(&bk->msink[i].m);
        kly_vec_free(&bk->msink[i].idx);
        kly_vec_free(&bk->msink[i].pos);
        kly_vec_free(&bk->msink[i].nrm);
    }
    kly_free(bk->msink);
    kly_vec_free(&bk->pl_key);
    kly_vec_free(&bk->pl_base);
    kly_vec_free(&bk->pl_count);
    for (int a = 0; a < 3; ++a) kly_vec_free(&bk->mh_blk[a]), kly_vec_free(&bk->mh_dirty[a]);
    kly_vec_free(&bk->hash_blk);
    kly_vec_free(&bk->morder);
    kly_free(bk->part_first);
    for (uint32_t i = 0; i < bk->lp_parts.len; ++i) part_free(&bk->lp_parts.data[i]);
    kly_vec_free(&bk->lp_parts);
    kly_vec_free(&bk->lp_w);
    kly_vec_free(&bk->r_morph);
    kly_vec_free(&bk->r_midx);
    kly_vec_free(&bk->r_target);
    kly_vec_free(&bk->r_mpos);
    kly_vec_free(&bk->r_mnrm);
    kly_free(bk);
}

void kly_char_baker_set_jobs(KlyCharBaker *bk, KlyJobSystem *jobs) {
    if (!bk) return;
    refine_stop(bk);
    bk->jobs = jobs;
    bk->shoe_fit.jobs = jobs;
}

const KlyCharBake *kly_char_baker_result(const KlyCharBaker *bk) { return bk && bk->baked ? &bk->out : NULL; }

/* ---- weights ---- */

static void shape_vector(const KlyCharacter *c, float *sp) {
    const float *shape = &c->shape.presentation;
    for (int i = 0; i < SP_SHAPE_COUNT; ++i) sp[i] = shape[i];
    sp[SP_chest_size] = c->anatomy.chest_size;
    sp[SP_chest_shape] = c->anatomy.chest_shape;
    sp[SP_genital_size] = c->anatomy.genital_size;
}

/* Piecewise linear through (xs[i], ys[i]), clamped at the ends. */
static float piecewise(float x, const float *xs, const float *ys, int n) {
    if (x <= xs[0]) return ys[0];
    for (int i = 1; i < n; ++i)
        if (x <= xs[i]) return ys[i - 1] + (ys[i] - ys[i - 1]) * (x - xs[i - 1]) / (xs[i] - xs[i - 1]);
    return ys[n - 1];
}

/* The macro axes' values (MakeHuman's units) from the parameters, and
 * their corners' factors: gender from presentation; age 1, 11, 25, 90 at
 * the baby, child, young and old corners (no younger than the child's
 * when the young ages' targets aren't loaded); muscle 0, 0.3, 1 and fat
 * 0, 0.25, 1 at the min, average and max; the breast's cup from chest
 * size (0 the body's own, at the average cup; 1 the largest) and its firmness from chest shape (round firmer,
 * low softer). */
void char_macro_values(const float *sp, bool young, float out[MACRO_AXES]) {
    static const float age_x[4] = { 1, 11, 25, 90 }, age_y[4] = { 0, 0.1875f, 0.5f, 1 };
    static const float mus_x[3] = { 0, 0.3f, 1 }, fat_x[3] = { 0, 0.25f, 1 }, lvl_y[3] = { 0, 0.5f, 1 };
    out[MACRO_GENDER] = cm_saturate(0.5f + 0.5f * sp[SP_presentation]);
    out[MACRO_AGE] = piecewise(sp[SP_age], age_x, age_y, 4);
    if (!young && out[MACRO_AGE] < age_y[1]) out[MACRO_AGE] = age_y[1];
    out[MACRO_MUSCLE] = piecewise(sp[SP_muscle], mus_x, lvl_y, 3);
    out[MACRO_WEIGHT] = piecewise(sp[SP_fat], fat_x, lvl_y, 3);
    out[MACRO_CUP] = 0.5f + 0.5f * cm_saturate(sp[SP_chest_size]);
    out[MACRO_FIRMNESS] = cm_saturate(0.5f - 0.5f * sp[SP_chest_shape]);
}

static float target_weight(const CharTarget *t, const float *sp, const float mf[MACRO_AXES][4], bool chest) {
    switch (t->kind) {
    case TK_SHAPE: {
        float x = sp[t->param], def = char_shape_param_default(t->param);
        float w = t->side > 0 ? (x - def) / (t->at - def) : (def - x) / (def - t->at);
        return cm_saturate(w);
    }
    case TK_MACRO: return char_macro_weight(t, mf);
    case TK_ANATOMY_MACRO: return chest ? char_macro_weight(t, mf) : 0.0f;
    default: return 0.0f;
    }
}

static bool target_can_be_live(const CharTarget *t) {
    if (t->kind != TK_SHAPE) return false;
    uint32_t fl = kly_char_param_info((uint32_t)t->param)->flags;
    return (fl & KLY_CHAR_PARAM_MORPH) && !(fl & (KLY_CHAR_PARAM_SKELETAL | KLY_CHAR_PARAM_RETIRED));
}

static bool same_options(const KlyCharBakeOptions *a, const KlyCharBakeOptions *b) {
    return a->gates.project_nudity == b->gates.project_nudity && a->gates.player_nudity == b->gates.player_nudity &&
           a->gates.young_ages == b->gates.young_ages && a->gates.chest_form_needs_nudity == b->gates.chest_form_needs_nudity &&
           a->gates.cover == b->gates.cover && a->no_textures == b->no_textures;
}

/* a and b agree on everything but the parameters baked as live morphs. */
static bool same_but_live(const KlyCharBaker *bk, const KlyCharacter *a, const KlyCharacter *b) {
    if (!a->live_morphs || !b->live_morphs) return false;
    KlyCharacter x, y;
    kly_char_init(&x);
    kly_char_init(&y);
    kly_char_copy(&x, a);
    kly_char_copy(&y, b);
    for (uint32_t t = 0; t < bk->ntt; ++t) {
        if (!bk->live[t]) continue;
        const CharTarget *tg = &bk->b->targets[t];
        int sp = tg->param; /* (only shape targets are live) */
        if (sp >= 0 && sp < SP_SHAPE_COUNT) (&x.shape.presentation)[sp] = (&y.shape.presentation)[sp] = 0;
    }
    /* (part parameters are live morphs too) */
    for (uint32_t i = 0; i < x.parts.len; ++i) memset(x.parts.data[i].params, 0, sizeof x.parts.data[i].params);
    for (uint32_t i = 0; i < y.parts.len; ++i) memset(y.parts.data[i].params, 0, sizeof y.parts.data[i].params);
    bool eq = kly_char_equal(&x, &y);
    kly_char_fini(&x);
    kly_char_fini(&y);
    return eq;
}

/* ---- rest positions ---- */

static void sum_vertex(KlyCharBaker *bk, uint32_t v) {
    KlyVec3 p = bk->b->v0[v];
    const CharBase *b = bk->b;
    for (uint32_t i = b->vt_start[v]; i < b->vt_start[v + 1]; ++i) {
        float w = bk->w[b->vt_t[i]];
        if (w != 0.0f) p = kly_v3_add(p, kly_v3_scale(b->vt_d[i], w));
    }
    bk->pu[v] = p;
}

/* ---- posture ----
 * A slouch (posture below 0) bends the chest forward at Spine1, Spine2 and
 * the neck and lifts the head back by three quarters of that (an upright
 * posture the other way): rotations about +X at the joints of the
 * unbent skeleton. A bone's level is how many of those turn it: 1 Spine1,
 * 2 Spine2 with the shoulders and arms, 3 the neck, 4 the head and what
 * hangs on it; the hips and legs stay. A vertex follows its bones by its
 * skin weights (blended points), a joint its parent's level, a landmark
 * its bone's. */
static int posture_level(int bone) {
    if (bone == J_SPINE1) return 1;
    if (bone == J_SPINE2 || (bone >= J_SHOULDER_L && bone < J_UPLEG_L) || (bone >= J_ARM_TWIST_L && bone <= J_FOREARM_TWIST_R) ||
        bone == J_ELBOW_TWIST_L || bone == J_ELBOW_TWIST_R)
        return 2;
    if (bone == J_NECK) return 3;
    if (bone == J_HEAD || bone == J_JAW || bone == J_EYE_L || bone == J_EYE_R) return 4;
    return 0;
}

static const int8_t posture_land_bone[L_COUNT] = {
    [L_HEAD_TOP] = J_HEAD,     [L_HEAD_CENTER] = J_HEAD, [L_HEAD_BACK] = J_HEAD,  [L_CHIN] = J_HEAD,       [L_MOUTH] = J_HEAD,
    [L_MOUTH_L] = J_HEAD,      [L_MOUTH_R] = J_HEAD,     [L_NOSE_TIP] = J_HEAD,   [L_NOSE_BRIDGE] = J_HEAD, [L_EAR_L] = J_HEAD,
    [L_EAR_R] = J_HEAD,        [L_BROW] = J_HEAD,        [L_PUBIS] = J_HIPS,      [L_NIPPLE_L] = J_SPINE2,  [L_NIPPLE_R] = J_SPINE2,
    [L_HEEL_L] = J_FOOT_L,     [L_HEEL_R] = J_FOOT_R,    [L_TOETIP_L] = J_TOE_L,  [L_TOETIP_R] = J_TOE_R,   [L_FINGERTIP_L] = J_MIDDLE3_L,
    [L_FINGERTIP_R] = J_MIDDLE3_R, [L_JAW_L] = J_HEAD,   [L_JAW_R] = J_HEAD,
};

static KlyVec3 posture_point(const KlyCharBaker *bk, int level, KlyVec3 p) {
    for (int l = level; l >= 1; --l) p = kly_v3_add(kly_quat_rotate(bk->prot[l], kly_v3_sub(p, bk->ppiv[l])), bk->ppiv[l]);
    return p;
}

static KlyVec3 posture_dir(const KlyCharBaker *bk, int level, KlyVec3 d) {
    for (int l = level; l >= 1; --l) d = kly_quat_rotate(bk->prot[l], d);
    return d;
}

/* Vertex v's point (or direction) p by its skin weights. */
static KlyVec3 posture_vertex(const KlyCharBaker *bk, uint32_t v, KlyVec3 p, bool dir) {
    const CharBase *b = bk->b;
    KlyVec3 o = kly_v3(0, 0, 0);
    float wsum = 0;
    for (int k = 0; k < 4; ++k) {
        float w = b->sw[v][k];
        if (w == 0.0f) continue;
        int lv = posture_level(b->sj[v][k]);
        o = kly_v3_add(o, kly_v3_scale(dir ? posture_dir(bk, lv, p) : posture_point(bk, lv, p), w));
        wsum += w;
    }
    return wsum > 0 ? kly_v3_scale(o, 1.0f / wsum) : p;
}

/* The turns from the grounded skeleton (ju), then ju and lu turned. */
static void posture_apply(KlyCharBaker *bk) {
    float slouch = -bk->posture;
    bk->posture_on = slouch != 0.0f;
    if (!bk->posture_on) return;
    float th[5] = { 0, 0.035f * slouch, 0.045f * slouch, 0.06f * slouch, 0 };
    th[4] = -0.75f * (th[1] + th[2] + th[3]);
    static const int pv[5] = { J_ROOT, J_SPINE1, J_SPINE2, J_NECK, J_HEAD };
    for (int l = 0; l < 5; ++l) {
        bk->ppiv[l] = bk->ju[pv[l]];
        bk->prot[l] = l ? cm_quat_axis_angle(kly_v3(1, 0, 0), th[l]) : kly_quat_identity();
    }
    KlyVec3 J[J_COUNT];
    for (int j = 0; j < J_COUNT; ++j) J[j] = posture_point(bk, char_joint_parent[j] >= 0 ? posture_level(char_joint_parent[j]) : 0, bk->ju[j]);
    memcpy(bk->ju, J, sizeof J);
    for (int l = 0; l < L_COUNT; ++l) bk->lu[l] = posture_point(bk, posture_level(posture_land_bone[l]), bk->lu[l]);
}

/* shoe: the shoe drawn on feet (bit per side; NULL, 0: none), whose soles
 * stand on the floor */
/* sum_vertex over blocks of vertices (those marked; NULL: all), on the
 * workers: each vertex's sum reads only the weights and the base. */
#define SUM_BLOCK 2048
typedef struct SumJob {
    KlyCharBaker *bk;
    const uint8_t *mark;
    uint32_t nvh;
} SumJob;
static void sum_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    SumJob *j = ctx;
    KLY_UNUSED(chunk);
    for (uint32_t it = begin; it < end; ++it) {
        uint32_t v1 = (it + 1) * SUM_BLOCK < j->nvh ? (it + 1) * SUM_BLOCK : j->nvh;
        for (uint32_t v = it * SUM_BLOCK; v < v1; ++v)
            if (!j->mark || j->mark[v]) sum_vertex(j->bk, v);
    }
}

static void update_rest(KlyCharBaker *bk, bool full, const CharAttach *shoe, unsigned feet) {
    const CharBase *b = bk->b;
    uint32_t nvh = b->nv + b->nh;
    if (full) {
        SumJob sj = { bk, NULL, nvh };
        kly_job_parallel_for(bk->jobs, (nvh + SUM_BLOCK - 1) / SUM_BLOCK, 1, sum_chunk, &sj);
    } else {
        uint8_t *mark = NULL;
        for (uint32_t t = 0; t < bk->ntt; ++t) {
            if (bk->w[t] == bk->w_prev[t]) continue;
            if (!mark) mark = kly_calloc(nvh, 1);
            const CharTarget *tg = &b->targets[t];
            for (uint32_t i = 0; i < tg->count; ++i) mark[b->t_idx.data[tg->first + i]] = 1;
        }
        if (mark) {
            SumJob sj = { bk, mark, nvh };
            kly_job_parallel_for(bk->jobs, (nvh + SUM_BLOCK - 1) / SUM_BLOCK, 1, sum_chunk, &sj);
            kly_free(mark);
        }
    }
    memcpy(bk->w_prev, bk->w, sizeof(float) * bk->ntt);
    memcpy(bk->ju, b->j0, sizeof bk->ju);
    memcpy(bk->lu, b->l0, sizeof bk->lu);
    bk->eu = b->eye_r0;
    for (uint32_t t = 0; t < bk->ntt; ++t) {
        float w = bk->w[t];
        if (w == 0.0f) continue;
        const CharTarget *tg = &b->targets[t];
        for (int j = 0; j < J_COUNT; ++j) bk->ju[j] = kly_v3_add(bk->ju[j], kly_v3_scale(tg->dj[j], w));
        for (int l = 0; l < L_COUNT; ++l) bk->lu[l] = kly_v3_add(bk->lu[l], kly_v3_scale(tg->dl[l], w));
        bk->eu += tg->deye * w;
    }
    /* the feet on the floor, as MakeHuman grounds a body: the lowest of the
     * heels and toe tips where the base's is (a longer leg reaches down) */
    float base_low = fminf(fminf(b->l0[L_HEEL_L].y, b->l0[L_HEEL_R].y), fminf(b->l0[L_TOETIP_L].y, b->l0[L_TOETIP_R].y));
    float low = fminf(fminf(bk->lu[L_HEEL_L].y, bk->lu[L_HEEL_R].y), fminf(bk->lu[L_TOETIP_L].y, bk->lu[L_TOETIP_R].y));
    bk->ground = base_low - low;
    /* shod: the lowest skin in the shoes the sole's depth above it (the
     * fit puts the soles that far below it) */
    if (shoe && feet) {
        float lo = char_shoe_low(shoe, feet, bk->pu);
        if (lo < 1e8f) bk->ground = CHAR_SHOE_SOLE - lo;
    }
    memcpy(bk->ju_ng, bk->ju, sizeof bk->ju_ng);
    for (int j = 0; j < J_COUNT; ++j) bk->ju[j].y += bk->ground;
    for (int l = 0; l < L_COUNT; ++l) bk->lu[l].y += bk->ground;
    posture_apply(bk);
}

/* The body vertex v's summed (unscaled) position at the bake's scale,
 * grounded and in its posture. */
static inline KlyVec3 scaled_rest(const KlyCharBaker *bk, uint32_t v, KlyVec3 pu) {
    KlyVec3 p = kly_v3(pu.x, pu.y + bk->ground, pu.z);
    if (bk->posture_on) p = posture_vertex(bk, v, p, false);
    return kly_v3_scale(p, bk->scale);
}

static inline KlyVec3 posture_on_dir(const KlyCharBaker *bk, int level, KlyVec3 d) {
    return bk->posture_on ? posture_dir(bk, level, d) : d;
}

/* A target's landmark delta at the bake's scale (turned with its bone). */
static inline KlyVec3 land_delta(const KlyCharBaker *bk, int l, KlyVec3 d) {
    return kly_v3_scale(posture_on_dir(bk, posture_level(posture_land_bone[l]), d), bk->scale);
}

/* A target's delta at body vertex v at the bake's scale (turned with v's
 * posture). */
static inline KlyVec3 rest_delta(const KlyCharBaker *bk, uint32_t v, KlyVec3 d) {
    if (bk->posture_on) d = posture_vertex(bk, v, d, true);
    return kly_v3_scale(d, bk->scale);
}

/* ---- limb differences ---- */

static bool limb_face(const FaceTag *t, int limb, uint8_t band) {
    bool left = limb == KLY_CHAR_ARM_LEFT || limb == KLY_CHAR_LEG_LEFT;
    if (limb <= KLY_CHAR_ARM_RIGHT) {
        int arm = left ? G_ARM_L : G_ARM_R, hand = left ? G_HAND_L : G_HAND_R, last = left ? G_PINKY_L : G_PINKY_R;
        if (t->part == arm) return t->band >= band;
        return t->part >= hand && t->part <= last;
    }
    int leg = left ? G_LEG_L : G_LEG_R, foot = left ? G_FOOT_L : G_FOOT_R;
    if (t->part == leg) return t->band >= band;
    return t->part == foot;
}

static CutLoop cut_loop(int limb, int cut) {
    int base = limb == KLY_CHAR_ARM_LEFT ? CUT_ARM_L_ROOT : limb == KLY_CHAR_ARM_RIGHT ? CUT_ARM_R_ROOT
               : limb == KLY_CHAR_LEG_LEFT ? CUT_LEG_L_ROOT : CUT_LEG_R_ROOT;
    return (CutLoop)(base + (cut == KLY_CHAR_LIMB_ROOT ? 0 : cut == KLY_CHAR_LIMB_MIDDLE ? 1 : 2));
}

/* Rounded cap over a cut loop, skinned like the loop; far_v: the first
 * corner of each removed face of the limb (the cap's direction). Body
 * positions are pw, displaced by dw where in_s (NULL: not displaced). */
static void cap_part(const CharBase *b, const KlyVec3 *pw, const KlyVec3 *dw, const uint8_t *in_s, const U32Vec *loop,
                     const U32Vec *far_v, CharPart *p) {
#define CAP_P_(v) (in_s && in_s[v] ? kly_v3_add(pw[v], dw[v]) : pw[v])
    uint32_t n = loop->len;
    KlyVec3 c = kly_v3(0, 0, 0);
    for (uint32_t i = 0; i < n; ++i) c = kly_v3_add(c, CAP_P_(loop->data[i]));
    c = kly_v3_scale(c, 1.0f / (float)n);
    float rad = 0;
    for (uint32_t i = 0; i < n; ++i) rad += kly_v3_dist(CAP_P_(loop->data[i]), c);
    rad /= (float)n;
    /* distal direction: away from the removed side = along the loop normals' mean outward */
    KlyVec3 nsum = kly_v3(0, 0, 0);
    for (uint32_t i = 0; i < n; ++i) {
        KlyVec3 a = kly_v3_sub(CAP_P_(loop->data[i]), c), d = kly_v3_sub(CAP_P_(loop->data[(i + 1) % n]), c);
        nsum = kly_v3_add(nsum, kly_v3_cross(a, d));
    }
    KlyVec3 ax = kly_v3_norm(nsum);
    /* orient towards the removed (distal) part: compare with the limb's distal faces */
    KlyVec3 far = kly_v3(0, 0, 0);
    for (uint32_t i = 0; i < far_v->len; ++i) far = kly_v3_add(far, CAP_P_(far_v->data[i]));
    if (far_v->len && kly_v3_dot(ax, kly_v3_sub(kly_v3_scale(far, 1.0f / (float)far_v->len), c)) < 0) ax = kly_v3_neg(ax);
    p->material = MAT_SKIN;
    p->kind = PART_RIGID;
    ChartRect caps = char_caps_rect(b);
    const ChartRect *cr = &caps;
    KlyVec2 uvc = kly_v2(0.5f * (cr->u0 + cr->u1), 0.5f * (cr->v0 + cr->v1));
    uint32_t base_i = p->p.len;
    static const float ring_s[3] = { 1.0f, 0.78f, 0.42f }, ring_h[3] = { 0.0f, 0.32f, 0.55f };
    for (int r = 0; r < 3; ++r)
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t v = loop->data[i];
            KlyVec3 q = kly_v3_add(c, kly_v3_scale(kly_v3_sub(CAP_P_(v), c), ring_s[r]));
            q = kly_v3_add(q, kly_v3_scale(ax, ring_h[r] * rad));
            uint32_t id = part_vertex(p, q, uvc, 0);
            CharSkinW *s = &p->skin.data[id];
            for (int k = 0; k < 4; ++k) s->j[k] = b->sj[v][k], s->w[k] = b->sw[v][k];
        }
    uint32_t tip = part_vertex(p, kly_v3_add(c, kly_v3_scale(ax, 0.62f * rad)), uvc, 0);
    {
        uint32_t v = loop->data[0];
        CharSkinW *s = &p->skin.data[tip];
        for (int k = 0; k < 4; ++k) s->j[k] = b->sj[v][k], s->w[k] = b->sw[v][k];
    }
    for (int r = 0; r < 2; ++r)
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t a = base_i + (uint32_t)r * n + i, bb = base_i + (uint32_t)r * n + (i + 1) % n;
            uint32_t c2 = a + n, d = bb + n;
            part_tri(p, a, bb, d);
            part_tri(p, a, d, c2);
        }
    for (uint32_t i = 0; i < n; ++i) part_tri(p, base_i + 2 * n + i, base_i + 2 * n + (i + 1) % n, tip);
    /* winding: the cap must face along ax */
    if (p->tri.len >= 3) {
        uint32_t *t = &p->tri.data[p->tri.len - 3];
        KlyVec3 fn = kly_v3_cross(kly_v3_sub(p->p.data[t[1]], p->p.data[t[0]]), kly_v3_sub(p->p.data[t[2]], p->p.data[t[0]]));
        if (kly_v3_dot(fn, ax) < 0)
            for (uint32_t i = base_i * 0; i < p->tri.len; i += 3) {
                uint32_t x = p->tri.data[i + 1];
                p->tri.data[i + 1] = p->tri.data[i + 2];
                p->tri.data[i + 2] = x;
            }
    }
#undef CAP_P_
}

/* ---- parts placed from the body ---- */

/* Generator g's parts on pose ps (its body displaced by dw where in_s,
 * for the limb caps; NULL: ps's own), appended to out. */
static void rigid_gen_eval(const CharBase *b, const RigidGen *g, const CharPose *ps, const KlyVec3 *dw, const uint8_t *in_s,
                           CharPartVec *out) {
    switch (g->kind) {
    case RG_EYES: parts_eyes(ps, g->farg, out); break;
    case RG_MOUTH: parts_mouth(ps, out); break;
    case RG_CAP: {
        CharPart *cp = kly_vec_push_zero(out);
        cap_part(b, ps->p, dw, in_s, &b->loops[cut_loop(g->limb, g->cut)], &g->far, cp);
        part_normals(cp);
        break;
    }
    case RG_PROSTHESIS: parts_prosthesis(ps, g->limb, g->cut, out); break;
    case RG_GLASSES: parts_glasses(ps, g->arg, out); break;
    case RG_HEARING: parts_hearing_aids(ps, g->arg, out); break;
    case RG_GENITAL: parts_genital(ps, g->arg, g->farg, out); break;
    default: break;
    }
}

/* Makes a generator's parts for this bake and notes them (bk->rgen). */
static void rigid_gen_add(KlyCharBaker *bk, const CharPose *ps, int kind, int limb, int cut, int32_t arg, float farg) {
    const CharBase *b = bk->b;
    KLY_CHECK(bk->nrgen < RIGID_GEN_MAX);
    RigidGen *g = &bk->rgen[bk->nrgen++];
    g->kind = (uint8_t)kind, g->limb = (int8_t)limb, g->cut = (int8_t)cut, g->arg = arg, g->farg = farg;
    kly_vec_clear(&g->far);
    if (kind == RG_CAP) {
        CutLoop cl = cut_loop(limb, cut);
        for (uint32_t f = 0; f < b->nf; ++f)
            if (limb_face(&b->ftag[f], limb, b->cut_band[cl])) kly_vec_push(&g->far, b->quads[4 * f]);
    }
    g->first = bk->parts.len;
    rigid_gen_eval(b, g, ps, NULL, NULL, &bk->parts);
    g->count = bk->parts.len - g->first;
}

/* Whether target t (its support marked in in_s) moves anything generator
 * g places its parts from: the landmarks, joints and eyeball radius it reads, or
 * (a limb cap) the body vertices. */
static bool rigid_gen_reads(const RigidGen *g, const CharTarget *t, const uint8_t *in_s, const CharBase *b) {
#define LM_(l) (t->dl[l].x != 0 || t->dl[l].y != 0 || t->dl[l].z != 0)
#define JM_(j) (t->dj[j].x != 0 || t->dj[j].y != 0 || t->dj[j].z != 0)
    switch (g->kind) {
    case RG_EYES: return t->deye != 0 || JM_(J_EYE_L) || JM_(J_EYE_R);
    case RG_MOUTH: return LM_(L_MOUTH) || LM_(L_MOUTH_L) || LM_(L_MOUTH_R);
    case RG_GLASSES: return t->deye != 0 || JM_(J_EYE_L) || JM_(J_EYE_R) || LM_(L_NOSE_BRIDGE) || LM_(L_EAR_L) || LM_(L_EAR_R);
    case RG_HEARING: return LM_(L_EAR_L) || LM_(L_EAR_R);
    case RG_GENITAL: return LM_(L_PUBIS);
    case RG_PROSTHESIS: return LM_(L_HEEL_L) || LM_(L_HEEL_R) || LM_(L_TOETIP_L) || LM_(L_TOETIP_R);
    case RG_CAP: {
        const U32Vec *loop = &b->loops[cut_loop(g->limb, g->cut)];
        for (uint32_t i = 0; i < loop->len; ++i)
            if (in_s[loop->data[i]]) return true;
        for (uint32_t i = 0; i < g->far.len; ++i)
            if (in_s[g->far.data[i]]) return true;
        return false;
    }
    default: return false;
    }
#undef JM_
#undef LM_
}

/* ---- output helpers ---- */

/* The body's vertex normals (char_vertex_normals' arithmetic) and each
 * face's normal kept (bk->fx): the faces a morph target doesn't move
 * take it as their displaced normal. */
static void body_normals(KlyCharBaker *bk) {
    const CharBase *b = bk->b;
    memset(bk->nw, 0, sizeof(KlyVec3) * b->nv);
    for (uint32_t f = 0; f < b->nf; ++f) {
        const uint32_t *q = &b->quads[4 * f];
        KlyVec3 n = kly_v3_cross(kly_v3_sub(bk->pw[q[2]], bk->pw[q[0]]), kly_v3_sub(bk->pw[q[3]], bk->pw[q[1]]));
        bk->fx[f] = n;
        for (int k = 0; k < 4; ++k) bk->nw[q[k]] = kly_v3_add(bk->nw[q[k]], n);
    }
    for (uint32_t v = 0; v < b->nv; ++v) {
        KlyVec3 n = kly_v3_norm(bk->nw[v]);
        bk->nw[v] = kly_v3_len2(n) > 0 ? n : kly_v3(0, 1, 0);
    }
}

/* The tangents in blocks on the workers: each triangle's terms, then each
 * vertex's sums over its triangles in triangle order (the order a sum
 * over the triangles adds them in: the same bytes), then its tangent. */
#define TAN_BLOCK 4096
typedef struct TanJob {
    KlyCharBaker *bk;
    uint32_t nv, nt;
    KlyVec3 *sd; /* per triangle: its two terms */
} TanJob;
static void tan_tri_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    TanJob *j = ctx;
    KlyCharBaker *bk = j->bk;
    KLY_UNUSED(chunk);
    for (uint32_t it = begin; it < end; ++it) {
        uint32_t k1 = (it + 1) * TAN_BLOCK < j->nt ? (it + 1) * TAN_BLOCK : j->nt;
        for (uint32_t k = it * TAN_BLOCK; k < k1; ++k) {
            const TanTri *tt = &bk->tan_tri.data[k];
            if (tt->skip) continue;
            const uint32_t *ti = &bk->o_idx.data[3 * k];
            KlyVec3 e1 = kly_v3_sub(bk->o_pos.data[ti[1]], bk->o_pos.data[ti[0]]), e2 = kly_v3_sub(bk->o_pos.data[ti[2]], bk->o_pos.data[ti[0]]);
            KlyVec2 u1 = tt->u1, u2 = tt->u2;
            float r = tt->r;
            j->sd[2 * k] = kly_v3_scale(kly_v3_sub(kly_v3_scale(e1, u2.y), kly_v3_scale(e2, u1.y)), r);
            j->sd[2 * k + 1] = kly_v3_scale(kly_v3_sub(kly_v3_scale(e2, u1.x), kly_v3_scale(e1, u2.x)), r);
        }
    }
}
static void tan_vert_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    TanJob *j = ctx;
    KlyCharBaker *bk = j->bk;
    KLY_UNUSED(chunk);
    const uint32_t *vs = bk->tan_vstart.data, *vl = bk->tan_vlist.data;
    for (uint32_t it = begin; it < end; ++it) {
        uint32_t v1 = (it + 1) * TAN_BLOCK < j->nv ? (it + 1) * TAN_BLOCK : j->nv;
        for (uint32_t v = it * TAN_BLOCK; v < v1; ++v) {
            KlyVec3 t1 = kly_v3(0, 0, 0), t2 = kly_v3(0, 0, 0);
            for (uint32_t i = vs[v]; i < vs[v + 1]; ++i) t1 = kly_v3_add(t1, j->sd[2 * vl[i]]), t2 = kly_v3_add(t2, j->sd[2 * vl[i] + 1]);
            KlyVec3 n = bk->o_nrm.data[v];
            KlyVec3 t = kly_v3_sub(t1, kly_v3_scale(n, kly_v3_dot(n, t1)));
            if (kly_v3_len2(t) < 1e-20f) t = cm_perp(n);
            t = kly_v3_norm(t);
            float w = kly_v3_dot(kly_v3_cross(n, t), t2) < 0 ? -1.0f : 1.0f;
            bk->o_tan.data[v] = kly_v4(t.x, t.y, t.z, w);
            /* the hair cap's and facial hair's strands run along their
             * growth direction, not the atlas's v: the bitangent (the hair
             * shader's strand, n x t) is the direction in the tangent plane */
            if (v >= bk->o_dir.len) continue;
            KlyVec3 g = bk->o_dir.data[v];
            if (g.x == 0 && g.y == 0 && g.z == 0) continue;
            g = kly_v3_sub(g, kly_v3_scale(n, kly_v3_dot(n, g)));
            if (kly_v3_len2(g) < 1e-8f) continue;
            KlyVec3 tg = kly_v3_norm(kly_v3_cross(kly_v3_norm(g), n));
            bk->o_tan.data[v] = kly_v4(tg.x, tg.y, tg.z, 1.0f);
        }
    }
}

static void compute_tangents(KlyCharBaker *bk) {
    uint32_t nv = bk->o_pos.len, ni = bk->o_nidx, nt = ni / 3;
    kly_vec_resize(&bk->o_tan, nv);
    /* each triangle's UV terms and each vertex's triangles, kept while the
     * indices and UVs are the last bake's (a skeletal slider: every
     * position moves, no UV) */
    bool same = bk->tan_idx.len == ni && bk->tan_uv.len == nv && (!ni || !memcmp(bk->tan_idx.data, bk->o_idx.data, sizeof(uint32_t) * ni)) &&
                (!nv || !memcmp(bk->tan_uv.data, bk->o_uv.data, sizeof(KlyVec2) * nv));
    if (!same) {
        kly_vec_resize(&bk->tan_idx, ni);
        kly_vec_resize(&bk->tan_uv, nv);
        if (ni) memcpy(bk->tan_idx.data, bk->o_idx.data, sizeof(uint32_t) * ni);
        if (nv) memcpy(bk->tan_uv.data, bk->o_uv.data, sizeof(KlyVec2) * nv);
        kly_vec_resize(&bk->tan_tri, nt);
        for (uint32_t k = 0; k < nt; ++k) {
            uint32_t a = bk->o_idx.data[3 * k], b = bk->o_idx.data[3 * k + 1], c = bk->o_idx.data[3 * k + 2];
            KlyVec2 u1 = kly_v2(bk->o_uv.data[b].x - bk->o_uv.data[a].x, bk->o_uv.data[b].y - bk->o_uv.data[a].y);
            KlyVec2 u2 = kly_v2(bk->o_uv.data[c].x - bk->o_uv.data[a].x, bk->o_uv.data[c].y - bk->o_uv.data[a].y);
            float det = u1.x * u2.y - u2.x * u1.y;
            TanTri *tt = &bk->tan_tri.data[k];
            tt->u1 = u1, tt->u2 = u2;
            tt->skip = fabsf(det) < 1e-12f;
            tt->r = tt->skip ? 0.0f : 1.0f / det;
        }
        /* each vertex's corners in triangle order (a triangle with a
         * vertex twice: twice) */
        kly_vec_resize(&bk->tan_vstart, nv + 1);
        uint32_t *vs = bk->tan_vstart.data;
        memset(vs, 0, sizeof(uint32_t) * (nv + 1));
        for (uint32_t k = 0; k < nt; ++k)
            if (!bk->tan_tri.data[k].skip)
                for (int c = 0; c < 3; ++c) vs[bk->o_idx.data[3 * k + c] + 1]++;
        for (uint32_t v = 0; v < nv; ++v) vs[v + 1] += vs[v];
        kly_vec_resize(&bk->tan_vlist, vs[nv]);
        uint32_t *fill = kly_alloc(sizeof(uint32_t) * (nv ? nv : 1));
        memcpy(fill, vs, sizeof(uint32_t) * nv);
        for (uint32_t k = 0; k < nt; ++k)
            if (!bk->tan_tri.data[k].skip)
                for (int c = 0; c < 3; ++c) bk->tan_vlist.data[fill[bk->o_idx.data[3 * k + c]]++] = k;
        kly_free(fill);
    }
    /* the terms (in the buffer kept between bakes), then the vertices */
    kly_vec_resize(&bk->tan_sum, 2 * nt + 1);
    TanJob j = { bk, nv, nt, bk->tan_sum.data };
    kly_job_parallel_for(bk->jobs, (nt + TAN_BLOCK - 1) / TAN_BLOCK, 1, tan_tri_chunk, &j);
    kly_job_parallel_for(bk->jobs, (nv + TAN_BLOCK - 1) / TAN_BLOCK, 1, tan_vert_chunk, &j);
}

static void tangents_job(void *arg) { compute_tangents(arg); }

/* The output vertices of the geometry stage: item i < blocks is the body's
 * render vertices [i GEO_BLOCK, (i + 1) GEO_BLOCK), the rest one part each. */
#define GEO_BLOCK 4096
typedef struct GeoJob {
    KlyCharBaker *bk;
    const uint32_t *part_first;
    uint32_t blocks;
} GeoJob;
static void geo_skin(KlyCharBaker *bk, uint32_t o, uint32_t n) {
    for (uint32_t v = o; v < o + n; ++v)
        for (int k = 0; k < 4; ++k) {
            bk->o_j[v][k] = bk->o_skin.data[v].j[k];
            bk->o_w[v][k] = bk->o_skin.data[v].w[k];
        }
}
static void geo_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    GeoJob *g = ctx;
    KlyCharBaker *bk = g->bk;
    const CharBase *b = bk->b;
    KLY_UNUSED(chunk);
    for (uint32_t it = begin; it < end; ++it) {
        if (it < g->blocks) {
            uint32_t r0 = it * GEO_BLOCK, r1 = r0 + GEO_BLOCK < b->nr ? r0 + GEO_BLOCK : b->nr;
            for (uint32_t r = r0; r < r1; ++r) {
                uint32_t v = b->r_geo[r];
                CharSkinW *s = &bk->o_skin.data[r];
                for (int k = 0; k < 4; ++k) s->j[k] = b->sj[v][k], s->w[k] = b->sw[v][k];
                bk->o_pos.data[r] = bk->pw[v];
                bk->o_nrm.data[r] = bk->nw[v];
                bk->o_uv.data[r] = b->r_uv[r];
                bk->o_vcol.data[r] = kly_v4(1, 1, 1, 1);
                bk->o_dir.data[r] = kly_v3(0, 0, 0);
            }
            geo_skin(bk, r0, r1 - r0);
            continue;
        }
        uint32_t i = it - g->blocks;
        const CharPart *p = &bk->parts.data[i];
        uint32_t o = g->part_first[i], n = p->p.len;
        memcpy(&bk->o_pos.data[o], p->p.data, sizeof(KlyVec3) * n);
        memcpy(&bk->o_nrm.data[o], p->n.data, sizeof(KlyVec3) * n);
        memcpy(&bk->o_uv.data[o], p->uv.data, sizeof(KlyVec2) * n);
        memcpy(&bk->o_skin.data[o], p->skin.data, sizeof(CharSkinW) * n);
        /* hair without data of its own: open, neutral, covered */
        bool hairm = p->material == MAT_HAIR || p->material == MAT_HAIR_CARDS || p->material == MAT_HAIR_LOCKS || p->material == MAT_HAIR_TIPS ||
                     p->material == MAT_LASHES ||
                     (p->material >= MAT_WEAR && p->material < MAT_PART && bk->wcache.data[bk->wear_of[p->material - MAT_WEAR]].w->desc.kind != KLY_CHAR_WEAR_CLOTHING);
        KlyVec4 dc = hairm ? kly_v4(1, 0.5f, 0.5f, 1) : kly_v4(1, 1, 1, 1);
        for (uint32_t k = 0; k < n; ++k) {
            bk->o_vcol.data[o + k] = p->col.len == n ? p->col.data[k] : dc;
            bk->o_dir.data[o + k] = p->dir.len == n ? p->dir.data[k] : kly_v3(0, 0, 0);
        }
        geo_skin(bk, o, n);
    }
}

static uint64_t hash_bytes(uint64_t h, const void *p, size_t n) { return kly_hash_combine(h, kly_hash_bytes(p, n, 0)); }

/* What changed between bakes (KlyCharBake's dirty bits) is found by
 * hashing the output arrays: four independent lanes of 64-bit multiply
 * and rotate rounds over 32-byte blocks (the xxHash64 round), the tail
 * and the length folded in after. One lane's chain of multiplies bounds
 * a hash's speed; four keep the multiplier busy, several times the speed
 * of kly_hash_bytes on the large arrays (only compared with the same
 * baker's earlier hashes: never stored). */
#define AH_P1 0x9e3779b185ebca87ull
#define AH_P2 0xc2b2ae3d27d4eb4full
static uint64_t ah_rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
static uint64_t ah_round(uint64_t acc, uint64_t in) { return ah_rotl(acc + in * AH_P2, 31) * AH_P1; }

static uint64_t array_hash(const void *data, size_t len) {
    const unsigned char *p = data;
    uint64_t v0 = AH_P1 + AH_P2, v1 = AH_P2, v2 = 0, v3 = 0 - AH_P1;
    size_t blocks = len / 32;
    for (size_t i = 0; i < blocks; ++i, p += 32) {
        uint64_t w[4];
        memcpy(w, p, sizeof w);
        v0 = ah_round(v0, w[0]), v1 = ah_round(v1, w[1]), v2 = ah_round(v2, w[2]), v3 = ah_round(v3, w[3]);
    }
    uint64_t h = ah_rotl(v0, 1) + ah_rotl(v1, 7) + ah_rotl(v2, 12) + ah_rotl(v3, 18);
    return kly_hash_combine(kly_hash_bytes(p, len % 32, h), (uint64_t)len);
}

/* ---- morph targets ---- */

typedef struct MorphScratch {
    KlyVec3 *dw;       /* welded deltas (dense, scaled) */
    uint8_t *in_s;     /* welded vertex in the support */
    KlyVec3 *dn;       /* welded normal deltas */
    uint8_t *in_r;     /* welded vertex has a normal delta */
    KlyVec3 *ro;       /* output position delta per output vertex */
    KlyVec3 *rn;
    uint8_t *rm;       /* output vertex marked */
    KlyVec(uint32_t) sup, ring, faces;
    uint8_t *fmark;
    KlyVec3 *fcross;   /* per face: displaced normal (area weighted) */
    /* welded vertex -> output vertices of bound parts that read it */
    uint32_t *bind_start, *bind_list;
    const CharTarget *st; /* the target support_begin set (its helpers in dw / in_s, not in sup) */
    uint64_t bind_key; /* the bind index's hash (MorphCache.plan_key) */
    KlyVec(uint32_t) touched;   /* output vertices of bound parts visited for a target */
    uint8_t *bmark;
    uint32_t *part_of;          /* output vertex -> part index (UINT32_MAX = body) */
    int32_t tindex;             /* target index (morph cache slot) */
    KlyVec(uint32_t) marked;    /* output vertices with rm set */
    /* live shape correctives: the rest body's triangles and the garment
     * vertices in creases (another body region within reach) */
    CreaseGrid *cg;
    KlyVec(uint32_t) creases;
    KlyVec(uint32_t) sort_tmp;
    /* per crease: the push on the rest body (the same for every target)
     * and the points it searched from; this chunk's crease scratch */
    const struct CreaseRest *crest;
    CreaseDisp *cd;
    /* where emitted morphs go (the baker's arrays, or a target's sink) */
    MorphVec *om;
    U32Vec *oidx;
    V3Vec *opos, *onrm;
    U32Vec *otarget;           /* output morph -> target */
    _Atomic bool *cancel;      /* a refinement stops early when set */
    MorphSink *sink; /* the sink om and the others are (a cache hit is left in the cache) */
    uint64_t jaw_key; /* the task's morph_jaw_key */
} MorphScratch;

/* The welded vertices (body or helpers) a binding reads, each once, in
 * order: a vertex, a triangle, or BIND_MHCLO's three and its offset
 * scale's reference pairs. */
static uint32_t bind_reads(const CharBind *bd, const CharBindScale *sc, uint32_t out[9]) {
    uint32_t vs[9], m = 1;
    if (bd->kind == BIND_MHCLO) attach_mhclo_verts(bd, sc, vs), m = 9;
    else if (bd->kind != 0) vs[0] = bd->a, vs[1] = bd->b, vs[2] = bd->c, m = 3;
    else vs[0] = bd->a;
    uint32_t n = 0;
    for (uint32_t k = 0; k < m; ++k) {
        bool seen = false;
        for (uint32_t q = 0; q < n && !seen; ++q) seen = out[q] == vs[k];
        if (!seen) out[n++] = vs[k];
    }
    return n;
}

/* What part vertex i's binding reads (a blended one: both bindings'; at
 * most 9). */
static uint32_t part_bind_reads(const CharPart *p, uint32_t i, uint32_t out[9]) {
    uint32_t n = bind_reads(&p->bind.data[i], &p->mscale, out);
    if (i >= p->blend.len || !(p->blend.data[i] > 0)) return n;
    uint32_t vs[9], m = bind_reads(&p->bind2.data[i], &p->mscale, vs);
    for (uint32_t k = 0; k < m && n < 9; ++k) {
        bool seen = false;
        for (uint32_t q = 0; q < n && !seen; ++q) seen = out[q] == vs[k];
        if (!seen) out[n++] = vs[k];
    }
    return n;
}

/* What the bind index reads (build_bind_index): the number of parts, then
 * each bound or strand part's index, place, binding count, kind, scale,
 * bindings, second bindings and their blend, as bytes. With `store`, kept
 * as the baker's (bi_from); else whether they are the kept ones. */
static bool bind_from_same(KlyCharBaker *bk, const uint32_t *part_first, bool store) {
    if (!store && !bk->bi_valid) return false;
    size_t at = 0;
    bool same = true;
#define BI_(ptr, n)                                                                                                    \
    do {                                                                                                               \
        size_t n_ = (n);                                                                                               \
        if (store) {                                                                                                   \
            kly_vec_resize(&bk->bi_from, (uint32_t)(at + n_));                                                         \
            if (n_) memcpy(bk->bi_from.data + at, (ptr), n_);                                                          \
        } else if (at + n_ > bk->bi_from.len || (n_ && memcmp(bk->bi_from.data + at, (ptr), n_) != 0))                \
            same = false;                                                                                              \
        at += n_;                                                                                                      \
    } while (0)
    if (store) kly_vec_clear(&bk->bi_from);
    uint32_t np = bk->parts.len;
    BI_(&np, sizeof np);
    for (uint32_t pi = 0; pi < np && same; ++pi) {
        const CharPart *p = &bk->parts.data[pi];
        if (p->kind != PART_BOUND && p->kind != PART_STRAND) continue;
        uint32_t head[6] = { pi, part_first[pi], (uint32_t)p->kind, p->bind.len, p->bind2.len, p->blend.len };
        BI_(head, sizeof head);
        BI_(&p->mscale, sizeof p->mscale);
        BI_(p->bind.data, sizeof(CharBind) * p->bind.len);
        BI_(p->bind2.data, sizeof(CharBind) * p->bind2.len);
        BI_(p->blend.data, sizeof(float) * p->blend.len);
    }
#undef BI_
    return same && at == bk->bi_from.len;
}

/* Builds the welded -> bound part vertex index (each part vertex listed
 * under every welded vertex its binding reads). */
static void build_bind_index(const KlyCharBaker *bk, MorphScratch *ms, const uint32_t *part_first, uint32_t nv) {
    ms->bind_start = kly_calloc(nv + 2, sizeof(uint32_t));
    for (int pass = 0; pass < 2; ++pass) {
        uint32_t *fill = pass ? kly_calloc(nv + 1, sizeof(uint32_t)) : NULL;
        for (uint32_t pi = 0; pi < bk->parts.len; ++pi) {
            const CharPart *p = &bk->parts.data[pi];
            if (p->kind != PART_BOUND && p->kind != PART_STRAND) continue;
            for (uint32_t i = 0; i < p->bind.len; ++i) {
                uint32_t vs[9], n = part_bind_reads(p, i, vs);
                for (uint32_t k = 0; k < n; ++k) {
                    if (!pass) ms->bind_start[vs[k] + 1]++;
                    else ms->bind_list[ms->bind_start[vs[k]] + fill[vs[k]]++] = part_first[pi] + i;
                }
            }
        }
        if (!pass) {
            for (uint32_t v = 0; v < nv; ++v) ms->bind_start[v + 1] += ms->bind_start[v];
            ms->bind_list = kly_alloc(sizeof(uint32_t) * (ms->bind_start[nv] + 1));
        }
        kly_free(fill);
    }
}

/* Ascending order of distinct indices (LSD radix sort, 11-bit digits;
 * tmp holds n entries). */
static void sort_u32(uint32_t *a, uint32_t n, uint32_t *tmp) {
    if (n < 64) {
        for (uint32_t i = 1; i < n; ++i) {
            uint32_t x = a[i], j = i;
            while (j && a[j - 1] > x) a[j] = a[j - 1], --j;
            a[j] = x;
        }
        return;
    }
    uint32_t hi = 0;
    for (uint32_t i = 0; i < n; ++i) hi = a[i] > hi ? a[i] : hi;
    uint32_t cnt[2048];
    for (uint32_t shift = 0; shift < 32 && (hi >> shift); shift += 11) {
        memset(cnt, 0, sizeof cnt);
        for (uint32_t i = 0; i < n; ++i) cnt[(a[i] >> shift) & 2047u]++;
        uint32_t sum = 0;
        for (uint32_t k = 0; k < 2048; ++k) {
            uint32_t c = cnt[k];
            cnt[k] = sum;
            sum += c;
        }
        for (uint32_t i = 0; i < n; ++i) tmp[cnt[(a[i] >> shift) & 2047u]++] = a[i];
        memcpy(a, tmp, sizeof(uint32_t) * n);
    }
}

static void emit_morph(KlyCharBaker *bk, MorphScratch *ms, const char *name, KlyCharMorphKind kind, int param, float weight,
                       uint32_t out_nv) {
    KlyCharMorph m = { 0 };
    m.name = name;
    m.kind = kind;
    m.param = param;
    m.weight = weight;
    KLY_UNUSED(bk);
    uint32_t first = ms->oidx->len;
    /* the marked output vertices, ascending */
    if (ms->marked.len > 1) {
        kly_vec_resize(&ms->sort_tmp, ms->marked.len);
        sort_u32(ms->marked.data, ms->marked.len, ms->sort_tmp.data);
    }
    KLY_UNUSED(out_nv);
    uint32_t n = ms->marked.len;
    kly_vec_resize(ms->oidx, first + n);
    kly_vec_resize(ms->opos, first + n);
    kly_vec_resize(ms->onrm, first + n);
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t v = ms->marked.data[i];
        ms->oidx->data[first + i] = v;
        ms->opos->data[first + i] = ms->ro[v];
        ms->onrm->data[first + i] = ms->rn[v];
        ms->rm[v] = 0;
        ms->ro[v] = kly_v3(0, 0, 0);
        ms->rn[v] = kly_v3(0, 0, 0);
    }
    kly_vec_clear(&ms->marked);
    m.count = n;
    m.indices = (const uint32_t *)(uintptr_t)first; /* fixed up once the arrays stop growing */
    kly_vec_push(ms->om, m);
}

/* Live shape targets move garments and hair with the body, so at full
 * weight they must not sink into it: the displaced vertex is kept at its
 * clearance above its own skin point on the displaced body (the push-out
 * of the bake, against the surface it is bound to), or at the height it
 * had at rest where that was less (a crease the bake laid on the skin):
 * each target only undoes its own sinking, so several targets summed
 * don't push a vertex out several times over. Linear in the weight like
 * every morph, so partial weights interpolate the corrected shape. */
static float skin_height(const KlyCharBaker *bk, const MorphScratch *ms, const CharBind *bd, KlyVec3 p, bool displaced,
                         KlyVec3 *normal) {
    KlyVec3 q, n;
#define POS_(v) (displaced && ms->in_s[v] ? kly_v3_add(bk->pw[v], ms->dw[v]) : bk->pw[v])
    if (bd->kind == 0) {
        q = POS_(bd->a);
        n = displaced && ms->in_r[bd->a] ? kly_v3_norm(kly_v3_add(bk->nw[bd->a], ms->dn[bd->a])) : bk->nw[bd->a];
    } else {
        KlyVec3 a = POS_(bd->a), b = POS_(bd->b), c = POS_(bd->c);
        q = kly_v3_add(kly_v3_add(kly_v3_scale(a, 1.0f - bd->u - bd->v), kly_v3_scale(b, bd->u)), kly_v3_scale(c, bd->v));
        n = kly_v3_cross(kly_v3_sub(b, a), kly_v3_sub(c, a));
        if (kly_v3_len2(n) < 1e-20f) return 1e9f;
        n = kly_v3_norm(n);
    }
#undef POS_
    *normal = n;
    return kly_v3_dot(kly_v3_sub(p, q), n);
}

static KlyVec3 live_push(const KlyCharBaker *bk, const MorphScratch *ms, uint32_t pi, const CharBind *bd, uint32_t o, KlyVec3 d) {
    const CharPart *part = &bk->parts.data[pi];
    if (!(part->min_gap > 0)) return d;
    float gap = part->min_gap * bk->scale * (bd->kind == 0 && bd->off.y > 0 ? bd->off.y : 1.0f);
    KlyVec3 n0, n;
    float h0 = skin_height(bk, ms, bd, bk->o_pos.data[o], false, &n0);
    float h = skin_height(bk, ms, bd, kly_v3_add(bk->o_pos.data[o], d), true, &n);
    float want = h0 < gap ? h0 : gap;
    if (h >= want || h > 1e8f) return d;
    return kly_v3_add(d, kly_v3_scale(n, want - h));
}

/* A triangle binding's smooth frame on positions p with vertex normals nv:
 * the normal interpolated from its vertices' (as the skin shades), the
 * first edge made perpendicular to it, and their cross. Neighbouring
 * faces' frames meet where they share vertices, so offsets in them vary
 * smoothly across the body's faces. Falls back to the face frame where
 * the interpolated normal or the edge vanishes. */
static void smooth_frame3(KlyVec3 pa, KlyVec3 pb, KlyVec3 pc, KlyVec3 na, KlyVec3 nb, KlyVec3 nc, float u, float v, KlyVec3 *n,
                          KlyVec3 *t1, KlyVec3 *t2) {
    KlyVec3 m = kly_v3_add(kly_v3_add(kly_v3_scale(na, 1.0f - u - v), kly_v3_scale(nb, u)), kly_v3_scale(nc, v));
    KlyVec3 e = kly_v3_sub(pb, pa);
    if (kly_v3_len2(m) > 1e-20f) {
        *n = kly_v3_norm(m);
        KlyVec3 t = kly_v3_sub(e, kly_v3_scale(*n, kly_v3_dot(e, *n)));
        if (kly_v3_len2(t) > 1e-20f) {
            *t1 = kly_v3_norm(t);
            *t2 = kly_v3_cross(*n, *t1);
            return;
        }
    }
    *n = kly_v3_norm(kly_v3_cross(e, kly_v3_sub(pc, pa)));
    *t1 = kly_v3_norm(e);
    *t2 = kly_v3_cross(*n, *t1);
}

static void part_smooth_frame(const KlyVec3 *p, const KlyVec3 *nv, const CharBind *bd, KlyVec3 *n, KlyVec3 *t1, KlyVec3 *t2) {
    smooth_frame3(p[bd->a], p[bd->b], p[bd->c], nv[bd->a], nv[bd->b], nv[bd->c], bd->u, bd->v, n, t1, t2);
}

/* An offset o in the frame (n, t1, t2), scaled by s. */
static KlyVec3 frame_apply(KlyVec3 n, KlyVec3 t1, KlyVec3 t2, KlyVec3 o, float s) {
    return kly_v3_scale(kly_v3_add(kly_v3_add(kly_v3_scale(n, o.x), kly_v3_scale(t1, o.y)), kly_v3_scale(t2, o.z)), s);
}

/* How a bound vertex moves with the displaced body: its binding evaluated
 * on the displaced and on the rest body (an offset along the normal turns
 * with it, like a re-bake's). Strands only take their root's motion. */
static KlyVec3 bound_delta(const KlyCharBaker *bk, const MorphScratch *ms, const CharBind *bd, const CharBindScale *sc, bool frame) {
    float S = bk->scale;
#define DW_(v) (ms->in_s[v] ? ms->dw[v] : kly_v3(0, 0, 0))
    if (bd->kind == BIND_MHCLO) {
        /* the binding on the displaced body less on this one (its vertices
         * may be helpers: a KCB2 bake's pw, dw and in_s cover them) */
        uint32_t v[9];
        KlyVec3 q0[9], q1[9];
        attach_mhclo_verts(bd, sc, v);
        for (int i = 0; i < 9; ++i) q0[i] = bk->pw[v[i]], q1[i] = kly_v3_add(q0[i], DW_(v[i]));
        return kly_v3_sub(attach_mhclo_eval_at(bd, sc, q1), attach_mhclo_eval_at(bd, sc, q0));
    }
    if (bd->kind == 0) {
        KlyVec3 d = DW_(bd->a);
        if (frame && ms->in_r[bd->a] && bd->off.x != 0) {
            KlyVec3 n0 = bk->nw[bd->a], n1 = kly_v3_norm(kly_v3_add(n0, ms->dn[bd->a]));
            d = kly_v3_add(d, kly_v3_scale(kly_v3_sub(n1, n0), bd->off.x * S));
        }
        return d;
    }
    float wa = 1.0f - bd->u - bd->v;
    KlyVec3 d = kly_v3_add(kly_v3_add(kly_v3_scale(DW_(bd->a), wa), kly_v3_scale(DW_(bd->b), bd->u)), kly_v3_scale(DW_(bd->c), bd->v));
    if (!frame || (bd->off.x == 0 && bd->off.y == 0 && bd->off.z == 0)) return d;
    KlyVec3 off0, off1;
    for (int k = 0; k < 2; ++k) {
        KlyVec3 pa = bk->pw[bd->a], pb = bk->pw[bd->b], pc = bk->pw[bd->c];
        if (k) pa = kly_v3_add(pa, DW_(bd->a)), pb = kly_v3_add(pb, DW_(bd->b)), pc = kly_v3_add(pc, DW_(bd->c));
        KlyVec3 n = kly_v3_cross(kly_v3_sub(pb, pa), kly_v3_sub(pc, pa));
        if (kly_v3_len2(n) < 1e-20f) return d;
        n = kly_v3_norm(n);
        KlyVec3 t1 = kly_v3_norm(kly_v3_sub(pb, pa)), t2 = kly_v3_cross(n, t1);
        KlyVec3 off = kly_v3_add(kly_v3_add(kly_v3_scale(n, bd->off.x), kly_v3_scale(t1, bd->off.y)), kly_v3_scale(t2, bd->off.z));
        if (k) off1 = off;
        else off0 = off;
    }
#undef DW_
    return kly_v3_add(d, kly_v3_scale(kly_v3_sub(off1, off0), S));
}

/* bound_delta for a part binding in its smooth frame (part_smooth_frame):
 * the frame on the displaced body takes its vertices' displaced normals. */
static KlyVec3 smooth_bound_delta(const KlyCharBaker *bk, const MorphScratch *ms, const CharBind *bd, bool frame) {
#define DW_(v) (ms->in_s[v] ? ms->dw[v] : kly_v3(0, 0, 0))
#define DN_(v) (ms->in_r[v] ? kly_v3_norm(kly_v3_add(bk->nw[v], ms->dn[v])) : bk->nw[v])
    float wa = 1.0f - bd->u - bd->v;
    KlyVec3 d = kly_v3_add(kly_v3_add(kly_v3_scale(DW_(bd->a), wa), kly_v3_scale(DW_(bd->b), bd->u)), kly_v3_scale(DW_(bd->c), bd->v));
    if (!frame || (bd->off.x == 0 && bd->off.y == 0 && bd->off.z == 0)) return d;
    KlyVec3 n, t1, t2;
    smooth_frame3(bk->pw[bd->a], bk->pw[bd->b], bk->pw[bd->c], bk->nw[bd->a], bk->nw[bd->b], bk->nw[bd->c], bd->u, bd->v, &n, &t1, &t2);
    KlyVec3 off0 = frame_apply(n, t1, t2, bd->off, bk->scale);
    smooth_frame3(kly_v3_add(bk->pw[bd->a], DW_(bd->a)), kly_v3_add(bk->pw[bd->b], DW_(bd->b)), kly_v3_add(bk->pw[bd->c], DW_(bd->c)),
                  DN_(bd->a), DN_(bd->b), DN_(bd->c), bd->u, bd->v, &n, &t1, &t2);
    KlyVec3 off1 = frame_apply(n, t1, t2, bd->off, bk->scale);
#undef DN_
#undef DW_
    return kly_v3_add(d, kly_v3_sub(off1, off0));
}

/* Part vertex i's bound_delta (a blended binding: the mix of its two). */
static KlyVec3 part_bound_delta(const KlyCharBaker *bk, const MorphScratch *ms, const CharPart *p, uint32_t i, bool frame) {
    KlyVec3 d = i < p->smooth.len && p->smooth.data[i] ? smooth_bound_delta(bk, ms, &p->bind.data[i], frame)
                                                       : bound_delta(bk, ms, &p->bind.data[i], &p->mscale, frame);
    if (i >= p->blend.len || !(p->blend.data[i] > 0)) return d;
    KlyVec3 d2 = bound_delta(bk, ms, &p->bind2.data[i], &p->mscale, frame);
    return kly_v3_lerp(d, d2, p->blend.data[i]);
}

/* Pose correctives of the legs pressed together (kly/char_anim.h: the
 * secondary motion drives them where the legs meet): the inner side of
 * each leg flattens, by up to LEGS_PRESS_DEPTH where it faces the other
 * leg, fading out towards the crotch, the ankle and the outer side; one
 * per region of each leg (thigh, knee, shin), hats along the leg's
 * hip-knee-ankle chain (0 the hip, 1 the knee, 2 the ankle, peaks at
 * 0.45, 1 and 1.55) that sum to the whole leg's flattening. Pose
 * correctives (KLY_CHAR_MORPH_POSE, weight 0 at rest) named
 * kly_char_legs_press_name (left leg's three, then the right's). */
#define LEGS_PRESS_DEPTH 0.006f
static float press_hat(float at, int region) {
    float t = cm_saturate((at - 0.45f) / 0.55f), k = cm_saturate((at - 1.0f) / 0.55f);
    return region == 0 ? 1.0f - t : region == 1 ? (at <= 1.0f ? t : 1.0f - k) : k;
}

static void legs_press_morph(KlyCharBaker *bk, MorphScratch *ms, uint32_t out_nv) {
    const CharBase *b = bk->b;
    float S = bk->scale;
    KlyVec3 knee[2] = { bk->jw[J_LEG_L], bk->jw[J_LEG_R] }, hip[2] = { bk->jw[J_UPLEG_L], bk->jw[J_UPLEG_R] };
    KlyVec3 ankle[2] = { bk->jw[J_FOOT_L], bk->jw[J_FOOT_R] };
    for (int leg = 0; leg < 2; ++leg)
        for (int region = 0; region < 3; ++region) {
            for (uint32_t v = 0; v < b->nv; ++v) {
                int side = bk->leg_side[v];
                if (!side || (side > 0 ? 0 : 1) != leg) continue;
                int k = leg;
                KlyVec3 p = bk->pw[v], n = bk->nw[v];
                float inner = cm_saturate(-(float)side * n.x);
                /* along the leg: from a little below the crotch to above the ankle */
                float y1 = hip[k].y - 0.05f * S;
                float along = (1.0f - cm_smoothstep(y1 - 0.08f * S, y1, p.y)) * cm_smoothstep(ankle[k].y + 0.03f * S, ankle[k].y + 0.10f * S, p.y);
                float at = p.y >= knee[k].y ? (hip[k].y - p.y) / fmaxf(hip[k].y - knee[k].y, 1e-4f * S)
                                            : 1.0f + (knee[k].y - p.y) / fmaxf(knee[k].y - ankle[k].y, 1e-4f * S);
                float w = inner * inner * along * press_hat(at, region);
                if (w < 1e-3f) continue;
                KlyVec3 d = kly_v3((float)side * LEGS_PRESS_DEPTH * S * w, 0, 0);
                for (uint32_t r = bk->gr_start[v]; r < bk->gr_start[v + 1]; ++r) {
                    uint32_t o = bk->gr_list[r];
                    if (!ms->rm[o]) kly_vec_push(&ms->marked, o);
                    ms->rm[o] = 1;
                    ms->ro[o] = d;
                }
            }
            if (!ms->marked.len) continue;
            emit_morph(bk, ms, kly_char_legs_press_name((uint32_t)(leg * 3 + region)), KLY_CHAR_MORPH_POSE, -1, 0.0f, out_nv);
            kly_vec_push(ms->otarget, UINT32_MAX);
        }
}

/* Closest point to p on segment a-b. */
static KlyVec3 seg_closest(KlyVec3 p, KlyVec3 a, KlyVec3 b) {
    KlyVec3 ab = kly_v3_sub(b, a);
    float l2 = kly_v3_len2(ab);
    float t = l2 > 0 ? cm_saturate(kly_v3_dot(kly_v3_sub(p, a), ab) / l2) : 0.0f;
    return kly_v3_add(a, kly_v3_scale(ab, t));
}

static void bend_emit(KlyCharBaker *bk, MorphScratch *ms, const uint32_t *part_first, uint32_t c);

/* A bend corrective's delta d (bind space) on template vertex v. */
static void bend_record(KlyCharBaker *bk, MorphScratch *ms, uint32_t v, KlyVec3 d) {
    ms->dw[v] = d;
    ms->in_s[v] = 1;
    kly_vec_push(&ms->sup, v);
    for (uint32_t r = bk->gr_start[v]; r < bk->gr_start[v + 1]; ++r) {
        uint32_t o = bk->gr_list[r];
        if (!ms->rm[o]) kly_vec_push(&ms->marked, o);
        ms->rm[o] = 1;
        ms->ro[o] = d;
    }
}

/* The blended turn of a vertex with share W of the turning
 * bones about hinge h by th (the blend of the rest and the turn about the
 * same hinge: the turn's half angle scaled, normalised). */
static KlyQuat bend_turn(KlyVec3 h, float W, float ch, float sh) {
    float qx = (1.0f - W) + W * ch, qy = W * sh, qn = sqrtf(qx * qx + qy * qy);
    return (KlyQuat){ h.x * qy / qn, h.y * qy / qn, h.z * qy / qn, qx / qn };
}

/* Where the skinning puts body vertex v (rest p) when the bones below a
 * joint at pj turn by q (its share W of them turning, qv their blend,
 * bend_turn): centre-of-rotation skinning, as the characters draw
 * (char_centers.c): the blended turn about the vertex's centre, the centre
 * carried by linear blending. A vertex without a centre (one bone, or a
 * base without them) turns about the joint, as dual quaternions do. */
static KlyVec3 bend_place(const KlyCharBaker *bk, uint32_t v, KlyVec3 p, KlyVec3 pj, KlyQuat q, KlyQuat qv, float W) {
    const CharBase *b = bk->b;
    if (!b->c0 || !(b->sw[v][1] > 0.0f)) return kly_v3_add(pj, kly_quat_rotate(qv, kly_v3_sub(p, pj)));
    KlyVec3 c = b->c0[v];
    for (int k = 0; k < 4; ++k)
        if (b->sw[v][k] > 0.0f) c = kly_v3_add(c, kly_v3_scale(kly_v3_sub(bk->ju[b->sj[v][k]], b->j0[b->sj[v][k]]), b->sw[v][k]));
    if (bk->posture_on) c = posture_vertex(bk, v, c, false);
    c = kly_v3_scale(c, bk->scale);
    KlyVec3 cl = kly_v3_add(c, kly_v3_scale(kly_v3_sub(kly_v3_add(pj, kly_quat_rotate(q, kly_v3_sub(c, pj))), c), W));
    return kly_v3_add(cl, kly_quat_rotate(qv, kly_v3_sub(p, c)));
}

/* The axilla's corrective (kly_char_joint_bend_name "jointBend.L.axilla"):
 * an arm raised from the side takes the skin between the chest and the
 * arm with it as a smooth web; the corrective models the armpit's hollow
 * between its two folds, the pectoral's in front and the latissimus's
 * behind, and the folds themselves as the muscles' lower borders. Made
 * with the arm raised to the side as the shoulder's corrective is (the
 * joint bent by the bend's angle about its hinge, the skin turned by its
 * arm share as the skinning blends it, bend_place): the skin under the joint,
 * between the folds, is drawn into the armpit (in along the raised skin's
 * normal, as deep on every body: its profile is scaled to be full on the
 * skin nearest its centre), most along the line between the folds and less towards them and out
 * along the arm and down the side; each fold is a rounded cord from the
 * chest wall (or the back's) to the upper arm, the skin over it pushed
 * out of the hollow (forwards and down in front, backwards and down
 * behind), fullest where the muscle leaves the chest and thinning to its
 * insertion on the arm. The chest and the back beyond the folds keep their
 * shape. The secondary motion drives it by the arm's elevation however it
 * is raised (char_axilla_weight). */
static void axilla_morph(KlyCharBaker *bk, MorphScratch *ms, uint32_t c) {
    const CharBase *b = bk->b;
    CharBend bd;
    char_bend(c, &bd);
    float S = bk->scale, R = bd.radius * S;
    KlyVec3 pj = bk->jw[bd.j], pe = bk->jw[bd.e];
    KlyVec3 h = char_bend_hinge(&bd, pj, pe);
    float sx = pj.x >= 0 ? 1.0f : -1.0f;
    const float th = bd.angle, ch = cm_cos(0.5f * th), sh = cm_sin(0.5f * th);
    const KlyQuat qf = bend_turn(h, 1.0f, ch, sh);
    /* the hollow's centre in the raised pose: under the joint, a little in */
    KlyVec3 hc = kly_v3_add(pj, kly_v3(-0.25f * R * sx, -0.95f * R, -0.05f * R));
    /* the folds (raised pose): from the chest wall (front) or the back's
     * side (behind) out to the upper arm, either side of the hollow */
    KlyVec3 fa[2], fb[2], fo[2];
    float fr[2] = { 0.30f * R, 0.34f * R }; /* the cords' half widths */
    for (int k = 0; k < 2; ++k) {
        float z = k ? -1.0f : 1.0f;
        fa[k] = kly_v3_add(pj, kly_v3(-1.25f * R * sx, -1.05f * R, (k ? 0.62f : 0.70f) * z * R));
        fb[k] = kly_v3_add(pj, kly_v3(0.75f * R * sx, -0.55f * R, 0.40f * z * R));
        fo[k] = kly_v3_norm(kly_v3(0, -0.45f, z));
    }
    kly_vec_clear(&ms->sup);
    /* the raised skin round the joint, and its normals (the hollow goes in
     * along them: drawn towards the joint the skin would mostly slide
     * along itself) */
    KlyVec3 *rp = kly_alloc(sizeof(KlyVec3) * b->nv);
    for (uint32_t v = 0; v < b->nv; ++v) {
        rp[v] = bk->pw[v];
        if (b->vfixed[v] || kly_v3_dist(bk->pw[v], pj) > 3.5f * R) continue;
        float W1 = 0;
        for (int k = 0; k < 4; ++k)
            if (b->sw[v][k] > 0 && char_joint_below(b->sj[v][k], bd.root)) W1 += b->sw[v][k];
        W1 = cm_saturate(W1);
        rp[v] = bend_place(bk, v, bk->pw[v], pj, qf, bend_turn(h, W1, ch, sh), W1);
    }
    /* the hollow's profile round its centre, at its fullest on the skin
     * nearest it (a big arm's or chest's skin lies farther from the
     * centre: the depth is the same on every body) */
#define AXILLA_G_(r_) (cm_exp(-((r_).z / (0.42f * R)) * ((r_).z / (0.42f * R))) * cm_exp(-((r_).x * (r_).x + (r_).y * (r_).y) / (0.85f * R * 0.85f * R)))
    float gmax = 0;
    for (uint32_t v = 0; v < b->nv; ++v)
        if (!b->vfixed[v] && kly_v3_dist(bk->pw[v], pj) <= 3.0f * R) gmax = fmaxf(gmax, AXILLA_G_(kly_v3_sub(rp[v], hc)));
    float gs = 1.0f / fmaxf(gmax, 0.2f);
    for (uint32_t v = 0; v < b->nv; ++v) {
        if (b->vfixed[v]) continue;
        KlyVec3 p = bk->pw[v];
        if (kly_v3_dist(p, pj) > 3.0f * R) continue;
        float W1 = 0;
        for (int k = 0; k < 4; ++k)
            if (b->sw[v][k] > 0 && char_joint_below(b->sj[v][k], bd.root)) W1 += b->sw[v][k];
        W1 = cm_saturate(W1);
        KlyQuat qv = bend_turn(h, W1, ch, sh);
        KlyVec3 pp = rp[v];
        KlyVec3 r = kly_v3_sub(pp, hc);
        /* across the hollow (front to back) narrow, between the folds;
         * round it (out along the arm, down the side) broader */
        float g = AXILLA_G_(r) * gs;
        KlyVec3 dpos = kly_v3(0, 0, 0);
        if (g >= 1e-3f) {
            KlyVec3 nrm = kly_v3(0, 0, 0);
            for (uint32_t k = b->vf_start[v]; k < b->vf_start[v + 1]; ++k) {
                const uint32_t *q = &b->quads[4 * b->vf_list[k]];
                nrm = kly_v3_add(nrm, kly_v3_cross(kly_v3_sub(rp[q[2]], rp[q[0]]), kly_v3_sub(rp[q[3]], rp[q[1]])));
            }
            float nl = kly_v3_len(nrm);
            if (nl > 1e-12f * S * S) dpos = kly_v3_scale(nrm, -0.12f * R * g / nl);
        }
        /* the folds' cords: the skin over each pushed out of the hollow by
         * a rounded profile across the cord, fuller at the chest's end */
        for (int k = 0; k < 2; ++k) {
            KlyVec3 ab = kly_v3_sub(fb[k], fa[k]);
            float t = cm_saturate(kly_v3_dot(kly_v3_sub(pp, fa[k]), ab) / kly_v3_len2(ab));
            float dc = kly_v3_dist(pp, kly_v3_add(fa[k], kly_v3_scale(ab, t))) / fr[k];
            if (dc >= 2.5f) continue;
            float along = cm_smoothstep(-0.05f, 0.15f, t) * (1.0f - 0.45f * t);
            /* ends: fading out past the chest wall and the insertion */
            float raw = kly_v3_dot(kly_v3_sub(pp, fa[k]), ab) / kly_v3_len2(ab);
            along *= 1.0f - cm_smoothstep(1.0f, 1.25f, raw);
            float bump = cm_exp(-dc * dc) * along * 0.16f * R;
            if (bump > 1e-6f * S) dpos = kly_v3_add(dpos, kly_v3_scale(fo[k], bump));
        }
        if (kly_v3_len2(dpos) < 1e-12f * S * S) continue;
        KlyVec3 d = kly_quat_rotate(kly_quat_conj(qv), dpos);
        if (kly_v3_len2(d) < 1e-12f * S * S) continue;
        bend_record(bk, ms, v, d);
    }
    kly_free(rp);
#undef AXILLA_G_
}

/* The clavicle's corrective ("jointBend.L.clavicle"): the clavicle raised
 * by the bend's angle (the shoulder rhythm overhead) turns the shoulder
 * and the arm about the joint at the sternum, and the skin between them
 * and the neck and chest, partly on each, turns part way: the dual
 * quaternions keep its distance from the joint, so the slope from the
 * neck to the shoulder and the chest under the clavicle swell (the body
 * gains volume). The corrective takes that volume back where the skin is
 * shared (the most at an even share, none on skin that turns wholly or
 * not at all), along the raised skin's normals: the raised body's volume
 * is the rest body's (to first order). */
static void clavicle_morph(KlyCharBaker *bk, MorphScratch *ms, uint32_t c) {
    const CharBase *b = bk->b;
    CharBend bd;
    char_bend(c, &bd);
    float S = bk->scale;
    KlyVec3 pj = bk->jw[bd.j], pe = bk->jw[bd.e];
    KlyVec3 h = char_bend_hinge(&bd, pj, pe);
    const float th = bd.angle, ch = cm_cos(0.5f * th), sh = cm_sin(0.5f * th);
    const KlyQuat qf = bend_turn(h, 1.0f, ch, sh);
    uint32_t i0 = bk->bend_start[c], n = bk->bend_start[c + 1] - i0;
    if (!n) return;
    KlyVec3 *pp = kly_alloc(sizeof(KlyVec3) * b->nv);
    float *g = kly_calloc(b->nv, sizeof(float));
    uint8_t *moved = kly_calloc(b->nv, 1);
    memcpy(pp, bk->pw, sizeof(KlyVec3) * b->nv);
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t v = bk->bend_v[i0 + i];
        float W1 = bk->bend_w[i0 + i];
        if (W1 <= 0) continue;
        KlyQuat qv = bend_turn(h, W1, ch, sh);
        pp[v] = bend_place(bk, v, bk->pw[v], pj, qf, qv, W1);
        moved[v] = 1;
        g[v] = 4.0f * W1 * (1.0f - W1);
    }
    /* the volume the turn added (the faces it moved, about the joint) */
    double dv = 0;
    for (uint32_t f = 0; f < b->nf; ++f) {
        const uint32_t *q = &b->quads[4 * f];
        if (!(moved[q[0]] | moved[q[1]] | moved[q[2]] | moved[q[3]])) continue;
        for (int t = 0; t < 2; ++t) {
            uint32_t i1 = q[0], i2 = q[1 + t], i3 = q[2 + t];
            KlyVec3 a0 = kly_v3_sub(bk->pw[i1], pj), a1 = kly_v3_sub(bk->pw[i2], pj), a2 = kly_v3_sub(bk->pw[i3], pj);
            KlyVec3 b0 = kly_v3_sub(pp[i1], pj), b1 = kly_v3_sub(pp[i2], pj), b2 = kly_v3_sub(pp[i3], pj);
            dv += (double)kly_v3_dot(b0, kly_v3_cross(b1, b2)) / 6.0 - (double)kly_v3_dot(a0, kly_v3_cross(a1, a2)) / 6.0;
        }
    }
    /* the shared skin's area-weighted normals (raised), and their sum */
    double ga = 0;
    KlyVec3 *nrm = kly_calloc(b->nv, sizeof(KlyVec3));
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t v = bk->bend_v[i0 + i];
        if (g[v] < 1e-3f) continue;
        KlyVec3 acc = kly_v3(0, 0, 0);
        for (uint32_t k = b->vf_start[v]; k < b->vf_start[v + 1]; ++k) {
            const uint32_t *q = &b->quads[4 * b->vf_list[k]];
            KlyVec3 cr = kly_v3_cross(kly_v3_sub(pp[q[2]], pp[q[0]]), kly_v3_sub(pp[q[3]], pp[q[1]]));
            acc = kly_v3_add(acc, kly_v3_scale(cr, 0.125f)); /* a quarter of the quad's area, along its normal */
        }
        nrm[v] = acc;
        ga += (double)g[v] * (double)kly_v3_len(acc);
    }
    if (ga > 0 && dv > 0) {
        float k = (float)(dv / ga);
        kly_vec_clear(&ms->sup);
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t v = bk->bend_v[i0 + i];
            float l = kly_v3_len(nrm[v]);
            if (g[v] < 1e-3f || l < 1e-12f) continue;
            KlyVec3 dpos = kly_v3_scale(nrm[v], -k * g[v] / l);
            KlyQuat qv = bend_turn(h, bk->bend_w[i0 + i], ch, sh);
            KlyVec3 d = kly_quat_rotate(kly_quat_conj(qv), dpos);
            if (kly_v3_len2(d) < 1e-12f * S * S) continue;
            bend_record(bk, ms, v, d);
        }
    }
    kly_free(nrm);
    kly_free(pp);
    kly_free(g);
    kly_free(moved);
}

/* The least arm share of the skin a shoulder's push moves (keep_torso). */
#define KEEP_TORSO_W 0.15f

/* A tube corrective's shape at its sample: the arc's tangent at most td
 * radii either side of the joint, the inside of the bend held at crease
 * of the arc's radius from it, the push at gain of its full size, flesh
 * pressed flat widened at most spread times (tube_spread). */
typedef struct {
    float td, crease, gain, spread;
} TubeShape;

/* A tube corrective's joint at rest and its skin (bend_v from i0, n). */
typedef struct {
    CharBend bd;
    uint32_t i0, n;
    KlyVec3 pj, pe, pa, h, dl;
    float R;
    bool arc;
    int8_t other;
    uint32_t c;
    const struct TubePre *pre; /* (a fit's: what every shape it tries shares) */
} Tube;

static uint32_t f32_bits(float f);

/* What a fit's shapes share at its bends (th_a, the sample's, and th_m,
 * halfway from the sample before): each skin vertex's skinned place and
 * blended turn there, and at th_a the push's own (its falloff, its rest
 * distance from the axis; skip: none). The same bytes as made anew. */
typedef struct TubePre {
    float th_a, th_m;
    KlyVec3 *pa, *pm;
    KlyQuat *qa, *qm;
    float *f, *r0;
    uint8_t *skip;
} TubePre;

static void tube_init(const KlyCharBaker *bk, uint32_t c, Tube *t) {
    char_bend(c, &t->bd);
    const CharBend *bd = &t->bd;
    t->i0 = bk->bend_start[c], t->n = bk->bend_start[c + 1] - t->i0;
    t->pj = bk->jw[bd->j], t->pe = bk->jw[bd->e];
    t->h = char_bend_hinge(bd, t->pj, t->pe), t->dl = kly_v3_norm(kly_v3_sub(t->pe, t->pj));
    t->pa = bd->a >= 0    ? bk->jw[bd->a]
            : bd->torso   ? kly_v3_add(t->pj, kly_v3(0, kly_v3_dist(t->pj, t->pe), 0))
            : bd->through ? kly_v3_sub(t->pj, kly_v3_scale(t->dl, kly_v3_dist(t->pj, t->pe)))
                          : t->pj;
    t->R = bd->radius * bk->scale;
    t->arc = bd->a >= 0 || bd->torso || bd->through;
    /* the hip: the other leg is not this joint's */
    t->other = bd->torso ? (t->pj.x >= 0 ? -1 : 1) : 0;
    t->pre = NULL, t->c = c;
}

/* Skin vertex k's push before its shape (tube_push): its falloff f, its
 * rest distance r0 from the limb's axis, where the bend puts it (pp) and
 * its blended turn (qv); false: it has none. */
static bool tube_push_at(const KlyCharBaker *bk, const Tube *t, uint32_t k, KlyQuat qb, float ch, float sh, float *f_out, float *r0_out,
                         KlyVec3 *pp_out, KlyQuat *qv_out) {
    const CharBend *bd = &t->bd;
    const KlyVec3 pj = t->pj, pa = t->pa, h = t->h, dl = t->dl;
    const float R = t->R;
    uint32_t i = t->i0 + k, v = bk->bend_v[i];
    if (t->other && bk->leg_side[v] == t->other) return false;
    KlyVec3 p = bk->pw[v];
    float f = 1.0f - cm_smoothstep(1.0f * R, 2.2f * R, kly_v3_dist(p, pj));
    /* the shoulder: the limb's side of the joint only */
    float limb_side = cm_smoothstep(-0.6f * R, 0.0f, kly_v3_dot(kly_v3_sub(p, pj), dl));
    if (bd->a < 0 && !bd->torso && !bd->through) f *= limb_side;
    /* the shoulder: the torso round the joint keeps its own shape
     * (pushed out from the arm's axis it would swell the armpit
     * and the chest): the push takes the arm's share of the skin */
    if (bd->keep_torso) f *= cm_smoothstep(KEEP_TORSO_W, 0.75f, bk->bend_w[i]);
    if (f <= 0) return false;
    /* the blended turn of the bent skin about the hinge */
    KlyQuat qv = bend_turn(h, bk->bend_w[i], ch, sh);
    KlyVec3 pp = bend_place(bk, v, p, pj, qb, qv, bk->bend_w[i]);
    /* rest distance from the limb's axis, the bent skin's from the bent axis */
    float r0 = kly_v3_dist(p, seg_closest(p, pj, t->pe));
    if (t->arc) r0 = fminf(r0, kly_v3_dist(p, seg_closest(p, pa, pj)));
    /* the hip: the torso's side only near the joint's axis (the
     * buttock, the groin, the flank over the joint) */
    if (bd->torso) f *= cm_lerp(1.0f - cm_smoothstep(1.4f * R, 2.2f * R, r0), 1.0f, limb_side);
    if (f <= 0) return false;
    *f_out = f, *r0_out = r0, *pp_out = pp, *qv_out = qv;
    return true;
}

static void tube_pre_init(const KlyCharBaker *bk, Tube *t, TubePre *pc, float th_a, float th_m) {
    uint32_t n = t->n ? t->n : 1;
    pc->th_a = th_a, pc->th_m = th_m;
    pc->pa = kly_alloc(sizeof(KlyVec3) * n), pc->pm = kly_alloc(sizeof(KlyVec3) * n);
    pc->qa = kly_alloc(sizeof(KlyQuat) * n), pc->qm = kly_alloc(sizeof(KlyQuat) * n);
    pc->f = kly_alloc(sizeof(float) * n), pc->r0 = kly_alloc(sizeof(float) * n);
    pc->skip = kly_alloc(n);
    const KlyVec3 pj = t->pj, h = t->h;
    KlyQuat qba = cm_quat_axis_angle(h, th_a), qbm = cm_quat_axis_angle(h, th_m);
    const float cha = cm_cos(0.5f * th_a), sha = cm_sin(0.5f * th_a), chm = cm_cos(0.5f * th_m), shm = cm_sin(0.5f * th_m);
    for (uint32_t k = 0; k < t->n; ++k) {
        uint32_t v = bk->bend_v[t->i0 + k];
        float W = bk->bend_w[t->i0 + k];
        pc->qa[k] = bend_turn(h, W, cha, sha), pc->qm[k] = bend_turn(h, W, chm, shm);
        pc->pa[k] = bend_place(bk, v, bk->pw[v], pj, qba, pc->qa[k], W);
        pc->pm[k] = bend_place(bk, v, bk->pw[v], pj, qbm, pc->qm[k], W);
        KlyVec3 pp;
        KlyQuat qv;
        pc->skip[k] = !tube_push_at(bk, t, k, qba, cha, sha, &pc->f[k], &pc->r0[k], &pp, &qv);
    }
    t->pre = pc;
}

static void tube_pre_free(TubePre *pc) {
    kly_free(pc->pa), kly_free(pc->pm), kly_free(pc->qa), kly_free(pc->qm);
    kly_free(pc->f), kly_free(pc->r0), kly_free(pc->skip);
}

/* The tube corrective bent to th in shape ts: each skin vertex's move
 * (bind pose; zero where it has none) into d[0 .. t->n). */
static void tube_push(const KlyCharBaker *bk, const Tube *t, float th, const TubeShape *ts, KlyVec3 *d) {
    const CharBend *bd = &t->bd;
    const KlyVec3 pj = t->pj, pa = t->pa, h = t->h;
    const float R = t->R;
    KlyQuat qb = cm_quat_axis_angle(h, th);
    KlyVec3 pe1 = kly_v3_add(pj, kly_quat_rotate(qb, kly_v3_sub(t->pe, pj)));
    /* the bent limb's axis: the bone above, an arc of radius rho round
     * the joint (a smoothly bent tube keeps its sections), the bent bone */
    KlyVec3 u = kly_v3_norm(kly_v3_sub(pj, pa)), w = kly_v3_norm(kly_v3_sub(pe1, pj));
    float rho = 1.15f * R, td = 0;
    KlyVec3 t1 = pj, t2 = pj, cc = pj, pn = h;
    if (t->arc) {
        KlyVec3 x = kly_v3_cross(u, w);
        td = rho * kly_v3_len(x) / (1.0f + kly_v3_dot(u, w)); /* rho tan(half the turn) */
        td = fminf(td, 0.5f * fminf(kly_v3_dist(pa, pj), kly_v3_dist(pj, pe1)));
        td = fminf(td, ts->td * R);
        rho = td * (1.0f + kly_v3_dot(u, w)) / fmaxf(kly_v3_len(x), 1e-6f);
        pn = kly_v3_norm(x);
        t1 = kly_v3_sub(pj, kly_v3_scale(u, td)), t2 = kly_v3_add(pj, kly_v3_scale(w, td));
        cc = kly_v3_add(t1, kly_v3_scale(kly_v3_norm(kly_v3_sub(w, kly_v3_scale(u, kly_v3_dot(u, w)))), rho));
    }
    /* a limb's joint: where the bent limb's two halves meet (the plane
     * bisecting the bones, through the joint), neither crosses into the
     * other (the forearm on the biceps, the calf on the thigh: the flesh
     * stops at the contact instead of passing through) */
    const bool contact = bd->a >= 0 || bd->through;
    const KlyVec3 nm = kly_v3_norm(kly_v3_add(u, w));
    const float ch = cm_cos(0.5f * th), sh = cm_sin(0.5f * th);
    const TubePre *pc = t->pre && f32_bits(th) == f32_bits(t->pre->th_a) ? t->pre : NULL;
    for (uint32_t k = 0; k < t->n; ++k) {
        uint32_t i = t->i0 + k;
        d[k] = kly_v3(0, 0, 0);
        float f, r0;
        KlyVec3 pp;
        KlyQuat qv;
        if (pc) {
            if (pc->skip[k]) continue;
            f = pc->f[k], r0 = pc->r0[k], pp = pc->pa[k], qv = pc->qa[k];
        } else if (!tube_push_at(bk, t, k, qb, ch, sh, &f, &r0, &pp, &qv))
            continue;
        KlyVec3 cp = seg_closest(pp, t->arc ? t2 : pj, pe1);
        bool on_arc = false;
        if (t->arc) {
            KlyVec3 c1 = seg_closest(pp, pa, t1);
            if (kly_v3_dist(pp, c1) < kly_v3_dist(pp, cp)) cp = c1;
            KlyVec3 q = kly_v3_sub(pp, cc);
            q = kly_v3_sub(q, kly_v3_scale(pn, kly_v3_dot(pn, q)));
            float ql = kly_v3_len(q);
            KlyVec3 e1 = kly_v3_sub(t1, cc), e2 = kly_v3_sub(t2, cc);
            if (ql > 1e-6f * bk->scale && kly_v3_dot(kly_v3_cross(e1, q), pn) >= 0 && kly_v3_dot(kly_v3_cross(q, e2), pn) >= 0) {
                KlyVec3 ca = kly_v3_add(cc, kly_v3_scale(q, rho / ql));
                if (kly_v3_dist(pp, ca) <= kly_v3_dist(pp, cp)) cp = ca, on_arc = true;
            }
        }
        float dist = kly_v3_dist(pp, cp);
        if (dist < 1e-6f * bk->scale) continue;
        /* inside the bend the skin stops short of the arc's centre (a crease) */
        float rt = r0;
        if (on_arc && kly_v3_dot(kly_v3_sub(pp, cp), kly_v3_sub(cc, cp)) > 0) rt = fminf(rt, ts->crease * rho);
        KlyVec3 dpos = kly_v3_scale(kly_v3_sub(kly_v3_add(cp, kly_v3_scale(kly_v3_sub(pp, cp), rt / dist)), pp), f * ts->gain);
        float dl2 = kly_v3_len(dpos);
        if (dl2 > 0.7f * R) dpos = kly_v3_scale(dpos, 0.7f * R / dl2);
        if (contact) {
            float sd = kly_v3_dot(kly_v3_sub(kly_v3_add(pp, dpos), pj), nm);
            if ((bk->bend_w[i] < 0.5f && sd > 0) || (bk->bend_w[i] >= 0.5f && sd < 0)) dpos = kly_v3_sub(dpos, kly_v3_scale(nm, sd));
        }
        d[k] = kly_quat_rotate(kly_quat_conj(qv), dpos);
    }
}

/* A limb joint's sections as the bends are judged (across the bend: the
 * plane bisecting the bones through the joint; either side: across each
 * bone a fifth of its length from the joint), over the body's quads near
 * the joint whose vertices lean most on the limb's bones (1: the bone
 * above, 2: the bone below; their twist bones with them). */
typedef struct {
    uint32_t *tri, nt;
    uint8_t *cls;
    uint32_t *vl, nvl; /* the triangles' vertices */
    int32_t *ri;       /* body vertex -> its index in the tube's skin (-1 none) */
    KlyVec3 *pos;      /* posed body vertices (those of vl) */
    float rest[3], reach, lu, lw;
} TubeSec;

/* Quad f's class for tube t's sections (1: the bone above's, 2: the
 * bone below's, 0: neither, or a fixed vertex's). */
static uint8_t tube_sec_class(const KlyCharBaker *bk, const Tube *t, uint32_t f) {
    const CharBase *b = bk->b;
    const uint32_t *q = &b->quads[4 * f];
    uint8_t cl = 0;
    for (int k = 0; k < 4; ++k) {
        uint32_t v = q[k];
        if (b->vfixed[v]) return 0;
        int j = bk->vdom ? (bk->vdom[v] == 0xff ? -1 : bk->vdom[v]) : vert_dom(b, v);
        /* (the forward raise's other half: the torso's side) */
        if (j == t->bd.a || (t->bd.through && j >= 0 && !char_joint_below(j, t->bd.j))) cl |= 1;
        if (j == t->bd.j) cl |= 2;
    }
    return cl;
}

/* The frame's quad lists (bk->secq) of a chain's correctives (made
 * once; its samples share their joints, so their list is the first's). */
static void tube_sec_lists(KlyCharBaker *bk, const BendChain *ch) {
    const CharBase *b = bk->b;
    for (uint32_t k = 0; k < ch->n; ++k) {
        uint32_t c = ch->c[k];
        if (bk->secq[c]) continue;
        Tube t;
        tube_init(bk, c, &t);
        int32_t from = -1;
        for (uint32_t m = 0; m < k && from < 0; ++m) {
            CharBend o;
            char_bend(ch->c[m], &o);
            if (o.a == t.bd.a && o.j == t.bd.j && o.through == t.bd.through && bk->secq[ch->c[m]]) from = (int32_t)ch->c[m];
        }
        if (from >= 0) {
            uint32_t n = bk->secn[from];
            bk->secq[c] = kly_alloc(sizeof(uint32_t) * (n ? n : 1)), bk->seccl[c] = kly_alloc(n ? n : 1);
            memcpy(bk->secq[c], bk->secq[from], sizeof(uint32_t) * n), memcpy(bk->seccl[c], bk->seccl[from], n);
            bk->secn[c] = n;
            continue;
        }
        uint32_t *q = kly_alloc(sizeof(uint32_t) * (b->nf ? b->nf : 1)), n = 0;
        uint8_t *cl = kly_alloc(b->nf ? b->nf : 1);
        for (uint32_t f = 0; f < b->nf; ++f)
            if ((cl[n] = tube_sec_class(bk, &t, f)) != 0) q[n++] = f;
        bk->secq[c] = kly_realloc(q, sizeof(uint32_t) * (n ? n : 1)), bk->seccl[c] = kly_realloc(cl, n ? n : 1);
        bk->secn[c] = n;
    }
}

static void tube_sec_init(const KlyCharBaker *bk, const Tube *t, TubeSec *sc) {
    const CharBase *b = bk->b;
    memset(sc, 0, sizeof *sc);
    sc->reach = 2.7f * t->R;
    sc->lu = kly_v3_dist(t->pa, t->pj), sc->lw = kly_v3_dist(t->pj, t->pe);
    float near = sc->reach + 0.2f * fmaxf(sc->lu, sc->lw) + 0.5f * t->R;
    /* the forward raise: the upper arm's sections a quarter and half way
     * down it, within a tenth of a metre (at 1.72 m) of their centres */
    if (t->bd.through) sc->reach = 0.1f * bk->scale, near = sc->reach + 0.5f * sc->lw + 0.5f * t->R;
    sc->ri = kly_alloc(sizeof(int32_t) * b->nv);
    memset(sc->ri, 0xff, sizeof(int32_t) * b->nv);
    for (uint32_t k = 0; k < t->n; ++k) sc->ri[bk->bend_v[t->i0 + k]] = (int32_t)k;
    sc->pos = kly_alloc(sizeof(KlyVec3) * b->nv);
    const uint32_t *list = bk->secq[t->c];
    uint32_t nq = list ? bk->secn[t->c] : b->nf;
    sc->tri = kly_alloc(sizeof(uint32_t) * 6 * (nq ? nq : 1));
    sc->cls = kly_alloc(2 * (nq ? nq : 1));
    sc->vl = kly_alloc(sizeof(uint32_t) * (b->nv ? b->nv : 1));
    uint8_t *seen = kly_calloc(b->nv ? b->nv : 1, 1);
    for (uint32_t i = 0; i < nq; ++i) {
        uint32_t f = list ? list[i] : i;
        const uint32_t *q = &b->quads[4 * f];
        uint8_t cl = list ? bk->seccl[t->c][i] : tube_sec_class(bk, t, f);
        if (!cl) continue;
        bool close = false;
        for (int k = 0; k < 4 && !close; ++k) close = kly_v3_dist(bk->pw[q[k]], t->pj) < near;
        if (!close) continue;
        for (int s = 0; s < 2; ++s) {
            uint32_t *o = &sc->tri[3 * sc->nt];
            o[0] = q[0], o[1] = q[1 + s], o[2] = q[2 + s];
            sc->cls[sc->nt++] = cl;
        }
        for (int k = 0; k < 4; ++k)
            if (!seen[q[k]]) seen[q[k]] = 1, sc->vl[sc->nvl++] = q[k];
    }
    kly_free(seen);
}

static void tube_sec_free(TubeSec *sc) {
    kly_free(sc->tri);
    kly_free(sc->cls);
    kly_free(sc->vl);
    kly_free(sc->ri);
    kly_free(sc->pos);
}

/* The section by the plane through c across a (unit), of the triangles of
 * class mask, within reach of c. */
static float tube_area(const TubeSec *sc, KlyVec3 c, KlyVec3 a, uint8_t mask) {
    double area = 0;
    for (uint32_t t = 0; t < sc->nt; ++t) {
        if (!(sc->cls[t] & mask)) continue;
        KlyVec3 p[3], x[2];
        float d[3];
        for (int k = 0; k < 3; ++k) p[k] = sc->pos[sc->tri[3 * t + k]], d[k] = kly_v3_dot(kly_v3_sub(p[k], c), a);
        int n = 0;
        for (int k = 0; k < 3 && n < 2; ++k) {
            float d0 = d[k], d1 = d[(k + 1) % 3];
            if ((d0 < 0) == (d1 < 0)) continue;
            x[n++] = kly_v3_lerp(p[k], p[(k + 1) % 3], d0 / (d0 - d1));
        }
        if (n < 2 || kly_v3_dist(x[0], c) > sc->reach || kly_v3_dist(x[1], c) > sc->reach) continue;
        KlyVec3 nf = kly_v3_cross(kly_v3_sub(p[1], p[0]), kly_v3_sub(p[2], p[0])), seg = kly_v3_sub(x[1], x[0]);
        if (kly_v3_dot(seg, kly_v3_cross(a, nf)) < 0) seg = kly_v3_neg(seg), x[0] = x[1];
        area += 0.5 * (double)kly_v3_dot(a, kly_v3_cross(kly_v3_sub(x[0], c), seg));
    }
    return (float)fabs(area);
}

/* The sections across ax (unit) at s = step * b from c (b < nb), of the
 * triangles of class mask, within reach of each one's centre: one pass,
 * each triangle at the planes between its vertices. */
static void tube_area_bins(const TubeSec *sc, KlyVec3 c, KlyVec3 ax, uint8_t mask, float step, int nb, float *out) {
    double area[32] = { 0 };
    for (uint32_t t = 0; t < sc->nt; ++t) {
        if (!(sc->cls[t] & mask)) continue;
        KlyVec3 p[3];
        float e[3], lo = 1e30f, hi = -1e30f;
        for (int k = 0; k < 3; ++k) {
            p[k] = sc->pos[sc->tri[3 * t + k]], e[k] = kly_v3_dot(kly_v3_sub(p[k], c), ax);
            lo = fminf(lo, e[k]), hi = fmaxf(hi, e[k]);
        }
        int b0 = (int)ceilf(lo / step), b1 = (int)floorf(hi / step);
        if (b0 < 0) b0 = 0;
        if (b1 > nb - 1) b1 = nb - 1;
        KlyVec3 nf = kly_v3_cross(kly_v3_sub(p[1], p[0]), kly_v3_sub(p[2], p[0]));
        for (int b = b0; b <= b1; ++b) {
            float sb = step * (float)b, d[3] = { e[0] - sb, e[1] - sb, e[2] - sb };
            KlyVec3 cb = kly_v3_add(c, kly_v3_scale(ax, sb)), x[2];
            int n = 0;
            for (int k = 0; k < 3 && n < 2; ++k) {
                float d0 = d[k], d1 = d[(k + 1) % 3];
                if ((d0 < 0) == (d1 < 0)) continue;
                x[n++] = kly_v3_lerp(p[k], p[(k + 1) % 3], d0 / (d0 - d1));
            }
            if (n < 2 || kly_v3_dist(x[0], cb) > sc->reach || kly_v3_dist(x[1], cb) > sc->reach) continue;
            KlyVec3 seg = kly_v3_sub(x[1], x[0]);
            if (kly_v3_dot(seg, kly_v3_cross(ax, nf)) < 0) seg = kly_v3_neg(seg), x[0] = x[1];
            area[b] += 0.5 * (double)kly_v3_dot(ax, kly_v3_cross(kly_v3_sub(x[0], cb), seg));
        }
    }
    for (int b = 0; b < nb; ++b) out[b] = (float)fabs(area[b]);
}

/* The sections bent to th with the correctives d1 and d2 (bind moves of
 * the tube's skin, NULL none) at weights w1 and w2, of their rest's (the
 * worst of the three's change returned). */
static void tube_pose(const KlyCharBaker *bk, const Tube *t, TubeSec *sc, float th, const KlyVec3 *d1, float w1, const KlyVec3 *d2,
                      float w2) {
    const KlyVec3 pj = t->pj, h = t->h;
    KlyQuat qb = cm_quat_axis_angle(h, th);
    const float ch = cm_cos(0.5f * th), sh = cm_sin(0.5f * th);
    const TubePre *pc = t->pre;
    const bool on_a = pc && f32_bits(th) == f32_bits(pc->th_a), on_m = pc && f32_bits(th) == f32_bits(pc->th_m);
    const KlyVec3 *pp = on_a ? pc->pa : on_m ? pc->pm : NULL;
    const KlyQuat *pq = on_a ? pc->qa : on_m ? pc->qm : NULL;
    for (uint32_t k = 0; k < sc->nvl; ++k) {
        uint32_t v = sc->vl[k];
        int32_t r = sc->ri[v];
        if (r < 0) {
            sc->pos[v] = bk->pw[v];
            continue;
        }
        KlyVec3 dd = kly_v3(0, 0, 0);
        if (d1) dd = kly_v3_add(dd, kly_v3_scale(d1[r], w1));
        if (d2) dd = kly_v3_add(dd, kly_v3_scale(d2[r], w2));
        if (pp) {
            sc->pos[v] = kly_v3_add(pp[r], kly_quat_rotate(pq[r], dd));
            continue;
        }
        float W = bk->bend_w[t->i0 + (uint32_t)r];
        KlyQuat qv = bend_turn(h, W, ch, sh);
        sc->pos[v] = kly_v3_add(bend_place(bk, v, bk->pw[v], pj, qb, qv, W), kly_quat_rotate(qv, dd));
    }
}

static float tube_sections(const KlyCharBaker *bk, const Tube *t, TubeSec *sc, float th, const KlyVec3 *d1, float w1,
                           const KlyVec3 *d2, float w2, float q[3]) {
    const KlyVec3 pj = t->pj, h = t->h;
    KlyQuat qb = cm_quat_axis_angle(h, th);
    tube_pose(bk, t, sc, th, d1, w1, d2, w2);
    KlyVec3 pe1 = kly_v3_add(pj, kly_quat_rotate(qb, kly_v3_sub(t->pe, pj)));
    KlyVec3 u = kly_v3_norm(kly_v3_sub(pj, t->pa)), w = kly_v3_norm(kly_v3_sub(pe1, pj));
    float a[3];
    if (t->bd.through) {
        /* the forward raise: the upper arm's sections at a quarter and at
         * half of it (their skin's triangles: where the chest's skin folds
         * back against the arm it takes from the quarter's) */
        a[0] = tube_area(sc, kly_v3_add(pj, kly_v3_scale(w, 0.25f * sc->lw)), w, 2);
        a[1] = tube_area(sc, kly_v3_add(pj, kly_v3_scale(w, 0.5f * sc->lw)), w, 2);
        a[2] = sc->rest[2] > 0 ? sc->rest[2] : 1.0f;
    } else {
        a[0] = tube_area(sc, pj, kly_v3_norm(kly_v3_add(u, w)), 3);
        a[1] = tube_area(sc, kly_v3_sub(pj, kly_v3_scale(u, 0.2f * sc->lu)), u, 1);
        a[2] = tube_area(sc, kly_v3_add(pj, kly_v3_scale(w, 0.2f * sc->lw)), w, 2);
    }
    float worst = 0;
    for (int k = 0; k < 3; ++k) {
        q[k] = sc->rest[k] > 0 ? a[k] / sc->rest[k] : a[k];
        worst = fmaxf(worst, fabsf(q[k] - 1.0f));
    }
    return worst;
}

/* Flesh pressed flat where the limb's halves meet spreads sideways: along
 * each half (every quarter radius out to three from the joint) the bent
 * section's area short of its rest's is made up by widening the flesh
 * along the hinge (parallel to where they meet, so it stays apart), never
 * narrowing it. d (the corrective's bind moves) gets the widening. */
#define SPREAD_BINS 13
static void tube_spread(const KlyCharBaker *bk, const Tube *t, TubeSec *sc, float th, float most, KlyVec3 *d,
                        const float rest_bins[2][SPREAD_BINS]) {
    if (most <= 1.0f) return;
    tube_pose(bk, t, sc, th, d, 1.0f, NULL, 0);
    const KlyVec3 pj = t->pj, h = t->h;
    KlyQuat qb = cm_quat_axis_angle(h, th);
    KlyVec3 pe1 = kly_v3_add(pj, kly_quat_rotate(qb, kly_v3_sub(t->pe, pj)));
    KlyVec3 ax[2] = { kly_v3_norm(kly_v3_sub(t->pa, pj)), kly_v3_norm(kly_v3_sub(pe1, pj)) };
    float k[2][SPREAD_BINS], a[SPREAD_BINS];
    for (int half = 0; half < 2; ++half) {
        tube_area_bins(sc, pj, ax[half], (uint8_t)(1 << half), 0.25f * t->R, SPREAD_BINS, a);
        for (int b = 0; b < SPREAD_BINS; ++b) {
            float r = a[b] > 0 ? rest_bins[half][b] / a[b] : 1.0f;
            /* fading out towards the last */
            k[half][b] = 1.0f + (fminf(fmaxf(r, 1.0f), most) - 1.0f) * (1.0f - cm_smoothstep(0.6f, 1.0f, (float)b / (float)(SPREAD_BINS - 1)));
        }
    }
    const float ch = cm_cos(0.5f * th), sh = cm_sin(0.5f * th);
    const TubePre *pc = t->pre && f32_bits(th) == f32_bits(t->pre->th_a) ? t->pre : NULL;
    for (uint32_t i = 0; i < t->n; ++i) {
        uint32_t v = bk->bend_v[t->i0 + i];
        float W = bk->bend_w[t->i0 + i];
        if (sc->ri[v] < 0) continue;
        KlyQuat qv = pc ? pc->qa[i] : bend_turn(h, W, ch, sh);
        KlyVec3 p = kly_v3_add(pc ? pc->pa[i] : bend_place(bk, v, bk->pw[v], pj, qb, qv, W), kly_quat_rotate(qv, d[i]));
        int half = W < 0.5f ? 0 : 1;
        /* (the forward raise's torso side is no tube: it keeps its width) */
        if (half == 0 && t->bd.through) continue;
        float sb = kly_v3_dot(kly_v3_sub(p, pj), ax[half]) / (0.25f * t->R);
        if (sb >= (float)(SPREAD_BINS - 1)) continue;
        float f = sb <= 0 ? k[half][0] : cm_lerp(k[half][(int)sb], k[half][(int)sb + 1], sb - (float)(int)sb);
        if (f <= 1.0f) continue;
        KlyVec3 dpos = kly_v3_scale(h, kly_v3_dot(kly_v3_sub(p, pj), h) * (f - 1.0f));
        d[i] = kly_v3_add(d[i], kly_quat_rotate(kly_quat_conj(qv), dpos));
    }
}

/* The rest's areas for tube_spread. */
static void tube_spread_rest(const KlyCharBaker *bk, const Tube *t, TubeSec *sc, float rest_bins[2][SPREAD_BINS]) {
    float q[3];
    float keep[3] = { sc->rest[0], sc->rest[1], sc->rest[2] };
    tube_sections(bk, t, sc, 0.0f, NULL, 0, NULL, 0, q);
    KlyVec3 ax[2] = { kly_v3_norm(kly_v3_sub(t->pa, t->pj)), t->dl };
    for (int half = 0; half < 2; ++half) tube_area_bins(sc, t->pj, ax[half], (uint8_t)(1 << half), 0.25f * t->R, SPREAD_BINS, rest_bins[half]);
    memcpy(sc->rest, keep, sizeof keep);
}

#define TUBE_SLOTS 8
/* A tube corrective's fit on one body: the joint, its sections and the
 * rest's, the sample before in the same direction (its skin the same)
 * and its corrective on that body, the halfway pose's weights, and the
 * corrective of the shape last tried (d). */
typedef struct {
    const KlyCharBaker *bk;
    Tube t;
    TubeSec sc;
    float rest_bins[2][SPREAD_BINS];
    const KlyVec3 *prev;
    bool chained;
    float mid, wp, wc;
    KlyVec3 *d;
    TubePre pre;
    /* (the bake's: shapes scored side by side, tube_fit_batch, each slot
     * with its own corrective and posed body; none: one at a time) */
    KlyJobSystem *jobs;
    uint32_t nslot;
    KlyVec3 *slot_d[TUBE_SLOTS], *slot_pos[TUBE_SLOTS];
} TubeFit;

static void tube_fit_begin(TubeFit *f, const KlyCharBaker *bk, uint32_t c, int32_t prev_c, const KlyVec3 *prev, bool fit) {
    memset(f, 0, sizeof *f);
    f->bk = bk;
    tube_init(bk, c, &f->t);
    const Tube *t = &f->t;
    CharBend pb;
    if (prev_c >= 0 && prev) {
        char_bend((uint32_t)prev_c, &pb);
        f->chained = pb.kind == CB_TUBE && pb.j == t->bd.j && pb.e == t->bd.e && pb.toward.x == t->bd.toward.x &&
                     pb.toward.y == t->bd.toward.y && pb.toward.z == t->bd.toward.z && pb.angle < t->bd.angle &&
                     bk->bend_start[prev_c + 1] - bk->bend_start[prev_c] == t->n;
    }
    float th0 = f->chained ? pb.angle : t->bd.lo;
    f->prev = f->chained ? prev : NULL;
    f->mid = 0.5f * (th0 + t->bd.angle);
    f->wp = f->chained ? char_bend_weight(&pb, f->mid) : 0.0f, f->wc = char_bend_weight(&t->bd, f->mid);
    tube_sec_init(bk, t, &f->sc);
    if (fit) {
        float q[3];
        /* the rest's areas (q: the areas themselves while rest is 0) */
        tube_sections(bk, t, &f->sc, 0.0f, NULL, 0, NULL, 0, q);
        f->sc.rest[0] = q[0], f->sc.rest[1] = q[1], f->sc.rest[2] = q[2];
    }
    tube_spread_rest(bk, t, &f->sc, f->rest_bins);
    f->d = kly_alloc(sizeof(KlyVec3) * (t->n ? t->n : 1));
    if (fit) tube_pre_init(bk, &f->t, &f->pre, t->bd.angle, f->mid);
}

/* Shape ts on the body: its corrective into f->d, and how far the
 * sections at the sample and halfway from the sample before (with its
 * corrective, as the drivers blend them) are from their rest's (the
 * section across the bend, the plane where the halves meet, may grow a
 * quarter for the sides' tenth: the halves pressed together). */
static float tube_fit_eval(TubeFit *f, const TubeShape *ts) {
    const KlyCharBaker *bk = f->bk;
    const Tube *t = &f->t;
    tube_push(bk, t, t->bd.angle, ts, f->d);
    tube_spread(bk, t, &f->sc, t->bd.angle, ts->spread, f->d, f->rest_bins);
    float q1[3], q2[3];
    tube_sections(bk, t, &f->sc, t->bd.angle, f->d, 1.0f, NULL, 0, q1);
    tube_sections(bk, t, &f->sc, f->mid, f->prev, f->wp, f->d, f->wc, q2);
    /* (past 112.5 degrees, where the halves press together, the section
     * across may grow half for the sides' quarter) */
    float e = 0, grow = t->bd.angle > 113.0f * KLY_DEG2RAD ? 0.5f : 0.4f;
    if (t->bd.through) {
        /* (the forward raise: the upper arm's two sections) */
        for (int k = 0; k < 2; ++k) {
            const float *qq = k ? q2 : q1;
            e = fmaxf(e, fmaxf(fabsf(qq[0] - 1.0f), fabsf(qq[1] - 1.0f)));
        }
        return e;
    }
    for (int k = 0; k < 2; ++k) {
        const float *qq = k ? q2 : q1;
        e = fmaxf(e, qq[0] > 1.0f ? grow * (qq[0] - 1.0f) : 1.0f - qq[0]);
        e = fmaxf(e, fmaxf(fabsf(qq[1] - 1.0f), fabsf(qq[2] - 1.0f)));
    }
    return e;
}

static void tube_fit_end(TubeFit *f, bool keep_d) {
    tube_sec_free(&f->sc);
    if (f->t.pre) tube_pre_free(&f->pre);
    f->t.pre = NULL;
    for (uint32_t s = 0; s < f->nslot; ++s) kly_free(f->slot_d[s]), kly_free(f->slot_pos[s]);
    f->nslot = 0;
    if (!keep_d) kly_free(f->d), f->d = NULL;
}

/* The fit's shapes scored side by side on the job system's threads. */
static void tube_fit_slots(TubeFit *f, KlyJobSystem *jobs) {
    if (!jobs) return;
    uint32_t n = kly_jobs_worker_count(jobs) + 1, nv = f->bk->b->nv;
    f->jobs = jobs;
    f->nslot = n < TUBE_SLOTS ? n : TUBE_SLOTS;
    for (uint32_t s = 0; s < f->nslot; ++s) {
        f->slot_d[s] = kly_alloc(sizeof(KlyVec3) * (f->t.n ? f->t.n : 1));
        f->slot_pos[s] = kly_alloc(sizeof(KlyVec3) * (nv ? nv : 1));
    }
}

typedef struct {
    const TubeFit *f;
    const TubeShape *ts;
    float *e;
    uint32_t n, nslot;
} TubeBatch;

static void tube_batch_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    const TubeBatch *j = ctx;
    KLY_UNUSED(chunk);
    for (uint32_t s = begin; s < end; ++s) {
        TubeFit w = *j->f;
        w.d = j->f->slot_d[s], w.sc.pos = j->f->slot_pos[s];
        for (uint32_t k = s; k < j->n; k += j->nslot) j->e[k] = tube_fit_eval(&w, &j->ts[k]);
    }
}

/* Shapes ts[0 .. n) scored on the body (each as tube_fit_eval scores it
 * alone: the same bytes however many slots; f->d left undefined). */
static void tube_fit_batch(TubeFit *f, const TubeShape *ts, uint32_t n, float *e) {
    if (f->nslot < 2 || n < 2) {
        for (uint32_t k = 0; k < n; ++k) e[k] = tube_fit_eval(f, &ts[k]);
        return;
    }
    TubeBatch j = { f, ts, e, n, n < f->nslot ? n : f->nslot };
    kly_job_parallel_for(f->jobs, j.nslot, 1, tube_batch_chunk, &j);
}

/* A limb tube corrective's shape when none is fitted. */
static TubeShape tube_shape_default(const CharBend *bd) {
    bool limb = bd->a >= 0 || bd->through;
    return (TubeShape){ limb ? 1.2f : 1e6f, 0.9f, 1.0f, limb ? 1.6f : 1.0f };
}

/* Bend c's shape from the base's fitted table without trying any: its
 * corners' shapes blended by the body's macro weights (the reach as its
 * inverse, an unbounded arc 0). False without a table. */
static bool tube_table_blend(const KlyCharBaker *bk, uint32_t c, TubeShape *out) {
    static const int axis[4] = { MACRO_GENDER, MACRO_AGE, MACRO_MUSCLE, MACRO_WEIGHT };
    const CharBase *b = bk->b;
    float ws = 0, sum[4] = { 0, 0, 0, 0 };
    for (uint32_t k = 0; k < b->bfit_n; ++k) {
        float w = 1.0f;
        for (int a = 0; a < 4; ++a) w *= bk->mf[axis[a]][b->bfit_corner[k][a]];
        const float *x = b->bfit[k * CHAR_BEND_COUNT + c];
        if (!(w > 0) || !(x[0] > 0)) continue;
        ws += w;
        sum[0] += w / x[0], sum[1] += w * x[1], sum[2] += w * x[2], sum[3] += w * x[3];
    }
    if (!(ws > 1e-4f)) return false;
    float inv = sum[0] / ws;
    *out = (TubeShape){ inv > 1e-6f ? 1.0f / inv : 1e6f, sum[1] / ws, sum[2] / ws, sum[3] / ws };
    return true;
}

/* Bend c's starting shape on the body from the base's fitted table:
 * of the shapes of the corners the body lies between (by its macro
 * weights) and their blend (the reach as its inverse, an unbounded arc
 * 0), the one that does best on it. False without a table (or none of
 * its corners near: a body at the baby's age takes the child's). */
static bool tube_table_start(const KlyCharBaker *bk, uint32_t c, TubeFit *f, TubeShape *out, float *out_e) {
    static const int axis[4] = { MACRO_GENDER, MACRO_AGE, MACRO_MUSCLE, MACRO_WEIGHT };
    const CharBase *b = bk->b;
    float ws = 0, sum[4] = { 0, 0, 0, 0 }, best_e = 1e30f;
    /* (a shape several corners share tried once; all scored together,
     * then taken in order) */
    const float *tried[64];
    TubeShape *ts = kly_alloc(sizeof *ts * (b->bfit_n + 1));
    float *e = kly_alloc(sizeof *e * (b->bfit_n + 1));
    uint32_t nt = 0, ns = 0;
    for (uint32_t k = 0; k < b->bfit_n; ++k) {
        float w = 1.0f;
        for (int a = 0; a < 4; ++a) w *= bk->mf[axis[a]][b->bfit_corner[k][a]];
        const float *x = b->bfit[k * CHAR_BEND_COUNT + c];
        if (!(w > 0) || !(x[0] > 0)) continue;
        ws += w;
        sum[0] += w / x[0], sum[1] += w * x[1], sum[2] += w * x[2], sum[3] += w * x[3];
        bool seen = false;
        for (uint32_t m = 0; m < nt && !seen; ++m) seen = !memcmp(tried[m], x, 4 * sizeof(float));
        if (seen) continue;
        if (nt < 64) tried[nt++] = x;
        ts[ns++] = (TubeShape){ x[0], x[1], x[2], x[3] };
    }
    if (ws > 1e-4f) {
        float inv = sum[0] / ws;
        ts[ns++] = (TubeShape){ inv > 1e-6f ? 1.0f / inv : 1e6f, sum[1] / ws, sum[2] / ws, sum[3] / ws };
    }
    tube_fit_batch(f, ts, ns, e);
    for (uint32_t k = 0; k < ns; ++k)
        if (e[k] < best_e) best_e = e[k], *out = ts[k];
    kly_free(ts);
    kly_free(e);
    if (!(ws > 1e-4f)) return false;
    if (out_e) *out_e = best_e;
    return true;
}

/* (spread, reach, crease, gain; the spread finest: a muscular arm's halves
 * press hard, and a tenth of it moves the section across by 0.04) */
static const float g_tube_choice[4][6] = { { 1.0f, 1.2f, 1.4f, 1.6f, 2.0f, 2.5f }, { 0.8f, 1.2f, 1.6f, 2.4f, 1e6f, 1e6f },
                                           { 0.9f, 0.6f, 0.3f, 0.3f, 0.3f, 0.3f }, { 1.0f, 0.7f, 0.4f, 0.4f, 0.4f, 0.4f } };
static const int g_tube_nchoice[4] = { 6, 5, 3, 3 };

/* The importer's search on one body: every spread, reach and gain
 * together (the sections trade them against each other: one at a time
 * stops short), the crease at its default, then a pass over each. */
static TubeShape tube_fit_full(TubeFit *f) {
    TubeShape best = tube_shape_default(&f->t.bd);
    float best_e = tube_fit_eval(f, &best);
    for (int a = 0; a < g_tube_nchoice[0]; ++a)
        for (int b = 0; b < g_tube_nchoice[1]; ++b)
            for (int g = 0; g < g_tube_nchoice[3]; ++g) {
                TubeShape ts = { g_tube_choice[1][b], best.crease, g_tube_choice[3][g], g_tube_choice[0][a] };
                float e = tube_fit_eval(f, &ts);
                if (e < best_e) best_e = e, best = ts;
            }
    return best;
}

static float *tube_field(TubeShape *ts, int pr) { return pr == 0 ? &ts->spread : pr == 1 ? &ts->td : pr == 2 ? &ts->crease : &ts->gain; }

/* tube_fit_search on one body, its shapes scored side by side: each
 * choice's (and each pair's) scored together from the shape it starts
 * from (the others' fields are not theirs to change), then taken in
 * order as the search takes them; one its start did not foresee (the
 * field changed under it) scored then. The same bytes. */
static TubeShape tube_fit_search_slots(TubeFit *f, TubeShape start, const float *start_e, int passes, bool pair) {
    TubeShape best = start, ts[6 * 3];
    float best_e = start_e ? *start_e : fmaxf(0.0f, tube_fit_eval(f, &best)), e[6 * 3];
    int slot[6 * 3];
    for (int pass = 0; pass < passes; ++pass)
        for (int pr = 0; pr < 4; ++pr) {
            uint32_t n = 0;
            for (int ci = 0; ci < g_tube_nchoice[pr]; ++ci) {
                slot[ci] = -1;
                if (*tube_field(&best, pr) == g_tube_choice[pr][ci] || (ci && g_tube_choice[pr][ci] == g_tube_choice[pr][ci - 1])) continue;
                ts[n] = best, *tube_field(&ts[n], pr) = g_tube_choice[pr][ci], slot[ci] = (int)n++;
            }
            tube_fit_batch(f, ts, n, e);
            for (int ci = 0; ci < g_tube_nchoice[pr]; ++ci) {
                TubeShape c = best;
                float *x = tube_field(&c, pr);
                if (*x == g_tube_choice[pr][ci] || (ci && g_tube_choice[pr][ci] == g_tube_choice[pr][ci - 1])) continue;
                *x = g_tube_choice[pr][ci];
                float ec = 0;
                if (ec < best_e) ec = fmaxf(ec, slot[ci] >= 0 ? e[slot[ci]] : tube_fit_eval(f, &c));
                if (ec < best_e) best_e = ec, best = c;
            }
        }
    for (int sa = 0; pair && sa < g_tube_nchoice[0]; ++sa)
        for (int ga = 0; ga < g_tube_nchoice[3]; ++ga) slot[sa * 3 + ga] = -1;
    uint32_t n = 0;
    for (int sa = 0; pair && sa < g_tube_nchoice[0]; ++sa)
        for (int ga = 0; ga < g_tube_nchoice[3]; ++ga) {
            if (g_tube_choice[0][sa] == best.spread || g_tube_choice[3][ga] == best.gain) continue;
            ts[n] = best, ts[n].spread = g_tube_choice[0][sa], ts[n].gain = g_tube_choice[3][ga], slot[sa * 3 + ga] = (int)n++;
        }
    tube_fit_batch(f, ts, n, e);
    for (int sa = 0; pair && sa < g_tube_nchoice[0]; ++sa)
        for (int ga = 0; ga < g_tube_nchoice[3]; ++ga) {
            TubeShape c = best;
            c.spread = g_tube_choice[0][sa], c.gain = g_tube_choice[3][ga];
            if (c.spread == best.spread || c.gain == best.gain) continue;
            float ec = 0;
            if (ec < best_e) ec = fmaxf(ec, slot[sa * 3 + ga] >= 0 ? e[slot[sa * 3 + ga]] : tube_fit_eval(f, &c));
            if (ec < best_e) best_e = ec, best = c;
        }
    tube_push(f->bk, &f->t, f->t.bd.angle, &best, f->d);
    tube_spread(f->bk, &f->t, &f->sc, f->t.bd.angle, best.spread, f->d, f->rest_bins);
    return best;
}

/* The shape that does best on the worst of the bodies: from `start`,
 * each of its choices in turn (the others as chosen so far), `passes`
 * times over; each body's d left at it. */
static TubeShape tube_fit_search(TubeFit *f, uint32_t n, TubeShape start, const float *start_e, int passes, bool pair) {
    if (n == 1 && f->nslot > 1) return tube_fit_search_slots(f, start, start_e, passes, pair);
    TubeShape best = start;
    float best_e = 0;
    if (start_e) best_e = *start_e;
    else
        for (uint32_t k = 0; k < n; ++k) best_e = fmaxf(best_e, tube_fit_eval(&f[k], &best));
    for (int pass = 0; pass < passes; ++pass)
        for (int pr = 0; pr < 4; ++pr)
            for (int ci = 0; ci < g_tube_nchoice[pr]; ++ci) {
                TubeShape ts = best;
                float *x = pr == 0 ? &ts.spread : pr == 1 ? &ts.td : pr == 2 ? &ts.crease : &ts.gain;
                /* (the one it has, and a choice listed twice, scored already) */
                if (*x == g_tube_choice[pr][ci] || (ci && g_tube_choice[pr][ci] == g_tube_choice[pr][ci - 1])) continue;
                *x = g_tube_choice[pr][ci];
                float e = 0;
                for (uint32_t k = 0; k < n && e < best_e; ++k) e = fmaxf(e, tube_fit_eval(&f[k], &ts));
                if (e < best_e) best_e = e, best = ts;
            }
    /* then the spread and the strength together (they trade against each
     * other: one at a time can stop short) */
    for (int sa = 0; pair && sa < g_tube_nchoice[0]; ++sa)
        for (int ga = 0; ga < g_tube_nchoice[3]; ++ga) {
            TubeShape ts = best;
            ts.spread = g_tube_choice[0][sa], ts.gain = g_tube_choice[3][ga];
            if (ts.spread == best.spread || ts.gain == best.gain) continue;
            float e = 0;
            for (uint32_t k = 0; k < n && e < best_e; ++k) e = fmaxf(e, tube_fit_eval(&f[k], &ts));
            if (e < best_e) best_e = e, best = ts;
        }
    /* (its corrective alone: the sections are not needed again) */
    for (uint32_t k = 0; k < n; ++k) {
        tube_push(f[k].bk, &f[k].t, f[k].t.bd.angle, &best, f[k].d);
        tube_spread(f[k].bk, &f[k].t, &f[k].sc, f[k].t.bd.angle, best.spread, f[k].d, f[k].rest_bins);
    }
    return best;
}

static void part_joint_heads(const KlyCharBaker *bk, const KlyVec3 *pw, KlyVec3 *jw, KlyVec3 *tail, bool *on);

/* The chains' frame (bk->bview): what their fits read (as the importer's
 * bodies keep it, char_bend_fit_table), the body placed as the bake places
 * it but without the ground lift. The lift moves everything alike, so a
 * change of it alone (a hip's width or a leg's length lifts the body)
 * keeps the fits of the limbs it does not reshape. */
static void bend_frame(KlyCharBaker *bk) {
    const CharBase *b = bk->b;
    uint32_t nvh = b->nv + b->nh;
    KlyCharBaker *f = bk->bview;
    if (!f) {
        f = bk->bview = kly_calloc(1, sizeof *f);
        f->b = b;
        f->pw = kly_alloc(sizeof(KlyVec3) * (nvh ? nvh : 1));
        memcpy(f->bend_start, bk->bend_start, sizeof f->bend_start);
        f->bend_v = bk->bend_v, f->bend_w = bk->bend_w, f->leg_side = bk->leg_side, f->vdom = bk->vdom;
    }
    f->no_fit = bk->no_fit;
    memcpy(f->mf, bk->mf, sizeof f->mf);
    f->scale = bk->scale;
    f->posture = bk->posture;
    memcpy(f->ju, bk->ju_ng, sizeof f->ju);
    posture_apply(f);
    for (uint32_t v = 0; v < nvh; ++v) f->pw[v] = scaled_rest(f, v, bk->pu[v]);
    for (int j = 0; j < J_COUNT; ++j) f->jw[j] = kly_v3_scale(f->ju[j], f->scale);
    part_joint_heads(bk, f->pw, f->jw, NULL, NULL);
}

/* The baker's chains: each side's elbow, knee and forward raise samples
 * (the tube correctives with a bone above, and the one whose axis goes on
 * into the torso), in order; slot side * BEND_LIMBS + limb. */
static void bend_chain_layout(KlyCharBaker *bk) {
    for (int i = 0; i < BEND_CHAINS; ++i) bk->bchain[i].n = 0;
    for (uint32_t c = 0; c < CHAR_BEND_COUNT; ++c) {
        CharBend bd;
        char_bend(c, &bd);
        if (bd.kind != CB_TUBE || (bd.a < 0 && !bd.through)) continue;
        int side = c >= CHAR_BEND_SIDE, limb = bd.through ? 2 : bd.j == J_FOREARM_L || bd.j == J_FOREARM_R ? 0 : 1;
        BendChain *ch = &bk->bchain[side * BEND_LIMBS + limb];
        if (ch->n < BEND_CHAIN_MAX) ch->c[ch->n++] = c;
    }
}

/* What a chain's correctives are made from, in its frame (bend_frame):
 * the posed body on its skin, the joints, the scale and the posture's
 * turns (when on), the table's start (the macro weights; the left's), the
 * right's the left's shapes, and whether fitted. */
static uint64_t bend_chain_key(const KlyCharBaker *bk, int i, bool quick) {
    static const int axis[4] = { MACRO_GENDER, MACRO_AGE, MACRO_MUSCLE, MACRO_WEIGHT };
    const KlyCharBaker *fb = bk->bview;
    const BendChain *ch = &bk->bchain[i];
    uint64_t h = kly_hash_combine(0x62656e64636861ull, (uint64_t)i * 2u + (quick ? 1u : 0u));
    h = kly_hash_combine(h, bk->no_fit ? 1u : 0u);
    /* the joints its skin hangs on (and the bends' own) */
    uint8_t used[J_COUNT] = { 0 };
    for (uint32_t k = 0; k < ch->n; ++k) {
        CharBend bd;
        char_bend(ch->c[k], &bd);
        if (bd.a >= 0) used[bd.a] = 1;
        used[bd.j] = used[bd.e] = 1;
    }
    /* (the forward raise moves only the skin with an arm share of at
     * least KEEP_TORSO_W, and judges its sections on the arm's quads:
     * the rest of its skin, the neck's and the chest's, is not its input) */
    CharBend b0;
    if (ch->n) char_bend(ch->c[0], &b0);
    const bool through = ch->n && b0.through;
    if (ch->n) {
        uint32_t i0 = fb->bend_start[ch->c[0]], n = fb->bend_start[ch->c[0] + 1] - i0;
        for (uint32_t j = 0; j < n; ++j) {
            if (through && fb->bend_w[i0 + j] < KEEP_TORSO_W) continue;
            for (int k = 0; k < 4; ++k)
                if (fb->b->sw[fb->bend_v[i0 + j]][k] > 0) used[fb->b->sj[fb->bend_v[i0 + j]][k]] = 1;
        }
    }
    for (int j = 0; j < J_COUNT; ++j)
        if (used[j]) {
            h = kly_hash_combine(h, kly_hash_bytes(&fb->ju[j], sizeof fb->ju[j], (uint64_t)j));
            h = kly_hash_combine(h, kly_hash_bytes(&fb->jw[j], sizeof fb->jw[j], (uint64_t)j));
        }
    h = kly_hash_combine(h, kly_hash_bytes(&fb->scale, sizeof fb->scale, h));
    h = kly_hash_combine(h, fb->posture_on ? 1u : 0u);
    if (fb->posture_on) {
        h = kly_hash_combine(h, kly_hash_bytes(fb->ppiv, sizeof fb->ppiv, h));
        h = kly_hash_combine(h, kly_hash_bytes(fb->prot, sizeof fb->prot, h));
    }
    if (i >= BEND_LIMBS)
        h = kly_hash_combine(h, kly_hash_bytes(bk->bchain[i - BEND_LIMBS].shape, sizeof bk->bchain[i - BEND_LIMBS].shape, h));
    else
        for (int a = 0; a < 4; ++a) h = kly_hash_combine(h, kly_hash_bytes(fb->mf[axis[a]], sizeof fb->mf[axis[a]], h));
    for (uint32_t k = 0; k < ch->n; ++k) {
        uint32_t i0 = fb->bend_start[ch->c[k]], n = fb->bend_start[ch->c[k] + 1] - i0;
        h = kly_hash_combine(h, n);
        if (k) continue; /* (a chain's samples share their skin) */
        for (uint32_t j = 0; j < n; ++j)
            if (!through || fb->bend_w[i0 + j] >= KEEP_TORSO_W)
                h = kly_hash_combine(h, kly_hash_bytes(&fb->pw[fb->bend_v[i0 + j]], sizeof(KlyVec3), j));
    }
    if (ch->n) {
        /* the quads its sections may cross (tube_sec_init's, before their
         * distance from the joint): the arm's for the forward raise, the
         * two bones' for a limb */
        const CharBase *b = fb->b;
        for (uint32_t f = 0; f < b->nf; ++f) {
            const uint32_t *q = &b->quads[4 * f];
            bool in = false;
            for (int k = 0; k < 4; ++k) {
                int j = fb->vdom[q[k]] == 0xff ? -1 : fb->vdom[q[k]];
                in = in || (!b->vfixed[q[k]] && (j == b0.j || (!through && j == b0.a)));
            }
            if (!in) continue;
            for (int k = 0; k < 4; ++k) h = kly_hash_combine(h, kly_hash_bytes(&fb->pw[q[k]], sizeof(KlyVec3), q[k]));
        }
    }
    return h;
}

/* A chain's correctives made (unless its cache holds them): each sample
 * fitted from the table's start chaining the sample before (the left's;
 * the right take the left's shapes), or, quick, at the table's blend. */
static void bend_chain_run(KlyCharBaker *bk, int i, bool quick) {
    BendChain *ch = &bk->bchain[i];
    /* (its sections' quads listed the first time, on its worker) */
    tube_sec_lists(bk->bview, ch);
    const KlyCharBaker *fb = bk->bview;
    /* (the right's made in full from the left's shapes once those are
     * fitted; an interactive bake keeps a fitted chain whose inputs are
     * the same: nothing for its refinement to do) */
    if (quick && i >= BEND_LIMBS && !bk->bchain[i - BEND_LIMBS].quick_made) quick = false;
    if (quick && ch->valid && !ch->quick_made && ch->key == bend_chain_key(bk, i, false)) return;
    uint64_t key = bend_chain_key(bk, i, quick);
    if (ch->valid && ch->key == key) return;
    ch->quick_made = quick;
    const KlyVec3 *prev = NULL;
    for (uint32_t k = 0; k < ch->n; ++k) {
        uint32_t c = ch->c[k];
        CharBend bd;
        char_bend(c, &bd);
        bool right = i >= BEND_LIMBS, fit = !bk->no_fit && !right && !quick;
        if (quick && bd.through) {
            /* (the forward raise between refinements: the push alone, at
             * the table's blend; its sections and spread are the
             * refinement's) */
            Tube t;
            tube_init(fb, c, &t);
            TubeShape best = tube_shape_default(&bd);
            if (right) {
                const float *x = bk->bchain[i - BEND_LIMBS].shape[k];
                best = (TubeShape){ x[0], x[1], x[2], x[3] };
            } else if (!bk->no_fit)
                tube_table_blend(fb, c, &best);
            KlyVec3 *d = kly_alloc(sizeof(KlyVec3) * (t.n ? t.n : 1));
            tube_push(fb, &t, bd.angle, &best, d);
            kly_free(ch->d[k]);
            ch->d[k] = d;
            ch->shape[k][0] = best.td, ch->shape[k][1] = best.crease, ch->shape[k][2] = best.gain, ch->shape[k][3] = best.spread;
            prev = d;
            continue;
        }
        TubeFit f;
        tube_fit_begin(&f, fb, c, k ? (int32_t)ch->c[k - 1] : -1, prev, fit);
        if (fit) tube_fit_slots(&f, bk->jobs);
        TubeShape best = tube_shape_default(&bd);
        if (right) {
            const float *x = bk->bchain[i - BEND_LIMBS].shape[k];
            best = (TubeShape){ x[0], x[1], x[2], x[3] };
        } else if (!bk->no_fit && quick) {
            tube_table_blend(fb, c, &best);
        } else if (fit) {
            TubeShape start = best;
            float start_e;
            bool tabled = tube_table_start(fb, c, &f, &start, &start_e);
            best = tube_fit_search(&f, 1, start, tabled ? &start_e : NULL, tabled ? 1 : 2, true);
        }
        if (!fit) {
            tube_push(fb, &f.t, bd.angle, &best, f.d);
            tube_spread(fb, &f.t, &f.sc, bd.angle, best.spread, f.d, f.rest_bins);
        }
        tube_fit_end(&f, true);
        kly_free(ch->d[k]);
        ch->d[k] = f.d;
        ch->shape[k][0] = best.td, ch->shape[k][1] = best.crease, ch->shape[k][2] = best.gain, ch->shape[k][3] = best.spread;
        prev = f.d;
    }
    ch->key = key, ch->valid = true;
}

typedef struct {
    KlyCharBaker *bk;
    int first;
    bool quick;
} BendChainJob;

/* The tube correctives no chain makes, at their default shapes. */
static void bend_others(KlyCharBaker *bk) {
    for (uint32_t c = 0; c < CHAR_BEND_COUNT; ++c) {
        CharBend bd;
        char_bend(c, &bd);
        bool chained = false;
        for (int i = 0; i < BEND_CHAINS && !chained; ++i)
            for (uint32_t k = 0; k < bk->bchain[i].n && !chained; ++k) chained = bk->bchain[i].c[k] == c;
        if (bd.kind != CB_TUBE || chained) continue;
        Tube t;
        tube_init(bk, c, &t);
        TubeShape best = tube_shape_default(&bd);
        if (!bk->bend_own[c]) bk->bend_own[c] = kly_alloc(sizeof(KlyVec3) * (t.n ? t.n : 1));
        tube_push(bk, &t, bd.angle, &best, bk->bend_own[c]);
    }
}

static void bend_chain_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    const BendChainJob *j = ctx;
    KLY_UNUSED(chunk);
    for (uint32_t i = begin; i < end; ++i)
        if (i == BEND_LIMBS) bend_others(j->bk);
        else bend_chain_run(j->bk, j->first + (int)i, j->quick);
}

/* The chains: the left's three on the workers (and the other tube
 * correctives beside them), then the right's (their shapes the left's). */
static void bend_chains(KlyCharBaker *bk, bool quick) {
    for (int half = 0; half < 2; ++half) {
        BendChainJob j = { bk, BEND_LIMBS * half, quick };
        kly_job_parallel_for(bk->jobs, BEND_LIMBS + (half ? 0 : 1), 1, bend_chain_chunk, &j);
    }
}

static void bend_chains_begin(KlyCharBaker *bk) {
    bend_chain_layout(bk);
    bend_frame(bk);
}

/* (the bake's: started once the body's rest, scale and joints are made,
 * while the parts, the geometry and the other morphs are; they read none
 * of what the chains write, and the chains only their frame) */
static void bend_chains_job(void *arg) {
    KlyCharBaker *bk = arg;
    bend_chains(bk, bk->bend_job_quick);
}

/* Pose correctives of the joints' bends (kly_char_joint_bend_name: the
 * elbow, knee, shoulder and hip of each side, each direction sampled at a
 * few bends; the secondary motion weights each by where the pose's bend
 * lies among its direction's samples, char_bend_weight). Each is made by
 * bending the joint to its sample: the bone below the joint (and
 * everything under it) is turned about the joint's hinge, and the skin
 * skinned as the GPU does (centre-of-rotation skinning, bend_place: a
 * vertex with share W of the turning bones turns by the angle their blend
 * gives, about its centre). The bent skin is then moved back to the
 * distance from the limb's axis it had at rest (the bent axis: the bones
 * joined by an arc round the joint, as a smoothly bent tube; inside the
 * bend the skin stops short of the arc's centre, a crease; the outside
 * stays round), within the corrective's region around the joint, and that
 * move, turned back into the bind pose, is the morph: so bends keep the
 * limb's volume. The elbow's and the knee's correctives are each fitted
 * to their sample (the arc's length, the crease's depth, the push's
 * strength and the spread chosen among a few for the sections at the
 * sample, and halfway from the sample before, blended with its
 * corrective as the drivers blend them) by the importer, one shape per
 * sample for the worst of the macro corners' bodies (char_bend_fit_table,
 * the base's BFIT), and each bake refines its own from their blend by its
 * macro weights (one pass over the choices: the shapes the sections can't
 * tell apart vary from corner to corner, so the blend alone is no fit),
 * the left limbs' only, the right taking the same; their limb's halves
 * stop where they meet. The forward raise's are fitted alike to the
 * upper arm's sections a quarter and half way down it (signed, over the
 * arm's triangles: the skin of the chest folding back against the raised
 * arm takes from them), its axis going on through the joint into the
 * chest as the tube's other half, the arm's share of the skin stopping
 * where it meets the chest's, so the sheet between them stays unfolded,
 * and the chest keeping its own shape. The hip's axis continues up from
 * the joint (the torso's side bends as the tube's other half: the groin's
 * crease, the buttock round), the torso far from it left alone, the other
 * leg too.
 * Bound parts (garments) follow their skin. Deterministic: fixed order,
 * the module's own trigonometry. */
static uint32_t chunks_begin(KlyCharBaker *bk, const MorphScratch *ms, MorphScratch *cms, uint32_t n, uint32_t out_nv);

/* Bend corrective c (into ms's arrays; its scratch clean before and after). */
static void bend_one(KlyCharBaker *bk, MorphScratch *ms, const uint32_t *part_first, uint32_t c) {
    float S = bk->scale;
    CharBend bd;
    char_bend(c, &bd);
    kly_vec_clear(&ms->sup);
    if (bd.kind != CB_TUBE) {
        if (bd.kind == CB_AXILLA) axilla_morph(bk, ms, c);
        else clavicle_morph(bk, ms, c);
        bend_emit(bk, ms, part_first, c);
        return;
    }
    Tube t;
    tube_init(bk, c, &t);
    /* (the hips and the shoulder's other raises: not fitted) */
    const KlyVec3 *d = bk->bend_own[c];
    for (int i = 0; i < BEND_CHAINS; ++i)
        for (uint32_t k = 0; k < bk->bchain[i].n; ++k)
            if (bk->bchain[i].c[k] == c) d = bk->bchain[i].d[k];
    for (uint32_t k = 0; k < t.n; ++k)
        if (kly_v3_len2(d[k]) >= 1e-12f * S * S) bend_record(bk, ms, bk->bend_v[t.i0 + k], d[k]);
    bend_emit(bk, ms, part_first, c);
}

/* The bend correctives on the workers: each made into arrays of its own
 * with a chunk's scratch (each reads the body, the chains' fits and the
 * bind index only), then appended in bend order: what making them one
 * after another into ms's arrays gives. */
typedef struct BendOut {
    MorphVec om;
    U32Vec idx, tgt;
    V3Vec pos, nrm;
} BendOut;
typedef struct BendJob {
    KlyCharBaker *bk;
    MorphScratch *cms;
    const uint32_t *part_first;
    BendOut *out;
} BendJob;
static void bend_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    BendJob *j = ctx;
    MorphScratch *x = &j->cms[chunk];
    for (uint32_t c = begin; c < end; ++c) {
        BendOut *o = &j->out[c];
        x->om = &o->om, x->oidx = &o->idx, x->opos = &o->pos, x->onrm = &o->nrm, x->otarget = &o->tgt;
        bend_one(j->bk, x, j->part_first, c);
    }
}

static void joint_bend_morphs(KlyCharBaker *bk, MorphScratch *ms, const uint32_t *part_first, uint32_t out_nv, bool quick) {
    /* the elbows, knees and forward raises (bend_chains; a bake with a
     * job system started them on a worker) */
    if (bk->bend_started) {
        kly_job_wait(bk->jobs, &bk->bend_counter);
        bk->bend_started = false;
    } else {
        bend_chains_begin(bk);
        bend_chains(bk, quick);
    }
    /* (pending: a chain at the table's blend) */
    bk->bend_quick = false;
    for (int i = 0; i < BEND_CHAINS; ++i) bk->bend_quick = bk->bend_quick || (bk->bchain[i].quick_made && !bk->no_fit);
    if (!bk->jobs) {
        for (uint32_t c = 0; c < CHAR_BEND_COUNT; ++c) bend_one(bk, ms, part_first, c);
        return;
    }
    MorphScratch cms[MORPH_CHUNKS];
    uint32_t nchunks = chunks_begin(bk, ms, cms, CHAR_BEND_COUNT, out_nv);
    BendOut out[CHAR_BEND_COUNT];
    memset(out, 0, sizeof out);
    BendJob j = { bk, cms, part_first, out };
    kly_job_parallel_for(bk->jobs, CHAR_BEND_COUNT, (CHAR_BEND_COUNT + nchunks - 1) / nchunks, bend_chunk, &j);
    for (uint32_t c = 0; c < nchunks; ++c) {
        kly_vec_free(&cms[c].sup);
        kly_vec_free(&cms[c].ring);
        kly_vec_free(&cms[c].faces);
        kly_vec_free(&cms[c].touched);
        kly_vec_free(&cms[c].marked);
        kly_vec_free(&cms[c].sort_tmp);
    }
    for (uint32_t c = 0; c < CHAR_BEND_COUNT; ++c) {
        BendOut *o = &out[c];
        uint32_t base = ms->oidx->len;
        for (uint32_t i = 0; i < o->om.len; ++i) {
            KlyCharMorph m = o->om.data[i];
            m.indices = (const uint32_t *)((uintptr_t)m.indices + base); /* (an offset until morph_fixup) */
            kly_vec_push(ms->om, m);
        }
        for (uint32_t i = 0; i < o->idx.len; ++i) {
            kly_vec_push(ms->oidx, o->idx.data[i]);
            kly_vec_push(ms->opos, o->pos.data[i]);
            kly_vec_push(ms->onrm, o->nrm.data[i]);
        }
        for (uint32_t i = 0; i < o->tgt.len; ++i) kly_vec_push(ms->otarget, o->tgt.data[i]);
        kly_vec_free(&o->om);
        kly_vec_free(&o->idx);
        kly_vec_free(&o->tgt);
        kly_vec_free(&o->pos);
        kly_vec_free(&o->nrm);
    }
}

/* A bend corrective's end: the bound parts on the skin it moved follow
 * it, and it is emitted when it moves anything. */
static void bend_emit(KlyCharBaker *bk, MorphScratch *ms, const uint32_t *part_first, uint32_t c) {
    /* bound parts on that skin follow it */
    kly_vec_clear(&ms->touched);
    for (uint32_t i = 0; i < ms->sup.len; ++i) {
        uint32_t v = ms->sup.data[i];
        for (uint32_t k = ms->bind_start[v]; k < ms->bind_start[v + 1]; ++k) {
            uint32_t o = ms->bind_list[k];
            if (ms->bmark[o]) continue;
            ms->bmark[o] = 1;
            kly_vec_push(&ms->touched, o);
        }
    }
    for (uint32_t i = 0; i < ms->touched.len; ++i) {
        uint32_t o = ms->touched.data[i];
        ms->bmark[o] = 0;
        if (o - bk->strand_v0 < bk->strand_vn) continue;
        const CharPart *bp = &bk->parts.data[ms->part_of[o]];
        KlyVec3 d = part_bound_delta(bk, ms, bp, o - part_first[ms->part_of[o]], false);
        if (d.x == 0 && d.y == 0 && d.z == 0) continue;
        if (!ms->rm[o]) kly_vec_push(&ms->marked, o);
        ms->rm[o] = 1;
        ms->ro[o] = d;
    }
    for (uint32_t i = 0; i < ms->sup.len; ++i) ms->in_s[ms->sup.data[i]] = 0, ms->dw[ms->sup.data[i]] = kly_v3(0, 0, 0);
    kly_vec_clear(&ms->sup);
    if (!ms->marked.len) return;
    emit_morph(bk, ms, kly_char_joint_bend_name(c), KLY_CHAR_MORPH_POSE, -1, 0.0f, 0);
    kly_vec_push(ms->otarget, UINT32_MAX);
}

/* ---- garments under worn clothes ----
 *
 * What is left of a garment under worn clothes (garment_uncover) is pushed
 * under every worn clothing item drawn over its region (one hiding a body
 * face the garment covers), to the garment's clearance below it
 * (attach_push_under): MakeHuman fits the item to the body alone, so near
 * its edge the garment would cross it (a T-shirt's sleeve end under a
 * suit stays under it). After the push out of the body, in the bake and in
 * its re-bake at the live weights (live_push_prepare, live_push_listed),
 * so the live shapes land where a re-bake puts the garment. */

/* The worn clothes over garment g, placed on body positions pw (nv + nh):
 * their vertices into wp, their triangles into wt. False when none is. */
static bool wear_over(const KlyCharBaker *bk, int g, const KlyVec3 *pw, Vec3Vec *wp, U32Vec *wt) {
    const CharBase *b = bk->b;
    const CharAttach *a = garment_attach(bk, g);
    kly_vec_clear(wp);
    kly_vec_clear(wt);
    if (!bk->wear_n || a->tri_face.len * 3 != a->tri.len) return false;
    uint8_t *mine = NULL;
    for (uint32_t k = 0; k < bk->wear_n; ++k) {
        const CharWear *w = bk->wcache.data[bk->wear_of[k]].w;
        if (w->desc.kind != KLY_CHAR_WEAR_CLOTHING || !w->nhide || !w->ntri) continue;
        if (!mine) {
            mine = kly_calloc(b->nf ? b->nf : 1, 1);
            for (uint32_t t = 0; t < a->tri_face.len; ++t)
                if (a->tri_face.data[t] != UINT32_MAX) mine[a->tri_face.data[t]] = 1;
        }
        bool over = false;
        for (uint32_t i = 0; i < w->nhide && !over; ++i) over = mine[w->hide[i]] != 0;
        if (!over) continue;
        uint32_t first = wp->len;
        for (uint32_t v = 0; v < w->nv; ++v) kly_vec_push(wp, attach_mhclo_eval(&w->bind[v], &w->scale, pw));
        for (uint32_t i = 0; i < 3 * w->ntri; ++i) kly_vec_push(wt, first + w->tri[i]);
    }
    kly_free(mine);
    return wt->len > 0;
}

/* Garment g's points p (n of them, bound by bind) pushed under the worn
 * clothes over it on pose ps (positions nv + nh), in place; moved marks
 * those that moved. False when no worn item is over it. */
static bool garment_under_wear(const KlyCharBaker *bk, int g, const CharPose *ps, const CharBind *bind, KlyVec3 *p, uint32_t n,
                               uint8_t *moved) {
    Vec3Vec wp = { 0 };
    U32Vec wt = { 0 };
    bool any = wear_over(bk, g, ps->p, &wp, &wt);
    if (any) {
        KlyVec3 *dir = kly_alloc(sizeof(KlyVec3) * (n ? n : 1));
        for (uint32_t i = 0; i < n; ++i) dir[i] = attach_bind_dir(ps, &bind[i]);
        float S = ps->scale;
        attach_push_under(wp.data, wt.data, wt.len / 3, p, dir, n, garment_attach(bk, g)->min_gap * S, 0.02f * S, moved);
        kly_free(dir);
    }
    kly_vec_free(&wp);
    kly_vec_free(&wt);
    return any;
}

/* Every garment in parts (part_of: per garment, its part; -1 none) pushed
 * under the worn clothes over it; the vertices that move are marked
 * (pushed, 2: the weight edits push them again, crease_repush; the morph
 * stage's creases are the body's alone). */
static void garments_under_wear(const KlyCharBaker *bk, CharPartVec *parts, const int32_t *part_of, const CharPose *ps) {
    if (!bk->wear_n) return;
    for (int g = 0; g < KLY_CHAR_GARMENT_COUNT; ++g) {
        if (part_of[g] < 0) continue;
        CharPart *part = &parts->data[part_of[g]];
        uint32_t n = part->p.len;
        if (part->bind.len != n) continue;
        uint8_t *moved = kly_alloc(n ? n : 1);
        if (garment_under_wear(bk, g, ps, part->bind.data, part->p.data, n, moved)) {
            bool any = false;
            for (uint32_t i = 0; i < n; ++i) {
                if (!moved[i]) continue;
                any = true;
                if (part->pushed.len == n) part->pushed.data[i] |= 2;
            }
            if (any) part_normals(part);
        }
        kly_free(moved);
    }
}

/* The body at the live weights (unscaled, nv + nh: the helpers too): the
 * rest body plus every live target at its weight. */
static void live_body(const KlyCharBaker *bk, const float *w, KlyVec3 *pu) {
    const CharBase *b = bk->b;
    memcpy(pu, bk->pu, sizeof(KlyVec3) * (b->nv + b->nh));
    for (uint32_t t = 0; t < bk->ntt; ++t) {
        if (!bk->live[t] || w[t] == 0.0f) continue;
        const CharTarget *tg = &b->targets[t];
        for (uint32_t i = 0; i < tg->count; ++i) {
            uint32_t v = b->t_idx.data[tg->first + i];
            pu[v] = kly_v3_add(pu[v], kly_v3_scale(b->t_d.data[tg->first + i], w[t]));
        }
    }
}

/* The landmarks at the live weights: the bake's plus every live target's
 * landmark deltas at its weight (as a re-bake at those weights places
 * them; garments over the chest read the nipples', chest_fill). */
static void live_land(const KlyCharBaker *bk, const float *w, KlyVec3 *land) {
    memcpy(land, bk->lw, sizeof(KlyVec3) * L_COUNT);
    for (uint32_t t = 0; t < bk->ntt; ++t) {
        if (!bk->live[t] || w[t] == 0.0f) continue;
        const CharTarget *tg = &bk->b->targets[t];
        for (int l = 0; l < L_COUNT; ++l)
            if (tg->dl[l].x != 0 || tg->dl[l].y != 0 || tg->dl[l].z != 0) land[l] = kly_v3_add(land[l], kly_v3_scale(land_delta(bk, l, tg->dl[l]), w[t]));
    }
}

/* The corrective's re-bake: the garments, the hair cap and facial hair
 * evaluated and pushed out on the body at the live weights (bk->lp_*; it
 * reads nothing the morph stage writes, so it runs on a job meanwhile). */
static void live_push_prepare(KlyCharBaker *bk) {
    const CharBase *b = bk->b;
    bool any = false, worn = false;
    for (uint32_t t = 0; t < bk->ntt && !any; ++t) any = bk->live[t] && bk->wl[t] != 0.0f;
    for (int a = 0; a < FOLLOW_COUNT; ++a) worn = worn || bk->follow_part[a] >= 0;
    for (uint32_t i = 0; i < bk->lp_parts.len; ++i) part_free(&bk->lp_parts.data[i]);
    kly_vec_clear(&bk->lp_parts);
    kly_vec_resize(&bk->lp_w, bk->ntt);
    memcpy(bk->lp_w.data, bk->wl, sizeof(float) * bk->ntt);
    bk->lp_any = any && worn;
    bk->lp_valid = true;
    if (!bk->lp_any) return;
    float S = bk->scale;
    /* (the helpers too: the worn clothes the garments go under are bound to them) */
    uint32_t nvh = b->nv + b->nh;
    KlyVec3 *pu = kly_alloc(sizeof(KlyVec3) * nvh), *pw = kly_alloc(sizeof(KlyVec3) * nvh), *nw = kly_alloc(sizeof(KlyVec3) * b->nv);
    live_body(bk, bk->wl, pu);
    for (uint32_t v = 0; v < nvh; ++v) {
        pw[v] = scaled_rest(bk, v, pu[v]);
    }
    char_vertex_normals(b->nv, pw, b->nf, b->quads, nw);
    KlyVec3 land[L_COUNT];
    live_land(bk, bk->wl, land);
    CharPose ps = { b, pw, nw, bk->jw, land, bk->eu * S, S, &bk->shoe_fit };
    for (int a = 0; a < FOLLOW_COUNT; ++a) {
        bk->lp_of[a] = -1;
        if (bk->follow_part[a] < 0) continue;
        bk->lp_of[a] = (int32_t)bk->lp_parts.len;
        attach_eval(follow_attach(bk, a), &ps, kly_vec_push_zero(&bk->lp_parts));
    }
    attach_push_out(&bk->lp_parts, &ps, bk->face_removed, &bk->lp_push, bk->jobs);
    garments_under_wear(bk, &bk->lp_parts, bk->lp_of, &ps);
    kly_free(pu);
    kly_free(pw);
    kly_free(nw);
}

static void live_push_job(void *arg) { live_push_prepare(arg); }

/* The listed garment vertices (garment kind, index in it) evaluated and
 * pushed out on the body at live weights w (the rest body plus every
 * live target at its weight, as live_push_prepare makes it): what a
 * re-bake at those weights gives them (each vertex's push is its own:
 * attach_push_listed searches the faces near the listed ones only). */
static void live_push_listed(KlyCharBaker *bk, const float *w, const uint32_t *garment, const uint32_t *index, uint32_t n,
                             KlyVec3 *out, KlyJobSystem *jobs) {
    const CharBase *b = bk->b;
    float S = bk->scale;
    uint32_t nvh = b->nv + b->nh;
    KlyVec3 *pu = kly_alloc(sizeof(KlyVec3) * nvh), *pw = kly_alloc(sizeof(KlyVec3) * nvh), *nw = kly_alloc(sizeof(KlyVec3) * b->nv);
    live_body(bk, w, pu);
    for (uint32_t v = 0; v < nvh; ++v) {
        pw[v] = scaled_rest(bk, v, pu[v]);
    }
    char_vertex_normals(b->nv, pw, b->nf, b->quads, nw);
    KlyVec3 land[L_COUNT];
    live_land(bk, w, land);
    CharPose ps = { b, pw, nw, bk->jw, land, bk->eu * S, S, &bk->shoe_fit };
    /* the listed vertices only, as compact parts (one per garment: what the
     * push reads, their place and binding) */
    CharPartVec parts = { 0 };
    int32_t garment_of[FOLLOW_COUNT];
    for (int g = 0; g < FOLLOW_COUNT; ++g) {
        garment_of[g] = -1;
        if (bk->follow_part[g] < 0) continue;
        garment_of[g] = (int32_t)parts.len;
        CharPart *cp = kly_vec_push_zero(&parts);
        cp->kind = PART_BOUND;
        cp->min_gap = follow_attach(bk, g)->min_gap;
        cp->material = follow_attach(bk, g)->material;
    }
    uint32_t *cpart = kly_alloc(sizeof(uint32_t) * (n ? n : 1)), *cidx = kly_alloc(sizeof(uint32_t) * (n ? n : 1));
    /* (each garment's listed vertices evaluated together: a shoe is made
     * once for all of them) */
    KlyVec3 *at = kly_alloc(sizeof(KlyVec3) * (n ? n : 1));
    {
        uint32_t *gi = kly_alloc(sizeof(uint32_t) * (n ? n : 1)), *gk = kly_alloc(sizeof(uint32_t) * (n ? n : 1));
        KlyVec3 *gp = kly_alloc(sizeof(KlyVec3) * (n ? n : 1));
        for (int g = 0; g < FOLLOW_COUNT; ++g) {
            uint32_t m = 0;
            for (uint32_t k = 0; k < n; ++k)
                if (garment[k] == (uint32_t)g) gi[m] = index[k], gk[m++] = k;
            if (!m) continue;
            attach_eval_points(follow_attach(bk, g), &ps, gi, m, gp);
            for (uint32_t i = 0; i < m; ++i) at[gk[i]] = gp[i];
        }
        kly_free(gi);
        kly_free(gk);
        kly_free(gp);
    }
    for (uint32_t k = 0; k < n; ++k) {
        uint32_t g = garment[k];
        CharPart *cp = &parts.data[garment_of[g]];
        cpart[k] = (uint32_t)garment_of[g], cidx[k] = cp->p.len;
        kly_vec_push(&cp->p, at[k]);
        kly_vec_push(&cp->bind, follow_attach(bk, (int)g)->bind.data[index[k]]);
    }
    kly_free(at);
    attach_push_listed(&parts, &ps, bk->face_removed, cpart, cidx, n, out, jobs);
    /* and under the worn clothes over their garment (each vertex's alone) */
    KlyVec3 *up = kly_alloc(sizeof(KlyVec3) * (n ? n : 1));
    CharBind *ub = kly_alloc(sizeof(CharBind) * (n ? n : 1));
    uint32_t *uk = kly_alloc(sizeof(uint32_t) * (n ? n : 1));
    for (int g = 0; bk->wear_n && g < KLY_CHAR_GARMENT_COUNT; ++g) {
        uint32_t m = 0;
        for (uint32_t k = 0; k < n; ++k)
            if (garment[k] == (uint32_t)g) up[m] = out[k], ub[m] = follow_attach(bk, g)->bind.data[index[k]], uk[m++] = k;
        if (m && garment_under_wear(bk, g, &ps, ub, up, m, NULL))
            for (uint32_t i = 0; i < m; ++i) out[uk[i]] = up[i];
    }
    kly_free(up);
    kly_free(ub);
    kly_free(uk);
    kly_free(cpart);
    kly_free(cidx);
    for (uint32_t i = 0; i < parts.len; ++i) part_free(&parts.data[i]);
    kly_vec_free(&parts);
    kly_free(pu);
    kly_free(pw);
    kly_free(nw);
}

/* Live shapes summed don't push garments out like a re-bake where they
 * meet (several growing into one crease, or one laying the garment on the
 * skin there): the garments (and the hair cap and facial hair, FOLLOW_*)
 * are evaluated and pushed out once more on the
 * body at the live weights of this bake, and the difference from the
 * summed targets becomes a corrective (KLY_CHAR_MORPH_CORRECTIVE,
 * "live_garments") on the garment vertices it moves, driven by the two
 * live shapes that move them most through a hat peaking at this bake's
 * weights: exact there (live_push_prepare made this bake's re-bake). Away
 * from them, weight edits push the crease vertices out again on the
 * displaced body (crease_repush), so the corrective only has to be right
 * at the bake's weights. */
static void live_garment_corrective(KlyCharBaker *bk, MorphScratch *ms, const uint32_t *part_first, uint32_t out_nv) {
    if (!bk->lp_valid || !bk->lp_any) return;
    float S = bk->scale;
    const CharPartVec *lparts = &bk->lp_parts;
    const int32_t *of = bk->lp_of;
    /* the summed live targets on the output vertices */
    KlyVec3 *sum = kly_calloc(out_nv ? out_nv : 1, sizeof(KlyVec3));
    for (uint32_t i = 0; i < (*ms->om).len; ++i) {
        const KlyCharMorph *m = &(*ms->om).data[i];
        if (m->kind != KLY_CHAR_MORPH_SHAPE || m->weight == 0.0f) continue;
        uint32_t first = (uint32_t)(uintptr_t)m->indices;
        for (uint32_t k = 0; k < m->count; ++k) {
            uint32_t o = (*ms->oidx).data[first + k];
            sum[o] = kly_v3_add(sum[o], kly_v3_scale((*ms->opos).data[first + k], m->weight));
        }
    }
    /* which shapes move the corrected vertices most */
    float *share = kly_calloc((*ms->om).len + 1, sizeof(float));
    uint8_t *mark = kly_calloc(out_nv ? out_nv : 1, 1);
    KlyVec3 *c0 = kly_calloc(out_nv ? out_nv : 1, sizeof(KlyVec3));
    for (int g = 0; g < FOLLOW_COUNT; ++g) {
        if (of[g] < 0) continue;
        const CharPart *p = &lparts->data[of[g]];
        uint32_t o0 = part_first[bk->follow_part[g]];
        for (uint32_t i = 0; i < p->p.len; ++i) {
            uint32_t o = o0 + i;
            KlyVec3 d = kly_v3_sub(p->p.data[i], kly_v3_add(bk->o_pos.data[o], sum[o]));
            if (kly_v3_len(d) < 5e-5f * S) continue;
            c0[o] = d;
            mark[o] = 1;
        }
    }
    for (uint32_t i = 0; i < (*ms->om).len; ++i) {
        const KlyCharMorph *m = &(*ms->om).data[i];
        if (m->kind != KLY_CHAR_MORPH_SHAPE || m->weight == 0.0f) continue;
        uint32_t first = (uint32_t)(uintptr_t)m->indices;
        for (uint32_t k = 0; k < m->count; ++k)
            if (mark[(*ms->oidx).data[first + k]]) share[i] += kly_v3_len((*ms->opos).data[first + k]) * fabsf(m->weight);
    }
    int32_t top[2] = { -1, -1 };
    for (uint32_t i = 0; i < (*ms->om).len; ++i) {
        if (!(share[i] > 0)) continue;
        if (top[0] < 0 || share[i] > share[top[0]]) top[1] = top[0], top[0] = (int32_t)i;
        else if (top[1] < 0 || share[i] > share[top[1]]) top[1] = (int32_t)i;
    }
    /* none of them moves the corrected vertices (a push that only another
     * surface's move changes): the heaviest live shapes drive it */
    for (uint32_t i = 0; top[0] < 0 && i < (*ms->om).len; ++i) {
        const KlyCharMorph *m = &(*ms->om).data[i];
        if (m->kind == KLY_CHAR_MORPH_SHAPE && m->weight != 0.0f) share[i] = fabsf(m->weight);
    }
    if (top[0] < 0)
        for (uint32_t i = 0; i < (*ms->om).len; ++i) {
            if (!(share[i] > 0)) continue;
            if (top[0] < 0 || share[i] > share[top[0]]) top[1] = top[0], top[0] = (int32_t)i;
            else if (top[1] < 0 || share[i] > share[top[1]]) top[1] = (int32_t)i;
        }
    uint32_t nd = top[0] < 0 ? 0 : top[1] >= 0 ? 2 : 1;
    for (uint32_t o = 0; nd && o < out_nv; ++o) {
        if (!mark[o]) continue;
        if (!ms->rm[o]) kly_vec_push(&ms->marked, o);
        ms->rm[o] = 1;
        ms->ro[o] = c0[o];
    }
    if (nd && ms->marked.len) {
        emit_morph(bk, ms, "live_garments", KLY_CHAR_MORPH_CORRECTIVE, -1, 0.0f, out_nv);
        KlyCharMorph *m = &kly_vec_last(ms->om);
        kly_vec_push(ms->otarget, UINT32_MAX);
        m->driver_count = nd;
        for (uint32_t k = 0; k < nd; ++k) {
            /* a hat peaking at this bake's weight (linear when that is full) */
            float w0 = cm_saturate((*ms->om).data[top[k]].weight);
            m->drivers[k] = top[k];
            m->driver_lo[k] = 0.0f;
            m->driver_peak[k] = w0 >= 0.999f ? 0.0f : w0;
            m->driver_hi[k] = w0 >= 0.999f ? 0.0f : 1.0f;
        }
    }
    kly_free(c0);
    kly_free(share);
    kly_free(mark);
    kly_free(sum);
}

/* ---- garments in creases at live weights ----
 *
 * A re-bake's push-out in a crease is discontinuous in the weights (a
 * garment vertex in the crotch flips between laid on its own skin and
 * pushed off the other thigh), so no morph (a sum of deltas times smooth
 * functions of the weights) follows it away from the bake's weights. A
 * weight-only update instead pushes the garment vertices that can sit in
 * a crease out again on the body at the new weights (on the workers, those
 * vertices only) and hands their places on as rest positions that the
 * morphs at these weights carry there (KlyCharBake.crease_rest): the
 * mesh's rest positions of those vertices are rewritten in place. It is
 * presentation only: the vertices drawn, never anything the simulation
 * reads (skeleton, colliders, strand rig, rig and collider deltas), so
 * the ticks don't depend on it. */
#define RP_RINGS 2
static void repush_build(KlyCharBaker *bk) {
    uint32_t out_nv = bk->out_nv;
    kly_vec_clear(&bk->rp_o);
    kly_vec_clear(&bk->rp_g);
    kly_vec_clear(&bk->rp_i);
    kly_vec_clear(&bk->rp_start);
    kly_vec_clear(&bk->rp_m);
    kly_vec_clear(&bk->rp_d);
    bk->rp_valid = true;
    int32_t *slot = kly_alloc(sizeof(int32_t) * (out_nv ? out_nv : 1));
    for (uint32_t o = 0; o < out_nv; ++o) slot[o] = -1;
    /* candidates: garment vertices in creases (as crease_list finds them),
     * the whole hair cap and facial hair (shells whose push follows the
     * ears, the brow and the skin under them; cheap where it doesn't act),
     * those pushed under worn clothes and those the garment corrective
     * moves */
    uint8_t *mark = kly_calloc(out_nv ? out_nv : 1, 1);
    /* (and a top's vertices over the chest, which the live shapes' sum
     * doesn't fill out as a re-bake does: chest_fill reads the body round
     * them and the nipples' landmarks, which the live shapes move) */
    CharPose ps = { bk->b, bk->pw, bk->nw, bk->jw, bk->lw, bk->eu * bk->scale, bk->scale };
    for (int g = 0; g < FOLLOW_COUNT; ++g) {
        int32_t pi = bk->follow_part[g];
        if (pi < 0) continue;
        const CharPart *p = &bk->parts.data[pi];
        if (!(p->min_gap > 0)) continue;
        const CharAttach *fa = follow_attach(bk, g);
        for (uint32_t i = 0; i < p->bind.len; ++i)
            if (g >= KLY_CHAR_GARMENT_COUNT || (p->bind.data[i].kind == 0 && p->bind.data[i].off.z != 0) ||
                (i < p->pushed.len && p->pushed.data[i]) || attach_chest_near(fa, &ps, &p->bind.data[i], 0.05f * bk->scale))
                mark[bk->part_first[pi] + i] = 1;
    }
    for (uint32_t i = 0; i < bk->o_morph.len; ++i) {
        const KlyCharMorph *m = &bk->o_morph.data[i];
        if (m->kind != KLY_CHAR_MORPH_CORRECTIVE || strncmp(m->name, "live_garments", 13) != 0) continue;
        for (uint32_t k = 0; k < m->count; ++k) mark[m->indices[k]] = 1;
    }
    /* and their neighbours on the garment, two rings (a crease the live
     * shapes deepen reaches a little further than the rest body's) */
    for (int ring = 0; ring < RP_RINGS; ++ring)
        for (int g = 0; g < FOLLOW_COUNT; ++g) {
            int32_t pi = bk->follow_part[g];
            if (pi < 0) continue;
            const CharPart *p = &bk->parts.data[pi];
            uint32_t o0 = bk->part_first[pi];
            uint8_t next = (uint8_t)(2u << ring);
            for (uint32_t t = 0; t + 2 < p->tri.len; t += 3) {
                const uint32_t *q = &p->tri.data[t];
                bool any = (mark[o0 + q[0]] | mark[o0 + q[1]] | mark[o0 + q[2]]) & (uint8_t)(next - 1);
                if (!any) continue;
                for (int c = 0; c < 3; ++c)
                    if (!mark[o0 + q[c]]) mark[o0 + q[c]] = next;
            }
        }
    for (int g = 0; g < FOLLOW_COUNT; ++g) {
        int32_t pi = bk->follow_part[g];
        if (pi < 0) continue;
        for (uint32_t i = 0; i < bk->parts.data[pi].p.len; ++i) {
            uint32_t o = bk->part_first[pi] + i;
            if (!mark[o]) continue;
            slot[o] = (int32_t)bk->rp_o.len;
            kly_vec_push(&bk->rp_o, o);
            kly_vec_push(&bk->rp_g, (uint32_t)g);
            kly_vec_push(&bk->rp_i, i);
        }
    }
    kly_free(mark);
    /* per candidate: the morphs that move it (in morph order) */
    uint32_t n = bk->rp_o.len;
    kly_vec_resize(&bk->rp_start, n + 1);
    memset(bk->rp_start.data, 0, sizeof(uint32_t) * (n + 1));
    for (uint32_t i = 0; i < bk->o_morph.len; ++i) {
        const KlyCharMorph *m = &bk->o_morph.data[i];
        for (uint32_t k = 0; k < m->count; ++k)
            if (slot[m->indices[k]] >= 0) bk->rp_start.data[slot[m->indices[k]] + 1]++;
    }
    for (uint32_t i = 0; i < n; ++i) bk->rp_start.data[i + 1] += bk->rp_start.data[i];
    kly_vec_resize(&bk->rp_m, bk->rp_start.data[n]);
    kly_vec_resize(&bk->rp_d, bk->rp_start.data[n]);
    uint32_t *fill = kly_calloc(n + 1, sizeof(uint32_t));
    for (uint32_t i = 0; i < bk->o_morph.len; ++i) {
        const KlyCharMorph *m = &bk->o_morph.data[i];
        for (uint32_t k = 0; k < m->count; ++k) {
            int32_t s = slot[m->indices[k]];
            if (s < 0) continue;
            uint32_t at = bk->rp_start.data[s] + fill[s]++;
            bk->rp_m.data[at] = i;
            bk->rp_d.data[at] = m->positions[k];
        }
    }
    kly_free(fill);
    kly_free(slot);
    kly_vec_resize(&bk->rp_rest, n);
}

/* After a weight-only update: the candidates pushed out on the body at the
 * live weights, as rest positions for the morphs at those weights. False
 * when there is nothing to push (no live shapes, no garments in creases). */
static bool crease_repush(KlyCharBaker *bk) {
    bk->out.crease_count = 0;
    bk->out.crease_indices = NULL;
    bk->out.crease_rest = NULL;
    bool worn = false;
    for (int g = 0; g < FOLLOW_COUNT; ++g) worn = worn || bk->follow_part[g] >= 0;
    if (!worn || !bk->out_nv) return false;
    if (!bk->rp_valid) repush_build(bk);
    uint32_t n = bk->rp_o.len;
    if (!n) return false;
    live_push_listed(bk, bk->wl, bk->rp_g.data, bk->rp_i.data, n, bk->rp_rest.data, bk->jobs);
    /* less the morphs at these weights (correctives from their drivers) */
    float *mw = kly_alloc(sizeof(float) * (bk->o_morph.len ? bk->o_morph.len : 1));
    for (uint32_t i = 0; i < bk->o_morph.len; ++i) mw[i] = kly_char_bake_morph_weight(&bk->out, NULL, i);
    for (uint32_t k = 0; k < n; ++k) {
        KlyVec3 p = bk->rp_rest.data[k];
        for (uint32_t e = bk->rp_start.data[k]; e < bk->rp_start.data[k + 1]; ++e) {
            float w = mw[bk->rp_m.data[e]];
            if (w != 0.0f) p = kly_v3_sub(p, kly_v3_scale(bk->rp_d.data[e], w));
        }
        bk->rp_rest.data[k] = p;
    }
    kly_free(mw);
    bk->out.crease_count = n;
    bk->out.crease_indices = bk->rp_o.data;
    bk->out.crease_rest = bk->rp_rest.data;
    return true;
}

/* ---- face live shapes across re-bakes ----
 *
 * A live shape of the face (its support on the head and neck, moving
 * only the face's landmarks and no joint) reads nothing a skeletal slider
 * of the body moves unless the head, the hair or the stature moves too.
 * Its morph reads the body around its support, the bindings and
 * pushed-out places of the bound vertices on it, the parts placed from
 * the face's landmarks and the eyes, and (moving the strand rig) its rig
 * deltas; those read the head and neck, the face's landmarks, the hair
 * colliders, the guides and the strands at rest. Two keys hold every one
 * of those inputs that isn't a body vertex: the morph's (the scale, the
 * eyeballs, the face's landmarks, the eyes' joints, the parts placed from
 * the face, the layout of the parts, the bindings' generation) and the
 * rig's (the scale, the head's joints, the face's landmarks, the hair
 * colliders, the guides, the strands). While its key is bit for bit the
 * last bake's and so are the body vertices it read (the morph: its own
 * list; the rig: the face region and the guides' roots), a shape's morph
 * (before its crease corrections, made per bake) or its rig deltas are
 * the last bake's, kept per target like the expressions'
 * (morph_cache_take); a morph that moves the strands is kept only with
 * its rig deltas. Every live target is made or taken in every update, so
 * what one keeps never misses a change (a target that isn't live drops
 * it). */
static bool face_group(uint8_t g) {
    return g == G_NECK || g == G_HEAD || g == G_NOSE || g == G_EAR_L || g == G_EAR_R || g == G_MOUTH || g == G_EYE;
}
static bool face_landmark(int l) { return l <= L_BROW || l == L_JAW_L || l == L_JAW_R; }

static bool target_can_be_live(const CharTarget *t);
static uint32_t f32_bits(float f);

/* Which live targets are the face's, and the face region's vertices. */
static void face_init(KlyCharBaker *bk) {
    const CharBase *b = bk->b;
    kly_free(bk->face_t);
    bk->face_t = kly_calloc(bk->ntt + 1, 1);
    bk->face_n = bk->ntt;
    for (uint32_t t = 0; t < bk->ntt; ++t) {
        const CharTarget *tg = &b->targets[t];
        if (!target_can_be_live(tg) || !tg->count) continue;
        bool ok = true;
        for (uint32_t i = 0; i < tg->nb && ok; ++i) {
            uint32_t v = b->t_idx.data[tg->first + i];
            ok = face_group(bk->vpart[v]) && !bk->leg_side[v];
        }
        for (int l = 0; l < L_COUNT && ok; ++l) ok = face_landmark(l) || (tg->dl[l].x == 0 && tg->dl[l].y == 0 && tg->dl[l].z == 0);
        for (int j = 0; j < J_COUNT && ok; ++j) ok = tg->dj[j].x == 0 && tg->dj[j].y == 0 && tg->dj[j].z == 0;
        bk->face_t[t] = (uint8_t)ok;
    }
    kly_vec_clear(&bk->face_v);
    for (uint32_t v = 0; v < b->nv; ++v)
        if (face_group(bk->vpart[v])) kly_vec_push(&bk->face_v, v);
}

static void key_put(KeyBytes *k, const void *p, size_t n) {
    uint32_t at = k->len;
    kly_vec_resize(k, at + (uint32_t)n);
    if (n) memcpy(k->data + at, p, n);
}

/* A key's generation: +1 when it isn't the last bake's. */
static void key_land(KeyBytes *k, KeyBytes *prev, uint32_t *gen) {
    if (k->len == prev->len && (!k->len || memcmp(k->data, prev->data, k->len) == 0)) return;
    (*gen)++;
    kly_vec_resize(prev, k->len);
    if (k->len) memcpy(prev->data, k->data, k->len);
}

/* This bake's keys (the inputs listed above), their generations and
 * whether the face region and the guides' roots stood still. */
static void face_key(KlyCharBaker *bk) {
    KeyBytes *fk = &bk->fk, *rk = &bk->rk;
    kly_vec_clear(fk);
    kly_vec_clear(rk);
    uint32_t s = f32_bits(bk->scale);
    uint32_t u[5] = { s, f32_bits(bk->eu), bk->bind_gen, bk->parts.len, bk->strand_part_first };
    key_put(fk, u, sizeof u);
    key_put(fk, &bk->jw[J_EYE_L], sizeof(KlyVec3) * 2);
    for (int l = 0; l < L_COUNT; ++l)
        if (face_landmark(l)) key_put(fk, &bk->lw[l], sizeof(KlyVec3)), key_put(rk, &bk->lw[l], sizeof(KlyVec3));
    for (uint32_t i = 0; i < bk->parts.len; ++i) {
        const CharPart *p = &bk->parts.data[i];
        uint32_t pk[4] = { p->kind, p->material, p->p.len, p->own_idx };
        key_put(fk, pk, sizeof pk);
    }
    for (uint32_t gi = 0; gi < bk->nrgen; ++gi) {
        const RigidGen *g = &bk->rgen[gi];
        uint32_t gk[7] = { g->kind, (uint32_t)(int32_t)g->limb, (uint32_t)(int32_t)g->cut, (uint32_t)g->arg, f32_bits(g->farg), g->first,
                           g->count };
        key_put(fk, gk, sizeof gk);
        if (g->kind == RG_CAP || g->kind == RG_PROSTHESIS || g->kind == RG_GENITAL) continue; /* placed from no face landmark */
        for (uint32_t k = 0; k < g->count; ++k) {
            const CharPart *p = &bk->parts.data[g->first + k];
            key_put(fk, p->p.data, sizeof(KlyVec3) * p->p.len);
            key_put(fk, p->n.data, sizeof(KlyVec3) * p->n.len);
        }
    }
    uint32_t r[7] = { s, bk->bind_gen, bk->ncol, bk->joint_count, bk->nstrand, bk->rig_ok, bk->strand_vn };
    key_put(rk, r, sizeof r);
    key_put(rk, &bk->jw[J_NECK], sizeof(KlyVec3) * (J_EYE_R - J_NECK + 1));
    for (uint32_t c = 0; c < bk->ncol; ++c)
        if (bk->o_col[c].kind == KLY_CHAR_COLLIDER_HAIR) key_put(rk, &bk->o_col[c], sizeof(KlyCharCollider));
    key_put(rk, bk->hj, sizeof(HairJoint) * (bk->joint_count - J_COUNT));
    if (bk->rig_ok) key_put(rk, bk->gp, sizeof(KlyVec3) * HAIR_PTS * bk->rig.guides.len);
    for (uint32_t k = 0; k < bk->strand_part_count; ++k) {
        const CharPart *p = &bk->parts.data[bk->strand_part_first + k];
        key_put(rk, p->p.data, sizeof(KlyVec3) * p->p.len);
        key_put(rk, p->n.data, sizeof(KlyVec3) * p->n.len);
    }
    key_land(fk, &bk->fk_prev, &bk->fk_gen);
    key_land(rk, &bk->rk_prev, &bk->rk_gen);
    bool still = !bk->mn_all;
    for (uint32_t i = 0; i < bk->face_v.len && still; ++i) still = !bk->mn_moved[bk->face_v.data[i]];
    for (uint32_t g = 0; bk->rig_ok && g < bk->rig.guides.len && still; ++g) {
        const CharBind *rt = &bk->rig.guides.data[g].root;
        still = !bk->mn_moved[rt->a] && !bk->mn_moved[rt->b] && !bk->mn_moved[rt->c];
    }
    bk->head_still = still;
}

/* ---- live shapes and the hair rig ----
 *
 * A live shape morph moves the body's vertices on the GPU, never its
 * bones, so the hair rig (guides pushed out of the body's colliders at
 * rest) and the colliders the hair simulation runs against would stay
 * those of the rest body. For each live target the bake measures them
 * again on the body displaced by the target at full weight (as its morph
 * moves the body, the legs' mid-plane contact included): the colliders
 * (body_colliders) and the strand rig with its strips (hair_rig_eval), the
 * functions a re-bake runs. The differences are the target's joint, tail
 * and collider deltas (KlyCharMorph) and its strand vertices' morph
 * deltas, so the cards' rest follows the guides the way a re-bake's do;
 * the secondary motion blends the deltas with the live weights. Each
 * target is measured on its own (any number of workers gives the same
 * bytes). */
typedef struct LiveRig {
    KlyVec3 *joints;            /* joint_count position deltas, then joint_count tail deltas */
    KlyCharCollider *colliders; /* ncol deltas */
    KlyVec3 *strand_v;          /* the strand parts' vertices' deltas (when `strands`) */
    uint32_t joint_cap, col_cap, strand_cap;
    bool any_joint, any_col, strands;
    bool taken; /* this bake's are the last one's (a face shape's, face_key) */
} LiveRig;

typedef struct LiveRigScratch {
    KlyVec3 *pos; /* the rest body, displaced by one target at a time */
    uint32_t nv;
    KlyCharCollider col[BAKE_COLLIDER_MAX];
    HairJoint hj[BAKE_JOINT_MAX - J_COUNT];
    KlyVec3 gp[BAKE_STRAND_MAX * HAIR_PTS];
    CharPart scratch; /* one strip at a time */
} LiveRigScratch;

static void live_rig_free(KlyCharBaker *bk) {
    for (uint32_t i = 0; i < bk->lrig_cap; ++i) {
        kly_free(bk->lrig[i].joints);
        kly_free(bk->lrig[i].colliders);
        kly_free(bk->lrig[i].strand_v);
    }
    kly_free(bk->lrig);
    kly_free(bk->lrig_of);
    for (uint32_t c = 0; c < bk->lrs_count; ++c) {
        LiveRigScratch *x = &bk->lrs[c];
        kly_free(x->pos);
        part_free(&x->scratch);
    }
    kly_free(bk->lrs);
}

static bool v3_zero(KlyVec3 v) { return v.x == 0 && v.y == 0 && v.z == 0; }

/* One live target (b->targets[t]) into lr. */
static void live_rig_target(KlyCharBaker *bk, LiveRigScratch *x, uint32_t t, LiveRig *lr, uint32_t strand_vn) {
    const CharBase *b = bk->b;
    const CharTarget *tg = &b->targets[t];
    float S = bk->scale;
    uint32_t nj = bk->joint_count, ncol = bk->ncol;
    MorphCache *mc = &bk->mcache[t];
    bool face = bk->face_t[t];
    lr->taken = false;
    if (face && mc->r_valid && mc->r_gen == bk->rk_gen && bk->head_still) {
        /* a face shape with nothing it reads changed: the last bake's */
        memcpy(lr->joints, mc->r_joints.data, sizeof(KlyVec3) * 2 * nj);
        memcpy(lr->colliders, mc->r_cols.data, sizeof(KlyCharCollider) * ncol);
        lr->any_joint = mc->r_any_joint, lr->any_col = mc->r_any_col, lr->strands = mc->r_strands;
        if (lr->strands) {
            if (lr->strand_cap < strand_vn || !lr->strand_v) {
                kly_free(lr->strand_v);
                lr->strand_cap = strand_vn ? strand_vn : 1;
                lr->strand_v = kly_alloc(sizeof(KlyVec3) * lr->strand_cap);
            }
            memcpy(lr->strand_v, mc->r_strand.data, sizeof(KlyVec3) * strand_vn);
        }
        lr->taken = true;
        return;
    }
    memset(lr->joints, 0, sizeof(KlyVec3) * 2 * nj);
    memset(lr->colliders, 0, sizeof(KlyCharCollider) * ncol);
    lr->any_joint = lr->any_col = lr->strands = false;
    bool head = false;
    uint32_t parts = 0; /* the body parts the target moves */
    for (uint32_t i = 0; i < tg->nb; ++i) {
        uint32_t v = b->t_idx.data[tg->first + i];
        KlyVec3 d = rest_delta(bk, v, b->t_d.data[tg->first + i]), p = kly_v3_add(bk->pw[v], d);
        x->pos[v] = p;
        head = head || bk->vpart[v] == G_HEAD;
        if (bk->vpart[v] < G_COUNT) parts |= GB(bk->vpart[v]);
    }
    KlyVec3 land[L_COUNT];
    for (int l = 0; l < L_COUNT; ++l) land[l] = kly_v3_add(bk->lw[l], land_delta(bk, l, tg->dl[l]));
    /* the head's collider also reads landmarks */
    static const int head_lm[3] = { L_HEAD_CENTER, L_EAR_L, L_BROW };
    for (int k = 0; k < 3; ++k)
        if (memcmp(&land[head_lm[k]], &bk->lw[head_lm[k]], sizeof(KlyVec3)) != 0) parts |= GB(G_HEAD);
    CharPose ps = { b, x->pos, bk->nw, bk->jw, land, bk->eu * S, S };
    /* only the colliders of the parts it moves are measured again */
    uint32_t n = body_colliders(b, &ps, &bk->bparts, parts, bk->o_col, x->col, BAKE_COLLIDER_MAX);
    bool hair_cols = false;
    for (uint32_t c = 0; c < n && c < ncol; ++c) {
        const KlyCharCollider *o = &bk->o_col[c], *m = &x->col[c];
        KlyCharCollider d = { 0, 0, kly_v3_sub(m->a, o->a), kly_v3_sub(m->b, o->b), m->ra - o->ra, m->rb - o->rb };
        if (v3_zero(d.a) && v3_zero(d.b) && d.ra == 0 && d.rb == 0) continue;
        lr->colliders[c] = d;
        lr->any_col = true;
        hair_cols = hair_cols || o->kind == KLY_CHAR_COLLIDER_HAIR;
    }
    /* the strand rig: its roots sit on the head, it rests on the hair
     * colliders and its cards face away from the head's centre; else
     * nothing it reads moved, and the strand vertices keep following their
     * roots (build_morph's bound path) */
    lr->strands = bk->rig_ok && bk->strand_part_count && (head || hair_cols || !v3_zero(tg->dl[L_HEAD_CENTER]));
    if (lr->strands) {
        if (lr->strand_cap < strand_vn || !lr->strand_v) {
            kly_free(lr->strand_v);
            lr->strand_cap = strand_vn ? strand_vn : 1;
            lr->strand_v = kly_alloc(sizeof(KlyVec3) * lr->strand_cap);
        }
        /* the guides whose roots it moves and their strips, or all of them
         * when what they rest on moves (the hair colliders, the head's
         * centre the cards face away from) */
        bool all = hair_cols || memcmp(&land[L_HEAD_CENTER], &bk->lw[L_HEAD_CENTER], sizeof(KlyVec3)) != 0;
        memcpy(x->hj, bk->hj, sizeof(HairJoint) * (nj - J_COUNT));
        hair_rig_delta(&bk->rig, &ps, x->col, n, J_COUNT, bk->pw, all, bk->gp, &bk->parts.data[bk->strand_part_first],
                       bk->strand_part_count, x->hj, x->gp, &x->scratch, lr->strand_v, strand_vn);
        for (uint32_t h = 0; h + J_COUNT < nj; ++h) {
            KlyVec3 dp = kly_v3_sub(x->hj[h].pos, bk->hj[h].pos), dt = kly_v3_sub(x->hj[h].tail, bk->hj[h].tail);
            lr->joints[J_COUNT + h] = dp;
            lr->joints[nj + J_COUNT + h] = dt;
            lr->any_joint = lr->any_joint || !v3_zero(dp) || !v3_zero(dt);
        }
    }
    /* the scratch body back at rest for the next target */
    for (uint32_t i = 0; i < tg->nb; ++i) {
        uint32_t v = b->t_idx.data[tg->first + i];
        x->pos[v] = bk->pw[v];
    }
    /* kept for the next bake (not while the stature changes: the scale
     * moves everything) */
    mc->r_valid = false;
    if (face && (bk->scale_same || !bk->baked)) {
        kly_vec_resize(&mc->r_joints, 2 * nj);
        memcpy(mc->r_joints.data, lr->joints, sizeof(KlyVec3) * 2 * nj);
        kly_vec_resize(&mc->r_cols, ncol);
        if (ncol) memcpy(mc->r_cols.data, lr->colliders, sizeof(KlyCharCollider) * ncol);
        kly_vec_resize(&mc->r_strand, lr->strands ? strand_vn : 0);
        if (lr->strands && strand_vn) memcpy(mc->r_strand.data, lr->strand_v, sizeof(KlyVec3) * strand_vn);
        mc->r_any_joint = lr->any_joint, mc->r_any_col = lr->any_col, mc->r_strands = lr->strands;
        mc->r_gen = bk->rk_gen;
        mc->r_valid = true;
    }
}

typedef struct LiveRigJob {
    KlyCharBaker *bk;
    const uint32_t *targets;
    uint32_t n, nchunks, strand_vn;
    _Atomic uint32_t next;
} LiveRigJob;

static void live_rig_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    LiveRigJob *j = ctx;
    KLY_UNUSED(begin);
    KLY_UNUSED(end);
    for (uint32_t i; (i = atomic_fetch_add(&j->next, 1)) < j->n;)
        live_rig_target(j->bk, &j->bk->lrs[chunk], j->targets[i], &j->bk->lrig[i], j->strand_vn);
}

static void live_rigs(KlyCharBaker *bk, uint32_t strand_vn);
static void live_rigs_job(void *arg) {
    KlyCharBaker *bk = arg;
    live_rigs(bk, bk->strand_vn);
}

/* Every live target's deltas (bk->lrig in target order, bk->lrig_of), on
 * the workers when there are some. strand_vn: the strand parts' vertices. */
static void live_rigs(KlyCharBaker *bk, uint32_t strand_vn) {
    const CharBase *b = bk->b;
    kly_free(bk->lrig_of);
    bk->lrig_of = kly_alloc(sizeof(int32_t) * (bk->ntt ? bk->ntt : 1));
    KlyVec(uint32_t) targets = { 0 };
    for (uint32_t t = 0; t < bk->ntt; ++t) {
        bk->lrig_of[t] = bk->live[t] ? (int32_t)targets.len : -1;
        if (bk->live[t]) kly_vec_push(&targets, t);
    }
    uint32_t n = targets.len;
    bk->lrig_count = n;
    if (!n) {
        kly_vec_free(&targets);
        return;
    }
    if (bk->lrig_cap < n) {
        bk->lrig = kly_realloc(bk->lrig, sizeof(LiveRig) * n);
        memset(bk->lrig + bk->lrig_cap, 0, sizeof(LiveRig) * (n - bk->lrig_cap));
        bk->lrig_cap = n;
    }
    for (uint32_t i = 0; i < n; ++i) {
        LiveRig *lr = &bk->lrig[i];
        if (lr->joint_cap < bk->joint_count || !lr->joints) {
            kly_free(lr->joints);
            lr->joint_cap = bk->joint_count;
            lr->joints = kly_alloc(sizeof(KlyVec3) * 2 * lr->joint_cap);
        }
        if (lr->col_cap < bk->ncol || !lr->colliders) {
            kly_free(lr->colliders);
            lr->col_cap = bk->ncol ? bk->ncol : 1;
            lr->colliders = kly_alloc(sizeof(KlyCharCollider) * lr->col_cap);
        }
    }
    uint32_t nchunks = bk->jobs ? kly_jobs_worker_count(bk->jobs) + 1 : 1;
    if (nchunks > MORPH_CHUNKS) nchunks = MORPH_CHUNKS;
    if (nchunks > n) nchunks = n;
    if (bk->lrs_count < nchunks) {
        bk->lrs = kly_realloc(bk->lrs, sizeof(LiveRigScratch) * nchunks);
        memset(bk->lrs + bk->lrs_count, 0, sizeof(LiveRigScratch) * (nchunks - bk->lrs_count));
        bk->lrs_count = nchunks;
    }
    for (uint32_t c = 0; c < nchunks; ++c) {
        LiveRigScratch *x = &bk->lrs[c];
        if (x->nv != b->nv || !x->pos) {
            kly_free(x->pos);
            x->nv = b->nv;
            x->pos = kly_alloc(sizeof(KlyVec3) * (b->nv ? b->nv : 1));
        }
        memcpy(x->pos, bk->pw, sizeof(KlyVec3) * b->nv);
    }
    LiveRigJob j = { bk, targets.data, n, nchunks, strand_vn, 0 };
    if (nchunks > 1) kly_job_parallel_for(bk->jobs, nchunks, 1, live_rig_chunk, &j);
    else live_rig_chunk(&j, 0, 1, 0);
    kly_vec_free(&targets);
}

/* The rest body's push of every crease vertex, for every target's
 * correction (on the workers when there are some). */
typedef struct CreaseRestJob {
    KlyCharBaker *bk;
    const MorphScratch *ms;
    const uint32_t *part_first;
    uint32_t n, chunks;
    CreaseDisp *cds[MORPH_CHUNKS];
} CreaseRestJob;

/* A chunk's crease scratch (0: the calling thread's). */
static CreaseDisp *chunk_cd(KlyCharBaker *bk, uint32_t c) {
    CreaseDisp **cd = c ? &bk->mchunk[c - 1].cd : &bk->s_cd;
    if (!*cd) *cd = crease_disp_create();
    return *cd;
}

static void crease_rest_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    CreaseRestJob *j = ctx;
    KLY_UNUSED(begin);
    KLY_UNUSED(end);
    KlyCharBaker *bk = j->bk;
    const MorphScratch *ms = j->ms;
    float S = bk->scale;
    CharPose ps = { bk->b, bk->pw, bk->nw, bk->jw, bk->lw, bk->eu * S, S };
    CreaseDisp *cd = j->cds[chunk];
    for (uint32_t i = chunk; i < j->n; i += j->chunks) {
        uint32_t o = ms->creases.data[i];
        const CharPart *part = &bk->parts.data[ms->part_of[o]];
        const CharBind *bd = &part->bind.data[o - j->part_first[ms->part_of[o]]];
        CreaseRest *cr = &bk->crest.data[i];
        /* the hair cap and facial hair: from where their binding puts them
         * (crease_correct); garments: from the bake's place */
        uint32_t pi = ms->part_of[o];
        bool hair = pi == (uint32_t)bk->follow_part[FOLLOW_HAIR] || pi == (uint32_t)bk->follow_part[FOLLOW_FACIAL];
        cr->u0 = hair ? attach_eval_point(part_attach(bk, pi), &ps, o - j->part_first[pi]) : bk->o_pos.data[o];
        cr->r0 = crease_push(cd, ms->cg, &ps, bd, part->min_gap * S, cr->u0, &cr->path);
    }
}

static void crease_rest(KlyCharBaker *bk, MorphScratch *ms, const uint32_t *part_first) {
    uint32_t n = ms->creases.len;
    kly_vec_resize(&bk->crest, n);
    ms->crest = bk->crest.data;
    uint32_t chunks = bk->jobs ? kly_jobs_worker_count(bk->jobs) + 1 : 1;
    if (chunks > MORPH_CHUNKS) chunks = MORPH_CHUNKS;
    if (chunks > n) chunks = n ? n : 1;
    CreaseRestJob j = { bk, ms, part_first, n, chunks, { 0 } };
    for (uint32_t c = 0; c < chunks; ++c) j.cds[c] = chunk_cd(bk, c);
    if (chunks > 1) kly_job_parallel_for(bk->jobs, chunks, 1, crease_rest_chunk, &j);
    else crease_rest_chunk(&j, 0, 1, 0);
}

/* One target: body (welded deltas -> render vertices with normal deltas),
 * bound parts by their bindings, jaw parts analytically. */
/* A target's welded deltas (dense, scaled) over its support. */
static void support_begin(KlyCharBaker *bk, MorphScratch *ms, const CharTarget *t, KlyCharMorphKind kind) {
    const CharBase *b = bk->b;
    kly_vec_clear(&ms->sup);
    for (uint32_t i = 0; i < t->nb; ++i) {
        uint32_t v = b->t_idx.data[t->first + i];
        ms->dw[v] = rest_delta(bk, v, b->t_d.data[t->first + i]);
        ms->in_s[v] = 1;
        kly_vec_push(&ms->sup, v);
    }
    /* the helpers' deltas too, for parts bound to them (not in sup: the
     * body's support) */
    ms->st = t;
    for (uint32_t i = t->nb; i < t->count; ++i) {
        uint32_t v = b->t_idx.data[t->first + i];
        ms->dw[v] = rest_delta(bk, v, b->t_d.data[t->first + i]);
        ms->in_s[v] = 1;
    }
}

/* A target's support with its helpers (which ms->sup leaves out: parts
 * bound to helpers, wear and the system eyelashes, follow them too): the
 * body's support, then the helpers it moves. */
static uint32_t support_count(const MorphScratch *ms, const CharTarget *t) { return ms->sup.len + (t ? t->count - t->nb : 0); }
static uint32_t support_vertex(const MorphScratch *ms, const CharBase *b, const CharTarget *t, uint32_t i) {
    return i < ms->sup.len ? ms->sup.data[i] : b->t_idx.data[t->first + t->nb + (i - ms->sup.len)];
}

/* The welded scratch cleared for the next target. */
static void support_end(KlyCharBaker *bk, MorphScratch *ms) {
    for (uint32_t i = 0; i < ms->sup.len; ++i) {
        ms->in_s[ms->sup.data[i]] = 0;
        ms->dw[ms->sup.data[i]] = kly_v3(0, 0, 0);
    }
    if (ms->st)
        for (uint32_t i = ms->st->nb; i < ms->st->count; ++i) {
            uint32_t v = bk->b->t_idx.data[ms->st->first + i];
            ms->in_s[v] = 0;
            ms->dw[v] = kly_v3(0, 0, 0);
        }
    ms->st = NULL;
    for (uint32_t i = 0; i < ms->ring.len; ++i) ms->in_r[ms->ring.data[i]] = 0;
    for (uint32_t i = 0; i < ms->faces.len; ++i) ms->fmark[ms->faces.data[i]] = 0;
}

static void crease_correct(KlyCharBaker *bk, MorphScratch *ms, const uint32_t *part_first);

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

/* The expression pairs' correctives found by testing every pair
 * (char_expr.c: named with a node separator; not the authored
 * combinations, '+'): small corrections of the positions where two shapes
 * would cross, with the template's normal deltas (a fraction of a
 * millimetre's move reshades a body as it does the template; made once,
 * they read nothing of the body). */
static bool pair_small(const CharTarget *t) { return t->kind == TK_CORRECTIVE && t->drv_n == 2 && strpbrk(t->name, "*&<>~^") != NULL; }

/* An expression or corrective (not the jaw's, which move the mouth's
 * parts) through its plan: the ring's body vertices take their delta (the
 * support's) and normal delta, the bound part vertices bound to the
 * support theirs through their binding (bound_delta, kept when not zero),
 * in output order. The same bytes as the general path below (which marks
 * exactly these, ascending), without its marking and sorting: the plan
 * stays while the bind index does, so a re-bake only evaluates the
 * deltas. Pair correctives carry the template's normal deltas (pair_small). */
static void plan_morph(KlyCharBaker *bk, MorphScratch *ms, const CharTarget *t, const uint32_t *part_first, KlyCharMorphKind kind,
                       float weight) {
    const CharBase *b = bk->b;
    MorphCache *mc = &bk->mcache[ms->tindex];
    bool small = pair_small(t);
    if (small && mc->splan_valid && mc->splan_key == ms->bind_key && !mc->sbound) {
        /* a pair corrective that moves no bound part: its template deltas
         * scaled and its template normal deltas, through its own plan (no
         * welded scratch: the same bytes as the general path) */
        uint32_t first = ms->oidx->len, n = mc->splan_o.len;
        kly_vec_resize(ms->oidx, first + n);
        kly_vec_resize(ms->opos, first + n);
        kly_vec_resize(ms->onrm, first + n);
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t src = mc->splan_src.data[i];
            ms->oidx->data[first + i] = mc->splan_o.data[i];
            ms->opos->data[first + i] =
                src != UINT32_MAX ? rest_delta(bk, b->t_idx.data[t->first + src], b->t_d.data[t->first + src]) : kly_v3(0, 0, 0);
            ms->onrm->data[first + i] = mc->splan_dn.data[i];
        }
        KlyCharMorph m = { 0 };
        m.name = t->name;
        m.kind = kind;
        m.param = -1;
        m.weight = weight;
        m.count = n;
        m.indices = (const uint32_t *)(uintptr_t)first; /* fixed up once the arrays stop growing */
        kly_vec_push(ms->om, m);
        return;
    }
    support_begin(bk, ms, t, kind);
    kly_vec_clear(&ms->faces);
    kly_vec_clear(&ms->ring);
    if (small) {
        for (uint32_t i = 0; i < mc->ring.len; ++i) {
            uint32_t v = mc->ring.data[i];
            ms->in_r[v] = 1;
            kly_vec_push(&ms->ring, v);
            ms->dn[v] = mc->dn.data[i];
        }
    } else {
        /* normal deltas of this body, as build_morph makes them */
        bool stale = !mc->dnb_valid || bk->mt_all || mc->dnb_mgen > bk->mt_base_gen;
        for (uint32_t i = 0; i < mc->ring2.len && !stale; ++i) stale = bk->mt_moved[mc->ring2.data[i]];
        if (stale) {
            for (uint32_t i = 0; i < mc->rfaces.len; ++i) {
                uint32_t f = mc->rfaces.data[i];
                const uint32_t *q = &b->quads[4 * f];
                KlyVec3 p[4];
                if (!(ms->in_s[q[0]] | ms->in_s[q[1]] | ms->in_s[q[2]] | ms->in_s[q[3]])) {
                    ms->fcross[f] = bk->fx[f]; /* a face the shape doesn't move: the body's own */
                    continue;
                }
                for (int c = 0; c < 4; ++c) p[c] = ms->in_s[q[c]] ? kly_v3_add(bk->pw[q[c]], ms->dw[q[c]]) : bk->pw[q[c]];
                ms->fcross[f] = kly_v3_cross(kly_v3_sub(p[2], p[0]), kly_v3_sub(p[3], p[1]));
            }
            kly_vec_resize(&mc->dnb, mc->ring.len);
            for (uint32_t i = 0; i < mc->ring.len; ++i) {
                uint32_t v = mc->ring.data[i];
                KlyVec3 acc = kly_v3(0, 0, 0);
                for (uint32_t k = b->vf_start[v]; k < b->vf_start[v + 1]; ++k) acc = kly_v3_add(acc, ms->fcross[b->vf_list[k]]);
                mc->dnb.data[i] = kly_v3_sub(kly_v3_norm(acc), bk->nw[v]);
            }
            mc->dnb_valid = true, mc->dnb_mgen = bk->mt_gen;
        }
        /* the ring's normal deltas where bindings read them */
        for (uint32_t i = 0; i < mc->ring.len; ++i) {
            uint32_t v = mc->ring.data[i];
            ms->in_r[v] = 1;
            kly_vec_push(&ms->ring, v);
            ms->dn[v] = mc->dnb.data[i];
        }
    }
    if (!mc->plan_valid || mc->plan_key != ms->bind_key) {
        KlyVec(uint64_t) keys = { 0 };
        uint32_t nring = mc->ring.len;
        for (uint32_t i = 0; i < nring; ++i) {
            uint32_t v = mc->ring.data[i];
            for (uint32_t k = bk->gr_start[v]; k < bk->gr_start[v + 1]; ++k) kly_vec_push(&keys, ((uint64_t)bk->gr_list[k] << 32) | i);
        }
        for (uint32_t i = 0, ns = support_count(ms, t); i < ns; ++i) {
            uint32_t v = support_vertex(ms, b, t, i);
            for (uint32_t k = ms->bind_start[v]; k < ms->bind_start[v + 1]; ++k) {
                uint32_t o = ms->bind_list[k];
                if (ms->bmark[o]) continue;
                ms->bmark[o] = 1;
                kly_vec_push(&keys, ((uint64_t)o << 32) | UINT32_MAX);
            }
        }
        if (keys.len > 1) qsort(keys.data, keys.len, sizeof(uint64_t), cmp_u64);
        kly_vec_resize(&mc->plan_o, keys.len);
        kly_vec_resize(&mc->plan_v, keys.len);
        for (uint32_t i = 0; i < keys.len; ++i) {
            mc->plan_o.data[i] = (uint32_t)(keys.data[i] >> 32);
            mc->plan_v.data[i] = (uint32_t)keys.data[i]; /* ring index, or UINT32_MAX */
            if (mc->plan_v.data[i] == UINT32_MAX) ms->bmark[mc->plan_o.data[i]] = 0;
        }
        kly_vec_free(&keys);
        mc->plan_key = ms->bind_key;
        mc->plan_valid = true;
    }
    uint32_t first = ms->oidx->len, n = mc->plan_o.len, k = 0;
    kly_vec_resize(ms->oidx, first + n);
    kly_vec_resize(ms->opos, first + n);
    kly_vec_resize(ms->onrm, first + n);
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t o = mc->plan_o.data[i], ri = mc->plan_v.data[i];
        KlyVec3 d, dn = kly_v3(0, 0, 0);
        if (ri != UINT32_MAX) {
            uint32_t v = mc->ring.data[ri];
            d = ms->in_s[v] ? ms->dw[v] : kly_v3(0, 0, 0);
            dn = ms->dn[v];
            /* a pair corrective's ring beyond its support: where the
             * shading turns by less than three thousandths (a sixth of a
             * degree), nothing */
            if (small && !ms->in_s[v] && kly_v3_len2(dn) < 9e-6f) continue;
        } else {
            const CharPart *bp = &bk->parts.data[ms->part_of[o]];
            d = part_bound_delta(bk, ms, bp, o - part_first[ms->part_of[o]], bp->kind == PART_BOUND);
            if (d.x == 0 && d.y == 0 && d.z == 0) continue;
        }
        ms->oidx->data[first + k] = o;
        ms->opos->data[first + k] = d;
        ms->onrm->data[first + k] = dn;
        k++;
    }
    kly_vec_resize(ms->oidx, first + k);
    kly_vec_resize(ms->opos, first + k);
    kly_vec_resize(ms->onrm, first + k);
    if (small) {
        /* the fast plan for the next bakes of this bind index */
        bool bound = false;
        for (uint32_t i = 0; i < n && !bound; ++i) bound = mc->plan_v.data[i] == UINT32_MAX;
        mc->sbound = bound;
        kly_vec_resize(&mc->splan_o, k);
        kly_vec_resize(&mc->splan_src, k);
        kly_vec_resize(&mc->splan_dn, k);
        for (uint32_t i = 0; i < k && !bound; ++i) {
            mc->splan_o.data[i] = ms->oidx->data[first + i];
            mc->splan_dn.data[i] = ms->onrm->data[first + i];
            mc->splan_src.data[i] = UINT32_MAX;
        }
        /* each kept vertex's support entry (the support is ascending in welded
         * vertex order: t_idx) */
        for (uint32_t i = 0; i < k && !bound; ++i) {
            uint32_t o = mc->splan_o.data[i], v = b->r_geo[o];
            if (!ms->in_s[v]) continue;
            uint32_t lo = 0, hi = t->nb;
            while (lo < hi) {
                uint32_t mid = (lo + hi) / 2;
                if (b->t_idx.data[t->first + mid] < v) lo = mid + 1;
                else hi = mid;
            }
            if (lo < t->count && b->t_idx.data[t->first + lo] == v) mc->splan_src.data[i] = lo;
        }
        mc->splan_key = ms->bind_key;
        mc->splan_valid = !bound;
    }
    KlyCharMorph m = { 0 };
    m.name = t->name;
    m.kind = kind;
    m.param = -1;
    m.weight = weight;
    m.count = k;
    m.indices = (const uint32_t *)(uintptr_t)first; /* fixed up once the arrays stop growing */
    kly_vec_push(ms->om, m);
    support_end(bk, ms);
}

/* A live shape's parts placed from the body (rigid_gen_*): placed again
 * on the body and landmarks it displaces, as a re-bake at full weight
 * places them, and their moves made its deltas (positions and normals).
 * Each part keeps its generator's shape: the eyes, the tongue, glasses and
 * hearing aids move rigidly, the teeth's arch spans the mouth's width. */
static void live_rigid(KlyCharBaker *bk, MorphScratch *ms, const CharTarget *t, const uint32_t *part_first) {
    const CharBase *b = bk->b;
    float S = bk->scale;
    CharPartVec tmp = { 0 };
    KlyVec3 land[L_COUNT], joint[J_COUNT];
    bool have_land = false;
    for (uint32_t gi = 0; gi < bk->nrgen; ++gi) {
        const RigidGen *g = &bk->rgen[gi];
        if (!rigid_gen_reads(g, t, ms->in_s, b)) continue;
        if (!have_land) {
            /* the landmarks and joints it moves (the eyes sit on theirs) */
            for (int l = 0; l < L_COUNT; ++l) land[l] = kly_v3_add(bk->lw[l], land_delta(bk, l, t->dl[l]));
            for (int j = 0; j < J_COUNT; ++j)
                joint[j] = kly_v3_add(bk->jw[j], kly_v3_scale(posture_on_dir(bk, posture_level(j), t->dj[j]), S));
            have_land = true;
        }
        CharPose ps = { b, bk->pw, bk->nw, joint, land, (bk->eu + t->deye) * S, S };
        for (uint32_t i = 0; i < tmp.len; ++i) part_free(&tmp.data[i]);
        kly_vec_clear(&tmp);
        rigid_gen_eval(b, g, &ps, ms->dw, ms->in_s, &tmp);
        if (tmp.len != g->count) continue;
        for (uint32_t k = 0; k < g->count; ++k) {
            const CharPart *was = &bk->parts.data[g->first + k], *now = &tmp.data[k];
            if (now->p.len != was->p.len) continue;
            uint32_t o = part_first[g->first + k];
            for (uint32_t i = 0; i < now->p.len; ++i) {
                KlyVec3 d = kly_v3_sub(now->p.data[i], was->p.data[i]), dn = kly_v3_sub(now->n.data[i], was->n.data[i]);
                if (v3_zero(d) && v3_zero(dn)) continue;
                if (!ms->rm[o + i]) kly_vec_push(&ms->marked, o + i);
                ms->rm[o + i] = 1;
                ms->ro[o + i] = d;
                ms->rn[o + i] = dn;
            }
        }
    }
    for (uint32_t i = 0; i < tmp.len; ++i) part_free(&tmp.data[i]);
    kly_vec_free(&tmp);
}

/* A face live shape's last morph before its crease corrections (marked,
 * with its deltas) when nothing it reads changed (face_key). */
static bool face_take(KlyCharBaker *bk, MorphScratch *ms) {
    int32_t t = ms->tindex;
    if (t < 0 || ms->cg || !bk->face_t[t]) return false;
    const MorphCache *mc = &bk->mcache[t];
    if (!mc->f_valid || bk->mt_all || mc->f_mgen > bk->mt_base_gen || mc->f_gen != bk->fk_gen || mc->f_bind != ms->bind_key) return false;
    /* one that moves the strands as its rig deltas do: only with those the last bake's */
    const LiveRig *lr = bk->lrig_of && bk->lrig_of[t] >= 0 ? &bk->lrig[bk->lrig_of[t]] : NULL;
    if (lr && lr->strands && !lr->taken) return false;
    for (uint32_t i = 0; i < mc->f_reads.len; ++i)
        if (bk->mt_moved[mc->f_reads.data[i]]) return false;
    for (uint32_t i = 0; i < mc->f_bo.len; ++i)
        if (memcmp(&bk->o_pos.data[mc->f_bo.data[i]], &mc->f_bpos.data[i], sizeof(KlyVec3)) != 0) return false;
    for (uint32_t i = 0; i < mc->f_idx.len; ++i) {
        uint32_t o = mc->f_idx.data[i];
        ms->rm[o] = 1;
        kly_vec_push(&ms->marked, o);
        ms->ro[o] = mc->f_pos.data[i];
        ms->rn[o] = mc->f_nrm.data[i];
    }
    return true;
}

/* ... and kept: the marked output vertices with their deltas, the body
 * vertices read and the bound vertices' places read (ms->touched). */
static void face_keep(KlyCharBaker *bk, MorphScratch *ms, const uint32_t *part_first) {
    int32_t t = ms->tindex;
    if (t < 0 || !bk->face_t[t]) return;
    MorphCache *mc = &bk->mcache[t];
    mc->f_valid = false;
    if (!bk->scale_same && bk->baked) return; /* the stature changes: so does everything */
    uint32_t n = ms->marked.len;
    kly_vec_resize(&mc->f_idx, n);
    kly_vec_resize(&mc->f_pos, n);
    kly_vec_resize(&mc->f_nrm, n);
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t o = ms->marked.data[i];
        mc->f_idx.data[i] = o, mc->f_pos.data[i] = ms->ro[o], mc->f_nrm.data[i] = ms->rn[o];
    }
    kly_vec_clear(&mc->f_reads);
    for (uint32_t i = 0; i < mc->ring2.len; ++i) kly_vec_push(&mc->f_reads, mc->ring2.data[i]);
    kly_vec_resize(&mc->f_bo, ms->touched.len);
    kly_vec_resize(&mc->f_bpos, ms->touched.len);
    for (uint32_t i = 0; i < ms->touched.len; ++i) {
        uint32_t o = ms->touched.data[i], pi = ms->part_of[o];
        mc->f_bo.data[i] = o, mc->f_bpos.data[i] = bk->o_pos.data[o];
        uint32_t vs[9], nr = part_bind_reads(&bk->parts.data[pi], o - part_first[pi], vs);
        for (uint32_t k = 0; k < nr; ++k) kly_vec_push(&mc->f_reads, vs[k]);
    }
    mc->f_gen = bk->fk_gen;
    mc->f_bind = ms->bind_key;
    mc->f_mgen = bk->mt_gen;
    mc->f_valid = true;
}

static void morph_finish(KlyCharBaker *bk, MorphScratch *ms, const CharTarget *t, int expr, const uint32_t *part_first,
                         uint32_t out_nv, KlyCharMorphKind kind, float weight);

static void build_morph(KlyCharBaker *bk, MorphScratch *ms, const CharTarget *t, int expr, uint32_t body_nr,
                        const uint32_t *part_first, uint32_t out_nv, KlyCharMorphKind kind, float weight) {
    const CharBase *b = bk->b;
    if (kind != KLY_CHAR_MORPH_SHAPE && expr != EXPR_JAW_OPEN && expr != EXPR_JAW_FORWARD && expr != EXPR_JAW_LEFT &&
        expr != EXPR_JAW_RIGHT && expr != EXPR_TONGUE_OUT) {
        plan_morph(bk, ms, t, part_first, kind, weight);
        return;
    }
    if (kind == KLY_CHAR_MORPH_SHAPE && face_take(bk, ms)) {
        morph_finish(bk, ms, t, expr, part_first, out_nv, kind, weight);
        return;
    }
    support_begin(bk, ms, t, kind);
    /* the ring around the support with its normal deltas (template) */
    kly_vec_clear(&ms->faces);
    kly_vec_clear(&ms->ring);
    MorphCache *mc = &bk->mcache[ms->tindex];
    /* normal deltas of this body (the shape changes the shading of each
     * face differently): recomputed only when a vertex they read moved */
    bool stale = !mc->dnb_valid || bk->mt_all || mc->dnb_mgen > bk->mt_base_gen;
    for (uint32_t i = 0; i < mc->ring2.len && !stale; ++i) stale = bk->mt_moved[mc->ring2.data[i]];
    if (stale) {
        /* each face's (displaced) normal once, then the vertices' sums in
         * face order: the rest normals are the body's own (nw sums the same
         * faces in the same order) */
        for (uint32_t i = 0; i < mc->rfaces.len; ++i) {
            uint32_t f = mc->rfaces.data[i];
            const uint32_t *q = &b->quads[4 * f];
            KlyVec3 p[4];
            if (!(ms->in_s[q[0]] | ms->in_s[q[1]] | ms->in_s[q[2]] | ms->in_s[q[3]])) {
                ms->fcross[f] = bk->fx[f]; /* a face the shape doesn't move: the body's own */
                continue;
            }
            for (int c = 0; c < 4; ++c) p[c] = ms->in_s[q[c]] ? kly_v3_add(bk->pw[q[c]], ms->dw[q[c]]) : bk->pw[q[c]];
            ms->fcross[f] = kly_v3_cross(kly_v3_sub(p[2], p[0]), kly_v3_sub(p[3], p[1]));
        }
        kly_vec_resize(&mc->dnb, mc->ring.len);
        for (uint32_t i = 0; i < mc->ring.len; ++i) {
            uint32_t v = mc->ring.data[i];
            KlyVec3 acc = kly_v3(0, 0, 0);
            for (uint32_t k = b->vf_start[v]; k < b->vf_start[v + 1]; ++k) acc = kly_v3_add(acc, ms->fcross[b->vf_list[k]]);
            mc->dnb.data[i] = kly_v3_sub(kly_v3_norm(acc), bk->nw[v]);
        }
        mc->dnb_valid = true, mc->dnb_mgen = bk->mt_gen;
    }
    for (uint32_t i = 0; i < mc->ring.len; ++i) {
        uint32_t v = mc->ring.data[i];
        ms->in_r[v] = 1;
        kly_vec_push(&ms->ring, v);
        ms->dn[v] = mc->dnb.data[i];
    }
    /* scatter to render vertices */
    for (uint32_t i = 0; i < ms->ring.len; ++i) {
        uint32_t v = ms->ring.data[i];
        KlyVec3 dp = ms->in_s[v] ? ms->dw[v] : kly_v3(0, 0, 0);
        for (uint32_t k = bk->gr_start[v]; k < bk->gr_start[v + 1]; ++k) {
            uint32_t r = bk->gr_list[k];
            if (!ms->rm[r]) kly_vec_push(&ms->marked, r);
            ms->rm[r] = 1;
            ms->ro[r] = dp;
            ms->rn[r] = ms->dn[v];
        }
    }
    KLY_UNUSED(body_nr);
    /* bound parts: only the vertices bound to the support, and (a live
     * shape: a re-bake's place) those offset along the normal of a vertex
     * whose normal it turns */
    kly_vec_clear(&ms->touched);
    for (uint32_t i = 0, ns = support_count(ms, t); i < ns; ++i) {
        uint32_t v = support_vertex(ms, b, t, i);
        for (uint32_t k = ms->bind_start[v]; k < ms->bind_start[v + 1]; ++k) {
            uint32_t o = ms->bind_list[k];
            if (ms->bmark[o]) continue;
            ms->bmark[o] = 1;
            kly_vec_push(&ms->touched, o);
        }
    }
    for (uint32_t i = 0; kind == KLY_CHAR_MORPH_SHAPE && i < ms->ring.len; ++i) {
        uint32_t v = ms->ring.data[i];
        if (ms->in_s[v]) continue;
        for (uint32_t k = ms->bind_start[v]; k < ms->bind_start[v + 1]; ++k) {
            uint32_t o = ms->bind_list[k];
            if (ms->bmark[o]) continue;
            const CharPart *bp = &bk->parts.data[ms->part_of[o]];
            const CharBind *bd = &bp->bind.data[o - part_first[ms->part_of[o]]];
            if (bd->kind != 0 || bd->off.x == 0 || bp->kind != PART_BOUND) continue;
            ms->bmark[o] = 1;
            kly_vec_push(&ms->touched, o);
        }
    }
    /* a live shape that moves the strand rig moves its strips as measured
     * (live_rigs), not only with their roots */
    const LiveRig *lr = kind == KLY_CHAR_MORPH_SHAPE && bk->lrig_of && ms->tindex >= 0 && bk->lrig_of[ms->tindex] >= 0
                            ? &bk->lrig[bk->lrig_of[ms->tindex]]
                            : NULL;
    bool strands = lr && lr->strands;
    for (uint32_t i = 0; i < ms->touched.len; ++i) {
        uint32_t o = ms->touched.data[i];
        ms->bmark[o] = 0;
        if (strands && o - bk->strand_v0 < bk->strand_vn) continue;
        const CharPart *bp = &bk->parts.data[ms->part_of[o]];
        const CharBind *bd = &bp->bind.data[o - part_first[ms->part_of[o]]];
        KlyVec3 d = part_bound_delta(bk, ms, bp, o - part_first[ms->part_of[o]], bp->kind == PART_BOUND);
        if (kind == KLY_CHAR_MORPH_SHAPE && (d.x != 0 || d.y != 0 || d.z != 0)) d = live_push(bk, ms, ms->part_of[o], bd, o, d);
        if (d.x != 0 || d.y != 0 || d.z != 0) {
            if (!ms->rm[o]) kly_vec_push(&ms->marked, o);
            ms->rm[o] = 1;
            ms->ro[o] = d;
        }
    }
    for (uint32_t i = 0; strands && i < bk->strand_vn; ++i) {
        KlyVec3 d = lr->strand_v[i];
        if (d.x == 0 && d.y == 0 && d.z == 0) continue;
        uint32_t o = bk->strand_v0 + i;
        if (!ms->rm[o]) kly_vec_push(&ms->marked, o);
        ms->rm[o] = 1;
        ms->ro[o] = d;
    }
    if (kind == KLY_CHAR_MORPH_SHAPE) {
        live_rigid(bk, ms, t, part_first);
        face_keep(bk, ms, part_first);
    }
    morph_finish(bk, ms, t, expr, part_first, out_nv, kind, weight);
    support_end(bk, ms);
}

/* A morph's crease corrections (a live shape's), the jaw's parts and its
 * output. */
static void morph_finish(KlyCharBaker *bk, MorphScratch *ms, const CharTarget *t, int expr, const uint32_t *part_first,
                         uint32_t out_nv, KlyCharMorphKind kind, float weight) {
    float S = bk->scale;
    if (kind == KLY_CHAR_MORPH_SHAPE && ms->cg) crease_correct(bk, ms, part_first);
    /* jaw parts */
    for (uint32_t pi = 0; pi < bk->parts.len; ++pi) {
        const CharPart *p = &bk->parts.data[pi];
        uint32_t o = part_first[pi];
        bool jaw_expr = expr == EXPR_JAW_OPEN || expr == EXPR_JAW_FORWARD || expr == EXPR_JAW_LEFT || expr == EXPR_JAW_RIGHT ||
                        expr == EXPR_TONGUE_OUT;
        if ((p->kind == PART_JAW || p->kind == PART_TONGUE) && jaw_expr) {
            KlyVec3 piv = bk->jw[J_JAW];
            /* a KCB2 face unit: the jaw's fitted motion (CharTarget.jaw_rot, jaw_t) */
            bool fit = t->jaw_rot != 0 || !v3_zero(t->jaw_t);
            for (uint32_t i = 0; i < p->p.len; ++i) {
                KlyVec3 q = p->p.data[i], d = kly_v3(0, 0, 0), dn = kly_v3(0, 0, 0);
                if (fit) {
                    KlyVec3 r = kly_v3_add(kly_v3_add(piv, cm_rotate(kly_v3_sub(q, piv), kly_v3(1, 0, 0), t->jaw_rot)),
                                           kly_v3_scale(bk->posture_on ? posture_dir(bk, 4, t->jaw_t) : t->jaw_t, S));
                    d = kly_v3_sub(r, q);
                    dn = kly_v3_sub(cm_rotate(p->n.data[i], kly_v3(1, 0, 0), t->jaw_rot), p->n.data[i]);
                } else if (expr == EXPR_JAW_OPEN) {
                    KlyVec3 r = kly_v3_add(piv, cm_rotate(kly_v3_sub(q, piv), kly_v3(1, 0, 0), 0.30f));
                    d = kly_v3_sub(r, q);
                    dn = kly_v3_sub(cm_rotate(p->n.data[i], kly_v3(1, 0, 0), 0.30f), p->n.data[i]);
                } else if (expr == EXPR_JAW_FORWARD) d = kly_v3(0, 0, 0.006f * S);
                else if (expr == EXPR_JAW_LEFT) d = kly_v3(0.006f * S, 0, 0);
                else if (expr == EXPR_JAW_RIGHT) d = kly_v3(-0.006f * S, 0, 0);
                else if (expr == EXPR_TONGUE_OUT && p->kind == PART_TONGUE) {
                    float tz = cm_saturate((q.z - (bk->lw[L_MOUTH].z - 0.04f * S)) / (0.04f * S));
                    d = kly_v3(0, -0.006f * S * tz, (0.012f + 0.022f * tz) * S);
                }
                if (d.x != 0 || d.y != 0 || d.z != 0) {
                    if (!ms->rm[o + i]) kly_vec_push(&ms->marked, o + i);
                    ms->rm[o + i] = 1;
                    ms->ro[o + i] = d;
                    ms->rn[o + i] = dn;
                }
            }
        }
    }
    emit_morph(bk, ms, t->name, kind, kind == KLY_CHAR_MORPH_SHAPE ? t->param : -1, weight, out_nv);
}

/* creases (crotch, armpits, under the chest): a garment vertex the
 * displaced body reaches gets the bake's push-out against that body (laid
 * on its own skin where another surface comes within its clearance), so
 * full weight matches a re-bake there too. On ms's target: its support,
 * ring and output deltas so far (ro, rm). */
static void crease_correct(KlyCharBaker *bk, MorphScratch *ms, const uint32_t *part_first) {
    const CharBase *b = bk->b;
    float S = bk->scale;
    if (ms->creases.len && ms->sup.len) {
        float reach = 0;
        KlyAabb box = kly_aabb_empty();
        for (uint32_t i = 0; i < ms->sup.len; ++i) {
            uint32_t v = ms->sup.data[i];
            reach = fmaxf(reach, kly_v3_len(ms->dw[v]));
            kly_aabb_expand(&box, bk->pw[v]);
        }
        float pad = reach + 0.05f * S;
        box.min = kly_v3_sub(box.min, kly_v3(pad, pad, pad));
        box.max = kly_v3_add(box.max, kly_v3(pad, pad, pad));
        CharPose ps = { b, bk->pw, bk->nw, bk->jw, bk->lw, bk->eu * S, S };
        MorphDisp md = { ms->dw, ms->dn, ms->in_s, ms->in_r, reach };
        bool begun = false;
        /* a shell's copies at UV seams (weld) push as their first copy does:
         * when that one is in the list too, they take its result */
        KlyMap at = { 0 };
        KlyVec(uint32_t) copies = { 0 };
        for (uint32_t i = 0; i < ms->creases.len; ++i) kly_map_set(&at, ms->creases.data[i], (uint64_t)i + 1);
        uint8_t *done = kly_calloc(ms->creases.len + 1, 1);
        for (uint32_t i = 0; i < ms->creases.len; ++i) {
            if (ms->cancel && !(i & 63) && atomic_load(ms->cancel)) break;
            uint32_t o = ms->creases.data[i];
            {
                const CharPart *wp = &bk->parts.data[ms->part_of[o]];
                uint32_t local = o - part_first[ms->part_of[o]];
                if (wp->weld.len == wp->p.len && wp->weld.data[local] != local &&
                    kly_map_get_or(&at, part_first[ms->part_of[o]] + wp->weld.data[local], 0)) {
                    kly_vec_push(&copies, i);
                    continue;
                }
            }
            KlyVec3 base = bk->o_pos.data[o];
            if (base.x < box.min.x || base.y < box.min.y || base.z < box.min.z || base.x > box.max.x || base.y > box.max.y ||
                base.z > box.max.z)
                continue;
            if (!begun) crease_disp_begin(ms->cd, ms->cg, &ps, &md, ms->ring.data, ms->ring.len), begun = true;
            const CharPart *part = &bk->parts.data[ms->part_of[o]];
            const CharBind *bd = &part->bind.data[o - part_first[ms->part_of[o]]];
            const CreaseRest *cr = &ms->crest[i];
            KlyVec3 d = ms->rm[o] ? ms->ro[o] : kly_v3(0, 0, 0);
            /* the target doesn't move it, nor its skin, nor anything the
             * push's searches on the rest body could find: the push is the
             * rest body's (no correction) */
            if (!ms->rm[o]) {
                bool near = ms->in_s[bd->a] || ms->in_r[bd->a] ||
                            (bd->kind && (ms->in_s[bd->b] || ms->in_r[bd->b] || ms->in_s[bd->c] || ms->in_r[bd->c]));
                /* a shell vertex's push first reads its own skin's triangles */
                for (uint32_t k = b->vf_start[bd->a]; bd->kind == 0 && k < b->vf_start[bd->a + 1] && !near; ++k) {
                    const uint32_t *q = &b->quads[4 * b->vf_list[k]];
                    for (int c4 = 0; c4 < 4; ++c4) near = near || ms->in_s[q[c4]] || ms->in_r[q[c4]];
                }
                for (uint32_t k = 0; k < cr->path.n && !near; ++k)
                    if (!cr->path.early || cr->path.reach[k] > 0)
                        near = crease_disp_near(ms->cd, cr->path.p[k], cr->path.reach[k] + 1e-4f * bk->scale);
                if (!near) continue;
            }
            /* the hair cap and facial hair: the push a re-bake at full weight
             * makes, from where the binding puts the vertex on the displaced
             * body, less the bake's own push from where it puts it at rest
             * (their pushes near an ear or the brow aren't near fixed
             * points: the target's delta becomes the re-bake's move).
             * Garments: what the push does on the displaced body, less what
             * it does from the same place on the rest one (the bake's
             * result isn't a fixed point of the push; starting from it
             * takes the fewest steps) */
            KlyVec3 total;
            if (ms->part_of[o] == (uint32_t)bk->follow_part[FOLLOW_HAIR] || ms->part_of[o] == (uint32_t)bk->follow_part[FOLLOW_FACIAL]) {
                KlyVec3 u = kly_v3_add(cr->u0, bound_delta(bk, ms, bd, &part->mscale, part->kind == PART_BOUND));
                total = kly_v3_sub(crease_push_disp(ms->cd, &ps, &md, bd, part->min_gap * S, u), cr->r0);
            } else {
                KlyVec3 pp = kly_v3_add(base, d), r = crease_push_disp(ms->cd, &ps, &md, bd, part->min_gap * S, pp);
                total = kly_v3_add(d, kly_v3_sub(kly_v3_sub(r, pp), kly_v3_sub(cr->r0, base)));
            }
            if (kly_v3_len(kly_v3_sub(total, d)) <= 1e-6f * bk->scale) continue;
            if (!ms->rm[o]) kly_vec_push(&ms->marked, o);
            ms->rm[o] = 1;
            ms->ro[o] = total;
            done[i] = 1;
        }
        for (uint32_t k = 0; k < copies.len; ++k) {
            uint32_t i = copies.data[k], o = ms->creases.data[i];
            const CharPart *wp = &bk->parts.data[ms->part_of[o]];
            uint32_t first = part_first[ms->part_of[o]] + wp->weld.data[o - part_first[ms->part_of[o]]];
            uint32_t fi = (uint32_t)kly_map_get_or(&at, first, 0) - 1;
            if (!done[fi]) continue;
            if (!ms->rm[o]) kly_vec_push(&ms->marked, o);
            ms->rm[o] = 1;
            ms->ro[o] = ms->ro[first];
        }
        kly_free(done);
        kly_vec_free(&copies);
        kly_map_free(&at);
        if (begun) crease_disp_end(ms->cd);
    }
}

/* ---- materials ---- */

static KlyVec4 lin4(KlyVec3 srgb, float a) {
    KlyVec3 l = char_srgb_to_linear3(srgb);
    return kly_v4(l.x, l.y, l.z, a);
}

/* The painted contour (KlyMaterialDesc.contour_*): a line in the
 * surface's own colour, deeper and warmer (on skin a warm brown, as a
 * tempera painter's limned contour, on the lightest and the deepest tones
 * alike: a multiple of the texel's own colour, so no tone is baked into
 * the material). */
static void contour_for(KlyMaterialDesc *d, KlyVec3 mul, float width) {
    d->contour_width = width;
    d->contour_color = mul;
}

/* Cards whose texture's alpha draws the strands (wear hair, eyebrows and
 * eyelashes, the system eyelashes): alpha-tested and dithered, both sides,
 * shaded as hair (their strands along the texture's v). */
static void alpha_card(KlyMaterialDesc *d, bool toon) {
    d->roughness = 0.5f;
    d->flags = KLY_RENDER_MATERIAL_HAIR | KLY_RENDER_MATERIAL_ALPHA_MASK | KLY_RENDER_MATERIAL_ALPHA_DITHER | KLY_RENDER_MATERIAL_DOUBLE_SIDED;
    d->alpha_cutoff = 0.5f;
    d->toon = toon ? 3.0f : 0.0f;
}

static void material_for(KlyCharBaker *bk, int slot, const KlyCharacter *c, bool textures, KlyCharMaterial *m) {
    memset(m, 0, sizeof *m);
    KlyMaterialDesc *d = &m->desc;
    d->base_color = kly_v4(1, 1, 1, 1);
    d->roughness = 0.5f;
    d->base_color_texture = KLY_BINDLESS_NONE;
    d->normal_texture = d->metal_rough_texture = d->occlusion_texture = d->emissive_texture = KLY_BINDLESS_NONE;
    m->texture = m->normal_texture = m->orm_texture = -1;
    char *name = bk->mat_names[slot];
    bool toon = c->shading == KLY_CHAR_SHADING_TOON;
    /* the painted maps of a texture (TEX_*) */
#define USE_TEX_(t)                                                                                                    \
    (m->texture = bk->ti[t][0], m->normal_texture = bk->ti[t][1], m->orm_texture = bk->ti[t][2])
    switch (slot) {
    case MAT_SKIN:
        snprintf(name, 32, "skin");
        d->roughness = 0.52f;
        d->wrap = toon ? 0.45f : 0.6f;
        d->toon = toon ? 3.0f : 0.0f;
        contour_for(d, kly_v3(0.30f, 0.20f, 0.14f), 2.0f);
        d->tempera = toon ? 0.0f : 1.0f; /* the painted look's modelling (toon has its bands) */
        if (textures) {
            USE_TEX_(TEX_SKIN);
            d->roughness = CHAR_SKIN_ROUGH; /* the ORM map's roughness is relative to it */
            d->normal_scale = 1.0f;
        } else {
            d->base_color = lin4(kly_char_skin_srgb(c->skin.tone, (KlyCharUndertone)c->skin.undertone, c->skin.undertone_strength), 1);
        }
        break;
    case MAT_INNER:
        snprintf(name, 32, "mouth");
        d->base_color = kly_v4(0.10f, 0.025f, 0.025f, 1);
        d->roughness = 0.6f;
        break;
    case MAT_EYES:
        snprintf(name, 32, "eyes");
        d->roughness = 0.12f;
        d->toon = toon ? 2.0f : 0.0f;
        if (textures) {
            USE_TEX_(TEX_EYES);
            d->roughness = CHAR_EYE_ROUGH;
        } else {
            d->base_color = lin4(c->eyes.iris, 1);
        }
        break;
    case MAT_TEETH:
        snprintf(name, 32, "teeth");
        d->base_color = lin4(kly_v3(0.93f, 0.91f, 0.85f), 1);
        d->roughness = 0.3f;
        break;
    case MAT_TONGUE:
        snprintf(name, 32, "tongue");
        d->base_color = lin4(kly_v3(0.78f, 0.40f, 0.40f), 1);
        d->roughness = 0.45f;
        d->wrap = 0.3f;
        break;
    case MAT_HAIR: {
        snprintf(name, 32, "hair");
        KlyVec4 hc = lin4(kly_char_hair_srgb(&c->hair), 1);
        d->base_color = hc;
        d->roughness = 0.55f;
        d->flags = KLY_RENDER_MATERIAL_DOUBLE_SIDED | KLY_RENDER_MATERIAL_HAIR;
        d->toon = toon ? 3.0f : 0.0f;
        if (textures && bk->ti[TEX_HAIR][0] >= 0) {
            m->texture = bk->ti[TEX_HAIR][0];
            /* the strands texture is painted in the hair's colour; its
             * alpha feathers the hairline and the beard's edges */
            d->base_color = kly_v4(1, 1, 1, 1);
            d->flags |= KLY_RENDER_MATERIAL_ALPHA_MASK | KLY_RENDER_MATERIAL_ALPHA_DITHER;
            d->alpha_cutoff = 0.5f;
        }
        break;
    }
    case MAT_HAIR_CARDS:
    case MAT_HAIR_LOCKS:
    case MAT_HAIR_TIPS:
        /* the sculpted hair: the mass and free locks on the head
         * ("hair.locks"), long hair's hanging locks on the strand rig
         * ("hair.hanging"); closed forms, shaded from their vertices' data
         * (KlyCharBake.colors), the mass's edge feathered by its coverage */
        snprintf(name, 32, slot == MAT_HAIR_CARDS ? "hair.hanging" : slot == MAT_HAIR_TIPS ? "hair.tips" : "hair.locks");
        d->base_color = lin4(kly_char_hair_srgb(&c->hair), 1);
        d->roughness = 0.5f;
        d->flags = KLY_RENDER_MATERIAL_HAIR | KLY_RENDER_MATERIAL_ALPHA_MASK | KLY_RENDER_MATERIAL_ALPHA_DITHER;
        d->alpha_cutoff = 0.5f;
        d->toon = toon ? 3.0f : 0.0f;
        break;
    case MAT_LASHES:
        /* the system eyelashes: an alpha card, the texture's lashes */
        snprintf(name, 32, "eyelashes");
        alpha_card(d, toon);
        d->base_color = lin4(kly_v3(0.06f, 0.045f, 0.04f), 1);
        if (textures && bk->lashes_ti >= 0) {
            m->texture = bk->lashes_ti;
            d->base_color = kly_v4(1, 1, 1, 1);
        }
        break;
    case MAT_GLASSES_FRAME:
        snprintf(name, 32, "glasses_frame");
        d->base_color = lin4(c->accessories.glasses_color, 1);
        d->roughness = 0.3f;
        break;
    case MAT_GLASSES_LENS:
        snprintf(name, 32, "glasses_lens");
        d->base_color = kly_v4(0.85f, 0.92f, 1.0f, 0.18f);
        d->roughness = 0.05f;
        d->flags = KLY_RENDER_MATERIAL_ALPHA_BLEND | KLY_RENDER_MATERIAL_DOUBLE_SIDED;
        break;
    case MAT_HEARING:
        snprintf(name, 32, "hearing_aid");
        d->base_color = lin4(c->accessories.hearing_aid_color, 1);
        d->roughness = 0.4f;
        break;
    default:
        if (slot >= MAT_PART) {
            /* a part with a material of its own (horns): its colour */
            uint32_t k = (uint32_t)(slot - MAT_PART);
            snprintf(name, 64, "part.%s", bk->pcache.data[bk->part_of[k]].id);
            d->base_color = lin4(bk->part_color[k], 1);
            d->roughness = 0.45f;
            d->toon = toon ? 3.0f : 0.0f;
            d->tempera = toon ? 0.0f : 1.0f;
            contour_for(d, kly_v3(0.36f, 0.30f, 0.26f), 1.6f);
        } else if (slot >= MAT_WEAR) {
            /* a wear item: its texture tinted (hair, eyebrows and eyelashes
             * as alpha cards, clothes alpha-tested where they are see-through) */
            uint32_t k = (uint32_t)(slot - MAT_WEAR);
            const WearCache *e = &bk->wcache.data[bk->wear_of[k]];
            snprintf(name, 64, "wear.%s", e->w->desc.id);
            KlyVec3 tint = bk->wear_tint[k];
            if (e->w->desc.kind == KLY_CHAR_WEAR_CLOTHING) {
                d->roughness = 0.8f;
                d->flags = KLY_RENDER_MATERIAL_DOUBLE_SIDED;
                d->toon = toon ? 3.0f : 0.0f;
                d->wrap = 0.2f;
                contour_for(d, kly_v3(0.36f, 0.30f, 0.26f), 1.6f);
                if (textures && e->alpha) {
                    d->flags |= KLY_RENDER_MATERIAL_ALPHA_MASK;
                    d->alpha_cutoff = 0.5f;
                }
            } else {
                alpha_card(d, toon);
            }
            /* without its texture, the tint on a mid grey */
            d->base_color = lin4(kly_v3_scale(tint, 0.6f), 1);
            if (textures && bk->wear_ti[k][0] >= 0) {
                m->texture = bk->wear_ti[k][0];
                d->base_color = lin4(tint, 1);
                if (bk->wear_ti[k][1] >= 0) {
                    m->normal_texture = bk->wear_ti[k][1];
                    d->normal_scale = 1.0f;
                }
            }
        } else if (slot >= MAT_PROSTHETIC && slot < MAT_GARMENT) {
            int l = slot - MAT_PROSTHETIC;
            static const char *const ln[4] = { "arm_left", "arm_right", "leg_left", "leg_right" };
            snprintf(name, 32, "prosthetic.%s", ln[l]);
            d->base_color = lin4(c->limbs[l].color, 1);
            d->roughness = 0.35f;
            d->metallic = 0.4f;
        } else {
            int g = slot - MAT_GARMENT;
            snprintf(name, 32, "garment.%s", kly_char_garment_id((KlyCharGarmentKind)g));
            KlyVec3 col = kly_v3(0.5f, 0.5f, 0.5f);
            for (uint32_t i = 0; i < c->garments.len; ++i)
                if (c->garments.data[i].kind == g) col = c->garments.data[i].color;
            if (g <= KLY_CHAR_GARMENT_TOP) {
                bool listed = false;
                for (uint32_t i = 0; i < c->garments.len; ++i) listed = listed || c->garments.data[i].kind == g;
                if (!listed) col = kly_v3(0.82f, 0.80f, 0.78f); /* the cover layer */
            }
            d->base_color = lin4(col, 1);
            d->roughness = 0.8f;
            d->flags = KLY_RENDER_MATERIAL_DOUBLE_SIDED;
            d->toon = toon ? 3.0f : 0.0f;
            if (textures && bk->ti[TEX_CLOTH][0] >= 0) {
                /* the clothes' texture carries the colour, the fabric's
                 * roughness and its relief */
                USE_TEX_(TEX_CLOTH);
                d->base_color = kly_v4(1, 1, 1, 1);
                d->roughness = CHAR_CLOTH_ROUGH;
                d->wrap = 0.2f;
            }
            contour_for(d, kly_v3(0.36f, 0.30f, 0.26f), 1.6f);
        }
        break;
    }
#undef USE_TEX_
    m->name = name;
}

/* ---- the update ---- */

void kly_char_baker_set_library(KlyCharBaker *bk, const KlyCharLibrary *lib) {
    if (!bk) return;
    refine_stop(bk);
    wear_cache_free(bk);
    part_cache_free(bk);
    bk->lib = lib;
    bk->lib_reset = true;
    bk->bind_gen++; /* the same ids may name other files */
}

/* The description's wear items this bake draws (at most CHAR_WEAR_MAX of
 * those the library has and that load), inner layers first, as listed
 * within a layer; each read once while the library is set. Worn hair
 * replaces the hair style (bald under it), worn eyebrows the painted
 * brows. */
static void wear_resolve(KlyCharBaker *bk, KlyCharacter *c) {
    const CharBase *b = bk->b;
    bk->wear_n = 0;
    uint64_t key = 0;
    for (uint32_t i = 0; bk->lib && i < c->wear.len && bk->wear_n < CHAR_WEAR_MAX; ++i) {
        const KlyCharWear *cw = &c->wear.data[i];
        const KlyCharWearDesc *d = kly_char_library_find_wear(bk->lib, cw->id);
        if (!d) continue;
        int32_t at = -1;
        for (uint32_t k = 0; k < bk->wcache.len && at < 0; ++k)
            if (!strcmp(bk->wcache.data[k].id, d->id)) at = (int32_t)k;
        if (at < 0) {
            WearCache *e = kly_vec_push_zero(&bk->wcache);
            snprintf(e->id, sizeof e->id, "%s", d->id);
            e->w = d->path ? char_wear_read(d->path, b->hash, b->nv + b->nh, b->nf) : NULL;
            at = (int32_t)(bk->wcache.len - 1);
        }
        if (!bk->wcache.data[at].w) continue;
        /* inserted after the items of its layer and the inner ones */
        uint8_t layer = bk->wcache.data[at].w->desc.layer;
        uint32_t pos = bk->wear_n;
        while (pos > 0 && bk->wcache.data[bk->wear_of[pos - 1]].w->desc.layer > layer) {
            bk->wear_of[pos] = bk->wear_of[pos - 1];
            bk->wear_tint[pos] = bk->wear_tint[pos - 1];
            pos--;
        }
        bk->wear_of[pos] = (uint32_t)at;
        bk->wear_tint[pos] = cw->tint;
        bk->wear_n++;
    }
    for (uint32_t k = 0; k < bk->wear_n; ++k) {
        const CharWear *w = bk->wcache.data[bk->wear_of[k]].w;
        key = kly_hash_combine(key, kly_hash_cstr(w->desc.id) + bk->wear_of[k]);
        /* worn hair in place of the made hair: the scalp under it still
         * painted in the hair's colour (a buzz cut has no geometry), so
         * what shows between its cards is hair, not skin */
        if (w->desc.kind == KLY_CHAR_WEAR_HAIR) c->hair.style = KLY_CHAR_HAIR_BUZZ;
        if (w->desc.kind == KLY_CHAR_WEAR_EYEBROWS) c->hair.brows = 0;
    }
    key = kly_hash_combine(key, bk->wear_n);
    if (key != bk->wear_key) bk->bind_gen++;
    bk->wear_key = key;
}

/* A worn hair's or eyebrows' diffuse in the character's hair colour
 * (hair_srgb): its value (luminance, the mean over what isn't
 * transparent brought to the made hair's painted mean) through the made
 * hair's colouring (hair_colorize), alpha kept; whatever colour the item's
 * own texture was painted in (a blonde bob is as dark as the character's
 * hair). Tables, integer sums and kly_dpow: the same bytes everywhere. */
static void wear_hair_colour(const uint8_t *src, size_t len, KlyVec3 hair_srgb, KlyCharBytes *out) {
    kly_vec_resize(out, len);
    size_t texels = len / 4;
    /* sRGB byte -> linear, and its luminance per texel (x 2^16) */
    float lin[256];
    for (int i = 0; i < 256; ++i) lin[i] = char_srgb_to_linear3(kly_v3((float)i / 255.0f, 0, 0)).x;
    uint64_t sum = 0, cnt = 0;
    for (size_t t = 0; t < texels; ++t) {
        const uint8_t *p = src + 4 * t;
        if (p[3] < 128) continue;
        float y = 0.2126f * lin[p[0]] + 0.7152f * lin[p[1]] + 0.0722f * lin[p[2]];
        sum += (uint64_t)(y * 65536.0f), cnt++;
    }
    float mean = cnt ? (float)((double)sum / (double)cnt) / 65536.0f : 0.82f;
    if (mean < 1e-4f) mean = 1e-4f;
    /* luminance (4096 steps) -> value byte: the value relative to the mean
     * with its contrast compressed (items are painted far darker or lighter
     * than the made hair and with much more contrast: linear scaling would
     * blow a dark item's highlights out to white) */
    enum { STEPS = 4096 };
    uint8_t *vb = kly_alloc(STEPS);
    for (int i = 0; i < STEPS; ++i) {
        double y = ((double)i + 0.5) / STEPS;
        /* (highlights held to a little over the mean: an item's painted
         * sheen lies where the light fell in its own render, which isn't
         * where it falls here, and a bright crown reads as a bald patch) */
        float r = (float)kly_dpow(y / mean, 0.3);
        float v = cm_saturate(0.82f * (r < 1.0f ? r : 1.0f + 0.15f * (1.0f - 1.0f / r)));
        /* back to an sRGB byte: the nearest entry of the table */
        int lo = 0, hi = 255;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (lin[mid] < v) lo = mid + 1;
            else hi = mid;
        }
        if (lo > 0 && v - lin[lo - 1] < lin[lo] - v) lo--;
        vb[i] = (uint8_t)lo;
    }
    for (size_t t = 0; t < texels; ++t) {
        const uint8_t *p = src + 4 * t;
        uint8_t *q = out->data + 4 * t;
        float y = cm_saturate(0.2126f * lin[p[0]] + 0.7152f * lin[p[1]] + 0.0722f * lin[p[2]]);
        int i = (int)(y * (STEPS - 1) + 0.5f);
        q[0] = q[1] = q[2] = vb[i];
        q[3] = p[3];
    }
    kly_free(vb);
    hair_colorize(out->data, texels, hair_srgb);
}

static bool wear_has(const KlyCharBaker *bk, uint8_t kind) {
    for (uint32_t k = 0; k < bk->wear_n; ++k)
        if (bk->wcache.data[bk->wear_of[k]].w->desc.kind == kind) return true;
    return false;
}

/* Whether worn clothes hide every body face garment a covers (worn: per
 * body face, 1 where an item's HIDE has it; NULL: nothing worn). */
static bool garment_covered(const CharAttach *a, const uint8_t *worn) {
    if (!worn || a->tri_face.len * 3 != a->tri.len) return false;
    bool any = false;
    for (uint32_t t = 0; t < a->tri_face.len; ++t) {
        uint32_t f = a->tri_face.data[t];
        if (f == UINT32_MAX) continue;
        if (!worn[f]) return false;
        any = true;
    }
    return any;
}

/* Garment part p (attach_eval of a) without the triangles over body faces
 * worn clothes hide, in order (its vertices stay, so the bindings, morphs
 * and creases that index them are unchanged). */
static void garment_uncover(const CharAttach *a, const uint8_t *worn, CharPart *p) {
    if (a->tri_face.len * 3 != a->tri.len || p->tri.len != a->tri.len) return;
    uint32_t n = 0;
    for (uint32_t t = 0; t < a->tri_face.len; ++t) {
        uint32_t f = a->tri_face.data[t];
        if (f != UINT32_MAX && worn[f]) continue;
        for (int k = 0; k < 3; ++k) p->tri.data[3 * n + (uint32_t)k] = p->tri.data[3 * t + (uint32_t)k];
        n++;
    }
    /* (its coarser levels: none, the full detail drawn instead) */
    if (3 * n != p->tri.len)
        for (int l = 0; l < 2; ++l) kly_vec_clear(&p->tri_lod[l]);
    kly_vec_resize(&p->tri, 3 * n);
}

/* A bound part from BIND_MHCLO bindings (a wear item, the system
 * eyelashes): placed on the body and its helpers, skinned as the vertices
 * it is bound to, never pushed out (MakeHuman fits them, and they hide
 * the body faces under them). */
static void mhclo_part(KlyCharBaker *bk, int material, const CharBind *bind, const KlyVec2 *uv, const uint32_t *weld, uint32_t nv,
                       const uint32_t *tri, uint32_t ntri, const CharBindScale *sc) {
    const CharBase *b = bk->b;
    CharPart *p = kly_vec_push_zero(&bk->parts);
    p->material = (uint8_t)material;
    p->kind = PART_BOUND;
    p->min_gap = 0;
    p->mscale = *sc;
    kly_vec_resize(&p->p, nv);
    kly_vec_resize(&p->n, nv);
    kly_vec_resize(&p->uv, nv);
    kly_vec_resize(&p->skin, nv);
    kly_vec_resize(&p->bind, nv);
    if (weld) kly_vec_resize(&p->weld, nv);
    for (uint32_t v = 0; v < nv; ++v) {
        p->p.data[v] = attach_mhclo_eval(&bind[v], sc, bk->pw);
        p->uv.data[v] = uv[v];
        char_wear_skin(b, &bind[v], &p->skin.data[v]);
        p->bind.data[v] = bind[v];
        if (weld) p->weld.data[v] = weld[v];
    }
    kly_vec_resize(&p->tri, 3 * ntri);
    if (ntri) memcpy(p->tri.data, tri, sizeof(uint32_t) * 3 * ntri);
    part_normals(p);
}

/* The body vertex nearest each helper vertex at rest (the tights and
 * skirt helpers clothes bind to lie just off the body): the base's. */
static const uint32_t *helper_body(KlyCharBaker *bk) { return char_helper_body(bk->b); }

static bool has_sys_mesh(const CharBase *b, int id) { return b->sys && b->sys[id].nv && b->sys[id].ntri; }

/* The system eyelashes' texture at size (decoded once per size). */
static bool lashes_texture(KlyCharBaker *bk, uint32_t size) {
    const CharSysMesh *m = bk->b->sys ? &bk->b->sys[SYS_EYELASHES] : NULL;
    if (!m || !m->png) return false;
    if (bk->lashes_size != size) {
        bk->lashes_size = size;
        bk->lashes_ok = char_png_maps(m->png, m->png_len, size, true, CHAR_PNG_COVERAGE, &bk->lashes.albedo, &bk->lashes.w,
                                      &bk->lashes.h, &bk->lashes.mips);
        bk->lashes_hash = bk->lashes_ok ? kly_hash_bytes(bk->lashes.albedo.data, bk->lashes.albedo.len, 0x6c617368) : 0;
    }
    return bk->lashes_ok;
}

/* A wear item's textures at size (read once per size): the base colour
 * (alpha cards' alpha-tested coverage) and the normal map. */
static void wear_textures(KlyCharBaker *bk, WearCache *e, uint32_t size) {
    if (e->tex_size == size) return;
    e->tex_size = size;
    char_maps_free(&e->maps);
    e->hash[0] = e->hash[1] = 0;
    e->alpha = false;
    const KlyCharWearDesc *lw = bk->lib ? kly_char_library_find_wear(bk->lib, e->id) : NULL;
    if (!lw || !lw->path) return;
    const char *files[2] = { e->w->desc.diffuse, e->w->desc.normal };
    for (int k = 0; k < 2; ++k) {
        if (!files[k][0]) continue;
        KlyStrBuf dir = { 0 }, path = { 0 };
        kly_sb_append(&dir, kly_path_dirname(kly_str(lw->path)));
        kly_path_join(&path, kly_sb_cstr(&dir), files[k]);
        kly_sb_free(&dir);
        size_t n = 0;
        void *png = kly_fs_read(kly_sb_cstr(&path), &n);
        KlyCharBytes *px = k ? &e->maps.normal : &e->maps.albedo;
        uint32_t w = 0, h = 0, mips = 0;
        CharPngKind kind = k ? CHAR_PNG_NORMAL : e->w->desc.kind == KLY_CHAR_WEAR_CLOTHING ? CHAR_PNG_COLOR : CHAR_PNG_COVERAGE;
        /* the colour's alpha times the opacity map, where the item has one */
        void *op = NULL;
        size_t on = 0;
        if (!k && e->w->desc.opacity[0]) {
            KlyStrBuf odir = { 0 }, opath = { 0 };
            kly_sb_append(&odir, kly_path_dirname(kly_str(lw->path)));
            kly_path_join(&opath, kly_sb_cstr(&odir), e->w->desc.opacity);
            op = kly_fs_read(kly_sb_cstr(&opath), &on);
            if (!op) kly_log_warn("character wear %s: opacity map %s doesn't read", e->id, kly_sb_cstr(&opath));
            kly_sb_free(&odir);
            kly_sb_free(&opath);
        }
        bool ok = png && char_png_maps_opacity(png, n, op, on, size, true, kind, px, &w, &h, &mips);
        if (!ok) kly_log_warn("character wear %s: texture %s doesn't read", e->id, kly_sb_cstr(&path));
        kly_free(op);
        kly_free(png);
        kly_sb_free(&path);
        if (!ok) {
            kly_vec_free(px);
            continue;
        }
        e->size[k][0] = w, e->size[k][1] = h, e->size[k][2] = mips;
        for (size_t i = 0; !k && i < (size_t)w * h && !e->alpha; ++i) e->alpha = px->data[4 * i + 3] < 128;
        e->hash[k] = kly_hash_bytes(px->data, px->len, (uint64_t)k + 0x77656172);
    }
}

/* ---- parts (parts/<id>.kpb) ----
 *
 * A part's vertices are seam aliases (a ring's body vertices: the body's
 * own render vertex is drawn in their place, so the seam is the body's
 * edge and watertight) or bound to a body triangle (BIND_TRIANGLE, as
 * the attachments are: they follow every macro, slider, expression and
 * live shape the triangle does). A replace part removes its rings' far
 * faces (face_removed). Parameters are morphs: live (weights, kept across
 * weight-only updates) when the description's shapes are, else baked into
 * the bindings' offsets. Bones follow the hair rig's; a run of bones with
 * a chain id is a verlet chain (KlyCharStrand). Joint overrides move a
 * standard joint, keeping its name. A mirrored part is built again on the
 * other side: its vertices on the mirror vertices, its rings, joints and
 * bones mirrored. */

/* The part's binding on side 1: the same triangle mirrored (its frame's
 * normal turns over: the offset along it changes sign). */
static CharBind part_side_bind(const CharBase *b, const CharBind *bd, int side) {
    CharBind m = *bd;
    if (!side) return m;
    m.a = b->mirror[bd->a];
    if (bd->kind == BIND_TRIANGLE) {
        m.b = b->mirror[bd->b], m.c = b->mirror[bd->c];
        m.off.x = -bd->off.x;
    }
    return m;
}

/* The body's UV at a BIND_TRIANGLE binding on one of its faces (the face
 * with all three of its vertices, each at its corner's render vertex);
 * false when no face has them (a triangle of anchors). */
static bool part_face_uv(const CharBase *b, const CharBind *bd, KlyVec2 *uv) {
    if (bd->kind != BIND_TRIANGLE || bd->a >= b->nv) return false;
    for (uint32_t k = b->vf_start[bd->a]; k < b->vf_start[bd->a + 1]; ++k) {
        uint32_t f = b->vf_list[k];
        const uint32_t *q = &b->quads[4 * f];
        int ca = -1, cb = -1, cc = -1;
        for (int i = 0; i < 4; ++i) {
            if (q[i] == bd->a) ca = i;
            if (q[i] == bd->b) cb = i;
            if (q[i] == bd->c) cc = i;
        }
        if (ca < 0 || cb < 0 || cc < 0) continue;
        KlyVec2 ua = b->r_uv[b->corner_r[4 * f + (uint32_t)ca]], ub = b->r_uv[b->corner_r[4 * f + (uint32_t)cb]],
                uc = b->r_uv[b->corner_r[4 * f + (uint32_t)cc]];
        float w = 1.0f - bd->u - bd->v;
        *uv = (KlyVec2){ ua.x * w + ub.x * bd->u + uc.x * bd->v, ua.y * w + ub.y * bd->u + uc.y * bd->v };
        return true;
    }
    return false;
}

/* A part vertex's UV on this side: the part's own, except that a vertex of
 * a mirrored side whose UV is the body's at its binding (a part with no
 * UVs of its own, in the skin's texture) takes the body's UV at the
 * mirrored binding, so it reads the texture of its own side's skin and
 * meets the seam's UVs there. */
static KlyVec2 part_side_uv(const CharBase *b, const CharBind *bd0, KlyVec2 uv0, int side) {
    KlyVec2 u0, u1;
    if (!side || !part_face_uv(b, bd0, &u0) || fabsf(u0.x - uv0.x) > 1e-5f || fabsf(u0.y - uv0.y) > 1e-5f) return uv0;
    CharBind m = part_side_bind(b, bd0, side);
    return part_face_uv(b, &m, &u1) ? u1 : uv0;
}

static KlyVec3 part_side_delta(KlyVec3 d, int side) { return side ? kly_v3(-d.x, d.y, d.z) : d; }

static int32_t part_side_joint(int32_t j, int side) { return side && j >= 0 && j < J_COUNT ? char_joint_mirror(j) : j; }

/* A BIND_TRIANGLE binding (or a seam alias) on positions p, offsets
 * scaled by S (attach_eval's arithmetic). */
static KlyVec3 part_bind_eval(const KlyVec3 *p, const CharBind *bd, float S) {
    if (bd->kind != BIND_TRIANGLE) return p[bd->a];
    KlyVec3 pa = p[bd->a], pb = p[bd->b], pc = p[bd->c];
    KlyVec3 q = kly_v3_add(kly_v3_add(kly_v3_scale(pa, 1.0f - bd->u - bd->v), kly_v3_scale(pb, bd->u)), kly_v3_scale(pc, bd->v));
    KlyVec3 n = kly_v3_norm(kly_v3_cross(kly_v3_sub(pb, pa), kly_v3_sub(pc, pa)));
    KlyVec3 t1 = kly_v3_norm(kly_v3_sub(pb, pa)), t2 = kly_v3_cross(n, t1);
    return kly_v3_add(q, kly_v3_scale(kly_v3_add(kly_v3_add(kly_v3_scale(n, bd->off.x), kly_v3_scale(t1, bd->off.y)), kly_v3_scale(t2, bd->off.z)), S));
}

/* A frame offset (normal, first edge, cross) of a triangle binding in
 * bake space, scaled by S. */
static KlyVec3 part_frame_vec(const KlyVec3 *p, const CharBind *bd, KlyVec3 o, float S) {
    KlyVec3 pa = p[bd->a], pb = p[bd->b], pc = p[bd->c];
    KlyVec3 n = kly_v3_norm(kly_v3_cross(kly_v3_sub(pb, pa), kly_v3_sub(pc, pa)));
    KlyVec3 t1 = kly_v3_norm(kly_v3_sub(pb, pa)), t2 = kly_v3_cross(n, t1);
    return kly_v3_scale(kly_v3_add(kly_v3_add(kly_v3_scale(n, o.x), kly_v3_scale(t1, o.y)), kly_v3_scale(t2, o.z)), S);
}

/* part_bind_eval in the smooth frame (vertex normals nv). */
static KlyVec3 part_bind_eval_smooth(const KlyVec3 *p, const KlyVec3 *nv, const CharBind *bd, float S) {
    KlyVec3 pa = p[bd->a], pb = p[bd->b], pc = p[bd->c], n, t1, t2;
    KlyVec3 q = kly_v3_add(kly_v3_add(kly_v3_scale(pa, 1.0f - bd->u - bd->v), kly_v3_scale(pb, bd->u)), kly_v3_scale(pc, bd->v));
    part_smooth_frame(p, nv, bd, &n, &t1, &t2);
    return kly_v3_add(q, frame_apply(n, t1, t2, bd->off, S));
}

/* A face-frame offset (as the part file gives it, on the template) turned
 * into the same displacement in the smooth frame there, so the template
 * body places the vertex exactly where the face frame does. */
static KlyVec3 part_smooth_offset(const KlyVec3 *v0, const KlyVec3 *n0, const CharBind *bd, KlyVec3 off) {
    KlyVec3 pa = v0[bd->a], pb = v0[bd->b], pc = v0[bd->c], n, t1, t2;
    KlyVec3 fn = kly_v3_norm(kly_v3_cross(kly_v3_sub(pb, pa), kly_v3_sub(pc, pa)));
    KlyVec3 f1 = kly_v3_norm(kly_v3_sub(pb, pa));
    KlyVec3 w = frame_apply(fn, f1, kly_v3_cross(fn, f1), off, 1.0f);
    part_smooth_frame(v0, n0, bd, &n, &t1, &t2);
    return kly_v3(kly_v3_dot(w, n), kly_v3_dot(w, t1), kly_v3_dot(w, t2));
}

static bool part_mirrored(const PartCache *e) {
    if (!e->f->desc.mirror) return false;
    for (uint32_t r = 0; r < e->f->desc.ring_count; ++r)
        if (e->ring[r] >= 0 && char_ring_mirror(e->ring[r]) == e->ring[r]) return false; /* (a mid-plane part) */
    return true;
}

/* The description's parts this bake draws (at most CHAR_PART_MAX of those
 * the library has and that load), in its order; each read once while the
 * library is set. */
static void parts_resolve(KlyCharBaker *bk, const KlyCharacter *c) {
    const CharBase *b = bk->b;
    bk->part_n = 0;
    bk->part_live = c->live_morphs;
    uint64_t key = kly_hash_u64(c->live_morphs);
    for (uint32_t i = 0; bk->lib && i < c->parts.len && bk->part_n < CHAR_PART_MAX; ++i) {
        const KlyCharPart *cp = &c->parts.data[i];
        const KlyCharPartDesc *d = kly_char_library_find_part(bk->lib, cp->id);
        if (!d) continue;
        int32_t at = -1;
        for (uint32_t k = 0; k < bk->pcache.len && at < 0; ++k)
            if (!strcmp(bk->pcache.data[k].id, d->id)) at = (int32_t)k;
        if (at < 0) {
            PartCache *e = kly_vec_push_zero(&bk->pcache);
            snprintf(e->id, sizeof e->id, "%s", d->id);
            e->f = d->path ? char_part_read(d->path, b->hash, b->nv) : NULL;
            for (uint32_t r = 0; e->f && r < e->f->desc.ring_count; ++r) {
                int id = char_ring_find(e->f->desc.rings[r]);
                e->ring[r] = (int8_t)(id >= 0 && b->rings[id].loop.len ? id : -1);
                if (e->ring[r] < 0 && e->f->desc.kind == KLY_CHAR_PART_REPLACE) {
                    kly_log_warn("character part %s: ring %s isn't in the base", e->id, e->f->desc.rings[r]);
                    char_part_free(e->f);
                    e->f = NULL;
                }
            }
            at = (int32_t)(bk->pcache.len - 1);
        }
        if (!bk->pcache.data[at].f) continue;
        uint32_t s = bk->part_n++;
        bk->part_of[s] = (uint32_t)at;
        memcpy(bk->part_par[s], cp->params, sizeof bk->part_par[s]);
        bk->part_color[s] = cp->color;
        key = kly_hash_combine(key, kly_hash_cstr(d->id) + (uint64_t)at);
        /* baked parameters are in the bindings */
        if (!c->live_morphs) key = kly_hash_combine(key, kly_hash_bytes(cp->params, sizeof cp->params, 0x70617274));
    }
    key = kly_hash_combine(key, bk->part_n);
    if (key != bk->part_key) bk->bind_gen++;
    bk->part_key = key;
}

/* The parts' joint overrides on the scaled rest joints (jw), from the
 * body's rest (pw). */
static void part_joint_heads(const KlyCharBaker *bk, const KlyVec3 *pw, KlyVec3 *jw, KlyVec3 *tail, bool *on) {
    for (uint32_t s = 0; s < bk->part_n; ++s) {
        const PartCache *e = &bk->pcache.data[bk->part_of[s]];
        int sides = part_mirrored(e) ? 2 : 1;
        for (int side = 0; side < sides; ++side)
            for (uint32_t i = 0; !(bk->part_off[s] >> side & 1) && i < e->f->njovr; ++i) {
                const CharPartJovr *o = &e->f->jovr[i];
                int32_t j = part_side_joint(o->joint, side);
                CharBind h = part_side_bind(bk->b, &o->head, side);
                jw[j] = part_bind_eval(pw, &h, bk->scale);
                if (!tail) continue;
                CharBind t = part_side_bind(bk->b, &o->tail, side);
                tail[j] = kly_v3_sub(part_bind_eval(pw, &t, bk->scale), jw[j]);
                on[j] = true;
            }
    }
}

/* (with the overridden joints' tails, and which) */
static void part_joint_overrides(KlyCharBaker *bk) {
    memset(bk->jovr_on, 0, sizeof bk->jovr_on);
    part_joint_heads(bk, bk->pw, bk->jw, bk->jovr_tail, bk->jovr_on);
    for (int j = 0; j < J_COUNT; ++j)
        bk->jovr_delta[j] = bk->jovr_on[j] ? kly_v3_sub(bk->jw[j], kly_v3_scale(bk->ju[j], bk->scale)) : kly_v3(0, 0, 0);
}

/* Centres of rotation with the joint overrides: a body vertex's centre
 * moves by its joints' overrides, weighted by its skin (as the centres
 * follow the joints macros move). */
static void part_override_centers(KlyCharBaker *bk, KlyVec3 *cor) {
    bool any = false;
    for (int j = 0; j < J_COUNT; ++j) any = any || bk->jovr_on[j];
    if (!any || !cor) return;
    for (uint32_t r = 0; r < bk->b->nr; ++r) {
        const CharSkinW *sw = &bk->o_skin.data[r];
        for (int k = 0; k < 4; ++k)
            if (sw->j[k] < J_COUNT && bk->jovr_on[sw->j[k]] && sw->w[k] > 0)
                cor[r] = kly_v3_add(cor[r], kly_v3_scale(bk->jovr_delta[sw->j[k]], sw->w[k]));
    }
}

/* The sides of the replace parts a limb difference reaches (face_removed
 * holds the cuts' faces): one that cuts any of a ring's far faces, or the
 * ring itself, keeps the limb as the description chose it. */
static void part_sides_cut(KlyCharBaker *bk) {
    const CharBase *b = bk->b;
    for (uint32_t s = 0; s < bk->part_n; ++s) {
        const PartCache *e = &bk->pcache.data[bk->part_of[s]];
        bk->part_off[s] = 0;
        if (e->f->desc.kind != KLY_CHAR_PART_REPLACE) continue;
        int sides = part_mirrored(e) ? 2 : 1;
        for (int side = 0; side < sides; ++side)
            for (uint32_t r = 0; r < e->f->desc.ring_count; ++r) {
                const CharRing *rg = &b->rings[side ? char_ring_mirror(e->ring[r]) : e->ring[r]];
                bool cut = false;
                for (uint32_t k = 0; k < rg->far.len && !cut; ++k) cut = bk->face_removed[rg->far.data[k]] != 0;
                if (cut) bk->part_off[s] |= (uint8_t)(1u << side);
            }
    }
}

/* Replace parts remove their rings' far faces (set to 1 in mask). */
static void part_faces_mark(const KlyCharBaker *bk, uint8_t *mask) {
    const CharBase *b = bk->b;
    for (uint32_t s = 0; s < bk->part_n; ++s) {
        const PartCache *e = &bk->pcache.data[bk->part_of[s]];
        if (e->f->desc.kind != KLY_CHAR_PART_REPLACE) continue;
        int sides = part_mirrored(e) ? 2 : 1;
        for (int side = 0; side < sides; ++side)
            for (uint32_t r = 0; !(bk->part_off[s] >> side & 1) && r < e->f->desc.ring_count; ++r) {
                int g = side ? char_ring_mirror(e->ring[r]) : e->ring[r];
                const CharRing *rg = &b->rings[g];
                for (uint32_t k = 0; k < rg->far.len; ++k) mask[rg->far.data[k]] = 1;
            }
    }
}

static void part_faces_removed(KlyCharBaker *bk) { part_faces_mark(bk, bk->face_removed); }

/* The holes replace parts make in what covers the body (garments and worn
 * clothes cut round their rings; char_holes_create): into bk->holes, NULL
 * without any. */
static void part_holes(KlyCharBaker *bk) {
    const CharBase *b = bk->b;
    U32Vec rings = { 0 };
    for (uint32_t s = 0; s < bk->part_n; ++s) {
        const PartCache *e = &bk->pcache.data[bk->part_of[s]];
        if (e->f->desc.kind != KLY_CHAR_PART_REPLACE) continue;
        int sides = part_mirrored(e) ? 2 : 1;
        for (int side = 0; side < sides; ++side)
            for (uint32_t r = 0; !(bk->part_off[s] >> side & 1) && r < e->f->desc.ring_count; ++r)
                kly_vec_push(&rings, (uint32_t)(side ? char_ring_mirror(e->ring[r]) : e->ring[r]));
    }
    if (!rings.len) {
        char_holes_free(bk->holes);
        bk->holes = NULL;
        kly_free(bk->holes_rm);
        bk->holes_rm = NULL;
        kly_vec_free(&rings);
        return;
    }
    uint8_t *rm = kly_calloc(b->nf ? b->nf : 1, 1);
    part_faces_mark(bk, rm);
    /* kept while the rings and the faces marked are (the base and the
     * helper table are the same for the baker's life: the table is made
     * from the base alone, once) */
    bool same = bk->holes && bk->holes_rm && bk->holes_rings.len == rings.len &&
                !memcmp(bk->holes_rings.data, rings.data, sizeof(uint32_t) * rings.len) && !memcmp(bk->holes_rm, rm, b->nf);
#ifndef NDEBUG
    if (same) {
        CharHoles *h = char_holes_create(b, rings.data, rings.len, rm, helper_body(bk));
        KLY_ASSERT(char_holes_same(b, h, bk->holes));
        char_holes_free(h);
    }
#endif
    if (same) {
        kly_free(rm);
        kly_vec_free(&rings);
        return;
    }
    char_holes_free(bk->holes);
    bk->holes = char_holes_create(b, rings.data, rings.len, rm, helper_body(bk));
    bk->holes_gen++;
    kly_vec_free(&bk->holes_rings);
    bk->holes_rings = rings;
    kly_free(bk->holes_rm);
    bk->holes_rm = rm;
}

#ifndef NDEBUG
static bool vec_same(const void *a, const void *b, uint32_t na, uint32_t nb, size_t sz) { return na == nb && (!na || !memcmp(a, b, sz * na)); }
#define VEC_SAME(x, y) vec_same((x).data, (y).data, (x).len, (y).len, sizeof *(x).data)
static bool attach_same(const CharAttach *x, const CharAttach *y) {
    return x->material == y->material && f32_bits(x->min_gap) == f32_bits(y->min_gap) && VEC_SAME(x->p, y->p) && VEC_SAME(x->uv, y->uv) &&
           VEC_SAME(x->tri, y->tri) && VEC_SAME(x->bind, y->bind) && VEC_SAME(x->weld, y->weld) && VEC_SAME(x->col, y->col) &&
           VEC_SAME(x->dir, y->dir) && VEC_SAME(x->tri_lod[0], y->tri_lod[0]) && VEC_SAME(x->tri_lod[1], y->tri_lod[1]) &&
           VEC_SAME(x->tri_face, y->tri_face);
}
static bool wear_same(const CharWear *x, const CharWear *y) {
    if (!x || !y) return x == y;
    return x->nv == y->nv && x->ntri == y->ntri && x->nhide == y->nhide && !memcmp(&x->scale, &y->scale, sizeof x->scale) &&
           vec_same(x->bind, y->bind, x->nv, y->nv, sizeof(CharBind)) && vec_same(x->uv, y->uv, x->nv, y->nv, sizeof(KlyVec2)) &&
           vec_same(x->weld, y->weld, x->nv, y->nv, sizeof(uint32_t)) && vec_same(x->tri, y->tri, 3 * x->ntri, 3 * y->ntri, sizeof(uint32_t));
}
#endif

/* Garment g cut round the holes (bk->holes, not NULL) into garment_cut[g]:
 * whether anything was cut. Made again only when the holes or the
 * garment's attachment are (debug builds check a kept one against making
 * it). */
static bool garment_cut_make(KlyCharBaker *bk, int g) {
    uint64_t key = (uint64_t)bk->holes_gen << 32 | bk->garment_gen[g];
    if (bk->garment_cut_key[g] == key) {
#ifndef NDEBUG
        CharAttach t;
        bool r = attach_cut(bk->b, &bk->garment[g], bk->holes, CHAR_GARMENT_BIND_PARTS, &t);
        KLY_ASSERT(r == bk->garment_cut_res[g] && attach_same(&t, &bk->garment_cut[g]));
        attach_free(&t);
#endif
        return bk->garment_cut_res[g];
    }
    attach_free(&bk->garment_cut[g]);
    bool r = attach_cut(bk->b, &bk->garment[g], bk->holes, CHAR_GARMENT_BIND_PARTS, &bk->garment_cut[g]);
    const CharAttach *ca = &bk->garment_cut[g];
    bk->garment_cut_h[g] =
        r ? hash_bytes(hash_bytes(ca->p.len, ca->p.data, sizeof(KlyVec3) * ca->p.len), ca->tri.data, sizeof(uint32_t) * ca->tri.len) : 0;
    bk->garment_cut_res[g] = r;
    bk->garment_cut_key[g] = key;
    return r;
}

/* Wear item e cut round the holes (bk->holes, not NULL; NULL: nothing
 * cut), made again only when the holes are (an entry's item never
 * changes). */
static const CharWear *wear_cut(KlyCharBaker *bk, WearCache *e) {
    if (e->cut_gen == bk->holes_gen) {
#ifndef NDEBUG
        CharWear *t = char_wear_cut(bk->b, e->w, bk->holes);
        KLY_ASSERT(wear_same(t, e->cut));
        char_wear_free(t);
#endif
        return e->cut;
    }
    char_wear_free(e->cut);
    e->cut = char_wear_cut(bk->b, e->w, bk->holes);
    e->cut_gen = bk->holes_gen;
    return e->cut;
}

/* Whether a part on the character can't be worn with garment kind g (its
 * conflicts list "garment_<id>"). */
static bool part_conflicts_garment(const KlyCharBaker *bk, int g) {
    char id[KLY_CHAR_WEAR_ID_MAX];
    snprintf(id, sizeof id, "garment_%s", kly_char_garment_id((KlyCharGarmentKind)g));
    for (uint32_t s = 0; s < bk->part_n; ++s) {
        const KlyCharPartDesc *d = &bk->pcache.data[bk->part_of[s]].f->desc;
        for (uint32_t i = 0; i < d->conflict_count; ++i)
            if (!strcmp(d->conflicts[i], id)) return true;
    }
    return false;
}

/* The garments worn (per kind): the character's, and the cover layer
 * where anatomy isn't baked. */
static void garments_worn(const KlyCharacter *c, bool nudity, const KlyCharBakeOptions *opt, bool *wear) {
    memset(wear, 0, sizeof(bool) * KLY_CHAR_GARMENT_COUNT);
    for (uint32_t i = 0; i < c->garments.len; ++i) wear[c->garments.data[i].kind] = true;
    if (!nudity && opt->gates.cover == KLY_CHAR_COVER_UNDERWEAR) {
        wear[KLY_CHAR_GARMENT_BRIEFS] = true;
        if (c->cover_top) wear[KLY_CHAR_GARMENT_TOP] = true;
    }
}

/* Per body face, 1 where a worn item's HIDE has it (NULL: none hides any). */
static uint8_t *worn_faces(const KlyCharBaker *bk) {
    uint8_t *worn = NULL;
    for (uint32_t k = 0; k < bk->wear_n; ++k) {
        const CharWear *w = bk->wcache.data[bk->wear_of[k]].w;
        if (!w->nhide) continue;
        if (!worn) worn = kly_calloc(bk->b->nf ? bk->b->nf : 1, 1);
        for (uint32_t i = 0; i < w->nhide; ++i) worn[w->hide[i]] = 1;
    }
    return worn;
}

/* Garment g's attachment at its rank (kept while the rank is). */
static void garment_make(KlyCharBaker *bk, int g, uint32_t rank) {
    if (bk->garment_valid[g] && bk->garment_rank[g] == rank) return;
    attach_free(&bk->garment[g]);
    bk->garment_ok[g] = attach_garment(bk->b, (KlyCharGarmentKind)g, rank, &bk->garment[g]);
    bk->garment_rank[g] = rank;
    bk->garment_valid[g] = true;
    bk->garment_gen[g]++;
    bk->bind_gen++;
}

/* The feet (bit per side) a shoe will be drawn on this bake, as the
 * garments' pass decides it (needs the faces removed and the holes):
 * none where shoes aren't worn, a part conflicts with them, a replace
 * part's hole takes them (shoes over hooves) or worn clothes cover them;
 * else the feet a limb difference leaves. */
static unsigned shoe_feet(KlyCharBaker *bk, const bool *wear) {
    const int g = KLY_CHAR_GARMENT_SHOES;
    if (!wear[g]) return 0;
    uint32_t layer = kly_char_garment_layer((KlyCharGarmentKind)g), rank = 0;
    for (int k = 0; k < KLY_CHAR_GARMENT_COUNT; ++k) {
        uint32_t l = kly_char_garment_layer((KlyCharGarmentKind)k);
        rank += wear[k] && (l < layer || (l == layer && k < g));
    }
    garment_make(bk, g, rank);
    const CharAttach *a = &bk->garment[g];
    if (!bk->garment_ok[g] || !a->tri.len || !char_shoe_is(a) || part_conflicts_garment(bk, g)) return 0;
    if (bk->holes && garment_cut_make(bk, g)) return 0;
    uint8_t *worn = worn_faces(bk);
    bool covered = garment_covered(a, worn);
    kly_free(worn);
    return covered ? 0 : char_shoe_kept(a, bk->face_removed);
}

/* The body render vertex drawn for welded vertex v: its corner in the
 * first face round it that is kept (else the first face). */
static uint32_t part_alias_render(const CharBase *b, const uint8_t *face_removed, uint32_t v, KlyVec2 uv) {
    uint32_t pick = UINT32_MAX;
    /* (the corner with the part's UV there, when one has it: a vertex on
     * the body's UV seam, copied on each side of it) */
    for (uint32_t k = b->vf_start[v]; k < b->vf_start[v + 1]; ++k) {
        uint32_t f = b->vf_list[k];
        for (int q = 0; q < 4; ++q) {
            uint32_t r = b->corner_r[4 * f + (uint32_t)q];
            if (b->quads[4 * f + q] == v && !face_removed[f] && fabsf(b->r_uv[r].x - uv.x) <= 1e-5f && fabsf(b->r_uv[r].y - uv.y) <= 1e-5f)
                return r;
        }
    }
    for (uint32_t k = b->vf_start[v]; k < b->vf_start[v + 1]; ++k) {
        uint32_t f = b->vf_list[k];
        for (int q = 0; q < 4; ++q) {
            if (b->quads[4 * f + q] != v) continue;
            if (pick == UINT32_MAX || !face_removed[f]) pick = b->corner_r[4 * f + q];
            if (!face_removed[f]) return pick;
        }
    }
    return pick;
}

/* A bone's mirrored name: a last "L" or "R" after '_' or '.' swapped,
 * else ".R" appended. */
static void part_bone_name(char *dst, size_t cap, const char *name, int side) {
    snprintf(dst, cap, "%s", name);
    if (!side) return;
    size_t n = strlen(dst);
    if (n >= 2 && (dst[n - 2] == '_' || dst[n - 2] == '.') && strchr("LRlr", dst[n - 1])) {
        dst[n - 1] = dst[n - 1] == 'L' ? 'R' : dst[n - 1] == 'R' ? 'L' : dst[n - 1] == 'l' ? 'r' : 'l';
        return;
    }
    if (n + 2 >= cap) n = cap - 3;
    dst[n] = '.', dst[n + 1] = 'R', dst[n + 2] = 0;
}

/* The parts' bones after the joints so far (bk->joint_count; their
 * chains as strands), then their meshes (bound parts). */
static void part_instances(KlyCharBaker *bk) {
    const CharBase *b = bk->b;
    float S = bk->scale;
    bk->pinst_n = 0;
    bk->part_joint0 = bk->joint_count;
    for (uint32_t s = 0; s < bk->part_n; ++s) {
        const PartCache *e = &bk->pcache.data[bk->part_of[s]];
        const CharPartFile *f = e->f;
        int sides = part_mirrored(e) ? 2 : 1;
        for (int side = 0; side < sides; ++side) {
            if (bk->part_off[s] >> side & 1) continue;
            PartInst *pi = &bk->pinst[bk->pinst_n++];
            pi->slot = s, pi->side = (uint8_t)side, pi->part = -1;
            pi->joint0 = bk->joint_count;
            pi->nbone = bk->joint_count + f->nbone <= BAKE_JOINT_MAX ? f->nbone : 0;
            if (pi->nbone < f->nbone)
                kly_log_warn("character part %s: its %u bones don't fit the skeleton (%u of %u joints used); its vertices "
                             "hang on the joint it hangs from",
                             f->desc.id, f->nbone, bk->joint_count, BAKE_JOINT_MAX);
            /* bones */
            for (uint32_t i = 0; i < pi->nbone; ++i) {
                const CharPartBone *bn = &f->bone[i];
                uint32_t h = pi->joint0 + i - J_COUNT;
                CharBind hb = part_side_bind(b, &bn->head, side), tb = part_side_bind(b, &bn->tail, side);
                bk->hj[h].pos = part_bind_eval(bk->pw, &hb, S);
                bk->hj[h].tail = kly_v3_sub(part_bind_eval(bk->pw, &tb, S), bk->hj[h].pos);
                bk->hj[h].parent = bn->parent < J_COUNT ? part_side_joint(bn->parent, side) : (int32_t)pi->joint0 + bn->parent - J_COUNT;
                part_bone_name(bk->joint_names[h], sizeof bk->joint_names[h], bn->name, side);
            }
            bk->joint_count += pi->nbone;
            /* chains: runs of bones with one id */
            for (uint32_t i = 0; i < pi->nbone;) {
                uint8_t ch = f->bone[i].chain;
                uint32_t n = 1;
                while (ch != CHAR_PART_NO_CHAIN && i + n < pi->nbone && f->bone[i + n].chain == ch) n++;
                if (ch != CHAR_PART_NO_CHAIN && bk->nstrand < BAKE_STRAND_MAX)
                    bk->o_strand[bk->nstrand++] = (KlyCharStrand){ pi->joint0 + i, n, 0.02f * S, 0.08f, true };
                else if (ch != CHAR_PART_NO_CHAIN)
                    kly_log_warn("character part %s: more than %u strands; a chain of it stays rigid", f->desc.id, BAKE_STRAND_MAX);
                i += n;
            }
            /* the mesh */
            CharPart *p = kly_vec_push_zero(&bk->parts);
            pi->part = (int32_t)(bk->parts.len - 1);
            p->material = (uint8_t)(f->desc.material ? MAT_PART + (int)s : MAT_SKIN);
            p->kind = PART_BOUND;
            p->min_gap = 0;
            kly_vec_resize(&p->p, f->nv);
            kly_vec_resize(&p->n, f->nv);
            kly_vec_resize(&p->uv, f->nv);
            kly_vec_resize(&p->skin, f->nv);
            kly_vec_resize(&p->bind, f->nv);
            kly_vec_resize(&p->alias, f->nv);
            if (f->weld) {
                kly_vec_resize(&p->weld, f->nv);
                memcpy(p->weld.data, f->weld, sizeof(uint32_t) * f->nv);
            }
            for (uint32_t v = 0; v < f->nv; ++v) p->bind.data[v] = part_side_bind(b, &f->bind[v], side);
            if (f->blend) {
                kly_vec_resize(&p->bind2, f->nv);
                kly_vec_resize(&p->blend, f->nv);
                for (uint32_t v = 0; v < f->nv; ++v) {
                    p->bind2.data[v] = part_side_bind(b, &f->bind2[v], side);
                    p->blend.data[v] = f->blend[v];
                }
            }
            /* parameters not live: in the offsets */
            for (uint32_t t = 0; !bk->part_live && t < f->ntgt; ++t) {
                const CharPartTarget *tg = &f->tgt[t];
                float w = bk->part_par[s][tg->param];
                for (uint32_t k = 0; w != 0 && k < tg->n; ++k) {
                    CharBind *bd = &p->bind.data[tg->idx[k]];
                    bd->off = kly_v3_add(bd->off, kly_v3_scale(part_side_delta(tg->d[k], side), w));
                }
            }
            /* a blended part: its face bindings (not the blend triangle's,
             * which carries the far vertices as one piece) in their smooth
             * frames, so the fade between the two doesn't print the
             * body's facets on another body */
            if (f->blend) {
                const CharBind *tri = NULL;
                for (uint32_t v = 0; v < f->nv && !tri; ++v)
                    if (f->blend[v] > 0) tri = &p->bind2.data[v];
                if (!bk->n0) {
                    bk->n0 = kly_alloc(sizeof(KlyVec3) * b->nv);
                    char_vertex_normals(b->nv, b->v0, b->nf, b->quads, bk->n0);
                }
                kly_vec_resize(&p->smooth, f->nv);
                for (uint32_t v = 0; v < f->nv; ++v) {
                    CharBind *bd = &p->bind.data[v];
                    p->smooth.data[v] = bd->kind == BIND_TRIANGLE && tri && !(bd->a == tri->a && bd->b == tri->b && bd->c == tri->c);
                    if (p->smooth.data[v]) bd->off = part_smooth_offset(b->v0, bk->n0, bd, bd->off);
                }
            }
            for (uint32_t v = 0; v < f->nv; ++v) {
                const CharBind *bd = &p->bind.data[v];
                p->p.data[v] = p->smooth.len && p->smooth.data[v] ? part_bind_eval_smooth(bk->pw, bk->nw, bd, S) : part_bind_eval(bk->pw, bd, S);
                if (f->blend && f->blend[v] > 0)
                    p->p.data[v] = kly_v3_lerp(p->p.data[v], part_bind_eval(bk->pw, &p->bind2.data[v], S), f->blend[v]);
                p->uv.data[v] = p->material == MAT_SKIN ? part_side_uv(b, &f->bind[v], f->uv[v], side) : f->uv[v];
                p->alias.data[v] = bd->kind == BIND_VERTEX ? part_alias_render(b, bk->face_removed, bd->a, f->uv[v]) : UINT32_MAX;
                CharSkinW *sw = &p->skin.data[v];
                if (bd->kind == BIND_VERTEX) {
                    for (int k = 0; k < 4; ++k) sw->j[k] = b->sj[bd->a][k], sw->w[k] = b->sw[bd->a][k];
                } else if (f->skin) {
                    *sw = f->skin[v];
                    for (int k = 0; k < 4; ++k) {
                        uint32_t j = sw->j[k];
                        if (j >= J_COUNT) {
                            /* a bone that didn't fit: its part's root joint */
                            uint32_t bi = j - J_COUNT;
                            while (bi >= pi->nbone && f->bone[bi].parent >= J_COUNT) bi = (uint32_t)(f->bone[bi].parent - J_COUNT);
                            j = bi < pi->nbone ? pi->joint0 + bi : (uint32_t)part_side_joint(f->bone[bi].parent, side);
                        } else
                            j = (uint32_t)part_side_joint((int32_t)j, side);
                        sw->j[k] = (uint16_t)j;
                    }
                } else {
                    CharBind m = { BIND_MHCLO, bd->a, bd->b, bd->c, 1.0f - bd->u - bd->v, bd->u, { 0, 0, 0 }, bd->v };
                    char_wear_skin(b, &m, sw);
                }
            }
            kly_vec_resize(&p->tri, 3 * f->ntri);
            for (uint32_t t = 0; t < f->ntri; ++t) {
                const uint32_t *q = &f->tri[3 * t];
                /* (the mirror image winds the other way) */
                p->tri.data[3 * t] = q[0];
                p->tri.data[3 * t + 1] = side ? q[2] : q[1];
                p->tri.data[3 * t + 2] = side ? q[1] : q[2];
            }
            if (f->own_n) {
                p->own_mat = (uint8_t)(MAT_PART + (int)s);
                p->own_idx = 3 * f->own_n;
            }
            part_normals(p);
            /* a vertex on the body's own surface (bound to a body triangle
             * at offset zero, not blended: a copy of the skin, the start of
             * a root over the faces the part removes) shades as the body
             * does there (its normals interpolated), so the part's first
             * rows show no shading step at the seam */
            for (uint32_t v = 0; v < f->nv; ++v) {
                const CharBind *bd = &p->bind.data[v];
                if (bd->kind != BIND_TRIANGLE || (f->blend && f->blend[v] > 0) || kly_v3_len2(bd->off) > 1e-10f) continue;
                KlyVec3 n = kly_v3_add(kly_v3_add(kly_v3_scale(bk->nw[bd->a], 1.0f - bd->u - bd->v), kly_v3_scale(bk->nw[bd->b], bd->u)),
                                       kly_v3_scale(bk->nw[bd->c], bd->v));
                if (kly_v3_len2(n) > 0) p->n.data[v] = kly_v3_norm(n);
            }
        }
    }
}

/* Live part parameters: one shape morph per part parameter with a target
 * (both sides of a mirrored part), its deltas the target's offsets turned
 * into each vertex's frame on this bake's body, its normal deltas the
 * part's normals made again on the moved vertices. Weight: the parameter. */
static void part_param_morphs(KlyCharBaker *bk, MorphScratch *ms, const uint32_t *part_first, uint32_t out_nv) {
    if (!bk->part_live) return;
    float S = bk->scale;
    for (uint32_t s = 0; s < bk->part_n; ++s) {
        const PartCache *e = &bk->pcache.data[bk->part_of[s]];
        const CharPartFile *f = e->f;
        for (uint32_t t = 0; t < f->ntgt; ++t) {
            const CharPartTarget *tg = &f->tgt[t];
            if (!tg->n) continue;
            for (uint32_t ii = 0; ii < bk->pinst_n; ++ii) {
                const PartInst *pi = &bk->pinst[ii];
                if (pi->slot != s || pi->part < 0) continue;
                const CharPart *p = &bk->parts.data[pi->part];
                uint32_t o0 = part_first[pi->part];
                CharPart tmp = { 0 };
                kly_vec_resize(&tmp.p, p->p.len);
                memcpy(tmp.p.data, p->p.data, sizeof(KlyVec3) * p->p.len);
                kly_vec_resize(&tmp.tri, p->tri.len);
                memcpy(tmp.tri.data, p->tri.data, sizeof(uint32_t) * p->tri.len);
                kly_vec_resize(&tmp.n, p->p.len);
                for (uint32_t k = 0; k < tg->n; ++k) {
                    uint32_t v = tg->idx[k];
                    KlyVec3 d = part_side_delta(tg->d[k], pi->side);
                    if (p->smooth.len && p->smooth.data[v]) {
                        /* (in the smooth frame, as the re-bake's offsets are) */
                        KlyVec3 fn, f1, f2;
                        part_smooth_frame(bk->pw, bk->nw, &p->bind.data[v], &fn, &f1, &f2);
                        d = frame_apply(fn, f1, f2, part_smooth_offset(bk->b->v0, bk->n0, &p->bind.data[v], d), S);
                    } else
                        d = part_frame_vec(bk->pw, &p->bind.data[v], d, S);
                    tmp.p.data[v] = kly_v3_add(tmp.p.data[v], d);
                    uint32_t o = o0 + v;
                    if (!ms->rm[o]) {
                        ms->rm[o] = 1;
                        kly_vec_push(&ms->marked, o);
                    }
                    ms->ro[o] = d;
                }
                part_normals(&tmp);
                for (uint32_t v = 0; v < p->p.len; ++v) {
                    KlyVec3 dn = kly_v3_sub(tmp.n.data[v], p->n.data[v]);
                    if (dn.x == 0 && dn.y == 0 && dn.z == 0) continue;
                    uint32_t o = o0 + v;
                    if (!ms->rm[o]) {
                        ms->rm[o] = 1;
                        ms->ro[o] = kly_v3(0, 0, 0);
                        kly_vec_push(&ms->marked, o);
                    }
                    ms->rn[o] = dn;
                }
                part_free(&tmp);
            }
            char *name = bk->part_morph_names[s][tg->param];
            snprintf(name, sizeof bk->part_morph_names[s][tg->param], "part.%s.%s", f->desc.id, f->desc.params[tg->param].name);
            emit_morph(bk, ms, name, KLY_CHAR_MORPH_SHAPE, -1, bk->part_par[s][tg->param], out_nv);
            kly_vec_push(ms->otarget, PART_TARGET_TAG | s << 4 | tg->param);
        }
    }
}

/* The seams' normals: each body vertex a part's seam alias draws gets
 * the normal of the triangles drawn round it (the body's kept faces and
 * the part's, each weighted by its angle at the vertex, summed in index
 * order), on every render vertex of it, so body and part shade as one
 * surface across the seam. (By angle, not area: a part whose first rows
 * lie on the faces it removes, in strips narrower than those faces, then
 * gives the seam the body's own normal there, with no shading step.) */
/* The angle at p of the triangle p, q, r (radians; 0 when degenerate). */
static float seam_angle(KlyVec3 p, KlyVec3 q, KlyVec3 r) {
    KlyVec3 u = kly_v3_sub(q, p), v = kly_v3_sub(r, p);
    float s = kly_v3_len(kly_v3_cross(u, v)), c = kly_v3_dot(u, v);
    return s > 0 || c > 0 ? cm_atan2(s, c) : 0.0f;
}

static void part_seam_normals(KlyCharBaker *bk, uint32_t nidx) {
    const CharBase *b = bk->b;
    bool any = false;
    for (uint32_t ii = 0; ii < bk->pinst_n && !any; ++ii) {
        const PartInst *pi = &bk->pinst[ii];
        const CharPart *p = pi->part >= 0 ? &bk->parts.data[pi->part] : NULL;
        for (uint32_t v = 0; p && v < p->alias.len && !any; ++v) any = p->alias.data[v] != UINT32_MAX;
    }
    if (!any) return;
    uint8_t *seam = kly_calloc(b->nv, 1);
    KlyVec3 *acc = kly_calloc(b->nv, sizeof(KlyVec3));
    for (uint32_t ii = 0; ii < bk->pinst_n; ++ii) {
        const PartInst *pi = &bk->pinst[ii];
        if (pi->part < 0) continue;
        const CharPart *p = &bk->parts.data[pi->part];
        for (uint32_t v = 0; v < p->alias.len; ++v)
            if (p->alias.data[v] != UINT32_MAX) seam[b->r_geo[p->alias.data[v]]] = 1;
    }
    const uint32_t *ix = bk->o_idx.data;
    const KlyVec3 *pos = bk->o_pos.data;
    for (uint32_t t = 0; t + 3 <= nidx; t += 3) {
        bool touch = false;
        for (int k = 0; k < 3 && !touch; ++k) touch = ix[t + k] < b->nr && seam[b->r_geo[ix[t + k]]];
        if (!touch) continue;
        KlyVec3 a = pos[ix[t]], c1 = pos[ix[t + 1]], c2 = pos[ix[t + 2]];
        KlyVec3 n = kly_v3_norm(kly_v3_cross(kly_v3_sub(c1, a), kly_v3_sub(c2, a)));
        for (int k = 0; k < 3; ++k)
            if (ix[t + k] < b->nr && seam[b->r_geo[ix[t + k]]]) {
                uint32_t g = b->r_geo[ix[t + k]];
                acc[g] = kly_v3_add(acc[g], kly_v3_scale(n, seam_angle(pos[ix[t + k]], pos[ix[t + (k + 1) % 3]], pos[ix[t + (k + 2) % 3]])));
            }
    }
    for (uint32_t r = 0; r < b->nr; ++r) {
        uint32_t g = b->r_geo[r];
        if (seam[g] && kly_v3_len2(acc[g]) > 0) bk->o_nrm.data[r] = kly_v3_norm(acc[g]);
    }
    kly_free(seam);
    kly_free(acc);
}

/* A part parameter morph's weight for description c (its part by id). */
static float part_morph_weight(const KlyCharBaker *bk, const KlyCharacter *c, uint32_t tag) {
    uint32_t s = (tag & ~PART_TARGET_TAG) >> 4, k = tag & 15u;
    if (s >= bk->part_n) return 0;
    int32_t i = kly_char_find_part(c, bk->pcache.data[bk->part_of[s]].id);
    return i >= 0 ? c->parts.data[i].params[k] : 0.0f;
}

static uint64_t hair_key(const KlyCharHair *h) {
    uint64_t k = kly_hash_u64((uint64_t)h->style + 1);
    k = kly_hash_combine(k, (uint64_t)(int64_t)(h->length * 1000.0f));
    k = kly_hash_combine(k, (uint64_t)(int64_t)(h->volume * 1000.0f));
    k = kly_hash_combine(k, (uint64_t)(int64_t)(h->coil * 1000.0f));
    k = kly_hash_combine(k, (uint64_t)(int64_t)(h->clump * 1000.0f));
    k = kly_hash_combine(k, (uint64_t)(int64_t)(h->shrinkage * 1000.0f));
    /* the cut's recipe */
    k = kly_hash_combine(k, (uint64_t)(int64_t)(h->part * 1000.0f));
    k = kly_hash_combine(k, (uint64_t)(int64_t)(h->fringe * 1000.0f));
    k = kly_hash_combine(k, (uint64_t)(int64_t)(h->top * 1000.0f));
    k = kly_hash_combine(k, (uint64_t)(int64_t)(h->front * 1000.0f));
    return k;
}

/* ---- the morph stage over the targets ---- */

typedef struct MorphTask {
    uint32_t t;
    int expr;
    KlyCharMorphKind kind;
    float weight;
    int32_t drv[2]; /* correctives: the driving expressions' morphs */
} MorphTask;
typedef KlyVec(MorphTask) MorphTaskVec;

/* Expressions and their correctives across re-bakes (MorphCache.c_*): a
 * target whose inputs are bit for bit the last bake's has the last bake's
 * output, so skeletal sliders (which move the body, not the face) and
 * face sliders (which move some faces) remake only what they touched; the
 * bytes are a fresh bake's either way. The jaw's shapes read the mouth's
 * parts and the live shapes the whole body: they are always made. */
static bool morph_cacheable(const MorphTask *tk) { return tk->kind != KLY_CHAR_MORPH_SHAPE; }
static bool is_jaw_expr(int expr) {
    return expr == EXPR_JAW_OPEN || expr == EXPR_JAW_FORWARD || expr == EXPR_JAW_LEFT || expr == EXPR_JAW_RIGHT || expr == EXPR_TONGUE_OUT;
}
/* What a jaw expression reads besides the body (whose moved vertices,
 * bindings and scale the cache checks as for every target): the jaw's
 * and tongue's parts (their place in the output, positions and normals),
 * the jaw joint, the mouth landmark and the fitted motion's offset as the
 * posture turns it (morph_finish). 0 for other targets. */
static uint64_t morph_jaw_key(const KlyCharBaker *bk, const MorphTask *tk, const CharTarget *t, const uint32_t *part_first) {
    if (!is_jaw_expr(tk->expr)) return 0;
    uint64_t h = kly_hash_u64(0x6a6177u);
    h = hash_bytes(h, &bk->scale, sizeof bk->scale);
    h = hash_bytes(h, &bk->jw[J_JAW], sizeof(KlyVec3));
    h = hash_bytes(h, &bk->lw[L_MOUTH], sizeof(KlyVec3));
    KlyVec3 jt = bk->posture_on ? posture_dir(bk, 4, t->jaw_t) : t->jaw_t;
    h = hash_bytes(h, &jt, sizeof jt);
    for (uint32_t pi = 0; pi < bk->parts.len; ++pi) {
        const CharPart *p = &bk->parts.data[pi];
        if (p->kind != PART_JAW && p->kind != PART_TONGUE) continue;
        h = kly_hash_combine(kly_hash_combine(kly_hash_combine(h, pi), part_first[pi]), ((uint64_t)p->kind << 32) | p->p.len);
        h = hash_bytes(h, p->p.data, sizeof(KlyVec3) * p->p.len);
        h = hash_bytes(h, p->n.data, sizeof(KlyVec3) * p->n.len);
    }
    return h | 1u;
}

static uint32_t f32_bits(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

static bool morph_cache_take(KlyCharBaker *bk, MorphScratch *ms, const CharTarget *tg, const MorphTask *tk) {
    MorphCache *mc = &bk->mcache[ms->tindex];
    if (!mc->c_valid || bk->mt_all || mc->c_mgen > bk->mt_base_gen || mc->c_scale != f32_bits(bk->scale) || mc->c_bind != ms->bind_key ||
        mc->c_gen != bk->bind_gen || mc->c_jaw != ms->jaw_key)
        return false;
    for (uint32_t i = 0; i < mc->c_reads.len; ++i)
        if (bk->mt_moved[mc->c_reads.data[i]]) return false;
    uint32_t first = ms->oidx->len, n = mc->c_idx.len;
    if (ms->sink) {
        /* copied once, straight into the bake's arrays (chunks_end) */
        ms->sink->hit = mc;
        n = 0;
    }
    kly_vec_resize(ms->oidx, first + n);
    kly_vec_resize(ms->opos, first + n);
    kly_vec_resize(ms->onrm, first + n);
    if (n) {
        memcpy(ms->oidx->data + first, mc->c_idx.data, sizeof(uint32_t) * n);
        memcpy(ms->opos->data + first, mc->c_pos.data, sizeof(KlyVec3) * n);
        memcpy(ms->onrm->data + first, mc->c_nrm.data, sizeof(KlyVec3) * n);
    }
    KlyCharMorph m = { 0 };
    m.name = tg->name;
    m.kind = tk->kind;
    m.param = -1;
    m.weight = tk->weight;
    m.count = mc->c_idx.len;
    m.indices = (const uint32_t *)(uintptr_t)first; /* fixed up once the arrays stop growing */
    kly_vec_push(ms->om, m);
    return true;
}

static void morph_cache_keep(KlyCharBaker *bk, MorphScratch *ms, const CharTarget *tg, const uint32_t *part_first) {
    MorphCache *mc = &bk->mcache[ms->tindex];
    const KlyCharMorph *m = &kly_vec_last(ms->om);
    uint32_t first = (uint32_t)(uintptr_t)m->indices, n = m->count;
    kly_vec_resize(&mc->c_idx, n);
    kly_vec_resize(&mc->c_pos, n);
    kly_vec_resize(&mc->c_nrm, n);
    if (n) {
        memcpy(mc->c_idx.data, ms->oidx->data + first, sizeof(uint32_t) * n);
        memcpy(mc->c_pos.data, ms->opos->data + first, sizeof(KlyVec3) * n);
        memcpy(mc->c_nrm.data, ms->onrm->data + first, sizeof(KlyVec3) * n);
    }
    kly_vec_clear(&mc->c_reads);
    if (!pair_small(tg))
        for (uint32_t i = 0; i < mc->ring2.len; ++i) kly_vec_push(&mc->c_reads, mc->ring2.data[i]);
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t o = mc->c_idx.data[i], pi = ms->part_of[o];
        if (pi == UINT32_MAX || o - part_first[pi] >= bk->parts.data[pi].bind.len) continue; /* (the jaw's parts: the jaw key) */
        uint32_t vs[9], nr = part_bind_reads(&bk->parts.data[pi], o - part_first[pi], vs);
        for (uint32_t k = 0; k < nr; ++k) kly_vec_push(&mc->c_reads, vs[k]);
    }
    mc->c_scale = f32_bits(bk->scale);
    mc->c_bind = ms->bind_key;
    mc->c_gen = bk->bind_gen;
    mc->c_jaw = ms->jaw_key;
    mc->c_mgen = bk->mt_gen;
    mc->c_valid = true;
}

static void morph_task_run(KlyCharBaker *bk, MorphScratch *ms, const MorphTask *tk, const uint32_t *part_first, uint32_t out_nv) {
    const CharTarget *tg = &bk->b->targets[tk->t];
    ms->tindex = (int32_t)tk->t;
    bool cache = morph_cacheable(tk);
    ms->jaw_key = cache ? morph_jaw_key(bk, tk, tg, part_first) : 0;
    bool took = cache && morph_cache_take(bk, ms, tg, tk);
#ifndef NDEBUG
    /* (a jaw expression taken is what making it gives) */
    if (took && ms->jaw_key) {
        const MorphCache *mc = &bk->mcache[ms->tindex];
        MorphVec *om = ms->om;
        U32Vec *oidx = ms->oidx;
        V3Vec *opos = ms->opos, *onrm = ms->onrm;
        MorphSink *sink = ms->sink;
        MorphVec tm = { 0 };
        U32Vec ti = { 0 };
        V3Vec tp = { 0 }, tn = { 0 };
        ms->om = &tm, ms->oidx = &ti, ms->opos = &tp, ms->onrm = &tn, ms->sink = NULL;
        build_morph(bk, ms, tg, tk->expr, bk->b->nr, part_first, out_nv, tk->kind, tk->weight);
        KLY_ASSERT(ti.len == mc->c_idx.len);
        KLY_ASSERT(memcmp(ti.data, mc->c_idx.data, sizeof(uint32_t) * ti.len) == 0);
        KLY_ASSERT(memcmp(tp.data, mc->c_pos.data, sizeof(KlyVec3) * ti.len) == 0);
        KLY_ASSERT(memcmp(tn.data, mc->c_nrm.data, sizeof(KlyVec3) * ti.len) == 0);
        kly_vec_free(&tm), kly_vec_free(&ti), kly_vec_free(&tp), kly_vec_free(&tn);
        ms->om = om, ms->oidx = oidx, ms->opos = opos, ms->onrm = onrm, ms->sink = sink;
    }
#endif
    if (!took) {
        build_morph(bk, ms, tg, tk->expr, bk->b->nr, part_first, out_nv, tk->kind, tk->weight);
        /* (kept while the stature holds: a drag that changes it, leg
         * length, remakes every target each time anyway) */
        if (cache && bk->scale_same) morph_cache_keep(bk, ms, tg, part_first);
        else if (cache) bk->mcache[ms->tindex].c_valid = false;
    }
    if (tk->kind != KLY_CHAR_MORPH_CORRECTIVE) return;
    KlyCharMorph *m = &kly_vec_last(ms->om);
    m->driver_count = tg->drv_n;
    for (uint32_t k = 0; k < tg->drv_n; ++k)
        m->drivers[k] = tk->drv[k], m->driver_lo[k] = tg->drv_lo[k], m->driver_peak[k] = tg->drv_peak[k], m->driver_hi[k] = tg->drv_hi[k];
}

typedef struct MorphJob {
    KlyCharBaker *bk;
    MorphScratch *ms;       /* per chunk */
    const MorphTask *tasks;
    uint32_t ntasks, nchunks, out_nv;
    const uint32_t *part_first;
    const uint32_t *order; /* the tasks, costliest first */
    _Atomic uint32_t next;
} MorphJob;

/* Each chunk takes the next task in cost order (a task's result depends on
 * nothing but the task: any chunk may build any target). */
static void morph_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    MorphJob *j = ctx;
    KLY_UNUSED(begin);
    KLY_UNUSED(end);
    MorphScratch *ms = &j->ms[chunk];
    for (uint32_t k; (k = atomic_fetch_add(&j->next, 1)) < j->ntasks;) {
        if (ms->cancel && atomic_load(ms->cancel)) break;
        uint32_t i = j->order[k];
        MorphSink *sk = &j->bk->msink[i];
        kly_vec_clear(&sk->m);
        kly_vec_clear(&sk->idx);
        kly_vec_clear(&sk->pos);
        kly_vec_clear(&sk->nrm);
        sk->hit = NULL;
        ms->om = &sk->m, ms->oidx = &sk->idx, ms->opos = &sk->pos, ms->onrm = &sk->nrm, ms->sink = sk;
        morph_task_run(j->bk, ms, &j->tasks[i], j->part_first, j->out_nv);
    }
}

/* The chunks' scratch for n tasks (the shared tables, read only, and each
 * chunk's own arrays; the first chunk's are ms's) and n sinks; the chunk
 * count. */
static uint32_t chunks_begin(KlyCharBaker *bk, const MorphScratch *ms, MorphScratch *cms, uint32_t n, uint32_t out_nv) {
    uint32_t nchunks = bk->jobs ? kly_jobs_worker_count(bk->jobs) + 1 : 1;
    if (nchunks > MORPH_CHUNKS) nchunks = MORPH_CHUNKS;
    if (nchunks > n) nchunks = n;
    if (!nchunks) nchunks = 1;
    const CharBase *b = bk->b;
    if (bk->msink_cap < n) {
        bk->msink = kly_realloc(bk->msink, sizeof(MorphSink) * n);
        memset(bk->msink + bk->msink_cap, 0, sizeof(MorphSink) * (n - bk->msink_cap));
        bk->msink_cap = n;
    }
    for (uint32_t c = 0; c < nchunks; ++c) {
        MorphScratch *x = &cms[c];
        *x = *ms;
        memset(&x->sup, 0, sizeof x->sup);
        memset(&x->ring, 0, sizeof x->ring);
        memset(&x->faces, 0, sizeof x->faces);
        memset(&x->touched, 0, sizeof x->touched);
        memset(&x->marked, 0, sizeof x->marked);
        memset(&x->sort_tmp, 0, sizeof x->sort_tmp);
        if (!c) continue;
        MorphChunk *mc = &bk->mchunk[c - 1];
        if (!mc->dw) {
            mc->dw = kly_calloc(b->nv + b->nh + 1, sizeof(KlyVec3)); /* (helpers too) */
            mc->dn = kly_calloc(b->nv ? b->nv : 1, sizeof(KlyVec3));
            mc->in_s = kly_calloc(b->nv + b->nh + 1, 1);
            mc->in_r = kly_calloc(b->nv ? b->nv : 1, 1);
            mc->fmark = kly_calloc(b->nf ? b->nf : 1, 1);
            mc->fcross = kly_alloc(sizeof(KlyVec3) * (b->nf ? b->nf : 1));
        }
        if (mc->out_cap < out_nv) {
            kly_free(mc->ro);
            kly_free(mc->rn);
            kly_free(mc->rm);
            kly_free(mc->bmark);
            mc->out_cap = bk->s_out_cap;
            mc->ro = kly_calloc(mc->out_cap, sizeof(KlyVec3));
            mc->rn = kly_calloc(mc->out_cap, sizeof(KlyVec3));
            mc->rm = kly_calloc(mc->out_cap, 1);
            mc->bmark = kly_calloc(mc->out_cap, 1);
        }
        x->dw = mc->dw, x->dn = mc->dn, x->in_s = mc->in_s, x->in_r = mc->in_r, x->fmark = mc->fmark, x->fcross = mc->fcross;
        x->ro = mc->ro, x->rn = mc->rn, x->rm = mc->rm, x->bmark = mc->bmark;
        x->cd = chunk_cd(bk, c);
    }
    return nchunks;
}

/* The sinks' entries copied to their places in the arrays (each to its
 * own range); with `fresh_only`, only those of targets made this bake (a
 * cache hit's are in place already). */
static void mh_mark(KlyCharBaker *bk, int a, size_t lo, size_t hi);
typedef struct SinkCopy {
    const MorphSink *sink;
    MorphScratch *ms;
    bool fresh_only;
} SinkCopy;
static void sink_copy(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    SinkCopy *c = ctx;
    KLY_UNUSED(chunk);
    for (uint32_t i = begin; i < end; ++i) {
        const MorphSink *sk = &c->sink[i];
        if (!sk->m.len || (c->fresh_only && sk->hit)) continue;
        const uint32_t *idx = sk->hit ? sk->hit->c_idx.data : sk->idx.data;
        const KlyVec3 *pos = sk->hit ? sk->hit->c_pos.data : sk->pos.data, *nrm = sk->hit ? sk->hit->c_nrm.data : sk->nrm.data;
        uint32_t k = sk->hit ? sk->hit->c_idx.len : sk->idx.len;
        if (!k) continue;
        memcpy(c->ms->oidx->data + sk->base, idx, sizeof(uint32_t) * k);
        memcpy(c->ms->opos->data + sk->base, pos, sizeof(KlyVec3) * k);
        memcpy(c->ms->onrm->data + sk->base, nrm, sizeof(KlyVec3) * k);
    }
}

/* A plain task's identity in the kept layout. */
static uint64_t plain_key(const MorphTask *tk) {
    return (uint64_t)tk->t | (uint64_t)(uint32_t)tk->kind << 32 | (uint64_t)(uint16_t)tk->expr << 40;
}

/* The chunks' scratch freed and the n sinks' morphs added to ms's arrays
 * in task order. With `plain` (the bake's expressions and correctives,
 * first in its arrays): when the last bake left the same targets there
 * with the same entry counts, only the targets made again are written
 * over their old places (a cache hit's entries are its last output, which
 * is what that place holds: a target's cache changes only when the target
 * is made, and then its place is written too); else every target's are
 * copied, and the layout kept for the next bake. Either way the same
 * bytes. */
static void chunks_end(KlyCharBaker *bk, MorphScratch *ms, MorphScratch *cms, uint32_t nchunks, const MorphTask *tasks, uint32_t n,
                       bool plain) {
    for (uint32_t c = 0; c < nchunks; ++c) {
        kly_vec_free(&cms[c].sup);
        kly_vec_free(&cms[c].ring);
        kly_vec_free(&cms[c].faces);
        kly_vec_free(&cms[c].touched);
        kly_vec_free(&cms[c].marked);
        kly_vec_free(&cms[c].sort_tmp);
    }
    bool patch = plain && bk->pl_valid && ms->oidx->len == 0 && n == bk->pl_key.len && ms->oidx->cap >= bk->pl_end &&
                 ms->opos->cap >= bk->pl_end && ms->onrm->cap >= bk->pl_end;
    for (uint32_t i = 0; i < n && patch; ++i) {
        const MorphSink *sk = &bk->msink[i];
        patch = sk->m.len && bk->pl_key.data[i] == plain_key(&tasks[i]) &&
                bk->pl_count.data[i] == (sk->hit ? sk->hit->c_idx.len : sk->idx.len);
    }
    uint32_t at = ms->oidx->len;
    if (patch) {
        for (uint32_t i = 0; i < n; ++i) bk->msink[i].base = bk->pl_base.data[i];
        /* (the arrays' contents up to there are the last bake's: no clearing) */
        ms->oidx->len = ms->opos->len = ms->onrm->len = bk->pl_end;
#ifndef NDEBUG
        /* (a cache hit's place holds its output) */
        for (uint32_t i = 0; i < n; ++i) {
            const MorphSink *sk = &bk->msink[i];
            if (!sk->hit || !sk->hit->c_idx.len) continue;
            KLY_ASSERT(memcmp(ms->oidx->data + sk->base, sk->hit->c_idx.data, sizeof(uint32_t) * sk->hit->c_idx.len) == 0);
            KLY_ASSERT(memcmp(ms->opos->data + sk->base, sk->hit->c_pos.data, sizeof(KlyVec3) * sk->hit->c_idx.len) == 0);
            KLY_ASSERT(memcmp(ms->onrm->data + sk->base, sk->hit->c_nrm.data, sizeof(KlyVec3) * sk->hit->c_idx.len) == 0);
        }
#endif
    } else {
        for (uint32_t i = 0; i < n; ++i) {
            MorphSink *sk = &bk->msink[i];
            sk->base = at;
            if (sk->m.len) at += sk->hit ? sk->hit->c_idx.len : sk->idx.len;
        }
        kly_vec_resize(ms->oidx, at);
        kly_vec_resize(ms->opos, at);
        kly_vec_resize(ms->onrm, at);
    }
    if (plain && !patch) bk->mh_valid = false;
    if (patch)
        for (uint32_t i = 0; i < n; ++i) {
            const MorphSink *sk = &bk->msink[i];
            if (sk->hit) continue;
            size_t lo = sk->base, hi = (size_t)sk->base + sk->idx.len;
            mh_mark(bk, 0, lo * sizeof(uint32_t), hi * sizeof(uint32_t));
            mh_mark(bk, 1, lo * sizeof(KlyVec3), hi * sizeof(KlyVec3));
            mh_mark(bk, 2, lo * sizeof(KlyVec3), hi * sizeof(KlyVec3));
        }
    SinkCopy sc = { bk->msink, ms, patch };
    kly_job_parallel_for(bk->jobs, n, 16, sink_copy, &sc);
    for (uint32_t i = 0; i < n; ++i) {
        const MorphSink *sk = &bk->msink[i];
        if (!sk->m.len) continue; /* a cancelled refinement's (dropped) */
        KlyCharMorph m = sk->m.data[0];
        m.indices = (const uint32_t *)(uintptr_t)sk->base;
        kly_vec_push(ms->om, m);
    }
    if (plain && !patch) {
        bk->pl_valid = bk->msink[0].base == 0;
        kly_vec_resize(&bk->pl_key, n);
        kly_vec_resize(&bk->pl_base, n);
        kly_vec_resize(&bk->pl_count, n);
        for (uint32_t i = 0; i < n; ++i) {
            const MorphSink *sk = &bk->msink[i];
            bk->pl_valid = bk->pl_valid && sk->m.len;
            bk->pl_key.data[i] = plain_key(&tasks[i]);
            bk->pl_base.data[i] = sk->base;
            bk->pl_count.data[i] = sk->hit ? sk->hit->c_idx.len : sk->idx.len;
        }
        bk->pl_end = at;
    }
}

/* Builds the tasks' morphs into ms's arrays, in task order (`plain`: see
 * chunks_end). With workers the targets are built by chunks (each with
 * its own scratch, every target on its own: a target reads nothing
 * another writes) into one sink each, added in order after: the same
 * bytes as one after another. */
static void build_morphs(KlyCharBaker *bk, MorphScratch *ms, const MorphTask *tasks, uint32_t n, const uint32_t *part_first,
                         uint32_t out_nv, bool plain) {
    if (!n) {
        if (plain) bk->pl_valid = bk->mh_valid = false;
        return;
    }
    MorphScratch cms[MORPH_CHUNKS];
    uint32_t nchunks = chunks_begin(bk, ms, cms, n, out_nv);
    const CharBase *b = bk->b;
    /* live shapes (pushes in creases), then the rest, larger supports first */
    kly_vec_resize(&bk->morder, n);
    for (uint32_t i = 0; i < n; ++i) {
        uint64_t cost = (uint64_t)b->targets[tasks[i].t].count + (tasks[i].kind == KLY_CHAR_MORPH_SHAPE ? 1ull << 32 : 0);
        bk->morder.data[i] = (cost << 20) | (uint64_t)(0xfffffu - i); /* descending, ties by task */
    }
    qsort(bk->morder.data, n, sizeof(uint64_t), cmp_u64_desc);
    uint32_t *order = kly_alloc(sizeof(uint32_t) * n);
    for (uint32_t i = 0; i < n; ++i) order[i] = 0xfffffu - (uint32_t)(bk->morder.data[i] & 0xfffffu);
    MorphJob j = { bk, cms, tasks, n, nchunks, out_nv, part_first, order, 0 };
    if (nchunks > 1) kly_job_parallel_for(bk->jobs, nchunks, 1, morph_chunk, &j);
    else morph_chunk(&j, 0, n, 0);
    kly_free(order);
    chunks_end(bk, ms, cms, nchunks, tasks, n, plain);
}


/* The bake's big arrays are hashed by blocks: an array's hash folds its
 * HASH_BLOCK-byte blocks' (array_hash) in order with its length, so it can
 * be computed by blocks on the workers, and a morph array's again from
 * only the blocks written since the last bake: the same value either way. */
#define HASH_ARRAYS 11
#define HASH_BLOCK 65536u
static uint32_t hash_blocks(size_t n) { return (uint32_t)((n + HASH_BLOCK - 1) / HASH_BLOCK); }
static uint64_t hash_fold(const uint64_t *bh, uint32_t nb, size_t n) {
    uint64_t h = (uint64_t)n;
    for (uint32_t i = 0; i < nb; ++i) h = kly_hash_combine(h, bh[i]);
    return h;
}
static uint64_t block_hash(const void *p, size_t n, uint32_t i) {
    size_t at = (size_t)i * HASH_BLOCK, len = n - at < HASH_BLOCK ? n - at : HASH_BLOCK;
    return array_hash((const unsigned char *)p + at, len);
}
/* An array's blocked hash on this thread. */
static uint64_t blocked_hash(const void *p, size_t n) {
    uint64_t h = (uint64_t)n;
    for (uint32_t i = 0; i < hash_blocks(n); ++i) h = kly_hash_combine(h, block_hash(p, n, i));
    return h;
}
typedef struct HashItem {
    const void *p;
    size_t n;
    uint32_t block;
    uint64_t *out;
} HashItem;
static void hash_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    const HashItem *it = ctx;
    KLY_UNUSED(chunk);
    for (uint32_t i = begin; i < end; ++i) *it[i].out = block_hash(it[i].p, it[i].n, it[i].block);
}
/* Morph array a's bytes [lo, hi) written: their blocks to hash again. */
static void mh_mark(KlyCharBaker *bk, int a, size_t lo, size_t hi) {
    if (hi <= lo) return;
    uint32_t b0 = (uint32_t)(lo / HASH_BLOCK), b1 = (uint32_t)((hi - 1) / HASH_BLOCK);
    if (bk->mh_dirty[a].len <= b1) {
        uint32_t old = bk->mh_dirty[a].len;
        kly_vec_resize(&bk->mh_dirty[a], b1 + 1);
        KLY_UNUSED(old);
    }
    for (uint32_t i = b0; i <= b1; ++i) bk->mh_dirty[a].data[i] = 1;
}

/* A live shape's rig and collider deltas (KlyCharMorph), when it has them. */
static uint64_t hash_rig_deltas(uint64_t h, const KlyCharMorph *m, uint32_t joints, uint32_t colliders) {
    h = kly_hash_combine(h, (uint64_t)(m->joint_deltas != NULL) | (uint64_t)(m->collider_deltas != NULL) << 1);
    if (m->joint_deltas) {
        h = hash_bytes(h, m->joint_deltas, sizeof(KlyVec3) * joints);
        h = hash_bytes(h, m->tail_deltas, sizeof(KlyVec3) * joints);
    }
    if (m->collider_deltas) h = hash_bytes(h, m->collider_deltas, sizeof(KlyCharCollider) * colliders);
    return h;
}

/* The morph targets in output order (each one's target into targets):
 * the expressions, their correctives (in-betweens of turning shapes,
 * combinations of pairs; driven by the expressions), the live shapes. */
static void morph_tasks(KlyCharBaker *bk, MorphTaskVec *tasks, U32Vec *targets) {
    const CharBase *b = bk->b;
    uint32_t n_expr = 0;
    for (uint32_t t = 0; t < b->nt; ++t)
        if (b->targets[t].kind == TK_EXPRESSION) {
            kly_vec_push(targets, t);
            kly_vec_push(tasks, (MorphTask){ t, kly_char_expression_find(b->targets[t].name), KLY_CHAR_MORPH_EXPRESSION, 0.0f, { -1, -1 } });
            n_expr++;
        }
    for (uint32_t t = 0; t < b->nt; ++t) {
        const CharTarget *tg = &b->targets[t];
        if (tg->kind != TK_CORRECTIVE) continue;
        int32_t drv[2] = { -1, -1 };
        for (uint32_t k = 0; k < tg->drv_n; ++k)
            for (uint32_t i = 0; i < n_expr && drv[k] < 0; ++i)
                if (!strcmp(b->targets[tasks->data[i].t].name, char_expression_names[tg->drv[k]])) drv[k] = (int32_t)i;
        if (drv[0] < 0 || (tg->drv_n > 1 && drv[1] < 0)) continue;
        kly_vec_push(targets, t);
        kly_vec_push(tasks, (MorphTask){ t, -1, KLY_CHAR_MORPH_CORRECTIVE, 0.0f, { drv[0], drv[1] } });
    }
    for (uint32_t t = 0; t < bk->ntt; ++t)
        if (bk->live[t]) {
            kly_vec_push(targets, t);
            kly_vec_push(tasks, (MorphTask){ t, -1, KLY_CHAR_MORPH_SHAPE, bk->wl[t], { -1, -1 } });
        }
}

/* Task tk's morph as building it gives it, but without deltas (an
 * interactive bake's until its refinement lands). */
static KlyCharMorph morph_header(const KlyCharBaker *bk, const MorphTask *tk) {
    const CharTarget *tg = &bk->b->targets[tk->t];
    KlyCharMorph m = { 0 };
    m.name = tg->name;
    m.kind = tk->kind;
    m.param = -1;
    m.weight = tk->weight;
    if (tk->kind == KLY_CHAR_MORPH_CORRECTIVE) {
        m.driver_count = tg->drv_n;
        for (uint32_t k = 0; k < tg->drv_n; ++k)
            m.drivers[k] = tk->drv[k], m.driver_lo[k] = tg->drv_lo[k], m.driver_peak[k] = tg->drv_peak[k], m.driver_hi[k] = tg->drv_hi[k];
    }
    return m;
}

/* The morph targets' builds landed (a full bake's, a refinement's): their
 * caches are of this body. */
static void mt_land(KlyCharBaker *bk) {
    const CharBase *b = bk->b;
    memcpy(bk->pw_mt, bk->pw, sizeof(KlyVec3) * (b->nv + b->nh));
    bk->mt_all = false;
    bk->mt_base_gen = bk->mt_gen;
}

/* The morph stage's scratch: the baker's dense arrays, each output
 * vertex's part and the welded -> bound vertex index. */
static void ms_begin(KlyCharBaker *bk, MorphScratch *ms, const uint32_t *part_first, uint32_t out_nv) {
    const CharBase *b = bk->b;
    if (!bk->s_dw) {
        bk->s_dw = kly_calloc(b->nv + b->nh + 1, sizeof(KlyVec3)); /* (helpers too) */
        bk->s_dn = kly_calloc(b->nv ? b->nv : 1, sizeof(KlyVec3));
        bk->s_in_s = kly_calloc(b->nv + b->nh + 1, 1);
        bk->s_in_r = kly_calloc(b->nv ? b->nv : 1, 1);
        bk->s_fmark = kly_calloc(b->nf ? b->nf : 1, 1);
        bk->s_fcross = kly_alloc(sizeof(KlyVec3) * (b->nf ? b->nf : 1));
    }
    if (bk->s_out_cap < out_nv || !bk->s_ro) {
        kly_free(bk->s_ro);
        kly_free(bk->s_rn);
        kly_free(bk->s_rm);
        kly_free(bk->s_bmark);
        kly_free(bk->s_part_of);
        bk->s_out_cap = out_nv + out_nv / 4 + 1;
        bk->s_ro = kly_calloc(bk->s_out_cap, sizeof(KlyVec3));
        bk->s_rn = kly_calloc(bk->s_out_cap, sizeof(KlyVec3));
        bk->s_rm = kly_calloc(bk->s_out_cap, 1);
        bk->s_bmark = kly_calloc(bk->s_out_cap, 1);
        bk->s_part_of = kly_alloc(sizeof(uint32_t) * bk->s_out_cap);
    }
    ms->dw = bk->s_dw, ms->dn = bk->s_dn, ms->in_s = bk->s_in_s, ms->in_r = bk->s_in_r, ms->fmark = bk->s_fmark;
    ms->fcross = bk->s_fcross, ms->ro = bk->s_ro, ms->rn = bk->s_rn, ms->rm = bk->s_rm, ms->bmark = bk->s_bmark;
    ms->part_of = bk->s_part_of;
    ms->cd = chunk_cd(bk, 0);
    for (uint32_t v = 0; v < out_nv; ++v) ms->part_of[v] = UINT32_MAX;
    for (uint32_t pi = 0; pi < bk->parts.len; ++pi)
        for (uint32_t i = 0; i < bk->parts.data[pi].p.len; ++i) ms->part_of[part_first[pi] + i] = pi;
    /* the bind index (parts may bind to helpers), made again only when what
     * it reads changed */
    uint32_t nvh = b->nv + b->nh;
    if (!bind_from_same(bk, part_first, false)) {
        MorphScratch t = { 0 };
        build_bind_index(bk, &t, part_first, nvh);
        kly_free(bk->bi_start);
        kly_free(bk->bi_list);
        bk->bi_start = t.bind_start, bk->bi_list = t.bind_list;
        bk->bi_hash = kly_hash_combine(array_hash(t.bind_start, sizeof(uint32_t) * (nvh + 1)), array_hash(t.bind_list, sizeof(uint32_t) * t.bind_start[nvh]));
        bind_from_same(bk, part_first, true);
        bk->bi_valid = true;
    }
#ifndef NDEBUG
    else {
        /* (a kept index is what making it gives) */
        MorphScratch t = { 0 };
        build_bind_index(bk, &t, part_first, nvh);
        KLY_ASSERT(memcmp(t.bind_start, bk->bi_start, sizeof(uint32_t) * (nvh + 1)) == 0);
        KLY_ASSERT(memcmp(t.bind_list, bk->bi_list, sizeof(uint32_t) * t.bind_start[nvh]) == 0);
        kly_free(t.bind_start);
        kly_free(t.bind_list);
    }
#endif
    ms->bind_start = bk->bi_start, ms->bind_list = bk->bi_list;
    ms->bind_key = bk->bi_hash;
}

static void ms_end(MorphScratch *ms) {
    /* (the bind index is the baker's: bk->bi_*) */
    ms->bind_start = ms->bind_list = NULL;
    kly_vec_free(&ms->touched);
    kly_vec_free(&ms->marked);
    kly_vec_free(&ms->sup);
    kly_vec_free(&ms->ring);
    kly_vec_free(&ms->faces);
    kly_vec_free(&ms->creases);
    kly_vec_free(&ms->sort_tmp);
    crease_grid_free(ms->cg);
    ms->cg = NULL;
}

/* The garment vertices live shapes may push out in creases: in a crease
 * on the template, or pushed off their own place at rest. */
static void crease_list(KlyCharBaker *bk, MorphScratch *ms, const uint32_t *part_first) {
    for (uint32_t pi = 0; pi < bk->parts.len; ++pi) {
        const CharPart *p = &bk->parts.data[pi];
        if (p->kind != PART_BOUND || !(p->min_gap > 0)) continue;
        /* the hair cap and facial hair also where their push reads more
         * than the shell's own offset: a vertex bound to a triangle (the
         * hem) or whose own skin comes within twice its clearance (where a
         * live shape that bends the skin under it, or brings another
         * surface near, an ear or the brow, changes the push). Elsewhere a
         * shell vertex stays at its offset at rest and on any nearby body,
         * and its binding alone moves it as a re-bake does. */
        bool hair = (int32_t)pi == bk->follow_part[FOLLOW_HAIR] || (int32_t)pi == bk->follow_part[FOLLOW_FACIAL];
        CharPose ps = { bk->b, bk->pw, bk->nw, bk->jw, bk->lw, bk->eu * bk->scale, bk->scale };
        for (uint32_t i = 0; i < p->bind.len; ++i) {
            const CharBind *bd = &p->bind.data[i];
            float gap = p->min_gap * bk->scale * (bd->kind == 0 && bd->off.y > 0 ? bd->off.y : 1.0f);
            bool reads = hair && (bd->kind != 0 || bd->off.x * bk->scale < 2.0f * gap ||
                                  !attach_ring_clear(bk->b, &ps, bd->a, bk->o_pos.data[part_first[pi] + i], 2.0f * gap));
            if (reads || (bd->kind == 0 && bd->off.z != 0) || (i < p->pushed.len && (p->pushed.data[i] & 1)))
                kly_vec_push(&ms->creases, part_first[pi] + i);
        }
    }
}

/* The rest body's grid and push for those. */
static void crease_begin(KlyCharBaker *bk, MorphScratch *ms, const uint32_t *part_first) {
    ms->cg = crease_grid_create(bk->b, bk->pw, bk->face_removed);
    crease_rest(bk, ms, part_first);
}

/* The morphs' array pointers (offsets while they grew) and the live
 * shapes' rig and collider deltas. */
static void morph_fixup(KlyCharBaker *bk, MorphVec *om, const U32Vec *idx, const V3Vec *pos, const V3Vec *nrm, const U32Vec *targets) {
    for (uint32_t i = 0; i < om->len; ++i) {
        KlyCharMorph *m = &om->data[i];
        uint32_t first = (uint32_t)(uintptr_t)m->indices;
        /* (an interactive bake's dropped morphs may have no arrays at all) */
        m->indices = idx->data ? idx->data + first : NULL;
        m->positions = pos->data ? pos->data + first : NULL;
        m->normals = nrm->data ? nrm->data + first : NULL;
        m->joint_deltas = m->tail_deltas = NULL;
        m->collider_deltas = NULL;
        int32_t li = m->kind == KLY_CHAR_MORPH_SHAPE && bk->lrig_of && i < targets->len && targets->data[i] < bk->ntt
                         ? bk->lrig_of[targets->data[i]]
                         : -1;
        if (li < 0) continue;
        const LiveRig *lr = &bk->lrig[li];
        if (lr->any_joint) m->joint_deltas = lr->joints, m->tail_deltas = lr->joints + bk->joint_count;
        if (lr->any_col) m->collider_deltas = lr->colliders;
    }
}

/* The morphs' hash (ah: the hashes of the index, position and normal
 * arrays; NULL computes them); bk->h3_arrays gets it without the weights. */
static uint64_t morph_hash(KlyCharBaker *bk, const uint64_t *ah) {
    uint64_t a[3];
    if (!ah) {
        a[0] = blocked_hash(bk->o_midx.data, sizeof(uint32_t) * bk->o_midx.len);
        a[1] = blocked_hash(bk->o_mpos.data, sizeof(KlyVec3) * bk->o_mpos.len);
        a[2] = blocked_hash(bk->o_mnrm.data, sizeof(KlyVec3) * bk->o_mnrm.len);
        ah = a;
    }
    uint64_t h = kly_hash_combine(kly_hash_combine(kly_hash_combine(bk->o_morph.len, ah[0]), ah[1]), ah[2]);
    for (uint32_t i = 0; i < bk->o_morph.len; ++i) h = hash_rig_deltas(h, &bk->o_morph.data[i], bk->joint_count, bk->ncol);
    bk->h3_arrays = h;
    for (uint32_t i = 0; i < bk->o_morph.len; ++i) h = hash_bytes(h, &bk->o_morph.data[i].weight, sizeof(float));
    return h;
}

/* The output vertex layout (what morph deltas index): the vertex counts
 * of the body and of each part, in order. */
static uint64_t layout_key(const KlyCharBaker *bk, const uint32_t *part_first, uint32_t out_nv) {
    uint64_t h = kly_hash_combine(out_nv, bk->parts.len);
    h = kly_hash_combine(h, kly_hash_bytes(part_first, sizeof(uint32_t) * bk->parts.len, 0x6c61796f));
    for (uint32_t i = 0; i < bk->parts.len; ++i) h = kly_hash_combine(h, (uint64_t)bk->parts.data[i].kind);
    return h;
}

/* ---- refinement of an interactive bake ----
 *
 * An interactive bake is the full bake without its morph targets (the
 * expressions, their correctives and the live shapes: it keeps the last
 * bake's or has them without deltas) and with the elbows' and knees'
 * correctives at their table's blend where their inputs changed. The
 * refinement makes them as a full bake does, then the garment corrective
 * against the live shapes, legsPress, the bend correctives fitted and the
 * parts' parameters, into arrays of its own (the result stays valid
 * meanwhile), swapped in when it lands. It reads only what the update
 * left (the body, parts, the live shapes' rig deltas, the morph caches)
 * and writes only its own arrays, the morph caches and scratch, so it can
 * run on a job while the result is drawn; the bytes are a full bake's, on
 * any number of workers. */
static void refine_run(KlyCharBaker *bk) {
    /* dropped before it started (a wait for it runs it on the waiting
     * thread: it returns at once) */
    if (atomic_load(&bk->r_cancel)) return;
    uint32_t out_nv = bk->out_nv;
    const uint32_t *part_first = bk->part_first;
    kly_vec_clear(&bk->r_morph);
    kly_vec_clear(&bk->r_midx);
    kly_vec_clear(&bk->r_mpos);
    kly_vec_clear(&bk->r_mnrm);
    kly_vec_clear(&bk->r_target);
    MorphScratch ms = { 0 };
    ms_begin(bk, &ms, part_first, out_nv);
    ms.om = &bk->r_morph, ms.oidx = &bk->r_midx, ms.opos = &bk->r_mpos, ms.onrm = &bk->r_mnrm, ms.otarget = &bk->r_target;
    ms.cancel = &bk->r_cancel;
    bool any_live = false;
    for (uint32_t t = 0; t < bk->ntt; ++t) any_live = any_live || bk->live[t];
    if (any_live) {
        crease_list(bk, &ms, part_first);
        if (ms.creases.len && !atomic_load(&bk->r_cancel)) crease_begin(bk, &ms, part_first);
    }
    /* the garment corrective's re-bake at the live weights meanwhile (it
     * reads nothing the morph stage writes) */
    bool lp = any_live && (!bk->lp_valid || bk->lp_w.len != bk->ntt || memcmp(bk->lp_w.data, bk->wl, sizeof(float) * bk->ntt) != 0);
    KlyJobCounter lpc = { 0 };
    if (lp && bk->jobs) kly_job_submit(bk->jobs, live_push_job, bk, KLY_JOB_NORMAL, &lpc);
    MorphTaskVec tasks = { 0 };
    morph_tasks(bk, &tasks, &bk->r_target);
    bk->mt_gen++;
    build_morphs(bk, &ms, tasks.data, tasks.len, part_first, out_nv, false);
    kly_vec_free(&tasks);
    bk->r_tail_start = bk->r_morph.len;
    if (lp && bk->jobs) kly_job_wait(bk->jobs, &lpc);
    else if (lp && !atomic_load(&bk->r_cancel)) live_push_prepare(bk);
    if (!atomic_load(&bk->r_cancel)) {
        if (any_live) live_garment_corrective(bk, &ms, part_first, out_nv);
        legs_press_morph(bk, &ms, out_nv);
        joint_bend_morphs(bk, &ms, part_first, out_nv, false);
        part_param_morphs(bk, &ms, part_first, out_nv);
        morph_fixup(bk, &bk->r_morph, &bk->r_midx, &bk->r_mpos, &bk->r_mnrm, &bk->r_target);
    }
    ms_end(&ms);
}

static void refine_job(void *arg) { refine_run(arg); }

/* A refinement running in the background stopped and dropped (it starts
 * again with the next kly_char_baker_refine). */
static void refine_stop(KlyCharBaker *bk) {
    if (!bk->r_running) return;
    atomic_store(&bk->r_cancel, true);
    kly_job_wait(bk->jobs, &bk->r_counter);
    bk->r_running = false;
    atomic_store(&bk->r_cancel, false);
}

/* The live shapes' tangent deltas: on a vertex with a strand direction
 * (the hair's mass and caps, facial hair), the strand's turn with the
 * surface (the rest direction laid into the shape's tangent plane, the
 * frame's tangent made from it as compute_tangents makes it at rest);
 * zero elsewhere and on the other morphs. */
static void morph_tangents(KlyCharBaker *bk) {
    kly_vec_resize(&bk->o_mtan, bk->o_mnrm.len);
    memset(bk->o_mtan.data, 0, sizeof(KlyVec3) * bk->o_mtan.len);
    bool any = false;
    for (uint32_t i = 0; i < bk->o_morph.len; ++i) {
        KlyCharMorph *m = &bk->o_morph.data[i];
        m->tangents = NULL;
        if (m->kind != KLY_CHAR_MORPH_SHAPE || !m->count || !m->normals) continue;
        if (m->normals < bk->o_mnrm.data || m->normals + m->count > bk->o_mnrm.data + bk->o_mnrm.len) continue;
        uint32_t first = (uint32_t)(m->normals - bk->o_mnrm.data);
        bool used = false;
        for (uint32_t k = 0; k < m->count; ++k) {
            uint32_t v = m->indices[k];
            if (v >= bk->o_dir.len || v >= bk->o_tan.len) continue;
            KlyVec3 g = bk->o_dir.data[v];
            if (g.x == 0 && g.y == 0 && g.z == 0) continue;
            KlyVec3 n = kly_v3_add(bk->o_nrm.data[v], m->normals[k]);
            if (kly_v3_len2(n) < 1e-12f) continue;
            n = kly_v3_norm(n);
            g = kly_v3_sub(g, kly_v3_scale(n, kly_v3_dot(n, g)));
            if (kly_v3_len2(g) < 1e-8f) continue;
            KlyVec3 t = kly_v3_norm(kly_v3_cross(kly_v3_norm(g), n));
            KlyVec4 t0 = bk->o_tan.data[v];
            bk->o_mtan.data[first + k] = kly_v3_sub(t, kly_v3(t0.x, t0.y, t0.z));
            used = true;
        }
        if (used) m->tangents = bk->o_mtan.data + first, any = true;
    }
    KLY_UNUSED(any);
}

/* The refinement's arrays become the result's. */
static uint32_t refine_land(KlyCharBaker *bk) {
    MorphVec m = bk->o_morph;
    bk->o_morph = bk->r_morph, bk->r_morph = m;
    bk->pl_valid = bk->mh_valid = false; /* (other arrays now) */
    U32Vec u = bk->o_midx;
    bk->o_midx = bk->r_midx, bk->r_midx = u;
    u = bk->morph_target, bk->morph_target = bk->r_target, bk->r_target = u;
    V3Vec v = bk->o_mpos;
    bk->o_mpos = bk->r_mpos, bk->r_mpos = v;
    v = bk->o_mnrm, bk->o_mnrm = bk->r_mnrm, bk->r_mnrm = v;
    morph_tangents(bk);
    bk->tail_start = bk->r_tail_start;
    mt_land(bk);
    bk->pending = false;
    bk->rp_valid = false;
    bk->out.crease_count = 0;
    bk->out.crease_indices = NULL;
    bk->out.crease_rest = NULL;
    bk->out.morphs = bk->o_morph.data;
    bk->out.morph_count = bk->o_morph.len;
    uint64_t h3 = morph_hash(bk, NULL);
    uint32_t dirty = h3 != bk->h[3] ? KLY_CHAR_DIRTY_MORPHS : 0;
    bk->h[3] = h3;
    return dirty;
}

bool kly_char_baker_pending(const KlyCharBaker *bk) { return bk && bk->pending; }

uint32_t kly_char_baker_refine(KlyCharBaker *bk, bool wait) {
    if (!bk || !bk->pending) return 0;
    if (!bk->r_running) {
        if (!bk->jobs || wait) {
            refine_run(bk);
            return refine_land(bk);
        }
        atomic_store(&bk->r_cancel, false);
        bk->r_counter = (KlyJobCounter){ 0 };
        bk->r_running = true;
        kly_job_submit(bk->jobs, refine_job, bk, KLY_JOB_LOW, &bk->r_counter);
        return 0;
    }
    if (wait) kly_job_wait(bk->jobs, &bk->r_counter);
    else if (atomic_load(&bk->r_counter.pending) > 0) return 0;
    bk->r_running = false;
    return refine_land(bk);
}

/* The output's triangles (geometry): items [0, blocks) the body's faces in
 * blocks of IDX_BLOCK, the rest one part each; at: per item, where its
 * first two kinds of indices go (the body's skin and inner, a part's own
 * material and own_mat). */
#define IDX_BLOCK 2048
typedef struct IdxJob {
    KlyCharBaker *bk;
    const uint32_t *part_first;
    uint32_t blocks;
    uint32_t *at;
} IdxJob;
static void idx_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    IdxJob *j = ctx;
    KlyCharBaker *bk = j->bk;
    const CharBase *b = bk->b;
    KLY_UNUSED(chunk);
    for (uint32_t it = begin; it < end; ++it) {
        uint32_t fill[2] = { j->at[2 * it], j->at[2 * it + 1] };
        if (it < j->blocks) {
            uint32_t f1 = (it + 1) * IDX_BLOCK < b->nf ? (it + 1) * IDX_BLOCK : b->nf;
            for (uint32_t f = it * IDX_BLOCK; f < f1; ++f) {
                if (!bk->face_drawn[f]) continue;
                const uint32_t *q = &b->corner_r[4 * f];
                uint32_t *slot = &fill[(b->ftag[f].flags & (FL_EYE_SOCKET | FL_MOUTH_IN)) ? 1 : 0];
                uint32_t *t = &bk->o_idx.data[*slot];
                *slot += 6;
                t[0] = q[0], t[1] = q[1], t[2] = q[2], t[3] = q[0], t[4] = q[2], t[5] = q[3];
            }
            continue;
        }
        uint32_t i = it - j->blocks;
        const CharPart *p = &bk->parts.data[i];
        uint32_t split = p->tri.len - p->own_idx;
        for (uint32_t k = 0; k < p->tri.len; ++k) {
            uint32_t *t = &bk->o_idx.data[fill[k < split ? 0 : 1]++];
            *t = j->part_first[i] + p->tri.data[k];
            /* seam aliases: the body's vertex */
            if (p->alias.len && p->alias.data[p->tri.data[k]] != UINT32_MAX) *t = p->alias.data[p->tri.data[k]];
        }
    }
}

/* The hair's lock cards, small locks, facial hair and facial locks
 * evaluated into their parts (follow_part; pushed beforehand), one item
 * each. */
typedef struct LocksJob {
    KlyCharBaker *bk;
    const CharPose *ps;
} LocksJob;
static void locks_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    LocksJob *j = ctx;
    KlyCharBaker *bk = j->bk;
    KLY_UNUSED(chunk);
    for (uint32_t it = begin; it < end; ++it) {
        static const int which[4] = { FOLLOW_LOCKS, FOLLOW_TIPS, FOLLOW_FACIAL, FOLLOW_FACIAL_LOCKS };
        int32_t pi = bk->follow_part[which[it]];
        if (pi < 0) continue;
        CharPart *part = &bk->parts.data[pi];
        const CharAttach *a = it == 0 ? &bk->locks : it == 1 ? &bk->tips : it == 2 ? &bk->facial : &bk->flocks;
        attach_eval(a, j->ps, part);
        if (it < 2 && bk->rig_ok) hair_shell_skin(&bk->rig, a->p.data, a->bind.data, J_COUNT, part);
        if (it == 3) beard_hang_skin(&bk->b->rest0, a->p.data, part);
    }
}

/* The push of bound parts out of the body on jobs: its body half once the
 * body is posed (while the parts are made), its parts' half once they are
 * (while the output's layout, the skeleton and the morph stage's scratch
 * are made, none of which reads part positions or normals or triangles),
 * with the garments under worn clothes after it. */
typedef struct PushStage {
    KlyCharBaker *bk;
    const CharPose *ps;
    PushPrep *prep;
} PushStage;
static void push_prep_job(void *arg) {
    PushStage *st = arg;
    st->prep = attach_push_prepare(st->ps, st->bk->face_removed, &st->bk->push, st->bk->jobs);
}
static void push_parts_job(void *arg) {
    PushStage *st = arg;
    KlyCharBaker *bk = st->bk;
    attach_push_out_prepared(&bk->parts, st->ps, bk->face_removed, &bk->push, bk->jobs, st->prep);
    st->prep = NULL;
    /* what is left of the garments under the worn clothes over them */
    garments_under_wear(bk, &bk->parts, bk->garment_part, st->ps);
}

uint32_t kly_char_baker_update(KlyCharBaker *bk, const KlyCharacter *c_in, const KlyCharBakeOptions *opt_in) {
    if (!bk || !c_in) return 0;
    refine_stop(bk);
    const CharBase *b = bk->b;
    KlyCharBakeOptions opt = opt_in ? *opt_in : (KlyCharBakeOptions){ .gates = kly_char_gates_default() };
    uint32_t tex_size = opt.texture_size ? opt.texture_size : 1024;
    if (tex_size < 64 || tex_size > 4096 || (tex_size & (tex_size - 1))) tex_size = 1024;
    if (bk->ntt != b->ntt) build_transposed(bk);

    KlyCharacter c;
    kly_char_init(&c);
    kly_char_copy(&c, c_in);
    /* (conflicts between parts and wear resolved by the library's) */
    kly_char_sanitize_with_library(&c, &opt.gates, bk->lib);
    wear_resolve(bk, &c);
    parts_resolve(bk, &c);
    bool nudity = kly_char_nudity_allowed(&c, &opt.gates) && b->has_anatomy;
    /* the breast macro, as the chest form was: allowed, loaded and asked
     * for (at chest size 0 it adds nothing) */
    bool chest = kly_char_chest_allowed(&c, &opt.gates) && b->has_anatomy && c.anatomy.chest_size > 0;

    /* 1. weights */
    float sp[SP_COUNT];
    shape_vector(&c, sp);
    float mv[MACRO_AXES], mf[MACRO_AXES][4];
    char_macro_values(sp, b->has_young && opt.gates.young_ages, mv);
    for (int a = 0; a < MACRO_AXES; ++a) char_macro_factors(a, mv[a], mf[a]);
    memcpy(bk->mf, mf, sizeof mf);
    for (uint32_t t = 0; t < bk->ntt; ++t) {
        const CharTarget *tg = &b->targets[t];
        bool anatomy = TK_IS_ANATOMY(tg->kind);
        float w = target_weight(tg, sp, (const float(*)[4])mf, chest);
        if (anatomy && !b->has_anatomy) w = 0;
        bool live = c.live_morphs && target_can_be_live(tg) && (!anatomy || chest);
        bk->live[t] = (uint8_t)live;
        bk->wl[t] = live ? w : 0.0f;
        bk->w[t] = live ? 0.0f : w;
    }
    /* only live shape weights changed: the mesh, parts and morph targets
     * stay, the morphs' weights are updated in place */
    if (bk->baked && !bk->lib_reset && same_options(&opt, &bk->opt_prev) && tex_size == bk->tex_prev &&
        memcmp(bk->live, bk->live_prev, bk->ntt) == 0 && same_but_live(bk, &bk->desc, &c)) {
        bool changed = false;
        for (uint32_t i = 0; i < bk->o_morph.len; ++i) {
            KlyCharMorph *m = &bk->o_morph.data[i];
            if (m->kind != KLY_CHAR_MORPH_SHAPE) continue;
            uint32_t t = bk->morph_target.data[i];
            float w = t & PART_TARGET_TAG ? part_morph_weight(bk, &c, t) : bk->wl[t];
            if (w != m->weight) m->weight = w, changed = true;
        }
        kly_char_copy(&bk->desc, &c);
        kly_char_fini(&c);
        if (!changed) return 0;
        uint64_t h3 = bk->h3_arrays;
        for (uint32_t i = 0; i < bk->o_morph.len; ++i) h3 = hash_bytes(h3, &bk->o_morph.data[i].weight, sizeof(float));
        bk->h[3] = h3;
        /* garments in creases where a re-bake at these weights puts them */
        return KLY_CHAR_DIRTY_MORPH_WEIGHTS | (crease_repush(bk) ? KLY_CHAR_DIRTY_CREASES : 0);
    }
    bk->opt_prev = opt;
    bk->tex_prev = tex_size;
    bk->lib_reset = false;
    bk->rp_valid = false;
    bk->out.crease_count = 0;
    bk->out.crease_indices = NULL;
    bk->out.crease_rest = NULL;
    memcpy(bk->live_prev, bk->live, bk->ntt);
    /* the faces limb differences and replace parts remove, and the holes
     * replace parts make (made from the template: before the rest, which
     * stands a body in shoes on their soles) */
    memset(bk->face_removed, 0, b->nf);
    for (int l = 0; l < KLY_CHAR_LIMB_COUNT; ++l) {
        int cut = c.limbs[l].cut;
        if (cut == KLY_CHAR_LIMB_FULL) continue;
        CutLoop cl = cut_loop(l, cut);
        if (!b->loops[cl].len) continue; /* a base without its limb rings */
        for (uint32_t f = 0; f < b->nf; ++f)
            if (limb_face(&b->ftag[f], l, b->cut_band[cl])) bk->face_removed[f] = 1;
    }
    part_sides_cut(bk);
    part_faces_removed(bk);
    part_holes(bk);
    bool wear[KLY_CHAR_GARMENT_COUNT];
    garments_worn(&c, nudity, &opt, wear);
    unsigned shod = shoe_feet(bk, wear);
    /* 2. rest positions */
    bk->posture = c.shape.posture;
    update_rest(bk, !bk->baked, shod ? &bk->garment[KLY_CHAR_GARMENT_SHOES] : NULL, shod);
    /* 3. scale */
    float scale_prev = bk->scale;
    float stature = char_young_height(b, mv[MACRO_GENDER]);
    bk->scale = c.shape.height / (stature > 0.5f ? stature : 1.72f);
    /* (a new ground lift moves everything as a new scale does) */
    bk->scale_same = bk->baked && f32_bits(bk->scale) == f32_bits(scale_prev) && f32_bits(bk->ground) == f32_bits(bk->ground_prev) &&
                     f32_bits(bk->posture) == f32_bits(bk->posture_prev);
    bk->ground_prev = bk->ground;
    bk->posture_prev = bk->posture;
    float S = bk->scale;
    for (uint32_t v = 0; v < b->nv + b->nh; ++v) bk->pw[v] = scaled_rest(bk, v, bk->pu[v]);
    for (int j = 0; j < J_COUNT; ++j) bk->jw[j] = kly_v3_scale(bk->ju[j], S);
    for (int l = 0; l < L_COUNT; ++l) bk->lw[l] = kly_v3_scale(bk->lu[l], S);
    part_joint_overrides(bk);
    body_normals(bk);
    CharPose ps = { b, bk->pw, bk->nw, bk->jw, bk->lw, bk->eu * S, S, &bk->shoe_fit };
    /* the push-out's body half meanwhile (the body's positions, normals and
     * removed faces are final from here on) */
    PushStage pst = { bk, &ps, NULL };
    KlyJobCounter pprc = { 0 }, ppc = { 0 };
    if (bk->jobs) kly_job_submit(bk->jobs, push_prep_job, &pst, KLY_JOB_HIGH, &pprc);
    /* the body vertices that moved since the last update (what the morph
     * stage and the live shapes' rigs keep reads) */
    /* (the helpers too: wear and the system eyelashes are bound to them) */
    uint32_t nvh = b->nv + b->nh;
    if (!bk->pw_mn) {
        bk->pw_mn = kly_alloc(sizeof(KlyVec3) * (nvh ? nvh : 1));
        bk->mn_moved = kly_alloc(nvh ? nvh : 1);
        bk->mn_all = true;
    } else {
        bk->mn_all = false;
        for (uint32_t v = 0; v < nvh; ++v) bk->mn_moved[v] = memcmp(&bk->pw_mn[v], &bk->pw[v], sizeof(KlyVec3)) != 0;
    }
    memcpy(bk->pw_mn, bk->pw, sizeof(KlyVec3) * nvh);
    /* ... and since the morph targets were last made (mt_land) */
    if (!bk->pw_mt) {
        bk->pw_mt = kly_alloc(sizeof(KlyVec3) * (nvh ? nvh : 1));
        bk->mt_moved = kly_alloc(nvh ? nvh : 1);
        bk->mt_all = true;
    } else if (!bk->mt_all)
        for (uint32_t v = 0; v < nvh; ++v) bk->mt_moved[v] = memcmp(&bk->pw_mt[v], &bk->pw[v], sizeof(KlyVec3)) != 0;
    /* the elbows', knees' and forward raises' fits from here on */
    if (bk->jobs) {
        bend_chains_begin(bk);
        bk->bend_job_quick = opt.interactive;
        bk->bend_counter = (KlyJobCounter){ 0 };
        kly_job_submit(bk->jobs, bend_chains_job, bk, KLY_JOB_HIGH, &bk->bend_counter);
        bk->bend_started = true;
    }

    /* 4. limb differences (their faces and holes, with the parts' sides
     * they take away, are found before the rest above) */
    /* the body drawn: less the faces under the wear (each item's HIDE
     * faces; the bound parts are still kept out of them), but for those
     * in a replace part's hole (between the hole's edge and the ring: the
     * skin round the part shows through it) */
    for (uint32_t f = 0; f < b->nf; ++f) bk->face_drawn[f] = !bk->face_removed[f];
    for (uint32_t k = 0; k < bk->wear_n; ++k) {
        const CharWear *w = bk->wcache.data[bk->wear_of[k]].w;
        /* (not under hair: its cards part, and what shows between them is
         * the scalp, painted in the hair's colour, not a hole in the head) */
        if (w->desc.kind == KLY_CHAR_WEAR_HAIR) continue;
        for (uint32_t i = 0; i < w->nhide; ++i) bk->face_drawn[w->hide[i]] = 0;
    }
    if (bk->holes) {
        const float *phi = char_holes_phi(bk->holes);
        for (uint32_t f = 0; f < b->nf; ++f)
            for (int q = 0; !bk->face_removed[f] && !bk->face_drawn[f] && q < 4; ++q)
                if (phi[b->quads[4 * f + q]] < 0) bk->face_drawn[f] = 1;
    }

    /* the body's capsules (hair rests on them, legs keep apart) */
    bk->ncol = body_colliders(b, &ps, &bk->bparts, 0, NULL, bk->o_col, BAKE_COLLIDER_MAX);

    /* 5. parts */
    for (uint32_t i = 0; i < bk->parts.len; ++i) part_free(&bk->parts.data[i]);
    kly_vec_clear(&bk->parts);
    bk->nrgen = 0;
    rigid_gen_add(bk, &ps, RG_EYES, 0, 0, 0, cm_saturate(c.eyes.gaze));
    rigid_gen_add(bk, &ps, RG_MOUTH, 0, 0, 0, 0);
    for (int l = 0; l < KLY_CHAR_LIMB_COUNT; ++l) {
        int cut = c.limbs[l].cut;
        if (cut == KLY_CHAR_LIMB_FULL || !b->loops[cut_loop(l, cut)].len) continue;
        rigid_gen_add(bk, &ps, RG_CAP, l, cut, 0, 0);
        if (c.limbs[l].prosthetic) rigid_gen_add(bk, &ps, RG_PROSTHESIS, l, cut, 0, 0);
    }
    /* hair */
    uint64_t hk = hair_key(&c.hair);
    if (!bk->hair_valid || bk->hair_key != hk) {
        attach_free(&bk->hair);
        bk->hair_ok = attach_hair(b, &c.hair, &bk->hair);
        bk->hair_key = hk;
        hair_strand_dirs(b, &c.hair, &bk->hair, &bk->hair.dir);
        bk->hair_valid = true;
        bk->bind_gen++;
    }
    int32_t hair_part = -1;
    if (bk->hair_ok) {
        attach_eval(&bk->hair, &ps, kly_vec_push_zero(&bk->parts));
        hair_part = (int32_t)(bk->parts.len - 1);
    }
    /* the sculpted hair (the locks over the cap and the strand rig's) */
    if (!bk->sculpt_valid || bk->sculpt_key != hk) {
        struct SculptShared *was = bk->sculpt_held;
        bk->sculpt = hair_sculpt_get(b, &c.hair, bk->jobs, &bk->sculpt_held);
        hair_sculpt_release(was);
        bk->sculpt_key = hk;
        bk->sculpt_valid = true;
    }
    /* the strand rig and what follows it */
    if (!bk->rig_valid || bk->rig_key != hk) {
        hair_rig_free(&bk->rig);
        bk->rig_ok = hair_rig_build(b, &c.hair, bk->sculpt, &bk->rig) && bk->rig.guides.len <= BAKE_HAIR_STRAND_MAX;
        bk->rig_key = hk;
        bk->rig_valid = true;
        bk->bind_gen++;
    }
    bk->nstrand = 0;
    bk->joint_count = J_COUNT;
    bk->strand_part_first = bk->parts.len;
    if (bk->rig_ok) {
        /* (the clothes over the torso: as far off the skin as the
         * outermost one's shell, attach_garment's offset at its rank, and
         * its cloth) */
        bk->rig.cloth = 0.0f;
        uint32_t grank = 0;
        for (uint32_t layer = 0; layer < 3; ++layer)
            for (int g = 0; g < KLY_CHAR_GARMENT_COUNT; ++g) {
                bool worn_g = false;
                for (uint32_t i = 0; i < c.garments.len; ++i) worn_g = worn_g || c.garments.data[i].kind == g;
                if (!worn_g || kly_char_garment_layer((KlyCharGarmentKind)g) != layer) continue;
                if (g == KLY_CHAR_GARMENT_TOP || g == KLY_CHAR_GARMENT_TSHIRT || g == KLY_CHAR_GARMENT_LONGSLEEVE || g == KLY_CHAR_GARMENT_COAT)
                    bk->rig.cloth = fmaxf(bk->rig.cloth, (0.0035f + 0.0035f * (float)grank + (g == KLY_CHAR_GARMENT_COAT ? 0.008f : 0.0f) + 0.0015f) * S);
                grank++;
            }
        hair_rig_eval(&bk->rig, &ps, bk->o_col, bk->ncol, J_COUNT, bk->hj, &bk->parts, bk->gp);
        for (uint32_t g = 0; g < bk->rig.guides.len; ++g)
            bk->o_strand[bk->nstrand++] = (KlyCharStrand){ J_COUNT + g * HAIR_BONES, HAIR_BONES, bk->rig.radius * S, bk->rig.stiffness };
        /* a spring shell or a bun: the cap on its guides */
        if (hair_part >= 0)
            hair_shell_skin(&bk->rig, bk->hair.p.data, bk->hair.bind.data, J_COUNT, &bk->parts.data[hair_part]);
        bk->joint_count = J_COUNT + bk->rig.guides.len * HAIR_BONES;
    }
    bk->strand_part_count = bk->parts.len - bk->strand_part_first;
    /* the lock cards over the cap (springing with it on shell styles) */
    if (!bk->locks_valid || bk->locks_key != hk) {
        attach_free(&bk->locks);
        bk->locks_ok = attach_hair_locks(b, bk->sculpt, false, &bk->locks);
        bk->locks_key = hk;
        bk->locks_valid = true;
        bk->bind_gen++;
    }
    /* its small locks (tips, lifted ends): a material of their own, which
     * the runtime leaves out far away */
    if (!bk->tips_valid || bk->tips_key != hk) {
        attach_free(&bk->tips);
        bk->tips_ok = attach_hair_locks(b, bk->sculpt, true, &bk->tips);
        bk->tips_key = hk;
        bk->tips_valid = true;
        bk->bind_gen++;
    }
    if (!bk->facial_valid || bk->facial_key != c.hair.facial) {
        attach_free(&bk->facial);
        bk->facial_ok = attach_facial_hair(b, c.hair.facial, &bk->facial);
        bk->facial_key = c.hair.facial;
        hair_strand_dirs(b, NULL, &bk->facial, &bk->facial.dir);
        bk->facial_valid = true;
        bk->bind_gen++;
    }
    if (!bk->flocks_valid || bk->flocks_key != c.hair.facial) {
        attach_free(&bk->flocks);
        bk->flocks_ok = attach_facial_locks(b, c.hair.facial, &bk->flocks);
        bk->flocks_key = c.hair.facial;
        bk->flocks_valid = true;
        bk->bind_gen++;
    }
    /* their parts, in that order, evaluated on the workers (each writes
     * its own part only) */
    bk->follow_part[FOLLOW_HAIR] = hair_part;
    bk->follow_part[FOLLOW_LOCKS] = bk->follow_part[FOLLOW_TIPS] = -1;
    bk->follow_part[FOLLOW_FACIAL] = bk->follow_part[FOLLOW_FACIAL_LOCKS] = -1;
    if (bk->locks_ok) kly_vec_push_zero(&bk->parts), bk->follow_part[FOLLOW_LOCKS] = (int32_t)(bk->parts.len - 1);
    if (bk->tips_ok) kly_vec_push_zero(&bk->parts), bk->follow_part[FOLLOW_TIPS] = (int32_t)(bk->parts.len - 1);
    if (bk->facial_ok) kly_vec_push_zero(&bk->parts), bk->follow_part[FOLLOW_FACIAL] = (int32_t)(bk->parts.len - 1);
    if (bk->flocks_ok) kly_vec_push_zero(&bk->parts), bk->follow_part[FOLLOW_FACIAL_LOCKS] = (int32_t)(bk->parts.len - 1);
    {
        LocksJob lj = { bk, &ps };
        kly_job_parallel_for(bk->jobs, 4, 1, locks_chunk, &lj);
    }
    /* garments (wear, above), inner layers first */
    /* the body faces worn clothes hide: a garment over them loses those
     * triangles, and a garment left with none of its own is not drawn.
     * Over replace parts, each garment is cut round their holes
     * (trousers over goat legs end at the knee, a hole round a tail's
     * root), and one with nothing left is not drawn (shoes over hooves). */
    uint8_t *worn = worn_faces(bk);
    uint32_t rank = 0;
    for (int g = 0; g < KLY_CHAR_GARMENT_COUNT; ++g) bk->garment_part[g] = bk->follow_part[g] = -1;
    for (uint32_t layer = 0; layer < 3; ++layer)
        for (int g = 0; g < KLY_CHAR_GARMENT_COUNT; ++g) {
            if (!wear[g] || kly_char_garment_layer((KlyCharGarmentKind)g) != layer) continue;
            garment_make(bk, g, rank);
            rank++;
            bk->garment_cut_on[g] = bk->garment_ok[g] && bk->holes && garment_cut_make(bk, g);
            {
                uint64_t h = bk->garment_cut_on[g] ? bk->garment_cut_h[g] : 0;
                if (h != bk->garment_cut_hash[g]) bk->garment_cut_hash[g] = h, bk->bind_gen++;
            }
            const CharAttach *ga = garment_attach(bk, g);
            /* (a garment kind a part can't be worn with: not drawn) */
            if (!bk->garment_ok[g] || !ga->tri.len || garment_covered(ga, worn) || part_conflicts_garment(bk, g)) continue;
            CharPart *gp = kly_vec_push_zero(&bk->parts);
            bk->garment_part[g] = (int32_t)(bk->parts.len - 1);
            bk->follow_part[g] = bk->garment_part[g];
            attach_eval(ga, &ps, gp);
            if (worn) garment_uncover(ga, worn, gp);
            /* the skin under a shoe isn't drawn */
            char_shoe_feet(ga, bk->face_removed, gp, bk->face_drawn);
        }
    kly_free(worn);
    if (c.accessories.glasses != KLY_CHAR_GLASSES_NONE) rigid_gen_add(bk, &ps, RG_GLASSES, 0, 0, c.accessories.glasses, 0);
    if (c.accessories.hearing_aids != KLY_CHAR_HEARING_NONE) rigid_gen_add(bk, &ps, RG_HEARING, 0, 0, c.accessories.hearing_aids, 0);
    if (nudity && c.anatomy.genitals == KLY_CHAR_GENITALS_PENIS)
        rigid_gen_add(bk, &ps, RG_GENITAL, 0, 0, c.anatomy.genital_variant, c.anatomy.genital_size);
    /* the system eyelashes (with their texture: without it the cards would
     * be solid), unless worn ones replace them */
    const CharSysMesh *lash = b->sys && has_sys_mesh(b, SYS_EYELASHES) ? &b->sys[SYS_EYELASHES] : NULL;
    if (lash && !opt.no_textures && !wear_has(bk, KLY_CHAR_WEAR_EYELASHES) && lashes_texture(bk, tex_size))
        mhclo_part(bk, MAT_LASHES, lash->bind, lash->uv, NULL, lash->nv, lash->tri, lash->ntri, &lash->scale);
    /* the wear items, each with a material of its own (drawing order),
     * cut round replace parts' holes (a hole round a tail's root, trousers
     * ending at goat legs' knees) */
    for (uint32_t k = 0; k < bk->wear_n; ++k) {
        WearCache *e = &bk->wcache.data[bk->wear_of[k]];
        const CharWear *cw = bk->holes ? wear_cut(bk, e) : NULL;
        const CharWear *u = cw ? cw : e->w;
        mhclo_part(bk, MAT_WEAR + (int)k, u->bind, u->uv, u->weld, u->nv, u->tri, u->ntri, &u->scale);
        /* worn hair's strands run away from the crown (the hair shader's
         * highlight follows them): the atlas's own directions turn from
         * island to island, which lit whole islands as pale patches */
        if (e->w->desc.kind == KLY_CHAR_WEAR_HAIR) {
            CharPart *hp = &bk->parts.data[bk->parts.len - 1];
            KlyVec3 crown = kly_v3_lerp(ps.land[L_HEAD_TOP], ps.land[L_HEAD_BACK], 0.25f);
            kly_vec_resize(&hp->dir, hp->p.len);
            kly_vec_resize(&hp->col, hp->p.len);
            for (uint32_t v = 0; v < hp->p.len; ++v) {
                KlyVec3 g = kly_v3_sub(hp->p.data[v], crown);
                hp->dir.data[v] = kly_v3_len2(g) > 1e-10f ? kly_v3_norm(g) : kly_v3(0, -1, 0);
                /* the shader's data (pbr.slang): a little shade, the
                 * painted value, and the highlight shifted along the
                 * strands by a broad noise, so the band across the crown
                 * breaks up as the made hair's does lock by lock */
                KlyVec3 q = kly_v3_scale(hp->p.data[v], 30.0f / bk->scale);
                float sh = cm_noise3(q, 0x5eedu), val = cm_noise3(kly_v3_scale(q, 2.3f), 0x7a1u);
                hp->col.data[v] = kly_v4(0.85f, 0.5f + 0.12f * val, 0.5f + 0.45f * sh, 1.0f);
            }
        }
    }
    /* the parts (their bones after the hair rig's) */
    part_instances(bk);
    /* with live shapes, on jobs once the parts are pushed out, while the
     * output and the other morphs are made: their strand rig and collider
     * deltas (which read the body, its colliders and the strand parts, none
     * of which change from here on) and the garment corrective's re-bake of
     * the garments */
    bool any_live = false;
    for (uint32_t t = 0; t < bk->ntt; ++t) any_live = any_live || bk->live[t];
    bk->strand_vn = 0;
    for (uint32_t k = 0; k < bk->strand_part_count; ++k) bk->strand_vn += bk->parts.data[bk->strand_part_first + k].p.len;
    kly_free(bk->lrig_of);
    bk->lrig_of = NULL;
    bk->lrig_count = 0;
    bk->lp_valid = false;
    KlyJobCounter lpc = { 0 }, lrc = { 0 };
    /* bound parts stay outside the body (on every worker: the stages after
     * it that read the parts' positions wait for it first), then what is
     * left of the garments under the worn clothes over them */
    if (bk->jobs) {
        kly_job_wait(bk->jobs, &pprc);
        kly_job_submit(bk->jobs, push_parts_job, &pst, KLY_JOB_HIGH, &ppc);
    } else {
        pst.prep = attach_push_prepare(&ps, bk->face_removed, &bk->push, NULL);
        push_parts_job(&pst);
    }

    /* 6. geometry */
    /* the body's render vertices, then each part's; triangles by material */
    uint32_t *part_first = kly_alloc(sizeof(uint32_t) * (bk->parts.len + 1));
    uint32_t out_nv = b->nr, mat_n[MAT_COUNT] = { 0 };
    for (uint32_t f = 0; f < b->nf; ++f) {
        if (!bk->face_drawn[f]) continue;
        mat_n[(b->ftag[f].flags & (FL_EYE_SOCKET | FL_MOUTH_IN)) ? MAT_INNER : MAT_SKIN] += 6;
    }
    for (uint32_t i = 0; i < bk->parts.len; ++i) {
        part_first[i] = out_nv;
        out_nv += bk->parts.data[i].p.len;
        mat_n[bk->parts.data[i].material] += bk->parts.data[i].tri.len - bk->parts.data[i].own_idx;
        mat_n[bk->parts.data[i].own_mat] += bk->parts.data[i].own_idx;
    }
    kly_vec_resize(&bk->o_pos, out_nv);
    kly_vec_resize(&bk->o_nrm, out_nv);
    kly_vec_resize(&bk->o_uv, out_nv);
    kly_vec_resize(&bk->o_vcol, out_nv);
    kly_vec_resize(&bk->o_dir, out_nv);
    kly_vec_resize(&bk->o_skin, out_nv);
    if (bk->o_jcap < out_nv) {
        bk->o_jcap = out_nv + out_nv / 4;
        bk->o_j = kly_realloc(bk->o_j, sizeof(*bk->o_j) * bk->o_jcap);
        bk->o_w = kly_realloc(bk->o_w, sizeof(*bk->o_w) * bk->o_jcap);
    }
    /* 7. skeleton: rest pose with identity orientations (the hair rig after
     * the standard joints) */
    for (uint32_t h = 0; h + J_COUNT < bk->joint_count; ++h) {
        const HairJoint *hj = &bk->hj[h];
        KlyCharJoint *oj = &bk->o_joints[J_COUNT + h];
        if (J_COUNT + h < bk->part_joint0) /* (the parts' bones are named) */
            snprintf(bk->joint_names[h], sizeof bk->joint_names[h], "HairStrand%u_%u", h / HAIR_BONES, h % HAIR_BONES);
        oj->name = bk->joint_names[h];
        oj->parent = hj->parent;
        KlyVec3 par = hj->parent >= J_COUNT ? bk->hj[hj->parent - J_COUNT].pos : bk->jw[hj->parent];
        oj->local = (KlyTransform){ kly_v3_sub(hj->pos, par), kly_quat_identity(), kly_v3(1, 1, 1) };
        oj->inverse_bind = kly_mat4_translate(kly_v3_neg(hj->pos));
        oj->position = hj->pos;
        oj->tail = hj->tail;
    }
    for (int j = 0; j < J_COUNT; ++j) {
        KlyCharJoint *oj = &bk->o_joints[j];
        oj->name = char_joint_names[j];
        oj->parent = char_joint_parent[j];
        KlyVec3 par = oj->parent >= 0 ? bk->jw[oj->parent] : kly_v3(0, 0, 0);
        oj->local = (KlyTransform){ kly_v3_sub(bk->jw[j], par), kly_quat_identity(), kly_v3(1, 1, 1) };
        oj->inverse_bind = kly_mat4_translate(kly_v3_neg(bk->jw[j]));
        oj->position = bk->jw[j];
        /* tip: the first child's head, else the template's bone direction */
        oj->tail = kly_v3(0, 0, 0);
        for (int ch = j + 1; ch < J_COUNT; ++ch)
            if (char_joint_parent[ch] == j) {
                oj->tail = kly_v3_sub(bk->jw[ch], bk->jw[j]);
                break;
            }
        if (kly_v3_len2(oj->tail) == 0)
            oj->tail = kly_v3_scale(posture_on_dir(bk, posture_level(j), kly_v3_sub(bk->b->jt0[j], bk->b->j0[j])), bk->scale);
        if (bk->jovr_on[j]) oj->tail = bk->jovr_tail[j];
    }

    /* 8. morph targets (normal deltas follow the body where it moved) */
    /* An interactive bake leaves the expressions, their correctives and
     * the live shapes to kly_char_baker_refine. While the output vertex
     * layout and the targets are the last bake's it keeps that bake's
     * morphs in place (kept: their deltas made on an earlier body), else
     * it has them without deltas until the refinement lands. Their names,
     * kinds, weights and drivers and the live shapes' rig deltas are the
     * full bake's either way (all the simulation reads of them). */
    MorphTaskVec tasks = { 0 };
    U32Vec targets = { 0 };
    morph_tasks(bk, &tasks, &targets);
    uint64_t layout = layout_key(bk, part_first, out_nv);
    const bool skip = opt.interactive && tasks.len;
    bool kept = skip && bk->baked && layout == bk->layout_key && bk->tail_start == tasks.len && bk->o_morph.len >= tasks.len &&
                bk->morph_target.len >= tasks.len && !memcmp(bk->morph_target.data, targets.data, sizeof(uint32_t) * tasks.len);
    uint32_t kept_end = 0; /* (where the kept morphs' entries end) */
    if (kept) {
        kly_vec_resize(&bk->o_morph, tasks.len);
        kly_vec_resize(&bk->morph_target, tasks.len);
        for (uint32_t i = 0; i < tasks.len; ++i) {
            KlyCharMorph *m = &bk->o_morph.data[i];
            uint32_t first = (uint32_t)(((uintptr_t)m->indices - (uintptr_t)bk->o_midx.data) / sizeof(uint32_t));
            if (first + m->count > kept_end) kept_end = first + m->count;
            m->indices = (const uint32_t *)(uintptr_t)first; /* (fixed up again below) */
            m->weight = tasks.data[i].weight;
        }
        kly_vec_resize(&bk->o_midx, kept_end);
        kly_vec_resize(&bk->o_mpos, kept_end);
        kly_vec_resize(&bk->o_mnrm, kept_end);
    } else {
        kly_vec_clear(&bk->o_morph);
        kly_vec_clear(&bk->o_midx);
        kly_vec_clear(&bk->o_mpos);
        kly_vec_clear(&bk->o_mnrm);
        kly_vec_clear(&bk->morph_target);
        for (uint32_t i = 0; i < targets.len; ++i) kly_vec_push(&bk->morph_target, targets.data[i]);
        if (skip) {
            for (uint32_t i = 0; i < tasks.len; ++i) kly_vec_push(&bk->o_morph, morph_header(bk, &tasks.data[i]));
            bk->pl_valid = bk->mh_valid = false;
        }
    }
    kly_vec_free(&targets);
    MorphScratch ms = { 0 };
    if (!bk->s_dw) {
        bk->s_dw = kly_calloc(b->nv + b->nh + 1, sizeof(KlyVec3)); /* (helpers too) */
        bk->s_dn = kly_calloc(b->nv ? b->nv : 1, sizeof(KlyVec3));
        bk->s_in_s = kly_calloc(b->nv + b->nh + 1, 1);
        bk->s_in_r = kly_calloc(b->nv ? b->nv : 1, 1);
        bk->s_fmark = kly_calloc(b->nf ? b->nf : 1, 1);
        bk->s_fcross = kly_alloc(sizeof(KlyVec3) * (b->nf ? b->nf : 1));
    }
    if (bk->s_out_cap < out_nv || !bk->s_ro) {
        kly_free(bk->s_ro);
        kly_free(bk->s_rn);
        kly_free(bk->s_rm);
        kly_free(bk->s_bmark);
        kly_free(bk->s_part_of);
        bk->s_out_cap = out_nv + out_nv / 4 + 1;
        bk->s_ro = kly_calloc(bk->s_out_cap, sizeof(KlyVec3));
        bk->s_rn = kly_calloc(bk->s_out_cap, sizeof(KlyVec3));
        bk->s_rm = kly_calloc(bk->s_out_cap, 1);
        bk->s_bmark = kly_calloc(bk->s_out_cap, 1);
        bk->s_part_of = kly_alloc(sizeof(uint32_t) * bk->s_out_cap);
    }
    ms.dw = bk->s_dw, ms.dn = bk->s_dn, ms.in_s = bk->s_in_s, ms.in_r = bk->s_in_r, ms.fmark = bk->s_fmark;
    ms.fcross = bk->s_fcross, ms.ro = bk->s_ro, ms.rn = bk->s_rn, ms.rm = bk->s_rm, ms.bmark = bk->s_bmark;
    ms.part_of = bk->s_part_of;
    ms.cd = chunk_cd(bk, 0);
    ms.om = &bk->o_morph, ms.oidx = &bk->o_midx, ms.opos = &bk->o_mpos, ms.onrm = &bk->o_mnrm, ms.otarget = &bk->morph_target;
    ms_begin(bk, &ms, part_first, out_nv);
    bk->pending = skip;
    bk->layout_key = layout;
    /* An interactive bake makes no morphs before the legs' and the bends'
     * (the targets and the garment corrective are its refinement's), and
     * those read the body and the parts' bindings only: made while the
     * parts are pushed out (a full bake's after its targets) */
    bk->strand_v0 = bk->strand_part_count ? part_first[bk->strand_part_first] : 0;
    if (opt.interactive) {
        bk->tail_start = bk->o_morph.len;
        legs_press_morph(bk, &ms, out_nv);
        joint_bend_morphs(bk, &ms, part_first, out_nv, true);
        if (bk->bend_quick) bk->pending = true;
    }
    /* the parts pushed out */
    if (bk->jobs) kly_job_wait(bk->jobs, &ppc);
    if (any_live) {
        if (!bk->face_t || bk->face_n != bk->ntt) face_init(bk);
        face_key(bk);
        /* a target that isn't live this bake drops what it kept */
        for (uint32_t t = 0; t < bk->ntt; ++t)
            if (!bk->live[t]) bk->mcache[t].f_valid = bk->mcache[t].r_valid = false;
    } else if (bk->face_t)
        for (uint32_t t = 0; t < bk->ntt; ++t) bk->mcache[t].f_valid = bk->mcache[t].r_valid = false;
    /* (an interactive bake leaves the garment corrective to the
     * refinement: its re-bake at the live weights too) */
    const bool live_push = any_live && !opt.interactive;
    if (any_live && bk->jobs) {
        kly_job_submit(bk->jobs, live_rigs_job, bk, KLY_JOB_NORMAL, &lrc);
        if (live_push) kly_job_submit(bk->jobs, live_push_job, bk, KLY_JOB_NORMAL, &lpc);
    }

    /* 6. geometry (continued) */
    /* the body's render vertices in fixed blocks, then each part (on the
     * workers: each item writes its own vertices only) */
    {
        GeoJob gj = { bk, part_first, (b->nr + GEO_BLOCK - 1) / GEO_BLOCK };
        kly_job_parallel_for(bk->jobs, gj.blocks + bk->parts.len, 1, geo_chunk, &gj);
    }
    uint32_t total_idx = 0, slot_first[MAT_COUNT];
    for (int m = 0; m < MAT_COUNT; ++m) slot_first[m] = total_idx, total_idx += mat_n[m];
    kly_vec_resize(&bk->o_idx, total_idx);
    /* the body's faces in blocks, then each part (each item's indices at
     * where filling them in that order puts them: within a material, the
     * body's faces in order, then the parts'), on the workers */
    {
        IdxJob ij = { bk, part_first, (b->nf + IDX_BLOCK - 1) / IDX_BLOCK, NULL };
        uint32_t nitem = ij.blocks + bk->parts.len;
        ij.at = kly_alloc(sizeof(uint32_t) * 2 * (nitem ? nitem : 1));
        uint32_t fill[MAT_COUNT];
        memcpy(fill, slot_first, sizeof fill);
        for (uint32_t k = 0; k < ij.blocks; ++k) {
            uint32_t f1 = (k + 1) * IDX_BLOCK < b->nf ? (k + 1) * IDX_BLOCK : b->nf, n_skin = 0, n_inner = 0;
            for (uint32_t f = k * IDX_BLOCK; f < f1; ++f)
                if (bk->face_drawn[f]) *((b->ftag[f].flags & (FL_EYE_SOCKET | FL_MOUTH_IN)) ? &n_inner : &n_skin) += 6;
            ij.at[2 * k] = fill[MAT_SKIN], ij.at[2 * k + 1] = fill[MAT_INNER];
            fill[MAT_SKIN] += n_skin, fill[MAT_INNER] += n_inner;
        }
        for (uint32_t i = 0; i < bk->parts.len; ++i) {
            const CharPart *p = &bk->parts.data[i];
            uint32_t split = p->tri.len - p->own_idx, *at = &ij.at[2 * (ij.blocks + i)];
            at[0] = fill[p->material], fill[p->material] += split;
            at[1] = fill[p->own_mat], fill[p->own_mat] += p->own_idx;
        }
        kly_job_parallel_for(bk->jobs, nitem, 1, idx_chunk, &ij);
        kly_free(ij.at);
    }
    part_seam_normals(bk, total_idx);
    kly_vec_clear(&bk->o_sub);
    uint32_t slot_to_mat[MAT_COUNT];
    uint32_t nmat = 0;
    for (int m = 0; m < MAT_COUNT; ++m) {
        slot_to_mat[m] = UINT32_MAX;
        if (!mat_n[m]) continue;
        slot_to_mat[m] = nmat;
        KlySubmesh sm = { slot_first[m], mat_n[m], nmat };
        kly_vec_push(&bk->o_sub, sm);
        nmat++;
    }
    /* the sculpted hair's and the shoes' levels of detail: each part's
     * coarser triangles (or its own where it has none), after the
     * submeshes' indices; the small locks have none at level 2 (left out
     * there) */
    bk->o_nidx = total_idx;
    kly_vec_clear(&bk->o_lod);
    static const int lod_mat[4] = { MAT_HAIR_LOCKS, MAT_HAIR_CARDS, MAT_HAIR_TIPS, MAT_GARMENT + KLY_CHAR_GARMENT_SHOES };
    for (uint32_t level = 1; level <= 2; ++level)
        for (int k = 0; k < 4; ++k) {
            int m = lod_mat[k];
            if (!mat_n[m] || (m == MAT_HAIR_TIPS && level == 2)) continue;
            bool any = false;
            for (uint32_t i = 0; i < bk->parts.len && !any; ++i) any = bk->parts.data[i].material == m && bk->parts.data[i].tri_lod[level - 1].len;
            if (!any) continue;
            uint32_t at = bk->o_idx.len;
            for (uint32_t i = 0; i < bk->parts.len; ++i) {
                const CharPart *p = &bk->parts.data[i];
                if (p->material != m) continue;
                bool own = p->tri_lod[level - 1].len > 0;
                const uint32_t *src = own ? p->tri_lod[level - 1].data : p->tri.data;
                uint32_t cnt = own ? p->tri_lod[level - 1].len : p->tri.len;
                for (uint32_t t = 0; t < cnt; ++t) kly_vec_push(&bk->o_idx, part_first[i] + src[t]);
            }
            KlyCharLodSubmesh ls = { { at, bk->o_idx.len - at, slot_to_mat[m] }, level };
            kly_vec_push(&bk->o_lod, ls);
        }
    /* tangents on a worker while the skeleton and the morphs are made
     * (which don't read them); the result takes them at the end */
    KlyJobCounter tanc = { 0 };
    if (bk->jobs) kly_job_submit(bk->jobs, tangents_job, bk, KLY_JOB_HIGH, &tanc);
    else compute_tangents(bk);

    /* the live shapes' push-out of garments in creases */
    if (!skip && any_live) {
        crease_list(bk, &ms, part_first);
        if (ms.creases.len) crease_begin(bk, &ms, part_first);
    }
    /* the live shapes' strand rig and colliders (on their job since the
     * push-out), before their morphs (which carry the strand vertices' part) */
    if (!skip) {
        /* the expressions and their correctives meanwhile (they read none
         * of it; the output is the same arrays as one stage over every
         * task) */
        uint32_t n_plain = 0;
        while (n_plain < tasks.len && tasks.data[n_plain].kind != KLY_CHAR_MORPH_SHAPE) n_plain++;
        bk->mt_gen++;
        build_morphs(bk, &ms, tasks.data, n_plain, part_first, out_nv, true);
        if (any_live && bk->jobs) kly_job_wait(bk->jobs, &lrc);
        else if (any_live) live_rigs(bk, bk->strand_vn);
        build_morphs(bk, &ms, tasks.data + n_plain, tasks.len - n_plain, part_first, out_nv, false);
        mt_land(bk);
    } else if (any_live && bk->jobs)
        kly_job_wait(bk->jobs, &lrc);
    else if (any_live)
        live_rigs(bk, bk->strand_vn);
    kly_vec_free(&tasks);
    if (live_push && bk->jobs) kly_job_wait(bk->jobs, &lpc);
    else if (live_push) live_push_prepare(bk);
    if (!opt.interactive) {
        bk->tail_start = bk->o_morph.len;
        if (live_push) live_garment_corrective(bk, &ms, part_first, out_nv);
        legs_press_morph(bk, &ms, out_nv);
        joint_bend_morphs(bk, &ms, part_first, out_nv, false);
        if (bk->bend_quick) bk->pending = true;
    }
    part_param_morphs(bk, &ms, part_first, out_nv);
    morph_fixup(bk, &bk->o_morph, &bk->o_midx, &bk->o_mpos, &bk->o_mnrm, &bk->morph_target);
    ms_end(&ms);
    /* kept for a refinement */
    if (bk->part_first_cap < bk->parts.len + 1) {
        kly_free(bk->part_first);
        bk->part_first_cap = bk->parts.len + 1;
        bk->part_first = kly_alloc(sizeof(uint32_t) * bk->part_first_cap);
    }
    memcpy(bk->part_first, part_first, sizeof(uint32_t) * (bk->parts.len + 1));
    bk->out_nv = out_nv;
    kly_free(part_first);

    /* 9. textures */
    bool textures = !opt.no_textures;
    uint32_t ntex = 0;
    for (int t = 0; t < TEX_COUNT; ++t) bk->ti[t][0] = bk->ti[t][1] = bk->ti[t][2] = -1;
    if (textures) {
        if (!bk->gbuf || bk->gbuf_size != tex_size) {
            kly_free(bk->gbuf);
            bk->gbuf = skin_gbuffer(b, tex_size);
            bk->gbuf_size = tex_size;
            for (int t = 0; t < TEX_COUNT; ++t) bk->tex_valid[t] = false;
        }
        /* each texture's inputs; the clothes at half the skin's size (painted at
         * the scale fabrics read at; much of it is under other layers) */
        bool any_cloth = false;
        for (int g = 0; g < KLY_CHAR_GARMENT_COUNT; ++g) any_cloth = any_cloth || mat_n[MAT_GARMENT + g];
        uint32_t half = tex_size >= 128 ? tex_size / 2 : tex_size;
        uint64_t key[TEX_COUNT];
        /* the skin reads the hair's colour, style, facial hair and brows,
         * not its shape (a hair length drag repaints no skin) */
        KlyVec3 hair_srgb = kly_char_hair_srgb(&c.hair);
        uint64_t hk_skin = kly_hash_combine(kly_hash_bytes(&hair_srgb, sizeof hair_srgb, 7),
                                            ((uint64_t)(uint32_t)c.hair.style << 32) | (uint32_t)c.hair.facial);
        hk_skin = kly_hash_combine(hk_skin, (uint64_t)(int64_t)(c.hair.brows * 1e6f));
        bool worn_hair = wear_has(bk, KLY_CHAR_WEAR_HAIR);
        hk_skin = kly_hash_combine(hk_skin, worn_hair);
        key[TEX_SKIN] = kly_hash_combine(kly_hash_bytes(&c.skin, sizeof c.skin, c.seed), hk_skin);
        key[TEX_SKIN] = kly_hash_combine(key[TEX_SKIN], ((uint64_t)nudity << 1) | (uint64_t)chest);
        key[TEX_SKIN] = kly_hash_combine(key[TEX_SKIN], kly_hash_bytes(&c.anatomy, sizeof c.anatomy, 3));
        key[TEX_EYES] = kly_hash_bytes(&c.eyes, sizeof c.eyes, 11);
        key[TEX_CLOTH] = kly_hash_combine(kly_hash_bytes(wear, sizeof wear, c.seed), c.garments.len);
        for (uint32_t i = 0; i < c.garments.len; ++i)
            key[TEX_CLOTH] = kly_hash_combine(key[TEX_CLOTH], kly_hash_bytes(&c.garments.data[i], sizeof(KlyCharGarment), i));
        KlyVec3 hair_col = kly_char_hair_srgb(&c.hair);
        key[TEX_HAIR] = kly_hash_combine(kly_hash_u64((uint64_t)c.hair.style + 1), (uint64_t)c.hair.facial + 1);
        /* what the hair's painting reads of its volume: coils and sections */
        key[TEX_HAIR] = kly_hash_combine(key[TEX_HAIR], (uint64_t)(int64_t)(c.hair.coil * 1e6f));
        key[TEX_HAIR] = kly_hash_combine(key[TEX_HAIR], (uint64_t)(int64_t)(c.hair.clump * 1e6f));
        /* and the growth direction (the parting, the fringe) */
        key[TEX_HAIR] = kly_hash_combine(key[TEX_HAIR], (uint64_t)(int64_t)(c.hair.part * 1e6f));
        key[TEX_HAIR] = kly_hash_combine(key[TEX_HAIR], (uint64_t)(int64_t)(c.hair.fringe * 1e6f));
        key[TEX_HAIR] = kly_hash_combine(key[TEX_HAIR], kly_hash_bytes(&hair_col, sizeof hair_col, 5));
        bool want[TEX_COUNT] = { true, true, any_cloth, mat_n[MAT_HAIR] > 0 };
        for (int t = 0; t < TEX_COUNT; ++t) {
            if (!want[t]) continue;
            if (!bk->tex_valid[t] || bk->tex_key[t] != key[t]) {
                CharMaps *m = &bk->tex[t];
                if (t == TEX_SKIN) skin_texture(b, bk->gbuf, tex_size, &c, nudity, chest, worn_hair, bk->jobs, m);
                else if (t == TEX_EYES) eye_texture(&c.eyes, bk->jobs, m);
                else if (t == TEX_CLOTH) cloth_texture(b, bk->gbuf, tex_size, half, &c, wear, bk->jobs, m);
                else {
                    hair_atlas_texture(b, bk->gbuf, tex_size, tex_size, &c, bk->jobs, m);
                    hair_colorize(m->albedo.data, m->albedo.len / 4, hair_col);
                }
                bk->tex_hash[t][0] = kly_hash_bytes(m->albedo.data, m->albedo.len, 0);
                bk->tex_hash[t][1] = m->normal.len ? kly_hash_bytes(m->normal.data, m->normal.len, 1) : 0;
                bk->tex_hash[t][2] = m->orm.len ? kly_hash_bytes(m->orm.data, m->orm.len, 2) : 0;
                bk->tex_key[t] = key[t];
                bk->tex_valid[t] = true;
            }
            static const char *const names[TEX_COUNT][3] = { { "skin", "skin.normal", "skin.orm" },
                                                             { "eyes", "eyes.normal", "eyes.orm" },
                                                             { "clothes", "clothes.normal", "clothes.orm" },
                                                             { "hair.strands", NULL, NULL } };
            const CharMaps *m = &bk->tex[t];
            const KlyCharBytes *px[3] = { &m->albedo, &m->normal, &m->orm };
            for (int k = 0; k < 3; ++k) {
                if (!px[k]->len) continue;
                bk->ti[t][k] = (int32_t)ntex;
                bk->o_tex[ntex++] = (KlyCharTexture){ names[t][k], m->w, m->h, m->mips, px[k]->data, px[k]->len, bk->tex_hash[t][k], k > 0 };
            }
        }
    }
    /* the system eyelashes' and the wear items' own textures (read from
     * their files, at most the skin's size), while there is room */
    bk->lashes_ti = -1;
    for (uint32_t k = 0; k < CHAR_WEAR_MAX; ++k) bk->wear_ti[k][0] = bk->wear_ti[k][1] = -1;
    if (textures && mat_n[MAT_LASHES] && bk->lashes_ok && ntex < KLY_CHAR_MAX_TEXTURES) {
        const CharMaps *m = &bk->lashes;
        bk->lashes_ti = (int32_t)ntex;
        bk->o_tex[ntex++] = (KlyCharTexture){ "eyelashes", m->w, m->h, m->mips, m->albedo.data, m->albedo.len, bk->lashes_hash, false };
    }
    for (uint32_t k = 0; textures && k < bk->wear_n; ++k) {
        WearCache *e = &bk->wcache.data[bk->wear_of[k]];
        wear_textures(bk, e, tex_size);
        /* hair and eyebrows in the character's hair colour (made again only
         * when the texture or the colour changes) */
        uint8_t kind = e->w->desc.kind;
        bool recol = (kind == KLY_CHAR_WEAR_HAIR || kind == KLY_CHAR_WEAR_EYEBROWS) && e->maps.albedo.len;
        if (recol) {
            KlyVec3 hc = kly_char_hair_srgb(&c.hair);
            uint64_t rk = kly_hash_combine(e->hash[0], kly_hash_bytes(&hc, sizeof hc, 13));
            if (rk != bk->wear_recol_key[k] || bk->wear_recol[k].len != e->maps.albedo.len) {
                wear_hair_colour(e->maps.albedo.data, e->maps.albedo.len, hc, &bk->wear_recol[k]);
                bk->wear_recol_key[k] = rk;
                bk->wear_recol_hash[k] = kly_hash_bytes(bk->wear_recol[k].data, bk->wear_recol[k].len, 0);
            }
        }
        for (int i = 0; i < 2; ++i) {
            const KlyCharBytes *px = i ? &e->maps.normal : recol ? &bk->wear_recol[k] : &e->maps.albedo;
            if (!px->len || ntex >= KLY_CHAR_MAX_TEXTURES || (i && bk->wear_ti[k][0] < 0)) continue;
            snprintf(bk->wear_tex_names[k][i], sizeof bk->wear_tex_names[k][i], "wear.%s%s", e->id, i ? ".normal" : "");
            bk->wear_ti[k][i] = (int32_t)ntex;
            bk->o_tex[ntex++] = (KlyCharTexture){ bk->wear_tex_names[k][i], e->size[i][0], e->size[i][1], e->size[i][2], px->data, px->len,
                                                  !i && recol ? bk->wear_recol_hash[k] : e->hash[i], i > 0 };
        }
    }
    for (int m = 0; m < MAT_COUNT; ++m) {
        if (slot_to_mat[m] == UINT32_MAX) continue;
        material_for(bk, m, &c, textures, &bk->o_mat[slot_to_mat[m]]);
    }

    if (bk->jobs) kly_job_wait(bk->jobs, &tanc);
    /* 10. result */
    KlyCharBake *o = &bk->out;
    o->vertex_count = out_nv;
    o->positions = bk->o_pos.data;
    o->normals = bk->o_nrm.data;
    o->tangents = bk->o_tan.data;
    o->uvs = bk->o_uv.data;
    o->colors = bk->o_vcol.data;
    o->joints = (const uint16_t(*)[4])bk->o_j;
    o->weights = (const float(*)[4])bk->o_w;
    o->index_count = bk->o_nidx;
    o->indices = bk->o_idx.data;
    o->lod_submeshes = bk->o_lod.data;
    o->lod_submesh_count = bk->o_lod.len;
    o->submeshes = bk->o_sub.data;
    o->submesh_count = bk->o_sub.len;
    o->joints_desc = bk->o_joints;
    o->joint_count = bk->joint_count;
    o->strands = bk->o_strand;
    o->strand_count = bk->nstrand;
    o->colliders = bk->o_col;
    o->collider_count = bk->ncol;
    /* (an interactive bake's kept morphs keep theirs) */
    if (!skip) morph_tangents(bk);
    o->morphs = bk->o_morph.data;
    o->morph_count = bk->o_morph.len;
    o->materials = bk->o_mat;
    o->material_count = nmat;
    o->textures = bk->o_tex;
    o->texture_count = ntex;
    o->anatomy = nudity;
    o->chest_form = chest;
    o->bounds = kly_aabb_empty();
    for (uint32_t v = 0; v < out_nv; ++v) kly_aabb_expand(&o->bounds, bk->o_pos.data[v]);
    kly_vec_resize(&bk->o_cor, out_nv);
    o->centers = char_bake_centers(b, bk->ju, bk->scale, bk->o_pos.data, out_nv, bk->o_cor.data) ? bk->o_cor.data : NULL;
    part_override_centers(bk, (KlyVec3 *)o->centers);

    /* 11. what changed */
    /* the big arrays' hashes are independent of each other (combined below in
     * a fixed order): on the workers when there are some */
    const struct {
        const void *p;
        size_t n;
    } arr[HASH_ARRAYS] = { { bk->o_pos.data, sizeof(KlyVec3) * out_nv },
                           { bk->o_nrm.data, sizeof(KlyVec3) * out_nv },
                           { bk->o_tan.data, sizeof(KlyVec4) * out_nv },
                           { bk->o_idx.data, sizeof(uint32_t) * bk->o_idx.len },
                           { bk->o_uv.data, sizeof(KlyVec2) * out_nv },
                           { bk->o_j, sizeof(*bk->o_j) * out_nv },
                           { bk->o_w, sizeof(*bk->o_w) * out_nv },
                           { bk->o_midx.data, sizeof(uint32_t) * bk->o_midx.len },
                           { bk->o_mpos.data, sizeof(KlyVec3) * bk->o_mpos.len },
                           { bk->o_mnrm.data, sizeof(KlyVec3) * bk->o_mnrm.len },
                           { bk->o_vcol.data, sizeof(KlyVec4) * out_nv } };
    /* every block of the vertex and index arrays; of the morph arrays (7
     * to 9) those written since the last bake (everything past the kept
     * expressions and correctives is: chunks_end marked the rest) */
    uint32_t nb[HASH_ARRAYS], nblk = 0;
    for (int a = 0; a < HASH_ARRAYS; ++a) nblk += nb[a] = hash_blocks(arr[a].n);
    kly_vec_resize(&bk->hash_blk, nblk);
    KlyVec(HashItem) items = { 0 };
    kly_vec_reserve(&items, nblk);
    uint64_t ah_[HASH_ARRAYS];
    const uint64_t *ah = ah_;
    {
        uint32_t at = 0;
        for (int a = 0; a < HASH_ARRAYS; ++a) {
            uint64_t *out = bk->hash_blk.data + at;
            if (a >= 7 && a <= 9) {
                int m = a - 7;
                size_t es = m ? sizeof(KlyVec3) : sizeof(uint32_t);
                if (bk->mh_valid) mh_mark(bk, m, (size_t)(kept ? kept_end : bk->pl_end) * es, arr[a].n);
                if (bk->mh_blk[m].len != nb[a]) {
                    uint32_t old = bk->mh_blk[m].len;
                    kly_vec_resize(&bk->mh_blk[m], nb[a]);
                    if (nb[a] > old) mh_mark(bk, m, (size_t)old * HASH_BLOCK, arr[a].n);
                }
                out = bk->mh_blk[m].data;
                for (uint32_t i = 0; i < nb[a]; ++i)
                    if (!bk->mh_valid || (i < bk->mh_dirty[m].len && bk->mh_dirty[m].data[i]))
                        kly_vec_push(&items, ((HashItem){ arr[a].p, arr[a].n, i, &out[i] }));
            } else {
                for (uint32_t i = 0; i < nb[a]; ++i) kly_vec_push(&items, ((HashItem){ arr[a].p, arr[a].n, i, &out[i] }));
                at += nb[a];
            }
        }
        kly_job_parallel_for(bk->jobs, items.len, 1, hash_chunk, items.data);
        at = 0;
        for (int a = 0; a < HASH_ARRAYS; ++a) {
            if (a >= 7 && a <= 9) {
                ah_[a] = hash_fold(bk->mh_blk[a - 7].data, nb[a], arr[a].n);
                kly_vec_clear(&bk->mh_dirty[a - 7]);
            } else {
                ah_[a] = hash_fold(bk->hash_blk.data + at, nb[a], arr[a].n);
                at += nb[a];
            }
        }
        bk->mh_valid = true;
#ifndef NDEBUG
        /* (the incremental hashes are the full ones) */
        for (int a = 7; a <= 9; ++a) KLY_ASSERT(ah_[a] == blocked_hash(arr[a].p, arr[a].n));
#endif
    }
    kly_vec_free(&items);
    uint64_t h[6];
    h[0] = kly_hash_combine(kly_hash_combine(kly_hash_combine(0, ah[0]), ah[1]), ah[2]);
    h[1] = kly_hash_combine(kly_hash_combine(kly_hash_combine(kly_hash_combine(out_nv, ah[3]), ah[4]), ah[5]), ah[6]);
    h[1] = kly_hash_combine(h[1], ah[10]);
    h[1] = hash_bytes(h[1], bk->o_sub.data, sizeof(KlySubmesh) * bk->o_sub.len);
    h[1] = hash_bytes(h[1], bk->o_lod.data, sizeof(KlyCharLodSubmesh) * bk->o_lod.len);
    h[2] = 0;
    for (int j = 0; j < J_COUNT; ++j) h[2] = hash_bytes(h[2], &bk->jw[j], sizeof(KlyVec3));
    for (uint32_t j = J_COUNT; j < bk->joint_count; ++j) {
        h[2] = hash_bytes(h[2], &bk->o_joints[j].position, sizeof(KlyVec3));
        h[2] = hash_bytes(h[2], &bk->o_joints[j].tail, sizeof(KlyVec3));
        h[2] = hash_bytes(h[2], &bk->o_joints[j].parent, sizeof(int32_t));
        h[2] = kly_hash_combine(h[2], kly_hash_cstr(bk->o_joints[j].name));
    }
    h[2] = hash_bytes(h[2], bk->o_col, sizeof(KlyCharCollider) * bk->ncol);
    h[2] = hash_bytes(h[2], bk->o_strand, sizeof(KlyCharStrand) * bk->nstrand);
    uint64_t h3_arrays_prev = bk->h3_arrays;
    h[3] = morph_hash(bk, ah + 7);
    h[4] = nmat;
    for (uint32_t m = 0; m < nmat; ++m) {
        h[4] = hash_bytes(h[4], &bk->o_mat[m].desc, sizeof(KlyMaterialDesc));
        h[4] = kly_hash_combine(h[4], kly_hash_cstr(bk->o_mat[m].name));
        h[4] = kly_hash_combine(h[4], (uint64_t)(int64_t)bk->o_mat[m].texture);
        h[4] = kly_hash_combine(h[4], ((uint64_t)(uint32_t)bk->o_mat[m].normal_texture << 32) | (uint32_t)bk->o_mat[m].orm_texture);
    }
    h[5] = ntex;
    for (uint32_t t = 0; t < ntex; ++t) h[5] = kly_hash_combine(kly_hash_combine(h[5], bk->o_tex[t].hash), bk->o_tex[t].linear);
    uint32_t dirty = 0;
    if (!bk->baked) dirty = KLY_CHAR_DIRTY_POSITIONS | KLY_CHAR_DIRTY_TOPOLOGY | KLY_CHAR_DIRTY_SKELETON | KLY_CHAR_DIRTY_MORPHS |
                            KLY_CHAR_DIRTY_MATERIALS | KLY_CHAR_DIRTY_TEXTURES;
    else {
        static const uint32_t bits[6] = { KLY_CHAR_DIRTY_POSITIONS, KLY_CHAR_DIRTY_TOPOLOGY, KLY_CHAR_DIRTY_SKELETON,
                                          KLY_CHAR_DIRTY_MORPHS, KLY_CHAR_DIRTY_MATERIALS, KLY_CHAR_DIRTY_TEXTURES };
        for (int i = 0; i < 6; ++i)
            if (h[i] != bk->h[i]) dirty |= bits[i];
        /* the targets are the same: only weights moved */
        if ((dirty & KLY_CHAR_DIRTY_MORPHS) && bk->h3_arrays == h3_arrays_prev)
            dirty = (dirty & ~(uint32_t)KLY_CHAR_DIRTY_MORPHS) | KLY_CHAR_DIRTY_MORPH_WEIGHTS;
    }
    memcpy(bk->h, h, sizeof h);
    kly_char_copy(&bk->desc, &c);
    kly_char_fini(&c);
    bk->baked = true;
    return dirty;
}

/* ---- result helpers ---- */

uint64_t kly_char_bake_hash(const KlyCharBake *o) {
    if (!o) return 0;
    uint64_t h = hash_bytes(o->vertex_count, o->positions, sizeof(KlyVec3) * o->vertex_count);
    h = hash_bytes(h, o->normals, sizeof(KlyVec3) * o->vertex_count);
    h = hash_bytes(h, o->tangents, sizeof(KlyVec4) * o->vertex_count);
    h = hash_bytes(h, o->uvs, sizeof(KlyVec2) * o->vertex_count);
    if (o->colors) h = hash_bytes(h, o->colors, sizeof(KlyVec4) * o->vertex_count);
    h = hash_bytes(h, o->joints, sizeof(*o->joints) * o->vertex_count);
    h = hash_bytes(h, o->weights, sizeof(*o->weights) * o->vertex_count);
    h = hash_bytes(h, o->indices, sizeof(uint32_t) * o->index_count);
    h = hash_bytes(h, o->submeshes, sizeof(KlySubmesh) * o->submesh_count);
    for (uint32_t i = 0; i < o->lod_submesh_count; ++i) {
        const KlyCharLodSubmesh *l = &o->lod_submeshes[i];
        h = hash_bytes(h, l, sizeof *l);
        h = hash_bytes(h, o->indices + l->submesh.first_index, sizeof(uint32_t) * l->submesh.index_count);
    }
    for (uint32_t j = 0; j < o->joint_count; ++j) {
        h = hash_bytes(h, &o->joints_desc[j].position, sizeof(KlyVec3));
        h = hash_bytes(h, &o->joints_desc[j].inverse_bind, sizeof(KlyMat4));
    }
    for (uint32_t i = 0; i < o->morph_count; ++i) {
        const KlyCharMorph *m = &o->morphs[i];
        h = kly_hash_combine(h, kly_hash_cstr(m->name));
        h = hash_bytes(h, &m->weight, sizeof(float));
        h = hash_bytes(h, m->indices, sizeof(uint32_t) * m->count);
        h = hash_bytes(h, m->positions, sizeof(KlyVec3) * m->count);
        h = hash_bytes(h, m->normals, sizeof(KlyVec3) * m->count);
        if (m->tangents) h = hash_bytes(h, m->tangents, sizeof(KlyVec3) * m->count);
        if (m->driver_count) {
            h = hash_bytes(h, m->drivers, sizeof m->drivers);
            h = hash_bytes(h, m->driver_lo, sizeof m->driver_lo);
            h = hash_bytes(h, m->driver_peak, sizeof m->driver_peak);
            h = hash_bytes(h, m->driver_hi, sizeof m->driver_hi);
        }
        h = hash_rig_deltas(h, m, o->joint_count, o->collider_count);
    }
    for (uint32_t i = 0; i < o->material_count; ++i) {
        h = hash_bytes(h, &o->materials[i].desc, sizeof(KlyMaterialDesc));
        h = kly_hash_combine(h, kly_hash_cstr(o->materials[i].name));
    }
    for (uint32_t i = 0; i < o->texture_count; ++i) h = kly_hash_combine(h, o->textures[i].hash);
    return h;
}

KlyMeshData kly_char_bake_mesh(const KlyCharBake *o) {
    KlyMeshData d = { 0 };
    if (!o) return d;
    d.positions = o->positions;
    d.normals = o->normals;
    d.uvs = o->uvs;
    d.tangents = o->tangents;
    d.colors = o->colors;
    d.vertex_count = o->vertex_count;
    d.indices = o->indices;
    d.index_count = o->index_count;
    d.submeshes = o->submeshes;
    d.submesh_count = o->submesh_count;
    return d;
}

int32_t kly_char_bake_find_morph(const KlyCharBake *o, const char *name) {
    if (!o || !name) return -1;
    for (uint32_t i = 0; i < o->morph_count; ++i)
        if (strcmp(o->morphs[i].name, name) == 0) return (int32_t)i;
    return -1;
}

int32_t kly_char_bake_find_material(const KlyCharBake *o, const char *name) {
    if (!o || !name) return -1;
    for (uint32_t i = 0; i < o->material_count; ++i)
        if (strcmp(o->materials[i].name, name) == 0) return (int32_t)i;
    return -1;
}

float kly_char_bake_morph_weight(const KlyCharBake *o, const float *weights, uint32_t i) {
    const KlyCharMorph *m = &o->morphs[i];
    if (!m->driver_count) return weights ? weights[i] : m->weight;
    float w = 1.0f;
    for (uint32_t k = 0; k < m->driver_count && k < 2; ++k) {
        int32_t d = m->drivers[k];
        float x = d >= 0 && (uint32_t)d < o->morph_count && !o->morphs[d].driver_count ? (weights ? weights[d] : o->morphs[d].weight) : 0.0f;
        x = cm_saturate(x);
        float lo = m->driver_lo[k], pk = m->driver_peak[k], hi = m->driver_hi[k] > 0 ? m->driver_hi[k] : 1.0f;
        if (pk != 0.0f) x = x <= lo || x >= hi ? 0.0f : x < pk ? (x - lo) / (pk - lo) : (hi - x) / (hi - pk);
        w *= x;
    }
    return w;
}

void kly_char_bake_apply_morphs(const KlyCharBake *o, const float *weights, KlyVec3 *out) {
    memcpy(out, o->positions, sizeof(KlyVec3) * o->vertex_count);
    /* at the bake's own weights: the garments in creases re-pushed there */
    for (uint32_t k = 0; !weights && k < o->crease_count; ++k) out[o->crease_indices[k]] = o->crease_rest[k];
    for (uint32_t i = 0; i < o->morph_count; ++i) {
        float w = kly_char_bake_morph_weight(o, weights, i);
        if (w == 0.0f) continue;
        const KlyCharMorph *m = &o->morphs[i];
        for (uint32_t k = 0; k < m->count; ++k)
            out[m->indices[k]] = kly_v3_add(out[m->indices[k]], kly_v3_scale(m->positions[k], w));
    }
}

/* The importer's bend table (character_internal.h): each corner's body
 * (presentation, age, muscle and fat at the corner, the rest at their
 * defaults) baked, then its left limbs' tube correctives fitted sample
 * by sample (tube_fit_full, then a pass over each choice), chaining its
 * own correctives as the bake does; the right limbs take the same. The
 * bodies keep only what the fit reads (the posed body; the skin lists are
 * the baker's, shared). */
bool char_bend_fit_table(CharBase *b) {
    static const float pres[2] = { -1.0f, 1.0f }, age[3] = { 11.0f, 25.0f, 90.0f };
    static const float muscle[3] = { 0.0f, 0.3f, 1.0f }, fat[3] = { 0.0f, 0.25f, 1.0f };
    enum { N = 2 * 3 * 3 * 3 };
    KlyCharBaker *bk = kly_char_baker_create((const KlyCharBase *)b);
    if (!bk) return false;
    bk->no_fit = true;
    KlyCharBakeOptions o;
    memset(&o, 0, sizeof o);
    o.gates = kly_char_gates_default();
    o.gates.young_ages = true;
    o.no_textures = true;
    KlyCharBaker *body[N];
    uint32_t n = 0, nvh = b->nv + b->nh;
    bool ok = true;
    for (int g = 0; ok && g < 2; ++g)
        for (int a = 0; ok && a < 3; ++a)
            for (int m = 0; ok && m < 3; ++m)
                for (int w = 0; ok && w < 3; ++w) {
                    KlyCharacter c;
                    kly_char_init(&c);
                    c.shape.presentation = pres[g];
                    c.shape.age = age[a];
                    c.shape.muscle = muscle[m];
                    c.shape.fat = fat[w];
                    kly_char_baker_update(bk, &c, &o);
                    kly_char_fini(&c);
                    ok = bk->baked;
                    if (!ok) break;
                    KlyCharBaker *f = kly_calloc(1, sizeof *f);
                    f->b = b;
                    memcpy(f->ju, bk->ju, sizeof f->ju);
                    memcpy(f->jw, bk->jw, sizeof f->jw);
                    f->scale = bk->scale;
                    f->posture = bk->posture, f->posture_on = bk->posture_on;
                    memcpy(f->ppiv, bk->ppiv, sizeof f->ppiv);
                    memcpy(f->prot, bk->prot, sizeof f->prot);
                    memcpy(f->bend_start, bk->bend_start, sizeof f->bend_start);
                    f->bend_v = bk->bend_v, f->bend_w = bk->bend_w, f->leg_side = bk->leg_side;
                    f->pw = kly_alloc(sizeof(KlyVec3) * nvh);
                    memcpy(f->pw, bk->pw, sizeof(KlyVec3) * nvh);
                    body[n++] = f;
                }
    float (*table)[4] = ok ? kly_calloc((size_t)n * CHAR_BEND_COUNT, sizeof *table) : NULL;
    uint8_t (*corner)[4] = ok ? kly_alloc(sizeof *corner * n) : NULL;
    for (uint32_t k = 0; ok && k < n; ++k) {
        uint32_t g = k / 27, a = k / 9 % 3, m = k / 3 % 3, w = k % 3;
        static const uint8_t age_corner[3] = { MACRO_AGE_CHILD, MACRO_AGE_YOUNG, MACRO_AGE_OLD };
        corner[k][0] = (uint8_t)(g ? MACRO_GENDER_MALE : MACRO_GENDER_FEMALE), corner[k][1] = age_corner[a];
        corner[k][2] = (uint8_t)m, corner[k][3] = (uint8_t)w;
    }
    KlyVec3 *prev[N] = { 0 };
    TubeFit fit[N];
    int32_t prev_c = -1;
    /* the left limbs (the right take the same shapes) */
    for (uint32_t c = 0; ok && c < CHAR_BEND_SIDE; ++c) {
        CharBend bd;
        char_bend(c, &bd);
        if (bd.kind != CB_TUBE) continue;
        bool fitted = bd.a >= 0 || bd.through;
        if (fitted) {
            for (uint32_t k = 0; k < n; ++k) {
                tube_fit_begin(&fit[k], body[k], c, prev_c, prev[k], true);
                TubeShape best = tube_fit_search(&fit[k], 1, tube_fit_full(&fit[k]), NULL, 1, false);
                float *x = table[k * CHAR_BEND_COUNT + c];
                x[0] = best.td, x[1] = best.crease, x[2] = best.gain, x[3] = best.spread;
                memcpy(table[k * CHAR_BEND_COUNT + c + CHAR_BEND_SIDE], x, sizeof(float) * 4);
            }
        }
        for (uint32_t k = 0; k < n; ++k) {
            kly_free(prev[k]);
            prev[k] = NULL;
            if (fitted) tube_fit_end(&fit[k], true), prev[k] = fit[k].d;
        }
        prev_c = (int32_t)c;
    }
    for (uint32_t k = 0; k < n; ++k) {
        kly_free(prev[k]);
        kly_free(body[k]->pw);
        kly_free(body[k]);
    }
    kly_char_baker_destroy(bk);
    if (!ok) return false;
    kly_free(b->bfit);
    kly_free(b->bfit_corner);
    b->bfit_n = n, b->bfit_corner = corner, b->bfit = table;
    return true;
}
