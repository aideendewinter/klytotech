/* scripts/CrumbDropper.c: on the player. Each press of the "drop" action
 * leaves a copy of the entity named "crumb" where the player stands. The
 * copies keep the original's SaveProfile, so a save keeps them.
 * docs/manual/gameplay/saves.md. */
// [script]
#include "kly/script.h"

#define CRUMB_DROPPER_FIELDS(F)                  \
    F(uint32_t, dropped, KLY_READ_ONLY)          \
    F(float, glow, KLY_TRANSIENT KLY_READ_ONLY)
KLY_SCRIPT(CrumbDropper, CRUMB_DROPPER_FIELDS, on_update)
KLY_SCRIPT_OPTIONS(CrumbDropper, .player = true)

static void CrumbDropper_on_update(KlyScript *s, CrumbDropper *self, float dt) {
    /* glow fades after each drop; it is recomputed, so it isn't saved */
    self->glow = fmaxf(0.0f, self->glow - dt);
    if (!kly_action_pressed(s, "drop")) return;
    KlyEntity original = kly_find(s, "crumb");
    if (!original) {
        kly_warn(s, "no entity named crumb to copy");
        return;
    }
    /* In the player's zone, at the player's feet (zone-local). */
    kly_spawn(s, original, kly_transform(s)->pos);
    self->dropped++;
    self->glow = 1.0f;
    kly_print(s, "crumb %u dropped", self->dropped);
}
// [/script]
