/* A game module that gives the player a component for the HUD to show:
 * Stamina drains while the player moves and refills while they stand
 * still. The HUD (ui/hud.kui) binds to player.Stamina.value; the module
 * never touches the UI. */
#include "kly/runtime.h"

#include <math.h>
#include <stdlib.h>

KLY_MODULE_DECLARE()

// [component]
#define STAMINA_FIELDS(F)                                    \
    F(float, value, KLY_RANGE(0.0, 100.0))                   \
    F(float, drain, KLY_RANGE(0.0, 100.0) KLY_UNITS("1/s"))  \
    F(float, refill, KLY_RANGE(0.0, 100.0) KLY_UNITS("1/s")) \
    F(bool, tired, KLY_READ_ONLY)
KLY_COMPONENT(Stamina, STAMINA_FIELDS)
KLY_COMPONENT_IMPL(Stamina, STAMINA_FIELDS)
// [/component]

typedef struct StaminaModule {
    KlyModuleCtx *ctx;
    const KlyGameApi *g;
} StaminaModule;

// [system]
static void stamina_system(KlyIter *it) {
    StaminaModule *m = it->ctx;
    const KlyModuleApi *api = m->ctx->api;
    KlyEcs *ecs = m->ctx->ecs;
    KlyRuntime *rt = m->g->rt;
    KlyEntity player = m->g->entity_by_guid(rt, KLY_RUNTIME_PLAYER_GUID);
    if (!player) return;
    Stamina *s = api->get_mut_id(ecs, player, KLY_ID(Stamina));
    if (!s) { /* first sight: the component lands at the end of the phase */
        api->set_id(ecs, player, KLY_ID(Stamina), &(Stamina){ .value = 100, .drain = 10, .refill = 25 });
        return;
    }
    float mx = m->g->action_value(rt, "move_x"), mz = m->g->action_value(rt, "move_z");
    float dt = m->g->dt(rt);
    bool moving = mx * mx + mz * mz > 0.01f;
    s->value = moving ? fmaxf(0.0f, s->value - s->drain * dt) : fminf(100.0f, s->value + s->refill * dt);
    s->tired = s->value < 20.0f;
}
// [/system]

KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {
    const KlyGameApi *g = ctx->host_user;
    if (!g || g->version != KLY_GAME_API_VERSION || g->size < sizeof(KlyGameApi)) return;
    KLY_MODULE_REGISTER(ctx, Stamina);
    StaminaModule *m = calloc(1, sizeof *m);
    if (!m) return;
    m->ctx = ctx;
    m->g = g;
    ctx->module_user = m;
    ctx->api->system_register(ctx, &(KlySystemDesc){ .name = "stamina", .phase = KLY_PHASE_UPDATE, .fn = stamina_system,
                                                     .ctx = m, .main_thread = true });
}

KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) { free(ctx->module_user); }
