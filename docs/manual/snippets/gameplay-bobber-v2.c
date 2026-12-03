/* src/bobber/bobber.c, second version: what docs/manual/gameplay/hot-reload.md
 * changes while the game runs. Compared with gameplay-bobber.c:
 *   - period is a double now (f32 -> f64 converts),
 *   - offset is gone (removed: its value is dropped),
 *   - sway is new (starts at zero),
 *   - the module keeps per-load state (a query and a counter) in
 *     ctx->module_user, and releases it in unload. */
// [head]
#include "kly/module.h"

#include <math.h>
#include <stdlib.h>

KLY_MODULE_DECLARE()

KLY_MODULE_USES(KlyTransform)
// [/head]

// [component]
#define BOBBER_FIELDS(F)                                       \
    F(float, height, KLY_RANGE(0.0, 10.0) KLY_UNITS("m"))      \
    F(double, period, KLY_RANGE(0.1, 60.0) KLY_UNITS("s"))     \
    F(float, time, KLY_READ_ONLY KLY_UNITS("s"))               \
    F(KlyVec3, sway, KLY_UNITS("m"))                           \
    F(float, base_y, KLY_HIDDEN KLY_UNITS("m"))                \
    F(KlyVec3, base, KLY_HIDDEN KLY_UNITS("m"))                \
    F(bool, ready, KLY_HIDDEN)
KLY_COMPONENT(Bobber, BOBBER_FIELDS)
KLY_COMPONENT_IMPL(Bobber, BOBBER_FIELDS)
// [/component]

// [system]
static void bob_system(KlyIter *it) {
    Bobber *b = kly_field(it, Bobber, 0);
    KlyTransform *tr = kly_field(it, KlyTransform, 1);
    for (uint32_t i = 0; i < it->count; ++i) {
        /* `base` is new in this version, so entities that were already
         * bobbing come out of the migration with ready == true and a zero
         * base: fill it in from base_y and the current x and z. */
        if (!b[i].ready || (b[i].base.x == 0 && b[i].base.y == 0 && b[i].base.z == 0)) {
            if (!b[i].ready) b[i].base_y = tr[i].pos.y;
            b[i].base = kly_v3(tr[i].pos.x, b[i].base_y, tr[i].pos.z);
            b[i].ready = true;
        }
        float period = b[i].period > 0.1 ? (float)b[i].period : 0.1f;
        b[i].time = fmodf(b[i].time + it->dt, period);
        float w = 6.2831853f * b[i].time / period;
        float up = b[i].height * 0.5f * (1.0f - cosf(w));
        /* sway is zero until you set it: zero means "no sway" */
        tr[i].pos = kly_v3(b[i].base.x + b[i].sway.x * sinf(w), b[i].base.y + up, b[i].base.z + b[i].sway.z * sinf(w));
    }
}
// [/system]

// [state]
/* Per-load state: lives from load() to unload() of one library. */
typedef struct BobberState {
    KlyModuleCtx *ctx;
    KlyQuery *bobbers; /* a query this module created: it must free it */
    uint64_t ticks;
} BobberState;

/* An exclusive system (no query): counts bobbers every ten seconds. */
static void census_system(KlyIter *it) {
    BobberState *s = it->ctx;
    if (++s->ticks % 600) return;
    uint32_t n = s->ctx->api->query_count(s->ctx->ecs, s->bobbers);
    kly_mod_logf(s->ctx, KLY_LOG_INFO, "%u bobber(s) in the resident zones", n);
}
// [/state]

// [load]
KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {
    const KlyModuleApi *api = ctx->api;
    KLY_MOD_LOOKUP(ctx, KlyTransform); /* every load: this library's statics start at zero */
    KLY_MODULE_REGISTER(ctx, Bobber);  /* a changed layout is migrated here */
    api->system_register(ctx, &(KlySystemDesc){
        .name = "bobber.bob", .phase = KLY_PHASE_UPDATE, .fn = bob_system,
        .query = { .terms = {
            { KLY_ID(Bobber), KLY_ACCESS_WRITE, KLY_OPER_AND },
            { KLY_ID(KlyTransform), KLY_ACCESS_WRITE, KLY_OPER_AND },
        } },
    });

    BobberState *s = calloc(1, sizeof *s); /* module memory: the engine allocator is not linked */
    if (!s) return;
    s->ctx = ctx;
    s->bobbers = api->query_new(ctx->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(Bobber), KLY_ACCESS_READ, KLY_OPER_AND } } });
    ctx->module_user = s;
    api->system_register(ctx, &(KlySystemDesc){
        .name = "bobber.census", .phase = KLY_PHASE_POST_UPDATE, .fn = census_system, .ctx = s, .main_thread = true });
    kly_mod_logf(ctx, KLY_LOG_INFO, "bobber generation %u loaded", ctx->generation);
}
// [/load]

// [unload]
KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) {
    BobberState *s = ctx->module_user;
    if (!s) return;
    ctx->api->query_free(ctx->ecs, s->bobbers);
    free(s);
    /* Systems are removed by the host after this returns; component data
     * stays in the ECS for the next load. */
}
// [/unload]
