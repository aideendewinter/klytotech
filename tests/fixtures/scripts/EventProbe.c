/* Test script: events between scripts (kly_send, kly_broadcast). An
 * EventProbe with a partner sends it "ping" (value 2.5, text "hello") in
 * tick 5's update and "late" in tick 8's late update, and broadcasts
 * "alarm" in tick 6; whoever gets "ping" answers its sender with "pong"
 * from on_event, which arrives in the same tick. */
#include "probe.h"

#define EVENT_PROBE_FIELDS(F)                     \
    F(uint64_t, partner, KLY_ENTITY_GUID)         \
    F(uint32_t, pings, KLY_NONE)                  \
    F(uint64_t, ping_tick, KLY_NONE)              \
    F(double, ping_value, KLY_NONE)               \
    F(uint64_t, ping_sender, KLY_NONE)            \
    F(bool, ping_text_ok, KLY_NONE)               \
    F(uint32_t, ping_stamp, KLY_NONE)             \
    F(uint32_t, update_stamp_t5, KLY_NONE)        \
    F(uint32_t, pongs, KLY_NONE)                  \
    F(uint64_t, pong_tick, KLY_NONE)              \
    F(uint32_t, alarms, KLY_NONE)                 \
    F(uint64_t, alarm_tick, KLY_NONE)             \
    F(uint32_t, lates, KLY_NONE)                  \
    F(uint64_t, late_tick, KLY_NONE)              \
    F(bool, sent_ok, KLY_NONE)
KLY_SCRIPT(EventProbe, EVENT_PROBE_FIELDS, on_update, on_late_update, on_event)

static void EventProbe_on_update(KlyScript *s, EventProbe *self, float dt) {
    (void)dt;
    KlyEntity partner = self->partner ? kly_by_guid(s, self->partner) : 0;
    if (s->tick == 5) {
        self->update_stamp_t5 = probe_stamp(s);
        if (partner) self->sent_ok = kly_send(s, partner, "ping", &(KlyScriptEvent){ .value = 2.5, .text = "hello" });
    }
    if (s->tick == 6 && partner) kly_broadcast(s, "alarm", NULL);
}

static void EventProbe_on_late_update(KlyScript *s, EventProbe *self, float dt) {
    (void)dt;
    KlyEntity partner = self->partner ? kly_by_guid(s, self->partner) : 0;
    if (s->tick == 8 && partner) kly_send(s, partner, "late", NULL);
}

static void EventProbe_on_event(KlyScript *s, EventProbe *self, const KlyScriptEvent *ev) {
    if (kly_event_is(ev, "ping")) {
        self->pings++;
        self->ping_tick = s->tick;
        self->ping_value = ev->value;
        self->ping_sender = kly_guid(s, ev->sender);
        self->ping_text_ok = strcmp(ev->text, "hello") == 0;
        self->ping_stamp = probe_stamp(s);
        kly_send(s, ev->sender, "pong", NULL);
    } else if (kly_event_is(ev, "pong")) {
        self->pongs++;
        self->pong_tick = s->tick;
    } else if (kly_event_is(ev, "alarm")) {
        self->alarms++;
        self->alarm_tick = s->tick;
    } else if (kly_event_is(ev, "late")) {
        self->lates++;
        self->late_tick = s->tick;
    }
}
