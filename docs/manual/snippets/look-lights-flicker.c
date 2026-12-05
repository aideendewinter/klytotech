/* A flickering lamp: a game module that varies a KlyLight's intensity
 * with a deterministic hash of the tick, so replays flicker the same way.
 * Used by docs/manual/look/lights.md. */
#include "kly/runtime.h"

KLY_MODULE_DECLARE()

KLY_MODULE_USES(KlyLight)

// [component]
/* Put LampFlicker on an entity that has a KlyLight. */
#define LAMP_FLICKER_FIELDS(F)                                     \
    F(float, base_intensity, KLY_RANGE(0.0, 100000.0))             \
    F(float, depth, KLY_RANGE(0.0, 1.0))                           \
    F(uint32_t, ticks_per_step, KLY_RANGE(1.0, 600.0))             \
    F(uint32_t, seed, KLY_NONE)                                    \
    F(uint32_t, tick, KLY_HIDDEN)
KLY_COMPONENT(LampFlicker, LAMP_FLICKER_FIELDS)
KLY_COMPONENT_IMPL(LampFlicker, LAMP_FLICKER_FIELDS)
// [/component]

// [system]
/* A small integer hash (modules link no engine symbols, so they can't call
 * kly_rng_stream; integer arithmetic is the same on every machine). */
static uint32_t hash32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static void flicker_system(KlyIter *it) {
    LampFlicker *f = kly_field(it, LampFlicker, 0);
    KlyLight *light = kly_field(it, KlyLight, 1);
    for (uint32_t i = 0; i < it->count; ++i) {
        uint32_t step = f[i].tick++ / (f[i].ticks_per_step ? f[i].ticks_per_step : 1u);
        float r = (float)(hash32(step ^ f[i].seed) >> 8) * (1.0f / 16777216.0f); /* 0..1 */
        light[i].intensity = f[i].base_intensity * (1.0f - f[i].depth * r);
    }
}
// [/system]

// [load]
KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {
    KLY_MOD_LOOKUP(ctx, KlyLight);
    KLY_MODULE_REGISTER(ctx, LampFlicker);
    ctx->api->system_register(ctx, &(KlySystemDesc){
        .name = "lights.flicker",
        .phase = KLY_PHASE_UPDATE,
        .query = { .terms = { { KLY_ID(LampFlicker), KLY_ACCESS_WRITE, KLY_OPER_AND },
                              { KLY_ID(KlyLight), KLY_ACCESS_WRITE, KLY_OPER_AND } } },
        .fn = flicker_system,
    });
}

KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) { (void)ctx; }
// [/load]
