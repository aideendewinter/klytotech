/* klyto-screenshots --set docs: the shots of docs/manual/editor/ (framed as docs/manual/images/WANTED-editor.md describes). */
#include "shots.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/editor_links.h"
#include "kly/fs.h"
#include "kly/mem.h"
#include "kly/platform.h"
#include "kly/sound.h"
#include "kly/world.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define PORTAL_GUID 5350631499571921664ull /* portal_to_meadow, in the Entrance Hall */
#define MEADOW "w:Outdoors/x+0000.y+0000.z+0000"

static void fail(Ctx *c, Ed *e) {
    c->failed++;
    editor_close(e);
}

static void need(Ctx *c, bool ok, const char *what) {
    if (ok) return;
    fprintf(stderr, "klyto-screenshots: %s failed\n", what);
    c->failed++;
}

/* The camera at `eye` looking at `at` (zone-local; yaw 0 looks down -Z). */
static void cam_at(Ed *e, KlyVec3 eye, KlyVec3 at) {
    KlyVec3 d = kly_v3_sub(at, eye);
    float yaw = atan2f(-d.x, -d.z), pitch = atan2f(d.y, sqrtf(d.x * d.x + d.z * d.z));
    cam(e, eye, yaw, pitch);
}

typedef struct Win { const char *name; unsigned dock; } Win;

/* The project's start zone in the example's copy, for one open (as in
 * docs_worlds.c): Outdoors shots open there directly. */
static char *start_swap(Ctx *c, const char *fqid) {
    char path[1200];
    snprintf(path, sizeof path, "%s/project.kproj", c->example);
    size_t n;
    char *old = kly_fs_read(path, &n);
    if (!old || !fqid) return old;
    KlyStrBuf s = { 0 };
    const char *at = strstr(old, "\nstart \"");
    if (at) {
        const char *end = strchr(at + 1, '\n');
        char head[4096];
        snprintf(head, sizeof head, "%.*s\nstart \"%s\"", (int)(at - old), old, fqid);
        kly_sb_append_c(&s, head);
        if (end) kly_sb_append_c(&s, end);
        kly_fs_write(path, kly_sb_cstr(&s), strlen(kly_sb_cstr(&s)));
    }
    kly_sb_free(&s);
    return old;
}

static void start_restore(Ctx *c, char *old) {
    if (!old) return;
    char path[1200];
    snprintf(path, sizeof path, "%s/project.kproj", c->example);
    kly_fs_write(path, old, strlen(old));
    kly_free(old);
}

/* Opens the example with a layout of its own (Dear ImGui's docking ini in
 * the project's .klyto/editor_layout.kdl, written first): `nodes` are the
 * [Docking][Data] lines under the dock space (1600 x 818 at y 54), `wins`
 * the panels shown and their nodes (the last of a node in front); every
 * other panel is closed. NULL nodes: the default layout. `start`: the zone
 * the editor opens on (a fully qualified ID), NULL for the project's. */
static bool open_at(Ctx *c, Ed *e, const char *name, const char *start, const char *nodes, const Win *wins) {
    char path[1200];
    snprintf(path, sizeof path, "%s/.klyto/editor_layout.kdl", c->example);
    kly_fs_remove(path);
    if (nodes) {
        KlyStrBuf ini = { 0 };
        int order[64] = { 0 };
        for (const Win *w = wins; w->name; ++w) {
            char buf[256];
            snprintf(buf, sizeof buf, "[Window][%s]\nPos=0,54\nSize=400,400\nCollapsed=0\nDockId=0x%08X,%d\n\n", w->name,
                     w->dock, order[w->dock & 63]++);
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
        snprintf(dir, sizeof dir, "%s/.klyto", c->example);
        kly_fs_mkdirs(dir);
        kly_fs_write(path, kly_sb_cstr(&kdl), strlen(kly_sb_cstr(&kdl)));
        kly_sb_free(&ini);
        kly_sb_free(&kdl);
    }
    char *kproj = start ? start_swap(c, start) : NULL;
    bool opened = editor_open(c, e, name, 1600, 900);
    start_restore(c, kproj);
    if (!opened) return false;
    if (nodes) {
        kly_vec_foreach(EdPanel, p, &e->ed->panels) p->open = false;
        for (const Win *w = wins; w->name; ++w) kly_editor_show_panel(e->ed, w->name, true);
    }
    editor_frames(e, 3);
    return true;
}

static void mouse(Ed *e, float x, float y) {
    KlyEvent ev = { .type = KLY_EVENT_MOUSE_MOTION };
    ev.motion.x = x;
    ev.motion.y = y;
    kly_editor_feed(e->ed, &ev);
    editor_frames(e, 2);
}

/* `notches` of the mouse wheel at (x, y) (negative: towards the user, scrolls down). */
static void wheel(Ed *e, float x, float y, float notches) {
    mouse(e, x, y);
    KlyEvent ev = { .type = KLY_EVENT_MOUSE_WHEEL };
    ev.wheel.y = notches;
    kly_editor_feed(e->ed, &ev);
    editor_frames(e, 3);
}

/* The editor loads terrain tiles round the active zone only while the
 * Terrain panel draws: show it a few frames (closed again unless `keep`). */
static void load_terrain(Ed *e, bool keep) {
    kly_editor_show_panel(e->ed, "Terrain", true);
    editor_frames(e, 4);
    if (!keep) kly_editor_show_panel(e->ed, "Terrain", false);
    editor_frames(e, 2);
}

/* Frames that are also rendered (thumbnails, previews and terrain tiles
 * are made while frames render). */
static void render_frames(Ed *e, int n) {
    uint8_t *px = kly_alloc((size_t)e->w * e->h * 4);
    for (int i = 0; i < n; ++i) {
        editor_frames(e, 1);
        kly_editor_render_offscreen(e->ed, px);
    }
    kly_free(px);
}

static void settle(Ed *e) {
    for (int i = 0; i < 4; ++i) {
        kly_editor_wait_resident(e->ed);
        editor_frames(e, 4);
    }
}

static void select_guid(Ctx *c, Ed *e, uint64_t guid, const char *what) {
    KlyEntity ent = kly_entity_by_guid(kly_editor_ecs(e->ed), guid);
    need(c, ent != 0, what);
    if (ent) kly_editor_select(e->ed, ent);
    editor_frames(e, 3);
}

/* ---- layouts (1600 x 818 dock space) ---- */

/* The viewport (node 1) beside a panel on the right (node 2). */
#define RIGHT_LAYOUT                                                                      \
    "Split=X\n"                                                                           \
    "  DockNode      ID=0x00000001 Parent=0xC4128935 SizeRef=1040,818 CentralNode=1\n"    \
    "  DockNode      ID=0x00000002 Parent=0xC4128935 SizeRef=560,818\n"

/* The viewport (node 1) above a panel along the bottom (node 2). */
#define BOTTOM_LAYOUT                                                                     \
    "Split=Y\n"                                                                           \
    "  DockNode      ID=0x00000001 Parent=0xC4128935 SizeRef=1600,470 CentralNode=1\n"    \
    "  DockNode      ID=0x00000002 Parent=0xC4128935 SizeRef=1600,348\n"

/* The viewport (1) and a panel on the right (3) above a panel along the bottom (2). */
#define CORNER_LAYOUT                                                                        \
    "Split=Y\n"                                                                              \
    "  DockNode      ID=0x00000005 Parent=0xC4128935 SizeRef=1600,500 Split=X\n"             \
    "    DockNode    ID=0x00000001 Parent=0x00000005 SizeRef=1080,500 CentralNode=1\n"       \
    "    DockNode    ID=0x00000003 Parent=0x00000005 SizeRef=520,500\n"                      \
    "  DockNode      ID=0x00000002 Parent=0xC4128935 SizeRef=1600,318\n"

/* A panel on the left (3), the viewport (1), a panel on the right (4). */
#define THREE_LAYOUT                                                                         \
    "Split=X\n"                                                                              \
    "  DockNode      ID=0x00000005 Parent=0xC4128935 SizeRef=1120,818 Split=X\n"             \
    "    DockNode    ID=0x00000003 Parent=0x00000005 SizeRef=340,818\n"                      \
    "    DockNode    ID=0x00000001 Parent=0x00000005 SizeRef=780,818 CentralNode=1\n"        \
    "  DockNode      ID=0x00000004 Parent=0xC4128935 SizeRef=480,818\n"

/* The Entrance Hall seen from its south-east corner. */
static void hall_view(Ed *e) { cam_at(e, kly_v3(19.0f, 3.2f, 23.0f), kly_v3(14.0f, 1.0f, 14.0f)); }

/* The portal to the Meadow, seen from the south-east. */
static void portal_view(Ed *e) { cam_at(e, kly_v3(13.5f, 2.2f, 25.5f), kly_v3(10, 1.4f, 20)); }

/* ---- the editor window ---- */

static void shot_layout(Ctx *c) {
    Ed e;
    if (!open_at(c, &e, "editor-layout", NULL, NULL, NULL)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 3);
    select_guid(c, &e, PORTAL_GUID, "portal_to_meadow");
    portal_view(&e);
    mouse(&e, 800, 450);
    settle(&e);
    editor_capture(c, &e, "editor-layout");
    editor_close(&e);
}

/* A menu of the menu bar open over the default layout. */
static void menu_shot(Ctx *c, const char *name, const char *menu) {
    Ed e;
    if (!open_at(c, &e, name, NULL, NULL, NULL)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 3);
    hall_view(&e);
    settle(&e);
    need(c, click(&e, menu), menu);
    editor_frames(&e, 3);
    editor_capture(c, &e, name);
    editor_close(&e);
}

static void shot_menus(Ctx *c) { menu_shot(c, "editor-menus", "File"); }
static void shot_shortcuts(Ctx *c) { menu_shot(c, "editor-shortcuts", "Tools"); }
static void shot_undo(Ctx *c) { menu_shot(c, "editor-undo", "Edit"); }

/* The History panel after a few edits, the last one undone. */
static void shot_history(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Outliner", 3 }, { "History", 4 }, { NULL, 0 } };
    Ed e;
    if (!open_at(c, &e, "editor-history", NULL, THREE_LAYOUT, wins)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 3);
    KlyEntity lamp = kly_editor_create_entity(e.ed, "Lantern", kly_v3(14.0f, 1.0f, 14.0f));
    need(c, lamp != 0, "create Lantern");
    kly_editor_select(e.ed, lamp);
    kly_editor_drag_selected(e.ed, 0, 2.0f, true);
    need(c, kly_editor_rename_entity(e.ed, lamp, "Hall Lantern"), "rename Lantern");
    kly_editor_drag_selected(e.ed, 2, -1.0f, true);
    need(c, kly_editor_undo(e.ed), "undo the last move");
    hall_view(&e);
    mouse(&e, 900, 860);
    settle(&e);
    editor_capture(c, &e, "editor-history");
    editor_close(&e);
}

static void shot_about(Ctx *c) {
    Ed e;
    if (!open_at(c, &e, "editor-about", NULL, NULL, NULL)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 3);
    hall_view(&e);
    settle(&e);
    kly_editor_show_about(e.ed, true);
    editor_frames(&e, 4);
    mouse(&e, 60, 880);
    editor_capture(c, &e, "editor-about");
    editor_close(&e);
}

/* ---- building the scene ---- */

static void shot_viewport(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { NULL, 0 } };
    Ed e;
    if (!open_at(c, &e, "editor-viewport", NULL, "CentralNode=1\n", wins)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 3);
    select_guid(c, &e, PORTAL_GUID, "portal_to_meadow");
    portal_view(&e);
    mouse(&e, 1500, 860);
    settle(&e);
    editor_capture(c, &e, "editor-viewport");
    editor_close(&e);
}

static void shot_outliner(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Outliner", 3 }, { "Inspector", 4 }, { NULL, 0 } };
    Ed e;
    if (!open_at(c, &e, "editor-outliner", NULL, THREE_LAYOUT, wins)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 3);
    select_guid(c, &e, PORTAL_GUID, "portal_to_meadow");
    portal_view(&e);
    mouse(&e, 900, 860);
    settle(&e);
    editor_capture(c, &e, "editor-outliner");
    editor_close(&e);
}

static void shot_inspector(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Outliner", 3 }, { "Inspector", 4 }, { NULL, 0 } };
    Ed e;
    if (!open_at(c, &e, "editor-inspector", NULL, THREE_LAYOUT, wins)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 3);
    select_guid(c, &e, PORTAL_GUID, "portal_to_meadow");
    portal_view(&e);
    mouse(&e, 900, 860);
    settle(&e);
    editor_capture(c, &e, "editor-inspector");
    editor_close(&e);
}

static void shot_assets(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Assets", 2 }, { NULL, 0 } };
    Ed e;
    if (!open_at(c, &e, "editor-assets", NULL,
                 "Split=Y\n"
                 "  DockNode      ID=0x00000001 Parent=0xC4128935 SizeRef=1600,330 CentralNode=1\n"
                 "  DockNode      ID=0x00000002 Parent=0xC4128935 SizeRef=1600,488\n",
                 wins)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    kly_editor_assets_wait(e.ed);
    editor_frames(&e, 3);
    KlyEditorRect r;
    if (kly_editor_ui_find(e.ed, "assets.folder.kit", &r)) {
        kly_editor_ui_click(e.ed, r.x + r.w * 0.5f, r.y + r.h * 0.5f, true);
        editor_frames(&e, 3);
    } else need(c, false, "assets.folder.kit");
    bool crate = false;
    for (int i = 0; i < 20 && !crate; ++i) { /* the folder's tiles appear once it is listed */
        editor_frames(&e, 2);
        crate = click(&e, "asset.kit/crate.gltf");
    }
    need(c, crate, "crate");
    mouse(&e, 800, 300); /* off the tiles: no tooltip */
    for (int i = 0; i < 20; ++i) { /* thumbnails render a few per frame */
        kly_editor_assets_wait(e.ed);
        kly_editor_wait_resident(e.ed);
        render_frames(&e, 4);
    }
    hall_view(&e);
    settle(&e);
    editor_capture(c, &e, "editor-assets");
    editor_close(&e);
}

/* ---- zones, portals ---- */

static void shot_zones(Ctx *c) {
    static const Win wins[] = { { "Viewport", 2 }, { "Zone Map", 3 }, { "Zone Settings", 4 }, { NULL, 0 } };
    Ed e;
    if (!open_at(c, &e, "editor-zones", NULL,
                 "Split=X\n"
                 "  DockNode      ID=0x00000001 Parent=0xC4128935 SizeRef=600,818 Split=Y\n"
                 "    DockNode    ID=0x00000003 Parent=0x00000001 SizeRef=600,400\n"
                 "    DockNode    ID=0x00000004 Parent=0x00000001 SizeRef=600,418\n"
                 "  DockNode      ID=0x00000002 Parent=0xC4128935 SizeRef=1000,818 CentralNode=1\n",
                 wins)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 3);
    kly_editor_show_panel(e.ed, "Zone Map", true);
    editor_frames(&e, 3);
    need(c, click(&e, "Active"), "Active");
    mouse(&e, 1300, 860);
    hall_view(&e);
    settle(&e);
    editor_capture(c, &e, "editor-zones");
    editor_close(&e);
}

static void shot_portals(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Inspector", 3 }, { "Links", 2 }, { NULL, 0 } };
    Ed e;
    if (!open_at(c, &e, "editor-portals", NULL, CORNER_LAYOUT, wins)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 3);
    settle(&e);
    select_guid(c, &e, PORTAL_GUID, "portal_to_meadow");
    mouse(&e, 1500, 880);
    portal_view(&e);
    settle(&e);
    editor_capture(c, &e, "editor-portals");
    editor_close(&e);
}

/* ---- the Outdoors world: terrain, foliage, water, environment ---- */

static bool open_meadow(Ctx *c, Ed *e, const char *name, const char *nodes, const Win *wins) {
    if (!open_at(c, e, name, MEADOW, nodes, wins)) return false;
    kly_editor_set_active_zone(e->ed, "Outdoors", kly_iv3(0, 0, 0));
    editor_frames(e, 3);
    return true;
}

static void shot_terrain(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Terrain", 2 }, { NULL, 0 } };
    Ed e;
    if (!open_meadow(c, &e, "editor-terrain", BOTTOM_LAYOUT, wins)) { fail(c, &e); return; }
    load_terrain(&e, true);
    need(c, click(&e, "terrain.tool.Raise"), "Raise");
    cam_at(&e, kly_v3(30, 16, 78), kly_v3(30, 0, 54));
    settle(&e);
    render_frames(&e, 4);
    mouse(&e, e.ed->vp.x + e.ed->vp.w * 0.45f, e.ed->vp.y + e.ed->vp.h * 0.6f);
    editor_capture(c, &e, "editor-terrain");
    editor_close(&e);
}

static void shot_foliage(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Foliage", 2 }, { NULL, 0 } };
    Ed e;
    if (!open_meadow(c, &e, "editor-foliage", RIGHT_LAYOUT, wins)) { fail(c, &e); return; }
    load_terrain(&e, false);
    need(c, click(&e, "foliage.type.1"), "a foliage type");
    mouse(&e, 1300, 880);
    cam_at(&e, kly_v3(30, 6, 62), kly_v3(14, 1, 34));
    settle(&e);
    render_frames(&e, 4);
    editor_capture(c, &e, "editor-foliage");
    editor_close(&e);
}

/* The Environment panel on the right, scrolled down to Wind and Ocean. */
static void shot_water(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Environment", 2 }, { NULL, 0 } };
    Ed e;
    if (!open_meadow(c, &e, "editor-water", RIGHT_LAYOUT, wins)) { fail(c, &e); return; }
    load_terrain(&e, false);
    kly_editor_show_panel(e.ed, "Environment", true);
    editor_frames(&e, 3);
    KlyEditorRect r;
    if (kly_editor_ui_find(e.ed, "panel.Environment", &r)) {
        for (int i = 0; i < 60; ++i) wheel(&e, r.x + r.w * 0.5f, r.y + r.h * 0.5f, -5.0f);
        /* back up to the Wind header */
        KlyEditorRect h;
        for (int i = 0; i < 40 && kly_editor_ui_find(e.ed, "Wind", &h) && h.y < r.y + 40; ++i)
            wheel(&e, r.x + r.w * 0.5f, r.y + r.h * 0.5f, 1.0f);
    } else need(c, false, "panel.Environment");
    mouse(&e, 500, 880);
    cam_at(&e, kly_v3(41, 3.5f, 63), kly_v3(32, 0, 52)); /* the pond */
    settle(&e);
    render_frames(&e, 4);
    editor_capture(c, &e, "editor-water");
    editor_close(&e);
}

static void shot_environment(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Environment", 2 }, { NULL, 0 } };
    Ed e;
    if (!open_meadow(c, &e, "editor-environment", RIGHT_LAYOUT, wins)) { fail(c, &e); return; }
    load_terrain(&e, false);
    kly_editor_show_panel(e.ed, "Environment", true);
    editor_frames(&e, 3);
    need(c, click(&e, "viewport.sky"), "Sky preview");
    mouse(&e, 500, 880);
    cam_at(&e, kly_v3(32, 6, 80), kly_v3(32, 10, 20));
    settle(&e);
    render_frames(&e, 4);
    editor_capture(c, &e, "editor-environment");
    editor_close(&e);
}

/* ---- tiles, effects, generators ---- */

static void shot_build(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Tileset", 3 }, { "Build", 2 }, { NULL, 0 } };
    Ed e;
    if (!open_at(c, &e, "editor-build", NULL, CORNER_LAYOUT, wins)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 3);
    kly_editor_show_panel(e.ed, "Tileset", true);
    editor_frames(&e, 3);
    need(c, click(&e, "Room"), "Room tool");
    cam_at(&e, kly_v3(16, 14, 34), kly_v3(16, 0, 16));
    settle(&e);
    mouse(&e, e.ed->vp.x + e.ed->vp.w * 0.5f, e.ed->vp.y + e.ed->vp.h * 0.55f);
    editor_capture(c, &e, "editor-build");
    editor_close(&e);
}

static void shot_effects(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Effects", 2 }, { NULL, 0 } };
    Ed e;
    if (!open_at(c, &e, "editor-effects", NULL, RIGHT_LAYOUT, wins)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 3);
    need(c, kly_editor_open_effect(e.ed, 0, "fx/shift_death.kfx"), "open fx/shift_death.kfx");
    kly_editor_effect_preview(e.ed, true, 0.5f);
    mouse(&e, 500, 500);
    hall_view(&e);
    settle(&e);
    render_frames(&e, 4);
    editor_capture(c, &e, "editor-effects");
    editor_close(&e);
}

/* World Settings scrolled to Generators beside Zone Settings, with a
 * generator added to Main (the copy only). */
static void shot_generators(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Zone Settings", 3 }, { "World Settings", 4 }, { NULL, 0 } };
    Ed e;
    if (!open_at(c, &e, "editor-generators", NULL, THREE_LAYOUT, wins)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 3);
    need(c, kly_editor_world_set_generator(e.ed, "Main", "pillars", "pillars=12 size=32.0", false), "generator");
    kly_editor_show_panel(e.ed, "World Settings", true);
    editor_frames(&e, 3);
    KlyEditorRect r;
    if (kly_editor_ui_find(e.ed, "panel.World Settings", &r))
        for (int i = 0; i < 60; ++i) wheel(&e, r.x + r.w * 0.5f, r.y + r.h * 0.5f, -5.0f);
    else need(c, false, "panel.World Settings");
    mouse(&e, 800, 880);
    hall_view(&e);
    settle(&e);
    editor_capture(c, &e, "editor-generators");
    editor_close(&e);
}

/* A short tone (16-bit mono WAV) for the Sound Emitter's sound. */
static void write_tone(const char *path) {
    enum { RATE = 22050, FRAMES = 22050 };
    uint8_t *b = kly_alloc(44 + FRAMES * 2);
    uint32_t h[11] = { 0, 36 + FRAMES * 2, 0, 0, 16, 1u | (1u << 16), RATE, RATE * 2, 2u | (16u << 16), 0, FRAMES * 2 };
    memcpy(&h[0], "RIFF", 4);
    memcpy(&h[2], "WAVE", 4);
    memcpy(&h[3], "fmt ", 4);
    memcpy(&h[9], "data", 4);
    memcpy(b, h, 44);
    for (uint32_t i = 0; i < FRAMES; ++i) {
        int16_t v = (int16_t)(6000.0f * sinf(2.0f * 3.14159265f * 110.0f * (float)i / RATE));
        memcpy(b + 44 + i * 2, &v, 2);
    }
    kly_fs_write(path, b, 44 + FRAMES * 2);
    kly_free(b);
}

/* A Sound Emitter in the Entrance Hall, selected: the Inspector shows its
 * fields, the viewport its min and max distance spheres. The sound and the
 * entity are the shot's own (removed afterwards: other shots don't see
 * them). */
static void shot_sound_emitter(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Outliner", 3 }, { "Inspector", 4 }, { NULL, 0 } };
    char dir[1200], wav[1300];
    snprintf(dir, sizeof dir, "%s/assets/sounds", c->example);
    snprintf(wav, sizeof wav, "%s/hall_hum.wav", dir);
    kly_fs_mkdirs(dir);
    write_tone(wav);
    Ed e;
    if (!open_at(c, &e, "editor-sound-emitter", NULL, THREE_LAYOUT, wins)) {
        fail(c, &e);
        kly_fs_remove_tree(dir);
        return;
    }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    kly_editor_assets_wait(e.ed);
    editor_frames(&e, 3);
    KlyEcs *ecs = kly_editor_ecs(e.ed);
    KlyEntity ent = kly_editor_create_entity(e.ed, "hall_hum", kly_v3(14.0f, 1.2f, 15.0f));
    need(c, ent != 0, "sound emitter entity");
    if (ent) {
        KlySoundEmitter *se = kly_ensure(ecs, ent, KlySoundEmitter);
        *se = (KlySoundEmitter){ .sound = kly_assets_find(kly_editor_assets(e.ed), "sounds/hall_hum.wav"), .bus = KLY_SOUND_AMBIENCE,
                                 .volume = 0.8f, .pitch = 1.0f, .loop = true, .autoplay = true, .spatial = true,
                                 .min_distance = 2.0f, .max_distance = 6.0f };
        need(c, se->sound != 0, "sounds/hall_hum.wav");
        kly_editor_select(e.ed, ent);
    }
    cam_at(&e, kly_v3(19.5f, 3.6f, 23.5f), kly_v3(14.0f, 1.2f, 15.0f));
    mouse(&e, 900, 860);
    settle(&e);
    editor_capture(c, &e, "editor-sound-emitter");
    editor_close(&e);
    kly_fs_remove_tree(dir);
}

const Shot docs_editor_shots[] = {
    { "editor-layout", shot_layout },
    { "editor-menus", shot_menus },
    { "editor-shortcuts", shot_shortcuts },
    { "editor-undo", shot_undo },
    { "editor-history", shot_history },
    { "editor-about", shot_about },
    { "editor-viewport", shot_viewport },
    { "editor-outliner", shot_outliner },
    { "editor-inspector", shot_inspector },
    { "editor-assets", shot_assets },
    { "editor-zones", shot_zones },
    { "editor-portals", shot_portals },
    { "editor-terrain", shot_terrain },
    { "editor-foliage", shot_foliage },
    { "editor-water", shot_water },
    { "editor-environment", shot_environment },
    { "editor-build", shot_build },
    { "editor-effects", shot_effects },
    { "editor-generators", shot_generators },
    { "editor-sound-emitter", shot_sound_emitter },
    { NULL, NULL },
};
