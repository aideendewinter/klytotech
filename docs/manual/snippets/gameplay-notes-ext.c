/* notes_ext.c: an editor extension with a "Level Notes" panel, an
 * undoable command and a "dialogue" node graph type
 * (docs/manual/gameplay/extensions.md). It links nothing from the engine:
 * everything goes through ctx->api. */
// [head]
#include "kly/editor_ext.h"
#include "kly/log.h"      /* KLY_LOG_* levels for api->log */
#include "kly/platform.h" /* KLY_KEY_*, KLY_MOD_* for hotkeys */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

KLY_EDITOR_EXT_DECLARE()
// [/head]

// [state]
#define MAX_NOTES 32
#define NOTE_LEN 96
typedef struct Notes {
    char text[MAX_NOTES][NOTE_LEN];
    uint32_t count;
    char draft[NOTE_LEN];
} Notes;
/* The extension's own data. Each load runs from a fresh copy of the
 * library, so this starts empty again after a reload. */
static Notes g_notes;
// [/state]

// [undo]
typedef struct AddNote {
    char text[NOTE_LEN];
} AddNote;

static void add_redo(void *data) {
    const AddNote *a = data;
    if (g_notes.count < MAX_NOTES) snprintf(g_notes.text[g_notes.count++], NOTE_LEN, "%s", a->text);
}
static void add_undo(void *data) {
    (void)data;
    if (g_notes.count) g_notes.count--;
}

/* Applies the change, then records it: push_undo expects a change that is
 * already made. The command owns `data` and frees it with `free`. */
static bool add_note(KlyEditorExtCtx *ctx, const char *text) {
    if (!text[0] || g_notes.count >= MAX_NOTES) return false;
    AddNote *a = malloc(sizeof *a);
    if (!a) return false;
    snprintf(a->text, sizeof a->text, "%s", text);
    add_redo(a);
    ctx->api->push_undo(ctx, &(KlyUndoCommandDesc){
        .label = "Add note", .redo = add_redo, .undo = add_undo, .free = free, .data = a });
    return true;
}
// [/undo]

// [panel]
static void notes_panel(KlyEditorExtCtx *ctx, void *user) {
    (void)user;
    const KlyKuiApi *k = ctx->api->kui;
    k->heading("Level notes");
    k->text_dim("generation %u, %u note(s)", ctx->generation, g_notes.count);
    for (uint32_t i = 0; i < g_notes.count; ++i) k->text("%u. %s", i + 1, g_notes.text[i]);
    k->separator();
    if (k->props_begin("notes.new")) {
        k->prop_text("New note", g_notes.draft, sizeof g_notes.draft);
        k->props_end();
    }
    if (k->button_primary("Add note") && add_note(ctx, g_notes.draft)) g_notes.draft[0] = 0;
}

static bool cmd_note_selected(KlyEditorExtCtx *ctx, void *user) {
    (void)user;
    uint64_t e = ctx->api->selected_entity(ctx);
    if (!e) {
        ctx->api->toast(ctx, "Select an entity first");
        return false;
    }
    char text[NOTE_LEN];
    snprintf(text, sizeof text, "check entity %llu", (unsigned long long)e);
    return add_note(ctx, text);
}
// [/panel]

// [graph]
/* Node props: reflected structs. Plain fields are properties (inspector,
 * saved); fields named in_<x> / out_<x> would become pins. */
#define DIALOGUE_LINE_FIELDS(F)       \
    F(KlyString, speaker, KLY_NONE)   \
    F(KlyString, text, KLY_NONE)
KLY_COMPONENT(DialogueLine, DIALOGUE_LINE_FIELDS)
KLY_COMPONENT_IMPL(DialogueLine, DIALOGUE_LINE_FIELDS)

#define DIALOGUE_CHOICE_FIELDS(F)     \
    F(KlyString, option_a, KLY_NONE)  \
    F(KlyString, option_b, KLY_NONE)
KLY_COMPONENT(DialogueChoice, DIALOGUE_CHOICE_FIELDS)
KLY_COMPONENT_IMPL(DialogueChoice, DIALOGUE_CHOICE_FIELDS)

/* { name, pin type, direction, multi, required, props field } */
static const KlyGraphPin start_pins[] = { { "next", "flow", KLY_GRAPH_PIN_OUT, false, false, UINT32_MAX } };
static const KlyGraphPin line_pins[] = { { "prev", "flow", KLY_GRAPH_PIN_IN, true, true, UINT32_MAX },
                                         { "next", "flow", KLY_GRAPH_PIN_OUT, false, false, UINT32_MAX } };
static const KlyGraphPin choice_pins[] = { { "prev", "flow", KLY_GRAPH_PIN_IN, true, true, UINT32_MAX },
                                           { "a", "flow", KLY_GRAPH_PIN_OUT, false, false, UINT32_MAX },
                                           { "b", "flow", KLY_GRAPH_PIN_OUT, false, false, UINT32_MAX } };
static const KlyGraphPin end_pins[] = { { "prev", "flow", KLY_GRAPH_PIN_IN, true, true, UINT32_MAX } };

/* Validation rule: a line without text gets a warning badge. */
static void rule_lines_have_text(const KlyGraph *g, KlyGraphDiagList *out, void *user) {
    KlyEditorExtCtx *ctx = user;
    for (uint32_t i = 0; i < ctx->api->graph_node_count(g); ++i) {
        KlyGraphNode n = ctx->api->graph_node_at(g, i);
        if (strcmp(n.type, "dialogue.line") != 0 || !n.props) continue;
        const DialogueLine *line = n.props;
        if (!line->text || !line->text[0])
            ctx->api->graph_report(out, g, n.id, KLY_GRAPH_WARNING, "this line has no text");
    }
}

static bool cmd_new_dialogue(KlyEditorExtCtx *ctx, void *user) {
    (void)user;
    return ctx->api->open_graph(ctx, "dialogue");
}

static void register_dialogue(KlyEditorExtCtx *ctx) {
    const KlyEditorApi *api = ctx->api;
    KlyTypeId line = api->register_type(ctx, DialogueLine__kly_desc());
    KlyTypeId choice = api->register_type(ctx, DialogueChoice__kly_desc());
    KlyGraphType *t = api->register_graph_type(ctx, &(KlyGraphTypeDesc){ .name = "dialogue", .version = 1 });
    if (!t) return; /* the name is taken */
    api->graph_add_pin_type(t, "flow", 0x61afefff);
    api->graph_add_node(t, &(KlyGraphNodeTypeDesc){ .name = "dialogue.start", .title = "Start", .category = "Flow",
                                                    .pins = start_pins, .pin_count = 1 });
    api->graph_add_node(t, &(KlyGraphNodeTypeDesc){ .name = "dialogue.line", .title = "Line", .category = "Talk",
                                                    .props = line, .pins = line_pins, .pin_count = 2 });
    api->graph_add_node(t, &(KlyGraphNodeTypeDesc){ .name = "dialogue.choice", .title = "Choice", .category = "Talk",
                                                    .props = choice, .pins = choice_pins, .pin_count = 3 });
    api->graph_add_node(t, &(KlyGraphNodeTypeDesc){ .name = "dialogue.end", .title = "End", .category = "Flow",
                                                    .pins = end_pins, .pin_count = 1 });
    api->graph_add_rule(t, rule_lines_have_text, ctx);
}
// [/graph]

// [load]
KLY_EXPORT void kly_editor_ext_load(KlyEditorExtCtx *ctx) {
    const KlyEditorApi *api = ctx->api;
    if (api->size < sizeof(KlyEditorApi)) return; /* an older editor: fields are only appended */
    register_dialogue(ctx);
    api->register_panel(ctx, "Level Notes", KUI_ICON_TAG, notes_panel, NULL);
    api->register_command(ctx, "notes.add_selected", "Note the Selected Entity", "Tools", KLY_KEY_F8, KLY_MOD_CTRL,
                          cmd_note_selected, NULL);
    api->register_command(ctx, "dialogue.new", "New Dialogue Graph", "Tools", 0, 0, cmd_new_dialogue, NULL);
    api->log(ctx, KLY_LOG_INFO, "notes extension loaded");
}

KLY_EXPORT void kly_editor_ext_unload(KlyEditorExtCtx *ctx) {
    (void)ctx; /* registrations and this extension's undo entries are dropped by the editor */
}
// [/load]
