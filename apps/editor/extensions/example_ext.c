/* Example editor extension: quests.
 *
 * Shows every extension point through the API table (the library links
 * nothing from the engine):
 *   - a "quest" graph type (flow pins, Start / Objective / Reward / End
 *     nodes with reflected props, a validation rule) edited in the Graph
 *     panel;
 *   - a "Quest Browser" panel and menu commands, one of them undoable;
 *   - a custom inspector for KlyTransform and a field widget for
 *     KlyPlayerStart.move_speed;
 *   - a ".kquest" asset type (thumbnail colour, double-click opens a graph);
 *   - a viewport tool that drops quest markers where you click.
 * Build: zig build (installs <prefix>/extensions/), then load it from the
 * editor's extension directory; edit and rebuild while the editor runs and
 * it reloads. */
#include "kly/editor_ext.h"
#include "kly/math.h"

#include <stdio.h>
#include <string.h>

KLY_EDITOR_EXT_DECLARE()

/* Node props (reflected structs; fields map to pins by the in_/out_ rule). */
#define QUEST_OBJECTIVE_FIELDS(F)                   \
    F(KlyString, text, KLY_NONE)                    \
    F(int32_t, count, KLY_RANGE(1.0, 99.0))
KLY_COMPONENT(QuestObjective, QUEST_OBJECTIVE_FIELDS)
KLY_COMPONENT_IMPL(QuestObjective, QUEST_OBJECTIVE_FIELDS)

#define QUEST_REWARD_FIELDS(F) F(int32_t, xp, KLY_RANGE(0.0, 100000.0))
KLY_COMPONENT(QuestReward, QUEST_REWARD_FIELDS)
KLY_COMPONENT_IMPL(QuestReward, QUEST_REWARD_FIELDS)

typedef struct State {
    int counter;
    uint32_t markers;
    KlyVec3 last_marker;
} State;
static State g_state; /* the extension's own data (reset on reload) */

static const KlyGraphPin start_pins[] = { { "next", "flow", KLY_GRAPH_PIN_OUT, false, false, UINT32_MAX } };
static const KlyGraphPin step_pins[] = { { "prev", "flow", KLY_GRAPH_PIN_IN, false, true, UINT32_MAX },
                                         { "next", "flow", KLY_GRAPH_PIN_OUT, false, false, UINT32_MAX } };
static const KlyGraphPin end_pins[] = { { "prev", "flow", KLY_GRAPH_PIN_IN, true, true, UINT32_MAX } };

static const KlyEditorApi *A(KlyEditorExtCtx *ctx) { return ctx->api; }

/* Exactly one Start node. */
static void rule_one_start(const KlyGraph *g, KlyGraphDiagList *out, void *user) {
    KlyEditorExtCtx *ctx = user;
    uint32_t starts = 0;
    for (uint32_t i = 0; i < A(ctx)->graph_node_count(g); i++)
        if (strcmp(A(ctx)->graph_node_at(g, i).type, "quest.start") == 0) starts++;
    if (starts != 1) A(ctx)->graph_report(out, g, 0, KLY_GRAPH_ERROR, starts ? "more than one Start node" : "a quest needs a Start node");
}

static bool cmd_new(KlyEditorExtCtx *ctx, void *user) {
    (void)user;
    return A(ctx)->open_graph(ctx, "quest");
}

static void counter_redo(void *d) { (void)d; g_state.counter++; }
static void counter_undo(void *d) { (void)d; g_state.counter--; }

static bool cmd_bump(KlyEditorExtCtx *ctx, void *user) {
    (void)user;
    g_state.counter++;
    A(ctx)->push_undo(ctx, &(KlyUndoCommandDesc){ .label = "Bump quest counter", .redo = counter_redo, .undo = counter_undo });
    return true;
}

static void panel(KlyEditorExtCtx *ctx, void *user) {
    (void)user;
    const KlyKuiApi *k = A(ctx)->kui;
    k->heading("Quests");
    k->text_dim("Example extension, generation %u", ctx->generation);
    if (k->button_primary("New quest graph")) cmd_new(ctx, NULL);
    k->text("Counter: %d   markers: %u", g_state.counter, g_state.markers);
    if (k->button("Bump counter (undoable)")) cmd_bump(ctx, NULL);
}

/* Custom inspector for the engine's KlyTransform (zone-local pos/rot/scale). */
static bool transform_inspector(KlyEditorExtCtx *ctx, uint64_t entity, void *component, void *user) {
    (void)entity, (void)user;
    const KlyKuiApi *k = A(ctx)->kui;
    KlyTransform *t = component;
    bool changed = false;
    k->text_accent("Transform (quest extension)");
    if (k->props_begin("qt")) {
        changed |= k->prop_vec("Position", &t->pos.x, 3, 0.05f, 0, 0, "m");
        changed |= k->prop_vec("Scale", &t->scale.x, 3, 0.01f, 0.01f, 1000.0f, NULL);
        k->props_end();
    }
    if (k->button("Snap to ground")) {
        t->pos.y = 0.5f * t->scale.y;
        changed = true;
    }
    return changed;
}

/* Field widget: move_speed with walk / run presets. */
static bool speed_widget(KlyEditorExtCtx *ctx, const char *label, void *value, void *user) {
    (void)user;
    const KlyKuiApi *k = A(ctx)->kui;
    float *v = value;
    double d = *v;
    bool changed = k->prop_float(label, &d, 0.05, 0.0, 50.0, "m/s");
    if (changed) *v = (float)d;
    k->prop_label("Presets", "Quest extension field widget");
    if (k->button("Walk")) *v = 1.5f, changed = true;
    k->same_line();
    if (k->button("Run")) *v = 6.0f, changed = true;
    return changed;
}

static bool import_quest(KlyEditorExtCtx *ctx, const char *path, KlyStrBuf *out, void *user) {
    (void)ctx, (void)path, (void)out, (void)user;
    return true;
}
static void open_quest(KlyEditorExtCtx *ctx, const char *path, void *user) {
    (void)path, (void)user;
    A(ctx)->open_graph(ctx, "quest");
}

static void marker_tool(KlyEditorExtCtx *ctx, KlyVec3 origin, KlyVec3 dir, bool pressed, bool down, void *user) {
    (void)down, (void)user;
    if (!pressed || dir.y >= 0) return;
    float t = -origin.y / dir.y; /* hit the zone floor */
    g_state.last_marker = kly_v3_add(origin, kly_v3_scale(dir, t));
    g_state.markers++;
    char msg[96];
    snprintf(msg, sizeof msg, "Quest marker at %.1f, %.1f", (double)g_state.last_marker.x, (double)g_state.last_marker.z);
    A(ctx)->toast(ctx, msg);
}

KLY_EXPORT void kly_editor_ext_load(KlyEditorExtCtx *ctx) {
    const KlyEditorApi *api = A(ctx);
    memset(&g_state, 0, sizeof g_state);
    KlyTypeId objective = api->register_type(ctx, QuestObjective__kly_desc());
    KlyTypeId reward = api->register_type(ctx, QuestReward__kly_desc());
    KlyGraphType *gt = api->register_graph_type(ctx, &(KlyGraphTypeDesc){ .name = "quest", .version = 1 });
    if (gt) {
        api->graph_add_pin_type(gt, "flow", 0xff8a2aff);
        api->graph_add_node(gt, &(KlyGraphNodeTypeDesc){ .name = "quest.start", .title = "Start", .category = "Flow",
                                                         .pins = start_pins, .pin_count = 1 });
        api->graph_add_node(gt, &(KlyGraphNodeTypeDesc){ .name = "quest.objective", .title = "Objective", .category = "Steps",
                                                         .props = objective, .pins = step_pins, .pin_count = 2 });
        api->graph_add_node(gt, &(KlyGraphNodeTypeDesc){ .name = "quest.reward", .title = "Reward", .category = "Steps",
                                                         .props = reward, .pins = step_pins, .pin_count = 2 });
        api->graph_add_node(gt, &(KlyGraphNodeTypeDesc){ .name = "quest.end", .title = "End", .category = "Flow",
                                                         .pins = end_pins, .pin_count = 1 });
        api->graph_add_rule(gt, rule_one_start, ctx);
    }
    api->register_panel(ctx, "Quest Browser", "\xef\x80\xab", panel, NULL);
    api->register_command(ctx, "quest.new", "New Quest Graph", "Tools", 0, 0, cmd_new, NULL);
    api->register_command(ctx, "quest.bump", "Bump Quest Counter", "Tools", 0, 0, cmd_bump, NULL);
    api->register_inspector(ctx, "KlyTransform", transform_inspector, NULL);
    api->register_field_widget(ctx, "KlyPlayerStart", "move_speed", speed_widget, NULL);
    api->register_asset_type(ctx, &(KlyEditorAssetTypeDesc){ .name = "Quest", .extension = "kquest", .thumbnail_rgba = 0xc678ddff,
                                                             .import = import_quest, .open = open_quest });
    api->register_viewport_tool(ctx, &(KlyEditorViewportToolDesc){ .name = "Quest marker", .icon = "\xef\x80\xa4", .on_input = marker_tool });
    api->log(ctx, 2, "quest extension loaded");
}

KLY_EXPORT void kly_editor_ext_unload(KlyEditorExtCtx *ctx) { (void)ctx; }

/* For tests: the extension's counter. */
KLY_EXPORT int kly_example_ext_counter(void) { return g_state.counter; }
