/* src/pickups/pickups.c: spinning pickups the player collects by walking
 * into them (docs/manual/gameplay/components.md). */
// [head]
#include "kly/runtime.h" /* KlyGameApi, KlyPlayer; module.h and ecs.h come with it */

#include <math.h>
#include <stdlib.h>

KLY_MODULE_DECLARE()

KLY_MODULE_USES(KlyTransform)
KLY_MODULE_USES(KlyPlayer)
KLY_MODULE_USES(InZone)
// [/head]

// [components]
#define SPIN_FIELDS(F) F(float, speed, KLY_RANGE(-720.0, 720.0) KLY_UNITS("deg/s"))
KLY_COMPONENT(Spin, SPIN_FIELDS)
KLY_COMPONENT_IMPL(Spin, SPIN_FIELDS)

#define PICKUP_FIELDS(F)                                   \
    F(float, radius, KLY_RANGE(0.0, 20.0) KLY_UNITS("m"))  \
    F(uint32_t, value, KLY_RANGE(0.0, 1000.0))
KLY_COMPONENT(Pickup, PICKUP_FIELDS)
KLY_COMPONENT_IMPL(Pickup, PICKUP_FIELDS)

/* On the player, added the first time it collects something. */
#define SCORE_FIELDS(F)                       \
    F(uint32_t, points, KLY_READ_ONLY)        \
    F(uint32_t, picked, KLY_READ_ONLY)        \
    F(uint64_t, last_guid, KLY_READ_ONLY)
KLY_COMPONENT(Score, SCORE_FIELDS)
KLY_COMPONENT_IMPL(Score, SCORE_FIELDS)
// [/components]

// [state]
typedef struct Pickups {
    KlyModuleCtx *ctx;
    const KlyGameApi *g; /* the runtime, through its function table */
    KlyQuery *pickups;
} Pickups;
// [/state]

// [spin]
/* A query system: the scheduler may run it on a job thread, and with
 * multi_threaded it splits its chunks across workers. It touches only the
 * rows it is handed. */
static void spin_system(KlyIter *it) {
    const Spin *s = kly_field(it, Spin, 0);
    KlyTransform *tr = kly_field(it, KlyTransform, 1);
    for (uint32_t i = 0; i < it->count; ++i) {
        float a = s[i].speed * 0.017453293f * it->dt;
        tr[i].rot = kly_quat_norm(kly_quat_mul(kly_quat_axis_angle(kly_v3(0, 1, 0), a), tr[i].rot));
    }
}
// [/spin]

// [collect]
/* An exclusive system (no query): runs alone, on the main thread, so it may
 * call the game API and read any entity. */
static void collect_system(KlyIter *it) {
    Pickups *p = it->ctx;
    const KlyModuleApi *api = p->ctx->api;
    KlyEcs *ecs = p->ctx->ecs;
    KlyRuntime *rt = p->g->rt;

    KlyEntity player = p->g->entity_by_guid(rt, KLY_RUNTIME_PLAYER_GUID);
    KlyWorld *pw;
    KlyDVec3 pp;
    if (!player || !p->g->entity_world_pos(rt, player, &pw, &pp)) return;
    Score *score = api->get_mut_id(ecs, player, KLY_ID(Score));
    if (!score) { /* deferred: the component lands at the end of the phase */
        api->set_id(ecs, player, KLY_ID(Score), &(Score){ 0 });
        return;
    }
    for (KlyIter q = api->query_iter(ecs, p->pickups); api->query_next(&q);) {
        const Pickup *pk = kly_field(&q, Pickup, 0);
        const Spin *spin = kly_field(&q, Spin, 2); /* optional term: NULL when this batch has none */
        for (uint32_t i = 0; i < q.count; ++i) {
            KlyEntity e = q.entities[i];
            KlyWorld *w;
            KlyDVec3 c;
            if (!p->g->entity_world_pos(rt, e, &w, &c) || w != pw) continue;
            double dx = pp.x - c.x, dy = pp.y - c.y, dz = pp.z - c.z;
            if (dx * dx + dy * dy + dz * dz > (double)pk[i].radius * pk[i].radius) continue;
            score->points += pk[i].value * (spin ? 2u : 1u); /* spinning ones count double */
            score->picked++;
            score->last_guid = p->g->entity_guid(rt, e);
            kly_mod_logf(p->ctx, KLY_LOG_INFO, "picked up %016llx: %u points",
                         (unsigned long long)score->last_guid, score->points);
            api->entity_delete(ecs, e); /* deferred too: gone at the end of the phase */
        }
    }
}
// [/collect]

// [observer]
/* Runs when a Score is added (after its value is constructed). */
static void score_added(KlyEcs *ecs, KlyEntity e, KlyId id, void *data, void *user) {
    (void)ecs, (void)id, (void)data;
    Pickups *p = user;
    kly_mod_logf(p->ctx, KLY_LOG_INFO, "entity %llu keeps score now", (unsigned long long)e);
}
// [/observer]

// [load]
KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {
    const KlyGameApi *g = ctx->host_user;
    if (!g || g->version != KLY_GAME_API_VERSION || g->size < sizeof(KlyGameApi)) {
        kly_mod_logf(ctx, KLY_LOG_ERROR, "pickups needs the runtime's game API version %u", KLY_GAME_API_VERSION);
        return;
    }
    const KlyModuleApi *api = ctx->api;
    Pickups *p = calloc(1, sizeof *p);
    if (!p) return;
    p->ctx = ctx;
    p->g = g;
    ctx->module_user = p;

    KLY_MOD_LOOKUP(ctx, KlyTransform);
    KLY_MOD_LOOKUP(ctx, KlyPlayer);
    KLY_MOD_LOOKUP(ctx, InZone);
    KLY_MODULE_REGISTER(ctx, Spin);
    KLY_MODULE_REGISTER(ctx, Pickup);
    KLY_MODULE_REGISTER_DESC(ctx, Score, .on_add = score_added, .user = p);

    p->pickups = api->query_new(ctx->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(Pickup), KLY_ACCESS_READ, KLY_OPER_AND },
        { KLY_ID(KlyTransform), KLY_ACCESS_READ, KLY_OPER_AND },
        { KLY_ID(Spin), KLY_ACCESS_READ, KLY_OPER_OPTIONAL },
        { KLY_ID(KlyPlayer), KLY_ACCESS_NONE, KLY_OPER_NOT },            /* never the player itself */
        { kly_pair_wildcard(KLY_ID(InZone)), KLY_ACCESS_NONE, KLY_OPER_AND }, /* in some zone */
    } });

    api->system_register(ctx, &(KlySystemDesc){
        .name = "pickups.spin", .phase = KLY_PHASE_UPDATE, .fn = spin_system, .multi_threaded = true,
        .query = { .terms = {
            { KLY_ID(Spin), KLY_ACCESS_READ, KLY_OPER_AND },
            { KLY_ID(KlyTransform), KLY_ACCESS_WRITE, KLY_OPER_AND },
        } },
    });
    api->system_register(ctx, &(KlySystemDesc){
        .name = "pickups.collect", .phase = KLY_PHASE_UPDATE, .fn = collect_system, .ctx = p, .main_thread = true });
}
// [/load]

// [unload]
KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) {
    Pickups *p = ctx->module_user;
    if (!p) return;
    ctx->api->query_free(ctx->ecs, p->pickups);
    free(p);
}
// [/unload]
