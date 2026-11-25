/* Characters in the animation system (kly/char_anim.h): bakes to
 * skeletons and deformable meshes, and clip retargeting from common
 * humanoid naming conventions and rest poses.
 *
 * Rotation conversion. For a bone b of the target, with source bone s,
 * the model-space rotation the clip gives s is carried over as a change
 * relative to each rest:  M_t(b) = M_s(s) * Q_s(s)^-1 * Q_t(b), where Q are
 * rest model rotations. With the unmapped source bones between s and its
 * mapped ancestor held at rest, the local rotation of b is
 *     L_t = A * L_s * B,   A = Q_t(parent_t)^-1 * Q_s(parent_s),  B = Q_s(s)^-1 * Q_t(b)
 * which is linear in the four components of L_s. Keys and handle values of
 * the four component curves are transformed with that 4x4 matrix when the
 * curves share key times (glTF imports, Blender exports); otherwise the
 * rotation is resampled at the clip's frame rate (linear keys).
 *
 * Facing. The bake faces +Z; the skeleton's Root rest rotation turns it to
 * -Z (char_anim.h). Retargeting works in each skeleton's facing frame:
 * rest model rotations and directions are taken relative to the facing
 * (Q' = F^-1 Q), so a +Z-facing source maps onto the character's own
 * front, and parentless bones convert between the facings (a source root's
 * local is F_s L', a target root's F_t L'). */
#include "character_internal.h"
#include "kly/char_anim.h"
#include "kly/log.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- bakes -> anim contract ---- */

KlyQuat kly_char_facing(void) { return (KlyQuat){ 0, 1, 0, 0 }; }

uint32_t kly_char_bake_bones(const KlyCharBake *b, KlyBoneDesc *out, uint32_t cap) {
    if (!b || !out) return 0;
    uint32_t n = b->joint_count < cap ? b->joint_count : cap;
    for (uint32_t j = 0; j < n; ++j) {
        const KlyCharJoint *cj = &b->joints_desc[j];
        KlyTransform rest = cj->local;
        if (cj->parent < 0) {
            /* the root turns the +Z bind pose to face -Z; the inverse binds
             * stay the bind pose's, so skinning applies the turn */
            rest.pos = kly_quat_rotate(kly_char_facing(), rest.pos);
            rest.rot = kly_quat_mul(kly_char_facing(), rest.rot);
        }
        out[j] = (KlyBoneDesc){ .name = cj->name, .parent = cj->parent, .rest = rest, .tail = cj->tail,
                                .rotation_mode = KLY_ROT_QUAT, .flags = 0 };
    }
    return n;
}

KlySkeleton *kly_char_bake_skeleton(const KlyCharBake *b) {
    KlyBoneDesc bones[KLY_CHAR_JOINT_MAX];
    uint32_t n = kly_char_bake_bones(b, bones, KLY_CHAR_JOINT_MAX);
    return n ? kly_skeleton_create(bones, n) : NULL;
}

void kly_char_bake_morph_weights(const KlyCharBake *b, float *out) {
    for (uint32_t i = 0; b && i < b->morph_count; ++i)
        out[i] = b->morphs[i].kind == KLY_CHAR_MORPH_SHAPE ? b->morphs[i].weight : 0.0f;
}

KlyAnimMesh *kly_char_bake_anim_mesh(const KlyCharBake *b, const char *name, uint64_t id) {
    if (!b || !b->vertex_count) return NULL;
    KlyVertexSkin *skin = kly_alloc(sizeof(KlyVertexSkin) * b->vertex_count);
    for (uint32_t v = 0; v < b->vertex_count; ++v)
        for (int k = 0; k < 4; ++k) {
            skin[v].joints[k] = b->joints[v][k];
            skin[v].weights[k] = b->weights[v][k];
        }
    const char *jn[KLY_CHAR_JOINT_MAX];
    KlyMat4 ib[KLY_CHAR_JOINT_MAX];
    uint32_t jc = b->joint_count < KLY_CHAR_JOINT_MAX ? b->joint_count : KLY_CHAR_JOINT_MAX;
    for (uint32_t j = 0; j < jc; ++j) {
        jn[j] = b->joints_desc[j].name;
        ib[j] = b->joints_desc[j].inverse_bind;
    }
    KlyMorphTargetDesc *md = kly_calloc(b->morph_count ? b->morph_count : 1, sizeof(KlyMorphTargetDesc));
    for (uint32_t i = 0; i < b->morph_count; ++i) {
        const KlyCharMorph *m = &b->morphs[i];
        md[i] = (KlyMorphTargetDesc){ .name = m->name, .count = m->count, .indices = m->indices,
                                      .positions = m->positions, .normals = m->normals, .relative_to = -1,
                                      .default_weight = m->kind == KLY_CHAR_MORPH_SHAPE ? m->weight : 0.0f };
    }
    /* empty targets: point at a single zero delta of vertex 0 */
    static const uint32_t zero_idx = 0;
    static const KlyVec3 zero_d = { 0, 0, 0 };
    for (uint32_t i = 0; i < b->morph_count; ++i)
        if (!md[i].count) md[i].count = 1, md[i].indices = &zero_idx, md[i].positions = &zero_d, md[i].normals = &zero_d;
    KlyAnimMeshDesc d = { .name = name ? name : "character", .id = id, .geometry = kly_char_bake_mesh(b), .skin = skin,
                          .joints = { jc, jn, ib }, .morphs = md, .morph_count = b->morph_count };
    KlyAnimMesh *m = kly_anim_mesh_create(&d);
    kly_free(skin);
    kly_free(md);
    return m;
}

/* ---- names ---- */

/* Lowercase alphanumerics of s[0..n). */
static void compact(const char *s, size_t n, char *out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; i < n && s[i] && o + 1 < cap; ++i)
        if (isalnum((unsigned char)s[i])) out[o++] = (char)tolower((unsigned char)s[i]);
    out[o] = 0;
}

static bool starts(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }

typedef struct NameAlias { const char *key, *joint; } NameAlias;

/* Unsided names (compacted keys). */
static const NameAlias g_center[] = {
    { "root", "Root" }, { "hips", "Hips" }, { "pelvis", "Hips" }, { "hip", "Hips" },
    { "spine", "Spine" }, { "spine0", "Spine" }, { "spine01", "Spine" }, { "spine1", "Spine1" },
    { "spine02", "Spine1" }, { "spine2", "Spine2" }, { "spine03", "Spine2" }, { "spine3", "Spine2" },
    { "chest", "Spine1" }, { "upperchest", "Spine2" }, { "neck", "Neck" }, { "neck01", "Neck" },
    { "neck1", "Neck" }, { "head", "Head" }, { "jaw", "Jaw" },
};
/* Sided names, without the side (compacted keys). */
static const NameAlias g_sided[] = {
    { "shoulder", "Shoulder" }, { "clavicle", "Shoulder" }, { "collar", "Shoulder" }, { "arm", "Arm" },
    { "upperarm", "Arm" }, { "forearm", "ForeArm" }, { "lowerarm", "ForeArm" }, { "hand", "Hand" },
    { "upleg", "UpLeg" }, { "thigh", "UpLeg" }, { "upperleg", "UpLeg" }, { "leg", "Leg" }, { "calf", "Leg" },
    { "lowerleg", "Leg" }, { "shin", "Leg" }, { "foot", "Foot" }, { "toebase", "ToeBase" }, { "toe", "ToeBase" },
    { "toes", "ToeBase" }, { "ball", "ToeBase" }, { "eye", "Eye" },
};

static const char *finger_joint(const char *k, char *buf, size_t cap, const char *side) {
    static const struct { const char *key, *name; } fingers[] = {
        { "thumb", "Thumb" }, { "index", "Index" }, { "middle", "Middle" }, { "ring", "Ring" },
        { "pinky", "Pinky" }, { "little", "Pinky" }, { "fingers", NULL },
    };
    if (starts(k, "hand")) k += 4;
    for (size_t f = 0; f < KLY_ARRAY_COUNT(fingers); ++f) {
        if (!starts(k, fingers[f].key) || !fingers[f].name) continue;
        const char *r = k + strlen(fingers[f].key);
        int seg = 0;
        if (starts(r, "finger")) r += 6;
        if (!strcmp(r, "proximal") || !strcmp(r, "metacarpal")) seg = 1;
        else if (!strcmp(r, "intermediate")) seg = 2;
        else if (!strcmp(r, "distal")) seg = 3;
        else {
            while (*r == '0') r++;
            if (r[0] >= '1' && r[0] <= '3' && !r[1]) seg = r[0] - '0';
        }
        if (!seg) return NULL;
        snprintf(buf, cap, "%sHand%s%d", side, fingers[f].name, seg);
        return buf;
    }
    return NULL;
}

/* Interned results (joint names are static). */
static const char *joint_name_static(const char *n) {
    int32_t j = kly_char_joint_find(n);
    return j >= 0 ? char_joint_names[j] : NULL;
}

const char *kly_char_retarget_bone(const char *src) {
    if (!src || !src[0]) return NULL;
    if (kly_char_joint_find(src) >= 0) return joint_name_static(src);
    /* drop namespaces ("mixamorig:", "Armature|") and Rigify layers */
    const char *s = src;
    for (const char *p = src; *p; ++p)
        if (*p == ':' || *p == '|') s = p + 1;
    if (starts(s, "DEF-") || starts(s, "ORG-")) s += 4;
    char low[128];
    size_t n = strlen(s);
    if (n >= sizeof low) return NULL;
    for (size_t i = 0; i <= n; ++i) low[i] = (char)tolower((unsigned char)s[i]);
    /* twist, roll, IK and helper bones have no counterpart */
    static const char *const skip[] = { "twist", "roll", "ik", "pole", "target", "mch", "end", "nub", "helper", "corrective" };
    char key[128];
    compact(low, n, key, sizeof key);
    for (size_t i = 0; i < KLY_ARRAY_COUNT(skip); ++i)
        if (strstr(key, skip[i])) return NULL;
    /* side */
    const char *side = NULL;
    char *body = low;
    if (starts(body, "bip01 ") || starts(body, "bip001 ")) body = strchr(body, ' ') + 1;
    size_t bl = strlen(body);
    if (starts(body, "left")) side = "Left", body += 4;
    else if (starts(body, "right")) side = "Right", body += 5;
    else if (bl > 2 && (body[0] == 'l' || body[0] == 'r') && (body[1] == '_' || body[1] == '.' || body[1] == ' ' || body[1] == '-'))
        side = body[0] == 'l' ? "Left" : "Right", body += 2;
    else if (bl > 2 && (body[bl - 1] == 'l' || body[bl - 1] == 'r') &&
             (body[bl - 2] == '_' || body[bl - 2] == '.' || body[bl - 2] == ' ' || body[bl - 2] == '-'))
        side = body[bl - 1] == 'l' ? "Left" : "Right", body[bl - 2] = 0;
    else if (bl > 4 && !strcmp(body + bl - 4, "left")) side = "Left", body[bl - 4] = 0;
    else if (bl > 5 && !strcmp(body + bl - 5, "right")) side = "Right", body[bl - 5] = 0;
    compact(body, strlen(body), key, sizeof key);
    if (!key[0]) return NULL;
    char buf[64];
    if (!side) {
        for (size_t i = 0; i < KLY_ARRAY_COUNT(g_center); ++i)
            if (!strcmp(key, g_center[i].key)) return joint_name_static(g_center[i].joint);
        return NULL;
    }
    for (size_t i = 0; i < KLY_ARRAY_COUNT(g_sided); ++i)
        if (!strcmp(key, g_sided[i].key)) {
            snprintf(buf, sizeof buf, "%s%s", side, g_sided[i].joint);
            return joint_name_static(buf);
        }
    if (finger_joint(key, buf, sizeof buf, side)) return joint_name_static(buf);
    return NULL;
}

uint32_t kly_char_retarget_morph(const char *src, const char **out, uint32_t cap) {
    if (!src || !src[0] || !cap) return 0;
    const char *s = src;
    for (const char *p = src; *p; ++p)
        if (*p == ':' || *p == '|' || *p == '.') {
            /* keep ".L"/".R" suffixes: only strip a prefix */
            if (p[1] && p[2] && p != src + strlen(src) - 2) s = p + 1;
        }
    char key[96];
    size_t n = strlen(s);
    if (n >= sizeof key) return 0;
    char low[96];
    for (size_t i = 0; i <= n; ++i) low[i] = (char)tolower((unsigned char)s[i]);
    /* "_l" / ".l" suffixes -> "left" */
    char norm[112];
    if (n > 2 && (low[n - 2] == '_' || low[n - 2] == '.' || low[n - 2] == '-') && (low[n - 1] == 'l' || low[n - 1] == 'r')) {
        bool l = low[n - 1] == 'l';
        low[n - 2] = 0;
        snprintf(norm, sizeof norm, "%s%s", low, l ? "left" : "right");
    } else {
        snprintf(norm, sizeof norm, "%s", low);
    }
    compact(norm, strlen(norm), key, sizeof key);
    for (uint32_t e = 0; e < KLY_CHAR_EXPRESSION_COUNT; ++e) {
        char ek[96];
        const char *en = kly_char_expression_name(e);
        compact(en, strlen(en), ek, sizeof ek);
        if (!strcmp(ek, key)) {
            out[0] = en;
            return 1;
        }
    }
    static const struct { const char *key, *a, *b; } syn[] = {
        { "smile", "mouthSmileLeft", "mouthSmileRight" }, { "blink", "eyeBlinkLeft", "eyeBlinkRight" },
        { "frown", "mouthFrownLeft", "mouthFrownRight" }, { "jawopen", "jawOpen", NULL },
        { "mouthopen", "jawOpen", NULL }, { "a", "jawOpen", NULL }, { "aa", "jawOpen", NULL },
        { "ah", "jawOpen", NULL }, { "o", "mouthFunnel", NULL }, { "oh", "mouthFunnel", NULL },
        { "ou", "mouthPucker", NULL }, { "u", "mouthPucker", NULL }, { "browsup", "browInnerUp", NULL },
        { "blinkleft", "eyeBlinkLeft", NULL }, { "blinkright", "eyeBlinkRight", NULL },
    };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(syn); ++i)
        if (!strcmp(syn[i].key, key)) {
            uint32_t c = 0;
            out[c++] = syn[i].a;
            if (syn[i].b && c < cap) out[c++] = syn[i].b;
            return c;
        }
    return 0;
}

/* ---- clip retargeting ---- */

/* 4x4 matrix of q -> a * q * b on (x, y, z, w). */
static void quat_sandwich_matrix(KlyQuat a, KlyQuat b, float m[4][4]) {
    for (int c = 0; c < 4; ++c) {
        KlyQuat e = { c == 0, c == 1, c == 2, c == 3 };
        KlyQuat r = kly_quat_mul(kly_quat_mul(a, e), b);
        m[0][c] = r.x, m[1][c] = r.y, m[2][c] = r.z, m[3][c] = r.w;
    }
}

/* A skeleton's facing: the rest rotation of a parentless "Root" (the
 * character's turn to -Z), else identity (+Z, glTF). */
static KlyQuat skel_facing(const KlySkeleton *s) {
    int32_t r = s ? kly_skeleton_find(s, "Root") : -1;
    if (r < 0 || kly_skeleton_bone(s, (uint32_t)r)->parent >= 0) return kly_quat_identity();
    return kly_quat_norm(kly_skeleton_bone(s, (uint32_t)r)->rest.rot);
}

/* Rest model rotation in the skeleton's facing frame. */
static KlyQuat rest_model_rot(const KlySkeleton *s, int32_t bone) {
    if (!s || bone < 0) return kly_quat_identity();
    return kly_quat_mul(kly_quat_conj(skel_facing(s)), kly_quat_from_mat4(kly_skeleton_bone(s, (uint32_t)bone)->rest_model));
}

static KlyQuat rest_local_rot(const KlySkeleton *s, int32_t bone) {
    if (!s || bone < 0) return kly_quat_identity();
    return kly_skeleton_bone(s, (uint32_t)bone)->rest.rot;
}

/* Model-space rest direction of a bone with a child (false for leaves:
 * their derived tails say nothing about where they point). */
static bool rest_dir(const KlySkeleton *s, int32_t b, KlyVec3 *out) {
    if (!s || b < 0) return false;
    const KlyBone *bone = kly_skeleton_bone(s, (uint32_t)b);
    if (!bone->child_count) return false;
    KlyVec3 d = kly_quat_rotate(rest_model_rot(s, b), bone->tail);
    if (kly_v3_len(d) < 1e-6f) return false;
    *out = kly_v3_norm(d);
    return true;
}

/* C of a target bone recovered from its K (C = Q_s K Q_t^-1). */
static KlyQuat C_of_parent(const KlyQuat *K, const int32_t *src_of, const KlySkeleton *src, const KlySkeleton *dst,
                           int32_t b) {
    return kly_quat_mul(kly_quat_mul(rest_model_rot(src, src_of[b]), K[b]), kly_quat_conj(rest_model_rot(dst, b)));
}

/* Splits "bone:<name>.<prop>" into name and property. */
static bool split_bone_path(const char *path, char *name, size_t cap, const char **prop) {
    if (!starts(path, "bone:")) return false;
    const char *s = path + 5, *dot = strrchr(s, '.');
    if (!dot || (size_t)(dot - s) >= cap) return false;
    memcpy(name, s, (size_t)(dot - s));
    name[dot - s] = 0;
    *prop = dot + 1;
    return true;
}

static const char *pair_lookup(const KlyCharRetargetDesc *d, const char *src, bool *found) {
    *found = false;
    for (uint32_t i = 0; d && i < d->pair_count; ++i)
        if (!strcmp(d->pairs[i][0], src)) {
            *found = true;
            return d->pairs[i][1][0] ? d->pairs[i][1] : NULL;
        }
    return NULL;
}

static const char *map_bone_name(const KlyCharRetargetDesc *d, const char *src) {
    bool found;
    const char *t = pair_lookup(d, src, &found);
    if (found) return t;
    return kly_char_retarget_bone(src);
}

/* The source bone's nearest ancestor that maps to a target bone, and the
 * target bone's parent. */
typedef struct BoneMap {
    char src[96];
    const char *dst;
    int32_t src_bone, dst_bone;
} BoneMap;

static void curve_times(const KlyFCurve *c, float *t, uint32_t *n, uint32_t cap) {
    for (uint32_t k = 0; k < c->key_count; ++k) {
        float x = c->keys[k].time;
        bool have = false;
        for (uint32_t i = 0; i < *n; ++i) have = have || fabsf(t[i] - x) < 1e-6f;
        if (!have && *n < cap) t[(*n)++] = x;
    }
}

static int cmp_float(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

/* Rewrites the 4 (or 3) component channels of one property with an affine
 * map out = M * in + off (in: missing components take `rest`). */
static uint32_t transform_channels(KlyClip *out, const char *path, uint32_t width, const KlyChannel *const *in,
                                   const float *rest, float m[4][4], const float *off, float fps) {
    /* aligned keys? */
    const KlyChannel *ref = NULL;
    bool aligned = true;
    for (uint32_t c = 0; c < width; ++c) {
        if (!in[c]) continue;
        if (!ref) ref = in[c];
        else if (in[c]->curve.key_count != ref->curve.key_count) aligned = false;
        else
            for (uint32_t k = 0; k < ref->curve.key_count && aligned; ++k) {
                const KlyKeyframe *a = &in[c]->curve.keys[k], *b = &ref->curve.keys[k];
                if (a->time != b->time || a->interp != b->interp || a->easing != b->easing ||
                    a->left_time != b->left_time || a->right_time != b->right_time)
                    aligned = false;
            }
    }
    if (!ref) return 0;
    /* create all, then take pointers (the channel vector may move) */
    for (uint32_t c = 0; c < width; ++c) kly_clip_channel(out, path, c);
    KlyChannel *dst[4];
    for (uint32_t c = 0; c < width; ++c) {
        dst[c] = &out->channels.data[kly_clip_find_channel(out, path, c)];
        kly_fcurve_free(&dst[c]->curve);
        kly_fcurve_init(&dst[c]->curve);
        dst[c]->curve.extrapolation = ref->curve.extrapolation;
        dst[c]->rotation_mode = ref->rotation_mode;
        if (ref->group) {
            kly_free(dst[c]->group);
            dst[c]->group = kly_strdup(ref->group);
        }
    }
    if (aligned) {
        for (uint32_t k = 0; k < ref->curve.key_count; ++k) {
            float v[4], lv[4], rv[4];
            for (uint32_t c = 0; c < width; ++c) {
                const KlyKeyframe *kk = in[c] ? &in[c]->curve.keys[k] : NULL;
                v[c] = kk ? kk->value : rest[c];
                lv[c] = kk ? kk->left_value : rest[c];
                rv[c] = kk ? kk->right_value : rest[c];
            }
            for (uint32_t r = 0; r < width; ++r) {
                KlyKeyframe key = ref->curve.keys[k];
                float a = off[r], l = off[r], rr = off[r];
                for (uint32_t c = 0; c < width; ++c) a += m[r][c] * v[c], l += m[r][c] * lv[c], rr += m[r][c] * rv[c];
                key.value = a, key.left_value = l, key.right_value = rr;
                kly_fcurve_push(&dst[r]->curve, key);
            }
        }
        for (uint32_t c = 0; c < width; ++c) kly_fcurve_finish(&dst[c]->curve);
        return 0;
    }
    /* resample: every key time plus the frame grid */
    float t0 = 1e30f, t1 = -1e30f;
    for (uint32_t c = 0; c < width; ++c)
        if (in[c]) {
            float a, b;
            kly_fcurve_range(&in[c]->curve, &a, &b);
            t0 = fminf(t0, a), t1 = fmaxf(t1, b);
        }
    uint32_t cap = 4096, n = 0;
    float *times = kly_alloc(sizeof(float) * cap);
    for (uint32_t c = 0; c < width; ++c)
        if (in[c]) curve_times(&in[c]->curve, times, &n, cap);
    float step = 1.0f / (fps > 0 ? fps : 30.0f);
    for (float t = t0; t < t1 && n < cap; t += step) {
        bool have = false;
        for (uint32_t i = 0; i < n; ++i) have = have || fabsf(times[i] - t) < 1e-4f;
        if (!have) times[n++] = t;
    }
    qsort(times, n, sizeof(float), cmp_float);
    for (uint32_t i = 0; i < n; ++i) {
        float v[4];
        for (uint32_t c = 0; c < width; ++c) v[c] = in[c] ? kly_fcurve_eval(&in[c]->curve, times[i]) : rest[c];
        for (uint32_t r = 0; r < width; ++r) {
            float a = off[r];
            for (uint32_t c = 0; c < width; ++c) a += m[r][c] * v[c];
            kly_fcurve_push(&dst[r]->curve, kly_keyframe_interp(times[i], a, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
        }
    }
    for (uint32_t c = 0; c < width; ++c) kly_fcurve_finish(&dst[c]->curve);
    kly_free(times);
    return 1;
}

static void copy_channel_as(KlyClip *out, const KlyChannel *ch, const char *path) {
    KlyChannel *d = kly_clip_channel(out, path, ch->index);
    kly_fcurve_free(&d->curve);
    kly_fcurve_copy(&d->curve, &ch->curve);
    d->rotation_mode = ch->rotation_mode;
    if (ch->group) {
        kly_free(d->group);
        d->group = kly_strdup(ch->group);
    }
}

bool kly_char_retarget_clip(const KlyClip *src, const KlyCharRetargetDesc *desc_in, KlyClip *out,
                            KlyCharRetargetReport *report) {
    KlyCharRetargetReport rep = { 0 };
    KlyCharRetargetDesc desc = desc_in ? *desc_in : (KlyCharRetargetDesc){ 0 };
    if (!src || !out) return false;
    kly_clip_init(out, src->name);
    out->guid = desc.guid ? desc.guid : kly_hash_combine(src->guid, kly_hash_cstr("retarget"));
    out->fps = src->fps;
    out->start = src->start;
    out->end = src->end;
    out->flags = src->flags & ~(uint32_t)KLY_CLIP_READ_ONLY;
    for (uint32_t i = 0; i < src->events.len; ++i) {
        const KlyClipEvent *e = &src->events.data[i];
        kly_clip_add_event(out, e->time, e->name, e->payload, e->value);
    }
    for (uint32_t i = 0; i < src->markers.len; ++i) kly_clip_add_marker(out, src->markers.data[i].time, src->markers.data[i].name);

    /* hip heights for translation scaling */
    float ratio = 1.0f;
    int32_t ts_hips = desc.target ? kly_skeleton_find(desc.target, "Hips") : -1;
    if (desc.source && desc.target && ts_hips >= 0) {
        int32_t sh = -1;
        for (uint32_t b = 0; b < kly_skeleton_bone_count(desc.source); ++b) {
            const char *m = map_bone_name(&desc, kly_skeleton_bone(desc.source, b)->name);
            if (m && !strcmp(m, "Hips")) {
                sh = (int32_t)b;
                break;
            }
        }
        if (sh >= 0) {
            float hs = kly_skeleton_bone(desc.source, (uint32_t)sh)->rest_model.m[13];
            float ht = kly_skeleton_bone(desc.target, (uint32_t)ts_hips)->rest_model.m[13];
            if (hs > 1e-4f && ht > 1e-4f) ratio = ht / hs;
        }
    }

    /* per target bone: its source bone and K = Q_s(s)^-1 * C * Q_t(b), C
     * turning the target's rest bone direction onto the source's */
    int32_t src_of[KLY_SKELETON_MAX_BONES > 256 ? 256 : KLY_SKELETON_MAX_BONES];
    KlyQuat K[256];
    uint32_t tn = desc.target ? kly_skeleton_bone_count(desc.target) : 0;
    if (tn > 256) tn = 256;
    for (uint32_t b = 0; b < tn; ++b) src_of[b] = -1, K[b] = kly_quat_identity();
    for (uint32_t b = 0; desc.source && b < kly_skeleton_bone_count(desc.source); ++b) {
        const char *m = map_bone_name(&desc, kly_skeleton_bone(desc.source, b)->name);
        int32_t t = m ? kly_skeleton_find(desc.target, m) : -1;
        if (t >= 0 && (uint32_t)t < tn && src_of[t] < 0) src_of[t] = (int32_t)b;
    }
    for (uint32_t b = 0; b < tn; ++b) {
        const KlyBone *tbone = kly_skeleton_bone(desc.target, b);
        KlyQuat C = tbone->parent >= 0 ? C_of_parent(K, src_of, desc.source, desc.target, tbone->parent) : kly_quat_identity();
        KlyVec3 ds, dt;
        if (src_of[b] >= 0 && !desc.no_direction_match && rest_dir(desc.source, src_of[b], &ds) && rest_dir(desc.target, (int32_t)b, &dt))
            C = kly_quat_from_to(dt, ds);
        else if (desc.no_direction_match)
            C = kly_quat_identity();
        K[b] = kly_quat_mul(kly_quat_mul(kly_quat_conj(rest_model_rot(desc.source, src_of[b])), C), rest_model_rot(desc.target, (int32_t)b));
    }

    uint8_t *done = kly_calloc(src->channels.len + 1, 1);
    for (uint32_t ci = 0; ci < src->channels.len; ++ci) {
        if (done[ci]) continue;
        const KlyChannel *ch = &src->channels.data[ci];
        char bname[96];
        const char *prop;
        if (starts(ch->path, "morph:")) {
            done[ci] = 1;
            bool found;
            const char *names[2];
            uint32_t nn;
            const char *t = pair_lookup(&desc, ch->path + 6, &found);
            if (found) names[0] = t, nn = t ? 1 : 0;
            else nn = kly_char_retarget_morph(ch->path + 6, names, 2);
            if (!nn) {
                rep.morphs_dropped++;
                continue;
            }
            for (uint32_t k = 0; k < nn; ++k) {
                char p[128];
                snprintf(p, sizeof p, "morph:%s", names[k]);
                copy_channel_as(out, ch, p);
            }
            rep.morphs_mapped++;
            continue;
        }
        if (!split_bone_path(ch->path, bname, sizeof bname, &prop)) {
            done[ci] = 1;
            copy_channel_as(out, ch, ch->path);
            continue;
        }
        const char *dst = map_bone_name(&desc, bname);
        /* every channel of this bone */
        const KlyChannel *rot[4] = { 0 }, *loc[3] = { 0 };
        for (uint32_t cj = ci; cj < src->channels.len; ++cj) {
            const KlyChannel *o = &src->channels.data[cj];
            char on[96];
            const char *op;
            if (done[cj] || !split_bone_path(o->path, on, sizeof on, &op) || strcmp(on, bname) != 0) continue;
            if (!dst) {
                done[cj] = 1;
                continue;
            }
            if (!strcmp(op, "rot") && o->index < 4) rot[o->index] = o, done[cj] = 1;
            else if (!strcmp(op, "loc") && o->index < 3) loc[o->index] = o, done[cj] = 1;
        }
        if (!dst) {
            rep.bones_dropped++;
            done[ci] = 1;
            continue;
        }
        rep.bones_mapped++;
        int32_t sb = desc.source ? kly_skeleton_find(desc.source, bname) : -1;
        int32_t tb = desc.target ? kly_skeleton_find(desc.target, dst) : -1;
        int32_t sp = sb >= 0 ? kly_skeleton_bone(desc.source, (uint32_t)sb)->parent : -1;
        int32_t tp = tb >= 0 ? kly_skeleton_bone(desc.target, (uint32_t)tb)->parent : -1;
        /* A = K(tp)^-1 Q_s(src(tp))^-1 Q_s(sp) when the target parent has a
         * source counterpart, else Q_t(tp)^-1 Q_s(sp); B = K(tb) */
        KlyQuat A, B = tb >= 0 ? K[tb] : kly_quat_mul(kly_quat_conj(rest_model_rot(desc.source, sb)), kly_quat_identity());
        if (tp >= 0 && src_of[tp] >= 0)
            A = kly_quat_mul(kly_quat_mul(kly_quat_conj(K[tp]), kly_quat_conj(rest_model_rot(desc.source, src_of[tp]))),
                             rest_model_rot(desc.source, sp));
        else
            A = kly_quat_mul(kly_quat_conj(rest_model_rot(desc.target, tp)), rest_model_rot(desc.source, sp));
        if (tb >= 0 && src_of[tb] < 0) B = kly_quat_mul(kly_quat_conj(rest_model_rot(desc.source, sb)), rest_model_rot(desc.target, tb));
        /* parentless bones: from the source's facing, into the target's */
        if (sp < 0) A = kly_quat_mul(A, kly_quat_conj(skel_facing(desc.source)));
        if (tp < 0 && tb >= 0) A = kly_quat_mul(skel_facing(desc.target), A);
        char path[128];
        if (rot[0] || rot[1] || rot[2] || rot[3]) {
            float m[4][4], off[4] = { 0 };
            quat_sandwich_matrix(A, B, m);
            KlyQuat r = rest_local_rot(desc.source, sb);
            float rest[4] = { r.x, r.y, r.z, r.w };
            snprintf(path, sizeof path, "bone:%s.rot", dst);
            rep.channels_resampled += transform_channels(out, path, 4, rot, rest, m, off, src->fps);
        }
        bool hips = !strcmp(dst, "Hips");
        if ((loc[0] || loc[1] || loc[2]) && (hips || desc.keep_translations)) {
            /* t = rest_t + ratio * A * (s - rest_s) */
            float m[4][4] = { { 0 } }, off[4] = { 0 }, rest[4] = { 0 };
            KlyVec3 rs = sb >= 0 ? kly_skeleton_bone(desc.source, (uint32_t)sb)->rest.pos : kly_v3(0, 0, 0);
            KlyVec3 rt = tb >= 0 ? kly_skeleton_bone(desc.target, (uint32_t)tb)->rest.pos : rs;
            rest[0] = rs.x, rest[1] = rs.y, rest[2] = rs.z;
            if (sb < 0) {
                /* no source rest: values pass through */
                for (int c = 0; c < 3; ++c) m[c][c] = 1.0f;
            } else {
                for (int c = 0; c < 3; ++c) {
                    KlyVec3 col = kly_v3_scale(kly_quat_rotate(A, kly_v3(c == 0, c == 1, c == 2)), ratio);
                    m[0][c] = col.x, m[1][c] = col.y, m[2][c] = col.z;
                }
                for (int r = 0; r < 3; ++r) off[r] = (&rt.x)[r] - (m[r][0] * rs.x + m[r][1] * rs.y + m[r][2] * rs.z);
            }
            snprintf(path, sizeof path, "bone:%s.loc", dst);
            transform_channels(out, path, 3, loc, rest, m, off, src->fps);
        }
        /* euler, axis-angle and scale channels: renamed as they are */
        for (uint32_t cj = ci; cj < src->channels.len; ++cj) {
            const KlyChannel *o = &src->channels.data[cj];
            char on[96];
            const char *op;
            if (done[cj] || !split_bone_path(o->path, on, sizeof on, &op) || strcmp(on, bname) != 0) continue;
            done[cj] = 1;
            if (!strcmp(op, "loc")) continue;
            snprintf(path, sizeof path, "bone:%s.%s", dst, op);
            copy_channel_as(out, o, path);
        }
    }
    kly_free(done);
    kly_clip_finish(out);
    if (report) *report = rep;
    return true;
}
