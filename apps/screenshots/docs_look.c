/* klyto-screenshots --set docs: the shots of docs/manual/look/ (framed as docs/manual/images/WANTED-look.md describes). */
#include "shots.h"
#include "kly/character.h"
#include "kly/editor_anim.h"
#include "kly/editor_shader.h"
#include "kly/fs.h"
#include "kly/mem.h"
#include "kly/platform.h"
#include "kly/thread.h"
#include "editor/ed_anim.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* docs_walkthrough.c */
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

#define PORTAL_HALL_GUID 0x4a41430000000300ull /* examples/jac/gen_jac.c */
#define SWING_DOOR_GUID 0x4a41430000000510ull
#define INTRO_CAMERA_GUID 0x4a41430000000602ull
#define INTRO_DIRECTOR_GUID 0x4a41430000000603ull
#define HALL_LAMP_2_GUID 0x4a41430000000702ull

static void select_guid(Ed *e, uint64_t guid) {
    KlyEntity x = kly_entity_by_guid(kly_editor_ecs(e->ed), guid);
    if (x) kly_editor_select(e->ed, x);
    else fprintf(stderr, "klyto-screenshots: no entity %016llx\n", (unsigned long long)guid);
    editor_frames(e, 2);
}

static void shot_shader_inspector(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "look-material", "Main")) return;
    select_guid(&e, PORTAL_HALL_GUID);
    wt_aim(&e, kly_v3(12.5f, 2.0f, 25.0f), kly_v3(10.0f, 1.4f, 20.0f)); /* the frame from the front */
    editor_frames(&e, 4);
    /* the Inspector scrolled down to KlyStaticMesh */
    wt_wheel(&e, (float)e.w - 170.0f, (float)e.h * 0.6f, -10.0f);
    editor_frames(&e, 20);
    editor_capture(c, &e, "look-shader-inspector-material");
    editor_close(&e);
}

/* The sitting-room lamp selected: its marker and range circles in the
 * viewport, KlyLight in the Inspector. */
static void shot_lights_selected(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "look-lights", "Main")) return;
    select_guid(&e, HALL_LAMP_2_GUID);
    wt_aim(&e, kly_v3(15.0f, 2.2f, 19.5f), kly_v3(19.5f, 1.6f, 23.6f)); /* eye height, a few metres back */
    editor_frames(&e, 20);
    editor_capture(c, &e, "look-lights-selected");
    editor_close(&e);
}

static void shot_sky_preview(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "look-sky", "Outdoors")) return;
    wt_aim(&e, kly_v3(30.0f, 2.0f, 44.0f), kly_v3(34.0f, 4.5f, 70.0f));
    e.ed->vp.show_sky = false;
    editor_frames(&e, 4);
    if (wanted(c, "look-sky-preview-off")) editor_capture(c, &e, "look-sky-preview-off");
    /* the toolbar's sky toggle (viewport.sky), set as its click does: a
     * scripted click there also reaches the viewport's picking */
    e.ed->vp.show_sky = true;
    editor_frames(&e, 10);
    if (wanted(c, "look-sky-preview-on")) editor_capture(c, &e, "look-sky-preview-on");
    editor_close(&e);
}

/* Celestial skies over the Meadow: Earth's at night (a first-quarter
 * Moon in the south-west, the stars), then the generic plane example at
 * evening, with the Environment panel's sky section open. */
static void shot_sky_celestial(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "look-sky-celestial", "Outdoors")) return;
    KlyEnvironmentDesc env;
    kly_editor_environment(e.ed, "Outdoors", &env);
    kly_celestial_earth(&env.celestial, 51.48, 0.0, 2024, 3, 17, 21.0);
    kly_editor_set_environment(e.ed, "Outdoors", &env);
    kly_editor_show_panel(e.ed, "Environment", true);
    e.ed->vp.show_sky = true;
    e.ed->vp.sky_preview = 0;
    wt_aim(&e, kly_v3(30.0f, 2.0f, 44.0f), kly_v3(20.0f, 16.0f, 54.0f)); /* up towards the south-west */
    editor_frames(&e, 12);
    if (wanted(c, "look-sky-celestial-earth")) editor_capture(c, &e, "look-sky-celestial-earth");
    kly_celestial_lattice_example(&env.celestial);
    kly_editor_set_environment(e.ed, "Outdoors", &env);
    e.ed->vp.sky_preview = 0.3 * kly_calendar_day_seconds(&env.celestial.calendar); /* evening */
    wt_aim(&e, kly_v3(30.0f, 2.0f, 44.0f), kly_v3(10.0f, 7.0f, 46.0f)); /* towards the sunset */
    editor_frames(&e, 12);
    if (wanted(c, "look-sky-celestial-plane")) editor_capture(c, &e, "look-sky-celestial-plane");
    editor_close(&e);
}
static void shot_sky_celestial_plane(Ctx *c) { if (!wanted(c, "look-sky-celestial-earth")) shot_sky_celestial(c); }

/* The installed parts and wear in the panel's character (none installed:
 * nothing changes): the library's first part and first clothing item, as
 * their checkboxes put them on. */
static void panel_items(Ed *e, KlyEntity ent) {
    const KlyCharLibrary *lib = ed_char_library(e->ed);
    KlyCharacter *ch = ent ? kly_get_mut(kly_editor_ecs(e->ed), ent, KlyCharacter) : NULL;
    if (!lib || !ch) return;
    if (kly_char_library_part_count(lib)) kly_char_add_part(ch, lib, kly_char_library_part(lib, 0)->id);
    for (uint32_t w = 0; w < kly_char_library_wear_count(lib); ++w) {
        const KlyCharWearDesc *d = kly_char_library_wear(lib, w);
        if (d->kind != KLY_CHAR_WEAR_CLOTHING) continue;
        kly_char_add_wear(ch, lib, d->id);
        break;
    }
    editor_frames(e, 2);
}

static void shot_characters(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "look-characters", "Main")) return;
    kly_editor_show_panel(e.ed, "Character", true);
    editor_frames(&e, 2);
    /* in front of the sitting room, as walkthrough-character-panel frames it
     * (made through the API: after edit.create_entity the viewport is
     * washed red) */
    KlyEntity ent = kly_editor_create_entity(e.ed, "Entity", kly_v3(17.0f, 0.2f, 14.0f));
    if (ent) kly_editor_select(e.ed, ent);
    editor_frames(&e, 3);
    if (!click(&e, "Add character")) fprintf(stderr, "klyto-screenshots: no Add character\n");
    editor_frames(&e, 2);
    panel_items(&e, ent);
    wt_aim(&e, kly_v3(17.0f, 1.3f, 11.0f), kly_v3(17.0f, 1.1f, 14.0f));
    wt_settle(&e, 200);
    if (wanted(c, "look-characters-panel")) editor_capture(c, &e, "look-characters-panel");
    if (wanted(c, "look-characters-randomized")) {
        if (!click(&e, "Randomize")) fprintf(stderr, "klyto-screenshots: no Randomize\n");
        wt_settle(&e, 200);
        editor_capture(c, &e, "look-characters-randomized");
    }
    editor_close(&e);
}

static void shot_blender_animated(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "look-blender", "Main")) return;
    select_guid(&e, SWING_DOOR_GUID);
    kly_editor_run_command(e.ed, "edit.focus");
    editor_frames(&e, 30);
    editor_capture(c, &e, "look-blender-animated-entity");
    editor_close(&e);
}

static void shot_anim_graphs_greeter(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "look-anim-graphs", "Main")) return;
    kly_editor_show_panel(e.ed, "Anim Graphs", true);
    editor_frames(&e, 3);
    static const char *const moves[] = { "Anim Graphs", "Inspector" };
    if (!wt_redock(c, &e, "look-anim-graphs", "Main", moves, 1)) return;
    KlyEntity g = kly_entity_by_guid(kly_editor_ecs(e.ed), GREETER_GUID);
    if (g) kly_editor_select(e.ed, g);
    kly_editor_show_panel(e.ed, "Animation", true);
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
    kly_editor_anim_graph_param(e.ed, "distance", 4.0f);
    if (!kly_editor_run_command(e.ed, "anim.play")) kly_editor_anim_play(e.ed, true);
    float ox = e.ed->vp.x + 4.0f, oy = e.ed->vp.y + 4.0f;
    wt_wheel(&e, ox, oy, -1.0f);
    wt_wheel(&e, ox, oy, -1.0f);
    wt_middle_drag(&e, e.ed->vp.x + 200.0f, e.ed->vp.y + 200.0f, 330.0f, 170.0f);
    editor_frames(&e, 60);
    editor_capture(c, &e, "look-anim-graphs-greeter");
    editor_close(&e);
}

static void shot_cutscenes_cameras(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "look-cameras", "Main")) return;
    select_guid(&e, INTRO_CAMERA_GUID);
    kly_editor_show_panel(e.ed, "Cameras", true);
    EdAnim *a = ed_anim(e.ed);
    if (a) a->cam.show_gizmos = true;
    /* from behind the player start, under the ceiling */
    wt_aim(&e, kly_v3(13.5f, 2.9f, 25.5f), kly_v3(18.5f, 1.6f, 17.5f));
    editor_frames(&e, 4);
    editor_capture(c, &e, "look-cutscenes-cameras");
    editor_close(&e);
}

/* The Timeline panel on the intro, its camera clip selected: the inspector
 * column with the clip's fields and the director's bindings. */
static void shot_timeline_inspector(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "look-timeline", "Main")) return;
    kly_editor_show_panel(e.ed, "Timeline", true);
    editor_frames(&e, 3);
    /* the Timeline where the viewport is, so the inspector has room */
    static const char *const moves[] = { "Timeline", "Viewport" };
    if (!wt_redock(c, &e, "look-timeline", "Main", moves, 1)) return;
    select_guid(&e, INTRO_DIRECTOR_GUID);
    kly_editor_show_panel(e.ed, "Timeline", true);
    editor_frames(&e, 4);
    kly_editor_anim_set_time(e.ed, 1.6f);
    kly_editor_timeline_select(e.ed, 0, 0, -1); /* track 0 "Shots", its camera clip */
    editor_frames(&e, 4);
    editor_capture(c, &e, "look-cutscenes-timeline-inspector");
    editor_close(&e);
}

/* Timeline > + New open over the panel: the name `greeting`, a director
 * playing it, Play on start off (a script starts it). */
static void shot_timeline_new(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "look-timeline-new", "Main")) return;
    kly_editor_show_panel(e.ed, "Timeline", true);
    editor_frames(&e, 3);
    static const char *const moves[] = { "Timeline", "Viewport" };
    if (!wt_redock(c, &e, "look-timeline-new", "Main", moves, 1)) return;
    select_guid(&e, INTRO_DIRECTOR_GUID);
    kly_editor_show_panel(e.ed, "Timeline", true);
    editor_frames(&e, 4);
    EdAnim *a = ed_anim(e.ed);
    if (a) {
        snprintf(a->tl.new_name, sizeof a->tl.new_name, "greeting");
        a->tl.new_director = true;
        a->tl.new_no_autoplay = true;
    }
    if (!click(&e, "tl.new")) fprintf(stderr, "klyto-screenshots: no Timeline + New\n");
    editor_frames(&e, 6);
    editor_capture(c, &e, "look-cutscenes-timeline-new");
    editor_close(&e);
}

/* ---- the game's HUD ---- */

static void key(KlyRuntime *rt, KlyKey k, bool down) {
    KlyEvent ev = { .type = down ? KLY_EVENT_KEY_DOWN : KLY_EVENT_KEY_UP };
    ev.key.key = k;
    kly_runtime_feed_event(rt, &ev);
}

/* The HUD after the intro: Jac walks east from the hall's west side for
 * about 1.5 s (the stamina bar drains while he moves), the frame is taken
 * as he stops. */
static void hud_capture(Ctx *c, const char *name) {
    KlyRuntime *rt = wt_game(c);
    if (!rt) { c->failed++; return; }
    kly_runtime_run_ticks(rt, 360);
    wt_place(rt, kly_v3(9.0f, 0.2f, 17.0f), -KLY_PI * 0.5f);
    key(rt, KLY_KEY_W, true);
    kly_runtime_run_ticks(rt, 90);
    key(rt, KLY_KEY_W, false);
    kly_runtime_run_ticks(rt, 1);
    kly_runtime_ui_update(rt, 1.0f / 60.0f, 1280, 720);
    wt_capture_still(c, rt, name, 1280, 720);
    kly_runtime_destroy(rt);
}

static void shot_hud(Ctx *c) {
    if (wanted(c, "look-hud-example")) hud_capture(c, "look-hud-example");
    if (wanted(c, "look-hud-before")) hud_capture(c, "look-hud-before");
}

/* ui/hud.kui and ui/hud.kstyle as look/hud's steps leave them */
static const char hud_kui[] =
    "box id=\"hud\" position=\"absolute\" left=16 top=16 padding=8 gap=4 direction=\"column\" {\n"
    "    text id=\"health\" bind=\"player.JacVitals.health\" format=\"Health {0:.0}\"\n"
    "    text id=\"deaths\" bind=\"player.JacVitals.deaths\" format=\"Deaths {0}\"\n"
    "    text \"Tired\" class=\"warning\" bind=\"player.Stamina.tired\" bind-prop=\"visible\"\n"
    "    text \"You died\" class=\"warning\" bind=\"player.JacVitals.dead\" bind-prop=\"visible\"\n"
    "    box class=\"meter\" direction=\"row\" gap=8 align-items=\"center\" {\n"
    "        text \"Stamina\" class=\"label\"\n"
    "        slider bind=\"player.Stamina.value\" bind-prop=\"value\" width=160\n"
    "    }\n"
    "    text \"Furniture and props: KayKit by Kay Lousberg (CC0), see CREDITS.md\" id=\"credits\" font-size=11 "
    "color=\"#e8e0d0b0\"\n"
    "}\n";

static const char hud_kstyle[] =
    "style \"#hud\" { background \"#10141cc0\"; radius 6 }\n"
    "style \".label\" { color \"#b8c4d0\" }\n"
    "style \".meter slider\" { accent \"#7ac77a\"; border-color \"#ffffff30\" }\n"
    "style \".warning\" { color \"#ff7060\"; font-size 20 }\n";

static bool put(const char *dir, const char *rel, const void *data, size_t size) {
    char p[1300];
    snprintf(p, sizeof p, "%s/%s", dir, rel);
    return kly_fs_write(p, data, size);
}

/* The guide's stamina bar: its HUD, style sheet and the snippet's Stamina
 * script (on the example's copy; put back after). */
static void shot_hud_after(Ctx *c) {
    char p[1300];
    size_t kui_n = 0, snip_n = 0;
    snprintf(p, sizeof p, "%s/ui/hud.kui", c->example);
    char *kui = kly_fs_read(p, &kui_n);
    char *snip = kly_fs_read("docs/manual/snippets/look-hud-stamina.c", &snip_n);
    if (!kui || !snip) {
        fprintf(stderr, "klyto-screenshots: look-hud-after: can't read the example or the snippet\n");
        c->failed++;
    } else {
        bool ok = put(c->example, "ui/hud.kui", hud_kui, sizeof hud_kui - 1) &&
                  put(c->example, "ui/hud.kstyle", hud_kstyle, sizeof hud_kstyle - 1) &&
                  put(c->example, "scripts/Stamina.c", snip, snip_n);
        if (ok) hud_capture(c, "look-hud-after");
        else c->failed++;
        put(c->example, "ui/hud.kui", kui, kui_n);
        snprintf(p, sizeof p, "%s/ui/hud.kstyle", c->example);
        kly_fs_remove(p);
        snprintf(p, sizeof p, "%s/scripts/Stamina.c", c->example);
        kly_fs_remove(p);
    }
    kly_free(kui);
    kly_free(snip);
}

/* The second name of a pair: nothing to do when the first ran the shot. */
/* ---- the Blender guides and the shader graph editor ---- */

/* UI frames each followed by a GPU frame: the editor draws its previews
 * (the material preview, the node swatches) only when it renders, and
 * their zones upload across renders, so a capture after UI frames alone
 * shows their placeholders. */
static void gpu_frames(Ed *e, int n) {
    uint8_t *px = kly_alloc((size_t)e->w * e->h * 4);
    for (int i = 0; i < n; ++i) {
        editor_frames(e, 1);
        kly_editor_render_offscreen(e->ed, px);
        kly_editor_wait_resident(e->ed);
        kly_thread_sleep_ms(5);
    }
    kly_free(px);
}

/* Scrolls the panel under (x, y) until the widget `label` is at most `top`
 * pixels down the window (the Character panel's Parts and Wear sections). */
static void scroll_to(Ed *e, const char *label, float x, float y, float top) {
    for (int i = 0; i < 40; ++i) {
        KlyEditorRect r;
        if (!kly_editor_ui_find(e->ed, label, &r) || r.y <= top) return;
        wt_wheel(e, x, y, -2.0f);
    }
}

/* Tools > Blender Location... over the editor. */
static void shot_blender_location(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "look-blender-location", "Main")) return;
    kly_editor_run_command(e.ed, "tools.blender");
    editor_frames(&e, 6);
    editor_capture(c, &e, "look-blender-location");
    editor_close(&e);
}

/* The kit's crate placed in the hall and selected; the Assets panel open
 * on the kit folder with crate.gltf's details. */
static void shot_blender_imported(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "look-blender-imported", "Main")) return;
    kly_editor_show_panel(e.ed, "Assets", true);
    editor_frames(&e, 3);
    KlyAssetRef crate = kly_assets_find(kly_editor_assets(e.ed), "kit/crate.gltf");
    KlyEntity ent = crate ? kly_editor_place_asset(e.ed, crate, kly_v3(17.0f, 0.2f, 14.0f)) : 0;
    if (!ent) fprintf(stderr, "klyto-screenshots: crate.gltf not placed\n");
    else kly_editor_select(e.ed, ent);
    wt_aim(&e, kly_v3(17.0f, 1.8f, 11.0f), kly_v3(17.0f, 0.6f, 14.0f));
    editor_frames(&e, 3);
    KlyEditorRect r;
    if (kly_editor_ui_find(e.ed, "assets.folder.kit", &r)) {
        kly_editor_ui_click(e.ed, r.x + r.w * 0.5f, r.y + r.h * 0.5f, false);
        editor_frames(&e, 1);
        kly_editor_ui_click(e.ed, r.x + r.w * 0.5f, r.y + r.h * 0.5f, true);
        editor_frames(&e, 4);
    } else {
        fprintf(stderr, "klyto-screenshots: no kit folder in Assets\n");
    }
    if (!click(&e, "asset.kit/crate.gltf")) fprintf(stderr, "klyto-screenshots: no crate.gltf tile\n");
    wt_settle(&e, 20);
    editor_capture(c, &e, "look-blender-imported");
    editor_close(&e);
}

/* A character with the Parts section in view: the horns on, with their
 * sliders and colour, the other parts listed. */
static void shot_character_items(Ctx *c, const char *name, const char *section) {
    Ed e;
    if (!wt_editor(c, &e, name, "Main")) return;
    kly_editor_show_panel(e.ed, "Character", true);
    editor_frames(&e, 2);
    KlyEntity ent = kly_editor_create_entity(e.ed, "Entity", kly_v3(17.0f, 0.2f, 14.0f));
    if (ent) kly_editor_select(e.ed, ent);
    editor_frames(&e, 3);
    if (!click(&e, "Add character")) fprintf(stderr, "klyto-screenshots: no Add character\n");
    editor_frames(&e, 2);
    const KlyCharLibrary *lib = ed_char_library(e.ed);
    KlyCharacter *ch = ent ? kly_get_mut(kly_editor_ecs(e.ed), ent, KlyCharacter) : NULL;
    if (lib && ch && !strcmp(section, "Parts")) {
        if (!kly_char_add_part(ch, lib, "horns")) fprintf(stderr, "klyto-screenshots: no horns part\n");
    } else if (lib && ch) {
        if (!kly_char_add_wear(ch, lib, "female_sportsuit01")) fprintf(stderr, "klyto-screenshots: no sportsuit\n");
        kly_char_add_wear(ch, lib, "shoes02");
    }
    editor_frames(&e, 3);
    wt_aim(&e, kly_v3(17.0f, 1.6f, 11.6f), kly_v3(17.0f, 1.3f, 14.0f));
    KlyEditorRect r;
    if (kly_editor_ui_find(e.ed, section, &r)) scroll_to(&e, section, r.x + 40.0f, (float)e.h * 0.5f, 120.0f);
    else fprintf(stderr, "klyto-screenshots: no %s section\n", section);
    wt_settle(&e, 200);
    editor_capture(c, &e, name);
    editor_close(&e);
}
static void shot_blender_part(Ctx *c) { shot_character_items(c, "look-blender-part", "Parts"); }
static void shot_blender_wear(Ctx *c) { shot_character_items(c, "look-blender-wear", "Wear"); }

/* The portal's graph in the Graph panel, the Shader Graph panel beside it
 * (the Viewport hidden: the Graph tab shares its dock), as compiled. */
static bool shader_graph_open(Ctx *c, Ed *e, const char *name) {
    if (!wt_editor(c, e, name, "Main")) return false;
    if (!kly_editor_shader_graph_open(e->ed, "materials/portal_glow.kgraph")) {
        fprintf(stderr, "klyto-screenshots: portal_glow.kgraph didn't open\n");
        c->failed++;
    }
    kly_editor_show_panel(e->ed, "Shader Graph", true);
    kly_editor_show_panel(e->ed, "Graph", true);
    kly_editor_show_panel(e->ed, "Viewport", false);
    editor_frames(e, 4);
    if (getenv("KLY_SLANGC")) kly_editor_shader_graph_compile(e->ed);
    kly_editor_shader_graph_wait(e->ed);
    kly_editor_shader_graph_previews_wait(e->ed);
    editor_frames(e, 6);
    for (int i = 0; i < 4; ++i) { /* the GPU node swatches compile, then draw a few a frame */
        kly_editor_shader_graph_previews_wait(e->ed);
        gpu_frames(e, 30);
    }
    return true;
}

static void shot_shader_graph_editor(Ctx *c) {
    Ed e;
    if (!shader_graph_open(c, &e, "look-shader-graph-editor")) return;
    editor_capture(c, &e, "look-shader-graph-editor");
    editor_close(&e);
}

/* The add-node search, opened by a right click on empty canvas left of
 * the minimap. */
static void shot_shader_node_menu(Ctx *c) {
    Ed e;
    if (!shader_graph_open(c, &e, "look-shader-node-menu")) return;
    KlyEditorRect m;
    if (!kly_editor_ui_find(e.ed, "graph.minimap", &m)) {
        fprintf(stderr, "klyto-screenshots: no graph minimap\n");
        c->failed++;
        editor_close(&e);
        return;
    }
    float x = m.x - 260.0f, y = m.y + 40.0f; /* empty canvas, right of the Custom Slang node */
    KlyEvent mv = { .type = KLY_EVENT_MOUSE_MOTION };
    mv.motion.x = x, mv.motion.y = y;
    kly_editor_feed(e.ed, &mv);
    editor_frames(&e, 2);
    KlyEvent dn = { .type = KLY_EVENT_MOUSE_BUTTON_DOWN };
    dn.button.button = KLY_MOUSE_RIGHT, dn.button.x = x, dn.button.y = y, dn.button.clicks = 1;
    kly_editor_feed(e.ed, &dn);
    editor_frames(&e, 1);
    KlyEvent up = { .type = KLY_EVENT_MOUSE_BUTTON_UP };
    up.button.button = KLY_MOUSE_RIGHT, up.button.x = x, up.button.y = y;
    kly_editor_feed(e.ed, &up);
    editor_frames(&e, 4);
    KlyEditorRect r;
    if (!kly_editor_ui_find(e.ed, "graph.search", &r)) fprintf(stderr, "klyto-screenshots: the node search didn't open\n");
    editor_capture(c, &e, "look-shader-node-menu");
    editor_close(&e);
}

/* The Material panel on the portal's material, beside the viewport. */
static void shot_shader_material_panel(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "look-shader-material", "Main")) return;
    KlyAssetRef mat = kly_assets_find(kly_editor_assets(e.ed), "materials/portal_glow.kmat");
    if (!mat || !kly_editor_material_open(e.ed, mat)) {
        fprintf(stderr, "klyto-screenshots: portal_glow.kmat didn't open\n");
        c->failed++;
    }
    kly_editor_show_panel(e.ed, "Material", true);
    select_guid(&e, PORTAL_HALL_GUID);
    wt_aim(&e, kly_v3(12.5f, 2.0f, 25.0f), kly_v3(10.0f, 1.4f, 20.0f));
    gpu_frames(&e, 60); /* the preview draws when the editor renders */
    editor_capture(c, &e, "look-shader-material-panel");
    editor_close(&e);
}

static void shot_sky_on(Ctx *c) { if (!wanted(c, "look-sky-preview-off")) shot_sky_preview(c); }
static void shot_characters_rand(Ctx *c) { if (!wanted(c, "look-characters-panel")) shot_characters(c); }
static void shot_hud_before(Ctx *c) { if (!wanted(c, "look-hud-example")) shot_hud(c); }

const Shot docs_look_shots[] = {
    { "look-shader-inspector-material", shot_shader_inspector },
    { "look-lights-selected", shot_lights_selected },
    { "look-sky-preview-off", shot_sky_preview },
    { "look-sky-preview-on", shot_sky_on },
    { "look-sky-celestial-earth", shot_sky_celestial },
    { "look-sky-celestial-plane", shot_sky_celestial_plane },
    { "look-characters-panel", shot_characters },
    { "look-characters-randomized", shot_characters_rand },
    { "look-blender-animated-entity", shot_blender_animated },
    { "look-anim-graphs-greeter", shot_anim_graphs_greeter },
    { "look-cutscenes-cameras", shot_cutscenes_cameras },
    { "look-cutscenes-timeline-inspector", shot_timeline_inspector },
    { "look-cutscenes-timeline-new", shot_timeline_new },
    { "look-hud-example", shot_hud },
    { "look-hud-before", shot_hud_before },
    { "look-hud-after", shot_hud_after },
    { "look-blender-location", shot_blender_location },
    { "look-blender-imported", shot_blender_imported },
    { "look-blender-part", shot_blender_part },
    { "look-blender-wear", shot_blender_wear },
    { "look-shader-graph-editor", shot_shader_graph_editor },
    { "look-shader-node-menu", shot_shader_node_menu },
    { "look-shader-material-panel", shot_shader_material_panel },
    { NULL, NULL },
};
