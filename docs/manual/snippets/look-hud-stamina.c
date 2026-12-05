/* scripts/Stamina.c: stamina for the HUD to show. Drains while the player
 * moves, refills while they stand still. The HUD binds to
 * player.Stamina.value; the script never touches the UI.
 * Used by docs/manual/look/hud.md. */
#include "kly/script.h"

// [script]
/* value runs from 0 (empty) to 1 (full), the range of a HUD slider */
#define STAMINA_FIELDS(F)                                      \
    F(float, value, KLY_RANGE(0, 1))                           \
    F(float, drain, KLY_RANGE(0, 1) KLY_UNITS("1/s"))          \
    F(float, refill, KLY_RANGE(0, 1) KLY_UNITS("1/s"))         \
    F(bool, tired, KLY_READ_ONLY)
KLY_SCRIPT(Stamina, STAMINA_FIELDS, on_update)
KLY_DEFAULTS(Stamina, .value = 1, .drain = 0.1f, .refill = 0.25f)
/* the player gets a Stamina when it appears */
KLY_SCRIPT_OPTIONS(Stamina, .player = true)

static void Stamina_on_update(KlyScript *s, Stamina *self, float dt) {
    float mx = kly_action(s, "move_x"), mz = kly_action(s, "move_z");
    bool moving = mx * mx + mz * mz > 0.01f;
    if (moving) self->value = fmaxf(0.0f, self->value - self->drain * dt);
    else self->value = fminf(1.0f, self->value + self->refill * dt);
    self->tired = self->value < 0.2f;
}
// [/script]
