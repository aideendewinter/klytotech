/* Determinism rules in a game module (docs/manual/reference/determinism.md).
 *
 * A chest that rolls its loot from a counter-based random sequence kept in
 * its own component, and a timer that counts simulation time. Everything
 * that changes between ticks is a component field, so saves, replays and
 * hot reloads carry it. */
#include "kly/module.h"
#include "kly/runtime.h"

#include <stdlib.h>

KLY_MODULE_DECLARE()

// [component]
/* The roll's state lives in the component: it is saved with the entity,
 * replayed with the session and kept across a hot reload. */
#define LOOT_CHEST_FIELDS(F)                       \
    F(uint64_t, seed, KLY_HIDDEN)                  \
    F(uint32_t, rolls, KLY_READ_ONLY)              \
    F(uint32_t, last_item, KLY_READ_ONLY)          \
    F(float, open_for, KLY_READ_ONLY KLY_UNITS("s"))
KLY_COMPONENT(LootChest, LOOT_CHEST_FIELDS)
KLY_COMPONENT_IMPL(LootChest, LOOT_CHEST_FIELDS)
// [/component]

typedef struct Game {
    KlyModuleCtx *ctx;
    const KlyGameApi *g;
    KlyQuery *chests;
} Game;

// [roll]
/* Counter-based: the n-th roll of a chest is a pure function of its seed
 * and n. kly_hash_combine is an inline helper from kly/mem.h, so a module
 * can call it without linking the engine. */
static uint32_t next_roll(LootChest *c, uint32_t item_count) {
    uint64_t h = kly_hash_combine(c->seed, (uint64_t)c->rolls);
    c->rolls++;
    return (uint32_t)(h % item_count);
}
// [/roll]

// [system]
static void chest_system(KlyIter *it) {
    Game *game = it->ctx;
    const KlyModuleApi *api = game->ctx->api;
    KlyEcs *ecs = game->ctx->ecs;
    bool open = game->g->action_pressed(game->g->rt, "jump"); /* recorded input */
    for (KlyIter q = api->query_iter(ecs, game->chests); api->query_next(&q);) {
        LootChest *chest = kly_field(&q, LootChest, 0);
        for (uint32_t i = 0; i < q.count; ++i) {
            /* Seed once from the entity's stable GUID, never from a clock or
             * an address: the same chest rolls the same items every run. */
            if (!chest[i].seed) chest[i].seed = kly_hash_u64(game->g->entity_guid(game->g->rt, q.entities[i])) | 1u;
            if (chest[i].open_for > 0.0f) chest[i].open_for += it->dt; /* simulation time: the fixed step */
            if (open && chest[i].open_for == 0.0f) {
                chest[i].last_item = next_roll(&chest[i], 6);
                chest[i].open_for = it->dt;
            }
        }
    }
}
// [/system]

KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {
    const KlyGameApi *g = ctx->host_user;
    if (!g || g->version != KLY_GAME_API_VERSION || g->size < sizeof(KlyGameApi)) return;
    KLY_MODULE_REGISTER(ctx, LootChest);
    Game *game = calloc(1, sizeof(Game)); /* module-side memory: the engine allocator is not linked */
    if (!game) return;
    game->ctx = ctx;
    game->g = g;
    game->chests = ctx->api->query_new(ctx->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(LootChest), KLY_ACCESS_WRITE, KLY_OPER_AND } } });
    ctx->module_user = game;
    ctx->api->system_register(ctx, &(KlySystemDesc){ .name = "loot.chests", .phase = KLY_PHASE_UPDATE,
                                                     .fn = chest_system, .ctx = game, .main_thread = true });
}

KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) {
    Game *game = ctx->module_user;
    if (!game) return;
    ctx->api->query_free(ctx->ecs, game->chests);
    free(game);
}
