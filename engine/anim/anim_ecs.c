/* The ECS layer of animation: components, per-entity rig state, the
 * Anim.tick system (parallel sampling, merge in entity order), events,
 * root motion, channel application through reflection, presentation
 * interpolation and skinning palettes (see anim.h). */
#include "anim_internal.h"

#include <math.h>
#include <stdlib.h>

KLY_COMPONENT_IMPL(KlyAnimRig, KLY_ANIM_RIG_FIELDS)
KLY_COMPONENT_IMPL(KlySkinnedMesh, KLY_SKINNED_MESH_FIELDS)
KLY_COMPONENT_IMPL(KlyVisibility, KLY_VISIBILITY_FIELDS)
KLY_COMPONENT_IMPL(KlyFlipbook, KLY_FLIPBOOK_FIELDS)
KLY_COMPONENT_IMPL(KlyFollowPath, KLY_FOLLOW_PATH_FIELDS)

/* The player starts playing, looping, at speed 1. */
KlyTypeId KlyAnimPlayer__kly_type;
static void player_ctor(void *ptr, uint32_t count, const KlyTypeDesc *type) {
    KLY_UNUSED(type);
    KlyAnimPlayer *p = ptr;
    for (uint32_t i = 0; i < count; i++) {
        memset(&p[i], 0, sizeof p[i]);
        p[i].speed = 1.0f;
        p[i].playing = true;
        p[i].loop = true;
    }
}
const KlyTypeDesc *KlyAnimPlayer__kly_desc(void) {
    typedef KlyAnimPlayer KLY_CUR_TYPE_;
    static const KlyFieldDesc fields[] = { KLY_ANIM_PLAYER_FIELDS(KLY_DESC_FIELD_) };
    static const KlyTypeDesc desc = { .name = "KlyAnimPlayer", .kind = KLY_KIND_STRUCT, .size = sizeof(KlyAnimPlayer),
                                      .align = _Alignof(KlyAnimPlayer), .fields = fields,
                                      .field_count = KLY_ARRAY_COUNT(fields), .hooks = { .ctor = player_ctor } };
    return &desc;
}

/* ---- animator component ---- */

KLY_COMPONENT_IMPL(KlyAnimParamValue, KLY_ANIM_PARAM_VALUE_FIELDS)
KLY_COMPONENT_IMPL(KlyAnimLayerState, KLY_ANIM_LAYER_STATE_FIELDS)
KLY_COMPONENT_IMPL(KlyAnimFrozenLink, KLY_ANIM_FROZEN_LINK_FIELDS)

/* Animators start playing at speed 1, without root motion. */
KlyTypeId KlyAnimator__kly_type;
static void animator_ctor(void *ptr, uint32_t count, const KlyTypeDesc *type) {
    KLY_UNUSED(type);
    KlyAnimator *p = ptr;
    for (uint32_t i = 0; i < count; i++) {
        memset(&p[i], 0, sizeof p[i]);
        p[i].speed = 1.0f;
        p[i].playing = true;
        p[i].root_bone = -1;
    }
}
const KlyTypeDesc *KlyAnimator__kly_desc(void) {
    typedef KlyAnimator KLY_CUR_TYPE_;
    static const KlyFieldDesc fields[] = { KLY_ANIMATOR_FIELDS(KLY_DESC_FIELD_) };
    static const KlyTypeDesc desc = { .name = "KlyAnimator", .kind = KLY_KIND_STRUCT, .size = sizeof(KlyAnimator),
                                      .align = _Alignof(KlyAnimator), .fields = fields,
                                      .field_count = KLY_ARRAY_COUNT(fields), .hooks = { .ctor = animator_ctor } };
    return &desc;
}

void kly_animator_register(KlyEcs *ecs) {
    KlyTypeRegistry *types = kly_ecs_types(ecs);
    KlyTypeId t = kly_types_find(types, "KlyAnimParamValue");
    KlyAnimParamValue__kly_type = t ? t : kly_types_register(types, KlyAnimParamValue__kly_desc());
    t = kly_types_find(types, "KlyAnimLayerState");
    KlyAnimLayerState__kly_type = t ? t : kly_types_register(types, KlyAnimLayerState__kly_desc());
    t = kly_types_find(types, "KlyAnimFrozenLink");
    KlyAnimFrozenLink__kly_type = t ? t : kly_types_register(types, KlyAnimFrozenLink__kly_desc());
    if (!kly_component_lookup(ecs, "KlyAnimator")) kly_register(ecs, KlyAnimator);
    else KlyAnimator__kly_type = (KlyTypeId)kly_component_lookup(ecs, "KlyAnimator");
}

void kly_anim_register_components(KlyEcs *ecs) {
    if (!kly_component_lookup(ecs, "KlyAnimRig")) kly_register(ecs, KlyAnimRig);
    else KlyAnimRig__kly_type = (KlyTypeId)kly_component_lookup(ecs, "KlyAnimRig");
    if (!kly_component_lookup(ecs, "KlyAnimPlayer")) kly_register(ecs, KlyAnimPlayer);
    else KlyAnimPlayer__kly_type = (KlyTypeId)kly_component_lookup(ecs, "KlyAnimPlayer");
    if (!kly_component_lookup(ecs, "KlySkinnedMesh")) kly_register(ecs, KlySkinnedMesh);
    else KlySkinnedMesh__kly_type = (KlyTypeId)kly_component_lookup(ecs, "KlySkinnedMesh");
    if (!kly_component_lookup(ecs, "KlyVisibility")) kly_register(ecs, KlyVisibility);
    else KlyVisibility__kly_type = (KlyTypeId)kly_component_lookup(ecs, "KlyVisibility");
    if (!kly_component_lookup(ecs, "KlyFlipbook")) kly_register(ecs, KlyFlipbook);
    else KlyFlipbook__kly_type = (KlyTypeId)kly_component_lookup(ecs, "KlyFlipbook");
    if (!kly_component_lookup(ecs, "KlyFollowPath")) kly_register(ecs, KlyFollowPath);
    else KlyFollowPath__kly_type = (KlyTypeId)kly_component_lookup(ecs, "KlyFollowPath");
    kly_animator_register(ecs);
}

/* ---- per-entity state ---- */

/* A resolved property slot: where its floats go. */
typedef struct SlotTarget {
    KlyEntity entity;        /* 0 = unresolved */
    KlyId component;
    uint32_t offset;         /* byte offset of the first float in the component */
    KlyTypeId prim;          /* primitive type of the target */
    uint32_t stride;         /* bytes between components (vector index) */
    bool ok;
} SlotTarget;

typedef struct AnimEventTmp {
    uint32_t event;          /* index into clip->events */
} AnimEventTmp;

/* One overlay for the coming tick (kly_anim_set_overlay). */
typedef struct Overlay {
    KlyEntity e;
    uint32_t slot;
    float weight;
    bool additive;
    KlyAnimOverlayClip clips[KLY_ANIM_MAX_OVERLAY_CLIPS];
    uint32_t count;
} Overlay;

/* A clip an overlay played on this rig, bound once. */
typedef struct OverlayBind {
    uint64_t clip_id;
    const KlyClip *clip;
    KlyClipBinding *b;
    uint32_t *cursors;
} OverlayBind;

typedef struct RigState {
    KlyEntity e;
    /* binding inputs */
    uint64_t skeleton_id, setup_id, clip_id, lib_gen;
    int32_t root_bone;
    uint32_t root_flags;
    const KlySkeleton *skel;
    const KlyRigSetup *setup;
    const KlyClip *clip;
    KlyRig *rig;
    KlyClipBinding *binding;
    uint32_t *cursors;
    KlyPose pose, prev, present;
    KlyMat4 *model, *present_model;
    KlyMat4 *targets;
    uint32_t target_count;
    KlyMat4 world;           /* rig model -> zone frame (the entity's KlyTransform) at the tick's start */
    const KlySpline **splines; /* the setup's follow-path splines (library) */
    uint32_t spline_count;
    float *captured, *captured_before; /* first-evaluation captures, per setup constraint */
    uint32_t captured_count;
    KlyDriverInput *dinputs; /* entity inputs of every driver variable (drivers in order) */
    uint32_t dinput_count;
    float *morph_override;   /* per rig morph, NaN = none */
    uint32_t morph_override_count;
    SlotTarget *slots;
    uint32_t slot_cap;
    bool driven, fresh, seen;
    /* animator (KlyAnimator), replacing the player's clip */
    Animator *animator;
    uint64_t graph_id;
    const KlyAnimGraph *graph;
    /* overlays of this tick (sorted by slot) and their clip bindings */
    KlyVec(Overlay) overlays;
    KlyVec(OverlayBind) obinds;
    KlyPose omix, otmp, oref;
    bool opose_ready;
    bool has_root;
    /* tick inputs / outputs */
    float time, speed;
    bool playing, loop;
    float new_time;
    int32_t wraps;
    bool finished;
    KlyTransform root_delta;
    KlyVec(AnimEventTmp) events;
} RigState;

typedef struct MeshState {
    KlyEntity e;
    uint64_t mesh_id, lib_gen;
    KlyEntity rig;
    const KlyAnimMesh *mesh;
    uint32_t *joint_bones;
    int32_t *morph_map;      /* mesh morph -> rig morph, -1 = none */
    KlyMat4 *palette;
    float *weights;
    uint32_t joint_count, morph_count;
    bool seen;
} MeshState;

struct KlyAnim {
    KlyEcs *ecs;
    KlyJobSystem *jobs;
    KlyAnimLibrary *lib;
    uint32_t grain;
    KlyQuery *q_rig, *q_player, *q_mesh, *q_named, *q_path, *q_animator;
    KlyVec(Overlay) pending;       /* overlays for the next tick */
    KlyMap by_entity;              /* entity -> state + 1 */
    KlyVec(RigState *) states;     /* sorted by entity */
    KlyMap mesh_by_entity;
    KlyVec(MeshState *) meshes;
    KlyVec(KlyAnimEvent) events;
    KlyVec(KlyEntity) scratch;
    float dt, alpha;
    uint64_t present_gen;
    KlySystemId system;
};

static void state_free_binding(RigState *s) {
    kly_clip_binding_destroy(s->binding);
    s->binding = NULL;
    kly_free(s->cursors);
    s->cursors = NULL;
    kly_vec_foreach(OverlayBind, ob, &s->obinds) {
        kly_clip_binding_destroy(ob->b);
        kly_free(ob->cursors);
    }
    kly_vec_clear(&s->obinds);
}

static void state_free(RigState *s) {
    state_free_binding(s);
    animator_destroy(s->animator);
    kly_vec_free(&s->overlays);
    kly_vec_free(&s->obinds);
    if (s->opose_ready) {
        kly_pose_free(&s->omix);
        kly_pose_free(&s->otmp);
        kly_pose_free(&s->oref);
    }
    kly_rig_destroy(s->rig);
    kly_pose_free(&s->pose);
    kly_pose_free(&s->prev);
    kly_pose_free(&s->present);
    kly_free(s->model);
    kly_free(s->present_model);
    kly_free(s->targets);
    kly_free(s->splines);
    kly_free(s->captured);
    kly_free(s->captured_before);
    kly_free(s->dinputs);
    kly_free(s->morph_override);
    kly_free(s->slots);
    kly_vec_free(&s->events);
    kly_free(s);
}

static void mesh_state_free(MeshState *m) {
    kly_free(m->joint_bones);
    kly_free(m->morph_map);
    kly_free(m->palette);
    kly_free(m->weights);
    kly_free(m);
}

/* ---- descendant paths and reflected fields ---- */

static KlyEntity child_named(KlyAnim *a, KlyEntity parent, KlyStr name) {
    KlyIter it = kly_query_iter(a->ecs, a->q_named);
    KlyEntity found = KLY_ENTITY_NULL;
    while (kly_query_next(&it)) {
        const KlyName *names = kly_field(&it, KlyName, 0);
        for (uint32_t i = 0; i < it.count; i++) {
            if (kly_target(a->ecs, it.entities[i], (KlyId)ChildOf__kly_type, 0) != parent) continue;
            const char *n = names[i].name ? names[i].name : "";
            if (strlen(n) == name.len && memcmp(n, name.ptr, name.len) == 0 && (!found || it.entities[i] < found))
                found = it.entities[i];
        }
    }
    return found;
}

static KlyEntity resolve_entity(KlyAnim *a, KlyEntity root, const char *path) {
    KlyEntity e = root;
    const char *s = path;
    while (*s && e) {
        const char *slash = strchr(s, '/');
        size_t n = slash ? (size_t)(slash - s) : strlen(s);
        e = child_named(a, e, (KlyStr){ s, n });
        s += n + (slash ? 1 : 0);
    }
    return e;
}

static const KlyFieldDesc *find_field(const KlyTypeDesc *t, KlyStr name) {
    for (uint32_t i = 0; t && i < t->field_count; i++)
        if (strlen(t->fields[i].name) == name.len && memcmp(t->fields[i].name, name.ptr, name.len) == 0) return &t->fields[i];
    return NULL;
}

/* "Component.field.sub" + index -> component, offset and primitive. */
static bool resolve_field(KlyAnim *a, const char *prop, uint32_t index, SlotTarget *out) {
    const char *dot = strchr(prop, '.');
    if (!dot) return false;
    char comp[128];
    size_t n = (size_t)(dot - prop);
    if (n >= sizeof comp) return false;
    memcpy(comp, prop, n);
    comp[n] = 0;
    KlyId id = kly_component_lookup(a->ecs, comp);
    const KlyTypeDesc *t = id ? kly_component_type(a->ecs, id) : NULL;
    if (!t) return false;
    uint32_t off = 0;
    const char *s = dot + 1;
    const KlyFieldDesc *f = NULL;
    while (*s) {
        const char *d2 = strchr(s, '.');
        size_t len = d2 ? (size_t)(d2 - s) : strlen(s);
        f = find_field(t, (KlyStr){ s, len });
        if (!f) return false;
        off += f->offset;
        t = f->type_desc;
        s += len + (d2 ? 1 : 0);
        if (d2 && (!t || t->kind != KLY_KIND_STRUCT)) return false;
    }
    if (!f) return false;
    KlyTypeId ft = f->type;
    uint32_t count = f->count > 1 ? f->count : 1;
    KlyTypeId prim;
    uint32_t comps, csize;
    switch (ft) {
    case KLY_TYPE_VEC2: prim = KLY_TYPE_F32, comps = 2, csize = 4; break;
    case KLY_TYPE_VEC3: prim = KLY_TYPE_F32, comps = 3, csize = 4; break;
    case KLY_TYPE_VEC4:
    case KLY_TYPE_QUAT: prim = KLY_TYPE_F32, comps = 4, csize = 4; break;
    case KLY_TYPE_IVEC3: prim = KLY_TYPE_I32, comps = 3, csize = 4; break;
    case KLY_TYPE_DVEC3: prim = KLY_TYPE_F64, comps = 3, csize = 8; break;
    default:
        if (!kly_prim_is_numeric(ft)) return false;
        prim = ft, comps = 1, csize = kly_prim_size(ft);
        break;
    }
    uint32_t elem = comps * csize;
    if (index >= comps * count) return false;
    out->component = id;
    out->offset = off + (index / comps) * elem + (index % comps) * csize;
    out->prim = prim;
    out->stride = csize;
    out->ok = true;
    return true;
}

/* ---- binding ---- */

static void ensure_slots(RigState *s) {
    uint32_t n = kly_rig_slot_count(s->rig);
    if (n <= s->slot_cap) return;
    s->slots = (SlotTarget *)kly_realloc(s->slots, sizeof(SlotTarget) * n);
    memset(s->slots + s->slot_cap, 0, sizeof(SlotTarget) * (n - s->slot_cap));
    s->slot_cap = n;
}

/* Rest values of property slots from the entity's current values, so
 * unanimated components keep them. */
static void capture_rest(KlyAnim *a, RigState *s, uint32_t from) {
    ensure_slots(s);
    for (uint32_t i = from; i < kly_rig_slot_count(s->rig); i++) {
        const KlySlot *sl = kly_rig_slot(s->rig, i);
        SlotTarget *st = &s->slots[i];
        st->entity = resolve_entity(a, s->e, sl->entity_path);
        st->ok = false;
        if (!st->entity) continue;
        float v[10];
        switch (sl->kind) {
        case KLY_SLOT_TRANSFORM: {
            const KlyTransform *t = kly_get(a->ecs, st->entity, KlyTransform);
            if (!t) break;
            memcpy(v, &t->pos, 12), memcpy(v + 3, &t->rot, 16), memcpy(v + 7, &t->scale, 12);
            kly_rig_set_prop_rest(s->rig, sl->first, v, 10);
            st->ok = true;
            break;
        }
        case KLY_SLOT_EULER: {
            const KlyTransform *t = kly_get(a->ecs, st->entity, KlyTransform);
            if (!t) break;
            KlyVec3 e = kly_quat_to_euler(t->rot, (KlyRotationMode)sl->rotation_mode);
            kly_rig_set_prop_rest(s->rig, sl->first, &e.x, 3);
            st->ok = true;
            break;
        }
        case KLY_SLOT_VISIBLE: {
            const KlyVisibility *vis = kly_get(a->ecs, st->entity, KlyVisibility);
            v[0] = vis ? (vis->visible ? 1.0f : 0.0f) : 1.0f;
            kly_rig_set_prop_rest(s->rig, sl->first, v, 1);
            st->ok = true;
            break;
        }
        case KLY_SLOT_FLIPBOOK: {
            const KlyFlipbook *fb = kly_get(a->ecs, st->entity, KlyFlipbook);
            v[0] = fb ? (float)fb->frame : 0.0f;
            kly_rig_set_prop_rest(s->rig, sl->first, v, 1);
            st->ok = true;
            break;
        }
        default: {
            if (!resolve_field(a, sl->property, sl->index, st)) break;
            const uint8_t *p = kly_get_id(a->ecs, st->entity, st->component);
            if (!p) {
                st->ok = false;
                break;
            }
            v[0] = (float)kly_prim_get_f64(st->prim, p + st->offset);
            kly_rig_set_prop_rest(s->rig, sl->first, v, 1);
            break;
        }
        }
    }
}

static void rebind(KlyAnim *a, RigState *s, const KlyAnimRig *rc, const KlyAnimPlayer *pc) {
    state_free_binding(s);
    uint64_t skel_id = rc ? rc->skeleton : 0;
    const KlySkeleton *skel = skel_id ? kly_anim_library_skeleton(a->lib, skel_id) : NULL;
    if (skel != s->skel || !s->rig) {
        kly_rig_destroy(s->rig);
        s->rig = kly_rig_create(&(KlyRigDesc){ skel, NULL, 0 });
        s->skel = skel;
        uint32_t nb = kly_skeleton_bone_count(skel);
        s->model = (KlyMat4 *)kly_realloc(s->model, sizeof(KlyMat4) * (nb ? nb : 1));
        s->present_model = (KlyMat4 *)kly_realloc(s->present_model, sizeof(KlyMat4) * (nb ? nb : 1));
        kly_pose_free(&s->pose);
        kly_pose_free(&s->prev);
        kly_pose_free(&s->present);
        kly_pose_init(&s->pose, s->rig);
        kly_pose_init(&s->prev, s->rig);
        kly_pose_init(&s->present, s->rig);
        s->fresh = true;
    }
    s->skeleton_id = skel_id;
    s->setup_id = rc ? rc->setup : 0;
    s->setup = s->setup_id ? kly_anim_library_setup(a->lib, s->setup_id) : NULL;
    s->clip_id = pc ? pc->clip : 0;
    s->root_bone = pc ? pc->root_bone : -1;
    s->root_flags = pc ? pc->root_motion : 0;
    s->clip = s->clip_id ? kly_anim_library_clip(a->lib, s->clip_id) : NULL;
    s->lib_gen = kly_anim_library_generation(a->lib);
    const KlyAnimator *ac = kly_get(a->ecs, s->e, KlyAnimator);
    s->graph_id = ac ? ac->graph : 0;
    s->graph = s->graph_id ? kly_anim_library_graph(a->lib, s->graph_id) : NULL;
    if (ac) {
        /* the animator replaces the player's clip */
        if (!s->animator) s->animator = animator_create();
        s->root_bone = ac->root_bone;
        s->root_flags = ac->root_motion;
        animator_bind(s->animator, s->graph, a->lib, s->rig, s->skel, ac->root_bone, ac->root_motion);
        s->clip = NULL;
    } else if (s->animator) {
        animator_destroy(s->animator);
        s->animator = NULL;
    }
    if (s->clip) {
        KlyBindDesc bd = { s->root_flags ? s->root_bone : -1, s->root_flags };
        s->binding = kly_clip_bind(s->clip, s->rig, &bd);
        s->cursors = KLY_NEW_ARRAY(uint32_t, kly_clip_binding_channel_count(s->binding) + 1);
    }
    /* drivers may name morphs / slots too */
    if (s->setup)
        for (uint32_t i = 0; i < s->setup->drivers.len; i++) {
            KlyPathInfo pi;
            const KlyDriver *d = &s->setup->drivers.data[i];
            if (!kly_anim_path_parse(d->path, &pi)) continue;
            if (pi.kind == KLY_PATH_MORPH) {
                char name[256];
                size_t n = KLY_MIN(pi.name.len, sizeof name - 1);
                memcpy(name, pi.name.ptr, n);
                name[n] = 0;
                kly_rig_add_morph(s->rig, name);
            } else if (pi.kind != KLY_PATH_BONE) {
                kly_rig_slot_for(s->rig, d->path, d->index, 0);
            }
        }
    /* follow-path splines, captures and driver inputs of the setup */
    kly_free(s->splines);
    s->spline_count = s->setup ? s->setup->splines.len : 0;
    s->splines = KLY_NEW_ARRAY(const KlySpline *, s->spline_count ? s->spline_count : 1);
    for (uint32_t i = 0; i < s->spline_count; i++) s->splines[i] = kly_anim_library_spline(a->lib, s->setup->splines.data[i]);
    kly_free(s->captured);
    kly_free(s->captured_before);
    s->captured_count = 0;
    if (s->setup)
        kly_vec_foreach(const KlyConstraint, c, &s->setup->constraints) if ((c->type == KLY_CON_LIMIT_DISTANCE && c->distance.distance <= 0.0f) ||
                                                                             (c->type == KLY_CON_STRETCH_TO && c->stretch.rest_length <= 0.0f))
            s->captured_count = s->setup->constraints.len;
    s->captured = KLY_NEW_ARRAY(float, s->captured_count ? s->captured_count : 1);
    s->captured_before = KLY_NEW_ARRAY(float, s->captured_count ? s->captured_count : 1);
    for (uint32_t i = 0; i < s->captured_count; i++) s->captured[i] = s->captured_before[i] = NAN;
    kly_free(s->dinputs);
    s->dinput_count = 0;
    if (s->setup) kly_vec_foreach(const KlyDriver, d, &s->setup->drivers) s->dinput_count += d->vars.len;
    s->dinputs = KLY_NEW_ARRAY(KlyDriverInput, s->dinput_count ? s->dinput_count : 1);
    uint32_t tc = s->setup ? s->setup->targets.len : 0;
    if (tc != s->target_count) {
        s->targets = (KlyMat4 *)kly_realloc(s->targets, sizeof(KlyMat4) * (tc ? tc : 1));
        for (uint32_t i = s->target_count; i < tc; i++) s->targets[i] = kly_mat4_identity();
        s->target_count = tc;
    }
    capture_rest(a, s, 0);
    s->has_root = s->animator ? animator_has_root_motion(s->animator) : s->root_flags && s->binding;
    kly_pose_resize(&s->pose, s->rig);
    kly_pose_resize(&s->prev, s->rig);
    kly_pose_resize(&s->present, s->rig);
    uint32_t mc = kly_rig_morph_count(s->rig);
    if (mc != s->morph_override_count) {
        s->morph_override = (float *)kly_realloc(s->morph_override, sizeof(float) * (mc ? mc : 1));
        for (uint32_t i = s->morph_override_count; i < mc; i++) s->morph_override[i] = NAN;
        s->morph_override_count = mc;
    }
}

/* ---- the system ---- */

KlyAnimLibrary *kly_anim_library(const KlyAnim *a) { return a->lib; }

static void tick_system(KlyIter *it) { kly_anim_tick((KlyAnim *)it->ctx, it->dt); }

KlyAnim *kly_anim_create(const KlyAnimDesc *desc) {
    KlyAnim *a = KLY_NEW(KlyAnim);
    a->ecs = desc->ecs;
    a->jobs = desc->jobs;
    a->lib = desc->library;
    a->grain = desc->grain ? desc->grain : 16;
    kly_anim_register_components(a->ecs);
    KlyQueryDesc q = { 0 };
    q.terms[0] = (KlyTerm){ KLY_ID(KlyAnimRig), KLY_ACCESS_READ, KLY_OPER_AND };
    a->q_rig = kly_query_new(a->ecs, &q);
    q.terms[0] = (KlyTerm){ KLY_ID(KlyAnimPlayer), KLY_ACCESS_WRITE, KLY_OPER_AND };
    a->q_player = kly_query_new(a->ecs, &q);
    q.terms[0] = (KlyTerm){ KLY_ID(KlySkinnedMesh), KLY_ACCESS_READ, KLY_OPER_AND };
    a->q_mesh = kly_query_new(a->ecs, &q);
    q.terms[0] = (KlyTerm){ (KlyId)KlyName__kly_type, KLY_ACCESS_READ, KLY_OPER_AND };
    q.terms[1] = (KlyTerm){ kly_pair_wildcard(ChildOf__kly_type), KLY_ACCESS_NONE, KLY_OPER_AND };
    a->q_named = kly_query_new(a->ecs, &q);
    memset(&q, 0, sizeof q);
    q.terms[0] = (KlyTerm){ KLY_ID(KlyFollowPath), KLY_ACCESS_READ, KLY_OPER_AND };
    q.terms[1] = (KlyTerm){ (KlyId)KlyTransform__kly_type, KLY_ACCESS_WRITE, KLY_OPER_AND };
    a->q_path = kly_query_new(a->ecs, &q);
    memset(&q, 0, sizeof q);
    q.terms[0] = (KlyTerm){ KLY_ID(KlyAnimator), KLY_ACCESS_WRITE, KLY_OPER_AND };
    a->q_animator = kly_query_new(a->ecs, &q);
    if (!desc->no_system) kly_anim_register_system(a);
    return a;
}

void kly_anim_register_system(KlyAnim *a) {
    if (a->system) return;
    {
        KlySystemDesc sd = { 0 };
        sd.name = "Anim.tick";
        sd.phase = KLY_PHASE_PRE_UPDATE;
        sd.fn = tick_system;
        sd.ctx = a;
        sd.main_thread = true;
        sd.extra_reads[0] = KLY_ID(KlyAnimRig);
        sd.extra_reads[1] = KLY_ID(KlySkinnedMesh);
        sd.extra_writes[0] = KLY_ID(KlyAnimPlayer);
        sd.extra_writes[1] = (KlyId)KlyTransform__kly_type;
        sd.extra_writes[2] = KLY_ID(KlyVisibility);
        sd.extra_writes[3] = KLY_ID(KlyFlipbook);
        sd.extra_writes[4] = KLY_ID(KlyFollowPath);
        sd.extra_writes[5] = KLY_ID(KlyAnimator);
        a->system = kly_system_register(a->ecs, &sd) + 1;
    }
}

void kly_anim_destroy(KlyAnim *a) {
    if (!a) return;
    kly_vec_foreach(RigState *, s, &a->states) state_free(*s);
    kly_vec_free(&a->states);
    kly_vec_foreach(MeshState *, m, &a->meshes) mesh_state_free(*m);
    kly_vec_free(&a->meshes);
    kly_map_free(&a->by_entity);
    kly_map_free(&a->mesh_by_entity);
    kly_vec_free(&a->events);
    kly_vec_free(&a->scratch);
    kly_query_free(a->ecs, a->q_rig);
    kly_query_free(a->ecs, a->q_player);
    kly_query_free(a->ecs, a->q_mesh);
    kly_query_free(a->ecs, a->q_named);
    kly_query_free(a->ecs, a->q_path);
    kly_query_free(a->ecs, a->q_animator);
    kly_vec_free(&a->pending);
    kly_free(a);
}

static RigState *state_of(const KlyAnim *a, KlyEntity e) {
    uint64_t v;
    return kly_map_get(&a->by_entity, e, &v) ? a->states.data[v - 1] : NULL;
}

static int cmp_entity(const void *x, const void *y) {
    KlyEntity a = *(const KlyEntity *)x, b = *(const KlyEntity *)y;
    uint32_t ia = kly_entity_index(a), ib = kly_entity_index(b);
    return ia < ib ? -1 : ia > ib;
}

static int cmp_state(const void *x, const void *y) {
    return cmp_entity(&(*(RigState *const *)x)->e, &(*(RigState *const *)y)->e);
}

static int cmp_mesh(const void *x, const void *y) {
    return cmp_entity(&(*(MeshState *const *)x)->e, &(*(MeshState *const *)y)->e);
}

/* Entities with a rig or a player: their states, sorted by entity. */
static void sync_states(KlyAnim *a) {
    kly_vec_clear(&a->scratch);
    KlyQuery *qs[3] = { a->q_rig, a->q_player, a->q_animator };
    for (int qi = 0; qi < 3; qi++) {
        KlyIter it = kly_query_iter(a->ecs, qs[qi]);
        while (kly_query_next(&it))
            for (uint32_t i = 0; i < it.count; i++) kly_vec_push(&a->scratch, it.entities[i]);
    }
    /* overlay targets without a rig get a property-only one */
    kly_vec_foreach(Overlay, ov, &a->pending) if (kly_entity_alive(a->ecs, ov->e)) kly_vec_push(&a->scratch, ov->e);
    if (a->scratch.len > 1) qsort(a->scratch.data, a->scratch.len, sizeof(KlyEntity), cmp_entity);
    kly_vec_foreach(RigState *, s, &a->states)(*s)->seen = false;
    for (uint32_t i = 0; i < a->scratch.len; i++) {
        KlyEntity e = a->scratch.data[i];
        if (i && e == a->scratch.data[i - 1]) continue;
        RigState *s = state_of(a, e);
        if (!s) {
            s = KLY_NEW(RigState);
            s->e = e;
            s->root_bone = -1;
            s->fresh = true;
            kly_vec_push(&a->states, s);
            kly_map_set(&a->by_entity, e, a->states.len);
        }
        s->seen = true;
    }
    /* drop the gone, keep entity order */
    uint32_t n = 0;
    for (uint32_t i = 0; i < a->states.len; i++) {
        RigState *s = a->states.data[i];
        if (s->seen && kly_entity_alive(a->ecs, s->e)) a->states.data[n++] = s;
        else state_free(s);
    }
    a->states.len = n;
    if (n > 1) qsort(a->states.data, n, sizeof(RigState *), cmp_state);
    kly_map_clear(&a->by_entity);
    for (uint32_t i = 0; i < n; i++) kly_map_set(&a->by_entity, a->states.data[i]->e, i + 1);
}

/* Events crossed going from t0 to t1 (with wraps), in playback order. */
static void collect_events(RigState *s, float t0, float t1, int32_t wraps, bool include_start) {
    const KlyClip *c = s->clip;
    kly_vec_clear(&s->events);
    if (!c || !c->events.len) return;
    float st = c->start, en = c->end;
    bool fwd = s->speed >= 0.0f;
    int32_t pieces = wraps < 0 ? -wraps : wraps;
    if (pieces > 4) pieces = 4; /* more cycles in one tick fire one set each */
    for (int32_t piece = 0; piece <= pieces; piece++) {
        float a0, a1;
        bool incl0 = piece > 0 || include_start;
        if (pieces == 0) a0 = t0, a1 = t1;
        else if (piece == 0) a0 = t0, a1 = fwd ? en : st;
        else if (piece == pieces) a0 = fwd ? st : en, a1 = t1;
        else a0 = fwd ? st : en, a1 = fwd ? en : st;
        for (uint32_t k = 0; k < c->events.len; k++) {
            uint32_t ei = fwd ? k : c->events.len - 1 - k;
            float et = c->events.data[ei].time;
            bool in = fwd ? ((incl0 ? et >= a0 : et > a0) && et <= a1) : ((incl0 ? et <= a0 : et < a0) && et >= a1);
            if (in) kly_vec_push(&s->events, ((AnimEventTmp){ ei }));
        }
    }
}

/* ---- overlays ---- */

static void grow_poses(RigState *s) {
    kly_pose_resize(&s->pose, s->rig);
    kly_pose_resize(&s->prev, s->rig);
    kly_pose_resize(&s->present, s->rig);
    if (!s->opose_ready) {
        kly_pose_init(&s->omix, s->rig);
        kly_pose_init(&s->otmp, s->rig);
        kly_pose_init(&s->oref, s->rig);
        s->opose_ready = true;
    } else {
        kly_pose_resize(&s->omix, s->rig);
        kly_pose_resize(&s->otmp, s->rig);
        kly_pose_resize(&s->oref, s->rig);
    }
    uint32_t mc = kly_rig_morph_count(s->rig);
    if (mc > s->morph_override_count) {
        s->morph_override = (float *)kly_realloc(s->morph_override, sizeof(float) * mc);
        for (uint32_t i = s->morph_override_count; i < mc; i++) s->morph_override[i] = NAN;
        s->morph_override_count = mc;
    }
}

static const OverlayBind *overlay_bind(const RigState *s, uint64_t clip) {
    kly_vec_foreach(const OverlayBind, ob, &s->obinds) if (ob->clip_id == clip) return ob;
    return NULL;
}

/* Main thread: hands this tick's overlays to their states, binding new
 * clips (which may add slots to the rig). */
static void distribute_overlays(KlyAnim *a) {
    kly_vec_foreach(RigState *, sp, &a->states) kly_vec_clear(&(*sp)->overlays);
    kly_vec_foreach(Overlay, ov, &a->pending) {
        RigState *s = state_of(a, ov->e);
        if (!s || !s->rig) continue;
        uint32_t slots0 = kly_rig_slot_count(s->rig);
        bool grew = false;
        for (uint32_t i = 0; i < ov->count; i++) {
            if (overlay_bind(s, ov->clips[i].clip)) continue;
            const KlyClip *clip = kly_anim_library_clip(a->lib, ov->clips[i].clip);
            if (!clip) continue;
            OverlayBind ob = { ov->clips[i].clip, clip, NULL, NULL };
            ob.b = kly_clip_bind(clip, s->rig, &(KlyBindDesc){ -1, 0 });
            ob.cursors = KLY_NEW_ARRAY(uint32_t, kly_clip_binding_channel_count(ob.b) + 1);
            kly_vec_push(&s->obinds, ob);
            grew = true;
        }
        if (grew || !s->opose_ready) {
            if (kly_rig_slot_count(s->rig) > slots0) capture_rest(a, s, slots0);
            grow_poses(s);
        }
        /* one overlay per slot, sorted by slot */
        uint32_t at = 0;
        while (at < s->overlays.len && s->overlays.data[at].slot < ov->slot) at++;
        if (at < s->overlays.len && s->overlays.data[at].slot == ov->slot) s->overlays.data[at] = *ov;
        else kly_vec_insert_at(&s->overlays, at, *ov);
    }
    kly_vec_clear(&a->pending);
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* ---- driver inputs from entities (main thread, before sampling) ---- */

/* The entity an entity path names: "" = the rig's, "@<guid>", or a descendant path. */
static KlyEntity var_entity(KlyAnim *a, const RigState *s, KlyStr path) {
    char buf[256];
    size_t n = KLY_MIN(path.len, sizeof buf - 1);
    memcpy(buf, path.ptr, n);
    buf[n] = 0;
    if (buf[0] == '@') {
        uint64_t g = strtoull(buf + 1, NULL, 0);
        return g ? kly_entity_by_guid(a->ecs, g) : KLY_ENTITY_NULL;
    }
    return resolve_entity(a, s->e, buf);
}

static bool entity_value(KlyAnim *a, KlyEntity e, const KlyPathInfo *pi, const char *prop, uint32_t index, double *out) {
    switch (pi->kind) {
    case KLY_PATH_TRANSFORM: {
        const KlyTransform *t = kly_get(a->ecs, e, KlyTransform);
        uint32_t w = pi->bone_prop == 1 ? 4 : 3;
        if (!t || index >= w) return false;
        const float *v = pi->bone_prop == 0 ? &t->pos.x : pi->bone_prop == 1 ? &t->rot.x : &t->scale.x;
        *out = v[index];
        return true;
    }
    case KLY_PATH_EULER: {
        const KlyTransform *t = kly_get(a->ecs, e, KlyTransform);
        if (!t || index > 2) return false;
        KlyVec3 eu = kly_quat_to_euler(t->rot, KLY_ROT_XYZ);
        *out = (&eu.x)[index];
        return true;
    }
    case KLY_PATH_VISIBLE: {
        const KlyVisibility *v = kly_get(a->ecs, e, KlyVisibility);
        *out = !v || v->visible ? 1.0 : 0.0;
        return true;
    }
    case KLY_PATH_FLIPBOOK: {
        const KlyFlipbook *f = kly_get(a->ecs, e, KlyFlipbook);
        *out = f ? (double)f->frame : 0.0;
        return true;
    }
    case KLY_PATH_PROPERTY: {
        SlotTarget st = { 0 };
        if (!resolve_field(a, prop, index, &st)) return false;
        const uint8_t *p = kly_get_id(a->ecs, e, st.component);
        if (!p) return false;
        *out = kly_prim_get_f64(st.prim, p + st.offset);
        return true;
    }
    default: return false;
    }
}

/* An entity endpoint (not "bone:...") of a variable, in the rig's model space. */
static bool entity_xf(KlyAnim *a, const RigState *s, const char *path, KlyMat4 *out) {
    if (!path || strncmp(path, "bone:", 5) == 0) return false;
    KlyEntity e = var_entity(a, s, kly_str(path));
    const KlyTransform *t = e ? kly_get(a->ecs, e, KlyTransform) : NULL;
    if (!t) return false;
    *out = kly_mat4_mul(kly_mat4_inverse(s->world), kly_transform_matrix(*t));
    return true;
}

static void driver_inputs(KlyAnim *a, RigState *s) {
    uint32_t k = 0;
    kly_vec_foreach(const KlyDriver, d, &s->setup->drivers) {
        kly_vec_foreach(const KlyDriverVar, v, &d->vars) {
            KlyDriverInput *in = &s->dinputs[k++];
            memset(in, 0, sizeof *in);
            if (v->type == KLY_DVAR_SINGLE) {
                KlyPathInfo pi;
                if (!kly_anim_path_parse(v->path[0], &pi) || pi.kind == KLY_PATH_BONE || pi.kind == KLY_PATH_MORPH) continue;
                KlyEntity e = var_entity(a, s, pi.entity);
                char prop[256];
                size_t n = KLY_MIN(pi.name.len, sizeof prop - 1);
                memcpy(prop, pi.name.ptr, n);
                prop[n] = 0;
                in->has_value = e && entity_value(a, e, &pi, prop, v->index, &in->value);
            } else if (v->type == KLY_DVAR_TRANSFORM) {
                if (strncmp(v->path[0], "bone:", 5) == 0) continue;
                KlyEntity e = var_entity(a, s, kly_str(v->path[0]));
                const KlyTransform *t = e ? kly_get(a->ecs, e, KlyTransform) : NULL;
                if (!t) continue;
                uint32_t ch = v->channel;
                if (ch <= KLY_TC_LOC_Z) in->value = (&t->pos.x)[ch];
                else if (ch <= KLY_TC_ROT_Z) {
                    KlyVec3 eu = kly_quat_to_euler(t->rot, KLY_ROT_XYZ);
                    in->value = (&eu.x)[ch - KLY_TC_ROT_X];
                } else if (ch <= KLY_TC_SCALE_Z) in->value = (&t->scale.x)[ch - KLY_TC_SCALE_X];
                else continue;
                in->has_value = true;
            } else {
                for (int j = 0; j < 2; j++) in->has_xf[j] = entity_xf(a, s, v->path[j], &in->xf[j]);
            }
        }
    }
}

/* Job: blends this tick's overlays over the sampled pose. */
static void apply_overlays(RigState *s) {
    kly_vec_foreach(const Overlay, ov, &s->overlays) {
        if (!(ov->weight > 0.0f)) continue;
        float total = 0.0f;
        bool any = false;
        for (uint32_t i = 0; i < ov->count; i++) {
            const OverlayBind *ob = overlay_bind(s, ov->clips[i].clip);
            float w = ov->clips[i].weight;
            if (!ob || !(w > 0.0f)) continue;
            float t = clampf(ov->clips[i].time, ob->clip->start, ob->clip->end);
            if (ov->additive) {
                kly_pose_reset(&s->otmp, s->rig);
                kly_clip_sample(ob->b, t, &s->otmp, ob->cursors);
                kly_pose_reset(&s->oref, s->rig);
                kly_clip_sample(ob->b, ob->clip->start, &s->oref, ob->cursors);
                kly_pose_make_additive(&s->omix, &s->otmp, &s->oref);
                kly_pose_add(&s->pose, &s->pose, &s->omix, ov->weight * w, NULL);
                continue;
            }
            if (!any) {
                kly_pose_reset(&s->omix, s->rig);
                kly_clip_sample(ob->b, t, &s->omix, ob->cursors);
            } else {
                kly_pose_reset(&s->otmp, s->rig);
                kly_clip_sample(ob->b, t, &s->otmp, ob->cursors);
                kly_pose_blend(&s->omix, &s->omix, &s->otmp, w / (total + w), NULL);
            }
            any = true;
            total += w;
        }
        if (any) kly_pose_blend(&s->pose, &s->pose, &s->omix, ov->weight * (total < 1.0f ? total : 1.0f), NULL);
    }
}

bool kly_anim_set_overlay(KlyAnim *a, KlyEntity e, uint32_t slot, float weight, bool additive,
                          const KlyAnimOverlayClip *clips, uint32_t count) {
    if (!e || count > KLY_ANIM_MAX_OVERLAY_CLIPS || (count && !clips) || !isfinite(weight)) return false;
    Overlay ov = { e, slot, weight, additive, { { 0 } }, count };
    for (uint32_t i = 0; i < count; i++) {
        ov.clips[i] = clips[i];
        if (!isfinite(ov.clips[i].time)) ov.clips[i].time = 0.0f;
        if (!isfinite(ov.clips[i].weight)) ov.clips[i].weight = 0.0f;
    }
    kly_vec_foreach(Overlay, p, &a->pending) if (p->e == e && p->slot == slot) {
        *p = ov;
        return true;
    }
    kly_vec_push(&a->pending, ov);
    return true;
}

void kly_anim_clear_overlays(KlyAnim *a) { kly_vec_clear(&a->pending); }

/* Job: advance, sample, constraints (writes only into its own state). */
static void sample_state(KlyAnim *a, RigState *s) {
    float dt = a->dt;
    s->finished = false;
    s->wraps = 0;
    s->root_delta = kly_transform_identity();
    float t = s->time, nt = t;
    const KlyClip *c = s->clip;
    if (s->animator) {
        kly_vec_clear(&s->events);
    } else if (c && s->playing) {
        float dur = c->end - c->start;
        nt = t + dt * s->speed;
        if (s->loop && dur > 0.0f) {
            float k = floorf((nt - c->start) / dur);
            if (k != 0.0f) {
                nt -= k * dur;
                if (nt < c->start) nt = c->start;
                if (nt > c->end) nt = c->end;
                s->wraps = (int32_t)KLY_CLAMP(k, -1000000.0f, 1000000.0f);
            }
        } else {
            if (nt >= c->end && s->speed > 0) nt = c->end, s->finished = true;
            if (nt <= c->start && s->speed < 0) nt = c->start, s->finished = true;
            if (nt > c->end) nt = c->end;
            if (nt < c->start) nt = c->start;
        }
        collect_events(s, t, nt, s->wraps, s->fresh);
        if (s->binding && s->root_flags) s->root_delta = kly_clip_root_motion(s->binding, t, nt, s->wraps);
    } else {
        kly_vec_clear(&s->events);
    }
    s->new_time = nt;
    kly_pose_copy(&s->prev, &s->pose);
    if (s->driven) return;
    kly_pose_reset(&s->pose, s->rig);
    if (s->animator) animator_eval(s->animator, dt, &s->pose, &s->root_delta);
    else if (s->binding) kly_clip_sample(s->binding, nt, &s->pose, s->cursors);
    if (s->overlays.len) apply_overlays(s);
    for (uint32_t i = 0; i < s->morph_override_count && i < s->pose.morph_count; i++)
        if (!isnan(s->morph_override[i])) s->pose.morphs[i] = s->morph_override[i], s->pose.written[s->pose.bone_count + i] = 1;
    if (s->skel) kly_pose_model(s->skel, &s->pose, s->model);
    if (s->setup) {
        uint32_t k = 0;
        for (uint32_t i = 0; i < s->setup->drivers.len; i++) {
            double v;
            const KlyDriver *d = &s->setup->drivers.data[i];
            const KlyDriverInput *in = k + d->vars.len <= s->dinput_count ? &s->dinputs[k] : NULL;
            k += d->vars.len;
            if (kly_driver_eval(d, s->rig, &s->pose, s->skel ? s->model : NULL, in, &v))
                kly_pose_write_channel(s->rig, &s->pose, d->path, d->index, (float)v);
        }
        if (s->skel) {
            kly_pose_model(s->skel, &s->pose, s->model);
            KlyConstraintEnv env = { .targets = s->targets, .target_count = s->target_count, .splines = s->splines,
                                     .spline_count = s->spline_count, .world = &s->world,
                                     .captured = s->captured_count ? s->captured : NULL, .captured_count = s->captured_count };
            kly_constraints_eval(s->skel, s->setup->constraints.data, s->setup->constraints.len, &env, &s->pose, s->model);
        }
    }
    if (s->fresh) kly_pose_copy(&s->prev, &s->pose);
}

static void sample_range(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    KlyAnim *a = ctx;
    for (uint32_t i = begin; i < end; i++) sample_state(a, a->states.data[i]);
}

/* Main thread: ECS writes in entity order. */
static void apply_state(KlyAnim *a, RigState *s) {
    KlyAnimator *ac = s->animator ? kly_get_mut(a->ecs, s->e, KlyAnimator) : NULL;
    if (ac) animator_push(s->animator, ac);
    /* new first-evaluation captures are kept on the rig (saved, digested) */
    if (s->captured_count && memcmp(s->captured, s->captured_before, sizeof(float) * s->captured_count) != 0) {
        KlyAnimRig *rc = kly_get_mut(a->ecs, s->e, KlyAnimRig);
        if (rc) {
            kly_vec_resize(&rc->captured, s->captured_count);
            memcpy(rc->captured.data, s->captured, sizeof(float) * s->captured_count);
            rc->captured_setup = s->setup_id;
        }
    }
    KlyAnimPlayer *pc = s->animator ? NULL : kly_get_mut(a->ecs, s->e, KlyAnimPlayer);
    if (pc && s->clip) {
        pc->time = s->new_time;
        pc->loops += s->wraps;
        if (s->finished) pc->finished = true;
        else if (s->playing && s->wraps) pc->finished = false;
    }
    if (s->has_root) {
        KlyTransform *t = kly_get_mut(a->ecs, s->e, KlyTransform);
        if (t) {
            t->pos = kly_v3_add(t->pos, kly_quat_rotate(t->rot, kly_v3_mul(t->scale, s->root_delta.pos)));
            t->rot = kly_quat_norm(kly_quat_mul(t->rot, s->root_delta.rot));
        }
    }
    /* property slots */
    uint32_t base = s->pose.bone_count + s->pose.morph_count;
    for (uint32_t i = 0; i < kly_rig_slot_count(s->rig) && i < s->slot_cap; i++) {
        const KlySlot *sl = kly_rig_slot(s->rig, i);
        SlotTarget *st = &s->slots[i];
        if (sl->first + sl->width > s->pose.prop_count) continue;
        bool any = false;
        for (uint32_t k = 0; k < sl->width; k++) any |= s->pose.written[base + sl->first + k] != 0;
        if (!any) continue;
        if (!st->entity || !kly_entity_alive(a->ecs, st->entity)) {
            st->entity = resolve_entity(a, s->e, sl->entity_path);
            if (!st->entity) continue;
            if (sl->kind == KLY_SLOT_PROPERTY && !resolve_field(a, sl->property, sl->index, st)) continue;
        }
        const float *v = &s->pose.props[sl->first];
        const uint8_t *w = &s->pose.written[base + sl->first];
        switch (sl->kind) {
        case KLY_SLOT_TRANSFORM: {
            KlyTransform *t = kly_get_mut(a->ecs, st->entity, KlyTransform);
            if (!t) break;
            float *dst = &t->pos.x;
            for (int k = 0; k < 3; k++)
                if (w[k]) dst[k] = v[k];
            dst = &t->rot.x;
            bool rot = false;
            for (int k = 0; k < 4; k++)
                if (w[3 + k]) dst[k] = v[3 + k], rot = true;
            if (rot) t->rot = kly_quat_norm(t->rot);
            dst = &t->scale.x;
            for (int k = 0; k < 3; k++)
                if (w[7 + k]) dst[k] = v[7 + k];
            break;
        }
        case KLY_SLOT_EULER: {
            KlyTransform *t = kly_get_mut(a->ecs, st->entity, KlyTransform);
            if (t) t->rot = kly_quat_from_euler(kly_v3(v[0], v[1], v[2]), (KlyRotationMode)sl->rotation_mode);
            break;
        }
        case KLY_SLOT_VISIBLE: {
            KlyVisibility *vis = kly_ensure(a->ecs, st->entity, KlyVisibility);
            if (vis) vis->visible = v[0] > 0.5f;
            break;
        }
        case KLY_SLOT_FLIPBOOK: {
            KlyFlipbook *fb = kly_ensure(a->ecs, st->entity, KlyFlipbook);
            if (!fb) break;
            float fv = v[0] + 0.5f;
            fb->frame = !(fv >= 1.0f) ? 0u : fv >= 4.0e9f ? UINT32_MAX : (uint32_t)fv;
            if (s->clip && s->clip->flipbook.len) {
                const KlyFlipbookFrame *fr = &s->clip->flipbook.data[KLY_MIN(fb->frame, s->clip->flipbook.len - 1)];
                fb->model = fr->model, fb->mesh = fr->mesh, fb->material = fr->material, fb->image = fr->image;
            }
            break;
        }
        default: {
            uint8_t *p = kly_get_mut_id(a->ecs, st->entity, st->component);
            if (!p || !st->ok) break;
            double val = sl->discrete ? floor((double)v[0] + 0.5) : (double)v[0];
            kly_prim_set_f64(st->prim, p + st->offset, val);
            break;
        }
        }
    }
    for (uint32_t i = 0; i < s->events.len && s->clip; i++) {
        const KlyClipEvent *ev = &s->clip->events.data[s->events.data[i].event];
        kly_vec_push(&a->events, ((KlyAnimEvent){ s->e, s->clip_id, ev->name, ev->payload, ev->value, ev->time, 1.0f }));
    }
    if (s->animator) {
        uint32_t n;
        const AnimatorEvent *evs = animator_events(s->animator, &n);
        for (uint32_t i = 0; i < n; i++) {
            const KlyClip *clip = kly_anim_library_clip(a->lib, evs[i].clip);
            if (!clip || evs[i].event >= clip->events.len) continue;
            const KlyClipEvent *ev = &clip->events.data[evs[i].event];
            kly_vec_push(&a->events, ((KlyAnimEvent){ s->e, evs[i].clip, ev->name, ev->payload, ev->value, ev->time,
                                                      evs[i].weight }));
        }
    }
    s->fresh = false;
}

/* Follow-path entities (no rig needed): placed after the players so an
 * animated offset applies this tick. */
static void follow_paths(KlyAnim *a) {
    KlyIter it = kly_query_iter(a->ecs, a->q_path);
    while (kly_query_next(&it)) {
        const KlyFollowPath *fp = kly_field(&it, KlyFollowPath, 0);
        KlyTransform *t = kly_field(&it, KlyTransform, 1);
        for (uint32_t i = 0; i < it.count; i++) {
            const KlySpline *sp = kly_anim_library_spline(a->lib, fp[i].spline);
            if (!sp) continue;
            KlyVec3 pos, tan, up;
            kly_spline_eval(sp, fp[i].offset, &pos, &tan, &up);
            t[i].pos = pos;
            if (fp[i].follow) {
                KlyQuat q1 = kly_quat_from_to(kly_v3(0, 0, -1), tan);
                KlyVec3 lu = kly_quat_rotate(q1, kly_v3(0, 1, 0));
                KlyVec3 lp = kly_v3_sub(lu, kly_v3_scale(tan, kly_v3_dot(lu, tan)));
                KlyQuat q2 = kly_v3_len2(lp) > 1e-12f ? kly_quat_from_to(lp, up) : kly_quat_identity();
                t[i].rot = kly_quat_norm(kly_quat_mul(q2, q1));
            }
        }
    }
}

void kly_anim_tick(KlyAnim *a, float dt) {
    a->dt = dt;
    kly_vec_clear(&a->events);
    sync_states(a);
    uint64_t gen = kly_anim_library_generation(a->lib);
    for (uint32_t i = 0; i < a->states.len; i++) {
        RigState *s = a->states.data[i];
        const KlyAnimRig *rc = kly_get(a->ecs, s->e, KlyAnimRig);
        const KlyAnimPlayer *pc = kly_get(a->ecs, s->e, KlyAnimPlayer);
        const KlyAnimator *ac = kly_get(a->ecs, s->e, KlyAnimator);
        uint64_t skel = rc ? rc->skeleton : 0, setup = rc ? rc->setup : 0, clip = pc ? pc->clip : 0;
        int32_t rb = ac ? ac->root_bone : pc ? pc->root_bone : -1;
        uint32_t rf = ac ? ac->root_motion : pc ? pc->root_motion : 0;
        uint64_t graph = ac ? ac->graph : 0;
        if (!s->rig || s->lib_gen != gen || s->skeleton_id != skel || s->setup_id != setup || s->clip_id != clip ||
            s->root_bone != rb || s->root_flags != rf || s->graph_id != graph || (ac != NULL) != (s->animator != NULL))
            rebind(a, s, rc, pc);
        const KlyTransform *et = kly_get(a->ecs, s->e, KlyTransform);
        s->world = et ? kly_transform_matrix(*et) : kly_mat4_identity();
        if (s->captured_count) {
            /* captures from the component (a load resumes them), else none yet */
            bool have = rc && rc->captured_setup == s->setup_id && rc->captured.len == s->captured_count;
            for (uint32_t k = 0; k < s->captured_count; k++) s->captured[k] = have ? rc->captured.data[k] : NAN;
            memcpy(s->captured_before, s->captured, sizeof(float) * s->captured_count);
        }
        if (s->setup && s->dinput_count) driver_inputs(a, s);
        s->time = pc ? pc->time : 0.0f;
        s->speed = pc ? pc->speed : 0.0f;

        s->playing = pc && pc->playing && !pc->finished;
        s->loop = pc && pc->loop;
        if (pc && pc->finished && pc->loop) s->playing = pc->playing;
    }
    distribute_overlays(a);
    for (uint32_t i = 0; i < a->states.len; i++) {
        RigState *s = a->states.data[i];
        if (!s->animator) continue;
        KlyAnimator *ac = kly_get_mut(a->ecs, s->e, KlyAnimator);
        if (ac) animator_pull(s->animator, ac);
    }
    if (a->jobs && a->states.len > a->grain) kly_job_parallel_for(a->jobs, a->states.len, a->grain, sample_range, a);
    else sample_range(a, 0, a->states.len, 0);
    for (uint32_t i = 0; i < a->states.len; i++) apply_state(a, a->states.data[i]);
    follow_paths(a);
}

/* ---- accessors ---- */

const KlyAnimEvent *kly_anim_events(const KlyAnim *a, uint32_t *count) {
    *count = a->events.len;
    return a->events.data;
}

KlyTransform kly_anim_root_motion(const KlyAnim *a, KlyEntity e) {
    const RigState *s = state_of(a, e);
    return s ? s->root_delta : kly_transform_identity();
}

const KlyPose *kly_anim_pose(const KlyAnim *a, KlyEntity e) {
    const RigState *s = state_of(a, e);
    return s && s->rig ? &s->pose : NULL;
}

const KlyRig *kly_anim_rig(const KlyAnim *a, KlyEntity e) {
    const RigState *s = state_of(a, e);
    return s ? s->rig : NULL;
}

const KlyMat4 *kly_anim_bone_models(const KlyAnim *a, KlyEntity e, uint32_t *count) {
    const RigState *s = state_of(a, e);
    *count = s ? kly_skeleton_bone_count(s->skel) : 0;
    return s && s->skel ? s->model : NULL;
}

bool kly_anim_bone_model(const KlyAnim *a, KlyEntity e, uint32_t bone, KlyMat4 *out) {
    const RigState *s = state_of(a, e);
    if (!s || !s->skel || bone >= kly_skeleton_bone_count(s->skel)) return false;
    *out = s->model[bone];
    return true;
}

bool kly_anim_set_bone_model(KlyAnim *a, KlyEntity e, uint32_t bone, KlyMat4 m) {
    RigState *s = state_of(a, e);
    if (!s || !s->skel || bone >= kly_skeleton_bone_count(s->skel)) return false;
    kly_pose_set_model(s->skel, &s->pose, s->model, bone, m);
    s->model[bone] = m;
    kly_pose_model_children(s->skel, &s->pose, bone, s->model);
    return true;
}

void kly_anim_set_driven(KlyAnim *a, KlyEntity e, bool driven) {
    RigState *s = state_of(a, e);
    if (s) s->driven = driven;
}

bool kly_anim_set_morph(KlyAnim *a, KlyEntity e, const char *name, float weight) {
    RigState *s = state_of(a, e);
    if (!s || !s->rig) return false;
    uint32_t i = kly_rig_add_morph(s->rig, name);
    if (i >= s->morph_override_count) {
        s->morph_override = (float *)kly_realloc(s->morph_override, sizeof(float) * (i + 1));
        for (uint32_t k = s->morph_override_count; k <= i; k++) s->morph_override[k] = NAN;
        s->morph_override_count = i + 1;
        kly_pose_resize(&s->pose, s->rig);
        kly_pose_resize(&s->prev, s->rig);
        kly_pose_resize(&s->present, s->rig);
    }
    s->morph_override[i] = weight;
    return true;
}

bool kly_anim_set_target(KlyAnim *a, KlyEntity e, uint32_t index, KlyMat4 m) {
    RigState *s = state_of(a, e);
    if (!s || index >= s->target_count) return false;
    s->targets[index] = m;
    return true;
}

uint32_t kly_anim_rig_count(const KlyAnim *a) { return a->states.len; }

uint64_t kly_anim_state_hash(const KlyAnim *a) {
    uint64_t h = 0x616e696dull;
    for (uint32_t i = 0; i < a->states.len; i++) {
        const RigState *s = a->states.data[i];
        h = kly_hash_combine(h, kly_entity_guid(a->ecs, s->e) ? kly_entity_guid(a->ecs, s->e) : kly_entity_index(s->e));
        h = kly_pose_hash(&s->pose, h);
        float f[2] = { s->new_time, (float)s->wraps };
        h = kly_hash_bytes(f, sizeof f, h);
        uint32_t mb = s->skel ? kly_skeleton_bone_count(s->skel) : 0;
        if (mb) h = kly_hash_bytes(s->model, sizeof(KlyMat4) * mb, h);
    }
    for (uint32_t i = 0; i < a->events.len; i++) {
        const KlyAnimEvent *ev = &a->events.data[i];
        h = kly_hash_combine(h, kly_entity_index(ev->entity));
        h = kly_hash_bytes(ev->name, strlen(ev->name), h);
        h = kly_hash_bytes(&ev->time, sizeof ev->time, h);
    }
    return h;
}

/* ---- presentation ---- */

static void sync_meshes(KlyAnim *a) {
    kly_vec_foreach(MeshState *, m, &a->meshes)(*m)->seen = false;
    uint64_t gen = kly_anim_library_generation(a->lib);
    KlyIter it = kly_query_iter(a->ecs, a->q_mesh);
    while (kly_query_next(&it)) {
        const KlySkinnedMesh *sm = kly_field(&it, KlySkinnedMesh, 0);
        for (uint32_t i = 0; i < it.count; i++) {
            KlyEntity e = it.entities[i];
            uint64_t v;
            MeshState *m;
            if (kly_map_get(&a->mesh_by_entity, e, &v)) {
                m = a->meshes.data[v - 1];
            } else {
                m = KLY_NEW(MeshState);
                m->e = e;
                kly_vec_push(&a->meshes, m);
                kly_map_set(&a->mesh_by_entity, e, a->meshes.len);
            }
            m->seen = true;
            KlyEntity rig = sm[i].rig ? (KlyEntity)sm[i].rig : e;
            const RigState *rs = state_of(a, rig);
            if (rs && rs->lib_gen != gen) continue; /* rebinds at the next tick */
            if (m->mesh_id != sm[i].mesh || m->lib_gen != gen || m->rig != rig || !m->mesh) {
                m->mesh_id = sm[i].mesh;
                m->lib_gen = gen;
                m->rig = rig;
                m->mesh = kly_anim_library_mesh(a->lib, m->mesh_id);
                kly_free(m->joint_bones);
                kly_free(m->morph_map);
                kly_free(m->palette);
                kly_free(m->weights);
                m->joint_bones = NULL, m->morph_map = NULL, m->palette = NULL, m->weights = NULL;
                m->joint_count = m->morph_count = 0;
                if (m->mesh) {
                    uint32_t jc = KLY_MAX(kly_anim_mesh_joint_count(m->mesh), 1u);
                    m->joint_count = jc;
                    m->joint_bones = KLY_NEW_ARRAY(uint32_t, jc);
                    m->palette = KLY_NEW_ARRAY(KlyMat4, jc);
                    for (uint32_t k = 0; k < jc; k++) m->palette[k] = kly_mat4_identity();
                    m->morph_count = kly_anim_mesh_morph_count(m->mesh);
                    m->morph_map = KLY_NEW_ARRAY(int32_t, m->morph_count ? m->morph_count : 1);
                    m->weights = KLY_NEW_ARRAY(float, m->morph_count ? m->morph_count : 1);
                }
            }
            if (m->mesh && rs) {
                if (rs->skel) kly_anim_mesh_bind_joints(m->mesh, rs->skel, m->joint_bones);
                for (uint32_t k = 0; k < m->morph_count; k++)
                    m->morph_map[k] = kly_rig_find_morph(rs->rig, kly_anim_mesh_morph(m->mesh, k)->name);
            }
        }
    }
    uint32_t n = 0;
    for (uint32_t i = 0; i < a->meshes.len; i++) {
        MeshState *m = a->meshes.data[i];
        if (m->seen) a->meshes.data[n++] = m;
        else mesh_state_free(m);
    }
    a->meshes.len = n;
    if (n > 1) qsort(a->meshes.data, n, sizeof(MeshState *), cmp_mesh);
    kly_map_clear(&a->mesh_by_entity);
    for (uint32_t i = 0; i < n; i++) kly_map_set(&a->mesh_by_entity, a->meshes.data[i]->e, i + 1);
}

static void present_range(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    KlyAnim *a = ctx;
    for (uint32_t i = begin; i < end; i++) {
        RigState *s = a->states.data[i];
        /* a library change (hot reload) since the last tick: its skeleton
         * may be gone; the next tick rebinds, until then keep the last frame */
        if (!s->rig || s->lib_gen != a->present_gen) continue;
        kly_pose_blend(&s->present, &s->prev, &s->pose, a->alpha, NULL);
        if (s->skel) kly_pose_model(s->skel, &s->present, s->present_model);
    }
}

void kly_anim_present(KlyAnim *a, float alpha) {
    a->alpha = alpha < 0 ? 0 : alpha > 1 ? 1 : alpha;
    a->present_gen = kly_anim_library_generation(a->lib);
    if (a->jobs && a->states.len > a->grain) kly_job_parallel_for(a->jobs, a->states.len, a->grain, present_range, a);
    else present_range(a, 0, a->states.len, 0);
    sync_meshes(a);
    for (uint32_t i = 0; i < a->meshes.len; i++) {
        MeshState *m = a->meshes.data[i];
        const RigState *rs = state_of(a, m->rig);
        if (!m->mesh || !rs || rs->lib_gen != a->present_gen) continue;
        if (rs->skel) {
            const KlyBone *bones = kly_skeleton_bones(rs->skel);
            uint32_t jc = kly_anim_mesh_joint_count(m->mesh);
            const KlyMat4 *ibm = kly_anim_mesh_inverse_binds(m->mesh);
            for (uint32_t j = 0; j < jc; j++) {
                uint32_t b = m->joint_bones[j];
                m->palette[j] = kly_mat4_mul(rs->present_model[b], ibm ? ibm[j] : bones[b].rest_model_inverse);
            }
            if (!jc) m->palette[0] = kly_mat4_identity();
        } else {
            m->palette[0] = kly_mat4_identity();
        }
        for (uint32_t k = 0; k < m->morph_count; k++) {
            int32_t ri = m->morph_map[k];
            m->weights[k] = ri >= 0 && (uint32_t)ri < rs->present.morph_count ? rs->present.morphs[ri]
                                                                             : kly_anim_mesh_morph(m->mesh, k)->default_weight;
            if (ri >= 0 && (uint32_t)ri < rs->present.morph_count && !rs->present.written[rs->present.bone_count + ri])
                m->weights[k] = kly_anim_mesh_morph(m->mesh, k)->default_weight;
        }
    }
}

const KlyMat4 *kly_anim_present_models(const KlyAnim *a, KlyEntity e, uint32_t *count) {
    const RigState *s = state_of(a, e);
    *count = s ? kly_skeleton_bone_count(s->skel) : 0;
    return s && s->skel ? s->present_model : NULL;
}

const KlyMat4 *kly_anim_palette_of(const KlyAnim *a, KlyEntity e, uint32_t *count) {
    uint64_t v;
    if (!kly_map_get(&a->mesh_by_entity, e, &v)) {
        *count = 0;
        return NULL;
    }
    const MeshState *m = a->meshes.data[v - 1];
    *count = m->mesh ? m->joint_count : 0;
    return m->mesh ? m->palette : NULL;
}

const float *kly_anim_morphs_of(const KlyAnim *a, KlyEntity e, uint32_t *count) {
    uint64_t v;
    if (!kly_map_get(&a->mesh_by_entity, e, &v)) {
        *count = 0;
        return NULL;
    }
    const MeshState *m = a->meshes.data[v - 1];
    *count = m->mesh ? m->morph_count : 0;
    return m->mesh ? m->weights : NULL;
}

/* ---- animators: parameters, inspection, preview, live debugging ---- */

static KlyAnimParamValue *find_param(KlyAnimator *c, const char *name) {
    kly_vec_foreach(KlyAnimParamValue, p, &c->params) if (p->name && strcmp(p->name, name) == 0) return p;
    return NULL;
}

bool kly_animator_set(KlyEcs *ecs, KlyEntity e, const char *param, float value) {
    KlyAnimator *c = kly_get_mut(ecs, e, KlyAnimator);
    KlyAnimParamValue *p = c && param ? find_param(c, param) : NULL;
    if (!p || !isfinite(value)) return false;
    p->value = value;
    return true;
}

bool kly_animator_get(const KlyEcs *ecs, KlyEntity e, const char *param, float *out) {
    const KlyAnimator *c = kly_get(ecs, e, KlyAnimator);
    if (!c || !param) return false;
    kly_vec_foreach(const KlyAnimParamValue, p, &c->params) if (p->name && strcmp(p->name, param) == 0) {
        *out = p->value;
        return true;
    }
    return false;
}

/* The component, with its params and layers initialised for its graph. */
static KlyAnimator *ready_animator(KlyAnim *a, KlyEntity e, const KlyAnimGraph **out_g) {
    KlyAnimator *c = kly_get_mut(a->ecs, e, KlyAnimator);
    const KlyAnimGraph *g = c ? kly_anim_library_graph(a->lib, c->graph) : NULL;
    if (!g) return NULL;
    if (c->layers.len != g->layers.len || c->params.len != g->params.len || c->ready != kly_anim_graph_hash(g))
        animator_init_component(c, g);
    if (out_g) *out_g = g;
    return c;
}

bool kly_animator_init(KlyAnim *a, KlyEntity e) { return ready_animator(a, e, NULL) != NULL; }

uint32_t kly_animator_inspect(const KlyAnim *a, KlyEntity e, KlyAnimLayerInfo *out, uint32_t cap) {
    const KlyAnimator *c = kly_get(a->ecs, e, KlyAnimator);
    const KlyAnimGraph *g = c ? kly_anim_library_graph(a->lib, c->graph) : NULL;
    if (!g || c->layers.len != g->layers.len) return 0;
    for (uint32_t i = 0; i < c->layers.len && i < cap; i++) {
        const KlyAnimLayerState *ls = &c->layers.data[i];
        KlyAnimLayerInfo *o = &out[i];
        memset(o, 0, sizeof *o);
        o->name = g->layers.data[i].name;
        o->weight = i == 0 ? 1.0f : ls->weight;
        o->state = ls->state;
        o->state_name = ls->state < g->states.len ? g->states.data[ls->state].name : "";
        o->time = ls->time;
        o->transition = ls->transition;
        o->frozen = ls->frozen;
        if (ls->frozen) kly_vec_foreach(const KlyAnimFrozenLink, fl, &c->frozen_links) o->frozen_links += fl->layer == i;
        bool in = ls->transition >= 0;
        o->next_state = in ? ls->next_state : KLY_ANIM_NONE;
        o->next_state_name = in && ls->next_state < g->states.len ? g->states.data[ls->next_state].name : NULL;
        o->next_time = in ? ls->next_time : 0.0f;
        o->progress = in ? (ls->duration > 0.0f ? KLY_MIN(ls->elapsed / ls->duration, 1.0f) : 1.0f) : 0.0f;
    }
    return c->layers.len;
}

bool kly_animator_play(KlyAnim *a, KlyEntity e, uint32_t layer, const char *state, float time) {
    const KlyAnimGraph *g;
    KlyAnimator *c = ready_animator(a, e, &g);
    if (!c || layer >= g->layers.len || !isfinite(time)) return false;
    uint32_t src = g->layers.data[layer].sync != KLY_ANIM_NONE ? g->layers.data[layer].sync : layer;
    uint32_t s = kly_anim_graph_find_state(g, src, state);
    if (s == KLY_ANIM_NONE) return false;
    KlyAnimLayerState *ls = &c->layers.data[src];
    float w = ls->weight;
    memset(ls, 0, sizeof *ls);
    ls->state = s;
    ls->time = time;
    ls->transition = -1;
    ls->next_state = ls->frozen_state = ls->frozen_next = KLY_ANIM_NONE;
    ls->weight = w;
    return true;
}

bool kly_animator_cross_fade(KlyAnim *a, KlyEntity e, uint32_t layer, const char *state, float duration_s, float offset) {
    const KlyAnimGraph *g;
    KlyAnimator *c = ready_animator(a, e, &g);
    if (!c || layer >= g->layers.len || !(duration_s >= 0.0f) || !isfinite(offset)) return false;
    uint32_t src = g->layers.data[layer].sync != KLY_ANIM_NONE ? g->layers.data[layer].sync : layer;
    uint32_t s = kly_anim_graph_find_state(g, src, state);
    if (s == KLY_ANIM_NONE) return false;
    KlyAnimLayerState *ls = &c->layers.data[src];
    if (ls->transition >= 0) { /* fading from a blend freezes it, as an interruption does */
        float w = ls->duration > 0.0f ? KLY_MIN(ls->elapsed / ls->duration, 1.0f) : 1.0f;
        if (ls->frozen) {
            /* a frozen blend: chain one more snapshot (the oldest pair collapses when full) */
            uint32_t n = 0, first = UINT32_MAX;
            for (uint32_t i = 0; i < c->frozen_links.len; i++)
                if (c->frozen_links.data[i].layer == src) n++, first = first == UINT32_MAX ? i : first;
            if (n >= KLY_ANIM_MAX_FROZEN_LINKS) {
                const KlyAnimFrozenLink *o = &c->frozen_links.data[first];
                if (ls->frozen_weight >= 0.5f) ls->frozen_state = ls->frozen_next, ls->frozen_time = ls->frozen_next_time;
                ls->frozen_next = o->state, ls->frozen_next_time = o->time, ls->frozen_weight = o->weight;
                kly_vec_remove_at(&c->frozen_links, first);
            }
            kly_vec_push(&c->frozen_links, ((KlyAnimFrozenLink){ src, ls->next_state, ls->next_time, w }));
        } else {
            ls->frozen = true;
            ls->frozen_state = ls->state, ls->frozen_time = ls->time;
            ls->frozen_next = ls->next_state, ls->frozen_next_time = ls->next_time;
            ls->frozen_weight = w;
        }
    }
    ls->transition = KLY_ANIM_CROSS_FADE;
    ls->next_state = s;
    ls->next_time = offset;
    ls->elapsed = 0.0f;
    ls->duration = duration_s;
    return true;
}

uint32_t kly_animator_motion_weights(const KlyAnim *a, KlyEntity e, float *out, uint32_t cap) {
    const RigState *s = state_of(a, e);
    if (!s || !s->animator) return 0;
    uint32_t n;
    const float *w = animator_motion_weights(s->animator, &n);
    for (uint32_t i = 0; i < n && i < cap; i++) out[i] = w[i];
    return n;
}

uint32_t kly_animator_debug(const KlyAnim *a, KlyEntity e, uint64_t frame, KlyGraphDebugReport *out, uint32_t cap) {
    const KlyAnimator *c = kly_get(a->ecs, e, KlyAnimator);
    const KlyAnimGraph *g = c ? kly_anim_library_graph(a->lib, c->graph) : NULL;
    if (!g || c->layers.len != g->layers.len) return 0;
    uint32_t n = 0;
#define REPORT(node_, pin_, kind_, i_, f_)                                                                  \
    do {                                                                                                    \
        if ((node_) && n < cap)                                                                             \
            out[n++] = (KlyGraphDebugReport){ frame, (node_), (pin_), { (kind_), (i_), { (f_), 0, 0, 0 } } }; \
    } while (0)
    for (uint32_t i = 0; i < c->layers.len; i++) {
        const KlyAnimLayerState *ls = &c->layers.data[i];
        if (i == 0 || ls->weight > 0.0f) REPORT(g->layers.data[i].node, NULL, KLY_GRAPH_VALUE_NONE, 0, 0.0f);
        if (ls->state < g->states.len) REPORT(g->states.data[ls->state].node, NULL, KLY_GRAPH_VALUE_NONE, 0, 0.0f);
        if (ls->transition >= 0 && (uint32_t)ls->transition < g->transitions.len) {
            float p = ls->duration > 0.0f ? KLY_MIN(ls->elapsed / ls->duration, 1.0f) : 1.0f;
            uint32_t tn = g->transitions.data[ls->transition].node;
            REPORT(tn, NULL, KLY_GRAPH_VALUE_NONE, 0, 0.0f);
            REPORT(tn, "progress", KLY_GRAPH_VALUE_FLOAT, 0, p);
        }
        if (ls->transition >= 0 && ls->next_state < g->states.len)
            REPORT(g->states.data[ls->next_state].node, NULL, KLY_GRAPH_VALUE_NONE, 0, 0.0f);
    }
    for (uint32_t i = 0; i < g->params.len && i < c->params.len; i++) {
        const KlyAnimParamDef *d = &g->params.data[i];
        float v = c->params.data[i].value;
        if (d->type == KLY_ANIM_PARAM_FLOAT) REPORT(d->node, "value", KLY_GRAPH_VALUE_FLOAT, 0, v);
        else if (d->type == KLY_ANIM_PARAM_INT)
            REPORT(d->node, "value", KLY_GRAPH_VALUE_INT, (int64_t)floor(KLY_CLAMP((double)v, -1e15, 1e15) + 0.5), 0.0f);
        else REPORT(d->node, "value", KLY_GRAPH_VALUE_BOOL, v != 0.0f, 0.0f);
    }
    const RigState *s = state_of(a, e);
    if (s && s->animator) {
        uint32_t mc;
        const float *w = animator_motion_weights(s->animator, &mc);
        for (uint32_t i = 0; i < mc && i < g->motions.len; i++)
            if (w[i] > 0.0f) {
                REPORT(g->motions.data[i].node, NULL, KLY_GRAPH_VALUE_NONE, 0, 0.0f);
                REPORT(g->motions.data[i].node, "weight", KLY_GRAPH_VALUE_FLOAT, 0, w[i]);
            }
    }
#undef REPORT
    return n;
}
