/* A game module that shifts the player between the paired worlds Main and
 * Spirit at the same position when the "spirit" action is pressed
 * (docs/manual/worlds/shifts.md). */
#include "kly/runtime.h"

#include <stdlib.h>
#include <string.h>

KLY_MODULE_DECLARE()

// [component]
/* The shift in flight, on the player. A handle is runtime state, so it is
 * transient like jac_game's JacVitals.shift. */
#define SPIRIT_SENSE_FIELDS(F)                   \
    F(uint32_t, shifts, KLY_READ_ONLY)           \
    F(uint32_t, shift, KLY_TRANSIENT KLY_HIDDEN)
KLY_COMPONENT(SpiritSense, SPIRIT_SENSE_FIELDS)
KLY_COMPONENT_IMPL(SpiritSense, SPIRIT_SENSE_FIELDS)
// [/component]

typedef struct Spirit {
    KlyModuleCtx *ctx;
    const KlyGameApi *g;
} Spirit;

// [system]
static void spirit_system(KlyIter *it) {
    Spirit *s = it->ctx;
    const KlyModuleApi *api = s->ctx->api;
    KlyEcs *ecs = s->ctx->ecs;
    KlyRuntime *rt = s->g->rt;
    KlyEntity player = s->g->entity_by_guid(rt, KLY_RUNTIME_PLAYER_GUID);
    if (!player) return;
    SpiritSense *sense = api->get_mut_id(ecs, player, KLY_ID(SpiritSense));
    if (!sense) { /* first sight: lands at the end of the phase */
        api->set_id(ecs, player, KLY_ID(SpiritSense), &(SpiritSense){ 0 });
        return;
    }
    /* One shift at a time: wait for the last one to finish. */
    if (sense->shift && s->g->shift_state(rt, sense->shift) != KLY_SHIFT_DONE) return;
    sense->shift = 0;
    if (!s->g->action_pressed(rt, "spirit")) return;

    KlyWorld *here;
    KlyDVec3 pos;
    if (!s->g->entity_world_pos(rt, player, &here, &pos)) return;
    const char *key = s->g->world_key(here);
    const char *to = strcmp(key, "Main") == 0 ? "Spirit" : strcmp(key, "Spirit") == 0 ? "Main" : NULL;
    if (!to) return; /* only between the pair */

    sense->shift = s->g->world_shift(rt, player, &(KlyShiftDesc){
        .to_world = s->g->world(rt, to),
        .position = KLY_SHIFT_SAME_POSITION,             /* paired worlds share their cells */
        .effect = s->g->asset(rt, "fx/shift_death.kfx"), /* 0 = built-in crossfade */
        .duration_s = 0,                                 /* 0 = the effect's duration */
        .on_ready = KLY_SHIFT_WAIT,
        .flags = KLY_SHIFT_CARRY_ATTACHED });
    if (sense->shift) {
        sense->shifts++;
        kly_mod_logf(s->ctx, KLY_LOG_INFO, "shifting %s -> %s", key, to);
    }
}
// [/system]

// [load]
KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {
    const KlyGameApi *g = ctx->host_user;
    if (!g || g->version != KLY_GAME_API_VERSION || g->size < sizeof(KlyGameApi)) {
        kly_mod_logf(ctx, KLY_LOG_ERROR, "spirit needs the runtime's game API version %u", KLY_GAME_API_VERSION);
        return;
    }
    KLY_MODULE_REGISTER(ctx, SpiritSense);
    Spirit *s = calloc(1, sizeof(Spirit));
    if (!s) return;
    s->ctx = ctx;
    s->g = g;
    ctx->module_user = s;
    ctx->api->system_register(ctx, &(KlySystemDesc){ .name = "spirit.shift", .phase = KLY_PHASE_UPDATE,
                                                     .fn = spirit_system, .ctx = s, .main_thread = true });
}

KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) { free(ctx->module_user); }
// [/load]
