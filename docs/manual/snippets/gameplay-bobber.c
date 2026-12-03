/* src/bobber/bobber.c: a game module that bobs entities up and down.
 * The first module of docs/manual/gameplay/first-module.md. */
// [head]
#include "kly/module.h"

#include <math.h>

KLY_MODULE_DECLARE()

/* Storage for the id of an engine component this module uses; load() fills
 * it in with KLY_MOD_LOOKUP. */
KLY_MODULE_USES(KlyTransform)
// [/head]

// [component]
#define BOBBER_FIELDS(F)                                       \
    F(float, height, KLY_RANGE(0.0, 10.0) KLY_UNITS("m"))      \
    F(float, period, KLY_RANGE(0.1, 60.0) KLY_UNITS("s"))      \
    F(float, time, KLY_READ_ONLY KLY_UNITS("s"))               \
    F(float, offset, KLY_TRANSIENT KLY_READ_ONLY KLY_UNITS("m")) \
    F(float, base_y, KLY_HIDDEN KLY_UNITS("m"))                \
    F(bool, ready, KLY_HIDDEN)
KLY_COMPONENT(Bobber, BOBBER_FIELDS)
KLY_COMPONENT_IMPL(Bobber, BOBBER_FIELDS)
// [/component]

// [system]
/* Runs once per batch of entities that have both a Bobber and a
 * KlyTransform; field 0 and field 1 are the query's two terms. */
static void bob_system(KlyIter *it) {
    Bobber *b = kly_field(it, Bobber, 0);
    KlyTransform *tr = kly_field(it, KlyTransform, 1);
    for (uint32_t i = 0; i < it->count; ++i) {
        if (!b[i].ready) { /* first tick: remember where the entity rests */
            b[i].base_y = tr[i].pos.y;
            b[i].ready = true;
        }
        float period = b[i].period > 0.1f ? b[i].period : 0.1f;
        b[i].time = fmodf(b[i].time + it->dt, period); /* it->dt: the fixed tick, 1/60 s */
        b[i].offset = b[i].height * 0.5f * (1.0f - cosf(6.2831853f * b[i].time / period));
        tr[i].pos.y = b[i].base_y + b[i].offset;
    }
}
// [/system]

// [load]
KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {
    KLY_MOD_LOOKUP(ctx, KlyTransform);
    KLY_MODULE_REGISTER(ctx, Bobber);
    ctx->api->system_register(ctx, &(KlySystemDesc){
        .name = "bobber.bob",
        .phase = KLY_PHASE_UPDATE,
        .fn = bob_system,
        .query = { .terms = {
            { KLY_ID(Bobber), KLY_ACCESS_WRITE, KLY_OPER_AND },
            { KLY_ID(KlyTransform), KLY_ACCESS_WRITE, KLY_OPER_AND },
        } },
    });
    kly_mod_logf(ctx, KLY_LOG_INFO, "bobber generation %u loaded", ctx->generation);
}
// [/load]

// [unload]
KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) {
    (void)ctx; /* nothing outside the ECS to release; the system goes by itself */
}
// [/unload]
