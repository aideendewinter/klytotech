/* Klytotech editor — built-in commands (menus, hotkeys, scripts).
 *
 * Every user action that a menu, hotkey or script can trigger is a named
 * command in one registry shared with extensions (kly/editor_ext.h). */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/editor_links.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/editor_code.h"
#include "kly/editor_modules.h"
#include "kly/editor_undo.h"
#include "kly/world.h"

#include <stdio.h>
#include <stdlib.h>

int ed_imgui_key(int kly_key);

/* Save: what the focused panel edits, else the scene; Save All: all. */
static bool cmd_save(KlyEditor *ed, void *u) {
    (void)u;
    if (!strcmp(ed->focused_panel, "Code") && kly_editor_code_current(ed) >= 0) return ed_code_save_current(ed);
    return ed->project && ed_save(ed, ed_save_scope_focused(ed));
}
static bool cmd_save_all(KlyEditor *ed, void *u) { (void)u; return kly_editor_save_all(ed); }
static bool cmd_close(KlyEditor *ed, void *u) {
    (void)u;
    if (!ed->project) return false;
    kly_editor_request_close_project(ed);
    return true;
}
static bool cmd_new_project(KlyEditor *ed, void *u) {
    (void)u;
    kly_editor_request_new_project(ed);
    return true;
}
static bool cmd_open_project(KlyEditor *ed, void *u) {
    (void)u;
    kly_editor_request_open_project(ed, NULL);
    return true;
}
static bool cmd_import(KlyEditor *ed, void *u) {
    (void)u;
    if (!ed->project) return false;
    ed_dialog_request(ed, ED_DIALOG_IMPORT_ASSETS);
    return true;
}
bool ed_graph_undo(KlyEditor *ed, bool redo);
/* While the Graph panel has focus, undo goes to the graph's own stack. */
static bool cmd_undo(KlyEditor *ed, void *u) { (void)u; return ed_graph_undo(ed, false) || kly_editor_undo(ed); }
static bool cmd_redo(KlyEditor *ed, void *u) { (void)u; return ed_graph_undo(ed, true) || kly_editor_redo(ed); }
bool ed_anim_delete_focused(KlyEditor *ed);
bool ed_anim_spline_delete_focused(KlyEditor *ed);
bool ed_anim_timeline_delete_focused(KlyEditor *ed);
bool ed_ui_delete_focused(KlyEditor *ed);
static bool cmd_delete(KlyEditor *ed, void *u) {
    (void)u;
    if (ed_anim_delete_focused(ed)) return true; /* keys in the dope sheet / graph editor */
    if (ed_anim_timeline_delete_focused(ed)) return true; /* the timeline's clip, signal or track */
    if (ed_ui_delete_focused(ed)) return true; /* the UI Layout's widget or style rule */
    if (ed_anim_spline_delete_focused(ed)) return true; /* the selected spline point */
    if (!ed->selected || !ed->undo) return false;
    KlyZoneKey z = ed_entity_zone(ed, ed->selected);
    if (z != ed->zones.active) return false; /* other zones are locked */
    bool ok = kly_undo_delete_entity(ed->undo, ed->selected);
    ed->selected = 0;
    ed_zones_mark_dirty(ed, z);
    return ok;
}
static bool cmd_create(KlyEditor *ed, void *u) {
    (void)u;
    if (!ed->project) return false;
    /* In front of the camera, inside the active zone. */
    KlyVec3 fwd = kly_v3(-sinf(ed->vp.cam.yaw) * cosf(ed->vp.cam.pitch), sinf(ed->vp.cam.pitch),
                         -cosf(ed->vp.cam.yaw) * cosf(ed->vp.cam.pitch));
    KlyVec3 p = kly_v3_add(ed->vp.cam.pos, kly_v3_scale(fwd, 10.0f));
    KlyEntity e = kly_editor_create_entity(ed, "Entity", p);
    if (e) ed_place_entity(ed, e, p, NULL);
    return e != 0;
}
static bool cmd_add_shape(KlyEditor *ed, void *u) {
    if (!ed->project) return false;
    /* where Create Entity puts one: in front of the camera, in the active zone */
    KlyVec3 fwd = kly_v3(-sinf(ed->vp.cam.yaw) * cosf(ed->vp.cam.pitch), sinf(ed->vp.cam.pitch),
                         -cosf(ed->vp.cam.yaw) * cosf(ed->vp.cam.pitch));
    KlyVec3 p = kly_v3_add(ed->vp.cam.pos, kly_v3_scale(fwd, 10.0f));
    return kly_editor_add_shape(ed, (uint32_t)(uintptr_t)u, p) != 0;
}
static bool cmd_blender(KlyEditor *ed, void *u) {
    (void)u;
    ed->blender_prefs = true;
    return true;
}

static bool cmd_theme(KlyEditor *ed, void *u) {
    (void)u;
    ed->light = !ed->light;
    ed->theme_saved_light = ed->light; /* a choice made in the editor is kept */
    ed->theme_forced = false;
    ed_theme_apply(ed);
    ed_recents_save(ed);
    return true;
}
static bool cmd_gizmo(KlyEditor *ed, void *u) {
    ed->vp.gizmo = (EdGizmo)(intptr_t)u;
    return true;
}
static bool cmd_layout_reset(KlyEditor *ed, void *u) {
    (void)u;
    ed->layout_built = false;
    ed->layout_loaded = false;
    kly_vec_foreach(EdPanel, p, &ed->panels) p->open = strcmp(p->name, "Graph") != 0 && strcmp(p->name, "Code") != 0;
    return true;
}
static bool cmd_new_world(KlyEditor *ed, void *u) {
    (void)u;
    if (!ed->project) return false;
    ed_settings_new_world_form(ed);
    return true;
}

static bool cmd_new_script(KlyEditor *ed, void *u) {
    if (!ed->project) return false;
    kly_editor_new_script_dialog(ed, u != NULL);
    return true;
}

static bool cmd_script_docs(KlyEditor *ed, void *u) {
    (void)u;
    return kly_editor_code_open_docs(ed);
}

static bool cmd_show_panel(KlyEditor *ed, void *u) {
    kly_editor_show_panel(ed, (const char *)u, true);
    return true;
}

static bool cmd_panel(KlyEditor *ed, void *u) {
    EdPanel *p = ed_find_panel(ed, (const char *)u);
    if (!p) return false;
    /* shown in front, like View's items (its tab's x closes it) */
    kly_editor_show_panel(ed, p->name, true);
    return true;
}
/* Edit > Undo History...: shows the History panel (opens it, never closes it). */
static bool cmd_history(KlyEditor *ed, void *u) {
    (void)u;
    kly_editor_show_panel(ed, "History", true);
    return true;
}
static bool cmd_quit(KlyEditor *ed, void *u) {
    (void)u;
    kly_editor_request_quit(ed); /* asks first when anything is unsaved */
    return true;
}
static bool cmd_focus(KlyEditor *ed, void *u) {
    (void)u;
    if (!ed->selected || !ed->ecs) return false;
    const KlyTransform *t = kly_get(ed->ecs, ed->selected, KlyTransform);
    if (!t) return false;
    KlyVec3 fwd = kly_v3(-sinf(ed->vp.cam.yaw) * cosf(ed->vp.cam.pitch), sinf(ed->vp.cam.pitch),
                         -cosf(ed->vp.cam.yaw) * cosf(ed->vp.cam.pitch));
    KlyZoneKey z = ed_entity_zone(ed, ed->selected);
    KlyVec3 off = z ? ed_zone_offset(ed, kly_world_zone_anchor(ed->zones.world, z)) : kly_v3(0, 0, 0);
    ed->vp.cam.pos = kly_v3_sub(kly_v3_add(t->pos, off), kly_v3_scale(fwd, 8.0f));
    return true;
}

static bool cmd_add_portal(KlyEditor *ed, void *u) {
    (void)u;
    if (!ed->project) return false;
    ed_portal_add_request(ed);
    return true;
}
static bool cmd_link_portal(KlyEditor *ed, void *u) {
    return ed->project && kly_editor_portal_link_tool(ed, 0, u != NULL);
}

/* ---- the command palette ---- */

static bool cmd_palette(KlyEditor *ed, void *u) {
    (void)u;
    ed->palette_open = true;
    ed->palette_focus = true;
    ed->palette_query[0] = 0;
    ed->palette_sel = 0;
    return true;
}

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

int32_t ed_fuzzy_score(const char *query, const char *text) {
    int32_t score = 0, run = 0;
    const char *t = text, *prev = NULL;
    for (const char *q = query; *q; q++) {
        if (*q == ' ') continue;
        char c = lower(*q);
        while (*t && lower(*t) != c) t++;
        if (!*t) return -1;
        bool start = t == text || t[-1] == ' ' || t[-1] == '.' || t[-1] == '_' || t[-1] == '/' || t[-1] == '(';
        run = prev && t == prev + 1 ? run + 1 : 0;
        score += 1 + run * 4 + (start ? 6 : 0) - (prev && t > prev + 1 ? 1 : 0);
        prev = t++;
    }
    /* shorter names first among equals; a match never scores below 0 (that is
     * a miss: an empty query lists every command, long names too) */
    return KLY_MAX(score - (int32_t)(strlen(text) / 16), 0);
}

/* The label without its icon (the bytes before the two spaces after it). */
static const char *plain_label(const EdCommand *c) {
    const char *l = c->label;
    if ((unsigned char)l[0] >= 0x80) {
        const char *sp = strstr(l, "  ");
        if (sp) return sp + 2;
    }
    return l;
}

typedef struct PalHit {
    uint32_t cmd;
    int32_t score;
} PalHit;

static int pal_cmp(const void *a, const void *b) {
    const PalHit *x = a, *y = b;
    return x->score != y->score ? (y->score > x->score ? 1 : -1) : (x->cmd > y->cmd) - (x->cmd < y->cmd);
}

void ed_palette_draw(KlyEditor *ed) {
    if (!ed->palette_open) return;
    ImGuiViewport *vp = igGetMainViewport();
    float w = KLY_MIN(640.0f, vp->WorkSize.x - 40.0f);
    igSetNextWindowPos(ed_v2(vp->WorkPos.x + (vp->WorkSize.x - w) * 0.5f, vp->WorkPos.y + 40.0f), ImGuiCond_Always, ed_v2(0, 0));
    igSetNextWindowSize(ed_v2(w, 0), ImGuiCond_Always);
    if (ed->palette_focus) igSetNextWindowFocus();
    igBegin("##palette", NULL,
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize);
    ed_kui_anchor("palette");
    if (ed->palette_focus) igSetKeyboardFocusHere(0);
    igSetNextItemWidth(-1);
    bool changed = igInputTextWithHint("##palq", "Type a command (fuzzy: \"rig set\", \"save all\")", ed->palette_query,
                                       sizeof ed->palette_query, 0, NULL, NULL);
    ed_kui_anchor("palette.input");
    bool input_active = igIsItemActive();
    if (changed) ed->palette_sel = 0;
    ed->palette_focus = false;
    /* matches, best first */
    PalHit *hits = kly_alloc(sizeof(PalHit) * (ed->commands.len ? ed->commands.len : 1));
    uint32_t n = 0;
    for (uint32_t i = 0; i < ed->commands.len; i++) {
        const EdCommand *c = &ed->commands.data[i];
        char hay[200];
        snprintf(hay, sizeof hay, "%s%s%s %s", c->menu[0] ? c->menu : "", c->menu[0] ? ": " : "", plain_label(c), c->name);
        int32_t sc = ed_fuzzy_score(ed->palette_query, hay);
        if (sc >= 0) hits[n++] = (PalHit){ i, sc };
    }
    if (ed->palette_query[0]) qsort(hits, n, sizeof *hits, pal_cmp);
    if (n) ed->palette_sel = KLY_CLAMP(ed->palette_sel, 0, (int32_t)n - 1);
    if (igIsKeyPressed_Bool(ImGuiKey_DownArrow, true) && n) ed->palette_sel = (ed->palette_sel + 1) % (int32_t)n;
    if (igIsKeyPressed_Bool(ImGuiKey_UpArrow, true) && n) ed->palette_sel = (ed->palette_sel + (int32_t)n - 1) % (int32_t)n;
    char run[64] = "";
    bool close = igIsKeyPressed_Bool(ImGuiKey_Escape, false);
    if ((igIsKeyPressed_Bool(ImGuiKey_Enter, false) || igIsKeyPressed_Bool(ImGuiKey_KeypadEnter, false)) && n)
        snprintf(run, sizeof run, "%s", ed->commands.data[hits[ed->palette_sel].cmd].name);
    const EdTheme *th = ed->light ? &ed->theme_light : &ed->theme_dark;
    float row_h = igGetTextLineHeightWithSpacing();
    if (igBeginChild_Str("##palrows", ed_v2(0, KLY_MIN((float)n, 14.0f) * row_h + 8.0f), 0, 0)) {
        for (uint32_t k = 0; k < n; k++) {
            const EdCommand *c = &ed->commands.data[hits[k].cmd];
            char label[200];
            snprintf(label, sizeof label, "%s%s%s##pal%u", c->menu[0] ? c->menu : "", c->menu[0] ? ": " : "", plain_label(c), hits[k].cmd);
            bool sel = (int32_t)k == ed->palette_sel;
            if (igSelectable_Bool(label, sel, 0, ed_v2(0, 0))) snprintf(run, sizeof run, "%s", c->name);
            if (sel && changed) igSetScrollHereY(0.5f);
            char an[96];
            snprintf(an, sizeof an, "palette.item.%s", c->name);
            ed_kui_anchor(an);
            /* the command's name, and its shortcut on the right */
            ImVec2 mn = igGetItemRectMin(), mx = igGetItemRectMax();
            ImDrawList *dl = igGetWindowDrawList();
            char right[128];
            snprintf(right, sizeof right, "%s%s%s", c->name, c->shortcut[0] ? "    " : "", c->shortcut);
            ImVec2 ts = igCalcTextSize(right, NULL, false, -1);
            ImDrawList_AddText_Vec2(dl, ed_v2(mx.x - ts.x - 6, mn.y), ed_rgba(th->colors[ED_COL_TEXT_DIM]), right, NULL);
        }
        if (!n) igTextDisabled("No command matches.");
        igEndChild();
    }
    kly_free(hits);
    /* clicking elsewhere closes it */
    if (!input_active && !igIsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !run[0]) close = true;
    igEnd();
    if (run[0] || close) {
        ed->palette_open = false;
        ed->palette_query[0] = 0;
    }
    if (run[0]) kly_editor_run_command(ed, run);
}

static void reg(KlyEditor *ed, const char *name, const char *label, const char *menu, const char *shortcut, EdCommandFn fn,
                void *user, int key, uint32_t mods) {
    EdCommand c = { 0 };
    snprintf(c.name, sizeof c.name, "%s", name);
    snprintf(c.label, sizeof c.label, "%s", label);
    snprintf(c.menu, sizeof c.menu, "%s", menu ? menu : "");
    snprintf(c.shortcut, sizeof c.shortcut, "%s", shortcut ? shortcut : "");
    c.fn = fn;
    c.user = user;
    c.key = key ? ed_imgui_key(key) : 0;
    c.mods = mods;
    ed_register_command(ed, &c);
}

/* Play-mode commands live in ed_play.c. */
void ed_play_commands(KlyEditor *ed);
void ed_anim_commands(KlyEditor *ed);

void ed_builtin_commands(KlyEditor *ed) {
    reg(ed, "file.new_project", KUI_ICON_PLUS "  New Project...", "File", "Ctrl+Shift+N", cmd_new_project, NULL, KLY_KEY_N,
        ImGuiMod_Ctrl | ImGuiMod_Shift);
    reg(ed, "file.open_project", KUI_ICON_FOLDER_OPEN "  Open Project...", "File", "Ctrl+O", cmd_open_project, NULL, KLY_KEY_O,
        ImGuiMod_Ctrl);
    reg(ed, "file.save", KUI_ICON_SAVE "  Save", "File", "Ctrl+S", cmd_save, NULL, KLY_KEY_S, ImGuiMod_Ctrl);
    reg(ed, "file.save_all", KUI_ICON_SAVE "  Save All", "File", "Ctrl+Shift+S", cmd_save_all, NULL, KLY_KEY_S,
        ImGuiMod_Ctrl | ImGuiMod_Shift);
    reg(ed, "file.import_assets", KUI_ICON_FILE "  Import Assets...", "File", NULL, cmd_import, NULL, 0, 0);
    reg(ed, "file.close_project", KUI_ICON_FOLDER "  Close Project", "File", NULL, cmd_close, NULL, 0, 0);
    reg(ed, "file.project_settings", KUI_ICON_GEAR "  Project Settings...", "File", NULL, cmd_show_panel, (void *)"Project Settings", 0, 0);
    reg(ed, "file.build_game", KUI_ICON_CUBES "  Build Game...", "File", NULL, cmd_show_panel, (void *)"Build Game", 0, 0);
    reg(ed, "file.new_world", KUI_ICON_GLOBE "  New World...", "File", NULL, cmd_new_world, NULL, 0, 0);
    reg(ed, "file.new_script", KUI_ICON_CODE "  New Script...", "File", NULL, cmd_new_script, NULL, 0, 0);
    reg(ed, "file.quit", "Quit", "File", "Ctrl+Q", cmd_quit, NULL, KLY_KEY_Q, ImGuiMod_Ctrl);
    reg(ed, "edit.undo", KUI_ICON_UNDO "  Undo", "Edit", "Ctrl+Z", cmd_undo, NULL, KLY_KEY_Z, ImGuiMod_Ctrl);
    reg(ed, "edit.redo", KUI_ICON_REDO "  Redo", "Edit", "Ctrl+Y", cmd_redo, NULL, KLY_KEY_Y, ImGuiMod_Ctrl);
    reg(ed, "edit.history", "Undo History...", "Edit", NULL, cmd_history, NULL, 0, 0);
    reg(ed, "edit.command_palette", KUI_ICON_SEARCH "  Command Palette...", "Edit", "Ctrl+Shift+P", cmd_palette, NULL, KLY_KEY_P,
        ImGuiMod_Ctrl | ImGuiMod_Shift);
    reg(ed, "edit.delete", KUI_ICON_TRASH "  Delete", "Edit", "Del", cmd_delete, NULL, KLY_KEY_DELETE, 0);
    reg(ed, "edit.create_entity", KUI_ICON_PLUS "  Create Entity", "Edit", "Ctrl+N", cmd_create, NULL, KLY_KEY_N, ImGuiMod_Ctrl);
    /* Edit > Shape (a submenu of the shape.* commands, ed_core.c) */
    static const char *const shapes[][2] = { { "shape.cube", KUI_ICON_CUBE "  Cube" },        { "shape.sphere", KUI_ICON_CUBE "  Sphere" },
                                             { "shape.cylinder", KUI_ICON_CUBE "  Cylinder" }, { "shape.capsule", KUI_ICON_CUBE "  Capsule" },
                                             { "shape.plane", KUI_ICON_CUBE "  Plane" },       { "shape.ramp", KUI_ICON_CUBE "  Ramp" } };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(shapes); i++)
        reg(ed, shapes[i][0], shapes[i][1], "Edit", NULL, cmd_add_shape, (void *)(uintptr_t)(KLY_BUILTIN_CUBE + i), 0, 0);
    reg(ed, "edit.focus", "Focus Selection", "Edit", "F", cmd_focus, NULL, KLY_KEY_F, 0);
    reg(ed, "portal.add", KUI_ICON_PLUS "  Add Portal...", "Edit", NULL, cmd_add_portal, NULL, 0, 0);
    reg(ed, "portal.link", KUI_ICON_LINK "  Link Portal To...", "Edit", NULL, cmd_link_portal, NULL, 0, 0);
    reg(ed, "portal.link_one_way", KUI_ICON_LINK "  Link Portal One-Way To...", "Edit", NULL, cmd_link_portal, (void *)1, 0, 0);
    reg(ed, "tools.move", KUI_ICON_MOVE "  Move", "Tools", "W", cmd_gizmo, (void *)(intptr_t)ED_GIZMO_MOVE, KLY_KEY_W, 0);
    reg(ed, "tools.rotate", KUI_ICON_ROTATE "  Rotate", "Tools", "E", cmd_gizmo, (void *)(intptr_t)ED_GIZMO_ROTATE, KLY_KEY_E, 0);
    reg(ed, "tools.scale", KUI_ICON_SCALE "  Scale", "Tools", "R", cmd_gizmo, (void *)(intptr_t)ED_GIZMO_SCALE, KLY_KEY_R, 0);
    reg(ed, "view.toggle_theme", "Toggle Light / Dark", "Tools", NULL, cmd_theme, NULL, 0, 0);
    reg(ed, "tools.preferences", KUI_ICON_GEAR "  Preferences...", "Tools", NULL, cmd_show_panel, (void *)"Preferences", 0, 0);
    reg(ed, "tools.blender", "Blender Location...", "Tools", NULL, cmd_blender, NULL, 0, 0);
    reg(ed, "view.reset_layout", "Reset Layout", "Tools", NULL, cmd_layout_reset, NULL, 0, 0);
    reg(ed, "help.script_api", KUI_ICON_FILE "  Script API Docs", "Tools", NULL, cmd_script_docs, NULL, 0, 0);
    static const char *panels[][2] = {
        { "view.viewport", "Viewport" }, { "view.outliner", "Outliner" }, { "view.inspector", "Inspector" },
        { "view.zone_map", "Zone Map" }, { "view.zone_settings", "Zone Settings" }, { "view.build", "Build" },
        { "view.console", "Console" }, { "view.play", "Play" }, { "view.extensions", "Extensions" },
        { "view.graph", "Graph" }, { "view.shader_graph", "Shader Graph" }, { "view.project_settings", "Project Settings" },
        { "view.world_settings", "World Settings" }, { "view.environment", "Environment" }, { "view.input_map", "Input Map" },
        { "view.material", "Material" }, { "view.ui_layout", "UI Layout" }, { "view.ui_preview", "UI Preview" },
        { "view.links", "Links" }, { "view.effects", "Effects" }, { "view.tileset", "Tileset" },
        { "view.code", "Code" }, { "view.build_game", "Build Game" }, { "view.history", "History" },
        { "view.preferences", "Preferences" },
    };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(panels); i++)
        reg(ed, panels[i][0], panels[i][1], NULL, NULL, cmd_panel, (void *)panels[i][1], 0, 0);
    ed_play_commands(ed);
    ed_anim_commands(ed);
    ed_dist_commands(ed);
}
