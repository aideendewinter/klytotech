/* The MakeHuman importer of klyto-charbase: reads the CC0 MakeHuman assets
 * (base mesh, morph targets, skeleton and weights) and compiles them into
 * the KCB2 base files (docs/character-formats.md).
 *
 * Tool-only: compiled into klyto-charbase and test_charbase, never into
 * the runtime library. The file formats are read from the data alone (no
 * MakeHuman or MPFB code is used).
 *
 * Determinism: numbers are parsed without strtod (an integer mantissa and
 * a decimal exponent, then one IEEE division that also folds decimetres
 * into metres); sums run in a fixed order; nothing depends on directory
 * or hash-table iteration order. */
#ifndef KLY_CHAR_MH_BUILD_H
#define KLY_CHAR_MH_BUILD_H

#include "character/character_internal.h"

/* ---- numbers ---- */

/* mant * 10^exp10, |mant| < 2^53. */
typedef struct MhNum {
    int64_t mant;
    int32_t exp10;
} MhNum;

#define MH_MANT_LIMIT (1ll << 53)

/* Parses [+-]digits[.digits][(e|E)[+-]digits] (either digit run may be
 * empty, not both) at *p, before end; *p advances past it. False when
 * malformed or when the mantissa reaches 2^53. */
bool mh_parse_num(const char **p, const char *end, MhNum *out);
/* n * 10^-shift as the nearest double: the mantissa times or over a power
 * of ten in one IEEE operation (the power is exact). False if out of range. */
bool mh_num_scaled(MhNum n, int shift, double *out);
/* n decimetres in metres (float). */
float mh_num_metres(MhNum n);

/* ---- JSON (.mhskel, .mhw, modifier lists) ---- */

enum { MJ_NULL, MJ_BOOL, MJ_NUM, MJ_STR, MJ_ARR, MJ_OBJ };
typedef struct MhJson {
    uint8_t kind;
    bool b;
    MhNum num;
    char *str;             /* MJ_STR: NUL-terminated, UTF-8 */
    uint32_t n;            /* MJ_ARR, MJ_OBJ: items */
    struct MhJson *items;
    char **keys;           /* MJ_OBJ: one per item, in file order */
} MhJson;

bool mh_json_parse(const char *text, size_t len, MhJson *out);
void mh_json_free(MhJson *j);
/* The first member named key (NULL if none or not an object). */
const MhJson *mh_json_get(const MhJson *obj, const char *key);

/* ---- OBJ (base.obj) ---- */

typedef struct MhObj {
    uint32_t nv;
    KlyVec3 *pos;      /* metres; y shifted so the body's lowest vertex is at 0 */
    uint32_t nvt;
    KlyVec2 *uv;
    uint32_t ngroups;
    char (*gname)[64];
    int32_t *vgroup;   /* per vertex: the group of the first face using it (-1: none) */
    U32Vec fstart;     /* face f: corners [fstart[f], fstart[f + 1]) */
    U32Vec fv, fvt;    /* per corner: vertex, texture vertex (UINT32_MAX: none) */
    KlyVec(uint16_t) fgroup;
} MhObj;

/* Parses the OBJ text; ground_group names the group whose lowest vertex
 * is moved to y = 0 (exactly, in the decimal domain). */
bool mh_obj_parse(const char *text, size_t len, const char *ground_group, MhObj *out, char *err, size_t errn);
void mh_obj_free(MhObj *o);
int32_t mh_obj_group(const MhObj *o, const char *name);
static inline uint32_t mh_obj_face_count(const MhObj *o) { return o->fstart.len ? o->fstart.len - 1 : 0; }

/* The KCB2 numbering (docs/character-formats.md): vertices of group
 * `body` first, then those of the `helper-*` groups, each in ascending
 * original order; `joint-*` cube vertices are dropped (map -1). False if
 * a vertex belongs to no group or to another group. */
bool mh_reindex(const MhObj *o, int32_t *map, uint32_t *nv, uint32_t *nh);

/* ---- targets ---- */

/* Sparse vertex deltas in metres (original numbering, file order). */
typedef struct MhTarget {
    uint32_t n;
    uint32_t *idx;
    KlyVec3 *d;
} MhTarget;

/* Plain text: '#' comments, then "index dx dy dz" lines (decimetres).
 * Fails on a malformed line, an index >= nverts or a repeated index. */
bool mh_target_parse(const char *text, size_t len, uint32_t nverts, MhTarget *out);
/* A .target file, plain or gzip-compressed (detected by its magic). The
 * file's bytes are folded into *hash. */
bool mh_target_read(const char *path, uint32_t nverts, MhTarget *out, uint64_t *hash);
void mh_target_free(MhTarget *t);
/* Decompresses a gzip member (RFC 1952). Free with kly_free. */
char *mh_gunzip(const uint8_t *data, size_t len, size_t *out_len);

/* ---- skin weights (weights.c) ---- */

/* MakeHuman bone weights summed onto J_* per vertex (w: n * J_COUNT), then
 * the twist split (as the procedural template did), the four largest
 * kept (a joint and its mirror together on mid-plane vertices),
 * normalised, and copied exactly from each vertex with x > 0 onto its
 * mirror. */
void mh_weights_finish(uint32_t n, const KlyVec3 *pos, const uint32_t *mirror, const KlyVec3 *joint, const KlyVec3 *tail,
                       float *w, uint16_t (*sj)[4], float (*sw)[4]);
/* The twist bones' share of a limb's weight at p (one vertex's row). */
void mh_twist_split(float *w, KlyVec3 p, const KlyVec3 *joint, const KlyVec3 *tail);
/* The J_* and G_* a MakeHuman bone maps to (false if unknown). */
bool mh_bone_map(const char *name, int *joint, int *group);
/* The bone table (mh_bones.inc) folded into a hash. */
uint64_t mh_bones_table_hash(uint64_t seed);

/* ---- macro corners ---- */

/* The universal macro corner file names ("universal-<gender>-<age>-
 * <muscle>muscle-<weight>weight"), indexed by the MACRO_* corners. */
const char *mh_gender_name(int g);
const char *mh_age_name(int a);
const char *mh_level_name(int l); /* "min", "average", "max" */

/* ---- the build ---- */

typedef struct MhBuildDesc {
    const char *mh;        /* the makehuman package (makehuman/data/...) */
    const char *faceunits; /* the face units package (assets/faceunits01/...): M2 */
    const char *system;    /* the system assets package (eyes, teeth, ...): M2 */
} MhBuildDesc;

/* The build's intermediate data, kept for the tests. */
typedef struct MhBuild {
    MhObj obj;
    int32_t *map;          /* original vertex -> KCB2 index (-1: joint cube) */
    uint32_t *omirror;     /* original vertex -> its mirror (UINT32_MAX: none) */
    KlyVec3 *opos;         /* original vertices after the repose (mh_build.c) */
    float arm_angle;       /* the upper arm's angle below horizontal before the repose (radians) */
    CharBase *base;        /* the compiled base (float deltas, before quantisation) */
    uint64_t source_hash;
} MhBuild;

bool mh_build_run(const MhBuildDesc *d, MhBuild *out, char *err, size_t errn);
void mh_build_free(MhBuild *b);
/* The base's files (as char_base2_save wrote them) again, with the limb
 * bend correctives' shapes fitted on the base they load as
 * (char_bend_fit_table): what klyto-charbase writes. */
bool mh_build_fit(KlyCharBytes *core, KlyCharBytes *anatomy, KlyCharBytes *young, char *err, size_t errn);
/* The three files' bytes (KCB2, KCA2, KCY2), fitted (mh_build_fit). */
bool mh_build_files(const MhBuildDesc *d, KlyCharBytes *core, KlyCharBytes *anatomy, KlyCharBytes *young, char *err,
                    size_t errn);

/* ---- UV charts and centres of rotation (mh_uv.c, mh_cor.c) ---- */

/* The UV charts beyond CH_*: the eye sockets' insides (MakeHuman gives
 * them islands of their own). */
enum { MH_CH_SOCKET_L = CH_COUNT, MH_CH_SOCKET_R, MH_CH_COUNT };
/* The caps strip (CH_CAPS) and the band the islands are packed under. */
#define MH_UV_LIMIT 0.9f
/* MakeHuman's UV islands (faces joined by shared texture vertices) as
 * charts: each named by its faces' groups and side (CH_TORSO the body with
 * its limbs, CH_HEAD, CH_INNER the mouth, CH_HAND_*_TOP and CH_FOOT_*_TOP
 * the whole hand and foot, MH_CH_SOCKET_*; the *_BOT, arm and leg charts
 * empty: palms and soles are face tags), moved and scaled by one common
 * factor (shapes and mirror pairs kept) into u, v < MH_UV_LIMIT, apart;
 * CH_CAPS the strip right of them. Replaces b's render UVs, f_chart and
 * chart rectangles (one per chart id, empty ones all zero). False (err
 * set) if the islands can't be packed. */
bool mh_uv_repack(CharBase *b, char *err, size_t errn);
/* The rest centres of rotation (b->c0, body and helper vertices) from the
 * body's triangles and the skin (kly_anim_compute_centers). */
void mh_cor_build(CharBase *b);
/* The expression correctives that keep the lips and the lids from passing
 * through each other (mh_expr_pairs.c): after the face units, before any
 * anatomy or young target; returns how many it added. */
uint32_t mh_expr_correctives(CharBase *b);
/* ---- stages in their own files (one call each from the build) ---- */

/* What a stage sees of the build in progress. */
typedef struct MhStage {
    CharBase *b;             /* the base so far: mesh, skeleton, landmarks, skin, core targets */
    const MhObj *obj;        /* base.obj */
    const int32_t *map;      /* original vertex -> KCB2 index (-1: joint cube) */
    uint32_t no;             /* original vertices */
    double *acc;             /* the target being summed: original numbering, xyz (cleared by the stage) */
    /* Adds acc as a core target (re-posed; joint, landmark and eye deltas
     * from their vertex sets) and returns it. */
    CharTarget *(*emit)(void *ctx, const char *name, int kind);
    /* Adds acc as a TK_SHAPE target of slider end `side` of parameter sp
     * at weight `at` and returns it. */
    CharTarget *(*emit_param)(void *ctx, const char *name, int sp, int side, float at);
    void *ctx;
    const char *data;        /* makehuman/data */
    const KlyVec3 *pos;      /* original vertices (metres, re-posed) */
    const uint32_t *omirror; /* original vertex -> its mirror (UINT32_MAX: none) */
    uint64_t *hash;          /* the source hash: every file read is folded in */
    char *err;
    size_t errn;
} MhStage;

/* The shape sliders' table (mh_sliders.inc): row i's parameter, slider
 * end, target path (without ".target") and factor. */
uint32_t mh_slider_count(void);
void mh_slider_row(uint32_t i, int *sp, int *side, const char **path, float *factor);
/* The face variation sliders (face_pca.c): midface_projection,
 * face_breadth and feature_width's targets from the package's folded
 * macro corners. */
bool mh_face_pcs(const MhStage *s);
/* Their count, slider i's parameter, and its orientation reference: for a
 * rest point p of the body (metres) and the base's rest landmarks, the
 * axis (0 x, 1 y, 2 z) whose mean over the reference region's skin the
 * slider's +1 end moves positive, or -1 when p is outside the region. */
uint32_t mh_face_pc_count(void);
int mh_face_pc_param(uint32_t i);
int mh_face_pc_ref(uint32_t i, const KlyVec3 *land, KlyVec3 p);
/* The face units package (mh_face_units.c): its 52 targets as TK_EXPRESSION
 * targets named as char_expression_names, with the jaw's fit. dir: the
 * package root or its targets/faceunits folder. */
bool mh_face_units(const MhStage *s, const char *dir);
/* The system assets package (mh_system.c): eyes, teeth, tongue and
 * eyelashes as b's system meshes. dir: the package root or its assets
 * folder. */
bool mh_system(const MhStage *s, const char *dir);
/* ---- MakeHuman assets: .mhclo bindings and their OBJ (mh_system.c) ---- */

/* An .mhclo file (bindings in original numbering until mh_clo_map). */
typedef struct MhClo {
    char name[128], obj[128], material[128];
    int32_t z_depth;        /* -1: none given */
    CharBindScale scale;
    KlyVec(CharBind) bind;  /* BIND_MHCLO, one per OBJ vertex */
    U32Vec del;             /* delete_verts (original numbering, as listed) */
} MhClo;
bool mh_clo_parse(const char *text, size_t len, MhClo *m);
/* Bindings and scale vertices to KCB2 indices (false if one is out of
 * range or a dropped joint cube vertex). delete_verts stay original. */
bool mh_clo_map(const int32_t *map, uint32_t no, MhClo *m);
void mh_clo_free(MhClo *m);

/* An asset's OBJ: its vertex count, texture vertices and faces. */
typedef struct MhAssetObj {
    uint32_t nv;
    KlyVec(KlyVec2) uv;
    U32Vec fstart, fv, fvt; /* fvt: UINT32_MAX none */
} MhAssetObj;
bool mh_asset_obj_parse(const char *text, size_t len, MhAssetObj *o);
void mh_asset_obj_free(MhAssetObj *o);

typedef struct MhAsset {
    MhClo clo;
    MhAssetObj obj;
    KlyVec3 *rest; /* per OBJ vertex: its binding on v0 */
} MhAsset;
/* <root>/<rel>.mhclo and the OBJ beside it, mapped onto the base (map: the
 * original vertices' KCB2 indices; v0: the base's positions). Files read
 * are folded into *hash (NULL: not). */
bool mh_asset_read(const char *root, const char *rel, const int32_t *map, uint32_t no, const KlyVec3 *v0, uint64_t *hash,
                   MhAsset *a, char *err, size_t errn);
void mh_asset_free(MhAsset *a);
/* The faces whose vertices all bind to group g (kgroup: base.obj's group of
 * each KCB2 vertex; g -1: all) as mesh m: a vertex per (OBJ vertex,
 * texture vertex) pair in order of first use (per OBJ vertex with the eye
 * map about joint eye_joint when >= 0), quads split along the shorter
 * diagonal. False if no face is left. */
bool mh_asset_mesh(const CharBase *b, const MhAsset *a, const int32_t *kgroup, int32_t g, int eye_joint, CharSysMesh *m);

/* ---- authored wear (mh_wear.c) ---- */

typedef struct MhWearFile {
    char name[96];       /* under wear/: <id>.kwear, <id>_diffuse.png ... */
    KlyCharBytes bytes;
} MhWearFile;
typedef struct MhWearOut {
    KlyVec(MhWearFile) files;
    KlyStrBuf licences;  /* share/klytotech/licenses/makehuman-assets.txt */
    uint64_t total;      /* bytes in files */
} MhWearOut;
/* Bump when an item converts to other bytes (the editor's fingerprints). */
#define MH_WEAR_VERSION 1u
/* One item's description: id (a-z, 0-9, _), kind (KlyCharWearKind), and
 * the label, author and licence ("": the .mhclo's name, "MakeHuman" and
 * "CC0", filled in by the conversion). */
typedef struct MhWearItem {
    char id[KLY_CHAR_WEAR_ID_MAX];
    int kind;
    char label[KLY_CHAR_LABEL_MAX], author[KLY_CHAR_WEAR_TEXT_MAX], licence[KLY_CHAR_WEAR_TEXT_MAX];
} MhWearItem;
/* Converts the items of a wear list ("<id> <kind> <asset>" lines, '#'
 * comments; kind clothing, hair, eyebrows or eyelashes; asset the .mhclo
 * path under the system package's assets folder, without extension)
 * against base b (its MakeHuman vertex map, MHMAP), whose core file
 * hashes to core_hash; the licences text lists the base's sources and
 * every item. */
bool mh_wear_convert(const CharBase *b, uint64_t core_hash, const char *system_dir, const char *list, size_t list_len,
                     MhWearOut *out, char *err, size_t errn);
/* One item, dir/<stem>.mhclo with its OBJ, material and textures, against
 * base b alone (its MHMAP chunk): the .kwear and textures appended to
 * out's files (not its licences). The same item and base give the same
 * bytes as mh_wear_convert. */
bool mh_wear_convert_item(const CharBase *b, uint64_t core_hash, const char *dir, const char *stem, MhWearItem *it, MhWearOut *out,
                          char *err, size_t errn);
/* A project's own item, dir/<stem>.mhclo, described: its id the stem; its
 * label, author, licence and kind from a `licence` file beside it
 * ("licence:", "author:", "label:", "kind:" lines; its other lines appended
 * to extra), the kind else from a tag (hair, eyebrow, eyelash) or the
 * folder's or its parent's name, else clothing. Without a licence the
 * licence is "not given" and note says so. False (err) for an id that
 * isn't one, a missing .mhclo or an unknown kind. */
bool mh_wear_source(const char *dir, const char *stem, MhWearItem *it, KlyStrBuf *extra, char *note, size_t noten, char *err,
                    size_t errn);
/* An item's lines in a licences text: label, kind, id, author, licence,
 * source, the copyright lines of the .mhclo's header (mhclo_path, may be
 * NULL) and extra's lines (may be NULL), then a blank line. */
void mh_wear_licence_entry(KlyStrBuf *out, const char *label, const char *kind, const char *id, const char *author,
                           const char *licence, const char *source, const char *mhclo_path, const char *extra);
const char *mh_wear_kind_name(int kind);
int mh_wear_kind_find(const char *name); /* -1 if none */
void mh_wear_out_free(MhWearOut *o);

/* The jaw's motion fitted to the lower teeth's helper vertices (KCB2
 * numbering, in set) under target t, into its jaw_rot and jaw_t. */
void mh_jaw_fit(const CharBase *b, const U32Vec *set, CharTarget *t);

/* ---- topology of the compiled body (mh_rings.c) ---- */

typedef struct MhTopo {
    const CharBase *b;
    uint32_t *vs, *vl;      /* vertex -> faces (CSR) */
    uint32_t *fmir;         /* face -> its mirror face */
    int32_t *pos;           /* scratch: a loop vertex's index in its loop, -1 */
    uint32_t *stack;
} MhTopo;

/* False if a face has no mirror face (the base must be mirrored). */
bool mh_topo_init(MhTopo *t, const CharBase *b);
void mh_topo_free(MhTopo *t);
/* The face across edge (a, b) from face f (UINT32_MAX if none). */
uint32_t mh_topo_across(const MhTopo *t, uint32_t f, uint32_t a, uint32_t b);
/* The edge loop from a through b, straight on (to the edge across the four
 * faces) at every vertex until it closes; false unless it closes after
 * exactly n vertices. */
bool mh_topo_walk(const MhTopo *t, uint32_t a, uint32_t b, uint32_t n, U32Vec *out);
/* The faces on the smaller side of a closed, simple edge loop (in[f] = 1,
 * the rest 0); false if it is not one or does not split the body. */
bool mh_topo_inside(const MhTopo *t, const uint32_t *loop, uint32_t n, uint8_t *in);

/* The rings (mh_rings.inc) onto the compiled base (b->rings, and the limb
 * cut loops): map takes base.obj's vertex numbers to the base's. The
 * table is folded into *hash. */
bool mh_rings_build(CharBase *b, const int32_t *map, uint32_t no, uint64_t *hash, char *err, size_t errn);
/* The face groups, regions (limb bands) and flags (mh_face.c), from the
 * weight groups build_mesh left, the rings and the seeds of mh_tags.inc. */
bool mh_face_tags(CharBase *b, const int32_t *map, uint32_t no, uint64_t *hash, char *err, size_t errn);

/* The joint table (mh_joints.inc): the joints taken from cube means. */
typedef struct MhJointDef {
    int8_t j;
    const char *head;   /* joint cube names without "joint-", '|' separated (means of all); "" the origin */
    uint8_t tail_kind;  /* MH_TAIL_* */
    int8_t tail_joint;
    const char *tail_cubes;
    uint32_t tail_vertex;
} MhJointDef;
enum { MH_TAIL_JOINT, MH_TAIL_CUBES, MH_TAIL_VERTEX, MH_TAIL_EYE };
extern const MhJointDef mh_joint_defs[];
extern const uint32_t mh_joint_def_count;

/* ---- parts (part_compile.c) ---- */

/* Bump when a part compiles to other bytes (the editor's fingerprints). */
#define PART_COMPILE_VERSION 1u
/* What a part source says of itself besides its geometry: its id (the
 * folder's name), label, and the author and licence of its `licence`
 * node ("" when it has none). */
typedef struct PartSourceInfo {
    char id[KLY_CHAR_PART_ID_MAX], label[KLY_CHAR_LABEL_MAX];
    char author[KLY_CHAR_WEAR_TEXT_MAX], licence[KLY_CHAR_WEAR_TEXT_MAX];
} PartSourceInfo;
/* The part in dir (assets/character/parts/<id>: part.kpart and the glb it
 * names) compiled against base b: its KCP2 bytes appended to out. */
bool part_compile(const CharBase *b, const char *dir, KlyStrBuf *out, char *err, size_t errn);
/* part_compile, and what the source says of itself into info (may be NULL). */
bool part_compile_ex(const CharBase *b, const char *dir, KlyStrBuf *out, PartSourceInfo *info, char *err, size_t errn);
/* Every part directory under src, in name order, compiled into
 * out_dir/<id>.kpb: how many, or -1 (err set). A missing src has none. */
int32_t part_compile_dir(const CharBase *b, const char *src, const char *out_dir, char *err, size_t errn);
/* What tools/blender/parts builds the parts from, as JSON: the template's
 * vertices and quads (metres, +Y up, +Z front), mirror vertices, rings
 * and rest joints. */
void part_guide_write(const CharBase *b, KlyStrBuf *out);

#endif
