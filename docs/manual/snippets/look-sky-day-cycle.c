/* scripts/DayCycle.c: a day-night cycle. Moves the sun by driving the
 * time of day of the KlyEnvironment on the same entity.
 * Used by docs/manual/look/sky.md. */
#include "kly/script.h"

// [script]
/* Put DayCycle on an entity that has a KlyEnvironment. `hour` is where the
 * day is now: a field, so saves and hot reloads keep it. */
#define DAY_CYCLE_FIELDS(F)                                    \
    F(float, hours_per_minute, KLY_RANGE(0, 1440))             \
    F(float, hour, KLY_RANGE(0, 24) KLY_UNITS("h"))
KLY_SCRIPT(DayCycle, DAY_CYCLE_FIELDS, on_update)
KLY_DEFAULTS(DayCycle, .hours_per_minute = 60, .hour = 15)

static void DayCycle_on_update(KlyScript *s, DayCycle *self, float dt) {
    /* dt is the fixed tick (1/60 s), so the day runs the same every time */
    self->hour = fmodf(self->hour + self->hours_per_minute * dt / 60.0f, 24.0f);
    KlyEnvironment *env = kly_get_mut(s, kly_self(s), KlyEnvironment);
    if (!env) return;
    /* 0 means "keep the world's time of day", so midnight is 24 */
    env->time_of_day = self->hour > 0.0f ? self->hour : 24.0f;
}
// [/script]
