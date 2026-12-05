/* scripts/Wander.c: walks its entity to random points around where it
 * started. kly_random_range draws the same numbers in every run, so
 * replays and saves follow it exactly. docs/manual/gameplay/replays.md. */
// [script]
#include "kly/script.h"

#define WANDER_FIELDS(F)                                  \
    F(float, radius, KLY_RANGE(0, 50) KLY_UNITS("m"))     \
    F(float, speed, KLY_RANGE(0, 10) KLY_UNITS("m/s"))    \
    F(KlyVec3, home, KLY_HIDDEN)                          \
    F(KlyVec3, target, KLY_HIDDEN)
KLY_SCRIPT(Wander, WANDER_FIELDS, on_start, on_update)
KLY_DEFAULTS(Wander, .radius = 3, .speed = 1.5f)
// [/script]

// [callbacks]
static void Wander_on_start(KlyScript *s, Wander *self) {
    self->home = self->target = kly_transform(s)->pos;
}

static void Wander_on_update(KlyScript *s, Wander *self, float dt) {
    KlyTransform *t = kly_transform(s);
    KlyVec3 to = kly_v3_sub(self->target, t->pos);
    float d = sqrtf(to.x * to.x + to.z * to.z);
    if (d < 0.1f) { /* arrived: pick the next point, up to radius away */
        self->target.x = self->home.x + kly_random_range(s, -self->radius, self->radius);
        self->target.z = self->home.z + kly_random_range(s, -self->radius, self->radius);
        return;
    }
    float step = fminf(self->speed * dt, d);
    t->pos.x += to.x / d * step;
    t->pos.z += to.z / d * step;
}
// [/callbacks]
