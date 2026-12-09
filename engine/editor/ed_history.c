/* Klytotech editor — History panel: the undo history as a list, oldest
 * first, named by each step's label. Steps that undo would take back are
 * listed normally, steps undone (that redo would put back) dimmed below
 * them; the newest applied step is highlighted. Clicking a step undoes or
 * redoes, one step at a time, until it is the newest applied one; "Start"
 * at the top undoes everything. The Graph panel keeps an undo stack of its
 * own: with a graph open, Editor / Graph tabs choose which is listed (Graph
 * when that panel was focused last). */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/editor_undo.h"
#include "kly/graph.h"

#include <stdio.h>
#include <string.h>

bool kly_editor_undo_to(KlyEditor *ed, uint32_t depth) {
    if (!ed->undo || depth > kly_undo_count(ed->undo)) return false;
    while (kly_undo_depth(ed->undo) > depth)
        if (!kly_editor_undo(ed)) return false;
    while (kly_undo_depth(ed->undo) < depth)
        if (!kly_editor_redo(ed)) return false;
    return true;
}

/* Undoes or redoes the graph towards the step clicked; an edit gesture
 * still open on it (a drag in the canvas, a parameter being edited) makes
 * undo and redo wait, so this retries for a few frames. */
static void graph_seek(KlyEditor *ed, KlyGraph *g) {
    if (ed->history_graph_target == UINT32_MAX) return;
    uint32_t target = ed->history_graph_target;
    while (kly_graph_history_depth(g) > target && kly_graph_undo(g)) {}
    while (kly_graph_history_depth(g) < target && kly_graph_redo(g)) {}
    if (kly_graph_history_depth(g) == target || target > kly_graph_history_count(g) || !ed->history_graph_tries--)
        ed->history_graph_target = UINT32_MAX;
}

/* The Graph panel's own undo stack, listed the same way. */
static void graph_history(KlyEditor *ed, KlyGraph *g) {
    uint32_t n = kly_graph_history_count(g), depth = kly_graph_history_depth(g);
    uint32_t target = UINT32_MAX;
    if (igSelectable_Bool(KUI_ICON_HOUSE "  Start (graph opened)##gstart", depth == 0, 0, ed_v2(0, 0))) target = 0;
    ed_kui_anchor("history.start");
    for (uint32_t i = 0; i < n; i++) {
        const char *label = kly_graph_history_label(g, i);
        char row[128], an[32];
        snprintf(row, sizeof row, "%u. %s##g%u", i + 1, label && label[0] ? label : "Edit", i);
        bool undone = i >= depth;
        if (undone) igPushStyleColor_Vec4(ImGuiCol_Text, igGetStyle()->Colors[ImGuiCol_TextDisabled]);
        if (igSelectable_Bool(row, i + 1 == depth, 0, ed_v2(0, 0))) target = i + 1;
        if (undone) igPopStyleColor(1);
        snprintf(an, sizeof an, "history.%u", i + 1);
        ed_kui_anchor(an);
    }
    if (!n) kui_text_dim("No graph edits yet.");
    if (target == UINT32_MAX) return;
    ed->history_graph_target = target;
    ed->history_graph_tries = 30;
    graph_seek(ed, g);
}

void ed_history_panel(KlyEditor *ed, void *user) {
    (void)user;
    if (!ed->undo) return;
    /* which history: the Graph panel's when it was the panel focused last */
    KlyGraph *g = ed_graph_history(ed);
    if (!strcmp(ed->focused_panel, "Graph") || !strcmp(ed->focused_panel, "Shader Graph")) ed->history_graph = true;
    else if (ed->focused_panel[0] && strcmp(ed->focused_panel, "History")) ed->history_graph = false;
    if (g) {
        if (kui_radio("Editor", !ed->history_graph)) ed->history_graph = false;
        ed_kui_anchor("history.editor");
        kui_same_line();
        if (kui_radio("Graph", ed->history_graph)) ed->history_graph = true;
        ed_kui_anchor("history.graph");
        kui_tooltip("The Graph panel keeps its own undo steps (Ctrl+Z there undoes them)");
    }
    if (g) graph_seek(ed, g);
    else ed->history_graph_target = UINT32_MAX;
    if (g && ed->history_graph) {
        kui_text_dim("Click a step to undo or redo the graph up to it.");
        graph_history(ed, g);
        return;
    }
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
