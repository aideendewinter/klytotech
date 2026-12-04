/* Test script: added to the player by the runtime (.player), counts its
 * updates and the sensors it walks into. */
#include "kly/script.h"

#define PLAYER_TAG_FIELDS(F)                      \
    F(uint32_t, updates, KLY_NONE)                \
    F(uint32_t, triggers, KLY_NONE)               \
    F(uint32_t, trigger_exits, KLY_NONE)
KLY_SCRIPT(PlayerTag, PLAYER_TAG_FIELDS, on_update, on_trigger_enter, on_trigger_exit)
KLY_SCRIPT_OPTIONS(PlayerTag, .player = true)

static void PlayerTag_on_update(KlyScript *s, PlayerTag *self, float dt) { (void)s, (void)dt, self->updates++; }
static void PlayerTag_on_trigger_enter(KlyScript *s, PlayerTag *self, KlyEntity other) {
    (void)s, (void)other, self->triggers++;
}
static void PlayerTag_on_trigger_exit(KlyScript *s, PlayerTag *self, KlyEntity other) {
    (void)s, (void)other, self->trigger_exits++;
}
