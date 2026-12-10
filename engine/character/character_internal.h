/* Character module internals: deterministic math, the skeleton, the base
 * and the bake's parts. Shared by engine/character/ only. */
#ifndef KLY_CHARACTER_INTERNAL_H
#define KLY_CHARACTER_INTERNAL_H

#include "kly/character.h"
#include "kly/mem.h"
#include "kly/thread.h"

/* ---- deterministic math ----------------------------------------------------
 * libm transcendentals differ between C libraries, so everything that feeds
 * a bake uses these (only +, -, *, / and sqrt, which IEEE fixes exactly). */

float cm_sin(float x);
float cm_cos(float x);
float cm_atan2(float y, float x);
float cm_acos(float x);
float cm_exp(float x);
float cm_log(float x);
float cm_pow(float x, float y);
float cm_cbrt(float x);
static inline float cm_clamp(float x, float lo, float hi) { return x < lo ? lo : x > hi ? hi : x; }
static inline float cm_lerp(float a, float b, float t) { return a + (b - a) * t; }
static inline float cm_saturate(float x) { return cm_clamp(x, 0.0f, 1.0f); }
static inline float cm_smoothstep(float e0, float e1, float x) {
    float t = cm_saturate((x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}
static inline float cm_pos(float x) { return x > 0 ? x : 0; }
static inline float cm_neg(float x) { return x < 0 ? -x : 0; }
/* Rotation of v about a unit axis through the origin. */
KlyVec3 cm_rotate(KlyVec3 v, KlyVec3 axis, float angle);
/* Quaternion rotating unit a onto unit b (shortest arc). */
KlyQuat cm_quat_between(KlyVec3 a, KlyVec3 b);
KlyQuat cm_quat_axis_angle(KlyVec3 axis, float angle);
/* Any unit vector perpendicular to n. */
KlyVec3 cm_perp(KlyVec3 n);

/* Hash-based gradient noise in [-1, 1] and fractal sums. */
uint32_t cm_hash_u32(uint32_t x);
uint32_t cm_hash3(int32_t x, int32_t y, int32_t z, uint32_t seed);
float cm_hash_f(uint32_t h); /* [0, 1) */
float cm_noise3(KlyVec3 p, uint32_t seed);
float cm_fbm3(KlyVec3 p, uint32_t seed, int octaves);
/* Cellular noise: distance to the nearest jittered feature point (cell
 * size 1) and that point's hash. */
float cm_cells3(KlyVec3 p, uint32_t seed, uint32_t *out_hash);

/* ---- skeleton --------------------------------------------------------------- */

enum {
    J_ROOT, J_HIPS, J_SPINE, J_SPINE1, J_SPINE2, J_NECK, J_HEAD, J_JAW, J_EYE_L, J_EYE_R,
    J_SHOULDER_L, J_ARM_L, J_FOREARM_L, J_HAND_L,
    J_THUMB1_L, J_THUMB2_L, J_THUMB3_L, J_INDEX1_L, J_INDEX2_L, J_INDEX3_L, J_MIDDLE1_L, J_MIDDLE2_L,
    J_MIDDLE3_L, J_RING1_L, J_RING2_L, J_RING3_L, J_PINKY1_L, J_PINKY2_L, J_PINKY3_L,
    J_SHOULDER_R, J_ARM_R, J_FOREARM_R, J_HAND_R,
    J_THUMB1_R, J_THUMB2_R, J_THUMB3_R, J_INDEX1_R, J_INDEX2_R, J_INDEX3_R, J_MIDDLE1_R, J_MIDDLE2_R,
    J_MIDDLE3_R, J_RING1_R, J_RING2_R, J_RING3_R, J_PINKY1_R, J_PINKY2_R, J_PINKY3_R,
    J_UPLEG_L, J_LEG_L, J_FOOT_L, J_TOE_L,
    J_UPLEG_R, J_LEG_R, J_FOOT_R, J_TOE_R,
    /* twist bones (appended: the joints above keep their indices), driven
     * by the secondary motion from the limb's twist (char_correct.c) */
    J_ARM_TWIST_L, J_FOREARM_TWIST_L, J_ARM_TWIST_R, J_FOREARM_TWIST_R, J_UPLEG_TWIST_L, J_UPLEG_TWIST_R,
    /* the forearm's elbow end (its own twist against the upper arm undone) */
    J_ELBOW_TWIST_L, J_ELBOW_TWIST_R,
    J_COUNT
};
#define J_TWIST_FIRST J_ARM_TWIST_L
#define J_IS_TWIST(j) ((j) >= J_TWIST_FIRST && (j) < J_COUNT)
#define J_SIDE_OFFSET (J_SHOULDER_R - J_SHOULDER_L) /* left arm joint + this = right */
#define J_LEG_OFFSET (J_UPLEG_R - J_UPLEG_L)
/* The joint bend pose correctives (kly_char_joint_bend_name), left then
 * right. Each direction a joint bends in (the elbow, the knee, the arm
 * raised to the side, forward and back, the thigh forward and out to the
 * side) is sampled by one or more correctives, each made at its own bend
 * (`angle`): the secondary motion weights the two either side of the
 * pose's bend by where it lies between them (char_bend_weight), so a
 * bend between samples blends two exact shapes, and each sample is exact
 * at its own bend. The armpit's hollow and the clavicle's rise are one
 * each. A corrective names the bone that turns (root, with every bone
 * below it), the bone it turns against (frame), the limb's axis (a -> j
 * -> e: joints; a < 0 for the shoulder and hip, whose axis is the limb
 * alone, unless `torso`: the hip's axis continues up from the joint, so
 * the buttock and the groin bend with it), the direction the bend takes
 * the bone towards at rest (bake space, +Z front) and the region's radius
 * (metres at 1.72 m). The hinge is char_bend_hinge(rest j, rest e). */
enum { CB_TUBE, CB_AXILLA, CB_CLAVICLE };
typedef struct CharBend {
    int8_t root, frame, a, j, e;
    KlyVec3 toward;
    float radius;
    bool keep_torso; /* the push restores only the limb's share of the skin (not the torso's round the joint) */
    bool torso;      /* the hip: the torso's side of the joint too (the axis continues upwards) */
    uint8_t kind;    /* CB_* */
    float angle;     /* the bend it is made at (radians, weight 1) */
    float lo, hi;    /* the direction's previous and next samples (lo 0 for the first, hi = angle for the last) */
    float fade;      /* past the last sample: the weight fades out by this bend (0: stays 1) */
    bool through;    /* no bone above: the bone's axis continues through the joint into the torso, whose side of the
                      * joint is the tube's other half (the forward raise: the chest in front of the shoulder) */
} CharBend;
#define CHAR_BEND_SIDE 20 /* bends per side */
#define CHAR_BEND_AXILLA 14 /* the armpit's hollow (driven by the arm's elevation, char_axilla_weight) */
#define CHAR_BEND_CLAVICLE 17 /* the clavicle's rise (the shoulder rhythm's volume) */
#define CHAR_BEND_COUNT (2 * CHAR_BEND_SIDE)
/* A corrective's weight at bend `ang` of its direction. */
float char_bend_weight(const CharBend *bd, float ang);
/* A corrective's weight for its bone's rest direction d0 swung to d1
 * (unit; its frame's), with hinge h (char_correct.c). */
float char_bend_swing_weight(const CharBend *bd, KlyVec3 h, KlyVec3 d0, KlyVec3 d1);
void char_bend(uint32_t i, CharBend *out);
/* The clavicle's rise (radians) for an arm at elevation e (radians from
 * hanging, in its spine's frame): the secondary motion's shoulder rhythm. */
float char_shoulder_rise(float e);
/* The axilla corrective's weight for an arm at elevation e (as above). */
float char_axilla_weight(float e);
KlyVec3 char_bend_hinge(const CharBend *bd, KlyVec3 j, KlyVec3 e);
/* Whether bone `bone` is `root` or below it. */
bool char_joint_below(int32_t bone, int32_t root);
extern const int8_t char_joint_parent[J_COUNT];
extern const char *const char_joint_names[J_COUNT];
int32_t char_joint_mirror(int32_t j);

/* Facial and body landmarks carried through every morph target (glasses,
 * hair and part placement read them at bake time). */
enum {
    L_HEAD_TOP, L_HEAD_CENTER, L_HEAD_BACK, L_CHIN, L_MOUTH, L_MOUTH_L, L_MOUTH_R, L_NOSE_TIP, L_NOSE_BRIDGE,
    L_EAR_L, L_EAR_R, L_BROW, L_PUBIS, L_NIPPLE_L, L_NIPPLE_R, L_HEEL_L, L_HEEL_R, L_TOETIP_L, L_TOETIP_R,
    L_FINGERTIP_L, L_FINGERTIP_R, L_JAW_L, L_JAW_R,
    L_COUNT
};

/* ---- the parametric body model ------------------------------------------- */

/* Shape parameter vector: every KLY_CHAR_SHAPE_PARAMS field, then the
 * anatomy floats, in declaration order. */
enum {
#define CHAR_SP_ENUM_(f, ...) SP_##f,
    KLY_CHAR_SHAPE_PARAMS(CHAR_SP_ENUM_) KLY_CHAR_ANATOMY_PARAMS(CHAR_SP_ENUM_)
#undef CHAR_SP_ENUM_
    SP_COUNT
};
#define SP_SHAPE_COUNT SP_chest_size

/* Body part groups (the field's masks and face parts). */
enum {
    G_TORSO, G_NECK, G_HEAD, G_NOSE, G_EAR_L, G_EAR_R,
    G_ARM_L, G_HAND_L, G_THUMB_L, G_INDEX_L, G_MIDDLE_L, G_RING_L, G_PINKY_L,
    G_ARM_R, G_HAND_R, G_THUMB_R, G_INDEX_R, G_MIDDLE_R, G_RING_R, G_PINKY_R,
    G_LEG_L, G_FOOT_L, G_LEG_R, G_FOOT_R, G_CHEST, G_MOUTH, G_EYE,
    G_COUNT
};
#define GB(g) (1u << (g))

/* ---- rest skeleton and body field (KCB2) ------------------------------------
 * CharRest is the part of CharBody that attachments read (joints, bone
 * tails, landmarks, eye radius); CharField replaces the primitive field
 * with the base mesh's own surface (char_field.c). */
typedef struct CharRest {
    KlyVec3 joint[J_COUNT];
    KlyVec3 tail[J_COUNT];
    KlyVec3 land[L_COUNT];
    float eye_radius;
} CharRest;

typedef struct CharField CharField;
/* Built once per base from the default rest triangles; group[f] is each
 * face's G_* group (masks select groups as body_sdf's do). Deterministic. */
CharField *char_field_build(const KlyVec3 *v, const uint32_t *quads, uint32_t nf, const uint8_t *group);
/* The field's group of each face: its part, but the eye sockets G_EYE, the
 * mouth's inside G_MOUTH and the nostrils G_NOSE (the head's group closed
 * over its cavities, as the primitives' was). */
struct FaceTag;
void char_field_groups(const struct FaceTag *ftag, uint32_t nf, uint8_t *out);
void char_field_free(CharField *f);
/* Signed distance to the masked faces (negative inside); valid within
 * about 10 cm of the masked region (the region closed by extending its
 * border outwards). */
float field_sdf(const CharField *f, KlyVec3 p, uint32_t mask);
/* The outward unit normal at the closest point, interpolated across its
 * triangle from the vertices' pseudonormals (smooth across the facets,
 * unlike the exact distance's gradient). */
KlyVec3 field_grad(const CharField *f, KlyVec3 p, uint32_t mask);
/* Both from one query. */
float field_sdf_grad(const CharField *f, KlyVec3 p, uint32_t mask, KlyVec3 *grad);
/* Whether a masked face lies within r of p (unsigned; cheap when none
 * does: the search never looks further). */
bool field_near(const CharField *f, KlyVec3 p, uint32_t mask, float r);
/* First crossing from inside to outside along a ray, as body_ray. */
bool field_ray(const CharField *f, KlyVec3 o, KlyVec3 d, uint32_t mask, float tmax, KlyVec3 *out);
/* The triangles it holds; a hash of its built data (two builds of one
 * mesh: the same). */
uint32_t char_field_triangles(const CharField *f);
uint64_t char_field_hash(const CharField *f);

/* The toes (the left foot's, the big toe first): x from the ankle,
 * height, tip along the foot from the ankle and radius, at foot size 1. */
#define CHAR_TOES 5
extern const float char_toe_x[CHAR_TOES], char_toe_y[CHAR_TOES], char_toe_tip[CHAR_TOES], char_toe_r[CHAR_TOES];
void body_default_params(float *sp);

/* ---- face tags ------------------------------------------------------------------ */

/* Face tags: part (G_*), band along a limb and labels. */
enum {
    FL_EYE_SOCKET = 1u << 0, FL_MOUTH_IN = 1u << 1, FL_LID_UPPER = 1u << 2, FL_LID_LOWER = 1u << 3,
    FL_LIP_UPPER = 1u << 4, FL_LIP_LOWER = 1u << 5, FL_SIDE_R = 1u << 6, FL_SOLE = 1u << 7, FL_PALM = 1u << 8,
    FL_SCALP = 1u << 9, FL_EYE_RIM = 1u << 10, FL_LIP_INNER = 1u << 11,
    FL_VERMILION = 1u << 12, /* the lips' red (from the border, the lip line, to the line where they meet) */
    FL_NOSTRIL = 1u << 13,   /* inside a nostril (placed from the nose's tip) */
};
/* Faces whose vertices are placed analytically (never projected). */
enum {
    FL_ANALYTIC = FL_EYE_SOCKET | FL_MOUTH_IN | FL_LIP_INNER | FL_NOSTRIL,
};

typedef struct FaceTag {
    uint8_t part, band;
    uint16_t flags;
} FaceTag;

typedef KlyVec(uint32_t) U32Vec;
typedef KlyVec(KlyVec3) Vec3Vec;

/* ---- limb cut loops ---------------------------------------------------------------
 * The 12 rings round the limbs where limb differences cut (from the base's
 * RING chunk when it has one). */

typedef enum CutLoop {
    CUT_ARM_L_ROOT, CUT_ARM_L_MID, CUT_ARM_L_DIST, CUT_ARM_R_ROOT, CUT_ARM_R_MID, CUT_ARM_R_DIST,
    CUT_LEG_L_ROOT, CUT_LEG_L_MID, CUT_LEG_L_DIST, CUT_LEG_R_ROOT, CUT_LEG_R_MID, CUT_LEG_R_DIST,
    CUT_COUNT
} CutLoop;

/* Rings (KCB2's RING chunk): closed edge loops of body vertices round a
 * limb, the neck, the waist, the scalp, an ear or the sacrum, each with
 * the faces of its far side (the smaller side it splits the body into).
 * The loop runs so that the far side's faces hold its edges in their own
 * counter-clockwise order; a right ring is its left one's mirror (vertex
 * by vertex, in reverse), a mid-plane ring its own. The first CUT_COUNT
 * are the limb cuts, in CutLoop order; the rest are the part seams. */
enum {
    RING_NECK = CUT_COUNT, RING_SHOULDER_L, RING_SHOULDER_R, RING_WRIST_L, RING_WRIST_R, RING_WAIST, RING_HIP_L,
    RING_HIP_R, RING_KNEE_L, RING_KNEE_R, RING_ANKLE_L, RING_ANKLE_R, RING_HEAD_TOP, RING_EAR_L, RING_EAR_R,
    RING_SACRUM, RING_COUNT
};
#define CHAR_RING_NAME_MAX 24
/* "cut_arm_l_root" .. "sacrum", indexed by ring. */
extern const char *const char_ring_names[RING_COUNT];
/* The ring's index by name (-1 if none). */
int char_ring_find(const char *name);
/* The mirrored ring (itself on the mid-plane). */
int char_ring_mirror(int r);
typedef struct CharRing {
    U32Vec loop; /* body vertices, in order */
    U32Vec far;  /* faces, ascending */
} CharRing;

#define CHAR_EYEBALL_SCALE 1.025f /* the eyeball part's radius over the eye's */
#define CHAR_GAZE_DOWN (14.0f * KLY_DEG2RAD) /* the eyes' rest at KlyCharEyes.gaze 1 */

/* ---- the base ----------------------------------------------------------------- */

typedef struct CharTarget {
    char name[48];
    int16_t param;    /* SP_* or -1 */
    int8_t side;      /* +1 above the default, -1 below, 0 expression/fixed */
    uint8_t kind;     /* TK_* */
    float at;         /* parameter value the target was generated at */
    uint32_t first, count; /* range in CharBase.t_idx / t_d */
    uint32_t nb;      /* of them body vertices (first: the indices ascend; the rest are helpers) */
    KlyVec3 dj[J_COUNT];
    KlyVec3 dl[L_COUNT];
    float deye;       /* eyeball radius delta */
    /* TK_CORRECTIVE: driven by expressions (indices into the expression
     * set), each through a hat (lo, peak, hi; peak 0 = linear), weights
     * multiplied (kly/anim_mesh.h KlyMorphDriver) */
    uint8_t drv_n;
    int8_t drv[2];
    float drv_lo[2], drv_peak[2], drv_hi[2];
    /* TK_MACRO, TK_ANATOMY_MACRO (KCB2): the corner on each macro axis
     * (MACRO_*), as an index into the axis' corners (MACRO_*_CORNERS);
     * MACRO_ANY where the target doesn't vary along the axis. The weight is
     * the product of the axes' corner factors. */
    uint8_t macro[6];
    /* TK_EXPRESSION (KCB2): the jaw's rotation about the J_JAW hinge
     * (radians, about +X) fitted to the chin, and the remaining
     * translation; the lower teeth and tongue follow it rigidly. */
    float jaw_rot;
    KlyVec3 jaw_t;
} CharTarget;

/* TK_MACRO .. TK_ANATOMY_MACRO are KCB2 kinds (the MakeHuman base). */
enum { TK_SHAPE, TK_AGE_CHILD, TK_EXPRESSION, TK_ANATOMY_CHEST, TK_ANATOMY_SHAPE, TK_ANATOMY_DETAIL, TK_ANATOMY_VULVA,
       TK_CORRECTIVE, TK_MACRO, TK_ANATOMY_MACRO };
#define TK_IS_ANATOMY(k) (((k) >= TK_ANATOMY_CHEST && (k) <= TK_ANATOMY_VULVA) || (k) == TK_ANATOMY_MACRO)

/* Macro axes of the MakeHuman base and their corners. */
enum { MACRO_GENDER, MACRO_AGE, MACRO_MUSCLE, MACRO_WEIGHT, MACRO_CUP, MACRO_FIRMNESS, MACRO_AXES };
#define MACRO_ANY 0xffu
enum { MACRO_GENDER_FEMALE, MACRO_GENDER_MALE };
enum { MACRO_AGE_BABY, MACRO_AGE_CHILD, MACRO_AGE_YOUNG, MACRO_AGE_OLD };
enum { MACRO_LEVEL_MIN, MACRO_LEVEL_AVG, MACRO_LEVEL_MAX }; /* muscle, weight, cup, firmness */

/* UV charts. */
enum {
    CH_TORSO, CH_HEAD, CH_INNER, CH_ARM_L, CH_ARM_R, CH_LEG_L, CH_LEG_R, CH_HAND_L_TOP, CH_HAND_L_BOT,
    CH_HAND_R_TOP, CH_HAND_R_BOT, CH_FOOT_L_TOP, CH_FOOT_L_BOT, CH_FOOT_R_TOP, CH_FOOT_R_BOT, CH_CAPS,
    CH_COUNT
};
typedef struct ChartRect { float u0, v0, u1, v1; } ChartRect;
extern const ChartRect char_chart_rects[CH_COUNT];

typedef struct CharBase {
    /* welded template */
    uint32_t nv, nf;            /* vertices, quads */
    KlyVec3 *v0;                /* rest positions */
    uint32_t *quads;            /* 4 per face, counter-clockwise from outside */
    FaceTag *ftag;
    uint16_t (*sj)[4];          /* skin joints */
    float (*sw)[4];             /* skin weights */
    uint32_t *mirror;           /* mirrored vertex */
    uint8_t *vfixed;            /* analytic (socket, mouth interior) */
    /* render vertices: corners of faces split at UV seams */
    uint32_t nr;
    uint32_t *r_geo;            /* render vertex -> welded vertex */
    KlyVec2 *r_uv;
    uint32_t *corner_r;         /* 4 per face: render vertex of each corner */
    uint8_t *f_chart;
    /* skeleton */
    KlyVec3 j0[J_COUNT], jt0[J_COUNT], l0[L_COUNT];
    float eye_r0;
    /* limb cut loops on the welded mesh (empty without a RING chunk) */
    U32Vec loops[CUT_COUNT];
    uint8_t cut_band[CUT_COUNT];
    /* morph targets: core then anatomy */
    uint32_t nt, nt_anatomy;
    CharTarget *targets;        /* nt + nt_anatomy */
    KlyVec(uint32_t) t_idx;
    KlyVec(KlyVec3) t_d;
    bool has_anatomy;
    /* derived at load */
    uint32_t *vf_start, *vf_list; /* vertex -> faces */
    uint64_t hash;
    /* what attachments read: the rest skeleton (SKEL) and the field of
     * v0's surface (char_field.c) */
    CharRest rest0;
    CharField *field0;
    /* the shoe's mesh over this template (char_shoe_template), made the
     * first time a bake asks for it */
    _Atomic(struct CharAttach *) shoe;
    /* per helper vertex the body vertex nearest it at rest
     * (char_helper_body), and the scalp's rays the sculpted hair is
     * built over (char_sculpt.c): both from this template alone, made
     * the first time a bake asks for them */
    _Atomic(uint32_t *) helper_body;
    _Atomic(struct ScalpGrid *) scalp;
    /* the sculpted hair last made on this template (hair_sculpt_get) */
    _Atomic(struct SculptCache *) sculpts;
    /* KCB2 (char_base2.c): nh hidden helper vertices follow the nv body
     * vertices in v0, sj and sw (faces, mirror and the render vertices
     * cover the body alone); the young-age targets follow the anatomy
     * ones; the UV charts are data. */
    uint32_t nh;
    uint32_t nt_young;
    bool has_young;
    uint64_t source_hash;
    uint32_t chart_count;
    ChartRect *chart_rect;
    /* the RING chunk (empty loops if the file has none); loading it also
     * sets loops and cut_band from the cut rings */
    CharRing rings[RING_COUNT];
    /* every target's deltas vertex-major (vertex v's from vt_start[v],
     * in target order), over the nv + nh vertices: what the bakes sum,
     * shared by every baker of the base (base_transpose) */
    uint32_t ntt;               /* targets it holds */
    uint32_t *vt_start, *vt_t;
    KlyVec3 *vt_d;
    /* KCB2 COR chunk: the rest centre of rotation of each body and helper
     * vertex (nv + nh; a vertex on one joint has its own position); NULL
     * without it. Presentation only (skinning). */
    KlyVec3 *c0;
    /* KCB2 system meshes (SYSM; NULL: none): SYS_COUNT entries, nv 0
     * where absent */
    struct CharSysMesh *sys;
    /* KCB2 BFIT chunk: the limb tube bend correctives' shapes fitted by
     * the importer at macro corners (char_bend_fit_table; bfit_n of them,
     * 0: none, each bake fits its own): each corner's gender, age, muscle
     * and weight corner (MACRO_*), and per corner CHAR_BEND_COUNT shapes
     * (the arc's reach in radii, the crease, the gain, the spread; zeros
     * where the bend isn't fitted) */
    uint32_t bfit_n;
    uint8_t (*bfit_corner)[4];
    float (*bfit)[4];
    /* KCB2 MHMAP chunk: MakeHuman's base.obj vertex i is vertex mh_map[i]
     * here (-1: dropped, a joint cube), for mh_no original vertices; NULL
     * without it. What a .mhclo's bindings convert through (mh_wear.c). */
    uint32_t mh_no;
    int32_t *mh_map;
} CharBase;

/* Centres of rotation of a bake's vertices (char_centers.c): body render
 * vertex r (r < b->nr) gets S * (c0 + sum_k w_k (ju_j - j0_j)) over its
 * welded vertex's base influences (exact for a limb that only moved
 * rigidly: c0 moves with its joints), every later vertex (parts, hair,
 * clothes) its own position. ju: the bake's summed joints, unscaled; S:
 * its scale; pos: the out_nv bake positions. False (out untouched) when
 * the base has no centres. */
bool char_bake_centers(const CharBase *b, const KlyVec3 *ju, float S, const KlyVec3 *pos, uint32_t out_nv, KlyVec3 *out);
/* The caps' UV rectangle (the strip limb caps and similar parts sample
 * skin from): the base's chart, else a fixed strip. */
ChartRect char_caps_rect(const CharBase *b);

/* ---- the stand-ins' table (char_proxy.c) ---------------------------------
 * Per gender corner (0 female, 1 male) of the young adult of average
 * build: its head-top height, each joint's head and tail and the radius of
 * the capsule round its bone (0: none). char_proxy_rest is the committed
 * table (char_proxy_rest.inc); compute gives it from a base, emit its
 * text. */
typedef struct CharProxyRest {
    float height[2];
    KlyVec3 head[2][J_COUNT], tail[2][J_COUNT];
    float radius[2][J_COUNT];
} CharProxyRest;
extern const CharProxyRest char_proxy_rest;
void char_proxy_rest_compute(const CharBase *b, CharProxyRest *out);
void char_proxy_rest_emit(const CharProxyRest *r, KlyStrBuf *out);

/* ---- KCB2 base files (char_base2.c; docs/character-formats.md) ---------- */

#define CHAR_KCB2_MAGIC 0x3242434bu /* "KCB2" */
#define CHAR_KCA2_MAGIC 0x3241434bu /* "KCA2" */
#define CHAR_KCY2_MAGIC 0x3259434bu /* "KCY2" */
/* The quantum exponent range of stored deltas (q = 2^-k metres). */
#define CHAR_QUANT_K_MIN (-8)
#define CHAR_QUANT_K_MAX 40
/* The three files' bytes from a base whose targets hold float deltas
 * (each target quantised to int16 with its own power-of-two quantum).
 * Any output may be NULL; anatomy and young are tied to the core bytes'
 * hash. */
/* The limb tube bend correctives' shapes fitted at the base's macro
 * corners (both genders; the child, young and old ages; the muscle and
 * weight levels) on each corner's body, into b->bfit (char_bake.c; the
 * importer's step). False when a bake fails. */
bool char_bend_fit_table(CharBase *b);
bool char_base2_save(const CharBase *b, KlyCharBytes *core, KlyCharBytes *anatomy, KlyCharBytes *young);
/* A validated KCB2 core (NULL, with one logged warning, if invalid). */
CharBase *char_base2_load(const void *data, size_t size);
/* KCA2 (anatomy) or KCY2 (young ages) for that core: false, the base
 * unchanged, if invalid, already loaded or for another core. */
bool char_base2_load_extra(CharBase *b, const void *data, size_t size);
/* The quantum exponent a target's deltas are stored with (the largest k
 * that keeps every component within int16), and one component quantised. */
int char_quant_k(const KlyVec3 *d, uint32_t n);
int16_t char_quant(float x, int k);

/* Macro corners: the number on each axis (MACRO_*), each corner's factor
 * at an axis value in MakeHuman's units (0..1: gender 0 female .. 1 male;
 * age 0 baby, 0.1875 child, 0.5 young, 1 old; the levels 0 min, 0.5
 * average, 1 max), piecewise linear and summing to 1, and a macro
 * target's weight: the product of its axes' factors. */
uint32_t char_macro_corner_count(int axis);
void char_macro_factors(int axis, float value, float out[4]);
float char_macro_weight(const CharTarget *t, const float factors[MACRO_AXES][4]);
/* The macro axes' values from a shape vector (SP_*; char_bake.c): young,
 * whether the young ages' corners may be used. */
void char_macro_values(const float *sp, bool young, float out[MACRO_AXES]);
/* The head top's height of the young adult of average build at a gender
 * value (0 female .. 1 male): what the bake scales the height against. */
float char_young_height(const CharBase *b, float gender);

/* Derived data of a loaded base: the rest skeleton, the body field and
 * the vertex-major targets (char_base.c). */
void base_finish(CharBase *b);
/* The vertex-major targets again (after targets were added). */
void base_transpose(CharBase *b);
const char *char_shape_param_id(int sp);
float char_shape_param_default(int sp);
void char_shape_param_range(int sp, float *lo, float *hi);


/* Geometry helpers. */
void char_vertex_normals(uint32_t nv, const KlyVec3 *p, uint32_t nf, const uint32_t *quads, KlyVec3 *out);

/* Expression table helpers (char_expr.c). */
extern const char *const char_expression_names[KLY_CHAR_EXPRESSION_COUNT];
enum { EXPR_JAW_FORWARD = 14, EXPR_JAW_LEFT = 15, EXPR_JAW_RIGHT = 16, EXPR_JAW_OPEN = 17, EXPR_TONGUE_OUT = 51 };

/* ---- bake parts --------------------------------------------------------------- */

/* The most wear items one bake draws (the first by layer, then as listed). */
#define CHAR_WEAR_MAX 16
#define CHAR_PART_MAX 8 /* parts one bake draws */

/* Material slots; the bake emits the used ones in this order. */
enum {
    MAT_SKIN, MAT_INNER, MAT_EYES, MAT_TEETH, MAT_TONGUE, MAT_HAIR, MAT_HAIR_CARDS, MAT_HAIR_LOCKS, MAT_HAIR_TIPS, MAT_GLASSES_FRAME, MAT_GLASSES_LENS,
    MAT_HEARING, MAT_PROSTHETIC, /* + limb (4) */
    MAT_GARMENT = MAT_PROSTHETIC + KLY_CHAR_LIMB_COUNT, /* + garment kind */
    MAT_LASHES = MAT_GARMENT + KLY_CHAR_GARMENT_COUNT,  /* the system eyelashes (an alpha card) */
    MAT_WEAR,                                           /* + the wear item's place in the bake's order */
    MAT_PART = MAT_WEAR + CHAR_WEAR_MAX,                /* + the part's place: parts with a material of their own */
    MAT_COUNT = MAT_PART + CHAR_PART_MAX
};

typedef struct CharSkinW {
    uint16_t j[4];
    float w[4];
} CharSkinW;

/* Binding of an attachment vertex to the body: to a welded vertex (kind 0,
 * offset along its normal in off.x) or to a body triangle (kind 1,
 * barycentrics u, v and an offset in the triangle's frame: normal, first
 * edge, their cross product). Offsets are template metres.
 * Kind 2 (BIND_MHCLO, authored wear and parts): a, b, c are body or
 * hidden helper vertices with weights u, v, w; the position is
 * u a + v b + w c + off, off scaled per axis by the asset's reference
 * distances (CharBindScale). */
enum { BIND_VERTEX, BIND_TRIANGLE, BIND_MHCLO };
typedef struct CharBind {
    uint32_t kind;
    uint32_t a, b, c;
    float u, v;
    KlyVec3 off;
    float w;
} CharBind;

/* An MHCLO asset's per-axis offset scale: the distance between two base
 * vertices over its rest value (x_scale, y_scale, z_scale lines). */
typedef struct CharBindScale {
    uint32_t a[3], b[3];
    float d0[3];
} CharBindScale;

/* BIND_MHCLO evaluation (char_attach.c): the vertices a binding reads (a,
 * b, c, then each axis' scale pair; sc NULL: no scale) and its position
 * on positions q of those nine, or on p indexed by base vertex (body and
 * helpers). Each offset component is scaled by its axis' distance over
 * d0 (1 where d0 is 0). */
void attach_mhclo_verts(const CharBind *bd, const CharBindScale *sc, uint32_t out[9]);
KlyVec3 attach_mhclo_eval_at(const CharBind *bd, const CharBindScale *sc, const KlyVec3 q[9]);
KlyVec3 attach_mhclo_eval(const CharBind *bd, const CharBindScale *sc, const KlyVec3 *p);

/* System meshes (SYSM chunk; build/mh_system.c): MakeHuman's eyes,
 * teeth, tongue and eyelashes, each vertex bound to the base's helper
 * vertices (BIND_MHCLO), placed by the bake as the part kind says (the
 * rigid ones from their rest positions about their joint). */
enum { SYS_EYE_L, SYS_EYE_R, SYS_TEETH_UPPER, SYS_TEETH_LOWER, SYS_TONGUE, SYS_EYELASHES, SYS_COUNT };
typedef struct CharSysMesh {
    uint8_t part_kind; /* PART_* */
    uint8_t material;  /* MAT_* */
    uint16_t joint;    /* J_*: the rigid parts' bone */
    CharBindScale scale;
    uint32_t nv, ntri;
    CharBind *bind;    /* nv, BIND_MHCLO */
    KlyVec2 *uv;       /* nv */
    uint32_t *tri;     /* 3 * ntri */
    KlyVec3 *rest;     /* nv: the bindings on v0 (derived on load) */
    uint8_t *png;      /* its diffuse texture (STEX chunk; NULL: none), PNG bytes */
    uint32_t png_len;
} CharSysMesh;
/* Frees b's system meshes (char_base2.c). */
void char_sys_free(CharBase *b);
/* Fills the rest positions of b's system meshes from v0. */
void char_sys_rest(CharBase *b);

/* Authored wear (wear/<id>.kwear, "KCW1", char_wear.c;
 * docs/character-formats.md): an item's whole file, for the bake. */
typedef struct CharWear {
    KlyCharWearDesc desc; /* desc.path NULL */
    CharBindScale scale;
    uint32_t nv, ntri, nhide;
    CharBind *bind;  /* nv, BIND_MHCLO onto base vertices (body and helpers) */
    KlyVec2 *uv;     /* nv */
    uint32_t *weld;  /* nv: the first vertex with the same binding (UV seam copies) */
    uint32_t *tri;   /* 3 * ntri */
    uint32_t *hide;  /* nhide body faces it hides, ascending */
} CharWear;
/* A whole KCW1 file, validated: indices below nvh (vertices) and nf (body
 * faces), finite numbers, chunks in order. core_hash: the core base it must
 * have been built for (0: any). NULL (*why set) if invalid. */
CharWear *char_wear_load(const void *data, size_t size, uint64_t core_hash, uint32_t nvh, uint32_t nf, const char **why);
/* The same from a file (one warning when it fails). */
CharWear *char_wear_read(const char *path, uint64_t core_hash, uint32_t nvh, uint32_t nf);
void char_wear_free(CharWear *w);
/* The file's bytes (header and META by kly_char_wear_write_head, then
 * VERT, SCAL, TRIS, HIDE), appended to out. */
void char_wear_write(const CharWear *w, KlyStrBuf *out);
/* A wear vertex's skin: its three base vertices' weights blended by the
 * binding's weights (the four largest, normalised). */
void char_wear_skin(const CharBase *b, const CharBind *bd, CharSkinW *out);
/* The header and META of a whole KCW1 file (char_library.c): into w (id,
 * core hash, META fields); *body: the offset just past the META chunk. */
bool char_wear_read_head(const void *data, size_t size, KlyCharWearDesc *w, size_t *body, const char **why);

/* Compiled parts (parts/<id>.kpb, "KCP2", char_partfile.c;
 * docs/character-formats.md): a part's whole file, for the bake. Each
 * vertex is a seam alias (BIND_VERTEX, offset zero: the body vertex
 * itself, which the bake draws in its place, so the seam is the body's
 * own edges) or bound to a body triangle (BIND_TRIANGLE: u, v and an
 * offset in the triangle's frame, template metres), or to two, blended
 * (bind2 and its weight). */
#define CHAR_PART_BONES_MAX 16    /* bones of one part */
#define CHAR_PART_JOVR_MAX 16     /* joint overrides of one part */
#define CHAR_PART_CHAIN_BONES 8   /* bones of one verlet chain */
#define CHAR_PART_BONE_NAME_MAX 24
#define CHAR_PART_NO_CHAIN 0xffu
typedef struct CharPartBone {
    char name[CHAR_PART_BONE_NAME_MAX];
    int32_t parent;        /* a J_* joint, or J_COUNT + an earlier bone of the part */
    CharBind head, tail;   /* BIND_TRIANGLE: where the bone starts and ends */
    uint8_t chain;         /* verlet chain id (CHAR_PART_NO_CHAIN: none) */
} CharPartBone;
typedef struct CharPartJovr {
    uint16_t joint;        /* J_* */
    CharBind head, tail;
} CharPartJovr;
/* A parameter's morph: per listed vertex its delta at parameter value 1,
 * in the vertex's binding frame (normal, first edge, their cross product;
 * template metres). */
typedef struct CharPartTarget {
    uint8_t param;
    uint32_t n;
    uint32_t *idx;         /* ascending part vertices, none a seam alias */
    KlyVec3 *d;
} CharPartTarget;
typedef struct CharPartFile {
    KlyCharPartDesc desc;  /* desc.path NULL */
    uint32_t nv, ntri, nbone, njovr, ntgt;
    CharBind *bind;        /* nv */
    CharBind *bind2;       /* nv, NULL: none; with blend, a second binding */
    float *blend;          /* nv, NULL: none; bind2's weight (0: bind alone) */
    KlyVec2 *uv;           /* nv */
    uint32_t *weld;        /* nv, NULL: no copies; each vertex's first copy (the same bindings
                            * and skin: a vertex split at the body's UV seam), set on loading */
    uint32_t *tri;         /* 3 * ntri, counter-clockwise from outside */
    uint32_t own_n;        /* the last own_n triangles are drawn in the part's own colour (a
                            * hoof on a leg in the skin); 0: none (TOWN chunk) */
    CharSkinW *skin;       /* nv (NULL: from the bindings); joints from J_COUNT: the part's bones */
    CharPartBone *bone;
    CharPartJovr *jovr;
    CharPartTarget *tgt;
} CharPartFile;
/* A whole KCP2 file, validated against the base: body vertex indices
 * below nv, finite numbers, chunks in order, bones' parents earlier, a
 * chain's bones one after another, each the next one's parent. core_hash:
 * the core base it must be built for (0: any). NULL (*why set) if invalid. */
CharPartFile *char_part_load(const void *data, size_t size, uint64_t core_hash, uint32_t nv, const char **why);
/* The same from a file (one warning when it fails). */
CharPartFile *char_part_read(const char *path, uint64_t core_hash, uint32_t nv);
void char_part_free(CharPartFile *p);
/* The file's bytes (header and META by kly_char_part_write_head, then
 * VERT, TRIS, SKIN when skin is set, BONE, JOVR, TGTS), appended to out. */
void char_part_write(const CharPartFile *p, KlyStrBuf *out);
/* The header and META of a whole KCP2 file (char_library.c); *body: the
 * offset just past the META chunk. */
bool char_part_read_head(const void *data, size_t size, KlyCharPartDesc *p, size_t *body, const char **why);

/* How char_png_maps filters a texture's mips. */
typedef enum CharPngKind { CHAR_PNG_COLOR, CHAR_PNG_COVERAGE, CHAR_PNG_NORMAL } CharPngKind;
/* A PNG's pixels as RGBA8 (rows top first, flipped when flip: OBJ
 * texture coordinates count v from the bottom) with its mips, from the
 * first level no side of which exceeds max_side (char_paint.c's box
 * filter: colour in linear light; coverage: alpha-tested, keeping the
 * file's share of texels at or above 0.5; normals renormalised). False
 * for bytes that aren't a PNG, a side over 8192 texels, or a file that
 * doesn't decode. */
bool char_png_maps(const void *png, size_t len, uint32_t max_side, bool flip, CharPngKind kind, KlyCharBytes *px, uint32_t *w,
                   uint32_t *h, uint32_t *mips);
/* The same with an opacity map (a PNG, or NULL): its alpha, or its grey
 * value when it has none, multiplies the colour's alpha before the mips
 * are made (sampled at the nearest texel when the sizes differ). An
 * opacity map that doesn't decode is ignored. */
bool char_png_maps_opacity(const void *png, size_t len, const void *opacity, size_t opacity_len, uint32_t max_side, bool flip,
                           CharPngKind kind, KlyCharBytes *px, uint32_t *w, uint32_t *h, uint32_t *mips);

/* PART_STRAND: skinned to the hair rig; follows morphs by its guide's root
 * binding (bind), never pushed out of the body. */
typedef enum PartKind { PART_RIGID, PART_BOUND, PART_JAW, PART_TONGUE, PART_STRAND } PartKind;

typedef struct CharPart {
    uint8_t material, kind;
    /* the last own_idx indices of tri are drawn in own_mat instead (a hoof
     * in the part's own colour on a leg in the skin); 0: none */
    uint8_t own_mat;
    uint32_t own_idx;
    float min_gap;     /* bound parts: kept at least this far outside the body */
    KlyVec(KlyVec3) p; /* model space (evaluated) */
    KlyVec(KlyVec3) n;
    KlyVec(KlyVec2) uv;
    KlyVec(CharSkinW) skin;
    KlyVec(uint32_t) tri;
    KlyVec(CharBind) bind; /* PART_BOUND: one per vertex */
    /* Blended bindings (empty: none): per vertex a second binding and its
     * weight (0: bind alone); the vertex is at the mix of the two. */
    KlyVec(CharBind) bind2;
    KlyVec(float) blend;
    /* per vertex (empty: none) 1 where `bind` is in its triangle's smooth
     * frame (normal and first edge from the vertices' normals; offsets
     * turned into it): a blended part's face bindings, so a fade between
     * two bindings doesn't print the body's facets */
    KlyVec(uint8_t) smooth;
    KlyVec(uint8_t) pushed; /* PART_BOUND: 1 the push-out moved this vertex, 2 the push under worn clothes did */
    /* Shells split at the atlas's UV seams: each vertex's first copy (its
     * own index when it is the first), whose normal they share. Empty:
     * no copies. */
    KlyVec(uint32_t) weld;
    /* Hair (empty: none): per vertex the hair shader's data (r occlusion,
     * g painted value, 0.5 neutral, b the highlight's shift, 0.5 neutral,
     * a coverage; KlyCharBake.colors) and the strands' direction
     * (template; zero: along the UVs' v) for the tangents. */
    KlyVec(KlyVec4) col;
    KlyVec(KlyVec3) dir;
    /* Sculpted hair's levels of detail: coarser triangles over the same
     * vertices (levels 1 and 2), drawn instead of `tri` farther away
     * (empty: `tri` at every level). */
    U32Vec tri_lod[2];
    /* BIND_MHCLO bindings' offset scale (zero: unscaled) */
    CharBindScale mscale;
    /* Seam aliases (empty: none): per vertex the body render vertex the
     * bake draws in its place (UINT32_MAX: its own), so a part's seam is
     * the body's own edge. */
    KlyVec(uint32_t) alias;
} CharPart;

typedef KlyVec(CharPart) CharPartVec;

void part_free(CharPart *p);
void part_clear(CharPart *p);
uint32_t part_vertex(CharPart *p, KlyVec3 pos, KlyVec2 uv, int bone);
void part_tri(CharPart *p, uint32_t a, uint32_t b, uint32_t c);
/* Smooth normals from the triangles. */
void part_normals(CharPart *p);
/* Generators (rigid, single bone). */
void part_sphere(CharPart *p, KlyVec3 c, KlyVec3 ax, KlyVec3 ay, KlyVec3 az, KlyVec3 r, int rings, int segs, int bone,
                 KlyVec2 uv0, KlyVec2 uv1);
void part_tube(CharPart *p, const KlyVec3 *pts, const float *radius, uint32_t n, int sides, float flatten,
               KlyVec3 flat_axis, bool caps, int bone, KlyVec2 uv0, KlyVec2 uv1);
/* The same with u round the tube and back (0 -> 1 -> 0), so the ring
 * closes without a UV seam (textures painted symmetric in u). */
void part_tube_mirrored(CharPart *p, const KlyVec3 *pts, const float *radius, uint32_t n, int sides, float flatten,
                        KlyVec3 flat_axis, bool caps, int bone, KlyVec2 uv0, KlyVec2 uv1);

/* A baker's shoe fits (char_shoe.c), each foot's last two kept with
 * every value the fit read: a foot whose values are all the same again
 * takes its kept fit, the same bytes as fitting it afresh. The feet are
 * fitted as two jobs on jobs (NULL: one after the other). */
typedef struct CharShoeFitKept {
    float *in; /* the values the fit read */
    uint32_t nin;
    bool used, ok, has_skin;
    uint64_t stamp;
    KlyVec3 *p;      /* CHAR_SHOE_NV, when ok */
    CharSkinW *skin; /* CHAR_SHOE_NV, when has_skin */
} CharShoeFitKept;
typedef struct CharShoeCache {
    CharShoeFitKept kept[2][2];
    uint64_t clock;
    KlyJobSystem *jobs;
    KlyMutex lock;
} CharShoeCache;
void char_shoe_cache_init(CharShoeCache *c);
void char_shoe_cache_free(CharShoeCache *c);

/* Evaluated body for parts and attachments. */
typedef struct CharPose {
    const CharBase *base;
    const KlyVec3 *p, *n; /* welded positions and normals, model space */
    const KlyVec3 *joint;  /* J_COUNT */
    const KlyVec3 *land;   /* L_COUNT */
    float eye_radius, scale;
    CharShoeCache *shoe; /* a shoe's fits kept (NULL: none) */
} CharPose;

/* A shoe (char_shoe.c): a mesh of its own, the same layout on every
 * body (CHAR_SHOE_NV vertices per foot, left foot first), placed by each
 * bake over that body's foot. skin: per foot, the body vertices whose
 * shell it closes round; hide: per foot, the body faces under it (not
 * drawn while it is); off: the upper's offset off the skin (scaled by
 * the body's; CHAR_SHOE_UPPER). */
typedef struct CharShoe {
    U32Vec skin[2], hide[2];
    float off;
    float len0[2]; /* each foot's length on the template, heel to toe tip */
} CharShoe;

/* Template-space attachments (hair, beards, garments), generated once per
 * key and evaluated against each bake's body. */
typedef struct CharAttach {
    uint8_t material;
    float min_gap;
    KlyVec(KlyVec3) p; /* template positions */
    KlyVec(KlyVec2) uv;
    KlyVec(uint32_t) tri;
    KlyVec(CharBind) bind;
    KlyVec(uint32_t) weld; /* CharPart.weld (empty or one per vertex) */
    KlyVec(KlyVec4) col;   /* CharPart.col (empty or one per vertex) */
    KlyVec(KlyVec3) dir;   /* CharPart.dir (empty or one per vertex) */
    U32Vec tri_lod[2]; /* CharPart.tri_lod */
    /* per triangle of tri: the body face it covers (a shell's copy of the
     * skin), or UINT32_MAX (a flare, a lock): garments drop the triangles
     * over faces worn clothes hide (char_bake.c) */
    U32Vec tri_face;
    /* a shoe's own mesh (empty skin lists: not a shoe): each bake places
     * it over the body's feet (char_shoe.c) */
    CharShoe shoe;
} CharAttach;

void attach_free(CharAttach *a);
/* Binds every vertex of `a` to the template (vertex binding where the
 * vertex came from one, else the nearest triangle among `part_mask`). */
void attach_bind(const CharBase *b, CharAttach *a, uint32_t part_mask);
/* The same for vertices near the body (within reach, metres; the rest as
 * attach_bind binds them), faster. */
void attach_bind_near(const CharBase *b, CharAttach *a, uint32_t part_mask, float reach);
bool attach_hair(const CharBase *b, const KlyCharHair *h, CharAttach *out);
bool attach_facial_hair(const CharBase *b, int facial, CharAttach *out);
/* The body parts garments bind to. */
#define CHAR_GARMENT_BIND_PARTS                                                                                                      \
    (GB(G_NECK) | GB(G_TORSO) | GB(G_LEG_L) | GB(G_LEG_R) | GB(G_ARM_L) | GB(G_ARM_R) | GB(G_FOOT_L) | GB(G_FOOT_R))
bool attach_garment(const CharBase *b, KlyCharGarmentKind kind, uint32_t rank, CharAttach *out);
/* Replace parts' holes in what covers the body: a value that is 0 on a
 * smooth line just outside each ring (its loop smoothed, every ring
 * vertex at least 2 mm inside), negative over the faces the ring removes
 * and positive elsewhere, about the distance from that line (metres).
 * rings: the rings (mirrored for the right side); removed: per body face,
 * the faces they remove; helper_body: per helper vertex its nearest body
 * vertex at rest (NULL: none). char_holes_phi: the value per base vertex
 * (body and helpers). */
typedef struct CharHoles CharHoles;
CharHoles *char_holes_create(const CharBase *b, const uint32_t *rings, uint32_t nring, const uint8_t *removed, const uint32_t *helper_body);
const float *char_holes_phi(const CharHoles *h);
/* Whether two holes are the same, byte for byte (debug checks). */
bool char_holes_same(const CharBase *b, const CharHoles *x, const CharHoles *y);
void char_holes_free(CharHoles *h);
/* The value at a vertex bound by bd, at its place p at rest (as the cuts
 * below measure it). */
float char_holes_at(const CharBase *b, const CharHoles *h, const CharBind *bd, KlyVec3 p);
/* `in` cut along the holes' zero line (kept where the value is positive,
 * measured at each vertex's place at rest): the triangles across it cut,
 * a vertex where it crosses each edge (bound to the nearest triangle among
 * part_mask), those beyond it gone; tri_face and tri_lod follow. False
 * (out empty) when nothing is cut. */
bool attach_cut(const CharBase *b, const CharAttach *in, const CharHoles *holes, uint32_t part_mask, CharAttach *out);
/* A worn item cut along the holes' zero line as attach_cut cuts (a
 * vertex on the cut bound as the nearer end of its edge, its offset
 * refitted to its place at rest), and lifted off the skin near the hole
 * (3 mm at its edge, none from 2.5 cm in: the skin round the hole is
 * drawn under it); no HIDE list (the item's own still applies). NULL when
 * nothing is cut; char_wear_free frees it. */
CharWear *char_wear_cut(const CharBase *b, const CharWear *in, const CharHoles *holes);
/* Where a garment covers the template (> 0) at c on body part `part`
 * (G_*); about metres from its hem (along an arm: arm lengths). */
float char_garment_field(const CharRest *bd, KlyCharGarmentKind kind, int part, KlyVec3 c);
/* The free strips of the atlas a skirt's and a coat's flares (index 0, 1)
 * map to. */
void char_flare_uv(int which, float s, float t, KlyVec2 *uv);
/* Evaluates an attachment on a posed body into a bound part. */
void attach_eval(const CharAttach *a, const CharPose *ps, CharPart *out);
/* Whether a garment's shell vertex bound by bd may be filled out over
 * the chest (chest_fill: a top's vertex within reach of the nipples'
 * landmarks, plus margin) on body ps. */
bool attach_chest_near(const CharAttach *a, const CharPose *ps, const CharBind *bd, float margin);
/* Vertex i's position as attach_eval places it. */
KlyVec3 attach_eval_point(const CharAttach *a, const CharPose *ps, uint32_t i);
/* The same for n vertices idx (a shoe made once for all of them). */
void attach_eval_points(const CharAttach *a, const CharPose *ps, const uint32_t *idx, uint32_t n, KlyVec3 *out);
/* attach_bind with the faces skip marks left out (NULL: none). */
void attach_bind_skip(const CharBase *b, CharAttach *a, uint32_t part_mask, const uint8_t *skip);
/* Shoes (char_shoe.c). The mesh per foot: CHAR_SHOE_NV vertices. */
#define CHAR_SHOE_NV 1541
/* A shoe's upper stands this far off the skin, the outermost layer on the
 * foot whatever else is worn; its sole is this deep below the foot's
 * lowest skin (template metres, scaled by the body's). A bake that draws
 * a shoe lifts the body so the soles stand on the floor (char_bake.c). */
#define CHAR_SHOE_UPPER 0.014f
#define CHAR_SHOE_SOLE 0.012f
bool char_shoe_is(const CharAttach *a);
/* The shoe's mesh over the template (positions, UVs, triangles, levels
 * of detail, bindings, the skin it closes round and the faces it hides),
 * its shell offset off (template metres). */
void char_shoe_make(const CharBase *b, float off, CharAttach *out);
/* The base's shoe (char_shoe_make at CHAR_SHOE_UPPER), made once (by
 * whichever bake asks first) and kept with the base; NULL when the feet
 * can't take one. char_shoe_template_free frees it. */
const CharAttach *char_shoe_template(const CharBase *b);
void char_shoe_template_free(CharBase *b);
/* Per helper vertex the body vertex nearest it at rest (the first of the
 * nearest by index), made the first time it is asked for (NULL: no
 * helpers); the tables made from the template freed (char_base.c). */
const uint32_t *char_helper_body(const CharBase *b);
void char_base_derived_free(CharBase *b);
void char_sculpt_scalp_free(CharBase *b);
void char_sculpt_cache_free(CharBase *b);
/* A copy of attachment a into out. */
void attach_copy(const CharAttach *a, CharAttach *out);
/* The feet (bit 0 left, bit 1 right) whose shoe a limb difference
 * leaves (face_removed: none of the skin it hides removed). */
unsigned char_shoe_kept(const CharAttach *a, const uint8_t *face_removed);
/* The lowest height (y) of the skin shoe a closes round on those feet,
 * the body at positions p (1e9 without any). */
float char_shoe_low(const CharAttach *a, unsigned feet, const KlyVec3 *p);
/* Its vertices over the body evaluated (P: the attachment's vertex
 * count; skin NULL: positions only). */
void char_shoe_eval(const CharAttach *a, const CharPose *ps, KlyVec3 *P, CharSkinW *skin);
/* A shoe's part p (else nothing): each of its quads over the diagonal
 * that folds it least where its vertices are now (after its fit, and
 * again after the push out of the body). */
void char_shoe_refold(CharPart *p);
/* A drawn shoe's part p (attach_eval of a) in the bake: a foot whose
 * skin a limb difference removes loses its shoe; the other's skin under
 * it is not drawn (face_drawn). */
void char_shoe_feet(const CharAttach *a, const uint8_t *face_removed, CharPart *p, uint8_t *face_drawn);
/* Places on the shoe's own chart of the clothes atlas (CHAR_UV_SHOE):
 * the section's share heel to toe (sections spaced on every body as on
 * the template, so the same rows) of the cuff's back and front, the
 * ball's and the toe cap seam's (over the top), and the welt band's
 * share of the side (1 at the welt). */
extern const float CHAR_SHOE_T_CUFF[2], CHAR_SHOE_T_BALL, CHAR_SHOE_T_TOECAP, CHAR_SHOE_R_BAND;
/* Whether p is at least gap outside every triangle around welded vertex a
 * (what the push-out checks first for a shell vertex). */
bool attach_ring_clear(const CharBase *b, const CharPose *ps, uint32_t a, KlyVec3 p, float gap);
/* Previous push-out results, so an edit only redoes the region it moved. */
typedef struct PushCacheEntry {
    uint64_t key;
    KlyVec(KlyVec3) in, out;
} PushCacheEntry;
#define CHAR_PUSH_CHUNKS 16 /* the push-out splits its vertices into at most this many chunks */
typedef struct PushCache {
    KlyVec3 *prev_p, *prev_n;
    uint8_t *prev_removed;
    uint32_t nv;
    float prev_scale;
    struct { PushCacheEntry *data; uint32_t len, cap; } parts;
    uint32_t *stamp, stamp_n, query[CHAR_PUSH_CHUNKS]; /* nearest-triangle query stamps per chunk of vertices */
} PushCache;
void push_cache_free(PushCache *c);
/* Pushes bound part vertices out of the body (min_gap); cache and jobs may
 * be NULL (the same bytes with or without either). */
typedef struct KlyJobSystem KlyJobSystem;
void attach_push_out(CharPartVec *parts, const CharPose *ps, const uint8_t *face_removed, PushCache *cache, KlyJobSystem *jobs);
/* attach_push_out in two halves: the body's (what moved since the cached
 * push, the triangle grid), which may run before the parts are made, then
 * the parts' (which frees the prepare). The pose's body positions and
 * normals, face_removed and the cache must not change in between: the
 * same bytes as attach_push_out. */
typedef struct PushPrep PushPrep;
PushPrep *attach_push_prepare(const CharPose *ps, const uint8_t *face_removed, const PushCache *cache, KlyJobSystem *jobs);
void attach_push_out_prepared(CharPartVec *parts, const CharPose *ps, const uint8_t *face_removed, PushCache *cache, KlyJobSystem *jobs,
                              PushPrep *prep);
void attach_push_prep_free(PushPrep *prep);
/* Only the listed vertices (part, index) pushed, results into out (the
 * parts unchanged): what attach_push_out gives them. */
void attach_push_listed(const CharPartVec *parts, const CharPose *ps, const uint8_t *face_removed, const uint32_t *part,
                        const uint32_t *index, uint32_t n, KlyVec3 *out, KlyJobSystem *jobs);
/* Points p pushed under a surface drawn over them (wp, triangles wtri:
 * worn clothes over a garment) to gap below it, in place: a point whose
 * nearest triangle within reach faces the way it does (dir, either
 * winding) and that lies over that triangle (not past its edge) moves to
 * gap under it when it is outside or closer than that. Each point's result
 * is its own (the same alone or with others); moved, when given, marks the
 * points that moved. */
void attach_push_under(const KlyVec3 *wp, const uint32_t *wtri, uint32_t nwtri, KlyVec3 *p, const KlyVec3 *dir, uint32_t n, float gap,
                       float reach, uint8_t *moved);
/* The direction a bound point faces: its vertex's normal, or its
 * triangle's corners' summed (whatever the triangle's winding). */
KlyVec3 attach_bind_dir(const CharPose *ps, const CharBind *bd);

/* The push-out against a body displaced by a morph target (live shape
 * correctives): welded deltas dw where in_s, normal deltas dn where in_r,
 * no vertex moving further than reach. */
typedef struct MorphDisp {
    const KlyVec3 *dw, *dn;
    const uint8_t *in_s, *in_r; /* NULL: the rest body */
    float reach;
} MorphDisp;
typedef struct CreaseGrid CreaseGrid;
CreaseGrid *crease_grid_create(const CharBase *b, const KlyVec3 *p, const uint8_t *removed);
void crease_grid_free(CreaseGrid *c);
float crease_grid_extent(const CreaseGrid *cg); /* the largest quad's extent */
uint32_t crease_grid_quads(const CreaseGrid *cg);
/* One morph's displacement of the grid, and a thread's search scratch
 * (begin, then pushes, then end): ring, the vertices with a normal delta
 * (a superset of the moved ones, md->in_s). */
typedef struct CreaseDisp CreaseDisp;
/* What a push on the rest body read: the points it searched from, how far
 * each search reached (the nearest surface it found, or the search's
 * radius when none), and whether a shell vertex stayed where it was
 * because its own skin's triangles were clear of it (early). A body
 * displaced nowhere within those reaches of those points, nor on the
 * binding's skin (and, early, its triangles), pushes the same way. */
typedef struct CreasePath {
    KlyVec3 p[4];
    float reach[4];
    uint32_t n;
    bool early;
} CreasePath;
/* push_vertex on the rest body (scratch: the thread's; path optional). */
KlyVec3 crease_push(CreaseDisp *scratch, const CreaseGrid *cg, const CharPose *ps, const CharBind *bd, float gap0, KlyVec3 p,
                    CreasePath *path);
CreaseDisp *crease_disp_create(void);
void crease_disp_free(CreaseDisp *cd);
void crease_disp_begin(CreaseDisp *cd, const CreaseGrid *cg, const CharPose *ps, const MorphDisp *md, const uint32_t *ring,
                       uint32_t nring);
void crease_disp_end(CreaseDisp *cd);
/* Whether anything the morph moves or reshades comes within reach of p
 * (at rest or displaced; conservative). */
bool crease_disp_near(const CreaseDisp *cd, KlyVec3 p, float reach);
/* crease_push against the displaced body (the same result as the push
 * against the rest grid with every triangle displaced). */
KlyVec3 crease_push_disp(CreaseDisp *cd, const CharPose *ps, const MorphDisp *md, const CharBind *bd, float gap0, KlyVec3 p);

/* ---- implicit hair masses (char_hairfield.c) ----
 *
 * A mass as the zero set of a field: the caller's base layer (signed,
 * distance-like, < 0 inside) united smoothly with lock strokes (sweeps of a
 * rounded section along a centre line), meshed by dual contouring on a
 * grid of columns out of the skin, so locks can pass over one another and
 * curl under, and what leaves the mass grows out of it without a crease. */
#define HF_SEC_A 0.65f /* the section's norm: this much the ellipse's, the rest the squircle's */
typedef struct HfRing {
    KlyVec3 p, x, y;  /* centre; the section's axes (across, out of the mass) */
    float hw, ht, hb; /* half width; half thickness over and under the centre */
} HfRing;
typedef struct HfStroke {
    uint32_t first, n; /* its rings in HairField.ring */
    uint32_t tag;      /* the caller's */
} HfStroke;
typedef struct HfSeg {
    uint32_t stroke, a, b; /* rings a and b (a == b: a single ring, an ellipsoid) */
} HfSeg;
/* What dominates the field at a point: the nearest stroke (-1 none), its
 * segment's first ring and the place along it, the section's coordinates
 * there (-1..1 on the surface: across, out), and the base's share. */
typedef struct HfHit {
    int32_t stroke;
    uint32_t ring;
    float t, across, out;
    float base_w;
} HfHit;
typedef struct HairField {
    KlyVec(HfRing) ring;
    KlyVec(HfStroke) stroke;
    float k_lock, k_base; /* the smooth unions' widths: strokes together, strokes with the base */
    float margin;         /* values are exact below this (metres), at least it above */
    float (*base)(const void *ctx, KlyVec3 p);
    const void *ctx;
    /* the segments by cell (hf_prepare) */
    KlyVec(HfSeg) segs;
    U32Vec list;
    uint32_t *start;
    KlyVec3 lo;
    float cell;
    int nx, ny, nz;
} HairField;
void hf_init(HairField *f);
void hf_free(HairField *f);
uint32_t hf_add_stroke(HairField *f, const HfRing *r, uint32_t n, uint32_t tag);
/* After the strokes are added and before evaluating. */
void hf_prepare(HairField *f);
float hf_eval(const HairField *f, KlyVec3 p);
float hf_eval_info(const HairField *f, KlyVec3 p, KlyVec3 *grad, HfHit *hit);
/* The section's radius scale in direction (c, s) of its unit axes: its
 * point there is (c, s) times it (sculpt_lock_mesh's rings, the strokes'
 * surface). */
float hf_section_scale(float c, float s);
/* Columns: each a point on the skin and the way out, nx by ny row-major
 * (ok: the column exists); layer z at z0 + z dz along it, evaluated up to
 * ztop (above: outside). An edge is meshed when one of its ends is at
 * keep_z or above (deeper: under the skin). */
typedef struct HfGrid {
    int nx, ny, nz;
    float z0, dz;
    const KlyVec3 *s, *d;
    const uint8_t *ok;
    const int16_t *ztop;
    int keep_z;
} HfGrid;
typedef struct HfCell {
    uint16_t c[3];
} HfCell;
typedef struct HfMesh {
    Vec3Vec p, n;           /* vertices, their normals (the field's) */
    KlyVec(HfCell) cell;    /* each vertex's cell */
    U32Vec tri, tri_lod[2]; /* facing out; levels 1 and 2 over the same vertices */
} HfMesh;
void hf_mesh(const HairField *f, const HfGrid *g, struct KlyJobSystem *jobs, HfMesh *out);
void hf_mesh_free(HfMesh *m);

/* ---- sculpted hair (char_sculpt.c) ----
 *
 * Hair as sculpted stylized forms: a mass over the scalp (the zero set of
 * a field of lock strokes over a base layer, char_hairfield.c, so locks
 * lie over one another and curl under) and free locks (tapered sweeps
 * with a rounded, flattened section) where the hair leaves the scalp:
 * tips past the hairline, flyaways, long hair's hanging locks. A free
 * lock's first rings are strokes of the mass's field too, so it grows out
 * of the mass with a fillet; its sweep starts just inside, where the two
 * surfaces are one. Every vertex carries the hair shader's data
 * (CharPart.col) and the strands' direction (CharPart.dir). */
#define SCULPT_PTS 28
#define SCULPT_SIDES 8
typedef struct SculptLock {
    int n;                                /* rings, root first */
    KlyVec3 P[SCULPT_PTS], U[SCULPT_PTS]; /* centre line; out of the hair's mass (template) */
    float hw[SCULPT_PTS], ht[SCULPT_PTS]; /* half width, half thickness */
    float ao[SCULPT_PTS];                 /* occlusion of each ring (1 open) */
    float twist;                          /* turn of the section over its length (radians) */
    float flat;                           /* the underside's depth, of ht (1: as deep as the top) */
    float value, shift;                   /* painted value, highlight shift: -1..1 */
    uint32_t seed;
    /* the last ring that is part of the mass's field (0: none): the sweep
     * starts a ring before it (sculpt_lock_first), inside the mass */
    int join;
    /* 0: each ring's section turned to keep the previous ring's sense;
     * else SCULPT_SENSES_SET and bit i: ring i's reversed (a lock posed
     * on a body keeps its template's senses, so its frames follow its
     * centre line continuously: sculpt_lock_senses) */
    uint32_t senses;
} SculptLock;
#define SCULPT_SENSES_SET (1u << 31)
_Static_assert(SCULPT_PTS < 31, "a sense bit per ring");
/* The first ring a lock's sweep meshes. */
static inline int sculpt_lock_first(const SculptLock *l) { return l->join > 0 ? KLY_MIN(l->join - 1, l->n - 2 > 0 ? l->n - 2 : 0) : 0; }
/* Vertices sculpt_lock_mesh appends for a lock (rings and two ends). */
static inline uint32_t sculpt_lock_verts(const SculptLock *l) { return (uint32_t)(l->n - sculpt_lock_first(l)) * SCULPT_SIDES + 2; }
/* Each ring's direction along the lock and its section's axes (across,
 * out), as its sweep and its field strokes take them. */
void sculpt_lock_frames(const SculptLock *l, KlyVec3 *T, KlyVec3 *X, KlyVec3 *Y);
/* The senses its frames take (SculptLock.senses), to keep on a posed copy. */
uint32_t sculpt_lock_senses(const SculptLock *l);
/* Its rings first .. last (inclusive) as rings of a field's stroke. */
uint32_t sculpt_lock_rings(const SculptLock *l, int first, int last, HfRing *out);
/* A lock's surface appended to out (bone 0, col and dir filled). */
void sculpt_lock_mesh(CharPart *out, const SculptLock *l);
/* Its vertices' positions alone (sculpt_lock_verts of them, in the same
 * order and bytes). */
void sculpt_lock_points(const SculptLock *l, KlyVec3 *out);
typedef KlyVec(SculptLock) SculptLockVec;
/* A grid surface's coarser triangles (CharPart.tri_lod) over its nodes'
 * vertices (idx from first, -1 none), its cells drawn (nx - 1 per row,
 * stride nx), each node's outward direction (char_sculpt.c). */
void grid_lod_tris(CharPart *out, uint32_t first, const int32_t *idx, const uint8_t *cell, const KlyVec3 *outw, int nx, int ny);
/* A tube's relief (part_tube_mirrored's rings from `first`, n rings of
 * `sides` round pts): braids' lobes, twists' two ropes, locs' lumps, one
 * lobe or turn per `period` along it; col: its vertices' colours too
 * (from first; the part's earlier ones padded). */
enum { HAIR_RELIEF_BRAID, HAIR_RELIEF_TWIST, HAIR_RELIEF_LOC };
void hair_tube_relief(CharPart *p, uint32_t first, const KlyVec3 *pts, uint32_t n, int sides, int kind, float period, uint32_t seed,
                      bool col);
typedef struct HairSculpt HairSculpt;

/* ---- hair rig (char_hair.c) ---- */

#define HAIR_PTS 13  /* points along a guide and a strip */
#define HAIR_STEP 3  /* points per bone */
#define HAIR_BONES 4 /* bones per guide: heads at points 0, 3, 6, 9; the last tip at 12 */
enum { HAIR_CARD, HAIR_TUBE };
typedef struct HairGuide {
    KlyVec3 p[HAIR_PTS]; /* template */
    CharBind root;       /* the root on the template's scalp */
} HairGuide;
typedef struct HairStrip {
    uint8_t kind, g0, g1, sides; /* HAIR_CARD / HAIR_TUBE; guides followed; tube sides */
    float wg;                    /* share of g1 */
    float flatten, twist;        /* tube flattening; card turn about the strand */
    KlyVec3 flat;
    KlyVec3 off[HAIR_PTS];       /* template offset from the blended guide */
    float width[HAIR_PTS];       /* card half width / tube radius (template metres) */
    float u0, u1;                /* card texture columns */
    uint8_t relief;              /* tubes: HAIR_RELIEF_* */
    uint8_t rings;               /* tubes: rings along it (HAIR_PTS or more, resampled) */
    float period;                /* tubes: the relief's lobe or turn length (template metres) */
} HairStrip;
/* A sculpted lock on the strand rig (long hair's hanging locks): its
 * rings on the head where it starts in the mass, then following two
 * guides (g0, g1, wg of g1) as far below where it leaves the scalp. */
typedef struct HairLock {
    SculptLock shape;        /* template */
    uint8_t g0, g1;
    float wg;
    float gs[SCULPT_PTS];    /* each ring's place along the blended guide (its points, 0 .. HAIR_PTS - 1) */
    KlyVec3 off[SCULPT_PTS]; /* the ring's template offset from the blended guide there */
    float r[SCULPT_PTS];     /* the guides' share of the ring (0: on the head) */
    CharBind root;           /* the root on the template's scalp */
} HairLock;
typedef struct HairRig {
    KlyVec(HairGuide) guides;
    KlyVec(HairStrip) strips;
    KlyVec(HairLock) locks;
    float radius;                /* strand thickness against the colliders */
    /* shell styles (short, curly, coily, bun): the cap's outer layer is
     * skinned to short guides (a spring shell); a bun, afro puffs and
     * bantu knots each to a guide of its own */
    bool shell;
    float shell_depth;           /* template metres: the cap's thickness the guides take fully */
    int32_t bun;                 /* the first knot's guide, -1 none (a bun: its only one) */
    int knots;
    int32_t knot_g[12];          /* each knot's guide */
    KlyVec3 knot_c[12];          /* template: its middle */
    KlyVec3 knot_root[12], knot_n[12]; /* where it leaves the scalp, and the way out */
    float knot_r;                /* its reach (vertices within 1.35 of it ride its guide) */
    bool knot_fade;              /* a knot's base stays on the head (puffs, knots: not a bun) */
    float stiffness;             /* the guides' pull to their style per step (0 = the runtime's) */
    float cloth;                 /* set by each bake: how far the clothes over the torso stand off the skin (metres) */
} HairRig;
/* Skins a hair cap (attach_hair's part, template positions `tp`) to the
 * rig's shell guides and bun (joints from first_joint). */
void hair_shell_skin(const HairRig *rig, const KlyVec3 *tp, const CharBind *bind, uint32_t first_joint, CharPart *part);
/* A beard's mass under the chin onto the neck and upper chest (template
 * positions `tp`), not the jaw. */
void beard_hang_skin(const CharRest *bd, const KlyVec3 *tp, CharPart *part);
typedef struct HairJoint {
    KlyVec3 pos, tail;
    int32_t parent;
} HairJoint;
void hair_rig_free(HairRig *r);
bool hair_rig_build(const CharBase *b, const KlyCharHair *h, const HairSculpt *sc, HairRig *out);
/* Guides on the posed body (joints: guides * HAIR_BONES), strips appended
 * to parts (cards, tubes) skinned to joints from first_joint. */
void hair_rig_eval(const HairRig *rig, const CharPose *ps, const KlyCharCollider *cols, uint32_t ncols, uint32_t first_joint,
                   HairJoint *joints, CharPartVec *parts, KlyVec3 *gp);
/* The rig on a body that differs from the one base_gp (each guide's
 * HAIR_PTS points, hair_rig_eval's gp), base_p and base_parts (the strand
 * parts, nparts) were evaluated on only in welded positions, with the same
 * hair colliders and head centre (all: in those too): the guides whose
 * roots moved are evaluated again (their joints written, the others left
 * as they are), and dv gets each strand vertex's change (nv, the strand
 * parts' vertices in order; zero on the strips on unmoved guides, which a
 * full evaluation leaves bit for bit). gp, scratch: the caller's. */
void hair_rig_delta(const HairRig *rig, const CharPose *ps, const KlyCharCollider *cols, uint32_t ncols, uint32_t first_joint,
                    const KlyVec3 *base_p, bool all, const KlyVec3 *base_gp, const CharPart *base_parts, uint32_t nparts,
                    HairJoint *joints, KlyVec3 *gp, CharPart *scratch, KlyVec3 *dv, uint32_t nv);
/* The welded vertices of each body part (G_*), ascending. */
typedef struct BodyParts {
    uint32_t start[G_COUNT + 1];
    uint32_t *list;
} BodyParts;
void body_parts_build(const CharBase *b, const uint8_t *vpart, BodyParts *bp);
/* The body's colliders on a posed body. With base (the colliders of a
 * body that differs from this one only on the parts in `parts`, GB bits,
 * and has the same joints and landmarks), those measured on other parts
 * are copied from it: the same values a full measure gives. */
uint32_t body_colliders(const CharBase *b, const CharPose *ps, const BodyParts *bp, uint32_t parts, const KlyCharCollider *base,
                        KlyCharCollider *out, uint32_t cap);
/* The hair volume of a style on the template (char_hair.c): what every
 * layer of the hair (the scalp's under-layer, the lock cards over it, the
 * hairline's fringe, the texture's strands) is grown from, so they agree:
 * the hairline (irregular, feathered), the growth direction over the
 * scalp (away from the parting and the crown, down, or towards a tie),
 * the volume's lift over the scalp, the locks' size and their curl. */
typedef struct HairVol {
    const CharRest *bd;
    const CharField *fd;
    int style;
    float length, volume; /* 0..1 */
    KlyVec3 hc, crown;    /* head centre; the whorl at the back of the crown */
    float part_x;         /* the parting's x (template metres) */
    KlyVec3 tie[12];      /* ponytail, bun, braids, knots, puffs: where the hair is pulled to */
    float tie_r;          /* knots, puffs: their radius */
    int ties;
    float lift;           /* the volume's outer surface over the scalp (metres) */
    float feather;        /* the hairline's soft band (metres) */
    bool curl;            /* curly and coily locks */
    bool sleek;           /* pulled tight to the scalp (ties, braids, knots) */
    float coil, clump, shrinkage; /* KlyCharHair's: 0..1 */
    /* the cut's recipe (KlyCharHair's): the parting's side (-1 right .. 1
     * left), the fringe (0 swept back .. 1 forward), the volume on top
     * against the sides (-1 .. 1), the length in front against the back
     * (-1 shorter .. 1 longer) */
    float part, fringe, top, front;
    /* how far the template's head mesh lies outside the body field (by
     * bearing from the head centre: 24 bands of elevation, 48 of azimuth),
     * so what is grown on the field sits on the mesh's cap (char_locks.c;
     * nil since the field is the mesh's own, CharField) */
    float bias[24][48];
    bool biased;
    uint32_t seed;
} HairVol;
void hair_vol_init(HairVol *v, const CharRest *bd, const CharField *fd, const KlyCharHair *h);
/* The head mesh's offset from the body field by bearing (char_locks.c):
 * fills v->bias; hair_vol_bias_at reads it at p (0 before). */
void hair_vol_bias(HairVol *v, const CharBase *b);
float hair_vol_bias_at(const HairVol *v, KlyVec3 p);
/* The hairline's height at p's bearing around the head: the plain one
 * (char_hairline: brow, temples, above the ears, the nape) with the
 * temples' recession and an irregular wander. */
float char_hairline(const CharRest *bd, KlyVec3 p);
float hair_vol_hairline(const HairVol *v, KlyVec3 p);
/* The scalp's under-layer (the cap shell) at p: its offset over the
 * scalp away from its hem (template metres). */
float hair_vol_cap(const HairVol *v, KlyVec3 p);
/* Whether a style is sculpted over a mass (char_sculpt.c; the cap only its
 * scalp's under-layer). */
static inline bool hair_sculpted(int style) {
    return style == KLY_CHAR_HAIR_SHORT || style == KLY_CHAR_HAIR_LONG || style == KLY_CHAR_HAIR_CURLY || style == KLY_CHAR_HAIR_COILY ||
           style == KLY_CHAR_HAIR_PONYTAIL || style == KLY_CHAR_HAIR_BUN || style == KLY_CHAR_HAIR_BRAIDS || style == KLY_CHAR_HAIR_PUFFS;
}
/* Unit growth direction at scalp point p (normal n), in the tangent plane. */
KlyVec3 hair_vol_growth(const HairVol *v, KlyVec3 p, KlyVec3 n);
/* The scalp's coverage at p (0 bare skin .. 1 dense hair): 1 above the
 * hairline, fading over the feather band in strands along the growth
 * direction (dir), so the edge is soft and irregular, never a hard line. */
float hair_vol_density(const HairVol *v, KlyVec3 p, KlyVec3 dir);
/* The scalp's own braids (cornrows, the roots of box braids, locs and
 * twists), knots, buns and puffs, appended to the cap (atlas strip UVs,
 * bound like it). */
void hair_scalp_extras(const CharBase *b, const HairVol *v, CharAttach *cap);
/* The growth direction (template) of each vertex of a hair cap (h) or of
 * facial hair (h NULL): zero where the atlas strip's tubes and knots are. */
void hair_strand_dirs(const CharBase *b, const KlyCharHair *h, const CharAttach *a, void *out_vec);
/* The sculpted hair's mass and free locks (char_sculpt.c) as a bound
 * attachment in the locks' material; false when the style has none. */
bool attach_hair_locks(const CharBase *b, const HairSculpt *sc, bool tips, CharAttach *out);
/* Facial hair's lock cards over its shell. */
bool attach_facial_locks(const CharBase *b, int facial, CharAttach *out);
/* Where facial hair of `kind` grows on the template (> 0 inside, about
 * metres from its edge); neck: on the neck. The region alone leaves the
 * lips in it. */
float char_beard_field(const CharRest *bd, KlyVec3 c, int kind, bool neck);
float char_beard_region(const CharRest *bd, KlyVec3 c, int kind, bool neck);
/* A beard's sculpted mass (char_beard.c) appended to out (template; col,
 * dir), each vertex's root on the skin (it binds there) in roots; NULL
 * when the kind has none. Its height over the skin at p (0: none). */
struct BeardMass;
struct BeardMass *beard_mass_build(const CharBase *b, int kind, CharPart *out, Vec3Vec *roots);
float beard_mass_height(const struct BeardMass *g, KlyVec3 p);
void beard_mass_free(struct BeardMass *g);
/* Colours a grey strand texture (RGBA8 sRGB, every mip; alpha kept) in the
 * hair's colour (sRGB): lighter strands lighter and warmer, darker ones
 * deeper and cooler, the steps in L*a*b* larger the darker the hair, so
 * strands read on black hair as on blond (a grey multiplier of dark hair
 * stays near black). */
void hair_colorize(uint8_t *px, size_t texels, KlyVec3 hair_srgb);

struct HairSculpt {
    CharPart mass;         /* the scalp's mass and the scalp's own forms (template; col, dir) */
    Vec3Vec mass_root;     /* each mass vertex's point on the scalp (it binds there) */
    SculptLockVec locks;   /* free locks on the head */
    SculptLockVec tips;    /* small ones (tips, lifted ends: "hair.tips", left out far away) */
    SculptLockVec hanging; /* long hair's hanging locks (the strand rig follows them) */
    SculptLockVec designed; /* the cut's designed locks (in the mass's field, meshed with it) */
    float fall_y;          /* where long hair leaves the scalp */
    /* the mass's field (strokes, the base layer's table in field_base):
     * kept after the build */
    HairField field;
    struct SculptBase *field_base;
    /* the scalp's rays (they depend on the base alone: the base's own,
     * CharBase.scalp) */
    const struct ScalpGrid *grid;
    const CharBase *grid_base;
};
void hair_sculpt_free(HairSculpt *s);
/* The sculpted hair of a style on the template, replacing out's (a
 * zeroed or earlier built one); false when it has none. */
bool hair_sculpt_build(const CharBase *b, const KlyCharHair *h, struct KlyJobSystem *jobs, HairSculpt *out);
/* The mass's field at p (template; < 0 inside), after a build. */
float hair_sculpt_field(const HairSculpt *s, KlyVec3 p);
/* The sculpted hair of a style on the template, shared: the base keeps
 * the last HAIR_SCULPT_KEPT made (by the values hair_sculpt_build reads:
 * the style and the hair's shape parameters; the template is the base's),
 * each the same bytes as building it. The caller holds it (never
 * changed) until it gives it back with hair_sculpt_release. */
#define HAIR_SCULPT_KEPT 8
struct SculptShared;
const HairSculpt *hair_sculpt_get(const CharBase *b, const KlyCharHair *h, struct KlyJobSystem *jobs, struct SculptShared **held);
void hair_sculpt_release(struct SculptShared *held);
/* A ponytail's guide (HAIR_PTS points, template), as the strand rig grows
 * it; false when it finds no root. */
bool hair_ponytail_guide(const CharRest *bd, const CharField *fd, const KlyCharHair *h, KlyVec3 *pts);
/* A ponytail's tail: HAIR_TAIL_LOCKS sculpted locks bundled round its
 * guide (radius R0 at its fullest), each ring's place along the guide
 * (gs, points 0 .. HAIR_PTS - 1); their first rings join the mass. */
#define HAIR_TAIL_LOCKS 6
void hair_tail_shapes(const KlyVec3 *guide, float R0, SculptLock *out, float (*gs)[SCULPT_PTS]);
float hair_tail_radius(const KlyCharHair *h);

/* Parts made at bake time from the pose. */
/* gaze: KlyCharEyes.gaze (0 level .. 1 lowered by CHAR_GAZE_DOWN) */
void parts_eyes(const CharPose *ps, float gaze, CharPartVec *out);
void parts_mouth(const CharPose *ps, CharPartVec *out);
void parts_glasses(const CharPose *ps, int style, CharPartVec *out);
void parts_hearing_aids(const CharPose *ps, int which, CharPartVec *out);
void parts_prosthesis(const CharPose *ps, int limb, int cut, CharPartVec *out);
void parts_genital(const CharPose *ps, int variant, float size, CharPartVec *out);

/* Textures (char_skin.c, char_cloth.c; painted by char_paint.c). */
typedef struct CharTexel {
    KlyVec3 p;       /* template position */
    uint8_t part, chart, island;
    uint16_t flags;
    bool set;
} CharTexel;
CharTexel *skin_gbuffer(const CharBase *b, uint32_t size);

/* A painted texel: linear colour and alpha, height above the surface
 * (metres: the normal map's source), roughness and ambient occlusion. */
typedef struct PaintTexel {
    KlyVec3 col;
    float a, h, rough, ao;
} PaintTexel;
/* Paints texel (x, y) (t holds the defaults); false: not on anything. */
typedef bool (*PaintFn)(const void *ctx, uint32_t x, uint32_t y, PaintTexel *t);
typedef struct CharPainter {
    uint32_t w, h;
    PaintFn fn;
    const void *ctx;
    KlyVec3 background;
    float rough_default;
    /* metres per texel: texel (x, y) is G-buffer texel (x, y) * stride
     * (atlas textures), or `step` everywhere (g NULL) */
    const CharTexel *g;
    uint32_t gsize, stride;
    float step;
    float rough_max; /* ORM green = roughness / rough_max (the material's roughness) */
    int dilate;      /* texels grown across chart borders */
    bool alpha;      /* alpha is coverage (mips keep it at the 0.5 cut-off); else opaque */
    bool maps;       /* also the normal and ORM maps */
    float relief;    /* the heights' slopes scaled (stylized relief); 0 = 1 */
} CharPainter;
/* A painted texture: RGBA8 levels, largest first (normal and orm empty
 * without maps). */
typedef struct CharMaps {
    KlyCharBytes albedo, normal, orm;
    uint32_t w, h, mips;
} CharMaps;
void char_paint(const CharPainter *p, KlyJobSystem *jobs, CharMaps *out);
void char_maps_free(CharMaps *m);
/* The template size of G-buffer texel (gx, gy) (metres). */
float paint_texel_size(const CharTexel *g, uint32_t gsize, uint32_t gx, uint32_t gy);
/* Soft posterised fbm (brush dabs), [-1, 1]. */
float paint_dabs(KlyVec3 p, uint32_t seed, int levels);
/* Smooth fields (the painterly variation) evaluated on a coarse grid of
 * an atlas image (every step texels, at the template positions there)
 * and interpolated within each chart: a few noise evaluations per many
 * texels instead of per texel. */
#define PAINT_COARSE_VALUES 2
typedef void (*PaintCoarseFn)(const void *ctx, KlyVec3 p, float *out);
typedef struct PaintCoarse {
    uint32_t cw, ch, step;
    float *v;
    uint8_t *chart;
} PaintCoarse;
void paint_coarse_build(PaintCoarse *pc, const CharTexel *g, uint32_t gsize, uint32_t gstride, uint32_t w, uint32_t h, uint32_t step,
                        PaintCoarseFn fn, const void *ctx, KlyJobSystem *jobs);
void paint_coarse_free(PaintCoarse *pc);
/* False where no coarse sample on the texel's chart is near (evaluate the
 * fields there directly). */
bool paint_coarse_sample(const PaintCoarse *pc, uint32_t x, uint32_t y, uint8_t chart, float *out);
/* The same, false too where any of the four coarse samples is off the
 * texel's chart (whole): where two charts meet on the body, both sides
 * then evaluate the fields themselves and agree. */
bool paint_coarse_sample_ex(const PaintCoarse *pc, uint32_t x, uint32_t y, uint8_t chart, bool whole, float *out);

/* Skin: colour (painterly, warm and cool zones, every skin feature), a
 * normal map (pores, creases, lip lines, nails) and ORM (oilier lips,
 * nose and eyes). Roughness is relative to CHAR_SKIN_ROUGH. */
#define CHAR_SKIN_ROUGH 0.7f
#define CHAR_EYE_ROUGH 0.3f
#define CHAR_CLOTH_ROUGH 1.0f
/* worn_hair: a wear item's hair over the scalp (painted all in the hair's
 * colour, so what shows between its cards reads as hair) */
void skin_texture(const CharBase *b, const CharTexel *g, uint32_t size, const KlyCharacter *c, bool nudity, bool chest,
                  bool worn_hair, KlyJobSystem *jobs, CharMaps *out);
/* Eyes: iris and sclera, a cornea bulge in the normal map (its highlight
 * and the iris's depth) and roughness. */
void eye_texture(const KlyCharEyes *e, KlyJobSystem *jobs, CharMaps *out);
/* The clothes' texture: every garment of c painted on the atlas (each on
 * the template where it covers the body, the outer layer where two do;
 * the skirt's and the coat's flares in free strips of the atlas,
 * CHAR_UV_FLARE), fabric detail as a multiplier of the garment's colour,
 * seams and hems painted, with normal and ORM maps. */
void cloth_texture(const CharBase *b, const CharTexel *g, uint32_t gsize, uint32_t size, const KlyCharacter *c, const bool *wear,
                   KlyJobSystem *jobs,
                   CharMaps *out);
/* The hair's texture (shells: the scalp and facial hair on the atlas;
 * tubes and the bun in a free strip, CHAR_UV_STRANDS): strands as a
 * multiplier of the hair colour; alpha is the fringe's coverage. */
void hair_atlas_texture(const CharBase *b, const CharTexel *g, uint32_t gsize, uint32_t size, const KlyCharacter *c,
                        KlyJobSystem *jobs, CharMaps *out);
/* Free rectangles of the atlas (u0, v0, u1, v1). */
extern const float CHAR_UV_FLARE[2][4]; /* the skirt's, the coat's */
extern const float CHAR_UV_STRANDS[4];
/* the shoe's upper (u: 0 along its top's middle, 1 at the welt; v: heel
 * to toe, both sides mapped onto the same texels) and its sole */
extern const float CHAR_UV_SHOE[2][4];
/* A garment's fabric (its own, or its kind's default). */
KlyCharFabric char_garment_fabric(const KlyCharGarment *g);
KlyVec3 char_srgb_to_linear3(KlyVec3 s);
KlyVec3 char_linear_to_srgb3(KlyVec3 c);

#endif
