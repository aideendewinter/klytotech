/* The ECS layer of animation: components, per-entity rig state, the
 * Anim.tick system (parallel sampling, merge in entity order), events,
 * root motion, channel application through reflection, presentation
 * interpolation and skinning palettes (see anim.h). */
#include "anim_internal.h"

#include "kly/save.h"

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
typedef KlyVec(Overlay) OverlayVec;

/* A clip an overlay played on this rig, bound once. */
typedef struct OverlayBind {
    uint64_t clip_id;
    const KlyClip *clip;
    KlyClipBinding *b;
    uint32_t *cursors;
} OverlayBind;

/* Bytes [off, off + len) of a component of an entity that a rig writes or
 * reads (driver chains); len ACCESS_ALL = the whole component. */
typedef struct AccessKey {
    KlyEntity e;
    KlyId comp;
    uint32_t off, len;
    uint32_t state;
    /* writes: bytes the rig doesn't write but reads while it writes (root
     * motion's scale): they order the rig's ECS writes against other rigs'
     * writes of its level, not readers */
    bool conflict;
} AccessKey;
#define ACCESS_ALL UINT32_MAX
typedef KlyVec(AccessKey) AccessVec;
typedef KlyVec(KlyAnimEvent) AnimEventVec;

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
    KlyEntity *tents;        /* per target: the entity its name names this tick (0 = none: kept as set) */
    KlyMat4 world;           /* rig model -> zone frame (the entity's KlyTransform) at the tick's start */
    const KlySpline **splines; /* the setup's follow-path splines (library) */
    uint32_t spline_count;
    float *captured, *captured_before; /* first-evaluation captures, per setup constraint */
    uint32_t captured_count;
    KlyDriverInput *dinputs; /* entity inputs of every driver variable (drivers in order) */
    KlyEntity (*dents)[2];   /* per variable: the entities it reads (resolved once per tick) */
    uint32_t dinput_count;
    uint32_t level;          /* dependency level of this tick (driver chains) */
    /* This tick: its writes overlap another rig's of its level or add a
     * component (applied on the main thread, in entity order, after the
     * level's jobs); it was cut from a cycle (inputs read on the main
     * thread before the level's jobs, so a partner of its level can't
     * have written them yet). Everything else of a level runs in its jobs:
     * inputs, sampling and the ECS writes. */
    bool apply_main, inputs_main;
    AnimEventVec out_events; /* this tick's events, gathered in entity order */
    float *morph_override;   /* per rig morph, NaN = none */
    uint32_t morph_override_count;
    SlotTarget *slots;
    uint32_t slot_cap;
    /* driver chains: the props this rig's clip or graph and its drivers
     * write (cached until a rebind or the props grow), and this tick's
     * (those plus its overlays'; NULL for a driven rig: any) */
    uint8_t *wbase, *wtick;
    uint32_t wbase_len, wtick_cap;
    bool wbase_ok;
    const uint8_t *wmask;
    uint32_t wmask_len;
    bool driven, fresh, seen;
    bool snap_prev;          /* restored from a save without its poses: presentation starts from this tick's pose */
    bool pose_restored;      /* restored from a save with its poses (until the tick ends) */
    /* animator (KlyAnimator), replacing the player's clip */
    Animator *animator;
    uint64_t graph_id;
    const KlyAnimGraph *graph;
    /* overlays of this tick (sorted by slot) and their clip bindings */
    OverlayVec overlays;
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

/* ---- saved rig state (kly_anim_attach_save) ----
 * What a rig keeps across ticks that no component holds: its property
 * slots and their rest values (what overlays blend from and leave behind,
 * captured when a slot first binds), whether it has been evaluated (a new
 * rig's first tick fires the events at its start time), game code's
 * settings (driven, morph overrides, unnamed constraint targets, a driven
 * rig's pose) and the overlays queued for the next tick. A load reads them
 * into records keyed by entity GUID, drops every rig state, and applies
 * each record when its rig binds again (until the next tick has run):
 * slots are made again in their saved order before the rig's own bindings
 * add theirs, so props keep their layout, and then take their saved rests. */
typedef struct SavedSlot {
    const char *entity_path, *property; /* interned */
    uint32_t kind, index, rotation_mode, width;
    bool discrete;
    float rest[10];
} SavedSlot;

typedef struct SavedMorph {
    const char *name;        /* interned */
    float weight;
} SavedMorph;

typedef struct RigRecord {
    uint64_t guid;
    bool fresh, driven, has_pose, has_prev;
    KlyVec(SavedSlot) slots;
    KlyVec(SavedMorph) morphs;
    KlyVec(KlyMat4) targets;
    /* the rig's pose: a driven rig's is what game code set (sampling
     * leaves it alone, model matrices too); every rig's is what the frames
     * until its next tick present (version 2), with the previous tick's
     * (has_prev) and the rig's morph names (presentation maps meshes by
     * them) */
    uint32_t bones, morph_count, props, models;
    KlyTransform *local;
    float *mvals, *pvals;
    uint8_t *written;
    KlyMat4 *model;
    KlyTransform *plocal;
    float *pmvals, *ppvals;
    uint8_t *pwritten;
    const char **morph_names; /* interned, morph_count (NULL: unknown) */
    /* presentation between the load and the rig's first tick (scratch) */
    KlyPose present;
    KlyMat4 *present_model;
    uint32_t present_bones;
} RigRecord;
typedef KlyVec(RigRecord) RigRecordVec;

typedef struct SavedOverlay {
    uint64_t guid;
    Overlay ov;
} SavedOverlay;
typedef KlyVec(SavedOverlay) SavedOverlayVec;

/* 1: a driven rig's pose; 2: every rig's pose, the previous tick's and the
 * morph names (presentation after a load) */
#define ANIM_SAVE_VERSION 2u

typedef struct MeshState {
    KlyEntity e;
    uint64_t mesh_id, lib_gen, mesh_rev;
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
    OverlayVec pending;            /* overlays for the next tick */
    KlyMap by_entity;              /* entity -> state + 1 */
    KlyVec(RigState *) states;     /* sorted by entity */
    KlyMap mesh_by_entity;
    KlyVec(MeshState *) meshes;
    KlyVec(KlyAnimEvent) events;
    KlyVec(KlyEntity) scratch;
    /* driver chains: what each rig writes and reads this tick, the
     * evaluation order (by level, then entity) and the cycles broken */
    AccessVec writes;
    AccessVec reads;
    KlyVec(uint32_t) order;       /* state indices, level by level */
    KlyVec(uint32_t) level_first; /* order index where each level starts (+ the end) */
    KlyVec(uint32_t) deps;        /* edges (reader << 32 | writer) */
    KlyVec(uint32_t) indeg;
    KlyVec(KlyEntity) cycles;     /* rigs whose inputs were cut to break a cycle (this tick) */
    KlyMap warned_cycle;          /* entity -> 1: reported */
    uint32_t level_base;          /* sample_range: offset into order */
    float dt, alpha;
    uint64_t present_gen;
    KlySystemId system;
    /* saves: what the last load read (applied as rigs bind again, until the
     * next tick has run) and the overlays queued when it saved (by GUID:
     * their entities may come back with zones the load's settle loads) */
    KlySave *save;
    RigRecordVec restore;
    KlyMap restore_by_guid;        /* guid -> record + 1 */
    SavedOverlayVec restore_overlays;
    bool restoring;
};

static const RigRecord *record_of(const KlyAnim *a, KlyEntity e);
static void restore_rig(KlyAnim *a, RigState *s, const RigRecord *rec);
static void take_restored_overlays(KlyAnim *a);
static void restore_clear(KlyAnim *a);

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
    kly_free(s->tents);
    kly_free(s->splines);
    kly_free(s->captured);
    kly_free(s->captured_before);
    kly_free(s->dinputs);
    kly_free(s->dents);
    kly_free(s->morph_override);
    kly_free(s->slots);
    kly_free(s->wbase);
    kly_free(s->wtick);
    kly_vec_free(&s->events);
    kly_vec_free(&s->out_events);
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
    s->wbase_ok = false;
    uint64_t skel_id = rc ? rc->skeleton : 0;
    const KlySkeleton *skel = skel_id ? kly_anim_library_skeleton(a->lib, skel_id) : NULL;
    if (skel != s->skel || !s->rig) {
        /* morphs set by name (kly_anim_set_morph: expressions from game
         * code) follow the rig to its new skeleton (a re-baked character's)
         * by name, in their old order; the old indices mean nothing there */
        uint32_t keep_n = 0;
        char **keep_name = NULL;
        float *keep_w = NULL;
        if (s->rig && s->morph_override_count) {
            keep_name = KLY_NEW_ARRAY(char *, s->morph_override_count);
            keep_w = KLY_NEW_ARRAY(float, s->morph_override_count);
            for (uint32_t i = 0; i < s->morph_override_count && i < kly_rig_morph_count(s->rig); i++)
                if (!isnan(s->morph_override[i]))
                    keep_name[keep_n] = kly_strdup(kly_rig_morph_name(s->rig, i)), keep_w[keep_n++] = s->morph_override[i];
        }
        kly_rig_destroy(s->rig);
        s->rig = kly_rig_create(&(KlyRigDesc){ skel, NULL, 0 });
        s->skel = skel;
        for (uint32_t i = 0; i < s->morph_override_count; i++) s->morph_override[i] = NAN;
        for (uint32_t k = 0; k < keep_n; k++) {
            uint32_t i = kly_rig_add_morph(s->rig, keep_name[k]);
            if (i >= s->morph_override_count) {
                s->morph_override = (float *)kly_realloc(s->morph_override, sizeof(float) * (i + 1));
                for (uint32_t j = s->morph_override_count; j <= i; j++) s->morph_override[j] = NAN;
                s->morph_override_count = i + 1;
            }
            s->morph_override[i] = keep_w[k];
            kly_free(keep_name[k]);
        }
        kly_free(keep_name);
        kly_free(keep_w);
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
        /* a load: the saved slots first, in their order */
        const RigRecord *rec = record_of(a, s->e);
        if (rec)
            kly_vec_foreach(const SavedSlot, ss, &rec->slots)
                anim_rig_slot_restore(s->rig, ss->kind, ss->entity_path, ss->property, ss->index, ss->rotation_mode, ss->discrete);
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
    kly_free(s->dents);
    s->dinput_count = 0;
    if (s->setup) kly_vec_foreach(const KlyDriver, d, &s->setup->drivers) s->dinput_count += d->vars.len;
    s->dinputs = KLY_NEW_ARRAY(KlyDriverInput, s->dinput_count ? s->dinput_count : 1);
    s->dents = (KlyEntity(*)[2])kly_alloc(sizeof(KlyEntity[2]) * (s->dinput_count ? s->dinput_count : 1));
    memset(s->dents, 0, sizeof(KlyEntity[2]) * (s->dinput_count ? s->dinput_count : 1));
    uint32_t tc = s->setup ? s->setup->targets.len : 0;
    if (tc != s->target_count) {
        s->targets = (KlyMat4 *)kly_realloc(s->targets, sizeof(KlyMat4) * (tc ? tc : 1));
        for (uint32_t i = s->target_count; i < tc; i++) s->targets[i] = kly_mat4_identity();
        s->tents = (KlyEntity *)kly_realloc(s->tents, sizeof(KlyEntity) * (tc ? tc : 1));
        memset(s->tents, 0, sizeof(KlyEntity) * (tc ? tc : 1));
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
    const RigRecord *rec = record_of(a, s->e);
    if (rec) restore_rig(a, s, rec);
}

/* ---- the system ---- */

KlyAnimLibrary *kly_anim_library(const KlyAnim *a) { return a->lib; }

static void tick_system(KlyIter *it) { kly_anim_tick((KlyAnim *)it->ctx, it->dt); }
static void on_relocate(KlyEcs *ecs, KlyEntity from, KlyEntity to, void *user);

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
    kly_ecs_add_relocate_hook(a->ecs, on_relocate, a);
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
    kly_ecs_remove_relocate_hook(a->ecs, on_relocate, a);
    kly_vec_foreach(RigState *, s, &a->states) state_free(*s);
    kly_vec_free(&a->states);
    kly_vec_foreach(MeshState *, m, &a->meshes) mesh_state_free(*m);
    kly_vec_free(&a->meshes);
    kly_map_free(&a->by_entity);
    kly_map_free(&a->mesh_by_entity);
    kly_vec_free(&a->events);
    kly_vec_free(&a->scratch);
    kly_vec_free(&a->writes);
    kly_vec_free(&a->reads);
    kly_vec_free(&a->order);
    kly_vec_free(&a->level_first);
    kly_vec_free(&a->deps);
    kly_vec_free(&a->indeg);
    kly_vec_free(&a->cycles);
    kly_map_free(&a->warned_cycle);
    kly_query_free(a->ecs, a->q_rig);
    kly_query_free(a->ecs, a->q_player);
    kly_query_free(a->ecs, a->q_mesh);
    kly_query_free(a->ecs, a->q_named);
    kly_query_free(a->ecs, a->q_path);
    kly_query_free(a->ecs, a->q_animator);
    kly_vec_free(&a->pending);
    if (a->save) kly_save_unregister_chunk(a->save, KLY_SAVE_CHUNK_ANIM);
    restore_clear(a);
    kly_vec_free(&a->restore);
    kly_map_free(&a->restore_by_guid);
    kly_vec_free(&a->restore_overlays);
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

/* kly_entity_relocate moved an entity: its rig and mesh state (poses,
 * bindings, the previous pose presentation interpolates from), resolved
 * property slots, overlays queued for it and skinned meshes bound to it
 * follow, so the move is invisible to the animation. */
static void on_relocate(KlyEcs *ecs, KlyEntity from, KlyEntity to, void *user) {
    KLY_UNUSED(ecs);
    KlyAnim *a = user;
    kly_vec_foreach(RigState *, sp, &a->states) {
        RigState *s = *sp;
        if (s->e == from) s->e = to;
        for (uint32_t k = 0; k < s->slot_cap; k++)
            if (s->slots[k].entity == from) s->slots[k].entity = to;
        for (uint32_t k = 0; k < s->dinput_count; k++)
            for (int j = 0; j < 2; j++)
                if (s->dents[k][j] == from) s->dents[k][j] = to;
        kly_vec_foreach(Overlay, ov, &s->overlays) if (ov->e == from) ov->e = to;
    }
    kly_vec_foreach(Overlay, ov, &a->pending) if (ov->e == from) ov->e = to;
    kly_vec_foreach(MeshState *, mp, &a->meshes) {
        if ((*mp)->e == from) (*mp)->e = to;
        if ((*mp)->rig == from) (*mp)->rig = to;
    }
    uint64_t v;
    if (kly_map_get(&a->warned_cycle, from, &v)) {
        kly_map_remove(&a->warned_cycle, from);
        kly_map_set(&a->warned_cycle, to, v);
    }
    /* keep entity order (by index) */
    if (a->states.len > 1) qsort(a->states.data, a->states.len, sizeof(RigState *), cmp_state);
    kly_map_clear(&a->by_entity);
    for (uint32_t i = 0; i < a->states.len; i++) kly_map_set(&a->by_entity, a->states.data[i]->e, i + 1);
    if (a->meshes.len > 1) qsort(a->meshes.data, a->meshes.len, sizeof(MeshState *), cmp_mesh);
    kly_map_clear(&a->mesh_by_entity);
    for (uint32_t i = 0; i < a->meshes.len; i++) kly_map_set(&a->mesh_by_entity, a->meshes.data[i]->e, i + 1);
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
            if (kly_rig_slot_count(s->rig) > slots0) {
                capture_rest(a, s, slots0);
                const RigRecord *rec = record_of(a, s->e);
                if (rec) restore_rig(a, s, rec); /* slots the save didn't have keep what was captured */
            }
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

/* The bytes entity_value reads for a single-property variable path: the
 * component (0 = none) and *off / *len within it. */
static KlyId path_access(KlyAnim *a, const KlyPathInfo *pi, const char *prop, uint32_t index, uint32_t *off,
                         uint32_t *len) {
    switch (pi->kind) {
    case KLY_PATH_TRANSFORM: {
        uint32_t base = pi->bone_prop == 0   ? (uint32_t)offsetof(KlyTransform, pos)
                        : pi->bone_prop == 1 ? (uint32_t)offsetof(KlyTransform, rot)
                                             : (uint32_t)offsetof(KlyTransform, scale);
        *off = base + index * (uint32_t)sizeof(float), *len = sizeof(float);
        return (KlyId)KlyTransform__kly_type;
    }
    case KLY_PATH_EULER:
        *off = offsetof(KlyTransform, rot), *len = sizeof(KlyQuat);
        return (KlyId)KlyTransform__kly_type;
    case KLY_PATH_VISIBLE:
        *off = offsetof(KlyVisibility, visible), *len = sizeof(bool);
        return KLY_ID(KlyVisibility);
    case KLY_PATH_FLIPBOOK:
        *off = offsetof(KlyFlipbook, frame), *len = sizeof(uint32_t);
        return KLY_ID(KlyFlipbook);
    case KLY_PATH_PROPERTY: {
        SlotTarget st = { 0 };
        if (!resolve_field(a, prop, index, &st)) return 0;
        *off = st.offset, *len = kly_prim_size(st.prim);
        return st.component;
    }
    default: return 0;
    }
}

static void push_access(AccessVec *v, KlyEntity e, KlyId comp, uint32_t off, uint32_t len, uint32_t si) {
    if (e && comp) kly_vec_push(v, ((AccessKey){ e, comp, off, len, si, false }));
}

static void path_prop(const KlyPathInfo *pi, char *prop, size_t cap) {
    size_t n = KLY_MIN(pi->name.len, cap - 1);
    memcpy(prop, pi->name.ptr, n);
    prop[n] = 0;
}

/* Main thread: resolves the entities every driver variable of the rig
 * reads (once per tick, before ordering) and records what they read. */
static void driver_reads(KlyAnim *a, RigState *s, uint32_t si) {
    uint32_t k = 0;
    kly_vec_foreach(const KlyDriver, d, &s->setup->drivers) {
        kly_vec_foreach(const KlyDriverVar, v, &d->vars) {
            KlyEntity *de = s->dents[k++];
            de[0] = de[1] = KLY_ENTITY_NULL;
            if (v->type == KLY_DVAR_SINGLE) {
                KlyPathInfo pi;
                if (!kly_anim_path_parse(v->path[0], &pi) || pi.kind == KLY_PATH_BONE || pi.kind == KLY_PATH_MORPH) continue;
                de[0] = var_entity(a, s, pi.entity);
                char prop[256];
                path_prop(&pi, prop, sizeof prop);
                uint32_t off = 0, len = 0;
                KlyId c = de[0] ? path_access(a, &pi, prop, v->index, &off, &len) : 0;
                push_access(&a->reads, de[0], c, off, len, si);
            } else {
                /* a transform channel reads one float (all of the rotation);
                 * the other types read whole transforms */
                uint32_t off = 0, len = ACCESS_ALL, ch = v->channel;
                if (v->type == KLY_DVAR_TRANSFORM) {
                    if (ch <= KLY_TC_LOC_Z) off = (uint32_t)(offsetof(KlyTransform, pos) + sizeof(float) * ch), len = sizeof(float);
                    else if (ch <= KLY_TC_ROT_Z) off = offsetof(KlyTransform, rot), len = sizeof(KlyQuat);
                    else if (ch <= KLY_TC_SCALE_Z)
                        off = (uint32_t)(offsetof(KlyTransform, scale) + sizeof(float) * (ch - KLY_TC_SCALE_X)), len = sizeof(float);
                }
                for (int j = 0; j < (v->type == KLY_DVAR_TRANSFORM ? 1 : 2); j++) {
                    if (!v->path[j] || strncmp(v->path[j], "bone:", 5) == 0) continue;
                    de[j] = var_entity(a, s, kly_str(v->path[j]));
                    push_access(&a->reads, de[j], (KlyId)KlyTransform__kly_type, off, len, si);
                }
            }
        }
    }
}

/* Reads a variable's entities' values: called when the rig's level comes
 * up, after every rig it depends on has written the ECS. */
static void driver_inputs(KlyAnim *a, RigState *s) {
    uint32_t k = 0;
    kly_vec_foreach(const KlyDriver, d, &s->setup->drivers) {
        kly_vec_foreach(const KlyDriverVar, v, &d->vars) {
            const KlyEntity *de = s->dents[k];
            KlyDriverInput *in = &s->dinputs[k++];
            memset(in, 0, sizeof *in);
            if (v->type == KLY_DVAR_SINGLE) {
                KlyPathInfo pi;
                if (!de[0] || !kly_anim_path_parse(v->path[0], &pi)) continue;
                char prop[256];
                path_prop(&pi, prop, sizeof prop);
                in->has_value = entity_value(a, de[0], &pi, prop, v->index, &in->value);
            } else if (v->type == KLY_DVAR_TRANSFORM) {
                const KlyTransform *t = de[0] ? kly_get(a->ecs, de[0], KlyTransform) : NULL;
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
                for (int j = 0; j < 2; j++) {
                    const KlyTransform *t = de[j] ? kly_get(a->ecs, de[j], KlyTransform) : NULL;
                    if (!t) continue;
                    in->xf[j] = kly_mat4_mul(kly_mat4_inverse(s->world), kly_transform_matrix(*t));
                    in->has_xf[j] = true;
                }
            }
        }
    }
}

/* Main thread: the entities the setup's named external targets name
 * (descendant paths or "@<guid>", like driver variables) and their reads:
 * a target follows its entity's transform, after the rigs that move it. */
static void target_reads(KlyAnim *a, RigState *s, uint32_t si) {
    for (uint32_t k = 0; k < s->target_count && k < s->setup->targets.len; k++) {
        const char *name = s->setup->targets.data[k];
        s->tents[k] = name && name[0] ? var_entity(a, s, kly_str(name)) : KLY_ENTITY_NULL;
        push_access(&a->reads, s->tents[k], (KlyId)KlyTransform__kly_type, 0, ACCESS_ALL, si);
    }
}

/* Named targets in the rig's model space (from s->world); a target whose
 * name names no entity keeps what kly_anim_set_target gave it. */
static void target_inputs(KlyAnim *a, RigState *s) {
    for (uint32_t k = 0; k < s->target_count; k++) {
        const KlyTransform *t = s->tents[k] ? kly_get(a->ecs, s->tents[k], KlyTransform) : NULL;
        if (t) s->targets[k] = kly_mat4_mul(kly_mat4_inverse(s->world), kly_transform_matrix(*t));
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

/* One overlay per (entity, slot): a later one replaces it in place. */
static void queue_overlay(KlyAnim *a, const Overlay *ov) {
    kly_vec_foreach(Overlay, p, &a->pending) if (p->e == ov->e && p->slot == ov->slot) {
        *p = *ov;
        return;
    }
    kly_vec_push(&a->pending, *ov);
}

bool kly_anim_set_overlay(KlyAnim *a, KlyEntity e, uint32_t slot, float weight, bool additive,
                          const KlyAnimOverlayClip *clips, uint32_t count) {
    if (!e || count > KLY_ANIM_MAX_OVERLAY_CLIPS || (count && !clips) || !isfinite(weight)) return false;
    take_restored_overlays(a);
    Overlay ov = { e, slot, weight, additive, { { 0 } }, count };
    for (uint32_t i = 0; i < count; i++) {
        ov.clips[i] = clips[i];
        if (!isfinite(ov.clips[i].time)) ov.clips[i].time = 0.0f;
        if (!isfinite(ov.clips[i].weight)) ov.clips[i].weight = 0.0f;
    }
    queue_overlay(a, &ov);
    return true;
}

void kly_anim_clear_overlays(KlyAnim *a) {
    kly_vec_clear(&a->pending);
    kly_vec_clear(&a->restore_overlays);
}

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
        KlyRigSetupEnv env = { .inputs = s->dinputs, .input_count = s->dinput_count,
                               .constraints = { .targets = s->targets, .target_count = s->target_count, .splines = s->splines,
                                                .spline_count = s->spline_count, .world = &s->world,
                                                .captured = s->captured_count ? s->captured : NULL,
                                                .captured_count = s->captured_count } };
        kly_rig_setup_eval(s->setup, s->skel, s->rig, &env, &s->pose, s->model);
    }
    if (s->fresh || s->snap_prev) kly_pose_copy(&s->prev, &s->pose);
}

static void apply_state(KlyAnim *a, RigState *s);

/* Job: a rig of the current level from its inputs to its ECS writes. */
static void sample_range(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    KlyAnim *a = ctx;
    for (uint32_t i = begin; i < end; i++) {
        RigState *s = a->states.data[a->order.data[a->level_base + i]];
        if (s->setup && !s->inputs_main) {
            if (s->dinput_count) driver_inputs(a, s);
            if (s->target_count) target_inputs(a, s);
        }
        sample_state(a, s);
        if (!s->apply_main) apply_state(a, s);
    }
}

/* ---- driver chains: evaluation order ----
 * A rig whose driver reads bytes of a component another rig writes this
 * tick (a property or transform slot of its channels, its root motion,
 * its player or animator) is evaluated after that rig has written the
 * ECS, so a chain of drivers across entities settles within one tick.
 * Dependencies are per field: what a variable reads (one float of a
 * transform, all of its rotation, a property's primitive) against what a
 * slot writes (a property's primitive, the rotation of an Euler slot, the
 * position and scale floats and the rotation a transform slot's clips key,
 * root motion's position and rotation, the whole player or animator; what
 * the clips key is their channel lists, known before sampling:
 * written_props), so a rig writing one field of a component doesn't order
 * the readers of its other fields. Rigs are grouped in levels (a rig's level
 * is one more than the deepest rig it reads from). A level runs as one
 * parallel pass in which each rig reads its inputs, samples and writes the
 * ECS: nothing a rig of a level reads is written in the same level (that
 * would be an edge), so a rig's results don't depend on when the others
 * of its level wrote theirs. The exceptions run on the main thread, in
 * entity order: rigs whose writes overlap another rig's of the same level
 * (both apply after the level's jobs, so the later one in entity order
 * wins, as everywhere else) or add a component (a visibility or flipbook
 * slot on an entity without one), and the inputs of rigs cut from a cycle
 * (read before the level's jobs). Events are kept per rig and gathered in
 * entity order. Without such reads every rig is on level 0, which is the
 * plain entity order.
 *
 * A cycle (a strongly connected component) is broken at its lowest rig in
 * entity order: that rig reads the values its cycle partners had at the
 * start of the tick, still after the rigs outside the cycle it reads
 * (reported once per entity, and listed by kly_anim_driver_cycles for the
 * tick). That is the one-tick delay any feedback loop needs (a value
 * can't depend on itself within a step); cutting at the lowest entity
 * makes it independent of thread count and evaluation timing. */

static int cmp_access(const void *x, const void *y) {
    const AccessKey *p = x, *q = y;
    if (p->e != q->e) return p->e < q->e ? -1 : 1;
    if (p->comp != q->comp) return p->comp < q->comp ? -1 : 1;
    if (p->off != q->off) return p->off < q->off ? -1 : 1;
    return p->state < q->state ? -1 : p->state > q->state;
}

static bool access_overlap(const AccessKey *p, const AccessKey *q) {
    if (p->len == ACCESS_ALL || q->len == ACCESS_ALL) return true;
    return (uint64_t)p->off < (uint64_t)q->off + q->len && (uint64_t)q->off < (uint64_t)p->off + p->len;
}

static int cmp_u32(const void *x, const void *y) {
    uint32_t p = *(const uint32_t *)x, q = *(const uint32_t *)y;
    return p < q ? -1 : p > q;
}

static int cmp_u64(const void *x, const void *y) {
    uint64_t p = *(const uint64_t *)x, q = *(const uint64_t *)y;
    return p < q ? -1 : p > q;
}

/* What apply_state writes for a slot: the component and the bytes. */
static KlyId slot_access(KlyAnim *a, const KlySlot *sl, SlotTarget *st, uint32_t *off, uint32_t *len) {
    *off = 0, *len = ACCESS_ALL;
    switch (sl->kind) {
    case KLY_SLOT_TRANSFORM: return (KlyId)KlyTransform__kly_type;
    case KLY_SLOT_EULER:
        *off = offsetof(KlyTransform, rot), *len = sizeof(KlyQuat);
        return (KlyId)KlyTransform__kly_type;
    case KLY_SLOT_VISIBLE:
        *off = offsetof(KlyVisibility, visible), *len = sizeof(bool);
        return KLY_ID(KlyVisibility);
    case KLY_SLOT_FLIPBOOK: return KLY_ID(KlyFlipbook);
    default: {
        SlotTarget tmp = *st;
        if (!tmp.ok && !resolve_field(a, sl->property, sl->index, &tmp)) return 0;
        if (!tmp.ok) return 0;
        *off = tmp.offset, *len = kly_prim_size(tmp.prim);
        return tmp.component;
    }
    }
}

typedef KlyVec(uint64_t) EdgeVec;

/* Strongly connected components of the graph writer -> reader (Tarjan,
 * iterative): comp[v] for every node; returns the count. */
static uint32_t components(uint32_t n, const uint32_t *first, const uint64_t *by_writer, uint32_t *comp) {
    uint32_t *index = KLY_NEW_ARRAY(uint32_t, n), *low = KLY_NEW_ARRAY(uint32_t, n), *pos = KLY_NEW_ARRAY(uint32_t, n);
    uint8_t *on = KLY_NEW_ARRAY(uint8_t, n);
    uint32_t *stack = KLY_NEW_ARRAY(uint32_t, n), *calls = KLY_NEW_ARRAY(uint32_t, n);
    uint32_t next_index = 1, sp = 0, cp = 0, count = 0;
    for (uint32_t root = 0; root < n; root++) {
        if (index[root]) continue;
        calls[cp++] = root;
        index[root] = low[root] = next_index++;
        pos[root] = first[root];
        stack[sp++] = root;
        on[root] = 1;
        while (cp) {
            uint32_t v = calls[cp - 1];
            if (pos[v] < first[v + 1]) {
                uint32_t w = (uint32_t)by_writer[pos[v]++];
                if (!index[w]) {
                    index[w] = low[w] = next_index++;
                    pos[w] = first[w];
                    stack[sp++] = w;
                    on[w] = 1;
                    calls[cp++] = w;
                } else if (on[w] && index[w] < low[v]) {
                    low[v] = index[w];
                }
                continue;
            }
            cp--;
            if (cp && low[v] < low[calls[cp - 1]]) low[calls[cp - 1]] = low[v];
            if (low[v] == index[v]) {
                uint32_t w;
                do {
                    w = stack[--sp];
                    on[w] = 0;
                    comp[w] = count;
                } while (w != v);
                count++;
            }
        }
    }
    kly_free(index);
    kly_free(low);
    kly_free(pos);
    kly_free(on);
    kly_free(stack);
    kly_free(calls);
    return count;
}

/* Breaks every cycle of the dependency graph (edges reader << 32 | writer,
 * sorted): in each strongly connected component with more than one rig,
 * the lowest rig in entity order stops depending on the rest of its
 * component (it reads their values from the start of the tick); repeated
 * until none are left. Rigs it depends on outside the cycle still run
 * before it. */
static void break_cycles(KlyAnim *a, EdgeVec *edges, uint32_t n) {
    if (!edges->len) return;
    uint32_t *comp = KLY_NEW_ARRAY(uint32_t, n), *first = KLY_NEW_ARRAY(uint32_t, n + 1), *lowest = KLY_NEW_ARRAY(uint32_t, n);
    uint32_t *size = KLY_NEW_ARRAY(uint32_t, n);
    KlyVec(uint64_t) by_writer = { 0 };
    for (uint32_t round = 0; round < n; round++) {
        kly_vec_clear(&by_writer);
        kly_vec_foreach(const uint64_t, e, edges) kly_vec_push(&by_writer, ((uint64_t)(uint32_t)*e << 32) | (uint32_t)(*e >> 32));
        if (by_writer.len > 1) qsort(by_writer.data, by_writer.len, sizeof(uint64_t), cmp_u64);
        for (uint32_t w = 0, k = 0; w <= n; w++) {
            while (k < by_writer.len && (uint32_t)(by_writer.data[k] >> 32) < w) k++;
            first[w] = k;
        }
        uint32_t nc = components(n, first, by_writer.data, comp);
        for (uint32_t c = 0; c < nc; c++) size[c] = 0, lowest[c] = UINT32_MAX;
        for (uint32_t v = 0; v < n; v++) {
            size[comp[v]]++;
            if (v < lowest[comp[v]]) lowest[comp[v]] = v;
        }
        bool any = false;
        for (uint32_t c = 0; c < nc; c++) if (size[c] > 1) any = true;
        if (!any) break;
        /* the cut rigs, in entity order */
        for (uint32_t v = 0; v < n; v++) {
            uint32_t c = comp[v];
            if (size[c] < 2 || lowest[c] != v) continue;
            KlyEntity ce = a->states.data[v]->e;
            kly_vec_push(&a->cycles, ce);
            uint64_t g = kly_entity_guid(a->ecs, ce);
            if (kly_map_set(&a->warned_cycle, ce, 1))
                kly_log_warn("anim: driver inputs of entity %016llx form a cycle; it reads its cycle partners' values "
                             "from the start of the tick",
                             (unsigned long long)(g ? g : ce));
        }
        uint32_t m = 0;
        for (uint32_t k = 0; k < edges->len; k++) {
            uint64_t e = edges->data[k];
            uint32_t reader = (uint32_t)(e >> 32), writer = (uint32_t)e;
            bool cut = size[comp[reader]] > 1 && lowest[comp[reader]] == reader && comp[writer] == comp[reader];
            if (!cut) edges->data[m++] = e;
        }
        edges->len = m;
    }
    kly_vec_free(&by_writer);
    kly_free(comp);
    kly_free(first);
    kly_free(lowest);
    kly_free(size);
}

/* The rig props a rig's sampling may write this tick (mask[prop] = 1), or
 * NULL when it may write any (a driven rig: game code sets its pose). What
 * a clip keys is its channel list, known before sampling: the player's
 * clip, every clip of an animator's graph (conservatively: the union over
 * its states), this tick's overlays' clips and the setup's driver targets.
 * Slots write only the props sampling wrote (apply_state), so a transform
 * slot of a clip keying only a rotation leaves the position and scale to
 * whoever else writes them, and readers of those don't wait for it. */
static const uint8_t *written_props(RigState *s) {
    if (s->driven || !s->rig) return NULL;
    uint32_t n = kly_rig_prop_count(s->rig);
    if (!s->wbase_ok || s->wbase_len != n) {
        s->wbase = kly_realloc(s->wbase, n ? n : 1);
        memset(s->wbase, 0, n ? n : 1);
        if (s->animator) animator_mark_props(s->animator, s->wbase, n);
        else if (s->binding) anim_binding_mark_props(s->binding, s->wbase, n);
        if (s->setup)
            kly_vec_foreach(const KlyDriver, d, &s->setup->drivers) {
                int32_t p = anim_rig_channel_prop(s->rig, d->path, d->index);
                if (p >= 0 && (uint32_t)p < n) s->wbase[p] = 1;
            }
        s->wbase_len = n;
        s->wbase_ok = true;
    }
    if (!s->overlays.len) return s->wbase;
    if (s->wtick_cap < n || !s->wtick) {
        s->wtick = kly_realloc(s->wtick, n ? n : 1);
        s->wtick_cap = n;
    }
    if (n) memcpy(s->wtick, s->wbase, n);
    kly_vec_foreach(const Overlay, ov, &s->overlays) for (uint32_t i = 0; i < ov->count; i++) {
        const OverlayBind *ob = overlay_bind(s, ov->clips[i].clip);
        if (ob) anim_binding_mark_props(ob->b, s->wtick, n);
    }
    return s->wtick;
}

/* Bytes of a transform a slot writes given the props it may write (`w`:
 * its ten, NULL = all): each position and scale float alone, the rotation
 * whole (apply_state normalises it). */
static void push_transform_writes(AccessVec *v, KlyEntity te, const uint8_t *w, uint32_t si) {
    KlyId t = (KlyId)KlyTransform__kly_type;
    if (!w) {
        push_access(v, te, t, 0, ACCESS_ALL, si);
        return;
    }
    for (uint32_t k = 0; k < 3; k++)
        if (w[k]) push_access(v, te, t, (uint32_t)offsetof(KlyTransform, pos) + k * 4u, 4, si);
    if (w[3] || w[4] || w[5] || w[6]) push_access(v, te, t, (uint32_t)offsetof(KlyTransform, rot), sizeof(KlyQuat), si);
    for (uint32_t k = 0; k < 3; k++)
        if (w[7 + k]) push_access(v, te, t, (uint32_t)offsetof(KlyTransform, scale) + k * 4u, 4, si);
}

/* What every rig writes this tick (a->writes, sorted); a rig that may add
 * a component (a visibility or flipbook slot on an entity without one)
 * applies on the main thread. A slot none of whose props the rig may
 * write this tick (written_props) writes nothing. */
static void collect_writes(KlyAnim *a) {
    for (uint32_t i = 0; i < a->states.len; i++) {
        RigState *s = a->states.data[i];
        if (!s->rig) continue;
        ensure_slots(s);
        const uint8_t *mask = written_props(s);
        uint32_t np = kly_rig_prop_count(s->rig);
        s->wmask = mask;
        s->wmask_len = np;
        for (uint32_t k = 0; k < kly_rig_slot_count(s->rig) && k < s->slot_cap; k++) {
            const KlySlot *sl = kly_rig_slot(s->rig, k);
            SlotTarget *st = &s->slots[k];
            const uint8_t *w = mask && sl->first + sl->width <= np ? mask + sl->first : NULL;
            if (w) {
                bool any = false;
                for (uint32_t c = 0; c < sl->width; c++) any |= w[c] != 0;
                if (!any) continue;
            }
            KlyEntity te = st->entity && kly_entity_alive(a->ecs, st->entity) ? st->entity
                                                                              : resolve_entity(a, s->e, sl->entity_path);
            if (!te) continue;
            if (sl->kind == KLY_SLOT_TRANSFORM) {
                push_transform_writes(&a->writes, te, w, i);
            } else {
                uint32_t off, len;
                KlyId c = slot_access(a, sl, st, &off, &len);
                push_access(&a->writes, te, c, off, len, i);
            }
            if ((sl->kind == KLY_SLOT_VISIBLE && !kly_has(a->ecs, te, KlyVisibility)) ||
                (sl->kind == KLY_SLOT_FLIPBOOK && !kly_has(a->ecs, te, KlyFlipbook)))
                s->apply_main = true;
        }
        /* root motion writes the position and rotation; it reads the
         * rotation and scale it moves by when it applies, so its scale
         * orders it against other rigs' writes of its level (not readers) */
        if (s->has_root) {
            KlyId t = (KlyId)KlyTransform__kly_type;
            push_access(&a->writes, s->e, t, (uint32_t)offsetof(KlyTransform, pos), sizeof(KlyVec3), i);
            push_access(&a->writes, s->e, t, (uint32_t)offsetof(KlyTransform, rot), sizeof(KlyQuat), i);
            kly_vec_push(&a->writes, ((AccessKey){ s->e, t, (uint32_t)offsetof(KlyTransform, scale), sizeof(KlyVec3), i, true }));
        }
        push_access(&a->writes, s->e, s->animator ? KLY_ID(KlyAnimator) : KLY_ID(KlyAnimPlayer), 0, ACCESS_ALL, i);
    }
    if (a->writes.len > 1) qsort(a->writes.data, a->writes.len, sizeof(AccessKey), cmp_access);
}

/* First write of entity e's component comp (writes sorted). */
static uint32_t writes_lower(const KlyAnim *a, KlyEntity e, KlyId comp) {
    AccessKey key = { e, comp, 0, 0, 0, false };
    uint32_t lo = 0, hi = a->writes.len;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (cmp_access(&a->writes.data[mid], &key) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

/* Rigs of one level whose writes overlap apply on the main thread, in
 * entity order (the later one wins, as in a sequential pass). */
static void mark_write_conflicts(KlyAnim *a) {
    for (uint32_t g = 0; g < a->writes.len;) {
        uint32_t end = g + 1;
        while (end < a->writes.len && a->writes.data[end].e == a->writes.data[g].e &&
               a->writes.data[end].comp == a->writes.data[g].comp)
            end++;
        for (uint32_t i = g; i < end; i++)
            for (uint32_t j = i + 1; j < end; j++) {
                const AccessKey *p = &a->writes.data[i], *q = &a->writes.data[j];
                RigState *sp = a->states.data[p->state], *sq = a->states.data[q->state];
                if (p->state == q->state || sp->level != sq->level || !access_overlap(p, q)) continue;
                sp->apply_main = sq->apply_main = true;
            }
        g = end;
    }
}

static void build_order(KlyAnim *a) {
    uint32_t n = a->states.len;
    kly_vec_clear(&a->writes);
    kly_vec_clear(&a->reads);
    kly_vec_clear(&a->order);
    kly_vec_clear(&a->level_first);
    kly_vec_clear(&a->cycles);
    for (uint32_t i = 0; i < n; i++) {
        RigState *s = a->states.data[i];
        s->level = 0;
        s->apply_main = s->inputs_main = false;
        s->wmask = NULL;
        if (s->setup && s->dinput_count) driver_reads(a, s, i);
        if (s->setup && s->target_count) target_reads(a, s, i);
    }
    /* Without workers a level runs in entity order on this thread, so
     * write overlaps don't matter; without reads there are no edges. */
    if (a->reads.len || a->jobs) collect_writes(a);
    if (a->reads.len == 0) {
        kly_vec_push(&a->level_first, 0u);
        for (uint32_t i = 0; i < n; i++) kly_vec_push(&a->order, i);
        kly_vec_push(&a->level_first, n);
        if (a->jobs) mark_write_conflicts(a);
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        RigState *s = a->states.data[i];
        if (s->setup) push_access(&a->reads, s->e, (KlyId)KlyTransform__kly_type, 0, ACCESS_ALL, i); /* its world */
    }
    /* follow-path entities: their transform comes from their offset */
    uint32_t nr = a->reads.len;
    for (uint32_t k = 0; k < nr; k++) {
        AccessKey r = a->reads.data[k];
        if (r.comp == (KlyId)KlyTransform__kly_type && kly_has(a->ecs, r.e, KlyFollowPath))
            push_access(&a->reads, r.e, KLY_ID(KlyFollowPath), 0, ACCESS_ALL, r.state);
    }
    /* edges reader <- writer where the bytes overlap, as (reader << 32 | writer), unique */
    EdgeVec edges = { 0 };
    kly_vec_foreach(const AccessKey, r, &a->reads) {
        for (uint32_t w = writes_lower(a, r->e, r->comp);
             w < a->writes.len && a->writes.data[w].e == r->e && a->writes.data[w].comp == r->comp; w++)
            if (a->writes.data[w].state != r->state && !a->writes.data[w].conflict && access_overlap(&a->writes.data[w], r))
                kly_vec_push(&edges, ((uint64_t)r->state << 32) | a->writes.data[w].state);
    }
    if (edges.len > 1) qsort(edges.data, edges.len, sizeof(uint64_t), cmp_u64);
    uint32_t ne = 0;
    for (uint32_t k = 0; k < edges.len; k++)
        if (!ne || edges.data[k] != edges.data[ne - 1]) edges.data[ne++] = edges.data[k];
    edges.len = ne;
    break_cycles(a, &edges, n);
    /* in-degrees, and writer -> readers adjacency (sorted by writer, then reader) */
    kly_vec_resize(&a->indeg, n);
    memset(a->indeg.data, 0, sizeof(uint32_t) * n);
    KlyVec(uint64_t) by_writer = { 0 };
    kly_vec_foreach(const uint64_t, e, &edges) {
        uint32_t reader = (uint32_t)(*e >> 32), writer = (uint32_t)*e;
        a->indeg.data[reader]++;
        kly_vec_push(&by_writer, ((uint64_t)writer << 32) | reader);
    }
    if (by_writer.len > 1) qsort(by_writer.data, by_writer.len, sizeof(uint64_t), cmp_u64);
    KlyVec(uint32_t) first = { 0 }; /* per writer: first index into by_writer (+ the end) */
    kly_vec_resize(&first, n + 1);
    for (uint32_t w = 0, k = 0; w <= n; w++) {
        while (k < by_writer.len && (uint32_t)(by_writer.data[k] >> 32) < w) k++;
        first.data[w] = k;
    }
    KlyVec(uint8_t) done = { 0 };
    kly_vec_resize(&done, n);
    memset(done.data, 0, n);
    KlyVec(uint32_t) ready = { 0 }, next = { 0 };
    for (uint32_t i = 0; i < n; i++)
        if (!a->indeg.data[i]) kly_vec_push(&ready, i);
    uint32_t processed = 0, level = 0;
    while (processed < n && ready.len) { /* a DAG now: every rig comes up */
        if (ready.len > 1) qsort(ready.data, ready.len, sizeof(uint32_t), cmp_u32);
        kly_vec_push(&a->level_first, a->order.len);
        kly_vec_clear(&next);
        kly_vec_foreach(const uint32_t, ip, &ready) {
            done.data[*ip] = 1;
            a->states.data[*ip]->level = level;
            kly_vec_push(&a->order, *ip);
            processed++;
        }
        kly_vec_foreach(const uint32_t, ip, &ready) {
            for (uint32_t k = first.data[*ip]; k < first.data[*ip + 1]; k++) {
                uint32_t r = (uint32_t)by_writer.data[k];
                if (done.data[r] || !a->indeg.data[r]) continue;
                if (--a->indeg.data[r] == 0) kly_vec_push(&next, r);
            }
        }
        kly_vec_clear(&ready);
        kly_vec_foreach(const uint32_t, ip, &next) kly_vec_push(&ready, *ip);
        level++;
    }
    kly_vec_push(&a->level_first, a->order.len);
    /* a cut rig's partners of its level may write what it reads */
    kly_vec_foreach(const KlyEntity, ce, &a->cycles) {
        RigState *cs = state_of(a, *ce);
        if (cs) cs->inputs_main = true;
    }
    if (a->jobs) mark_write_conflicts(a);
    kly_vec_free(&edges);
    kly_vec_free(&by_writer);
    kly_vec_free(&first);
    kly_vec_free(&done);
    kly_vec_free(&ready);
    kly_vec_free(&next);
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
#ifndef NDEBUG
        /* the driver-chain order (collect_writes) covers what was sampled */
        if (s->wmask && sl->first + sl->width <= s->wmask_len)
            for (uint32_t k = 0; k < sl->width; k++) KLY_ASSERT(!s->pose.written[base + sl->first + k] || s->wmask[sl->first + k]);
#endif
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
        kly_vec_push(&s->out_events, ((KlyAnimEvent){ s->e, s->clip_id, ev->name, ev->payload, ev->value, ev->time, 1.0f }));
    }
    if (s->animator) {
        uint32_t n;
        const AnimatorEvent *evs = animator_events(s->animator, &n);
        for (uint32_t i = 0; i < n; i++) {
            const KlyClip *clip = kly_anim_library_clip(a->lib, evs[i].clip);
            if (!clip || evs[i].event >= clip->events.len) continue;
            const KlyClipEvent *ev = &clip->events.data[evs[i].event];
            kly_vec_push(&s->out_events, ((KlyAnimEvent){ s->e, evs[i].clip, ev->name, ev->payload, ev->value, ev->time,
                                                      evs[i].weight }));
        }
    }
    s->fresh = false;
    s->snap_prev = false;
    s->pose_restored = false;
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
    take_restored_overlays(a);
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
        if (s->captured_count) {
            /* captures from the component (a load resumes them), else none yet */
            bool have = rc && rc->captured_setup == s->setup_id && rc->captured.len == s->captured_count;
            for (uint32_t k = 0; k < s->captured_count; k++) s->captured[k] = have ? rc->captured.data[k] : NAN;
            memcpy(s->captured_before, s->captured, sizeof(float) * s->captured_count);
        }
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
    build_order(a);
    uint32_t levels = a->level_first.len - 1;
    for (uint32_t l = 0; l < levels; l++) {
        uint32_t b = a->level_first.data[l], e = a->level_first.data[l + 1];
        /* The levels before this one have written the ECS. Before any rig
         * of this level writes: setup rigs' worlds (a rig of the level may
         * write a transform no driver reads) and cut rigs' inputs. */
        for (uint32_t k = b; k < e; k++) {
            RigState *s = a->states.data[a->order.data[k]];
            kly_vec_clear(&s->out_events);
            if (!s->setup) continue;
            const KlyTransform *et = kly_get(a->ecs, s->e, KlyTransform);
            s->world = et ? kly_transform_matrix(*et) : kly_mat4_identity();
            if (s->inputs_main && s->dinput_count) driver_inputs(a, s);
            if (s->inputs_main && s->target_count) target_inputs(a, s);
        }
        /* inputs, sampling and ECS writes of the level's rigs */
        a->level_base = b;
        if (a->jobs && e - b > a->grain) kly_job_parallel_for(a->jobs, e - b, a->grain, sample_range, a);
        else sample_range(a, 0, e - b, 0);
        /* writes that overlap within the level or add components, in entity order */
        for (uint32_t k = b; k < e; k++) {
            RigState *s = a->states.data[a->order.data[k]];
            if (s->apply_main) apply_state(a, s);
        }
        if (l + 1 < levels) follow_paths(a); /* later levels may read follow-path entities */
    }
    follow_paths(a);
    /* events in entity order (states are), each rig's in playback order */
    kly_vec_foreach(RigState *, sp, &a->states) {
        kly_vec_foreach(const KlyAnimEvent, ev, &(*sp)->out_events) kly_vec_push(&a->events, *ev);
        kly_vec_clear(&(*sp)->out_events);
    }
    /* a load's records have been applied to every rig that came back */
    if (a->restoring) restore_clear(a);
}

/* ---- a setup's inputs outside the tick (editors) ---- */

static bool setup_captures(const KlyRigSetup *setup) {
    kly_vec_foreach(const KlyConstraint, c, &setup->constraints) if ((c->type == KLY_CON_LIMIT_DISTANCE && c->distance.distance <= 0.0f) ||
                                                                     (c->type == KLY_CON_STRETCH_TO && c->stretch.rest_length <= 0.0f)) return true;
    return false;
}

void kly_rig_setup_inputs(KlyEcs *ecs, const KlyAnimLibrary *lib, KlyEntity e, const KlyRigSetup *setup,
                          KlyRigSetupInputs *io) {
    const KlyTransform *t = kly_get(ecs, e, KlyTransform);
    io->world = t ? kly_transform_matrix(*t) : kly_mat4_identity();
    kly_vec_clear(&io->inputs);
    kly_vec_clear(&io->splines);
    kly_vec_clear(&io->targets);
    if (!setup) {
        kly_vec_clear(&io->captured);
        return;
    }
    kly_vec_foreach(const uint64_t, id, &setup->splines) kly_vec_push(&io->splines, kly_anim_library_spline(lib, *id));
    /* captures: kept across calls (first evaluation), from the rig when they are its setup's */
    uint32_t nc = setup_captures(setup) ? setup->constraints.len : 0;
    if (io->captured.len != nc) {
        const KlyAnimRig *rc = kly_get(ecs, e, KlyAnimRig);
        bool have = rc && rc->captured_setup == rc->setup && rc->captured.len == nc;
        kly_vec_resize(&io->captured, nc);
        for (uint32_t k = 0; k < nc; k++) io->captured.data[k] = have ? rc->captured.data[k] : NAN;
    }
    uint32_t n = 0;
    kly_vec_foreach(const KlyDriver, d, &setup->drivers) n += d->vars.len;
    uint32_t tc = setup->targets.len;
    if (!n && !tc) return;
    kly_vec_resize(&io->inputs, n);
    kly_vec_resize(&io->targets, tc);
    for (uint32_t k = 0; k < tc; k++) io->targets.data[k] = kly_mat4_identity();
    /* the tick's own readers: they use only the ECS and the named-child
     * query of the system, and the rig state's entity, setup and world */
    KlyAnim tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.ecs = ecs;
    KlyQueryDesc q = { 0 };
    q.terms[0] = (KlyTerm){ (KlyId)KlyName__kly_type, KLY_ACCESS_READ, KLY_OPER_AND };
    q.terms[1] = (KlyTerm){ kly_pair_wildcard(ChildOf__kly_type), KLY_ACCESS_NONE, KLY_OPER_AND };
    tmp.q_named = kly_query_new(ecs, &q);
    RigState rs;
    memset(&rs, 0, sizeof rs);
    rs.e = e;
    rs.setup = setup;
    rs.world = io->world;
    rs.dinputs = io->inputs.data;
    rs.dinput_count = n;
    rs.dents = (KlyEntity(*)[2])kly_alloc(sizeof(KlyEntity[2]) * (n ? n : 1));
    rs.targets = io->targets.data;
    rs.target_count = tc;
    rs.tents = KLY_NEW_ARRAY(KlyEntity, tc ? tc : 1);
    if (n) {
        driver_reads(&tmp, &rs, 0);
        driver_inputs(&tmp, &rs);
    }
    if (tc) {
        target_reads(&tmp, &rs, 0);
        target_inputs(&tmp, &rs);
    }
    kly_free(rs.tents);
    kly_free(rs.dents);
    kly_vec_free(&tmp.reads);
    kly_query_free(ecs, tmp.q_named);
}

KlyRigSetupEnv kly_rig_setup_inputs_env(const KlyRigSetupInputs *io) {
    KlyRigSetupEnv env = { .inputs = io->inputs.data, .input_count = io->inputs.len };
    env.constraints.splines = io->splines.data;
    env.constraints.spline_count = io->splines.len;
    env.constraints.world = &io->world;
    env.constraints.targets = io->targets.len ? io->targets.data : NULL;
    env.constraints.target_count = io->targets.len;
    env.constraints.captured = io->captured.len ? (float *)io->captured.data : NULL;
    env.constraints.captured_count = io->captured.len;
    return env;
}

void kly_rig_setup_inputs_free(KlyRigSetupInputs *io) {
    kly_vec_free(&io->inputs);
    kly_vec_free(&io->splines);
    kly_vec_free(&io->captured);
    kly_vec_free(&io->targets);
}

const KlyEntity *kly_anim_driver_cycles(const KlyAnim *a, uint32_t *count) {
    if (count) *count = a->cycles.len;
    return a->cycles.data;
}

uint32_t kly_anim_driver_levels(const KlyAnim *a) { return a->level_first.len ? a->level_first.len - 1 : 0; }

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
        /* (a library change since the last tick may have replaced the
         * rig's skeleton: the poses grow at the rebind then) */
        if (s->lib_gen == kly_anim_library_generation(a->lib)) {
            kly_pose_resize(&s->pose, s->rig);
            kly_pose_resize(&s->prev, s->rig);
            kly_pose_resize(&s->present, s->rig);
        }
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

/* ---- saves (see "saved rig state" above) ---- */

static void record_free(RigRecord *r) {
    kly_vec_free(&r->slots);
    kly_vec_free(&r->morphs);
    kly_vec_free(&r->targets);
    kly_free(r->local);
    kly_free(r->mvals);
    kly_free(r->pvals);
    kly_free(r->written);
    kly_free(r->model);
    kly_free(r->plocal);
    kly_free(r->pmvals);
    kly_free(r->ppvals);
    kly_free(r->pwritten);
    kly_free(r->morph_names);
    kly_pose_free(&r->present);
    kly_free(r->present_model);
}

static void records_free(RigRecordVec *v) {
    kly_vec_foreach(RigRecord, r, v) record_free(r);
    kly_vec_clear(v);
}

static void restore_clear(KlyAnim *a) {
    records_free(&a->restore);
    kly_map_clear(&a->restore_by_guid);
    a->restoring = false;
}

static const RigRecord *record_of(const KlyAnim *a, KlyEntity e) {
    if (!a->restoring) return NULL;
    uint64_t g = kly_entity_guid(a->ecs, e), v;
    return g && kly_map_get(&a->restore_by_guid, g, &v) ? &a->restore.data[v - 1] : NULL;
}

/* A rig bound again after a load: its slots' saved rests (slots the save
 * didn't have keep the values just captured), morph overrides, targets,
 * game code's settings and, when driven, its pose. */
static void restore_rig(KlyAnim *a, RigState *s, const RigRecord *rec) {
    uint32_t n0 = kly_rig_slot_count(s->rig);
    kly_vec_foreach(const SavedSlot, ss, &rec->slots) {
        int32_t si = anim_rig_slot_restore(s->rig, ss->kind, ss->entity_path, ss->property, ss->index, ss->rotation_mode,
                                           ss->discrete);
        const KlySlot *sl = si >= 0 ? kly_rig_slot(s->rig, (uint32_t)si) : NULL;
        if (sl && sl->width == ss->width && (uint32_t)si >= n0) capture_rest(a, s, (uint32_t)si);
        if (sl && sl->width == ss->width) kly_rig_set_prop_rest(s->rig, sl->first, ss->rest, ss->width);
    }
    kly_vec_foreach(const SavedMorph, m, &rec->morphs) kly_rig_add_morph(s->rig, m->name);
    uint32_t mc = kly_rig_morph_count(s->rig);
    if (mc > s->morph_override_count) {
        s->morph_override = (float *)kly_realloc(s->morph_override, sizeof(float) * mc);
        for (uint32_t i = s->morph_override_count; i < mc; i++) s->morph_override[i] = NAN;
        s->morph_override_count = mc;
    }
    kly_vec_foreach(const SavedMorph, m, &rec->morphs) {
        int32_t i = kly_rig_find_morph(s->rig, m->name);
        if (i >= 0) s->morph_override[i] = m->weight;
    }
    kly_pose_resize(&s->pose, s->rig);
    kly_pose_resize(&s->prev, s->rig);
    kly_pose_resize(&s->present, s->rig);
    if (s->opose_ready) {
        kly_pose_resize(&s->omix, s->rig);
        kly_pose_resize(&s->otmp, s->rig);
        kly_pose_resize(&s->oref, s->rig);
    }
    if (rec->targets.len == s->target_count && s->target_count)
        memcpy(s->targets, rec->targets.data, sizeof(KlyMat4) * s->target_count);
    s->driven = rec->driven;
    s->fresh = rec->fresh;
    KlyPose *p = &s->pose;
    if (rec->has_pose && p->bone_count == rec->bones && p->morph_count == rec->morph_count && p->prop_count == rec->props) {
        memcpy(p->local, rec->local, sizeof(KlyTransform) * rec->bones);
        memcpy(p->morphs, rec->mvals, sizeof(float) * rec->morph_count);
        memcpy(p->props, rec->pvals, sizeof(float) * rec->props);
        memcpy(p->written, rec->written, (size_t)rec->bones + rec->morph_count + rec->props);
        if (rec->models == kly_skeleton_bone_count(s->skel) && rec->models) memcpy(s->model, rec->model, sizeof(KlyMat4) * rec->models);
        /* the next tick's frames blend from this pose, as without the load */
        s->pose_restored = true;
        s->snap_prev = false;
        if (rec->has_prev && s->prev.bone_count == rec->bones && s->prev.morph_count == rec->morph_count &&
            s->prev.prop_count == rec->props) {
            memcpy(s->prev.local, rec->plocal, sizeof(KlyTransform) * rec->bones);
            memcpy(s->prev.morphs, rec->pmvals, sizeof(float) * rec->morph_count);
            memcpy(s->prev.props, rec->ppvals, sizeof(float) * rec->props);
            memcpy(s->prev.written, rec->pwritten, (size_t)rec->bones + rec->morph_count + rec->props);
        }
    } else if (!s->pose_restored) {
        s->snap_prev = true; /* no pose to blend from: the first tick's frames show its pose */
    }
}

/* The overlays a load read, queued before any queued since (the next tick
 * is when they would have applied); their entities are back by now. */
static void take_restored_overlays(KlyAnim *a) {
    if (!a->restore_overlays.len) return;
    OverlayVec later = a->pending;
    memset(&a->pending, 0, sizeof a->pending);
    kly_vec_foreach(const SavedOverlay, so, &a->restore_overlays) {
        Overlay ov = so->ov;
        ov.e = kly_entity_by_guid(a->ecs, so->guid);
        if (ov.e) queue_overlay(a, &ov);
    }
    kly_vec_clear(&a->restore_overlays);
    kly_vec_foreach(const Overlay, ov, &later) queue_overlay(a, ov);
    kly_vec_free(&later);
}

static void write_f32s(KlyBinWriter *w, const float *v, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) kly_bin_f32(w, v[i]);
}

static void write_record(KlyBinWriter *w, const RigRecord *r) {
    bool names = r->has_pose && r->morph_count && r->morph_names;
    kly_bin_u64(w, r->guid);
    kly_bin_u8(w, (uint8_t)((r->fresh ? 1u : 0u) | (r->driven ? 2u : 0u) | (r->has_pose ? 4u : 0u) |
                            (r->has_pose && r->has_prev ? 8u : 0u) | (names ? 16u : 0u)));
    kly_bin_varu(w, r->slots.len);
    kly_vec_foreach(const SavedSlot, ss, &r->slots) {
        kly_bin_u8(w, (uint8_t)ss->kind);
        kly_bin_str(w, ss->entity_path ? ss->entity_path : "");
        kly_bin_str(w, ss->property ? ss->property : "");
        kly_bin_varu(w, ss->index);
        kly_bin_varu(w, ss->rotation_mode);
        kly_bin_u8(w, ss->discrete);
        kly_bin_varu(w, ss->width);
        write_f32s(w, ss->rest, ss->width);
    }
    kly_bin_varu(w, r->morphs.len);
    kly_vec_foreach(const SavedMorph, m, &r->morphs) {
        kly_bin_str(w, m->name);
        kly_bin_f32(w, m->weight);
    }
    kly_bin_varu(w, r->targets.len);
    kly_vec_foreach(const KlyMat4, m, &r->targets) write_f32s(w, (const float *)m, 16);
    if (!r->has_pose) return;
    kly_bin_varu(w, r->bones);
    kly_bin_varu(w, r->morph_count);
    kly_bin_varu(w, r->props);
    write_f32s(w, (const float *)r->local, r->bones * 10u);
    write_f32s(w, r->mvals, r->morph_count);
    write_f32s(w, r->pvals, r->props);
    kly_bin_bytes(w, r->written, (size_t)r->bones + r->morph_count + r->props);
    kly_bin_varu(w, r->models);
    write_f32s(w, (const float *)r->model, r->models * 16u);
    if (r->has_prev) {
        write_f32s(w, (const float *)r->plocal, r->bones * 10u);
        write_f32s(w, r->pmvals, r->morph_count);
        write_f32s(w, r->ppvals, r->props);
        kly_bin_bytes(w, r->pwritten, (size_t)r->bones + r->morph_count + r->props);
    }
    if (names)
        for (uint32_t i = 0; i < r->morph_count; i++) kly_bin_str(w, r->morph_names[i] ? r->morph_names[i] : "");
}

/* A live rig as the record a load would apply (borrowing its arrays). */
static RigRecord record_from(const KlyAnim *a, const RigState *s) {
    RigRecord r = { 0 };
    r.guid = kly_entity_guid(a->ecs, s->e);
    r.fresh = s->fresh;
    r.driven = s->driven;
    uint32_t n = s->rig ? kly_rig_slot_count(s->rig) : 0;
    const float *rest = s->rig ? kly_rig_prop_rest(s->rig) : NULL;
    for (uint32_t i = 0; i < n; i++) {
        const KlySlot *sl = kly_rig_slot(s->rig, i);
        SavedSlot ss = { sl->entity_path, sl->property, sl->kind, sl->index, sl->rotation_mode, KLY_MIN(sl->width, 10u),
                         sl->discrete, { 0 } };
        memcpy(ss.rest, rest + sl->first, sizeof(float) * ss.width);
        kly_vec_push(&r.slots, ss);
    }
    for (uint32_t i = 0; s->rig && i < s->morph_override_count && i < kly_rig_morph_count(s->rig); i++)
        if (!isnan(s->morph_override[i])) kly_vec_push(&r.morphs, ((SavedMorph){ kly_rig_morph_name(s->rig, i), s->morph_override[i] }));
    for (uint32_t i = 0; i < s->target_count; i++) kly_vec_push(&r.targets, s->targets[i]);
    if (s->rig) {
        /* every rig's pose and the previous tick's (what frames until the
         * next tick present); a driven rig's model matrices too (game
         * code set them; a sampled rig's come from its next tick) */
        r.has_pose = true;
        r.bones = s->pose.bone_count, r.morph_count = s->pose.morph_count, r.props = s->pose.prop_count;
        r.local = s->pose.local, r.mvals = s->pose.morphs, r.pvals = s->pose.props, r.written = s->pose.written;
        r.models = s->driven ? kly_skeleton_bone_count(s->skel) : 0;
        r.model = s->model;
        r.has_prev = s->prev.bone_count == r.bones && s->prev.morph_count == r.morph_count && s->prev.prop_count == r.props;
        r.plocal = s->prev.local, r.pmvals = s->prev.morphs, r.ppvals = s->prev.props, r.pwritten = s->prev.written;
        if (r.morph_count) {
            r.morph_names = KLY_NEW_ARRAY(const char *, r.morph_count);
            for (uint32_t i = 0; i < r.morph_count; i++)
                r.morph_names[i] = i < kly_rig_morph_count(s->rig) ? kly_rig_morph_name(s->rig, i) : "";
        }
    }
    return r;
}

typedef struct GuidRef {
    uint64_t guid;
    const RigState *state;   /* NULL: a record still waiting for its rig */
    const RigRecord *rec;
} GuidRef;

static int cmp_guid_ref(const void *x, const void *y) {
    const GuidRef *p = x, *q = y;
    return p->guid < q->guid ? -1 : p->guid > q->guid;
}

static void anim_chunk_write(void *user, KlyBinWriter *w) {
    KlyAnim *a = user;
    take_restored_overlays(a);
    KlyVec(GuidRef) refs = { 0 };
    kly_vec_foreach(RigState *const, sp, &a->states) {
        uint64_t g = kly_entity_guid(a->ecs, (*sp)->e);
        if (g && kly_entity_alive(a->ecs, (*sp)->e)) kly_vec_push(&refs, ((GuidRef){ g, *sp, NULL }));
    }
    /* saved again before the load's records were applied: those as read */
    kly_vec_foreach(const RigRecord, r, &a->restore) {
        KlyEntity e = kly_entity_by_guid(a->ecs, r->guid);
        if (!e || !state_of(a, e)) kly_vec_push(&refs, ((GuidRef){ r->guid, NULL, r }));
    }
    if (refs.len > 1) qsort(refs.data, refs.len, sizeof(GuidRef), cmp_guid_ref);
    kly_bin_varu(w, ANIM_SAVE_VERSION);
    kly_bin_varu(w, refs.len);
    kly_vec_foreach(const GuidRef, g, &refs) {
        if (g->rec) {
            write_record(w, g->rec);
            continue;
        }
        RigRecord r = record_from(a, g->state);
        write_record(w, &r);
        kly_vec_free(&r.slots);
        kly_vec_free(&r.morphs);
        kly_vec_free(&r.targets);
        kly_free(r.morph_names);
    }
    kly_vec_free(&refs);
    uint32_t n = 0;
    kly_vec_foreach(const Overlay, ov, &a->pending) n += kly_entity_guid(a->ecs, ov->e) != 0;
    kly_bin_varu(w, n);
    kly_vec_foreach(const Overlay, ov, &a->pending) {
        uint64_t g = kly_entity_guid(a->ecs, ov->e);
        if (!g) continue;
        kly_bin_u64(w, g);
        kly_bin_varu(w, ov->slot);
        kly_bin_f32(w, ov->weight);
        kly_bin_u8(w, ov->additive);
        kly_bin_varu(w, ov->count);
        for (uint32_t i = 0; i < ov->count; i++) {
            kly_bin_u64(w, ov->clips[i].clip);
            kly_bin_f32(w, ov->clips[i].time);
            kly_bin_f32(w, ov->clips[i].weight);
        }
    }
}

static void read_f32s(KlyBinReader *r, float *v, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) v[i] = kly_bin_read_f32(r);
}

static uint32_t slot_width(uint32_t kind) { return kind == KLY_SLOT_TRANSFORM ? 10u : kind == KLY_SLOT_EULER ? 3u : 1u; }

/* The payload into records (validated: counts against the bytes left,
 * slot kinds and widths); false if malformed. */
static bool anim_parse(KlyBinReader *r, RigRecordVec *out, SavedOverlayVec *ovs) {
    uint64_t version = kly_bin_read_varu(r);
    if (version < 1 || version > ANIM_SAVE_VERSION) return false;
    uint64_t n = kly_bin_read_varu(r);
    if (r->failed || n > kly_bin_remaining(r)) return false;
    for (uint64_t i = 0; i < n && !r->failed; i++) {
        RigRecord rec = { 0 };
        rec.guid = kly_bin_read_u64(r);
        uint8_t flags = kly_bin_read_u8(r);
        rec.fresh = flags & 1u, rec.driven = (flags & 2u) != 0, rec.has_pose = (flags & 4u) != 0;
        rec.has_prev = (flags & 8u) != 0;
        bool names = (flags & 16u) != 0;
        uint64_t ns = kly_bin_read_varu(r);
        if (flags > (version == 1 ? 7u : 31u) || ((rec.has_prev || names) && !rec.has_pose) || ns > kly_bin_remaining(r))
            r->failed = true;
        for (uint64_t k = 0; k < ns && !r->failed; k++) {
            SavedSlot ss = { 0 };
            ss.kind = kly_bin_read_u8(r);
            ss.entity_path = kly_intern(kly_bin_read_str(r));
            ss.property = kly_intern(kly_bin_read_str(r));
            ss.index = (uint32_t)kly_bin_read_varu(r);
            ss.rotation_mode = (uint32_t)kly_bin_read_varu(r);
            ss.discrete = kly_bin_read_u8(r) != 0;
            ss.width = (uint32_t)kly_bin_read_varu(r);
            if (ss.kind > KLY_SLOT_FLIPBOOK || ss.width != slot_width(ss.kind)) {
                r->failed = true;
                break;
            }
            read_f32s(r, ss.rest, ss.width);
            kly_vec_push(&rec.slots, ss);
        }
        uint64_t nm = r->failed ? 0 : kly_bin_read_varu(r);
        if (nm > kly_bin_remaining(r)) r->failed = true;
        for (uint64_t k = 0; k < nm && !r->failed; k++) {
            KlyStr name = kly_bin_read_str(r);
            float wgt = kly_bin_read_f32(r);
            if (!r->failed) kly_vec_push(&rec.morphs, ((SavedMorph){ kly_intern(name), wgt }));
        }
        uint64_t nt = r->failed ? 0 : kly_bin_read_varu(r);
        if (nt > kly_bin_remaining(r) / 64u) r->failed = true;
        for (uint64_t k = 0; k < nt && !r->failed; k++) {
            KlyMat4 m;
            read_f32s(r, (float *)&m, 16);
            kly_vec_push(&rec.targets, m);
        }
        if (rec.has_pose && !r->failed) {
            uint64_t nb = kly_bin_read_varu(r), nmo = kly_bin_read_varu(r), np = kly_bin_read_varu(r);
            size_t left = kly_bin_remaining(r);
            if (r->failed || nb > left / 40u || nmo > left / 4u || np > left / 4u) {
                r->failed = true;
            } else {
                rec.bones = (uint32_t)nb, rec.morph_count = (uint32_t)nmo, rec.props = (uint32_t)np;
                rec.local = KLY_NEW_ARRAY(KlyTransform, nb ? nb : 1);
                rec.mvals = KLY_NEW_ARRAY(float, nmo ? nmo : 1);
                rec.pvals = KLY_NEW_ARRAY(float, np ? np : 1);
                rec.written = KLY_NEW_ARRAY(uint8_t, nb + nmo + np + 1);
                read_f32s(r, (float *)rec.local, rec.bones * 10u);
                read_f32s(r, rec.mvals, rec.morph_count);
                read_f32s(r, rec.pvals, rec.props);
                const void *wr = kly_bin_read_bytes(r, (size_t)(nb + nmo + np));
                if (wr) memcpy(rec.written, wr, (size_t)(nb + nmo + np));
                uint64_t nmod = kly_bin_read_varu(r);
                if (nmod > kly_bin_remaining(r) / 64u) r->failed = true;
                else {
                    rec.models = (uint32_t)nmod;
                    rec.model = KLY_NEW_ARRAY(KlyMat4, nmod ? nmod : 1);
                    read_f32s(r, (float *)rec.model, rec.models * 16u);
                }
                if (rec.has_prev && !r->failed) {
                    rec.plocal = KLY_NEW_ARRAY(KlyTransform, nb ? nb : 1);
                    rec.pmvals = KLY_NEW_ARRAY(float, nmo ? nmo : 1);
                    rec.ppvals = KLY_NEW_ARRAY(float, np ? np : 1);
                    rec.pwritten = KLY_NEW_ARRAY(uint8_t, nb + nmo + np + 1);
                    read_f32s(r, (float *)rec.plocal, rec.bones * 10u);
                    read_f32s(r, rec.pmvals, rec.morph_count);
                    read_f32s(r, rec.ppvals, rec.props);
                    const void *pw = kly_bin_read_bytes(r, (size_t)(nb + nmo + np));
                    if (pw) memcpy(rec.pwritten, pw, (size_t)(nb + nmo + np));
                }
                if (names && !r->failed) {
                    rec.morph_names = KLY_NEW_ARRAY(const char *, nmo ? nmo : 1);
                    for (uint64_t k = 0; k < nmo && !r->failed; k++) rec.morph_names[k] = kly_intern(kly_bin_read_str(r));
                }
            }
        }
        kly_vec_push(out, rec);
    }
    uint64_t no = r->failed ? 0 : kly_bin_read_varu(r);
    if (no > kly_bin_remaining(r)) r->failed = true;
    for (uint64_t i = 0; i < no && !r->failed; i++) {
        SavedOverlay so = { 0 };
        so.guid = kly_bin_read_u64(r);
        so.ov.slot = (uint32_t)kly_bin_read_varu(r);
        so.ov.weight = kly_bin_read_f32(r);
        so.ov.additive = kly_bin_read_u8(r) != 0;
        uint64_t nc = kly_bin_read_varu(r);
        if (nc > KLY_ANIM_MAX_OVERLAY_CLIPS) {
            r->failed = true;
            break;
        }
        so.ov.count = (uint32_t)nc;
        for (uint32_t k = 0; k < so.ov.count; k++) {
            so.ov.clips[k].clip = kly_bin_read_u64(r);
            so.ov.clips[k].time = kly_bin_read_f32(r);
            so.ov.clips[k].weight = kly_bin_read_f32(r);
        }
        kly_vec_push(ovs, so);
    }
    return !r->failed && r->p == r->end;
}

/* Every rig state goes (a load continues like a fresh runtime does). */
static void drop_states(KlyAnim *a) {
    kly_vec_foreach(RigState *, s, &a->states) state_free(*s);
    kly_vec_clear(&a->states);
    kly_map_clear(&a->by_entity);
    kly_vec_clear(&a->pending);
    kly_vec_clear(&a->restore_overlays);
    kly_vec_clear(&a->cycles);
    restore_clear(a);
}

static bool anim_chunk_validate(void *user, KlyBinReader *r, KlyStrBuf *warnings) {
    KLY_UNUSED(user);
    RigRecordVec recs = { 0 };
    SavedOverlayVec ovs = { 0 };
    bool ok = anim_parse(r, &recs, &ovs);
    if (!ok) kly_sb_append_c(warnings, "animation chunk is corrupt\n");
    records_free(&recs);
    kly_vec_free(&recs);
    kly_vec_free(&ovs);
    return ok;
}

static bool anim_chunk_read(void *user, KlyBinReader *r, KlyStrBuf *warnings) {
    KlyAnim *a = user;
    RigRecordVec recs = { 0 };
    SavedOverlayVec ovs = { 0 };
    if (!anim_parse(r, &recs, &ovs)) {
        kly_sb_append_c(warnings, "animation chunk is corrupt\n");
        records_free(&recs);
        kly_vec_free(&recs);
        kly_vec_free(&ovs);
        return false;
    }
    drop_states(a);
    kly_vec_free(&a->restore);
    a->restore = recs;
    for (uint32_t i = 0; i < a->restore.len; i++) kly_map_set(&a->restore_by_guid, a->restore.data[i].guid, i + 1);
    a->restoring = true;
    kly_vec_free(&a->restore_overlays);
    a->restore_overlays = ovs;
    return true;
}

static void anim_chunk_clear(void *user) { drop_states(user); }

bool kly_anim_attach_save(KlyAnim *a, KlySave *save) {
    if (a->save) kly_save_unregister_chunk(a->save, KLY_SAVE_CHUNK_ANIM);
    a->save = save;
    if (!save) return true;
    return kly_save_register_chunk(save, &(KlySaveChunkDesc){ .id = KLY_SAVE_CHUNK_ANIM, .name = "animation",
                                                               .write = anim_chunk_write, .read = anim_chunk_read,
                                                               .clear = anim_chunk_clear, .user = a,
                                                               .validate = anim_chunk_validate });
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
            /* (a mesh re-baked in place, kly_anim_mesh_assign: its morphs may have changed) */
            if (m->mesh_id != sm[i].mesh || m->lib_gen != gen || m->rig != rig || !m->mesh ||
                m->mesh_rev != kly_anim_mesh_revision(m->mesh).all) {
                m->mesh_id = sm[i].mesh;
                m->lib_gen = gen;
                m->rig = rig;
                m->mesh = kly_anim_library_mesh(a->lib, m->mesh_id);
                m->mesh_rev = kly_anim_mesh_revision(m->mesh).all;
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

/* Between a load and a rig's first tick (it binds again then) its frames
 * come from its saved poses: the previous and the current tick's blended
 * at alpha into model matrices, then the mesh's palette and morph weights
 * as present_range and kly_anim_present make them from a live rig, so a
 * frame drawn before the first tick shows what it would have without the
 * load. Presentation only: the record's scratch, never simulation state. */
static void present_record(KlyAnim *a, MeshState *m, RigRecord *rec) {
    const KlyAnimRig *rc = kly_get(a->ecs, m->rig, KlyAnimRig);
    const KlySkeleton *skel = rc && rc->skeleton ? kly_anim_library_skeleton(a->lib, rc->skeleton) : NULL;
    uint32_t nb = kly_skeleton_bone_count(skel);
    if (!rec->has_pose || rec->bones != nb) return;
    KlyPose cur = { rec->bones, rec->morph_count, rec->props, rec->local, rec->mvals, rec->pvals, rec->written };
    KlyPose prev = rec->has_prev ? (KlyPose){ rec->bones, rec->morph_count, rec->props, rec->plocal, rec->pmvals, rec->ppvals,
                                              rec->pwritten }
                                 : cur;
    if (rec->present.bone_count != nb || rec->present.morph_count != rec->morph_count || rec->present.prop_count != rec->props) {
        kly_pose_free(&rec->present);
        rec->present = (KlyPose){ nb, rec->morph_count, rec->props, KLY_NEW_ARRAY(KlyTransform, nb ? nb : 1),
                                  KLY_NEW_ARRAY(float, rec->morph_count ? rec->morph_count : 1),
                                  KLY_NEW_ARRAY(float, rec->props ? rec->props : 1),
                                  KLY_NEW_ARRAY(uint8_t, nb + rec->morph_count + rec->props + 1) };
    }
    if (rec->present_bones != nb) {
        kly_free(rec->present_model);
        rec->present_model = KLY_NEW_ARRAY(KlyMat4, nb ? nb : 1);
        rec->present_bones = nb;
    }
    kly_pose_blend(&rec->present, &prev, &cur, a->alpha, NULL);
    if (skel) {
        kly_pose_model(skel, &rec->present, rec->present_model);
        kly_anim_mesh_bind_joints(m->mesh, skel, m->joint_bones);
        const KlyBone *bones = kly_skeleton_bones(skel);
        uint32_t jc = kly_anim_mesh_joint_count(m->mesh);
        const KlyMat4 *ibm = kly_anim_mesh_inverse_binds(m->mesh);
        for (uint32_t j = 0; j < jc; j++) {
            uint32_t b = m->joint_bones[j];
            m->palette[j] = kly_mat4_mul(rec->present_model[b], ibm ? ibm[j] : bones[b].rest_model_inverse);
        }
        if (!jc) m->palette[0] = kly_mat4_identity();
    } else {
        m->palette[0] = kly_mat4_identity();
    }
    for (uint32_t k = 0; k < m->morph_count; k++) {
        const char *name = kly_anim_mesh_morph(m->mesh, k)->name;
        int32_t ri = -1;
        for (uint32_t q = 0; rec->morph_names && q < rec->morph_count && ri < 0; q++)
            if (rec->morph_names[q] && name && strcmp(rec->morph_names[q], name) == 0) ri = (int32_t)q;
        bool w = ri >= 0 && rec->present.written[rec->present.bone_count + (uint32_t)ri];
        m->weights[k] = w ? rec->present.morphs[ri] : kly_anim_mesh_morph(m->mesh, k)->default_weight;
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
        if (m->mesh && !rs && a->restoring) {
            const RigRecord *rec = record_of(a, m->rig);
            if (rec) present_record(a, m, (RigRecord *)rec);
            continue;
        }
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
