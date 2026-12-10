/* Test script: built-in timers (kly_timer_*). Started in on_start (tick
 * 0): "once" in 10 ticks, "beat" every 7 (cancelled after its third),
 * "half" in 0.5 s, "cancelled" in 5 ticks (cancelled at once), and
 * "z_first" then "a_second", both in 20 ticks (they fire in start order).
 * Every firing goes into `history`, so two runs (or a run and its replay,
 * or a run continued from a save) compare with one field. */
#include "probe.h"

#define TIMER_PROBE_FIELDS(F)                     \
    F(uint32_t, once, KLY_NONE)                   \
    F(uint64_t, once_tick, KLY_NONE)              \
    F(uint32_t, beats, KLY_NONE)                  \
    F(uint64_t, beat_tick, KLY_NONE)              \
    F(uint64_t, half_tick, KLY_NONE)              \
    F(uint32_t, cancelled_fired, KLY_NONE)        \
    F(uint32_t, z_stamp, KLY_NONE)                \
    F(uint32_t, a_stamp, KLY_NONE)                \
    F(uint32_t, once_stamp, KLY_NONE)             \
    F(uint32_t, update_stamp, KLY_NONE)           \
    F(uint32_t, update_stamp_t10, KLY_NONE)       \
    F(uint32_t, fired_polls, KLY_NONE)            \
    F(int64_t, left_at_start, KLY_NONE)           \
    F(int64_t, left_after_cancel, KLY_NONE)       \
    F(uint64_t, history, KLY_NONE)
KLY_SCRIPT(TimerProbe, TIMER_PROBE_FIELDS, on_start, on_update, on_timer)

static uint64_t mix(uint64_t h, uint64_t v) { return (h ^ v) * 0x100000001b3ull; }

static void TimerProbe_on_start(KlyScript *s, TimerProbe *self) {
    KlyTimer once = kly_timer_start_ticks(s, 10, "once");
    kly_timer_repeat_ticks(s, 7, "beat");
    kly_timer_start(s, 0.5, "half");
    KlyTimer c = kly_timer_start_ticks(s, 5, "cancelled");
    kly_timer_cancel(s, c);
    self->left_after_cancel = kly_timer_left_ticks(s, c);
    kly_timer_start_ticks(s, 20, "z_first");
    kly_timer_start_ticks(s, 20, "a_second");
    self->left_at_start = kly_timer_left_ticks(s, once);
}

static void TimerProbe_on_timer(KlyScript *s, TimerProbe *self, const KlyTimerEvent *t) {
    self->history = mix(mix(mix(self->history ? self->history : 0xcbf29ce484222325ull, s->tick), t->count),
                        (uint64_t)strlen(t->name) * 131u + (uint64_t)(unsigned char)t->name[0]);
    if (kly_timer_is(t, "once")) {
        self->once++;
        self->once_tick = s->tick;
        self->once_stamp = probe_stamp(s);
    } else if (kly_timer_is(t, "beat")) {
        self->beats++;
        self->beat_tick = s->tick;
        if (t->count == 3) kly_timer_cancel_named(s, "beat");
    } else if (kly_timer_is(t, "half")) {
        self->half_tick = s->tick;
    } else if (kly_timer_is(t, "cancelled")) {
        self->cancelled_fired++;
    } else if (kly_timer_is(t, "z_first")) {
        self->z_stamp = probe_stamp(s);
    } else if (kly_timer_is(t, "a_second")) {
        self->a_stamp = probe_stamp(s);
    }
}

static void TimerProbe_on_update(KlyScript *s, TimerProbe *self, float dt) {
    (void)dt;
    if (kly_timer_fired(s, "once")) self->fired_polls++;
    self->update_stamp = probe_stamp(s);
    if (s->tick == 10) self->update_stamp_t10 = self->update_stamp;
}
