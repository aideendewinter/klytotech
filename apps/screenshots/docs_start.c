/* klyto-screenshots --set docs: the shots of docs/manual/start/ (framed as docs/manual/images/WANTED-start.md describes). */
#include "shots.h"
#include "kly/editor_anim.h"
#include "kly/editor_modules.h"
#include "kly/thread.h"
#include "kly/fs.h"
#include "kly/platform.h"
#include "kly/mem.h"
#include "kly/world.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Short paths for the welcome screen (it prints the project's path and the
 * default location, the config directory): a copy of the example under
 * /tmp/klyto-docs. */
#define WELCOME_BASE "/tmp/klyto-docs"

static void fail(Ctx *c, Ed *e) {
    c->failed++;
    editor_close(e);
}

/* The camera at `eye` looking at `at` (zone-local; yaw 0 looks down -Z). */
static void cam_at(Ed *e, KlyVec3 eye, KlyVec3 at) {
    KlyVec3 d = kly_v3_sub(at, eye);
    float yaw = atan2f(-d.x, -d.z), pitch = atan2f(d.y, sqrtf(d.x * d.x + d.z * d.z));
    cam(e, eye, yaw, pitch);
}

/* The first entity named `name` (any entity with a transform). */
static KlyEntity by_name(KlyEcs *ecs, const char *name) {
    KlyEntity found = 0;
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyTransform), KLY_ACCESS_NONE } } });
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count && !found; i++) {
            const char *n = kly_entity_name(ecs, it.entities[i]);
            if (n && strcmp(n, name) == 0) found = it.entities[i];
        }
    kly_query_free(ecs, q);
    return found;
}

/* ---- layouts: the editor's own layout file (.klyto/editor_layout.kdl, Dear
 * ImGui's docking ini), written before the project opens ---- */

typedef struct Win { const char *name; unsigned dock; } Win;

/* `nodes`: the [Docking][Data] lines under the dock space (1600 x 900:
 * the dock space is 1600 x 818 at y 54); `wins`: the panels to show and
 * the node each docks into, ended by { NULL, 0 }; the last one of a node
 * is in front. Every other panel is closed. NULL nodes: the default
 * layout, panels as the editor opens them. */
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
            else {
                char ch[2] = { *q, 0 };
                kly_sb_append_c(&kdl, ch);
            }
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

/* A mouse move to (x, y) (no button): hover effects such as the terrain
 * brush ring. */
static void mouse(Ed *e, float x, float y) {
    KlyEvent ev = { .type = KLY_EVENT_MOUSE_MOTION };
    ev.motion.x = x;
    ev.motion.y = y;
    kly_editor_feed(e->ed, &ev);
    editor_frames(e, 2);
}

/* Frames that are also rendered (thumbnails and node previews are made
 * while a frame renders). */
static void render_frames(Ed *e, int n) {
    uint8_t *px = kly_alloc((size_t)e->w * e->h * 4);
    for (int i = 0; i < n; ++i) {
        editor_frames(e, 1);
        kly_editor_render_offscreen(e->ed, px);
    }
    kly_free(px);
}

/* Double-clicks the widget with this label or anchor. */
static bool dclick(Ed *e, const char *label) {
    KlyEditorRect r;
    if (!kly_editor_ui_find(e->ed, label, &r)) return false;
    kly_editor_ui_click(e->ed, r.x + r.w * 0.5f, r.y + r.h * 0.5f, true);
    editor_frames(e, 3);
    return true;
}

/* The editor loads terrain tiles round the active zone only while the
 * Terrain panel draws: show it for a few frames (then close it if `keep`
 * is false), so the viewport has the ground. */
static void load_terrain(Ed *e, bool keep) {
    kly_editor_show_panel(e->ed, "Terrain", true);
    editor_frames(e, 4);
    if (!keep) kly_editor_show_panel(e->ed, "Terrain", false);
    editor_frames(e, 2);
}

/* An editor with the config directory WELCOME_BASE/config on its welcome
 * screen, a copy of the example in its recent list: one editor opens the
 * copy and quits (writing the list), a second starts on the welcome screen.
 * (Close Project and then rendering crashes: the viewport still draws the
 * closed project's terrain.) */
static void set_env(const char *name, const char *value) {
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

/* The starter packs an install has (their pack.kdl only: the welcome
 * screen lists them under New Project), and the installed example (Open
 * the Example), as an install's share/klytotech/packs and examples/jac. */
static void install_env(void) {
    static const char *const packs[][3] = {
        { "kit", "Klytotech architecture kit", "The example's interior kit: walls, windows, doors, floors, ceilings, pillars, lamps, paintings and furnishings, with the interior and terrain tilesets." },
        { "kaykit-furniture", "KayKit Furniture Bits 1.0", "Couches, chairs, tables, lamps, rugs, cabinets, shelves, books and plants for interiors." },
        { "kaykit-medieval", "KayKit Medieval Hexagon Pack 1.0", "Hex tiles, buildings in five colours, trees, rocks and props for outdoors." },
    };
    for (size_t i = 0; i < sizeof packs / sizeof packs[0]; i++) {
        char dir[512], text[1024];
        snprintf(dir, sizeof dir, WELCOME_BASE "/packs/%s", packs[i][0]);
        kly_fs_mkdirs(dir);
        snprintf(text, sizeof text, "pack \"%s\" title=\"%s\" author=\"-\" license=\"-\" {\n    description \"%s\"\n}\n",
                 packs[i][0], packs[i][1], packs[i][2]);
        strncat(dir, "/pack.kdl", sizeof dir - strlen(dir) - 1);
        kly_fs_write(dir, text, strlen(text));
    }
    set_env("KLY_PACKS_DIR", WELCOME_BASE "/packs");
    set_env("KLY_EXAMPLE_DIR", WELCOME_BASE "/jac");
}

static void install_env_end(void) {
    set_env("KLY_PACKS_DIR", NULL);
    set_env("KLY_EXAMPLE_DIR", NULL);
}

static bool welcome_open(Ctx *c, Ed *e, uint32_t w, uint32_t h) {
    memset(e, 0, sizeof *e);
    e->w = w, e->h = h;
    kly_fs_remove_tree(WELCOME_BASE);
    copy_tree(c->example, WELCOME_BASE "/jac");
    install_env();
    snprintf(e->cfg, sizeof e->cfg, "%s", WELCOME_BASE "/config");
    kly_fs_mkdirs(e->cfg);
    e->rhi = kly_editor_rhi_create(0, false);
    if (!e->rhi) return false;
    KlyEditor *first = kly_editor_create(&(KlyEditorDesc){ .config_dir = e->cfg, .rhi = e->rhi });
    bool opened = kly_editor_open_project(first, WELCOME_BASE "/jac");
    if (opened) kly_editor_assets_wait(first);
    kly_editor_destroy(first);
    if (!opened) return false;
    e->ed = kly_editor_create(&(KlyEditorDesc){ .config_dir = e->cfg, .rhi = e->rhi });
    editor_frames(e, 4);
    KlyEditorRect r;
    if (!kly_editor_ui_find(e->ed, "welcome.title", &r)) {
        fprintf(stderr, "klyto-screenshots: welcome screen not up\n");
        return false;
    }
    return true;
}

static void shot_welcome(Ctx *c) {
    Ed e;
    if (welcome_open(c, &e, 1600, 900)) editor_capture(c, &e, "start-welcome");
    else c->failed++;
    editor_close(&e);
    install_env_end();
    kly_fs_remove_tree(WELCOME_BASE);
}

static void shot_new_project(Ctx *c) {
    Ed e;
    if (welcome_open(c, &e, 1600, 900)) {
        /* the form's two fields, as typing into them leaves them */
        snprintf(e.ed->new_name, sizeof e.ed->new_name, "Lantern");
        snprintf(e.ed->new_location, sizeof e.ed->new_location, "/tmp/projects");
        editor_frames(&e, 2);
        if (!click(&e, "First Person")) c->failed++, fprintf(stderr, "klyto-screenshots: no First Person\n");
        editor_capture(c, &e, "start-new-project");
    } else c->failed++;
    editor_close(&e);
    install_env_end();
    kly_fs_remove_tree(WELCOME_BASE);
}

static void shot_template(Ctx *c) {
    Ed e;
    memset(&e, 0, sizeof e);
    e.w = 1600, e.h = 900;
    char loc[1200];
    snprintf(loc, sizeof loc, "%s/projects", c->example);
    kly_fs_mkdirs(loc);
    snprintf(e.cfg, sizeof e.cfg, "%s/.klyto/screenshots-start-template", c->example);
    kly_fs_mkdirs(e.cfg);
    e.rhi = kly_editor_rhi_create(0, false);
    if (!e.rhi) { fail(c, &e); return; }
    e.ed = kly_editor_create(&(KlyEditorDesc){ .config_dir = e.cfg, .rhi = e.rhi });
    if (!kly_editor_new_project(e.ed, "Lantern", loc, KLY_EDITOR_TEMPLATE_FIRST_PERSON)) { fail(c, &e); return; }
    kly_editor_assets_wait(e.ed);
    editor_frames(&e, 2);
    KlyEntity p = by_name(kly_editor_ecs(e.ed), "Player");
    if (p) kly_editor_select(e.ed, p);
    else c->failed++;
    /* from the side and above the crates: the floor, the crates in their
     * row, the player start and the Spinner box ahead of it all in frame
     * (from straight behind the start the box sat small and far off) */
    cam_at(&e, kly_v3(75, 6.5f, 77), kly_v3(62, 1, 64));
    editor_capture(c, &e, "start-template");
    editor_close(&e);
}

/* A new First Person project: scripts/Spinner.c in the Code panel once the
 * scripts module has built, the Problems panel in front below it. */
static void shot_code(Ctx *c) {
    Ed e;
    memset(&e, 0, sizeof e);
    e.w = 1600, e.h = 900;
    char loc[1200], src[1400];
    snprintf(loc, sizeof loc, "%s/projects-code", c->example);
    kly_fs_mkdirs(loc);
    snprintf(e.cfg, sizeof e.cfg, "%s/.klyto/screenshots-start-code", c->example);
    kly_fs_mkdirs(e.cfg);
    e.rhi = kly_editor_rhi_create(0, false);
    if (!e.rhi) { fail(c, &e); return; }
    e.ed = kly_editor_create(&(KlyEditorDesc){ .config_dir = e.cfg, .rhi = e.rhi });
    if (!kly_editor_new_project(e.ed, "Lantern", loc, KLY_EDITOR_TEMPLATE_FIRST_PERSON)) { fail(c, &e); return; }
    kly_editor_assets_wait(e.ed);
    editor_frames(&e, 2);
    /* the scripts module builds in the background (zig cc) */
    for (int i = 0; i < 3000; i++) {
        editor_frames(&e, 1);
        kly_editor_modules_wait(e.ed, 50);
        if (i > 20 && !kly_editor_modules_busy(e.ed)) break;
        kly_thread_sleep_ms(10);
    }
    uint32_t errors = 0;
    if (kly_editor_problem_count(e.ed, &errors) || errors) fprintf(stderr, "klyto-screenshots: Spinner.c has problems\n");
    snprintf(src, sizeof src, "%s/Lantern/scripts/Spinner.c", loc);
    if (!kly_editor_open_source(e.ed, src, 13)) c->failed++, fprintf(stderr, "klyto-screenshots: no Spinner.c\n");
    kly_editor_show_panel(e.ed, "Problems", true);
    editor_frames(&e, 4);
    kly_editor_show_panel(e.ed, "Code", true);
    editor_frames(&e, 4);
    KlyEntity p = by_name(kly_editor_ecs(e.ed), "Crate 1");
    if (p) kly_editor_select(e.ed, p);
    editor_frames(&e, 2);
    editor_capture(c, &e, "start-code");
    editor_close(&e);
}

/* Project Settings in the right column on the example (Main's Entrance Hall). */
static void shot_settings(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Outliner", 3 }, { "Project Settings", 4 }, { NULL, 0 } };
    Ed e;
    if (!open_with(c, &e, "start-settings",
                   "Split=X\n"
                   "  DockNode      ID=0x00000005 Parent=0xC4128935 SizeRef=1060,818 Split=X\n"
                   "    DockNode    ID=0x00000003 Parent=0x00000005 SizeRef=280,818\n"
                   "    DockNode    ID=0x00000001 Parent=0x00000005 SizeRef=780,818 CentralNode=1\n"
                   "  DockNode      ID=0x00000004 Parent=0xC4128935 SizeRef=540,818\n",
                   wins)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    kly_editor_show_panel(e.ed, "Project Settings", true);
    for (int i = 0; i < 3; ++i) {
        kly_editor_wait_resident(e.ed);
        editor_frames(&e, 4);
    }
    cam(&e, kly_v3(12.0f, 2.0f, 26.0f), 0.3f, -0.08f);
    editor_capture(c, &e, "start-settings");
    editor_close(&e);
}

/* The Zone Map on Outdoors (the Meadow active) above Zone Settings. */
static void shot_zone_map(Ctx *c) {
    static const Win wins[] = { { "Viewport", 2 }, { "Zone Map", 3 }, { "Zone Settings", 4 }, { NULL, 0 } };
    Ed e;
    if (!open_at(c, &e, "start-zone-map", "w:Outdoors/x+0000.y+0000.z+0000",
                   "Split=X\n"
                   "  DockNode      ID=0x00000001 Parent=0xC4128935 SizeRef=560,818 Split=Y\n"
                   "    DockNode    ID=0x00000003 Parent=0x00000001 SizeRef=560,430\n"
                   "    DockNode    ID=0x00000004 Parent=0x00000001 SizeRef=560,388\n"
                   "  DockNode      ID=0x00000002 Parent=0xC4128935 SizeRef=1040,818 CentralNode=1\n",
                   wins)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Outdoors", kly_iv3(0, 0, 0));
    editor_frames(&e, 3);
    load_terrain(&e, false);
    kly_editor_show_panel(e.ed, "Zone Map", true);
    editor_frames(&e, 3);
    if (!click(&e, "Active")) c->failed++, fprintf(stderr, "klyto-screenshots: no Active\n");
    cam_at(&e, kly_v3(32, 40, 110), kly_v3(32, 0, 32));
    editor_capture(c, &e, "start-zone-map");
    editor_close(&e);
}

/* The Terrain panel (Raise) and the brush ring over the Meadow. */
static void shot_terrain(Ctx *c) {
    Ed e;
    if (!open_at(c, &e, "start-terrain", "w:Outdoors/x+0000.y+0000.z+0000", NULL, NULL)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Outdoors", kly_iv3(0, 0, 0));
    kly_editor_show_panel(e.ed, "Terrain", true);
    editor_frames(&e, 3);
    if (!click(&e, "terrain.tool.Raise")) c->failed++, fprintf(stderr, "klyto-screenshots: no Raise\n");
    cam_at(&e, kly_v3(30, 16, 78), kly_v3(30, 0, 54));
    editor_frames(&e, 2);
    mouse(&e, e.ed->vp.x + e.ed->vp.w * 0.45f, e.ed->vp.y + e.ed->vp.h * 0.68f);
    editor_capture(c, &e, "start-terrain");
    editor_close(&e);
}

/* The Assets panel on kit/ with the crate selected. */
static void shot_assets(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { "Outliner", 3 }, { "Assets", 2 }, { NULL, 0 } };
    Ed e;
    if (!open_with(c, &e, "start-assets",
                   "Split=Y\n"
                   "  DockNode      ID=0x00000004 Parent=0xC4128935 SizeRef=1600,330 Split=X\n"
                   "    DockNode    ID=0x00000003 Parent=0x00000004 SizeRef=300,330\n"
                   "    DockNode    ID=0x00000001 Parent=0x00000004 SizeRef=1300,330 CentralNode=1\n"
                   "  DockNode      ID=0x00000002 Parent=0xC4128935 SizeRef=1600,488\n",
                   wins)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    kly_editor_assets_wait(e.ed);
    editor_frames(&e, 3);
    if (!dclick(&e, "assets.folder.kit")) c->failed++, fprintf(stderr, "klyto-screenshots: no kit\n");
    editor_frames(&e, 3);
    if (!click(&e, "asset.kit/crate.gltf")) c->failed++, fprintf(stderr, "klyto-screenshots: no crate\n");
    mouse(&e, 900, 620); /* off the tiles: no tooltip */
    for (int i = 0; i < 20; ++i) { /* thumbnails render a few per frame */
        kly_editor_assets_wait(e.ed);
        kly_editor_wait_resident(e.ed);
        render_frames(&e, 4);
    }
    cam(&e, kly_v3(12.0f, 2.0f, 26.0f), 0.3f, -0.08f);
    editor_capture(c, &e, "start-assets");
    editor_close(&e);
}

/* The Character panel on a new entity in the Entrance Hall. */
static void shot_character(Ctx *c) {
    Ed e;
    static const Win wins[] = { { "Viewport", 1 }, { "Outliner", 3 }, { "Inspector", 4 }, { "Character", 4 }, { NULL, 0 } };
    if (!open_with(c, &e, "start-character",
                   "Split=X\n"
                   "  DockNode      ID=0x00000005 Parent=0xC4128935 SizeRef=1140,818 Split=X\n"
                   "    DockNode    ID=0x00000003 Parent=0x00000005 SizeRef=280,818\n"
                   "    DockNode    ID=0x00000001 Parent=0x00000005 SizeRef=860,818 CentralNode=1\n"
                   "  DockNode      ID=0x00000004 Parent=0xC4128935 SizeRef=460,818\n",
                   wins)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 2);
    KlyEntity ent = kly_editor_create_entity(e.ed, "Visitor", kly_v3(17.0f, 0.2f, 13.0f));
    if (ent) kly_editor_select(e.ed, ent);
    else c->failed++;
    kly_editor_show_panel(e.ed, "Character", true);
    editor_frames(&e, 4);
    if (!click(&e, "Add character")) c->failed++, fprintf(stderr, "klyto-screenshots: no Add character\n");
    editor_frames(&e, 4);
    cam_at(&e, kly_v3(17.0f, 1.5f, 16.2f), kly_v3(17.0f, 1.1f, 13.0f));
    for (int i = 0; i < 4; ++i) {
        kly_editor_wait_resident(e.ed);
        editor_frames(&e, 4);
    }
    editor_capture(c, &e, "start-character");
    editor_close(&e);
}

/* The Animation panel and the Dope Sheet side by side on the greeter's
 * idle clip at frame 15. */
static void shot_animation(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 },  { "Outliner", 3 },   { "Inspector", 4 },
                                { "Animation", 5 }, { "Dope Sheet", 6 }, { NULL, 0 } };
    Ed e;
    if (!open_with(c, &e, "start-animation",
                   "Split=Y\n"
                   "  DockNode      ID=0x00000007 Parent=0xC4128935 SizeRef=1600,470 Split=X\n"
                   "    DockNode    ID=0x00000009 Parent=0x00000007 SizeRef=1260,470 Split=X\n"
                   "      DockNode  ID=0x00000003 Parent=0x00000009 SizeRef=260,470\n"
                   "      DockNode  ID=0x00000001 Parent=0x00000009 SizeRef=1000,470 CentralNode=1\n"
                   "    DockNode    ID=0x00000004 Parent=0x00000007 SizeRef=340,470\n"
                   "  DockNode      ID=0x00000008 Parent=0xC4128935 SizeRef=1600,348 Split=X\n"
                   "    DockNode    ID=0x00000005 Parent=0x00000008 SizeRef=700,348\n"
                   "    DockNode    ID=0x00000006 Parent=0x00000008 SizeRef=900,348\n",
                   wins)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 2);
    KlyEntity g = kly_entity_by_guid(kly_editor_ecs(e.ed), GREETER_GUID);
    if (g) kly_editor_select(e.ed, g);
    else c->failed++;
    editor_frames(&e, 3);
    bool found = false;
    for (uint32_t i = 0, n = kly_editor_anim_clip_count(e.ed); i < n && !found; ++i) {
        KlyEditorAnimClipInfo info;
        if (kly_editor_anim_clip_info(e.ed, i, &info) && info.name && strcmp(info.name, "greeter_idle") == 0)
            found = kly_editor_anim_open_clip(e.ed, info.id);
    }
    if (!found) {
        fprintf(stderr, "klyto-screenshots: no clip greeter_idle\n");
        c->failed++;
    }
    kly_editor_anim_set_frame(e.ed, 15);
    editor_frames(&e, 3);
    cam_at(&e, kly_v3(14.6f, 1.5f, 16.9f), kly_v3(14.0f, 1.0f, 14.0f));
    editor_capture(c, &e, "start-animation");
    editor_close(&e);
}

/* High above Outdoors: the Meadow's core box, Full and LOD tiers. */
static void shot_tiers(Ctx *c) {
    static const Win wins[] = { { "Viewport", 1 }, { NULL, 0 } };
    Ed e;
    if (!open_at(c, &e, "start-tiers", "w:Outdoors/x+0000.y+0000.z+0000", "CentralNode=1\n", wins)) { fail(c, &e); return; }
    kly_editor_set_active_zone(e.ed, "Outdoors", kly_iv3(0, 0, 0));
    editor_frames(&e, 3);
    load_terrain(&e, false);
    kly_editor_show_panel(e.ed, "Viewport", true);
    cam_at(&e, kly_v3(32, 110, -90), kly_v3(32, 0, 32));
    for (int i = 0; i < 4; ++i) {
        kly_editor_wait_resident(e.ed);
        editor_frames(&e, 6);
    }
    editor_capture(c, &e, "start-tiers");
    editor_close(&e);
}

const Shot docs_start_shots[] = {
    { "start-welcome", shot_welcome },
    { "start-new-project", shot_new_project },
    { "start-template", shot_template },
    { "start-zone-map", shot_zone_map },
    { "start-terrain", shot_terrain },
    { "start-assets", shot_assets },
    { "start-character", shot_character },
    { "start-animation", shot_animation },
    { "start-tiers", shot_tiers },
    { "start-code", shot_code },
    { "start-settings", shot_settings },
    { NULL, NULL },
};
