/* docs/manual/snippets/walkthrough-module-skeleton.c: the first version of
 * the walkthrough's game module (walkthrough/gameplay): one component,
 * JacController, and one system that gives the player its walking speed.
 * The finished module is walkthrough-jac-game.c. */
// [header]
#include "kly/runtime.h"

#include <stdlib.h>

KLY_MODULE_DECLARE()

KLY_MODULE_USES(KlyTransform)
KLY_MODULE_USES(KlyPlayer)
// [/header]

// [component]
#define JAC_CONTROLLER_FIELDS(F)                                  \
    F(float, walk_speed, KLY_RANGE(0.0, 100.0) KLY_UNITS("m/s"))  \
    F(bool, face_movement, KLY_NONE)
KLY_COMPONENT(JacController, JAC_CONTROLLER_FIELDS)
KLY_COMPONENT_IMPL(JacController, JAC_CONTROLLER_FIELDS)
// [/component]

// [state]
/* Per-load state (never kept across a reload). */
typedef struct Jac {
    KlyModuleCtx *ctx;
    const KlyGameApi *g;
    KlyQuery *players;
} Jac;
// [/state]

// [system]
static void controller_system(KlyIter *it) {
    Jac *j = it->ctx;
    const KlyModuleApi *api = j->ctx->api;
    KlyEcs *ecs = j->ctx->ecs;
    for (KlyIter q = api->query_iter(ecs, j->players); api->query_next(&q);) {
        KlyPlayer *pl = kly_field(&q, KlyPlayer, 0);
        for (uint32_t i = 0; i < q.count; ++i) {
            KlyEntity e = q.entities[i];
            const JacController *c = api->get_id(ecs, e, KLY_ID(JacController));
            if (!c) { /* first sight: Jac gets a controller */
                api->set_id(ecs, e, KLY_ID(JacController), &(JacController){ .walk_speed = 5, .face_movement = true });
                continue;
            }
            if (c->walk_speed > 0) pl[i].speed = c->walk_speed;
        }
    }
}
// [/system]

// [load]
KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {
    const KlyGameApi *g = ctx->host_user;
    if (!g || g->version != KLY_GAME_API_VERSION || g->size < sizeof(KlyGameApi)) {
        kly_mod_logf(ctx, KLY_LOG_ERROR, "jac_game needs the runtime's game API version %u", KLY_GAME_API_VERSION);
        return;
    }
    const KlyModuleApi *api = ctx->api;
    KLY_MOD_LOOKUP(ctx, KlyTransform);
    KLY_MOD_LOOKUP(ctx, KlyPlayer);
    KLY_MODULE_REGISTER(ctx, JacController);

    Jac *j = calloc(1, sizeof(Jac)); /* module-side memory: the engine allocator is not linked */
    if (!j) return;
    j->ctx = ctx;
    j->g = g;
    j->players = api->query_new(ctx->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(KlyPlayer), KLY_ACCESS_WRITE, KLY_OPER_AND }, { KLY_ID(KlyTransform), KLY_ACCESS_WRITE, KLY_OPER_AND } } });
    ctx->module_user = j;
    api->system_register(ctx, &(KlySystemDesc){ .name = "jac.controller", .phase = KLY_PHASE_UPDATE,
                                                .fn = controller_system, .ctx = j, .main_thread = true });
    kly_mod_logf(ctx, KLY_LOG_INFO, "jac_game generation %u loaded", ctx->generation);
}
// [/load]

// [unload]
KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) {
    Jac *j = ctx->module_user;
    if (!j) return;
    ctx->api->query_free(ctx->ecs, j->players);
    free(j);
}
// [/unload]
