/* klyto-screenshots --set docs: the shots of docs/manual/editor-tools/ and
 * the scripting guides (framed as docs/manual/images/WANTED-tools.md
 * describes). Every shot is the editor on the example. */
#include "shots.h"
#include "kly/editor_anim.h"
#include "kly/editor_code.h"
#include "kly/editor_modules.h"
#include "kly/editor_ui.h"
#include "kly/fs.h"
#include "kly/mem.h"
#include "editor/ed_anim.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* docs_walkthrough.c */
void wt_aim(Ed *e, KlyVec3 eye, KlyVec3 at);
void wt_settle(Ed *e, int n);
bool wt_editor(Ctx *c, Ed *e, const char *name, const char *world);
bool wt_redock(Ctx *c, Ed *e, const char *name, const char *world, const char *const *moves, int n);

#define INTRO_CAMERA_GUID 0x4a41430000000602ull /* examples/jac/gen_jac.c */
#define INTRO_DIRECTOR_GUID 0x4a41430000000603ull

static void warn_if(bool ok, const char *what) {
    if (!ok) fprintf(stderr, "klyto-screenshots: tools: %s failed\n", what);
}

/* The editor on the example in the Main world with `panel` shown; with
 * `big`, the panel docked where the viewport is (room for its contents). */
static bool tool_open(Ctx *c, Ed *e, const char *name, const char *panel, bool big) {
    if (!wt_editor(c, e, name, "Main")) return false;
    if (panel) kly_editor_show_panel(e->ed, panel, true);
    editor_frames(e, 3);
    if (panel && big) {
        const char *moves[] = { panel, "Viewport" };
        if (!wt_redock(c, e, name, "Main", moves, 1)) return false;
        kly_editor_show_panel(e->ed, panel, true);
        editor_frames(e, 3);
    }
    return true;
}

static void select_guid(Ed *e, uint64_t guid) {
    KlyEntity x = kly_entity_by_guid(kly_editor_ecs(e->ed), guid);
    warn_if(x != 0, "select");
    if (x) kly_editor_select(e->ed, x);
    editor_frames(e, 2);
}

/* The greeter selected, its idle clip open at frame 15. */
static void greeter_idle(Ctx *c, Ed *e) {
    select_guid(e, GREETER_GUID);
    bool found = false;
    for (uint32_t i = 0, n = kly_editor_anim_clip_count(e->ed); i < n && !found; ++i) {
        KlyEditorAnimClipInfo info;
        if (kly_editor_anim_clip_info(e->ed, i, &info) && info.name && strcmp(info.name, "greeter_idle") == 0)
            found = kly_editor_anim_open_clip(e->ed, info.id);
    }
    if (!found) {
        fprintf(stderr, "klyto-screenshots: no clip greeter_idle\n");
        c->failed++;
    }
    kly_editor_anim_set_frame(e->ed, 15);
    editor_frames(e, 3);
}

static void finish(Ctx *c, Ed *e, const char *name) {
    editor_frames(e, 6);
    editor_capture(c, e, name);
    editor_close(e);
}

/* ---- code and play ---- */

static void shot_code(Ctx *c) {
    Ed e;
    if (!tool_open(c, &e, "tools-code", "Code", false)) return;
    warn_if(kly_editor_modules_wait(e.ed, 120000), "scripts build");
    char path[1200];
    snprintf(path, sizeof path, "%s/scripts/JacDoor.c", c->example);
    warn_if(kly_editor_code_open(e.ed, path, 1), "open JacDoor.c");
    editor_frames(&e, 6);
    finish(c, &e, "tools-code");
}

static void shot_console(Ctx *c) {
    Ed e;
    if (!tool_open(c, &e, "tools-console", "Console", false)) return;
    warn_if(kly_editor_modules_wait(e.ed, 120000), "scripts build");
    editor_frames(&e, 10);
    finish(c, &e, "tools-console");
}

static void shot_input_map(Ctx *c) {
    Ed e;
    if (!tool_open(c, &e, "tools-input-map", "Input Map", false)) return;
    warn_if(click(&e, "input.move_x"), "open move_x");
    finish(c, &e, "tools-input-map");
}

/* An unsaved edit, then File > Close Project: the Unsaved changes prompt. */
static void shot_prompt_unsaved(Ctx *c) {
    Ed e;
    if (!tool_open(c, &e, "tools-prompt-unsaved", NULL, false)) return;
    KlyEntity ent = kly_editor_create_entity(e.ed, "Entity", kly_v3(17.0f, 0.2f, 14.0f));
    warn_if(ent != 0, "create entity");
    editor_frames(&e, 3);
    kly_editor_request_close_project(e.ed);
    finish(c, &e, "tools-prompt-unsaved");
}

static void shot_preferences(Ctx *c) {
    Ed e;
    if (!tool_open(c, &e, "tools-preferences", "Code", false)) return;
    warn_if(kly_editor_run_command(e.ed, "view.toggle_theme"), "light theme");
    char path[1200];
    snprintf(path, sizeof path, "%s/scripts/JacDoor.c", c->example);
    warn_if(kly_editor_code_open(e.ed, path, 1), "open JacDoor.c");
    editor_frames(&e, 4);
    warn_if(click(&e, "code.settings.button"), "code settings");
    editor_frames(&e, 2);
    warn_if(click(&e, "code.settings.external"), "external editor");
    editor_capture(c, &e, "tools-preferences");
    kly_editor_run_command(e.ed, "view.toggle_theme"); /* the config dir is the shot's own, but leave it dark */
    editor_frames(&e, 2);
    editor_close(&e);
}

static void shot_menus(Ctx *c) {
    Ed e;
    if (!tool_open(c, &e, "tools-menus", NULL, false)) return;
    /* the menu bar's Play menu (the first anchor "Play" drawn is the menu
     * bar's: it comes before the panels) */
    warn_if(click(&e, "Play"), "Play menu");
    editor_frames(&e, 2);
    editor_capture(c, &e, "tools-menus");
    editor_close(&e);
}

/* ---- UI, build and settings ---- */

static void shot_ui_layout(Ctx *c) {
    Ed e;
    if (!tool_open(c, &e, "tools-ui-layout", "UI Layout", false)) return;
    warn_if(kly_editor_ui_open_file(e.ed, "ui/hud.kui"), "open hud.kui");
    editor_frames(&e, 3);
    uint32_t node = kly_editor_layout_by_id(e.ed, "health");
    warn_if(node != 0, "health widget");
    if (node) kly_editor_layout_select(e.ed, node);
    kly_editor_show_panel(e.ed, "UI Preview", true);
    finish(c, &e, "tools-ui-layout");
}

static void shot_build_game(Ctx *c) {
    Ed e;
    if (!tool_open(c, &e, "tools-build-game", "Build Game", false)) return;
    finish(c, &e, "tools-build-game");
}

static void shot_project_settings(Ctx *c) {
    Ed e;
    if (!tool_open(c, &e, "tools-project-settings", "Project Settings", true)) return;
    finish(c, &e, "tools-project-settings");
}

/* ---- animation ---- */

static void shot_animation(Ctx *c) {
    Ed e;
    if (!tool_open(c, &e, "tools-animation", "Animation", false)) return;
    greeter_idle(c, &e);
    kly_editor_show_panel(e.ed, "Animation", true);
    wt_aim(&e, kly_v3(14.6f, 1.5f, 16.9f), kly_v3(14.0f, 1.0f, 14.0f));
    finish(c, &e, "tools-animation");
}

static void shot_dope_sheet(Ctx *c) {
    Ed e;
    if (!tool_open(c, &e, "tools-dope-sheet", "Dope Sheet", true)) return;
    greeter_idle(c, &e);
    kly_editor_show_panel(e.ed, "Dope Sheet", true);
    finish(c, &e, "tools-dope-sheet");
}

static void shot_graph_editor(Ctx *c) {
    Ed e;
    if (!tool_open(c, &e, "tools-graph-editor", "Graph Editor", true)) return;
    greeter_idle(c, &e);
    kly_editor_show_panel(e.ed, "Graph Editor", true);
    finish(c, &e, "tools-graph-editor");
}

static void shot_timeline(Ctx *c) {
    Ed e;
    if (!tool_open(c, &e, "tools-timeline", "Timeline", true)) return;
    select_guid(&e, INTRO_DIRECTOR_GUID);
    kly_editor_show_panel(e.ed, "Timeline", true);
    editor_frames(&e, 3);
    kly_editor_anim_set_time(e.ed, 1.6f);
    finish(c, &e, "tools-timeline");
}

static void shot_pose_mode(Ctx *c) {
    Ed e;
    if (!tool_open(c, &e, "tools-pose-mode", "Animation", false)) return;
    greeter_idle(c, &e);
    kly_editor_anim_set_pose_mode(e.ed, true);
    warn_if(kly_editor_anim_select_bone(e.ed, "Shoulder", false), "select Shoulder");
    kly_editor_run_command(e.ed, "tools.rotate");
    kly_editor_anim_set_onion(e.ed, true, 2, 2, 5);
    wt_aim(&e, kly_v3(14.6f, 1.5f, 16.9f), kly_v3(14.0f, 1.0f, 14.0f));
    wt_settle(&e, 30);
    finish(c, &e, "tools-pose-mode");
}

static void shot_rig_setup(Ctx *c) {
    Ed e;
    if (!tool_open(c, &e, "tools-rig-setup", "Rig Setup", false)) return;
    greeter_idle(c, &e);
    kly_editor_anim_set_pose_mode(e.ed, true);
    warn_if(kly_editor_anim_select_bone(e.ed, "Shoulder", false), "select Shoulder");
    kly_editor_show_panel(e.ed, "Rig Setup", true);
    editor_frames(&e, 3);
    warn_if(click(&e, "rig.new"), "New rig setup");
    warn_if(click(&e, "rig.add_con"), "Add constraint");
    wt_aim(&e, kly_v3(14.6f, 1.5f, 16.9f), kly_v3(14.0f, 1.0f, 14.0f));
    finish(c, &e, "tools-rig-setup");
}

/* The intro's dolly track open, Edit points on, seen from above the hall. */
static void shot_splines(Ctx *c) {
    Ed e;
    if (!tool_open(c, &e, "tools-splines", "Splines", false)) return;
    uint64_t guid = 0;
    char path[1200];
    snprintf(path, sizeof path, "%s/assets/anim/intro_dolly.kspline.kmeta", c->example);
    char *meta = kly_fs_read(path, NULL);
    const char *g = meta ? strstr(meta, "guid=") : NULL;
    if (g) guid = strtoull(g + 5, NULL, 10);
    kly_free(meta);
    warn_if(guid && kly_editor_spline_open(e.ed, guid), "open intro_dolly");
    EdAnim *a = ed_anim(e.ed);
    if (a) a->spl.editing = true;
    kly_editor_show_panel(e.ed, "Splines", true);
    wt_aim(&e, kly_v3(12.0f, 5.0f, 27.0f), kly_v3(17.0f, 1.0f, 18.0f));
    wt_settle(&e, 20);
    finish(c, &e, "tools-splines");
}

static void shot_cameras(Ctx *c) {
    Ed e;
    if (!tool_open(c, &e, "tools-cameras", "Cameras", false)) return;
    select_guid(&e, INTRO_CAMERA_GUID);
    EdAnim *a = ed_anim(e.ed);
    if (a) a->cam.show_gizmos = true;
    wt_aim(&e, kly_v3(13.5f, 2.9f, 25.5f), kly_v3(18.5f, 1.6f, 17.5f));
    finish(c, &e, "tools-cameras");
}

static void shot_anim_graphs(Ctx *c) {
    Ed e;
    if (!tool_open(c, &e, "tools-anim-graphs", "Anim Graphs", false)) return;
    select_guid(&e, GREETER_GUID);
    kly_editor_show_panel(e.ed, "Anim Graphs", true);
    editor_frames(&e, 3);
    warn_if(click(&e, "agraph.edit.anim/greeter.kgraph"), "Edit greeter graph");
    kly_editor_show_panel(e.ed, "Graph", true);
    kly_editor_show_panel(e.ed, "Anim Graphs", true);
    editor_frames(&e, 3);
    warn_if(click(&e, "agraph.compile"), "Compile");
    wt_settle(&e, 10);
    finish(c, &e, "tools-anim-graphs");
}

const Shot docs_tools_shots[] = {
    { "tools-code", shot_code },
    { "tools-console", shot_console },
    { "tools-input-map", shot_input_map },
    { "tools-prompt-unsaved", shot_prompt_unsaved },
    { "tools-preferences", shot_preferences },
    { "tools-menus", shot_menus },
    { "tools-ui-layout", shot_ui_layout },
    { "tools-build-game", shot_build_game },
    { "tools-project-settings", shot_project_settings },
    { "tools-animation", shot_animation },
    { "tools-dope-sheet", shot_dope_sheet },
    { "tools-graph-editor", shot_graph_editor },
    { "tools-timeline", shot_timeline },
    { "tools-pose-mode", shot_pose_mode },
    { "tools-rig-setup", shot_rig_setup },
    { "tools-splines", shot_splines },
    { "tools-cameras", shot_cameras },
    { "tools-anim-graphs", shot_anim_graphs },
    { NULL, NULL },
};
