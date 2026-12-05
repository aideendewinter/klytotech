/* scripts/Wander.c: walks its entity to random points around where it
 * started. The random generator's state is a field, so saves keep it and
 * replays draw the same numbers. docs/manual/gameplay/replays.md. */
// [script]
#include "kly/script.h"

#define WANDER_FIELDS(F)                                  \
    F(float, radius, KLY_RANGE(0, 50) KLY_UNITS("m"))     \
    F(float, speed, KLY_RANGE(0, 10) KLY_UNITS("m/s"))    \
    F(KlyVec3, home, KLY_HIDDEN)                          \
    F(KlyVec3, target, KLY_HIDDEN)                        \
    F(uint64_t, rng, KLY_HIDDEN)
KLY_SCRIPT(Wander, WANDER_FIELDS, on_start, on_update)
KLY_DEFAULTS(Wander, .radius = 3, .speed = 1.5f)
// [/script]

// [random]
/* A small random generator (SplitMix64) whose whole state is one number. */
static uint64_t next_random(uint64_t *state) {
    uint64_t z = (*state += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

/* A number between -1 and 1. */
static float random_signed(uint64_t *state) {
    return (float)(next_random(state) >> 40) / (float)(1u << 23) - 1.0f;
}
// [/random]

// [callbacks]
static void Wander_on_start(KlyScript *s, Wander *self) {
    self->home = self->target = kly_transform(s)->pos;
    /* Seeded from the entity's GUID: the same numbers in every run. */
    self->rng = kly_guid(s, kly_self(s)) ^ 0x57616e646572ull;
}

static void Wander_on_update(KlyScript *s, Wander *self, float dt) {
    KlyTransform *t = kly_transform(s);
    KlyVec3 to = kly_v3_sub(self->target, t->pos);
    float d = sqrtf(to.x * to.x + to.z * to.z);
    if (d < 0.1f) { /* arrived: pick the next point */
        self->target.x = self->home.x + self->radius * random_signed(&self->rng);
        self->target.z = self->home.z + self->radius * random_signed(&self->rng);
        return;
    }
    float step = fminf(self->speed * dt, d);
    t->pos.x += to.x / d * step;
    t->pos.z += to.z / d * step;
}
// [/callbacks]
