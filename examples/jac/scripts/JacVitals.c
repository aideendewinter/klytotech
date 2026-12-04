/* JacVitals: on the player (added when it appears): health, deaths and the
 * world shift in flight (JacDeathZone kills); alive again, at full health,
 * once the shift is done. */
#include "jac.h"

KLY_SCRIPT_DEFINE(JacVitals, JAC_VITALS_FIELDS, on_late_update)
KLY_DEFAULTS(JacVitals, .health = 100, .max_health = 100)
KLY_SCRIPT_OPTIONS(JacVitals, .player = true)

static void JacVitals_on_late_update(KlyScript *s, JacVitals *self, float dt) {
    (void)dt;
    if (!self->dead || !kly_shift_done(s, self->shift)) return;
    self->dead = false;
    self->shift = 0;
    self->health = self->max_health;
}
