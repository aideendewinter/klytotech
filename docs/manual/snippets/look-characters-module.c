/* A game module that gives the player a look made in the character creator
 * (docs/manual/look/characters.md). The same pattern as examples/jac's
 * JacController: on first sight of the player, attach KlyCharacterAsset
 * naming a .kchar under assets/; the runtime fills KlyCharacter from it and
 * bakes it into a skinned, animatable mesh. */
#include "kly/character.h"
#include "kly/runtime.h"

#include <stdlib.h>

KLY_MODULE_DECLARE()

KLY_MODULE_USES(KlyPlayer)
// [uses]
KLY_MODULE_USES(KlyCharacterAsset)
// [/uses]

typedef struct Look {
    KlyModuleCtx *ctx;
    const KlyGameApi *g;
} Look;

// [system]
static void look_system(KlyIter *it) {
    Look *l = it->ctx;
    const KlyModuleApi *api = l->ctx->api;
    KlyEcs *ecs = l->ctx->ecs;
    KlyEntity player = l->g->entity_by_guid(l->g->rt, KLY_RUNTIME_PLAYER_GUID);
    if (!player || api->has_id(ecs, player, KLY_ID(KlyCharacterAsset))) return;
    /* the GUID of assets/characters/hero.kchar (0 without the asset database) */
    uint64_t look = l->g->asset(l->g->rt, "characters/hero.kchar");
    if (look) api->set_id(ecs, player, KLY_ID(KlyCharacterAsset), &(KlyCharacterAsset){ .asset = look });
}
// [/system]

KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {
    const KlyGameApi *g = ctx->host_user;
    if (!g || g->version != KLY_GAME_API_VERSION || g->size < sizeof(KlyGameApi)) return;
    KLY_MOD_LOOKUP(ctx, KlyPlayer);
    // [lookup]
    KLY_MOD_LOOKUP(ctx, KlyCharacterAsset);
    // [/lookup]
    Look *l = calloc(1, sizeof(Look)); /* module-side memory: the engine allocator is not linked */
    if (!l) return;
    l->ctx = ctx;
    l->g = g;
    ctx->module_user = l;
    ctx->api->system_register(ctx, &(KlySystemDesc){ .name = "look.player", .phase = KLY_PHASE_UPDATE,
                                                     .fn = look_system, .ctx = l, .main_thread = true });
}

KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) { free(ctx->module_user); }
