/* scripts/Sprint.c: on the player. Holding "sprint" runs faster, a press
 * of "wave" counts a wave, and the movement axes say whether the player is
 * trying to move. docs/manual/gameplay/input.md. */
// [script]
#include "kly/script.h"

#define SPRINT_FIELDS(F)                                       \
    F(float, walk_speed, KLY_RANGE(0, 20) KLY_UNITS("m/s"))   \
    F(float, sprint_speed, KLY_RANGE(0, 20) KLY_UNITS("m/s")) \
    F(bool, moving, KLY_READ_ONLY)                             \
    F(uint32_t, waves, KLY_READ_ONLY)
KLY_SCRIPT(Sprint, SPRINT_FIELDS, on_update)
KLY_DEFAULTS(Sprint, .walk_speed = 4, .sprint_speed = 8)
KLY_SCRIPT_OPTIONS(Sprint, .player = true) /* put on the player when it appears */

static void Sprint_on_update(KlyScript *s, Sprint *self, float dt) {
    (void)dt;
    KlyPlayer *player = kly_get_mut(s, kly_self(s), KlyPlayer);
    if (!player) return;

    /* A button held down: true every tick while it is held. */
    player->speed = kly_action_down(s, "sprint") ? self->sprint_speed : self->walk_speed;

    /* An axis: -1 to 1 (keys give -1, 0 or 1; a stick anything between). */
    float x = kly_action(s, "move_x"), z = kly_action(s, "move_z");
    self->moving = fabsf(x) > 0.1f || fabsf(z) > 0.1f;

    /* A button pressed: true for the one tick it went down. */
    if (kly_action_pressed(s, "wave")) {
        self->waves++;
        kly_print(s, "wave %u", self->waves);
    }
}
// [/script]
