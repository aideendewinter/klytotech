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
#include "kly/anim_pose.h"
#include "kly/log.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- bakes -> anim contract ---- */

KlyQuat kly_char_facing(void) { return (KlyQuat){ 0, 1, 0, 0 }; }

/* Direction a joint's bone-aligned +Y follows (bake frame): towards its
 * first child, the hand towards the middle finger's base, the head up. */
static KlyVec3 aligned_dir(const KlyCharBake *b, uint32_t j) {
    const KlyCharJoint *cj = &b->joints_desc[j];
    const char *n = cj->name;
    int32_t to = -1;
    if (!strcmp(n, "LeftHand")) to = kly_char_joint_find("LeftHandMiddle1");
    else if (!strcmp(n, "RightHand")) to = kly_char_joint_find("RightHandMiddle1");
    if (to >= 0 && (uint32_t)to < b->joint_count) return kly_v3_sub(b->joints_desc[to].position, cj->position);
    if (!strcmp(n, "Head")) return kly_v3(0, 1, 0);
    return cj->tail; /* identity rests: the tail is in model axes */
}

KlyQuat kly_char_rest_rotation(const KlyCharBake *b, uint32_t j, KlyCharRest rest) {
    if (!b || j >= b->joint_count || rest != KLY_CHAR_REST_BONE_ALIGNED || b->joints_desc[j].parent < 0)
        return kly_quat_identity();
    KlyVec3 y = aligned_dir(b, j);
    if (kly_v3_len(y) < 1e-6f) return kly_quat_identity();
    y = kly_v3_norm(y);
    KlyVec3 front = kly_v3(0, 0, 1), up = kly_v3(0, 1, 0);
    KlyVec3 z = kly_v3_sub(front, kly_v3_scale(y, kly_v3_dot(front, y)));
    if (kly_v3_len(z) < 0.35f) z = kly_v3_sub(up, kly_v3_scale(y, kly_v3_dot(up, y))); /* points forward */
    z = kly_v3_norm(z);
    KlyVec3 x = kly_v3_norm(kly_v3_cross(y, z));
    z = kly_v3_cross(x, y);
    KlyMat4 m = kly_mat4_identity();
    m.m[0] = x.x, m.m[1] = x.y, m.m[2] = x.z;
    m.m[4] = y.x, m.m[5] = y.y, m.m[6] = y.z;
    m.m[8] = z.x, m.m[9] = z.y, m.m[10] = z.z;
    return kly_quat_norm(kly_quat_from_mat4(m));
}

uint32_t kly_char_bake_bones_ex(const KlyCharBake *b, KlyCharRest rest, KlyBoneDesc *out, uint32_t cap) {
    if (!b || !out) return 0;
    uint32_t n = b->joint_count < cap ? b->joint_count : cap;
    for (uint32_t j = 0; j < n; ++j) {
        const KlyCharJoint *cj = &b->joints_desc[j];
        KlyTransform local = cj->local;
        KlyVec3 tail = cj->tail;
        if (rest == KLY_CHAR_REST_BONE_ALIGNED) {
            KlyQuat r = kly_char_rest_rotation(b, j, rest);
            KlyQuat rp = cj->parent >= 0 ? kly_char_rest_rotation(b, (uint32_t)cj->parent, rest) : kly_quat_identity();
            if (cj->parent >= 0)
                local.pos = kly_quat_rotate(kly_quat_conj(rp), kly_v3_sub(cj->position, b->joints_desc[cj->parent].position));
            local.rot = kly_quat_norm(kly_quat_mul(kly_quat_conj(rp), r));
            tail = kly_quat_rotate(kly_quat_conj(r), cj->tail);
        }
        if (cj->parent < 0) {
            /* the root turns the +Z bind pose to face -Z; the inverse binds
             * stay the bind pose's, so skinning applies the turn */
            local.pos = kly_quat_rotate(kly_char_facing(), local.pos);
            local.rot = kly_quat_mul(kly_char_facing(), local.rot);
        }
        out[j] = (KlyBoneDesc){ .name = cj->name, .parent = cj->parent, .rest = local, .tail = tail,
                                .rotation_mode = KLY_ROT_QUAT, .flags = 0 };
    }
    return n;
}

uint32_t kly_char_bake_bones(const KlyCharBake *b, KlyBoneDesc *out, uint32_t cap) {
    return kly_char_bake_bones_ex(b, KLY_CHAR_REST_IDENTITY, out, cap);
}

KlySkeleton *kly_char_bake_skeleton_ex(const KlyCharBake *b, KlyCharRest rest) {
    KlyBoneDesc bones[KLY_CHAR_JOINT_MAX];
    uint32_t n = kly_char_bake_bones_ex(b, rest, bones, KLY_CHAR_JOINT_MAX);
    return n ? kly_skeleton_create(bones, n) : NULL;
}

KlySkeleton *kly_char_bake_skeleton(const KlyCharBake *b) { return kly_char_bake_skeleton_ex(b, KLY_CHAR_REST_IDENTITY); }

void kly_char_bake_morph_weights(const KlyCharBake *b, float *out) {
    for (uint32_t i = 0; b && i < b->morph_count; ++i)
        out[i] = b->morphs[i].kind == KLY_CHAR_MORPH_SHAPE ? b->morphs[i].weight : 0.0f;
}

KlyAnimMesh *kly_char_bake_anim_mesh(const KlyCharBake *b, const char *name, uint64_t id) {
    return kly_char_bake_anim_mesh_ex(b, name, id, KLY_CHAR_REST_IDENTITY);
}

static KlyAnimMesh *anim_mesh(const KlyCharBake *b, const char *name, uint64_t id, KlyCharRest rest, bool lod);

KlyAnimMesh *kly_char_bake_anim_mesh_ex(const KlyCharBake *b, const char *name, uint64_t id, KlyCharRest rest) {
    return anim_mesh(b, name, id, rest, false);
}

KlyAnimMesh *kly_char_bake_anim_mesh_lod(const KlyCharBake *b, const char *name, uint64_t id, KlyCharRest rest) {
    return anim_mesh(b, name, id, rest, true);
}

uint64_t kly_char_bake_lod_hidden(const KlyCharBake *b, uint32_t level) {
    uint64_t hide = 0;
    if (!b) return 0;
    for (uint32_t i = 0; i < b->lod_submesh_count; ++i) {
        const KlyCharLodSubmesh *l = &b->lod_submeshes[i];
        uint32_t m = b->material_count + i;
        if (m >= 64 || l->submesh.material >= 64) continue;
        if (l->level != level) hide |= 1ull << m; /* another level's */
        else hide |= 1ull << l->submesh.material; /* drawn instead of its material's own */
    }
    /* the small locks: not at the farthest level */
    for (uint32_t m = 0; level == 2 && m < b->material_count && m < 64; ++m)
        if (b->materials[m].name && strcmp(b->materials[m].name, "hair.tips") == 0) hide |= 1ull << m;
    return hide;
}

static KlyAnimMesh *anim_mesh(const KlyCharBake *b, const char *name, uint64_t id, KlyCharRest rest, bool lod) {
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
        if (rest == KLY_CHAR_REST_BONE_ALIGNED) /* (T(p) R)^-1, bake frame */
            ib[j] = kly_mat4_inverse(kly_mat4_trs(b->joints_desc[j].position, kly_char_rest_rotation(b, j, rest), kly_v3(1, 1, 1)));
    }
    KlyMorphTargetDesc *md = kly_calloc(b->morph_count ? b->morph_count : 1, sizeof(KlyMorphTargetDesc));
    for (uint32_t i = 0; i < b->morph_count; ++i) {
        const KlyCharMorph *m = &b->morphs[i];
        md[i] = (KlyMorphTargetDesc){ .name = m->name, .count = m->count, .indices = m->indices,
                                      .positions = m->positions, .normals = m->normals, .tangents = m->tangents, .relative_to = -1,
                                      .default_weight = m->kind == KLY_CHAR_MORPH_SHAPE ? m->weight : 0.0f };
        md[i].driver_count = m->driver_count <= 2 ? m->driver_count : 0;
        for (uint32_t k = 0; k < md[i].driver_count; ++k)
            md[i].drivers[k] = (KlyMorphDriver){ m->drivers[k], m->driver_lo[k], m->driver_peak[k], m->driver_hi[k] };
    }
    /* empty targets: point at a single zero delta of vertex 0 */
    static const uint32_t zero_idx = 0;
    static const KlyVec3 zero_d = { 0, 0, 0 };
    for (uint32_t i = 0; i < b->morph_count; ++i)
        if (!md[i].count) md[i].count = 1, md[i].indices = &zero_idx, md[i].positions = &zero_d, md[i].normals = &zero_d, md[i].tangents = NULL;
    KlyAnimMeshDesc d = { .name = name ? name : "character", .id = id, .geometry = kly_char_bake_mesh(b), .skin = skin,
                          .joints = { jc, jn, ib }, .morphs = md, .morph_count = b->morph_count,
                          .centers = b->centers };
    KlySubmesh *subs = NULL;
    if (lod && b->lod_submesh_count) {
        /* the levels of detail after the bake's submeshes, their indices
         * after theirs, each with a material of its own */
        uint32_t n = b->submesh_count + b->lod_submesh_count, ni = b->index_count;
        subs = kly_alloc(sizeof(KlySubmesh) * n);
        memcpy(subs, b->submeshes, sizeof(KlySubmesh) * b->submesh_count);
        for (uint32_t i = 0; i < b->lod_submesh_count; ++i) {
            KlySubmesh sm = b->lod_submeshes[i].submesh;
            sm.material = b->material_count + i;
            subs[b->submesh_count + i] = sm;
            if (sm.first_index + sm.index_count > ni) ni = sm.first_index + sm.index_count;
        }
        d.geometry.submeshes = subs;
        d.geometry.submesh_count = n;
        d.geometry.index_count = ni;
    }
    KlyAnimMesh *m = kly_anim_mesh_create(&d);
    kly_free(subs);
    kly_free(skin);
    kly_free(md);
    return m;
}

bool kly_char_bake_apply_creases(const KlyCharBake *b, KlyAnimMesh *m) {
    if (!b || !m || !b->crease_count) return false;
    return kly_anim_mesh_set_positions(m, b->crease_indices, b->crease_rest, b->crease_count);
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
    int32_t own = kly_char_joint_find(src);
    /* the twist bones are driven by the secondary motion, never keyed */
    if (own >= 0) return J_IS_TWIST(own) ? NULL : joint_name_static(src);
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

/* ---- the sampled conversion ----
 *
 * Every target rotation is computed from the source's model-space pose at
 * each sample (frame grid plus the clip's own key times):
 *     M_t(b) = M_s(e) * Q_s(e)^-1 * C(b) * Q_t(b)
 * where e is the last bone of the unmapped chain below b's source s that
 * the fold follows (s itself without one), so an unmapped bone's motion
 * moves the mapped bone above it (fold into the nearest mapped ancestor)
 * and the child keeps its model-space orientation. Unmapped target bones
 * keep their rest relative to their (posed) parent, or curl like the
 * nearest mapped segment of their finger. Then, optionally, the legs are
 * solved with two-bone IK so the ankles reach the source's ankle positions
 * scaled by the hip-height ratio (limb-length correction), held still
 * through detected contacts (foot planting). Keys are linear. */

typedef struct BakeCtx {
    const KlySkeleton *s, *t;
    uint32_t ns, nt;
    const int32_t *src_of;   /* target -> source bone */
    int32_t *fold_end;       /* target -> source bone whose model rotation it follows */
    KlyQuat *C;              /* target: rest direction turn (facing frames) */
    KlyQuat Fs, Ft;
    float ratio;
} BakeCtx;

static KlyQuat q_of(KlyMat4 m) { return kly_quat_norm(kly_quat_from_mat4(m)); }
static KlyVec3 p_of(KlyMat4 m) { return kly_v3(m.m[12], m.m[13], m.m[14]); }

/* A bone's rest model rotation relative to its root bone's (identity for
 * every bone of an identity-rest skeleton). */
static KlyQuat rest_frame(const KlySkeleton *s, int32_t b) {
    if (!s || b < 0) return kly_quat_identity();
    int32_t r = b;
    while (kly_skeleton_bone(s, (uint32_t)r)->parent >= 0) r = kly_skeleton_bone(s, (uint32_t)r)->parent;
    if (r == b) return kly_quat_identity();
    return kly_quat_norm(kly_quat_mul(kly_quat_conj(q_of(kly_skeleton_bone(s, (uint32_t)r)->rest_model)),
                                      q_of(kly_skeleton_bone(s, (uint32_t)b)->rest_model)));
}

static bool rests_identity(const KlySkeleton *s) {
    for (uint32_t b = 0; s && b < kly_skeleton_bone_count(s); ++b)
        if (fabsf(rest_frame(s, (int32_t)b).w) < 1.0f - 1e-7f) return false;
    return true;
}

/* Rewrites a clip's quaternion and translation keys between a skeleton's
 * own rests and the identity frame (KLY_CLIP_IDENTITY_REST), exactly (the
 * change of basis is linear in the components: keys and handles). */
static void rekey_rest(KlyClip *c, const KlySkeleton *s, bool to_identity) {
    uint32_t n0 = c->channels.len;
    for (uint32_t ci = 0; ci < n0; ++ci) {
        char bn[96];
        const char *prop;
        const KlyChannel *ch = &c->channels.data[ci];
        if (!split_bone_path(ch->path, bn, sizeof bn, &prop)) continue;
        bool rot = !strcmp(prop, "rot"), loc = !strcmp(prop, "loc");
        if (!(rot || loc)) continue;
        /* handle each property once: at its lowest channel */
        bool first = true;
        for (uint32_t cj = 0; cj < ci && first; ++cj) first = strcmp(c->channels.data[cj].path, ch->path) != 0;
        if (!first) continue;
        int32_t b = kly_skeleton_find(s, bn);
        if (b < 0) continue;
        const KlyBone *bone = kly_skeleton_bone(s, (uint32_t)b);
        KlyQuat ap = bone->parent >= 0 ? rest_frame(s, bone->parent) : kly_quat_identity(), ab = rest_frame(s, b);
        if (fabsf(ap.w) > 1.0f - 1e-7f && fabsf(ab.w) > 1.0f - 1e-7f) continue;
        uint32_t width = rot ? 4 : 3;
        char path[128];
        snprintf(path, sizeof path, "%s", ch->path);
        KlyChannel tmp[4];
        const KlyChannel *in[4] = { 0 };
        for (uint32_t k = 0; k < width; ++k) {
            int32_t f = kly_clip_find_channel(c, path, k);
            if (f < 0) continue;
            const KlyChannel *o = &c->channels.data[f];
            tmp[k] = *o;
            tmp[k].group = NULL; /* shared with the channel being rewritten: keep its own */
            kly_fcurve_copy(&tmp[k].curve, &o->curve);
            in[k] = &tmp[k];
        }
        float m[4][4] = { { 0 } }, off[4] = { 0 }, rest[4];
        KlyQuat pre = to_identity ? ap : kly_quat_conj(ap), post = to_identity ? kly_quat_conj(ab) : ab;
        if (rot) {
            quat_sandwich_matrix(pre, post, m);
            /* missing components: the rest in the frame being converted from */
            KlyQuat r = bone->rest.rot;
            if (!to_identity) r = kly_quat_norm(kly_quat_mul(kly_quat_mul(ap, r), kly_quat_conj(ab)));
            rest[0] = r.x, rest[1] = r.y, rest[2] = r.z, rest[3] = r.w;
        } else {
            for (int k = 0; k < 3; ++k) {
                KlyVec3 col = kly_quat_rotate(pre, kly_v3(k == 0, k == 1, k == 2));
                m[0][k] = col.x, m[1][k] = col.y, m[2][k] = col.z;
            }
            KlyVec3 r = bone->rest.pos;
            if (!to_identity) r = kly_quat_rotate(ap, r);
            rest[0] = r.x, rest[1] = r.y, rest[2] = r.z;
        }
        transform_channels(c, path, width, in, rest, m, off, c->fps);
        for (uint32_t k = 0; k < width; ++k)
            if (in[k]) kly_fcurve_free(&tmp[k].curve);
    }
}


/* Whether any source bone in (from, to] (to below from) has rotation keys. */
static bool chain_animated(const KlySkeleton *s, const uint8_t *animated, int32_t from, int32_t to) {
    for (int32_t b = to; b >= 0 && b != from; b = kly_skeleton_bone(s, (uint32_t)b)->parent)
        if (animated[b]) return true;
    return false;
}

/* Source bone with a mapped bone below it (inclusive). */
static bool subtree_mapped(const KlySkeleton *s, const uint8_t *mapped, uint32_t b) {
    if (mapped[b]) return true;
    const KlyBone *bone = kly_skeleton_bone(s, b);
    const uint32_t *ch = kly_skeleton_children(s);
    for (uint32_t i = 0; i < bone->child_count; ++i)
        if (subtree_mapped(s, mapped, ch[bone->first_child + i])) return true;
    return false;
}

/* The fold: from a mapped source bone with no mapped child, down through
 * the single unmapped child whose subtree holds mapped bones. */
static int32_t fold_end(const KlySkeleton *s, const uint8_t *mapped, int32_t b) {
    const uint32_t *ch = kly_skeleton_children(s);
    for (int guard = 0; guard < 64; ++guard) {
        const KlyBone *bone = kly_skeleton_bone(s, (uint32_t)b);
        int32_t next = -1, count = 0;
        bool mapped_child = false;
        for (uint32_t i = 0; i < bone->child_count; ++i) {
            uint32_t c = ch[bone->first_child + i];
            if (mapped[c]) mapped_child = true;
            else if (subtree_mapped(s, mapped, c)) next = (int32_t)c, count++;
        }
        if (mapped_child || count != 1) return b;
        b = next;
    }
    return b;
}

static const char *const g_fingers[5] = { "Thumb", "Index", "Middle", "Ring", "Pinky" };
static const float g_curl_share[3] = { 1.0f, 1.0f, 0.67f }; /* MCP : PIP : DIP */

/* Swing of rotation q away from unit direction d: axis and angle. */
static float swing_of(KlyQuat q, KlyVec3 d, KlyVec3 *axis) {
    q = kly_quat_norm(q);
    if (q.w < 0) q = (KlyQuat){ -q.x, -q.y, -q.z, -q.w };
    KlyVec3 v = kly_v3(q.x, q.y, q.z), tw = kly_v3_scale(d, kly_v3_dot(v, d));
    KlyQuat twist = kly_quat_norm((KlyQuat){ tw.x, tw.y, tw.z, q.w });
    KlyQuat sw = kly_quat_mul(q, kly_quat_conj(twist));
    if (sw.w < 0) sw = (KlyQuat){ -sw.x, -sw.y, -sw.z, -sw.w };
    KlyVec3 a = kly_v3(sw.x, sw.y, sw.z);
    float s = kly_v3_len(a);
    if (s < 1e-7f) {
        *axis = cm_perp(d);
        return 0.0f;
    }
    *axis = kly_v3_scale(a, 1.0f / s);
    return 2.0f * cm_atan2(s, sw.w);
}

/* A limb solved with two-bone IK (up, mid, tip: UpLeg, Leg, Foot or Arm,
 * ForeArm, Hand), optionally with a toe (ToeBase) for heel-to-toe roll. */
typedef struct LimbTrack {
    int32_t up, mid, tip, toe; /* target bones (toe -1: none) */
    int32_t src, src_toe;      /* source bones mapped to tip and toe */
    bool arm;
    int32_t contact_ch;        /* source channel "contact:<tip>" (-1: detect) */
    KlyVec3 *want, *toe_want;  /* per sample, target model space */
    KlyVec3 *raw;              /* hands: the source wrist unscaled (scene contacts) */
    KlyQuat *rot;              /* hands: the source wrist's model rotation (a held pose) */
    float *lock, *toe_lock;    /* per sample, 0..1 */
    uint32_t planted, toe_planted;
} LimbTrack;

/* Holds each run of contact samples at its mean position, eased in and
 * out over `blend` seconds. Returns the samples in contact. */
static uint32_t hold_contacts(KlyVec3 *want, float *lock, const uint8_t *in, const float *times, uint32_t n, float blend) {
    uint32_t planted = 0;
    for (uint32_t i = 0; i < n;) {
        if (!in[i]) {
            i++;
            continue;
        }
        uint32_t j = i;
        while (j < n && in[j]) j++;
        KlyVec3 mean = kly_v3(0, 0, 0);
        for (uint32_t k = i; k < j; ++k) mean = kly_v3_add(mean, want[k]);
        mean = kly_v3_scale(mean, 1.0f / (float)(j - i));
        for (uint32_t k = 0; k < n; ++k) {
            float w = 0;
            if (k >= i && k < j) w = 1;
            else if (k < i) w = 1.0f - cm_saturate((times[i] - times[k]) / blend);
            else w = 1.0f - cm_saturate((times[k] - times[j - 1]) / blend);
            w = w * w * (3.0f - 2.0f * w);
            if (w > lock[k]) {
                lock[k] = w;
                want[k] = kly_v3_add(want[k], kly_v3_scale(kly_v3_sub(mean, want[k]), w));
            }
        }
        planted += j - i;
        i = j;
    }
    return planted;
}

/* Contact samples of a track: low (within h_thr of its lowest point; no
 * height test when h_thr < 0) and slow (speed under v_thr: horizontal with
 * a height test, 3D without; vertical speed under vy_thr when that is >= 0)
 * for at least min_time seconds. */
static void detect_contacts(const KlyVec3 *pos, const float *times, uint32_t n, float h_thr, float v_thr, float vy_thr,
                            float min_time, uint8_t *in) {
    float low = pos[0].y;
    for (uint32_t i = 0; i < n; ++i) low = fminf(low, pos[i].y);
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t a = i ? i - 1 : 0, b = i + 1 < n ? i + 1 : i;
        float dt = times[b] - times[a];
        KlyVec3 dv = kly_v3_sub(pos[b], pos[a]);
        float vy = dt > 0 ? fabsf(dv.y) / dt : 0.0f;
        if (h_thr >= 0) dv.y = 0;
        float sp = dt > 0 ? kly_v3_len(dv) / dt : 0.0f;
        in[i] = (h_thr < 0 || pos[i].y < low + h_thr) && sp < v_thr && (vy_thr < 0 || vy < vy_thr);
    }
    for (uint32_t i = 0; i < n && min_time > 0;) {
        if (!in[i]) {
            i++;
            continue;
        }
        uint32_t j = i;
        while (j < n && in[j]) j++;
        if (times[j - 1] - times[i] < min_time - 1e-5f)
            for (uint32_t k = i; k < j; ++k) in[k] = 0;
        i = j;
    }
}

/* The angle between two rotations. */
static float quat_angle(KlyQuat a, KlyQuat b) {
    float d = fabsf(kly_quat_dot(a, b));
    return 2.0f * cm_acos(d < 1.0f ? d : 1.0f);
}

/* Contact samples of a hand kept only where its pose holds: turning slower
 * than turn_thr (rad/s) and within HELD_TURN of the run's first sample
 * (the rest of a run that turns further is dropped, not started again);
 * runs then shorter than min_time are dropped. */
#define HELD_TURN 0.25f
static void held_pose(const KlyQuat *rot, const float *times, uint32_t n, float turn_thr, float min_time, uint8_t *in) {
    for (uint32_t i = 0; i < n; ++i) {
        if (!in[i]) continue;
        uint32_t a = i ? i - 1 : 0, b = i + 1 < n ? i + 1 : i;
        float dt = times[b] - times[a];
        if (dt > 0 && quat_angle(rot[a], rot[b]) / dt >= turn_thr) in[i] = 0;
    }
    for (uint32_t i = 0; i < n;) {
        if (!in[i]) {
            i++;
            continue;
        }
        uint32_t j = i, e = i;
        while (e < n && in[e]) e++;
        while (j < e && quat_angle(rot[i], rot[j]) < HELD_TURN) j++;
        for (uint32_t k = j; k < e; ++k) in[k] = 0;
        if (times[j - 1] - times[i] < min_time - 1e-5f)
            for (uint32_t k = i; k < j; ++k) in[k] = 0;
        i = e;
    }
}

/* Two-bone IK of one limb in a target pose (mt: model matrices, kept in
 * step): the tip reaches `want` keeping the bend plane and the tip's model
 * orientation; with a toe, the foot then rolls (weight `roll`) so the toe
 * joint lands on `toe_at`, the toe keeping its model orientation. */
static void solve_limb(const KlySkeleton *T, KlyPose *pt, KlyMat4 *mt, const LimbTrack *lt, KlyVec3 want, float roll,
                       KlyVec3 toe_at) {
    KlyVec3 root = p_of(mt[lt->up]), mid0 = p_of(mt[lt->mid]), tip0 = p_of(mt[lt->tip]);
    KlyVec3 mid = mid0, tip = tip0;
    KlyQuat toe_rot = lt->toe >= 0 ? q_of(mt[lt->toe]) : kly_quat_identity();
    kly_ik_two_bone(root, &mid, &tip, want, NULL, 1.0f);
    KlyQuat q1 = kly_quat_from_to(kly_v3_sub(mid0, root), kly_v3_sub(mid, root));
    KlyMat4 up = kly_mat4_trs(root, kly_quat_mul(q1, q_of(mt[lt->up])), kly_v3(1, 1, 1));
    KlyVec3 tip_r = kly_v3_add(root, kly_quat_rotate(q1, kly_v3_sub(tip0, root)));
    KlyQuat q2 = kly_quat_from_to(kly_v3_sub(tip_r, mid), kly_v3_sub(tip, mid));
    KlyMat4 lg = kly_mat4_trs(mid, kly_quat_mul(q2, kly_quat_mul(q1, q_of(mt[lt->mid]))), kly_v3(1, 1, 1));
    KlyQuat fq = q_of(mt[lt->tip]);
    if (lt->toe >= 0 && roll > 0) {
        KlyVec3 toe_now = kly_v3_add(tip, kly_quat_rotate(fq, kly_skeleton_bone(T, (uint32_t)lt->toe)->rest.pos));
        KlyQuat r = kly_quat_from_to(kly_v3_sub(toe_now, tip), kly_v3_sub(toe_at, tip));
        fq = kly_quat_norm(kly_quat_mul(kly_quat_slerp(kly_quat_identity(), r, roll), fq));
    }
    KlyMat4 fo = kly_mat4_trs(tip, fq, kly_v3(1, 1, 1));
    kly_pose_set_model(T, pt, mt, (uint32_t)lt->up, up);
    mt[lt->up] = up;
    kly_pose_set_model(T, pt, mt, (uint32_t)lt->mid, lg);
    mt[lt->mid] = lg;
    kly_pose_set_model(T, pt, mt, (uint32_t)lt->tip, fo);
    mt[lt->tip] = fo;
    kly_pose_model_children(T, pt, (uint32_t)lt->tip, mt);
    if (lt->toe >= 0 && roll > 0) {
        /* the toe stays as it was (flat on the ground through the roll) */
        KlyMat4 tm = kly_mat4_trs(p_of(mt[lt->toe]), toe_rot, kly_v3(1, 1, 1));
        kly_pose_set_model(T, pt, mt, (uint32_t)lt->toe, tm);
        mt[lt->toe] = tm;
        kly_pose_model_children(T, pt, (uint32_t)lt->toe, mt);
    }
}

/* Joint positions of the rotations R (facing frame, relative to the root). */
/* A 3x3 system by Cramer's rule (false when singular). */
static bool solve3(const float A[3][3], KlyVec3 b, KlyVec3 *x) {
    float det = A[0][0] * (A[1][1] * A[2][2] - A[1][2] * A[2][1]) - A[0][1] * (A[1][0] * A[2][2] - A[1][2] * A[2][0]) +
                A[0][2] * (A[1][0] * A[2][1] - A[1][1] * A[2][0]);
    if (fabsf(det) < 1e-30f) return false;
    float bv[3] = { b.x, b.y, b.z }, r[3];
    for (int c = 0; c < 3; ++c) {
        float M[3][3];
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) M[i][j] = j == c ? bv[i] : A[i][j];
        r[c] = (M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1]) - M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0]) +
                M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0])) /
               det;
    }
    *x = kly_v3(r[0], r[1], r[2]);
    return true;
}

#define FOLD_LSQ_STEPS 12

static void chain_positions(const KlySkeleton *T, const KlyQuat *R, uint32_t nt, KlyVec3 *P) {
    for (uint32_t b = 0; b < nt; ++b) {
        const KlyBone *tb = kly_skeleton_bone(T, b);
        P[b] = tb->parent >= 0 ? kly_v3_add(P[tb->parent], kly_quat_rotate(R[tb->parent], tb->rest.pos)) : kly_v3(0, 0, 0);
    }
}

static void push_linear(KlyClip *out, const char *path, uint32_t index, const float *t, const float *v, uint32_t n) {
    KlyChannel *ch = kly_clip_channel(out, path, index);
    kly_fcurve_free(&ch->curve);
    kly_fcurve_init(&ch->curve);
    for (uint32_t i = 0; i < n; ++i) kly_fcurve_push(&ch->curve, kly_keyframe_interp(t[i], v[i], KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    kly_fcurve_finish(&ch->curve);
}

/* Removes the channels the sampled conversion rewrites. */
static void drop_bone_channels(KlyClip *out, const char *bone, bool loc) {
    char p[128];
    static const char *const props[] = { "rot", "euler", "axis_angle", "loc" };
    for (size_t k = 0; k < KLY_ARRAY_COUNT(props) - (loc ? 0 : 1); ++k) {
        snprintf(p, sizeof p, "bone:%s.%s", bone, props[k]);
        for (uint32_t i = 0; i < 4; ++i) {
            int32_t c = kly_clip_find_channel(out, p, i);
            if (c >= 0) kly_clip_remove_channel(out, (uint32_t)c);
        }
    }
}

/* Contacts of one conversion, per limb (ankle or wrist, toe): which
 * samples are in contact, and how much each is held (contact or easing). */
typedef struct ContactFlags {
    uint8_t *in[4][2];
    float *lock[4][2];
} ContactFlags;

static void contact_flags_free(ContactFlags *f) {
    for (int l = 0; l < 4; ++l)
        for (int k = 0; k < 2; ++k) kly_free(f->in[l][k]), kly_free(f->lock[l][k]);
}

/* A held hand on scene geometry (contact_query): each run of contact
 * samples keeps the source wrist's distance from the surface its mean
 * position is nearest to, along that surface's normal. */
static void hold_on_surface(const KlyCharRetargetDesc *d, KlyVec3 *want, const KlyVec3 *raw, const float *lock, const uint8_t *in,
                            const float *times, uint32_t n, float reach) {
    for (uint32_t i = 0; i < n;) {
        if (!in[i]) {
            i++;
            continue;
        }
        uint32_t j = i;
        while (j < n && in[j]) j++;
        KlyVec3 held = want[i], rm = kly_v3(0, 0, 0);
        for (uint32_t k = i; k < j; ++k) rm = kly_v3_add(rm, raw[k]);
        rm = kly_v3_scale(rm, 1.0f / (float)(j - i));
        float tm = 0.5f * (times[i] + times[j - 1]);
        KlyVec3 s0, n0, s1, n1;
        if (d->contact_query(d->contact_user, tm, rm, reach, &s0, &n0) && d->contact_query(d->contact_user, tm, held, 4.0f * reach, &s1, &n1)) {
            float off = kly_v3_dot(kly_v3_sub(rm, s0), n0);
            KlyVec3 to = kly_v3_add(s1, kly_v3_scale(n1, off));
            /* the run's samples hold the mean (hold_contacts): move it, eased like the hold */
            uint32_t a = i, b = j;
            while (a > 0 && lock[a - 1] > 0) a--;
            while (b < n && lock[b] > 0) b++;
            for (uint32_t k = a; k < b; ++k) want[k] = kly_v3_add(want[k], kly_v3_scale(kly_v3_sub(to, held), lock[k]));
        }
        i = j;
    }
}

/* One run of the sampled conversion at the given times. With `force`,
 * the contacts are those (no detection); with `save` (and !write), the
 * detected contacts are handed back and nothing is written. */
static void sampled_pass(const KlyClip *src, const KlyCharRetargetDesc *d, const BakeCtx *bc, const uint8_t *src_loc, KlyClip *out,
                         KlyCharRetargetReport *rep, const float *times, uint32_t n, const ContactFlags *force, ContactFlags *save,
                         bool write) {
    const KlySkeleton *S = bc->s, *T = bc->t;
    uint32_t ns = bc->ns, nt = bc->nt;
    KlyRig *rs = kly_rig_create(&(KlyRigDesc){ S, NULL, 0 }), *rt = kly_rig_create(&(KlyRigDesc){ T, NULL, 0 });
    KlyClipBinding *bs = kly_clip_bind(src, rs, &(KlyBindDesc){ -1, 0 });
    uint32_t *cur = kly_calloc(kly_clip_binding_channel_count(bs) + 1, sizeof(uint32_t));
    KlyPose ps, pt;
    kly_pose_init(&ps, rs);
    kly_pose_init(&pt, rt);
    KlyMat4 *ms = kly_alloc(sizeof(KlyMat4) * ns), *mt = kly_alloc(sizeof(KlyMat4) * nt);
    KlyQuat *rot = kly_alloc(sizeof(KlyQuat) * nt * n);
    KlyVec3 *hips = kly_alloc(sizeof(KlyVec3) * n);
    KlyVec3 *loc = kly_alloc(sizeof(KlyVec3) * nt * n);
    KlyQuat Fsi = kly_quat_conj(bc->Fs);
    int32_t th = kly_skeleton_find(T, "Hips");
    int32_t sh = th >= 0 ? bc->src_of[th] : -1;
    KlyVec3 sh_rest = sh >= 0 ? kly_quat_rotate(Fsi, p_of(kly_skeleton_bone(S, (uint32_t)sh)->rest_model)) : kly_v3(0, 0, 0);
    KlyVec3 th_rest = th >= 0 ? kly_quat_rotate(kly_quat_conj(bc->Ft), p_of(kly_skeleton_bone(T, (uint32_t)th)->rest_model))
                              : kly_v3(0, 0, 0);

    /* limbs: legs (with toes) and arms */
    LimbTrack limbs[4];
    bool legs = d->foot_ik || d->limb_length, arms = d->hand_ik || d->limb_length;
    for (int l = 0; l < 4; ++l) {
        LimbTrack *lt = &limbs[l];
        *lt = (LimbTrack){ -1, -1, -1, -1, -1, -1, l >= 2, -1, NULL, NULL, NULL, NULL, NULL, NULL, 0, 0 };
        if (!(lt->arm ? arms : legs)) continue;
        const char *side = l & 1 ? "Right" : "Left";
        char nm[4][32];
        snprintf(nm[0], 32, "%s%s", side, lt->arm ? "Arm" : "UpLeg");
        snprintf(nm[1], 32, "%s%s", side, lt->arm ? "ForeArm" : "Leg");
        snprintf(nm[2], 32, "%s%s", side, lt->arm ? "Hand" : "Foot");
        snprintf(nm[3], 32, "%sToeBase", side);
        lt->up = kly_skeleton_find(T, nm[0]), lt->mid = kly_skeleton_find(T, nm[1]), lt->tip = kly_skeleton_find(T, nm[2]);
        if (lt->up < 0 || lt->mid < 0 || lt->tip < 0 || bc->src_of[lt->tip] < 0) {
            lt->tip = -1;
            continue;
        }
        lt->src = bc->src_of[lt->tip];
        lt->want = kly_alloc(sizeof(KlyVec3) * n);
        lt->lock = kly_calloc(n, sizeof(float));
        if (lt->arm) lt->raw = kly_alloc(sizeof(KlyVec3) * n), lt->rot = kly_alloc(sizeof(KlyQuat) * n);
        char cp[48];
        snprintf(cp, sizeof cp, "contact:%s", nm[2]);
        lt->contact_ch = kly_clip_find_channel(src, cp, 0);
        int32_t toe = lt->arm ? -1 : kly_skeleton_find(T, nm[3]);
        if (toe >= 0 && kly_skeleton_bone(T, (uint32_t)toe)->parent == lt->tip && bc->src_of[toe] >= 0) {
            lt->toe = toe, lt->src_toe = bc->src_of[toe];
            lt->toe_want = kly_alloc(sizeof(KlyVec3) * n);
            lt->toe_lock = kly_calloc(n, sizeof(float));
        }
    }

    /* folded bones whose chain bends: the parent turns so the joint below
     * lands exactly on the source's chord point (two-bone IK over the
     * parent and the folded bone) */
    int32_t *fold_tc = kly_alloc(sizeof(int32_t) * nt);
    float *fold_scale = kly_alloc(sizeof(float) * nt);
    uint8_t *fixed = kly_alloc(nt);
    bool any_fold = false;
    for (uint32_t b = 0; b < nt; ++b) {
        const KlyBone *tb = kly_skeleton_bone(T, b);
        int32_t s = bc->src_of[b], e = s >= 0 ? bc->fold_end[b] : -1;
        int32_t tc = tb->child_count ? (int32_t)kly_skeleton_children(T)[tb->first_child] : -1;
        int32_t sc = tc >= 0 ? bc->src_of[tc] : -1;
        fold_tc[b] = -1;
        if (s < 0 || e == s || sc < 0 || tb->parent < 0 || !kly_skeleton_is_descendant(S, (uint32_t)sc, (uint32_t)e)) continue;
        float ls = 0, lt = kly_v3_len(kly_skeleton_bone(T, (uint32_t)tc)->rest.pos);
        for (int32_t x = sc; x >= 0 && x != s; x = kly_skeleton_bone(S, (uint32_t)x)->parent)
            ls += kly_v3_len(kly_skeleton_bone(S, (uint32_t)x)->rest.pos);
        if (ls < 1e-6f || lt < 1e-6f) continue;
        fold_tc[b] = tc, fold_scale[b] = lt / ls, any_fold = true;
    }
    KlyVec3 *P = kly_alloc(sizeof(KlyVec3) * nt);
    uint8_t observed[30] = { 0 };

    for (uint32_t i = 0; i < n; ++i) {
        kly_pose_reset(&ps, rs);
        kly_clip_sample(bs, times[i], &ps, cur);
        kly_pose_model(S, &ps, ms);
        /* target rotations in the target's facing frame (mt holds rotations only here) */
        KlyQuat *R = &rot[(size_t)i * nt];
        for (uint32_t b = 0; b < nt; ++b) {
            const KlyBone *tb = kly_skeleton_bone(T, b);
            int32_t s = bc->src_of[b];
            KlyQuat Qt = kly_quat_mul(kly_quat_conj(bc->Ft), q_of(tb->rest_model));
            KlyQuat Mp = tb->parent >= 0 ? R[tb->parent] : kly_quat_identity();
            KlyQuat Mb;
            if (s >= 0) {
                int32_t e = bc->fold_end[b];
                KlyQuat Me = kly_quat_mul(Fsi, q_of(ms[e]));
                KlyQuat Qe = kly_quat_mul(Fsi, q_of(kly_skeleton_bone(S, (uint32_t)e)->rest_model));
                Mb = kly_quat_mul(kly_quat_mul(kly_quat_mul(Me, kly_quat_conj(Qe)), bc->C[b]), Qt);
                /* folded: then swung onto the source's chord to the mapped
                 * bone below the chain, so that joint lands where it does */
                int32_t tc = tb->child_count ? (int32_t)kly_skeleton_children(T)[tb->first_child] : -1;
                int32_t sc = tc >= 0 ? bc->src_of[tc] : -1;
                if (e != s && sc >= 0 && kly_skeleton_is_descendant(S, (uint32_t)sc, (uint32_t)e) && kly_v3_len(tb->tail) > 1e-6f) {
                    KlyVec3 chord = kly_v3_sub(kly_quat_rotate(Fsi, p_of(ms[sc])), kly_quat_rotate(Fsi, p_of(ms[s])));
                    KlyVec3 now = kly_quat_rotate(Mb, kly_skeleton_bone(T, (uint32_t)tc)->rest.pos);
                    if (kly_v3_len(chord) > 1e-6f && kly_v3_len(now) > 1e-6f) Mb = kly_quat_mul(kly_quat_from_to(now, chord), Mb);
                }
            } else {
                Mb = kly_quat_mul(Mp, tb->rest.rot);
                if (tb->parent < 0) Mb = kly_quat_mul(kly_quat_conj(bc->Ft), tb->rest.rot);
            }
            R[b] = kly_quat_norm(Mb);
        }
        memset(fixed, 0, nt);
        for (uint32_t b = 0; b < nt && any_fold; ++b) {
            if (fold_tc[b] < 0) continue;
            const KlyBone *tb = kly_skeleton_bone(T, b);
            int32_t tc = fold_tc[b], tp = tb->parent;
            chain_positions(T, R, nt, P);
            KlyVec3 chord = kly_v3_sub(kly_quat_rotate(Fsi, p_of(ms[bc->src_of[tc]])), kly_quat_rotate(Fsi, p_of(ms[bc->src_of[b]])));
            KlyVec3 want = kly_v3_add(P[b], kly_v3_scale(chord, fold_scale[b]));
            /* the correction shared out by least squares: the mapped
             * ancestors above the parent (below the hips), the parent and
             * the folded bone each turn (in the model frame, the bones
             * below keeping theirs) so that the joint lands on the chord
             * point with the least sum of squared turns: the minimum-norm
             * step of the linearised landing (each bone's turn w moves the
             * joint by w x its segment towards the joint), Gauss-Newton
             * steps until it lands */
            int32_t chain[4], seg_to[4], nc = 0;
            for (int32_t x = tp >= 0 ? kly_skeleton_bone(T, (uint32_t)tp)->parent : -1, na = 0; x >= 0 && na < 2;
                 x = kly_skeleton_bone(T, (uint32_t)x)->parent) {
                if (kly_skeleton_bone(T, (uint32_t)x)->parent < 0 || x == th) break;
                if (bc->src_of[x] >= 0) chain[nc++] = x, na++;
            }
            chain[nc++] = tp, chain[nc++] = (int32_t)b;
            for (int32_t k = 0; k < nc; ++k) {
                /* the joint each bone's segment runs to: the next one down the chain */
                int32_t x = chain[k], c = k + 1 < nc ? chain[k + 1] : tc;
                while (kly_skeleton_bone(T, (uint32_t)c)->parent != x) c = kly_skeleton_bone(T, (uint32_t)c)->parent;
                seg_to[k] = c;
            }
            for (int it = 0; it < FOLD_LSQ_STEPS; ++it) {
                chain_positions(T, R, nt, P);
                KlyVec3 err = kly_v3_sub(want, P[tc]);
                if (kly_v3_len(err) < 1e-7f) break;
                /* A = sum |s|^2 I - s s^T (+ a little damping); A y = err; w = s x y */
                float A[3][3] = { { 0 } }, tr = 0;
                KlyVec3 sg[4];
                for (int32_t k = 0; k < nc; ++k) {
                    /* its segment (turning it moves everything below by w x s) */
                    KlyVec3 sv = kly_v3_sub(P[seg_to[k]], P[chain[k]]);
                    sg[k] = sv;
                    float l2 = kly_v3_len2(sv), v3[3] = { sv.x, sv.y, sv.z };
                    tr += l2;
                    for (int r = 0; r < 3; ++r)
                        for (int q = 0; q < 3; ++q) A[r][q] += (r == q ? l2 : 0.0f) - v3[r] * v3[q];
                }
                for (int r = 0; r < 3; ++r) A[r][r] += 1e-6f * tr + 1e-12f;
                KlyVec3 y;
                if (!solve3(A, err, &y)) break;
                for (int32_t k = 0; k < nc; ++k) {
                    KlyVec3 w = kly_v3_cross(sg[k], y);
                    float ang = kly_v3_len(w);
                    if (ang < 1e-9f) continue;
                    R[chain[k]] = kly_quat_norm(kly_quat_mul(kly_quat_axis_angle(kly_v3_scale(w, 1.0f / ang), ang), R[chain[k]]));
                }
            }
            for (int32_t k = 0; k < nc; ++k) fixed[chain[k]] = 1;
            /* unmapped bones keep their rest relative to their parent */
            for (uint32_t c = 0; c < nt; ++c) {
                const KlyBone *cb = kly_skeleton_bone(T, c);
                if (bc->src_of[c] < 0 && !fixed[c] && cb->parent >= 0) R[c] = kly_quat_norm(kly_quat_mul(R[cb->parent], cb->rest.rot));
            }
        }
        /* finger curl for segments without a source: fingers with two
         * mapped segments first (their own ratio), then those with one,
         * taking the ratio of the nearest finger of the hand that has two */
        for (int side = 0; side < 2 && !d->no_finger_curl; ++side) {
            float prof[5][3];
            bool prof_ok[5] = { false };
            for (int pass = 0; pass < 2; ++pass)
                for (int f = 0; f < 5; ++f) {
                    int32_t seg[3];
                    for (int k = 0; k < 3; ++k) {
                        char nm[48];
                        snprintf(nm, sizeof nm, "%sHand%s%d", side ? "Right" : "Left", g_fingers[f], k + 1);
                        seg[k] = kly_skeleton_find(T, nm);
                    }
                    /* each mapped segment's swing in its own frame, as a model axis and angle */
                    float ang[3] = { 0 };
                    KlyVec3 max_[3];
                    bool have[3] = { false };
                    int nmapped = 0;
                    for (int k = 0; k < 3; ++k) {
                        if (seg[k] < 0 || bc->src_of[seg[k]] < 0) continue;
                        const KlyBone *fb = kly_skeleton_bone(T, (uint32_t)seg[k]);
                        KlyQuat Qf = kly_quat_mul(kly_quat_conj(bc->Ft), q_of(fb->rest_model));
                        KlyQuat Mpf = fb->parent >= 0 ? R[fb->parent] : kly_quat_identity();
                        KlyQuat delta = kly_quat_mul(kly_quat_conj(kly_quat_mul(Mpf, fb->rest.rot)), R[seg[k]]);
                        KlyVec3 dir = kly_v3_len(fb->tail) > 1e-6f ? kly_v3_norm(fb->tail) : kly_v3(0, 1, 0), axis;
                        ang[k] = swing_of(delta, dir, &axis);
                        max_[k] = kly_quat_rotate(Qf, axis);
                        have[k] = true, nmapped++;
                    }
                    if (!nmapped || (pass == 0) != (nmapped >= 2)) continue;
                    float out_ang[3] = { ang[0], ang[1], ang[2] };
                    for (int k = 0; k < 3; ++k) {
                        if (seg[k] < 0 || bc->src_of[seg[k]] >= 0) continue;
                        /* nearest mapped segment (the lower one on a tie), and another */
                        int near = -1, nb = -1;
                        for (int dk = 1; dk < 3 && near < 0; ++dk) {
                            if (k - dk >= 0 && have[k - dk]) near = k - dk;
                            else if (k + dk < 3 && have[k + dk]) near = k + dk;
                        }
                        for (int dk = 1; dk < 3 && nb < 0; ++dk) {
                            if (near - dk >= 0 && near - dk != k && have[near - dk]) nb = near - dk;
                            else if (near + dk < 3 && near + dk != k && have[near + dk]) nb = near + dk;
                        }
                        /* share of the nearest segment's curl: from the source's own
                         * segment angles when it has two (geometric along the finger),
                         * else from the nearest finger of the hand that has two (its
                         * segments' ratio), else the fixed MCP : PIP : DIP shares */
                        float share = g_curl_share[k] / g_curl_share[near];
                        if (nb >= 0) {
                            float a_nb = ang[nb] * kly_v3_dot(max_[nb], max_[near]), a_n = ang[near];
                            float wgt = cm_saturate(fminf(fabsf(a_nb), fabsf(a_n)) / 0.2f);
                            if (a_nb * a_n > 0 && wgt > 0) {
                                float r = a_nb / a_n, e2 = (float)(k - near) / (float)(nb - near), obs;
                                if (e2 > 0.75f) obs = r;
                                else if (e2 > 0.25f) obs = sqrtf(r);
                                else if (e2 < -1.5f) obs = 1.0f / (r * r);
                                else obs = 1.0f / r;
                                obs = cm_clamp(obs, 0.0f, 1.5f);
                                share += (obs - share) * wgt;
                                uint8_t *seen = &observed[side * 15 + f * 3 + k];
                                if (!*seen) *seen = 1, rep->finger_shares_observed++;
                            }
                        } else {
                            /* thumbs follow thumbs only, fingers the nearest finger */
                            int pick = -1;
                            for (int df = 1; df < 4 && pick < 0 && f > 0; ++df) {
                                if (f - df >= 1 && prof_ok[f - df]) pick = f - df;
                                else if (f + df < 5 && prof_ok[f + df]) pick = f + df;
                            }
                            if (pick >= 0 && fabsf(prof[pick][near]) > 1e-4f) {
                                float r = prof[pick][k] / prof[pick][near];
                                float wgt = cm_saturate(fminf(fabsf(prof[pick][k]), fabsf(prof[pick][near])) / 0.2f);
                                if (r > 0 && wgt > 0) {
                                    share += (cm_clamp(r, 0.0f, 1.5f) - share) * wgt;
                                    uint8_t *seen = &observed[side * 15 + f * 3 + k];
                                    if (!*seen) *seen = 1, rep->finger_shares_borrowed++;
                                }
                            }
                        }
                        const KlyBone *kb = kly_skeleton_bone(T, (uint32_t)seg[k]);
                        KlyQuat Qk = kly_quat_mul(kly_quat_conj(bc->Ft), q_of(kb->rest_model));
                        KlyVec3 a = kly_v3_norm(kly_quat_rotate(kly_quat_conj(Qk), max_[near]));
                        KlyQuat dq = kly_quat_axis_angle(a, ang[near] * share);
                        out_ang[k] = ang[near] * share;
                        KlyQuat Mpk = kb->parent >= 0 ? R[kb->parent] : kly_quat_identity();
                        R[seg[k]] = kly_quat_norm(kly_quat_mul(kly_quat_mul(Mpk, kb->rest.rot), dq));
                        if (i == 0) rep->fingers_curled++;
                        /* children of a curled segment follow it */
                        for (int k2 = k + 1; k2 < 3; ++k2)
                            if (seg[k2] >= 0 && bc->src_of[seg[k2]] < 0) {
                                const KlyBone *cb = kly_skeleton_bone(T, (uint32_t)seg[k2]);
                                R[seg[k2]] = kly_quat_norm(kly_quat_mul(R[cb->parent], cb->rest.rot));
                            }
                    }
                    if (pass == 0) {
                        memcpy(prof[f], out_ang, sizeof out_ang);
                        prof_ok[f] = seg[0] >= 0 && seg[1] >= 0 && seg[2] >= 0;
                    }
                }
        }
        /* hips: rest + ratio * the source's offset from its rest (facing frames) */
        if (sh >= 0) {
            KlyVec3 p = kly_quat_rotate(Fsi, p_of(ms[sh]));
            hips[i] = kly_v3_add(th_rest, kly_v3_scale(kly_v3_sub(p, sh_rest), bc->ratio));
        }
        /* kept translations: the source's local offset turned into the target parent's frame */
        for (uint32_t b = 0; b < nt && d->keep_translations; ++b) {
            int32_t s = bc->src_of[b];
            const KlyBone *tb = kly_skeleton_bone(T, b);
            loc[(size_t)i * nt + b] = tb->rest.pos;
            if (s < 0 || !src_loc[s] || (int32_t)b == th) continue;
            const KlyBone *sb = kly_skeleton_bone(S, (uint32_t)s);
            KlyQuat Msp = sb->parent >= 0 ? kly_quat_mul(Fsi, q_of(ms[sb->parent])) : Fsi;
            KlyVec3 dm = kly_quat_rotate(Msp, kly_v3_sub(ps.local[s].pos, sb->rest.pos));
            KlyQuat Mtp = tb->parent >= 0 ? R[tb->parent] : kly_quat_conj(bc->Ft);
            loc[(size_t)i * nt + b] = kly_v3_add(tb->rest.pos, kly_v3_scale(kly_quat_rotate(kly_quat_conj(Mtp), dm), bc->ratio));
        }
        /* where the hands, feet and toes should be: the source's, scaled, in target model space */
        for (int l = 0; l < 4; ++l) {
            LimbTrack *lt = &limbs[l];
            if (lt->tip < 0) continue;
            lt->want[i] = kly_quat_rotate(bc->Ft, kly_v3_scale(kly_quat_rotate(Fsi, p_of(ms[lt->src])), bc->ratio));
            if (lt->raw) lt->raw[i] = kly_quat_rotate(bc->Ft, kly_quat_rotate(Fsi, p_of(ms[lt->src])));
            if (lt->rot) lt->rot[i] = kly_quat_norm(kly_quat_mul(Fsi, q_of(ms[lt->src])));
            if (lt->toe >= 0)
                lt->toe_want[i] = kly_quat_rotate(bc->Ft, kly_v3_scale(kly_quat_rotate(Fsi, p_of(ms[lt->src_toe])), bc->ratio));
        }
    }

    /* contacts: low and slow on the source (deterministic, from the samples) */
    float hs = sh >= 0 ? kly_skeleton_bone(S, (uint32_t)sh)->rest_model.m[13] : 1.0f;
    float h_thr = d->contact_height > 0 ? d->contact_height * bc->ratio : 0.05f * hs * bc->ratio;
    float v_thr = d->contact_speed > 0 ? d->contact_speed * bc->ratio : 0.25f * hs * bc->ratio;
    float hv_thr = d->contact_speed > 0 ? d->contact_speed * bc->ratio : 0.1f * hs * bc->ratio;
    float h_time = d->contact_time > 0 ? d->contact_time : 0.15f;
    float reach = d->contact_reach > 0 ? d->contact_reach : 0.12f * hs * bc->ratio;
    uint8_t *in = kly_calloc(n, 1);
    for (int l = 0; l < 4; ++l) {
        LimbTrack *lt = &limbs[l];
        if (lt->tip < 0 || n < 2 || !(lt->arm ? d->hand_ik : d->foot_ik)) continue;
        if (force && force->in[l][0]) memcpy(in, force->in[l][0], n);
        else if (lt->contact_ch >= 0)
            for (uint32_t i = 0; i < n; ++i) in[i] = kly_fcurve_eval(&src->channels.data[lt->contact_ch].curve, times[i]) > 0.5f;
        else if (lt->arm) {
            detect_contacts(lt->want, times, n, -1.0f, hv_thr, -1.0f, h_time, in);
            /* and held: the hand keeps its pose through the contact (turning
             * under contact_turn, and within a quarter of a radian of where
             * the run started), so a slow gesture that turns the hand
             * doesn't plant it in the air */
            held_pose(lt->rot, times, n, d->contact_turn > 0 ? d->contact_turn : 0.35f, h_time, in);
            /* with scene geometry: only where a surface is within reach of the source's wrist */
            for (uint32_t i = 0; i < n && d->contact_query; ++i) {
                KlyVec3 sp, sn;
                if (in[i] && !d->contact_query(d->contact_user, times[i], lt->raw[i], reach, &sp, &sn)) in[i] = 0;
            }
        }
        /* with a toe the heel's lift ends the ankle's contact (the toe's takes over) */
        else detect_contacts(lt->want, times, n, h_thr, v_thr, lt->toe >= 0 ? 0.25f * v_thr : -1.0f, 0.0f, in);
        lt->planted = hold_contacts(lt->want, lt->lock, in, times, n, 0.08f);
        if (lt->arm && d->contact_query) hold_on_surface(d, lt->want, lt->raw, lt->lock, in, times, n, reach);
        if (lt->arm) rep->hand_contact_samples += lt->planted;
        else rep->contact_samples += lt->planted;
        if (save) {
            save->in[l][0] = kly_alloc(n), save->lock[l][0] = kly_alloc(sizeof(float) * n);
            memcpy(save->in[l][0], in, n), memcpy(save->lock[l][0], lt->lock, sizeof(float) * n);
        }
        if (lt->toe < 0) continue;
        char cp[48];
        snprintf(cp, sizeof cp, "contact:%s", kly_skeleton_bone(T, (uint32_t)lt->toe)->name);
        int32_t ch = kly_clip_find_channel(src, cp, 0);
        if (force && force->in[l][1]) memcpy(in, force->in[l][1], n);
        else if (ch >= 0)
            for (uint32_t i = 0; i < n; ++i) in[i] = kly_fcurve_eval(&src->channels.data[ch].curve, times[i]) > 0.5f;
        else detect_contacts(lt->toe_want, times, n, h_thr, v_thr, -1.0f, 0.0f, in);
        lt->toe_planted = hold_contacts(lt->toe_want, lt->toe_lock, in, times, n, 0.08f);
        rep->toe_contact_samples += lt->toe_planted;
        if (save) {
            save->in[l][1] = kly_alloc(n), save->lock[l][1] = kly_alloc(sizeof(float) * n);
            memcpy(save->in[l][1], in, n), memcpy(save->lock[l][1], lt->toe_lock, sizeof(float) * n);
        }
    }
    kly_free(in);

    /* locals, IK, keys */
    float *kv[4] = { NULL, NULL, NULL, NULL };
    KlyQuat *L = NULL;
    KlyVec3 *hl = NULL;
    if (!write) goto done;
    for (int c = 0; c < 4; ++c) kv[c] = kly_alloc(sizeof(float) * n);
    L = kly_alloc(sizeof(KlyQuat) * nt * n);
    hl = kly_alloc(sizeof(KlyVec3) * n);
    for (uint32_t i = 0; i < n; ++i) {
        const KlyQuat *R = &rot[(size_t)i * nt];
        kly_pose_reset(&pt, rt);
        for (uint32_t b = 0; b < nt; ++b) {
            const KlyBone *tb = kly_skeleton_bone(T, b);
            KlyQuat lq = tb->parent >= 0 ? kly_quat_mul(kly_quat_conj(R[tb->parent]), R[b]) : kly_quat_mul(bc->Ft, R[b]);
            pt.local[b].rot = kly_quat_norm(lq);
            if (d->keep_translations) pt.local[b].pos = loc[(size_t)i * nt + b];
        }
        if (th >= 0 && sh >= 0) {
            /* the hips' model position, back into their parent's frame */
            const KlyBone *hb = kly_skeleton_bone(T, (uint32_t)th);
            KlyVec3 want = kly_quat_rotate(bc->Ft, hips[i]);
            if (hb->parent >= 0) {
                kly_pose_model(T, &pt, mt);
                KlyMat4 inv = kly_mat4_inverse(mt[hb->parent]);
                want = kly_mat4_mul_point(inv, want);
            }
            pt.local[th].pos = want;
        }
        if (legs || arms) {
            kly_pose_model(T, &pt, mt);
            for (int l = 0; l < 4; ++l) {
                const LimbTrack *lt = &limbs[l];
                if (lt->tip < 0) continue;
                KlyVec3 want = lt->want[i], toe_at = kly_v3(0, 0, 0);
                float roll = 0;
                if (lt->toe >= 0 && lt->toe_lock[i] > 0) {
                    /* heel-to-toe roll: the ankle keeps the foot's length
                     * from the held toe (swinging about it as the heel
                     * lifts), the foot turns onto it */
                    roll = lt->toe_lock[i];
                    toe_at = lt->toe_want[i];
                    float len = kly_v3_len(kly_skeleton_bone(T, (uint32_t)lt->toe)->rest.pos);
                    KlyVec3 dv = kly_v3_sub(want, toe_at);
                    if (kly_v3_len(dv) > 1e-6f) {
                        KlyVec3 a2 = kly_v3_add(toe_at, kly_v3_scale(kly_v3_norm(dv), len));
                        want = kly_v3_add(want, kly_v3_scale(kly_v3_sub(a2, want), roll));
                    }
                }
                solve_limb(T, &pt, mt, lt, want, roll, toe_at);
            }
        }
        for (uint32_t b = 0; b < nt; ++b) {
            KlyQuat q = kly_quat_norm(pt.local[b].rot);
            if (i && kly_quat_dot(q, L[(size_t)(i - 1) * nt + b]) < 0) q = (KlyQuat){ -q.x, -q.y, -q.z, -q.w };
            L[(size_t)i * nt + b] = q;
            if (d->keep_translations) loc[(size_t)i * nt + b] = pt.local[b].pos;
        }
        if (th >= 0) hl[i] = pt.local[th].pos;
    }
    for (uint32_t b = 0; b < nt; ++b) {
        const KlyBone *tb = kly_skeleton_bone(T, b);
        /* bones that never leave their rest get no channel */
        bool moves = bc->src_of[b] >= 0;
        for (uint32_t i = 0; i < n && !moves; ++i) moves = fabsf(kly_quat_dot(L[(size_t)i * nt + b], tb->rest.rot)) < 1.0f - 1e-7f;
        drop_bone_channels(out, tb->name, (int32_t)b == th || d->keep_translations);
        char path[128];
        if (moves) {
            for (uint32_t i = 0; i < n; ++i) {
                KlyQuat q = L[(size_t)i * nt + b];
                kv[0][i] = q.x, kv[1][i] = q.y, kv[2][i] = q.z, kv[3][i] = q.w;
            }
            snprintf(path, sizeof path, "bone:%s.rot", tb->name);
            for (uint32_t c = 0; c < 4; ++c) push_linear(out, path, c, times, kv[c], n);
            rep->channels_resampled++;
        }
        bool has_loc = (int32_t)b == th ? (sh >= 0 && src_loc[sh]) : (d->keep_translations && bc->src_of[b] >= 0 && src_loc[bc->src_of[b]]);
        if (has_loc) {
            for (uint32_t i = 0; i < n; ++i) {
                KlyVec3 p = (int32_t)b == th ? hl[i] : loc[(size_t)i * nt + b];
                kv[0][i] = p.x, kv[1][i] = p.y, kv[2][i] = p.z;
            }
            snprintf(path, sizeof path, "bone:%s.loc", tb->name);
            for (uint32_t c = 0; c < 3; ++c) push_linear(out, path, c, times, kv[c], n);
        }
    }
    /* the contacts as channels of KlyCharContacts (contact IK at play time) */
    static const char *const contact_field[4] = { "left_foot", "right_foot", "left_hand", "right_hand" };
    for (int l = 0; l < 4 && d->contact_channels; ++l) {
        const LimbTrack *lt = &limbs[l];
        if (lt->tip < 0 || !lt->lock || !(lt->arm ? d->hand_ik : d->foot_ik)) continue;
        char path[64];
        snprintf(path, sizeof path, "KlyCharContacts.%s", contact_field[l]);
        push_linear(out, path, 0, times, lt->lock, n);
    }
done:
    for (int c = 0; c < 4; ++c) kly_free(kv[c]);
    for (int l = 0; l < 4; ++l) {
        kly_free(limbs[l].raw);
        kly_free(limbs[l].rot);
        kly_free(limbs[l].want);
        kly_free(limbs[l].lock);
        kly_free(limbs[l].toe_want);
        kly_free(limbs[l].toe_lock);
    }
    kly_free(fold_tc);
    kly_free(fold_scale);
    kly_free(fixed);
    kly_free(P);
    kly_free(L);
    kly_free(hl);
    kly_free(rot);
    kly_free(hips);
    kly_free(loc);
    kly_free(ms);
    kly_free(mt);
    kly_free(cur);
    kly_pose_free(&ps);
    kly_pose_free(&pt);
    kly_clip_binding_destroy(bs);
    kly_rig_destroy(rs);
    kly_rig_destroy(rt);
}

/* The sampled conversion: the frame grid and every bone key; with foot or
 * hand planting, a first pass finds the contacts and the conversion then
 * samples four times as often wherever one is held or easing in or out
 * (the limbs are solved at the samples and keyed linearly, so a planted
 * wrist or toe would drift between coarse keys). */
static void retarget_sampled(const KlyClip *src, const KlyCharRetargetDesc *d, const BakeCtx *bc, const uint8_t *src_loc,
                             KlyClip *out, KlyCharRetargetReport *rep) {
    float t0 = src->start, t1 = src->end;
    for (uint32_t c = 0; c < src->channels.len; ++c) {
        float a, b;
        kly_fcurve_range(&src->channels.data[c].curve, &a, &b);
        if (src->channels.data[c].curve.key_count) t0 = fminf(t0, a), t1 = fmaxf(t1, b);
    }
    if (!(t1 > t0)) t1 = t0;
    float fps = src->fps > 0 ? src->fps : 30.0f, step = 1.0f / fps;
    uint32_t cap = 8192, n = 0;
    float *times = kly_alloc(sizeof(float) * cap);
    for (uint32_t i = 0; n < cap - 1; ++i) {
        float t = t0 + (float)i * step;
        if (t > t1 - 1e-4f) break;
        times[n++] = t;
    }
    times[n++] = t1;
    for (uint32_t c = 0; c < src->channels.len && n < cap; ++c) {
        if (strncmp(src->channels.data[c].path, "bone:", 5)) continue;
        const KlyFCurve *cv = &src->channels.data[c].curve;
        for (uint32_t k = 0; k < cv->key_count && n < cap; ++k) {
            float x = cv->keys[k].time;
            bool have = false;
            for (uint32_t i = 0; i < n && !have; ++i) have = fabsf(times[i] - x) < 1e-4f;
            if (!have) times[n++] = x;
        }
    }
    qsort(times, n, sizeof(float), cmp_float);
    if (!(d->foot_ik || d->hand_ik) || n < 2) {
        sampled_pass(src, d, bc, src_loc, out, rep, times, n, NULL, NULL, true);
        kly_free(times);
        return;
    }
    ContactFlags found = { 0 };
    KlyCharRetargetReport scratch = { 0 };
    sampled_pass(src, d, bc, src_loc, out, &scratch, times, n, NULL, &found, false);
    /* where any contact holds: three more samples between neighbours */
    enum { SUB = 4 };
    uint32_t n2 = 0;
    bool *dense = kly_calloc(n, sizeof(bool));
    for (uint32_t i = 0; i + 1 < n; ++i)
        for (int l = 0; l < 4; ++l)
            for (int k = 0; k < 2; ++k)
                if (found.lock[l][k] && (found.lock[l][k][i] > 0 || found.lock[l][k][i + 1] > 0)) dense[i] = true;
    for (uint32_t i = 0; i < n; ++i) n2 += 1 + (i + 1 < n && dense[i] ? SUB - 1 : 0);
    float *t2 = kly_alloc(sizeof(float) * n2);
    uint32_t *base = kly_alloc(sizeof(uint32_t) * n2);
    uint8_t *mid = kly_alloc(n2);
    uint32_t at = 0;
    for (uint32_t i = 0; i < n; ++i) {
        t2[at] = times[i], base[at] = i, mid[at] = 0, at++;
        if (i + 1 >= n || !dense[i]) continue;
        for (int k = 1; k < SUB; ++k) {
            t2[at] = times[i] + (times[i + 1] - times[i]) * (float)k / (float)SUB;
            base[at] = i, mid[at] = 1, at++;
        }
    }
    ContactFlags force = { 0 };
    for (int l = 0; l < 4; ++l)
        for (int k = 0; k < 2; ++k) {
            if (!found.in[l][k]) continue;
            force.in[l][k] = kly_alloc(n2);
            /* a sample between two contact samples is in contact */
            for (uint32_t j = 0; j < n2; ++j) {
                uint32_t i = base[j];
                force.in[l][k][j] = mid[j] ? (uint8_t)(found.in[l][k][i] && found.in[l][k][i + 1]) : found.in[l][k][i];
            }
        }
    /* contact counts are the first pass's (the clip's own samples) */
    uint32_t c0 = rep->contact_samples, c1 = rep->toe_contact_samples, c2 = rep->hand_contact_samples;
    sampled_pass(src, d, bc, src_loc, out, rep, t2, n2, &force, NULL, true);
    rep->contact_samples = c0 + scratch.contact_samples, rep->toe_contact_samples = c1 + scratch.toe_contact_samples;
    rep->hand_contact_samples = c2 + scratch.hand_contact_samples;
    contact_flags_free(&found);
    contact_flags_free(&force);
    kly_free(dense);
    kly_free(t2);
    kly_free(base);
    kly_free(mid);
    kly_free(times);
}

/* L_t = A L_s B for source bone sb onto target bone tb. With the target
 * parent's nearest mapped ancestor ta (the bones between keep their
 * rests) and the source bones between sb and src(ta) at rest:
 *     A = Q_t(tp)^-1 Q_t(ta) K(ta)^-1 Q_s(src(ta))^-1 Q_s(sp),  B = K(tb)
 * else A = Q_t(tp)^-1 Q_s(sp); facings convert parentless bones. */
static void sandwich_of(const KlyCharRetargetDesc *d, const KlyQuat *K, const int32_t *src_of, int32_t sb, int32_t tb,
                        KlyQuat *A, KlyQuat *B) {
    int32_t sp = sb >= 0 ? kly_skeleton_bone(d->source, (uint32_t)sb)->parent : -1;
    int32_t tp = tb >= 0 && d->target ? kly_skeleton_bone(d->target, (uint32_t)tb)->parent : -1;
    int32_t ta = tp;
    while (ta >= 0 && src_of[ta] < 0) ta = kly_skeleton_bone(d->target, (uint32_t)ta)->parent;
    *B = tb >= 0 ? K[tb] : kly_quat_conj(rest_model_rot(d->source, sb));
    if (ta >= 0)
        *A = kly_quat_mul(kly_quat_mul(kly_quat_mul(kly_quat_mul(kly_quat_conj(rest_model_rot(d->target, tp)), rest_model_rot(d->target, ta)),
                                                    kly_quat_conj(K[ta])),
                                       kly_quat_conj(rest_model_rot(d->source, src_of[ta]))),
                          rest_model_rot(d->source, sp));
    else
        *A = kly_quat_mul(kly_quat_conj(rest_model_rot(d->target, tp)), rest_model_rot(d->source, sp));
    if (tb >= 0 && src_of[tb] < 0) *B = kly_quat_mul(kly_quat_conj(rest_model_rot(d->source, sb)), rest_model_rot(d->target, tb));
    if (sp < 0) *A = kly_quat_mul(*A, kly_quat_conj(skel_facing(d->source)));
    if (tp < 0 && tb >= 0) *A = kly_quat_mul(skel_facing(d->target), *A);
}

bool kly_char_retarget_clip(const KlyClip *src, const KlyCharRetargetDesc *desc_in, KlyClip *out,
                            KlyCharRetargetReport *report) {
    KlyCharRetargetReport rep = { 0 };
    KlyCharRetargetDesc desc = desc_in ? *desc_in : (KlyCharRetargetDesc){ 0 };
    if (!src || !out) return false;
    /* a clip keyed for identity rests on a source with other rests: its
     * keys, taken to that source's own rests first */
    KlyClip src_own;
    bool src_rekeyed = false;
    if ((src->flags & KLY_CLIP_IDENTITY_REST) && desc.source && !rests_identity(desc.source)) {
        kly_clip_copy(&src_own, src);
        rekey_rest(&src_own, desc.source, false);
        src_own.flags &= ~(uint32_t)KLY_CLIP_IDENTITY_REST;
        kly_clip_finish(&src_own);
        src = &src_own;
        src_rekeyed = true;
    }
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
    int32_t src_of[KLY_SKELETON_MAX_BONES];
    KlyQuat K[KLY_SKELETON_MAX_BONES];
    uint32_t tn = desc.target ? kly_skeleton_bone_count(desc.target) : 0;
    if (tn > KLY_SKELETON_MAX_BONES) tn = KLY_SKELETON_MAX_BONES;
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

    uint8_t *done = kly_calloc(src->channels.len + 1, 1), *keyed = kly_calloc(tn + 1, 1);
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
        if (dst && desc.source && desc.target) {
            /* a second source bone for the same target (Spine3 after Spine2)
             * is unmapped: the sampled conversion folds its motion */
            int32_t s0 = kly_skeleton_find(desc.source, bname), t0 = kly_skeleton_find(desc.target, dst);
            if (s0 >= 0 && t0 >= 0 && (uint32_t)t0 < tn && src_of[t0] != s0) dst = NULL;
        }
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
        KlyQuat A, B;
        sandwich_of(&desc, K, src_of, sb, tb, &A, &B);
        char path[128];
        if (tb >= 0 && (uint32_t)tb < tn && (rot[0] || rot[1] || rot[2] || rot[3])) keyed[tb] = 1;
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
    /* mapped bones the clip doesn't rotate still take their rest-direction
     * turn (the bones below them assume it): a constant key */
    for (uint32_t b = 0; b < tn && desc.source; ++b) {
        if (keyed[b] || src_of[b] < 0) continue;
        KlyQuat A, B;
        sandwich_of(&desc, K, src_of, src_of[b], (int32_t)b, &A, &B);
        KlyQuat l = kly_quat_norm(kly_quat_mul(kly_quat_mul(A, rest_local_rot(desc.source, src_of[b])), B));
        const KlyBone *tbone = kly_skeleton_bone(desc.target, b);
        if (fabsf(kly_quat_dot(l, kly_quat_norm(tbone->rest.rot))) > 1.0f - 1e-7f) continue;
        char path[128];
        snprintf(path, sizeof path, "bone:%s.rot", tbone->name);
        float v[4] = { l.x, l.y, l.z, l.w };
        for (uint32_t c = 0; c < 4; ++c) push_linear(out, path, c, &out->start, &v[c], 1);
    }
    kly_free(keyed);

    /* the sampled conversion, where the key transform can't express it */
    if (desc.source && desc.target && tn) {
        uint32_t ns = kly_skeleton_bone_count(desc.source);
        uint8_t *mapped = kly_calloc(ns + 1, 1), *animated = kly_calloc(ns + 1, 1), *has_loc = kly_calloc(ns + 1, 1);
        for (uint32_t b = 0; b < tn; ++b)
            if (src_of[b] >= 0) mapped[src_of[b]] = 1;
        for (uint32_t ci = 0; ci < src->channels.len; ++ci) {
            char bn[96];
            const char *prop;
            if (!split_bone_path(src->channels.data[ci].path, bn, sizeof bn, &prop)) continue;
            int32_t sb = kly_skeleton_find(desc.source, bn);
            if (sb < 0) continue;
            if (!strcmp(prop, "loc")) has_loc[sb] = 1;
            else if (strcmp(prop, "scale")) animated[sb] = 1;
        }
        int32_t *fold = kly_alloc(sizeof(int32_t) * tn);
        KlyQuat *Cq = kly_alloc(sizeof(KlyQuat) * tn);
        bool sampled = desc.bake || desc.foot_ik || desc.hand_ik || desc.limb_length;
        for (uint32_t b = 0; b < tn; ++b) {
            fold[b] = src_of[b] >= 0 ? fold_end(desc.source, mapped, src_of[b]) : -1;
            if (src_of[b] >= 0 && fold[b] != src_of[b] && chain_animated(desc.source, animated, src_of[b], fold[b])) {
                sampled = true;
                rep.bones_folded++;
            }
            Cq[b] = kly_quat_mul(kly_quat_mul(rest_model_rot(desc.source, src_of[b]), K[b]),
                                 kly_quat_conj(rest_model_rot(desc.target, (int32_t)b)));
        }
        /* fingers with segments the source lacks (a mapped segment that moves) */
        for (int side = 0; side < 2 && !desc.no_finger_curl && !sampled; ++side)
            for (int f = 0; f < 5 && !sampled; ++f) {
                bool any_mapped = false, any_missing = false;
                for (int k = 0; k < 3; ++k) {
                    char nm[48];
                    snprintf(nm, sizeof nm, "%sHand%s%d", side ? "Right" : "Left", g_fingers[f], k + 1);
                    int32_t t = kly_skeleton_find(desc.target, nm);
                    if (t < 0 || (uint32_t)t >= tn) continue;
                    if (src_of[t] >= 0 && animated[src_of[t]]) any_mapped = true;
                    else if (src_of[t] < 0) any_missing = true;
                }
                sampled = any_mapped && any_missing;
            }
        if (sampled) {
            BakeCtx bc = { desc.source, desc.target, ns, tn, src_of, fold, Cq, skel_facing(desc.source), skel_facing(desc.target), ratio };
            retarget_sampled(src, &desc, &bc, has_loc, out, &rep);
        }
        kly_free(fold);
        kly_free(Cq);
        kly_free(mapped);
        kly_free(animated);
        kly_free(has_loc);
    }
    /* character targets get identity-frame keys (KLY_CLIP_IDENTITY_REST):
     * the clip then plays on every character, on either rest */
    if (desc.target) {
        out->flags &= ~(uint32_t)KLY_CLIP_IDENTITY_REST;
        int32_t root = kly_skeleton_find(desc.target, "Root");
        if (root >= 0 && kly_skeleton_bone(desc.target, (uint32_t)root)->parent < 0) {
            if (!rests_identity(desc.target)) rekey_rest(out, desc.target, true);
            out->flags |= KLY_CLIP_IDENTITY_REST;
        }
    }
    kly_clip_finish(out);
    if (src_rekeyed) kly_clip_free(&src_own);
    if (report) *report = rep;
    return true;
}
