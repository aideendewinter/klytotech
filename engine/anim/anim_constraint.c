/* Bone constraints and IK (see anim_pose.h). Each constraint snapshots the
 * local transforms it changes, computes new model-space transforms,
 * converts them back to local, blends by influence and re-propagates the
 * subtree, so constraints compose in list order like Blender's stack. */
#include "anim_internal.h"

#include <math.h>

static const char *const con_names[KLY_CON_COUNT] = {
    "ik",           "copy_location", "copy_rotation", "copy_scale", "limit_location", "limit_rotation", "limit_scale",
    "limit_distance", "damped_track", "track_to",     "stretch_to", "child_of",       "follow_path",
};

const char *kly_constraint_type_name(KlyConstraintType t) { return (unsigned)t < KLY_CON_COUNT ? con_names[t] : "ik"; }

bool kly_constraint_type_parse(const char *s, KlyConstraintType *out) {
    for (uint32_t i = 0; s && i < KLY_CON_COUNT; i++)
        if (strcmp(s, con_names[i]) == 0) {
            *out = (KlyConstraintType)i;
            return true;
        }
    return false;
}

KlyConstraint kly_constraint(KlyConstraintType type, uint32_t owner) {
    KlyConstraint c;
    memset(&c, 0, sizeof c);
    c.type = type;
    c.owner = owner;
    c.influence = 1.0f;
    c.flags = KLY_CON_USE_XYZ;
    c.target = (KlyConTarget){ -1, -1, 0.0f, { 0, 0, 0 }, false };
    c.pole = (KlyConTarget){ -1, -1, 0.0f, { 0, 0, 0 }, false };
    c.space_target = (KlyConTarget){ -1, -1, 0.0f, { 0, 0, 0 }, false };
    switch (type) {
    case KLY_CON_IK:
        c.ik.chain_length = 2;
        c.ik.iterations = 10;
        c.ik.tolerance = 1e-4f;
        c.ik.max_stretch = 1.0f;
        break;
    case KLY_CON_LIMIT_LOCATION:
    case KLY_CON_LIMIT_SCALE: c.flags = 0; break;
    case KLY_CON_LIMIT_ROTATION: c.flags = 0; c.space = KLY_SPACE_LOCAL; break;
    case KLY_CON_DAMPED_TRACK: c.track.track_axis = KLY_AXIS_Y; break;
    case KLY_CON_TRACK_TO: c.track.track_axis = KLY_AXIS_Y, c.track.up_axis = KLY_AXIS_Z; break;
    case KLY_CON_STRETCH_TO: c.stretch.bulge = 1.0f; break;
    case KLY_CON_CHILD_OF:
        c.flags = KLY_CON_CHILD_LOC | KLY_CON_CHILD_ROT | KLY_CON_CHILD_SCALE;
        c.child_of.inverse = kly_mat4_identity();
        break;
    case KLY_CON_FOLLOW_PATH: c.path.forward_axis = KLY_AXIS_NEG_Z, c.path.up_axis = KLY_AXIS_Y; break;
    default: break;
    }
    return c;
}

/* ---- helpers ---- */

static KlyVec3 mpos(KlyMat4 m) { return kly_v3(m.m[12], m.m[13], m.m[14]); }

static KlyVec3 axis_vec(uint32_t a) {
    switch (a) {
    case KLY_AXIS_X: return kly_v3(1, 0, 0);
    case KLY_AXIS_Y: return kly_v3(0, 1, 0);
    case KLY_AXIS_Z: return kly_v3(0, 0, 1);
    case KLY_AXIS_NEG_X: return kly_v3(-1, 0, 0);
    case KLY_AXIS_NEG_Y: return kly_v3(0, -1, 0);
    default: return kly_v3(0, 0, -1);
    }
}

static KlyVec3 bone_dir(const KlyBone *b) {
    return b->length > 0 ? kly_v3_scale(b->tail, 1.0f / b->length) : kly_v3(0, 1, 0);
}

static KlyVec3 bone_tail(const KlyBone *b, KlyMat4 m) { return kly_mat4_mul_point(m, b->tail); }

static bool target_pos(const KlySkeleton *s, const KlyConstraintEnv *env, const KlyMat4 *model, const KlyConTarget *t,
                       KlyVec3 *out) {
    if (t->bone >= 0 && (uint32_t)t->bone < kly_skeleton_bone_count(s)) {
        const KlyBone *b = kly_skeleton_bone(s, (uint32_t)t->bone);
        KlyVec3 h = mpos(model[t->bone]);
        *out = t->head_tail != 0.0f ? kly_v3_lerp(h, bone_tail(b, model[t->bone]), t->head_tail) : h;
        return true;
    }
    if (t->external >= 0) {
        if (!env || (uint32_t)t->external >= env->target_count) return false;
        *out = mpos(env->targets[t->external]);
        return true;
    }
    if (t->valid) {
        *out = t->point;
        return true;
    }
    return false;
}

static bool target_matrix(const KlySkeleton *s, const KlyConstraintEnv *env, const KlyMat4 *model, const KlyConTarget *t,
                          KlyMat4 *out) {
    if (t->bone >= 0 && (uint32_t)t->bone < kly_skeleton_bone_count(s)) {
        *out = model[t->bone];
        if (t->head_tail != 0.0f) {
            KlyVec3 p;
            target_pos(s, env, model, t, &p);
            out->m[12] = p.x, out->m[13] = p.y, out->m[14] = p.z;
        }
        return true;
    }
    if (t->external >= 0) {
        if (!env || (uint32_t)t->external >= env->target_count) return false;
        *out = env->targets[t->external];
        return true;
    }
    if (t->valid) {
        *out = kly_mat4_translate(t->point);
        return true;
    }
    return false;
}

static KlyTransform blend_tr(KlyTransform a, KlyTransform b, float w) {
    if (w >= 1.0f) return b;
    if (w <= 0.0f) return a;
    return (KlyTransform){ kly_v3_lerp(a.pos, b.pos, w), kly_quat_nlerp(a.rot, b.rot, w), kly_v3_lerp(a.scale, b.scale, w) };
}

/* Local of `bone` that produces model matrix m (parent's model current). */
static void set_model(const KlySkeleton *s, KlyPose *p, KlyMat4 *model, uint32_t bone, KlyMat4 m) {
    kly_pose_set_model(s, p, model, bone, m);
    model[bone] = m;
}

/* ---- spaces ---- */

static bool local_space(uint32_t space) { return space == KLY_SPACE_LOCAL || space == KLY_SPACE_REST_LOCAL; }

/* The frame of a model-based space (model = frame * value). */
static bool space_frame(const KlySkeleton *s, const KlyConstraint *c, const KlyConstraintEnv *env, const KlyMat4 *model,
                        KlyMat4 *out) {
    switch (c->space) {
    case KLY_SPACE_WORLD: *out = env && env->world ? kly_mat4_inverse(*env->world) : kly_mat4_identity(); return true;
    case KLY_SPACE_CUSTOM: return target_matrix(s, env, model, &c->space_target, out);
    default: *out = kly_mat4_identity(); return true;
    }
}

/* A bone's local in a local space (parent-relative, or relative to its rest). */
static KlyTransform to_local_space(const KlySkeleton *s, uint32_t space, uint32_t bone, KlyTransform local) {
    return space == KLY_SPACE_REST_LOCAL ? kly_bone_local_to_channel(s, bone, local) : local;
}
static KlyTransform from_local_space(const KlySkeleton *s, uint32_t space, uint32_t bone, KlyTransform v) {
    return space == KLY_SPACE_REST_LOCAL ? kly_bone_channel_to_local(s, bone, v) : v;
}

/* Writes a constraint result given in its space back into the pose. */
static void write_space(const KlySkeleton *s, const KlyConstraint *c, KlyPose *p, KlyMat4 *model, KlyMat4 frame,
                        KlyTransform base, KlyTransform r) {
    uint32_t o = c->owner;
    KlyTransform v = blend_tr(base, r, c->influence);
    if (local_space(c->space)) {
        p->local[o] = from_local_space(s, c->space, o, v);
        p->written[o] = 1;
        kly_pose_model(s, p, model); /* cheap enough; keeps inherit flags right */
        return;
    }
    set_model(s, p, model, o, kly_mat4_mul(frame, kly_transform_matrix(v)));
    kly_pose_model_children(s, p, o, model);
}

/* Blender's first-evaluation capture (Limit Distance, Stretch To). */
static float captured_length(const KlyConstraintEnv *env, uint32_t index, float now, float fallback) {
    if (!env || !env->captured || index >= env->captured_count) return fallback;
    if (isnan(env->captured[index])) env->captured[index] = now;
    return env->captured[index];
}


/* Rotates bone's model about its head by q (model space). */
static KlyMat4 rotate_about_head(KlyMat4 m, KlyQuat q) {
    KlyVec3 h = mpos(m);
    KlyMat4 r = kly_mat4_from_quat(q);
    KlyMat4 out = kly_mat4_mul(r, m);
    out.m[12] = h.x, out.m[13] = h.y, out.m[14] = h.z;
    return out;
}

static float comp(KlyVec3 v, int i) { return (&v.x)[i]; }
static void set_c(KlyVec3 *v, int i, float x) { (&v->x)[i] = x; }

/* ---- IK ---- */

bool kly_ik_two_bone(KlyVec3 root, KlyVec3 *mid, KlyVec3 *tip, KlyVec3 target, const KlyVec3 *pole, float max_stretch) {
    float l1 = kly_v3_dist(root, *mid), l2 = kly_v3_dist(*mid, *tip);
    KlyVec3 dir = kly_v3_sub(target, root);
    float d = kly_v3_len(dir);
    if (l1 <= 0 || l2 <= 0) return false;
    KlyVec3 n = d > 1e-9f ? kly_v3_scale(dir, 1.0f / d) : kly_v3_norm(kly_v3_sub(*tip, root));
    if (max_stretch > 1.0f && d > l1 + l2) {
        float s = fminf(d / (l1 + l2), max_stretch);
        l1 *= s, l2 *= s;
    }
    /* bend direction: towards the pole, else the current bend */
    KlyVec3 ref = pole ? kly_v3_sub(*pole, root) : kly_v3_sub(*mid, root);
    KlyVec3 bend = kly_v3_sub(ref, kly_v3_scale(n, kly_v3_dot(ref, n)));
    if (kly_v3_len2(bend) < 1e-12f) {
        KlyVec3 a = fabsf(n.x) < 0.9f ? kly_v3(1, 0, 0) : kly_v3(0, 0, 1);
        bend = kly_v3_cross(n, kly_v3_cross(a, n));
    }
    bend = kly_v3_norm(bend);
    if (d >= l1 + l2) {
        *mid = kly_v3_add(root, kly_v3_scale(n, l1));
        *tip = kly_v3_add(root, kly_v3_scale(n, l1 + l2));
        return d <= l1 + l2 + 1e-6f;
    }
    float dmin = fabsf(l1 - l2);
    if (d < dmin) d = dmin;
    float ca = (l1 * l1 + d * d - l2 * l2) / (2.0f * l1 * fmaxf(d, 1e-9f));
    ca = ca > 1 ? 1 : ca < -1 ? -1 : ca;
    float sa = sqrtf(fmaxf(0.0f, 1.0f - ca * ca));
    *mid = kly_v3_add(root, kly_v3_add(kly_v3_scale(n, l1 * ca), kly_v3_scale(bend, l1 * sa)));
    *tip = kly_v3_add(root, kly_v3_scale(n, d));
    return true;
}

#define IK_MAX_CHAIN 64u

/* Rotates chain bones (root first) so each next joint lands on want[i+1]. */
static void apply_chain(const KlySkeleton *s, KlyPose *p, KlyMat4 *model, const uint32_t *chain, uint32_t n,
                        const KlyVec3 *want, const KlyBone *owner, bool use_tail) {
    for (uint32_t i = 0; i < n; i++) {
        uint32_t b = chain[i];
        KlyVec3 head = mpos(model[b]);
        KlyVec3 next = i + 1 < n ? mpos(model[chain[i + 1]]) : (use_tail ? bone_tail(owner, model[b]) : head);
        if (i + 1 == n && !use_tail) break;
        KlyVec3 cur = kly_v3_sub(next, head), dst = kly_v3_sub(want[i + 1], head);
        if (kly_v3_len2(cur) < 1e-14f || kly_v3_len2(dst) < 1e-14f) continue;
        KlyQuat q = kly_quat_from_to(cur, dst);
        KlyMat4 m = rotate_about_head(model[b], q);
        /* stretch: scale along the bone so its joint reaches */
        float sc = kly_v3_len(dst) / kly_v3_len(cur);
        if (fabsf(sc - 1.0f) > 1e-5f) {
            const KlyBone *bb = kly_skeleton_bone(s, b);
            KlyVec3 ax = i + 1 < n ? kly_v3_norm(kly_skeleton_bone(s, chain[i + 1])->rest.pos) : bone_dir(bb);
            KlyMat4 st = kly_mat4_identity();
            for (int r = 0; r < 3; r++)
                for (int c = 0; c < 3; c++) st.m[c * 4 + r] += (sc - 1.0f) * comp(ax, r) * comp(ax, c);
            m = kly_mat4_mul(m, st);
        }
        set_model(s, p, model, b, m);
        kly_pose_model_children(s, p, b, model);
    }
}

static void solve_ik(const KlySkeleton *s, const KlyConstraint *c, const KlyConstraintEnv *env, KlyPose *p, KlyMat4 *model) {
    KlyVec3 target;
    if (!target_pos(s, env, model, &c->target, &target)) return;
    const KlyBone *owner = kly_skeleton_bone(s, c->owner);
    bool use_tail = !(c->flags & KLY_CON_IK_NO_TAIL);
    /* chain: owner and ancestors, root first */
    uint32_t chain[IK_MAX_CHAIN], n = 0;
    uint32_t want_len = c->ik.chain_length ? c->ik.chain_length : IK_MAX_CHAIN;
    for (int32_t b = (int32_t)c->owner; b >= 0 && n < want_len && n < IK_MAX_CHAIN; b = kly_skeleton_bone(s, (uint32_t)b)->parent)
        chain[n++] = (uint32_t)b;
    for (uint32_t i = 0; i < n / 2; i++) {
        uint32_t t = chain[i];
        chain[i] = chain[n - 1 - i];
        chain[n - 1 - i] = t;
    }
    if (!use_tail && n < 2) return;
    /* joints: heads of the chain (+ the owner's tail) */
    KlyVec3 j[IK_MAX_CHAIN + 1];
    uint32_t jn = 0;
    for (uint32_t i = 0; i < n; i++) j[jn++] = mpos(model[chain[i]]);
    if (use_tail) j[jn++] = bone_tail(owner, model[c->owner]);
    if (jn < 2) return;
    KlyVec3 pole;
    bool has_pole = target_pos(s, env, model, &c->pole, &pole);
    uint32_t solver = c->ik.solver;
    if (solver == KLY_IK_AUTO) solver = jn == 3 ? KLY_IK_TWO_BONE : KLY_IK_FABRIK;
    if (solver == KLY_IK_TWO_BONE && jn != 3) solver = KLY_IK_FABRIK;
    float stretch = (c->flags & KLY_CON_IK_STRETCH) ? fmaxf(c->ik.max_stretch, 1.0f) : 1.0f;
    if ((c->flags & KLY_CON_IK_STRETCH) && c->ik.max_stretch <= 1.0f) stretch = 10.0f;

    if (solver == KLY_IK_TWO_BONE) {
        if (has_pole && c->ik.pole_angle != 0.0f) {
            KlyVec3 ax = kly_v3_norm(kly_v3_sub(target, j[0]));
            pole = kly_v3_add(j[0], kly_quat_rotate(kly_quat_axis_angle(ax, c->ik.pole_angle), kly_v3_sub(pole, j[0])));
        }
        kly_ik_two_bone(j[0], &j[1], &j[2], target, has_pole ? &pole : NULL, stretch);
        apply_chain(s, p, model, chain, n, j, owner, use_tail);
        return;
    }
    if (solver == KLY_IK_CCD) {
        uint32_t iters = c->ik.iterations ? c->ik.iterations : 10;
        for (uint32_t it = 0; it < iters; it++) {
            KlyVec3 eff = use_tail ? bone_tail(owner, model[c->owner]) : mpos(model[c->owner]);
            if (kly_v3_dist(eff, target) <= c->ik.tolerance) break;
            for (uint32_t k = n; k-- > 0;) {
                uint32_t b = chain[k];
                if (!use_tail && b == c->owner) continue;
                KlyVec3 head = mpos(model[b]);
                eff = use_tail ? bone_tail(owner, model[c->owner]) : mpos(model[c->owner]);
                KlyQuat q = kly_quat_from_to(kly_v3_sub(eff, head), kly_v3_sub(target, head));
                set_model(s, p, model, b, rotate_about_head(model[b], q));
                kly_pose_model_children(s, p, b, model);
            }
        }
        return;
    }
    /* FABRIK on the joint positions, then rotations from the result */
    float len[IK_MAX_CHAIN + 1], total = 0;
    for (uint32_t i = 0; i + 1 < jn; i++) total += len[i] = kly_v3_dist(j[i], j[i + 1]);
    KlyVec3 root = j[0];
    float d = kly_v3_dist(root, target);
    if (d > total && stretch > 1.0f) {
        float sc = fminf(d / total, stretch);
        for (uint32_t i = 0; i + 1 < jn; i++) len[i] *= sc;
        total *= sc;
    }
    if (d >= total) {
        KlyVec3 dir = kly_v3_norm(kly_v3_sub(target, root));
        for (uint32_t i = 1; i < jn; i++) j[i] = kly_v3_add(j[i - 1], kly_v3_scale(dir, len[i - 1]));
    } else {
        /* pre-bend towards the pole so the solve settles in its plane */
        if (has_pole && jn > 2) {
            KlyVec3 ax = kly_v3_norm(kly_v3_sub(target, root));
            KlyVec3 pv = kly_v3_sub(pole, root), mv = kly_v3_sub(j[1], root);
            KlyVec3 pp = kly_v3_sub(pv, kly_v3_scale(ax, kly_v3_dot(pv, ax)));
            KlyVec3 mp = kly_v3_sub(mv, kly_v3_scale(ax, kly_v3_dot(mv, ax)));
            if (kly_v3_len2(pp) > 1e-12f && kly_v3_len2(mp) > 1e-12f) {
                KlyQuat q = kly_quat_from_to(mp, pp);
                for (uint32_t i = 1; i < jn; i++) j[i] = kly_v3_add(root, kly_quat_rotate(q, kly_v3_sub(j[i], root)));
            }
        }
        uint32_t iters = c->ik.iterations ? c->ik.iterations : 10;
        for (uint32_t it = 0; it < iters; it++) {
            if (kly_v3_dist(j[jn - 1], target) <= c->ik.tolerance) break;
            j[jn - 1] = target;
            for (uint32_t i = jn - 1; i-- > 0;) {
                KlyVec3 dir = kly_v3_norm(kly_v3_sub(j[i], j[i + 1]));
                j[i] = kly_v3_add(j[i + 1], kly_v3_scale(dir, len[i]));
            }
            j[0] = root;
            for (uint32_t i = 0; i + 1 < jn; i++) {
                KlyVec3 dir = kly_v3_norm(kly_v3_sub(j[i + 1], j[i]));
                j[i + 1] = kly_v3_add(j[i], kly_v3_scale(dir, len[i]));
            }
        }
    }
    apply_chain(s, p, model, chain, n, j, owner, use_tail);
}

/* ---- the stack ---- */

static uint32_t subtree_top(const KlySkeleton *s, const KlyConstraint *c) {
    if (c->type != KLY_CON_IK) return c->owner;
    uint32_t top = c->owner, k = 1, want = c->ik.chain_length ? c->ik.chain_length : IK_MAX_CHAIN;
    while (k < want && kly_skeleton_bone(s, top)->parent >= 0) {
        top = (uint32_t)kly_skeleton_bone(s, top)->parent;
        k++;
    }
    return top;
}

static void eval_one(const KlySkeleton *s, const KlyConstraint *c, uint32_t index, const KlyConstraintEnv *env, KlyPose *p,
                     KlyMat4 *model) {
    uint32_t o = c->owner;
    const KlyBone *ob = kly_skeleton_bone(s, o);
    KlyMat4 m = model[o];
    KlyTransform mt = kly_transform_from_mat4(m);
    KlyTransform lt = p->local[o];
    uint32_t f = c->flags;
    switch (c->type) {
    case KLY_CON_IK: solve_ik(s, c, env, p, model); return;
    case KLY_CON_COPY_LOCATION:
    case KLY_CON_COPY_ROTATION:
    case KLY_CON_COPY_SCALE: {
        KlyTransform tt;
        KlyMat4 frame = kly_mat4_identity();
        if (local_space(c->space)) {
            if (c->target.bone < 0 || (uint32_t)c->target.bone >= p->bone_count) return;
            tt = to_local_space(s, c->space, (uint32_t)c->target.bone, p->local[c->target.bone]);
        } else {
            KlyMat4 tm;
            if (!space_frame(s, c, env, model, &frame) || !target_matrix(s, env, model, &c->target, &tm)) return;
            tt = kly_transform_from_mat4(kly_mat4_mul(kly_mat4_inverse(frame), tm));
        }
        KlyTransform base = local_space(c->space) ? to_local_space(s, c->space, o, lt)
                                                  : kly_transform_from_mat4(kly_mat4_mul(kly_mat4_inverse(frame), m));
        KlyTransform r = base;
        if (c->type == KLY_CON_COPY_LOCATION) {
            for (int i = 0; i < 3; i++) {
                if (!(f & (KLY_CON_USE_X << i))) continue;
                float v = comp(tt.pos, i) * ((f & (KLY_CON_INVERT_X << i)) ? -1.0f : 1.0f);
                set_c(&r.pos, i, (f & KLY_CON_OFFSET) ? comp(base.pos, i) + v : v);
            }
        } else if (c->type == KLY_CON_COPY_SCALE) {
            for (int i = 0; i < 3; i++) {
                if (!(f & (KLY_CON_USE_X << i))) continue;
                float v = comp(tt.scale, i);
                set_c(&r.scale, i, (f & KLY_CON_OFFSET) ? comp(base.scale, i) * v : v);
            }
        } else {
            if ((f & KLY_CON_USE_XYZ) == KLY_CON_USE_XYZ && !(f & (KLY_CON_INVERT_X | KLY_CON_INVERT_Y | KLY_CON_INVERT_Z))) {
                r.rot = (f & KLY_CON_OFFSET) ? kly_quat_norm(kly_quat_mul(tt.rot, base.rot)) : tt.rot;
            } else {
                KlyVec3 te = kly_quat_to_euler(tt.rot, KLY_ROT_XYZ), be = kly_quat_to_euler(base.rot, KLY_ROT_XYZ);
                for (int i = 0; i < 3; i++) {
                    if (!(f & (KLY_CON_USE_X << i))) continue;
                    float v = comp(te, i) * ((f & (KLY_CON_INVERT_X << i)) ? -1.0f : 1.0f);
                    set_c(&be, i, (f & KLY_CON_OFFSET) ? comp(be, i) + v : v);
                }
                r.rot = kly_quat_from_euler(be, KLY_ROT_XYZ);
            }
        }
        write_space(s, c, p, model, frame, base, r);
        return;
    }
    case KLY_CON_LIMIT_LOCATION:
    case KLY_CON_LIMIT_SCALE:
    case KLY_CON_LIMIT_ROTATION: {
        KlyMat4 frame = kly_mat4_identity();
        if (!local_space(c->space) && !space_frame(s, c, env, model, &frame)) return;
        KlyTransform base = local_space(c->space) ? to_local_space(s, c->space, o, lt)
                                                  : kly_transform_from_mat4(kly_mat4_mul(kly_mat4_inverse(frame), m));
        KlyTransform r = base;
        if (c->type == KLY_CON_LIMIT_ROTATION) {
            KlyVec3 e = kly_quat_to_euler(base.rot, KLY_ROT_XYZ);
            for (int i = 0; i < 3; i++) {
                if (!(f & (KLY_CON_USE_X << i))) continue;
                float lo = comp(c->limit.min, i), hi = comp(c->limit.max, i);
                set_c(&e, i, fminf(fmaxf(comp(e, i), lo), hi));
            }
            r.rot = kly_quat_from_euler(e, KLY_ROT_XYZ);
        } else {
            KlyVec3 *v = c->type == KLY_CON_LIMIT_LOCATION ? &r.pos : &r.scale;
            for (int i = 0; i < 3; i++) {
                if ((f & (KLY_CON_USE_MIN_X << i)) && comp(*v, i) < comp(c->limit.min, i)) set_c(v, i, comp(c->limit.min, i));
                if ((f & (KLY_CON_USE_MAX_X << i)) && comp(*v, i) > comp(c->limit.max, i)) set_c(v, i, comp(c->limit.max, i));
            }
        }
        write_space(s, c, p, model, frame, base, r);
        return;
    }
    case KLY_CON_LIMIT_DISTANCE: {
        KlyVec3 tp;
        if (!target_pos(s, env, model, &c->target, &tp)) return;
        float limit = c->distance.distance;
        KlyVec3 d = kly_v3_sub(mt.pos, tp);
        float dist = kly_v3_len(d);
        if (limit <= 0.0f) {
            /* Blender records the distance on the first evaluation; without a
             * place to keep it, the rest pose's */
            KlyVec3 rest_t = c->target.bone >= 0 ? mpos(kly_skeleton_bone(s, (uint32_t)c->target.bone)->rest_model) : tp;
            limit = captured_length(env, index, dist, kly_v3_dist(mpos(ob->rest_model), rest_t));
        }
        bool clamp = c->distance.mode == KLY_DIST_INSIDE ? dist > limit
                     : c->distance.mode == KLY_DIST_OUTSIDE ? dist < limit
                                                            : true;
        if (!clamp || dist < 1e-9f) return;
        KlyTransform r = mt;
        r.pos = kly_v3_add(tp, kly_v3_scale(d, limit / dist));
        set_model(s, p, model, o, kly_transform_matrix(blend_tr(mt, r, c->influence)));
        break;
    }
    case KLY_CON_DAMPED_TRACK:
    case KLY_CON_STRETCH_TO: {
        KlyVec3 tp;
        if (!target_pos(s, env, model, &c->target, &tp)) return;
        KlyVec3 local_axis = c->type == KLY_CON_STRETCH_TO ? bone_dir(ob) : axis_vec(c->track.track_axis);
        KlyVec3 cur = kly_quat_rotate(mt.rot, local_axis);
        KlyVec3 want = kly_v3_sub(tp, mt.pos);
        if (kly_v3_len2(want) < 1e-14f) return;
        KlyTransform r = mt;
        r.rot = kly_quat_norm(kly_quat_mul(kly_quat_from_to(cur, want), mt.rot));
        KlyMat4 nm = kly_transform_matrix(blend_tr(mt, r, c->influence));
        if (c->type == KLY_CON_STRETCH_TO) {
            float rest_len = c->stretch.rest_length;
            if (rest_len <= 0.0f) {
                KlyVec3 rt = c->target.bone >= 0 ? mpos(kly_skeleton_bone(s, (uint32_t)c->target.bone)->rest_model) : tp;
                rest_len = captured_length(env, index, kly_v3_len(want), kly_v3_dist(mpos(ob->rest_model), rt));
            }
            float sc = rest_len > 0 ? kly_v3_len(want) / rest_len : 1.0f;
            sc = 1.0f + (sc - 1.0f) * c->influence;
            float sv = c->stretch.volume == KLY_VOLUME_NONE ? 1.0f : 1.0f + (1.0f / sqrtf(sc) - 1.0f) * c->stretch.bulge;
            KlyVec3 ax = local_axis;
            KlyMat4 st = kly_mat4_identity();
            for (int rr = 0; rr < 3; rr++)
                for (int cc = 0; cc < 3; cc++) {
                    float nn = comp(ax, rr) * comp(ax, cc);
                    st.m[cc * 4 + rr] = (rr == cc ? sv : 0.0f) + (sc - sv) * nn;
                }
            nm = kly_mat4_mul(nm, st);
        }
        set_model(s, p, model, o, nm);
        break;
    }
    case KLY_CON_TRACK_TO: {
        KlyVec3 tp;
        if (!target_pos(s, env, model, &c->target, &tp)) return;
        KlyVec3 fwd = kly_v3_sub(tp, mt.pos);
        if (kly_v3_len2(fwd) < 1e-14f) return;
        fwd = kly_v3_norm(fwd);
        KlyVec3 upw = axis_vec(c->track.up_axis == KLY_AXIS_Y || c->track.up_axis == KLY_AXIS_NEG_Y ? KLY_AXIS_Y : KLY_AXIS_Z);
        if (c->track.up_axis >= KLY_AXIS_NEG_X) upw = kly_v3_neg(upw);
        if (fabsf(kly_v3_dot(upw, fwd)) > 0.9999f) upw = kly_v3(1, 0, 0);
        KlyVec3 up = kly_v3_norm(kly_v3_sub(upw, kly_v3_scale(fwd, kly_v3_dot(upw, fwd))));
        /* local track axis -> fwd, local up axis -> up */
        KlyVec3 la = axis_vec(c->track.track_axis), lu = axis_vec(c->track.up_axis);
        KlyQuat q1 = kly_quat_from_to(la, fwd);
        KlyVec3 lu_w = kly_quat_rotate(q1, lu);
        KlyVec3 lu_p = kly_v3_sub(lu_w, kly_v3_scale(fwd, kly_v3_dot(lu_w, fwd)));
        KlyQuat q2 = kly_v3_len2(lu_p) > 1e-12f ? kly_quat_from_to(lu_p, up) : kly_quat_identity();
        KlyTransform r = mt;
        r.rot = kly_quat_norm(kly_quat_mul(q2, q1));
        set_model(s, p, model, o, kly_transform_matrix(blend_tr(mt, r, c->influence)));
        break;
    }
    case KLY_CON_CHILD_OF: {
        KlyMat4 tm;
        if (!target_matrix(s, env, model, &c->target, &tm)) return;
        KlyMat4 nm = kly_mat4_mul(kly_mat4_mul(tm, c->child_of.inverse), m);
        KlyTransform nt = kly_transform_from_mat4(nm), r = mt;
        if (f & KLY_CON_CHILD_LOC) r.pos = nt.pos;
        if (f & KLY_CON_CHILD_ROT) r.rot = nt.rot;
        if (f & KLY_CON_CHILD_SCALE) r.scale = nt.scale;
        set_model(s, p, model, o, kly_transform_matrix(blend_tr(mt, r, c->influence)));
        break;
    }
    case KLY_CON_FOLLOW_PATH: {
        if (!env || c->path.spline >= env->spline_count || !env->splines[c->path.spline]) return;
        KlyVec3 pos, tan, up;
        kly_spline_eval(env->splines[c->path.spline], c->path.offset, &pos, &tan, &up);
        if ((f & KLY_CON_PATH_ZONE) && env->world) {
            /* a zone-frame spline into the rig's model space */
            KlyMat4 inv = kly_mat4_inverse(*env->world);
            pos = kly_mat4_mul_point(inv, pos);
            tan = kly_v3_norm(kly_mat4_mul_dir(inv, tan));
            up = kly_v3_norm(kly_mat4_mul_dir(inv, up));
        }
        KlyTransform r = mt;
        r.pos = pos;
        if (f & KLY_CON_PATH_FOLLOW) {
            KlyVec3 la = axis_vec(c->path.forward_axis), lu = axis_vec(c->path.up_axis);
            KlyQuat q1 = kly_quat_from_to(la, tan);
            KlyVec3 lu_w = kly_quat_rotate(q1, lu);
            KlyVec3 lu_p = kly_v3_sub(lu_w, kly_v3_scale(tan, kly_v3_dot(lu_w, tan)));
            KlyQuat q2 = kly_v3_len2(lu_p) > 1e-12f ? kly_quat_from_to(lu_p, up) : kly_quat_identity();
            r.rot = kly_quat_norm(kly_quat_mul(q2, q1));
        }
        set_model(s, p, model, o, kly_transform_matrix(blend_tr(mt, r, c->influence)));
        break;
    }
    default: return;
    }
    kly_pose_model_children(s, p, o, model);
}

void kly_constraints_eval(const KlySkeleton *s, const KlyConstraint *cons, uint32_t count, const KlyConstraintEnv *env,
                          KlyPose *pose, KlyMat4 *model) {
    uint32_t nb = KLY_MIN(kly_skeleton_bone_count(s), pose->bone_count);
    KlyTransform saved[IK_MAX_CHAIN];
    for (uint32_t i = 0; i < count; i++) {
        const KlyConstraint *c = &cons[i];
        if (c->owner >= nb || c->influence <= 0.0f || c->type >= KLY_CON_COUNT) continue;
        if (c->type != KLY_CON_IK) {
            eval_one(s, c, i, env, pose, model);
            continue;
        }
        /* IK: blend the whole chain by influence */
        uint32_t chain[IK_MAX_CHAIN], n = 0;
        uint32_t want = c->ik.chain_length ? c->ik.chain_length : IK_MAX_CHAIN;
        for (int32_t b = (int32_t)c->owner; b >= 0 && n < want && n < IK_MAX_CHAIN; b = kly_skeleton_bone(s, (uint32_t)b)->parent) {
            saved[n] = pose->local[b];
            chain[n++] = (uint32_t)b;
        }
        eval_one(s, c, i, env, pose, model);
        if (c->influence < 1.0f) {

            for (uint32_t k = 0; k < n; k++) pose->local[chain[k]] = blend_tr(saved[k], pose->local[chain[k]], c->influence);
            uint32_t top = subtree_top(s, c);
            const KlyBone *tb = kly_skeleton_bone(s, top);
            model[top] = tb->parent >= 0 ? kly_mat4_mul(model[tb->parent], kly_transform_matrix(pose->local[top]))
                                         : kly_transform_matrix(pose->local[top]);
            kly_pose_model_children(s, pose, top, model);
        }
    }
}
