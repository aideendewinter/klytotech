/* Test script (test_script_io.c): a game's own save menu, driven by
 * ticks set in the zone file (0 = never): save to slot 1 and to
 * "autosave", list the slots, delete slot 1, load slot 1. `count` is the
 * state a load turns back; `loaded_once` keeps a load from repeating when
 * the ticks come round again. */
#include "kly/script.h"

#define SAVE_MENU_FIELDS(F)                                  \
    F(uint32_t, save_at, KLY_NONE)                           \
    F(uint32_t, autosave_at, KLY_NONE)                       \
    F(uint32_t, list_at, KLY_NONE)                           \
    F(uint32_t, delete_at, KLY_NONE)                         \
    F(uint32_t, load_at, KLY_NONE)                           \
    F(uint32_t, count, KLY_READ_ONLY)                        \
    F(uint32_t, listed, KLY_READ_ONLY)                       \
    F(uint64_t, listed_tick, KLY_READ_ONLY)                  \
    F(uint32_t, finished, KLY_READ_ONLY)                     \
    F(uint32_t, failed, KLY_READ_ONLY)                       \
    F(uint32_t, last_op, KLY_READ_ONLY)                      \
    F(uint32_t, loads_seen, KLY_READ_ONLY)                   \
    F(uint32_t, busy_seen, KLY_READ_ONLY)                    \
    F(bool, loaded_once, KLY_READ_ONLY)
KLY_SCRIPT(SaveMenu, SAVE_MENU_FIELDS, on_update)

static void SaveMenu_on_update(KlyScript *s, SaveMenu *self, float dt) {
    (void)dt;
    uint64_t t = s->tick;
    self->count++;
    KlySaveStatus st;
    if (kly_save_finished(s, &st)) {
        self->finished++;
        self->last_op = st.op;
        if (!st.ok) self->failed++;
    }
    if (kly_game_loaded(s)) {
        self->loads_seen++;
        self->loaded_once = true;
    }
    if (self->save_at && t == self->save_at) kly_save_slot(s, 1, "first");
    if (self->autosave_at && t == self->autosave_at) kly_save_game(s, "autosave", "second");
    if (self->delete_at && t == self->delete_at) kly_delete_slot(s, 1);
    if (self->load_at && t == self->load_at && !self->loaded_once) kly_load_slot(s, 1);
    if (kly_save_busy(s)) self->busy_seen++;
    if (self->list_at && t >= self->list_at) {
        KlySaveSlot slots[4];
        self->listed = kly_save_list(s, slots, 4);
        self->listed_tick = self->listed ? slots[0].tick : 0;
    }
}
