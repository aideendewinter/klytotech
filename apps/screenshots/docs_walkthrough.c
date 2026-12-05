/* klyto-screenshots --set docs: the shots of docs/manual/walkthrough/ (framed as docs/manual/images/WANTED-walkthrough.md describes). */
#include "shots.h"
#include "kly/anim.h"
#include "kly/camera.h"
#include "kly/editor_anim.h"
#include "kly/editor_code.h"
#include "kly/fs.h"
#include "kly/render.h"
#include "kly/mem.h"
#include "kly/terrain.h"
#include "kly/thread.h"
#include "editor/ed_anim.h"

#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* Helpers shared with docs_look.c and docs_ship.c (declared there too). */
KlyRuntime *wt_game(Ctx *c);
KlyEntity wt_player(KlyRuntime *rt);
void wt_place(KlyRuntime *rt, KlyVec3 pos, float yaw);
void wt_capture_still(Ctx *c, KlyRuntime *rt, const char *name, uint32_t w, uint32_t h);
void wt_aim(Ed *e, KlyVec3 eye, KlyVec3 at);
void wt_settle(Ed *e, int n);
void wt_hover_centre(Ed *e);
bool wt_open(Ctx *c, Ed *e, const char *name, const char *world);
bool wt_editor(Ctx *c, Ed *e, const char *name, const char *world);
bool wt_redock(Ctx *c, Ed *e, const char *name, const char *world, const char *const *moves, int n);
void wt_wheel(Ed *e, float x, float y, float steps);
void wt_middle_drag(Ed *e, float ax, float ay, float dx, float dy);
void wt_clear_props(Ed *e);

/* The example's JacVitals (examples/jac/scripts/jac.h) */
typedef struct WtVitals {
    float health, max_health;
    uint32_t deaths;
    bool dead;
    uint32_t shift;
} WtVitals;

/* the editor's embedded Inter (engine/editor/ed_theme.c): the HUD's text
 * face, as a shipped game gives klyto-player one (--font, ui/fonts) */
extern const unsigned char kly_font_inter_regular[];
extern const size_t kly_font_inter_regular_size;

/* The game as klyto-player runs it: the example's modules built and loaded,
 * the game UI on (its HUD), a new game in the start zone. */
KlyRuntime *wt_game(Ctx *c) {
    KlyRuntimeFont font = { kly_font_inter_regular, kly_font_inter_regular_size, "Inter" };
    KlyRuntime *rt = runtime_with(c, (KlyRuntimeDesc){ .build_modules = true, .ui = true, .fonts = &font, .font_count = 1 });
    if (!rt) return NULL;
    if (!kly_runtime_new_game(rt)) {
        kly_runtime_destroy(rt);
        return NULL;
    }
    return rt;
}

KlyEntity wt_player(KlyRuntime *rt) { return kly_entity_by_guid(kly_runtime_ecs(rt), KLY_RUNTIME_PLAYER_GUID); }

static WtVitals *wt_vitals(KlyRuntime *rt) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyId id = kly_component_lookup(ecs, "JacVitals");
    KlyEntity p = wt_player(rt);
    return id && p ? kly_get_mut_id(ecs, p, id) : NULL;
}

/* Puts Jac at pos (Entrance Hall) facing yaw (0 = -Z, -pi/2 = +X) and
 * lets the camera rig settle behind. */
void wt_place(KlyRuntime *rt, KlyVec3 pos, float yaw) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity p = wt_player(rt);
    KlyTransform *tr = p ? kly_get_mut(ecs, p, KlyTransform) : NULL;
    if (!tr) return;
    tr->pos = pos;
    tr->rot = kly_quat_axis_angle(kly_v3(0, 1, 0), yaw);
    /* the player camera's rig behind Jac (its yaw is state that input turns) */
    KlyEntity pc = kly_entity_by_guid(ecs, 0x4a41430000000601ull); /* player_camera */
    KlyCamThirdPerson *tp = pc ? kly_get_mut(ecs, pc, KlyCamThirdPerson) : NULL;
    if (tp) tp->yaw = yaw * 180.0f / KLY_PI, tp->pitch = -8.0f;
    kly_runtime_run_ticks(rt, 180);
}

/* As capture(), without ticking: the frame shows the simulation as it is
 * (values the HUD shows that ticks would change). */
void wt_capture_still(Ctx *c, KlyRuntime *rt, const char *name, uint32_t w, uint32_t h) {
    uint8_t *px = kly_alloc((size_t)w * h * 4);
    kly_runtime_settle(rt, 0);
    kly_runtime_wait_shaders(rt);
    KlyRenderer *r = kly_runtime_renderer(rt);
    bool ok = true;
    uint64_t last = UINT64_MAX;
    for (int f = 0, still = 0; f < 400 && ok && still < 6; ++f) {
        kly_runtime_wait_resident(rt);
        ok = kly_runtime_render_offscreen(rt, w, h, px);
        uint64_t resident, uploading;
        kly_renderer_texture_memory(r, &resident, &uploading);
        still = f >= 12 && uploading == 0 && resident == last ? still + 1 : 0;
        last = resident;
        if (!still) kly_thread_sleep_ms(5);
    }
    if (ok) save(c, name, px, w, h);
    else c->failed++;
    kly_free(px);
}

/* The HUD after the intro, with one death on the counter. */
static void shot_hud(Ctx *c) {
    KlyRuntime *rt = wt_game(c);
    if (!rt) { c->failed++; return; }
    kly_runtime_run_ticks(rt, 360); /* past the 5 s intro */
    wt_place(rt, kly_v3(19.0f, 0.2f, 17.0f), -KLY_PI * 0.5f);
    WtVitals *v = wt_vitals(rt);
    if (!v) {
        fprintf(stderr, "klyto-screenshots: no JacVitals on the player (scripts not loaded?)\n");
        c->failed++;
    } else {
        v->deaths = 1;
    }
    kly_runtime_ui_update(rt, 1.0f / 60.0f, 1280, 720);
    capture(c, rt, "walkthrough-hud", 1280, 720, 0);
    kly_runtime_destroy(rt);
}

/* The finished session: Jac from behind, facing the Gallery's doorway. */
static void shot_jac_hall(Ctx *c) {
    KlyRuntime *rt = wt_game(c);
    if (!rt) { c->failed++; return; }
    kly_runtime_run_ticks(rt, 360);
    wt_place(rt, kly_v3(19.0f, 0.2f, 17.0f), -KLY_PI * 0.5f);
    kly_runtime_ui_update(rt, 1.0f / 60.0f, 1280, 720);
    capture(c, rt, "walkthrough-jac-hall", 1280, 720, 0);
    kly_runtime_destroy(rt);
}

/* The Spirit world's hall: the slab and its four pillars. */
static void shot_spirit_hall(Ctx *c) {
    KlyRuntime *rt = runtime(c);
    if (!rt) { c->failed++; return; }
    start(rt, "Spirit", kly_v3(17, 0.2f, 17));
    look(rt, "Spirit", kly_iv3(0, 0, 0), "shot_cam", kly_v3(16.0f, 1.7f, 31.5f), kly_v3(16.0f, 0.6f, 14.0f), 75.0f);
    capture(c, rt, "walkthrough-spirit-hall", 1280, 720, 30);
    kly_runtime_destroy(rt);
}

/* The hall's portal frame close up, its glow mid-pulse. */
static void shot_portal_glow(Ctx *c) {
    KlyRuntime *rt = runtime(c);
    if (!rt) { c->failed++; return; }
    start(rt, "Main", kly_v3(4, 0.2f, 4));
    look(rt, "Main", kly_iv3(0, 0, 0), "shot_cam", kly_v3(10.0f, 1.6f, 24.5f), kly_v3(10.0f, 1.4f, 20.0f), 70.0f);
    capture(c, rt, "walkthrough-portal-glow", 1280, 720, 150);
    kly_runtime_destroy(rt);
}

/* ---- editor shots ---- */

/* The viewport camera at eye looking at `at` (active-zone local). */
void wt_aim(Ed *e, KlyVec3 eye, KlyVec3 at) {
    KlyVec3 d = kly_v3_norm(kly_v3_sub(at, eye));
    cam(e, eye, atan2f(-d.x, -d.z), asinf(d.y));
}

/* Frames with a pause between them, for background work (bakes, compiles)
 * to land. */
void wt_settle(Ed *e, int n) {
    for (int i = 0; i < n; ++i) {
        editor_frames(e, 1);
        kly_thread_sleep_ms(15);
    }
}

/* The mouse over the viewport image's centre (hover gizmos). */
void wt_hover_centre(Ed *e) {
    KlyEvent ev = { .type = KLY_EVENT_MOUSE_MOTION };
    ev.motion.x = e->ed->vp.x + e->ed->vp.w * 0.5f;
    ev.motion.y = e->ed->vp.y + e->ed->vp.h * 0.5f;
    kly_editor_feed(e->ed, &ev);
    editor_frames(e, 3);
}

bool wt_open(Ctx *c, Ed *e, const char *name, const char *world) {
    if (!editor_open(c, e, name, 1600, 900)) {
        c->failed++;
        editor_close(e);
        return false;
    }
    kly_editor_set_active_zone(e->ed, world, kly_iv3(0, 0, 0));
    editor_frames(e, 2);
    return true;
}

/* The editor on the example at its default layout (the project keeps the
 * layout the shot before left: forget it). */
bool wt_editor(Ctx *c, Ed *e, const char *name, const char *world) {
    char path[1200];
    snprintf(path, sizeof path, "%s/.klyto/editor_layout.kdl", c->example);
    kly_fs_remove(path);
    return wt_open(c, e, name, world);
}

/* In the project's saved layout, docks window `win` where `target` is
 * docked (ImGui's ini: the DockId of its [Window] block). */
static void wt_layout_move(char *text, const char *win, const char *target) {
    char key[128];
    snprintf(key, sizeof key, "[Window][%s]", target);
    char *t = strstr(text, key);
    char *td = t ? strstr(t, "DockId=0x") : NULL;
    snprintf(key, sizeof key, "[Window][%s]", win);
    char *w = strstr(text, key);
    char *wd = w ? strstr(w, "DockId=0x") : NULL;
    char *wn = w ? strstr(w + 1, "[Window]") : NULL;
    if (!td || !wd || (wn && wd > wn)) {
        fprintf(stderr, "klyto-screenshots: can't dock %s with %s\n", win, target);
        return;
    }
    memcpy(wd + 9, td + 9, 8);
}

/* Closes the editor (saving its layout), moves panels into other docks
 * (pairs: window, window whose dock it joins) and opens it again. */
bool wt_redock(Ctx *c, Ed *e, const char *name, const char *world, const char *const *moves, int n) {
    editor_close(e);
    char path[1200];
    snprintf(path, sizeof path, "%s/.klyto/editor_layout.kdl", c->example);
    size_t size = 0;
    char *data = kly_fs_read(path, &size);
    if (data) {
        char *text = kly_alloc(size + 1);
        memcpy(text, data, size);
        text[size] = 0;
        for (int i = 0; i < n; ++i) wt_layout_move(text, moves[2 * i], moves[2 * i + 1]);
        kly_fs_write(path, text, size);
        kly_free(text);
        kly_free(data);
    }
    return wt_open(c, e, name, world);
}

/* Scrolls the panel under (x, y) by `steps` wheel notches (negative: down). */
void wt_wheel(Ed *e, float x, float y, float steps) {
    KlyEvent ev = { .type = KLY_EVENT_MOUSE_MOTION };
    ev.motion.x = x, ev.motion.y = y;
    kly_editor_feed(e->ed, &ev);
    editor_frames(e, 1);
    KlyEvent wh = { .type = KLY_EVENT_MOUSE_WHEEL };
    wh.wheel.y = steps;
    kly_editor_feed(e->ed, &wh);
    editor_frames(e, 3);
}

/* A middle-button drag from a by d (pans the Graph panel). */
void wt_middle_drag(Ed *e, float ax, float ay, float dx, float dy) {
    KlyEvent ev = { .type = KLY_EVENT_MOUSE_MOTION };
    ev.motion.x = ax, ev.motion.y = ay;
    kly_editor_feed(e->ed, &ev);
    editor_frames(e, 1);
    KlyEvent dn = { .type = KLY_EVENT_MOUSE_BUTTON_DOWN };
    dn.button.button = KLY_MOUSE_MIDDLE, dn.button.x = ax, dn.button.y = ay, dn.button.clicks = 1;
    kly_editor_feed(e->ed, &dn);
    editor_frames(e, 1);
    for (int i = 1; i <= 10; ++i) {
        KlyEvent mv = { .type = KLY_EVENT_MOUSE_MOTION };
        mv.motion.x = ax + dx * (float)i / 10.0f, mv.motion.y = ay + dy * (float)i / 10.0f;
        mv.motion.dx = dx / 10.0f, mv.motion.dy = dy / 10.0f;
        kly_editor_feed(e->ed, &mv);
        editor_frames(e, 1);
    }
    KlyEvent up = { .type = KLY_EVENT_MOUSE_BUTTON_UP };
    up.button.button = KLY_MOUSE_MIDDLE, up.button.x = ax + dx, up.button.y = ay + dy;
    kly_editor_feed(e->ed, &up);
    editor_frames(e, 2);
}

static void shot_zone_settings(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "wt-zone-settings", "Main")) return;
    kly_editor_show_panel(e.ed, "Zone Settings", true);
    editor_frames(&e, 4);
    editor_capture(c, &e, "walkthrough-zone-settings");
    editor_close(&e);
}

/* Deletes (Edit > Delete, unsaved) every entity of the loaded zones drawn
 * with a mesh: the furnishings later chapters add, so only the tiles the
 * Room tool solved are left. */
void wt_clear_props(Ed *e) {
    KlyEcs *ecs = kly_editor_ecs(e->ed);
    KlyVec(KlyEntity) del = { 0 };
    uint32_t live = kly_entity_count(ecs), seen = 0;
    for (uint32_t idx = 1; seen < live && idx < 1000000; ++idx) {
        KlyEntity x = kly_entity_from_index(ecs, idx);
        if (!x) continue;
        seen++;
        if (kly_has(ecs, x, KlyStaticMesh) || kly_has(ecs, x, KlySkinnedMesh) || kly_has(ecs, x, KlyAnimRig))
            kly_vec_push(&del, x);
    }
    kly_vec_foreach(KlyEntity, x, &del) {
        if (!kly_entity_alive(ecs, *x)) continue;
        kly_editor_select(e->ed, *x);
        kly_editor_run_command(e->ed, "edit.delete");
    }
    kly_vec_free(&del);
    kly_editor_select(e->ed, KLY_ENTITY_NULL);
    editor_frames(e, 3);
}

static void shot_rooms_hall_top(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "wt-rooms", "Main")) return;
    wt_clear_props(&e);
    kly_editor_show_panel(e.ed, "Build", true);
    editor_frames(&e, 3);
    if (!click(&e, "Room")) fprintf(stderr, "klyto-screenshots: no Room tool button\n");
    /* the ceiling tiles hide the room from above: from under them, in the
     * south-west corner, across the hall to the north and east walls */
    wt_aim(&e, kly_v3(7.0f, 2.5f, 25.5f), kly_v3(18.0f, 0.4f, 10.0f));
    e.ed->vp.cam.fov_y = 1.3f;
    wt_hover_centre(&e);
    editor_capture(c, &e, "walkthrough-rooms-hall-top");
    editor_close(&e);
}

static void shot_terrain_panel(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "wt-terrain", "Outdoors")) return;
    kly_editor_show_panel(e.ed, "Terrain", true);
    editor_frames(&e, 3);
    static const char *const moves[] = { "Terrain", "Inspector" }; /* the tall dock: every layer in view */
    if (!wt_redock(c, &e, "wt-terrain", "Outdoors", moves, 1)) return;
    kly_editor_show_panel(e.ed, "Terrain", true);
    editor_frames(&e, 3);
    kly_editor_terrain_set_tool(e.ed, KLY_TERRAIN_PAINT);
    editor_frames(&e, 2);
    if (!click(&e, "terrain.layer.3")) fprintf(stderr, "klyto-screenshots: no meadow layer\n");
    wt_aim(&e, kly_v3(32.0f, 10.0f, 70.0f), kly_v3(32.0f, 0.0f, 30.0f));
    editor_frames(&e, 3);
    wt_hover_centre(&e);
    editor_capture(c, &e, "walkthrough-terrain-panel");
    editor_close(&e);
}

/* Jac in the Character panel: an entity given a character, the jac preset
 * applied (the asset's own document entity has no preview to show). */
static void shot_character_panel(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "wt-character", "Main")) return;
    KlyEntity ent = kly_editor_create_entity(e.ed, "Entity", kly_v3(17.0f, 0.2f, 14.0f));
    if (ent) kly_editor_select(e.ed, ent);
    kly_editor_show_panel(e.ed, "Character", true);
    editor_frames(&e, 3);
    if (!click(&e, "Add character")) fprintf(stderr, "klyto-screenshots: no Add character\n");
    wt_settle(&e, 20);
    if (!click(&e, "jac")) fprintf(stderr, "klyto-screenshots: no jac preset button\n");
    wt_aim(&e, kly_v3(17.0f, 1.3f, 11.0f), kly_v3(17.0f, 1.1f, 14.0f));
    wt_settle(&e, 200);
    editor_capture(c, &e, "walkthrough-character-panel");
    editor_close(&e);
}

/* The welcome screen's New Project form as chapter 1 fills it: "jac", the
 * Empty template, the architecture kit ticked under Starter content (an
 * installed editor's pack, made here from the example's kit). */
#define WT_WELCOME "/tmp/klyto-docs-walkthrough"
static void shot_new_project(Ctx *c) {
    Ed e;
    memset(&e, 0, sizeof e);
    e.w = 1600, e.h = 900;
    kly_fs_remove_tree(WT_WELCOME);
    char from[1200];
    snprintf(from, sizeof from, "%s/assets/kit", c->example);
    copy_tree(from, WT_WELCOME "/packs/kit/assets/kit");
    snprintf(from, sizeof from, "%s/tilesets", c->example);
    copy_tree(from, WT_WELCOME "/packs/kit/tilesets");
    static const char meta[] = "pack \"kit\" title=\"Klytotech architecture kit\" author=\"The Klytotech authors\" {\n"
                               "    description \"Walls, floors, doors, furniture and the portal frame, with the interior and terrain tilesets.\"\n"
                               "}\n";
    kly_fs_write(WT_WELCOME "/packs/kit/pack.kdl", meta, sizeof meta - 1);
#if defined(_WIN32)
    _putenv_s("KLY_PACKS_DIR", WT_WELCOME "/packs");
#else
    setenv("KLY_PACKS_DIR", WT_WELCOME "/packs", 1);
#endif
    snprintf(e.cfg, sizeof e.cfg, "%s", WT_WELCOME "/config");
    kly_fs_mkdirs(e.cfg);
    e.rhi = kly_editor_rhi_create(0, false);
    if (e.rhi) e.ed = kly_editor_create(&(KlyEditorDesc){ .config_dir = e.cfg, .rhi = e.rhi, .projects_dir = WT_WELCOME "/projects" });
    if (e.ed) {
        editor_frames(&e, 4);
        snprintf(e.ed->new_name, sizeof e.ed->new_name, "jac");
        e.ed->new_template = KLY_EDITOR_TEMPLATE_EMPTY;
        editor_frames(&e, 4);
        editor_capture(c, &e, "walkthrough-new-project");
    } else c->failed++;
    editor_close(&e);
#if defined(_WIN32)
    _putenv_s("KLY_PACKS_DIR", "");
#else
    unsetenv("KLY_PACKS_DIR");
#endif
    kly_fs_remove_tree(WT_WELCOME);
}

/* The Code panel on JacDoor.c, as chapter 11 leaves it. */
static void shot_code_panel(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "wt-code", "Main")) return;
    char path[1200];
    snprintf(path, sizeof path, "%s/scripts/JacDoor.c", c->example);
    if (!kly_editor_code_open(e.ed, path, 1)) fprintf(stderr, "klyto-screenshots: can't open %s\n", path);
    kly_editor_show_panel(e.ed, "Code", true);
    editor_frames(&e, 6);
    editor_capture(c, &e, "walkthrough-code-panel");
    editor_close(&e);
}

static void shot_anim_graph(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "wt-anim-graph", "Main")) return;
    kly_editor_show_panel(e.ed, "Anim Graphs", true);
    editor_frames(&e, 3);
    static const char *const moves[] = { "Anim Graphs", "Inspector" }; /* beside the Graph panel, full height */
    if (!wt_redock(c, &e, "wt-anim-graph", "Main", moves, 1)) return;
    KlyEntity g = kly_entity_by_guid(kly_editor_ecs(e.ed), GREETER_GUID);
    if (g) kly_editor_select(e.ed, g);
    kly_editor_show_panel(e.ed, "Anim Graphs", true);
    editor_frames(&e, 3);
    if (!click(&e, "agraph.edit.anim/greeter.kgraph")) fprintf(stderr, "klyto-screenshots: no greeter graph Edit\n");
    kly_editor_show_panel(e.ed, "Graph", true);
    kly_editor_show_panel(e.ed, "Anim Graphs", true);
    editor_frames(&e, 3);
    click(&e, "agraph.compile");
    wt_settle(&e, 10);
    click(&e, "agraph.preview");
    editor_frames(&e, 3);
    kly_editor_anim_graph_param(e.ed, "near", 1.0f);
    kly_editor_anim_graph_param(e.ed, "distance", 3.0f);
    kly_editor_anim_play(e.ed, true);
    /* the whole graph in view: zoom out about the canvas' corner, pan */
    float ox = e.ed->vp.x + 4.0f, oy = e.ed->vp.y + 4.0f;
    wt_wheel(&e, ox, oy, -1.0f);
    wt_wheel(&e, ox, oy, -1.0f);
    wt_middle_drag(&e, e.ed->vp.x + 200.0f, e.ed->vp.y + 200.0f, 330.0f, 170.0f);
    editor_frames(&e, 60);
    editor_capture(c, &e, "walkthrough-anim-graph");
    editor_close(&e);
}

static void shot_cameras_panel(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "wt-cameras", "Main")) return;
    KlyEntity ic = kly_entity_by_guid(kly_editor_ecs(e.ed), 5350631499571922434ull); /* intro_camera */
    if (ic) kly_editor_select(e.ed, ic);
    kly_editor_show_panel(e.ed, "Cameras", true);
    EdAnim *a = ed_anim(e.ed);
    if (a) a->cam.show_gizmos = true;
    wt_aim(&e, kly_v3(14.5f, 2.9f, 13.0f), kly_v3(19.0f, 1.8f, 19.5f)); /* under the ceiling */
    editor_frames(&e, 4);
    editor_capture(c, &e, "walkthrough-cameras-panel");
    editor_close(&e);
}

const Shot docs_walkthrough_shots[] = {
    { "walkthrough-new-project", shot_new_project },
    { "walkthrough-zone-settings", shot_zone_settings },
    { "walkthrough-rooms-hall-top", shot_rooms_hall_top },
    { "walkthrough-terrain-panel", shot_terrain_panel },
    { "walkthrough-character-panel", shot_character_panel },
    { "walkthrough-anim-graph", shot_anim_graph },
    { "walkthrough-cameras-panel", shot_cameras_panel },
    { "walkthrough-spirit-hall", shot_spirit_hall },
    { "walkthrough-portal-glow", shot_portal_glow },
    { "walkthrough-hud", shot_hud },
    { "walkthrough-code-panel", shot_code_panel },
    { "walkthrough-jac-hall", shot_jac_hall },
    { NULL, NULL },
};
