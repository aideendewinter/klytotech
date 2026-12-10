/* Timers and events: a cooldown, a repeating timer, a sequence of steps
 * with waits between them (what a coroutine would do in another engine),
 * and a switch that tells a door to open with an event.
 * docs/manual/gameplay/timers.md. */
#include "kly/script.h"

// [cooldown]
/* scripts/Dash.c: on the player. "dash" works once every `cooldown`
 * seconds: a timer named "cooldown" runs while it recharges. */
#define DASH_FIELDS(F) F(float, cooldown, KLY_RANGE(0, 30) KLY_UNITS("s"))
KLY_SCRIPT(Dash, DASH_FIELDS, on_update)
KLY_DEFAULTS(Dash, .cooldown = 1.5f)
KLY_SCRIPT_OPTIONS(Dash, .player = true)

static void Dash_on_update(KlyScript *s, Dash *self, float dt) {
    (void)dt;
    if (!kly_action_pressed(s, "dash")) return;
    if (kly_timer_running(s, "cooldown")) {
        kly_print(s, "dash ready in %.1f s", kly_timer_left_named(s, "cooldown"));
        return;
    }
    kly_timer_start(s, self->cooldown, "cooldown");
    KlyTransform *tr = kly_transform(s);
    tr->pos = kly_v3_add(tr->pos, kly_quat_rotate(tr->rot, kly_v3(0, 0, -2))); /* 2 m forward */
}
// [/cooldown]

// [repeat]
/* scripts/Beacon.c: blinks every `period` seconds. */
#define BEACON_FIELDS(F)                                     \
    F(float, period, KLY_RANGE(0.1, 60) KLY_UNITS("s"))     \
    F(bool, lit, KLY_READ_ONLY)
KLY_SCRIPT(Beacon, BEACON_FIELDS, on_start, on_timer)
KLY_DEFAULTS(Beacon, .period = 1)

static void Beacon_on_start(KlyScript *s, Beacon *self) { kly_timer_repeat(s, self->period, "blink"); }

static void Beacon_on_timer(KlyScript *s, Beacon *self, const KlyTimerEvent *t) {
    (void)s;
    if (kly_timer_is(t, "blink")) self->lit = !self->lit;
}
// [/repeat]

// [sequence]
/* scripts/Gate.c: when the player comes near, the gate warns, waits two
 * seconds, rises over three, stays open for five, then lowers over three.
 * Each wait is a timer named after what happens when it runs out. */
enum { GATE_SHUT, GATE_WARNING, GATE_RISING, GATE_OPEN, GATE_LOWERING };
#define GATE_FIELDS(F)                                                        \
    F(uint32_t, step, KLY_ENUM("Shut Warning Rising Open Lowering") KLY_READ_ONLY) \
    F(float, base_y, KLY_HIDDEN)                                              \
    F(float, height, KLY_RANGE(0, 10) KLY_UNITS("m"))
KLY_SCRIPT(Gate, GATE_FIELDS, on_start, on_update, on_timer)
KLY_DEFAULTS(Gate, .height = 3)

static void Gate_on_start(KlyScript *s, Gate *self) { self->base_y = kly_transform(s)->pos.y; }

static void Gate_on_update(KlyScript *s, Gate *self, float dt) {
    (void)dt;
    if (self->step == GATE_SHUT && kly_distance(s, kly_self(s), kly_player(s)) < 5) {
        kly_print(s, "gate opening");
        self->step = GATE_WARNING;
        kly_timer_start(s, 2, "rise"); /* wait 2 s */
    }
    /* while it moves: how far its 3 s timer has run */
    KlyTransform *tr = kly_transform(s);
    if (self->step == GATE_RISING) tr->pos.y = self->base_y + self->height * (float)(1 - kly_timer_left_named(s, "opened") / 3);
    if (self->step == GATE_LOWERING) tr->pos.y = self->base_y + self->height * (float)(kly_timer_left_named(s, "shut") / 3);
}

static void Gate_on_timer(KlyScript *s, Gate *self, const KlyTimerEvent *t) {
    KlyTransform *tr = kly_transform(s);
    if (kly_timer_is(t, "rise")) {
        self->step = GATE_RISING;
        kly_timer_start(s, 3, "opened");
    } else if (kly_timer_is(t, "opened")) {
        self->step = GATE_OPEN;
        tr->pos.y = self->base_y + self->height;
        kly_timer_start(s, 5, "lower"); /* stay 5 s */
    } else if (kly_timer_is(t, "lower")) {
        self->step = GATE_LOWERING;
        kly_timer_start(s, 3, "shut");
    } else if (kly_timer_is(t, "shut")) {
        self->step = GATE_SHUT;
        tr->pos.y = self->base_y;
    }
}
// [/sequence]

// [events]
/* scripts/Switch.c and scripts/Door.c: pressing "use" near the switch
 * sends "open" to the door it names, with how long to stay open. The door
 * closes itself with a timer, and tells every script with a broadcast. */
#define SWITCH_FIELDS(F)                                     \
    F(uint64_t, door, KLY_ENTITY_GUID)                       \
    F(float, hold, KLY_RANGE(0, 60) KLY_UNITS("s"))
KLY_SCRIPT(Switch, SWITCH_FIELDS, on_update)
KLY_DEFAULTS(Switch, .hold = 4)

static void Switch_on_update(KlyScript *s, Switch *self, float dt) {
    (void)dt;
    if (!kly_action_pressed(s, "use") || kly_distance(s, kly_self(s), kly_player(s)) > 2) return;
    kly_send(s, kly_by_guid(s, self->door), "open", &(KlyScriptEvent){ .value = self->hold });
}

#define DOOR_FIELDS(F) F(bool, open, KLY_READ_ONLY)
KLY_SCRIPT(Door, DOOR_FIELDS, on_timer, on_event)

static void Door_on_event(KlyScript *s, Door *self, const KlyScriptEvent *ev) {
    if (!kly_event_is(ev, "open")) return;
    self->open = true;
    kly_timer_cancel_named(s, "close"); /* pressed again: the wait starts over */
    kly_timer_start(s, ev->value, "close");
}

static void Door_on_timer(KlyScript *s, Door *self, const KlyTimerEvent *t) {
    if (!kly_timer_is(t, "close")) return;
    self->open = false;
    kly_broadcast(s, "door_closed", &(KlyScriptEvent){ .entity = kly_self(s) });
}
// [/events]
