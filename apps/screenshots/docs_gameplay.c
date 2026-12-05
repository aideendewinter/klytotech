/* klyto-screenshots --set docs: the shots of docs/manual/gameplay/ (framed as docs/manual/images/WANTED-gameplay.md describes). */
#include "shots.h"
#include "kly/editor_ext.h"
#include "kly/editor_play.h"
#include "kly/fs.h"
#include "kly/graph.h"
#include "kly/mem.h"
#include "kly/platform.h"
#include "kly/thread.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The example extension, built for these shots (zig build installs it in
 * <prefix>/extensions; the screenshot step doesn't build it). */
#define EXT_PREFIX "/tmp/klyto-docs-ext/zig-out"
#define EXT_DIR EXT_PREFIX "/extensions"
#define SHORT_COPY "/tmp/klyto-docs"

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
static bool open_ext(Ctx *c, Ed *e, const char *name, const char *play_child) {
    memset(e, 0, sizeof *e);
    e->w = 1600, e->h = 900;
    e->rhi = kly_editor_rhi_create(0, false);
    if (!e->rhi) return false;
    snprintf(e->cfg, sizeof e->cfg, "%s/.klyto/screenshots-%s", c->example, name);
    kly_fs_mkdirs(e->cfg);
    static const char *dirs[] = { EXT_DIR };
    e->ed = kly_editor_create(&(KlyEditorDesc){ .config_dir = e->cfg, .rhi = e->rhi, .extension_dirs = dirs,
                                                .extension_dir_count = 1, .play_child_exe = play_child });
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

static void shot_console_unknown(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Outliner", 3 }, { "Inspector", 4 }, { "Console", 2 }, { NULL, 0 } };
    /* a copy at a short path: the warnings name the zone files */
    kly_fs_remove_tree(SHORT_COPY);
    copy_tree(c->example, SHORT_COPY "/jac");
    write_layout_at(SHORT_COPY "/jac", MAIN_LAYOUT, wins);
    Ed e;
    memset(&e, 0, sizeof e);
    e.w = 1600, e.h = 900;
    e.rhi = kly_editor_rhi_create(0, false);
    snprintf(e.cfg, sizeof e.cfg, "%s", SHORT_COPY "/config");
    kly_fs_mkdirs(e.cfg);
    if (e.rhi) e.ed = kly_editor_create(&(KlyEditorDesc){ .config_dir = e.cfg, .rhi = e.rhi });
    if (!e.ed || !kly_editor_open_project(e.ed, SHORT_COPY "/jac")) {
        c->failed++;
        editor_close(&e);
        kly_fs_remove_tree(SHORT_COPY);
        return;
    }
    kly_editor_assets_wait(e.ed);
    show_only(&e, wins);
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 2);
    KlyEntity g = kly_entity_by_guid(kly_editor_ecs(e.ed), GREETER_GUID);
    need(c, g != 0, "greeter");
    if (g) kly_editor_select(e.ed, g);
    editor_frames(&e, 4);
    editor_capture(c, &e, "gameplay-console-unknown");
    editor_close(&e);
    kly_fs_remove_tree(SHORT_COPY);
}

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

const Shot docs_gameplay_shots[] = {
    { "gameplay-console-unknown", shot_console_unknown },
    { "gameplay-extensions-panel", shot_ext_panel_entry },
    { "gameplay-quest-browser", shot_quest_browser_entry },
    { "gameplay-quest-graph-error", shot_quest_graph_entry }, /* writes -error and gameplay-quest-graph */
    { "gameplay-quest-graph", shot_quest_graph_alone_entry },
    { "gameplay-play-running", shot_play_running },
    { NULL, NULL },
};
