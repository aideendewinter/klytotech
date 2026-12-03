/* A game module that lets the player pass through portals and logs every
 * crossing (docs/manual/worlds/portals.md). */
#include "kly/runtime.h"

#include <stdlib.h>

KLY_MODULE_DECLARE()

KLY_MODULE_USES(KlyPortalTraveller)

// [component]
/* How many crossings this module has reported for the entity. */
#define TRAVEL_LOG_FIELDS(F)                \
    F(uint32_t, reported, KLY_READ_ONLY)    \
    F(uint64_t, last_portal, KLY_READ_ONLY)
KLY_COMPONENT(TravelLog, TRAVEL_LOG_FIELDS)
KLY_COMPONENT_IMPL(TravelLog, TRAVEL_LOG_FIELDS)
// [/component]

typedef struct Travel {
    KlyModuleCtx *ctx;
    const KlyGameApi *g;
    KlyQuery *travellers;
} Travel;

// [system]
static void travel_system(KlyIter *it) {
    Travel *t = it->ctx;
    const KlyModuleApi *api = t->ctx->api;
    KlyEcs *ecs = t->ctx->ecs;
    KlyRuntime *rt = t->g->rt;

    /* The player goes through portals once it carries KlyPortalTraveller. */
    KlyEntity player = t->g->entity_by_guid(rt, KLY_RUNTIME_PLAYER_GUID);
    if (player && !api->has_id(ecs, player, KLY_ID(KlyPortalTraveller))) {
        api->set_id(ecs, player, KLY_ID(KlyPortalTraveller), &(KlyPortalTraveller){ 0 });
        api->set_id(ecs, player, KLY_ID(TravelLog), &(TravelLog){ 0 });
    }

    /* KlyPortalTraveller.crossings counts crossings; last_portal is the
     * GUID of the portal entered last. */
    for (KlyIter q = api->query_iter(ecs, t->travellers); api->query_next(&q);) {
        const KlyPortalTraveller *tv = kly_field(&q, KlyPortalTraveller, 0);
        TravelLog *log = kly_field(&q, TravelLog, 1);
        for (uint32_t i = 0; i < q.count; ++i) {
            if (tv[i].crossings == log[i].reported) continue;
            log[i].reported = tv[i].crossings;
            log[i].last_portal = tv[i].last_portal;
            KlyWorld *w;
            KlyDVec3 p;
            if (t->g->entity_world_pos(rt, q.entities[i], &w, &p))
                kly_mod_logf(t->ctx, KLY_LOG_INFO, "crossed portal %016llx, now in %s at (%.1f, %.1f, %.1f)",
                             (unsigned long long)tv[i].last_portal, t->g->world_key(w), p.x, p.y, p.z);
        }
    }
}
// [/system]

// [load]
KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {
    const KlyGameApi *g = ctx->host_user;
    if (!g || g->version != KLY_GAME_API_VERSION || g->size < sizeof(KlyGameApi)) return;
    const KlyModuleApi *api = ctx->api;
    KLY_MOD_LOOKUP(ctx, KlyPortalTraveller);
    KLY_MODULE_REGISTER(ctx, TravelLog);

    Travel *t = calloc(1, sizeof(Travel));
    if (!t) return;
    t->ctx = ctx;
    t->g = g;
    t->travellers = api->query_new(ctx->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(KlyPortalTraveller), KLY_ACCESS_READ, KLY_OPER_AND },
        { KLY_ID(TravelLog), KLY_ACCESS_WRITE, KLY_OPER_AND } } });
    ctx->module_user = t;
    api->system_register(ctx, &(KlySystemDesc){ .name = "travel.log", .phase = KLY_PHASE_POST_UPDATE,
                                                .fn = travel_system, .ctx = t, .main_thread = true });
}

KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) {
    Travel *t = ctx->module_user;
    if (!t) return;
    ctx->api->query_free(ctx->ecs, t->travellers);
    free(t);
}
// [/load]
