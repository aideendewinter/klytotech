/* Test game module for tests/test_module.c, compiled during the test.
 *
 *   default         v1: Counter { int32 value; float rate } (+1 per tick),
 *                   ModStats load/unload counters, an on_add observer
 *   COUNTER_V2      Counter { int32 bonus; double value } (+100 per tick),
 *                   no ModStats (it gets orphaned)
 *   FIXTURE_BAD_API stamps a different module API version
 *   FIXTURE_NO_LOAD exports no kly_module_load
 *   FIXTURE_BROKEN  does not compile */
#include "kly/module.h"

#ifdef FIXTURE_BROKEN
int broken = ;
#endif

#ifndef COUNTER_V2
#define COUNTER_FIELDS(F) F(int32_t, value, KLY_NONE) F(float, rate, KLY_NONE)
#else
#define COUNTER_FIELDS(F) F(int32_t, bonus, KLY_NONE) F(double, value, KLY_NONE)
#endif
KLY_COMPONENT(Counter, COUNTER_FIELDS)
KLY_COMPONENT_IMPL(Counter, COUNTER_FIELDS)

#define MODSTATS_FIELDS(F) F(int32_t, loads, KLY_NONE) F(int32_t, unloads, KLY_NONE)
KLY_COMPONENT(ModStats, MODSTATS_FIELDS)
KLY_COMPONENT_IMPL(ModStats, MODSTATS_FIELDS)

#ifdef FIXTURE_BAD_API
KLY_EXPORT const uint32_t kly_module_api_version = KLY_MODULE_API_VERSION + 100;
#else
KLY_MODULE_DECLARE()
#endif

static void counter_tick(KlyIter *it) {
    Counter *c = kly_field(it, Counter, 0);
    for (uint32_t i = 0; i < it->count; ++i) {
#ifndef COUNTER_V2
        c[i].value += 1;
#else
        c[i].value += 100;
#endif
    }
}

#ifndef COUNTER_V2
static void counter_on_add(KlyEcs *ecs, KlyEntity e, KlyId id, void *data, void *user) {
    (void)ecs; (void)e; (void)id; (void)user;
    ((Counter *)data)->rate = 0.25f;
}
#endif

#ifndef FIXTURE_NO_LOAD
KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {
#ifndef COUNTER_V2
    KLY_MODULE_REGISTER_DESC(ctx, Counter, .on_add = counter_on_add);
    KLY_MODULE_REGISTER(ctx, ModStats);
#else
    KLY_MODULE_REGISTER(ctx, Counter);
#endif
    ctx->api->system_register(ctx, &(KlySystemDesc){
        .name = "counter_tick",
        .phase = KLY_PHASE_UPDATE,
        .query = { .terms = { { KLY_ID(Counter), KLY_ACCESS_WRITE, KLY_OPER_AND } } },
        .fn = counter_tick,
    });
    if (!ctx->api->entity_lookup(ctx, "counter")) {
        KlyEntity e = ctx->api->entity_new(ctx->ecs);
        ctx->api->entity_set_name(ctx->ecs, e, "counter");
        Counter *c = KLY_MOD_ENSURE(ctx, e, Counter);
        c->value = 5;
    }
#ifndef COUNTER_V2
    KlyEntity s = ctx->api->entity_lookup(ctx, "stats");
    if (!s) {
        s = ctx->api->entity_new(ctx->ecs);
        ctx->api->entity_set_name(ctx->ecs, s, "stats");
    }
    KLY_MOD_ENSURE(ctx, s, ModStats)->loads += 1;
#endif
    kly_mod_logf(ctx, KLY_LOG_INFO, "counter module generation %u loaded", ctx->generation);
}
#endif

KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) {
#ifndef COUNTER_V2
    KlyEntity s = ctx->api->entity_lookup(ctx, "stats");
    if (s) KLY_MOD_ENSURE(ctx, s, ModStats)->unloads += 1;
    kly_mod_logf(ctx, KLY_LOG_WARN, "counter v1 unloading");
#else
    (void)ctx;
#endif
}
