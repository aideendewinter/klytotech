/* Virtual cameras, brains and their behaviours (see camera.h). */
#include "kly/camera.h"

#include "kly/log.h"
#include "kly/portal.h"

#include <math.h>
#include <stdlib.h>

#define DEG (KLY_PI / 180.0f)
#define LOG_RESIDUAL (-4.605170186f) /* ln(0.01): Cinemachine's negligible residual */

/* ---- components (defaults through ctors) ---- */

#define DESC_WITH_CTOR(T, FIELDS, CTOR)                                                                      \
    KlyTypeId T##__kly_type;                                                                                 \
    const KlyTypeDesc *T##__kly_desc(void) {                                                                 \
        typedef T KLY_CUR_TYPE_;                                                                             \
        static const KlyFieldDesc fields[] = { FIELDS(KLY_DESC_FIELD_) };                                   \
        static const KlyTypeDesc desc = { .name = #T, .kind = KLY_KIND_STRUCT, .size = sizeof(T),             \
                                          .align = _Alignof(T), .fields = fields,                            \
                                          .field_count = KLY_ARRAY_COUNT(fields), .hooks = { .ctor = CTOR } }; \
        return &desc;                                                                                        \
    }
#define CTOR(T, BODY)                                                                                        \
    static void T##_ctor(void *p, uint32_t n, const KlyTypeDesc *t) {                                        \
        KLY_UNUSED(t);                                                                                       \
        T *v = p;                                                                                            \
        for (uint32_t i = 0; i < n; i++) {                                                                   \
            memset(&v[i], 0, sizeof v[i]);                                                                   \
            T *c = &v[i];                                                                                    \
            BODY;                                                                                            \
        }                                                                                                    \
    }

CTOR(KlyVirtualCamera, { c->enabled = true; c->channel = 1; c->fov_deg = 60; c->near_m = 0.1f; c->far_m = 4000;
                         c->shake_rot = kly_quat_identity(); })
CTOR(KlyCamFollow, { c->offset = kly_v3(0, 2, 5); c->binding = KLY_CAM_BIND_TARGET_YAW; c->damping = kly_v3(0.5f, 0.5f, 0.5f); })
CTOR(KlyCamOrbital, { c->radius = 5; c->height = 1.5f; c->elevation = 15; c->speed_x = 180; c->speed_y = 90;
                      c->min_elevation = -70; c->max_elevation = 80; })
CTOR(KlyCamThirdPerson, { c->shoulder = kly_v3(0.4f, 1.5f, 0); c->arm = 0.25f; c->side = 1; c->distance = 4;
                          c->damping = kly_v3(0.1f, 0.25f, 0.1f); c->speed_x = 180; c->speed_y = 90; c->min_pitch = -70;
                          c->max_pitch = 70; c->collide = true; c->radius = 0.2f; c->damping_out = 0.5f; c->distance_now = -1; })
CTOR(KlyCamDolly, { c->damping = 0.5f; })
CTOR(KlyCamFraming, { c->screen_x = 0.5f; c->screen_y = 0.5f; c->distance = 5; c->dead_w = 0.1f; c->dead_h = 0.1f;
                      c->soft_w = 0.8f; c->soft_h = 0.8f; c->damping = kly_v3(0.5f, 0.5f, 0.5f); })
CTOR(KlyCamComposer, { c->screen_x = 0.5f; c->screen_y = 0.5f; c->dead_w = 0.1f; c->dead_h = 0.1f; c->soft_w = 0.8f;
                       c->soft_h = 0.8f; c->damping_h = 0.5f; c->damping_v = 0.5f; })
CTOR(KlyCamGroupFraming, { c->size = 0.8f; c->min_fov = 3; c->max_fov = 60; c->max_distance = 1000; c->damping = 0.5f; })
CTOR(KlyCamNoise, { c->amplitude_gain = 1; c->frequency_gain = 1; })
CTOR(KlyCamImpulseSource, { c->velocity = kly_v3(0, 0.3f, 0); c->frequency = 8; c->duration = 0.5f; c->attack = 0.02f;
                            c->decay = 0.3f; c->radius = 10; c->dissipation = 20; c->channel = 1; })
CTOR(KlyCamImpulseListener, { c->channel = 1; c->gain = 1; })
CTOR(KlyStateDrivenCamera, { c->blend_style = KLY_CAM_BLEND_EASE_IN_OUT; c->blend_time = 0.5f; })
CTOR(KlyCamDeoccluder, { c->radius = 0.2f; c->min_distance = 0.3f; c->attempts = 6; c->angle_step = 15; c->damping_out = 0.5f;
                         c->turn = kly_quat_identity(); })
CTOR(KlyCameraBrain, { c->channel = 1; c->default_style = KLY_CAM_BLEND_EASE_IN_OUT; c->default_time = 2;
                       c->snap_rot = kly_quat_identity(); })

DESC_WITH_CTOR(KlyVirtualCamera, KLY_VIRTUAL_CAMERA_FIELDS, KlyVirtualCamera_ctor)
DESC_WITH_CTOR(KlyCamFollow, KLY_CAM_FOLLOW_FIELDS, KlyCamFollow_ctor)
DESC_WITH_CTOR(KlyCamOrbital, KLY_CAM_ORBITAL_FIELDS, KlyCamOrbital_ctor)
DESC_WITH_CTOR(KlyCamThirdPerson, KLY_CAM_THIRD_PERSON_FIELDS, KlyCamThirdPerson_ctor)
DESC_WITH_CTOR(KlyCamDolly, KLY_CAM_DOLLY_FIELDS, KlyCamDolly_ctor)
DESC_WITH_CTOR(KlyCamFraming, KLY_CAM_FRAMING_FIELDS, KlyCamFraming_ctor)
DESC_WITH_CTOR(KlyCamComposer, KLY_CAM_COMPOSER_FIELDS, KlyCamComposer_ctor)
DESC_WITH_CTOR(KlyCamGroupFraming, KLY_CAM_GROUP_FRAMING_FIELDS, KlyCamGroupFraming_ctor)
DESC_WITH_CTOR(KlyCamNoise, KLY_CAM_NOISE_FIELDS, KlyCamNoise_ctor)
DESC_WITH_CTOR(KlyCamImpulseSource, KLY_CAM_IMPULSE_SOURCE_FIELDS, KlyCamImpulseSource_ctor)
DESC_WITH_CTOR(KlyCamImpulseListener, KLY_CAM_IMPULSE_LISTENER_FIELDS, KlyCamImpulseListener_ctor)
DESC_WITH_CTOR(KlyStateDrivenCamera, KLY_STATE_DRIVEN_CAMERA_FIELDS, KlyStateDrivenCamera_ctor)
DESC_WITH_CTOR(KlyCameraBrain, KLY_CAMERA_BRAIN_FIELDS, KlyCameraBrain_ctor)
DESC_WITH_CTOR(KlyCamDeoccluder, KLY_CAM_DEOCCLUDER_FIELDS, KlyCamDeoccluder_ctor)
KLY_COMPONENT_IMPL(KlyCamConfiner, KLY_CAM_CONFINER_FIELDS)
KLY_COMPONENT_IMPL(KlyCamGroupMember, KLY_CAM_GROUP_MEMBER_FIELDS)
KLY_COMPONENT_IMPL(KlyCamTargetGroup, KLY_CAM_TARGET_GROUP_FIELDS)
KLY_COMPONENT_IMPL(KlyCamStateCam, KLY_CAM_STATE_CAM_FIELDS)
KLY_COMPONENT_IMPL(KlyCamBlendRule, KLY_CAM_BLEND_RULE_FIELDS)
KLY_TAG_IMPL(KlyCamHardLookAt)

#define REGISTER(ecs, T)                                                                   \
    do {                                                                                   \
        KlyId id_ = kly_component_lookup((ecs), #T);                                       \
        if (id_) T##__kly_type = (KlyTypeId)id_;                                           \
        else kly_register((ecs), T);                                                       \
    } while (0)
#define REGISTER_TYPE(ecs, T)                                                              \
    do {                                                                                   \
        KlyTypeRegistry *r_ = kly_ecs_types(ecs);                                          \
        KlyTypeId t_ = kly_types_find(r_, #T);                                             \
        T##__kly_type = t_ ? t_ : kly_types_register(r_, T##__kly_desc());                 \
    } while (0)

void kly_camera_register_components(KlyEcs *ecs) {
    REGISTER_TYPE(ecs, KlyCamGroupMember);
    REGISTER_TYPE(ecs, KlyCamStateCam);
    REGISTER_TYPE(ecs, KlyCamBlendRule);
    REGISTER(ecs, KlyVirtualCamera);
    REGISTER(ecs, KlyCamFollow);
    REGISTER(ecs, KlyCamOrbital);
    REGISTER(ecs, KlyCamThirdPerson);
    REGISTER(ecs, KlyCamDolly);
    REGISTER(ecs, KlyCamFraming);
    REGISTER(ecs, KlyCamHardLookAt);
    REGISTER(ecs, KlyCamComposer);
    REGISTER(ecs, KlyCamGroupFraming);
    REGISTER(ecs, KlyCamTargetGroup);
    REGISTER(ecs, KlyCamNoise);
    REGISTER(ecs, KlyCamConfiner);
    REGISTER(ecs, KlyCamDeoccluder);
    REGISTER(ecs, KlyCamImpulseSource);
    REGISTER(ecs, KlyCamImpulseListener);
    REGISTER(ecs, KlyStateDrivenCamera);
    REGISTER(ecs, KlyCameraBrain);
}

/* ---- system state ---- */

typedef struct CamOut {
    KlyEntity e;
    KlyCameraState state;
    bool valid;
} CamOut;

typedef struct BrainPresent BrainPresent;
struct BrainPresent {
    KlyEntity e;
    KlyCameraState prev, cur;
    uint64_t prev_key, cur_key; /* zone + cuts: interpolate only when equal */
    bool has_prev;
};

typedef struct SphereShape {
    const KlyPhysics *ctx;
    float radius;
    KlyShape *shape;
} SphereShape;

/* An output a load read (by GUID: its entity may come back with a zone
 * the load's settle loads); placed at the first query. */
typedef struct SavedOut {
    uint64_t guid;
    KlyCameraState state;
} SavedOut;
typedef KlyVec(SavedOut) SavedOutVec;

/* A brain's presentation history a load read (by GUID), and a timeline
 * override set for the next tick (kly_camera_brain_override between ticks). */
typedef struct SavedPresent {
    uint64_t guid;
    BrainPresent p;
} SavedPresent;
typedef struct SavedOverride {
    uint64_t guid, a, b;
    float t, weight;
} SavedOverride;
typedef KlyVec(SavedPresent) SavedPresentVec;
typedef KlyVec(SavedOverride) SavedOverrideVec;

/* 1: outputs; 2: also brains' presentation history and pending overrides */
#define CAMERA_SAVE_VERSION 2u

struct KlyCameraSystem {
    KlyEcs *ecs;
    const KlyAnimLibrary *lib;
    KlyPhysics *physics;
    KlyCameraEnv env;
    KlyQuery *q_vcam, *q_brain, *q_source;
    KlyVec(KlyEntity) vcams, brains, sources;
    KlyMap managed;            /* GUIDs of cameras driven by state-driven cameras */
    KlyVec(CamOut) outs;       /* this tick's outputs, sorted by entity */
    KlyVec(BrainPresent) presents;
    KlyVec(SphereShape) spheres;
    KlySystemId system;
    float dt;
    KlySave *save;
    SavedOutVec restore;
    SavedPresentVec restore_presents;
    SavedOverrideVec restore_overrides;
};

static void tick_system(KlyIter *it) { kly_camera_tick((KlyCameraSystem *)it->ctx, it->dt); }

KlyCameraSystem *kly_camera_create(const KlyCameraDesc *desc) {
    KlyCameraSystem *s = KLY_NEW(KlyCameraSystem);
    s->ecs = desc->ecs;
    s->lib = desc->library;
    s->physics = desc->physics;
    s->env = desc->env;
    kly_camera_register_components(s->ecs);
    KlyQueryDesc q = { 0 };
    q.terms[0] = (KlyTerm){ KLY_ID(KlyVirtualCamera), KLY_ACCESS_WRITE, KLY_OPER_AND };
    s->q_vcam = kly_query_new(s->ecs, &q);
    q.terms[0] = (KlyTerm){ KLY_ID(KlyCameraBrain), KLY_ACCESS_WRITE, KLY_OPER_AND };
    s->q_brain = kly_query_new(s->ecs, &q);
    q.terms[0] = (KlyTerm){ KLY_ID(KlyCamImpulseSource), KLY_ACCESS_WRITE, KLY_OPER_AND };
    s->q_source = kly_query_new(s->ecs, &q);
    if (!desc->no_system) {
        KlySystemDesc sd = { 0 };
        sd.name = "Camera.tick";
        sd.phase = KLY_PHASE_PRE_RENDER;
        sd.fn = tick_system;
        sd.ctx = s;
        sd.main_thread = true;
        sd.extra_writes[0] = (KlyId)KlyTransform__kly_type;
        sd.extra_writes[1] = KLY_ID(KlyVirtualCamera);
        sd.extra_writes[2] = KLY_ID(KlyCameraBrain);
        s->system = kly_system_register(s->ecs, &sd);
    }
    return s;
}

void kly_camera_destroy(KlyCameraSystem *s) {
    if (!s) return;
    kly_query_free(s->ecs, s->q_vcam);
    kly_query_free(s->ecs, s->q_brain);
    kly_query_free(s->ecs, s->q_source);
    kly_vec_free(&s->vcams);
    kly_vec_free(&s->brains);
    kly_vec_free(&s->sources);
    kly_map_free(&s->managed);
    kly_vec_free(&s->outs);
    kly_vec_free(&s->presents);
    kly_vec_foreach(SphereShape, sp, &s->spheres) kly_physics_shape_release(sp->shape);
    kly_vec_free(&s->spheres);
    if (s->save) kly_save_unregister_chunk(s->save, KLY_SAVE_CHUNK_CAMERA);
    kly_vec_free(&s->restore);
    kly_vec_free(&s->restore_presents);
    kly_vec_free(&s->restore_overrides);
    kly_free(s);
}

void kly_camera_set_env(KlyCameraSystem *s, const KlyCameraEnv *env) { s->env = env ? *env : (KlyCameraEnv){ 0 }; }

/* ---- math ---- */

float kly_camera_damp(float delta, float time, float dt) {
    if (!(time > 1e-4f) || !(dt > 0.0f)) return dt > 0.0f || !(time > 1e-4f) ? delta : 0.0f;
    return delta * (1.0f - kly_dexpf(LOG_RESIDUAL * dt / time));
}

static float smooth(float t) { return t * t * (3.0f - 2.0f * t); }

float kly_camera_blend_curve(KlyCamBlendStyle style, float t) {
    t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    switch (style) {
    case KLY_CAM_BLEND_CUT: return 1.0f;
    case KLY_CAM_BLEND_LINEAR: return t;
    case KLY_CAM_BLEND_EASE_IN: return t * t;
    case KLY_CAM_BLEND_EASE_OUT: return 1.0f - (1.0f - t) * (1.0f - t);
    case KLY_CAM_BLEND_HARD_IN: return 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
    case KLY_CAM_BLEND_HARD_OUT: return t * t * t;
    case KLY_CAM_BLEND_EASE_IN_OUT:
    default: return smooth(t);
    }
}

static float blend_value(const KlyCameraSystem *s, uint32_t style, uint64_t curve, float t) {
    if (style == KLY_CAM_BLEND_CUSTOM) {
        const KlyClip *c = curve && s->lib ? kly_anim_library_clip(s->lib, curve) : NULL;
        if (c && c->channels.len) {
            float v = kly_fcurve_eval(&c->channels.data[0].curve, t < 0 ? 0 : t > 1 ? 1 : t);
            return isfinite(v) ? v : t;
        }
        return smooth(t < 0 ? 0 : t > 1 ? 1 : t);
    }
    return kly_camera_blend_curve((KlyCamBlendStyle)style, t);
}

float kly_camera_noise(uint32_t seed, uint32_t axis, float t) {
    if (!isfinite(t)) return 0.0f;
    if (fabsf(t) >= 1048576.0f) t = fmodf(t, 1048576.0f); /* keeps the lattice index in range */
    float fl = floorf(t);
    int64_t i0 = (int64_t)fl;
    float f = t - fl;
    float g[2];
    for (int k = 0; k < 2; k++) {
        uint64_t h = kly_hash_u64(((uint64_t)seed << 40) ^ ((uint64_t)axis << 32) ^ (uint64_t)(uint32_t)(i0 + k) ^
                                  0x9e3779b97f4a7c15ull);
        g[k] = (float)(h >> 40) / (float)(1u << 24) * 2.0f - 1.0f;
    }
    float v0 = g[0] * f, v1 = g[1] * (f - 1.0f);
    float fade = f * f * f * (f * (f * 6.0f - 15.0f) + 10.0f);
    float v = 2.0f * (v0 + fade * (v1 - v0));
    return v < -1.0f ? -1.0f : v > 1.0f ? 1.0f : v;
}

static KlyVec3 fwd_of(KlyQuat q) { return kly_quat_rotate(q, kly_v3(0, 0, -1)); }
static float yaw_of(KlyQuat q) {
    KlyVec3 f = fwd_of(q);
    return kly_datan2f(-f.x, -f.z);
}

bool kly_camera_screen_point(const KlyCameraState *cam, float aspect, KlyVec3 p, KlyVec2 *out) {
    KlyVec3 d = kly_quat_rotate(kly_quat_conj(cam->rot), kly_v3_sub(p, cam->pos));
    if (!(d.z < -1e-6f)) return false;
    float th = kly_dtanf(cam->fov_deg * 0.5f * DEG);
    float a = aspect > 0 ? aspect : 16.0f / 9.0f;
    out->x = 0.5f + (d.x / -d.z) / (2.0f * th * a);
    out->y = 0.5f + (d.y / -d.z) / (2.0f * th);
    return true;
}

float kly_camera_spline_closest(const KlySpline *sp, KlyVec3 p) {
    enum { SAMPLES = 64 };
    float best = 0.0f, bd = 1e30f;
    for (int i = 0; i <= SAMPLES; i++) {
        float u = (float)i / SAMPLES;
        KlyVec3 pos, tan, up;
        kly_spline_eval(sp, u, &pos, &tan, &up);
        float d = kly_v3_len2(kly_v3_sub(pos, p));
        if (d < bd) bd = d, best = u;
    }
    /* golden-section refinement in the neighbouring samples */
    float lo = best - 1.0f / SAMPLES, hi = best + 1.0f / SAMPLES;
    if (lo < 0) lo = 0;
    if (hi > 1) hi = 1;
    const float gr = 0.6180339887f;
    for (int it = 0; it < 24; it++) {
        float a = hi - gr * (hi - lo), b = lo + gr * (hi - lo);
        KlyVec3 pa, pb, t, u;
        kly_spline_eval(sp, a, &pa, &t, &u);
        kly_spline_eval(sp, b, &pb, &t, &u);
        if (kly_v3_len2(kly_v3_sub(pa, p)) < kly_v3_len2(kly_v3_sub(pb, p))) hi = b;
        else lo = a;
    }
    return (lo + hi) * 0.5f;
}

/* ---- helpers ---- */

static KlyEntity by_guid(const KlyCameraSystem *s, uint64_t guid) {
    return guid ? kly_entity_by_guid(s->ecs, guid) : KLY_ENTITY_NULL;
}

static uint64_t guid_of(const KlyCameraSystem *s, KlyEntity e) {
    uint64_t g = kly_entity_guid(s->ecs, e);
    return g ? g : (uint64_t)kly_entity_index(e);
}

/* Transform of `e` in the frame of `frame` (false if unrelated). */
static bool locate(const KlyCameraSystem *s, KlyEntity e, KlyEntity frame, KlyTransform *out) {
    const KlyTransform *t = kly_get(s->ecs, e, KlyTransform);
    if (!t) return false;
    *out = *t;
    out->rot = kly_quat_norm(out->rot);
    if (e == frame || !s->env.frame_xf) return true;
    KlyPortalXf xf;
    if (!s->env.frame_xf(s->env.user, e, frame, &xf)) return false;
    out->pos = kly_portal_xf_point(xf, t->pos);
    out->rot = kly_quat_norm(kly_quat_mul(xf.rot, out->rot));
    return true;
}

static void place_restored(KlyCameraSystem *s);
static BrainPresent *present_of(KlyCameraSystem *s, KlyEntity e, bool create);
static bool restore_pending(const KlyCameraSystem *s) {
    return s->restore.len || s->restore_presents.len || s->restore_overrides.len;
}

static CamOut *out_of(KlyCameraSystem *s, KlyEntity e, bool create) {
    if (restore_pending(s)) place_restored(s);
    uint32_t lo = 0, hi = s->outs.len;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (s->outs.data[mid].e < e) lo = mid + 1;
        else hi = mid;
    }
    if (lo < s->outs.len && s->outs.data[lo].e == e) return &s->outs.data[lo];
    if (!create) return NULL;
    kly_vec_insert_at(&s->outs, lo, ((CamOut){ e, { { 0, 0, 0 }, { 0, 0, 0, 1 }, 60, 0.1f, 4000 }, false }));
    return &s->outs.data[lo];
}

static const CamOut *out_of_c(const KlyCameraSystem *s, KlyEntity e) { return out_of((KlyCameraSystem *)s, e, false); }

/* ---- saves ----
 * Outputs of the last tick are read before this tick makes them again: a
 * brain's (its lens) by the runtime's portal streaming at the start of the
 * tick and by a blend interrupted this tick (the snapshot's FOV), a
 * state-driven camera's while its live child can't be placed. The camera
 * chunk saves every output (by GUID); a load places them at the first
 * query after it. Everything else is in the components, except two more
 * things the chunk keeps (version 2):
 *
 * - each brain's presentation history (its last two ticks' outputs and
 *   their zone + cut keys), so frames drawn after a load interpolate as
 *   they would have without it (kly_camera_brain_present);
 * - a timeline override set for the next tick (kly_camera_brain_override
 *   or kly_director_evaluate between ticks: override_* are transient
 *   fields, not saved or digested with the component). Like the
 *   animation overlays queued for the next tick, a save keeps it: placed
 *   at the first query or tick after the load onto a brain that has no
 *   override of its own by then (the timeline, which evaluates every
 *   director each tick before Camera.tick, sets a fresh one where it would
 *   have replaced it). */

static void place_restored(KlyCameraSystem *s) {
    SavedOutVec saved = s->restore;
    memset(&s->restore, 0, sizeof s->restore);
    kly_vec_foreach(const SavedOut, so, &saved) {
        KlyEntity e = kly_entity_by_guid(s->ecs, so->guid);
        if (!e) continue;
        CamOut *o = out_of(s, e, true);
        o->state = so->state;
        o->valid = true;
    }
    kly_vec_free(&saved);
    SavedPresentVec pres = s->restore_presents;
    memset(&s->restore_presents, 0, sizeof s->restore_presents);
    kly_vec_foreach(const SavedPresent, sp, &pres) {
        KlyEntity e = kly_entity_by_guid(s->ecs, sp->guid);
        if (!e) continue;
        BrainPresent *bp = present_of(s, e, true);
        *bp = sp->p;
        bp->e = e;
    }
    kly_vec_free(&pres);
    SavedOverrideVec ovs = s->restore_overrides;
    memset(&s->restore_overrides, 0, sizeof s->restore_overrides);
    kly_vec_foreach(const SavedOverride, so, &ovs) {
        KlyEntity e = kly_entity_by_guid(s->ecs, so->guid);
        KlyCameraBrain *b = e ? kly_get_mut(s->ecs, e, KlyCameraBrain) : NULL;
        if (!b || (b->override_weight > 0 && b->override_a)) continue; /* none, or a fresh one of its own */
        b->override_a = so->a, b->override_b = so->b, b->override_t = so->t, b->override_weight = so->weight;
    }
    kly_vec_free(&ovs);
}

static void write_state(KlyBinWriter *w, KlyCameraState st) {
    const float f[10] = { st.pos.x, st.pos.y, st.pos.z, st.rot.x, st.rot.y, st.rot.z, st.rot.w, st.fov_deg, st.near_m, st.far_m };
    for (int i = 0; i < 10; i++) kly_bin_f32(w, f[i]);
}

static KlyCameraState read_state(KlyBinReader *r) {
    float f[10];
    for (int k = 0; k < 10; k++) f[k] = kly_bin_read_f32(r);
    KlyCameraState st;
    st.pos = kly_v3(f[0], f[1], f[2]);
    st.rot = (KlyQuat){ f[3], f[4], f[5], f[6] };
    st.fov_deg = f[7], st.near_m = f[8], st.far_m = f[9];
    return st;
}

static void camera_chunk_write(void *user, KlyBinWriter *w) {
    KlyCameraSystem *s = user;
    if (restore_pending(s)) place_restored(s);
    KlyVec(SavedOut) outs = { 0 };
    kly_vec_foreach(const CamOut, o, &s->outs) {
        uint64_t g = o->valid && kly_entity_alive(s->ecs, o->e) ? kly_entity_guid(s->ecs, o->e) : 0;
        if (g) kly_vec_push(&outs, ((SavedOut){ g, o->state }));
    }
    kly_bin_varu(w, CAMERA_SAVE_VERSION);
    kly_bin_varu(w, outs.len);
    kly_vec_foreach(const SavedOut, so, &outs) {
        kly_bin_u64(w, so->guid);
        write_state(w, so->state);
    }
    kly_vec_free(&outs);
    /* brains' presentation history, by GUID */
    KlyVec(SavedPresent) pres = { 0 };
    kly_vec_foreach(const BrainPresent, bp, &s->presents) {
        uint64_t g = bp->cur_key && kly_entity_alive(s->ecs, bp->e) ? kly_entity_guid(s->ecs, bp->e) : 0;
        if (g) kly_vec_push(&pres, ((SavedPresent){ g, *bp }));
    }
    kly_bin_varu(w, pres.len);
    kly_vec_foreach(const SavedPresent, sp, &pres) {
        kly_bin_u64(w, sp->guid);
        kly_bin_u8(w, sp->p.has_prev);
        kly_bin_u64(w, sp->p.prev_key);
        kly_bin_u64(w, sp->p.cur_key);
        write_state(w, sp->p.prev);
        write_state(w, sp->p.cur);
    }
    kly_vec_free(&pres);
    /* overrides set for the next tick */
    KlyVec(SavedOverride) ovs = { 0 };
    for (KlyIter it = kly_query_iter(s->ecs, s->q_brain); kly_query_next(&it);) {
        const KlyCameraBrain *b = kly_field(&it, KlyCameraBrain, 0);
        for (uint32_t i = 0; i < it.count; i++) {
            uint64_t g = kly_entity_guid(s->ecs, it.entities[i]);
            if (g && b[i].override_weight > 0 && b[i].override_a)
                kly_vec_push(&ovs, ((SavedOverride){ g, b[i].override_a, b[i].override_b, b[i].override_t, b[i].override_weight }));
        }
    }
    kly_bin_varu(w, ovs.len);
    kly_vec_foreach(const SavedOverride, so, &ovs) {
        kly_bin_u64(w, so->guid);
        kly_bin_u64(w, so->a);
        kly_bin_u64(w, so->b);
        kly_bin_f32(w, so->t);
        kly_bin_f32(w, so->weight);
    }
    kly_vec_free(&ovs);
}

static bool camera_parse(KlyBinReader *r, SavedOutVec *out, SavedPresentVec *pres, SavedOverrideVec *ovs) {
    uint64_t version = kly_bin_read_varu(r);
    if (version < 1 || version > CAMERA_SAVE_VERSION) return false;
    uint64_t n = kly_bin_read_varu(r);
    if (r->failed || n > kly_bin_remaining(r) / 48u) return false;
    for (uint64_t i = 0; i < n && !r->failed; i++) {
        SavedOut so = { kly_bin_read_u64(r), { { 0, 0, 0 }, { 0, 0, 0, 1 }, 0, 0, 0 } };
        so.state = read_state(r);
        if (out) kly_vec_push(out, so);
    }
    if (version >= 2 && !r->failed) {
        uint64_t np = kly_bin_read_varu(r);
        if (np > kly_bin_remaining(r) / 105u) return false;
        for (uint64_t i = 0; i < np && !r->failed; i++) {
            SavedPresent sp = { 0 };
            sp.guid = kly_bin_read_u64(r);
            sp.p.has_prev = kly_bin_read_u8(r) != 0;
            sp.p.prev_key = kly_bin_read_u64(r);
            sp.p.cur_key = kly_bin_read_u64(r);
            sp.p.prev = read_state(r);
            sp.p.cur = read_state(r);
            if (pres) kly_vec_push(pres, sp);
        }
        uint64_t no = r->failed ? 0 : kly_bin_read_varu(r);
        if (no > kly_bin_remaining(r) / 32u) return false;
        for (uint64_t i = 0; i < no && !r->failed; i++) {
            SavedOverride so;
            so.guid = kly_bin_read_u64(r);
            so.a = kly_bin_read_u64(r);
            so.b = kly_bin_read_u64(r);
            so.t = kly_bin_read_f32(r);
            so.weight = kly_bin_read_f32(r);
            if (ovs) kly_vec_push(ovs, so);
        }
    }
    return !r->failed && r->p == r->end;
}

static bool camera_chunk_validate(void *user, KlyBinReader *r, KlyStrBuf *warnings) {
    KLY_UNUSED(user);
    bool ok = camera_parse(r, NULL, NULL, NULL);
    if (!ok) kly_sb_append_c(warnings, "camera chunk is corrupt\n");
    return ok;
}

/* The running game's outputs and presentation history go either way. */
static void camera_chunk_clear(void *user) {
    KlyCameraSystem *s = user;
    kly_vec_clear(&s->outs);
    kly_vec_clear(&s->presents);
    kly_vec_clear(&s->restore);
    kly_vec_clear(&s->restore_presents);
    kly_vec_clear(&s->restore_overrides);
}

static bool camera_chunk_read(void *user, KlyBinReader *r, KlyStrBuf *warnings) {
    KlyCameraSystem *s = user;
    SavedOutVec outs = { 0 };
    SavedPresentVec pres = { 0 };
    SavedOverrideVec ovs = { 0 };
    if (!camera_parse(r, &outs, &pres, &ovs)) {
        kly_sb_append_c(warnings, "camera chunk is corrupt\n");
        kly_vec_free(&outs);
        kly_vec_free(&pres);
        kly_vec_free(&ovs);
        return false;
    }
    camera_chunk_clear(s);
    kly_vec_free(&s->restore);
    kly_vec_free(&s->restore_presents);
    kly_vec_free(&s->restore_overrides);
    s->restore = outs;
    s->restore_presents = pres;
    s->restore_overrides = ovs;
    return true;
}

bool kly_camera_attach_save(KlyCameraSystem *s, KlySave *save) {
    if (s->save) kly_save_unregister_chunk(s->save, KLY_SAVE_CHUNK_CAMERA);
    s->save = save;
    if (!save) return true;
    return kly_save_register_chunk(save, &(KlySaveChunkDesc){ .id = KLY_SAVE_CHUNK_CAMERA, .name = "cameras",
                                                               .write = camera_chunk_write, .read = camera_chunk_read,
                                                               .clear = camera_chunk_clear, .user = s,
                                                               .validate = camera_chunk_validate });
}

static KlyCameraState blend_state(KlyCameraState a, KlyCameraState b, float t) {
    KlyCameraState r = b;
    r.pos = kly_v3_lerp(a.pos, b.pos, t);
    r.rot = kly_quat_norm(kly_quat_slerp(a.rot, b.rot, t));
    r.fov_deg = a.fov_deg + (b.fov_deg - a.fov_deg) * t;
    r.near_m = a.near_m + (b.near_m - a.near_m) * t;
    r.far_m = a.far_m + (b.far_m - a.far_m) * t;
    return r;
}

/* A camera's output brought into another entity's frame. */
static bool state_in(const KlyCameraSystem *s, KlyEntity cam, KlyEntity frame, KlyCameraState *out) {
    const CamOut *o = out_of_c(s, cam);
    if (!o || !o->valid) return false;
    *out = o->state;
    if (cam == frame || !s->env.frame_xf) return true;
    KlyPortalXf xf;
    if (!s->env.frame_xf(s->env.user, cam, frame, &xf)) return false;
    out->pos = kly_portal_xf_point(xf, out->pos);
    out->rot = kly_quat_norm(kly_quat_mul(xf.rot, out->rot));
    return true;
}

typedef struct GuidEntity {
    uint64_t guid;
    KlyEntity e;
} GuidEntity;

static int cmp_guid(const void *x, const void *y) {
    const GuidEntity *a = x, *b = y;
    if (a->guid != b->guid) return a->guid < b->guid ? -1 : 1;
    return kly_entity_index(a->e) < kly_entity_index(b->e) ? -1 : kly_entity_index(a->e) > kly_entity_index(b->e);
}

/* Entities of a query in GUID order (entity index for GUID-less ones). */
static void collect_sorted(KlyCameraSystem *s, KlyQuery *q, void *vec) {
    KlyVec(KlyEntity) *v = vec;
    KlyVec(GuidEntity) tmp = { 0 };
    for (KlyIter it = kly_query_iter(s->ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; i++) kly_vec_push(&tmp, ((GuidEntity){ guid_of(s, it.entities[i]), it.entities[i] }));
    if (tmp.len > 1) qsort(tmp.data, tmp.len, sizeof *tmp.data, cmp_guid);
    kly_vec_clear(v);
    kly_vec_foreach(GuidEntity, ge, &tmp) kly_vec_push(v, ge->e);
    kly_vec_free(&tmp);
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* A sphere shape of the system's physics context, else the world's own. */
static KlyShape *sphere(KlyCameraSystem *s, const KlyPhysicsWorld *w, float r) {
    KlyPhysics *ctx = s->physics ? s->physics : kly_physics_world_context(w);
    if (!ctx) return NULL;
    kly_vec_foreach(SphereShape, sp, &s->spheres) if (sp->radius == r && sp->ctx == ctx) return sp->shape;
    if (s->spheres.len > 32) return NULL;
    KlyShape *sh = kly_physics_shape_sphere(ctx, r);
    if (sh) kly_vec_push(&s->spheres, ((SphereShape){ ctx, r, sh }));
    return sh;
}

/* Fraction of a -> b free of obstacles for a sphere of radius r (1 = clear). */
static float cast(KlyCameraSystem *s, KlyEntity cam, KlyEntity ignore, KlyVec3 a, KlyVec3 b, float r, uint32_t layers) {
    if (!s->env.physics) return 1.0f;
    KlyVec3 off;
    KlyPhysicsWorld *w = s->env.physics(s->env.user, cam, &off);
    if (!w) return 1.0f;
    KlyVec3 dir = kly_v3_sub(b, a);
    float len = kly_v3_len(dir);
    if (len < 1e-5f) return 1.0f;
    KlyQueryFilter f = { .layer_mask = layers ? layers
                                              : KLY_LAYER_BIT(KLY_LAYER_STATIC) | KLY_LAYER_BIT(KLY_LAYER_DYNAMIC) |
                                                    KLY_LAYER_BIT(KLY_LAYER_KINEMATIC) };
    if (s->env.body && ignore) f.ignore_body = s->env.body(s->env.user, ignore);
    KlyVec3 pa = kly_v3_add(a, off);
    KlyShape *sh = r > 0 ? sphere(s, w, r) : NULL;
    if (sh) {
        /* hits overlapping at the start (the floor under the target's feet,
         * the character's own geometry) don't block */
        KlyShapeCastHit hits[8];
        uint32_t n = kly_physics_shape_cast(w, sh, pa, kly_quat_identity(), dir, &f, hits, 8);
        for (uint32_t i = 0; i < n && i < 8; i++)
            if (!(hits[i].fraction <= 0.0f && hits[i].penetration > 0.0f)) return clampf(hits[i].fraction, 0, 1);
        return 1.0f;
    }
    KlyRayHit hit;
    if (kly_physics_raycast(w, pa, dir, &f, &hit)) return clampf(hit.fraction - r / len, 0, 1);
    return 1.0f;
}

/* ---- virtual cameras ---- */

typedef struct Ctx {
    KlyEntity e, follow, look;
    KlyTransform ft, lt;         /* targets in the camera's frame */
    bool has_follow, has_look;
    bool snap;                   /* no damping this tick */
    float dt;
    KlyVec3 pos;                 /* raw (unshaken) */
    KlyQuat rot;
    bool body_rot;               /* the body set the rotation */
    float fov;
} Ctx;

static void relocate_state(KlyCameraSystem *s, KlyEntity e, KlyPortalXf xf);
static const KlyCamBlendRule *find_rule(const void *rules, uint64_t from, uint64_t to);
static uint64_t zone_key(const KlyCameraSystem *s, KlyEntity e);
static BrainPresent *present_of(KlyCameraSystem *s, KlyEntity e, bool create);

static float input(const KlyCameraSystem *s, const char *action) {
    return action && *action && s->env.input ? s->env.input(s->env.user, action) : 0.0f;
}

static float damp(const Ctx *c, float delta, float time) { return c->snap ? delta : kly_camera_damp(delta, time, c->dt); }

static KlyVec3 damp3(const Ctx *c, KlyVec3 d, KlyVec3 t) {
    return kly_v3(damp(c, d.x, t.x), damp(c, d.y, t.y), damp(c, d.z, t.z));
}

static KlyQuat yaw_quat(float rad) { return kly_quat_axis_angle(kly_v3(0, 1, 0), rad); }

static KlyQuat look_at(KlyVec3 from, KlyVec3 to, KlyQuat fallback) {
    KlyVec3 d = kly_v3_sub(to, from);
    if (kly_v3_len2(d) < 1e-10f) return fallback;
    return kly_quat_look_rotation(d, kly_v3(0, 1, 0));
}

static void body_follow(KlyCameraSystem *s, Ctx *c, const KlyCamFollow *f) {
    KLY_UNUSED(s);
    if (!c->has_follow) return;
    KlyQuat b = f->binding == KLY_CAM_BIND_TARGET ? c->ft.rot
                : f->binding == KLY_CAM_BIND_TARGET_YAW ? yaw_quat(yaw_of(c->ft.rot))
                                                         : kly_quat_identity();
    KlyVec3 desired = kly_v3_add(c->ft.pos, kly_quat_rotate(b, f->offset));
    KlyVec3 local = kly_quat_rotate(kly_quat_conj(b), kly_v3_sub(desired, c->pos));
    c->pos = kly_v3_add(c->pos, kly_quat_rotate(b, damp3(c, local, f->damping)));
}

static void body_orbital(KlyCameraSystem *s, Ctx *c, KlyCamOrbital *o) {
    o->heading -= input(s, o->input_x) * o->speed_x * c->dt;
    o->elevation += input(s, o->input_y) * o->speed_y * c->dt;
    o->heading = fmodf(o->heading, 360.0f);
    o->elevation = clampf(o->elevation, KLY_MAX(o->min_elevation, -89.0f), KLY_MIN(o->max_elevation, 89.0f));
    if (!c->has_follow) return;
    KlyVec3 centre = kly_v3_add(c->ft.pos, kly_v3(0, o->height, 0));
    KlyQuat r = kly_quat_mul(yaw_quat(o->heading * DEG), kly_quat_axis_angle(kly_v3(1, 0, 0), -o->elevation * DEG));
    KlyVec3 desired = kly_v3_add(centre, kly_quat_rotate(r, kly_v3(0, 0, o->radius)));
    KlyVec3 d = kly_v3_sub(desired, c->pos);
    c->pos = kly_v3_add(c->pos, damp3(c, d, kly_v3(o->damping, o->damping, o->damping)));
    c->rot = look_at(c->pos, centre, c->rot);
    c->body_rot = true;
}

static void body_third_person(KlyCameraSystem *s, Ctx *c, KlyCamThirdPerson *tp) {
    if (tp->follow_heading && c->has_follow) {
        tp->yaw = yaw_of(c->ft.rot) / DEG;
    } else {
        tp->yaw -= input(s, tp->input_x) * tp->speed_x * c->dt;
    }
    tp->pitch += input(s, tp->input_y) * tp->speed_y * c->dt;
    tp->yaw = fmodf(tp->yaw, 360.0f);
    tp->pitch = clampf(tp->pitch, KLY_MAX(tp->min_pitch, -89.0f), KLY_MIN(tp->max_pitch, 89.0f));
    if (!c->has_follow) return;
    /* the root follows the target, damped; it is kept relative to the
     * camera so zone rebases leave it intact */
    KlyVec3 root = c->snap ? c->ft.pos : kly_v3_add(c->pos, tp->root);
    KlyQuat ry = yaw_quat(tp->yaw * DEG);
    KlyVec3 dl = kly_quat_rotate(kly_quat_conj(ry), kly_v3_sub(c->ft.pos, root));
    root = kly_v3_add(root, kly_quat_rotate(ry, damp3(c, dl, tp->damping)));
    KlyQuat rf = kly_quat_mul(ry, kly_quat_axis_angle(kly_v3(1, 0, 0), tp->pitch * DEG));
    KlyVec3 sh = kly_v3(tp->shoulder.x * (2.0f * clampf(tp->side, 0, 1) - 1.0f), tp->shoulder.y, tp->shoulder.z);
    KlyVec3 shoulder = kly_v3_add(root, kly_quat_rotate(ry, sh));
    /* collision checks start up the target's spine (its root is at its feet) */
    KlyVec3 spine = kly_v3_add(root, kly_v3(0, tp->shoulder.y, 0));
    KlyVec3 hand = kly_v3_add(shoulder, kly_quat_rotate(rf, kly_v3(0, tp->arm, 0)));
    KlyVec3 back = kly_quat_rotate(rf, kly_v3(0, 0, 1));
    float want = tp->distance;
    if (tp->collide) {
        /* the shoulder and the arm: anything in the way pulls the camera to the hand side of it */
        float f1 = cast(s, c->e, c->follow, spine, shoulder, tp->radius, tp->layers);
        float f2 = f1 < 1.0f ? 0.0f : cast(s, c->e, c->follow, shoulder, hand, tp->radius, tp->layers);
        if (f1 < 1.0f || f2 < 1.0f) {
            want = 0.0f;
            hand = f1 < 1.0f ? kly_v3_lerp(spine, shoulder, f1) : kly_v3_lerp(shoulder, hand, f2);
        } else {
            float f3 = cast(s, c->e, c->follow, hand, kly_v3_add(hand, kly_v3_scale(back, tp->distance)), tp->radius,
                            tp->layers);
            want = tp->distance * f3;
        }
    }
    float now = tp->distance_now < 0 || c->snap ? want : tp->distance_now;
    float d = want - now;
    now += damp(c, d, d < 0 ? tp->damping_into : tp->damping_out);
    if (now > want && d < 0 && tp->damping_into <= 0) now = want;
    tp->distance_now = now;
    c->pos = kly_v3_add(hand, kly_v3_scale(back, now));
    tp->root = kly_v3_sub(root, c->pos);
    c->rot = rf;
    c->body_rot = true;
}

static void body_dolly(KlyCameraSystem *s, Ctx *c, KlyCamDolly *d) {
    const KlySpline *sp = s->lib && d->path ? kly_anim_library_spline(s->lib, d->path) : NULL;
    if (!sp) return;
    if (d->auto_dolly && c->has_follow) {
        float target = clampf(kly_camera_spline_closest(sp, c->ft.pos) + d->auto_offset, 0, 1);
        d->position += damp(c, target - d->position, d->damping);
    }
    d->position = clampf(d->position, 0, 1);
    KlyVec3 pos, tan, up;
    kly_spline_eval(sp, d->position, &pos, &tan, &up);
    KlyQuat frame = kly_quat_look_rotation(tan, up);
    c->pos = kly_v3_add(pos, kly_quat_rotate(frame, d->offset));
    c->rot = frame;
    c->body_rot = true;
}

/* Tan-space rectangle helpers for composer / framing. */
static float clamp_rect(float v, float centre, float half) { return clampf(v, centre - half, centre + half); }

static void body_framing(KlyCameraSystem *s, Ctx *c, const KlyCamFraming *f, float aspect) {
    KLY_UNUSED(s);
    if (!c->has_follow) return;
    float th = kly_dtanf(c->fov * 0.5f * DEG);
    KlyVec3 lt = kly_quat_rotate(kly_quat_conj(c->rot), kly_v3_sub(c->ft.pos, c->pos));
    float depth = -lt.z;
    if (depth < 1e-3f || c->snap) {
        /* behind or first frame: place it exactly */
        KlyVec3 local = kly_v3((f->screen_x - 0.5f) * 2.0f * th * aspect * f->distance, (f->screen_y - 0.5f) * 2.0f * th * f->distance,
                               -f->distance);
        c->pos = kly_v3_sub(c->ft.pos, kly_quat_rotate(c->rot, local));
        return;
    }
    float ux = lt.x / depth, uy = lt.y / depth;                      /* tan of the target */
    float wx = (f->screen_x - 0.5f) * 2.0f * th * aspect, wy = (f->screen_y - 0.5f) * 2.0f * th; /* wanted */
    float dhx = f->dead_w * th * aspect, dhy = f->dead_h * th, shx = KLY_MAX(f->soft_w, f->dead_w) * th * aspect,
          shy = KLY_MAX(f->soft_h, f->dead_h) * th;
    /* outside the soft zone: hard to its edge first */
    float hx = ux - clamp_rect(ux, wx, shx), hy = uy - clamp_rect(uy, wy, shy);
    float rx = (ux - hx) - clamp_rect(ux - hx, wx, dhx), ry = (uy - hy) - clamp_rect(uy - hy, wy, dhy);
    KlyVec3 move = kly_v3((hx + damp(c, rx, f->damping.x)) * depth, (hy + damp(c, ry, f->damping.y)) * depth,
                          -damp(c, depth - f->distance, f->damping.z));
    c->pos = kly_v3_add(c->pos, kly_quat_rotate(c->rot, move));
}

static void aim_composer(KlyCameraSystem *s, Ctx *c, const KlyCamComposer *k, KlyVec3 target, float aspect) {
    KLY_UNUSED(s);
    KlyVec3 d = kly_quat_rotate(kly_quat_conj(c->rot), kly_v3_sub(target, c->pos));
    if (!(d.z < -1e-4f) || c->snap) {
        /* behind the camera (or first frame): look straight at the wanted point */
        c->rot = look_at(c->pos, target, c->rot);
        if (!c->snap) return;
        d = kly_quat_rotate(kly_quat_conj(c->rot), kly_v3_sub(target, c->pos));
    }
    float th = kly_dtanf(c->fov * 0.5f * DEG), a = aspect;
    /* angles of the target and of the zones (horizontal about up, vertical about right) */
    float ax = kly_datanf(d.x / -d.z), ay = kly_datanf(d.y / sqrtf(d.x * d.x + d.z * d.z));
    float wx = kly_datanf((k->screen_x - 0.5f) * 2.0f * th * a), wy = kly_datanf((k->screen_y - 0.5f) * 2.0f * th);
    float dx = kly_datanf(k->dead_w * th * a), dy = kly_datanf(k->dead_h * th);
    float sx = kly_datanf(KLY_MAX(k->soft_w, k->dead_w) * th * a), sy = kly_datanf(KLY_MAX(k->soft_h, k->dead_h) * th);
    float hx = ax - clampf(ax, wx - sx, wx + sx), hy = ay - clampf(ay, wy - sy, wy + sy);
    float bx = ax - hx, by = ay - hy;
    float rx = bx - clampf(bx, wx - dx, wx + dx), ry = by - clampf(by, wy - dy, wy + dy);
    float yaw = hx + (c->snap ? rx : damp(c, rx, k->damping_h));
    float pitch = hy + (c->snap ? ry : damp(c, ry, k->damping_v));
    if (c->snap) yaw = ax - wx, pitch = ay - wy;
    if (yaw == 0.0f && pitch == 0.0f) return;
    /* turn about the world up (keeps the horizon) and the local right */
    KlyQuat qy = yaw_quat(-yaw), qp = kly_quat_axis_angle(kly_v3(1, 0, 0), pitch);
    c->rot = kly_quat_norm(kly_quat_mul(kly_quat_mul(qy, c->rot), qp));
}

static bool group_sphere(const KlyCameraSystem *s, KlyEntity cam, KlyEntity group, KlyVec3 *centre, float *radius,
                         KlyVec3 *bmin, KlyVec3 *bmax) {
    const KlyCamTargetGroup *g = kly_get(s->ecs, group, KlyCamTargetGroup);
    if (!g || !g->members.len) return false;
    KlyVec3 sum = kly_v3(0, 0, 0);
    float ws = 0;
    KlyVec3 pts[64];
    float rad[64];
    uint32_t n = 0;
    kly_vec_foreach(const KlyCamGroupMember, m, &g->members) {
        KlyEntity me = by_guid(s, m->guid);
        KlyTransform t;
        if (!me || !locate(s, me, cam, &t) || n >= 64) continue;
        float w = m->weight > 0 ? m->weight : 0;
        sum = kly_v3_add(sum, kly_v3_scale(t.pos, w));
        ws += w;
        pts[n] = t.pos, rad[n] = m->radius > 0 ? m->radius : 0;
        n++;
    }
    if (!n) return false;
    if (ws <= 0) {
        for (uint32_t i = 0; i < n; i++) sum = kly_v3_add(sum, pts[i]);
        ws = (float)n;
    }
    *centre = kly_v3_scale(sum, 1.0f / ws);
    float r = 0;
    *bmin = kly_v3(1e30f, 1e30f, 1e30f), *bmax = kly_v3(-1e30f, -1e30f, -1e30f);
    for (uint32_t i = 0; i < n; i++) {
        r = KLY_MAX(r, kly_v3_dist(pts[i], *centre) + rad[i]);
        KlyVec3 e = kly_v3(rad[i], rad[i], rad[i]);
        *bmin = kly_v3_min(*bmin, kly_v3_sub(pts[i], e));
        *bmax = kly_v3_max(*bmax, kly_v3_add(pts[i], e));
    }
    *radius = r;
    return true;
}

/* The framing transposer's rotation option (before it places the camera). */
static void framing_rotation(Ctx *c, const KlyCamFraming *f) {
    if (f->rotation == KLY_CAM_FRAMING_KEEP || (f->rotation == KLY_CAM_FRAMING_TARGET_YAW && !c->has_follow)) return;
    float yaw = f->yaw * DEG;
    if (f->rotation == KLY_CAM_FRAMING_TARGET_YAW) yaw += yaw_of(c->ft.rot);
    KlyQuat want = kly_quat_norm(kly_quat_mul(yaw_quat(yaw), kly_quat_axis_angle(kly_v3(1, 0, 0), clampf(f->pitch, -89, 89) * DEG)));
    if (c->snap || !(f->rotation_damping > 1e-4f)) {
        c->rot = want;
    } else {
        float k = 1.0f - kly_dexpf(LOG_RESIDUAL * c->dt / f->rotation_damping);
        c->rot = kly_quat_norm(kly_quat_slerp(c->rot, want, k));
    }
    c->body_rot = true;
}

static float noise_axis(const KlyCamNoise *n, uint32_t axis, float amp, float freq) {
    if (amp == 0.0f) return 0.0f;
    return amp * n->amplitude_gain * kly_camera_noise(n->seed, axis, n->time * freq * n->frequency_gain + (float)axis * 17.0f);
}

static float envelope(const KlyCamImpulseSource *src) {
    float t = src->time, dur = src->duration;
    if (!(t >= 0) || t >= dur) return 0.0f;
    float e = 1.0f;
    if (src->attack > 0 && t < src->attack) e = smooth(t / src->attack);
    if (src->decay > 0 && t > dur - src->decay) e = KLY_MIN(e, smooth(clampf((dur - t) / src->decay, 0, 1)));
    return e;
}

static void update_sources(KlyCameraSystem *s, float dt) {
    collect_sorted(s, s->q_source, &s->sources);
    kly_vec_foreach(KlyEntity, ep, &s->sources) {
        KlyCamImpulseSource *src = kly_get_mut(s->ecs, *ep, KlyCamImpulseSource);
        if (src->fire != src->fired) {
            src->fired = src->fire;
            src->time = 0;
            src->active = src->duration > 0;
        } else if (src->active) {
            src->time += dt;
            if (src->time >= src->duration) src->active = false;
        }
    }
}

static KlyVec3 impulse_at(const KlyCameraSystem *s, KlyEntity cam, KlyVec3 pos, uint32_t channel) {
    KlyVec3 sum = kly_v3(0, 0, 0);
    kly_vec_foreach(const KlyEntity, ep, &s->sources) {
        const KlyCamImpulseSource *src = kly_get(s->ecs, *ep, KlyCamImpulseSource);
        if (!src->active || !((src->channel ? src->channel : 1) & channel)) continue;
        KlyTransform t;
        if (!locate(s, *ep, cam, &t)) continue;
        float d = kly_v3_dist(t.pos, pos);
        float fall = d <= src->radius ? 1.0f : src->dissipation > 0 ? clampf(1.0f - (d - src->radius) / src->dissipation, 0, 1) : 0.0f;
        if (fall <= 0) continue;
        float sig = envelope(src) * (src->frequency > 0 ? kly_dsinf(2.0f * KLY_PI * src->frequency * src->time) : 1.0f);
        KlyVec3 v = s->env.frame_xf && *ep != cam ? kly_quat_rotate(kly_quat_mul(t.rot, kly_quat_conj(kly_get(s->ecs, *ep, KlyTransform)->rot)), src->velocity)
                                                  : src->velocity;
        sum = kly_v3_add(sum, kly_v3_scale(v, sig * fall));
    }
    return sum;
}

/* ---- deoccluder ---- */

/* Whether a cast hit blocks the deoccluder: not an entity carrying its
 * ignore tag, itself or an ancestor (ChildOf: a prefab tagged at its root,
 * its colliders on children). Bodies keep their entity in user_data; one
 * that is no live entity (terrain, tile colliders) always blocks. */
static bool deo_blocks(const KlyCameraSystem *s, KlyId tag, uint64_t user) {
    if (!tag || !user) return true;
    KlyEntity e = (KlyEntity)user;
    for (uint32_t depth = 0; depth < 64 && e && kly_entity_alive(s->ecs, e); depth++) {
        if (kly_has_id(s->ecs, e, tag)) return false;
        e = kly_target(s->ecs, e, KLY_ID(ChildOf), 0);
    }
    return true;
}

/* Fraction of the segment target -> p free of obstacles for the
 * deoccluder (1 = clear): only the part from min_target_distance out to
 * distance_limit is tested, on its layers minus ignore_layers, skipping
 * entities with its ignore tag and hits the sphere overlaps at the start. */
static float clear_to(KlyCameraSystem *s, const Ctx *c, KlyEntity ignore, KlyVec3 tgt, KlyVec3 p, const KlyCamDeoccluder *d) {
    if (!s->env.physics) return 1.0f;
    KlyVec3 off;
    KlyPhysicsWorld *w = s->env.physics(s->env.user, c->e, &off);
    if (!w) return 1.0f;
    KlyVec3 dir = kly_v3_sub(p, tgt);
    float len = kly_v3_len(dir);
    if (len < 1e-5f) return 1.0f;
    dir = kly_v3_scale(dir, 1.0f / len);
    float s0 = clampf(d->min_target_distance, 0, len), s1 = d->distance_limit > 0 ? KLY_MIN(d->distance_limit, len) : len;
    if (!(s1 > s0 + 1e-5f)) return 1.0f;
    uint32_t mask = d->layers ? d->layers
                              : KLY_LAYER_BIT(KLY_LAYER_STATIC) | KLY_LAYER_BIT(KLY_LAYER_DYNAMIC) | KLY_LAYER_BIT(KLY_LAYER_KINEMATIC);
    mask &= ~d->ignore_layers;
    if (!mask) return 1.0f;
    KlyQueryFilter f = { .layer_mask = mask };
    if (s->env.body && ignore) f.ignore_body = s->env.body(s->env.user, ignore);
    KlyId tag = d->ignore_tag && d->ignore_tag[0] ? kly_component_lookup(s->ecs, d->ignore_tag) : 0;
    KlyVec3 a = kly_v3_add(kly_v3_add(tgt, kly_v3_scale(dir, s0)), off);
    KlyVec3 seg = kly_v3_scale(dir, s1 - s0);
    float fs = 1.0f;
    KlyShape *sh = d->radius > 0 ? sphere(s, w, d->radius) : NULL;
    /* hits nearest first; when every one of a batch is ignored (dense
     * foliage) and there are more, all of them again: no blocker behind
     * the ignored ones is missed */
    enum { FIRST = 16 };
    if (sh) {
        KlyShapeCastHit local[FIRST], *hits = local;
        uint32_t cap = FIRST, n = kly_physics_shape_cast(w, sh, a, kly_quat_identity(), seg, &f, hits, cap);
        for (uint32_t i = 0;; i++) {
            if (i == cap && n > cap) {
                hits = KLY_NEW_ARRAY(KlyShapeCastHit, n);
                cap = n;
                n = kly_physics_shape_cast(w, sh, a, kly_quat_identity(), seg, &f, hits, cap);
            }
            if (i >= n || i >= cap) break;
            if (hits[i].fraction <= 0.0f && hits[i].penetration > 0.0f) continue; /* overlapping at the start */
            if (!deo_blocks(s, tag, hits[i].user_data)) continue;
            fs = clampf(hits[i].fraction, 0, 1);
            break;
        }
        if (hits != local) kly_free(hits);
    } else {
        KlyRayHit local[FIRST], *hits = local;
        uint32_t cap = FIRST, n = kly_physics_raycast_all(w, a, seg, &f, hits, cap);
        for (uint32_t i = 0;; i++) {
            if (i == cap && n > cap) {
                hits = KLY_NEW_ARRAY(KlyRayHit, n);
                cap = n;
                n = kly_physics_raycast_all(w, a, seg, &f, hits, cap);
            }
            if (i >= n || i >= cap) break;
            if (!deo_blocks(s, tag, hits[i].user_data)) continue;
            fs = clampf(hits[i].fraction - d->radius / (s1 - s0), 0, 1);
            break;
        }
        if (hits != local) kly_free(hits);
    }
    return fs >= 1.0f ? 1.0f : (s0 + fs * (s1 - s0)) / len;
}

static void deocclude(KlyCameraSystem *s, Ctx *c, KlyCamDeoccluder *d) {
    bool look = c->has_look;
    if (!look && !c->has_follow) return;
    KlyEntity te = look ? c->look : c->follow;
    KlyVec3 tgt = look ? c->lt.pos : c->ft.pos;
    KlyVec3 cam = c->pos, off = kly_v3_sub(cam, tgt);
    float dist = kly_v3_len(off);
    KlyVec3 want = cam;
    d->occluded = false;
    d->blocked = false;
    float f = dist > 1e-4f ? clear_to(s, c, te, tgt, cam, d) : 1.0f;
    d->blocked = f < 1.0f;
    /* the line of sight must stay blocked for min_occlusion_time first */
    d->blocked_time = d->blocked ? (c->snap ? KLY_MAX(d->blocked_time, 0.0f) : d->blocked_time + c->dt) : 0.0f;
    bool react = d->blocked && d->blocked_time + 1e-6f >= d->min_occlusion_time;
    if (react && !d->detect_only) {
        {
            d->occluded = true;
            float mind = KLY_MIN(KLY_MAX(d->min_distance, 0.0f), dist);
            want = kly_v3_add(tgt, kly_v3_scale(off, KLY_MAX(f * dist, mind) / dist));
            if (d->strategy != KLY_CAM_DEOCCLUDE_PULL_FORWARD) {
                /* around the obstacle: yaw steps each way (then pitch up), nearest first */
                bool found = false;
                uint32_t n = KLY_MIN(d->attempts, 32u);
                float step = (d->angle_step > 0 ? d->angle_step : 15.0f) * DEG;
                for (uint32_t k = 1; k <= n && !found; k++)
                    for (int side = 0; side < 2 && !found; side++) {
                        KlyQuat q = kly_quat_axis_angle(kly_v3(0, 1, 0), (side ? -1.0f : 1.0f) * step * (float)k);
                        KlyVec3 p = kly_v3_add(tgt, kly_quat_rotate(q, off));
                        if (clear_to(s, c, te, tgt, p, d) >= 1.0f) want = p, found = true;
                    }
                if (!found && d->strategy == KLY_CAM_DEOCCLUDE_PRESERVE_DISTANCE) {
                    KlyVec3 h = kly_v3(off.x, 0, off.z);
                    KlyVec3 right = kly_v3_len2(h) > 1e-8f ? kly_v3_norm(kly_v3_cross(kly_v3(0, 1, 0), h)) : kly_v3(1, 0, 0);
                    for (uint32_t k = 1; k <= n && !found; k++) {
                        KlyQuat q = kly_quat_axis_angle(right, -step * (float)k);
                        KlyVec3 p = kly_v3_add(tgt, kly_quat_rotate(q, off));
                        if (p.y >= cam.y && clear_to(s, c, te, tgt, p, d) >= 1.0f) want = p, found = true;
                    }
                }
            }
        }
    } else if (react) {
        d->occluded = true; /* detect only: reported, not avoided */
    }
    /* smoothing: hold the nearest position taken for smoothing_time before relaxing */
    if (d->smoothing_time > 0) {
        KlyVec3 wo = kly_v3_sub(want, tgt);
        bool moved_in = kly_v3_len2(kly_v3_sub(want, cam)) > 1e-10f;
        if (moved_in && (!d->holding || kly_v3_len2(wo) <= kly_v3_len2(d->held) + 1e-8f)) {
            d->held = wo, d->holding = true, d->hold_time = 0;
        } else if (d->holding) {
            d->hold_time += c->snap ? 0.0f : c->dt;
            if (d->hold_time < d->smoothing_time && kly_v3_len2(d->held) < kly_v3_len2(off)) want = kly_v3_add(tgt, d->held);
            else d->holding = false, d->hold_time = 0;
        }
    } else {
        d->holding = false;
    }
    /* the correction eases in and out, kept out of the damped state */
    KlyVec3 need = kly_v3_sub(want, cam), now = c->snap ? need : d->correction;
    KlyVec3 delta = kly_v3_sub(need, now);
    float t = kly_v3_len2(need) > kly_v3_len2(now) ? d->damping_into : d->damping_out;
    now = kly_v3_add(now, kly_v3(damp(c, delta.x, t), damp(c, delta.y, t), damp(c, delta.z, t)));
    d->correction = now;
    KlyVec3 np = kly_v3_add(cam, now);
    /* turn so the target stays where it was on screen */
    KlyVec3 a = kly_v3_sub(tgt, cam), b = kly_v3_sub(tgt, np);
    d->turn = kly_v3_len2(now) > 1e-12f && kly_v3_len2(a) > 1e-10f && kly_v3_len2(b) > 1e-10f ? kly_quat_from_to(a, b)
                                                                                              : kly_quat_identity();
    c->pos = np;
    c->rot = kly_quat_norm(kly_quat_mul(d->turn, c->rot));
}

static void confine(KlyCameraSystem *s, Ctx *c, const KlyCamConfiner *k) {
    KlyVec3 p = c->pos, q;
    if (k->shape == KLY_CAM_CONFINE_VOLUME) {
        KlyEntity ve = by_guid(s, k->volume);
        KlyTransform vt;
        if (!ve || !locate(s, ve, c->e, &vt)) return;
        KlyVec3 l = kly_quat_rotate(kly_quat_conj(vt.rot), kly_v3_sub(p, vt.pos));
        KlyVec3 he = kly_v3_mul(k->half_extents, vt.scale);
        l = kly_v3(clampf(l.x, -fabsf(he.x), fabsf(he.x)), clampf(l.y, -fabsf(he.y), fabsf(he.y)), clampf(l.z, -fabsf(he.z), fabsf(he.z)));
        q = kly_v3_add(vt.pos, kly_quat_rotate(vt.rot, l));
    } else {
        KlyVec3 lo = kly_v3_min(k->min, k->max), hi = kly_v3_max(k->min, k->max);
        q = kly_v3(clampf(p.x, lo.x, hi.x), clampf(p.y, lo.y, hi.y), clampf(p.z, lo.z, hi.z));
    }
    KlyVec3 d = kly_v3_sub(q, p);
    c->pos = kly_v3_add(p, kly_v3(damp(c, d.x, k->damping), damp(c, d.y, k->damping), damp(c, d.z, k->damping)));
}

static void update_vcam(KlyCameraSystem *s, KlyEntity e, float dt) {
    KlyEcs *ecs = s->ecs;
    KlyVirtualCamera *vc = kly_get_mut(ecs, e, KlyVirtualCamera);
    KlyTransform *tr = kly_ensure(ecs, e, KlyTransform);
    Ctx c = { .e = e, .dt = dt, .snap = !vc->warm, .fov = vc->fov_deg > 0 ? vc->fov_deg : 60.0f };
    /* raw = the transform without last tick's shake */
    KlyQuat rot = kly_quat_norm(tr->rot);
    KlyCamDeoccluder *deo = kly_get_mut(ecs, e, KlyCamDeoccluder);
    if (vc->warm) {
        KlyQuat sr = kly_quat_norm(vc->shake_rot);
        c.rot = kly_quat_norm(kly_quat_mul(rot, kly_quat_conj(sr)));
        c.pos = kly_v3_sub(tr->pos, kly_quat_rotate(c.rot, vc->shake_pos));
        if (deo) { /* last tick's deocclusion isn't part of the raw state either */
            c.pos = kly_v3_sub(c.pos, deo->correction);
            c.rot = kly_quat_norm(kly_quat_mul(kly_quat_conj(kly_quat_norm(deo->turn)), c.rot));
        }
    } else {
        c.rot = rot;
        c.pos = tr->pos;
    }
    c.follow = by_guid(s, vc->follow);
    if (c.follow && kly_get(ecs, c.follow, KlyTransform)) {
        c.has_follow = locate(s, c.follow, e, &c.ft);
        KlyPortalXf pxf;
        if (!c.has_follow && vc->relocate_blend && s->env.relocate && s->env.pair_xf &&
            s->env.pair_xf(s->env.user, e, c.follow, &pxf)) {
            /* paired worlds: the same place in the target's world, no cut */
            KlyTransform local = { kly_portal_xf_point(pxf, tr->pos), kly_quat_norm(kly_quat_mul(pxf.rot, tr->rot)), tr->scale };
            if (s->env.relocate(s->env.user, e, c.follow, local)) {
                relocate_state(s, e, pxf);
                tr = kly_get_mut(ecs, e, KlyTransform);
                vc = kly_get_mut(ecs, e, KlyVirtualCamera);
                deo = kly_get_mut(ecs, e, KlyCamDeoccluder);
                c.pos = kly_portal_xf_point(pxf, c.pos);
                c.rot = kly_quat_norm(kly_quat_mul(pxf.rot, c.rot));
                c.has_follow = locate(s, c.follow, e, &c.ft);
            }
        }
        if (!c.has_follow && s->env.relocate) {
            /* unrelated frames (a world shift): a cut next to the target */
            KlyTransform local = *kly_get(ecs, c.follow, KlyTransform);
            local.pos = kly_v3_add(local.pos, vc->target_offset);
            local.rot = c.rot;
            local.scale = tr->scale;
            if (s->env.relocate(s->env.user, e, c.follow, local)) {
                tr = kly_get_mut(ecs, e, KlyTransform);
                vc = kly_get_mut(ecs, e, KlyVirtualCamera);
                deo = kly_get_mut(ecs, e, KlyCamDeoccluder);
                c.pos = tr->pos, c.rot = kly_quat_norm(tr->rot);
                c.snap = true;
                c.has_follow = locate(s, c.follow, e, &c.ft);
            }
        }
    }
    c.look = by_guid(s, vc->look_at);
    if (c.look) c.has_look = locate(s, c.look, e, &c.lt);
    float aspect = vc->aspect > 0 ? vc->aspect : 16.0f / 9.0f;
    /* body */
    KlyCamDolly *dolly = kly_get_mut(ecs, e, KlyCamDolly);
    KlyCamThirdPerson *tp = dolly ? NULL : kly_get_mut(ecs, e, KlyCamThirdPerson);
    KlyCamOrbital *orb = dolly || tp ? NULL : kly_get_mut(ecs, e, KlyCamOrbital);
    const KlyCamFraming *fr = dolly || tp || orb ? NULL : kly_get(ecs, e, KlyCamFraming);
    const KlyCamFollow *fo = dolly || tp || orb || fr ? NULL : kly_get(ecs, e, KlyCamFollow);
    if (dolly) body_dolly(s, &c, dolly);
    else if (tp) body_third_person(s, &c, tp);
    else if (orb) body_orbital(s, &c, orb);
    else if (fr) {
        framing_rotation(&c, fr);
        body_framing(s, &c, fr, aspect);
    }
    else if (fo) body_follow(s, &c, fo);
    const KlyCamConfiner *conf = kly_get(ecs, e, KlyCamConfiner);
    if (conf) confine(s, &c, conf);
    /* aim */
    KlyCamGroupFraming *gf = kly_get_mut(ecs, e, KlyCamGroupFraming);
    const KlyCamComposer *comp = kly_get(ecs, e, KlyCamComposer);
    KlyVec3 centre, bmin, bmax;
    float radius;
    if (gf && c.look && group_sphere(s, e, c.look, &centre, &radius, &bmin, &bmax)) {
        bool box = gf->fit == KLY_CAM_FIT_BOX;
        if (box) centre = kly_v3_scale(kly_v3_add(bmin, bmax), 0.5f);
        if (comp) aim_composer(s, &c, comp, centre, aspect);
        else c.rot = look_at(c.pos, centre, c.rot);
        float dist = kly_v3_dist(centre, c.pos);
        float size = clampf(gf->size, 0.01f, 1.0f);
        if (box) {
            /* the box's corners in view space (centred on the view axis): the
             * distance (dolly) or tangent (zoom) that fits both screen axes */
            float th = kly_dtanf(c.fov * 0.5f * DEG), need_d = 0.0f, need_t = 0.0f;
            for (int k = 0; k < 8; k++) {
                KlyVec3 p = kly_v3((k & 1) ? bmax.x : bmin.x, (k & 2) ? bmax.y : bmin.y, (k & 4) ? bmax.z : bmin.z);
                KlyVec3 v = kly_quat_rotate(kly_quat_conj(c.rot), kly_v3_sub(p, centre)); /* relative to the centre */
                float depth = dist - v.z;                                           /* in front of the camera */
                float ex = fabsf(v.x) / aspect, ey = fabsf(v.y);
                need_d = KLY_MAX(need_d, v.z + KLY_MAX(ex, ey) / (size * th));
                if (depth > 1e-4f) need_t = KLY_MAX(need_t, KLY_MAX(ex, ey) / (depth * size));
            }
            if (gf->mode == KLY_CAM_GROUP_DOLLY) radius = need_d * size * th;
            else radius = need_t * dist * size;
        }
        if (gf->mode == KLY_CAM_GROUP_DOLLY) {
            float want = radius / (size * kly_dtanf(c.fov * 0.5f * DEG));
            want = clampf(want, gf->min_distance, gf->max_distance > 0 ? gf->max_distance : 1e6f);
            float move = damp(&c, dist - want, gf->damping);
            c.pos = kly_v3_add(c.pos, kly_v3_scale(fwd_of(c.rot), move));
        } else {
            float want = dist > 1e-4f ? 2.0f * kly_datanf(radius / (dist * size)) / DEG : c.fov;
            want = clampf(want, KLY_MAX(gf->min_fov, 1.0f), KLY_MIN(gf->max_fov > 0 ? gf->max_fov : 179.0f, 179.0f));
            float now = gf->fov_now > 0 && !c.snap ? gf->fov_now : want;
            now += damp(&c, want - now, gf->damping);
            gf->fov_now = now;
            c.fov = now;
        }
    } else if (comp && c.has_look) {
        aim_composer(s, &c, comp, c.lt.pos, aspect);
    } else if (kly_has(ecs, e, KlyCamHardLookAt) && c.has_look) {
        c.rot = look_at(c.pos, c.lt.pos, c.rot);
    } else if (!c.body_rot && c.has_look) {
        c.rot = look_at(c.pos, c.lt.pos, c.rot);
    }
    if (deo) deocclude(s, &c, deo);
    KlyQuat raw_rot = c.rot;
    /* shake: noise and impulses, in camera-local axes */
    KlyVec3 sp = kly_v3(0, 0, 0);
    KlyQuat sr = kly_quat_identity();
    KlyCamNoise *nz = kly_get_mut(ecs, e, KlyCamNoise);
    if (nz) {
        nz->time += dt;
        sp = kly_v3(noise_axis(nz, 0, nz->pos_amplitude.x, nz->pos_frequency.x), noise_axis(nz, 1, nz->pos_amplitude.y, nz->pos_frequency.y),
                    noise_axis(nz, 2, nz->pos_amplitude.z, nz->pos_frequency.z));
        float pitch = noise_axis(nz, 3, nz->rot_amplitude.x, nz->rot_frequency.x) * DEG;
        float yaw = noise_axis(nz, 4, nz->rot_amplitude.y, nz->rot_frequency.y) * DEG;
        float roll = noise_axis(nz, 5, nz->rot_amplitude.z, nz->rot_frequency.z) * DEG;
        sr = kly_quat_mul(kly_quat_axis_angle(kly_v3(0, 1, 0), yaw),
                          kly_quat_mul(kly_quat_axis_angle(kly_v3(1, 0, 0), pitch), kly_quat_axis_angle(kly_v3(0, 0, 1), roll)));
    }
    const KlyCamImpulseListener *il = kly_get(ecs, e, KlyCamImpulseListener);
    if (il) {
        KlyVec3 w = impulse_at(s, e, c.pos, il->channel ? il->channel : 1);
        float g = il->gain != 0 ? il->gain : 1.0f;
        KlyVec3 l = kly_v3_scale(kly_quat_rotate(kly_quat_conj(raw_rot), w), g);
        sp = kly_v3_add(sp, l);
        if (il->rotation_gain != 0) {
            KlyQuat q = kly_quat_mul(kly_quat_axis_angle(kly_v3(0, 1, 0), -l.x * il->rotation_gain * DEG),
                                     kly_quat_axis_angle(kly_v3(1, 0, 0), l.y * il->rotation_gain * DEG));
            sr = kly_quat_mul(sr, q);
        }
    }
    /* final = raw, then dutch roll and shake in local axes; both are kept
     * out of the raw state the behaviours damp next tick */
    KlyQuat post = sr;
    if (vc->dutch_deg != 0) post = kly_quat_mul(kly_quat_axis_angle(kly_v3(0, 0, 1), vc->dutch_deg * DEG), sr);
    post = kly_quat_norm(post);
    tr->pos = kly_v3_add(c.pos, kly_quat_rotate(raw_rot, sp));
    tr->rot = kly_quat_norm(kly_quat_mul(raw_rot, post));
    vc->shake_pos = sp;
    vc->shake_rot = post;
    if (c.has_follow) vc->target_offset = kly_v3_sub(c.pos, c.ft.pos);
    vc->warm = true;
    CamOut *o = out_of(s, e, true);
    o->state = (KlyCameraState){ tr->pos, tr->rot, c.fov, vc->near_m > 0 ? vc->near_m : 0.1f, vc->far_m > 0 ? vc->far_m : 4000.0f };
    o->valid = true;
}

/* Rotates a camera entity's angle state (yaw, heading, offsets, snapshots)
 * after it was moved by xf. */
static void relocate_state(KlyCameraSystem *s, KlyEntity e, KlyPortalXf xf) {
    KlyEcs *ecs = s->ecs;
    float yaw = yaw_of(xf.rot) / DEG;
    KlyCamThirdPerson *tp = kly_get_mut(ecs, e, KlyCamThirdPerson);
    if (tp) {
        tp->yaw = fmodf(tp->yaw + yaw, 360.0f);
        tp->root = kly_quat_rotate(xf.rot, tp->root);
    }
    KlyCamOrbital *orb = kly_get_mut(ecs, e, KlyCamOrbital);
    if (orb) orb->heading = fmodf(orb->heading + yaw, 360.0f);
    KlyCamFraming *fr = kly_get_mut(ecs, e, KlyCamFraming);
    if (fr && fr->rotation == KLY_CAM_FRAMING_FIXED) fr->yaw = fmodf(fr->yaw + yaw, 360.0f);
    KlyCamDeoccluder *deo = kly_get_mut(ecs, e, KlyCamDeoccluder);
    if (deo) {
        deo->correction = kly_quat_rotate(xf.rot, deo->correction);
        deo->turn = kly_quat_norm(kly_quat_mul(kly_quat_mul(xf.rot, deo->turn), kly_quat_conj(xf.rot)));
    }
    KlyVirtualCamera *vc = kly_get_mut(ecs, e, KlyVirtualCamera);
    if (vc) vc->target_offset = kly_quat_rotate(xf.rot, vc->target_offset);
    KlyCameraBrain *b = kly_get_mut(ecs, e, KlyCameraBrain);
    if (b && b->from_snapshot) {
        b->snap_pos = kly_portal_xf_point(xf, b->snap_pos);
        b->snap_rot = kly_quat_norm(kly_quat_mul(xf.rot, b->snap_rot));
        b->snap_zone = zone_key(s, e);
    }
    BrainPresent *p = present_of(s, e, false);
    if (p) p->has_prev = false;
}

/* ---- state-driven cameras ---- */

static uint64_t sdc_pick(const KlyCameraSystem *s, const KlyStateDrivenCamera *sd) {
    KlyEntity ae = by_guid(s, sd->animator);
    const KlyAnimator *an = ae ? kly_get(s->ecs, ae, KlyAnimator) : NULL;
    const KlyAnimGraph *g = an && s->lib ? kly_anim_library_graph(s->lib, an->graph) : NULL;
    if (g && sd->layer < an->layers.len) {
        const KlyAnimLayerState *ls = &an->layers.data[sd->layer];
        uint32_t st = ls->transition >= 0 ? ls->next_state : ls->state;
        const char *name = st < g->states.len ? g->states.data[st].name : NULL;
        if (name)
            kly_vec_foreach(const KlyCamStateCam, sc, &sd->cameras) if (sc->state && strcmp(sc->state, name) == 0) return sc->camera;
    }
    return sd->default_camera;
}

static void update_sdc(KlyCameraSystem *s, KlyEntity e, float dt) {
    KlyStateDrivenCamera *sd = kly_get_mut(s->ecs, e, KlyStateDrivenCamera);
    KlyVirtualCamera *vc = kly_get_mut(s->ecs, e, KlyVirtualCamera);
    KlyTransform *tr = kly_ensure(s->ecs, e, KlyTransform);
    uint64_t want = sdc_pick(s, sd);
    if (want != sd->live) {
        /* this pair's blend rule, else the camera's own blend */
        const KlyCamBlendRule *r = sd->live ? find_rule(&sd->blends, sd->live, want) : NULL;
        sd->style_now = r ? r->style : sd->blend_style;
        sd->duration_now = r ? r->time : sd->blend_time;
        sd->curve_now = r ? r->curve : 0;
        sd->from = sd->live && sd->duration_now > 0 && sd->style_now != KLY_CAM_BLEND_CUT ? sd->live : 0;
        sd->live = want;
        sd->elapsed = 0;
    } else if (sd->from) {
        sd->elapsed += dt;
        if (sd->elapsed >= sd->duration_now) sd->from = 0;
    }
    KlyCameraState live, from;
    KlyEntity le = by_guid(s, sd->live), fe = by_guid(s, sd->from);
    if (!le || !state_in(s, le, e, &live)) return;
    KlyCameraState outp = live;
    if (fe && state_in(s, fe, e, &from)) {
        float t = sd->duration_now > 0 ? sd->elapsed / sd->duration_now : 1.0f;
        outp = blend_state(from, live, blend_value(s, sd->style_now, sd->curve_now, t));
    }
    tr->pos = outp.pos;
    tr->rot = outp.rot;
    vc->warm = true;
    vc->shake_pos = kly_v3(0, 0, 0);
    vc->shake_rot = kly_quat_identity();
    CamOut *o = out_of(s, e, true);
    o->state = outp;
    o->valid = true;
}

/* ---- brains ---- */

/* Look-at pivots of a brain's blend: the outgoing camera's target (the
 * incoming one's for snapshots and cameras without one) and the incoming's. */
/* A camera's look-at target in the brain's frame. */
static bool target_pos(const KlyCameraSystem *s, KlyEntity brain, uint64_t guid, KlyVec3 *out) {
    KlyEntity te = guid ? by_guid(s, guid) : KLY_ENTITY_NULL;
    KlyTransform t;
    if (!te || !locate(s, te, brain, &t)) return false;
    *out = t.pos;
    return true;
}

static KlyVec3 forward_point(const KlyCameraState *c, float d) {
    return kly_v3_add(c->pos, kly_quat_rotate(c->rot, kly_v3(0, 0, -d)));
}

/* Pivots of a spherical / cylindrical blend from `a` (the previous camera
 * or a snapshot) to `live`: each camera's look-at target, and for a
 * camera without one the brain's hint_pivot (see KlyCamHintPivot). */
static void blend_pivots(const KlyCameraSystem *s, KlyEntity brain, const KlyCameraBrain *b, KlyEntity live,
                         const KlyCameraState *sa, const KlyCameraState *sb, KlyVec3 *pa, KlyVec3 *pb) {
    const KlyVirtualCamera *lv = kly_get(s->ecs, live, KlyVirtualCamera);
    KlyEntity fe = b->from_snapshot ? KLY_ENTITY_NULL : by_guid(s, b->from);
    const KlyVirtualCamera *fv = fe ? kly_get(s->ecs, fe, KlyVirtualCamera) : NULL;
    bool hb = lv && target_pos(s, brain, lv->look_at, pb);
    bool ha = fv && target_pos(s, brain, fv->look_at, pa);
    float dist = b->hint_distance > 0 ? b->hint_distance : 10.0f;
    if (b->hint_pivot == KLY_CAM_PIVOT_PREVIOUS_TARGET && !(ha && hb)) {
        if (ha) *pb = *pa;
        else if (hb) *pa = *pb;
        else if (target_pos(s, brain, b->last_target, pa)) *pb = *pa, hb = ha = true;
        ha = hb = ha || hb;
    }
    if (!ha) *pa = forward_point(sa, dist);
    if (!hb) *pb = forward_point(sb, dist);
}

/* A blend whose position orbits the pivots (spherical, or cylindrical about
 * +Y) while the targets keep their screen positions. */
static KlyCameraState blend_around(KlyCameraState a, KlyCameraState b, float t, KlyVec3 pa, KlyVec3 pb, bool cylindrical) {
    KlyCameraState r = blend_state(a, b, t);
    KlyVec3 pivot = kly_v3_lerp(pa, pb, t);
    KlyVec3 da = kly_v3_sub(a.pos, pa), db = kly_v3_sub(b.pos, pb);
    if (cylindrical) {
        float ya = da.y, yb = db.y;
        da.y = db.y = 0;
        float ra = kly_v3_len(da), rb = kly_v3_len(db);
        if (ra < 1e-5f || rb < 1e-5f) return r;
        KlyVec3 dir = kly_quat_rotate(kly_quat_slerp(kly_quat_identity(), kly_quat_from_to(da, db), t), kly_v3_scale(da, 1.0f / ra));
        r.pos = kly_v3_add(pivot, kly_v3_add(kly_v3_scale(dir, ra + (rb - ra) * t), kly_v3(0, ya + (yb - ya) * t, 0)));
    } else {
        float ra = kly_v3_len(da), rb = kly_v3_len(db);
        if (ra < 1e-5f || rb < 1e-5f) return r;
        KlyVec3 dir = kly_quat_rotate(kly_quat_slerp(kly_quat_identity(), kly_quat_from_to(da, db), t), kly_v3_scale(da, 1.0f / ra));
        r.pos = kly_v3_add(pivot, kly_v3_scale(dir, ra + (rb - ra) * t));
    }
    /* the pivot where the blended screen direction says */
    KlyVec3 la = kly_v3_norm(kly_quat_rotate(kly_quat_conj(a.rot), kly_v3_sub(pa, a.pos)));
    KlyVec3 lb = kly_v3_norm(kly_quat_rotate(kly_quat_conj(b.rot), kly_v3_sub(pb, b.pos)));
    KlyVec3 l = kly_v3_lerp(la, lb, t), want = kly_v3_sub(pivot, r.pos);
    if (kly_v3_len2(l) > 1e-10f && kly_v3_len2(want) > 1e-10f)
        r.rot = kly_quat_norm(kly_quat_mul(kly_quat_from_to(kly_quat_rotate(r.rot, l), want), r.rot));
    return r;
}

static const KlyCamBlendRule *find_rule(const void *rules, uint64_t from, uint64_t to) {
    const KlyVec(KlyCamBlendRule) *rv = rules;
    const KlyCamBlendRule *pass[4] = { NULL, NULL, NULL, NULL };
    kly_vec_foreach(const KlyCamBlendRule, r, rv) {
        int k = r->from == from && r->to == to ? 0 : r->from == 0 && r->to == to ? 1 : r->from == from && r->to == 0 ? 2
              : r->from == 0 && r->to == 0                                                                         ? 3
                                                                                                                    : -1;
        if (k >= 0 && !pass[k]) pass[k] = r;
    }
    for (int k = 0; k < 4; k++)
        if (pass[k]) return pass[k];
    return NULL;
}

static uint64_t zone_key(const KlyCameraSystem *s, KlyEntity e) {
    KlyEntity z = kly_target(s->ecs, e, (KlyId)InZone__kly_type, 0);
    return z ? guid_of(s, z) : 0;
}

static BrainPresent *present_of(KlyCameraSystem *s, KlyEntity e, bool create) {
    kly_vec_foreach(BrainPresent, p, &s->presents) if (p->e == e) return p;
    if (!create) return NULL;
    kly_vec_push(&s->presents, ((BrainPresent){ .e = e }));
    return &kly_vec_last(&s->presents);
}

static void update_brain(KlyCameraSystem *s, KlyEntity e, float dt) {
    KlyEcs *ecs = s->ecs;
    KlyCameraBrain *b = kly_get_mut(ecs, e, KlyCameraBrain);
    uint32_t channel = b->channel ? b->channel : 1;
    /* the live camera: priority, then recency, then GUID */
    KlyEntity best = KLY_ENTITY_NULL;
    const KlyVirtualCamera *bv = NULL;
    uint64_t best_guid = 0;
    kly_vec_foreach(KlyEntity, cp, &s->vcams) {
        if (*cp == e) continue;
        const KlyVirtualCamera *v = kly_get(ecs, *cp, KlyVirtualCamera);
        uint64_t g = guid_of(s, *cp);
        if (!v->enabled || !((v->channel ? v->channel : 1) & channel) || kly_map_has(&s->managed, g)) continue;
        if (bv && (v->priority < bv->priority ||
                   (v->priority == bv->priority && (v->activated < bv->activated || (v->activated == bv->activated && g > best_guid)))))
            continue;
        best = *cp, bv = v, best_guid = g;
    }
    KlyTransform *tr = kly_ensure(ecs, e, KlyTransform);
    uint64_t zk = zone_key(s, e);
    if (best_guid != b->live) {
        if (!b->live || !best) {
            b->from = 0, b->from_snapshot = false, b->elapsed = b->duration = 0;
            if (b->live || best) b->cuts++;
        } else {
            const KlyCamBlendRule *r = find_rule(&b->blends, b->live, best_guid);
            b->hint = r ? r->hint : b->default_hint;
            uint32_t style = r ? r->style : b->default_style;
            float time = r ? r->time : b->default_time;
            uint64_t curve = r ? r->curve : b->default_curve;
            if (style == KLY_CAM_BLEND_CUT || !(time > 0)) {
                b->from = 0, b->from_snapshot = false, b->elapsed = b->duration = 0;
                b->cuts++;
            } else {
                bool blending = (b->from || b->from_snapshot) && b->elapsed < b->duration;
                if (blending) { /* continue from a frozen snapshot of the blended view */
                    b->from_snapshot = true;
                    b->from = 0;
                    b->snap_pos = tr->pos;
                    b->snap_rot = tr->rot;
                    b->snap_zone = zk;
                    const CamOut *o = out_of_c(s, e);
                    b->snap_fov = o && o->valid ? o->state.fov_deg : 60.0f;
                } else {
                    b->from = b->live;
                    b->from_snapshot = false;
                }
                b->elapsed = 0;
                b->duration = time;
                b->style = style;
                b->curve = curve;
            }
        }
        b->live = best_guid;
    } else if ((b->from || b->from_snapshot) && b->elapsed < b->duration) {
        b->elapsed += dt;
    }
    if ((b->from || b->from_snapshot) && !(b->elapsed < b->duration)) b->from = 0, b->from_snapshot = false;
    if (b->from_snapshot && b->snap_zone != zk) b->from_snapshot = false; /* rebased: the snapshot no longer fits */
    KlyCameraState live = { tr->pos, tr->rot, 60, 0.1f, 4000 }, from;
    bool have = false;
    if (best) {
        have = state_in(s, best, e, &live);
        KlyPortalXf pxf;
        if (!have && b->relocate_blend && s->env.relocate && s->env.pair_xf && s->env.pair_xf(s->env.user, e, best, &pxf)) {
            /* paired worlds: carry the brain (and a blend, as a snapshot) across without a cut */
            if (b->from && b->elapsed < b->duration) {
                b->from_snapshot = true, b->from = 0;
                b->snap_pos = tr->pos, b->snap_rot = tr->rot, b->snap_zone = zk;
                const CamOut *o = out_of_c(s, e);
                b->snap_fov = o && o->valid ? o->state.fov_deg : 60.0f;
            }
            KlyTransform local = { kly_portal_xf_point(pxf, tr->pos), kly_quat_norm(kly_quat_mul(pxf.rot, tr->rot)), tr->scale };
            if (s->env.relocate(s->env.user, e, best, local)) {
                relocate_state(s, e, pxf);
                b = kly_get_mut(ecs, e, KlyCameraBrain);
                tr = kly_get_mut(ecs, e, KlyTransform);
                zk = zone_key(s, e);
                b->snap_zone = zk;
                have = state_in(s, best, e, &live);
            }
        }
        if (!have && s->env.relocate) {
            const CamOut *o = out_of_c(s, best);
            if (o && o->valid &&
                s->env.relocate(s->env.user, e, best, (KlyTransform){ o->state.pos, o->state.rot, tr->scale })) {
                b = kly_get_mut(ecs, e, KlyCameraBrain);
                tr = kly_get_mut(ecs, e, KlyTransform);
                b->from = 0, b->from_snapshot = false, b->elapsed = b->duration = 0;
                b->cuts++;
                zk = zone_key(s, e);
                have = state_in(s, best, e, &live);
            }
        }
    }
    KlyCameraState outp = live;
    if (have && (b->from || b->from_snapshot)) {
        bool ok = false;
        if (b->from_snapshot) {
            from = (KlyCameraState){ b->snap_pos, b->snap_rot, b->snap_fov > 0 ? b->snap_fov : live.fov_deg, live.near_m, live.far_m };
            ok = true;
        } else {
            KlyEntity fe = by_guid(s, b->from);
            ok = fe && state_in(s, fe, e, &from);
        }
        float bt = blend_value(s, b->style, b->curve, b->duration > 0 ? b->elapsed / b->duration : 1);
        KlyVec3 pa, pb;
        if (ok && b->hint != KLY_CAM_HINT_LINEAR) {
            blend_pivots(s, e, b, best, &from, &live, &pa, &pb);
            outp = blend_around(from, live, bt, pa, pb, b->hint == KLY_CAM_HINT_CYLINDRICAL);
        } else if (ok) {
            outp = blend_state(from, live, bt);
        } else {
            b->from = 0, b->from_snapshot = false;
        }
    }
    /* the last target a live camera looked at (pivots of later blends) */
    const KlyVirtualCamera *lvc = best ? kly_get(ecs, best, KlyVirtualCamera) : NULL;
    if (lvc && lvc->look_at && by_guid(s, lvc->look_at)) b->last_target = lvc->look_at;
    /* the timeline's camera track, for this tick */
    if (b->override_weight > 0 && b->override_a) {
        KlyCameraState sa, sb;
        KlyEntity ea = by_guid(s, b->override_a), eb = by_guid(s, b->override_b);
        if (ea && state_in(s, ea, e, &sa)) {
            KlyCameraState ov = sa;
            if (eb && state_in(s, eb, e, &sb)) ov = blend_state(sa, sb, clampf(b->override_t, 0, 1));
            outp = have ? blend_state(outp, ov, clampf(b->override_weight, 0, 1)) : ov;
            have = true;
        }
    }
    b->override_a = b->override_b = 0;
    b->override_t = b->override_weight = 0;
    if (!have) return;
    tr->pos = outp.pos;
    tr->rot = outp.rot;
    CamOut *o = out_of(s, e, true);
    o->state = outp;
    o->valid = true;
    BrainPresent *p = present_of(s, e, true);
    uint64_t key = kly_hash_combine(zk, b->cuts);
    p->prev = p->cur, p->prev_key = p->cur_key;
    p->has_prev = p->cur_key != 0 || p->has_prev;
    p->cur = outp, p->cur_key = key ? key : 1;
}

/* ---- the tick ---- */

void kly_camera_tick(KlyCameraSystem *s, float dt) {
    s->dt = dt;
    KlyEcs *ecs = s->ecs;
    if (restore_pending(s)) place_restored(s);
    collect_sorted(s, s->q_vcam, &s->vcams);
    collect_sorted(s, s->q_brain, &s->brains);
    /* drop outputs of cameras that went away */
    uint32_t n = 0;
    for (uint32_t i = 0; i < s->outs.len; i++)
        if (kly_entity_alive(ecs, s->outs.data[i].e) &&
            (kly_has(ecs, s->outs.data[i].e, KlyVirtualCamera) || kly_has(ecs, s->outs.data[i].e, KlyCameraBrain)))
            s->outs.data[n++] = s->outs.data[i];
    s->outs.len = n;
    n = 0;
    for (uint32_t i = 0; i < s->presents.len; i++)
        if (kly_entity_alive(ecs, s->presents.data[i].e) && kly_has(ecs, s->presents.data[i].e, KlyCameraBrain))
            s->presents.data[n++] = s->presents.data[i];
    s->presents.len = n;
    /* cameras managed by state-driven cameras */
    kly_map_clear(&s->managed);
    kly_vec_foreach(KlyEntity, ep, &s->vcams) {
        const KlyStateDrivenCamera *sd = kly_get(ecs, *ep, KlyStateDrivenCamera);
        if (!sd) continue;
        kly_vec_foreach(const KlyCamStateCam, sc, &sd->cameras) if (sc->camera) kly_map_set(&s->managed, sc->camera, 1);
        if (sd->default_camera) kly_map_set(&s->managed, sd->default_camera, 1);
    }
    /* activation recency: the next number after the largest so far */
    uint64_t seq = 0;
    kly_vec_foreach(KlyEntity, ep, &s->vcams) seq = KLY_MAX(seq, kly_get(ecs, *ep, KlyVirtualCamera)->activated);
    kly_vec_foreach(KlyEntity, ep, &s->vcams) {
        KlyVirtualCamera *v = kly_get_mut(ecs, *ep, KlyVirtualCamera);
        if (v->enabled && (!v->was_enabled || v->priority != v->prev_priority)) v->activated = ++seq;
        v->was_enabled = v->enabled;
        v->prev_priority = v->priority;
    }
    update_sources(s, dt);
    kly_vec_foreach(KlyEntity, ep, &s->vcams) if (!kly_has(ecs, *ep, KlyStateDrivenCamera)) update_vcam(s, *ep, dt);
    kly_vec_foreach(KlyEntity, ep, &s->vcams) if (kly_has(ecs, *ep, KlyStateDrivenCamera)) update_sdc(s, *ep, dt);
    kly_vec_foreach(KlyEntity, ep, &s->brains) update_brain(s, *ep, dt);
}

/* ---- queries ---- */

bool kly_camera_state(const KlyCameraSystem *s, KlyEntity camera, KlyCameraState *out) {
    const CamOut *o = out_of_c(s, camera);
    if (!o || !o->valid) return false;
    *out = o->state;
    return true;
}

bool kly_camera_brain_present(const KlyCameraSystem *s, KlyEntity brain, float alpha, KlyCameraState *out) {
    if (restore_pending(s)) place_restored((KlyCameraSystem *)s); /* a load's history, before its first tick */
    const BrainPresent *p = NULL;
    kly_vec_foreach(const BrainPresent, bp, &s->presents) if (bp->e == brain) p = bp;
    if (!p || !p->cur_key) return false;
    if (!p->has_prev || p->prev_key != p->cur_key) {
        *out = p->cur;
        return true;
    }
    *out = blend_state(p->prev, p->cur, clampf(alpha, 0, 1));
    return true;
}

KlyEntity kly_camera_brain_live(const KlyCameraSystem *s, KlyEntity brain, float *blend) {
    const KlyCameraBrain *b = kly_get(s->ecs, brain, KlyCameraBrain);
    if (!b) return KLY_ENTITY_NULL;
    if (blend) *blend = (b->from || b->from_snapshot) && b->duration > 0 ? clampf(b->elapsed / b->duration, 0, 1) : 1.0f;
    return by_guid(s, b->live);
}

bool kly_camera_brain_override(KlyEcs *ecs, KlyEntity brain, uint64_t a, uint64_t b, float t, float weight) {
    KlyCameraBrain *br = kly_get_mut(ecs, brain, KlyCameraBrain);
    if (!br || !isfinite(t) || !isfinite(weight)) return false;
    br->override_a = a;
    br->override_b = b;
    br->override_t = t;
    br->override_weight = weight;
    return true;
}

bool kly_camera_impulse(KlyEcs *ecs, KlyEntity source) {
    KlyCamImpulseSource *src = kly_get_mut(ecs, source, KlyCamImpulseSource);
    if (!src) return false;
    src->fire++;
    return true;
}

/* Whether cam is attached (directly or through a chain) to e. */
static bool attached_to(KlyEcs *ecs, KlyId rel, KlyEntity cam, KlyEntity e) {
    KlyEntity p = cam;
    for (uint32_t d = 0; d < KLY_PORTAL_MAX_ATTACH_DEPTH; d++) {
        p = kly_target(ecs, p, rel, 0);
        if (!p) return false;
        if (p == e) return true;
    }
    return false;
}

void kly_camera_on_relocate(KlyCameraSystem *s, KlyEntity e, KlyPortalXf xf) {
    KlyEcs *ecs = s->ecs;
    relocate_state(s, e, xf);
    /* cameras the move carried along (attached to e) turn with it too, in GUID order */
    KlyId rel = kly_component_lookup(ecs, "KlyAttachedTo");
    if (!rel) return;
    KlyVec(KlyEntity) cams = { 0 };
    collect_sorted(s, s->q_vcam, &cams);
    kly_vec_foreach(KlyEntity, cp, &cams) if (*cp != e && attached_to(ecs, rel, *cp, e)) relocate_state(s, *cp, xf);
    collect_sorted(s, s->q_brain, &cams);
    kly_vec_foreach(KlyEntity, cp, &cams) if (*cp != e && !kly_has(ecs, *cp, KlyVirtualCamera) && attached_to(ecs, rel, *cp, e))
        relocate_state(s, *cp, xf);
    kly_vec_free(&cams);
}

