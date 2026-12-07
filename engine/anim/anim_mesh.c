/* Skeletons, deformable meshes (skins, morph targets), the CPU deformer and
 * the small rotation math the animation modules share (see anim_mesh.h). */
#include "anim_internal.h"

#include <stdatomic.h>
#include <stdio.h>

#include <math.h>

/* ---- rotation math ---- */

KlyQuat kly_quat_nlerp(KlyQuat a, KlyQuat b, float t) {
    if (kly_quat_dot(a, b) < 0.0f) b = (KlyQuat){ -b.x, -b.y, -b.z, -b.w };
    KlyQuat r = { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t };
    return kly_quat_norm(r);
}

static KlyQuat axis_q(int axis, float a) {
    float s = kly_dsinf(a * 0.5f), c = kly_dcosf(a * 0.5f);
    KlyQuat q = { 0, 0, 0, c };
    if (axis == 0) q.x = s;
    else if (axis == 1) q.y = s;
    else q.z = s;
    return q;
}

/* Axis application order of each euler mode (first applied first). */
static const int euler_order[KLY_ROT_MODE_COUNT][3] = {
    { 0, 1, 2 }, { 0, 1, 2 }, { 0, 2, 1 }, { 1, 0, 2 }, { 1, 2, 0 }, { 2, 0, 1 }, { 2, 1, 0 }, { 0, 1, 2 },
};

KlyQuat kly_quat_from_euler(KlyVec3 e, KlyRotationMode order) {
    if ((unsigned)order >= KLY_ROT_MODE_COUNT || order == KLY_ROT_QUAT || order == KLY_ROT_AXIS_ANGLE) order = KLY_ROT_XYZ;
    const int *o = euler_order[order];
    float ang[3] = { e.x, e.y, e.z };
    /* R = R(o2) * R(o1) * R(o0): o0 applies first */
    KlyQuat q = axis_q(o[0], ang[o[0]]);
    q = kly_quat_mul(axis_q(o[1], ang[o[1]]), q);
    q = kly_quat_mul(axis_q(o[2], ang[o[2]]), q);
    return q;
}

static void quat_to_m3(KlyQuat q, float m[3][3]) {
    float x = q.x, y = q.y, z = q.z, w = q.w;
    m[0][0] = 1 - 2 * (y * y + z * z), m[0][1] = 2 * (x * y - z * w), m[0][2] = 2 * (x * z + y * w);
    m[1][0] = 2 * (x * y + z * w), m[1][1] = 1 - 2 * (x * x + z * z), m[1][2] = 2 * (y * z - x * w);
    m[2][0] = 2 * (x * z - y * w), m[2][1] = 2 * (y * z + x * w), m[2][2] = 1 - 2 * (x * x + y * y);
}

KlyVec3 kly_quat_to_euler(KlyQuat q, KlyRotationMode order) {
    if ((unsigned)order >= KLY_ROT_MODE_COUNT || order == KLY_ROT_QUAT || order == KLY_ROT_AXIS_ANGLE) order = KLY_ROT_XYZ;
    float m[3][3]; /* m[row][col] */
    quat_to_m3(kly_quat_norm(q), m);
    const int *o = euler_order[order];
    int i = o[0], j = o[1], k = o[2];
    /* R = Rk * Rj * Ri; parity of the permutation (i, j, k) */
    float sign = ((j - i + 3) % 3 == 1) ? 1.0f : -1.0f;
    float ang[3];
    float sj = -sign * m[k][i];
    sj = sj > 1 ? 1 : sj < -1 ? -1 : sj;
    ang[j] = kly_dasinf(sj);
    if (fabsf(sj) < 0.9999999f) {
        ang[i] = kly_datan2f(sign * m[k][j], m[k][k]);
        ang[k] = kly_datan2f(sign * m[j][i], m[i][i]);
    } else { /* gimbal lock: put everything into the first axis */
        ang[k] = 0.0f;
        ang[i] = kly_datan2f(-sign * m[j][k], m[j][j]);
    }
    return kly_v3(ang[0], ang[1], ang[2]);
}

KlyQuat kly_quat_from_mat4(KlyMat4 m) {
    KlyVec3 x = kly_v3_norm(kly_v3(m.m[0], m.m[1], m.m[2]));
    KlyVec3 y = kly_v3(m.m[4], m.m[5], m.m[6]);
    y = kly_v3_norm(kly_v3_sub(y, kly_v3_scale(x, kly_v3_dot(x, y))));
    KlyVec3 z = kly_v3_cross(x, y); /* right-handed; mirroring is the caller's (scale sign) */
    float tr = x.x + y.y + z.z;
    KlyQuat q;
    if (tr > 0) {
        float s = sqrtf(tr + 1.0f) * 2;
        q = (KlyQuat){ (y.z - z.y) / s, (z.x - x.z) / s, (x.y - y.x) / s, 0.25f * s };
    } else if (x.x > y.y && x.x > z.z) {
        float s = sqrtf(1.0f + x.x - y.y - z.z) * 2;
        q = (KlyQuat){ 0.25f * s, (y.x + x.y) / s, (z.x + x.z) / s, (y.z - z.y) / s };
    } else if (y.y > z.z) {
        float s = sqrtf(1.0f + y.y - x.x - z.z) * 2;
        q = (KlyQuat){ (y.x + x.y) / s, 0.25f * s, (z.y + y.z) / s, (z.x - x.z) / s };
    } else {
        float s = sqrtf(1.0f + z.z - x.x - y.y) * 2;
        q = (KlyQuat){ (z.x + x.z) / s, (z.y + y.z) / s, 0.25f * s, (x.y - y.x) / s };
    }
    return kly_quat_norm(q);
}

KlyTransform kly_transform_from_mat4(KlyMat4 m) {
    KlyTransform t;
    t.pos = kly_v3(m.m[12], m.m[13], m.m[14]);
    KlyVec3 cx = kly_v3(m.m[0], m.m[1], m.m[2]), cy = kly_v3(m.m[4], m.m[5], m.m[6]), cz = kly_v3(m.m[8], m.m[9], m.m[10]);
    t.scale = kly_v3(kly_v3_len(cx), kly_v3_len(cy), kly_v3_len(cz));
    if (kly_v3_dot(kly_v3_cross(cx, cy), cz) < 0.0f) { /* mirrored: negate x */
        t.scale.x = -t.scale.x;
        cx = kly_v3_neg(cx);
    }
    KlyMat4 r = kly_mat4_identity();
    KlyVec3 cols[3] = { cx, cy, cz };
    float sc[3] = { fabsf(t.scale.x), t.scale.y, t.scale.z };
    for (int c = 0; c < 3; c++) {
        float s = sc[c] > 0 ? 1.0f / sc[c] : 0.0f;
        r.m[c * 4 + 0] = cols[c].x * s, r.m[c * 4 + 1] = cols[c].y * s, r.m[c * 4 + 2] = cols[c].z * s;
    }
    t.rot = kly_quat_from_mat4(r);
    return t;
}

KlyQuat kly_quat_from_to(KlyVec3 a, KlyVec3 b) {
    a = kly_v3_norm(a);
    b = kly_v3_norm(b);
    float d = kly_v3_dot(a, b);
    if (d >= 1.0f - 1e-7f) return kly_quat_identity();
    if (d <= -1.0f + 1e-7f) {
        KlyVec3 ax = fabsf(a.x) < 0.9f ? kly_v3(1, 0, 0) : kly_v3(0, 1, 0);
        ax = kly_v3_norm(kly_v3_cross(a, ax));
        return (KlyQuat){ ax.x, ax.y, ax.z, 0.0f };
    }
    KlyVec3 c = kly_v3_cross(a, b);
    return kly_quat_norm((KlyQuat){ c.x, c.y, c.z, 1.0f + d });
}

KlyTransform kly_transform_mul(KlyTransform p, KlyTransform c) {
    KlyTransform r;
    r.pos = kly_v3_add(p.pos, kly_quat_rotate(p.rot, kly_v3_mul(p.scale, c.pos)));
    r.rot = kly_quat_norm(kly_quat_mul(p.rot, c.rot));
    r.scale = kly_v3_mul(p.scale, c.scale);
    return r;
}

KlyTransform kly_transform_inverse(KlyTransform t) {
    KlyTransform r;
    r.rot = kly_quat_conj(t.rot);
    r.scale = kly_v3(t.scale.x != 0 ? 1.0f / t.scale.x : 0, t.scale.y != 0 ? 1.0f / t.scale.y : 0,
                     t.scale.z != 0 ? 1.0f / t.scale.z : 0);
    r.pos = kly_v3_mul(r.scale, kly_quat_rotate(r.rot, kly_v3_neg(t.pos)));
    return r;
}

/* ---- skeletons ---- */

struct KlySkeleton {
    KlyBone *bones;
    uint32_t count;
    uint32_t *children;
    KlyMap by_name;      /* interned name pointer hash -> index + 1 */
    uint64_t hash;
};

static uint64_t name_key(const char *interned) { return kly_hash_cstr(interned); }

KlySkeleton *kly_skeleton_create(const KlyBoneDesc *bones, uint32_t count) {
    if (!count || count > KLY_SKELETON_MAX_BONES) {
        kly_log_error("anim: skeleton needs 1..%u bones (%u)", KLY_SKELETON_MAX_BONES, count);
        return NULL;
    }
    KlySkeleton *s = KLY_NEW(KlySkeleton);
    s->count = count;
    s->bones = KLY_NEW_ARRAY(KlyBone, count);
    s->children = KLY_NEW_ARRAY(uint32_t, count);
    for (uint32_t i = 0; i < count; i++) {
        const KlyBoneDesc *d = &bones[i];
        if (!d->name || !d->name[0] || d->parent >= (int32_t)i || d->parent < -1) {
            kly_log_error("anim: bone %u: empty name or parent %d not before it", i, d->parent);
            kly_skeleton_destroy(s);
            return NULL;
        }
        KlyBone *b = &s->bones[i];
        b->name = kly_intern_c(d->name);
        if (!kly_map_set(&s->by_name, name_key(b->name), i + 1)) {
            kly_log_error("anim: duplicate bone name \"%s\"", d->name);
            kly_skeleton_destroy(s);
            return NULL;
        }
        b->parent = d->parent;
        b->rest = d->rest;
        b->rest.rot = kly_quat_norm(d->rest.rot);
        b->tail = d->tail;
        b->rotation_mode = d->rotation_mode < KLY_ROT_MODE_COUNT ? d->rotation_mode : KLY_ROT_QUAT;
        b->flags = d->flags;
        KlyMat4 local = kly_transform_matrix(b->rest);
        b->rest_model = b->parent >= 0 ? kly_mat4_mul(s->bones[b->parent].rest_model, local) : local;
        b->rest_model_inverse = kly_mat4_inverse(b->rest_model);
    }
    /* children grouped per parent (in index order) */
    uint32_t n = 0;
    for (uint32_t p = 0; p < count; p++) {
        s->bones[p].first_child = n;
        for (uint32_t c = p + 1; c < count; c++)
            if (s->bones[c].parent == (int32_t)p) s->children[n++] = c;
        s->bones[p].child_count = n - s->bones[p].first_child;
    }
    /* derived tails: towards the first child, else 10% of the parent's length on +Y */
    for (uint32_t i = 0; i < count; i++) {
        KlyBone *b = &s->bones[i];
        if (kly_v3_len2(b->tail) > 0) continue;
        if (b->child_count) {
            const KlyBone *c = &s->bones[s->children[b->first_child]];
            KlyVec3 head = c->rest.pos;
            b->tail = kly_v3_len2(head) > 1e-12f ? head : kly_v3(0, 0.1f, 0);
        } else {
            float pl = b->parent >= 0 ? s->bones[b->parent].length : 1.0f;
            b->tail = kly_v3(0, fmaxf(pl * 0.1f, 1e-3f), 0);
        }
    }
    uint64_t h = 0x736b656cull;
    for (uint32_t i = 0; i < count; i++) {
        KlyBone *b = &s->bones[i];
        b->length = kly_v3_len(b->tail);
        h = kly_hash_combine(h, kly_hash_cstr(b->name));
        float f[13] = { b->rest.pos.x, b->rest.pos.y, b->rest.pos.z, b->rest.rot.x, b->rest.rot.y, b->rest.rot.z,
                        b->rest.rot.w, b->rest.scale.x, b->rest.scale.y, b->rest.scale.z, b->tail.x, b->tail.y, b->tail.z };
        int32_t pi[3] = { b->parent, (int32_t)b->rotation_mode, (int32_t)b->flags };
        h = kly_hash_bytes(pi, sizeof pi, kly_hash_bytes(f, sizeof f, h));
    }
    s->hash = h;
    return s;
}

void kly_skeleton_destroy(KlySkeleton *s) {
    if (!s) return;
    kly_free(s->bones);
    kly_free(s->children);
    kly_map_free(&s->by_name);
    kly_free(s);
}

uint32_t kly_skeleton_bone_count(const KlySkeleton *s) { return s ? s->count : 0; }
const KlyBone *kly_skeleton_bone(const KlySkeleton *s, uint32_t i) { return s && i < s->count ? &s->bones[i] : NULL; }
const KlyBone *kly_skeleton_bones(const KlySkeleton *s) { return s ? s->bones : NULL; }
const uint32_t *kly_skeleton_children(const KlySkeleton *s) { return s ? s->children : NULL; }
uint64_t kly_skeleton_hash(const KlySkeleton *s) { return s ? s->hash : 0; }

int32_t kly_skeleton_find(const KlySkeleton *s, const char *name) {
    if (!s || !name) return -1;
    uint64_t v;
    if (!kly_map_get(&s->by_name, name_key(kly_intern_c(name)), &v)) return -1;
    int32_t i = (int32_t)v - 1;
    return strcmp(s->bones[i].name, name) == 0 ? i : -1;
}

bool kly_skeleton_is_descendant(const KlySkeleton *s, uint32_t bone, uint32_t ancestor) {
    if (!s || bone >= s->count) return false;
    for (int32_t b = (int32_t)bone; b >= 0; b = s->bones[b].parent)
        if ((uint32_t)b == ancestor) return true;
    return false;
}

static bool is_sep(char c) { return c == '.' || c == '_' || c == '-' || c == ' '; }

/* "Left" -> "Right" keeping the case style of the original word. */
static void side_word(const char *word, size_t n, bool to_right, char *out) {
    const char *w = to_right ? "right" : "left";
    size_t len = strlen(w);
    bool upper_all = n > 1 && word[0] >= 'A' && word[0] <= 'Z' && word[1] >= 'A' && word[1] <= 'Z';
    bool upper_first = word[0] >= 'A' && word[0] <= 'Z';
    for (size_t i = 0; i < len; i++) {
        char c = w[i];
        if (upper_all || (i == 0 && upper_first)) c = (char)(c - 'a' + 'A');
        out[i] = c;
    }
    out[len] = 0;
}

static bool word_at(const char *s, size_t n, size_t at, const char *w) {
    size_t len = strlen(w);
    if (at + len > n) return false;
    for (size_t i = 0; i < len; i++) {
        char c = s[at + i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != w[i]) return false;
    }
    return true;
}

bool kly_bone_name_flip(const char *name, char *out, size_t cap) {
    if (!out || !cap) return false;
    out[0] = 0;
    if (!name) return false;
    size_t n = strlen(name);
    /* numeric suffix (".001") */
    size_t base = n;
    while (base > 0 && name[base - 1] >= '0' && name[base - 1] <= '9') base--;
    if (base == n || base == 0 || name[base - 1] != '.') base = n;
    else base--;
    char buf[256];
    if (base >= sizeof buf - 8) {
        snprintf(out, cap, "%s", name);
        return false;
    }
    memcpy(buf, name, base);
    buf[base] = 0;
    bool flipped = false;
    static const char lr[] = "LlRr";
    static const char rl[] = "RrLl";
    if (base >= 2 && is_sep(buf[base - 2]) && strchr(lr, buf[base - 1])) {
        buf[base - 1] = rl[strchr(lr, buf[base - 1]) - lr];
        flipped = true;
    } else if (base >= 2 && is_sep(buf[1]) && strchr(lr, buf[0])) {
        buf[0] = rl[strchr(lr, buf[0]) - lr];
        flipped = true;
    } else {
        char tmp[256], word[8];
        size_t wl = 0, at = 0;
        bool right = false;
        if (word_at(buf, base, 0, "right")) wl = 5, at = 0, right = true;
        else if (word_at(buf, base, 0, "left")) wl = 4, at = 0;
        else if (base >= 5 && word_at(buf, base, base - 5, "right")) wl = 5, at = base - 5, right = true;
        else if (base >= 4 && word_at(buf, base, base - 4, "left")) wl = 4, at = base - 4;
        if (wl) {
            side_word(buf + at, wl, !right, word);
            snprintf(tmp, sizeof tmp, "%.*s%s%s", (int)at, buf, word, buf + at + wl);
            snprintf(buf, sizeof buf, "%s", tmp);
            flipped = true;
        }
    }
    snprintf(out, cap, "%s%s", buf, name + base);
    return flipped;
}

/* ---- meshes ---- */

struct KlyAnimMesh {
    char *name;
    uint64_t id;
    uint32_t vertex_count, index_count, submesh_count;
    KlyVec3 *positions, *normals;
    KlyVec4 *tangents;
    KlyVec2 *uvs;
    KlyVec2 *uvs1;    /* optional: second UV set */
    KlyVec4 *colors;  /* optional: vertex colours */
    uint32_t *indices;
    KlySubmesh *submeshes;
    KlyVertexSkin *skin, *skin2; /* skin2: influences 5-8, NULL when four are enough */
    uint32_t joint_count;
    const char **joint_names;  /* interned */
    KlyMat4 *inverse_binds;    /* NULL = from the skeleton */
    KlyAabb *joint_bounds;     /* max(joint_count, 1), mesh space */
    KlyAabb rest_bounds;
    /* centres of rotation (KlyAnimMeshDesc.centers), NULL if none; their
     * bounds per joint like joint_bounds, and the farthest a rest vertex
     * sits from its centre (kly_anim_deformed_bounds) */
    KlyVec3 *centers;
    KlyAabb *center_bounds;
    float center_reach;
    uint32_t morph_count;
    KlyMorphTarget *morphs;
    uint32_t *morph_offsets;   /* vertex_count + 1 */
    KlyMorphEntry *morph_entries;
    uint64_t hash, hash_rest;  /* hash_rest: all but the positions */
    KlyAnimMeshRevision rev;   /* kly_anim_mesh_assign */
};

uint64_t kly_anim_mesh_id(uint64_t model_guid, uint32_t mesh_index) {
    return kly_hash_combine(kly_hash_combine(model_guid, 0x6d657368ull), mesh_index) | 1u;
}

static void *dup_array(const void *src, size_t n, size_t elem) {
    if (!src || !n) return NULL;
    void *p = kly_alloc(n * elem);
    memcpy(p, src, n * elem);
    return p;
}

typedef struct MorphTmp {
    uint32_t count;
    uint32_t *idx;
    KlyVec3 *dp, *dn, *dt;
} MorphTmp;

/* Dense delta of target t at vertex v (zero if absent). */
static void dense_from(const KlyMorphTargetDesc *d, uint32_t vc, KlyVec3 *dp, KlyVec3 *dn, KlyVec3 *dt) {
    uint32_t n = d->indices ? d->count : vc;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t v = d->indices ? d->indices[i] : i;
        dp[v] = d->positions[i];
        if (d->normals) dn[v] = d->normals[i];
        if (d->tangents) dt[v] = d->tangents[i];
    }
}

/* A sparse target with ascending indices, relative to the basis and
 * without a vertex group: its entries are taken as they are (the dense
 * path below gives the same, at the cost of the whole vertex range). */
static bool sparse_plain(const KlyMorphTargetDesc *d) {
    if (!d->indices || d->relative_to >= 0 || d->vertex_weights) return false;
    for (uint32_t i = 1; i < d->count; i++)
        if (d->indices[i] <= d->indices[i - 1]) return false;
    return true;
}

static void target_head(KlyMorphTarget *mt, const KlyMorphTargetDesc *d) {
    mt->name = kly_intern_c(d->name);
    mt->slider_min = d->slider_min, mt->slider_max = d->slider_max;
    if (mt->slider_min == 0 && mt->slider_max == 0) mt->slider_max = 1.0f;
    mt->default_weight = d->default_weight;
    mt->relative_to = d->relative_to;
    mt->driver_count = d->driver_count;
    for (uint32_t k = 0; k < d->driver_count; k++) mt->drivers[k] = d->drivers[k];
}

static void sparse_target(KlyMorphTarget *mt, const KlyMorphTargetDesc *d, uint32_t *counts) {
    bool has_n = d->normals != NULL, has_t = d->tangents != NULL;
    uint32_t n = 0;
    for (uint32_t i = 0; i < d->count; i++)
        if (kly_v3_len2(d->positions[i]) > 0 || (has_n && kly_v3_len2(d->normals[i]) > 0) || (has_t && kly_v3_len2(d->tangents[i]) > 0)) n++;
    target_head(mt, d);
    mt->count = n;
    uint32_t *idx = KLY_NEW_ARRAY(uint32_t, n ? n : 1);
    KlyVec3 *op = KLY_NEW_ARRAY(KlyVec3, n ? n : 1);
    KlyVec3 *on = has_n ? KLY_NEW_ARRAY(KlyVec3, n ? n : 1) : NULL;
    KlyVec3 *ot = has_t ? KLY_NEW_ARRAY(KlyVec3, n ? n : 1) : NULL;
    n = 0;
    for (uint32_t i = 0; i < d->count; i++) {
        KlyVec3 p = d->positions[i], nn = has_n ? d->normals[i] : kly_v3(0, 0, 0), tt = has_t ? d->tangents[i] : kly_v3(0, 0, 0);
        if (!(kly_v3_len2(p) > 0 || (has_n && kly_v3_len2(nn) > 0) || (has_t && kly_v3_len2(tt) > 0))) continue;
        idx[n] = d->indices[i];
        op[n] = p;
        if (on) on[n] = nn;
        if (ot) ot[n] = tt;
        mt->max_offset = fmaxf(mt->max_offset, kly_v3_len(p));
        counts[d->indices[i]]++;
        n++;
    }
    mt->indices = idx, mt->positions = op, mt->normals = on, mt->tangents = ot;
}

void kly_anim_mesh_destroy(KlyAnimMesh *m) {
    if (!m) return;
    kly_free(m->name);
    kly_free(m->positions);
    kly_free(m->normals);
    kly_free(m->tangents);
    kly_free(m->uvs);
    kly_free(m->uvs1);
    kly_free(m->colors);
    kly_free(m->indices);
    kly_free(m->submeshes);
    kly_free(m->skin);
    kly_free(m->skin2);
    kly_free(m->joint_names);
    kly_free(m->inverse_binds);
    kly_free(m->joint_bounds);
    kly_free(m->centers);
    kly_free(m->center_bounds);
    for (uint32_t i = 0; i < m->morph_count; i++) {
        kly_free((void *)m->morphs[i].indices);
        kly_free((void *)m->morphs[i].positions);
        kly_free((void *)m->morphs[i].normals);
        kly_free((void *)m->morphs[i].tangents);
    }
    kly_free(m->morphs);
    kly_free(m->morph_offsets);
    kly_free(m->morph_entries);
    kly_free(m);
}

KlyAnimMesh *kly_anim_mesh_create(const KlyAnimMeshDesc *desc) {
    const KlyMeshData *g = &desc->geometry;
    uint32_t vc = g->vertex_count;
    if (!g->positions || !vc || !g->indices || g->index_count % 3) {
        kly_log_error("anim: mesh %s: missing positions or indices", desc->name ? desc->name : "");
        return NULL;
    }
    for (uint32_t i = 0; i < g->index_count; i++)
        if (g->indices[i] >= vc) {
            kly_log_error("anim: mesh %s: index out of range", desc->name ? desc->name : "");
            return NULL;
        }
    for (uint32_t s = 0; s < g->submesh_count && g->submeshes; s++)
        if ((uint64_t)g->submeshes[s].first_index + g->submeshes[s].index_count > g->index_count) {
            kly_log_error("anim: mesh %s: submesh out of range", desc->name ? desc->name : "");
            return NULL;
        }
    const KlySkinDesc *sk = &desc->joints;
    if (sk->joint_count > KLY_ANIM_MAX_JOINTS || desc->morph_count > KLY_ANIM_MAX_MORPHS ||
        (sk->joint_count && !sk->joint_names)) {
        kly_log_error("anim: mesh %s: too many joints or morphs", desc->name ? desc->name : "");
        return NULL;
    }
    for (int stream = 0; stream < 2; stream++) {
        const KlyVertexSkin *sd = stream ? (desc->skin ? desc->skin2 : NULL) : desc->skin;
        for (uint32_t v = 0; sd && v < vc; v++)
            for (int k = 0; k < 4; k++)
                if (sd[v].weights[k] != 0.0f && sd[v].joints[k] >= KLY_MAX(sk->joint_count, 1u)) {
                    kly_log_error("anim: mesh %s: vertex %u uses joint %u of %u", desc->name ? desc->name : "", v,
                                  sd[v].joints[k], sk->joint_count);
                    return NULL;
                }
    }
    if (desc->centers) {
        bool bad = !desc->skin;
        for (uint32_t v = 0; v < vc && !bad; v++)
            bad = !isfinite(desc->centers[v].x) || !isfinite(desc->centers[v].y) || !isfinite(desc->centers[v].z);
        if (bad) {
            kly_log_error("anim: mesh %s: centres of rotation need skin and finite values", desc->name ? desc->name : "");
            return NULL;
        }
    }
    for (uint32_t t = 0; t < desc->morph_count; t++) {
        const KlyMorphTargetDesc *d = &desc->morphs[t];
        if (!d->positions || (d->indices && d->count > vc) || d->relative_to == (int32_t)t ||
            d->relative_to >= (int32_t)desc->morph_count || d->relative_to < -1 || !d->name) {
            kly_log_error("anim: mesh %s: bad morph target %u", desc->name ? desc->name : "", t);
            return NULL;
        }
        bool bad_driver = d->driver_count > KLY_MORPH_MAX_DRIVERS;
        for (uint32_t k = 0; k < d->driver_count && !bad_driver; k++) {
            const KlyMorphDriver *dr = &d->drivers[k];
            int32_t p = dr->target;
            bad_driver = p < 0 || p >= (int32_t)desc->morph_count || p == (int32_t)t || desc->morphs[p].driver_count ||
                         !isfinite(dr->lo) || !isfinite(dr->peak) || !isfinite(dr->hi) ||
                         (dr->peak != 0.0f && !(dr->lo < dr->peak && dr->peak < (dr->hi > 0.0f ? dr->hi : 1.0f)));
        }
        if (bad_driver) {
            kly_log_error("anim: mesh %s: morph %s has bad drivers", desc->name ? desc->name : "", d->name ? d->name : "");
            return NULL;
        }
        for (uint32_t i = 0; d->indices && i < d->count; i++)
            if (d->indices[i] >= vc) {
                kly_log_error("anim: mesh %s: morph %s index out of range", desc->name ? desc->name : "", d->name);
                return NULL;
            }
        for (uint32_t u = 0; u < t; u++)
            if (strcmp(desc->morphs[u].name, d->name) == 0) {
                kly_log_error("anim: mesh %s: duplicate morph %s", desc->name ? desc->name : "", d->name);
                return NULL;
            }
    }

    KlyAnimMesh *m = KLY_NEW(KlyAnimMesh);
    static _Atomic uint64_t serials;
    m->rev.serial = atomic_fetch_add(&serials, 1) + 1;
    m->name = kly_strdup(desc->name ? desc->name : "");
    m->id = desc->id;
    m->vertex_count = vc;
    m->index_count = g->index_count;
    m->positions = dup_array(g->positions, vc, sizeof(KlyVec3));
    m->normals = KLY_NEW_ARRAY(KlyVec3, vc);
    m->tangents = KLY_NEW_ARRAY(KlyVec4, vc);
    m->uvs = KLY_NEW_ARRAY(KlyVec2, vc);
    for (uint32_t v = 0; v < vc; v++) {
        m->normals[v] = g->normals ? g->normals[v] : kly_v3(0, 1, 0);
        m->tangents[v] = g->tangents ? g->tangents[v] : kly_v4(1, 0, 0, 1);
        m->uvs[v] = g->uvs ? g->uvs[v] : kly_v2(0, 0);
    }
    m->uvs1 = dup_array(g->uvs1, vc, sizeof(KlyVec2));
    m->colors = dup_array(g->colors, vc, sizeof(KlyVec4));
    m->indices = dup_array(g->indices, g->index_count, sizeof(uint32_t));
    if (g->submeshes && g->submesh_count) {
        m->submesh_count = g->submesh_count;
        m->submeshes = dup_array(g->submeshes, g->submesh_count, sizeof(KlySubmesh));
    } else {
        m->submesh_count = 1;
        m->submeshes = KLY_NEW(KlySubmesh);
        *m->submeshes = (KlySubmesh){ 0, g->index_count, 0 };
    }
    m->joint_count = sk->joint_count;
    if (sk->joint_count) {
        m->joint_names = (const char **)kly_alloc(sizeof(char *) * sk->joint_count);
        for (uint32_t j = 0; j < sk->joint_count; j++) m->joint_names[j] = kly_intern_c(sk->joint_names[j] ? sk->joint_names[j] : "");
        m->inverse_binds = dup_array(sk->inverse_bind, sk->joint_count, sizeof(KlyMat4));
    }
    if (desc->skin) {
        m->skin = KLY_NEW_ARRAY(KlyVertexSkin, vc);
        if (desc->skin2) m->skin2 = KLY_NEW_ARRAY(KlyVertexSkin, vc);
        for (uint32_t v = 0; v < vc; v++) {
            KlyVertexSkin s = desc->skin[v], s2 = desc->skin2 ? desc->skin2[v] : (KlyVertexSkin){ { 0, 0, 0, 0 }, { 0, 0, 0, 0 } };
            float sum = 0;
            for (int k = 0; k < 4; k++) {
                if (!(s.weights[k] > 0.0f)) s.weights[k] = 0.0f, s.joints[k] = 0;
                if (!(s2.weights[k] > 0.0f)) s2.weights[k] = 0.0f, s2.joints[k] = 0;
                sum += s.weights[k] + s2.weights[k];
            }
            if (sum <= 0.0f) {
                s = (KlyVertexSkin){ { 0, 0, 0, 0 }, { 1, 0, 0, 0 } };
                s2 = (KlyVertexSkin){ { 0, 0, 0, 0 }, { 0, 0, 0, 0 } };
            } else {
                for (int k = 0; k < 4; k++) s.weights[k] /= sum, s2.weights[k] /= sum;
            }
            m->skin[v] = s;
            if (m->skin2) m->skin2[v] = s2;
        }
    }
    /* bounds */
    uint32_t jb = KLY_MAX(m->joint_count, 1u);
    m->joint_bounds = KLY_NEW_ARRAY(KlyAabb, jb);
    for (uint32_t j = 0; j < jb; j++) m->joint_bounds[j] = kly_aabb_empty();
    m->rest_bounds = kly_aabb_empty();
    for (uint32_t v = 0; v < vc; v++) {
        kly_aabb_expand(&m->rest_bounds, m->positions[v]);
        if (!m->skin) {
            kly_aabb_expand(&m->joint_bounds[0], m->positions[v]);
            continue;
        }
        for (int k = 0; k < 4; k++) {
            if (m->skin[v].weights[k] > 0.0f) kly_aabb_expand(&m->joint_bounds[m->skin[v].joints[k]], m->positions[v]);
            if (m->skin2 && m->skin2[v].weights[k] > 0.0f) kly_aabb_expand(&m->joint_bounds[m->skin2[v].joints[k]], m->positions[v]);
        }
    }
    if (desc->centers) {
        m->centers = dup_array(desc->centers, vc, sizeof(KlyVec3));
        m->center_bounds = KLY_NEW_ARRAY(KlyAabb, jb);
        for (uint32_t j = 0; j < jb; j++) m->center_bounds[j] = kly_aabb_empty();
        for (uint32_t v = 0; v < vc; v++) {
            m->center_reach = fmaxf(m->center_reach, kly_v3_len(kly_v3_sub(m->positions[v], m->centers[v])));
            for (int k = 0; k < 4; k++) {
                if (m->skin[v].weights[k] > 0.0f) kly_aabb_expand(&m->center_bounds[m->skin[v].joints[k]], m->centers[v]);
                if (m->skin2 && m->skin2[v].weights[k] > 0.0f) kly_aabb_expand(&m->center_bounds[m->skin2[v].joints[k]], m->centers[v]);
            }
        }
    }
    /* morphs: effective deltas (relative keys resolved), sparse, sorted */
    m->morph_count = desc->morph_count;
    m->morphs = KLY_NEW_ARRAY(KlyMorphTarget, desc->morph_count ? desc->morph_count : 1);
    KlyVec3 *dp = KLY_NEW_ARRAY(KlyVec3, vc * 3), *dn = dp + vc, *dt = dp + 2 * (size_t)vc;
    KlyVec3 *rp = KLY_NEW_ARRAY(KlyVec3, vc * 3), *rn = rp + vc, *rt = rp + 2 * (size_t)vc;
    uint32_t *counts = KLY_NEW_ARRAY(uint32_t, vc + 1);
    for (uint32_t t = 0; t < desc->morph_count; t++) {
        const KlyMorphTargetDesc *d = &desc->morphs[t];
        if (sparse_plain(d)) {
            sparse_target(&m->morphs[t], d, counts);
            continue;
        }
        memset(dp, 0, sizeof(KlyVec3) * vc * 3);
        dense_from(d, vc, dp, dn, dt);
        if (d->relative_to >= 0) {
            memset(rp, 0, sizeof(KlyVec3) * vc * 3);
            dense_from(&desc->morphs[d->relative_to], vc, rp, rn, rt);
            for (uint32_t v = 0; v < vc; v++) {
                dp[v] = kly_v3_sub(dp[v], rp[v]);
                dn[v] = kly_v3_sub(dn[v], rn[v]);
                dt[v] = kly_v3_sub(dt[v], rt[v]);
            }
        }
        /* Blender's shape-key vertex group: the (relative) delta scaled per vertex */
        if (d->vertex_weights)
            for (uint32_t v = 0; v < vc; v++) {
                float w = isfinite(d->vertex_weights[v]) ? d->vertex_weights[v] : 0.0f;
                dp[v] = kly_v3_scale(dp[v], w), dn[v] = kly_v3_scale(dn[v], w), dt[v] = kly_v3_scale(dt[v], w);
            }
        bool has_n = d->normals || (d->relative_to >= 0 && desc->morphs[d->relative_to].normals);
        bool has_t = d->tangents || (d->relative_to >= 0 && desc->morphs[d->relative_to].tangents);
        uint32_t n = 0;
        for (uint32_t v = 0; v < vc; v++)
            if (kly_v3_len2(dp[v]) > 0 || (has_n && kly_v3_len2(dn[v]) > 0) || (has_t && kly_v3_len2(dt[v]) > 0)) n++;
        KlyMorphTarget *mt = &m->morphs[t];
        target_head(mt, d);
        mt->count = n;
        uint32_t *idx = KLY_NEW_ARRAY(uint32_t, n ? n : 1);
        KlyVec3 *op = KLY_NEW_ARRAY(KlyVec3, n ? n : 1);
        KlyVec3 *on = has_n ? KLY_NEW_ARRAY(KlyVec3, n ? n : 1) : NULL;
        KlyVec3 *ot = has_t ? KLY_NEW_ARRAY(KlyVec3, n ? n : 1) : NULL;
        n = 0;
        for (uint32_t v = 0; v < vc; v++) {
            if (!(kly_v3_len2(dp[v]) > 0 || (has_n && kly_v3_len2(dn[v]) > 0) || (has_t && kly_v3_len2(dt[v]) > 0)))
                continue;
            idx[n] = v;
            op[n] = dp[v];
            if (on) on[n] = dn[v];
            if (ot) ot[n] = dt[v];
            mt->max_offset = fmaxf(mt->max_offset, kly_v3_len(dp[v]));
            counts[v]++;
            n++;
        }
        mt->indices = idx, mt->positions = op, mt->normals = on, mt->tangents = ot;
    }
    /* vertex-major entries, targets in order within a vertex */
    m->morph_offsets = KLY_NEW_ARRAY(uint32_t, vc + 1);
    uint32_t total = 0;
    for (uint32_t v = 0; v < vc; v++) {
        m->morph_offsets[v] = total;
        total += counts[v];
    }
    m->morph_offsets[vc] = total;
    m->morph_entries = KLY_NEW_ARRAY(KlyMorphEntry, total ? total : 1);
    memset(counts, 0, sizeof(uint32_t) * (vc + 1));
    for (uint32_t t = 0; t < m->morph_count; t++) {
        const KlyMorphTarget *mt = &m->morphs[t];
        for (uint32_t i = 0; i < mt->count; i++) {
            uint32_t v = mt->indices[i];
            KlyMorphEntry *e = &m->morph_entries[m->morph_offsets[v] + counts[v]++];
            e->target = t;
            e->dp[0] = mt->positions[i].x, e->dp[1] = mt->positions[i].y, e->dp[2] = mt->positions[i].z;
            KlyVec3 n3 = mt->normals ? mt->normals[i] : kly_v3(0, 0, 0), t3 = mt->tangents ? mt->tangents[i] : kly_v3(0, 0, 0);
            e->dn[0] = n3.x, e->dn[1] = n3.y, e->dn[2] = n3.z;
            e->dt[0] = t3.x, e->dt[1] = t3.y, e->dt[2] = t3.z;
        }
    }
    kly_free(dp);
    kly_free(rp);
    kly_free(counts);
    /* everything but the positions, then the positions on top (an in-place
     * edit of positions hashes them again: kly_anim_mesh_set_positions) */
    uint64_t h = kly_hash_bytes(m->indices, sizeof(uint32_t) * m->index_count, m->id);
    if (m->skin) h = kly_hash_bytes(m->skin, sizeof(KlyVertexSkin) * vc, h);
    if (m->skin2) h = kly_hash_bytes(m->skin2, sizeof(KlyVertexSkin) * vc, h);
    if (m->centers) h = kly_hash_bytes(m->centers, sizeof(KlyVec3) * vc, h);
    if (total) h = kly_hash_bytes(m->morph_entries, sizeof(KlyMorphEntry) * total, h);
    for (uint32_t j = 0; j < m->joint_count; j++) h = kly_hash_combine(h, kly_hash_cstr(m->joint_names[j]));
    m->hash_rest = h;
    m->hash = kly_hash_bytes(m->positions, sizeof(KlyVec3) * vc, h);
    return m;
}

static bool same_array(const void *a, const void *b, size_t n) {
    if (!a || !b) return a == b;
    return memcmp(a, b, n) == 0;
}

#define SWAP_(T, a, b)                                                                                                                     \
    do {                                                                                                                                   \
        T t_ = (a);                                                                                                                        \
        (a) = (b);                                                                                                                         \
        (b) = t_;                                                                                                                          \
    } while (0)

uint32_t kly_anim_mesh_assign(KlyAnimMesh *m, KlyAnimMesh *src) {
    if (!m || !src) return UINT32_MAX;
    if (m == src) return 0;
    uint32_t vc = m->vertex_count;
    bool same = m->id == src->id && vc == src->vertex_count && m->index_count == src->index_count &&
                m->submesh_count == src->submesh_count && m->joint_count == src->joint_count &&
                (m->uvs1 != NULL) == (src->uvs1 != NULL) && (m->colors != NULL) == (src->colors != NULL) &&
                (m->skin != NULL) == (src->skin != NULL) && (m->skin2 != NULL) == (src->skin2 != NULL) &&
                (m->centers != NULL) == (src->centers != NULL) &&
                same_array(m->indices, src->indices, sizeof(uint32_t) * m->index_count) &&
                same_array(m->submeshes, src->submeshes, sizeof(KlySubmesh) * m->submesh_count);
    for (uint32_t j = 0; same && j < m->joint_count; j++) same = m->joint_names[j] == src->joint_names[j]; /* interned */
    if (!same) return UINT32_MAX;
    uint32_t changed = 0;
    if (!same_array(m->positions, src->positions, sizeof(KlyVec3) * vc) || !same_array(m->normals, src->normals, sizeof(KlyVec3) * vc) ||
        !same_array(m->tangents, src->tangents, sizeof(KlyVec4) * vc) || !same_array(m->uvs, src->uvs, sizeof(KlyVec2) * vc) ||
        !same_array(m->uvs1, src->uvs1, sizeof(KlyVec2) * vc) || !same_array(m->colors, src->colors, sizeof(KlyVec4) * vc))
        changed |= KLY_ANIM_MESH_CHANGED_REST;
    if (!same_array(m->skin, src->skin, sizeof(KlyVertexSkin) * vc) || !same_array(m->skin2, src->skin2, sizeof(KlyVertexSkin) * vc) ||
        !same_array(m->centers, src->centers, sizeof(KlyVec3) * vc))
        changed |= KLY_ANIM_MESH_CHANGED_SKIN;
    if ((m->inverse_binds != NULL) != (src->inverse_binds != NULL) ||
        !same_array(m->inverse_binds, src->inverse_binds, sizeof(KlyMat4) * m->joint_count))
        changed |= KLY_ANIM_MESH_CHANGED_BINDS;
    bool morphs_same = m->morph_count == src->morph_count &&
                       same_array(m->morph_offsets, src->morph_offsets, sizeof(uint32_t) * (vc + 1)) &&
                       same_array(m->morph_entries, src->morph_entries, sizeof(KlyMorphEntry) * m->morph_offsets[vc]);
    for (uint32_t t = 0; morphs_same && t < m->morph_count; t++) {
        const KlyMorphTarget *a = &m->morphs[t], *b = &src->morphs[t];
        morphs_same = a->name == b->name && a->slider_min == b->slider_min && a->slider_max == b->slider_max &&
                      a->default_weight == b->default_weight && a->relative_to == b->relative_to &&
                      a->driver_count == b->driver_count && memcmp(a->drivers, b->drivers, sizeof a->drivers) == 0;
    }
    if (!morphs_same) changed |= KLY_ANIM_MESH_CHANGED_MORPHS;
    /* the arrays change hands (src goes with the old ones) */
    SWAP_(KlyVec3 *, m->positions, src->positions);
    SWAP_(KlyVec3 *, m->normals, src->normals);
    SWAP_(KlyVec4 *, m->tangents, src->tangents);
    SWAP_(KlyVec2 *, m->uvs, src->uvs);
    SWAP_(KlyVec2 *, m->uvs1, src->uvs1);
    SWAP_(KlyVec4 *, m->colors, src->colors);
    SWAP_(KlyVertexSkin *, m->skin, src->skin);
    SWAP_(KlyVertexSkin *, m->skin2, src->skin2);
    SWAP_(KlyMat4 *, m->inverse_binds, src->inverse_binds);
    SWAP_(KlyAabb *, m->joint_bounds, src->joint_bounds);
    SWAP_(KlyVec3 *, m->centers, src->centers);
    SWAP_(KlyAabb *, m->center_bounds, src->center_bounds);
    m->center_reach = src->center_reach;
    SWAP_(KlyMorphTarget *, m->morphs, src->morphs);
    SWAP_(uint32_t *, m->morph_offsets, src->morph_offsets);
    SWAP_(KlyMorphEntry *, m->morph_entries, src->morph_entries);
    uint32_t mc = m->morph_count;
    m->morph_count = src->morph_count, src->morph_count = mc;
    m->rest_bounds = src->rest_bounds;
    m->hash = src->hash;
    m->hash_rest = src->hash_rest;
    if (changed) {
        m->rev.all++;
        if (changed & KLY_ANIM_MESH_CHANGED_REST) m->rev.rest++;
        if (changed & KLY_ANIM_MESH_CHANGED_SKIN) m->rev.skin++;
        if (changed & KLY_ANIM_MESH_CHANGED_MORPHS) m->rev.morphs++;
    }
    kly_anim_mesh_destroy(src);
    return changed;
}

KlyAnimMeshRevision kly_anim_mesh_revision(const KlyAnimMesh *m) { return m ? m->rev : (KlyAnimMeshRevision){ 0 }; }

bool kly_anim_mesh_set_positions(KlyAnimMesh *m, const uint32_t *indices, const KlyVec3 *positions, uint32_t count) {
    if (!m || (count && (!indices || !positions))) return false;
    for (uint32_t i = 0; i < count; i++)
        if (indices[i] >= m->vertex_count) return false;
    bool changed = false;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t v = indices[i];
        if (!memcmp(&m->positions[v], &positions[i], sizeof(KlyVec3))) continue;
        m->positions[v] = positions[i];
        changed = true;
        kly_aabb_expand(&m->rest_bounds, positions[i]);
        /* the joints it is weighted to hold it */
        for (int s = 0; s < 2; s++) {
            const KlyVertexSkin *sk = s ? m->skin2 : m->skin;
            if (!sk) continue;
            for (int k = 0; k < 4; k++)
                if (sk[v].weights[k] > 0 && sk[v].joints[k] < m->joint_count) kly_aabb_expand(&m->joint_bounds[sk[v].joints[k]], positions[i]);
        }
        if (!m->skin && m->joint_bounds) kly_aabb_expand(&m->joint_bounds[0], positions[i]);
        /* (the centres stay: a vertex moved from its centre turns about it) */
        if (m->centers) m->center_reach = fmaxf(m->center_reach, kly_v3_len(kly_v3_sub(positions[i], m->centers[v])));
    }
    if (!changed) return true;
    m->hash = kly_hash_bytes(m->positions, sizeof(KlyVec3) * m->vertex_count, m->hash_rest);
    m->rev.all++;
    m->rev.rest++;
    return true;
}

uint64_t kly_anim_mesh_key(const KlyAnimMesh *m) { return m->id; }
const char *kly_anim_mesh_name(const KlyAnimMesh *m) { return m->name; }
KlyMeshData kly_anim_mesh_geometry(const KlyAnimMesh *m) {
    return (KlyMeshData){ .positions = m->positions, .normals = m->normals, .uvs = m->uvs, .tangents = m->tangents,
                          .uvs1 = m->uvs1, .colors = m->colors, .vertex_count = m->vertex_count, .indices = m->indices, .index_count = m->index_count, .submeshes = m->submeshes, .submesh_count = m->submesh_count };
}
const KlyVertexSkin *kly_anim_mesh_skin(const KlyAnimMesh *m) { return m->skin; }
const KlyVertexSkin *kly_anim_mesh_skin2(const KlyAnimMesh *m) { return m->skin2; }
const KlyVec3 *kly_anim_mesh_centers(const KlyAnimMesh *m) { return m->centers; }

/* Influence k (0..7) of vertex v: joint and weight (rigid meshes: joint 0). */
static inline float influence(const KlyAnimMesh *m, uint32_t v, int k, uint32_t *joint) {
    if (!m->skin) return *joint = 0, k == 0 ? 1.0f : 0.0f;
    const KlyVertexSkin *s = k < 4 ? &m->skin[v] : m->skin2 ? &m->skin2[v] : NULL;
    if (!s) return *joint = 0, 0.0f;
    *joint = s->joints[k & 3];
    return s->weights[k & 3];
}
uint32_t kly_anim_mesh_joint_count(const KlyAnimMesh *m) { return m->joint_count; }
const char *kly_anim_mesh_joint_name(const KlyAnimMesh *m, uint32_t j) {
    return j < m->joint_count ? m->joint_names[j] : "";
}
const KlyMat4 *kly_anim_mesh_inverse_binds(const KlyAnimMesh *m) { return m->inverse_binds; }
uint32_t kly_anim_mesh_morph_count(const KlyAnimMesh *m) { return m->morph_count; }
const KlyMorphTarget *kly_anim_mesh_morph(const KlyAnimMesh *m, uint32_t i) {
    return i < m->morph_count ? &m->morphs[i] : NULL;
}
int32_t kly_anim_mesh_find_morph(const KlyAnimMesh *m, const char *name) {
    for (uint32_t i = 0; name && i < m->morph_count; i++)
        if (strcmp(m->morphs[i].name, name) == 0) return (int32_t)i;
    return -1;
}
const uint32_t *kly_anim_mesh_morph_offsets(const KlyAnimMesh *m) { return m->morph_offsets; }
const KlyMorphEntry *kly_anim_mesh_morph_entries(const KlyAnimMesh *m) { return m->morph_entries; }
const KlyAabb *kly_anim_mesh_joint_bounds(const KlyAnimMesh *m) { return m->joint_bounds; }
KlyAabb kly_anim_mesh_rest_bounds(const KlyAnimMesh *m) { return m->rest_bounds; }
uint64_t kly_anim_mesh_hash(const KlyAnimMesh *m) { return m->hash; }

uint32_t kly_anim_mesh_bind_joints(const KlyAnimMesh *m, const KlySkeleton *s, uint32_t *joint_bones) {
    uint32_t missing = 0;
    for (uint32_t j = 0; j < m->joint_count; j++) {
        int32_t b = kly_skeleton_find(s, m->joint_names[j]);
        if (b < 0) missing++;
        joint_bones[j] = b < 0 ? 0 : (uint32_t)b;
    }
    if (!m->joint_count) joint_bones[0] = 0;
    return missing;
}

void kly_anim_palette(const KlyAnimMesh *m, const uint32_t *joint_bones, const KlyMat4 *bone_model,
                      const KlyMat4 *inverse_binds_fallback, KlyMat4 object, KlyMat4 *out) {
    if (!m->joint_count) {
        out[0] = object;
        return;
    }
    for (uint32_t j = 0; j < m->joint_count; j++) {
        uint32_t b = joint_bones[j];
        KlyMat4 ib = m->inverse_binds ? m->inverse_binds[j]
                                      : (inverse_binds_fallback ? inverse_binds_fallback[b] : kly_mat4_identity());
        out[j] = kly_mat4_mul(object, kly_mat4_mul(bone_model[b], ib));
    }
}

/* ---- deformation ---- */

float kly_mat4_uniform_scale(KlyMat4 m) {
    float sx = kly_v3_len(kly_v3(m.m[0], m.m[1], m.m[2])), sy = kly_v3_len(kly_v3(m.m[4], m.m[5], m.m[6]));
    float sz = kly_v3_len(kly_v3(m.m[8], m.m[9], m.m[10]));
    return (sx + sy + sz) / 3.0f;
}

KlyDualQuat kly_dual_quat_from_mat4(KlyMat4 m) {
    /* a collapsed matrix (scale 0) has no rotation: identity */
    KlyQuat r = kly_mat4_uniform_scale(m) > 1e-12f ? kly_quat_from_mat4(m) : kly_quat_identity();
    KlyVec3 t = kly_v3(m.m[12], m.m[13], m.m[14]);
    /* dual = 0.5 * (t, 0) * r */
    KlyQuat tq = { t.x, t.y, t.z, 0.0f };
    KlyQuat d = kly_quat_mul(tq, r);
    return (KlyDualQuat){ r, (KlyQuat){ d.x * 0.5f, d.y * 0.5f, d.z * 0.5f, d.w * 0.5f } };
}

KlyVec3 kly_dual_quat_transform(KlyDualQuat dq, KlyVec3 p) {
    KlyQuat r = dq.real, d = dq.dual;
    KlyVec3 rv = kly_v3(r.x, r.y, r.z), dv = kly_v3(d.x, d.y, d.z);
    /* t = 2 (r.w d.xyz - d.w r.xyz + cross(r.xyz, d.xyz)) */
    KlyVec3 t = kly_v3_scale(kly_v3_add(kly_v3_sub(kly_v3_scale(dv, r.w), kly_v3_scale(rv, d.w)), kly_v3_cross(rv, dv)), 2.0f);
    return kly_v3_add(kly_quat_rotate(r, p), t);
}

static KlyVec3 m3_mul(KlyMat4 m, KlyVec3 v) {
    return kly_v3(m.m[0] * v.x + m.m[4] * v.y + m.m[8] * v.z, m.m[1] * v.x + m.m[5] * v.y + m.m[9] * v.z,
                  m.m[2] * v.x + m.m[6] * v.y + m.m[10] * v.z);
}

static float clamp_weight(const KlyMorphTarget *t, float w) {
    return w < t->slider_min ? t->slider_min : w > t->slider_max ? t->slider_max : w;
}

void kly_anim_mesh_resolve_weights(const KlyAnimMesh *m, const float *weights, float *out) {
    bool driven = false;
    for (uint32_t t = 0; t < m->morph_count; t++) {
        out[t] = clamp_weight(&m->morphs[t], weights ? weights[t] : m->morphs[t].default_weight);
        driven = driven || m->morphs[t].driver_count;
    }
    if (!driven) return;
    for (uint32_t t = 0; t < m->morph_count; t++) {
        const KlyMorphTarget *mt = &m->morphs[t];
        if (!mt->driver_count) continue;
        float w = 1.0f;
        for (uint32_t k = 0; k < mt->driver_count; k++) {
            const KlyMorphDriver *dr = &mt->drivers[k];
            float x = out[dr->target], hi = dr->hi > 0.0f ? dr->hi : 1.0f;
            if (dr->peak != 0.0f) x = x <= dr->lo || x >= hi ? 0.0f : x < dr->peak ? (x - dr->lo) / (dr->peak - dr->lo) : (hi - x) / (hi - dr->peak);
            w *= x;
        }
        out[t] = w;
    }
}

void kly_anim_deform(const KlyAnimMesh *m, const float *weights, const KlyMat4 *palette, KlySkinningMode mode,
                     const KlyDeformOut *out) {
    float wbuf[64];
    float *w = m->morph_count <= 64 ? wbuf : (float *)kly_alloc(sizeof(float) * m->morph_count);
    kly_anim_mesh_resolve_weights(m, weights, w);
    KlyDualQuat *dqs = NULL;
    float *dsc = NULL;
    uint32_t jc = KLY_MAX(m->joint_count, 1u);
    if (palette && mode == KLY_SKINNING_DUAL_QUATERNION) {
        dqs = (KlyDualQuat *)kly_alloc(sizeof(KlyDualQuat) * jc);
        dsc = (float *)kly_alloc(sizeof(float) * jc);
        for (uint32_t j = 0; j < jc; j++) dqs[j] = kly_dual_quat_from_mat4(palette[j]), dsc[j] = kly_mat4_uniform_scale(palette[j]);
    }
    /* centres of rotation: each joint's rotation and uniform scale (as the
     * dual quaternions take them); without centres, linear blending */
    KlyQuat *cqs = NULL;
    float *csc = NULL;
    if (palette && mode == KLY_SKINNING_CENTER_OF_ROTATION && m->centers) {
        cqs = (KlyQuat *)kly_alloc(sizeof(KlyQuat) * jc);
        csc = (float *)kly_alloc(sizeof(float) * jc);
        for (uint32_t j = 0; j < jc; j++) cqs[j] = kly_dual_quat_from_mat4(palette[j]).real, csc[j] = kly_mat4_uniform_scale(palette[j]);
    }
    for (uint32_t v = 0; v < m->vertex_count; v++) {
        KlyVec3 p = m->positions[v], n = m->normals[v];
        KlyVec4 t4 = m->tangents[v];
        KlyVec3 t = kly_v3(t4.x, t4.y, t4.z);
        for (uint32_t e = m->morph_offsets[v]; e < m->morph_offsets[v + 1]; e++) {
            const KlyMorphEntry *me = &m->morph_entries[e];
            float wt = w[me->target];
            if (wt == 0.0f) continue;
            p = kly_v3_add(p, kly_v3_scale(kly_v3(me->dp[0], me->dp[1], me->dp[2]), wt));
            n = kly_v3_add(n, kly_v3_scale(kly_v3(me->dn[0], me->dn[1], me->dn[2]), wt));
            t = kly_v3_add(t, kly_v3_scale(kly_v3(me->dt[0], me->dt[1], me->dt[2]), wt));
        }
        if (palette) {
            if (dqs) {
                KlyDualQuat b = { { 0, 0, 0, 0 }, { 0, 0, 0, 0 } };
                float sc = 0.0f;
                KlyQuat pivot = dqs[m->skin ? m->skin[v].joints[0] : 0].real;
                for (int k = 0; k < 8; k++) {
                    uint32_t jk;
                    float wk = influence(m, v, k, &jk);
                    if (wk == 0.0f) continue;
                    KlyDualQuat d = dqs[jk];
                    sc += dsc[jk] * wk;
                    if (kly_quat_dot(d.real, pivot) < 0.0f) wk = -wk;
                    b.real.x += d.real.x * wk, b.real.y += d.real.y * wk, b.real.z += d.real.z * wk, b.real.w += d.real.w * wk;
                    b.dual.x += d.dual.x * wk, b.dual.y += d.dual.y * wk, b.dual.z += d.dual.z * wk, b.dual.w += d.dual.w * wk;
                }
                float len = sqrtf(kly_quat_dot(b.real, b.real));
                float inv = len > 0 ? 1.0f / len : 0.0f;
                b.real = (KlyQuat){ b.real.x * inv, b.real.y * inv, b.real.z * inv, b.real.w * inv };
                b.dual = (KlyQuat){ b.dual.x * inv, b.dual.y * inv, b.dual.z * inv, b.dual.w * inv };
                p = kly_dual_quat_transform(b, kly_v3_scale(p, sc));
                n = kly_quat_rotate(b.real, n);
                t = kly_quat_rotate(b.real, t);
            } else if (cqs) {
                /* v' = s R(q) (v - c) + (sum w M) c */
                KlyMat4 s = { { 0 } };
                KlyQuat b = { 0, 0, 0, 0 };
                float sc = 0.0f;
                KlyQuat pivot = cqs[m->skin ? m->skin[v].joints[0] : 0];
                for (int k = 0; k < 8; k++) {
                    uint32_t jk;
                    float wk = influence(m, v, k, &jk);
                    if (wk == 0.0f) continue;
                    const KlyMat4 *pm = &palette[jk];
                    for (int i = 0; i < 16; i++) s.m[i] += pm->m[i] * wk;
                    sc += csc[jk] * wk;
                    KlyQuat q = cqs[jk];
                    if (kly_quat_dot(q, pivot) < 0.0f) wk = -wk;
                    b.x += q.x * wk, b.y += q.y * wk, b.z += q.z * wk, b.w += q.w * wk;
                }
                float len = sqrtf(kly_quat_dot(b, b));
                b = len > 0.0f ? (KlyQuat){ b.x / len, b.y / len, b.z / len, b.w / len } : kly_quat_identity();
                KlyVec3 c = m->centers[v];
                p = kly_v3_add(kly_quat_rotate(b, kly_v3_scale(kly_v3_sub(p, c), sc)), kly_mat4_mul_point(s, c));
                n = kly_quat_rotate(b, n);
                t = kly_quat_rotate(b, t);
            } else {
                KlyMat4 s = { { 0 } };
                for (int k = 0; k < 8; k++) {
                    uint32_t jk;
                    float wk = influence(m, v, k, &jk);
                    if (wk == 0.0f) continue;
                    const KlyMat4 *pm = &palette[jk];
                    for (int i = 0; i < 16; i++) s.m[i] += pm->m[i] * wk;
                }
                p = kly_mat4_mul_point(s, p);
                n = m3_mul(s, n);
                t = m3_mul(s, t);
            }
        }
        out->positions[v] = p;
        if (out->normals) out->normals[v] = kly_v3_norm(n);
        if (out->tangents) {
            KlyVec3 tn = kly_v3_norm(t);
            out->tangents[v] = kly_v4(tn.x, tn.y, tn.z, t4.w);
        }
    }
    kly_free(dqs);
    kly_free(dsc);
    kly_free(cqs);
    kly_free(csc);
    if (w != wbuf) kly_free(w);
}

KlyAabb kly_anim_deformed_bounds(const KlyAnimMesh *m, const float *weights, const KlyMat4 *palette) {
    float grow = 0.0f, wbuf[64];
    float *w = m->morph_count <= 64 ? wbuf : (float *)kly_alloc(sizeof(float) * m->morph_count);
    kly_anim_mesh_resolve_weights(m, weights, w);
    for (uint32_t t = 0; t < m->morph_count; t++) grow += fabsf(w[t]) * m->morphs[t].max_offset;
    if (w != wbuf) kly_free(w);
    KlyAabb out = kly_aabb_empty();
    uint32_t jc = KLY_MAX(m->joint_count, 1u);
    for (uint32_t j = 0; j < jc; j++) {
        KlyAabb b = m->joint_bounds[j];
        if (b.min.x > b.max.x) continue;
        b.min = kly_v3_sub(b.min, kly_v3(grow, grow, grow));
        b.max = kly_v3_add(b.max, kly_v3(grow, grow, grow));
        KlyAabb tb = palette ? kly_aabb_transform(b, palette[j]) : b;
        kly_aabb_expand(&out, tb.min);
        kly_aabb_expand(&out, tb.max);
    }
    if (m->centers && palette) {
        /* centre-of-rotation skinning: the centre's linear blend lies in
         * the union of its joints' transformed centre boxes, and the vertex
         * within s |v - c| of it (s the blended scale, at most the largest) */
        KlyAabb cb = kly_aabb_empty();
        float smax = 0.0f;
        for (uint32_t j = 0; j < jc; j++) {
            KlyAabb b = m->center_bounds[j];
            if (b.min.x > b.max.x) continue;
            KlyAabb tb = kly_aabb_transform(b, palette[j]);
            kly_aabb_expand(&cb, tb.min);
            kly_aabb_expand(&cb, tb.max);
            smax = fmaxf(smax, kly_mat4_uniform_scale(palette[j]));
        }
        if (cb.min.x <= cb.max.x) {
            float r = smax * (m->center_reach + grow);
            kly_aabb_expand(&out, kly_v3_sub(cb.min, kly_v3(r, r, r)));
            kly_aabb_expand(&out, kly_v3_add(cb.max, kly_v3(r, r, r)));
        }
    }
    return out;
}
