/* src/crumbs/crumbs.c: drop a breadcrumb (a small crate) where the player
 * stands each time the jump action is pressed; the crumbs are saved with
 * the game (docs/manual/gameplay/saves.md). */
// [head]
#include "kly/runtime.h" /* KlyGameApi; save.h's KlySaveProfile comes with it */

#include <math.h>
#include <stdlib.h>

KLY_MODULE_DECLARE()

KLY_MODULE_USES(KlyTransform)
KLY_MODULE_USES(KlyStaticMesh)
KLY_MODULE_USES(KlyDynamic)
KLY_MODULE_USES(InZone)
KLY_MODULE_USES(KlySaveProfile) /* registered by the engine as "SaveProfile" */
// [/head]

// [component]
#define CRUMB_FIELDS(F)                                       \
    F(uint32_t, index, KLY_READ_ONLY)                         \
    F(float, age, KLY_READ_ONLY KLY_UNITS("s"))               \
    F(float, pulse, KLY_TRANSIENT KLY_READ_ONLY)
KLY_COMPONENT(Crumb, CRUMB_FIELDS)
KLY_COMPONENT_IMPL(Crumb, CRUMB_FIELDS)

/* On the player: how many crumbs it has dropped (saved with the player). */
#define CRUMB_TRAIL_FIELDS(F) F(uint32_t, dropped, KLY_READ_ONLY)
KLY_COMPONENT(CrumbTrail, CRUMB_TRAIL_FIELDS)
KLY_COMPONENT_IMPL(CrumbTrail, CRUMB_TRAIL_FIELDS)
// [/component]

typedef struct Crumbs {
    KlyModuleCtx *ctx;
    const KlyGameApi *g;
} Crumbs;

// [drop]
static void drop_system(KlyIter *it) {
    Crumbs *c = it->ctx;
    const KlyModuleApi *api = c->ctx->api;
    KlyEcs *ecs = c->ctx->ecs;
    KlyRuntime *rt = c->g->rt;
    if (!c->g->action_pressed(rt, "jump")) return;
    KlyEntity player = c->g->entity_by_guid(rt, KLY_RUNTIME_PLAYER_GUID);
    const KlyTransform *ptr = player ? api->get_id(ecs, player, KLY_ID(KlyTransform)) : NULL;
    KlyEntity zone = player ? api->target(ecs, player, KLY_ID(InZone), 0) : KLY_ENTITY_NULL;
    if (!ptr || !zone) return;

    CrumbTrail *trail = api->ensure_id(ecs, player, KLY_ID(CrumbTrail));
    uint32_t index = trail ? trail->dropped++ : 0;

    /* Structural changes are recorded and applied at the end of the phase;
     * the new entity's handle is valid for the rest of this system. */
    KlyEntity e = api->entity_new(ecs);
    api->entity_set_name(ecs, e, "crumb");
    api->add_id(ecs, e, kly_pair(KLY_ID(InZone), zone)); /* the zone the player is in */
    KlyTransform t = *ptr;
    t.scale = kly_v3(0.3f, 0.3f, 0.3f);
    t.pos.y += 0.15f;
    api->set_id(ecs, e, KLY_ID(KlyTransform), &t);
    uint64_t crate = c->g->asset(rt, "kit/crate.gltf"); /* 0 without the asset database */
    if (crate) api->set_id(ecs, e, KLY_ID(KlyStaticMesh), &(KlyStaticMesh){ .asset = crate });
    api->add_id(ecs, e, KLY_ID(KlyDynamic)); /* drawn on its own, not cooked into the zone's batch */
    api->set_id(ecs, e, KLY_ID(Crumb), &(Crumb){ .index = index });
    /* Without a profile an entity made at run time is never saved. */
    api->set_id(ecs, e, KLY_ID(KlySaveProfile), &(KlySaveProfile){ .kind = KLY_SAVE_ZONE_LOCAL });
    kly_mod_logf(c->ctx, KLY_LOG_INFO, "crumb %u dropped", index);
}
// [/drop]

// [age]
static void age_system(KlyIter *it) {
    Crumb *cr = kly_field(it, Crumb, 0);
    for (uint32_t i = 0; i < it->count; ++i) {
        cr[i].age += it->dt;
        /* pulse is derived from age every tick, so it needn't be saved */
        cr[i].pulse = 0.5f + 0.5f * sinf(cr[i].age * 3.0f);
    }
}
// [/age]

// [load]
KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {
    const KlyGameApi *g = ctx->host_user;
    if (!g || g->version != KLY_GAME_API_VERSION || g->size < sizeof(KlyGameApi)) return;
    Crumbs *c = calloc(1, sizeof *c);
    if (!c) return;
    c->ctx = ctx;
    c->g = g;
    ctx->module_user = c;

    KLY_MOD_LOOKUP(ctx, KlyTransform);
    KLY_MOD_LOOKUP(ctx, KlyStaticMesh);
    KLY_MOD_LOOKUP(ctx, KlyDynamic);
    KLY_MOD_LOOKUP(ctx, InZone);
    KlySaveProfile__kly_type = (KlyTypeId)ctx->api->component_lookup(ctx, "SaveProfile");
    KLY_MODULE_REGISTER(ctx, Crumb);
    KLY_MODULE_REGISTER(ctx, CrumbTrail);

    ctx->api->system_register(ctx, &(KlySystemDesc){
        .name = "crumbs.drop", .phase = KLY_PHASE_UPDATE, .fn = drop_system, .ctx = c, .main_thread = true });
    ctx->api->system_register(ctx, &(KlySystemDesc){
        .name = "crumbs.age", .phase = KLY_PHASE_UPDATE, .fn = age_system,
        .query = { .terms = { { KLY_ID(Crumb), KLY_ACCESS_WRITE, KLY_OPER_AND } } } });
}

KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) { free(ctx->module_user); }
// [/load]
