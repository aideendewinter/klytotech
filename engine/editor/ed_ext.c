/* Klytotech editor — extension host (kly/editor_ext.h).
 *
 * Libraries are copied into <config>/ext-cache before loading, so the
 * original can be rebuilt while the editor runs; a changed original
 * (mtime) is reloaded at the next frame: unload, drop every registration
 * tagged with the extension (panels, commands, inspectors, field widgets,
 * asset types, viewport tools, graph types, undo entries), then load the
 * new copy under the same id. Panels and commands it replaced come back;
 * reflected types it registered stay (data may use them) but are orphaned:
 * re-registered without the hooks that point into the library. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/editor_ext.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/module.h"

#include <stdarg.h>
#include <stdio.h>

typedef struct Ext {
    uint32_t id;
    char name[64];
    char path[512];
    char error[256];
    KlyDynLib *lib;
    uint64_t mtime;
    KlyEditorExtCtx ctx;
    KlyEditorExtEntryFn unload;
    KlyEditorExtEntryFn static_load; /* in-process extension (no library) */
    KlyVec(KlyTypeId) types;         /* registered through register_type */
    bool loaded;
    bool disabled;                   /* turned off in the Extensions panel: not loaded, not watched */
} Ext;

typedef struct InspectorReg {
    uint32_t owner;
    char component[64], field[64]; /* field "" = whole component */
    KlyEditorInspectorFn whole;
    KlyEditorFieldFn one;
    void *user;
    Ext *ext;
} InspectorReg;

typedef struct AssetReg {
    uint32_t owner;
    KlyEditorAssetTypeDesc d;
    char name[64], ext_name[32];
    Ext *ext;
} AssetReg;

typedef struct ToolReg {
    uint32_t owner;
    KlyEditorViewportToolDesc d;
    char name[64], icon[8];
    Ext *ext;
} ToolReg;

typedef struct CmdThunk {
    Ext *ext;
    KlyEditorCommandFn fn;
    KlyEditorPanelFn panel;
    void *user;
} CmdThunk;

struct EdExtHost {
    KlyEditor *ed;
    KlyVec(Ext *) exts;
    KlyVec(InspectorReg) inspectors;
    KlyVec(AssetReg) assets;
    KlyVec(ToolReg) tools;
    KlyVec(CmdThunk *) thunks;
    uint32_t next_id;
    int active_tool;          /* index into tools, -1 = none */
    uint64_t poll_frame;
};

static KlyEditor *ed_of(KlyEditorExtCtx *ctx) { return ctx->editor; }
static Ext *ext_of(KlyEditorExtCtx *ctx) {
    EdExtHost *h = ed_of(ctx)->ext;
    kly_vec_foreach(Ext *, e, &h->exts) if (&(*e)->ctx == ctx) return *e;
    return NULL;
}

/* ---- kui table ---- */

static void k_text(const char *fmt, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    kui_text("%s", b);
}
static void k_text_dim(const char *fmt, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    kui_text_dim("%s", b);
}
static void k_text_accent(const char *fmt, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    kui_text_accent("%s", b);
}

static const KlyKuiApi g_kui = {
    k_text, k_text_dim, k_text_accent, kui_heading, kui_separator, kui_same_line, kui_tooltip,
    kui_button, kui_button_primary, kui_icon_button, kui_selectable, kui_checkbox,
    kui_props_begin, kui_props_end, kui_prop_label, kui_prop_bool, kui_prop_int, kui_prop_float,
    kui_prop_vec, kui_prop_color, kui_prop_text, kui_prop_entity, kui_component_header,
};

/* ---- api ---- */

static void panel_thunk(KlyEditor *ed, void *user) {
    (void)ed;
    CmdThunk *t = user;
    t->panel(&t->ext->ctx, t->user);
}
static bool cmd_thunk(KlyEditor *ed, void *user) {
    (void)ed;
    CmdThunk *t = user;
    return t->fn(&t->ext->ctx, t->user);
}

static CmdThunk *thunk(EdExtHost *h, Ext *e, void *user) {
    CmdThunk *t = KLY_NEW(CmdThunk);
    t->ext = e;
    t->user = user;
    kly_vec_push(&h->thunks, t);
    return t;
}

static void a_register_panel(KlyEditorExtCtx *ctx, const char *name, const char *icon, KlyEditorPanelFn fn, void *user) {
    KlyEditor *ed = ed_of(ctx);
    CmdThunk *t = thunk(ed->ext, ext_of(ctx), user);
    t->panel = fn;
    ed_register_panel(ed, name, icon, panel_thunk, t, ctx->ext_id);
}

int ed_imgui_key(int kly_key);
static void a_register_command(KlyEditorExtCtx *ctx, const char *name, const char *label, const char *menu, int key,
                               uint32_t mods, KlyEditorCommandFn fn, void *user) {
    KlyEditor *ed = ed_of(ctx);
    CmdThunk *t = thunk(ed->ext, ext_of(ctx), user);
    t->fn = fn;
    EdCommand c = { 0 };
    snprintf(c.name, sizeof c.name, "%s", name);
    snprintf(c.label, sizeof c.label, "%s", label ? label : name);
    snprintf(c.menu, sizeof c.menu, "%s", menu ? menu : "Tools");
    c.fn = cmd_thunk;
    c.user = t;
    c.owner = ctx->ext_id;
    c.key = key ? ed_imgui_key(key) : 0;
    c.mods = (mods & KLY_MOD_CTRL ? ImGuiMod_Ctrl : 0) | (mods & KLY_MOD_SHIFT ? ImGuiMod_Shift : 0) |
             (mods & KLY_MOD_ALT ? ImGuiMod_Alt : 0);
    ed_register_command(ed, &c);
}

static void a_register_inspector(KlyEditorExtCtx *ctx, const char *component, KlyEditorInspectorFn fn, void *user) {
    EdExtHost *h = ed_of(ctx)->ext;
    InspectorReg r = { .owner = ctx->ext_id, .whole = fn, .user = user, .ext = ext_of(ctx) };
    snprintf(r.component, sizeof r.component, "%s", component);
    kly_vec_push(&h->inspectors, r);
}

static void a_register_field(KlyEditorExtCtx *ctx, const char *component, const char *field, KlyEditorFieldFn fn, void *user) {
    EdExtHost *h = ed_of(ctx)->ext;
    InspectorReg r = { .owner = ctx->ext_id, .one = fn, .user = user, .ext = ext_of(ctx) };
    snprintf(r.component, sizeof r.component, "%s", component);
    snprintf(r.field, sizeof r.field, "%s", field);
    kly_vec_push(&h->inspectors, r);
}

static void a_register_asset(KlyEditorExtCtx *ctx, const KlyEditorAssetTypeDesc *d) {
    EdExtHost *h = ed_of(ctx)->ext;
    AssetReg r = { .owner = ctx->ext_id, .d = *d, .ext = ext_of(ctx) };
    snprintf(r.name, sizeof r.name, "%s", d->name ? d->name : "");
    snprintf(r.ext_name, sizeof r.ext_name, "%s", d->extension ? d->extension : "");
    r.d.name = r.name;
    r.d.extension = r.ext_name;
    kly_vec_push(&h->assets, r);
    kly_vec_last(&h->assets).d.name = kly_vec_last(&h->assets).name;
    kly_vec_last(&h->assets).d.extension = kly_vec_last(&h->assets).ext_name;
}

static void a_register_tool(KlyEditorExtCtx *ctx, const KlyEditorViewportToolDesc *d) {
    EdExtHost *h = ed_of(ctx)->ext;
    ToolReg r = { .owner = ctx->ext_id, .d = *d, .ext = ext_of(ctx) };
    snprintf(r.name, sizeof r.name, "%s", d->name ? d->name : "Tool");
    snprintf(r.icon, sizeof r.icon, "%s", d->icon ? d->icon : KUI_ICON_HAND);
    kly_vec_push(&h->tools, r);
}

static KlyTypeId a_register_type(KlyEditorExtCtx *ctx, const KlyTypeDesc *desc) {
    KlyTypeId id = kly_types_register(ed_of(ctx)->graph_types, desc);
    Ext *e = ext_of(ctx);
    if (!id || !e) return id;
    kly_vec_foreach(KlyTypeId, t, &e->types) if (*t == id) return id;
    kly_vec_push(&e->types, id);
    return id;
}

/* Keeps the types (graphs and values may still use them) without the
 * hooks that point into the library about to close. */
static void orphan_types(EdExtHost *h, Ext *e) {
    KlyTypeRegistry *reg = h->ed->graph_types;
    kly_vec_foreach(KlyTypeId, t, &e->types) {
        const KlyTypeDesc *d = kly_types_get(reg, *t);
        if (!d) continue;
        KlyTypeDesc copy = *d;
        copy.hooks = (KlyTypeHooks){ 0 };
        kly_types_register(reg, &copy);
    }
    kly_vec_free(&e->types);
}

uint32_t kly_editor_ext_type_owner(const KlyEditor *ed, KlyTypeId type) {
    if (!ed->ext || !type) return 0;
    kly_vec_foreach(Ext *, e, &ed->ext->exts) {
        if (!(*e)->loaded) continue;
        kly_vec_foreach(KlyTypeId, t, &(*e)->types) if (*t == type) return (*e)->id;
    }
    return 0;
}

static KlyGraphType *a_register_graph_type(KlyEditorExtCtx *ctx, const KlyGraphTypeDesc *desc) {
    KlyGraphTypeDesc d = *desc;
    d.module = ctx->ext_id;
    return kly_graph_type_register(ed_of(ctx)->graphs, &d);
}

static void a_graph_report(KlyGraphDiagList *out, const KlyGraph *g, KlyGraphId node, KlyGraphSeverity sev, const char *msg) {
    kly_graph_report(out, g, node, sev, "%s", msg);
}

static bool a_open_graph(KlyEditorExtCtx *ctx, const char *type) { return kly_editor_new_graph(ed_of(ctx), type); }

static void a_push_undo(KlyEditorExtCtx *ctx, const KlyUndoCommandDesc *cmd) {
    KlyUndoCommandDesc c = *cmd;
    c.owner = ctx->ext_id;
    if (ed_of(ctx)->undo) kly_undo_push(ed_of(ctx)->undo, &c);
    else if (c.free) c.free(c.data);
}
static bool a_run_command(KlyEditorExtCtx *ctx, const char *name) { return kly_editor_run_command(ed_of(ctx), name); }
static void a_toast(KlyEditorExtCtx *ctx, const char *msg) { ed_toast(ed_of(ctx), "%s", msg); }
static void a_log(KlyEditorExtCtx *ctx, int level, const char *msg) {
    char b[300];
    snprintf(b, sizeof b, "[%s] %s", ctx->name, msg);
    ed_console_add(ed_of(ctx), level, b);
}
static uint64_t a_selected(KlyEditorExtCtx *ctx) { return ed_of(ctx)->selected; }

static const KlyEditorApi g_api = {
    .size = sizeof(KlyEditorApi),
    .version = KLY_EDITOR_EXT_API_VERSION,
    .kui = &g_kui,
    .register_panel = a_register_panel,
    .register_command = a_register_command,
    .register_inspector = a_register_inspector,
    .register_field_widget = a_register_field,
    .register_asset_type = a_register_asset,
    .register_viewport_tool = a_register_tool,
    .register_type = a_register_type,
    .register_graph_type = a_register_graph_type,
    .graph_add_pin_type = kly_graph_type_add_pin_type,
    .graph_add_node = kly_graph_type_add_node,
    .graph_add_conversion = kly_graph_type_add_conversion,
    .graph_add_rule = kly_graph_type_add_rule,
    .graph_report = a_graph_report,
    .graph_node_count = kly_graph_node_count,
    .graph_node_at = kly_graph_node_at,
    .open_graph = a_open_graph,
    .push_undo = a_push_undo,
    .run_command = a_run_command,
    .toast = a_toast,
    .log = a_log,
    .selected_entity = a_selected,
};

/* ---- loading ---- */

EdExtHost *ed_ext_create(KlyEditor *ed) {
    EdExtHost *h = KLY_NEW(EdExtHost);
    h->ed = ed;
    h->next_id = 1000; /* clear of game-module and engine tags */
    h->active_tool = -1;
    ed->ext = h;
    if (ed->desc.safe_mode) {
        ed_console_add(ed, KLY_LOG_INFO, "Safe mode: extensions disabled");
        return h;
    }
    /* Every library in the extension directories. */
    kly_vec_foreach(char *, dir, &ed->ext_dirs) {
        KlyPathList list = { 0 };
        if (!kly_fs_list(*dir, &list)) continue;
        kly_vec_foreach(char *, n, &list) {
            if (!kly_str_eq_c(kly_path_extension(kly_str(*n)), kly_module_lib_extension() + 1)) continue;
            KlyStrBuf p = { 0 };
            kly_path_join(&p, *dir, *n);
            kly_editor_ext_load_library(ed, kly_sb_cstr(&p));
            kly_sb_free(&p);
        }
        kly_fs_list_free(&list);
    }
    return h;
}

static void drop_registrations(EdExtHost *h, uint32_t id) {
    KlyEditor *ed = h->ed;
    ed_remove_owner(ed, id);
    for (uint32_t i = 0; i < h->inspectors.len;)
        if (h->inspectors.data[i].owner == id) kly_vec_remove_at(&h->inspectors, i);
        else i++;
    for (uint32_t i = 0; i < h->assets.len;)
        if (h->assets.data[i].owner == id) kly_vec_remove_at(&h->assets, i);
        else i++;
    for (uint32_t i = 0; i < h->tools.len;)
        if (h->tools.data[i].owner == id) kly_vec_remove_at(&h->tools, i);
        else i++;
    h->active_tool = -1;
    for (uint32_t i = 0; i < h->thunks.len;) {
        CmdThunk *t = h->thunks.data[i];
        if (t->ext && t->ext->id == id) {
            kly_free(t);
            kly_vec_remove_at(&h->thunks, i);
        } else {
            i++;
        }
    }
    /* Graphs of its types can't outlive the code that defines them. */
    if (ed->graph_view) {
        void ed_graph_view_drop_owner(KlyEditor *ed, uint32_t owner);
        ed_graph_view_drop_owner(ed, id);
    }
    kly_graph_registry_remove_module(ed->graphs, id);
    if (ed->undo) kly_undo_remove_owner(ed->undo, id);
}

static void unload_ext(EdExtHost *h, Ext *e) {
    if (!e->loaded) return;
    if (e->unload) e->unload(&e->ctx);
    drop_registrations(h, e->id);
    orphan_types(h, e);
    if (e->lib) kly_module_lib_close(e->lib);
    e->lib = NULL;
    e->loaded = false;
}

static void run_load(EdExtHost *h, Ext *e, KlyEditorExtEntryFn load) {
    e->ctx.generation++;
    e->ctx.ext_user = NULL;
    e->mtime = e->path[0] ? kly_fs_mtime(e->path) : 0;
    e->loaded = true;
    e->error[0] = 0;
    KlyEditor *prev = ed_current;
    ed_current = h->ed;
    load(&e->ctx);
    ed_current = prev;
}

static bool load_copy(EdExtHost *h, Ext *e) {
    KlyEditor *ed = h->ed;
    if (e->static_load) {
        run_load(h, e, e->static_load);
        return true;
    }
    size_t n;
    char *bytes = kly_fs_read(e->path, &n);
    if (!bytes) {
        snprintf(e->error, sizeof e->error, "cannot read %s", e->path);
        return false;
    }
    char copy[700];
    snprintf(copy, sizeof copy, "%s/ext-cache", ed->config_dir);
    kly_fs_mkdirs(copy);
    snprintf(copy, sizeof copy, "%s/ext-cache/%s.%u.%u%s", ed->config_dir, e->name, e->id, e->ctx.generation + 1,
             kly_module_lib_extension());
    bool ok = kly_fs_write(copy, bytes, n);
    kly_free(bytes);
    if (!ok) {
        snprintf(e->error, sizeof e->error, "cannot write %s", copy);
        return false;
    }
    KlyStrBuf err = { 0 };
    e->lib = kly_module_lib_open(copy, &err);
    if (!e->lib) {
        snprintf(e->error, sizeof e->error, "%s", kly_sb_cstr(&err));
        kly_sb_free(&err);
        return false;
    }
    kly_sb_free(&err);
    const uint32_t *ver = kly_module_lib_symbol(e->lib, "kly_editor_ext_api_version");
    KlyEditorExtEntryFn load = (KlyEditorExtEntryFn)kly_module_lib_symbol(e->lib, "kly_editor_ext_load");
    e->unload = (KlyEditorExtEntryFn)kly_module_lib_symbol(e->lib, "kly_editor_ext_unload");
    if (!ver || *ver != KLY_EDITOR_EXT_API_VERSION || !load) {
        snprintf(e->error, sizeof e->error, "not an editor extension (or ABI %u, editor %u)", ver ? *ver : 0,
                 KLY_EDITOR_EXT_API_VERSION);
        kly_module_lib_close(e->lib);
        e->lib = NULL;
        return false;
    }
    run_load(h, e, load);
    return true;
}

static bool ext_is_disabled(const KlyEditor *ed, const char *name) {
    kly_vec_foreach(char *, n, &ed->ext_disabled)
        if (!strcmp(*n, name)) return true;
    return false;
}

static Ext *ext_by_id(EdExtHost *h, uint32_t id) {
    kly_vec_foreach(Ext *, ep, &h->exts)
        if ((*ep)->id == id) return *ep;
    return NULL;
}

bool kly_editor_ext_set_enabled(KlyEditor *ed, uint32_t id, bool enabled) {
    EdExtHost *h = ed->ext;
    Ext *e = h && !ed->desc.safe_mode ? ext_by_id(h, id) : NULL;
    if (!e) return false;
    /* remembered by name, so it stays off across restarts */
    for (uint32_t i = 0; i < ed->ext_disabled.len; i++)
        if (!strcmp(ed->ext_disabled.data[i], e->name)) {
            kly_free(ed->ext_disabled.data[i]);
            kly_vec_remove_at(&ed->ext_disabled, i);
            break;
        }
    if (!enabled) kly_vec_push(&ed->ext_disabled, kly_strdup(e->name));
    ed_recents_save(ed);
    if (enabled == !e->disabled && (e->loaded || !enabled)) return true;
    e->disabled = !enabled;
    if (!enabled) {
        unload_ext(h, e);
        e->error[0] = 0;
        ed_toast(ed, "Extension %s turned off", e->name);
        return true;
    }
    if (!load_copy(h, e)) {
        kly_log_warn("editor: extension %s: %s", e->name, e->error);
        return false;
    }
    ed_toast(ed, "Extension %s loaded", e->name);
    return true;
}

bool kly_editor_ext_enabled(const KlyEditor *ed, uint32_t id) {
    Ext *e = ed->ext ? ext_by_id(ed->ext, id) : NULL;
    return e && !e->disabled;
}

bool kly_editor_ext_reload(KlyEditor *ed, uint32_t id) {
    EdExtHost *h = ed->ext;
    Ext *e = h && !ed->desc.safe_mode ? ext_by_id(h, id) : NULL;
    if (!e || e->disabled) return false;
    unload_ext(h, e);
    if (!load_copy(h, e)) {
        e->mtime = e->path[0] ? kly_fs_mtime(e->path) : 0; /* don't retry until it changes */
        kly_log_warn("editor: extension %s failed to reload: %s", e->name, e->error);
        return false;
    }
    ed_toast(ed, "Extension %s reloaded (generation %u)", e->name, e->ctx.generation);
    return true;
}

uint32_t kly_editor_ext_load_library(KlyEditor *ed, const char *path) {
    EdExtHost *h = ed->ext;
    if (!h || ed->desc.safe_mode) return 0;
    Ext *e = KLY_NEW(Ext);
    e->id = h->next_id++;
    snprintf(e->path, sizeof e->path, "%s", path);
    KlyStr stem = kly_path_stem(kly_str(path));
    snprintf(e->name, sizeof e->name, "%.*s", KLY_STR_ARG(stem));
    e->ctx = (KlyEditorExtCtx){ .api = &g_api, .ext_id = e->id, .name = e->name, .editor = ed };
    kly_vec_push(&h->exts, e);
    if (ext_is_disabled(ed, e->name)) {
        e->disabled = true; /* listed, not loaded: the panel turns it on */
        e->mtime = kly_fs_mtime(e->path);
        return e->id;
    }
    if (!load_copy(h, e)) {
        kly_log_warn("editor: extension %s: %s", path, e->error);
        return 0;
    }
    ed_toast(ed, "Extension %s loaded", e->name);
    return e->id;
}

uint32_t ed_ext_load_static(KlyEditor *ed, const char *name, KlyEditorExtEntryFn load, KlyEditorExtEntryFn unload) {
    EdExtHost *h = ed->ext;
    if (!h || ed->desc.safe_mode || !load) return 0;
    Ext *e = KLY_NEW(Ext);
    e->id = h->next_id++;
    snprintf(e->name, sizeof e->name, "%s", name);
    e->static_load = load;
    e->unload = unload;
    e->ctx = (KlyEditorExtCtx){ .api = &g_api, .ext_id = e->id, .name = e->name, .editor = ed };
    kly_vec_push(&h->exts, e);
    if (ext_is_disabled(ed, e->name)) e->disabled = true; /* turned off: listed only */
    else load_copy(h, e);
    return e->id;
}

bool kly_editor_ext_unload_library(KlyEditor *ed, uint32_t id) {
    EdExtHost *h = ed->ext;
    if (!h) return false;
    for (uint32_t i = 0; i < h->exts.len; i++) {
        Ext *e = h->exts.data[i];
        if (e->id != id) continue;
        unload_ext(h, e);
        kly_vec_free(&e->types);
        kly_free(e);
        kly_vec_remove_at(&h->exts, i);
        return true;
    }
    return false;
}

uint32_t kly_editor_ext_poll(KlyEditor *ed) {
    EdExtHost *h = ed->ext;
    if (!h) return 0;
    uint32_t n = 0;
    kly_vec_foreach(Ext *, ep, &h->exts) {
        Ext *e = *ep;
        if (e->static_load || e->disabled) continue;
        uint64_t m = kly_fs_mtime(e->path);
        if (!m || m == e->mtime) continue;
        unload_ext(h, e);
        if (load_copy(h, e)) {
            n++;
            ed_toast(ed, "Extension %s reloaded (generation %u)", e->name, e->ctx.generation);
        } else {
            e->mtime = m; /* don't retry until it changes again */
            kly_log_warn("editor: extension %s failed to reload: %s", e->name, e->error);
        }
    }
    return n;
}

void ed_ext_update(KlyEditor *ed) {
    EdExtHost *h = ed->ext;
    if (!h || !h->exts.len) return;
    /* mtime polling a few times a second */
    if (ed->frame_index - h->poll_frame >= 20) {
        h->poll_frame = ed->frame_index;
        kly_editor_ext_poll(ed);
    }
}

void ed_ext_destroy(EdExtHost *h) {
    if (!h) return;
    while (h->exts.len) kly_editor_ext_unload_library(h->ed, h->exts.data[0]->id);
    kly_vec_free(&h->exts);
    kly_vec_foreach(CmdThunk *, t, &h->thunks) kly_free(*t);
    kly_vec_free(&h->thunks);
    kly_vec_free(&h->inspectors);
    kly_vec_free(&h->assets);
    kly_vec_free(&h->tools);
    kly_free(h);
}

uint32_t kly_editor_ext_count(const KlyEditor *ed) { return ed->ext ? ed->ext->exts.len : 0; }
KlyEditorExtInfo kly_editor_ext_info(const KlyEditor *ed, uint32_t i) {
    KlyEditorExtInfo r = { 0 };
    if (!ed->ext || i >= ed->ext->exts.len) return r;
    Ext *e = ed->ext->exts.data[i];
    r = (KlyEditorExtInfo){ e->name, e->path, e->id, e->ctx.generation, e->loaded, e->error };
    return r;
}

KlyGraphRegistry *kly_editor_graphs(const KlyEditor *ed) { return ed->graphs; }

/* ---- hooks used by the panels ---- */

bool ed_ext_draw_inspector(KlyEditor *ed, const char *type_name, KlyEntity e, void *data) {
    EdExtHost *h = ed->ext;
    if (!h) return false;
    kly_vec_foreach(InspectorReg, r, &h->inspectors) {
        if (r->whole && !r->field[0] && strcmp(r->component, type_name) == 0) {
            r->whole(&r->ext->ctx, e, data, r->user);
            return true;
        }
    }
    return false;
}

bool ed_ext_draw_field(KlyEditor *ed, const char *type_name, const char *field, void *value, bool *changed) {
    EdExtHost *h = ed->ext;
    if (!h) return false;
    kly_vec_foreach(InspectorReg, r, &h->inspectors) {
        if (r->one && strcmp(r->component, type_name) == 0 && strcmp(r->field, field) == 0) {
            *changed = r->one(&r->ext->ctx, field, value, r->user);
            return true;
        }
    }
    return false;
}

void ed_ext_viewport_tools(KlyEditor *ed) {
    EdExtHost *h = ed->ext;
    if (!h) return;
    for (uint32_t i = 0; i < h->tools.len; i++) {
        igSameLine(0, 4);
        ToolReg *t = &h->tools.data[i];
        if (kui_icon_button(t->icon, t->name, h->active_tool == (int)i)) h->active_tool = h->active_tool == (int)i ? -1 : (int)i;
    }
}

bool ed_ext_viewport_input(KlyEditor *ed, KlyVec3 origin, KlyVec3 dir, bool pressed, bool down) {
    EdExtHost *h = ed->ext;
    if (!h || h->active_tool < 0 || (uint32_t)h->active_tool >= h->tools.len) return false;
    ToolReg *t = &h->tools.data[h->active_tool];
    if ((pressed || down) && t->d.on_input) t->d.on_input(&t->ext->ctx, origin, dir, pressed, down, t->d.user);
    return true;
}

bool ed_ext_asset_type(KlyEditor *ed, const char *path, uint32_t *rgba, const char **icon, const char **name) {
    EdExtHost *h = ed->ext;
    if (!h) return false;
    KlyStr x = kly_path_extension(kly_str(path));
    kly_vec_foreach(AssetReg, a, &h->assets) {
        if (!kly_str_eq_c(x, a->ext_name)) continue;
        if (rgba) *rgba = a->d.thumbnail_rgba;
        if (icon) *icon = a->d.icon;
        if (name) *name = a->name;
        return true;
    }
    return false;
}

bool kly_editor_open_asset(KlyEditor *ed, const char *path) {
    EdExtHost *h = ed->ext;
    if (!h) return false;
    KlyStr x = kly_path_extension(kly_str(path));
    kly_vec_foreach(AssetReg, a, &h->assets) {
        if (kly_str_eq_c(x, a->ext_name) && a->d.open) {
            a->d.open(&a->ext->ctx, path, a->d.user);
            return true;
        }
    }
    return false;
}

void ed_extensions_panel(KlyEditor *ed, void *user) {
    (void)user;
    EdExtHost *h = ed->ext;
    if (ed->desc.safe_mode) {
        kui_text_accent(KUI_ICON_PLUG " Safe mode: every extension is disabled.");
        return;
    }
    if (!h || !h->exts.len) kui_text_dim("No extensions loaded.");
    uint32_t act_id = 0;
    int act = 0; /* 1 toggle, 2 reload: after the loop (they change the list's registrations) */
    bool want_on = false;
    for (uint32_t i = 0; h && i < h->exts.len; i++) {
        Ext *e = h->exts.data[i];
        igPushID_Int((int)e->id);
        bool on = !e->disabled;
        char an[96];
        if (kui_checkbox("##on", &on)) {
            act = 1;
            act_id = e->id;
            want_on = on;
        }
        snprintf(an, sizeof an, "ext.%s.enabled", e->name);
        ed_kui_anchor(an);
        kui_tooltip(on ? "Turn this extension off: it unloads, and stays off until turned on again"
                       : "Turn this extension on: it loads now");
        igSameLine(0, 6);
        if (e->disabled) kui_text_dim(KUI_ICON_PLUG " %s  (off)", e->name);
        else if (e->loaded) kui_text(KUI_ICON_PLUG " %s  (generation %u)", e->name, e->ctx.generation);
        else kui_text_error(KUI_ICON_ERROR " %s: %s", e->name, e->error);
        ed_kui_anchor(e->name);
        igSameLine(0, 10);
        igBeginDisabled(e->disabled);
        if (igSmallButton(KUI_ICON_REDO " Reload")) {
            act = 2;
            act_id = e->id;
        }
        igEndDisabled();
        snprintf(an, sizeof an, "ext.%s.reload", e->name);
        ed_kui_anchor(an);
        kui_tooltip("Unloads it and loads it again now (it also reloads by itself when its library changes)");
        if (e->path[0]) kui_text_dim("    %s", e->path);
        else kui_text_dim("    built into the editor");
        igPopID();
    }
    if (act == 1) kly_editor_ext_set_enabled(ed, act_id, want_on);
    else if (act == 2) kly_editor_ext_reload(ed, act_id);
    if (h && h->assets.len) {
        igSpacing();
        kui_heading("Asset types");
        kly_vec_foreach(AssetReg, a, &h->assets) {
            ImVec2 p = igGetCursorScreenPos();
            float s = igGetTextLineHeight();
            ImDrawList_AddRectFilled(igGetWindowDrawList(), p, ed_v2(p.x + s, p.y + s), ed_rgba(a->d.thumbnail_rgba), 3, 0);
            igDummy(ed_v2(s, s));
            igSameLine(0, 6);
            kui_text("%s %s (.%s)", a->d.icon ? a->d.icon : KUI_ICON_FILE, a->name, a->ext_name);
        }
    }
}
