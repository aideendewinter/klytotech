/* Klytotech — editor extensions.
 *
 * An extension is a hot-reloadable shared library loaded into the editor
 * process. It exports:
 *
 *   KLY_EDITOR_EXT_DECLARE()                                   // ABI stamp
 *   KLY_EXPORT void kly_editor_ext_load(KlyEditorExtCtx *ctx);
 *   KLY_EXPORT void kly_editor_ext_unload(KlyEditorExtCtx *ctx);
 *
 * and reaches the editor only through ctx->api (a versioned function
 * table), so the library links nothing from the engine and the same binary
 * loads on every platform (Windows DLLs can't import from the host
 * executable). Headers are used for types only.
 *
 * Extension points (everything is tagged with the extension's id and
 * removed when it unloads, before a reloaded version's load runs):
 *   - panels and menu commands (undoable through push_undo; commands also
 *     get hotkeys and are callable from scripts by name);
 *   - custom inspectors for a component type, and widgets for one field;
 *   - asset types: file extension, importer, thumbnail colour, and a
 *     double-click editor;
 *   - viewport tools: a toolbar button plus a callback that sees viewport
 *     clicks as rays in the active zone's space;
 *   - graph types for the node graph framework (kly/graph.h), edited in the
 *     editor's Graph panel (pan / zoom, search-to-add, reroute, minimap,
 *     copy / paste, undo, live error badges).
 * Widgets come from the kui_ layer (ctx->api->kui), so extensions match the
 * editor's style.
 *
 * Hot reload: the editor copies the library before loading it, watches the
 * original, and on change calls unload, drops the extension's
 * registrations (and its undo history entries), then loads the new copy.
 * Safe mode (KlyEditorDesc.safe_mode) loads no extensions at all. */
#ifndef KLY_EDITOR_EXT_H
#define KLY_EDITOR_EXT_H

#include "base.h"
#include "editor_kui.h"
#include "editor_undo.h"
#include "graph.h"
#include "math.h"

KLY_EXTERN_C_BEGIN

#define KLY_EDITOR_EXT_API_VERSION 1u

typedef struct KlyEditorExtCtx KlyEditorExtCtx;

/* The kui_ widget layer as a table (same functions as kly/editor_kui.h). */
typedef struct KlyKuiApi {
    void (*text)(const char *fmt, ...);
    void (*text_dim)(const char *fmt, ...);
    void (*text_accent)(const char *fmt, ...);
    void (*heading)(const char *text);
    void (*separator)(void);
    void (*same_line)(void);
    void (*tooltip)(const char *text);
    bool (*button)(const char *label);
    bool (*button_primary)(const char *label);
    bool (*icon_button)(const char *icon, const char *tooltip, bool active);
    bool (*selectable)(const char *label, bool selected);
    bool (*checkbox)(const char *label, bool *v);
    bool (*props_begin)(const char *id);
    void (*props_end)(void);
    void (*prop_label)(const char *label, const char *tooltip);
    bool (*prop_bool)(const char *label, bool *v);
    bool (*prop_int)(const char *label, int64_t *v, int64_t min, int64_t max, const char *units);
    bool (*prop_float)(const char *label, double *v, double speed, double min, double max, const char *units);
    bool (*prop_vec)(const char *label, float *v, uint32_t count, float speed, float min, float max, const char *units);
    bool (*prop_color)(const char *label, float *rgba, bool alpha);
    bool (*prop_text)(const char *label, char *buf, size_t cap);
    bool (*prop_entity)(const char *label, uint64_t *entity, const KuiPickSource *src);
    bool (*component_header)(const char *name, const char *icon, KuiHeaderAction *action);
} KlyKuiApi;

typedef void (*KlyEditorPanelFn)(KlyEditorExtCtx *ctx, void *user);
typedef bool (*KlyEditorCommandFn)(KlyEditorExtCtx *ctx, void *user);
/* Draws a whole component; return true if it changed the value (the editor
 * records the change for undo). */
typedef bool (*KlyEditorInspectorFn)(KlyEditorExtCtx *ctx, uint64_t entity, void *component, void *user);
/* Draws one field (as a property row); return true if it changed. */
typedef bool (*KlyEditorFieldFn)(KlyEditorExtCtx *ctx, const char *label, void *value, void *user);

typedef struct KlyEditorAssetTypeDesc {
    const char *name;           /* "Quest" */
    const char *extension;      /* "kquest" (no dot) */
    uint32_t thumbnail_rgba;    /* tile colour in asset lists */
    const char *icon;           /* KUI_ICON_* */
    /* Imports a source file into cooked bytes (may be NULL). */
    bool (*import)(KlyEditorExtCtx *ctx, const char *path, KlyStrBuf *out, void *user);
    /* Double-click: opens the asset (in a panel, a graph, ...). */
    void (*open)(KlyEditorExtCtx *ctx, const char *path, void *user);
    void *user;
} KlyEditorAssetTypeDesc;

typedef struct KlyEditorViewportToolDesc {
    const char *name;
    const char *icon;
    /* A click (pressed) or drag (down) in the viewport while the tool is
     * active: a ray in the active zone's local space. */
    void (*on_input)(KlyEditorExtCtx *ctx, KlyVec3 origin, KlyVec3 dir, bool pressed, bool down, void *user);
    void *user;
} KlyEditorViewportToolDesc;

typedef struct KlyEditorApi {
    uint32_t size;
    uint32_t version;
    const KlyKuiApi *kui;
    /* registration */
    void (*register_panel)(KlyEditorExtCtx *ctx, const char *name, const char *icon, KlyEditorPanelFn fn, void *user);
    void (*register_command)(KlyEditorExtCtx *ctx, const char *name, const char *label, const char *menu,
                             int key, uint32_t mods, KlyEditorCommandFn fn, void *user);
    void (*register_inspector)(KlyEditorExtCtx *ctx, const char *component, KlyEditorInspectorFn fn, void *user);
    void (*register_field_widget)(KlyEditorExtCtx *ctx, const char *component, const char *field, KlyEditorFieldFn fn,
                                  void *user);
    void (*register_asset_type)(KlyEditorExtCtx *ctx, const KlyEditorAssetTypeDesc *desc);
    void (*register_viewport_tool)(KlyEditorExtCtx *ctx, const KlyEditorViewportToolDesc *desc);
    /* graphs (kly/graph.h through the table) */
    KlyTypeId (*register_type)(KlyEditorExtCtx *ctx, const KlyTypeDesc *desc); /* graph node props */
    KlyGraphType *(*register_graph_type)(KlyEditorExtCtx *ctx, const KlyGraphTypeDesc *desc);
    bool (*graph_add_pin_type)(KlyGraphType *t, const char *name, uint32_t rgba);
    bool (*graph_add_node)(KlyGraphType *t, const KlyGraphNodeTypeDesc *desc);
    bool (*graph_add_conversion)(KlyGraphType *t, const char *from, const char *to, const char *node_type);
    void (*graph_add_rule)(KlyGraphType *t, KlyGraphRuleFn fn, void *user);
    void (*graph_report)(KlyGraphDiagList *out, const KlyGraph *g, KlyGraphId node, KlyGraphSeverity sev, const char *msg);
    uint32_t (*graph_node_count)(const KlyGraph *g);
    KlyGraphNode (*graph_node_at)(const KlyGraph *g, uint32_t index);
    /* Opens a new graph of a type in the Graph panel. */
    bool (*open_graph)(KlyEditorExtCtx *ctx, const char *type);
    /* editing and feedback */
    void (*push_undo)(KlyEditorExtCtx *ctx, const KlyUndoCommandDesc *cmd);
    bool (*run_command)(KlyEditorExtCtx *ctx, const char *name);
    void (*toast)(KlyEditorExtCtx *ctx, const char *msg);
    void (*log)(KlyEditorExtCtx *ctx, int level, const char *msg);
    uint64_t (*selected_entity)(KlyEditorExtCtx *ctx);
} KlyEditorApi;

struct KlyEditorExtCtx {
    const KlyEditorApi *api;
    uint32_t ext_id;        /* stable across reloads; tags every registration */
    uint32_t generation;    /* 1 on first load, +1 per reload */
    const char *name;
    void *editor;           /* opaque */
    void *ext_user;         /* the extension's own state for one load */
};

typedef void (*KlyEditorExtEntryFn)(KlyEditorExtCtx *ctx);

#define KLY_EDITOR_EXT_DECLARE() KLY_EXPORT const uint32_t kly_editor_ext_api_version = KLY_EDITOR_EXT_API_VERSION;

/* ---- host side (the editor) ---- */

typedef struct KlyEditor KlyEditor;
typedef struct KlyEditorExtInfo {
    const char *name;
    const char *path;
    uint32_t ext_id, generation;
    bool loaded;
    const char *error;
} KlyEditorExtInfo;

/* Loads an extension library now. Returns its id or 0 (refused in safe mode). */
uint32_t kly_editor_ext_load_library(KlyEditor *ed, const char *path);
bool kly_editor_ext_unload_library(KlyEditor *ed, uint32_t ext_id);
/* Checks watched libraries for changes and reloads them (also done every
 * frame); returns the number reloaded. */
uint32_t kly_editor_ext_poll(KlyEditor *ed);
uint32_t kly_editor_ext_count(const KlyEditor *ed);
KlyEditorExtInfo kly_editor_ext_info(const KlyEditor *ed, uint32_t i);
/* Turns an extension off (unloads it; it stays listed, isn't watched, and
 * isn't loaded at the next start: kept by name in editor.kdl) or on again
 * (loads it now). False for an unknown id, in safe mode, or when loading
 * fails (its error is in kly_editor_ext_info). */
bool kly_editor_ext_set_enabled(KlyEditor *ed, uint32_t ext_id, bool enabled);
bool kly_editor_ext_enabled(const KlyEditor *ed, uint32_t ext_id);
/* Unloads an enabled extension and loads it again now, from its library
 * as it is on disk (a new generation). False when it fails to load. */
bool kly_editor_ext_reload(KlyEditor *ed, uint32_t ext_id);
/* The loaded extension that registered a reflected type (register_type),
 * or 0. An unloaded extension's types stay registered, without hooks. */
uint32_t kly_editor_ext_type_owner(const KlyEditor *ed, KlyTypeId type);
/* The editor's graph registry (graph types from the engine and extensions). */
KlyGraphRegistry *kly_editor_graphs(const KlyEditor *ed);
/* The graph open in the Graph panel (the root graph), or NULL. */
KlyGraph *kly_editor_open_graph(const KlyEditor *ed);
bool kly_editor_new_graph(KlyEditor *ed, const char *type);
/* Subgraphs in the Graph panel: one is opened on its own by double-clicking
 * an instance of it (or "Open subgraph" in an instance's context menu) and
 * edited there with its own undo stack; the breadcrumb above the canvas
 * goes back. This opens one by id (0 = back to the root graph); false when
 * the open graph has no such subgraph. */
bool kly_editor_graph_open_subgraph(KlyEditor *ed, KlyGraphId subgraph);
/* Opens the subgraph an instance node of the shown graph instantiates (what
 * double-clicking it does), remembering the instance: node previews show
 * the subgraph with the inputs that instance passes. False when the node
 * isn't an instance. */
bool kly_editor_graph_open_instance(KlyEditor *ed, KlyGraphId node);
/* The instances the shown subgraph was opened through, from the root graph
 * down (kly_shader_graph_preview_generate_in); 0 for the root, or a
 * subgraph opened by id. */
uint32_t kly_editor_graph_instance_path(const KlyEditor *ed, const KlyGraphId **path);
/* The graph the panel shows: the root, or the subgraph opened on its own. */
KlyGraph *kly_editor_graph_shown(const KlyEditor *ed);
/* The Graph panel's node selection (of the shown graph). */
void kly_editor_graph_select(KlyEditor *ed, const KlyGraphId *nodes, uint32_t count);
uint32_t kly_editor_graph_selection(const KlyEditor *ed, const KlyGraphId **nodes);
/* Collapse to subgraph (the node context menu, Ctrl+G, after the name
 * prompt): the selected nodes of the shown graph move into a new subgraph
 * (`name`, NULL = the first free "subgraph_N"; 0 when another subgraph
 * has the name) with an instance in their place wired the same way
 * (kly_graph_collapse), which becomes the selection. One undo step. Returns
 * the subgraph id, 0 when nothing was selected. */
KlyGraphId kly_editor_graph_collapse(KlyEditor *ed, const char *name);
/* Renames one of the open graph's subgraphs (undoable on the root graph).
 * False for an empty name or one another subgraph has. */
bool kly_editor_graph_rename_subgraph(KlyEditor *ed, KlyGraphId subgraph, const char *name);
/* The panel's name prompt: subgraph 0 asks the name for Collapse to
 * subgraph (the menu item and Ctrl+G open it, filled with the first free
 * "subgraph_N"), else for renaming that subgraph (the breadcrumb's rename
 * button, "Rename subgraph..." on an instance). Anchors
 * graph.subgraph.name / .ok / .cancel. */
void kly_editor_graph_name_prompt(KlyEditor *ed, KlyGraphId subgraph);
bool kly_editor_graph_name_prompt_open(const KlyEditor *ed);
/* Adds an instance of one of the open graph's subgraphs to the shown graph
 * (the add-node search lists them as "<name> (subgraph)"). */
KlyGraphId kly_editor_graph_add_instance(KlyEditor *ed, KlyGraphId subgraph, KlyVec2 pos);
/* Opens an asset file through its registered asset type (double-click). */
bool kly_editor_open_asset(KlyEditor *ed, const char *path);

KLY_EXTERN_C_END

#endif
