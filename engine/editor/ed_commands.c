/* Klytotech editor — built-in commands (menus, hotkeys, scripts).
 *
 * Every user action that a menu, hotkey or script can trigger is a named
 * command in one registry shared with extensions (kly/editor_ext.h). */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/editor_links.h"
#include "kly/ecs.h"
#include "kly/editor_code.h"
#include "kly/editor_modules.h"
#include "kly/editor_undo.h"
#include "kly/world.h"

#include <stdio.h>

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
static bool cmd_delete(KlyEditor *ed, void *u) {
    (void)u;
    if (ed_anim_delete_focused(ed)) return true; /* keys in the dope sheet / graph editor */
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
    p->open = !p->open;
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
    reg(ed, "edit.delete", KUI_ICON_TRASH "  Delete", "Edit", "Del", cmd_delete, NULL, KLY_KEY_DELETE, 0);
    reg(ed, "edit.create_entity", KUI_ICON_PLUS "  Create Entity", "Edit", "Ctrl+N", cmd_create, NULL, KLY_KEY_N, ImGuiMod_Ctrl);
    reg(ed, "edit.focus", "Focus Selection", "Edit", "F", cmd_focus, NULL, KLY_KEY_F, 0);
    reg(ed, "portal.add", KUI_ICON_PLUS "  Add Portal...", "Edit", NULL, cmd_add_portal, NULL, 0, 0);
    reg(ed, "portal.link", KUI_ICON_LINK "  Link Portal To...", "Edit", NULL, cmd_link_portal, NULL, 0, 0);
    reg(ed, "portal.link_one_way", KUI_ICON_LINK "  Link Portal One-Way To...", "Edit", NULL, cmd_link_portal, (void *)1, 0, 0);
    reg(ed, "tools.move", KUI_ICON_MOVE "  Move", "Tools", "W", cmd_gizmo, (void *)(intptr_t)ED_GIZMO_MOVE, KLY_KEY_W, 0);
    reg(ed, "tools.rotate", KUI_ICON_ROTATE "  Rotate", "Tools", "E", cmd_gizmo, (void *)(intptr_t)ED_GIZMO_ROTATE, KLY_KEY_E, 0);
    reg(ed, "tools.scale", KUI_ICON_SCALE "  Scale", "Tools", "R", cmd_gizmo, (void *)(intptr_t)ED_GIZMO_SCALE, KLY_KEY_R, 0);
    reg(ed, "view.toggle_theme", "Toggle Light / Dark", "Tools", NULL, cmd_theme, NULL, 0, 0);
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
    };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(panels); i++)
        reg(ed, panels[i][0], panels[i][1], NULL, NULL, cmd_panel, (void *)panels[i][1], 0, 0);
    ed_play_commands(ed);
    ed_anim_commands(ed);
    ed_dist_commands(ed);
}
