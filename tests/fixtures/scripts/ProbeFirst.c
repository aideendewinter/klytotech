/* Test script: runs before Probe (order -1) although its name sorts after. */
#include "probe.h"

#define PROBE_FIRST_FIELDS(F) F(uint32_t, update_stamp, KLY_NONE)
KLY_SCRIPT(ProbeFirst, PROBE_FIRST_FIELDS, on_update)
KLY_SCRIPT_OPTIONS(ProbeFirst, .order = -1)

static void ProbeFirst_on_update(KlyScript *s, ProbeFirst *self, float dt) {
    (void)dt;
    self->update_stamp = probe_stamp(s);
}
