/* Klytotech editor — History panel: the undo history as a list, oldest
 * first, named by each step's label. Steps that undo would take back are
 * listed normally, steps undone (that redo would put back) dimmed below
 * them; the newest applied step is highlighted. Clicking a step undoes or
 * redoes, one step at a time, until it is the newest applied one; "Start"
 * at the top undoes everything. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/editor_undo.h"

#include <stdio.h>

bool kly_editor_undo_to(KlyEditor *ed, uint32_t depth) {
    if (!ed->undo || depth > kly_undo_count(ed->undo)) return false;
    while (kly_undo_depth(ed->undo) > depth)
        if (!kly_editor_undo(ed)) return false;
    while (kly_undo_depth(ed->undo) < depth)
        if (!kly_editor_redo(ed)) return false;
    return true;
}

void ed_history_panel(KlyEditor *ed, void *user) {
    (void)user;
    if (!ed->undo) return;
    uint32_t n = kly_undo_count(ed->undo), depth = kly_undo_depth(ed->undo);
    kui_text_dim("Click a step to undo or redo up to it.");
    uint32_t target = UINT32_MAX;
    if (igSelectable_Bool(KUI_ICON_HOUSE "  Start (nothing done)##start", depth == 0, 0, ed_v2(0, 0))) target = 0;
    ed_kui_anchor("history.start");
    for (uint32_t i = 0; i < n; i++) {
        const char *label = kly_undo_entry_label(ed->undo, i);
        char row[128], an[32];
        snprintf(row, sizeof row, "%u. %s##h%u", i + 1, label && label[0] ? label : "Edit", i);
        bool undone = i >= depth;
        if (undone) igPushStyleColor_Vec4(ImGuiCol_Text, igGetStyle()->Colors[ImGuiCol_TextDisabled]);
        if (igSelectable_Bool(row, i + 1 == depth, 0, ed_v2(0, 0))) target = i + 1;
        if (undone) igPopStyleColor(1);
        snprintf(an, sizeof an, "history.%u", i + 1);
        ed_kui_anchor(an);
        if (i + 1 == depth && igIsWindowAppearing()) igSetScrollHereY(1.0f);
    }
    if (!n) kui_text_dim("Nothing to undo yet.");
    if (target != UINT32_MAX && target != depth) kly_editor_undo_to(ed, target);
}
