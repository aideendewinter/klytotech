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

// [rebind]
/* scripts/Controls.c: an options screen's Controls row. The "jump_button"
 * button (a kgui layout with a "jump_label" text) waits for the next key
 * and binds it to jump; "jump_reset" puts the project's keys back. The
 * engine saves the player's bindings with their settings. */
#define CONTROLS_FIELDS(F) F(bool, waiting, KLY_READ_ONLY)
KLY_SCRIPT(Controls, CONTROLS_FIELDS, on_start, on_update)

static void show_jump(KlyScript *s) {
    char key[32], text[64];
    if (!kly_input_binding_label(s, "jump", 0, key, sizeof key)) snprintf(key, sizeof key, "(none)");
    snprintf(text, sizeof text, "Jump: %s", key);
    kly_ui_set_text(s, "jump_label", text);
}

static void Controls_on_start(KlyScript *s, Controls *self) {
    (void)self;
    show_jump(s);
}

static void Controls_on_update(KlyScript *s, Controls *self, float dt) {
    (void)dt;
    if (kly_ui_clicked(s, "jump_button") && !self->waiting) {
        /* the next key pressed becomes jump's first binding (Escape cancels) */
        self->waiting = kly_input_listen(s, "jump", 0, KLY_LISTEN_KEYS | KLY_LISTEN_GAMEPAD_BUTTONS);
        kly_ui_set_text(s, "jump_label", "Jump: press a key...");
    }
    if (kly_ui_clicked(s, "jump_reset")) {
        kly_input_reset(s, "jump");
        show_jump(s);
    }
    const char *action;
    bool bound;
    if (kly_input_rebound(s, &action, &bound)) {
        self->waiting = false;
        if (!bound) kly_print(s, "%s: kept", action);
        show_jump(s);
    }
}
// [/rebind]
