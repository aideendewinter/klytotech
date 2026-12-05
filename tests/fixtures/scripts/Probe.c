/* Test script: counts its callbacks and stamps their order. */
#include "probe.h"

#define PROBE_FIELDS(F)                           \
    F(uint32_t, awakes, KLY_NONE)                 \
    F(uint32_t, enables, KLY_NONE)                \
    F(uint32_t, starts, KLY_NONE)                 \
    F(uint32_t, fixed, KLY_NONE)                  \
    F(uint32_t, updates, KLY_NONE)                \
    F(uint32_t, lates, KLY_NONE)                  \
    F(uint32_t, disables, KLY_NONE)               \
    F(uint32_t, start_stamp, KLY_NONE)            \
    F(uint32_t, fixed_stamp, KLY_NONE)            \
    F(uint32_t, update_stamp, KLY_NONE)           \
    F(uint32_t, late_stamp, KLY_NONE)             \
    F(uint64_t, start_tick, KLY_NONE)             \
    F(float, speed, KLY_NONE)                     \
    F(uint32_t, spawn_at, KLY_NONE)               \
    F(uint64_t, spawned, KLY_ENTITY_GUID)         \
    F(float, roll, KLY_NONE)                      \
    F(float, roll_again, KLY_NONE)                \
    F(int32_t, dice, KLY_NONE)                    \
    F(uint32_t, dice_out_of_range, KLY_NONE)
KLY_SCRIPT(Probe, PROBE_FIELDS, on_awake, on_enable, on_start, on_fixed_update, on_update, on_late_update,
           on_disable, on_destroy)
KLY_DEFAULTS(Probe, .speed = 2.5f)

static void Probe_on_awake(KlyScript *s, Probe *self) { (void)s, self->awakes++; }
static void Probe_on_enable(KlyScript *s, Probe *self) { (void)s, self->enables++; }
static void Probe_on_disable(KlyScript *s, Probe *self) { (void)s, self->disables++; }
static void Probe_on_start(KlyScript *s, Probe *self) {
    self->starts++;
    self->start_stamp = probe_stamp(s);
    self->start_tick = s->tick;
}
static void Probe_on_fixed_update(KlyScript *s, Probe *self, float dt) {
    (void)dt;
    self->fixed++;
    self->fixed_stamp = probe_stamp(s);
}
static void Probe_on_update(KlyScript *s, Probe *self, float dt) {
    self->updates++;
    self->update_stamp = probe_stamp(s);
    /* random numbers: two draws in a row differ, dice stay in 1..6 */
    self->roll = kly_random(s);
    self->roll_again = kly_random_range(s, -1.0f, 1.0f);
    self->dice = kly_random_int(s, 1, 6);
    if (self->dice < 1 || self->dice > 6 || self->roll < 0 || self->roll >= 1) self->dice_out_of_range++;
    KlyTransform *t = kly_transform(s);
    if (t) t->pos.y += self->speed * dt;
    /* spawn a copy of this entity once (without the probe: it would spawn again) */
    if (self->spawn_at && self->updates == self->spawn_at && !self->spawned) {
        KlyEntity e = kly_spawn(s, kly_self(s), kly_v3(1, 2, 3));
        kly_remove(s, e, Probe);
        self->spawned = kly_guid(s, e) ? kly_guid(s, e) : 1;
    }
}
static void Probe_on_late_update(KlyScript *s, Probe *self, float dt) {
    (void)dt;
    self->lates++;
    self->late_stamp = probe_stamp(s);
}
static void Probe_on_destroy(KlyScript *s, Probe *self) {
    ProbeClock *c = kly_get_mut(s, kly_find(s, "clock"), ProbeClock);
    if (!c) return;
    c->destroyed++;
    if (self->disables) c->disabled_before_destroy++;
}
