/* Debugging a script: logging at three levels, read-only fields to watch
 * in the Inspector, and a check that warns once instead of every tick.
 * docs/manual/gameplay/debugging.md. */
// [script]
#include "kly/script.h"

#define PATROL_FIELDS(F)                                    \
    F(uint64_t, target, KLY_ENTITY_GUID)                    \
    F(float, speed, KLY_RANGE(0, 10) KLY_UNITS("m/s"))     \
    F(float, distance_left, KLY_READ_ONLY KLY_UNITS("m"))  \
    F(bool, warned, KLY_HIDDEN)
KLY_SCRIPT(Patrol, PATROL_FIELDS, on_start, on_update)
KLY_DEFAULTS(Patrol, .speed = 2)

static void Patrol_on_start(KlyScript *s, Patrol *self) {
    /* Info: what happened. Shows in the Console as [Patrol] ... */
    kly_print(s, "%s starts at tick %llu", kly_name(s, kly_self(s)), (unsigned long long)s->tick);
    if (!self->target) kly_error(s, "%s has no Target", kly_name(s, kly_self(s)));
}

static void Patrol_on_update(KlyScript *s, Patrol *self, float dt) {
    KlyEntity target = kly_by_guid(s, self->target);
    if (!target) {
        /* Warn once, not sixty times a second. */
        if (!self->warned) kly_warn(s, "target %016llx is not loaded", (unsigned long long)self->target);
        self->warned = true;
        return;
    }
    self->warned = false;
    self->distance_left = kly_distance(s, kly_self(s), target);
    if (self->distance_left < 0.5f) return;
    /* Both in the same zone: step towards it. */
    const KlyTransform *to = kly_transform_of(s, target);
    KlyTransform *tr = kly_transform(s);
    KlyVec3 dir = kly_v3_norm(kly_v3_sub(to->pos, tr->pos));
    tr->pos = kly_v3_add(tr->pos, kly_v3_scale(dir, self->speed * dt));
}
// [/script]
