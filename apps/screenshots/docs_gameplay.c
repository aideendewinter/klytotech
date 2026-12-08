/* klyto-screenshots --set docs: the shots of docs/manual/gameplay/ (framed as docs/manual/images/WANTED-gameplay.md describes). */
#include "shots.h"
#include "kly/editor_ext.h"
#include "kly/editor_play.h"
#include "kly/fs.h"
#include "kly/editor_code.h"
#include "kly/editor_modules.h"
#include "kly/editor_undo.h"
#include "kly/prefab.h"
#include "kly/graph.h"
#include "kly/mem.h"
#include "kly/platform.h"
#include "kly/thread.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The example extension, built for these shots (zig build installs it in
 * <prefix>/extensions; the screenshot step doesn't build it). */
#define EXT_PREFIX "/tmp/klyto-docs-ext/zig-out"
#define EXT_DIR EXT_PREFIX "/extensions"

static void need(Ctx *c, bool ok, const char *what) {
    if (ok) return;
    fprintf(stderr, "klyto-screenshots: %s failed\n", what);
    c->failed++;
}

typedef struct Win { const char *name; unsigned dock; } Win;

/* Writes the project's editor layout (Dear ImGui's docking ini in
 * .klyto/editor_layout.kdl) before it opens: `nodes` are the
 * [Docking][Data] lines under the dock space (1600 x 818 at y 54), `wins`
 * the panels and their nodes. */
static void write_layout_at(const char *root, const char *nodes, const Win *wins) {
    char path[1200];
    snprintf(path, sizeof path, "%s/.klyto/editor_layout.kdl", root);
    kly_fs_remove(path);
    if (!nodes) return;
    KlyStrBuf ini = { 0 };
    int order[64] = { 0 };
    for (const Win *w = wins; w->name; ++w) {
        char buf[256];
        snprintf(buf, sizeof buf, "[Window][%s]\nPos=0,54\nSize=400,400\nCollapsed=0\nDockId=0x%08X,%d\n\n", w->name, w->dock,
                 order[w->dock & 63]++);
        kly_sb_append_c(&ini, buf);
    }
    kly_sb_append_c(&ini, "[Docking][Data]\nDockSpace       ID=0xC4128935 Window=0xB7D74A37 Pos=0,54 Size=1600,818 ");
    kly_sb_append_c(&ini, nodes);
    KlyStrBuf kdl = { 0 };
    kly_sb_append_c(&kdl, "imgui \"");
    for (const char *q = kly_sb_cstr(&ini); *q; ++q) {
        if (*q == '\n') kly_sb_append_c(&kdl, "\\n");
        else kly_sb_append_char(&kdl, *q);
    }
    kly_sb_append_c(&kdl, "\"\n");
    char dir[1200];
    snprintf(dir, sizeof dir, "%s/.klyto", root);
    kly_fs_mkdirs(dir);
    kly_fs_write(path, kly_sb_cstr(&kdl), strlen(kly_sb_cstr(&kdl)));
    kly_sb_free(&ini);
    kly_sb_free(&kdl);
}

static void write_layout(Ctx *c, const char *nodes, const Win *wins) { write_layout_at(c->example, nodes, wins); }

/* Only these panels open (the last of a node in front). */
static void show_only(Ed *e, const Win *wins) {
    kly_vec_foreach(EdPanel, p, &e->ed->panels) p->open = false;
    for (const Win *w = wins; w->name; ++w) kly_editor_show_panel(e->ed, w->name, true);
    editor_frames(e, 3);
}

/* Builds the example extension into EXT_DIR with $ZIG (as zig build does:
 * a shared library that links nothing from the engine). */
static bool build_extension(void) {
    const char *zig = getenv("ZIG");
    if (!zig) return false;
    kly_fs_mkdirs(EXT_DIR);
    char cmd[2048];
    snprintf(cmd, sizeof cmd,
             "\"%s\" cc -shared -fPIC -std=c17 -O1 -Iinclude -o " EXT_DIR "/libkly_ext_example.so "
             "apps/editor/extensions/example_ext.c",
             zig);
    return system(cmd) == 0 && kly_fs_exists(EXT_DIR "/libkly_ext_example.so");
}

/* editor_open with options of the editor's own: extensions from EXT_DIR,
 * a play child. */
static bool open_with(Ctx *c, Ed *e, const char *name, const char *play_child, bool ext);
static bool open_ext(Ctx *c, Ed *e, const char *name, const char *play_child) { return open_with(c, e, name, play_child, true); }
static bool open_with(Ctx *c, Ed *e, const char *name, const char *play_child, bool ext) {
    memset(e, 0, sizeof *e);
    e->w = 1600, e->h = 900;
    e->rhi = kly_editor_rhi_create(0, false);
    if (!e->rhi) return false;
    snprintf(e->cfg, sizeof e->cfg, "%s/.klyto/screenshots-%s", c->example, name);
    kly_fs_mkdirs(e->cfg);
    static const char *dirs[] = { EXT_DIR };
    e->ed = kly_editor_create(&(KlyEditorDesc){ .config_dir = e->cfg, .rhi = e->rhi, .extension_dirs = ext ? dirs : NULL,
                                                .extension_dir_count = ext ? 1 : 0, .play_child_exe = play_child });
    if (!kly_editor_open_project(e->ed, c->example)) return false;
    kly_editor_assets_wait(e->ed);
    editor_frames(e, 4);
    return true;
}

static void mouse(Ed *e, float x, float y) {
    KlyEvent ev = { .type = KLY_EVENT_MOUSE_MOTION };
    ev.motion.x = x;
    ev.motion.y = y;
    kly_editor_feed(e->ed, &ev);
    editor_frames(e, 2);
}

/* Outliner left, viewport, Inspector right, a tall bottom dock (node 2). */
#define MAIN_LAYOUT                                                                          \
    "Split=Y\n"                                                                              \
    "  DockNode      ID=0x00000007 Parent=0xC4128935 SizeRef=1600,450 Split=X\n"             \
    "    DockNode    ID=0x00000009 Parent=0x00000007 SizeRef=1260,450 Split=X\n"             \
    "      DockNode  ID=0x00000003 Parent=0x00000009 SizeRef=280,450\n"                      \
    "      DockNode  ID=0x00000001 Parent=0x00000009 SizeRef=980,450 CentralNode=1\n"        \
    "    DockNode    ID=0x00000004 Parent=0x00000007 SizeRef=340,450\n"                      \
    "  DockNode      ID=0x00000002 Parent=0xC4128935 SizeRef=1600,368\n"

static void shot_extensions_panel(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Outliner", 3 }, { "Inspector", 4 }, { "Extensions", 2 }, { NULL, 0 } };
    write_layout(c, MAIN_LAYOUT, wins);
    Ed e;
    if (!open_ext(c, &e, "gameplay-extensions-panel", NULL)) { c->failed++; editor_close(&e); return; }
    show_only(&e, wins);
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    cam(&e, kly_v3(12.0f, 2.0f, 26.0f), 0.3f, -0.08f);
    editor_frames(&e, 4);
    editor_capture(c, &e, "gameplay-extensions-panel");
    editor_close(&e);
}

static void shot_quest_browser(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 },  { "Outliner", 3 }, { "Inspector", 4 },
                                { "Console", 2 },   { "Quest Browser", 4 }, { NULL, 0 } };
    write_layout(c, MAIN_LAYOUT, wins);
    Ed e;
    if (!open_ext(c, &e, "gameplay-quest-browser", NULL)) { c->failed++; editor_close(&e); return; }
    show_only(&e, wins);
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    need(c, kly_editor_run_command(e.ed, "quest.bump"), "quest.bump");
    cam(&e, kly_v3(12.0f, 2.0f, 26.0f), 0.3f, -0.08f);
    editor_frames(&e, 4);
    editor_capture(c, &e, "gameplay-quest-browser");
    editor_close(&e);
}

/* The Graph panel large, the Inspector beside it. */
#define GRAPH_LAYOUT                                                                      \
    "Split=X\n"                                                                           \
    "  DockNode      ID=0x00000001 Parent=0xC4128935 SizeRef=1240,818 CentralNode=1\n"    \
    "  DockNode      ID=0x00000004 Parent=0xC4128935 SizeRef=360,818\n"

static void quest_graph(Ctx *c, bool start, const char *name) {
    static const Win wins[] = { { "Graph", 1 }, { "Inspector", 4 }, { NULL, 0 } };
    write_layout(c, GRAPH_LAYOUT, wins);
    Ed e;
    if (!open_ext(c, &e, name, NULL)) { c->failed++; editor_close(&e); return; }
    show_only(&e, wins);
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    need(c, kly_editor_run_command(e.ed, "quest.new"), "quest.new");
    editor_frames(&e, 3);
    KlyGraph *g = kly_editor_open_graph(e.ed);
    need(c, g != NULL, "quest graph");
    if (g) {
        kly_graph_begin(g, "Quest");
        KlyGraphId s = start ? kly_graph_add_node(g, "quest.start", kly_v2(120, 220)) : 0;
        KlyGraphId o = kly_graph_add_node(g, "quest.objective", kly_v2(340, 220));
        KlyGraphId r = kly_graph_add_node(g, "quest.reward", kly_v2(560, 220));
        KlyGraphId n = kly_graph_add_node(g, "quest.end", kly_v2(780, 220));
        if (s) need(c, kly_graph_connect(g, s, "next", o, "prev", NULL) == KLY_GRAPH_CONNECTED, "start -> objective");
        need(c, kly_graph_connect(g, o, "next", r, "prev", NULL) == KLY_GRAPH_CONNECTED, "objective -> reward");
        need(c, kly_graph_connect(g, r, "next", n, "prev", NULL) == KLY_GRAPH_CONNECTED, "reward -> end");
        kly_graph_end(g);
        editor_frames(&e, 4);
        char an[64];
        snprintf(an, sizeof an, "graph.node.%u", (unsigned)o);
        need(c, click(&e, an), "select objective");
        mouse(&e, 620, 800);
    }
    editor_frames(&e, 4);
    editor_capture(c, &e, name);
    editor_close(&e);
}

static void shot_quest_graph(Ctx *c) {
    if (wanted(c, "gameplay-quest-graph-error")) quest_graph(c, false, "gameplay-quest-graph-error");
    if (wanted(c, "gameplay-quest-graph")) quest_graph(c, true, "gameplay-quest-graph");
}

/* The viewport and the Play panel side by side over the Console. */
#define PLAY_LAYOUT                                                                      \
    "Split=Y\n"                                                                          \
    "  DockNode      ID=0x00000007 Parent=0xC4128935 SizeRef=1600,470 Split=X\n"         \
    "    DockNode    ID=0x00000001 Parent=0x00000007 SizeRef=1080,470 CentralNode=1\n"   \
    "    DockNode    ID=0x00000004 Parent=0x00000007 SizeRef=520,470\n"                  \
    "  DockNode      ID=0x00000002 Parent=0xC4128935 SizeRef=1600,348\n"

/* Play mode: the child runs the game (see shot_play_running). */
static bool play_running(const KlyEditor *ed) {
    KlyPlayState s = kly_editor_play_state(ed);
    return (s == KLY_PLAY_RUNNING && kly_editor_play_frames(ed) > 4) || s == KLY_PLAY_FAILED || s == KLY_PLAY_CRASHED;
}

static void shot_play_running(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Play", 4 }, { "Console", 2 }, { NULL, 0 } };
    write_layout(c, PLAY_LAYOUT, wins);
    /* the play child: this executable again (play_child_exe unset), caught
     * before main by docs_ship.c's constructor; KLY_DOCS_PLAY_CHILD to use
     * another (a klyto-editor) */
    const char *child = getenv("KLY_DOCS_PLAY_CHILD");
    Ed e;
    if (!open_ext(c, &e, "gameplay-play-running", child)) { c->failed++; editor_close(&e); return; }
    show_only(&e, wins);
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    need(c, kly_editor_play_start(e.ed), "play start");
    for (int i = 0; i < 3000 && !play_running(e.ed); ++i) {
        editor_frames(&e, 1);
        kly_thread_sleep_ms(20);
    }
    KlyPlayState s = kly_editor_play_state(e.ed);
    fprintf(stderr, "gameplay-play-running: %s %s\n%s\n", kly_play_state_name(s), kly_editor_play_error(e.ed),
            kly_editor_play_crash_report(e.ed));
    need(c, s == KLY_PLAY_RUNNING, "play running");
    /* the Watch list: whether the swing door plays, and the greeter's position */
    kly_editor_play_watch_add(e.ed, 5350631499571922192ull, "KlyAnimPlayer", "playing");
    kly_editor_play_watch_add(e.ed, 5350631499571922176ull, "KlyTransform", "pos");
    /* let the game run a while: assets stream in, the profiler fills */
    for (int i = 0; i < 1500 && s == KLY_PLAY_RUNNING && kly_editor_play_ticks(e.ed) < 300; ++i) {
        editor_frames(&e, 1);
        kly_thread_sleep_ms(20);
    }
    fprintf(stderr, "gameplay-play-running: %llu ticks, %llu frames\n", (unsigned long long)kly_editor_play_ticks(e.ed),
            (unsigned long long)kly_editor_play_frames(e.ed));
    if (s == KLY_PLAY_RUNNING) editor_capture(c, &e, "gameplay-play-running");
    kly_editor_play_stop(e.ed);
    editor_frames(&e, 4);
    editor_close(&e);
}

/* Record a few seconds, then Replay: the Play panel's status says the
 * replay verified (gameplay/replays). */
static bool replay_reported(const KlyEditor *ed) {
    const char *st = kly_editor_play_replay_status(ed);
    KlyPlayState s = kly_editor_play_state(ed);
    return strstr(st, "verified") || strstr(st, "diverged") || strstr(st, "could not") || s == KLY_PLAY_FAILED ||
           s == KLY_PLAY_CRASHED || s == KLY_PLAY_STOPPED;
}

static void cam_at(Ed *e, KlyVec3 eye, KlyVec3 at);

static void shot_replay_verified(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Play", 4 }, { "Console", 2 }, { NULL, 0 } };
    write_layout(c, PLAY_LAYOUT, wins);
    const char *child = getenv("KLY_DOCS_PLAY_CHILD");
    Ed e;
    if (!open_ext(c, &e, "gameplay-replay-verified", child)) { c->failed++; editor_close(&e); return; }
    show_only(&e, wins);
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    /* Record: three seconds of play */
    need(c, kly_editor_play_record(e.ed), "record");
    for (int i = 0; i < 3000 && !play_running(e.ed); ++i) {
        editor_frames(&e, 1);
        kly_thread_sleep_ms(20);
    }
    need(c, kly_editor_play_state(e.ed) == KLY_PLAY_RUNNING, "recording running");
    for (int i = 0; i < 1500 && kly_editor_play_state(e.ed) == KLY_PLAY_RUNNING && kly_editor_play_ticks(e.ed) < 180; ++i) {
        editor_frames(&e, 1);
        kly_thread_sleep_ms(20);
    }
    kly_editor_play_stop(e.ed);
    for (int i = 0; i < 500 && kly_editor_play_state(e.ed) != KLY_PLAY_STOPPED; ++i) {
        editor_frames(&e, 1);
        kly_thread_sleep_ms(20);
    }
    need(c, kly_editor_play_has_recording(e.ed), "a recording");
    /* Replay it to its end */
    need(c, kly_editor_play_replay(e.ed), "replay");
    for (int i = 0; i < 6000 && !replay_reported(e.ed); ++i) {
        editor_frames(&e, 1);
        kly_thread_sleep_ms(20);
    }
    const char *st = kly_editor_play_replay_status(e.ed);
    fprintf(stderr, "gameplay-replay-verified: %s\n", st);
    need(c, strstr(st, "Replay verified") != NULL, "replay verified");
    /* stopped: Play, Record and Replay show again under the status, and
     * the viewport the furnished Entrance Hall (the greeter, the crate,
     * the furniture) from near its door */
    kly_editor_play_stop(e.ed);
    for (int i = 0; i < 500 && kly_editor_play_state(e.ed) != KLY_PLAY_STOPPED; ++i) {
        editor_frames(&e, 1);
        kly_thread_sleep_ms(20);
    }
    st = kly_editor_play_replay_status(e.ed);
    need(c, strstr(st, "Replay verified") != NULL, "the status kept after stopping");
    cam_at(&e, kly_v3(16.0f, 2.2f, 18.0f), kly_v3(7.0f, 0.9f, 9.0f));
    editor_frames(&e, 6);
    if (strstr(st, "Replay verified")) editor_capture(c, &e, "gameplay-replay-verified");
    editor_close(&e);
}

/* ---- scripts: the bobbing crate of gameplay/first-module ---- */

#define BOBBER_GUID 7310000000000000001ull
#define HALL_ZONE "/worlds/Main/zones/x+0000.y+0000.z+0000.kzone"

/* The camera at `eye` looking at `at` (zone-local; yaw 0 looks down -Z). */
static void cam_at(Ed *e, KlyVec3 eye, KlyVec3 at) {
    KlyVec3 d = kly_v3_sub(at, eye);
    cam(e, eye, atan2f(-d.x, -d.z), atan2f(d.y, sqrtf(d.x * d.x + d.z * d.z)));
}

/* The example's copy with the bobbing crate in the Entrance Hall (with its
 * Bobber when `script` is set: scripts/Bobber.c from the manual's snippet,
 * its first `;` after base_y taken out when `broken`). Returns the zone
 * file as it was, for scripts_restore. */
static char *scripts_setup(Ctx *c, bool script, bool broken) {
    char path[1200];
    snprintf(path, sizeof path, "%s" HALL_ZONE, c->example);
    size_t n;
    char *old = kly_fs_read(path, &n);
    if (!old) return NULL;
    KlyStrBuf z = { 0 };
    kly_sb_append_c(&z, old);
    kly_sb_append_c(&z, "entity 7310000000000000001 {\n"
                        "    KlyName name=\"bobbing crate\"\n"
                        "    KlyTransform { pos 15.0 0.7 19.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                        "    KlyStaticMesh asset=8614101272992829041 mesh=0\n"
                        "    KlyDynamic\n");
    if (script) kly_sb_append_c(&z, "    Bobber height=0.5 period=2.0\n");
    kly_sb_append_c(&z, "}\n");
    kly_fs_write(path, kly_sb_cstr(&z), strlen(kly_sb_cstr(&z)));
    kly_sb_free(&z);
    if (script) {
        size_t sn;
        char *src = kly_fs_read("docs/manual/snippets/gameplay-bobber.c", &sn);
        KlyStrBuf out = { 0 };
        bool in = false;
        for (char *line = src; line && *line;) {
            char *end = strchr(line, '\n');
            size_t len = end ? (size_t)(end - line) : strlen(line);
            if (!strncmp(line, "// [script]", 11)) in = true;
            else if (!strncmp(line, "// [/script]", 12)) in = false;
            else if (in) {
                char buf[512];
                snprintf(buf, sizeof buf, "%.*s\n", (int)len, line);
                char *semi = broken ? strstr(buf, "pos.y;") : NULL;
                if (semi && strstr(buf, "base_y =")) semi[5] = ' ';
                kly_sb_append_c(&out, buf);
            }
            line = end ? end + 1 : NULL;
        }
        snprintf(path, sizeof path, "%s/scripts/Bobber.c", c->example);
        kly_fs_write(path, kly_sb_cstr(&out), strlen(kly_sb_cstr(&out)));
        kly_sb_free(&out);
        kly_free(src);
    }
    return old;
}

static void scripts_restore(Ctx *c, char *old) {
    char path[1200];
    snprintf(path, sizeof path, "%s/scripts/Bobber.c", c->example);
    kly_fs_remove(path);
    if (!old) return;
    snprintf(path, sizeof path, "%s" HALL_ZONE, c->example);
    kly_fs_write(path, old, strlen(old));
    kly_free(old);
}

/* Waits until the scripts module has built (or failed), up to a few minutes. */
static void scripts_wait(Ed *e) {
    for (int i = 0; i < 9000; ++i) {
        editor_frames(e, 1);
        if (kly_editor_module_count(e->ed) && !kly_editor_modules_busy(e->ed)) break;
        kly_thread_sleep_ms(20);
    }
    editor_frames(e, 6);
}

/* Opens the copy with `wins`, the crate selected, the camera on it. */
static bool scripts_open(Ctx *c, Ed *e, const char *name, const Win *wins, const char *layout) {
    write_layout(c, layout, wins);
    if (!open_with(c, e, name, NULL, false)) return false;
    show_only(e, wins);
    kly_editor_set_active_zone(e->ed, "Main", kly_iv3(0, 0, 0));
    scripts_wait(e);
    KlyEntity crate = kly_entity_by_guid(kly_editor_ecs(e->ed), BOBBER_GUID);
    if (crate) kly_editor_select(e->ed, crate);
    cam_at(e, kly_v3(11.5f, 2.4f, 24.5f), kly_v3(15.0f, 1.0f, 19.0f));
    editor_frames(e, 4);
    return crate != 0;
}

static void shot_code_panel(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Outliner", 3 }, { "Inspector", 4 }, { "Code", 2 }, { NULL, 0 } };
    char *old = scripts_setup(c, true, false);
    Ed e;
    if (!scripts_open(c, &e, "gameplay-code-panel", wins, MAIN_LAYOUT)) {
        c->failed++;
        editor_close(&e);
        scripts_restore(c, old);
        return;
    }
    need(c, kly_component_lookup(kly_editor_ecs(e.ed), "Bobber") != 0, "Bobber built");
    char path[1200];
    snprintf(path, sizeof path, "%s/scripts/Bobber.c", c->example);
    need(c, kly_editor_code_open(e.ed, path, 6), "open Bobber.c");
    editor_frames(&e, 6);
    editor_capture(c, &e, "gameplay-code-panel");
    editor_close(&e);
    scripts_restore(c, old);
}

static void shot_new_script(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Outliner", 3 }, { "Inspector", 4 }, { "Console", 2 }, { NULL, 0 } };
    char *old = scripts_setup(c, false, false);
    Ed e;
    if (!scripts_open(c, &e, "gameplay-new-script", wins, MAIN_LAYOUT)) {
        c->failed++;
        editor_close(&e);
        scripts_restore(c, old);
        return;
    }
    /* Add Component, then New Script... (the popup stays open as the name
     * field), and the name typed in */
    KlyEditorRect r;
    need(c, kly_editor_ui_find(e.ed, "Add Component", &r), "Add Component");
    kly_editor_ui_click(e.ed, r.x + r.w * 0.5f, r.y + r.h * 0.5f, false);
    editor_frames(&e, 4); /* open, past its first (appearing) frames */
    need(c, kly_editor_ui_find(e.ed, "New Script...", &r), "New Script...");
    kly_editor_ui_click(e.ed, r.x + r.w * 0.5f, r.y + r.h * 0.5f, false);
    editor_frames(&e, 4);
    need(c, e.ed->new_script_mode, "New Script mode");
    kly_editor_ui_type(e.ed, "Bobber"); /* over the selected NewScript */
    mouse(&e, 1500, 860);
    editor_frames(&e, 4);
    editor_capture(c, &e, "gameplay-new-script");
    editor_close(&e);
    scripts_restore(c, old);
}

/* File > New Script...: the dialog with Header (.h) picked and the name
 * score typed (gameplay/components; walkthrough/gameplay makes jac.h the
 * same way). Not created. */
static void shot_new_script_dialog(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Outliner", 3 }, { "Inspector", 4 }, { "Code", 2 }, { NULL, 0 } };
    char *old = scripts_setup(c, false, false);
    Ed e;
    if (!scripts_open(c, &e, "gameplay-new-script-dialog", wins, MAIN_LAYOUT)) {
        c->failed++;
        editor_close(&e);
        scripts_restore(c, old);
        return;
    }
    kly_editor_new_script_dialog(e.ed, true);
    editor_frames(&e, 4);
    kly_editor_ui_type(e.ed, "score"); /* over the selected default name */
    editor_frames(&e, 2);
    mouse(&e, 1500, 860);
    editor_frames(&e, 4);
    need(c, e.ed->new_source_open, "the New Script dialog");
    editor_capture(c, &e, "gameplay-new-script-dialog");
    editor_close(&e);
    scripts_restore(c, old);
}

static void shot_problems(Ctx *c) {
    static const Win wins[] = { { "Code", 1 }, { "Outliner", 3 }, { "Inspector", 4 }, { "Problems", 2 }, { NULL, 0 } };
    char *old = scripts_setup(c, true, true);
    Ed e;
    if (!scripts_open(c, &e, "gameplay-problems", wins, MAIN_LAYOUT)) {
        c->failed++;
        editor_close(&e);
        scripts_restore(c, old);
        return;
    }
    uint32_t errors = 0;
    kly_editor_problem_count(e.ed, &errors);
    need(c, errors > 0, "a compile error");
    char path[1200];
    snprintf(path, sizeof path, "%s/scripts/Bobber.c", c->example);
    need(c, kly_editor_code_open(e.ed, path, 16), "open Bobber.c");
    editor_frames(&e, 6);
    editor_capture(c, &e, "gameplay-problems");
    editor_close(&e);
    scripts_restore(c, old);
}

static bool ext_ready;
static void ensure_extension(Ctx *c) {
    if (!ext_ready) ext_ready = build_extension();
    need(c, ext_ready, "building the example extension");
}

static void shot_ext_panel_entry(Ctx *c) { ensure_extension(c); shot_extensions_panel(c); }
static void shot_quest_browser_entry(Ctx *c) { ensure_extension(c); shot_quest_browser(c); }
static void shot_quest_graph_entry(Ctx *c) { ensure_extension(c); shot_quest_graph(c); }
static void shot_quest_graph_alone_entry(Ctx *c) {
    if (wanted(c, "gameplay-quest-graph-error")) return;
    ensure_extension(c);
    shot_quest_graph(c);
}

/* ---- prefabs (gameplay/prefabs) ---- */

/* Two crates stacked in the Entrance Hall: "crate_stack" with "lid" (a
 * smaller crate) as its child. Returns the bottom one, 0 on failure. */
static KlyEntity crate_stack(Ctx *c, Ed *e) {
    KlyAssetDb *db = kly_editor_assets(e->ed);
    uint64_t crate = db ? kly_assets_find(db, "kit/crate.gltf") : 0;
    need(c, crate != 0, "kit/crate.gltf");
    if (!crate) return 0;
    kly_editor_set_active_zone(e->ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(e, 3);
    KlyEcs *ecs = kly_editor_ecs(e->ed);
    KlyEntity base = kly_editor_place_asset(e->ed, crate, kly_v3(14.0f, 0.2f, 15.0f));
    KlyEntity lid = kly_editor_place_asset(e->ed, crate, kly_v3(14.0f, 1.2f, 15.0f));
    need(c, base && lid, "the crates");
    if (!base || !lid) return 0;
    kly_entity_set_name(ecs, base, "crate_stack");
    kly_entity_set_name(ecs, lid, "lid");
    kly_editor_reparent(e->ed, lid, base);
    KlyUndoStack *u = kly_editor_undo_stack(e->ed);
    KlyVec3 at = kly_v3(0, 0.8f, 0), size = kly_v3(0.6f, 0.6f, 0.6f);
    KlyQuat turn = kly_quat_axis_angle(kly_v3(0, 1, 0), 0.4f);
    kly_undo_set_field(u, lid, KLY_ID(KlyTransform), "pos", &at);
    kly_undo_set_field(u, lid, KLY_ID(KlyTransform), "scale", &size);
    kly_undo_set_field(u, lid, KLY_ID(KlyTransform), "rot", &turn);
    editor_frames(e, 3);
    return base;
}

/* Rendered frames until the placed meshes are resident. */
static void prefab_settle(Ed *e) {
    uint8_t *px = kly_alloc((size_t)e->w * e->h * 4);
    for (int i = 0; i < 6; ++i) {
        kly_editor_assets_wait(e->ed);
        kly_editor_wait_resident(e->ed);
        for (int k = 0; k < 4; ++k) {
            editor_frames(e, 1);
            kly_editor_render_offscreen(e->ed, px);
        }
    }
    kly_free(px);
}

static void prefabs_cleanup(Ctx *c) {
    char path[1200];
    snprintf(path, sizeof path, "%s/assets/prefabs", c->example);
    kly_fs_remove_tree(path);
}

/* Outliner > Create Prefab...: the dialog over the editor, for the crate
 * stack, its path filled in. */
static void shot_prefab_create(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Outliner", 3 }, { "Inspector", 4 }, { "Assets", 2 }, { NULL, 0 } };
    write_layout(c, MAIN_LAYOUT, wins);
    Ed e;
    if (!open_with(c, &e, "gameplay-prefabs-create", NULL, false)) {
        c->failed++;
        editor_close(&e);
        write_layout(c, NULL, NULL);
        return;
    }
    show_only(&e, wins);
    KlyEntity base = crate_stack(c, &e);
    if (base) {
        kly_editor_select(e.ed, base);
        cam_at(&e, kly_v3(17.5f, 2.4f, 19.5f), kly_v3(13.5f, 0.8f, 15.0f));
        editor_frames(&e, 3);
        ed_prefab_create_dialog(e.ed, base);
        editor_frames(&e, 4);
        mouse(&e, 1500, 860);
        need(c, kly_editor_ui_find(e.ed, "prefab.create", NULL), "the Create Prefab dialog");
        prefab_settle(&e);
        editor_capture(c, &e, "gameplay-prefabs-create");
    }
    editor_close(&e);
    write_layout(c, NULL, NULL);
    prefabs_cleanup(c);
}

/* A second instance of the crate stack, its lid turned the other way: the
 * Inspector's prefab bar on the lid, the overridden rotation with its
 * revert arrow; the prefab in the Assets panel below. */
static void shot_prefab_override(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Outliner", 3 }, { "Inspector", 4 }, { "Assets", 2 }, { NULL, 0 } };
    write_layout(c, MAIN_LAYOUT, wins);
    Ed e;
    if (!open_with(c, &e, "gameplay-prefabs-override", NULL, false)) {
        c->failed++;
        editor_close(&e);
        write_layout(c, NULL, NULL);
        return;
    }
    show_only(&e, wins);
    KlyEntity base = crate_stack(c, &e);
    uint64_t prefab = 0;
    if (base) need(c, kly_editor_create_prefab(e.ed, base, "prefabs/crate_stack", &prefab), "Create Prefab");
    KlyEntity inst = prefab ? kly_editor_place_prefab(e.ed, prefab, kly_v3(12.0f, 0.2f, 15.5f)) : 0;
    need(c, inst != 0, "the second instance");
    if (inst) {
        KlyEcs *ecs = kly_editor_ecs(e.ed);
        KlyEntity out[4];
        KlyEntity lid = kly_prefab_members(ecs, inst, out, 4) > 1 ? out[1] : 0;
        need(c, lid != 0, "the instance's lid");
        if (lid) {
            KlyQuat turned = kly_quat_axis_angle(kly_v3(0, 1, 0), -0.5f);
            kly_undo_set_field(kly_editor_undo_stack(e.ed), lid, KLY_ID(KlyTransform), "rot", &turned);
            kly_editor_select(e.ed, lid);
        }
        KlyEditorRect r;
        kly_editor_assets_wait(e.ed);
        editor_frames(&e, 70); /* the panel lists the new folder */
        if (kly_editor_ui_find(e.ed, "assets.folder.prefabs", &r)) {
            kly_editor_ui_click(e.ed, r.x + r.w * 0.5f, r.y + r.h * 0.5f, true);
            editor_frames(&e, 4);
        }
        kly_editor_select(e.ed, lid);
        cam_at(&e, kly_v3(17.0f, 2.4f, 19.5f), kly_v3(13.0f, 0.8f, 15.2f));
        mouse(&e, 1500, 860);
        editor_frames(&e, 4);
        need(c, kly_editor_ui_find(e.ed, "inspector.revert.KlyTransform.rot", NULL), "the revert arrow");
        prefab_settle(&e);
        editor_capture(c, &e, "gameplay-prefabs-override");
    }
    editor_close(&e);
    write_layout(c, NULL, NULL);
    prefabs_cleanup(c);
}

const Shot docs_gameplay_shots[] = {
    { "gameplay-code-panel", shot_code_panel },
    { "gameplay-new-script", shot_new_script },
    { "gameplay-problems", shot_problems },
    { "gameplay-extensions-panel", shot_ext_panel_entry },
    { "gameplay-quest-browser", shot_quest_browser_entry },
    { "gameplay-quest-graph-error", shot_quest_graph_entry }, /* writes -error and gameplay-quest-graph */
    { "gameplay-quest-graph", shot_quest_graph_alone_entry },
    { "gameplay-play-running", shot_play_running },
    { "gameplay-new-script-dialog", shot_new_script_dialog },
    { "gameplay-replay-verified", shot_replay_verified },
    { "gameplay-prefabs-create", shot_prefab_create },
    { "gameplay-prefabs-override", shot_prefab_override },
    { NULL, NULL },
};
