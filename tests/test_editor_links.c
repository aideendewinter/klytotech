/* Editor tests: linking worlds. Portals (Add Portal, the link tool, the
 * Inspector's link, the Links panel, links.klinks and the runtime crossing
 * the link), shift effects (.kfx edits, undo, save, preview), the place
 * pickers (KLY_POINT_IN, KLY_HALF_EXTENTS, effect assets) and door tiles
 * that bring their collider. Screenshots go to $KLY_EDITOR_SCREENSHOTS. */
#include "test_editor_util.h"
#include "runtime_fixtures.h"

#include "../engine/editor/ed_internal.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/editor_links.h"
#include "kly/physics.h"
#include "kly/portal.h"
#include "kly/shift_fx.h"
#include "kly/world.h"

#include <math.h>

#define MAIN_PORTAL 5350631499571921664ull    /* portal_to_meadow (Main) */
#define MEADOW_PORTAL 5350631499571921665ull  /* portal_to_hall (Outdoors) */
#define PORTAL_MODEL 8751538168900059013ull   /* models/portal_frame.glb */

static void jac_root(EdT *t, char *root, size_t cap) {
    snprintf(root, cap, "%s/jac", t->dir);
    rf_copy_example(root);
}

static char *read_text(const char *root, const char *rel) {
    size_t n;
    return rf_read_rel(root, rel, &n);
}

static KlyEntity named(EdT *t, const char *name) {
    KlyEcs *ecs = kly_editor_ecs(t->ed);
    for (uint32_t i = 1; i < 65536; i++) {
        KlyEntity e = kly_entity_from_index(ecs, i);
        if (e && kly_entity_alive(ecs, e) && kly_entity_name(ecs, e) && !strcmp(kly_entity_name(ecs, e), name)) return e;
    }
    return 0;
}

static void esc(EdT *t) {
    KlyEvent e = { .type = KLY_EVENT_KEY_DOWN };
    e.key.key = KLY_KEY_ESCAPE;
    kly_editor_feed(t->ed, &e);
    e.type = KLY_EVENT_KEY_UP;
    kly_editor_feed(t->ed, &e);
}

/* ---- portal links in the example ---- */

/* The example's Main <-> Outdoors link, unlinked and linked again with the
 * link tool (select a portal, Link Portal To..., then the other world's
 * portal in the outliner), saves the same links.klinks byte for byte. */
KLY_TEST(editor_links_relinks_the_example_portals) {
    EdT t;
    edt_init(&t, "links_example", 1280, 800, true);
    char root[600];
    jac_root(&t, root, sizeof root);
    char *orig = read_text(root, "links.klinks");
    KLY_REQUIRE(orig && strstr(orig, "portal a=5350631499571921664 b=5350631499571921665"));
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    kly_editor_assets_wait(t.ed);
    edt_frames(&t, 3);
    /* the index: both portals, the far one from its zone file */
    KLY_EXPECT(kly_editor_portal_count(t.ed) >= 2);
    KlyEditorPortal pa, pb;
    KLY_REQUIRE(kly_editor_portal_find(t.ed, MAIN_PORTAL, &pa));
    KLY_REQUIRE(kly_editor_portal_find(t.ed, MEADOW_PORTAL, &pb));
    KLY_EXPECT_STR(pa.world, "Main");
    KLY_EXPECT_STR(pb.world, "Outdoors");
    KLY_EXPECT_STR(pa.name, "portal_to_meadow");
    KLY_EXPECT(pa.loaded);
    KLY_EXPECT(!pb.loaded);
    KLY_EXPECT_EQ_INT(kly_editor_portal_link_count(t.ed), 1);
    KlyEditorPortalLink l;
    KLY_REQUIRE(kly_editor_portal_link_find(t.ed, MEADOW_PORTAL, &l));
    KLY_EXPECT_EQ_U64(l.a, MAIN_PORTAL);
    KLY_EXPECT(!l.one_way);

    /* The Inspector's KlyPortal section shows the link; the viewport draws
     * the face and where it leads. */
    KlyEntity e = named(&t, "portal_to_meadow");
    KLY_REQUIRE(e);
    kly_editor_select(t.ed, e);
    kly_editor_run_command(t.ed, "edit.focus");
    kly_editor_show_panel(t.ed, "Inspector", true);
    kly_editor_show_panel(t.ed, "Links", true);
    edt_frames(&t, 6);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "inspector.portal.link", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "inspector.portal.unlink", NULL));
    char an[64];
    snprintf(an, sizeof an, "viewport.portal.%llu", (unsigned long long)MAIN_PORTAL);
    KLY_EXPECT(kly_editor_ui_find(t.ed, an, NULL));
    edt_shot(&t, "m1_links_portal_viewport");

    /* Unlink (the Links panel's button): gone from links.klinks once saved. */
    snprintf(an, sizeof an, "links.unlink.%llu", (unsigned long long)MAIN_PORTAL);
    KLY_REQUIRE(edt_click(&t, an, false));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(kly_editor_portal_link_count(t.ed), 0);
    KLY_EXPECT(kly_editor_save(t.ed));
    char *now = read_text(root, "links.klinks");
    KLY_EXPECT(now && !strstr(now, "portal a="));
    kly_free(now);
    /* undo / redo */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_editor_portal_link_count(t.ed), 1);
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT_EQ_INT(kly_editor_portal_link_count(t.ed), 0);

    /* The link tool: the selected portal, then the far one picked in the
     * outliner after switching world. */
    KLY_EXPECT(kly_editor_run_command(t.ed, "portal.link"));
    KLY_EXPECT_EQ_U64(kly_editor_portal_link_tool_from(t.ed), MAIN_PORTAL);
    KLY_REQUIRE(kly_editor_set_active_zone(t.ed, "Outdoors", kly_iv3(0, 0, 0)));
    kly_editor_show_panel(t.ed, "Links", false); /* it floats over the outliner */
    kly_editor_show_panel(t.ed, "Outliner", true);
    /* the Meadow's list (props and their colliders) takes the column */
    kly_editor_show_panel(t.ed, "Zone Map", false);
    kly_editor_show_panel(t.ed, "Zone Settings", false);
    edt_frames(&t, 6);
    KLY_REQUIRE(edt_click(&t, "portal_to_hall", false));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_U64(kly_editor_portal_link_tool_from(t.ed), 0);
    KLY_EXPECT_EQ_INT(kly_editor_portal_link_count(t.ed), 1);
    KLY_REQUIRE(kly_editor_portal_link_find(t.ed, MAIN_PORTAL, &l));
    KLY_EXPECT(!l.one_way);
    kly_editor_show_panel(t.ed, "Links", true);
    kly_editor_show_panel(t.ed, "Zone Map", true);
    edt_frames(&t, 3);
    edt_shot(&t, "m1_links_panel");
    KLY_EXPECT(kly_editor_save(t.ed));
    now = read_text(root, "links.klinks");
    KLY_EXPECT_STR(now ? now : "", orig);
    kly_free(now);

    /* One-way from the meadow: the meadow's portal is the source. */
    KLY_EXPECT(kly_editor_portal_set_one_way(t.ed, MEADOW_PORTAL, true));
    KLY_REQUIRE(kly_editor_portal_link_find(t.ed, MAIN_PORTAL, &l));
    KLY_EXPECT(l.one_way);
    KLY_EXPECT_EQ_U64(l.a, MEADOW_PORTAL);
    KLY_EXPECT(kly_editor_save(t.ed));
    now = read_text(root, "links.klinks");
    KLY_EXPECT(now && strstr(now, "portal a=5350631499571921665 b=5350631499571921664 zone-a=\"w:Outdoors/x+0000.y+0000.z+0000\" "
                                  "zone-b=\"w:Main/x+0000.y+0000.z+0000\" one-way=#true"));
    kly_free(now);
    /* a portal takes part in one link */
    KLY_EXPECT(!kly_editor_link_portals(t.ed, MAIN_PORTAL, MEADOW_PORTAL, false));
    /* Look through: the camera in the meadow, in front of its portal */
    KLY_EXPECT(kly_editor_portal_look_through(t.ed, MAIN_PORTAL));
    KLY_EXPECT_STR(kly_world_key(kly_editor_world(t.ed)), "Outdoors");
    edt_frames(&t, 6);
    edt_shot(&t, "m1_links_look_through");
    kly_free(orig);
    edt_fini(&t);
}

/* ---- Add Portal ---- */

KLY_TEST(editor_links_add_portal) {
    EdT t;
    edt_init(&t, "links_add", 1280, 800, true);
    char root[600];
    jac_root(&t, root, sizeof root);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    kly_editor_assets_wait(t.ed);
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(kly_editor_model_portal_faces(t.ed, PORTAL_MODEL), 1);
    uint32_t before = kly_editor_portal_count(t.ed);
    /* the dialog (Edit > Add Portal...) */
    KLY_EXPECT(kly_editor_run_command(t.ed, "portal.add"));
    edt_frames(&t, 4);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "portal.add.model", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "models/portal_frame.glb", NULL) || kly_editor_ui_find(t.ed, "portal.add.ok", NULL));
    edt_shot(&t, "m1_add_portal_dialog");
    KLY_REQUIRE(edt_click(&t, "portal.add.ok", false));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(kly_editor_portal_count(t.ed), before + 1);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity e = kly_editor_selected(t.ed);
    KLY_REQUIRE(e && kly_has(ecs, e, KlyPortal));
    KLY_EXPECT_EQ_U64(kly_get(ecs, e, KlyPortal)->mesh, PORTAL_MODEL);
    KLY_EXPECT_EQ_U64(kly_get(ecs, e, KlyStaticMesh)->asset, PORTAL_MODEL);
    KLY_EXPECT_EQ_INT(kly_get(ecs, e, KlyCollider)->type, KLY_SHAPE_MESH);
    KLY_EXPECT_EQ_INT(kly_get(ecs, e, KlyRigidBody)->motion, KLY_MOTION_STATIC);
    /* one undo step */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(!kly_entity_alive(ecs, e));
    KLY_EXPECT_EQ_INT(kly_editor_portal_count(t.ed), before);
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT_EQ_INT(kly_editor_portal_count(t.ed), before + 1);
    /* through the API, then linked to the meadow's portal (unlinked first) */
    KlyEntity p2 = kly_editor_add_portal(t.ed, PORTAL_MODEL, 0, kly_v3(20, 0.2f, 30));
    KLY_REQUIRE(p2);
    uint64_t g2 = kly_portal_guid(ecs, p2);
    KLY_EXPECT(kly_editor_unlink_portal(t.ed, MEADOW_PORTAL));
    KLY_EXPECT(kly_editor_link_portals(t.ed, g2, MEADOW_PORTAL, false));
    KLY_EXPECT(kly_editor_save(t.ed));
    char *now = read_text(root, "links.klinks");
    char want[160];
    snprintf(want, sizeof want, "b=%llu", (unsigned long long)KLY_MAX(g2, MEADOW_PORTAL));
    KLY_EXPECT(now && strstr(now, want));
    kly_free(now);
    edt_fini(&t);
}

/* Two portals linked within the Entrance Hall show the hall through each
 * other in the viewport: the runtime's portal renderer draws their views.
 * (The example's portal to the Meadow, in another world, has its exit end
 * among the surfaces too: see the next test.) */
KLY_TEST(editor_links_viewport_draws_portal_views) {
    EdT t;
    edt_init(&t, "links_view", 1280, 800, true);
    char root[600];
    jac_root(&t, root, sizeof root);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    kly_editor_assets_wait(t.ed);
    KLY_REQUIRE(kly_editor_set_active_zone(t.ed, "Main", kly_iv3(0, 0, 0)));
    KlyEntity a = kly_editor_add_portal(t.ed, PORTAL_MODEL, 0, kly_v3(8, 0.2f, 16));
    KlyEntity b = kly_editor_add_portal(t.ed, PORTAL_MODEL, 0, kly_v3(13, 0.2f, 6));
    KLY_REQUIRE(a && b);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    uint64_t ga = kly_portal_guid(ecs, a), gb = kly_portal_guid(ecs, b);
    KLY_REQUIRE(kly_editor_link_portals(t.ed, ga, gb, false));
    kly_editor_select(t.ed, 0);
    /* in front of portal A (the model faces +Z), looking at it */
    t.ed->vp.cam.pos = kly_v3(8, 1.6f, 19);
    t.ed->vp.cam.yaw = 0.0f;
    t.ed->vp.cam.pitch = 0.0f;
    edt_frames(&t, 4);
    const EdScene *sc = &t.ed->scene;
    uint32_t mine = 0;
    for (uint32_t i = 0; i < sc->portals.len; i++) {
        const KlyPortalSurface *s = &sc->portals.data[i];
        if (i) KLY_EXPECT(sc->portals.data[i - 1].guid < s->guid);
        if (s->guid == ga) KLY_EXPECT_EQ_U64(s->partner, gb);
        mine += s->guid == ga || s->guid == gb;
        if (s->world == kly_editor_world(t.ed)) KLY_EXPECT(s->flags & KLY_PORTAL_SOURCE);
        else KLY_EXPECT(!(s->flags & KLY_PORTAL_SOURCE)); /* another world's exit end */
    }
    KLY_EXPECT_EQ_INT(mine, 2);
    if (t.rhi) {
        EdSceneGpuStats st = ed_scene_gpu_stats(ed_gpu_scene(t.ed->gpu));
        KLY_EXPECT(st.portal_views >= 1);
        edt_shot(&t, "links_viewport_portal_view");
    }
    /* unlinked: no views */
    KLY_EXPECT(kly_editor_unlink_portal(t.ed, ga));
    edt_frames(&t, 2);
    mine = 0;
    for (uint32_t i = 0; i < sc->portals.len; i++) mine += sc->portals.data[i].guid == ga || sc->portals.data[i].guid == gb;
    KLY_EXPECT_EQ_INT(mine, 0);
    edt_fini(&t);
}

/* A portal into another world: the editor loads the linked zone (the
 * Meadow, in Outdoors) read-only and the viewport draws the view through
 * the hall's portal from it, as the game does, instead of a flat colour.
 * The Meadow stays out of the viewport itself, can't be picked, and
 * leaves the project unsaved-free. */
static void portal_into_another_world(EdT *t) {
    char root[600];
    jac_root(t, root, sizeof root);
    KLY_REQUIRE(kly_editor_open_project(t->ed, root));
    kly_editor_assets_wait(t->ed);
    KLY_REQUIRE(kly_editor_set_active_zone(t->ed, "Main", kly_iv3(0, 0, 0)));
    edt_frames(t, 3);
    KlyProject *p = kly_editor_project(t->ed);
    KlyWorld *outdoors = kly_project_world(p, "Outdoors");
    KLY_REQUIRE(outdoors);
    KlyZoneKey meadow = kly_world_zone_at_cell(outdoors, kly_iv3(0, 0, 0));
    KLY_REQUIRE(meadow);
    EdResident *r = ed_zones_find(t->ed, meadow);
    KLY_REQUIRE(r);
    KLY_EXPECT(r->foreign && r->loaded);
    /* in the scene as another world's zone, with something to draw */
    const EdScene *sc = &t->ed->scene;
    bool found = false;
    for (uint32_t i = 0; i < sc->zones.len; i++) {
        const EdSceneZone *z = &sc->zones.data[i];
        if (z->key != meadow) continue;
        found = true;
        KLY_EXPECT(z->world == outdoors);
        KLY_EXPECT(z->mesh_count + z->box_count > 0);
    }
    KLY_EXPECT(found);
    /* the hall's portal looks out of the Meadow's (an exit only) */
    bool src = false, exit = false;
    for (uint32_t i = 0; i < sc->portals.len; i++) {
        const KlyPortalSurface *s = &sc->portals.data[i];
        if (s->guid == MAIN_PORTAL) src = s->partner == MEADOW_PORTAL && (s->flags & KLY_PORTAL_SOURCE);
        if (s->guid == MEADOW_PORTAL) exit = s->world == outdoors && !(s->flags & KLY_PORTAL_SOURCE);
    }
    KLY_EXPECT(src && exit);
    KLY_EXPECT_EQ_INT(kly_editor_unsaved(t->ed, NULL), 0);
    if (t->rhi) {
        /* in front of the hall's portal (at 10, 0.2, 20; the model faces +Z), looking at it */
        t->ed->vp.cam.pos = kly_v3(10, 1.6f, 23);
        t->ed->vp.cam.yaw = 0.0f;
        t->ed->vp.cam.pitch = 0.0f;
        edt_frames(t, 4);
        EdSceneGpuStats st = ed_scene_gpu_stats(ed_gpu_scene(t->ed->gpu));
        KLY_EXPECT(st.portal_views >= 1);
        edt_shot(t, "links_viewport_portal_other_world");
    }
    /* another active zone without such a portal lets the Meadow go */
    KLY_REQUIRE(kly_editor_set_active_zone(t->ed, "Outdoors", kly_iv3(0, 0, 0)));
    edt_frames(t, 2);
    r = ed_zones_find(t->ed, meadow);
    KLY_EXPECT(r && !r->foreign); /* now the zone being edited */
}

KLY_TEST(editor_links_viewport_draws_a_portal_into_another_world) {
    EdT t;
    edt_init(&t, "links_view_world", 1280, 800, true);
    portal_into_another_world(&t); /* its REQUIREs return here, so the editor is freed either way */
    edt_fini(&t);
}

/* ---- linked in the editor, crossed by the runtime ---- */

/* Worlds Main and Outdoors with a floor and a portal each (A in Main at
 * (64, 1, 64) facing +Z, B in Outdoors at (10, 1, 20) facing -X), not
 * linked: the editor links them. */
static void two_worlds(const char *root) {
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ .name = "Two worlds" });
    const char *keys[] = { "Main", "Outdoors" };
    for (int i = 0; i < 2; ++i) {
        KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = keys[i], .seed = 7 + (uint64_t)i });
        KlyIVec3 c = kly_iv3(0, 0, 0);
        KlyZoneKey k;
        KLY_CHECK(kly_world_zone_create(w, &c, 1, NULL, &k));
        if (i == 0) kly_project_set_start_zone(p, k);
        char text[1024], rel[128];
        snprintf(text, sizeof text,
                 "zone \"x+0000.y+0000.z+0000\" world=\"%s\"\n"
                 "entity %d { KlyTransform { pos 64.0 -0.5 64.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                 "    KlyRigidBody motion=0 friction=0.5 gravity_factor=1.0 allow_sleeping=#true\n"
                 "    KlyCollider type=1 { half_extents 64.0 0.5 64.0; } }\n"
                 "entity %d { KlyName name=\"%s\"\n    KlyTransform { pos %s; rot %s; scale 1.0 1.0 1.0; }\n    KlyPortal\n}\n",
                 keys[i], 100 + i, i == 0 ? 0xa000 : 0xb000, i == 0 ? "portal_a" : "portal_b",
                 i == 0 ? "64.0 1.0 64.0" : "10.0 1.0 20.0", i == 0 ? "0.0 0.0 0.0 1.0" : "0.0 -0.70710677 0.0 0.70710677");
        snprintf(rel, sizeof rel, "worlds/%s/zones/x+0000.y+0000.z+0000.kzone", keys[i]);
        rf_write(root, rel, text);
    }
    KLY_CHECK(kly_project_pair_worlds(p, "Main", "Outdoors", false));
    KLY_CHECK(kly_project_save(p, root));
    kly_project_destroy(p);
}

static void give_faces(KlyRuntime *rt) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    uint64_t guids[] = { 0xa000, 0xb000 };
    for (int i = 0; i < 2; ++i) {
        KlyEntity e = kly_entity_by_guid(ecs, guids[i]);
        const KlyPortal *p = e ? kly_get(ecs, e, KlyPortal) : NULL;
        if (!p || p->face_ready) continue;
        KlyPortalFace f = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 1.0f, 1.5f } };
        kly_portal_set_face(ecs, e, &f);
    }
}

KLY_TEST(editor_links_portal_link_is_crossed_by_the_runtime) {
    char root[512];
    two_worlds(rf_dir("links-cross", root, sizeof root));
    {
        EdT t;
        edt_init(&t, "links_cross", 960, 640, false);
        KLY_REQUIRE(kly_editor_open_project(t.ed, root));
        edt_frames(&t, 2);
        KLY_EXPECT_EQ_INT(kly_editor_portal_count(t.ed), 2);
        KLY_EXPECT_EQ_INT(kly_editor_portal_link_count(t.ed), 0);
        /* the Links panel: Portal A, Portal B, Link */
        KLY_EXPECT(!kly_editor_link_portals(t.ed, 0xa000, 0xa000, false));
        KLY_EXPECT(kly_editor_link_portals(t.ed, 0xb000, 0xa000, false));
        KLY_EXPECT(kly_editor_save(t.ed));
        edt_fini(&t);
    }
    char *klinks = read_text(root, "links.klinks");
    KLY_EXPECT(klinks && strstr(klinks, "portal a=40960 b=45056 zone-a=\"w:Main/x+0000.y+0000.z+0000\" "
                                        "zone-b=\"w:Outdoors/x+0000.y+0000.z+0000\"\n"));
    kly_free(klinks);
    /* What Play runs: the runtime reads the project's files. */
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "" });
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity p = kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Main", .pos = { 64.3f, 1.2f, 68.0f } });
    KLY_REQUIRE(p);
    kly_set(ecs, p, KlyPortalTraveller, { .prev_world = 0 });
    KLY_REQUIRE(kly_runtime_settle(rt, 0));
    give_faces(rt);
    for (int i = 0; i < 4; ++i) {
        kly_runtime_tick(rt);
        give_faces(rt);
    }
    rf_key(rt, KLY_KEY_W, true);
    KlyWorld *outdoors = kly_runtime_world(rt, "Outdoors");
    KlyZoneRef a = { 0 };
    for (int i = 0; i < 120; ++i) {
        kly_runtime_tick(rt);
        if (kly_runtime_view_active(rt, 0, &a) && a.world == outdoors) break;
    }
    rf_key(rt, KLY_KEY_W, false);
    KLY_EXPECT(a.world == outdoors);
    KLY_EXPECT_EQ_INT(kly_get(ecs, p, KlyPortalTraveller)->crossings, 1);
    kly_runtime_destroy(rt);
}

/* ---- shift effects ---- */

KLY_TEST(editor_links_effect_edits_round_trip) {
    EdT t;
    edt_init(&t, "links_fx", 1280, 800, true);
    char root[600];
    jac_root(&t, root, sizeof root);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    kly_editor_assets_wait(t.ed);
    KLY_REQUIRE(kly_editor_open_effect(t.ed, 0, "fx/shift_death.kfx"));
    const char *path = NULL;
    const KlyShiftFx *fx = kly_editor_effect(t.ed, &path);
    KLY_REQUIRE(fx);
    KLY_EXPECT_STR(path, "fx/shift_death.kfx");
    KLY_EXPECT_EQ_INT(fx->builtin, KLY_FX_DISSOLVE);
    KLY_EXPECT_NEAR(fx->duration_s, 1.5f, 1e-6f);
    KLY_EXPECT(!kly_editor_effect_unsaved(t.ed));
    /* opening and saving leaves the file as it was */
    char *orig = read_text(root, "assets/fx/shift_death.kfx");
    KLY_EXPECT(kly_editor_save(t.ed));
    char *now = read_text(root, "assets/fx/shift_death.kfx");
    KLY_EXPECT_STR(now ? now : "", orig ? orig : "-");
    kly_free(now);
    /* an edit: undo, redo, save, read back */
    KlyShiftFx e = *fx;
    e.duration_s = 2.25f;
    e.builtin = KLY_FX_RADIAL_WIPE;
    snprintf(e.composite, sizeof e.composite, "radial-wipe");
    KLY_EXPECT(kly_editor_effect_set(t.ed, &e));
    KLY_EXPECT(kly_editor_effect_unsaved(t.ed));
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_NEAR(kly_editor_effect(t.ed, NULL)->duration_s, 1.5f, 1e-6f);
    KLY_EXPECT(!kly_editor_effect_unsaved(t.ed));
    KLY_EXPECT(kly_editor_redo(t.ed));
    /* the panel: + shake adds a camera shake curve (one undo step) */
    kly_editor_show_panel(t.ed, "Effects", true);
    edt_frames(&t, 4);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "fx.composite", NULL));
    KLY_REQUIRE(edt_click(&t, "fx.add_curve.shake", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_shift_fx_curve(kly_editor_effect(t.ed, NULL), "shake") != NULL);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "fx.curve.shake", NULL));
    KlyStrBuf names = { 0 };
    KLY_EXPECT(ed_unsaved(t.ed, &names, false) >= 1);
    KLY_EXPECT(strstr(kly_sb_cstr(&names), "assets/fx/shift_death.kfx") != NULL);
    kly_sb_free(&names);
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(!kly_editor_effect_unsaved(t.ed));
    KlyShiftFx back;
    KlyStrBuf err = { 0 }, full = { 0 };
    kly_path_join(&full, root, "assets/fx/shift_death.kfx");
    KLY_REQUIRE(kly_shift_fx_load(kly_sb_cstr(&full), &back, &err));
    KLY_EXPECT_NEAR(back.duration_s, 2.25f, 1e-6f);
    KLY_EXPECT_EQ_INT(back.builtin, KLY_FX_RADIAL_WIPE);
    KLY_EXPECT(kly_shift_fx_curve(&back, "shake") != NULL);
    KLY_EXPECT_EQ_INT(back.post_count, 1); /* kept */
    KLY_EXPECT_EQ_INT(back.cue_count, 1);
    KlyStrBuf w = { 0 };
    kly_shift_fx_write(&back, &w);
    now = read_text(root, "assets/fx/shift_death.kfx");
    KLY_EXPECT_STR(now ? now : "", kly_sb_cstr(&w));
    kly_free(now);
    kly_sb_free(&w);
    kly_sb_free(&err);
    kly_sb_free(&full);
    /* New Effect: a dissolve in assets/fx, known to the database */
    uint64_t guid = 0;
    KLY_EXPECT(kly_editor_new_effect(t.ed, "Door Whoosh", &guid));
    KLY_EXPECT(guid != 0);
    KLY_EXPECT(kly_editor_effect(t.ed, &path) && !strcmp(path, "fx/door_whoosh.kfx"));
    now = read_text(root, "assets/fx/door_whoosh.kfx");
    KLY_EXPECT(now && strstr(now, "composite \"dissolve\""));
    kly_free(now);
    KLY_EXPECT(!kly_editor_new_effect(t.ed, "door whoosh", NULL)); /* exists */
    /* Preview: the viewport blends into the sky at t */
    KLY_REQUIRE(kly_editor_open_effect(t.ed, 0, "fx/shift_death.kfx"));
    kly_editor_show_panel(t.ed, "Viewport", true);
    edt_frames(&t, 3);
    KlyEditorRect vr = { 0 };
    KLY_EXPECT(kly_editor_ui_find(t.ed, "viewport.image", &vr));
    uint32_t sky0 = edt_count_sky(&t, vr.x, vr.y, vr.w, vr.h);
    kly_editor_effect_preview(t.ed, true, 0.6f);
    float u = 0, tt = 0;
    KLY_EXPECT(kly_editor_effect_preview_blend(t.ed, &u, &tt));
    KLY_EXPECT_NEAR(u, 0.6f, 1e-6f);
    edt_frames(&t, 3);
    edt_shot(&t, "m1_effects_preview");
    if (t.px) KLY_EXPECT(edt_count_sky(&t, vr.x, vr.y, vr.w, vr.h) != sky0);
    kly_editor_effect_preview(t.ed, false, -1);
    KLY_EXPECT(!kly_editor_effect_preview_blend(t.ed, NULL, NULL));
    /* Opening another effect over unsaved changes asks first (the
     * unsaved-changes prompt): Cancel keeps the open one, Discard drops its
     * changes, Save writes it; either then opens the other. */
    char *death = read_text(root, "assets/fx/shift_death.kfx");
    e = *kly_editor_effect(t.ed, NULL);
    e.duration_s = 3.0f;
    KLY_REQUIRE(kly_editor_effect_set(t.ed, &e));
    KLY_EXPECT(!kly_editor_open_effect(t.ed, 0, "fx/door_whoosh.kfx"));
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_UNSAVED);
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "prompt.unsaved", NULL));
    edt_shot(&t, "fx_open_unsaved_prompt");
    KLY_EXPECT(kly_editor_prompt_choose(t.ed, KLY_EDITOR_CHOICE_CANCEL));
    KLY_EXPECT(kly_editor_effect(t.ed, &path) && !strcmp(path, "fx/shift_death.kfx"));
    KLY_EXPECT(kly_editor_effect_unsaved(t.ed));
    KLY_EXPECT(!kly_editor_open_effect(t.ed, 0, "fx/door_whoosh.kfx"));
    KLY_EXPECT(kly_editor_prompt_choose(t.ed, KLY_EDITOR_CHOICE_DISCARD));
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_NONE);
    KLY_EXPECT(kly_editor_effect(t.ed, &path) && !strcmp(path, "fx/door_whoosh.kfx"));
    now = read_text(root, "assets/fx/shift_death.kfx");
    KLY_EXPECT_STR(now ? now : "", death ? death : "-"); /* discarded */
    kly_free(now);
    e = *kly_editor_effect(t.ed, NULL);
    e.duration_s = 0.75f;
    KLY_REQUIRE(kly_editor_effect_set(t.ed, &e));
    KLY_EXPECT(!kly_editor_open_effect(t.ed, 0, "fx/shift_death.kfx"));
    KLY_EXPECT(kly_editor_prompt_choose(t.ed, KLY_EDITOR_CHOICE_SAVE));
    KLY_EXPECT(kly_editor_effect(t.ed, &path) && !strcmp(path, "fx/shift_death.kfx"));
    KLY_EXPECT(!kly_editor_effect_unsaved(t.ed));
    now = read_text(root, "assets/fx/door_whoosh.kfx");
    KLY_EXPECT(now && strstr(now, "duration 0.75"));
    kly_free(now);
    kly_free(death);
    kly_free(orig);
    edt_fini(&t);
}

/* Choosing custom as the Composite sticks before a shader name is typed
 * (saved as "custom", not as the built-in it had). */
KLY_TEST(editor_links_effect_custom_composite_sticks) {
    EdT t;
    edt_init(&t, "links_fx_custom", 1280, 800, false);
    char root[600];
    jac_root(&t, root, sizeof root);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    kly_editor_assets_wait(t.ed);
    KLY_REQUIRE(kly_editor_new_effect(t.ed, "Custom Test", NULL));
    KLY_EXPECT_EQ_INT(kly_editor_effect(t.ed, NULL)->builtin, KLY_FX_DISSOLVE);
    kly_editor_show_panel(t.ed, "Effects", true);
    edt_frames(&t, 4);
    KLY_REQUIRE(edt_click(&t, "fx.composite", false));
    edt_frames(&t, 3); /* a combo's popup is placed on its second frame */
    KLY_REQUIRE(edt_click(&t, "custom", false));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(kly_editor_effect(t.ed, NULL)->builtin, KLY_FX_CUSTOM);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "fx.shader", NULL));
    KLY_EXPECT(kly_editor_effect_unsaved(t.ed));
    KLY_EXPECT(kly_editor_save(t.ed));
    char *now = read_text(root, "assets/fx/custom_test.kfx");
    KLY_EXPECT(now && strstr(now, "composite \"custom\""));
    kly_free(now);
    KlyShiftFx back;
    KlyStrBuf err = { 0 }, full = { 0 };
    kly_path_join(&full, root, "assets/fx/custom_test.kfx");
    KLY_REQUIRE(kly_shift_fx_load(kly_sb_cstr(&full), &back, &err));
    KLY_EXPECT_EQ_INT(back.builtin, KLY_FX_CUSTOM);
    kly_sb_free(&err);
    kly_sb_free(&full);
    /* an empty shader name stays custom and still saves a loadable file */
    KlyShiftFx e = *kly_editor_effect(t.ed, NULL);
    e.composite[0] = 0;
    KLY_REQUIRE(kly_editor_effect_set(t.ed, &e));
    KLY_EXPECT(!kly_editor_effect_unsaved(t.ed)); /* written the same as "custom" */
    edt_fini(&t);
}

/* Undoing a change to an effect that isn't open opens it and keeps the open
 * effect's unsaved changes: they stay listed as unsaved, and Save writes them. */
KLY_TEST(editor_links_effect_undo_keeps_the_open_effects_changes) {
    EdT t;
    edt_init(&t, "links_fx_stash", 1280, 800, false);
    char root[600];
    jac_root(&t, root, sizeof root);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    kly_editor_assets_wait(t.ed);
    KLY_REQUIRE(kly_editor_new_effect(t.ed, "First", NULL));
    KlyShiftFx e = *kly_editor_effect(t.ed, NULL);
    e.duration_s = 2.0f;
    KLY_REQUIRE(kly_editor_effect_set(t.ed, &e)); /* step 1: first */
    KLY_REQUIRE(kly_editor_new_effect(t.ed, "Second", NULL)); /* saves first, opens second */
    e = *kly_editor_effect(t.ed, NULL);
    e.duration_s = 3.0f;
    KLY_REQUIRE(kly_editor_effect_set(t.ed, &e)); /* step 2: second */
    KLY_REQUIRE(kly_editor_save(t.ed));
    KLY_REQUIRE(kly_editor_undo(t.ed)); /* second back to 1 s: unsaved */
    KLY_EXPECT(kly_editor_effect_unsaved(t.ed));
    KLY_REQUIRE(kly_editor_undo(t.ed)); /* opens first; second's change is kept aside */
    const char *path = NULL;
    KLY_EXPECT(kly_editor_effect(t.ed, &path) && !strcmp(path, "fx/first.kfx"));
    KlyStrBuf names = { 0 };
    ed_unsaved(t.ed, &names, false);
    KLY_EXPECT(strstr(kly_sb_cstr(&names), "assets/fx/second.kfx") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&names), "assets/fx/first.kfx") != NULL);
    kly_sb_free(&names);
    /* reopening second (redo) brings its kept change back */
    KLY_REQUIRE(kly_editor_redo(t.ed));
    KLY_REQUIRE(kly_editor_redo(t.ed));
    KLY_EXPECT(kly_editor_effect(t.ed, &path) && !strcmp(path, "fx/second.kfx"));
    KLY_EXPECT_NEAR(kly_editor_effect(t.ed, NULL)->duration_s, 3.0f, 1e-6f);
    KLY_EXPECT(!kly_editor_effect_unsaved(t.ed)); /* back to what is on disk */
    /* undo both again, then Save writes the kept change too */
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_REQUIRE(kly_editor_save(t.ed));
    char *now = read_text(root, "assets/fx/second.kfx");
    KLY_EXPECT(now && strstr(now, "duration 1"));
    kly_free(now);
    now = read_text(root, "assets/fx/first.kfx");
    KLY_EXPECT(now && strstr(now, "duration 1"));
    kly_free(now);
    edt_fini(&t);
}

/* ---- place pickers ---- */

/* A game-module style component with every kind of place. */
#define TEST_PLACES_FIELDS(F)                                       \
    F(KlyVec3, half_extents, KLY_UNITS("m") KLY_HALF_EXTENTS)       \
    F(uint64_t, respawn_zone, KLY_ZONE_REF)                         \
    F(KlyVec3, respawn_pos, KLY_UNITS("m") KLY_POINT_IN("respawn_zone")) \
    F(KlyVec3, target, KLY_POINT)                                   \
    F(uint64_t, effect, KLY_ASSET_REF_OF("kfx"))
KLY_COMPONENT(TestPlaces, TEST_PLACES_FIELDS)
KLY_COMPONENT_IMPL(TestPlaces, TEST_PLACES_FIELDS)

/* The Effects panel's preview moves the viewport camera with the effect's
 * camera curves, as the game does (the "fov" curve's degrees added, the
 * view shaken by "shake"), and fires each cue as it passes it, every loop. */
KLY_TEST(editor_links_effect_preview_camera_and_cues) {
    EdT t;
    edt_init(&t, "links_fx_preview", 1280, 800, false);
    char root[600];
    jac_root(&t, root, sizeof root);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    kly_editor_assets_wait(t.ed);
    KLY_REQUIRE(kly_editor_new_effect(t.ed, "Preview Test", NULL));
    KlyShiftFx e = *kly_editor_effect(t.ed, NULL);
    e.duration_s = 0.5f;
    KlyCurve shake = { .name = "shake", .key_count = 1, .keys = { { 0, 1, KLY_CURVE_LINEAR } } };
    KlyCurve fov = { .name = "fov", .key_count = 1, .keys = { { 0, 12, KLY_CURVE_LINEAR } } };
    KLY_REQUIRE(kly_shift_fx_set_curve(&e, &shake) && kly_shift_fx_set_curve(&e, &fov));
    e.cue_count = 2;
    snprintf(e.cues[0].name, sizeof e.cues[0].name, "whoosh");
    e.cues[0].at = 0.25f;
    snprintf(e.cues[1].name, sizeof e.cues[1].name, "thud");
    e.cues[1].at = 0.75f;
    KLY_REQUIRE(kly_editor_effect_set(t.ed, &e));
    kly_editor_show_panel(t.ed, "Viewport", true);
    edt_frames(&t, 2);
    float fov_off = 0;
    KlyQuat rot;
    KLY_EXPECT(!kly_editor_effect_preview_camera(t.ed, &fov_off, &rot)); /* off */
    /* held at u = 0.6: the field of view 12 degrees wider, the view turned */
    kly_editor_effect_preview(t.ed, true, 0.6f);
    edt_frames(&t, 2);
    KLY_REQUIRE(kly_editor_effect_preview_camera(t.ed, &fov_off, &rot));
    KLY_EXPECT_NEAR(fov_off, 12.0f, 1e-4f);
    KLY_EXPECT(fabsf(rot.x) + fabsf(rot.y) + fabsf(rot.z) > 1e-5f);
    KLY_EXPECT(fabsf(rot.x) + fabsf(rot.y) + fabsf(rot.z) < 0.05f); /* a degree or so */
    /* the same u shakes the same way */
    float fov2 = 0;
    KlyQuat rot2;
    KLY_REQUIRE(kly_editor_effect_preview_camera(t.ed, &fov2, &rot2));
    KLY_EXPECT(rot2.x == rot.x && rot2.y == rot.y && rot2.z == rot.z && rot2.w == rot.w);
    /* the scrub passed the first cue: it fired once */
    const char *last = NULL;
    KLY_EXPECT_EQ_INT(kly_editor_effect_preview_cues(t.ed, &last), 1);
    KLY_EXPECT_STR(last, "whoosh");
    /* looping: 0.5 s and a pause per pass, both cues each pass */
    kly_editor_effect_preview(t.ed, true, -1.0f);
    uint32_t before = kly_editor_effect_preview_cues(t.ed, NULL);
    edt_frames(&t, 2 * 66 + 10); /* two passes and a bit (1.1 s each) */
    uint32_t fired = kly_editor_effect_preview_cues(t.ed, &last);
    KLY_EXPECT(fired - before >= 4 && fired - before <= 6);
    kly_editor_effect_preview(t.ed, false, -1);
    edt_fini(&t);
}

KLY_TEST(editor_links_place_pickers_set_fields) {
    EdT t;
    edt_init(&t, "links_places", 1280, 800, true);
    char root[600];
    jac_root(&t, root, sizeof root);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    kly_editor_assets_wait(t.ed);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    kly_register(ecs, TestPlaces);
    KlyZoneKey home = kly_editor_active_zone(t.ed);
    KlyEntity e = kly_editor_create_entity(t.ed, "Places", kly_v3(12, 1, 12));
    KLY_REQUIRE(e);
    KlyWorld *outdoors = kly_project_world(kly_editor_project(t.ed), "Outdoors");
    KLY_REQUIRE(outdoors);
    KlyZoneKey meadow = kly_world_zone_ref_at_cell(outdoors, kly_iv3(0, 0, 0)).key;
    KLY_REQUIRE(meadow);
    kly_set(ecs, e, TestPlaces, { .half_extents = { 1, 1, 1 }, .respawn_zone = meadow });
    uint64_t guid = kly_entity_guid(ecs, e);
    kly_editor_select(t.ed, e);
    kly_editor_show_panel(t.ed, "Inspector", true);
    kly_editor_show_panel(t.ed, "Viewport", true);
    kly_editor_run_command(t.ed, "edit.focus");
    edt_frames(&t, 4);
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "inspector.pickpos.TestPlaces.respawn_pos", NULL));
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "inspector.pickpos.TestPlaces.target", NULL));
    /* the box: six handles */
    KLY_EXPECT(kly_editor_ui_find(t.ed, "viewport.extent.0.0", NULL) || !t.rhi);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "viewport.extent.0.5", NULL) || !t.rhi);
    edt_shot(&t, "m1_places_box_and_pick");

    /* Pick position in another zone: the meadow opens for the click, the
     * editor comes back, the field holds the meadow's point. */
    KLY_REQUIRE(edt_click(&t, "inspector.pickpos.TestPlaces.respawn_pos", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_picking_point(t.ed));
    KLY_EXPECT_EQ_U64(kly_editor_active_zone(t.ed), meadow);
    edt_shot(&t, "m1_places_pick_in_meadow");
    KLY_REQUIRE(edt_click(&t, "viewport.image", false));
    edt_frames(&t, 3);
    KLY_EXPECT(!kly_editor_picking_point(t.ed));
    KLY_EXPECT_EQ_U64(kly_editor_active_zone(t.ed), home);
    e = kly_entity_by_guid(ecs, guid);
    KLY_REQUIRE(e);
    KlyVec3 rp = kly_get(ecs, e, TestPlaces)->respawn_pos;
    KlyAabb mb = kly_world_zone_bounds(outdoors, meadow, KLY_REGION_LIMIT);
    KLY_EXPECT(rp.x != 0 || rp.z != 0);
    KLY_EXPECT(rp.x >= mb.min.x && rp.x <= mb.max.x && rp.z >= mb.min.z && rp.z <= mb.max.z);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_get(ecs, e, TestPlaces)->respawn_pos.x == 0);
    KLY_EXPECT(kly_editor_redo(t.ed));
    /* the API: a point of the entity's own zone */
    KLY_EXPECT(kly_editor_pick_point_begin(t.ed, "TestPlaces", "target"));
    KLY_EXPECT_EQ_U64(kly_editor_active_zone(t.ed), home);
    KLY_EXPECT(kly_editor_pick_point_at(t.ed, kly_v3(3, 4, 5)));
    KLY_EXPECT_NEAR(kly_get(ecs, e, TestPlaces)->target.y, 4.0f, 1e-6f);
    /* Esc cancels and comes back */
    KLY_EXPECT(kly_editor_pick_point_begin(t.ed, "TestPlaces", "respawn_pos"));
    KLY_EXPECT_EQ_U64(kly_editor_active_zone(t.ed), meadow);
    edt_frames(&t, 2);
    esc(&t);
    edt_frames(&t, 2);
    KLY_EXPECT(!kly_editor_picking_point(t.ed));
    KLY_EXPECT_EQ_U64(kly_editor_active_zone(t.ed), home);

    /* Box handles: +X out by half a metre (the box stays centred) */
    e = kly_entity_by_guid(ecs, guid);
    kly_editor_select(t.ed, e);
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_drag_extent(t.ed, "TestPlaces", "half_extents", 1, 0.5f));
    KLY_EXPECT_NEAR(kly_get(ecs, e, TestPlaces)->half_extents.x, 1.5f, 1e-3f);
    KLY_EXPECT_NEAR(kly_get(ecs, e, TestPlaces)->half_extents.y, 1.0f, 1e-6f);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_NEAR(kly_get(ecs, e, TestPlaces)->half_extents.x, 1.0f, 1e-6f);
    /* -Y face down by 0.25: y grows */
    KLY_EXPECT(kly_editor_drag_extent(t.ed, "TestPlaces", "half_extents", 2, 0.25f));
    KLY_EXPECT_NEAR(kly_get(ecs, e, TestPlaces)->half_extents.y, 1.25f, 1e-3f);
    /* with the mouse: a drag from the +Y handle upwards */
    edt_frames(&t, 3);
    KlyEditorRect hr;
    if (t.rhi && kly_editor_ui_find(t.ed, "viewport.extent.0.3", &hr)) {
        float y0 = kly_get(ecs, e, TestPlaces)->half_extents.y;
        edt_drag_xy(&t, hr.x + hr.w * 0.5f, hr.y + hr.h * 0.5f, hr.x + hr.w * 0.5f, hr.y + hr.h * 0.5f - 40);
        edt_frames(&t, 2);
        KLY_EXPECT(kly_get(ecs, e, TestPlaces)->half_extents.y > y0 + 0.05f);
    }

    /* The effect field lists .kfx assets only. */
    KLY_REQUIRE(edt_click(&t, "inspector.field.TestPlaces.effect", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "fx/shift_death.kfx", NULL));
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "anim/intro_dolly.kspline", NULL));
    KLY_REQUIRE(edt_click(&t, "fx/shift_death.kfx", false));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_U64(kly_get(ecs, e, TestPlaces)->effect, kly_assets_find(kly_editor_assets(t.ed), "fx/shift_death.kfx"));

    /* The engine's box collider and the example's death zone are tagged. */
    const KlyTypeDesc *col = kly_component_type(ecs, KLY_ID(KlyCollider));
    bool he = false;
    for (uint32_t i = 0; col && i < col->field_count; i++) he |= !strcmp(col->fields[i].name, "half_extents") && col->fields[i].half_extents;
    KLY_EXPECT(he);
    edt_fini(&t);
}

/* ---- door tiles ---- */

/* The interior kit's door tile carries its door: a box collider and
 * JacDoor, spawned wherever a solve put a door. The editor keeps the
 * tileset's spawn as it is; the runtime gives every door its box. */
KLY_TEST(editor_links_door_tiles_have_colliders_after_a_solve) {
    EdT t;
    edt_init(&t, "links_doors", 960, 640, false);
    char root[600];
    jac_root(&t, root, sizeof root);
    char *kit = read_text(root, "tilesets/interior.ktiles");
    KLY_REQUIRE(kit && strstr(kit, "spawn name=\"door\""));
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_save(t.ed));
    edt_fini(&t);
    char *kit2 = read_text(root, "tilesets/interior.ktiles");
    KLY_EXPECT_STR(kit2 ? kit2 : "", kit);
    kly_free(kit);
    kly_free(kit2);
    /* no door entities in the zone files: the tiles bring them */
    char *zone = read_text(root, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone");
    KLY_EXPECT(zone && !strstr(zone, "JacDoor"));
    kly_free(zone);
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "" });
    KLY_REQUIRE(rt);
    kly_runtime_new_game(rt);
    kly_runtime_run_ticks(rt, 4);
    KlyRuntimePhysicsStats st = kly_runtime_physics_stats(rt);
    KLY_EXPECT(st.tile_spawns >= 1);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    uint32_t doors = 0, boxed = 0, hall_door = 0;
    for (uint32_t i = 1; i < 1u << 20 && i < kly_entity_count(ecs) + 4096; i++) {
        KlyEntity e = kly_entity_from_index(ecs, i);
        if (!e || !kly_entity_alive(ecs, e) || !kly_entity_name(ecs, e) || strcmp(kly_entity_name(ecs, e), "door") != 0) continue;
        doors++;
        const KlyCollider *c = kly_get(ecs, e, KlyCollider);
        if (c && c->type == KLY_SHAPE_BOX && fabsf(c->half_extents.y - 1.3f) < 1e-5f && kly_has(ecs, e, KlyRigidBody) &&
            kly_entity_guid(ecs, e))
            boxed++;
        /* where the generator used to write the hall's door: across the
         * doorway at (23, 1.5, 17), a quarter turn */
        const KlyTransform *tr = kly_get(ecs, e, KlyTransform);
        if (tr && fabsf(tr->pos.x - 23.0f) < 1e-3f && fabsf(tr->pos.y - 1.5f) < 1e-3f && fabsf(tr->pos.z - 17.0f) < 1e-3f &&
            fabsf(fabsf(tr->rot.y) - 0.70710678f) < 1e-4f)
            hall_door++;
    }
    KLY_EXPECT(doors >= 1);
    KLY_EXPECT_EQ_INT(boxed, doors);
    KLY_EXPECT_EQ_INT(hall_door, 1);
    KLY_EXPECT(st.tile_spawns >= doors);
    kly_runtime_destroy(rt);
}
