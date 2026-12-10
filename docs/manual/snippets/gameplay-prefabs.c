/* Prefabs from a script: a cannon that fires a prefab every few seconds
 * and lets each shot expire. docs/manual/gameplay/prefabs.md. */
#include "kly/script.h"

// [cannon]
/* scripts/Cannon.c: every `every` seconds, an instance of `shot` (a
 * .kprefab asset) a metre in front of the cannon. */
#define CANNON_FIELDS(F)                                       \
    F(uint64_t, shot, KLY_ASSET_REF_OF("kprefab"))             \
    F(float, every, KLY_RANGE(0.1, 60) KLY_UNITS("s"))        \
    F(uint32_t, fired, KLY_READ_ONLY)
KLY_SCRIPT(Cannon, CANNON_FIELDS, on_start, on_timer)
KLY_DEFAULTS(Cannon, .every = 3)

static void Cannon_on_start(KlyScript *s, Cannon *self) { kly_timer_repeat(s, self->every, "fire"); }

static void Cannon_on_timer(KlyScript *s, Cannon *self, const KlyTimerEvent *t) {
    if (!kly_timer_is(t, "fire")) return;
    KlyTransform *tr = kly_transform(s);
    KlyVec3 at = kly_v3_add(tr->pos, kly_quat_rotate(tr->rot, kly_v3(0, 0, -1)));
    KlyEntity shot = kly_spawn_prefab(s, self->shot, at);
    if (!shot) {
        kly_warn(s, "pick a prefab for Shot");
        return;
    }
    self->fired++;
}
// [/cannon]

// [expire]
/* scripts/Expire.c: in the shot prefab. Removes the shot (with its
 * children) `seconds` after it appears. */
#define EXPIRE_FIELDS(F) F(float, seconds, KLY_RANGE(0, 600) KLY_UNITS("s"))
KLY_SCRIPT(Expire, EXPIRE_FIELDS, on_start, on_timer)
KLY_DEFAULTS(Expire, .seconds = 5)

static void Expire_on_start(KlyScript *s, Expire *self) { kly_timer_start(s, self->seconds, "expire"); }

static void Expire_on_timer(KlyScript *s, Expire *self, const KlyTimerEvent *t) {
    (void)self;
    if (kly_timer_is(t, "expire")) kly_destroy(s, kly_self(s));
}
// [/expire]
