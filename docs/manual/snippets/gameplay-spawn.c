/* Spawning and destroying: a spawner that copies a template entity on a
 * timer and keeps at most `max_alive` copies, and a lifetime that removes
 * an entity after a while. docs/manual/gameplay/spawning.md. */
#include "kly/script.h"

// [lifetime]
/* scripts/Lifetime.c: removes its entity `seconds` after it appears. */
#define LIFETIME_FIELDS(F)                                    \
    F(float, seconds, KLY_RANGE(0, 600) KLY_UNITS("s"))      \
    F(float, age, KLY_READ_ONLY)
KLY_SCRIPT(Lifetime, LIFETIME_FIELDS, on_update, on_destroy)
KLY_DEFAULTS(Lifetime, .seconds = 10)

static void Lifetime_on_update(KlyScript *s, Lifetime *self, float dt) {
    self->age += dt;
    if (self->age >= self->seconds) kly_destroy(s, kly_self(s)); /* gone at the end of the step */
}
static void Lifetime_on_destroy(KlyScript *s, Lifetime *self) {
    kly_print(s, "%s expired after %.1f s", kly_name(s, kly_self(s)), self->age);
}
// [/lifetime]

// [spawner]
/* scripts/Spawner.c: every `every` seconds, a copy of `template` near this
 * entity, `limit` copies in all. With `replace` ticked only the newest copy
 * stays: the one before is destroyed. The newest copy is kept as a GUID,
 * not a handle, so it is found again in later ticks and after a load. */
#define SPAWNER_FIELDS(F)                                    \
    F(uint64_t, template, KLY_ENTITY_REF)                    \
    F(float, every, KLY_RANGE(0.1, 60) KLY_UNITS("s"))      \
    F(uint32_t, limit, KLY_RANGE(1, 100))                    \
    F(bool, replace, KLY_NONE)                               \
    F(uint32_t, spawned, KLY_READ_ONLY)                      \
    F(uint64_t, newest, KLY_HIDDEN)                          \
    F(float, timer, KLY_HIDDEN)
KLY_SCRIPT(Spawner, SPAWNER_FIELDS, on_update)
KLY_DEFAULTS(Spawner, .every = 2, .limit = 10)

static void Spawner_on_update(KlyScript *s, Spawner *self, float dt) {
    if (self->spawned >= self->limit) return;
    self->timer += dt;
    if (self->timer < self->every) return;
    self->timer -= self->every;

    KlyEntity original = kly_by_guid(s, self->template);
    if (!original) {
        kly_warn(s, "pick a Template entity to copy");
        return;
    }
    /* A copy of every component of `original`, in this entity's zone,
     * somewhere within a metre of it. */
    KlyVec3 at = kly_transform(s)->pos;
    at.x += kly_random_range(s, -1.0f, 1.0f);
    at.z += kly_random_range(s, -1.0f, 1.0f);
    KlyEntity copy = kly_spawn(s, original, at);
    if (!copy) return;
    self->spawned++;

    if (self->replace) kly_destroy(s, kly_by_guid(s, self->newest)); /* 0 does nothing */
    /* The handle `copy` is only good until the end of this step. */
    self->newest = kly_guid(s, copy);
}
// [/spawner]
