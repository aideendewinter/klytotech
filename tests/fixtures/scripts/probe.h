/* Test scripts (test_script.c): the shared clock every probe stamps. */
#ifndef PROBE_H
#define PROBE_H
#include "kly/script.h"

/* On the entity named "clock": a counter callbacks take stamps from, and
 * what was destroyed. */
#define PROBE_CLOCK_FIELDS(F)                     \
    F(uint32_t, stamp, KLY_NONE)                  \
    F(uint32_t, destroyed, KLY_NONE)              \
    F(uint32_t, disabled_before_destroy, KLY_NONE)
KLY_SCRIPT_TYPE(ProbeClock, PROBE_CLOCK_FIELDS)

static inline uint32_t probe_stamp(KlyScript *s) {
    ProbeClock *c = kly_get_mut(s, kly_find(s, "clock"), ProbeClock);
    return c ? ++c->stamp : 0;
}
#endif
