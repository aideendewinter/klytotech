/* Klytotech editor — the node graph editor widget (Graph panel).
 *
 * Edits a KlyGraph (kly/graph.h) of any registered graph type: pan (middle
 * drag) and zoom (wheel), search-to-add (right click or Space), drag nodes,
 * drag from an output pin to an input pin to connect (implicit conversions
 * are inserted by the framework), double-click a link to insert a reroute
 * point, Delete removes the selection, Ctrl+C / Ctrl+V copy and paste
 * through the graph text format, Ctrl+Z / Ctrl+Y use the graph's own undo
 * stack while the panel has focus, a minimap shows the whole graph, and
 * nodes with validation errors carry a live badge (a graph type's own
 * diagnostics too, ed_graph_view_set_extra_diags), a node hook may draw
 * under each node (shader graph previews). A graph opened from a
 * file remembers its path (ed_graph_view_set); a live-debug state
 * (ed_graph_view_set_debug, e.g. the animation-graph preview) highlights
 * active nodes and shows their reported values. A subgraph opens on its
 * own (double-click an instance, or its context menu): the canvas then
 * edits the subgraph (its own undo stack, previews and badges) and a
 * breadcrumb leads back to the root graph. A node's context menu (or
 * Ctrl+G) collapses the selection into a new subgraph with an instance in
 * its place (ports typed by kly_shader_graph_pin_type for shader graphs),
 * and the add-node search lists the graph's subgraphs to instantiate. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/graph.h"
#include "kly/log.h"
#include "kly/shader_graph.h"

#include <float.h>
#include <stdio.h>

#define REROUTE "graph.reroute"

struct EdGraphView {
    KlyGraph *g;               /* the root graph (owned) */
    KlyGraphId sub;            /* the subgraph shown on its own (0 = the root) */
    KlyGraphId inst_path[16];  /* the instances it was opened through, from the root (node previews) */
    uint32_t path_len;         /* 0 = opened by id: previews use the first instance */
    KlyVec2 root_pan;          /* the root's view while a subgraph is shown */
    float root_zoom;
    KlyGraphId menu_node;      /* the node a context menu is open on */
    KlyGraph *cur;             /* while the panel draws: the graph on the canvas */
    char type[64];
    KlyVec2 pan;
    float zoom;
    KlyGraphIdList sel;
    bool moving;
    KlyGraphId link_from;
    char link_pin[64];
    char search[64];
    KlyVec2 add_at;
    KlyGraphDiagList diags;
    bool focused;
    ImVec2 origin;
    char path[512];            /* file the graph came from ("" = none) */
    uint64_t saved_hash;       /* content when opened or last saved (0 = unsaved) */
    const KlyGraphDebug *debug; /* live-debug state to draw (not owned) */
    const KlyGraphDiagList *extra; /* more diagnostics to badge (not owned) */
    EdGraphNodeHook hook;
    void *hook_user;
    /* the subgraph name prompt: collapsing the selection (name_sub 0) or
     * renaming subgraph name_sub */
    bool name_open;
    KlyGraphId name_sub;
    char name_buf[64];
};

void ed_graph_view_set_extra_diags(KlyEditor *ed, const KlyGraphDiagList *diags) {
    if (ed->graph_view) ed->graph_view->extra = diags;
}

void ed_graph_view_set_node_hook(KlyEditor *ed, EdGraphNodeHook fn, void *user) {
    if (!ed->graph_view) return;
    ed->graph_view->hook = fn;
    ed->graph_view->hook_user = user;
}

EdGraphView *ed_graph_view_create(KlyEditor *ed) {
    (void)ed;
    EdGraphView *v = KLY_NEW(EdGraphView);
    v->zoom = 1.0f;
    return v;
}

static void close_graph(EdGraphView *v) {
    if (ed_current) ed_current->graph_props_gesture = false; /* its graph goes */
    if (v->g) kly_graph_destroy(v->g);
    v->g = NULL;
    v->cur = NULL;
    v->sub = 0;
    v->path_len = 0;
    v->menu_node = 0;
    v->path[0] = 0;
    v->debug = NULL;
    v->extra = NULL;
    kly_vec_clear(&v->sel);
    kly_vec_clear(&v->diags);
}

void ed_graph_view_destroy(EdGraphView *v) {
    if (!v) return;
    close_graph(v);
    kly_vec_free(&v->sel);
    kly_vec_free(&v->diags);
    kly_free(v);
}

void ed_graph_view_drop_owner(KlyEditor *ed, uint32_t owner);
void ed_graph_view_drop_owner(KlyEditor *ed, uint32_t owner) {
    (void)owner;
    /* The open graph's type may belong to the extension being unloaded. */
    if (ed->graph_view && ed->graph_view->g) close_graph(ed->graph_view);
}

KlyGraph *kly_editor_open_graph(const KlyEditor *ed) { return ed->graph_view ? ed->graph_view->g : NULL; }

/* The graph on the canvas: the subgraph opened on its own, else the root
 * (also when that subgraph went away, e.g. undone). */
static KlyGraph *shown(EdGraphView *v) {
    if (!v->g) return NULL;
    KlyGraph *s = v->sub ? kly_graph_subgraph(v->g, v->sub) : NULL;
    if (v->sub && !s) {
        v->sub = 0;
        v->path_len = 0;
        v->pan = v->root_pan;
        v->zoom = v->root_zoom;
        kly_vec_clear(&v->sel);
    }
    return s ? s : v->g;
}

KlyGraph *kly_editor_graph_shown(const KlyEditor *ed) { return ed->graph_view ? shown(ed->graph_view) : NULL; }

uint32_t kly_editor_graph_instance_path(const KlyEditor *ed, const KlyGraphId **path) {
    const EdGraphView *v = ed->graph_view;
    if (path) *path = v ? v->inst_path : NULL;
    return v && v->sub ? v->path_len : 0;
}

bool kly_editor_graph_open_subgraph(KlyEditor *ed, KlyGraphId subgraph) {
    EdGraphView *v = ed->graph_view;
    if (!v || !v->g || v->moving || v->link_from) return false;
    if (subgraph && !kly_graph_subgraph(v->g, subgraph)) return false;
    if (subgraph == v->sub) return true;
    if (!v->sub) { /* leaving the root: its view comes back with it */
        v->root_pan = v->pan;
        v->root_zoom = v->zoom;
    }
    v->sub = subgraph;
    v->path_len = 0; /* by id: the instance isn't known */
    if (subgraph) {
        v->pan = kly_v2(40, 40);
        v->zoom = 0.8f;
    } else {
        v->pan = v->root_pan;
        v->zoom = v->root_zoom;
    }
    kly_vec_clear(&v->sel);
    ed->graph_sel_frame = ed->frame_index + 1; /* the Inspector follows */
    return true;
}

static KlyGraphId instance_of(const KlyGraph *g, KlyGraphId node);

bool kly_editor_graph_open_instance(KlyEditor *ed, KlyGraphId node) {
    EdGraphView *v = ed->graph_view;
    KlyGraph *cur = v ? shown(v) : NULL;
    KlyGraphId sid = cur ? instance_of(cur, node) : 0;
    if (!sid) return false;
    /* the path down to it: the shown graph's (when it is known) plus this instance */
    KlyGraphId path[16];
    uint32_t n = 0;
    if (!v->sub || v->path_len) {
        n = v->sub ? v->path_len : 0;
        memcpy(path, v->inst_path, sizeof(KlyGraphId) * n);
        if (n < 16) path[n++] = node;
        else n = 0;
    }
    if (!kly_editor_graph_open_subgraph(ed, sid)) return false;
    memcpy(v->inst_path, path, sizeof(KlyGraphId) * n);
    v->path_len = n;
    return true;
}

/* The subgraph a node instantiates (0 = not an instance). */
static KlyGraphId instance_of(const KlyGraph *g, KlyGraphId node) {
    KlyGraphNode n;
    if (!kly_graph_node(g, node, &n) || strcmp(n.type, KLY_GRAPH_NODE_SUBGRAPH) != 0 || !n.props) return 0;
    return ((const KlyGraphSubgraphRef *)n.props)->subgraph;
}

/* Concrete port types for collapse: a shader graph's dynamic pins. */
static const char *resolve_pin(void *user, const KlyGraph *g, KlyGraphId node, const char *pin) {
    (void)user;
    return kly_shader_graph_pin_type(g, node, pin);
}

void kly_editor_graph_select(KlyEditor *ed, const KlyGraphId *nodes, uint32_t count) {
    EdGraphView *v = ed->graph_view;
    if (!v || !v->g) return;
    kly_vec_clear(&v->sel);
    for (uint32_t i = 0; i < count; i++) kly_vec_push(&v->sel, nodes[i]);
    ed->graph_sel_frame = ed->frame_index + 1;
}

uint32_t kly_editor_graph_selection(const KlyEditor *ed, const KlyGraphId **nodes) {
    const EdGraphView *v = ed->graph_view;
    if (nodes) *nodes = v ? v->sel.data : NULL;
    return v ? v->sel.len : 0;
}

static bool subgraph_name_taken(KlyGraph *root, const char *name, KlyGraphId except) {
    for (uint32_t i = 0; i < kly_graph_subgraph_count(root); i++) {
        KlyGraph *sg = kly_graph_subgraph_at(root, i);
        if (kly_graph_subgraph_id(sg) != except && !strcmp(kly_graph_subgraph_name(sg), name)) return true;
    }
    return false;
}

/* The first free "subgraph_N". */
static void free_subgraph_name(KlyGraph *root, char *out, size_t cap) {
    for (uint32_t k = 1; k < 100000; k++) {
        snprintf(out, cap, "subgraph_%u", k);
        if (!subgraph_name_taken(root, out, 0)) return;
    }
}

KlyGraphId kly_editor_graph_collapse(KlyEditor *ed, const char *name) {
    EdGraphView *v = ed->graph_view;
    KlyGraph *cur = v ? shown(v) : NULL;
    if (!cur || !v->sel.len || v->moving || v->link_from) return 0;
    char nm[64];
    if (name && name[0]) {
        if (subgraph_name_taken(v->g, name, 0)) {
            ed_toast(ed, "There is a subgraph named %s already", name);
            return 0;
        }
        snprintf(nm, sizeof nm, "%s", name);
    } else {
        free_subgraph_name(v->g, nm, sizeof nm);
    }
    KlyGraphId inst = 0;
    KlyGraphId sid = kly_graph_collapse(cur, v->sel.data, v->sel.len, nm, resolve_pin, NULL, &inst);
    kly_vec_clear(&v->sel);
    if (inst) kly_vec_push(&v->sel, inst);
    ed->graph_sel_frame = ed->frame_index + 1;
    if (sid) ed_toast(ed, "Collapsed into subgraph %s: double-click the instance to edit it", nm);
    return sid;
}

bool kly_editor_graph_rename_subgraph(KlyEditor *ed, KlyGraphId subgraph, const char *name) {
    EdGraphView *v = ed->graph_view;
    if (!v || !v->g || !kly_graph_subgraph(v->g, subgraph) || !name || !name[0]) return false;
    if (subgraph_name_taken(v->g, name, subgraph)) {
        ed_toast(ed, "There is a subgraph named %s already", name);
        return false;
    }
    return kly_graph_rename_subgraph(v->g, subgraph, name);
}

void kly_editor_graph_name_prompt(KlyEditor *ed, KlyGraphId subgraph) {
    EdGraphView *v = ed->graph_view;
    if (!v || !v->g) return;
    if (subgraph && !kly_graph_subgraph(v->g, subgraph)) return;
    v->name_open = true;
    v->name_sub = subgraph;
    if (subgraph) snprintf(v->name_buf, sizeof v->name_buf, "%s", kly_graph_subgraph_name(kly_graph_subgraph(v->g, subgraph)));
    else free_subgraph_name(v->g, v->name_buf, sizeof v->name_buf);
}

bool kly_editor_graph_name_prompt_open(const KlyEditor *ed) { return ed->graph_view && ed->graph_view->name_open; }

/* The subgraph name prompt: a modal with the name, Collapse / Rename and
 * Cancel. */
static void name_popup(KlyEditor *ed, EdGraphView *v) {
    if (v->name_open && !igIsPopupOpen_Str("graph_subgraph_name", 0)) igOpenPopup_Str("graph_subgraph_name", 0);
    if (!igBeginPopupModal("graph_subgraph_name", NULL, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        v->name_open = false;
        return;
    }
    kui_text_accent(v->name_sub ? "Rename subgraph" : "Collapse to subgraph");
    if (igIsWindowAppearing()) igSetKeyboardFocusHere(0);
    igSetNextItemWidth(260);
    bool enter = igInputText("##subgraph_name", v->name_buf, sizeof v->name_buf, ImGuiInputTextFlags_EnterReturnsTrue, NULL, NULL);
    ed_kui_anchor("graph.subgraph.name");
    bool taken = v->name_buf[0] && subgraph_name_taken(v->g, v->name_buf, v->name_sub);
    if (taken) kui_text_error("Another subgraph has this name.");
    bool ok_enabled = v->name_buf[0] && !taken;
    igBeginDisabled(!ok_enabled);
    bool ok = igButton(v->name_sub ? "Rename" : "Collapse", ed_v2(0, 0));
    igEndDisabled();
    ed_kui_anchor("graph.subgraph.ok");
    igSameLine(0, -1);
    bool cancel = igButton("Cancel", ed_v2(0, 0)) || igIsKeyPressed_Bool(ImGuiKey_Escape, false);
    ed_kui_anchor("graph.subgraph.cancel");
    if ((ok || enter) && ok_enabled) {
        if (v->name_sub) kly_editor_graph_rename_subgraph(ed, v->name_sub, v->name_buf);
        else kly_editor_graph_collapse(ed, v->name_buf);
        cancel = true;
    }
    if (cancel) {
        v->name_open = false;
        igCloseCurrentPopup();
    }
    igEndPopup();
}

KlyGraphId kly_editor_graph_add_instance(KlyEditor *ed, KlyGraphId subgraph, KlyVec2 pos) {
    EdGraphView *v = ed->graph_view;
    KlyGraph *cur = v ? shown(v) : NULL;
    if (!cur || subgraph == kly_graph_subgraph_id(cur)) return 0; /* not inside itself */
    KlyGraphId id = kly_graph_add_instance(cur, subgraph, pos);
    if (id) {
        kly_vec_clear(&v->sel);
        kly_vec_push(&v->sel, id);
        ed->graph_sel_frame = ed->frame_index + 1;
    }
    return id;
}

void ed_graph_view_set(KlyEditor *ed, KlyGraph *g, const char *type, const char *path);
void ed_graph_view_set(KlyEditor *ed, KlyGraph *g, const char *type, const char *path) {
    EdGraphView *v = ed->graph_view;
    if (!v) {
        kly_graph_destroy(g);
        return;
    }
    close_graph(v);
    v->g = g;
    snprintf(v->type, sizeof v->type, "%s", type);
    snprintf(v->path, sizeof v->path, "%s", path ? path : "");
    ed_graph_view_mark_saved(ed);
    v->pan = kly_v2(40, 40);
    v->zoom = 0.8f;
    EdPanel *p = ed_find_panel(ed, "Graph");
    if (p) {
        p->open = true;
        p->focus = 3;
    }
}
const char *ed_graph_view_path(const KlyEditor *ed);
const char *ed_graph_view_path(const KlyEditor *ed) { return ed->graph_view && ed->graph_view->g ? ed->graph_view->path : NULL; }
void ed_graph_view_set_debug(KlyEditor *ed, const KlyGraphDebug *d);
void ed_graph_view_set_debug(KlyEditor *ed, const KlyGraphDebug *d) {
    if (ed->graph_view) ed->graph_view->debug = d;
}

uint32_t ed_graph_selected_node(KlyEditor *ed, KlyGraph **graph) {
    EdGraphView *v = ed->graph_view;
    *graph = v ? shown(v) : NULL;
    if (!v || !v->g || v->sel.len != 1) return 0;
    KlyGraphNode n;
    return kly_graph_node(*graph, v->sel.data[0], &n) ? v->sel.data[0] : 0;
}

/* Gives a graph type the reroute node (one "any" pin each way) that
 * double-clicking a link inserts, once. */
void ed_graph_add_reroute(const KlyGraphType *t) {
    if (!t) return;
    for (uint32_t i = 0; i < kly_graph_type_node_count(t); i++) {
        KlyGraphNodeInfo info;
        if (kly_graph_type_node_info(t, i, &info) && strcmp(info.name, REROUTE) == 0) return;
    }
    static const KlyGraphPin pins[] = { { "in", KLY_GRAPH_PIN_ANY, KLY_GRAPH_PIN_IN, false, false, UINT32_MAX },
                                        { "out", KLY_GRAPH_PIN_ANY, KLY_GRAPH_PIN_OUT, false, false, UINT32_MAX } };
    kly_graph_type_add_node((KlyGraphType *)t, &(KlyGraphNodeTypeDesc){ .name = REROUTE, .title = "Reroute",
                                                                       .category = "Utility", .pins = pins, .pin_count = 2 });
}

bool kly_editor_new_graph(KlyEditor *ed, const char *type) {
    const KlyGraphType *t = kly_graph_type_find(ed->graphs, type);
    if (!t || !ed->graph_view) return false;
    EdGraphView *v = ed->graph_view;
    close_graph(v);
    ed_graph_add_reroute(t);
    v->g = kly_graph_create(t);
    snprintf(v->type, sizeof v->type, "%s", type);
    v->pan = kly_v2(40, 40);
    v->zoom = 1.0f;
    EdPanel *p = ed_find_panel(ed, "Graph");
    if (p) {
        p->open = true;
        p->focus = 3;
    }
    return true;
}

/* The graph whose undo stack the History panel lists (the one on the
 * canvas), or NULL with no graph open. */
KlyGraph *ed_graph_history(KlyEditor *ed) { return ed->graph_view ? shown(ed->graph_view) : NULL; }

/* Undo / redo routed to the graph while its panel has focus. */
bool ed_graph_undo(KlyEditor *ed, bool redo);
bool ed_graph_undo(KlyEditor *ed, bool redo) {
    EdGraphView *v = ed->graph_view;
    if (!v || !v->g || !v->focused) return false;
    KlyGraph *g = shown(v); /* a subgraph has an undo stack of its own */
    return redo ? kly_graph_redo(g) : kly_graph_undo(g);
}

/* A node's title: its props' `name` when it has one (a state, a layer, a
 * parameter) or its subgraph's name (an instance), with its type's title
 * in *type_title; else that title. */
void ed_graph_node_title(KlyEditor *ed, const KlyGraph *g, uint32_t id, char *out, size_t cap, const char **type_title) {
    KlyGraphNode n;
    *type_title = NULL;
    out[0] = 0;
    if (!kly_graph_node(g, id, &n)) return;
    const KlyGraphType *gt = kly_graph_get_type(g);
    KlyGraphNodeInfo info = { 0 };
    const char *tt = n.type;
    for (uint32_t k = 0; k < kly_graph_type_node_count(gt); k++)
        if (kly_graph_type_node_info(gt, k, &info) && strcmp(info.name, n.type) == 0 && info.title) tt = info.title;
    const KlyTypeDesc *t = n.props && n.props_type && ed->graph_types ? kly_types_get(ed->graph_types, n.props_type) : NULL;
    const char *name = NULL;
    for (uint32_t i = 0; t && t->kind == KLY_KIND_STRUCT && i < t->field_count; i++) {
        const KlyFieldDesc *f = &t->fields[i];
        if (f->count == 1 && f->type == KLY_TYPE_STRING && strcmp(f->name, "name") == 0)
            name = *(char *const *)((const uint8_t *)n.props + f->offset);
    }
    /* a subgraph instance: its subgraph's name */
    KlyGraphId sid = instance_of(g, id);
    KlyGraph *sg = sid ? kly_graph_subgraph((KlyGraph *)kly_graph_root(g), sid) : NULL;
    if (sg && kly_graph_subgraph_name(sg) && kly_graph_subgraph_name(sg)[0]) name = kly_graph_subgraph_name(sg);
    if (name && name[0]) {
        snprintf(out, cap, "%s", name);
        *type_title = tt;
    } else {
        snprintf(out, cap, "%s", tt);
    }
}

/* ---- geometry ---- */

#define NODE_W 170.0f
#define HEAD_H 24.0f
#define ROW_H 22.0f

static ImVec2 to_screen(EdGraphView *v, KlyVec2 p) {
    return ed_v2(v->origin.x + (p.x + v->pan.x) * v->zoom, v->origin.y + (p.y + v->pan.y) * v->zoom);
}
static KlyVec2 to_canvas(EdGraphView *v, ImVec2 s) {
    return kly_v2((s.x - v->origin.x) / v->zoom - v->pan.x, (s.y - v->origin.y) / v->zoom - v->pan.y);
}

static uint32_t pin_row(const KlyGraphPin *pins, uint32_t n, uint32_t i) {
    uint32_t r = 0;
    for (uint32_t k = 0; k < i; k++) r += pins[k].dir == pins[i].dir;
    (void)n;
    return r;
}

static float node_h(const KlyGraphPin *pins, uint32_t n) {
    uint32_t ins = 0, outs = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (pins[i].dir == KLY_GRAPH_PIN_IN) ins++;
        else outs++;
    }
    return HEAD_H + (float)KLY_MAX(KLY_MAX(ins, outs), 1u) * ROW_H + 6;
}

static bool is_reroute(const KlyGraphNode *n) { return strcmp(n->type, REROUTE) == 0; }

static ImVec2 pin_pos(EdGraphView *v, const KlyGraphNode *n, const KlyGraphPin *pins, uint32_t np, uint32_t i) {
    if (is_reroute(n)) return to_screen(v, kly_v2(n->pos.x + 8, n->pos.y + 8));
    float y = n->pos.y + HEAD_H + (float)pin_row(pins, np, i) * ROW_H + ROW_H * 0.5f;
    float x = pins[i].dir == KLY_GRAPH_PIN_IN ? n->pos.x : n->pos.x + NODE_W;
    return to_screen(v, kly_v2(x, y));
}

static bool selected(EdGraphView *v, KlyGraphId id) {
    kly_vec_foreach(KlyGraphId, s, &v->sel) if (*s == id) return true;
    return false;
}

static bool find_pin(EdGraphView *v, KlyGraphId node, const char *name, ImVec2 *out) {
    KlyGraphNode n;
    if (!kly_graph_node(v->cur, node, &n)) return false;
    const KlyGraphPin *pins;
    uint32_t np = kly_graph_node_pins(v->cur, node, &pins);
    for (uint32_t i = 0; i < np; i++)
        if (strcmp(pins[i].name, name) == 0) {
            *out = pin_pos(v, &n, pins, np, i);
            return true;
        }
    return false;
}

static void bezier(ImDrawList *dl, ImVec2 a, ImVec2 b, ImU32 col, float zoom) {
    float dx = KLY_MAX(fabsf(b.x - a.x) * 0.5f, 30.0f * zoom);
    ImDrawList_AddBezierCubic(dl, a, ed_v2(a.x + dx, a.y), ed_v2(b.x - dx, b.y), b, col, 2.5f * zoom, 0);
}

/* ---- search-to-add ---- */

static void search_popup(KlyEditor *ed, EdGraphView *v) {
    if (!igBeginPopup("graph_search", 0)) return;
    if (igIsWindowAppearing()) {
        v->search[0] = 0;
        igSetKeyboardFocusHere(0);
    }
    igSetNextItemWidth(220);
    igInputTextWithHint("##gsearch", KUI_ICON_SEARCH " Add node", v->search, sizeof v->search, 0, NULL, NULL);
    ed_kui_anchor("graph.search");
    const KlyGraphType *t = kly_graph_get_type(v->cur);
    const char *cat = NULL;
    for (uint32_t i = 0; i < kly_graph_type_node_count(t); i++) {
        KlyGraphNodeInfo info;
        if (!kly_graph_type_node_info(t, i, &info) || info.hidden) continue;
        const char *title = info.title ? info.title : info.name;
        bool match = !v->search[0];
        for (const char *h = title; !match && *h; h++) {
            const char *a = h, *b = v->search;
            while (*a && *b && ((*a | 32) == (*b | 32))) a++, b++;
            if (!*b) match = true;
        }
        if (!match) continue;
        if (info.category && (!cat || strcmp(cat, info.category) != 0)) {
            cat = info.category;
            kui_text_dim("%s", cat);
        }
        if (igSelectable_Bool(title, false, 0, ed_v2(0, 0))) {
            KlyGraphId id = kly_graph_add_node(v->cur, info.name, v->add_at);
            kly_vec_clear(&v->sel);
            if (id) kly_vec_push(&v->sel, id);
            ed->graph_sel_frame = ed->frame_index + 1;
        }
        ed_kui_anchor(title);
    }
    /* instances of the graph's own subgraphs */
    KlyGraph *root = v->g;
    bool head = false;
    for (uint32_t i = 0; i < kly_graph_subgraph_count(root); i++) {
        KlyGraph *sg = kly_graph_subgraph_at(root, i);
        if (sg == v->cur) continue; /* not inside itself */
        char title[96];
        snprintf(title, sizeof title, "%s (subgraph)", kly_graph_subgraph_name(sg));
        bool match = !v->search[0];
        for (const char *h = title; !match && *h; h++) {
            const char *a = h, *b = v->search;
            while (*a && *b && ((*a | 32) == (*b | 32))) a++, b++;
            if (!*b) match = true;
        }
        if (!match) continue;
        if (!head) kui_text_dim("Subgraphs of this graph");
        head = true;
        if (igSelectable_Bool(title, false, 0, ed_v2(0, 0))) kly_editor_graph_add_instance(ed, kly_graph_subgraph_id(sg), v->add_at);
        char an[128];
        snprintf(an, sizeof an, "graph.add_instance.%s", kly_graph_subgraph_name(sg));
        ed_kui_anchor(an);
    }
    igEndPopup();
}

/* ---- panel ---- */

void ed_graph_panel(KlyEditor *ed, void *user) {
    (void)user;
    EdGraphView *v = ed->graph_view;
    if (!v) return;
    v->cur = shown(v);
    if (!v->cur) {
        kui_text_dim("No graph open. Graph types:");
        KlyGraphRegistry *reg = ed->graphs;
        (void)reg;
        kui_text_dim("Use a command (e.g. from an extension) or kly_editor_new_graph to open one.");
        v->focused = false;
        return;
    }
    v->focused = igIsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    const KlyGraphType *gt = kly_graph_get_type(v->cur);
    /* Toolbar: the breadcrumb (root graph > subgraph opened on its own). */
    if (v->sub) {
        char crumb[96];
        snprintf(crumb, sizeof crumb, KUI_ICON_GRAPH " %s graph", kly_graph_type_name(gt));
        if (igSmallButton(crumb)) kly_editor_graph_open_subgraph(ed, 0);
        ed_kui_anchor("graph.crumb.root");
        igSameLine(0, 6);
        kui_text_accent("> %s", kly_graph_subgraph_name(v->cur));
        ed_kui_anchor("graph.crumb.sub");
        igSameLine(0, 4);
        if (kui_icon_button(KUI_ICON_PEN, "Rename this subgraph", false)) kly_editor_graph_name_prompt(ed, v->sub);
        ed_kui_anchor("graph.crumb.rename");
    } else {
        kui_text_accent(KUI_ICON_GRAPH " %s graph", kly_graph_type_name(gt));
    }
    igSameLine(0, 12);
    if (kui_icon_button(KUI_ICON_UNDO, "Graph undo", false)) kly_graph_undo(v->cur);
    igSameLine(0, 2);
    if (kui_icon_button(KUI_ICON_REDO, "Graph redo", false)) kly_graph_redo(v->cur);
    igSameLine(0, 12);
    kly_vec_clear(&v->diags);
    uint32_t errors = kly_graph_validate(v->g, &v->diags); /* the root and every subgraph */
    if (v->extra) /* the graph type's compiler: what validation alone can't see */
        kly_vec_foreach(const KlyGraphDiag, d, v->extra) {
            if (d->severity != KLY_GRAPH_ERROR || kly_graph_diag_count(&v->diags, d->subgraph, d->node, KLY_GRAPH_ERROR)) continue;
            kly_vec_push(&v->diags, *d);
            errors++;
        }
    if (errors) kui_text_error(KUI_ICON_ERROR " %u error(s)", errors);
    else kui_text_dim("valid");
    ed_kui_anchor("graph.status");

    /* Canvas. */
    ImVec2 pos = igGetCursorScreenPos(), avail = igGetContentRegionAvail();
    avail.x = KLY_MAX(avail.x, 50.0f);
    avail.y = KLY_MAX(avail.y, 50.0f);
    v->origin = pos;
    igInvisibleButton("graph.canvas", avail, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                                                 ImGuiButtonFlags_MouseButtonMiddle);
    bool hovered = igIsItemHovered(0);
    ImGuiIO *io = igGetIO_Nil();
    ImVec2 mouse = igGetMousePos();
    ImDrawList *dl = igGetWindowDrawList();
    const EdTheme *th = ed->light ? &ed->theme_light : &ed->theme_dark;
    ImDrawList_PushClipRect(dl, pos, ed_v2(pos.x + avail.x, pos.y + avail.y), true);
    ImDrawList_AddRectFilled(dl, pos, ed_v2(pos.x + avail.x, pos.y + avail.y), ed_rgba(th->colors[ED_COL_VIEWPORT_BG]), 0, 0);
    /* grid */
    float gs = 32.0f * v->zoom;
    float ox = fmodf(v->pan.x * v->zoom, gs), oy = fmodf(v->pan.y * v->zoom, gs);
    for (float x = pos.x + ox; x < pos.x + avail.x; x += gs)
        ImDrawList_AddLine(dl, ed_v2(x, pos.y), ed_v2(x, pos.y + avail.y), ed_alpha(ed_rgba(th->colors[ED_COL_BORDER]), 0.35f), 1);
    for (float y = pos.y + oy; y < pos.y + avail.y; y += gs)
        ImDrawList_AddLine(dl, ed_v2(pos.x, y), ed_v2(pos.x + avail.x, y), ed_alpha(ed_rgba(th->colors[ED_COL_BORDER]), 0.35f), 1);

    /* Pan / zoom. */
    if (hovered && igIsMouseDragging(ImGuiMouseButton_Middle, 0)) {
        v->pan.x += io->MouseDelta.x / v->zoom;
        v->pan.y += io->MouseDelta.y / v->zoom;
    }
    if (hovered && io->MouseWheel != 0) {
        KlyVec2 before = to_canvas(v, mouse);
        v->zoom = KLY_CLAMP(v->zoom * (io->MouseWheel > 0 ? 1.12f : 0.89f), 0.3f, 2.5f);
        KlyVec2 after = to_canvas(v, mouse);
        v->pan.x += after.x - before.x;
        v->pan.y += after.y - before.y;
    }

    /* Links. */
    KlyGraphId hover_link = 0;
    for (uint32_t i = 0; i < kly_graph_link_count(v->cur); i++) {
        KlyGraphLink l = kly_graph_link_at(v->cur, i);
        ImVec2 a, b;
        if (!find_pin(v, l.from, l.from_pin, &a) || !find_pin(v, l.to, l.to_pin, &b)) continue;
        const KlyGraphPin *fp = kly_graph_node_pin(v->cur, l.from, l.from_pin);
        ImU32 col = ed_rgba(kly_graph_type_pin_color(gt, fp ? fp->type : KLY_GRAPH_PIN_ANY));
        ImVec2 m = ed_v2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
        if (fabsf(mouse.x - m.x) < 8 && fabsf(mouse.y - m.y) < 8) {
            hover_link = l.id;
            col = ed_rgba(th->colors[ED_COL_ACCENT_HOVER]);
        }
        bezier(dl, a, b, col, v->zoom);
        char an[64];
        snprintf(an, sizeof an, "graph.link.%u", l.id);
        ed_kui_anchor_rect(an, m.x - 4, m.y - 4, 8, 8);
    }
    /* Nodes. */
    KlyGraphId hit_node = 0;
    bool hit_head = false;
    KlyGraphId hit_pin_node = 0;
    const char *hit_pin = NULL;
    KlyGraphPinDir hit_dir = KLY_GRAPH_PIN_IN;
    for (uint32_t i = 0; i < kly_graph_node_count(v->cur); i++) {
        KlyGraphNode n = kly_graph_node_at(v->cur, i);
        const KlyGraphPin *pins;
        uint32_t np = kly_graph_node_pins(v->cur, n.id, &pins);
        bool sel = selected(v, n.id);
        if (is_reroute(&n)) {
            ImVec2 c = to_screen(v, kly_v2(n.pos.x + 8, n.pos.y + 8));
            ImDrawList_AddCircleFilled(dl, c, 6 * v->zoom, ed_rgba(sel ? th->colors[ED_COL_ACCENT] : th->colors[ED_COL_TEXT_DIM]), 12);
            if (fabsf(mouse.x - c.x) < 8 && fabsf(mouse.y - c.y) < 8) {
                hit_node = n.id;
                hit_head = true;
            }
            continue;
        }
        float h = node_h(pins, np);
        ImVec2 a = to_screen(v, n.pos), b = to_screen(v, kly_v2(n.pos.x + NODE_W, n.pos.y + h));
        ImDrawList_AddRectFilled(dl, a, b, ed_rgba(th->colors[ED_COL_PANEL]), 6 * v->zoom, 0);
        ImVec2 hb = ed_v2(b.x, a.y + HEAD_H * v->zoom);
        ImDrawList_AddRectFilled(dl, a, hb, ed_rgba(n.known ? th->colors[ED_COL_PANEL_ALT] : th->colors[ED_COL_ERROR]), 6 * v->zoom,
                                 ImDrawFlags_RoundCornersTop);
        ImDrawList_AddRect(dl, a, b, ed_rgba(sel ? th->colors[ED_COL_ACCENT] : th->colors[ED_COL_BORDER]), 6 * v->zoom,
                           sel ? 2.0f : 1.0f, 0);
        if (v->debug) { /* live debug: active nodes glow, reported values show */
            if (kly_graph_debug_active(v->debug, n.id, 1)) {
                ImDrawList_AddRect(dl, ed_v2(a.x - 3, a.y - 3), ed_v2(b.x + 3, b.y + 3), ed_rgba(th->colors[ED_COL_SUCCESS]),
                                   8 * v->zoom, 3.0f, 0);
                char an[64];
                snprintf(an, sizeof an, "graph.active.%u", n.id);
                ed_kui_anchor_rect(an, a.x, a.y, b.x - a.x, b.y - a.y);
            }
            static const char *const vpins[] = { "value", "weight" };
            for (int k = 0; k < 2; k++) {
                KlyGraphValue gv;
                if (!kly_graph_debug_pin(v->debug, n.id, vpins[k], &gv)) continue;
                char txt[48];
                snprintf(txt, sizeof txt, "%s %.3f", vpins[k], gv.kind == KLY_GRAPH_VALUE_FLOAT ? (double)gv.f[0] : (double)gv.i);
                ImDrawList_AddText_Vec2(dl, ed_v2(a.x + 8, b.y + 2), ed_rgba(th->colors[ED_COL_SUCCESS]), txt, NULL);
            }
        }
        char title[160];
        const char *type_title = NULL;
        ed_graph_node_title(ed, v->cur, n.id, title, sizeof title, &type_title);
        ImVec2 tpos = ed_v2(a.x + 8, a.y + 4 * v->zoom);
        ImDrawList_AddText_Vec2(dl, tpos, ed_rgba(th->colors[ED_COL_TEXT]), title, NULL);
        if (type_title) { /* a named node: its kind after the name, dimmed */
            ImVec2 ts = igCalcTextSize(title, NULL, false, -1);
            ImDrawList_AddText_Vec2(dl, ed_v2(tpos.x + ts.x + 6, tpos.y), ed_rgba(th->colors[ED_COL_TEXT_DIM]), type_title, NULL);
        }
        char an[64];
        snprintf(an, sizeof an, "graph.node.%u", n.id);
        ed_kui_anchor_rect(an, a.x, a.y, b.x - a.x, hb.y - a.y);
        /* Live error badge. */
        if (v->hook) v->hook(ed, v->cur, n.id, dl, a, b, v->zoom, v->hook_user);
        uint32_t ne = kly_graph_diag_count(&v->diags, kly_graph_subgraph_id(v->cur), n.id, KLY_GRAPH_ERROR);
        if (ne) {
            ImVec2 bc = ed_v2(b.x - 4, a.y + 4);
            ImDrawList_AddCircleFilled(dl, bc, 8, ed_rgba(th->colors[ED_COL_ERROR]), 16);
            char cnt[8];
            snprintf(cnt, sizeof cnt, "%u", ne);
            ImDrawList_AddText_Vec2(dl, ed_v2(bc.x - 3, bc.y - 7), 0xffffffff, cnt, NULL);
            char ban[64];
            snprintf(ban, sizeof ban, "graph.badge.%u", n.id);
            ed_kui_anchor_rect(ban, bc.x - 8, bc.y - 8, 16, 16);
            if (fabsf(mouse.x - bc.x) < 9 && fabsf(mouse.y - bc.y) < 9) {
                kly_vec_foreach(KlyGraphDiag, d, &v->diags) if (d->node == n.id) {
                    snprintf(ed->tooltip, sizeof ed->tooltip, "%s", d->msg);
                    igSetTooltip("%s", d->msg);
                    break;
                }
            }
        }
        for (uint32_t p = 0; p < np; p++) {
            ImVec2 pp = pin_pos(v, &n, pins, np, p);
            ImU32 pc = ed_rgba(kly_graph_type_pin_color(gt, pins[p].type));
            ImDrawList_AddCircleFilled(dl, pp, 5 * v->zoom, pc, 12);
            bool in = pins[p].dir == KLY_GRAPH_PIN_IN;
            ImVec2 tp = in ? ed_v2(pp.x + 10, pp.y - 8) : ed_v2(pp.x - 10 - igCalcTextSize(pins[p].name, NULL, false, -1).x, pp.y - 8);
            ImDrawList_AddText_Vec2(dl, tp, ed_rgba(th->colors[ED_COL_TEXT_DIM]), pins[p].name, NULL);
            char pan[96];
            snprintf(pan, sizeof pan, "graph.pin.%u.%s", n.id, pins[p].name);
            ed_kui_anchor_rect(pan, pp.x - 6, pp.y - 6, 12, 12);
            if (fabsf(mouse.x - pp.x) < 8 && fabsf(mouse.y - pp.y) < 8) {
                hit_pin_node = n.id;
                hit_pin = pins[p].name;
                hit_dir = pins[p].dir;
            }
        }
        if (mouse.x >= a.x && mouse.x < b.x && mouse.y >= a.y && mouse.y < b.y) {
            hit_node = n.id;
            hit_head = mouse.y < hb.y;
        }
    }

    /* Link being dragged. */
    if (v->link_from) {
        ImVec2 a;
        if (find_pin(v, v->link_from, v->link_pin, &a)) bezier(dl, a, mouse, ed_rgba(th->colors[ED_COL_ACCENT]), v->zoom);
    }

    /* Minimap (bottom right). */
    if (kly_graph_node_count(v->cur)) {
        KlyVec2 mn = kly_v2(FLT_MAX, FLT_MAX), mx = kly_v2(-FLT_MAX, -FLT_MAX);
        for (uint32_t i = 0; i < kly_graph_node_count(v->cur); i++) {
            KlyGraphNode n = kly_graph_node_at(v->cur, i);
            mn = kly_v2(KLY_MIN(mn.x, n.pos.x), KLY_MIN(mn.y, n.pos.y));
            mx = kly_v2(KLY_MAX(mx.x, n.pos.x + NODE_W), KLY_MAX(mx.y, n.pos.y + 80));
        }
        float mw = 150, mh = 90;
        ImVec2 m0 = ed_v2(pos.x + avail.x - mw - 8, pos.y + avail.y - mh - 8);
        ImDrawList_AddRectFilled(dl, m0, ed_v2(m0.x + mw, m0.y + mh), ed_alpha(ed_rgba(th->colors[ED_COL_PANEL]), 0.85f), 4, 0);
        float sx = mw / KLY_MAX(mx.x - mn.x, 1.0f), sy = mh / KLY_MAX(mx.y - mn.y, 1.0f), s = KLY_MIN(sx, sy) * 0.9f;
        for (uint32_t i = 0; i < kly_graph_node_count(v->cur); i++) {
            KlyGraphNode n = kly_graph_node_at(v->cur, i);
            ImVec2 a = ed_v2(m0.x + 4 + (n.pos.x - mn.x) * s, m0.y + 4 + (n.pos.y - mn.y) * s);
            ImDrawList_AddRectFilled(dl, a, ed_v2(a.x + NODE_W * s, a.y + 40 * s), ed_rgba(th->colors[ED_COL_TEXT_DIM]), 1, 0);
        }
        KlyVec2 c0 = to_canvas(v, pos), c1 = to_canvas(v, ed_v2(pos.x + avail.x, pos.y + avail.y));
        ImVec2 r0 = ed_v2(m0.x + 4 + (c0.x - mn.x) * s, m0.y + 4 + (c0.y - mn.y) * s);
        ImVec2 r1 = ed_v2(m0.x + 4 + (c1.x - mn.x) * s, m0.y + 4 + (c1.y - mn.y) * s);
        ImDrawList_PushClipRect(dl, m0, ed_v2(m0.x + mw, m0.y + mh), true);
        ImDrawList_AddRect(dl, r0, r1, ed_rgba(th->colors[ED_COL_ACCENT]), 0, 1.5f, 0);
        ImDrawList_PopClipRect(dl);
        ed_kui_anchor_rect("graph.minimap", m0.x, m0.y, mw, mh);
    }
    ImDrawList_PopClipRect(dl);

    /* Mouse. */
    if (hovered && igIsMouseClicked_Bool(0, false)) {
        if (hit_pin && hit_dir == KLY_GRAPH_PIN_OUT) {
            v->link_from = hit_pin_node;
            snprintf(v->link_pin, sizeof v->link_pin, "%s", hit_pin);
        } else if (hit_node) {
            if (!io->KeyShift) kly_vec_clear(&v->sel);
            if (!selected(v, hit_node)) kly_vec_push(&v->sel, hit_node);
            ed->graph_sel_frame = ed->frame_index + 1; /* the Inspector shows its props */
            if (hit_head) {
                v->moving = true;
                kly_graph_begin(v->cur, "Move nodes");
            }
        } else {
            kly_vec_clear(&v->sel);
        }
    }
    if (v->moving) {
        if (igIsMouseDown_Nil(0)) {
            if (io->MouseDelta.x != 0 || io->MouseDelta.y != 0)
                kly_vec_foreach(KlyGraphId, s, &v->sel) {
                    KlyGraphNode n;
                    if (kly_graph_node(v->cur, *s, &n))
                        kly_graph_move_node(v->cur, *s, kly_v2(n.pos.x + io->MouseDelta.x / v->zoom, n.pos.y + io->MouseDelta.y / v->zoom));
                }
        } else {
            kly_graph_end(v->cur);
            v->moving = false;
        }
    }
    if (v->link_from && igIsMouseReleased_Nil(0)) {
        if (hit_pin && hit_dir == KLY_GRAPH_PIN_IN) {
            KlyGraphConnectResult r = kly_graph_connect(v->cur, v->link_from, v->link_pin, hit_pin_node, hit_pin, NULL);
            static const char *errs[] = { "", "", "no node", "no pin", "wrong direction", "incompatible types", "would make a cycle", "already connected" };
            if (r > KLY_GRAPH_CONNECTED_CONVERTED) ed_toast(ed, "Cannot connect: %s", errs[r]);
        }
        v->link_from = 0;
    }
    if (hovered && hit_node && !hit_pin && igIsMouseDoubleClicked_Nil(0) && instance_of(v->cur, hit_node)) {
        if (v->moving) { /* the first click of the double-click started a move */
            kly_graph_end(v->cur);
            v->moving = false;
        }
        kly_editor_graph_open_instance(ed, hit_node);
        return;
    }
    if (hovered && hover_link && igIsMouseDoubleClicked_Nil(0)) {
        /* Reroute: split the link through a reroute node. */
        KlyGraphLink l;
        if (kly_graph_link(v->cur, hover_link, &l)) {
            KlyVec2 at = to_canvas(v, mouse);
            kly_graph_begin(v->cur, "Add reroute");
            KlyGraphId r = kly_graph_add_node(v->cur, REROUTE, kly_v2(at.x - 8, at.y - 8));
            const char *fp = l.from_pin, *tp = l.to_pin;
            KlyGraphId from = l.from, to = l.to;
            char fpb[64], tpb[64];
            snprintf(fpb, sizeof fpb, "%s", fp);
            snprintf(tpb, sizeof tpb, "%s", tp);
            kly_graph_remove(v->cur, hover_link);
            kly_graph_connect(v->cur, from, fpb, r, "in", NULL);
            kly_graph_connect(v->cur, r, "out", to, tpb, NULL);
            kly_graph_end(v->cur);
        }
    }
    if (hovered && igIsMouseClicked_Bool(1, false) && hit_node && !hit_pin) {
        v->menu_node = hit_node; /* a node's context menu (on the selection it is in) */
        if (!selected(v, hit_node)) {
            kly_vec_clear(&v->sel);
            kly_vec_push(&v->sel, hit_node);
            ed->graph_sel_frame = ed->frame_index + 1;
        }
        igOpenPopup_Str("graph_node_menu", 0);
    } else if ((hovered && igIsMouseClicked_Bool(1, false)) ||
               (v->focused && !io->WantTextInput && igIsKeyPressed_Bool(ImGuiKey_Space, false))) {
        v->add_at = to_canvas(v, mouse);
        igOpenPopup_Str("graph_search", 0);
    }
    search_popup(ed, v);
    if (igBeginPopup("graph_node_menu", 0)) {
        KlyGraphId sid = instance_of(v->cur, v->menu_node);
        if (igMenuItem_Bool("Open subgraph", NULL, false, sid != 0)) {
            igEndPopup();
            kly_editor_graph_open_instance(ed, v->menu_node);
            return;
        }
        ed_kui_anchor("graph.menu.open");
        if (igMenuItem_Bool("Rename subgraph...", NULL, false, sid != 0)) kly_editor_graph_name_prompt(ed, sid);
        ed_kui_anchor("graph.menu.rename");
        char label[64];
        snprintf(label, sizeof label, "Collapse to subgraph (%u node%s)...", v->sel.len, v->sel.len == 1 ? "" : "s");
        if (igMenuItem_Bool(label, NULL, false, v->sel.len > 0)) kly_editor_graph_name_prompt(ed, 0);
        ed_kui_anchor("graph.menu.collapse");
        igEndPopup();
    }
    name_popup(ed, v);
    /* Keys (panel focused). */
    if (v->focused && !io->WantTextInput) {
        if (igIsKeyPressed_Bool(ImGuiKey_Delete, false) && v->sel.len) {
            kly_graph_begin(v->cur, "Delete");
            kly_vec_foreach(KlyGraphId, s, &v->sel) kly_graph_remove(v->cur, *s);
            kly_graph_end(v->cur);
            kly_vec_clear(&v->sel);
        }
        if (igIsKeyChordPressed_Nil(ImGuiMod_Ctrl | ImGuiKey_G) && v->sel.len) kly_editor_graph_name_prompt(ed, 0);
        if (igIsKeyChordPressed_Nil(ImGuiMod_Ctrl | ImGuiKey_C) && v->sel.len) {
            kly_sb_clear(&ed->clipboard);
            kly_graph_copy(v->cur, v->sel.data, v->sel.len, &ed->clipboard);
        }
        if (igIsKeyChordPressed_Nil(ImGuiMod_Ctrl | ImGuiKey_V) && ed->clipboard.len) {
            kly_vec_clear(&v->sel);
            kly_graph_paste(v->cur, kly_sb_str(&ed->clipboard), kly_v2(30, 30), &v->sel);
        }
    }
}

/* ---- unsaved changes and external edits (ed_files.c) ---- */

static uint64_t graph_hash(const KlyGraph *g) {
    KlyStrBuf t = { 0 };
    kly_graph_save(g, &t);
    uint64_t h = kly_hash_bytes(t.data ? t.data : "", t.len, 0x67726170ull) | 1u;
    kly_sb_free(&t);
    return h;
}

void ed_graph_view_mark_saved(KlyEditor *ed) {
    EdGraphView *v = ed->graph_view;
    if (v && v->g) v->saved_hash = graph_hash(v->g);
}

uint32_t ed_graph_view_unsaved(KlyEditor *ed, KlyStrBuf *names) {
    EdGraphView *v = ed->graph_view;
    if (!v || !v->g || !v->path[0] || graph_hash(v->g) == v->saved_hash) return 0;
    if (names) {
        if (names->len) kly_sb_append_char(names, '\n');
        kly_sb_append_c(names, ed_files_rel(ed, v->path));
    }
    return 1;
}

bool ed_graph_view_holds(KlyEditor *ed, const char *abs, bool *dirty) {
    EdGraphView *v = ed->graph_view;
    if (!v || !v->g || !v->path[0] || strcmp(v->path, abs) != 0) return false;
    if (dirty) *dirty = ed_graph_view_unsaved(ed, NULL) != 0;
    return true;
}

bool ed_graph_view_reload(KlyEditor *ed, const char *abs) {
    EdGraphView *v = ed->graph_view;
    if (!v || !v->g || strcmp(v->path, abs) != 0) return false;
    KlyStrBuf err = { 0 };
    KlyGraph *g = kly_graph_load_file(ed->graphs, abs, &err);
    kly_sb_free(&err);
    if (!g) return false;
    char type[sizeof v->type], path[sizeof v->path];
    snprintf(type, sizeof type, "%s", v->type);
    snprintf(path, sizeof path, "%s", v->path);
    KlyVec2 pan = v->pan;
    float zoom = v->zoom;
    ed_graph_view_set(ed, g, type, path);
    v->pan = pan;
    v->zoom = zoom;
    return true;
}

void ed_graph_view_mark_unsaved(KlyEditor *ed, const char *abs) {
    EdGraphView *v = ed->graph_view;
    if (v && v->g && strcmp(v->path, abs) == 0) v->saved_hash = 0;
}
