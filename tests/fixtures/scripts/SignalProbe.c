/* Test script: on a director, counts the timeline signals named "ping" its
 * own director fires, and every signal it sees. */
#include "kly/script.h"

#define SIGNAL_PROBE_FIELDS(F)                    \
    F(uint32_t, pings, KLY_NONE)                  \
    F(uint32_t, seen, KLY_NONE)                   \
    F(uint32_t, fired_ticks, KLY_NONE)
KLY_SCRIPT(SignalProbe, SIGNAL_PROBE_FIELDS, on_update)

static void SignalProbe_on_update(KlyScript *s, SignalProbe *self, float dt) {
    (void)dt;
    const char *name;
    KlyEntity dir;
    for (uint32_t i = 0; kly_timeline_signal(s, i, &name, &dir); i++) {
        self->seen++;
        if (dir == s->entity && strcmp(name, "ping") == 0) self->pings++;
    }
    if (kly_signal_fired(s, "ping", s->entity)) self->fired_ticks++;
}
