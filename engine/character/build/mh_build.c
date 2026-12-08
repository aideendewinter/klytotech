/* The MakeHuman base compiled into a KCB2 base: the mesh and its
 * numbering, the repose, our skeleton and landmarks, skin weights, and
 * the macro, breast and slider targets.
 *
 * Every target is read in MakeHuman's own vertex numbering, re-posed with
 * the mesh (the joints' turns about their heads, applied to the morphed
 * body), and only then reduced to joint, landmark and vertex
 * deltas, so the skeleton and the surface move together. */
#include "mh_build.h"
#include "kly/fs.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Bump on any change to the importer's output. */
#define MH_IMPORTER_VERSION 16u
/* Our rest pose (the procedural body's, which the clips, the creator's
 * poses and the retargeting assume), radians: the arms 45 degrees below
 * horizontal; the forearm all but continuing the upper arm (bent 5.4
 * degrees forward at the elbow); each finger's middle and end joints bent
 * 6.8 degrees; the thighs straight down seen from the front, the shins
 * 0.7 degrees out, the feet flat. */
#define ARM_REST_ANGLE 0.785398163f
#define ELBOW_REST_BEND (5.4f * KLY_DEG2RAD)
#define FINGER_REST_BEND (6.8f * KLY_DEG2RAD)
#define SHIN_REST_SPLAY (0.7f * KLY_DEG2RAD)
/* MakeHuman's base mesh is no body a character gets: the default
 * character is it plus its macro mix, which draws the knees and ankles in
 * (the thigh 0.57 degrees, the shin 3.9 degrees, measured on the default
 * character). The rest above is the default character's, so the base's
 * legs are set out by that much. */
#define THIGH_MACRO_IN (0.57f * KLY_DEG2RAD)
#define SHIN_MACRO_IN (3.9f * KLY_DEG2RAD)

const MhJointDef mh_joint_defs[] = {
#define TJ(j) MH_TAIL_JOINT, j, NULL, 0
#define TC(c) MH_TAIL_CUBES, 0, c, 0
#define TV(v) MH_TAIL_VERTEX, 0, NULL, v
#define TE MH_TAIL_EYE, 0, NULL, 0
#define MHJ(j, head, tail) { j, head, tail },
#include "mh_joints.inc"
#undef MHJ
#undef TJ
#undef TC
#undef TV
#undef TE
};
const uint32_t mh_joint_def_count = sizeof mh_joint_defs / sizeof mh_joint_defs[0];

typedef struct LmDef {
    int8_t l;
    const char *cube;
    uint32_t n;
    const uint32_t *v;
} LmDef;

static const LmDef g_landmarks[] = {
#define LMV(l, ...) { l, NULL, sizeof((const uint32_t[]){ __VA_ARGS__ }) / sizeof(uint32_t), (const uint32_t[]){ __VA_ARGS__ } },
#define LMC(l, c) { l, c, 0, NULL },
#include "mh_landmarks.inc"
#undef LMV
#undef LMC
};

/* Landmark pairs: the left one listed, the right mirrored from it. */
static const int8_t g_lm_pairs[][2] = {
    { L_MOUTH_L, L_MOUTH_R }, { L_EAR_L, L_EAR_R },           { L_NIPPLE_L, L_NIPPLE_R }, { L_HEEL_L, L_HEEL_R },
    { L_TOETIP_L, L_TOETIP_R }, { L_FINGERTIP_L, L_FINGERTIP_R }, { L_JAW_L, L_JAW_R },
};

typedef struct SliderRow {
    int16_t sp;
    int8_t side;
    const char *path;
    float factor;
} SliderRow;

static const SliderRow g_sliders[] = {
#define MHS(sp, side, path, f) { sp, side, path, f },
#include "mh_sliders.inc"
#undef MHS
};

static const char *const g_gender[2] = { "female", "male" };
static const char *const g_age[4] = { "baby", "child", "young", "old" };
static const char *const g_level[3] = { "min", "average", "max" };
static const char *const g_level_short[3] = { "min", "avg", "max" };

uint32_t mh_slider_count(void) { return (uint32_t)(sizeof g_sliders / sizeof g_sliders[0]); }
void mh_slider_row(uint32_t i, int *sp, int *side, const char **path, float *factor) {
    *sp = g_sliders[i].sp, *side = g_sliders[i].side, *path = g_sliders[i].path, *factor = g_sliders[i].factor;
}

const char *mh_gender_name(int g) { return g >= 0 && g < 2 ? g_gender[g] : "?"; }
const char *mh_age_name(int a) { return a >= 0 && a < 4 ? g_age[a] : "?"; }
const char *mh_level_name(int l) { return l >= 0 && l < 3 ? g_level[l] : "?"; }

static inline KlyVec3 mx(KlyVec3 v) { return kly_v3(-v.x, v.y, v.z); }

typedef struct Ctx {
    KlyStrBuf data;   /* makehuman/data */
    MhObj *obj;
    uint32_t no;      /* original vertices */
    int32_t *map;
    uint32_t nv, nh, nvh;
    uint32_t *new_to_orig;
    uint32_t *omirror;
    KlyVec3 *pos;     /* original vertices, re-posed */
    float *ow;        /* per original vertex, J_COUNT each: MakeHuman's weights on our joints */
    int8_t *cubej;    /* per original vertex: the joint its joint cube turns with rigidly (-1: none) */
    /* the repose: each joint's own turn about its head (original place),
     * and composed with its parents' as x -> rq x + rt */
    KlyQuat own[J_COUNT], rq[J_COUNT];
    KlyVec3 pivot[J_COUNT], rt[J_COUNT];
    bool turned[J_COUNT]; /* it or a parent turns */
    float arm_angle;  /* the upper arm's angle below horizontal before the repose */
    U32Vec jset[J_COUNT], tset[J_COUNT];
    uint32_t tvert[J_COUNT];
    U32Vec lset[L_COUNT];
    U32Vec eye;       /* the left eyeball's helper vertices */
    double eye_r;
    uint64_t hash;
    CharBase *b;
    double *acc;      /* a target being summed (original numbering, xyz) */
    KlyVec3 *dense;
    char *err;
    size_t errn;
} Ctx;

#define FAIL(...)                                          \
    do {                                                   \
        if (c->err) snprintf(c->err, c->errn, __VA_ARGS__); \
        return false;                                      \
    } while (0)

static char *read_file(Ctx *c, const char *rel, size_t *size) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, kly_sb_cstr(&c->data), rel);
    char *d = kly_fs_read(kly_sb_cstr(&p), size);
    kly_sb_free(&p);
    if (d) c->hash = kly_hash_bytes(d, *size, c->hash);
    return d;
}

static bool read_json(Ctx *c, const char *rel, MhJson *out) {
    size_t n = 0;
    char *d = read_file(c, rel, &n);
    if (!d) FAIL("cannot read %s", rel);
    bool ok = mh_json_parse(d, n, out);
    kly_free(d);
    if (!ok) FAIL("%s: invalid JSON", rel);
    return true;
}

/* ---- vertex sets ---- */

/* The vertices of joint cube "joint-<name>" appended to s. */
static bool cube_verts(Ctx *c, const char *name, size_t len, U32Vec *s) {
    char g[80];
    if (len + 7 > sizeof g) FAIL("joint cube name too long");
    memcpy(g, "joint-", 6);
    memcpy(g + 6, name, len);
    g[6 + len] = 0;
    int32_t gi = mh_obj_group(c->obj, g);
    if (gi < 0) FAIL("base.obj has no group %s", g);
    uint32_t n0 = s->len;
    for (uint32_t v = 0; v < c->no; ++v)
        if (c->obj->vgroup[v] == gi) kly_vec_push(s, v);
    if (s->len == n0) FAIL("joint cube %s is empty", g);
    return true;
}

/* '|'-separated cube names; right: their "r-" twins for "l-" names. */
static bool cubes_verts(Ctx *c, const char *list, bool right, U32Vec *s) {
    const char *p = list;
    while (*p) {
        const char *e = strchr(p, '|');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        char buf[64];
        if (n == 0 || n >= sizeof buf) FAIL("bad joint cube list %s", list);
        memcpy(buf, p, n);
        buf[n] = 0;
        if (right) {
            if (buf[0] != 'l' || buf[1] != '-') FAIL("joint cube %s has no side", buf);
            buf[0] = 'r';
        }
        if (!cube_verts(c, buf, n, s)) return false;
        p += n;
        if (*p == '|') p++;
    }
    return true;
}

static KlyVec3 set_mean(const U32Vec *s, const KlyVec3 *p) {
    double a[3] = { 0, 0, 0 };
    for (uint32_t i = 0; i < s->len; ++i) {
        KlyVec3 v = p[s->data[i]];
        a[0] += v.x, a[1] += v.y, a[2] += v.z;
    }
    double n = s->len ? (double)s->len : 1.0;
    return kly_v3((float)(a[0] / n), (float)(a[1] / n), (float)(a[2] / n));
}

/* ---- mirror map (original numbering) ---- */

static const KlyVec3 *g_sort_pos;
static int cmp_pos(const void *pa, const void *pb) {
    uint32_t a = *(const uint32_t *)pa, b = *(const uint32_t *)pb;
    KlyVec3 u = g_sort_pos[a], v = g_sort_pos[b];
    if (u.x != v.x) return u.x < v.x ? -1 : 1;
    if (u.y != v.y) return u.y < v.y ? -1 : 1;
    if (u.z != v.z) return u.z < v.z ? -1 : 1;
    return a < b ? -1 : a > b;
}

static void build_mirror(const KlyVec3 *p, uint32_t n, uint32_t *out) {
    uint32_t *ord = kly_alloc(sizeof(uint32_t) * (n ? n : 1));
    for (uint32_t i = 0; i < n; ++i) ord[i] = i;
    g_sort_pos = p;
    qsort(ord, n, sizeof(uint32_t), cmp_pos);
    for (uint32_t i = 0; i < n; ++i) {
        KlyVec3 q = mx(p[i]);
        uint32_t lo = 0, hi = n;
        while (lo < hi) {
            uint32_t m = (lo + hi) / 2;
            KlyVec3 v = p[ord[m]];
            bool less = v.x != q.x ? v.x < q.x : v.y != q.y ? v.y < q.y : v.z < q.z;
            if (less) lo = m + 1;
            else hi = m;
        }
        out[i] = UINT32_MAX;
        if (lo < n) {
            KlyVec3 v = p[ord[lo]];
            if (v.x == q.x && v.y == q.y && v.z == q.z) out[i] = ord[lo];
        }
    }
    kly_free(ord);
}

/* ---- skeleton and weights ---- */

typedef struct Bone {
    int joint, group;
} Bone;

/* MakeHuman's weights (.mhw) onto J_* (W), G_* (per body vertex) and, per
 * original vertex, onto J_* for the repose (c->ow). */
static bool read_weights(Ctx *c, float *W, float *G) {
    MhJson skel = { 0 }, mw = { 0 };
    if (!read_json(c, "rigs/default.mhskel", &skel)) return false;
    if (!read_json(c, "rigs/default_weights.mhw", &mw)) {
        mh_json_free(&skel);
        return false;
    }
    bool ok = false;
    const MhJson *bones = mh_json_get(&skel, "bones"), *weights = mh_json_get(&mw, "weights");
    if (!bones || bones->kind != MJ_OBJ || !weights || weights->kind != MJ_OBJ) {
        snprintf(c->err, c->errn, "rigs: no bones or weights");
        goto done;
    }
    for (uint32_t i = 0; i < bones->n; ++i) {
        int j, g;
        if (!mh_bone_map(bones->keys[i], &j, &g)) {
            snprintf(c->err, c->errn, "rigs: bone %s has no joint (mh_bones.inc)", bones->keys[i]);
            goto done;
        }
    }
    for (uint32_t i = 0; i < weights->n; ++i) {
        const char *name = weights->keys[i];
        Bone bn;
        if (!mh_json_get(bones, name) || !mh_bone_map(name, &bn.joint, &bn.group)) {
            snprintf(c->err, c->errn, "weights: unknown bone %s", name);
            goto done;
        }
        const MhJson *l = &weights->items[i];
        if (l->kind != MJ_ARR) goto bad;
        for (uint32_t k = 0; k < l->n; ++k) {
            const MhJson *pr = &l->items[k];
            double iv, wv;
            if (pr->kind != MJ_ARR || pr->n != 2 || pr->items[0].kind != MJ_NUM || pr->items[1].kind != MJ_NUM) goto bad;
            if (!mh_num_scaled(pr->items[0].num, 0, &iv) || !mh_num_scaled(pr->items[1].num, 0, &wv)) goto bad;
            if (iv < 0 || iv >= (double)c->no || iv != (double)(uint32_t)iv || !(wv >= 0 && wv <= 1.001)) goto bad;
            uint32_t ov = (uint32_t)iv;
            float w = (float)wv;
            if (c->map[ov] >= 0) {
                uint32_t nvx = (uint32_t)c->map[ov];
                W[(size_t)nvx * J_COUNT + bn.joint] += w;
                if (nvx < c->nv) G[(size_t)nvx * G_COUNT + bn.group] += w;
            }
            c->ow[(size_t)ov * J_COUNT + bn.joint] += w;
        }
        continue;
    bad:
        snprintf(c->err, c->errn, "weights: bad entry for bone %s", name);
        goto done;
    }
    ok = true;
done:
    mh_json_free(&skel);
    mh_json_free(&mw);
    return ok;
}

/* ---- the repose ---- */

/* The joints' cubes, tail cubes and tail vertices (original numbering). */
static bool joint_sets(Ctx *c) {
    bool have[J_COUNT] = { false };
    for (uint32_t i = 0; i < mh_joint_def_count; ++i) {
        const MhJointDef *d = &mh_joint_defs[i];
        int r = char_joint_mirror(d->j);
        for (int side = 0; side < (r != d->j ? 2 : 1); ++side) {
            int j = side ? r : d->j;
            if (d->head[0] && !cubes_verts(c, d->head, side == 1, &c->jset[j])) return false;
            if (d->tail_kind == MH_TAIL_CUBES && !cubes_verts(c, d->tail_cubes, side == 1, &c->tset[j])) return false;
            c->tvert[j] = UINT32_MAX;
            if (d->tail_kind == MH_TAIL_VERTEX) {
                uint32_t v = d->tail_vertex;
                if (v >= c->no || (side && c->omirror[v] == UINT32_MAX)) FAIL("joint tail vertex %u out of range", v);
                c->tvert[j] = side ? c->omirror[v] : v;
            }
            have[j] = true;
        }
    }
    for (int j = 0; j < J_TWIST_FIRST; ++j)
        if (!have[j]) FAIL("joint %s has no definition (mh_joints.inc)", char_joint_names[j]);
    return true;
}

/* A joint's head and tail at MakeHuman's own pose. */
static KlyVec3 orig_head(const Ctx *c, int j) { return set_mean(&c->jset[j], c->obj->pos); }
static KlyVec3 orig_tail(const Ctx *c, int j) {
    for (uint32_t i = 0; i < mh_joint_def_count; ++i) {
        const MhJointDef *d = &mh_joint_defs[i];
        if (d->j != j) continue;
        if (d->tail_kind == MH_TAIL_JOINT) return orig_head(c, d->tail_joint);
        if (d->tail_kind == MH_TAIL_CUBES) return set_mean(&c->tset[j], c->obj->pos);
        if (d->tail_kind == MH_TAIL_VERTEX) return c->obj->pos[c->tvert[j]];
    }
    return orig_head(c, j);
}

/* The turn about `pivot` that brings the bend between directions a and b
 * (about their common hinge) down to `rest` (none if it is already less). */
static KlyQuat unbend(KlyVec3 a, KlyVec3 b, float rest) {
    KlyVec3 x = kly_v3_cross(kly_v3_norm(a), kly_v3_norm(b));
    float bend = cm_atan2(kly_v3_len(x), kly_v3_dot(kly_v3_norm(a), kly_v3_norm(b)));
    if (bend <= rest || kly_v3_len(x) < 1e-6f) return kly_quat_identity();
    return cm_quat_axis_angle(kly_v3_norm(x), rest - bend);
}

/* x-mirrored rotation (the right side's of a left one). */
static KlyQuat qmx(KlyQuat q) { return (KlyQuat){ q.x, -q.y, -q.z, q.w }; }

/* MakeHuman's pose turned to ours as linear blend skinning turns it: each
 * joint turns about its head after its parents (x -> rq x + rt), a vertex
 * moves by its weights' blend of its joints' turns, a joint cube rigidly
 * with its own joint. A rest position: dp NULL. A target's delta: dp the
 * joints' head deltas, so its limbs turn about its moved joints. */
static KlyVec3 repose(const Ctx *c, uint32_t ov, KlyVec3 v, const KlyVec3 *dt) {
    if (c->cubej[ov] >= 0) {
        int j = c->cubej[ov];
        return c->turned[j] ? kly_v3_add(kly_quat_rotate(c->rq[j], v), dt ? dt[j] : c->rt[j]) : v;
    }
    const float *w = &c->ow[(size_t)ov * J_COUNT];
    float sum = 0;
    for (int j = 0; j < J_COUNT; ++j) sum += w[j];
    float k = sum > 1.0f ? 1.0f / sum : 1.0f;
    KlyVec3 out = v;
    for (int j = 0; j < J_COUNT; ++j) {
        if (!(w[j] > 0) || !c->turned[j]) continue;
        KlyVec3 r = kly_v3_add(kly_quat_rotate(c->rq[j], v), dt ? dt[j] : c->rt[j]);
        out = kly_v3_add(out, kly_v3_scale(kly_v3_sub(r, v), w[j] * k));
    }
    return out;
}

/* The composed turns' translations for a target moving the joints' heads
 * by dp (each own turn about its moved head). */
static void repose_deltas(const Ctx *c, const KlyVec3 *dp, KlyVec3 *dt) {
    for (int j = 0; j < J_COUNT; ++j) {
        int p = char_joint_parent[j];
        KlyVec3 own = kly_v3_sub(dp[j], kly_quat_rotate(c->own[j], dp[j]));
        dt[j] = p >= 0 ? kly_v3_add(kly_quat_rotate(c->rq[p], own), dt[p]) : own;
    }
}

static bool setup_repose(Ctx *c) {
    if (!joint_sets(c)) return false;
    for (int j = 0; j < J_COUNT; ++j) {
        c->own[j] = kly_quat_identity();
        c->pivot[j] = j < J_TWIST_FIRST ? orig_head(c, j) : kly_v3(0, 0, 0);
        if (char_joint_parent[j] >= j) FAIL("joint %s comes before its parent", char_joint_names[j]);
    }
    for (int j = J_TWIST_FIRST; j < J_COUNT; ++j) c->pivot[j] = c->pivot[char_joint_parent[j]];
    /* the arm lowered to 45 degrees about the shoulder */
    KlyVec3 s = c->pivot[J_ARM_L], e = c->pivot[J_FOREARM_L], h = c->pivot[J_HAND_L];
    float ang = cm_atan2(s.y - e.y, e.x - s.x);
    c->arm_angle = ang;
    c->own[J_ARM_L] = cm_quat_axis_angle(kly_v3(0, 0, 1), ang - ARM_REST_ANGLE);
    /* the elbow straightened (in the plane it bends in) */
    c->own[J_FOREARM_L] = unbend(kly_v3_sub(e, s), kly_v3_sub(h, e), ELBOW_REST_BEND);
    /* the fingers' middle and end joints */
    for (int f = 0; f < 4; ++f) {
        int j1 = J_INDEX1_L + 3 * f;
        for (int k = 1; k < 3; ++k) {
            int j = j1 + k;
            KlyVec3 next = k < 2 ? c->pivot[j + 1] : orig_tail(c, j);
            c->own[j] = unbend(kly_v3_sub(c->pivot[j], c->pivot[j - 1]), kly_v3_sub(next, c->pivot[j]), FINGER_REST_BEND);
        }
    }
    /* the thigh straight down seen from the front, the shin a little out,
     * the foot turned back level */
    KlyVec3 hp = c->pivot[J_UPLEG_L], kn = c->pivot[J_LEG_L], an = c->pivot[J_FOOT_L];
    float thigh = cm_atan2(kn.x - hp.x, hp.y - kn.y), shin = cm_atan2(an.x - kn.x, kn.y - an.y);
    float thigh_turn = THIGH_MACRO_IN - thigh, shin_turn = SHIN_REST_SPLAY + SHIN_MACRO_IN - (shin + thigh_turn);
    c->own[J_UPLEG_L] = cm_quat_axis_angle(kly_v3(0, 0, 1), thigh_turn);
    c->own[J_LEG_L] = cm_quat_axis_angle(kly_v3(0, 0, 1), shin_turn);
    c->own[J_FOOT_L] = cm_quat_axis_angle(kly_v3(0, 0, 1), -(thigh_turn + shin_turn));
    /* the right side mirrors the left */
    for (int j = 0; j < J_TWIST_FIRST; ++j) {
        int m = char_joint_mirror(j);
        if (m != j && j >= J_SHOULDER_L && j < J_SHOULDER_R) c->own[m] = qmx(c->own[j]);
        if (m != j && j >= J_UPLEG_L && j < J_UPLEG_R) c->own[m] = qmx(c->own[j]);
    }
    for (int j = 0; j < J_COUNT; ++j) {
        int p = char_joint_parent[j];
        bool mine = fabsf(c->own[j].w) < 1.0f;
        KlyVec3 own_t = kly_v3_sub(c->pivot[j], kly_quat_rotate(c->own[j], c->pivot[j]));
        if (p < 0) {
            c->rq[j] = c->own[j], c->rt[j] = own_t, c->turned[j] = mine;
            continue;
        }
        c->rq[j] = kly_quat_norm(kly_quat_mul(c->rq[p], c->own[j]));
        c->rt[j] = kly_v3_add(kly_quat_rotate(c->rq[p], own_t), c->rt[p]);
        c->turned[j] = mine || c->turned[p];
    }
    /* joint cubes turn rigidly with their joint (heads first, then tails) */
    for (uint32_t v = 0; v < c->no; ++v) c->cubej[v] = -1;
    for (int pass = 0; pass < 2; ++pass)
        for (int j = 0; j < J_TWIST_FIRST; ++j) {
            const U32Vec *set = pass ? &c->tset[j] : &c->jset[j];
            for (uint32_t i = 0; i < set->len; ++i)
                if (c->cubej[set->data[i]] < 0) c->cubej[set->data[i]] = (int8_t)j;
        }
    for (uint32_t v = 0; v < c->no; ++v) c->pos[v] = repose(c, v, c->obj->pos[v], NULL);
    /* exact mirror symmetry: the left side copied */
    for (uint32_t v = 0; v < c->no; ++v) {
        uint32_t m = c->omirror[v];
        if (m == UINT32_MAX) continue;
        if (m == v) c->pos[v].x = 0;
        else if (c->obj->pos[v].x > 0) c->pos[m] = mx(c->pos[v]);
    }
    /* back on the ground: the repose moves the feet (the shins turned,
     * the feet levelled), so the body's lowest vertex (a heel's or a toe
     * tip's: the soles) goes back to y = 0, as MakeHuman grounds it and
     * the bake grounds a body (char_bake.c) */
    float low = 1e30f;
    for (uint32_t v = 0; v < c->no; ++v)
        if (c->map[v] >= 0 && c->map[v] < (int32_t)c->nv) low = fminf(low, c->pos[v].y);
    if (low < 1e30f)
        for (uint32_t v = 0; v < c->no; ++v) c->pos[v].y -= low;
    return true;
}

/* ---- skeleton ---- */

static void twist_joints(KlyVec3 *J, KlyVec3 *T) {
    J[J_ARM_TWIST_L] = J[J_ARM_L], T[J_ARM_TWIST_L] = kly_v3_lerp(J[J_ARM_L], J[J_FOREARM_L], 0.5f);
    J[J_FOREARM_TWIST_L] = J[J_FOREARM_L], T[J_FOREARM_TWIST_L] = J[J_HAND_L];
    J[J_ELBOW_TWIST_L] = J[J_FOREARM_L], T[J_ELBOW_TWIST_L] = kly_v3_lerp(J[J_FOREARM_L], J[J_HAND_L], 0.5f);
    J[J_UPLEG_TWIST_L] = J[J_UPLEG_L], T[J_UPLEG_TWIST_L] = kly_v3_lerp(J[J_UPLEG_L], J[J_LEG_L], 0.5f);
    static const int8_t tw[4][2] = { { J_ARM_TWIST_L, J_ARM_TWIST_R },
                                     { J_FOREARM_TWIST_L, J_FOREARM_TWIST_R },
                                     { J_ELBOW_TWIST_L, J_ELBOW_TWIST_R },
                                     { J_UPLEG_TWIST_L, J_UPLEG_TWIST_R } };
    for (int k = 0; k < 4; ++k) J[tw[k][1]] = mx(J[tw[k][0]]), T[tw[k][1]] = mx(T[tw[k][0]]);
}

static bool build_skeleton(Ctx *c) {
    CharBase *b = c->b;
    /* the left eyeball */
    int32_t eg = mh_obj_group(c->obj, "helper-l-eye");
    if (eg < 0) FAIL("base.obj has no helper-l-eye");
    for (uint32_t v = 0; v < c->no; ++v)
        if (c->obj->vgroup[v] == eg) kly_vec_push(&c->eye, v);
    /* heads (the left side's, mirrored onto the right exactly) */
    for (int j = 0; j < J_TWIST_FIRST; ++j) {
        int m = char_joint_mirror(j);
        if (m != j && c->pos[c->jset[j].data[0]].x < 0) continue;
        b->j0[j] = c->jset[j].len ? set_mean(&c->jset[j], c->pos) : kly_v3(0, 0, 0);
        if (m != j) b->j0[m] = mx(b->j0[j]);
        else b->j0[j].x = 0;
    }
    double r = 0;
    KlyVec3 ec = b->j0[J_EYE_L];
    for (uint32_t i = 0; i < c->eye.len; ++i) r += kly_v3_len(kly_v3_sub(c->pos[c->eye.data[i]], ec));
    c->eye_r = c->eye.len ? r / c->eye.len : 0;
    b->eye_r0 = (float)c->eye_r;
    for (uint32_t i = 0; i < mh_joint_def_count; ++i) {
        const MhJointDef *d = &mh_joint_defs[i];
        int j = d->j, m = char_joint_mirror(j);
        KlyVec3 t = kly_v3(0, 0, 0);
        switch (d->tail_kind) {
        case MH_TAIL_JOINT: t = b->j0[d->tail_joint]; break;
        case MH_TAIL_CUBES: t = set_mean(&c->tset[j], c->pos); break;
        case MH_TAIL_VERTEX: t = c->pos[c->tvert[j]]; break;
        case MH_TAIL_EYE: t = kly_v3_add(b->j0[j], kly_v3(0, 0, b->eye_r0)); break;
        }
        b->jt0[j] = t;
        if (m != j) b->jt0[m] = mx(t);
        else b->jt0[j].x = 0;
    }
    twist_joints(b->j0, b->jt0);
    /* landmarks */
    for (size_t i = 0; i < sizeof g_landmarks / sizeof g_landmarks[0]; ++i) {
        const LmDef *d = &g_landmarks[i];
        int pair = -1;
        for (size_t k = 0; k < sizeof g_lm_pairs / sizeof g_lm_pairs[0]; ++k)
            if (g_lm_pairs[k][0] == d->l) pair = g_lm_pairs[k][1];
        for (int side = 0; side < (pair >= 0 ? 2 : 1); ++side) {
            U32Vec *s = &c->lset[side ? pair : d->l];
            if (d->cube) {
                if (!cubes_verts(c, d->cube, side == 1, s)) return false;
                continue;
            }
            for (uint32_t k = 0; k < d->n; ++k) {
                uint32_t v = d->v[k];
                if (v >= c->no || (side && c->omirror[v] == UINT32_MAX)) FAIL("landmark vertex %u has no mirror", v);
                kly_vec_push(s, side ? c->omirror[v] : v);
            }
        }
    }
    for (int l = 0; l < L_COUNT; ++l)
        if (!c->lset[l].len) FAIL("landmark %d has no definition (mh_landmarks.inc)", l);
    for (int l = 0; l < L_COUNT; ++l) b->l0[l] = set_mean(&c->lset[l], c->pos);
    for (size_t k = 0; k < sizeof g_lm_pairs / sizeof g_lm_pairs[0]; ++k)
        b->l0[g_lm_pairs[k][1]] = mx(b->l0[g_lm_pairs[k][0]]);
    return true;
}

/* ---- mesh: faces, groups, UVs ---- */

static bool build_mesh(Ctx *c, const float *G) {
    CharBase *b = c->b;
    const MhObj *o = c->obj;
    int32_t body = mh_obj_group(o, "body");
    U32Vec quads = { 0 }, vts = { 0 };
    for (uint32_t f = 0; f < mh_obj_face_count(o); ++f) {
        if (o->fgroup.data[f] != body) continue;
        uint32_t s = o->fstart.data[f];
        if (o->fstart.data[f + 1] - s != 4) {
            kly_vec_free(&quads);
            kly_vec_free(&vts);
            FAIL("base.obj: body face %u is not a quad", f);
        }
        for (int k = 0; k < 4; ++k) {
            kly_vec_push(&quads, (uint32_t)c->map[o->fv.data[s + k]]);
            kly_vec_push(&vts, o->fvt.data[s + k]);
        }
    }
    b->nf = quads.len / 4;
    b->quads = quads.data;
    /* counter-clockwise from outside: the enclosed volume is positive */
    double vol = 0;
    for (uint32_t f = 0; f < b->nf; ++f) {
        const uint32_t *q = &b->quads[4 * f];
        for (int t = 0; t < 2; ++t) {
            KlyVec3 p = b->v0[q[0]], u = b->v0[q[1 + t]], w = b->v0[q[2 + t]];
            vol += (double)p.x * ((double)u.y * w.z - (double)u.z * w.y) - (double)p.y * ((double)u.x * w.z - (double)u.z * w.x) +
                   (double)p.z * ((double)u.x * w.y - (double)u.y * w.x);
        }
    }
    if (vol < 0)
        for (uint32_t f = 0; f < b->nf; ++f) {
            uint32_t *q = &b->quads[4 * f], *t = &vts.data[4 * f], x;
            x = q[1], q[1] = q[3], q[3] = x;
            x = t[1], t[1] = t[3], t[3] = x;
        }
    /* groups: the joint group that most of the face's weight belongs to */
    b->ftag = kly_calloc(b->nf, sizeof(FaceTag));
    for (uint32_t f = 0; f < b->nf; ++f) {
        float s[G_COUNT] = { 0 };
        float cx = 0;
        for (int k = 0; k < 4; ++k) {
            uint32_t v = b->quads[4 * f + k];
            for (int g = 0; g < G_COUNT; ++g) s[g] += G[(size_t)v * G_COUNT + g];
            cx += b->v0[v].x;
        }
        int best = G_TORSO;
        for (int g = 0; g < G_COUNT; ++g)
            if (s[g] > s[best]) best = g;
        b->ftag[f].part = (uint8_t)best;
        b->ftag[f].flags = cx < 0 ? FL_SIDE_R : 0;
    }
    /* render vertices: one per (vertex, texture vertex) pair, in order of
     * first use */
    int32_t *head = kly_alloc(sizeof(int32_t) * b->nv);
    for (uint32_t v = 0; v < b->nv; ++v) head[v] = -1;
    KlyVec(int32_t) next = { 0 };
    U32Vec rvt = { 0 }, rgeo = { 0 };
    b->corner_r = kly_alloc(sizeof(uint32_t) * 4 * b->nf);
    bool ok = true;
    for (uint32_t i = 0; i < 4 * b->nf; ++i) {
        uint32_t v = b->quads[i], t = vts.data[i];
        if (t == UINT32_MAX || t >= o->nvt) {
            ok = false;
            break;
        }
        int32_t r = head[v];
        while (r >= 0 && rvt.data[r] != t) r = next.data[r];
        if (r < 0) {
            r = (int32_t)rvt.len;
            kly_vec_push(&rvt, t);
            kly_vec_push(&rgeo, v);
            kly_vec_push(&next, head[v]);
            head[v] = r;
        }
        b->corner_r[i] = (uint32_t)r;
    }
    kly_free(head);
    kly_vec_free(&next);
    kly_vec_free(&vts);
    b->nr = rvt.len;
    b->r_geo = rgeo.data;
    b->r_uv = kly_alloc(sizeof(KlyVec2) * (b->nr ? b->nr : 1));
    for (uint32_t r = 0; ok && r < b->nr; ++r) {
        KlyVec2 uv = o->uv[rvt.data[r]];
        if (!(uv.x >= 0 && uv.x <= 1 && uv.y >= 0 && uv.y <= 1)) ok = false;
        b->r_uv[r] = uv;
    }
    kly_vec_free(&rvt);
    if (!ok) FAIL("base.obj: a body face corner has no texture vertex in [0, 1]");
    /* MakeHuman's UV layout as one chart until the repack (M2) */
    b->f_chart = kly_calloc(b->nf, 1);
    b->chart_count = 1;
    b->chart_rect = kly_alloc(sizeof(ChartRect));
    b->chart_rect[0] = (ChartRect){ 0, 0, 1, 1 };
    return true;
}

/* ---- targets ---- */

static bool add_file(Ctx *c, const char *rel, double factor) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, kly_sb_cstr(&c->data), "targets");
    KlyStrBuf q = { 0 };
    kly_path_join(&q, kly_sb_cstr(&p), rel);
    MhTarget t;
    bool ok = mh_target_read(kly_sb_cstr(&q), c->no, &t, &c->hash);
    kly_sb_free(&p);
    kly_sb_free(&q);
    if (!ok) FAIL("cannot read target %s", rel);
    for (uint32_t i = 0; i < t.n; ++i) {
        double *a = &c->acc[3 * (size_t)t.idx[i]];
        a[0] += factor * t.d[i].x;
        a[1] += factor * t.d[i].y;
        a[2] += factor * t.d[i].z;
    }
    mh_target_free(&t);
    return true;
}

static KlyVec3 delta_mean(const U32Vec *s, const KlyVec3 *d) { return s->len ? set_mean(s, d) : kly_v3(0, 0, 0); }

/* The summed target (c->acc) re-posed and added to the base. */
static void emit(Ctx *c, const char *name, int param, int side, int kind, float at, const uint8_t macro[MACRO_AXES]) {
    CharBase *b = c->b;
    KlyVec3 *d = c->dense;
    for (uint32_t v = 0; v < c->no; ++v)
        d[v] = kly_v3((float)c->acc[3 * v], (float)c->acc[3 * v + 1], (float)c->acc[3 * v + 2]);
    /* the limbs turn about their joints as moved by the target */
    KlyVec3 dp[J_COUNT], dt[J_COUNT];
    for (int j = 0; j < J_COUNT; ++j) dp[j] = j < J_TWIST_FIRST ? delta_mean(&c->jset[j], d) : kly_v3(0, 0, 0);
    for (int j = J_TWIST_FIRST; j < J_COUNT; ++j) dp[j] = dp[char_joint_parent[j]];
    repose_deltas(c, dp, dt);
    for (uint32_t v = 0; v < c->no; ++v) d[v] = repose(c, v, d[v], dt);
    b->targets = kly_realloc(b->targets, sizeof(CharTarget) * (b->nt + b->nt_anatomy + b->nt_young + 1));
    CharTarget *t = &b->targets[b->nt + b->nt_anatomy + b->nt_young];
    memset(t, 0, sizeof *t);
    snprintf(t->name, sizeof t->name, "%s", name);
    t->param = (int16_t)param;
    t->side = (int8_t)side;
    t->kind = (uint8_t)kind;
    t->at = at;
    for (int a = 0; a < MACRO_AXES; ++a) t->macro[a] = macro ? macro[a] : MACRO_ANY;
    for (int j = 0; j < J_TWIST_FIRST; ++j) t->dj[j] = delta_mean(&c->jset[j], d);
    t->dj[J_ARM_TWIST_L] = t->dj[J_ARM_L], t->dj[J_ARM_TWIST_R] = t->dj[J_ARM_R];
    t->dj[J_FOREARM_TWIST_L] = t->dj[J_FOREARM_L], t->dj[J_FOREARM_TWIST_R] = t->dj[J_FOREARM_R];
    t->dj[J_ELBOW_TWIST_L] = t->dj[J_FOREARM_L], t->dj[J_ELBOW_TWIST_R] = t->dj[J_FOREARM_R];
    t->dj[J_UPLEG_TWIST_L] = t->dj[J_UPLEG_L], t->dj[J_UPLEG_TWIST_R] = t->dj[J_UPLEG_R];
    for (int l = 0; l < L_COUNT; ++l) t->dl[l] = delta_mean(&c->lset[l], d);
    /* the eyeball's radius: its vertices' mean distance from the moved centre */
    KlyVec3 ec = kly_v3_add(b->j0[J_EYE_L], t->dj[J_EYE_L]);
    double r = 0;
    for (uint32_t i = 0; i < c->eye.len; ++i) {
        uint32_t v = c->eye.data[i];
        r += kly_v3_len(kly_v3_sub(kly_v3_add(c->pos[v], d[v]), ec));
    }
    t->deye = c->eye.len ? (float)(r / c->eye.len - c->eye_r) : 0.0f;
    t->first = b->t_idx.len;
    for (uint32_t n = 0; n < c->nvh; ++n) {
        KlyVec3 x = d[c->new_to_orig[n]];
        if (x.x == 0 && x.y == 0 && x.z == 0) continue;
        kly_vec_push(&b->t_idx, n);
        kly_vec_push(&b->t_d, x);
    }
    t->count = b->t_idx.len - t->first;
    if (TK_IS_ANATOMY(kind)) b->nt_anatomy++;
    else if (c->b->has_young) b->nt_young++;
    else b->nt++;
}

static void clear_acc(Ctx *c) { memset(c->acc, 0, sizeof(double) * 3 * c->no); }

/* The universal corners of one age (gender x muscle x weight), then the
 * other three corners of each gender and age folded at a fixed equal mix
 * (fixed data: never a target or parameter of their own). */
static bool macro_targets(Ctx *c, int age) {
    char rel[128], name[48];
    for (int g = 0; g < 2; ++g)
        for (int m = 0; m < 3; ++m)
            for (int w = 0; w < 3; ++w) {
                snprintf(rel, sizeof rel, "macrodetails/universal-%s-%s-%smuscle-%sweight.target", g_gender[g], g_age[age],
                         g_level[m], g_level[w]);
                clear_acc(c);
                if (!add_file(c, rel, 1.0)) return false;
                snprintf(name, sizeof name, "macro-%s-%s-m%s-w%s", g_gender[g], g_age[age], g_level_short[m], g_level_short[w]);
                uint8_t mac[MACRO_AXES] = { (uint8_t)g, (uint8_t)age, (uint8_t)m, (uint8_t)w, MACRO_ANY, MACRO_ANY };
                emit(c, name, -1, 0, TK_MACRO, 0, mac);
            }
    KlyStrBuf dir = { 0 };
    kly_path_join(&dir, kly_sb_cstr(&c->data), "targets/macrodetails");
    KlyPathList names = { 0 };
    bool listed = kly_fs_list(kly_sb_cstr(&dir), &names);
    kly_sb_free(&dir);
    if (!listed) FAIL("cannot list targets/macrodetails");
    bool ok = true;
    for (int g = 0; g < 2 && ok; ++g) {
        char suffix[48];
        snprintf(suffix, sizeof suffix, "-%s-%s.target", g_gender[g], g_age[age]);
        size_t sl = strlen(suffix);
        clear_acc(c);
        int found = 0;
        for (uint32_t i = 0; i < names.len && ok; ++i) {
            const char *n = names.data[i];
            size_t nl = strlen(n);
            if (nl <= sl || strcmp(n + nl - sl, suffix) != 0 || memchr(n, '-', nl - sl) || strncmp(n, "universal", 9) == 0)
                continue;
            snprintf(rel, sizeof rel, "macrodetails/%s", n);
            ok = add_file(c, rel, 1.0);
            found++;
        }
        if (ok && found != 3) {
            snprintf(c->err, c->errn, "macrodetails: %d folded corners for %s %s (expected 3)", found, g_gender[g], g_age[age]);
            ok = false;
        }
        if (!ok) break;
        for (uint32_t v = 0; v < 3 * c->no; ++v) c->acc[v] /= 3.0;
        snprintf(name, sizeof name, "macro-%s-%s", g_gender[g], g_age[age]);
        uint8_t mac[MACRO_AXES] = { (uint8_t)g, (uint8_t)age, MACRO_ANY, MACRO_ANY, MACRO_ANY, MACRO_ANY };
        emit(c, name, -1, 0, TK_MACRO, 0, mac);
    }
    kly_fs_list_free(&names);
    return ok;
}

/* The slider paths must be MakeHuman modifiers' targets. */
static bool check_slider_paths(Ctx *c) {
    static const char *const files[2] = { "modifiers/modeling_modifiers.json", "modifiers/measurement_modifiers.json" };
    MhJson js[2] = { { 0 }, { 0 } };
    for (int f = 0; f < 2; ++f)
        if (!read_json(c, files[f], &js[f])) {
            mh_json_free(&js[0]);
            return false;
        }
    bool ok = true;
    for (size_t i = 0; i < sizeof g_sliders / sizeof g_sliders[0] && ok; ++i) {
        const char *path = g_sliders[i].path;
        bool found = false;
        for (int f = 0; f < 2 && !found; ++f) {
            const MhJson *root = &js[f];
            for (uint32_t gi = 0; root->kind == MJ_ARR && gi < root->n && !found; ++gi) {
                const MhJson *grp = mh_json_get(&root->items[gi], "group"), *mods = mh_json_get(&root->items[gi], "modifiers");
                if (!grp || grp->kind != MJ_STR || !mods || mods->kind != MJ_ARR) continue;
                for (uint32_t mi = 0; mi < mods->n && !found; ++mi) {
                    const MhJson *tg = mh_json_get(&mods->items[mi], "target");
                    const MhJson *lo = mh_json_get(&mods->items[mi], "min"), *hi = mh_json_get(&mods->items[mi], "max");
                    if (!tg || tg->kind != MJ_STR) continue;
                    char cand[3][160];
                    int nc = 0;
                    if (lo && hi && lo->kind == MJ_STR && hi->kind == MJ_STR) {
                        snprintf(cand[nc++], sizeof cand[0], "%s/%s-%s", grp->str, tg->str, lo->str);
                        snprintf(cand[nc++], sizeof cand[0], "%s/%s-%s", grp->str, tg->str, hi->str);
                    } else {
                        snprintf(cand[nc++], sizeof cand[0], "%s/%s", grp->str, tg->str);
                    }
                    for (int k = 0; k < nc; ++k)
                        if (strcmp(cand[k], path) == 0) found = true;
                }
            }
        }
        if (!found) {
            snprintf(c->err, c->errn, "mh_sliders.inc: %s is no MakeHuman modifier's target", path);
            ok = false;
        }
    }
    mh_json_free(&js[0]);
    mh_json_free(&js[1]);
    return ok;
}

static bool slider_targets(Ctx *c) {
    char name[48], rel[160];
    for (int sp = 0; sp < SP_COUNT; ++sp)
        for (int side = 1; side >= -1; side -= 2) {
            bool any = false;
            clear_acc(c);
            for (size_t i = 0; i < sizeof g_sliders / sizeof g_sliders[0]; ++i) {
                const SliderRow *s = &g_sliders[i];
                if (s->sp != sp || s->side != side) continue;
                snprintf(rel, sizeof rel, "%s.target", s->path);
                if (!add_file(c, rel, (double)s->factor)) return false;
                any = true;
            }
            if (!any) continue;
            float lo, hi;
            char_shape_param_range(sp, &lo, &hi);
            snprintf(name, sizeof name, "%s%c", char_shape_param_id(sp), side > 0 ? '+' : '-');
            emit(c, name, sp, side, sp >= SP_SHAPE_COUNT ? TK_ANATOMY_SHAPE : TK_SHAPE, side > 0 ? hi : lo, NULL);
        }
    return true;
}

/* The breast macro: female corners of age, muscle, weight, cup and
 * firmness (the average cup at average firmness is the base itself). */
static bool breast_targets(Ctx *c) {
    char rel[160], name[48];
    for (int a = MACRO_AGE_CHILD; a <= MACRO_AGE_OLD; ++a)
        for (int m = 0; m < 3; ++m)
            for (int w = 0; w < 3; ++w)
                for (int cu = 0; cu < 3; ++cu)
                    for (int fi = 0; fi < 3; ++fi) {
                        if (cu == MACRO_LEVEL_AVG && fi == MACRO_LEVEL_AVG) continue;
                        snprintf(rel, sizeof rel, "breast/female-%s-%smuscle-%sweight-%scup-%sfirmness.target", g_age[a],
                                 g_level[m], g_level[w], g_level[cu], g_level[fi]);
                        clear_acc(c);
                        if (!add_file(c, rel, 1.0)) return false;
                        snprintf(name, sizeof name, "breast-%s-m%s-w%s-c%s-f%s", g_age[a], g_level_short[m], g_level_short[w],
                                 g_level_short[cu], g_level_short[fi]);
                        uint8_t mac[MACRO_AXES] = { MACRO_GENDER_FEMALE, (uint8_t)a, (uint8_t)m, (uint8_t)w, (uint8_t)cu, (uint8_t)fi };
                        emit(c, name, SP_chest_size, 0, TK_ANATOMY_MACRO, 0, mac);
                    }
    return true;
}

/* The importer's tables folded into the source hash. */
static uint64_t tables_hash(uint64_t h) {
    KlyStrBuf s = { 0 };
    kly_sb_appendf(&s, "mh-importer %u\n", MH_IMPORTER_VERSION);
    for (uint32_t i = 0; i < mh_joint_def_count; ++i) {
        const MhJointDef *d = &mh_joint_defs[i];
        kly_sb_appendf(&s, "J %d %s %d %d %s %u\n", d->j, d->head, d->tail_kind, d->tail_joint, d->tail_cubes ? d->tail_cubes : "",
                       d->tail_vertex);
    }
    for (size_t i = 0; i < sizeof g_landmarks / sizeof g_landmarks[0]; ++i) {
        kly_sb_appendf(&s, "L %d %s", g_landmarks[i].l, g_landmarks[i].cube ? g_landmarks[i].cube : "");
        for (uint32_t k = 0; k < g_landmarks[i].n; ++k) kly_sb_appendf(&s, " %u", g_landmarks[i].v[k]);
        kly_sb_appendf(&s, "\n");
    }
    for (size_t i = 0; i < sizeof g_sliders / sizeof g_sliders[0]; ++i) {
        uint32_t fb;
        memcpy(&fb, &g_sliders[i].factor, 4);
        kly_sb_appendf(&s, "S %d %d %s %08x\n", g_sliders[i].sp, g_sliders[i].side, g_sliders[i].path, fb);
    }
    kly_sb_appendf(&s, "B");
    for (int j = 0; j < J_COUNT; ++j) kly_sb_appendf(&s, " %s", char_joint_names[j]);
    h = kly_hash_bytes(s.data, s.len, h);
    kly_sb_free(&s);
    return mh_bones_table_hash(h);
}

/* ---- the build ---- */

static CharTarget *stage_emit(void *ctx, const char *name, int kind) {
    Ctx *c = ctx;
    emit(c, name, -1, 0, kind, 1.0f, NULL);
    return &c->b->targets[c->b->nt + c->b->nt_anatomy + c->b->nt_young - 1];
}

static CharTarget *stage_emit_param(void *ctx, const char *name, int sp, int side, float at) {
    Ctx *c = ctx;
    emit(c, name, sp, side, TK_SHAPE, at, NULL);
    return &c->b->targets[c->b->nt + c->b->nt_anatomy + c->b->nt_young - 1];
}

static bool run(Ctx *c, const MhBuildDesc *d, MhBuild *out) {
    /* the package root or its makehuman/data folder */
    kly_path_join(&c->data, d->mh, "makehuman/data");
    if (!kly_fs_is_dir(kly_sb_cstr(&c->data))) {
        kly_sb_clear(&c->data);
        kly_sb_append(&c->data, kly_str(d->mh));
    }
    c->hash = tables_hash(0x6d616b6568756d61ull);
    size_t n = 0;
    char *text = read_file(c, "3dobjs/base.obj", &n);
    if (!text) FAIL("cannot read %s/3dobjs/base.obj", kly_sb_cstr(&c->data));
    bool ok = mh_obj_parse(text, n, "body", &out->obj, c->err, c->errn);
    kly_free(text);
    if (!ok) return false;
    c->obj = &out->obj;
    c->no = out->obj.nv;
    c->map = out->map = kly_alloc(sizeof(int32_t) * c->no);
    if (!mh_reindex(c->obj, c->map, &c->nv, &c->nh)) FAIL("base.obj: a vertex outside the body, helper and joint groups");
    c->nvh = c->nv + c->nh;
    c->new_to_orig = kly_alloc(sizeof(uint32_t) * c->nvh);
    for (uint32_t v = 0; v < c->no; ++v)
        if (c->map[v] >= 0) c->new_to_orig[c->map[v]] = v;
    c->omirror = out->omirror = kly_alloc(sizeof(uint32_t) * c->no);
    build_mirror(c->obj->pos, c->no, c->omirror);
    for (uint32_t v = 0; v < c->no; ++v)
        if (c->map[v] >= 0 && (c->omirror[v] == UINT32_MAX || c->map[c->omirror[v]] < 0 ||
                               (c->map[v] < (int32_t)c->nv) != (c->map[c->omirror[v]] < (int32_t)c->nv)))
            FAIL("base.obj: vertex %u has no exact mirror", v + 1);
    CharBase *b = c->b = out->base = KLY_NEW(CharBase);
    b->nv = c->nv, b->nh = c->nh;
    /* the map itself, kept in the base (MHMAP): what .mhclo files convert through */
    b->mh_no = c->no;
    b->mh_map = kly_alloc(sizeof(int32_t) * c->no);
    memcpy(b->mh_map, c->map, sizeof(int32_t) * c->no);
    c->ow = kly_calloc((size_t)c->no * J_COUNT, sizeof(float));
    c->cubej = kly_alloc(c->no ? c->no : 1);
    float *W = kly_calloc((size_t)c->nvh * J_COUNT, sizeof(float));
    float *G = kly_calloc((size_t)c->nv * G_COUNT, sizeof(float));
    ok = read_weights(c, W, G) && check_slider_paths(c);
    c->pos = out->opos = kly_alloc(sizeof(KlyVec3) * c->no);
    ok = ok && setup_repose(c);
    if (ok) {
        out->arm_angle = c->arm_angle;
        b->v0 = kly_alloc(sizeof(KlyVec3) * c->nvh);
        for (uint32_t i = 0; i < c->nvh; ++i) b->v0[i] = c->pos[c->new_to_orig[i]];
        b->mirror = kly_alloc(sizeof(uint32_t) * c->nv);
        for (uint32_t i = 0; i < c->nv; ++i) b->mirror[i] = (uint32_t)c->map[c->omirror[c->new_to_orig[i]]];
        ok = build_skeleton(c) && build_mesh(c, G);
        ok = ok && mh_rings_build(b, c->map, c->no, &c->hash, c->err, c->errn);
        ok = ok && mh_face_tags(b, c->map, c->no, &c->hash, c->err, c->errn);
    }
    if (ok) {
        uint32_t *mir = kly_alloc(sizeof(uint32_t) * c->nvh);
        for (uint32_t i = 0; i < c->nvh; ++i) mir[i] = (uint32_t)c->map[c->omirror[c->new_to_orig[i]]];
        b->sj = kly_calloc(c->nvh, sizeof(*b->sj));
        b->sw = kly_calloc(c->nvh, sizeof(*b->sw));
        mh_weights_finish(c->nvh, b->v0, mir, b->j0, b->jt0, W, b->sj, b->sw);
        kly_free(mir);
    }
    kly_free(W);
    kly_free(G);
    if (!ok) return false;
    /* the UV charts and the centres of rotation (mh_uv.c, mh_cor.c) */
    if (!mh_uv_repack(b, c->err, c->errn)) return false;
    mh_cor_build(b);
    /* targets: core, anatomy, young (emit files each by kind and the
     * has_young flag) */
    c->acc = kly_alloc(sizeof(double) * 3 * c->no);
    c->dense = kly_alloc(sizeof(KlyVec3) * c->no);
    for (int a = MACRO_AGE_CHILD; a <= MACRO_AGE_OLD; ++a)
        if (!macro_targets(c, a)) return false;
    if (!slider_targets(c)) return false;
    MhStage st = { b, c->obj, c->map, c->no, c->acc, stage_emit, stage_emit_param, c, kly_sb_cstr(&c->data), c->pos, c->omirror,
                   &c->hash, c->err, c->errn };
    if (!mh_face_pcs(&st)) return false;
    if ((d->faceunits && !mh_face_units(&st, d->faceunits)) || (d->system && !mh_system(&st, d->system))) return false;
    if (d->faceunits) mh_expr_correctives(b); /* (mh_expr_pairs.c) */
    b->has_anatomy = true;
    if (!breast_targets(c)) return false;
    b->has_young = true;
    if (!macro_targets(c, MACRO_AGE_BABY)) return false;
    b->source_hash = out->source_hash = c->hash;
    return true;
}

bool mh_build_run(const MhBuildDesc *d, MhBuild *out, char *err, size_t errn) {
    memset(out, 0, sizeof *out);
    char dummy[8];
    Ctx c;
    memset(&c, 0, sizeof c);
    c.err = err ? err : dummy;
    c.errn = err ? errn : sizeof dummy;
    if (c.errn) c.err[0] = 0;
    bool ok = d && d->mh && run(&c, d, out);
    kly_sb_free(&c.data);
    kly_free(c.new_to_orig);
    kly_free(c.ow);
    kly_free(c.cubej);
    for (int j = 0; j < J_COUNT; ++j) {
        kly_vec_free(&c.jset[j]);
        kly_vec_free(&c.tset[j]);
    }
    for (int l = 0; l < L_COUNT; ++l) kly_vec_free(&c.lset[l]);
    kly_vec_free(&c.eye);
    kly_free(c.acc);
    kly_free(c.dense);
    if (!ok) {
        if (d && !d->mh && c.errn) snprintf(c.err, c.errn, "no MakeHuman package given");
        mh_build_free(out);
    }
    return ok;
}

void mh_build_free(MhBuild *b) {
    mh_obj_free(&b->obj);
    kly_free(b->map);
    kly_free(b->omirror);
    kly_free(b->opos);
    if (b->base) kly_char_base_free((KlyCharBase *)b->base);
    memset(b, 0, sizeof *b);
}

bool mh_build_fit(KlyCharBytes *core, KlyCharBytes *anatomy, KlyCharBytes *young, char *err, size_t errn) {
    CharBase *fb = char_base2_load(core->data, core->len);
    bool ok = fb && char_base2_load_extra(fb, anatomy->data, anatomy->len) && char_base2_load_extra(fb, young->data, young->len) &&
              char_bend_fit_table(fb);
    ok = ok && char_base2_save(fb, core, anatomy, young);
    if (!ok && err) snprintf(err, errn, "the bend correctives could not be fitted");
    if (fb) kly_char_base_free((KlyCharBase *)fb);
    return ok;
}

bool mh_build_files(const MhBuildDesc *d, KlyCharBytes *core, KlyCharBytes *anatomy, KlyCharBytes *young, char *err,
                    size_t errn) {
    MhBuild b;
    if (!mh_build_run(d, &b, err, errn)) return false;
    bool ok = char_base2_save(b.base, core, anatomy, young);
    if (!ok && err) snprintf(err, errn, "the base could not be written (a target out of range)");
    mh_build_free(&b);
    return ok && mh_build_fit(core, anatomy, young, err, errn);
}
