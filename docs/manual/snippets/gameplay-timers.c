/* Timers in fields: a cooldown, a repeating timer and a sequence of steps
 * with waits between them (what a coroutine would do in another engine).
 * docs/manual/gameplay/timers.md. */
#include "kly/script.h"

// [cooldown]
/* scripts/Dash.c: on the player. "dash" works once every `cooldown`
 * seconds. ready_at is a time on the game's clock (s->time). */
#define DASH_FIELDS(F)                                       \
    F(float, cooldown, KLY_RANGE(0, 30) KLY_UNITS("s"))     \
    F(double, ready_at, KLY_HIDDEN)
KLY_SCRIPT(Dash, DASH_FIELDS, on_update)
KLY_DEFAULTS(Dash, .cooldown = 1.5f)
KLY_SCRIPT_OPTIONS(Dash, .player = true)

static void Dash_on_update(KlyScript *s, Dash *self, float dt) {
    (void)dt;
    if (!kly_action_pressed(s, "dash")) return;
    if (s->time < self->ready_at) {
        kly_print(s, "dash ready in %.1f s", self->ready_at - s->time);
        return;
    }
    self->ready_at = s->time + self->cooldown;
    KlyTransform *tr = kly_transform(s);
    tr->pos = kly_v3_add(tr->pos, kly_quat_rotate(tr->rot, kly_v3(0, 0, -2))); /* 2 m forward */
}
// [/cooldown]

// [repeat]
/* scripts/Beacon.c: blinks every `period` seconds, counting down a field. */
#define BEACON_FIELDS(F)                                     \
    F(float, period, KLY_RANGE(0.1, 60) KLY_UNITS("s"))     \
    F(float, left, KLY_HIDDEN)                               \
    F(bool, lit, KLY_READ_ONLY)
KLY_SCRIPT(Beacon, BEACON_FIELDS, on_update)
KLY_DEFAULTS(Beacon, .period = 1)

static void Beacon_on_update(KlyScript *s, Beacon *self, float dt) {
    (void)s;
    self->left -= dt;
    if (self->left > 0) return;
    self->left += self->period; /* += keeps the rhythm exact over time */
    self->lit = !self->lit;
}
// [/repeat]

// [sequence]
/* scripts/Gate.c: when the player comes near, the gate warns, waits two
 * seconds, rises over three, stays open for five, then closes. One field
 * says which step it is on, another how long it has been on it. */
enum { GATE_SHUT, GATE_WARNING, GATE_RISING, GATE_OPEN, GATE_LOWERING };
#define GATE_FIELDS(F)                                                        \
    F(uint32_t, step, KLY_ENUM("Shut Warning Rising Open Lowering") KLY_READ_ONLY) \
    F(float, step_time, KLY_HIDDEN)                                           \
    F(float, base_y, KLY_HIDDEN)                                              \
    F(float, height, KLY_RANGE(0, 10) KLY_UNITS("m"))
KLY_SCRIPT(Gate, GATE_FIELDS, on_start, on_update)
KLY_DEFAULTS(Gate, .height = 3)

static void Gate_on_start(KlyScript *s, Gate *self) { self->base_y = kly_transform(s)->pos.y; }

static void gate_go(Gate *self, uint32_t step) {
    self->step = step;
    self->step_time = 0;
}

static void Gate_on_update(KlyScript *s, Gate *self, float dt) {
    self->step_time += dt;
    float t = self->step_time;
    KlyTransform *tr = kly_transform(s);
    switch (self->step) {
    case GATE_SHUT:
        if (kly_distance(s, kly_self(s), kly_player(s)) < 5) {
            kly_print(s, "gate opening");
            gate_go(self, GATE_WARNING);
        }
        break;
    case GATE_WARNING: /* wait 2 s */
        if (t >= 2) gate_go(self, GATE_RISING);
        break;
    case GATE_RISING: /* over 3 s */
        tr->pos.y = self->base_y + self->height * fminf(t / 3, 1);
        if (t >= 3) gate_go(self, GATE_OPEN);
        break;
    case GATE_OPEN: /* stay 5 s */
        if (t >= 5) gate_go(self, GATE_LOWERING);
        break;
    case GATE_LOWERING:
        tr->pos.y = self->base_y + self->height * fmaxf(1 - t / 3, 0);
        if (t >= 3) gate_go(self, GATE_SHUT);
        break;
    }
}
// [/sequence]
