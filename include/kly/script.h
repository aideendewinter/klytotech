/* Klytotech — component scripts.
 *
 * A script is one C file in the project's scripts/ folder holding one
 * component: its fields (shown and edited in the Inspector, saved in zone
 * files) and the engine callbacks it implements. Every .c file there builds
 * into one hot-reloadable game module, glue generated: no module, system or
 * registration code to write.
 *
 *   #include "kly/script.h"
 *
 *   #define DOOR_FIELDS(F)                                       \
 *       F(float, radius, KLY_RANGE(0, 100) KLY_UNITS("m"))       \
 *       F(float, openness, KLY_READ_ONLY)
 *   KLY_SCRIPT(Door, DOOR_FIELDS, on_start, on_update)
 *   KLY_DEFAULTS(Door, .radius = 3)                 // optional
 *
 *   static void Door_on_start(KlyScript *s, Door *self) { ... }
 *   static void Door_on_update(KlyScript *s, Door *self, float dt) { ... }
 *
 * KLY_SCRIPT(T, FIELDS, callbacks...) declares the struct T (FIELDS, then
 * `bool enabled` and the engine's hidden `script_flags`), registers it and
 * hooks up the callbacks it lists, each a static function named T_<callback>
 * with the signature below. A listed callback that isn't defined is a
 * compile error; one that is defined but not listed never runs (and the
 * compiler warns that it's unused).
 *
 * Callbacks (s: this call's context, self: this entity's component):
 *   on_awake(s, self)                 first sight, once (also while disabled)
 *   on_enable(s, self)                enabled (after on_awake, and on re-enable)
 *   on_start(s, self)                 once, before its first update
 *   on_fixed_update(s, self, dt)      every physics step (one per tick), before on_update
 *   on_update(s, self, dt)            every tick
 *   on_late_update(s, self, dt)       every tick, after every on_update
 *   on_disable(s, self)               disabled, or before on_destroy
 *   on_destroy(s, self)               the component or its entity goes away
 *   on_trigger_enter/stay/exit(s, self, KlyEntity other)       sensor contacts
 *   on_collision_enter/stay/exit(s, self, const KlyCollision *c) solid contacts
 *   on_shift(s, self, const KlyShiftEvent *ev)                  world shift events
 *   on_timer(s, self, const KlyTimerEvent *t)  one of its timers fired (kly_timer_start)
 *   on_event(s, self, const KlyScriptEvent *ev)      an event a script sent (kly_send, kly_broadcast)
 *
 * Order (the same in every run, whatever the worker count): every callback
 * runs on the main thread. Within a tick:
 *   PreUpdate    scripts with .player are added to the player
 *   Update       on_shift (last tick's shift events, in order), then for
 *                every script: on_awake / on_enable / on_disable, then
 *                on_start, then on_timer (timers due this tick), then
 *                on_fixed_update, then on_update; then on_event (events
 *                sent so far this tick)
 *   PostUpdate   on_late_update
 *   PhysicsSync  after every world has stepped: contacts, world by world
 *                (by world key), each pair in the physics' sorted order,
 *                the first entity's scripts, then the second's; then
 *                character controllers (by entity GUID) and what they touch;
 *                then on_event (events sent since the Update delivery)
 * Each pass goes script by script (by KlyScriptOptions.order, then by
 * name) and, within a script, entity by entity in GUID order. on_destroy
 * runs when the component is removed (its entity deleted, its zone
 * unloaded), never when the game shuts down.
 *
 * Callbacks run inside ECS systems, which are deferred (kly/ecs.h):
 * structural changes (kly_add, kly_remove, kly_set, kly_spawn,
 * kly_destroy) land at the end of the phase, and reads see the state from
 * before it. `self` points at the live component: write to it directly.
 *
 * State: keep everything in fields. A hot reload keeps every component and
 * its values (migrated by field name), and saves store them; a static
 * variable is lost on reload. A field that only the script should see:
 * KLY_HIDDEN (KLY_TRANSIENT also keeps it out of saves).
 *
 * Options and defaults, both optional, after KLY_SCRIPT:
 *   KLY_DEFAULTS(T, .radius = 3, .speed = 2)   values a new component starts
 *       with (in the editor's Add Component too). Strings and vectors start
 *       empty.
 *   KLY_SCRIPT_OPTIONS(T, .order = -10, .player = true)
 *       order   lower runs first (default 0; then by name)
 *       player  added to the player when it appears (as if the player's
 *               prefab had it)
 *
 * `enabled`, `script_flags` and `script_timers` are reserved field names.
 *
 * Script files reach the engine through this header only: a script module
 * links no engine symbols (kly/module.h), so use the functions below (or
 * the low-level s->ctx->api and s->game tables), never the engine's own.
 * The engine's components (KlyTransform, KlyPlayer, KlyRigidBody, ...: the
 * list in KLY_SCRIPT_ENGINE_COMPONENTS) work with kly_get and friends. */
#ifndef KLY_SCRIPT_H
#define KLY_SCRIPT_H

#include "agents.h"
#include "anim.h"
#include "anim_graph.h"
#include "camera.h"
#include "character.h"
#include "module.h"
#include "physics.h"
#include "portal.h"
#include "runtime.h"
#include "shift.h"
#include "timeline.h"
#include "water.h"

#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

KLY_EXTERN_C_BEGIN

/* ======================================================================
 * Callback context
 * ====================================================================== */

typedef struct KlyCollision {
    KlyEntity other;
    KlyVec3 point;       /* average contact point, zone-local to self (0 for exits) */
    KlyVec3 normal;      /* from self towards other */
    float penetration;
} KlyCollision;

struct KlyScript {
    KlyEntity entity;           /* the entity this component is on */
    float dt;                   /* the fixed step, seconds */
    double time;                /* simulated seconds */
    uint64_t tick;              /* ticks so far */
    /* Low level: the ECS through ctx->api (kly/module.h), the runtime
     * through game (KlyGameApi, kly/runtime.h). */
    KlyModuleCtx *ctx;
    const KlyGameApi *game;
    KlyEcs *ecs;
    const KlyScriptDef *def;    /* this script */
    /* Random numbers (kly_random and friends): the generator's state,
     * seeded for each callback from the world seed, the entity's GUID, the
     * script, the tick and the callback, so every run draws the same
     * numbers (and a reloaded save draws what the original run did). */
    uint64_t rng;
};

typedef void (*KlyScriptFn)(KlyScript *s, void *self);
typedef void (*KlyScriptStepFn)(KlyScript *s, void *self, float dt);
typedef void (*KlyScriptTriggerFn)(KlyScript *s, void *self, KlyEntity other);
typedef void (*KlyScriptCollisionFn)(KlyScript *s, void *self, const KlyCollision *c);
typedef void (*KlyScriptShiftFn)(KlyScript *s, void *self, const KlyShiftEvent *ev);

/* A timer's handle (kly_timer_start): unique to the entity's script for
 * the whole game, 0 = none. */
typedef uint64_t KlyTimer;
/* What on_timer gets when one of the script's timers fires. */
typedef struct KlyTimerEvent {
    KlyTimer timer;      /* the handle kly_timer_start returned */
    const char *name;    /* the name it was started with ("" none) */
    uint32_t count;      /* times it has fired, this one included */
    bool repeating;      /* it fires again (kly_timer_repeat) */
} KlyTimerEvent;
typedef void (*KlyScriptTimerFn)(KlyScript *s, void *self, const KlyTimerEvent *t);
typedef void (*KlyScriptEventFn)(KlyScript *s, void *self, const KlyScriptEvent *ev);

typedef struct KlyScriptOptions {
    int32_t order;   /* execution order: lower first, then by name */
    bool player;     /* added to the player entity when it appears */
} KlyScriptOptions;

/* script_flags bits (engine-owned). */
enum {
    KLY_SCRIPT_AWAKE = 1u << 0,
    KLY_SCRIPT_ACTIVE = 1u << 1,   /* on_enable ran, on_disable didn't since */
    KLY_SCRIPT_STARTED = 1u << 2,
};

/* What KLY_SCRIPT produces; the runtime reads it (KlyGameApi.script_register). */
struct KlyScriptDef {
    uint32_t size;                 /* sizeof(KlyScriptDef) */
    const char *name;
    const KlyTypeDesc *(*desc)(void);
    KlyTypeId *type;               /* the component id, set at registration */
    uint32_t enabled_offset;       /* bool enabled */
    uint32_t flags_offset;         /* uint8_t script_flags */
    const KlyScriptOptions *options;
    KlyScriptFn on_awake, on_start, on_enable, on_disable, on_destroy;
    KlyScriptStepFn on_update, on_fixed_update, on_late_update;
    KlyScriptTriggerFn on_trigger_enter, on_trigger_stay, on_trigger_exit;
    KlyScriptCollisionFn on_collision_enter, on_collision_stay, on_collision_exit;
    KlyScriptShiftFn on_shift;
    /* Appended: timers and events (KLY_SCRIPT fills these in). */
    uint32_t timers_offset;        /* KlyVec(KlyScriptTimer) script_timers */
    KlyScriptTimerFn on_timer;
    KlyScriptEventFn on_event;
};

/* ======================================================================
 * Declaring a script
 * ====================================================================== */

#define KLY_SCRIPT(T, ...) KLY__SCRIPT(T, __VA_ARGS__, kly__end)

#define KLY_DEFAULTS(T, ...) static T T##__kly_defaults = { __VA_ARGS__ };
#define KLY_SCRIPT_OPTIONS(T, ...) static KlyScriptOptions T##__kly_options = { __VA_ARGS__ };
/* A script with no fields of its own: KLY_SCRIPT(T, KLY_NO_FIELDS, ...). */
#define KLY_NO_FIELDS(F)

#define KLY__SCRIPT(T, FIELDS, ...)                                                              \
    KLY_SCRIPT_TYPE(T, FIELDS)                                                                   \
    KLY__SCRIPT_BODY(T, FIELDS, __VA_ARGS__)

/* A script other scripts use (kly_get(s, e, Door)): its type in a header,
 *   KLY_SCRIPT_TYPE(Door, DOOR_FIELDS)
 * and in Door.c, which includes that header, KLY_SCRIPT_DEFINE instead of
 * KLY_SCRIPT (same arguments). */
#define KLY_SCRIPT_TYPE(T, FIELDS)                                                               \
    typedef struct T {                                                                           \
        FIELDS(KLY_DECL_FIELD_)                                                                  \
        bool enabled;                                                                            \
        uint8_t script_flags;                                                                    \
        KlyVec(KlyScriptTimer) script_timers;                                                    \
    } T;                                                                                         \
    extern KlyTypeId T##__kly_type;
#define KLY_SCRIPT_DEFINE(T, ...) KLY__SCRIPT_BODY(T, __VA_ARGS__, kly__end)

#define KLY__SCRIPT_BODY(T, FIELDS, ...)                                                         \
    KlyTypeId T##__kly_type;                                                                     \
    static T T##__kly_defaults;                                                                  \
    static KlyScriptOptions T##__kly_options;                                                    \
    static void T##__kly_ctor(void *p, uint32_t n, const KlyTypeDesc *type) {                    \
        kly_script_construct_(p, n, type, &T##__kly_defaults, offsetof(T, enabled));             \
    }                                                                                            \
    const KlyTypeDesc *T##__kly_desc(void);                                                      \
    const KlyTypeDesc *T##__kly_desc(void) {                                                     \
        typedef T KLY_CUR_TYPE_;                                                                 \
        static const KlyFieldDesc fields[] = { FIELDS(KLY_DESC_FIELD_)                           \
                                               KLY_DESC_FIELD_(bool, enabled, KLY_NONE)          \
                                               KLY_DESC_FIELD_(uint8_t, script_flags, KLY_HIDDEN)  \
                                               KLY_DESC_FIELD_(KlyVec(KlyScriptTimer), script_timers, KLY_HIDDEN) }; \
        static const KlyTypeDesc desc = {                                                        \
            .name = #T, .kind = KLY_KIND_STRUCT, .size = sizeof(T), .align = _Alignof(T),        \
            .fields = fields, .field_count = KLY_ARRAY_COUNT(fields),                            \
            .hooks = { .ctor = T##__kly_ctor } };                                                \
        return &desc;                                                                            \
    }                                                                                            \
    KLY__EACH(KLY__CB_DECL, T, __VA_ARGS__)                                                      \
    extern const KlyScriptDef T##__kly_script;                                                   \
    const KlyScriptDef T##__kly_script = {                                                       \
        .size = sizeof(KlyScriptDef), .name = #T, .desc = T##__kly_desc, .type = &T##__kly_type, \
        .enabled_offset = (uint32_t)offsetof(T, enabled),                                        \
        .flags_offset = (uint32_t)offsetof(T, script_flags), .options = &T##__kly_options,       \
        .timers_offset = (uint32_t)offsetof(T, script_timers),                                   \
        KLY__EACH(KLY__CB_SET, T, __VA_ARGS__) };

/* New values: the defaults (heap fields left empty: the module can't
 * allocate engine memory), enabled. */
static inline void kly_script_construct_(void *p, uint32_t n, const KlyTypeDesc *type, const void *defaults,
                                         size_t enabled_offset) {
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *v = (uint8_t *)p + (size_t)type->size * i;
        memcpy(v, defaults, type->size);
        for (uint32_t k = 0; k < type->field_count; k++) {
            const KlyFieldDesc *f = &type->fields[k];
            uint32_t count = f->count > 1 ? f->count : 1;
            const KlyTypeDesc *ft = f->type_desc;
            size_t sz = 0;
            if (f->type == KLY_TYPE_STRING) sz = sizeof(char *);
            else if (f->type >= KLY_TYPE_BUILTIN_COUNT || f->type == KLY_TYPE_NONE)
                sz = !ft ? 0 : ft->kind == KLY_KIND_VECTOR || ft->has_heap ? ft->size : 0;
            if (sz) memset(v + f->offset, 0, sz * count);
        }
        v[enabled_offset] = 1;
    }
}

/* ---- callback plumbing: a forward declaration of T_<cb> and a typed
 * thunk per listed callback, and its slot in the definition ---- */
#define KLY__CB0(T, cb)                                                                          \
    static void T##_##cb(KlyScript *s, T *self);                                                 \
    static void T##__kly_##cb(KlyScript *s, void *self) { T##_##cb(s, (T *)self); }
#define KLY__CB1(T, cb, A)                                                                       \
    static void T##_##cb(KlyScript *s, T *self, A arg);                                          \
    static void T##__kly_##cb(KlyScript *s, void *self, A arg) { T##_##cb(s, (T *)self, arg); }

#define KLY__CB_DECL(T, cb) KLY__CB_DECL_##cb(T)
#define KLY__CB_DECL_on_awake(T) KLY__CB0(T, on_awake)
#define KLY__CB_DECL_on_start(T) KLY__CB0(T, on_start)
#define KLY__CB_DECL_on_enable(T) KLY__CB0(T, on_enable)
#define KLY__CB_DECL_on_disable(T) KLY__CB0(T, on_disable)
#define KLY__CB_DECL_on_destroy(T) KLY__CB0(T, on_destroy)
#define KLY__CB_DECL_on_update(T) KLY__CB1(T, on_update, float)
#define KLY__CB_DECL_on_fixed_update(T) KLY__CB1(T, on_fixed_update, float)
#define KLY__CB_DECL_on_late_update(T) KLY__CB1(T, on_late_update, float)
#define KLY__CB_DECL_on_trigger_enter(T) KLY__CB1(T, on_trigger_enter, KlyEntity)
#define KLY__CB_DECL_on_trigger_stay(T) KLY__CB1(T, on_trigger_stay, KlyEntity)
#define KLY__CB_DECL_on_trigger_exit(T) KLY__CB1(T, on_trigger_exit, KlyEntity)
#define KLY__CB_DECL_on_collision_enter(T) KLY__CB1(T, on_collision_enter, const KlyCollision *)
#define KLY__CB_DECL_on_collision_stay(T) KLY__CB1(T, on_collision_stay, const KlyCollision *)
#define KLY__CB_DECL_on_collision_exit(T) KLY__CB1(T, on_collision_exit, const KlyCollision *)
#define KLY__CB_DECL_on_shift(T) KLY__CB1(T, on_shift, const KlyShiftEvent *)
#define KLY__CB_DECL_kly__end(T)

#define KLY__CB_SET(T, cb) KLY__CB_SET_##cb(T)
#define KLY__CB_SET_on_awake(T) .on_awake = T##__kly_on_awake,
#define KLY__CB_SET_on_start(T) .on_start = T##__kly_on_start,
#define KLY__CB_SET_on_enable(T) .on_enable = T##__kly_on_enable,
#define KLY__CB_SET_on_disable(T) .on_disable = T##__kly_on_disable,
#define KLY__CB_SET_on_destroy(T) .on_destroy = T##__kly_on_destroy,
#define KLY__CB_SET_on_update(T) .on_update = T##__kly_on_update,
#define KLY__CB_SET_on_fixed_update(T) .on_fixed_update = T##__kly_on_fixed_update,
#define KLY__CB_SET_on_late_update(T) .on_late_update = T##__kly_on_late_update,
#define KLY__CB_SET_on_trigger_enter(T) .on_trigger_enter = T##__kly_on_trigger_enter,
#define KLY__CB_SET_on_trigger_stay(T) .on_trigger_stay = T##__kly_on_trigger_stay,
#define KLY__CB_SET_on_trigger_exit(T) .on_trigger_exit = T##__kly_on_trigger_exit,
#define KLY__CB_SET_on_collision_enter(T) .on_collision_enter = T##__kly_on_collision_enter,
#define KLY__CB_SET_on_collision_stay(T) .on_collision_stay = T##__kly_on_collision_stay,
#define KLY__CB_SET_on_collision_exit(T) .on_collision_exit = T##__kly_on_collision_exit,
#define KLY__CB_SET_on_shift(T) .on_shift = T##__kly_on_shift,
#define KLY__CB_SET_kly__end(T)

/* M(T, x) for each of up to 16 arguments. */
#define KLY__CAT(a, b) KLY__CAT_(a, b)
#define KLY__CAT_(a, b) a##b
#define KLY__NARGS(...) KLY__NARGS_(__VA_ARGS__, 16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0)
#define KLY__NARGS_(_1, _2, _3, _4, _5, _6, _7, _8, _9, _10, _11, _12, _13, _14, _15, _16, N, ...) N
#define KLY__EACH(M, T, ...) KLY__CAT(KLY__EACH_, KLY__NARGS(__VA_ARGS__))(M, T, __VA_ARGS__)
#define KLY__EACH_1(M, T, a) M(T, a)
#define KLY__EACH_2(M, T, a, ...) M(T, a) KLY__EACH_1(M, T, __VA_ARGS__)
#define KLY__EACH_3(M, T, a, ...) M(T, a) KLY__EACH_2(M, T, __VA_ARGS__)
#define KLY__EACH_4(M, T, a, ...) M(T, a) KLY__EACH_3(M, T, __VA_ARGS__)
#define KLY__EACH_5(M, T, a, ...) M(T, a) KLY__EACH_4(M, T, __VA_ARGS__)
#define KLY__EACH_6(M, T, a, ...) M(T, a) KLY__EACH_5(M, T, __VA_ARGS__)
#define KLY__EACH_7(M, T, a, ...) M(T, a) KLY__EACH_6(M, T, __VA_ARGS__)
#define KLY__EACH_8(M, T, a, ...) M(T, a) KLY__EACH_7(M, T, __VA_ARGS__)
#define KLY__EACH_9(M, T, a, ...) M(T, a) KLY__EACH_8(M, T, __VA_ARGS__)
#define KLY__EACH_10(M, T, a, ...) M(T, a) KLY__EACH_9(M, T, __VA_ARGS__)
#define KLY__EACH_11(M, T, a, ...) M(T, a) KLY__EACH_10(M, T, __VA_ARGS__)
#define KLY__EACH_12(M, T, a, ...) M(T, a) KLY__EACH_11(M, T, __VA_ARGS__)
#define KLY__EACH_13(M, T, a, ...) M(T, a) KLY__EACH_12(M, T, __VA_ARGS__)
#define KLY__EACH_14(M, T, a, ...) M(T, a) KLY__EACH_13(M, T, __VA_ARGS__)
#define KLY__EACH_15(M, T, a, ...) M(T, a) KLY__EACH_14(M, T, __VA_ARGS__)
#define KLY__EACH_16(M, T, a, ...) M(T, a) KLY__EACH_15(M, T, __VA_ARGS__)

/* ======================================================================
 * The scripts module (generated glue; kly_module_project_build_init)
 * ====================================================================== */

/* Engine components scripts can name in kly_get and friends: the module
 * keeps their ids (looked up by name at load). */
#define KLY_SCRIPT_ENGINE_COMPONENTS(X)                                                          \
    X(ChildOf) X(InWorld) X(InZone) X(KlyName) X(KlyGuid) X(KlyTransform) X(KlyDynamic)          \
    X(KlyPlayer) X(KlyCharacterBody) X(KlyCamera) X(KlyCameraFocus) X(KlyLight) X(KlyStaticMesh) \
    X(KlyEnvironment) X(KlyRigidBody) X(KlyCollider) X(KlyPortal) X(KlyPortalTraveller)          \
    X(KlyCharacterAsset) X(KlyDirector) X(KlyAnimPlayer) X(KlyVisibility) X(KlyFollowPath)       \
    X(KlyAnimator) X(KlyVirtualCamera) X(KlyCameraBrain) X(KlyAgent) X(KlyWater) X(KlyBuoyancy)          \
    X(KlySoundEmitter)

/* Registers the scripts: through the runtime when there is a game (its
 * callbacks then run), as plain components in a types-only host (the
 * editor). */
static inline void kly_scripts_load(KlyModuleCtx *ctx, const KlyScriptDef *const *defs, uint32_t count) {
#ifndef KLY_MODULE_STATIC
#define KLY__LOOKUP_(T) KLY_MOD_LOOKUP(ctx, T);
    KLY_SCRIPT_ENGINE_COMPONENTS(KLY__LOOKUP_)
#undef KLY__LOOKUP_
#endif
    const KlyGameApi *g = (const KlyGameApi *)ctx->host_user;
    bool types_only = (ctx->flags & KLY_MODULE_TYPES_ONLY) != 0;
    bool game = !types_only && g && g->version == KLY_GAME_API_VERSION && g->size >= sizeof(KlyGameApi);
    if (!types_only && !game)
        kly_mod_logf(ctx, KLY_LOG_ERROR, "%s: scripts need the runtime's game API (version %u)", ctx->name,
                     KLY_GAME_API_VERSION);
    for (uint32_t i = 0; i < count; i++) {
        const KlyScriptDef *d = defs[i];
        if (!d) continue;
        if (game) g->script_register(g->rt, ctx, d);
        else *d->type = (KlyTypeId)ctx->api->component_register(ctx, &(KlyComponentDesc){ .type = d->desc() });
    }
}

static inline void kly_scripts_unload(KlyModuleCtx *ctx) {
    const KlyGameApi *g = (const KlyGameApi *)ctx->host_user;
    if (!(ctx->flags & KLY_MODULE_TYPES_ONLY) && g && g->version == KLY_GAME_API_VERSION && g->size >= sizeof(KlyGameApi))
        g->scripts_unload(g->rt, ctx);
}

/* The module's entry points over an array of script definitions (the
 * generated glue; a hand-written module can do the same, or call
 * kly_scripts_load from its own load()). */
#define KLY_SCRIPTS_MODULE_DEFINE(defs)                                                             \
    KLY_MODULE_DECLARE()                                                                         \
    KLY_SCRIPT_ENGINE_COMPONENTS(KLY_MODULE_USES)                                                \
    KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx);                                          \
    KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx);                                        \
    KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {                                         \
        kly_scripts_load(ctx, defs, (uint32_t)KLY_ARRAY_COUNT(defs));                            \
    }                                                                                            \
    KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) { kly_scripts_unload(ctx); }

/* ======================================================================
 * The script API
 * ====================================================================== */

/* ---- this entity ---- */

static inline KlyEntity kly_self(const KlyScript *s) { return s->entity; }
/* Its transform (zone-local, writable), NULL if it has none. */
static inline KlyTransform *kly_transform(KlyScript *s) {
    return (KlyTransform *)s->ctx->api->get_mut_id(s->ecs, s->entity, KLY_ID(KlyTransform));
}
static inline KlyTransform *kly_transform_of(KlyScript *s, KlyEntity e) {
    return (KlyTransform *)s->ctx->api->get_mut_id(s->ecs, e, KLY_ID(KlyTransform));
}

/* ---- components (scripts' and the engine's) ----
 * kly_get(s, e, T)        const T *, NULL if e has none
 * kly_get_mut(s, e, T)    T *, writable
 * kly_has(s, e, T)
 * kly_add(s, e, T)        T *: the value being added (defaults applied);
 *                         fill it in now, it lands at the end of the phase
 *                         (an existing one is returned as is)
 * kly_set(s, e, T, {...}) replaces (or adds) the whole value
 * kly_remove(s, e, T)
 * The first argument may also be a KlyEcs * (engine code): these are the
 * ecs.h macros then. */
#define KLY__SCRIPT_OR_ECS(x, script_expr, ecs_expr) _Generic((x), KlyScript *: script_expr, default: ecs_expr)
#undef kly_get
#undef kly_get_mut
#undef kly_has
#undef kly_add
#undef kly_remove
#undef kly_ensure
#undef kly_set
#define kly_get(x, e, T)                                                                         \
    ((const T *)KLY__SCRIPT_OR_ECS((x), kly_script_get_id_((KlyScript *)(x), (e), KLY_ID(T)),    \
                                   kly_get_id((const KlyEcs *)(x), (e), KLY_ID(T))))
#define kly_get_mut(x, e, T)                                                                     \
    ((T *)KLY__SCRIPT_OR_ECS((x), kly_script_get_mut_id_((KlyScript *)(x), (e), KLY_ID(T)),      \
                             kly_get_mut_id((KlyEcs *)(x), (e), KLY_ID(T))))
#define kly_has(x, e, T)                                                                         \
    KLY__SCRIPT_OR_ECS((x), kly_script_has_id_((KlyScript *)(x), (e), KLY_ID(T)),                \
                       kly_has_id((const KlyEcs *)(x), (e), KLY_ID(T)))
#define kly_ensure(x, e, T)                                                                      \
    ((T *)KLY__SCRIPT_OR_ECS((x), kly_script_ensure_id_((KlyScript *)(x), (e), KLY_ID(T)),       \
                             kly_ensure_id((KlyEcs *)(x), (e), KLY_ID(T))))
#define kly_add(x, e, T)                                                                         \
    KLY__SCRIPT_OR_ECS((x), (T *)kly_script_ensure_id_((KlyScript *)(x), (e), KLY_ID(T)),        \
                       kly_add_id_void_((KlyEcs *)(x), (e), KLY_ID(T)))
#define kly_remove(x, e, T)                                                                      \
    KLY__SCRIPT_OR_ECS((x), kly_script_remove_id_((KlyScript *)(x), (e), KLY_ID(T)),             \
                       kly_remove_id((KlyEcs *)(x), (e), KLY_ID(T)))
#define kly_set(x, e, T, ...)                                                                    \
    KLY__SCRIPT_OR_ECS((x), kly_script_set_id_((KlyScript *)(x), (e), KLY_ID(T), &(T)__VA_ARGS__), \
                       kly_set_id((KlyEcs *)(x), (e), KLY_ID(T), &(T)__VA_ARGS__))

static inline const void *kly_script_get_id_(KlyScript *s, KlyEntity e, KlyId id) {
    return id && e ? s->ctx->api->get_id(s->ecs, e, id) : NULL;
}
static inline void *kly_script_get_mut_id_(KlyScript *s, KlyEntity e, KlyId id) {
    return id && e ? s->ctx->api->get_mut_id(s->ecs, e, id) : NULL;
}
static inline bool kly_script_has_id_(KlyScript *s, KlyEntity e, KlyId id) {
    return id && e && s->ctx->api->has_id(s->ecs, e, id);
}
static inline void *kly_script_ensure_id_(KlyScript *s, KlyEntity e, KlyId id) {
    return id && e ? s->ctx->api->ensure_id(s->ecs, e, id) : NULL;
}
static inline void kly_script_remove_id_(KlyScript *s, KlyEntity e, KlyId id) {
    if (id && e) s->ctx->api->remove_id(s->ecs, e, id);
}
static inline void kly_script_set_id_(KlyScript *s, KlyEntity e, KlyId id, const void *v) {
    if (id && e) s->ctx->api->set_id(s->ecs, e, id, v);
}
/* kly_add on a KlyEcs keeps ecs.h's meaning (no value). */
static inline void *kly_add_id_void_(KlyEcs *ecs, KlyEntity e, KlyId id) {
    kly_add_id(ecs, e, id);
    return NULL;
}

/* ---- entities ---- */

static inline bool kly_alive(KlyScript *s, KlyEntity e) { return e && s->ctx->api->entity_alive(s->ecs, e); }
static inline const char *kly_name(KlyScript *s, KlyEntity e) { return s->ctx->api->entity_name(s->ecs, e); }
static inline uint64_t kly_guid(KlyScript *s, KlyEntity e) { return s->game->entity_guid(s->game->rt, e); }
static inline KlyEntity kly_by_guid(KlyScript *s, uint64_t guid) {
    return guid ? s->game->entity_by_guid(s->game->rt, guid) : KLY_ENTITY_NULL;
}
/* The first live entity with this name (lowest index), or 0. */
static inline KlyEntity kly_find(KlyScript *s, const char *name) { return s->ctx->api->entity_lookup(s->ctx, name); }
/* Entities with a component (a tag is a component too: an empty script,
 * or KLY_TAG), lowest GUID first: writes up to cap, returns how many there
 * are. kly_find_with: the first of them, or 0. */
static inline uint32_t kly_find_all_id(KlyScript *s, KlyId id, KlyEntity *out, uint32_t cap) {
    return id ? s->game->find_all(s->game->rt, id, out, cap) : 0;
}
#define kly_find_all_with(s, T, out, cap) kly_find_all_id((s), KLY_ID(T), (out), (cap))
static inline KlyEntity kly_find_with_id(KlyScript *s, KlyId id) {
    KlyEntity e = KLY_ENTITY_NULL;
    return kly_find_all_id(s, id, &e, 1) ? e : KLY_ENTITY_NULL;
}
#define kly_find_with(s, T) kly_find_with_id((s), KLY_ID(T))
/* The player (kly_runtime_spawn_player), or 0. */
static inline KlyEntity kly_player(KlyScript *s) { return kly_by_guid(s, KLY_RUNTIME_PLAYER_GUID); }

/* A new entity in self's zone at a zone-local position: a copy of
 * `original`'s components (Instantiate; 0 = an empty entity with a
 * transform), with a GUID of its own. The handle is valid until the end of
 * the phase (it is provisional, kly/ecs.h); keep kly_guid's value instead,
 * which kly_by_guid finds from the next phase on. */
static inline KlyEntity kly_spawn(KlyScript *s, KlyEntity original, KlyVec3 pos) {
    return s->game->spawn(s->game->rt, original, s->entity, pos);
}
/* Deletes the entity (at the end of the phase; on_destroy runs then). */
static inline void kly_destroy(KlyScript *s, KlyEntity e) {
    if (e) s->ctx->api->entity_delete(s->ecs, e);
}

/* ---- positions ---- */

/* An entity's position in its world (metres, double precision): world
 * coordinates compare across zones. */
static inline bool kly_world_pos(KlyScript *s, KlyEntity e, KlyWorld **world, KlyDVec3 *out) {
    return e && s->game->entity_world_pos(s->game->rt, e, world, out);
}
/* Distance between two entities, INFINITY when they are in different
 * worlds (or either has no position). */
static inline float kly_distance(KlyScript *s, KlyEntity a, KlyEntity b) {
    KlyWorld *wa, *wb;
    KlyDVec3 pa, pb;
    if (!kly_world_pos(s, a, &wa, &pa) || !kly_world_pos(s, b, &wb, &pb) || wa != wb) return INFINITY;
    double dx = pa.x - pb.x, dy = pa.y - pb.y, dz = pa.z - pb.z;
    return (float)sqrt(dx * dx + dy * dy + dz * dz);
}

/* ---- water and wind (kly/water.h) ----
 * What e's position is in: the ocean (its waves and tide) or a KlyWater
 * volume; depth is how far below the surface it is (negative above). */
static inline bool kly_water_at(KlyScript *s, KlyEntity e, KlyWaterInfo *out) {
    KlyWorld *w;
    KlyDVec3 p;
    if (out) memset(out, 0, sizeof *out);
    if (!kly_world_pos(s, e, &w, &p)) return false;
    KlyWaterInfo tmp;
    return s->game->water_at(s->game->rt, w, p, out ? out : &tmp);
}
static inline bool kly_in_water(KlyScript *s, KlyEntity e) {
    KlyWaterInfo wi;
    return kly_water_at(s, e, &wi) && wi.in_water;
}
/* The wind at e now (m/s, horizontal). */
static inline KlyVec3 kly_wind(KlyScript *s, KlyEntity e) {
    KlyWorld *w;
    KlyDVec3 p;
    KlyVec3 v = { 0, 0, 0 };
    if (kly_world_pos(s, e, &w, &p)) s->game->wind_at(s->game->rt, w, p, &v);
    return v;
}
/* The sea level of self's world this tick (mean level plus tide). */
static inline double kly_sea_level(KlyScript *s) {
    KlyWorld *w;
    KlyDVec3 p;
    return kly_world_pos(s, s->entity, &w, &p) ? s->game->sea_level(s->game->rt, w) : 0.0;
}
/* A force (at the body's origin) and a torque on e's dynamic body during
 * the next physics step. */
static inline bool kly_add_force(KlyScript *s, KlyEntity e, KlyVec3 force, KlyVec3 torque) {
    return s->game->add_force(s->game->rt, e, force, torque);
}

/* ---- input (actions of the project's input map) ---- */

static inline float kly_action(KlyScript *s, const char *action) { return s->game->action_value(s->game->rt, action); }
static inline bool kly_action_down(KlyScript *s, const char *action) { return s->game->action_down(s->game->rt, action); }
static inline bool kly_action_pressed(KlyScript *s, const char *action) {
    return s->game->action_pressed(s->game->rt, action);
}

/* ---- physics queries (self's world; positions zone-local to self) ---- */

typedef KlyGameHit KlyHit;
/* Closest hit along origin + t * dir (dir normalised here), t <= max_dist,
 * ignoring self. Rays pass character controllers (kly_raycast_all's
 * .characters hits them), but not bodies on the Character layer, such as
 * the runtime player's kinematic body. */
static inline bool kly_raycast(KlyScript *s, KlyVec3 origin, KlyVec3 dir, float max_dist, KlyHit *hit) {
    return s->game->raycast(s->game->rt, s->entity, origin, dir, max_dist, hit);
}
/* Entities whose bodies overlap the sphere, by body id; returns how many
 * (writes up to cap). */
static inline uint32_t kly_overlap_sphere(KlyScript *s, KlyVec3 center, float radius, KlyEntity *out, uint32_t cap) {
    return s->game->overlap_sphere(s->game->rt, s->entity, center, radius, out, cap);
}

/* ---- worlds and shifts ---- */

/* Shifts e to a zone-local point of any zone (any world, KLY_ZONE_REF
 * field) with a .kfx effect (0 = crossfade) over duration seconds (0 = the
 * effect's), waiting for the destination to be resident. 0 on failure. */
static inline KlyShift kly_shift_to(KlyScript *s, KlyEntity e, uint64_t zone, KlyVec3 pos, uint64_t effect,
                                    float duration) {
    KlyWorld *to;
    KlyGlobalPos at;
    if (!s->game->zone_point(s->game->rt, zone, pos, &to, &at)) return 0;
    return s->game->world_shift(s->game->rt, e, &(KlyShiftDesc){ .to_world = to, .position = kly_shift_target(at),
                                                                 .effect = effect, .duration_s = duration,
                                                                 .on_ready = KLY_SHIFT_WAIT,
                                                                 .flags = KLY_SHIFT_CARRY_ATTACHED });
}
/* The shift finished (or never existed). */
static inline bool kly_shift_done(KlyScript *s, KlyShift sh) {
    KlyShiftState st = s->game->shift_state(s->game->rt, sh);
    return st == KLY_SHIFT_DONE || st == KLY_SHIFT_INVALID;
}
/* The i-th world shift event of the last tick (started, arrived, a cue,
 * done: kly/shift.h), false past the last: the events on_shift is called
 * with this tick, for a script that would rather look at them in its
 * update. Reading them takes nothing away from on_shift. */
static inline bool kly_shift_tick_event(KlyScript *s, uint32_t i, KlyShiftEvent *out) {
    return s->game->shift_event && s->game->shift_event(s->game->rt, i, out);
}
static inline const char *kly_world_name(KlyScript *s, KlyWorld *w) { return w ? s->game->world_key(w) : ""; }
/* The world a zone (KLY_ZONE_REF) is in, NULL if none. */
static inline KlyWorld *kly_zone_world(KlyScript *s, uint64_t zone) {
    KlyWorld *w = NULL;
    KlyGlobalPos at;
    return s->game->zone_point(s->game->rt, zone, kly_v3(0, 0, 0), &w, &at) ? w : NULL;
}

/* ---- sky, calendar and sea (kly/celestial.h) ----
 * Of the world the entity is in, from where it stands, at the current
 * tick; false when the world has no celestial system (or e is gone). The
 * same functions of the tick everywhere, so a script may branch on them. */

/* Today's date: year, day of year, month and day of month (indices into
 * kly_sky_system's calendar names), intercalary days, the time of day as
 * the calendar's units. */
static inline bool kly_sky_date(KlyScript *s, KlyCalendarDate *out) {
    KlyWorld *w;
    return s->game->entity_world_pos(s->game->rt, s->entity, &w, NULL) && s->game->celestial_date(s->game->rt, w, out);
}
/* The world's celestial system (calendar names, suns, moons). */
static inline bool kly_sky_system(KlyScript *s, KlyCelestialDesc *out) {
    KlyWorld *w;
    return s->game->entity_world_pos(s->game->rt, s->entity, &w, NULL) && s->game->celestial(s->game->rt, w, out);
}
/* Every sun and moon seen from entity e: directions, elevations, moon
 * phases, which are up. */
static inline bool kly_sky_state_of(KlyScript *s, KlyEntity e, KlyCelestialState *out) {
    KlyWorld *w;
    KlyDVec3 at;
    return s->game->entity_world_pos(s->game->rt, e, &w, &at) && s->game->celestial_state(s->game->rt, w, at, out);
}
static inline bool kly_sky_state(KlyScript *s, KlyCelestialState *out) { return kly_sky_state_of(s, s->entity, out); }
/* The brightest sun up (or false: night, or no system). */
static inline bool kly_sky_sun(KlyScript *s, KlyCelestialBody *out) {
    KlyCelestialState st;
    if (!kly_sky_state(s, &st)) return false;
    for (uint32_t i = 0; i < st.sun_count; ++i)
        if (st.bodies[i].visible && st.bodies[i].elevation > 0) {
            *out = st.bodies[i];
            return true;
        }
    return false;
}
/* Moon i of the system (desc order) as seen from here: phase (0 new, 0.5
 * full), illuminated fraction, whether it is up. */
static inline bool kly_sky_moon(KlyScript *s, uint32_t i, KlyCelestialBody *out) {
    KlyCelestialState st;
    if (!kly_sky_state(s, &st)) return false;
    for (uint32_t k = st.sun_count; k < st.body_count; ++k)
        if (st.bodies[k].index == i) {
            *out = st.bodies[k];
            return true;
        }
    return false;
}
/* The sea level under entity e (height above the datum, metres; rate in
 * metres per second). */
static inline bool kly_tide_of(KlyScript *s, KlyEntity e, KlyTide *out) {
    KlyWorld *w;
    KlyDVec3 at;
    return s->game->entity_world_pos(s->game->rt, e, &w, &at) && s->game->tide(s->game->rt, w, at, out);
}
static inline bool kly_tide(KlyScript *s, KlyTide *out) { return kly_tide_of(s, s->entity, out); }

/* ---- timelines, animation, cameras, assets ---- */

/* Plays / skips a director (a KlyDirector entity, by handle or name). */
static inline bool kly_play(KlyScript *s, KlyEntity director) {
    return director && s->game->director_play(s->game->rt, director);
}
static inline bool kly_skip(KlyScript *s, KlyEntity director) {
    return director && s->game->director_skip(s->game->rt, director);
}
static inline bool kly_playing(KlyScript *s, KlyEntity director) {
    const KlyDirector *d = director ? (const KlyDirector *)kly_script_get_id_(s, director, KLY_ID(KlyDirector)) : NULL;
    return d && d->playing;
}
/* An animator parameter (its animation graph's). */
static inline bool kly_anim_set(KlyScript *s, KlyEntity e, const char *param, float value) {
    return s->game->animator_set(s->game->rt, e, param, value);
}
static inline float kly_anim_get(KlyScript *s, KlyEntity e, const char *param) {
    float v = 0;
    return s->game->animator_get(s->game->rt, e, param, &v) ? v : 0.0f;
}
/* View `view` renders the camera entity named so (a camera brain). */
static inline void kly_follow_camera(KlyScript *s, uint32_t view, const char *camera_name) {
    s->game->view_follow_camera(s->game->rt, view, camera_name);
}
/* An asset's GUID from its path under assets/ (0 if none). */
static inline uint64_t kly_asset_of(KlyScript *s, const char *path) { return s->game->asset(s->game->rt, path); }

/* ---- random numbers ----
 *
 * Deterministic: the same in every run, on every platform and worker count,
 * and after loading a save, because each callback's generator (s->rng) is
 * seeded from the world seed, this entity's GUID, the script, the tick and
 * the callback; the draws within a callback follow from there (splitmix64).
 * Two entities, two scripts or two ticks draw different numbers. Never use
 * rand() or time() in a script: a replay or a save would diverge. */
static inline uint64_t kly_random_u64(KlyScript *s) {
    uint64_t z = (s->rng += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}
static inline uint32_t kly_random_u32(KlyScript *s) { return (uint32_t)(kly_random_u64(s) >> 32); }
/* A float in [0, 1). */
static inline float kly_random(KlyScript *s) { return (float)(kly_random_u64(s) >> 40) * (1.0f / 16777216.0f); }
/* A float in [lo, hi). */
static inline float kly_random_range(KlyScript *s, float lo, float hi) { return lo + (hi - lo) * kly_random(s); }
/* An integer in [lo, hi], both included (lo when hi < lo). */
static inline int32_t kly_random_int(KlyScript *s, int32_t lo, int32_t hi) {
    if (hi <= lo) return lo;
    uint64_t span = (uint64_t)((int64_t)hi - (int64_t)lo) + 1u;
    return (int32_t)((int64_t)lo + (int64_t)(((kly_random_u64(s) >> 32) * span) >> 32));
}
/* True with probability p (0..1). */
static inline bool kly_random_chance(KlyScript *s, float p) { return kly_random(s) < p; }

/* ---- logging (the Console, the log file) ---- */

static inline void kly_logv_(KlyScript *s, KlyLogLevel level, const char *fmt, va_list ap) {
    char buf[1024];
    int n = snprintf(buf, sizeof buf, "[%s] ", s->def ? s->def->name : "script");
    if (n < 0 || (size_t)n >= sizeof buf) n = 0;
    vsnprintf(buf + n, sizeof buf - (size_t)n, fmt, ap);
    s->ctx->api->log(s->ctx, level, buf);
}
static inline void kly_print(KlyScript *s, const char *fmt, ...) KLY_PRINTF(2, 3);
static inline void kly_print(KlyScript *s, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    kly_logv_(s, KLY_LOG_INFO, fmt, ap);
    va_end(ap);
}
static inline void kly_warn(KlyScript *s, const char *fmt, ...) KLY_PRINTF(2, 3);
static inline void kly_warn(KlyScript *s, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    kly_logv_(s, KLY_LOG_WARN, fmt, ap);
    va_end(ap);
}
static inline void kly_error(KlyScript *s, const char *fmt, ...) KLY_PRINTF(2, 3);
static inline void kly_error(KlyScript *s, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    kly_logv_(s, KLY_LOG_ERROR, fmt, ap);
    va_end(ap);
}

/* ---- timeline signals ---- */

/* The i-th timeline signal fired in the last timeline step (signal tracks:
 * kly/timeline.h), with the director that played it; false past the last:
 *
 *     const char *name;
 *     KlyEntity dir;
 *     for (uint32_t i = 0; kly_timeline_signal(s, i, &name, &dir); i++) ...
 *
 * A signal is seen in one tick's callbacks. */
static inline bool kly_timeline_signal(KlyScript *s, uint32_t i, const char **name, KlyEntity *director) {
    const char *n = NULL;
    KlyEntity d = 0;
    if (!s->game->timeline_signal(s->game->rt, i, &n, &d)) return false;
    if (name) *name = n ? n : "";
    if (director) *director = d;
    return true;
}
/* Whether a signal named `name` fired (from `director`, or from any when
 * it is 0). */
static inline bool kly_signal_fired(KlyScript *s, const char *name, KlyEntity director) {
    const char *n;
    KlyEntity d;
    for (uint32_t i = 0; kly_timeline_signal(s, i, &n, &d); i++)
        if ((!director || d == director) && strcmp(n, name) == 0) return true;
    return false;
}

/* ---- game UI ----
 * Show and hide layouts, write widget properties by id and react to what
 * the player did. Clicks and changes made between two ticks arrive at the
 * start of the next, in this tick's callbacks only, and a recorded
 * session replays them, so the simulation stays deterministic:
 *
 *     if (kly_ui_clicked(s, "game.pause")) kly_ui_show(s, "pause");
 *     float vol;
 *     if (kly_ui_changed(s, "volume", &vol)) self->volume = vol;
 *     kly_ui_set_text(s, "score", buf);
 *
 * Reads (kly_ui_value, kly_ui_checked) return what ticks wrote or the
 * delivered changes set: never the UI's live state (it moves at frame
 * rate and isn't there in a headless run). */
static inline bool kly_ui_show(KlyScript *s, const char *layout) { return s->game->ui_show(s->game->rt, layout, true); }
static inline bool kly_ui_hide(KlyScript *s, const char *layout) { return s->game->ui_show(s->game->rt, layout, false); }
static inline bool kly_ui_set_text(KlyScript *s, const char *id, const char *text) {
    return s->game->ui_set(s->game->rt, id, KLY_GAME_UI_PROP_TEXT, 0, text);
}
/* A string table key (ui/strings/): the text follows the player's language. */
static inline bool kly_ui_set_loc(KlyScript *s, const char *id, const char *key) {
    return s->game->ui_set(s->game->rt, id, KLY_GAME_UI_PROP_LOC, 0, key);
}
static inline bool kly_ui_set_value(KlyScript *s, const char *id, float v) {
    return s->game->ui_set(s->game->rt, id, KLY_GAME_UI_PROP_VALUE, v, NULL);
}
static inline bool kly_ui_set_visible(KlyScript *s, const char *id, bool on) {
    return s->game->ui_set(s->game->rt, id, KLY_GAME_UI_PROP_VISIBLE, on ? 1.0f : 0.0f, NULL);
}
static inline bool kly_ui_set_enabled(KlyScript *s, const char *id, bool on) {
    return s->game->ui_set(s->game->rt, id, KLY_GAME_UI_PROP_ENABLED, on ? 1.0f : 0.0f, NULL);
}
static inline bool kly_ui_set_checked(KlyScript *s, const char *id, bool on) {
    return s->game->ui_set(s->game->rt, id, KLY_GAME_UI_PROP_CHECKED, on ? 1.0f : 0.0f, NULL);
}
/* A slider's value (dflt when nothing set or changed it yet). */
static inline float kly_ui_value(KlyScript *s, const char *id, float dflt) {
    float v = dflt;
    return s->game->ui_get(s->game->rt, id, KLY_GAME_UI_PROP_VALUE, &v) ? v : dflt;
}
static inline bool kly_ui_checked(KlyScript *s, const char *id, bool dflt) {
    float v = 0;
    return s->game->ui_get(s->game->rt, id, KLY_GAME_UI_PROP_CHECKED, &v) ? v != 0 : dflt;
}
/* The i-th UI event this tick; false past the last. */
static inline bool kly_ui_event(KlyScript *s, uint32_t i, KlyGameUiEvent *out) {
    return s->game->ui_event(s->game->rt, i, out);
}
/* Whether a widget whose on-click or id is `name` was clicked. */
static inline bool kly_ui_clicked(KlyScript *s, const char *name) {
    KlyGameUiEvent e;
    for (uint32_t i = 0; kly_ui_event(s, i, &e); i++)
        if (e.type == KLY_GAME_UI_CLICK && (strcmp(e.action, name) == 0 || strcmp(e.id, name) == 0)) return true;
    return false;
}
/* Whether the widget with id `id` changed value (its new value in *value). */
static inline bool kly_ui_changed(KlyScript *s, const char *id, float *value) {
    KlyGameUiEvent e;
    bool any = false;
    for (uint32_t i = 0; kly_ui_event(s, i, &e); i++)
        if (e.type == KLY_GAME_UI_CHANGED && strcmp(e.id, id) == 0) {
            if (value) *value = e.value;
            any = true;
        }
    return any;
}
/* Enter in the edit with id `id` (its text in *text, valid this tick). */
static inline bool kly_ui_submitted(KlyScript *s, const char *id, const char **text) {
    KlyGameUiEvent e;
    for (uint32_t i = 0; kly_ui_event(s, i, &e); i++)
        if (e.type == KLY_GAME_UI_SUBMIT && strcmp(e.id, id) == 0) {
            if (text) *text = e.text;
            return true;
        }
    return false;
}

/* ---- characters ----
 * A built character's look, swapped in a tick (re-baked by the next):
 * from a .kchar asset (kly_asset_of(s, "characters/guard.kchar")), or copied
 * from another character entity. kly_open_character_creator opens the
 * player creator over the game UI for an entity; Done changes its look at
 * the start of a later tick, which then sees a KLY_GAME_UI_CHARACTER
 * event (kly_character_created). */
static inline bool kly_set_look(KlyScript *s, KlyEntity e, uint64_t kchar_asset) {
    return s->game->char_set_look(s->game->rt, e, kchar_asset);
}
static inline bool kly_copy_look(KlyScript *s, KlyEntity dst, KlyEntity src) {
    return s->game->char_copy_look(s->game->rt, dst, src);
}
static inline bool kly_open_character_creator(KlyScript *s, KlyEntity e) { return s->game->char_creator(s->game->rt, e); }
/* An expression on a character entity: one of the 52 expression shapes by
 * name (kly_char_expression_name: "jawOpen", "eyeBlinkLeft",
 * "mouthSmileRight"), weight 0..1 (clamped), NaN to give it back to the
 * clips and graphs. It holds until set again and plays the same in a
 * replay (ticks set it). False for an unknown name, an entity without a
 * character, or before its first bake has landed (try the next tick). */
static inline bool kly_set_expression(KlyScript *s, KlyEntity e, const char *name, float weight) {
    return s->game->char_set_expression(s->game->rt, e, name, weight);
}
/* Whether the creator closed this tick (*done: Done rather than Cancel). */
static inline bool kly_character_created(KlyScript *s, bool *done) {
    KlyGameUiEvent e;
    for (uint32_t i = 0; kly_ui_event(s, i, &e); i++)
        if (e.type == KLY_GAME_UI_CHARACTER) {
            if (done) *done = e.value != 0;
            return true;
        }
    return false;
}

/* ---- sounds (kly/sound.h) ----
 * Play an audio asset from a script: once or looping, in both ears or from
 * an entity or a point, on one of the buses (effects, music, ambience,
 * voice, interface). Each call returns a handle to stop the sound or
 * change its volume and pitch:
 *
 *     uint64_t ding = kly_asset_of(s, "sounds/ding.wav");
 *     kly_sound_play(s, ding, 1.0f);                       // once, 2D
 *     kly_sound_play_on(s, kly_self(s), ding, 0.8f);       // from this entity
 *     self->music = kly_music_play(s, kly_asset_of(s, "music/hall.ogg"), 0.5f);
 *     kly_sound_set_volume(s, self->music, 0.2f);
 *     kly_sound_stop(s, self->music);
 *
 * A call is part of the simulation: a replay makes the same calls at the
 * same ticks and gets the same handles (keep them in fields: a save keeps
 * looping sounds playing, and the handle with them). The mixer only plays
 * what the ticks asked for. Volumes are linear: 1 as recorded, 0 silent. */
static inline KlySound kly_sound_play_desc(KlyScript *s, const KlySoundDesc *d) {
    return s->game->sound_play(s->game->rt, s->entity, d);
}
/* Once, in both ears, on the effects bus. */
static inline KlySound kly_sound_play(KlyScript *s, uint64_t asset, float volume) {
    return kly_sound_play_desc(s, &(KlySoundDesc){ .asset = asset, .volume = volume });
}
/* Looping, in both ears, on the effects bus (ambience: kly_sound_play_desc). */
static inline KlySound kly_sound_loop(KlyScript *s, uint64_t asset, float volume) {
    return kly_sound_play_desc(s, &(KlySoundDesc){ .asset = asset, .volume = volume, .loop = true });
}
/* Looping, in both ears, on the music bus. */
static inline KlySound kly_music_play(KlyScript *s, uint64_t asset, float volume) {
    return kly_sound_play_desc(s, &(KlySoundDesc){ .asset = asset, .bus = KLY_SOUND_MUSIC, .volume = volume, .loop = true });
}
/* Once, from entity e (it follows e while it plays). */
static inline KlySound kly_sound_play_on(KlyScript *s, KlyEntity e, uint64_t asset, float volume) {
    return kly_sound_play_desc(s, &(KlySoundDesc){ .asset = asset, .volume = volume, .place = KLY_SOUND_ON_ENTITY, .entity = e });
}
/* Once, from a point in self's zone (zone-local metres). */
static inline KlySound kly_sound_play_at(KlyScript *s, KlyVec3 pos, uint64_t asset, float volume) {
    return kly_sound_play_desc(s, &(KlySoundDesc){ .asset = asset, .volume = volume, .place = KLY_SOUND_AT_POINT, .point = pos });
}
static inline bool kly_sound_stop(KlyScript *s, KlySound h) { return s->game->sound_set(s->game->rt, h, 0, 0); }
static inline bool kly_sound_set_volume(KlyScript *s, KlySound h, float volume) {
    return s->game->sound_set(s->game->rt, h, 1, volume);
}
static inline bool kly_sound_set_pitch(KlyScript *s, KlySound h, float pitch) {
    return s->game->sound_set(s->game->rt, h, 2, pitch);
}
/* Whether a looping sound still plays (false for one-shots). */
static inline bool kly_sound_looping(KlyScript *s, KlySound h) { return s->game->sound_set(s->game->rt, h, 3, 0); }
/* A bus's volume (KlySoundBus; 1 to start with, saved with the game). */
static inline void kly_sound_set_bus_volume(KlyScript *s, uint32_t bus, float volume) {
    s->game->sound_bus(s->game->rt, bus, volume < 0 ? 0 : volume);
}
static inline float kly_sound_bus_volume(KlyScript *s, uint32_t bus) { return s->game->sound_bus(s->game->rt, bus, -1.0f); }
/* Start or stop the Sound Emitter on e (at the end of this tick). */
static inline bool kly_sound_emitter_play(KlyScript *s, KlyEntity e) {
    KlySoundEmitter *em = (KlySoundEmitter *)kly_script_get_mut_id_(s, e, KLY_ID(KlySoundEmitter));
    if (em) em->playing = true;
    return em != NULL;
}
static inline bool kly_sound_emitter_stop(KlyScript *s, KlyEntity e) {
    KlySoundEmitter *em = (KlySoundEmitter *)kly_script_get_mut_id_(s, e, KLY_ID(KlySoundEmitter));
    if (em) em->playing = false;
    return em != NULL;
}

/* ---- save slots (kly/save_slots.h) ----
 * A game's own save menu: save to a named or numbered slot with a line of
 * text of its own, list the slots, load one, delete one. A request is
 * carried out at the end of the tick that asks; the next tick sees how it
 * went:
 *
 *     if (kly_ui_clicked(s, "menu.save")) kly_save_slot(s, 1, "Entrance Hall");
 *     KlySaveStatus st;
 *     if (kly_save_finished(s, &st) && !st.ok) kly_ui_set_text(s, "menu.error", st.error);
 *
 *     KlySaveSlot slots[8];
 *     uint32_t n = kly_save_list(s, slots, 8);   // newest first
 *
 * A load replaces the whole game at the end of the tick, scripts' fields
 * included (they are saved like every component), so the next tick runs
 * the loaded game; kly_save_finished tells its scripts it happened. A
 * replay repeats saves and loads from its recording, files untouched. */
static inline bool kly_save_game(KlyScript *s, const char *slot, const char *meta) {
    return s->game->save_request(s->game->rt, KLY_SAVE_OP_SAVE, slot, meta);
}
static inline bool kly_load_game(KlyScript *s, const char *slot) {
    return s->game->save_request(s->game->rt, KLY_SAVE_OP_LOAD, slot, NULL);
}
static inline bool kly_delete_game(KlyScript *s, const char *slot) {
    return s->game->save_request(s->game->rt, KLY_SAVE_OP_DELETE, slot, NULL);
}
/* Numbered slots: "slot1", "slot2", ... */
static inline bool kly_save_slot(KlyScript *s, uint32_t n, const char *meta) {
    char name[KLY_SAVE_SLOT_NAME_MAX];
    kly_save_slot_numbered(n, name);
    return kly_save_game(s, name, meta);
}
static inline bool kly_load_slot(KlyScript *s, uint32_t n) {
    char name[KLY_SAVE_SLOT_NAME_MAX];
    kly_save_slot_numbered(n, name);
    return kly_load_game(s, name);
}
static inline bool kly_delete_slot(KlyScript *s, uint32_t n) {
    char name[KLY_SAVE_SLOT_NAME_MAX];
    kly_save_slot_numbered(n, name);
    return kly_delete_game(s, name);
}
/* The slots, newest first: writes up to cap, returns how many there are. */
static inline uint32_t kly_save_list(KlyScript *s, KlySaveSlot *out, uint32_t cap) {
    return s->game->save_slots(s->game->rt, out, cap);
}
static inline void kly_save_status(KlyScript *s, KlySaveStatus *out) { s->game->save_status(s->game->rt, out); }
/* A request is waiting for the end of this tick. */
static inline bool kly_save_busy(KlyScript *s) {
    KlySaveStatus st;
    kly_save_status(s, &st);
    return st.pending != 0;
}
/* A save, load or delete finished at the end of the last tick (true in
 * this tick only); *out says which and how. */
static inline bool kly_save_finished(KlyScript *s, KlySaveStatus *out) {
    KlySaveStatus st;
    kly_save_status(s, &st);
    if (out) *out = st;
    return st.finished;
}
/* The game was loaded at the end of the last tick (a slot, or the
 * player's --load before the first tick). */
static inline bool kly_game_loaded(KlyScript *s) {
    KlySaveStatus st;
    return kly_save_finished(s, &st) && st.op == KLY_SAVE_OP_LOAD && st.ok;
}

/* ---- physics queries: every hit, shapes, layer masks, characters ----
 * Like kly_raycast (self's world, zone-local positions, self ignored),
 * with a filter (NULL: every layer but Sensor, no characters):
 *   KlyHitFilter f = { .mask = KLY_LAYER_BIT(KLY_LAYER_STATIC) | KLY_LAYER_BIT(kly_layer(s, "Enemies")),
 *                      .characters = true };
 * Casts return every hit, nearest first (equal distances: by entity GUID,
 * terrain and tiles last), each entity once at its nearest; write up to
 * cap; return how many there are (cap 1: the nearest). A shape that
 * starts inside something hits it at distance 0. Overlaps return the
 * entities touching a shape, by GUID (terrain and tiles left out).
 * .characters adds character controllers (the player), which rays and
 * shapes otherwise pass through, on the Character layer. */
typedef KlyGameFilter KlyHitFilter;
typedef KlyGameShape KlyCastShape;
static inline KlyCastShape kly_cast_sphere(float radius) { return (KlyCastShape){ .type = KLY_SHAPE_SPHERE, .radius = radius }; }
/* A capsule whose axis is rot's y: half_height from the centre to each of
 * its end spheres' centres. */
static inline KlyCastShape kly_cast_capsule(float half_height, float radius, KlyQuat rot) {
    return (KlyCastShape){ .type = KLY_SHAPE_CAPSULE, .rot = rot, .radius = radius, .half_height = half_height };
}
static inline KlyCastShape kly_cast_box(KlyVec3 half_extents, KlyQuat rot) {
    return (KlyCastShape){ .type = KLY_SHAPE_BOX, .rot = rot, .half_extents = half_extents };
}
static inline uint32_t kly_raycast_all(KlyScript *s, KlyVec3 origin, KlyVec3 dir, float max_dist, const KlyHitFilter *f,
                                       KlyHit *hits, uint32_t cap) {
    return s->game->cast(s->game->rt, s->entity, NULL, origin, dir, max_dist, f, hits, cap);
}
static inline uint32_t kly_shape_cast(KlyScript *s, KlyCastShape shape, KlyVec3 center, KlyVec3 dir, float max_dist,
                                      const KlyHitFilter *f, KlyHit *hits, uint32_t cap) {
    return s->game->cast(s->game->rt, s->entity, &shape, center, dir, max_dist, f, hits, cap);
}
static inline uint32_t kly_sphere_cast(KlyScript *s, KlyVec3 center, float radius, KlyVec3 dir, float max_dist,
                                       const KlyHitFilter *f, KlyHit *hits, uint32_t cap) {
    return kly_shape_cast(s, kly_cast_sphere(radius), center, dir, max_dist, f, hits, cap);
}
static inline uint32_t kly_capsule_cast(KlyScript *s, KlyVec3 center, float half_height, float radius, KlyQuat rot,
                                        KlyVec3 dir, float max_dist, const KlyHitFilter *f, KlyHit *hits, uint32_t cap) {
    return kly_shape_cast(s, kly_cast_capsule(half_height, radius, rot), center, dir, max_dist, f, hits, cap);
}
static inline uint32_t kly_box_cast(KlyScript *s, KlyVec3 center, KlyVec3 half_extents, KlyQuat rot, KlyVec3 dir,
                                    float max_dist, const KlyHitFilter *f, KlyHit *hits, uint32_t cap) {
    return kly_shape_cast(s, kly_cast_box(half_extents, rot), center, dir, max_dist, f, hits, cap);
}
static inline uint32_t kly_overlap(KlyScript *s, KlyCastShape shape, KlyVec3 center, const KlyHitFilter *f,
                                   KlyEntity *out, uint32_t cap) {
    return s->game->overlap(s->game->rt, s->entity, &shape, center, f, out, cap);
}
static inline uint32_t kly_overlap_box(KlyScript *s, KlyVec3 center, KlyVec3 half_extents, KlyQuat rot,
                                       const KlyHitFilter *f, KlyEntity *out, uint32_t cap) {
    return kly_overlap(s, kly_cast_box(half_extents, rot), center, f, out, cap);
}
static inline uint32_t kly_overlap_capsule(KlyScript *s, KlyVec3 center, float half_height, float radius, KlyQuat rot,
                                           const KlyHitFilter *f, KlyEntity *out, uint32_t cap) {
    return kly_overlap(s, kly_cast_capsule(half_height, radius, rot), center, f, out, cap);
}
/* A layer by name, as Project Settings > Physics Layers names it ("Enemies")
 * or built in ("Static", "Character"); -1 if none. A mask of no layer (0)
 * means every layer, so check for -1. */
static inline int32_t kly_layer(KlyScript *s, const char *name) { return s->game->physics_layer(s->game->rt, name); }

/* ---- input rebinding (an options screen's controls) ----
 * Bindings belong to the player: changes go into input.user beside the
 * player's settings.user, not into saves, and a recording keeps the
 * bindings it started with and each change, so a replay is exact.
 *   kly_input_listen(s, "jump", 0, 0)   the next key, button, stick or
 *       mouse motion pressed becomes jump's first binding (slot ==
 *       kly_input_binding_count: a new one); a later tick sees
 *       kly_input_rebound. Escape cancels. sources: KLY_LISTEN_* (0: all).
 *   kly_input_rebind(s, "jump", 0, &b)  sets it from code (NULL removes it)
 *   kly_input_reset(s, "jump")          the project's bindings (NULL: all)
 * kly_input_binding / _label show what an action is bound to. */
static inline bool kly_input_rebind(KlyScript *s, const char *action, uint32_t slot, const KlyBinding *b) {
    return s->game->input_rebind(s->game->rt, action, slot, b);
}
static inline bool kly_input_listen(KlyScript *s, const char *action, uint32_t slot, uint32_t sources) {
    return s->game->input_listen(s->game->rt, action, slot, sources);
}
/* Whether an action is listening (*action: which). */
static inline bool kly_input_listening(KlyScript *s, const char **action) {
    return s->game->input_listening(s->game->rt, action);
}
static inline bool kly_input_reset(KlyScript *s, const char *action) { return s->game->input_reset(s->game->rt, action); }
static inline bool kly_input_binding(KlyScript *s, const char *action, uint32_t i, KlyBinding *out) {
    return s->game->input_binding(s->game->rt, action, i, out);
}
static inline uint32_t kly_input_binding_count(KlyScript *s, const char *action) {
    uint32_t n = 0;
    while (kly_input_binding(s, action, n, NULL)) n++;
    return n;
}
/* "Space", "Mouse Left", "Gamepad South", "Mouse X" (with a minus sign for
 * a negative scale); false past the last binding. */
static inline bool kly_input_binding_label(KlyScript *s, const char *action, uint32_t i, char *buf, uint32_t cap) {
    KlyBinding b;
    return kly_input_binding(s, action, i, &b) && s->game->input_binding_label(s->game->rt, &b, buf, cap);
}
/* Whether a listen ended this tick (*action: which; *bound: a control was
 * taken rather than Escape pressed). */
static inline bool kly_input_rebound(KlyScript *s, const char **action, bool *bound) {
    KlyGameUiEvent e;
    for (uint32_t i = 0; kly_ui_event(s, i, &e); i++)
        if (e.type == KLY_GAME_UI_REBIND && (!strcmp(e.action, "input.bound") || !strcmp(e.action, "input.cancelled"))) {
            if (action) *action = e.id;
            if (bound) *bound = strcmp(e.action, "input.bound") == 0;
            return true;
        }
    return false;
}

/* ======================================================================
 * Timers, events and prefabs
 * ====================================================================== */

/* on_timer and on_event in a KLY_SCRIPT list. */
#define KLY__CB_DECL_on_timer(T) KLY__CB1(T, on_timer, const KlyTimerEvent *)
#define KLY__CB_DECL_on_event(T) KLY__CB1(T, on_event, const KlyScriptEvent *)
#define KLY__CB_SET_on_timer(T) .on_timer = T##__kly_on_timer,
#define KLY__CB_SET_on_event(T) .on_event = T##__kly_on_event,

/* ---- timers ----
 * A timer belongs to the script that starts it, on its entity: it fires
 * as on_timer(s, self, t) on that script, and kly_timer_fired is true for
 * it in that tick's callbacks:
 *
 *     KLY_SCRIPT(Bomb, BOMB_FIELDS, on_start, on_timer)
 *     static void Bomb_on_start(KlyScript *s, Bomb *self) {
 *         kly_timer_start(s, 3.0, "fuse");             // once, in 3 s
 *         kly_timer_repeat(s, 0.5, "blink");           // every 0.5 s
 *     }
 *     static void Bomb_on_timer(KlyScript *s, Bomb *self, const KlyTimerEvent *t) {
 *         if (kly_timer_is(t, "fuse")) kly_destroy(s, kly_self(s));
 *     }
 *
 * Time is counted in ticks: seconds become the nearest whole number of
 * ticks (at least one), the same in every run. A timer started in tick N
 * for k ticks fires in tick N + k, in the Update phase after on_start and
 * before on_fixed_update; a repeating one then every period. Within a
 * tick, timers fire script by script (KlyScriptOptions.order, then name),
 * entity by entity (GUID order) and, on one entity, by the tick they were
 * due, then in the order they were started.
 *
 * Timers live in the script's hidden script_timers field, so they are
 * saved with the entity, kept by a hot reload and checked by replays; a
 * copy (kly_spawn) or a prefab instance starts without any. While the
 * script is disabled, its timers keep counting, and one that comes due
 * fires on the first tick the script runs again (a repeating one fires
 * once for the beats it missed and keeps its beat). Removing the script
 * or destroying the entity ends them. */
static inline uint64_t kly_seconds_to_ticks(const KlyScript *s, double seconds) {
    double t = s->dt > 0 ? seconds / (double)s->dt + 0.5 : 1.0;
    return t >= 1.0 ? (t < 9.0e15 ? (uint64_t)t : (uint64_t)9.0e15) : 1u;
}
static inline KlyTimer kly_timer_start_ticks(KlyScript *s, uint64_t ticks, const char *name) {
    return s->game->timer_start(s->game->rt, s, ticks, 0, name);
}
static inline KlyTimer kly_timer_repeat_ticks(KlyScript *s, uint64_t ticks, const char *name) {
    return s->game->timer_start(s->game->rt, s, ticks, ticks ? ticks : 1, name);
}
/* Once, `seconds` from now. name may be NULL. */
static inline KlyTimer kly_timer_start(KlyScript *s, double seconds, const char *name) {
    return kly_timer_start_ticks(s, kly_seconds_to_ticks(s, seconds), name);
}
/* Every `seconds`, the first time `seconds` from now. */
static inline KlyTimer kly_timer_repeat(KlyScript *s, double seconds, const char *name) {
    return kly_timer_repeat_ticks(s, kly_seconds_to_ticks(s, seconds), name);
}
/* Stops a timer (false: it wasn't running). */
static inline bool kly_timer_cancel(KlyScript *s, KlyTimer t) {
    return t && s->game->timer_cancel(s->game->rt, s, t, NULL) > 0;
}
/* Stops every timer of this script named `name` (NULL: all of them). */
static inline uint32_t kly_timer_cancel_named(KlyScript *s, const char *name) {
    return s->game->timer_cancel(s->game->rt, s, 0, name);
}
/* Ticks until it fires (-1: not running). 1 means the next tick. */
static inline int64_t kly_timer_left_ticks(KlyScript *s, KlyTimer t) {
    return t ? s->game->timer_left(s->game->rt, s, t, NULL) : -1;
}
/* Seconds until it fires (-1: not running). */
static inline double kly_timer_left(KlyScript *s, KlyTimer t) {
    int64_t n = kly_timer_left_ticks(s, t);
    return n < 0 ? -1.0 : (double)n * (double)s->dt;
}
/* The same for the first running timer named `name` (the soonest). */
static inline double kly_timer_left_named(KlyScript *s, const char *name) {
    int64_t n = s->game->timer_left(s->game->rt, s, 0, name ? name : "");
    return n < 0 ? -1.0 : (double)n * (double)s->dt;
}
static inline bool kly_timer_running(KlyScript *s, const char *name) {
    return s->game->timer_left(s->game->rt, s, 0, name ? name : "") >= 0;
}
/* Whether a timer named `name` of this script fired this tick (any
 * callback of the tick can ask, on_timer or not). */
static inline bool kly_timer_fired(KlyScript *s, const char *name) {
    return s->game->timer_fired(s->game->rt, s, 0, name ? name : "");
}
static inline bool kly_timer_is(const KlyTimerEvent *t, const char *name) {
    return t && t->name && name && strcmp(t->name, name) == 0;
}

/* ---- events ----
 * A named event with a small payload, for another entity's scripts
 * (kly_send) or every script (kly_broadcast); each script that lists
 * on_event gets it:
 *
 *     kly_send(s, door, "open", &(KlyScriptEvent){ .value = 2.0 });
 *     kly_broadcast(s, "alarm", NULL);
 *
 *     static void Door_on_event(KlyScript *s, Door *self, const KlyScriptEvent *ev) {
 *         if (kly_event_is(ev, "open")) self->open_for = ev->value;
 *     }
 *
 * Events are delivered in the tick they are sent, never at once: the ones
 * sent up to and in on_update after every on_update (Update phase), later
 * ones (on_late_update, contacts) after the contact callbacks. They arrive
 * in the order they were sent; for each, the target's scripts in script
 * order, or for a broadcast every running script with on_event by script
 * order and then GUID. Events sent from on_event are delivered in the
 * same round, after the ones already queued (up to KLY_EVENT_MAX_PER_TICK
 * a tick; past it kly_send returns false). Only running scripts (started
 * and enabled) receive them, and an entity made in this tick isn't there
 * yet. Because nothing waits between ticks, saves and replays carry them
 * without any state of their own. The name and text are copied (up to
 * KLY_EVENT_TEXT_MAX - 1 bytes) and valid during on_event only. */
#define KLY_EVENT_MAX_PER_TICK 4096u
static inline bool kly_send(KlyScript *s, KlyEntity target, const char *name, const KlyScriptEvent *payload) {
    return target && s->game->event_send(s->game->rt, s, target, false, name, payload);
}
static inline bool kly_broadcast(KlyScript *s, const char *name, const KlyScriptEvent *payload) {
    return s->game->event_send(s->game->rt, s, 0, true, name, payload);
}
static inline bool kly_event_is(const KlyScriptEvent *ev, const char *name) {
    return ev && ev->name && name && strcmp(ev->name, name) == 0;
}

/* ---- prefabs ----
 * A .kprefab asset's entities (its root and the root's children, kly/
 * prefab.h) made in self's zone with the root at a zone-local position,
 * and the prefabs nested in it, each under its parent there so it moves
 * with it; each entity gets a GUID from the game's sequence
 * (deterministic: the prefab's own entities in file order, then its
 * nested prefabs', depth first). They start from the values saved in the
 * prefab file,
 * never from another instance's current state; their scripts' on_awake
 * and on_start run from the next group of callbacks on. Returns the
 * root's handle (valid until the end of the phase, like kly_spawn's), 0
 * when the asset isn't a prefab that loads. */
static inline KlyEntity kly_spawn_prefab(KlyScript *s, uint64_t prefab, KlyVec3 pos) {
    return s->game->spawn_prefab(s->game->rt, prefab, s->entity, pos);
}
/* The same by path under assets/ ("prefabs/crate.kprefab"). */
static inline KlyEntity kly_spawn_prefab_path(KlyScript *s, const char *path, KlyVec3 pos) {
    return kly_spawn_prefab(s, kly_asset_of(s, path), pos);
}

/* ---- built-in shapes ----
 * A grey-box shape (kly/assets.h, "built-in models": KLY_BUILTIN_CUBE,
 * _SPHERE, _CYLINDER, _CAPSULE, _PLANE, _RAMP) as a new entity in self's
 * zone at a zone-local position, like the editor's Add Shape: its
 * KlyStaticMesh is the built-in model (KLY_BUILTIN_MODEL_CUBE, ...), with
 * the collider that fits it (kly_builtin_shape_collider) and a rigid body
 * of `motion` (kly_rigid_body_default). It is also KlyDynamic: shapes
 * made while the game runs are drawn on their own (static meshes are only
 * batched as a zone loads). 0 for KLY_BUILTIN_NONE. The handle is valid
 * until the end of the phase, like kly_spawn's. */
static inline KlyEntity kly_spawn_shape(KlyScript *s, KlyBuiltinShape shape, KlyVec3 pos, KlyMotionType motion) {
    uint64_t model = kly_builtin_model(shape);
    KlyEntity e = model ? kly_spawn(s, KLY_ENTITY_NULL, pos) : KLY_ENTITY_NULL;
    if (!e) return KLY_ENTITY_NULL;
    KlyStaticMesh sm = { model, 0, 0 };
    KlyCollider col = kly_builtin_shape_collider(shape);
    KlyRigidBody rb = kly_rigid_body_default(motion);
    kly_script_set_id_(s, e, KLY_ID(KlyStaticMesh), &sm);
    kly_script_set_id_(s, e, KLY_ID(KlyCollider), &col);
    kly_script_set_id_(s, e, KLY_ID(KlyRigidBody), &rb);
    if (KLY_ID(KlyDynamic)) s->ctx->api->add_id(s->ecs, e, KLY_ID(KlyDynamic));
    return e;
}

/* ---- the hierarchy ----
 * Parents and children are ChildOf pairs; a child's transform is in its
 * parent's space. Child order is the sibling order (the authored order:
 * file order, the Outliner's; spawned children after the others), the
 * same in every run, replay and load, so every lookup below is
 * deterministic; the searches go depth first, an entity before its
 * children.
 *
 * kly_parent(s, e)                 e's parent, 0 at the top
 * kly_children(s, e, out, cap)     e's children: writes up to cap, returns how many there are
 * kly_child(s, e, name)            e's first child named `name`, 0 none
 * kly_find_child(s, e, path)       a descendant by a path of names, "Arm/Hand" (transform.Find), 0 none
 * kly_get_in_children(s, e, T)     const T * on e or its first descendant with one (GetComponentInChildren),
 *                                  *found (optional, kly_get_in_children_id) gets the entity
 * kly_find_all_in_children(s, e, T, out, cap)
 *                                  e and its descendants with T, in that order (GetComponentsInChildren):
 *                                  writes up to cap entities, returns how many there are
 * kly_get_in_parent(s, e, T)       const T * on e or the nearest entity above it with one (GetComponentInParent)
 * kly_prefab_root(s, e)            the root of the prefab instance e is part of (a nested prefab's
 *                                  instance is its own), 0 none */
#define KLY_SCRIPT_MAX_CHILDREN 256u
#define KLY_SCRIPT_MAX_DEPTH 32u
static inline KlyEntity kly_parent(KlyScript *s, KlyEntity e) {
    return e ? s->ctx->api->target(s->ecs, e, KLY_ID(ChildOf), 0) : KLY_ENTITY_NULL;
}
static inline uint32_t kly_children(KlyScript *s, KlyEntity e, KlyEntity *out, uint32_t cap) {
    return e ? s->game->children(s->game->rt, e, out, cap) : 0;
}
static inline KlyEntity kly_child(KlyScript *s, KlyEntity e, const char *name) {
    KlyEntity kids[KLY_SCRIPT_MAX_CHILDREN];
    uint32_t n = kly_children(s, e, kids, KLY_SCRIPT_MAX_CHILDREN);
    for (uint32_t i = 0; name && i < n && i < KLY_SCRIPT_MAX_CHILDREN; i++) {
        const char *nm = kly_name(s, kids[i]);
        if (nm && strcmp(nm, name) == 0) return kids[i];
    }
    return KLY_ENTITY_NULL;
}
static inline KlyEntity kly_find_child(KlyScript *s, KlyEntity e, const char *path) {
    char part[128];
    while (e && path && *path) {
        size_t n = 0;
        while (path[n] && path[n] != '/') n++;
        if (n >= sizeof part) return KLY_ENTITY_NULL;
        memcpy(part, path, n);
        part[n] = 0;
        if (n) e = kly_child(s, e, part);
        path += n + (path[n] == '/');
    }
    return path ? e : KLY_ENTITY_NULL;
}
/* Depth first from e: every entity with `id`, up to cap into out (and
 * stops at the first with stop_first); returns how many were found. */
static inline uint32_t kly_script_walk_(KlyScript *s, KlyEntity e, KlyId id, KlyEntity *out, uint32_t cap, uint32_t n,
                                        bool stop_first, uint32_t depth) {
    if (!e || depth > KLY_SCRIPT_MAX_DEPTH) return n;
    if (kly_script_has_id_(s, e, id)) {
        if (n < cap) out[n] = e;
        n++;
        if (stop_first) return n;
    }
    KlyEntity kids[KLY_SCRIPT_MAX_CHILDREN];
    uint32_t k = kly_children(s, e, kids, KLY_SCRIPT_MAX_CHILDREN);
    for (uint32_t i = 0; i < k && i < KLY_SCRIPT_MAX_CHILDREN; i++) {
        n = kly_script_walk_(s, kids[i], id, out, cap, n, stop_first, depth + 1);
        if (stop_first && n) return n;
    }
    return n;
}
static inline const void *kly_get_in_children_id(KlyScript *s, KlyEntity e, KlyId id, KlyEntity *found) {
    KlyEntity at = KLY_ENTITY_NULL;
    if (id) kly_script_walk_(s, e, id, &at, 1, 0, true, 0);
    if (found) *found = at;
    return at ? kly_script_get_id_(s, at, id) : NULL;
}
#define kly_get_in_children(s, e, T) ((const T *)kly_get_in_children_id((s), (e), KLY_ID(T), NULL))
static inline uint32_t kly_find_all_in_children_id(KlyScript *s, KlyEntity e, KlyId id, KlyEntity *out, uint32_t cap) {
    return id ? kly_script_walk_(s, e, id, out, cap, 0, false, 0) : 0;
}
#define kly_find_all_in_children(s, e, T, out, cap) kly_find_all_in_children_id((s), (e), KLY_ID(T), (out), (cap))
static inline const void *kly_get_in_parent_id(KlyScript *s, KlyEntity e, KlyId id, KlyEntity *found) {
    for (uint32_t d = 0; id && e && d <= KLY_SCRIPT_MAX_DEPTH; d++, e = kly_parent(s, e))
        if (kly_script_has_id_(s, e, id)) {
            if (found) *found = e;
            return kly_script_get_id_(s, e, id);
        }
    if (found) *found = KLY_ENTITY_NULL;
    return NULL;
}
#define kly_get_in_parent(s, e, T) ((const T *)kly_get_in_parent_id((s), (e), KLY_ID(T), NULL))
static inline KlyEntity kly_prefab_root(KlyScript *s, KlyEntity e) {
    return e ? s->game->prefab_root(s->game->rt, e) : KLY_ENTITY_NULL;
}

KLY_EXTERN_C_END

#endif
