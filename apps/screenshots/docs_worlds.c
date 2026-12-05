/* klyto-screenshots --set docs: the shots of docs/manual/worlds/ (framed as docs/manual/images/WANTED-worlds.md describes). */
#include "shots.h"
#include "kly/ecs.h"
#include "kly/editor_links.h"
#include "kly/fs.h"
#include "kly/mem.h"
#include "kly/platform.h"
#include "kly/terrain.h"
#include "kly/world.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* engine/editor/ed_zonemap.c: an edge (explicit link) as one undo step */
void ed_set_edge(KlyEditor *ed, KlyZoneKey a, KlyZoneKey b, KlyEdgeLevel level, bool symmetric);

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

/* Opens the example with a layout of its own (Dear ImGui's docking ini in
 * the project's .klyto/editor_layout.kdl, written first): `nodes` are the
 * [Docking][Data] lines under the dock space (1600 x 818 at y 54), `wins`
 * the panels shown and their nodes (the last of a node in front); every
 * other panel is closed. NULL nodes: the default layout. */
static bool open_at(Ctx *c, Ed *e, const char *name, const char *start, const char *nodes, const Win *wins);

/* The project's start zone in the example's copy, for one open: the
 * editor opens on it. (Shots of Outdoors and Spirit open there directly:
 * after a world switch the Build panel's tile grid keeps the tiles of all
 * but one of the previous world's zones, drawn as phantom rooms.) */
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

static bool open_with(Ctx *c, Ed *e, const char *name, const char *nodes, const Win *wins) {
    return open_at(c, e, name, NULL, nodes, wins);
}

/* As open_with, the editor opening on zone `start` (a fully qualified ID). */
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

/* The editor loads terrain tiles round the active zone only while the
 * Terrain panel draws: show it a few frames (closed again unless `keep`). */
static void load_terrain(Ed *e, bool keep) {
    kly_editor_show_panel(e->ed, "Terrain", true);
    editor_frames(e, 4);
    if (!keep) kly_editor_show_panel(e->ed, "Terrain", false);
    editor_frames(e, 2);
}

/* Ground height at the Meadow's (x, z) (its cell is at the world origin). */
static float ground(Ed *e, float x, float z) {
    float h = 0;
    KlyTerrain *t = kly_editor_terrain(e->ed);
    if (t) kly_terrain_height_at(t, x, z, &h);
    return h;
}

/* Frames that are also rendered (terrain tiles re-upload while frames render). */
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

/* ---- zones ---- */

/* Zone Map large on the left, the viewport beside it. */
#define ZONEMAP_LAYOUT                                                                    \
    "Split=X\n"                                                                           \
    "  DockNode      ID=0x00000003 Parent=0xC4128935 SizeRef=700,818\n"                   \
    "  DockNode      ID=0x00000001 Parent=0xC4128935 SizeRef=900,818 CentralNode=1\n"
static const Win zonemap_wins[] = { { "Viewport", 1 }, { "Zone Map", 3 }, { NULL, 0 } };

static void zonemap_main(Ctx *c, Ed *e) {
    kly_editor_set_active_zone(e->ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(e, 3);
    need(c, click(e, "Active"), "Active");
    e->ed->zone_map_zoom = 2.0f;
    mouse(e, 1200, 600); /* off the map */
    cam(e, kly_v3(12.0f, 2.0f, 26.0f), 0.3f, -0.08f);
}

static void shot_zones_map(Ctx *c) {
    Ed e;
    if (!open_with(c, &e, "worlds-zones-map", ZONEMAP_LAYOUT, zonemap_wins)) { fail(c, &e); return; }
    zonemap_main(c, &e);
    editor_capture(c, &e, "worlds-zones-map");
    editor_close(&e);
}

static void shot_zones_link(Ctx *c) {
    Ed e;
    if (!open_with(c, &e, "worlds-zones-link", ZONEMAP_LAYOUT, zonemap_wins)) { fail(c, &e); return; }
    zonemap_main(c, &e);
    KlyProject *p = kly_editor_project(e.ed);
    KlyZoneKey hall = kly_project_zone_find(p, kly_str("w:Main/x+0000.y+0000.z+0000"), NULL);
    KlyZoneKey meadow = kly_project_zone_find(p, kly_str("w:Outdoors/x+0000.y+0000.z+0000"), NULL);
    need(c, hall && meadow, "zone keys");
    if (hall && meadow) ed_set_edge(e.ed, hall, meadow, KLY_EDGE_LOD, false);
    editor_frames(&e, 4);
    editor_capture(c, &e, "worlds-zones-link");
    editor_close(&e);
}

/* ---- rooms ---- */

/* Sets the Build panel's Room height field to its minimum, 1 (no API:
 * drag the drag field left, as a mouse would). The field sits after the
 * tool buttons and the Level field (ed_build.c: Reroll, 16 px, Level 90 px
 * wide and its label, 8 px, Room height 70 px wide). */
static bool room_height_min(Ed *e) {
    KlyEditorRect r;
    if (!kly_editor_ui_find(e->ed, "Reroll", &r)) return false;
    float x = r.x + r.w + 16 + 90 + 4 + 31 + 8 + 35, y = r.y + r.h * 0.5f;
    mouse(e, x, y);
    KlyEvent ev = { .type = KLY_EVENT_MOUSE_BUTTON_DOWN };
    ev.button.button = KLY_MOUSE_LEFT;
    ev.button.x = x, ev.button.y = y, ev.button.clicks = 1;
    kly_editor_feed(e->ed, &ev);
    editor_frames(e, 2);
    for (int i = 1; i <= 12; ++i) mouse(e, x - 8.0f * (float)i, y);
    ev.type = KLY_EVENT_MOUSE_BUTTON_UP;
    ev.button.x = x - 96;
    kly_editor_feed(e->ed, &ev);
    editor_frames(e, 3);
    return true;
}

static const Win build_wins[] = { { "Viewport", 1 }, { "Outliner", 3 }, { "Zone Map", 4 }, { "Build", 2 }, { NULL, 0 } };
#define BUILD_LAYOUT                                                                         \
    "Split=Y\n"                                                                              \
    "  DockNode      ID=0x00000005 Parent=0xC4128935 SizeRef=1600,480 Split=X\n"             \
    "    DockNode    ID=0x00000006 Parent=0x00000005 SizeRef=300,480 Split=Y\n"              \
    "      DockNode  ID=0x00000003 Parent=0x00000006 SizeRef=300,200\n"                      \
    "      DockNode  ID=0x00000004 Parent=0x00000006 SizeRef=300,280\n"                      \
    "    DockNode    ID=0x00000001 Parent=0x00000005 SizeRef=1300,480 CentralNode=1\n"       \
    "  DockNode      ID=0x00000002 Parent=0xC4128935 SizeRef=1600,338\n"

static bool two_rooms(Ctx *c, Ed *e) {
    kly_editor_set_active_zone(e->ed, "Main", kly_iv3(0, 0, 2));
    editor_frames(e, 3);
    need(c, room_height_min(e), "Room height");
    bool ok = kly_editor_build_apply(e->ed, KLY_BUILD_ROOM, kly_iv3(2, 0, 34), kly_iv3(9, 0, 41));
    ok &= kly_editor_build_apply(e->ed, KLY_BUILD_ROOM, kly_iv3(9, 0, 35), kly_iv3(14, 0, 40));
    need(c, ok, "rooms");
    editor_frames(e, 3);
    need(c, click(e, "Room"), "Room tool");
    mouse(e, 1500, 870); /* off the buttons: no tooltip */
    return ok;
}

static void shot_rooms_two(Ctx *c) {
    Ed e;
    if (!open_with(c, &e, "worlds-rooms-two-rooms", BUILD_LAYOUT, build_wins)) { fail(c, &e); return; }
    two_rooms(c, &e);
    cam_at(&e, kly_v3(6.5f, 2.4f, 18), kly_v3(19, 1.0f, 11));
    settle(&e);
    editor_capture(c, &e, "worlds-rooms-two-rooms");
    editor_close(&e);
}

static void shot_rooms_override(Ctx *c) {
    Ed e;
    if (!open_with(c, &e, "worlds-rooms-override", BUILD_LAYOUT, build_wins)) { fail(c, &e); return; }
    two_rooms(c, &e);
    need(c, kly_editor_build_select_tile(e.ed, "floor", 0, 0, false), "select floor");
    need(c, kly_editor_build_apply(e.ed, KLY_BUILD_PLACE, kly_iv3(5, 0, 34), kly_iv3(5, 0, 34)), "place");
    KlyEditorBuildStatus s = kly_editor_build_status(e.ed);
    if (!s.override_conflicts) {
        kly_editor_undo(e.ed);
        need(c, kly_editor_build_apply(e.ed, KLY_BUILD_PLACE, kly_iv3(2, 0, 34), kly_iv3(2, 0, 34)), "place corner");
        s = kly_editor_build_status(e.ed);
    }
    fprintf(stderr, "worlds-rooms-override: %u conflicts (%u from overrides), %u manual\n", s.conflicts,
            s.override_conflicts, s.manual_tiles);
    editor_frames(&e, 3);
    mouse(&e, 1500, 870);
    cam_at(&e, kly_v3(10, 2.6f, 17), kly_v3(11, 1.2f, 5));
    settle(&e);
    editor_capture(c, &e, "worlds-rooms-override");
    editor_close(&e);
}

/* ---- terrain ---- */


/* The viewport beside a tall Terrain panel. */
#define TERRAIN_LAYOUT                                                                    \
    "Split=X\n"                                                                           \
    "  DockNode      ID=0x00000001 Parent=0xC4128935 SizeRef=1080,818 CentralNode=1\n"    \
    "  DockNode      ID=0x00000002 Parent=0xC4128935 SizeRef=520,818\n"
static const Win terrain_wins[] = { { "Viewport", 1 }, { "Terrain", 2 }, { NULL, 0 } };

static void shot_terrain_compare(Ctx *c) {
    Ed e;
    if (!open_at(c, &e, "worlds-terrain-compare", "w:Outdoors/x+0000.y+0000.z+0000", TERRAIN_LAYOUT, terrain_wins)) {
        fail(c, &e);
        return;
    }
    kly_editor_set_active_zone(e.ed, "Outdoors", kly_iv3(0, 0, 0));
    editor_frames(&e, 3);
    load_terrain(&e, true);
    mouse(&e, 1300, 880);
    cam_at(&e, kly_v3(2, ground(&e, 2, 58) + 9, 58), kly_v3(14, ground(&e, 14, 24) + 2, 24));
    fprintf(stderr, "worlds-terrain: ground at (14, 24) %.2f\n", ground(&e, 14, 24));
    settle(&e);
    if (wanted(c, "worlds-terrain-before")) editor_capture(c, &e, "worlds-terrain-before");
    if (wanted(c, "worlds-terrain-after")) {
        KlyTerrainBrush b = { .tool = KLY_TERRAIN_RAISE, .falloff = KLY_FALLOFF_SMOOTH, .radius = 12, .strength = 0.3f,
                              .hardness = 0.3f };
        KlyVec2 loop[] = { { 12, 22 }, { 16, 22 }, { 17, 25 }, { 14, 27 }, { 11, 25 }, { 12, 22 } };
        uint32_t changed = 0;
        for (int i = 0; i < 6; ++i) changed += kly_editor_terrain_stroke(e.ed, &b, loop, 6, NULL);
        need(c, changed > 0, "raise stroke");
        fprintf(stderr, "worlds-terrain: %u samples, ground at (14, 24) now %.2f\n", changed, ground(&e, 14, 24));
        render_frames(&e, 12);
        settle(&e);
        editor_capture(c, &e, "worlds-terrain-after");
    }
    editor_close(&e);
}

/* --only worlds-terrain-after alone (the pair's entry is -before). */
static void shot_terrain_after(Ctx *c) {
    if (!wanted(c, "worlds-terrain-before")) shot_terrain_compare(c);
}

static bool open_meadow(Ctx *c, Ed *e, const char *name) {
    if (!open_at(c, e, name, "w:Outdoors/x+0000.y+0000.z+0000", TERRAIN_LAYOUT, terrain_wins)) return false;
    kly_editor_set_active_zone(e->ed, "Outdoors", kly_iv3(0, 0, 0));
    editor_frames(e, 3);
    load_terrain(e, true);
    return true;
}

static void shot_terrain_paint(Ctx *c) {
    Ed e;
    if (!open_meadow(c, &e, "worlds-terrain-paint")) { fail(c, &e); return; }
    need(c, click(&e, "terrain.layer.1"), "dirt layer");
    KlyTerrainBrush b = { .tool = KLY_TERRAIN_PAINT, .layer = 1, .radius = 2, .strength = 0.5f, .falloff = KLY_FALLOFF_SMOOTH };
    KlyVec2 path[] = { { 32, 40 }, { 32, 20 } };
    need(c, kly_editor_terrain_stroke(e.ed, &b, path, 2, NULL) > 0, "paint stroke");
    mouse(&e, 1300, 880);
    cam_at(&e, kly_v3(20, ground(&e, 20, 44) + 14, 44), kly_v3(32, ground(&e, 32, 30), 30));
    settle(&e);
    editor_capture(c, &e, "worlds-terrain-paint");
    editor_close(&e);
}

static void shot_terrain_hole(Ctx *c) {
    Ed e;
    if (!open_meadow(c, &e, "worlds-terrain-hole")) { fail(c, &e); return; }
    need(c, click(&e, "terrain.tool.Hole"), "Hole tool");
    KlyTerrainBrush b = { .tool = KLY_TERRAIN_HOLE, .radius = 3, .strength = 1, .hardness = 0.8f };
    KlyVec2 at[] = { { 12, 12 } };
    need(c, kly_editor_terrain_stroke(e.ed, &b, at, 1, NULL) > 0, "hole stroke");
    mouse(&e, 1300, 880);
    float h = ground(&e, 12, 18);
    cam_at(&e, kly_v3(12, h + 5, 20), kly_v3(12, ground(&e, 12, 12) - 1, 12));
    settle(&e);
    editor_capture(c, &e, "worlds-terrain-hole");
    editor_close(&e);
}

/* The viewport beside a tall Foliage panel. */
static const Win foliage_wins[] = { { "Viewport", 1 }, { "Foliage", 2 }, { NULL, 0 } };

static void shot_foliage_scatter(Ctx *c) {
    Ed e;
    if (!open_at(c, &e, "worlds-foliage-scatter", "w:Outdoors/x+0000.y+0000.z+0000", TERRAIN_LAYOUT, foliage_wins)) {
        fail(c, &e);
        return;
    }
    kly_editor_set_active_zone(e.ed, "Outdoors", kly_iv3(0, 0, 0));
    editor_frames(&e, 3);
    load_terrain(&e, false);
    editor_frames(&e, 4);
    need(c, click(&e, "foliage.scatter"), "Scatter foliage");
    need(c, click(&e, "foliage.type.1"), "a foliage type");
    mouse(&e, 1300, 880);
    editor_frames(&e, 4);
    fprintf(stderr, "worlds-foliage-scatter: %s\n", kly_editor_terrain_status(e.ed));
    cam_at(&e, kly_v3(30, ground(&e, 30, 62) + 2.5f, 62), kly_v3(10, ground(&e, 10, 30) + 0.5f, 30));
    settle(&e);
    editor_capture(c, &e, "worlds-foliage-scatter");
    editor_close(&e);
}

/* ---- shifts ---- */

static void shot_spirit_hall(Ctx *c) {
    Ed e;
    if (!open_at(c, &e, "worlds-shifts-spirit-hall", "w:Spirit/x+0000.y+0000.z+0000", NULL, NULL)) { fail(c, &e); return; }
    need(c, kly_editor_set_active_zone(e.ed, "Spirit", kly_iv3(0, 0, 0)), "Spirit");
    editor_frames(&e, 3);
    kly_editor_show_panel(e.ed, "Zone Map", true);
    editor_frames(&e, 3);
    need(c, click(&e, "Active"), "Active");
    mouse(&e, 800, 400);
    settle(&e);
    editor_capture(c, &e, "worlds-shifts-spirit-hall");
    editor_close(&e);
}

/* ---- New World form ---- */

/* The viewport beside a wide Project Settings panel. */
#define SETTINGS_LAYOUT                                                                   \
    "Split=X\n"                                                                           \
    "  DockNode      ID=0x00000001 Parent=0xC4128935 SizeRef=1000,818 CentralNode=1\n"    \
    "  DockNode      ID=0x00000002 Parent=0xC4128935 SizeRef=600,818\n"
static const Win settings_wins[] = { { "Viewport", 1 }, { "Project Settings", 2 }, { NULL, 0 } };

/* Clicks a text field (by its label's anchor) and types into it. */
static bool type_into(Ed *e, const char *label, const char *text) {
    if (!click(e, label)) return false;
    editor_frames(e, 2);
    kly_editor_ui_type(e->ed, text);
    editor_frames(e, 2);
    return true;
}

static void shot_new_world(Ctx *c) {
    Ed e;
    if (!open_with(c, &e, "worlds-new-world", SETTINGS_LAYOUT, settings_wins)) { fail(c, &e); return; }
    need(c, kly_editor_run_command(e.ed, "file.new_world"), "file.new_world");
    editor_frames(&e, 3);
    need(c, type_into(&e, "World key", "Caves"), "World key");
    need(c, type_into(&e, "World name", "Caves"), "World name");
    mouse(&e, 500, 500);
    cam(&e, kly_v3(12.0f, 2.0f, 26.0f), 0.3f, -0.08f);
    settle(&e);
    editor_capture(c, &e, "worlds-new-world");
    editor_close(&e);
}

/* ---- portals ---- */

#define PORTAL_GUID 5350631499571921664ull /* portal_to_meadow, in the Entrance Hall */

/* The viewport with the Inspector on the right and the Links panel below. */
#define PORTAL_LAYOUT                                                                        \
    "Split=Y\n"                                                                              \
    "  DockNode      ID=0x00000005 Parent=0xC4128935 SizeRef=1600,560 Split=X\n"             \
    "    DockNode    ID=0x00000001 Parent=0x00000005 SizeRef=1120,560 CentralNode=1\n"       \
    "    DockNode    ID=0x00000003 Parent=0x00000005 SizeRef=480,560\n"                      \
    "  DockNode      ID=0x00000002 Parent=0xC4128935 SizeRef=1600,258\n"
static const Win portal_wins[] = { { "Viewport", 1 }, { "Zone Map", 3 }, { "Links", 2 }, { NULL, 0 } };

static void shot_portals_link(Ctx *c) {
    Ed e;
    if (!open_with(c, &e, "worlds-portals-link", PORTAL_LAYOUT, portal_wins)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 3);
    settle(&e);
    KlyEntity p = kly_entity_by_guid(kly_editor_ecs(e.ed), PORTAL_GUID);
    need(c, p != 0, "portal_to_meadow");
    if (p) kly_editor_select(e.ed, p);
    editor_frames(&e, 3);
    mouse(&e, 1500, 880);
    cam_at(&e, kly_v3(13.5f, 2.2f, 25.5f), kly_v3(10, 1.4f, 20));
    settle(&e);
    editor_capture(c, &e, "worlds-portals-link");
    editor_close(&e);
}

/* ---- shift effects ---- */

static const Win fx_wins[] = { { "Viewport", 1 }, { "Effects", 2 }, { NULL, 0 } };

static void shot_shifts_effect(Ctx *c) {
    Ed e;
    if (!open_with(c, &e, "worlds-shifts-effect", SETTINGS_LAYOUT, fx_wins)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 3);
    need(c, kly_editor_open_effect(e.ed, 0, "fx/shift_death.kfx"), "open fx/shift_death.kfx");
    kly_editor_effect_preview(e.ed, true, 0.5f);
    mouse(&e, 500, 500);
    cam(&e, kly_v3(12.0f, 2.0f, 26.0f), 0.3f, -0.08f);
    settle(&e);
    render_frames(&e, 4);
    editor_capture(c, &e, "worlds-shifts-effect");
    editor_close(&e);
}

const Shot docs_worlds_shots[] = {
    { "worlds-new-world", shot_new_world },
    { "worlds-portals-link", shot_portals_link },
    { "worlds-shifts-effect", shot_shifts_effect },
    { "worlds-zones-map", shot_zones_map },
    { "worlds-zones-link", shot_zones_link },
    { "worlds-rooms-two-rooms", shot_rooms_two },
    { "worlds-rooms-override", shot_rooms_override },
    { "worlds-terrain-before", shot_terrain_compare }, /* writes worlds-terrain-before and -after */
    { "worlds-terrain-after", shot_terrain_after },
    { "worlds-terrain-paint", shot_terrain_paint },
    { "worlds-terrain-hole", shot_terrain_hole },
    { "worlds-foliage-scatter", shot_foliage_scatter },
    { "worlds-shifts-spirit-hall", shot_spirit_hall },
    { NULL, NULL },
};
