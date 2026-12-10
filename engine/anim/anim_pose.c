/* Rigs, data paths, poses, clip binding and sampling, blending, root motion
 * (see anim_pose.h). */
#include "anim_internal.h"

#include <math.h>
#include <stdlib.h>

/* ---- data paths ---- */

static bool str_eq(KlyStr s, const char *lit) { return s.len == strlen(lit) && memcmp(s.ptr, lit, s.len) == 0; }

bool kly_anim_path_parse(const char *path, KlyPathInfo *out) {
    memset(out, 0, sizeof *out);
    out->entity = (KlyStr){ "", 0 };
    out->name = (KlyStr){ "", 0 };
    if (!path || !path[0]) return false;
    size_t n = strlen(path);
    if (strncmp(path, "bone:", 5) == 0) {
        const char *rest = path + 5;
        const char *dot = strrchr(rest, '.');
        if (!dot || dot == rest) return false;
        KlyStr prop = { dot + 1, strlen(dot + 1) };
        out->name = (KlyStr){ rest, (size_t)(dot - rest) };
        if (str_eq(prop, "loc") || str_eq(prop, "location")) out->bone_prop = KLY_BONE_LOC;
        else if (str_eq(prop, "rot") || str_eq(prop, "rotation_quaternion")) out->bone_prop = KLY_BONE_ROT;
        else if (str_eq(prop, "euler") || str_eq(prop, "rotation_euler")) out->bone_prop = KLY_BONE_EULER;
        else if (str_eq(prop, "axis_angle") || str_eq(prop, "rotation_axis_angle")) out->bone_prop = KLY_BONE_AXIS_ANGLE;
        else if (str_eq(prop, "scale")) out->bone_prop = KLY_BONE_SCALE;
        else return false;
        out->kind = KLY_PATH_BONE;
        return true;
    }
    if (strncmp(path, "morph:", 6) == 0) {
        if (!path[6]) return false;
        out->name = (KlyStr){ path + 6, n - 6 };
        out->kind = KLY_PATH_MORPH;
        return true;
    }
    const char *colon = strchr(path, ':');
    const char *prop_s = path;
    if (colon) {
        out->entity = (KlyStr){ path, (size_t)(colon - path) };
        prop_s = colon + 1;
    }
    KlyStr prop = kly_str(prop_s);
    if (!prop.len) return false;
    out->name = prop;
    if (str_eq(prop, "loc") || str_eq(prop, "location") || str_eq(prop, "KlyTransform.pos")) {
        out->kind = KLY_PATH_TRANSFORM, out->bone_prop = 0;
    } else if (str_eq(prop, "rot") || str_eq(prop, "rotation_quaternion") || str_eq(prop, "KlyTransform.rot")) {
        out->kind = KLY_PATH_TRANSFORM, out->bone_prop = 1;
    } else if (str_eq(prop, "scale") || str_eq(prop, "KlyTransform.scale")) {
        out->kind = KLY_PATH_TRANSFORM, out->bone_prop = 2;
    } else if (str_eq(prop, "euler") || str_eq(prop, "rotation_euler")) {
        out->kind = KLY_PATH_EULER;
    } else if (str_eq(prop, "visible") || str_eq(prop, "KlyVisibility.visible")) {
        out->kind = KLY_PATH_VISIBLE;
    } else if (str_eq(prop, "flipbook") || str_eq(prop, "KlyFlipbook.frame")) {
        out->kind = KLY_PATH_FLIPBOOK;
    } else {
        const char *dot = memchr(prop.ptr, '.', prop.len);
        if (!dot || dot == prop.ptr || dot == prop.ptr + prop.len - 1) return false;
        out->kind = KLY_PATH_PROPERTY;
    }
    return true;
}

/* ---- rigs ---- */

struct KlyRig {
    const KlySkeleton *skel;
    KlyVec(const char *) morphs; /* interned */
    KlyVec(KlySlot) slots;
    KlyVec(float) prop_rest;
    KlyMap slot_by_key;          /* key -> slot + 1 */
};

KlyRig *kly_rig_create(const KlyRigDesc *desc) {
    KlyRig *r = KLY_NEW(KlyRig);
    r->skel = desc ? desc->skeleton : NULL;
    for (uint32_t i = 0; desc && i < desc->morph_count; i++) kly_rig_add_morph(r, desc->morph_names[i]);
    return r;
}

void kly_rig_destroy(KlyRig *r) {
    if (!r) return;
    kly_vec_free(&r->morphs);
    kly_vec_free(&r->slots);
    kly_vec_free(&r->prop_rest);
    kly_map_free(&r->slot_by_key);
    kly_free(r);
}

const KlySkeleton *kly_rig_skeleton(const KlyRig *r) { return r->skel; }
uint32_t kly_rig_bone_count(const KlyRig *r) { return kly_skeleton_bone_count(r->skel); }
uint32_t kly_rig_morph_count(const KlyRig *r) { return r->morphs.len; }
const char *kly_rig_morph_name(const KlyRig *r, uint32_t i) { return i < r->morphs.len ? r->morphs.data[i] : ""; }

int32_t kly_rig_find_morph(const KlyRig *r, const char *name) {
    const char *in = kly_intern_c(name);
    for (uint32_t i = 0; i < r->morphs.len; i++)
        if (r->morphs.data[i] == in) return (int32_t)i;
    return -1;
}

uint32_t kly_rig_add_morph(KlyRig *r, const char *name) {
    int32_t i = kly_rig_find_morph(r, name);
    if (i >= 0) return (uint32_t)i;
    kly_vec_push(&r->morphs, kly_intern_c(name));
    return r->morphs.len - 1;
}

uint32_t kly_rig_slot_count(const KlyRig *r) { return r->slots.len; }
const KlySlot *kly_rig_slot(const KlyRig *r, uint32_t i) { return i < r->slots.len ? &r->slots.data[i] : NULL; }
uint32_t kly_rig_prop_count(const KlyRig *r) { return r->prop_rest.len; }
const float *kly_rig_prop_rest(const KlyRig *r) { return r->prop_rest.data; }

void kly_rig_set_prop_rest(KlyRig *r, uint32_t first, const float *values, uint32_t count) {
    for (uint32_t i = 0; i < count && first + i < r->prop_rest.len; i++) r->prop_rest.data[first + i] = values[i];
}

int32_t kly_rig_slot_for(KlyRig *r, const char *path, uint32_t index, uint32_t rotation_mode) {
    KlyPathInfo pi;
    if (!kly_anim_path_parse(path, &pi) || pi.kind == KLY_PATH_BONE || pi.kind == KLY_PATH_MORPH) return -1;
    uint32_t kind, width = 1;
    switch (pi.kind) {
    case KLY_PATH_TRANSFORM: kind = KLY_SLOT_TRANSFORM, width = 10; break;
    case KLY_PATH_EULER: kind = KLY_SLOT_EULER, width = 3; break;
    case KLY_PATH_VISIBLE: kind = KLY_SLOT_VISIBLE; break;
    case KLY_PATH_FLIPBOOK: kind = KLY_SLOT_FLIPBOOK; break;
    default: kind = KLY_SLOT_PROPERTY; break;
    }
    if (kind == KLY_SLOT_PROPERTY && index > 4096) return -1;
    /* transform-like slots cover the whole target, properties one float */
    uint64_t key = kly_hash_combine(kly_hash_str(pi.entity), kind);
    if (kind == KLY_SLOT_PROPERTY) key = kly_hash_combine(kly_hash_combine(key, kly_hash_str(pi.name)), index);
    uint64_t v;
    if (kly_map_get(&r->slot_by_key, key, &v)) return (int32_t)v - 1;
    KlySlot s = { 0 };
    s.entity_path = kly_intern(pi.entity);
    s.property = kind == KLY_SLOT_PROPERTY ? kly_intern(pi.name)
                 : kind == KLY_SLOT_TRANSFORM ? kly_intern_c("KlyTransform")
                 : kind == KLY_SLOT_EULER     ? kly_intern_c("euler")
                 : kind == KLY_SLOT_VISIBLE   ? kly_intern_c("KlyVisibility.visible")
                                              : kly_intern_c("KlyFlipbook.frame");
    s.path = kind == KLY_SLOT_PROPERTY ? kly_intern_c(path) : s.property;
    s.index = kind == KLY_SLOT_PROPERTY ? index : 0;
    s.kind = kind;
    s.first = r->prop_rest.len;
    s.width = width;
    s.rotation_mode = kind == KLY_SLOT_EULER ? (rotation_mode ? rotation_mode : KLY_ROT_XYZ) : 0;
    s.discrete = kind == KLY_SLOT_VISIBLE || kind == KLY_SLOT_FLIPBOOK;
    for (uint32_t i = 0; i < width; i++) kly_vec_push(&r->prop_rest, 0.0f);
    if (kind == KLY_SLOT_TRANSFORM) {
        float id[10] = { 0, 0, 0, 0, 0, 0, 1, 1, 1, 1 };
        memcpy(&r->prop_rest.data[s.first], id, sizeof id);
    }
    if (kind == KLY_SLOT_VISIBLE) r->prop_rest.data[s.first] = 1.0f;
    kly_vec_push(&r->slots, s);
    kly_map_set(&r->slot_by_key, key, r->slots.len);
    return (int32_t)r->slots.len - 1;
}

/* A saved slot made again (saves: kly_anim_attach_save) with the flags its
 * clips had given it. Returns the slot, or -1. */
int32_t anim_rig_slot_restore(KlyRig *r, uint32_t kind, const char *entity_path, const char *property, uint32_t index,
                              uint32_t rotation_mode, bool discrete) {
    const char *prop = kind == KLY_SLOT_TRANSFORM ? "loc"
                       : kind == KLY_SLOT_EULER   ? "euler"
                       : kind == KLY_SLOT_VISIBLE ? "visible"
                       : kind == KLY_SLOT_FLIPBOOK ? "flipbook"
                                                   : property;
    if (kind > KLY_SLOT_FLIPBOOK || !prop || !prop[0]) return -1;
    KlyStrBuf path = { 0 };
    if (entity_path && entity_path[0]) kly_sb_appendf(&path, "%s:", entity_path);
    kly_sb_append_c(&path, prop);
    int32_t si = kly_rig_slot_for(r, kly_sb_cstr(&path), kind == KLY_SLOT_PROPERTY ? index : 0, rotation_mode);
    kly_sb_free(&path);
    if (si < 0 || r->slots.data[si].kind != kind) return -1;
    KlySlot *s = &r->slots.data[si];
    s->discrete = discrete;
    if (kind == KLY_SLOT_EULER && rotation_mode) s->rotation_mode = rotation_mode;
    return si;
}

/* ---- poses ---- */

static void pose_alloc(KlyPose *p, uint32_t bones, uint32_t morphs, uint32_t props) {
    p->bone_count = bones, p->morph_count = morphs, p->prop_count = props;
    p->local = (KlyTransform *)kly_realloc(p->local, sizeof(KlyTransform) * (bones ? bones : 1));
    p->morphs = (float *)kly_realloc(p->morphs, sizeof(float) * (morphs ? morphs : 1));
    p->props = (float *)kly_realloc(p->props, sizeof(float) * (props ? props : 1));
    p->written = (uint8_t *)kly_realloc(p->written, bones + morphs + props + 1);
}

void kly_pose_init(KlyPose *p, const KlyRig *rig) {
    memset(p, 0, sizeof *p);
    pose_alloc(p, kly_rig_bone_count(rig), rig->morphs.len, rig->prop_rest.len);
    kly_pose_reset(p, rig);
}

void kly_pose_free(KlyPose *p) {
    kly_free(p->local);
    kly_free(p->morphs);
    kly_free(p->props);
    kly_free(p->written);
    memset(p, 0, sizeof *p);
}

void kly_pose_resize(KlyPose *p, const KlyRig *rig) {
    uint32_t ob = p->bone_count, om = p->morph_count, op = p->prop_count;
    uint32_t nb = kly_rig_bone_count(rig), nm = rig->morphs.len, np = rig->prop_rest.len;
    if (nb == ob && nm == om && np == op) return;
    /* written flags are laid out bones | morphs | props: rebuild them */
    uint8_t *old = (uint8_t *)kly_alloc(ob + om + op + 1);
    memcpy(old, p->written, ob + om + op);
    pose_alloc(p, nb, nm, np);
    memset(p->written, 0, nb + nm + np);
    memcpy(p->written, old, KLY_MIN(ob, nb));
    memcpy(p->written + nb, old + ob, KLY_MIN(om, nm));
    memcpy(p->written + nb + nm, old + ob + om, KLY_MIN(op, np));
    kly_free(old);
    const KlyBone *bones = kly_skeleton_bones(rig->skel);
    for (uint32_t i = ob; i < nb; i++) p->local[i] = bones[i].rest;
    for (uint32_t i = om; i < nm; i++) p->morphs[i] = 0.0f;
    for (uint32_t i = op; i < np; i++) p->props[i] = rig->prop_rest.data[i];
}

void kly_pose_reset(KlyPose *p, const KlyRig *rig) {
    const KlyBone *bones = kly_skeleton_bones(rig->skel);
    for (uint32_t i = 0; i < p->bone_count; i++) p->local[i] = bones ? bones[i].rest : kly_transform_identity();
    if (p->morph_count) memset(p->morphs, 0, sizeof(float) * p->morph_count);
    uint32_t np = KLY_MIN(p->prop_count, rig->prop_rest.len);
    if (np) memcpy(p->props, rig->prop_rest.data, sizeof(float) * np);
    memset(p->written, 0, p->bone_count + p->morph_count + p->prop_count);
}

void kly_pose_copy(KlyPose *dst, const KlyPose *src) {
    if (dst->bone_count != src->bone_count || dst->morph_count != src->morph_count || dst->prop_count != src->prop_count)
        pose_alloc(dst, src->bone_count, src->morph_count, src->prop_count);
    memcpy(dst->local, src->local, sizeof(KlyTransform) * src->bone_count);
    memcpy(dst->morphs, src->morphs, sizeof(float) * src->morph_count);
    memcpy(dst->props, src->props, sizeof(float) * src->prop_count);
    memcpy(dst->written, src->written, src->bone_count + src->morph_count + src->prop_count);
}

uint64_t kly_pose_hash(const KlyPose *p, uint64_t seed) {
    uint64_t h = kly_hash_bytes(p->local, sizeof(KlyTransform) * p->bone_count, seed);
    h = kly_hash_bytes(p->morphs, sizeof(float) * p->morph_count, h);
    return kly_hash_bytes(p->props, sizeof(float) * p->prop_count, h);
}

/* ---- masks and blending ---- */

void kly_pose_mask_bones(KlyPoseMaskData *out, const KlySkeleton *s, const char *const *names, uint32_t count,
                         bool children, float weight) {
    out->bone_count = kly_skeleton_bone_count(s);
    out->bones = KLY_NEW_ARRAY(float, out->bone_count ? out->bone_count : 1);
    for (uint32_t i = 0; i < count; i++) {
        int32_t b = kly_skeleton_find(s, names[i]);
        if (b < 0) continue;
        out->bones[b] = weight;
        if (!children) continue;
        for (uint32_t c = (uint32_t)b + 1; c < out->bone_count; c++)
            if (kly_skeleton_is_descendant(s, c, (uint32_t)b)) out->bones[c] = weight;
    }
}

void kly_pose_mask_free(KlyPoseMaskData *m) {
    kly_free(m->bones);
    memset(m, 0, sizeof *m);
}

static float mw(const float *arr, uint32_t i) { return arr ? arr[i] : 1.0f; }

void kly_pose_blend(KlyPose *out, const KlyPose *a, const KlyPose *b, float weight, const KlyPoseMask *mask) {
    const float *mb = mask ? mask->bones : NULL, *mm = mask ? mask->morphs : NULL, *mp = mask ? mask->props : NULL;
    uint32_t nb = KLY_MIN(KLY_MIN(a->bone_count, b->bone_count), out->bone_count);
    for (uint32_t i = 0; i < nb; i++) {
        float w = weight * mw(mb, i);
        const KlyTransform *x = &a->local[i], *y = &b->local[i];
        KlyTransform r;
        r.pos = kly_v3_lerp(x->pos, y->pos, w);
        r.scale = kly_v3_lerp(x->scale, y->scale, w);
        r.rot = w == 0.0f ? x->rot : w == 1.0f ? y->rot : kly_quat_nlerp(x->rot, y->rot, w);
        out->local[i] = r;
        out->written[i] = (uint8_t)(a->written[i] | (w > 0.0f ? b->written[i] : 0));
    }
    uint32_t nm = KLY_MIN(KLY_MIN(a->morph_count, b->morph_count), out->morph_count);
    for (uint32_t i = 0; i < nm; i++) {
        float w = weight * mw(mm, i);
        out->morphs[i] = a->morphs[i] + (b->morphs[i] - a->morphs[i]) * w;
        out->written[out->bone_count + i] = (uint8_t)(a->written[a->bone_count + i] | (w > 0 ? b->written[b->bone_count + i] : 0));
    }
    uint32_t np = KLY_MIN(KLY_MIN(a->prop_count, b->prop_count), out->prop_count);
    for (uint32_t i = 0; i < np; i++) {
        float w = weight * mw(mp, i);
        uint32_t wa = a->bone_count + a->morph_count + i, wb = b->bone_count + b->morph_count + i;
        out->props[i] = a->props[i] + (b->props[i] - a->props[i]) * w;
        out->written[out->bone_count + out->morph_count + i] = (uint8_t)(a->written[wa] | (w > 0 ? b->written[wb] : 0));
    }
}

void kly_pose_make_additive(KlyPose *delta, const KlyPose *pose, const KlyPose *ref) {
    uint32_t nb = KLY_MIN(KLY_MIN(pose->bone_count, ref->bone_count), delta->bone_count);
    for (uint32_t i = 0; i < nb; i++) {
        const KlyTransform *p = &pose->local[i], *r = &ref->local[i];
        KlyTransform d;
        d.pos = kly_v3_sub(p->pos, r->pos);
        d.rot = kly_quat_norm(kly_quat_mul(kly_quat_conj(r->rot), p->rot));
        d.scale = kly_v3(r->scale.x != 0 ? p->scale.x / r->scale.x : 1, r->scale.y != 0 ? p->scale.y / r->scale.y : 1,
                         r->scale.z != 0 ? p->scale.z / r->scale.z : 1);
        delta->local[i] = d;
    }
    uint32_t nm = KLY_MIN(KLY_MIN(pose->morph_count, ref->morph_count), delta->morph_count);
    for (uint32_t i = 0; i < nm; i++) delta->morphs[i] = pose->morphs[i] - ref->morphs[i];
    uint32_t np = KLY_MIN(KLY_MIN(pose->prop_count, ref->prop_count), delta->prop_count);
    for (uint32_t i = 0; i < np; i++) delta->props[i] = pose->props[i] - ref->props[i];
    memcpy(delta->written, pose->written, pose->bone_count + pose->morph_count + pose->prop_count);
}

void kly_pose_add(KlyPose *out, const KlyPose *base, const KlyPose *delta, float weight, const KlyPoseMask *mask) {
    const float *mb = mask ? mask->bones : NULL, *mm = mask ? mask->morphs : NULL, *mp = mask ? mask->props : NULL;
    uint32_t nb = KLY_MIN(KLY_MIN(base->bone_count, delta->bone_count), out->bone_count);
    for (uint32_t i = 0; i < nb; i++) {
        float w = weight * mw(mb, i);
        const KlyTransform *b = &base->local[i], *d = &delta->local[i];
        KlyTransform r;
        r.pos = kly_v3_add(b->pos, kly_v3_scale(d->pos, w));
        KlyQuat dq = w == 1.0f ? d->rot : kly_quat_nlerp(kly_quat_identity(), d->rot, w);
        r.rot = kly_quat_norm(kly_quat_mul(b->rot, dq));
        r.scale = kly_v3_mul(b->scale, kly_v3_lerp(kly_v3(1, 1, 1), d->scale, w));
        out->local[i] = r;
        out->written[i] = (uint8_t)(base->written[i] | (w > 0 ? delta->written[i] : 0));
    }
    uint32_t nm = KLY_MIN(KLY_MIN(base->morph_count, delta->morph_count), out->morph_count);
    for (uint32_t i = 0; i < nm; i++) out->morphs[i] = base->morphs[i] + delta->morphs[i] * weight * mw(mm, i);
    uint32_t np = KLY_MIN(KLY_MIN(base->prop_count, delta->prop_count), out->prop_count);
    for (uint32_t i = 0; i < np; i++) out->props[i] = base->props[i] + delta->props[i] * weight * mw(mp, i);
}

/* ---- model space ---- */

static KlyMat4 bone_model(const KlyBone *b, const KlyMat4 *parent, KlyTransform local) {
    if (!parent) return kly_transform_matrix(local);
    if (!(b->flags & (KLY_BONE_NO_INHERIT_ROTATION | KLY_BONE_NO_INHERIT_SCALE)))
        return kly_mat4_mul(*parent, kly_transform_matrix(local));
    KlyTransform pt = kly_transform_from_mat4(*parent);
    KlyTransform r;
    r.pos = kly_mat4_mul_point(*parent, local.pos);
    r.rot = (b->flags & KLY_BONE_NO_INHERIT_ROTATION) ? local.rot : kly_quat_norm(kly_quat_mul(pt.rot, local.rot));
    r.scale = (b->flags & KLY_BONE_NO_INHERIT_SCALE) ? local.scale : kly_v3_mul(pt.scale, local.scale);
    return kly_transform_matrix(r);
}

void kly_pose_model(const KlySkeleton *s, const KlyPose *p, KlyMat4 *model) {
    const KlyBone *bones = kly_skeleton_bones(s);
    uint32_t n = KLY_MIN(kly_skeleton_bone_count(s), p->bone_count);
    for (uint32_t i = 0; i < n; i++)
        model[i] = bone_model(&bones[i], bones[i].parent >= 0 ? &model[bones[i].parent] : NULL, p->local[i]);
}

void kly_pose_model_children(const KlySkeleton *s, const KlyPose *p, uint32_t bone, KlyMat4 *model) {
    const KlyBone *bones = kly_skeleton_bones(s);
    uint32_t n = KLY_MIN(kly_skeleton_bone_count(s), p->bone_count);
    /* descendants have larger indices; walk forward marking the subtree */
    for (uint32_t i = bone + 1; i < n; i++)
        if (kly_skeleton_is_descendant(s, i, bone))
            model[i] = bone_model(&bones[i], &model[bones[i].parent], p->local[i]);
}

void kly_pose_set_model(const KlySkeleton *s, KlyPose *p, const KlyMat4 *model, uint32_t bone, KlyMat4 m) {
    const KlyBone *b = kly_skeleton_bone(s, bone);
    if (!b || bone >= p->bone_count) return;
    KlyMat4 local = b->parent >= 0 ? kly_mat4_mul(kly_mat4_inverse(model[b->parent]), m) : m;
    KlyTransform t = kly_transform_from_mat4(local);
    if (b->flags & (KLY_BONE_NO_INHERIT_ROTATION | KLY_BONE_NO_INHERIT_SCALE)) {
        KlyTransform mt = kly_transform_from_mat4(m);
        if (b->flags & KLY_BONE_NO_INHERIT_ROTATION) t.rot = mt.rot;
        if (b->flags & KLY_BONE_NO_INHERIT_SCALE) t.scale = mt.scale;
    }
    p->local[bone] = t;
    p->written[bone] = 1;
}

/* ---- binding ---- */

enum { E_LOC, E_QUAT, E_EULER, E_AXIS, E_SCALE, E_MORPH, E_PROP };

typedef struct BindEntry {
    const KlyFCurve *curve;
    uint16_t kind, comp;
    uint32_t target;  /* bone, morph or prop float index */
} BindEntry;

typedef struct RotBone {
    uint32_t bone;
    uint32_t mode;    /* KlyRotationMode (euler or axis-angle) */
} RotBone;

struct KlyClipBinding {
    const KlyClip *clip;
    KlyRig *rig;
    BindEntry *entries;
    uint32_t count, unresolved;
    RotBone *rot_bones;          /* bones animated with euler / axis-angle */
    uint32_t rot_count;
    uint32_t *quat_bones;        /* bones with quaternion channels (normalised after) */
    uint32_t quat_count;
    int32_t root_bone;
    uint32_t root_flags;
    uint32_t *root_entries;      /* entries of the root bone */
    uint32_t root_entry_count;
    KlyTransform root_start;     /* root local at clip start (identity frame for rest-converted clips) */
    /* KLY_CLIP_IDENTITY_REST on a skeleton with other rests: each keyed
     * bone's local is taken to the identity frame before sampling and back
     * after (L' = A_p^-1 L A_b, pos' = A_p^-1 pos), A = the bone's rest
     * model rotation relative to its root bone's. */
    KlyQuat *rest_a;             /* per bone, or NULL: no conversion */
    uint32_t *conv_bones;        /* keyed bones with a non-identity A or parent A */
    uint32_t conv_count;
};

static void add_unique(uint32_t **arr, uint32_t *n, uint32_t v) {
    for (uint32_t i = 0; i < *n; i++)
        if ((*arr)[i] == v) return;
    *arr = (uint32_t *)kly_realloc(*arr, sizeof(uint32_t) * (*n + 1));
    (*arr)[(*n)++] = v;
}

static void sample_root(const KlyClipBinding *b, float t, KlyTransform *out);

static KlyQuat rest_rot_of(const KlyBone *bone) { return kly_quat_norm(kly_quat_from_mat4(bone->rest_model)); }

static bool quat_is_identity(KlyQuat q) { return fabsf(q.w) > 1.0f - 1e-7f; }

/* Rest model rotations relative to each bone's root bone; bones keyed by
 * the clip whose frame differs from the identity frame get converted. */
static void bind_rest_conversion(KlyClipBinding *b, const KlySkeleton *skel) {
    uint32_t n = kly_skeleton_bone_count(skel);
    if (!n) return;
    KlyQuat *a = KLY_NEW_ARRAY(KlyQuat, n);
    bool any = false;
    for (uint32_t i = 0; i < n; i++) {
        const KlyBone *bone = kly_skeleton_bone(skel, i);
        int32_t r = (int32_t)i;
        while (kly_skeleton_bone(skel, (uint32_t)r)->parent >= 0) r = kly_skeleton_bone(skel, (uint32_t)r)->parent;
        a[i] = r == (int32_t)i ? kly_quat_identity()
                               : kly_quat_norm(kly_quat_mul(kly_quat_conj(rest_rot_of(kly_skeleton_bone(skel, (uint32_t)r))), rest_rot_of(bone)));
        any |= !quat_is_identity(a[i]);
    }
    if (!any) {
        kly_free(a);
        return;
    }
    b->rest_a = a;
    for (uint32_t i = 0; i < b->count; i++) {
        const BindEntry *e = &b->entries[i];
        if (e->kind > E_SCALE) continue;
        int32_t p = kly_skeleton_bone(skel, e->target)->parent;
        if (quat_is_identity(a[e->target]) && (p < 0 || quat_is_identity(a[p]))) continue;
        add_unique(&b->conv_bones, &b->conv_count, e->target);
    }
}

static KlyQuat parent_a(const KlyClipBinding *b, uint32_t bone) {
    int32_t p = kly_skeleton_bone(b->rig->skel, bone)->parent;
    return p >= 0 ? b->rest_a[p] : kly_quat_identity();
}

/* A local of this skeleton in the identity frame (L = A_p L' A_b^-1). */
static KlyTransform to_identity_frame(const KlyClipBinding *b, uint32_t bone, KlyTransform t) {
    if (!b->rest_a) return t;
    KlyQuat ap = parent_a(b, bone);
    t.pos = kly_quat_rotate(ap, t.pos);
    t.rot = kly_quat_norm(kly_quat_mul(kly_quat_mul(ap, t.rot), kly_quat_conj(b->rest_a[bone])));
    return t;
}

static KlyTransform from_identity_frame(const KlyClipBinding *b, uint32_t bone, KlyTransform t) {
    if (!b->rest_a) return t;
    KlyQuat api = kly_quat_conj(parent_a(b, bone));
    t.pos = kly_quat_rotate(api, t.pos);
    t.rot = kly_quat_norm(kly_quat_mul(kly_quat_mul(api, t.rot), b->rest_a[bone]));
    return t;
}

KlyClipBinding *kly_clip_bind(const KlyClip *clip, KlyRig *rig, const KlyBindDesc *desc) {
    KlyClipBinding *b = KLY_NEW(KlyClipBinding);
    b->clip = clip;
    b->rig = rig;
    b->root_bone = desc ? desc->root_bone : -1;
    b->root_flags = desc ? desc->root_motion : 0;
    if (b->root_bone >= (int32_t)kly_rig_bone_count(rig)) b->root_bone = -1;
    b->entries = KLY_NEW_ARRAY(BindEntry, clip->channels.len ? clip->channels.len : 1);
    const KlySkeleton *skel = rig->skel;
    for (uint32_t i = 0; i < clip->channels.len; i++) {
        const KlyChannel *ch = &clip->channels.data[i];
        if (ch->curve.flags & KLY_FCURVE_MUTED) continue;
        KlyPathInfo pi;
        if (!kly_anim_path_parse(ch->path, &pi)) {
            b->unresolved++;
            continue;
        }
        BindEntry e = { &ch->curve, 0, (uint16_t)ch->index, 0 };
        if (pi.kind == KLY_PATH_BONE) {
            char name[256];
            size_t n = KLY_MIN(pi.name.len, sizeof name - 1);
            memcpy(name, pi.name.ptr, n);
            name[n] = 0;
            int32_t bone = kly_skeleton_find(skel, name);
            uint32_t maxc = pi.bone_prop == KLY_BONE_ROT || pi.bone_prop == KLY_BONE_AXIS_ANGLE ? 4 : 3;
            if (bone < 0 || ch->index >= maxc) {
                b->unresolved++;
                continue;
            }
            e.target = (uint32_t)bone;
            switch (pi.bone_prop) {
            case KLY_BONE_LOC: e.kind = E_LOC; break;
            case KLY_BONE_ROT: e.kind = E_QUAT; break;
            case KLY_BONE_EULER: e.kind = E_EULER; break;
            case KLY_BONE_AXIS_ANGLE: e.kind = E_AXIS; break;
            default: e.kind = E_SCALE; break;
            }
            if (e.kind == E_QUAT) add_unique(&b->quat_bones, &b->quat_count, (uint32_t)bone);
            if (e.kind == E_EULER || e.kind == E_AXIS) {
                uint32_t mode = e.kind == E_AXIS ? KLY_ROT_AXIS_ANGLE
                                : ch->rotation_mode && ch->rotation_mode != KLY_ROT_AXIS_ANGLE
                                    ? ch->rotation_mode
                                    : (kly_skeleton_bone(skel, (uint32_t)bone)->rotation_mode &&
                                               kly_skeleton_bone(skel, (uint32_t)bone)->rotation_mode != KLY_ROT_AXIS_ANGLE
                                           ? kly_skeleton_bone(skel, (uint32_t)bone)->rotation_mode
                                           : KLY_ROT_XYZ);
                bool found = false;
                for (uint32_t k = 0; k < b->rot_count; k++) found |= b->rot_bones[k].bone == (uint32_t)bone;
                if (!found) {
                    b->rot_bones = (RotBone *)kly_realloc(b->rot_bones, sizeof(RotBone) * (b->rot_count + 1));
                    b->rot_bones[b->rot_count++] = (RotBone){ (uint32_t)bone, mode };
                }
            }
            if ((int32_t)e.target == b->root_bone) {
                b->root_entries = (uint32_t *)kly_realloc(b->root_entries, sizeof(uint32_t) * (b->root_entry_count + 1));
                b->root_entries[b->root_entry_count++] = b->count;
            }
        } else if (pi.kind == KLY_PATH_MORPH) {
            char name[256];
            size_t n = KLY_MIN(pi.name.len, sizeof name - 1);
            memcpy(name, pi.name.ptr, n);
            name[n] = 0;
            e.kind = E_MORPH;
            e.target = kly_rig_add_morph(rig, name);
        } else {
            uint32_t maxc = pi.kind == KLY_PATH_TRANSFORM ? (pi.bone_prop == 1 ? 4u : 3u) : pi.kind == KLY_PATH_EULER ? 3u : 1u;
            if (pi.kind != KLY_PATH_PROPERTY && ch->index >= maxc) {
                b->unresolved++;
                continue;
            }
            int32_t si = kly_rig_slot_for(rig, ch->path, ch->index, ch->rotation_mode);
            if (si < 0) {
                b->unresolved++;
                continue;
            }
            KlySlot *s = &rig->slots.data[si];
            if (ch->curve.flags & KLY_FCURVE_DISCRETE) s->discrete = true;
            uint32_t off = 0;
            if (s->kind == KLY_SLOT_TRANSFORM) off = pi.bone_prop == 0 ? 0 : pi.bone_prop == 1 ? 3 : 7;
            if (s->kind == KLY_SLOT_EULER && ch->rotation_mode) s->rotation_mode = ch->rotation_mode;
            e.kind = E_PROP;
            e.target = s->first + off + (s->kind == KLY_SLOT_PROPERTY ? 0 : ch->index);
        }
        b->entries[b->count++] = e;
    }
    if (clip->flags & KLY_CLIP_IDENTITY_REST) bind_rest_conversion(b, skel);
    if (b->root_bone >= 0) {
        b->root_start = to_identity_frame(b, (uint32_t)b->root_bone, kly_skeleton_bone(skel, (uint32_t)b->root_bone)->rest);
        sample_root(b, clip->start, &b->root_start);
    }
    return b;
}

void kly_clip_binding_destroy(KlyClipBinding *b) {
    if (!b) return;
    kly_free(b->entries);
    kly_free(b->rot_bones);
    kly_free(b->quat_bones);
    kly_free(b->root_entries);
    kly_free(b->rest_a);
    kly_free(b->conv_bones);
    kly_free(b);
}

/* The rig props (slot floats) the binding's channels write: mask[prop] = 1.
 * What a clip keys is its channel list, so this is known before sampling. */
void anim_binding_mark_props(const KlyClipBinding *b, uint8_t *mask, uint32_t count) {
    if (!b) return;
    for (uint32_t i = 0; i < b->count; i++)
        if (b->entries[i].kind == E_PROP && b->entries[i].target < count) mask[b->entries[i].target] = 1;
}

const KlyClip *kly_clip_binding_clip(const KlyClipBinding *b) { return b->clip; }
uint32_t kly_clip_binding_unresolved(const KlyClipBinding *b) { return b->unresolved; }
uint32_t kly_clip_binding_channel_count(const KlyClipBinding *b) { return b->count; }

static inline float eval_entry(const BindEntry *e, float t, uint32_t *cursor) {
    return cursor ? kly_fcurve_eval_cursor(e->curve, t, cursor) : kly_fcurve_eval(e->curve, t);
}

static void set_comp(float *v, uint32_t c, float x) { v[c] = x; }

/* Euler / axis-angle values stashed in rot.xyzw while sampling. */
static void rot_begin(const KlyClipBinding *b, KlyPose *p) {
    for (uint32_t k = 0; k < b->rot_count; k++) {
        const RotBone *rb = &b->rot_bones[k];
        if (rb->bone >= p->bone_count) continue;
        KlyQuat q = p->local[rb->bone].rot;
        if (rb->mode == KLY_ROT_AXIS_ANGLE) {
            float w = q.w > 1 ? 1 : q.w < -1 ? -1 : q.w;
            float angle = 2.0f * kly_dacosf(w), s = sqrtf(fmaxf(0.0f, 1.0f - w * w));
            KlyVec3 axis = s > 1e-6f ? kly_v3(q.x / s, q.y / s, q.z / s) : kly_v3(0, 1, 0);
            p->local[rb->bone].rot = (KlyQuat){ angle, axis.x, axis.y, axis.z };
        } else {
            KlyVec3 e = kly_quat_to_euler(q, (KlyRotationMode)rb->mode);
            p->local[rb->bone].rot = (KlyQuat){ e.x, e.y, e.z, 0.0f };
        }
    }
}

static void rot_end(const KlyClipBinding *b, KlyPose *p) {
    for (uint32_t k = 0; k < b->rot_count; k++) {
        const RotBone *rb = &b->rot_bones[k];
        if (rb->bone >= p->bone_count) continue;
        KlyQuat v = p->local[rb->bone].rot;
        if (rb->mode == KLY_ROT_AXIS_ANGLE) p->local[rb->bone].rot = kly_quat_axis_angle(kly_v3(v.y, v.z, v.w), v.x);
        else p->local[rb->bone].rot = kly_quat_from_euler(kly_v3(v.x, v.y, v.z), (KlyRotationMode)rb->mode);
    }
}

static void write_entry(const BindEntry *e, float v, KlyPose *p) {
    switch (e->kind) {
    case E_LOC: set_comp(&p->local[e->target].pos.x, e->comp, v); p->written[e->target] = 1; break;
    case E_QUAT:
    case E_EULER:
    case E_AXIS: set_comp(&p->local[e->target].rot.x, e->comp, v); p->written[e->target] = 1; break;
    case E_SCALE: set_comp(&p->local[e->target].scale.x, e->comp, v); p->written[e->target] = 1; break;
    case E_MORPH:
        if (e->target < p->morph_count) {
            p->morphs[e->target] = v;
            p->written[p->bone_count + e->target] = 1;
        }
        break;
    default:
        if (e->target < p->prop_count) {
            p->props[e->target] = v;
            p->written[p->bone_count + p->morph_count + e->target] = 1;
        }
        break;
    }
}

static KlyQuat yaw_of(KlyQuat q) {
    KlyQuat t = { 0, q.y, 0, q.w };
    float l = sqrtf(t.y * t.y + t.w * t.w);
    return l > 1e-9f ? (KlyQuat){ 0, t.y / l, 0, t.w / l } : kly_quat_identity();
}

void kly_clip_sample(const KlyClipBinding *b, float t, KlyPose *p, uint32_t *cursors) {
    for (uint32_t k = 0; k < b->conv_count; k++)
        if (b->conv_bones[k] < p->bone_count) p->local[b->conv_bones[k]] = to_identity_frame(b, b->conv_bones[k], p->local[b->conv_bones[k]]);
    rot_begin(b, p);
    for (uint32_t i = 0; i < b->count; i++) {
        const BindEntry *e = &b->entries[i];
        if (e->kind <= E_SCALE && e->target >= p->bone_count) continue;
        write_entry(e, eval_entry(e, t, cursors ? &cursors[i] : NULL), p);
    }
    rot_end(b, p);
    for (uint32_t k = 0; k < b->quat_count; k++)
        if (b->quat_bones[k] < p->bone_count) p->local[b->quat_bones[k]].rot = kly_quat_norm(p->local[b->quat_bones[k]].rot);
    if (b->root_bone >= 0 && b->root_flags && (uint32_t)b->root_bone < p->bone_count) {
        KlyTransform *r = &p->local[b->root_bone];
        if (b->root_flags & KLY_ROOT_MOTION_XZ) r->pos.x = b->root_start.pos.x, r->pos.z = b->root_start.pos.z;
        if (b->root_flags & KLY_ROOT_MOTION_Y) r->pos.y = b->root_start.pos.y;
        if (b->root_flags & KLY_ROOT_MOTION_YAW) {
            KlyQuat yaw = yaw_of(r->rot);
            r->rot = kly_quat_norm(kly_quat_mul(yaw_of(b->root_start.rot), kly_quat_mul(kly_quat_conj(yaw), r->rot)));
        }
    }
    for (uint32_t k = 0; k < b->conv_count; k++)
        if (b->conv_bones[k] < p->bone_count)
            p->local[b->conv_bones[k]] = from_identity_frame(b, b->conv_bones[k], p->local[b->conv_bones[k]]);
}

/* The root bone's local transform at t (only its channels). */
static void sample_root(const KlyClipBinding *b, float t, KlyTransform *out) {
    KlyTransform tr = *out;
    bool euler = false, axis = false;
    uint32_t mode = KLY_ROT_XYZ;
    for (uint32_t k = 0; k < b->rot_count; k++)
        if ((int32_t)b->rot_bones[k].bone == b->root_bone) {
            mode = b->rot_bones[k].mode;
            euler = mode != KLY_ROT_AXIS_ANGLE;
            axis = !euler;
        }
    if (euler) {
        KlyVec3 e = kly_quat_to_euler(tr.rot, (KlyRotationMode)mode);
        tr.rot = (KlyQuat){ e.x, e.y, e.z, 0 };
    }
    for (uint32_t i = 0; i < b->root_entry_count; i++) {
        const BindEntry *e = &b->entries[b->root_entries[i]];
        float v = kly_fcurve_eval(e->curve, t);
        if (e->kind == E_LOC) set_comp(&tr.pos.x, e->comp, v);
        else if (e->kind == E_SCALE) set_comp(&tr.scale.x, e->comp, v);
        else set_comp(&tr.rot.x, e->comp, v);
    }
    if (euler) tr.rot = kly_quat_from_euler(kly_v3(tr.rot.x, tr.rot.y, tr.rot.z), (KlyRotationMode)mode);
    else if (axis) tr.rot = kly_quat_axis_angle(kly_v3(tr.rot.y, tr.rot.z, tr.rot.w), tr.rot.x);
    else tr.rot = kly_quat_norm(tr.rot);
    *out = tr;
}

/* Motion of one monotonic piece [ta, tb] in the entity's frame. */
static KlyTransform root_piece(const KlyClipBinding *b, float ta, float tb) {
    const KlyBone *rb = kly_skeleton_bone(b->rig->skel, (uint32_t)b->root_bone);
    KlyTransform a = to_identity_frame(b, (uint32_t)b->root_bone, rb->rest), c = a;
    sample_root(b, ta, &a);
    sample_root(b, tb, &c);
    KlyTransform d = kly_transform_identity();
    KlyVec3 dp = kly_v3_sub(c.pos, a.pos);
    if (!(b->root_flags & KLY_ROOT_MOTION_XZ)) dp.x = dp.z = 0;
    if (!(b->root_flags & KLY_ROOT_MOTION_Y)) dp.y = 0;
    if (b->rest_a) dp = kly_quat_rotate(kly_quat_conj(parent_a(b, (uint32_t)b->root_bone)), dp);
    if (rb->parent >= 0) dp = kly_mat4_mul_dir(kly_skeleton_bone(b->rig->skel, (uint32_t)rb->parent)->rest_model, dp);
    if (b->root_flags & KLY_ROOT_MOTION_YAW) {
        /* the entity has already turned by yaw(ta) * inv(yaw(start)) */
        KlyQuat ya = yaw_of(a.rot), yc = yaw_of(c.rot), ys = yaw_of(b->root_start.rot);
        KlyQuat frame = kly_quat_mul(ys, kly_quat_conj(ya));
        dp = kly_quat_rotate(frame, dp);
        d.rot = kly_quat_norm(kly_quat_mul(yc, kly_quat_conj(ya)));
    }
    d.pos = dp;
    return d;
}

static KlyTransform compose(KlyTransform a, KlyTransform b) {
    KlyTransform r;
    r.pos = kly_v3_add(a.pos, kly_quat_rotate(a.rot, b.pos));
    r.rot = kly_quat_norm(kly_quat_mul(a.rot, b.rot));
    r.scale = kly_v3(1, 1, 1);
    return r;
}

KlyTransform kly_clip_root_motion(const KlyClipBinding *b, float t0, float t1, int32_t wraps) {
    if (b->root_bone < 0 || !b->root_flags) return kly_transform_identity();
    float s = b->clip->start, e = b->clip->end;
    if (wraps == 0) return root_piece(b, t0, t1);
    KlyTransform r;
    if (wraps > 0) {
        r = root_piece(b, t0, e);
        KlyTransform full = root_piece(b, s, e);
        for (int32_t i = 1; i < wraps && i < 1000; i++) r = compose(r, full);
        r = compose(r, root_piece(b, s, t1));
    } else {
        r = root_piece(b, t0, s);
        KlyTransform full = root_piece(b, e, s);
        for (int32_t i = -1; i > wraps && i > -1000; i--) r = compose(r, full);
        r = compose(r, root_piece(b, e, t1));
    }
    return r;
}

/* ---- channel access by path (drivers, editors) ---- */

static bool locate(KlyRig *rig, const KlyPose *p, const char *path, uint32_t index, float **out, uint32_t *flag) {
    KlyPathInfo pi;
    if (!kly_anim_path_parse(path, &pi)) return false;
    char name[256];
    size_t n = KLY_MIN(pi.name.len, sizeof name - 1);
    memcpy(name, pi.name.ptr, n);
    name[n] = 0;
    if (pi.kind == KLY_PATH_BONE) {
        int32_t b = kly_skeleton_find(rig->skel, name);
        if (b < 0 || (uint32_t)b >= p->bone_count) return false;
        KlyTransform *t = &p->local[b];
        uint32_t maxc = pi.bone_prop == KLY_BONE_ROT ? 4 : 3;
        if (index >= maxc || pi.bone_prop == KLY_BONE_EULER || pi.bone_prop == KLY_BONE_AXIS_ANGLE) return false;
        *out = pi.bone_prop == KLY_BONE_LOC ? &t->pos.x + index : pi.bone_prop == KLY_BONE_ROT ? &t->rot.x + index : &t->scale.x + index;
        *flag = (uint32_t)b;
        return true;
    }
    if (pi.kind == KLY_PATH_MORPH) {
        int32_t m = kly_rig_find_morph(rig, name);
        if (m < 0 || (uint32_t)m >= p->morph_count) return false;
        *out = &p->morphs[m];
        *flag = p->bone_count + (uint32_t)m;
        return true;
    }
    int32_t si = kly_rig_slot_for(rig, path, index, 0);
    if (si < 0) return false;
    const KlySlot *s = &rig->slots.data[si];
    uint32_t off = s->kind == KLY_SLOT_TRANSFORM ? (pi.bone_prop == 0 ? 0 : pi.bone_prop == 1 ? 3 : 7) + index
                   : s->kind == KLY_SLOT_PROPERTY ? 0
                                                  : index;
    if (s->first + off >= p->prop_count) return false;
    *out = &p->props[s->first + off];
    *flag = p->bone_count + p->morph_count + s->first + off;
    return true;
}

int32_t anim_rig_channel_prop(const KlyRig *r, const char *path, uint32_t index) {
    KlyPathInfo pi;
    if (!kly_anim_path_parse(path, &pi) || pi.kind == KLY_PATH_BONE || pi.kind == KLY_PATH_MORPH) return -1;
    uint32_t kind = pi.kind == KLY_PATH_TRANSFORM ? KLY_SLOT_TRANSFORM
                    : pi.kind == KLY_PATH_EULER    ? KLY_SLOT_EULER
                    : pi.kind == KLY_PATH_VISIBLE  ? KLY_SLOT_VISIBLE
                    : pi.kind == KLY_PATH_FLIPBOOK ? KLY_SLOT_FLIPBOOK
                                                   : KLY_SLOT_PROPERTY;
    uint64_t key = kly_hash_combine(kly_hash_str(pi.entity), kind);
    if (kind == KLY_SLOT_PROPERTY) key = kly_hash_combine(kly_hash_combine(key, kly_hash_str(pi.name)), index);
    uint64_t v;
    if (!kly_map_get(&r->slot_by_key, key, &v)) return -1;
    const KlySlot *s = &r->slots.data[v - 1];
    uint32_t off = s->kind == KLY_SLOT_TRANSFORM ? (pi.bone_prop == 0 ? 0 : pi.bone_prop == 1 ? 3 : 7) + index
                   : s->kind == KLY_SLOT_PROPERTY ? 0
                                                  : index;
    return off < s->width ? (int32_t)(s->first + off) : -1;
}

bool anim_pose_read_written(const KlyRig *r, const KlyPose *p, const char *path, uint32_t index, float *out) {
    KlyPathInfo pi;
    if (!kly_anim_path_parse(path, &pi) || pi.kind == KLY_PATH_BONE || pi.kind == KLY_PATH_MORPH) return false;
    uint32_t kind = pi.kind == KLY_PATH_TRANSFORM ? KLY_SLOT_TRANSFORM
                    : pi.kind == KLY_PATH_EULER    ? KLY_SLOT_EULER
                    : pi.kind == KLY_PATH_VISIBLE  ? KLY_SLOT_VISIBLE
                    : pi.kind == KLY_PATH_FLIPBOOK ? KLY_SLOT_FLIPBOOK
                                                   : KLY_SLOT_PROPERTY;
    uint64_t key = kly_hash_combine(kly_hash_str(pi.entity), kind);
    if (kind == KLY_SLOT_PROPERTY) key = kly_hash_combine(kly_hash_combine(key, kly_hash_str(pi.name)), index);
    uint64_t v;
    if (!kly_map_get(&r->slot_by_key, key, &v)) return false;
    const KlySlot *s = &r->slots.data[v - 1];
    uint32_t off = s->kind == KLY_SLOT_TRANSFORM ? (pi.bone_prop == 0 ? 0 : pi.bone_prop == 1 ? 3 : 7) + index
                   : s->kind == KLY_SLOT_PROPERTY ? 0
                                                  : index;
    if (s->first + off >= p->prop_count || !p->written[p->bone_count + p->morph_count + s->first + off]) return false;
    *out = p->props[s->first + off];
    return true;
}

bool kly_pose_write_channel(KlyRig *rig, KlyPose *pose, const char *path, uint32_t index, float value) {

    float *ptr;
    uint32_t flag;
    if (!locate(rig, pose, path, index, &ptr, &flag)) return false;
    *ptr = value;
    pose->written[flag] = 1;
    return true;
}

bool kly_pose_read_channel(KlyRig *rig, const KlyPose *pose, const char *path, uint32_t index, float *out) {
    KlyPathInfo pi;
    if (kly_anim_path_parse(path, &pi) && pi.kind == KLY_PATH_BONE && pi.bone_prop == KLY_BONE_EULER) {
        char name[256];
        size_t n = KLY_MIN(pi.name.len, sizeof name - 1);
        memcpy(name, pi.name.ptr, n);
        name[n] = 0;
        int32_t b = kly_skeleton_find(rig->skel, name);
        if (b < 0 || (uint32_t)b >= pose->bone_count || index > 2) return false;
        const KlyBone *bone = kly_skeleton_bone(rig->skel, (uint32_t)b);
        uint32_t mode = bone->rotation_mode && bone->rotation_mode != KLY_ROT_AXIS_ANGLE ? bone->rotation_mode : KLY_ROT_XYZ;
        KlyVec3 e = kly_quat_to_euler(pose->local[b].rot, (KlyRotationMode)mode);
        *out = (&e.x)[index];
        return true;
    }
    float *ptr;
    uint32_t flag;
    if (!locate(rig, pose, path, index, &ptr, &flag)) return false;
    *out = *ptr;
    return true;
}

/* ---- rest-relative pose channels <-> absolute locals ---- */

KlyTransform kly_bone_channel_to_local(const KlySkeleton *s, uint32_t bone, KlyTransform channel) {
    if (bone >= kly_skeleton_bone_count(s)) return channel;
    return kly_transform_mul(kly_skeleton_bone(s, bone)->rest, channel);
}

KlyTransform kly_bone_local_to_channel(const KlySkeleton *s, uint32_t bone, KlyTransform local) {
    if (bone >= kly_skeleton_bone_count(s)) return local;
    return kly_transform_mul(kly_transform_inverse(kly_skeleton_bone(s, bone)->rest), local);
}

typedef struct ConvGroup {
    char *path;              /* the first channel's path (all components are written there) */
    char name[256];
    uint32_t prop;           /* KlyBoneProp */
    uint32_t rotation_mode;
    int32_t chan[4];         /* channel index per component, -1 = none */
} ConvGroup;

static int cmp_float(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

/* Interpolation of the segment of c holding t (the key at or before t). */
static uint8_t segment_interp(const KlyFCurve *c, float t) {
    if (!c->key_count) return KLY_INTERP_CONSTANT;
    uint32_t lo = 0, hi = c->key_count;
    while (lo + 1 < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (c->keys[mid].time <= t + 1e-6f) lo = mid;
        else hi = mid;
    }
    return c->keys[lo].interp;
}

/* An absolute-convention value of the group's components at rest. */
static void rest_values(const KlyBone *b, uint32_t prop, uint32_t mode, float *v) {
    switch (prop) {
    case KLY_BONE_LOC: memcpy(v, &b->rest.pos, 12); break;
    case KLY_BONE_SCALE: memcpy(v, &b->rest.scale, 12); break;
    case KLY_BONE_ROT: memcpy(v, &b->rest.rot, 16); break;
    case KLY_BONE_EULER: {
        KlyVec3 e = kly_quat_to_euler(b->rest.rot, (KlyRotationMode)mode);
        memcpy(v, &e, 12);
        break;
    }
    default: { /* axis-angle */
        KlyQuat q = kly_quat_norm(b->rest.rot);
        float sw = sqrtf(fmaxf(0.0f, 1.0f - q.w * q.w));
        v[0] = 2.0f * kly_dacosf(fminf(fmaxf(q.w, -1.0f), 1.0f));
        if (sw > 1e-6f) v[1] = q.x / sw, v[2] = q.y / sw, v[3] = q.z / sw;
        else v[1] = 0, v[2] = 1, v[3] = 0;
        break;
    }
    }
}

static void identity_values(uint32_t prop, float *v) {
    static const float loc[3] = { 0, 0, 0 }, scale[3] = { 1, 1, 1 }, rot[4] = { 0, 0, 0, 1 }, aa[4] = { 0, 0, 1, 0 };
    switch (prop) {
    case KLY_BONE_LOC:
    case KLY_BONE_EULER: memcpy(v, loc, 12); break;
    case KLY_BONE_SCALE: memcpy(v, scale, 12); break;
    case KLY_BONE_ROT: memcpy(v, rot, 16); break;
    default: memcpy(v, aa, 16); break;
    }
}

static KlyQuat group_quat(uint32_t prop, uint32_t mode, const float *v) {
    if (prop == KLY_BONE_EULER) return kly_quat_from_euler(kly_v3(v[0], v[1], v[2]), (KlyRotationMode)mode);
    KlyVec3 ax = kly_v3(v[1], v[2], v[3]);
    return kly_v3_len2(ax) > 1e-12f ? kly_quat_axis_angle(kly_v3_norm(ax), v[0]) : kly_quat_identity();
}

/* Converts one sample of a group; prev (the last output) keeps rotations continuous. */
static void convert_values(const KlyTransform *rest, uint32_t prop, uint32_t mode, bool to_local, const float *in,
                           float *out, const float *prev) {
    switch (prop) {
    case KLY_BONE_LOC: {
        KlyVec3 v = kly_v3(in[0], in[1], in[2]), r;
        if (to_local) {
            r = kly_v3_add(rest->pos, kly_quat_rotate(rest->rot, kly_v3_mul(rest->scale, v)));
        } else {
            KlyVec3 d = kly_quat_rotate(kly_quat_conj(rest->rot), kly_v3_sub(v, rest->pos));
            r = kly_v3(rest->scale.x != 0 ? d.x / rest->scale.x : 0, rest->scale.y != 0 ? d.y / rest->scale.y : 0,
                       rest->scale.z != 0 ? d.z / rest->scale.z : 0);
        }
        memcpy(out, &r, 12);
        break;
    }
    case KLY_BONE_SCALE:
        for (int c = 0; c < 3; c++) {
            float rs = (&rest->scale.x)[c];
            out[c] = to_local ? rs * in[c] : rs != 0 ? in[c] / rs : 0;
        }
        break;
    case KLY_BONE_ROT: {
        /* a linear map of the raw components (no normalisation: linear keys stay exact) */
        KlyQuat q = { in[0], in[1], in[2], in[3] };
        KlyQuat r = to_local ? kly_quat_mul(rest->rot, q) : kly_quat_mul(kly_quat_conj(rest->rot), q);
        memcpy(out, &r, 16);
        break;
    }
    case KLY_BONE_EULER: {
        KlyQuat q = group_quat(prop, mode, in);
        q = to_local ? kly_quat_mul(rest->rot, q) : kly_quat_mul(kly_quat_conj(rest->rot), q);
        KlyVec3 e = kly_quat_to_euler(kly_quat_norm(q), (KlyRotationMode)mode);
        memcpy(out, &e, 12);
        for (int c = 0; prev && c < 3; c++) {
            while (out[c] - prev[c] > KLY_PI) out[c] -= 2.0f * KLY_PI;
            while (out[c] - prev[c] < -KLY_PI) out[c] += 2.0f * KLY_PI;
        }
        break;
    }
    default: { /* axis-angle */
        KlyQuat q = group_quat(prop, mode, in);
        q = kly_quat_norm(to_local ? kly_quat_mul(rest->rot, q) : kly_quat_mul(kly_quat_conj(rest->rot), q));
        float sw = sqrtf(fmaxf(0.0f, 1.0f - q.w * q.w));
        out[0] = 2.0f * kly_dacosf(fminf(fmaxf(q.w, -1.0f), 1.0f));
        if (sw > 1e-6f) out[1] = q.x / sw, out[2] = q.y / sw, out[3] = q.z / sw;
        else if (prev) out[1] = prev[1], out[2] = prev[2], out[3] = prev[3];
        else out[1] = 0, out[2] = 1, out[3] = 0;
        /* the same rotation about the flipped axis keeps the axis continuous */
        if (prev && out[1] * prev[1] + out[2] * prev[2] + out[3] * prev[3] < 0.0f) {
            out[0] = 2.0f * KLY_PI - out[0];
            out[1] = -out[1], out[2] = -out[2], out[3] = -out[3];
        }
        break;
    }
    }
}

uint32_t kly_clip_convert_rest(KlyClip *clip, const KlySkeleton *s, bool to_local, float samples_per_second,
                               uint32_t *skipped) {
    if (skipped) *skipped = 0;
    if (!clip || !s) return 0;
    KlyVec(ConvGroup) groups = { 0 };
    for (uint32_t i = 0; i < clip->channels.len; i++) {
        const KlyChannel *ch = &clip->channels.data[i];
        KlyPathInfo pi;
        if (!kly_anim_path_parse(ch->path, &pi) || pi.kind != KLY_PATH_BONE || pi.name.len >= 256) continue;
        ConvGroup *g = NULL;
        kly_vec_foreach(ConvGroup, it, &groups) if (it->prop == pi.bone_prop && strlen(it->name) == pi.name.len &&
                                                    memcmp(it->name, pi.name.ptr, pi.name.len) == 0) g = it;
        if (!g) {
            g = kly_vec_push_zero(&groups);
            memcpy(g->name, pi.name.ptr, pi.name.len);
            g->name[pi.name.len] = 0;
            g->prop = pi.bone_prop;
            g->path = kly_strdup(ch->path);
            g->rotation_mode = ch->rotation_mode;
            for (int c = 0; c < 4; c++) g->chan[c] = -1;
        }
        uint32_t comps = g->prop == KLY_BONE_ROT || g->prop == KLY_BONE_AXIS_ANGLE ? 4 : 3;
        if (ch->index < comps) g->chan[ch->index] = (int32_t)i;
    }
    uint32_t converted = 0;
    KlyVec(float) times = { 0 };
    KlyVec(float) values = { 0 };
    kly_vec_foreach(ConvGroup, g, &groups) {
        int32_t bone = kly_skeleton_find(s, g->name);
        if (bone < 0) {
            if (skipped) (*skipped)++;
            continue;
        }
        const KlyBone *b = kly_skeleton_bone(s, (uint32_t)bone);
        uint32_t mode = g->rotation_mode && g->rotation_mode != KLY_ROT_AXIS_ANGLE && g->rotation_mode != KLY_ROT_QUAT
                            ? g->rotation_mode
                        : b->rotation_mode && b->rotation_mode != KLY_ROT_AXIS_ANGLE ? b->rotation_mode
                                                                                     : KLY_ROT_XYZ;
        uint32_t comps = g->prop == KLY_BONE_ROT || g->prop == KLY_BONE_AXIS_ANGLE ? 4 : 3;
        /* the source curves (copied: the group's channels are rewritten below) */
        KlyFCurve src[4];
        bool has[4] = { false, false, false, false };
        uint8_t extrap = KLY_EXTRAP_CONSTANT;
        bool first = true;
        kly_vec_clear(&times);
        for (uint32_t c = 0; c < comps; c++) {
            if (g->chan[c] < 0) continue;
            kly_fcurve_copy(&src[c], &clip->channels.data[g->chan[c]].curve);
            has[c] = true;
            if (first) extrap = src[c].extrapolation, first = false;
            for (uint32_t k = 0; k < src[c].key_count; k++) kly_vec_push(&times, src[c].keys[k].time);
        }
        if (times.len > 1) qsort(times.data, times.len, sizeof(float), cmp_float);
        uint32_t n = 0;
        for (uint32_t i = 0; i < times.len; i++)
            if (!n || times.data[i] - times.data[n - 1] > 1e-6f) times.data[n++] = times.data[i];
        times.len = n;
        if (samples_per_second > 0 && n > 1) {
            float step = 1.0f / samples_per_second;
            for (uint32_t i = 0; i + 1 < n; i++) {
                float a = times.data[i], e = times.data[i + 1];
                uint32_t k = (uint32_t)fminf(ceilf((e - a) / step), 100000.0f);
                for (uint32_t j = 1; j < k; j++) kly_vec_push(&times, a + (e - a) * (float)j / (float)k);
            }
            qsort(times.data, times.len, sizeof(float), cmp_float);
        }
        if (!times.len) {
            for (uint32_t c = 0; c < comps; c++)
                if (has[c]) kly_fcurve_free(&src[c]);
            continue;
        }
        /* convert every sample */
        float defaults[4];
        if (to_local) identity_values(g->prop, defaults);
        else rest_values(b, g->prop, mode, defaults);
        kly_vec_resize(&values, times.len * 4);
        for (uint32_t i = 0; i < times.len; i++) {
            float in[4], out[4];
            for (uint32_t c = 0; c < comps; c++) in[c] = has[c] ? kly_fcurve_eval(&src[c], times.data[i]) : defaults[c];
            convert_values(&b->rest, g->prop, mode, to_local, in, out, i ? &values.data[(i - 1) * 4] : NULL);
            memcpy(&values.data[i * 4], out, sizeof(float) * comps);
        }
        /* rewrite the group: every component keyed at every sample */
        for (uint32_t c = 0; c < comps; c++) {
            KlyFCurve nc;
            kly_fcurve_init(&nc);
            nc.extrapolation = extrap;
            for (uint32_t i = 0; i < times.len; i++) {
                float t = times.data[i];
                bool all_const = true, all_linear = true;
                for (uint32_t k = 0; k < comps; k++) {
                    if (!has[k]) continue;
                    uint8_t ip = segment_interp(&src[k], t);
                    all_const &= ip == KLY_INTERP_CONSTANT;
                    all_linear &= ip == KLY_INTERP_LINEAR;
                }
                KlyKeyframe key = all_const    ? kly_keyframe_interp(t, values.data[i * 4 + c], KLY_INTERP_CONSTANT, KLY_EASE_AUTO)
                                  : all_linear ? kly_keyframe_interp(t, values.data[i * 4 + c], KLY_INTERP_LINEAR, KLY_EASE_AUTO)
                                               : kly_keyframe(t, values.data[i * 4 + c]);
                kly_fcurve_push(&nc, key);
            }
            kly_fcurve_finish(&nc);
            KlyChannel *ch = kly_clip_channel(clip, g->path, c);
            kly_fcurve_free(&ch->curve);
            ch->curve = nc;
            if (g->prop == KLY_BONE_EULER || g->prop == KLY_BONE_AXIS_ANGLE)
                ch->rotation_mode = g->prop == KLY_BONE_EULER ? mode : KLY_ROT_AXIS_ANGLE;
        }
        for (uint32_t c = 0; c < comps; c++)
            if (has[c]) kly_fcurve_free(&src[c]);
        converted++;
    }
    kly_vec_foreach(ConvGroup, g, &groups) kly_free(g->path);
    kly_vec_free(&groups);
    kly_vec_free(&times);
    kly_vec_free(&values);
    return converted;
}
