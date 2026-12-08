/* scripts/QuickSave.c: on the player. F8 saves to slot 1 with a line of
 * text, F9 loads it, F10 lists the slots in the Console.
 * docs/manual/gameplay/saves.md. */
// [script]
#include "kly/script.h"

#define QUICK_SAVE_FIELDS(F)                  \
    F(uint32_t, saves, KLY_READ_ONLY)
KLY_SCRIPT(QuickSave, QUICK_SAVE_FIELDS, on_update)
KLY_SCRIPT_OPTIONS(QuickSave, .player = true)

static void QuickSave_on_update(KlyScript *s, QuickSave *self, float dt) {
    (void)dt;
    /* What the last request did: true in the tick after it finished. */
    KlySaveStatus st;
    if (kly_save_finished(s, &st)) {
        if (!st.ok) kly_warn(s, "%s", st.error);
        else if (st.op == KLY_SAVE_OP_SAVE) kly_print(s, "saved to %s", st.slot);
        else if (st.op == KLY_SAVE_OP_LOAD) kly_print(s, "loaded %s", st.slot);
    }
    if (kly_action_pressed(s, "quicksave")) {
        /* The text a menu shows for the slot. */
        char meta[KLY_SAVE_SLOT_META_MAX];
        snprintf(meta, sizeof meta, "Quick save %u, %.0f s in", self->saves + 1, s->time);
        self->saves++;
        kly_save_slot(s, 1, meta);
    }
    if (kly_action_pressed(s, "quickload")) kly_load_slot(s, 1);
}
// [/script]

#define SAVE_LIST_FIELDS(F) F(uint32_t, shown, KLY_READ_ONLY)
KLY_SCRIPT(SaveList, SAVE_LIST_FIELDS, on_update)

// [list]
static void SaveList_on_update(KlyScript *s, SaveList *self, float dt) {
    (void)dt;
    if (!kly_action_pressed(s, "saves")) return;
    KlySaveSlot slots[8];
    uint32_t n = kly_save_list(s, slots, 8); /* newest first */
    for (uint32_t i = 0; i < n && i < 8; i++)
        kly_print(s, "%s: %s (tick %llu)", slots[i].name, slots[i].meta, (unsigned long long)slots[i].tick);
    self->shown = n;
}
// [/list]

/* A pause menu's buttons (a UI layout with these ids: see the HUD guide). */
#define PAUSE_MENU_FIELDS(F) F(uint32_t, chosen, KLY_READ_ONLY)
KLY_SCRIPT(PauseMenu, PAUSE_MENU_FIELDS, on_update)

// [menu]
static void PauseMenu_on_update(KlyScript *s, PauseMenu *self, float dt) {
    (void)dt;
    /* Three slots, a Save and a Load button for each. */
    for (uint32_t slot = 1; slot <= 3; slot++) {
        char id[32];
        snprintf(id, sizeof id, "save%u", slot);
        if (kly_ui_clicked(s, id)) kly_save_slot(s, slot, "Entrance Hall");
        snprintf(id, sizeof id, "load%u", slot);
        if (kly_ui_clicked(s, id)) {
            kly_load_slot(s, slot);
            self->chosen = slot;
        }
    }
    /* Grey the buttons out while a request waits for the end of the tick. */
    kly_ui_set_enabled(s, "save1", !kly_save_busy(s));
    /* After a load, the loaded game runs: close the menu. */
    if (kly_game_loaded(s)) kly_ui_hide(s, "pause");
}
// [/menu]
