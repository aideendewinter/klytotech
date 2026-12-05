/* A day-night cycle: a game module that moves the sun of a world by
 * driving the time of day of a KlyEnvironment component.
 * Used by docs/manual/look/sky.md. */
#include "kly/runtime.h"

#include <math.h>

KLY_MODULE_DECLARE()

KLY_MODULE_USES(KlyEnvironment)

// [component]
/* Put DayCycle on the same entity as the world's KlyEnvironment.
 * hour is where the day is now (saved with the game like any field). */
#define DAY_CYCLE_FIELDS(F)                                        \
    F(float, hours_per_minute, KLY_RANGE(0.0, 1440.0))             \
    F(float, hour, KLY_RANGE(0.0, 24.0) KLY_UNITS("h"))
KLY_COMPONENT(DayCycle, DAY_CYCLE_FIELDS)
KLY_COMPONENT_IMPL(DayCycle, DAY_CYCLE_FIELDS)
// [/component]

// [system]
static void day_cycle_system(KlyIter *it) {
    DayCycle *day = kly_field(it, DayCycle, 0);
    KlyEnvironment *env = kly_field(it, KlyEnvironment, 1);
    for (uint32_t i = 0; i < it->count; ++i) {
        /* it->dt is the fixed simulation step, so the cycle is deterministic */
        float h = fmodf(day[i].hour + day[i].hours_per_minute * it->dt / 60.0f, 24.0f);
        day[i].hour = h;
        /* 0 in a KlyEnvironment field means "keep the world file's value",
         * so midnight is written as 24 */
        env[i].time_of_day = h > 0.0f ? h : 24.0f;
    }
}
// [/system]

// [load]
KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {
    KLY_MOD_LOOKUP(ctx, KlyEnvironment);
    KLY_MODULE_REGISTER(ctx, DayCycle);
    ctx->api->system_register(ctx, &(KlySystemDesc){
        .name = "sky.day_cycle",
        .phase = KLY_PHASE_UPDATE,
        .query = { .terms = { { KLY_ID(DayCycle), KLY_ACCESS_WRITE, KLY_OPER_AND },
                              { KLY_ID(KlyEnvironment), KLY_ACCESS_WRITE, KLY_OPER_AND } } },
        .fn = day_cycle_system,
    });
}

KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) { (void)ctx; }
// [/load]
