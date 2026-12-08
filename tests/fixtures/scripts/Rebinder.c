/* Test script: an options screen's controls. At listen_at it listens for
 * jump's first binding; at rebind_at it binds move_x's first binding to K
 * from code; it counts jumps and keeps what jump is bound to. At save_at
 * it saves slot "s1", at load_at loads it (once: loads counts the loads
 * seen, which the loaded game then has). */
#include "kly/script.h"

#define REBINDER_FIELDS(F)                        \
    F(uint32_t, listen_at, KLY_NONE)              \
    F(uint32_t, rebind_at, KLY_NONE)              \
    F(uint32_t, ticks, KLY_NONE)                  \
    F(uint32_t, jumps, KLY_NONE)                  \
    F(uint32_t, listening_ticks, KLY_NONE)        \
    F(uint32_t, rebound, KLY_NONE)                \
    F(uint32_t, rebound_tick, KLY_NONE)           \
    F(uint32_t, cancelled, KLY_NONE)              \
    F(int32_t, jump_source, KLY_NONE)             \
    F(int32_t, jump_code, KLY_NONE)               \
    F(uint32_t, jump_bindings, KLY_NONE)          \
    F(int32_t, move_code, KLY_NONE)               \
    F(uint32_t, label_ok, KLY_NONE)               \
    F(uint32_t, save_at, KLY_NONE)                \
    F(uint32_t, load_at, KLY_NONE)                \
    F(uint32_t, loads, KLY_NONE)
KLY_SCRIPT(Rebinder, REBINDER_FIELDS, on_update)

static void Rebinder_on_update(KlyScript *s, Rebinder *self, float dt) {
    (void)dt;
    self->ticks++;
    if (kly_game_loaded(s)) self->loads++;
    if (self->save_at && self->ticks == self->save_at) kly_save_game(s, "s1", NULL);
    if (self->load_at && self->ticks == self->load_at && !self->loads) kly_load_game(s, "s1");
    if (kly_action_pressed(s, "jump")) self->jumps++;
    const char *which = NULL;
    bool bound = false;
    if (kly_input_rebound(s, &which, &bound) && which && !strcmp(which, "jump")) {
        if (bound) {
            self->rebound++;
            self->rebound_tick = self->ticks;
        } else {
            self->cancelled++;
        }
    }
    if (kly_input_listening(s, NULL)) self->listening_ticks++;
    if (self->listen_at && self->ticks == self->listen_at) kly_input_listen(s, "jump", 0, KLY_LISTEN_KEYS);
    if (self->rebind_at && self->ticks == self->rebind_at) {
        KlyBinding k = { .source = KLY_BIND_KEY, .code = KLY_KEY_K, .gamepad = -1, .scale = 1, .threshold = 0.5f };
        kly_input_rebind(s, "move_x", 0, &k);
    }
    KlyBinding b;
    if (kly_input_binding(s, "jump", 0, &b)) {
        self->jump_source = (int32_t)b.source;
        self->jump_code = b.code;
    }
    self->jump_bindings = kly_input_binding_count(s, "jump");
    if (kly_input_binding(s, "move_x", 0, &b)) self->move_code = b.code;
    char label[32];
    self->label_ok = kly_input_binding_label(s, "jump", 0, label, sizeof label) && label[0];
}
