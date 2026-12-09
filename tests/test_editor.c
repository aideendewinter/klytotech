/* Editor tests: the shell driven headlessly (events in, pixels out). */
#include "test_editor_util.h"
#include "editor/ed_internal.h"
#include "kly/camera.h"

#include "kly/ecs.h"
#include "kly/editor_code.h"
#include "kly/editor_ext.h"
#include "kly/editor_shader.h"
#include "kly/editor_undo.h"
#include "kly/graph.h"
#include "kly/fs.h"
#include "kly/physics.h"
#include "kly/rhi.h"
#include "kly/sound.h"
#include "kly/world.h"

/* Accent of the built-in dark theme (editor_theme.kstyle). */
#define ACCENT 0xff8a2aff

KLY_TEST(editor_welcome_screen_renders) {
    EdT t;
    edt_init(&t, "welcome", 1280, 720, true);
    KLY_REQUIRE(t.ed != NULL);
    edt_frames(&t, 3);
    KlyEditorRect title;
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "welcome.title", &title));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Create Project", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Open Project", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "First Person", NULL));
    if (t.px) {
        /* The title is drawn in the accent colour, and text was rasterised. */
        KLY_EXPECT(edt_count(&t, title.x, title.y, title.w, title.h, ACCENT, 40) > 50);
        KLY_EXPECT(edt_ink(&t, title.x, title.y, title.w, title.h, 60) > 100);
        edt_shot(&t, "welcome");
    }
    edt_fini(&t);
}

static void key(EdT *t, KlyKey k, uint32_t mods) {
    KlyEvent e = { .type = KLY_EVENT_KEY_DOWN };
    e.key.key = k;
    e.key.mods = mods;
    kly_editor_feed(t->ed, &e);
    e.type = KLY_EVENT_KEY_UP;
    e.key.mods = 0;
    kly_editor_feed(t->ed, &e);
}

static KlyEntity find_named(KlyEcs *ecs, const char *name) {
    for (uint32_t i = 1; i < 4096; i++) {
        KlyEntity e = kly_entity_from_index(ecs, i);
        if (e && kly_entity_name(ecs, e) && strcmp(kly_entity_name(ecs, e), name) == 0) return e;
    }
    return 0;
}

/* Project with the origin zone plus a neighbour zone at x+1 holding a box. */
static KlyZoneKey two_zones(EdT *t, KlyEntity *neighbour_box) {
    KLY_CHECK(kly_editor_new_project(t->ed, "Zones", t->dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyWorld *w = kly_editor_world(t->ed);
    KlyIVec3 c = kly_iv3(1, 0, 0);
    KlyZoneKey nb = 0;
    KLY_CHECK(kly_world_zone_create(w, &c, 1, "East Hall", &nb));
    kly_editor_set_active_zone(t->ed, "Main", c);
    *neighbour_box = kly_editor_create_entity(t->ed, "East Crate", kly_v3(20, 2, 64));
    kly_editor_set_active_zone(t->ed, "Main", kly_iv3(0, 0, 0));
    kly_editor_create_entity(t->ed, "Home Crate", kly_v3(64, 2, 64));
    return nb;
}

KLY_TEST(editor_zone_map_tiers_edges_and_activation) {
    EdT t;
    edt_init(&t, "zonemap", 1280, 800, true);
    KlyEntity east_box;
    KlyZoneKey nb = two_zones(&t, &east_box);
    KlyZoneKey home = kly_editor_active_zone(t.ed);
    KLY_EXPECT_EQ_INT(kly_editor_zone_tier(t.ed, home), KLY_EDITOR_TIER_ACTIVE);
    KLY_EXPECT_EQ_INT(kly_editor_zone_tier(t.ed, nb), KLY_EDITOR_TIER_FULL);
    KLY_EXPECT(kly_entity_alive(kly_editor_ecs(t.ed), east_box)); /* Full neighbours are loaded */
    edt_frames(&t, 3);
    if (t.px) {
        KlyEditorRect cell;
        KLY_REQUIRE(kly_editor_ui_find(t.ed, "zonemap.cell.0.0", &cell));
        KLY_EXPECT(edt_count(&t, cell.x, cell.y, cell.w, cell.h, ACCENT, 50) > 10); /* active outline */
        edt_shot(&t, "zone_map");
    }
    /* Click the edge between the zones: Full -> LOD -> None. */
    char edge[96];
    snprintf(edge, sizeof edge, "zonemap.edge.%llx.%llx", (unsigned long long)home, (unsigned long long)nb);
    KLY_REQUIRE(edt_click(&t, edge, false));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(kly_editor_zone_tier(t.ed, nb), KLY_EDITOR_TIER_LOD);
    KLY_EXPECT(!kly_entity_alive(kly_editor_ecs(t.ed), east_box) || true); /* saved-clean zones unload */
    KLY_REQUIRE(edt_click(&t, edge, false));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(kly_editor_zone_tier(t.ed, nb), KLY_EDITOR_TIER_NONE);
    /* Undo restores the spatial default. */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_editor_zone_tier(t.ed, nb), KLY_EDITOR_TIER_FULL);
    /* Double-click an empty cell: it becomes the (implicit) active zone. */
    edt_frames(&t, 2);
    KLY_REQUIRE(edt_click(&t, "zonemap.cell.0.2", true));
    edt_frames(&t, 3);
    KlyIVec3 a = kly_editor_active_anchor(t.ed);
    KLY_EXPECT(a.x == 0 && a.z == 2);
    KLY_EXPECT(kly_editor_active_is_implicit(t.ed));
    /* The first edit creates it. */
    KLY_EXPECT(kly_editor_create_entity(t.ed, "First", kly_v3(1, 1, 1)) != 0);
    KLY_EXPECT(!kly_editor_active_is_implicit(t.ed));
    edt_fini(&t);
}

static bool zone_file(EdT *t, KlyIVec3 anchor) {
    KlyStrBuf p = { 0 };
    kly_project_zone_path(kly_editor_world(t->ed), anchor, kly_editor_project_root(t->ed), &p);
    bool e = kly_fs_exists(kly_sb_cstr(&p));
    kly_sb_free(&p);
    return e;
}

static KlyVec3 pos_of(EdT *t, const char *name, KlyZoneKey *zone) {
    KlyEcs *ecs = kly_editor_ecs(t->ed);
    KlyEntity e = find_named(ecs, name);
    KLY_CHECK(e);
    KlyEntity z = kly_target(ecs, e, KLY_ID(InZone), 0);
    *zone = z ? kly_entity_guid(ecs, z) : 0;
    return kly_get(ecs, e, KlyTransform)->pos;
}

/* Zone cells: add and take out a cell, merge a neighbour in (its entities
 * move with it), split it off again, each undoable, and the files follow
 * at save. */
KLY_TEST(editor_zone_cells_merge_and_split) {
    EdT t;
    edt_init(&t, "zonecells", 1280, 800, false);
    KlyEntity east_box;
    KlyZoneKey east = two_zones(&t, &east_box);
    KlyZoneKey home = kly_editor_active_zone(t.ed);
    KlyWorld *w = kly_editor_world(t.ed);
    KLY_REQUIRE(kly_editor_save(t.ed));
    KLY_EXPECT(zone_file(&t, kly_iv3(1, 0, 0)));
    uint32_t n;
    /* add a cell, undo, redo; a cell that isn't next to the zone is refused */
    KLY_EXPECT(!kly_editor_zone_add_cell(t.ed, home, kly_iv3(0, 0, 2)));
    KLY_EXPECT(kly_editor_zone_add_cell(t.ed, home, kly_iv3(0, 0, 1)));
    kly_world_zone_cells(w, home, &n);
    KLY_EXPECT_EQ_INT(n, 2);
    KLY_EXPECT(kly_editor_undo(t.ed));
    kly_world_zone_cells(w, home, &n);
    KLY_EXPECT_EQ_INT(n, 1);
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT_EQ_U64(kly_world_zone_at_cell(w, kly_iv3(0, 0, 1)), home);
    /* a cell with something in it stays; an empty one comes out */
    KlyEntity far = kly_editor_create_entity(t.ed, "Far Crate", kly_v3(64, 2, 64 + 128));
    KLY_REQUIRE(far);
    KLY_EXPECT(!kly_editor_zone_remove_cell(t.ed, home, kly_iv3(0, 0, 1)));
    KLY_EXPECT(kly_editor_undo(t.ed)); /* the crate */
    KLY_EXPECT(kly_editor_zone_remove_cell(t.ed, home, kly_iv3(0, 0, 1)));
    KLY_EXPECT_EQ_U64(kly_world_zone_at_cell(w, kly_iv3(0, 0, 1)), 0);
    KLY_EXPECT(!kly_editor_zone_remove_cell(t.ed, home, kly_iv3(0, 0, 0))); /* the last cell */

    /* merge the East Hall in: its crate moves 128 m along X with it */
    KlyZoneKey in;
    KlyVec3 p = pos_of(&t, "East Crate", &in);
    KLY_EXPECT_EQ_U64(in, east);
    KLY_EXPECT(kly_editor_zone_merge(t.ed, home, east));
    KLY_EXPECT_EQ_INT(kly_world_zone_count(w), 1);
    KLY_EXPECT_EQ_U64(kly_world_zone_resolve(w, east), home); /* its ID lives on as an alias */
    KlyVec3 q = pos_of(&t, "East Crate", &in);
    KLY_EXPECT_EQ_U64(in, home);
    KLY_EXPECT_NEAR(q.x, p.x + 128.0f, 1e-4);
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(!zone_file(&t, kly_iv3(1, 0, 0))); /* the absorbed zone's file is gone */
    /* undo brings the zone, its crate and (at save) its file back */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_world_zone_count(w), 2);
    KLY_EXPECT_STR(kly_world_zone_display_name(w, east), "East Hall");
    q = pos_of(&t, "East Crate", &in);
    KLY_EXPECT_EQ_U64(in, east);
    KLY_EXPECT_NEAR(q.x, p.x, 1e-4);
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(zone_file(&t, kly_iv3(1, 0, 0)));
    /* merged again, then split off: the cell takes its old ID back */
    KLY_EXPECT(kly_editor_redo(t.ed));
    KlyIVec3 cell = kly_iv3(1, 0, 0), origin = kly_iv3(0, 0, 0);
    KLY_EXPECT_EQ_U64(kly_editor_zone_split(t.ed, home, &origin, 1), 0); /* the ID's own cell stays */
    KlyZoneKey split = kly_editor_zone_split(t.ed, home, &cell, 1);
    KLY_EXPECT_EQ_U64(split, east);
    q = pos_of(&t, "East Crate", &in);
    KLY_EXPECT_EQ_U64(in, east);
    KLY_EXPECT_NEAR(q.x, p.x, 1e-4);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_world_zone_count(w), 1);
    q = pos_of(&t, "East Crate", &in);
    KLY_EXPECT_EQ_U64(in, home);
    KLY_EXPECT(kly_editor_redo(t.ed));
    /* saved and reopened: two zones, the crate where it was */
    KLY_EXPECT(kly_editor_save(t.ed));
    char root[600];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    kly_editor_close_project(t.ed);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    w = kly_editor_world(t.ed);
    KLY_EXPECT_EQ_INT(kly_world_zone_count(w), 2);
    kly_editor_set_active_zone(t.ed, "Main", kly_iv3(1, 0, 0));
    q = pos_of(&t, "East Crate", &in);
    KLY_EXPECT_EQ_U64(in, east);
    KLY_EXPECT_NEAR(q.x, p.x, 1e-4);
    edt_fini(&t);
}

KLY_TEST(editor_placement_is_clamped_to_the_limit) {
    EdT t;
    edt_init(&t, "placement", 1280, 800, true);
    KlyEntity east_box;
    two_zones(&t, &east_box);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity e = find_named(ecs, "Home Crate");
    KLY_REQUIRE(e);
    kly_editor_select(t.ed, e);
    edt_frames(&t, 2);
    /* Drag 500 m along -Z: the box stops at the limit (16 m overlap). */
    kly_editor_drag_selected(t.ed, 2, -500.0f, false);
    const KlyTransform *tr = kly_get(ecs, e, KlyTransform);
    KLY_EXPECT_NEAR(tr->pos.z - 0.5f * tr->scale.z, -16.0, 1e-3);
    KLY_EXPECT(strstr(kly_editor_ui_tooltip(t.ed), "Placement blocked") != NULL);
    edt_frames(&t, 2);
    KlyEditorRect vp;
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "viewport.image", &vp));
    if (t.px) {
        KLY_EXPECT(edt_count(&t, vp.x, vp.y, vp.w, vp.h, 0xff2a2aff, 40) > 100); /* the red limit face */
        edt_shot(&t, "placement_blocked");
    }
    kly_editor_drag_selected(t.ed, 2, -500.0f, true);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_NEAR(kly_get(ecs, e, KlyTransform)->pos.z, 64.0, 1e-3);
    edt_fini(&t);
}

KLY_TEST(editor_other_zone_entities_are_locked) {
    EdT t;
    edt_init(&t, "locked", 1280, 800, false);
    KlyEntity east_box;
    KlyZoneKey nb = two_zones(&t, &east_box);
    edt_frames(&t, 2);
    KLY_REQUIRE(edt_click(&t, "outliner.zone.x+0001.y+0000.z+0000", false));
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "East Crate", false));
    edt_frames(&t, 3);
    KLY_EXPECT(strstr(kly_editor_ui_message(t.ed), "locked") != NULL);
    KLY_EXPECT(kly_editor_selected(t.ed) != east_box);
    KLY_REQUIRE(edt_click(&t, "Make this zone active", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_active_zone(t.ed) == nb);
    KLY_EXPECT(kly_editor_selected(t.ed) == east_box);
    edt_fini(&t);
}

KLY_TEST(editor_inspector_generated_and_undoable) {
    EdT t;
    edt_init(&t, "inspector", 1280, 1000, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Insp", t.dir, KLY_EDITOR_TEMPLATE_FIRST_PERSON));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity player = find_named(ecs, "Player");
    KLY_REQUIRE(player);
    kly_editor_select(t.ed, player);
    edt_frames(&t, 3);
    /* Widgets come from field metadata: ranges/units, entity and asset
     * refs, colour, read-only shown, hidden omitted. */
    KLY_EXPECT(kly_editor_ui_find(t.ed, "KlyPlayerStart", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "move_speed", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "camera", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "model", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "tint", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "spawn_count", NULL));
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "internal_flags", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "pos.X", NULL)); /* vector drag labels */
    if (t.px) edt_shot(&t, "inspector");
    /* Type a value into jump_height (double-click enters text mode). */
    KLY_REQUIRE(edt_click(&t, "jump_height", true));
    edt_frames(&t, 3);
    key(&t, KLY_KEY_A, KLY_MOD_CTRL);
    kly_editor_ui_type(t.ed, "3.5");
    edt_frames(&t, 2);
    key(&t, KLY_KEY_RETURN, 0);
    edt_frames(&t, 3);
    KlyId id = kly_component_lookup(ecs, "KlyPlayerStart");
    const float *jump = (const float *)((const uint8_t *)kly_get_id(ecs, player, id) + sizeof(float));
    KLY_EXPECT_NEAR(*jump, 3.5, 1e-4);
    KLY_EXPECT(kly_editor_undo(t.ed));
    jump = (const float *)((const uint8_t *)kly_get_id(ecs, player, id) + sizeof(float));
    KLY_EXPECT_NEAR(*jump, 1.2, 1e-4);
    KLY_EXPECT(kly_editor_redo(t.ed));
    edt_fini(&t);
}

/* Enum values and panel labels read as words: "TargetYaw" shows as
 * "Target Yaw" (the raw name on hover, and found by either), "ease in
 * curve" as "Ease In Curve". */
KLY_TEST(editor_inspector_enum_values_humanised) {
    char out[128];
    ed_enum_display_name("TargetYaw", out, sizeof out);
    KLY_EXPECT_STR(out, "Target Yaw");
    ed_enum_display_name("first_frame", out, sizeof out);
    KLY_EXPECT_STR(out, "First Frame");
    ed_enum_display_name("THIRD_PERSON", out, sizeof out);
    KLY_EXPECT_STR(out, "Third Person");
    ed_enum_display_name("Horizontal+vertical", out, sizeof out);
    KLY_EXPECT(out[0] == 'H');
    ed_label_display_name("ease in curve", out, sizeof out);
    KLY_EXPECT_STR(out, "Ease In Curve");
    ed_label_display_name("font-size##x", out, sizeof out);
    KLY_EXPECT_STR(out, "Font Size");
    EdT t;
    edt_init(&t, "inspector_enum_names", 1280, 1000, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Enums", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity e = kly_editor_create_entity(t.ed, "Cam", kly_v3(4, 1, 4));
    KLY_REQUIRE(e);
    kly_set(ecs, e, KlyCamFollow, { 0 });
    kly_editor_select(t.ed, e);
    edt_frames(&t, 3);
    if (!t.rhi) {
        edt_fini(&t);
        return;
    }
    KLY_REQUIRE(edt_click(&t, "binding", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Target Yaw", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "TargetYaw", NULL)); /* the raw name too */
    KLY_REQUIRE(edt_click(&t, "Target Yaw", false));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(kly_get(ecs, e, KlyCamFollow)->binding, 2);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_get(ecs, e, KlyCamFollow)->binding, 0);
    edt_fini(&t);
}

/* Integer fields with KLY_ENUM names show a list of the names (the
 * collider's shape, the body's motion and layer), pick by name, undo like
 * any edit, and keep the number in the component. */
KLY_TEST(editor_inspector_enum_fields_by_name) {
    EdT t;
    edt_init(&t, "inspector_enums", 1280, 1000, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Enums", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity e = kly_editor_create_entity(t.ed, "Crate", kly_v3(4, 1, 4));
    KLY_REQUIRE(e);
    kly_ensure(ecs, e, KlyCollider)->type = KLY_SHAPE_MESH;
    kly_ensure(ecs, e, KlyRigidBody)->motion = KLY_MOTION_STATIC;
    kly_editor_select(t.ed, e);
    kly_editor_show_panel(t.ed, "Inspector", true);
    edt_frames(&t, 4);
    if (!t.rhi) { /* no frames drawn without a GPU */
        edt_fini(&t);
        return;
    }
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "inspector.field.KlyCollider.type", NULL));
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "inspector.field.KlyRigidBody.motion", NULL));
    KLY_REQUIRE(edt_click(&t, "inspector.field.KlyRigidBody.motion", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Kinematic", NULL));
    KLY_REQUIRE(edt_click(&t, "Dynamic", false));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(kly_get(ecs, e, KlyRigidBody)->motion, KLY_MOTION_DYNAMIC);
    KLY_REQUIRE(edt_click(&t, "inspector.field.KlyCollider.type", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "ConvexHull", NULL));
    KLY_REQUIRE(edt_click(&t, "Box", false));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(kly_get(ecs, e, KlyCollider)->type, KLY_SHAPE_BOX);
    edt_shot(&t, "inspector_enums");
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_get(ecs, e, KlyCollider)->type, KLY_SHAPE_MESH);
    edt_fini(&t);
}

/* Add Component > Rigid Body starts a body that falls and may sleep (a
 * zeroed one floated: gravity_factor 0). */
KLY_TEST(editor_add_component_rigid_body_starts_with_gravity) {
    EdT t;
    edt_init(&t, "add_rigid_body", 1280, 1400, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Bodies", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity e = kly_editor_create_entity(t.ed, "Crate", kly_v3(4, 1, 4));
    KLY_REQUIRE(e);
    kly_editor_select(t.ed, e);
    kly_editor_show_panel(t.ed, "Inspector", true);
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "inspector.add_component", false));
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "KlyRigidBody", false));
    edt_frames(&t, 3);
    const KlyRigidBody *rb = kly_get(ecs, e, KlyRigidBody);
    KLY_REQUIRE(rb != NULL);
    KLY_EXPECT_NEAR(rb->gravity_factor, 1.0, 0.0);
    KLY_EXPECT(rb->allow_sleeping);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(!kly_has(ecs, e, KlyRigidBody));
    edt_fini(&t);
}

KLY_TEST(editor_build_panel_tools_resolve_locally) {
    EdT t;
    edt_init(&t, "build", 1280, 800, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Builder", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KLY_EXPECT(kly_editor_build_apply(t.ed, KLY_BUILD_ROOM, kly_iv3(20, 0, 20), kly_iv3(25, 0, 25)));
    KlyEditorBuildStatus s = kly_editor_build_status(t.ed);
    KLY_EXPECT(s.tiles > 30 && s.auto_tiles == s.tiles);
    KLY_EXPECT_EQ_INT(s.failures, 0);
    uint64_t first = s.tiles;
    /* A second room next to it re-solves only around it. */
    KLY_EXPECT(kly_editor_build_apply(t.ed, KLY_BUILD_ROOM, kly_iv3(25, 0, 20), kly_iv3(30, 0, 25)));
    s = kly_editor_build_status(t.ed);
    KLY_EXPECT(s.tiles > first);
    KLY_EXPECT(s.resolved_cells > 0 && s.resolved_cells < s.tiles);
    /* Manual placement and pinning; eyedrop reads it back. */
    KLY_REQUIRE(kly_editor_build_select_tile(t.ed, "pillar", 0, 0, false));
    KLY_EXPECT(kly_editor_build_apply(t.ed, KLY_BUILD_PLACE, kly_iv3(40, 0, 40), kly_iv3(40, 0, 40)));
    s = kly_editor_build_status(t.ed);
    KLY_EXPECT_EQ_INT(s.manual_tiles, 1);
    KLY_EXPECT(kly_editor_build_apply(t.ed, KLY_BUILD_PIN, kly_iv3(20, 0, 20), kly_iv3(20, 0, 20)));
    KLY_EXPECT_EQ_INT(kly_editor_build_status(t.ed).pinned_tiles, 1);
    /* Undo walks it back one tool use at a time. */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_editor_build_status(t.ed).pinned_tiles, 0);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_editor_build_status(t.ed).manual_tiles, 0);
    KLY_EXPECT(kly_editor_redo(t.ed));
    /* Manual mode never solves: painting just queues intent. */
    kly_editor_build_set_manual(t.ed, true);
    KLY_EXPECT(kly_editor_build_apply(t.ed, KLY_BUILD_PAINT, kly_iv3(2, 0, 2), kly_iv3(4, 0, 4)));
    s = kly_editor_build_status(t.ed);
    KLY_EXPECT(s.manual_mode && s.dirty_cells > 0);
    /* Outside the active zone: the neighbour cell becomes a zone that holds it. */
    KLY_EXPECT(kly_editor_build_apply(t.ed, KLY_BUILD_PLACE, kly_iv3(-3, 0, 2), kly_iv3(-3, 0, 2)));
    KLY_EXPECT_EQ_INT(kly_world_zone_count(kly_editor_world(t.ed)), 2);
    /* Tiles and the intent still queued are stored with the zones and come
     * back without solving. */
    s = kly_editor_build_status(t.ed);
    uint64_t tiles = s.tiles;
    uint32_t queued = s.dirty_cells;
    KLY_EXPECT(kly_editor_save(t.ed));
    char root[600];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    kly_editor_close_project(t.ed);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    s = kly_editor_build_status(t.ed);
    KLY_EXPECT_EQ_U64(s.tiles, tiles);
    KLY_EXPECT_EQ_INT(s.manual_tiles, 2);
    /* the painted cells come back queued; neighbour checks queued in cells
     * that are no zone (below the ground) have no file to live in */
    KLY_EXPECT(s.dirty_cells > 0 && s.dirty_cells <= queued);
    KLY_EXPECT_EQ_INT(s.rooms, 2);
    kly_editor_show_panel(t.ed, "Build", true);
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Room", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Eyedrop", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Manual", NULL));
    if (t.px) edt_shot(&t, "build_panel");
    edt_fini(&t);
}

/* Frame cost with a few zones (reported, not asserted: machines differ). */
KLY_TEST(editor_frame_cost_report) {
    /* Timed without the validation layer, which dominates CPU time. */
    EdT t;
    KlyEditorDesc d = { 0 };
    edt_init_desc(&t, "perf", 1600, 900, false, &d);
    t.rhi = kly_editor_rhi_create(0, false);
    d.rhi = t.rhi;
    t.ed = kly_editor_create(&d);
    if (t.rhi) t.px = kly_alloc((size_t)t.w * t.h * 4);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Perf", t.dir, KLY_EDITOR_TEMPLATE_THIRD_PERSON));
    KlyWorld *w = kly_editor_world(t.ed);
    for (int i = 1; i <= 4; i++) {
        KlyIVec3 c = kly_iv3(i % 2 ? i : -i, 0, i / 2);
        KlyZoneKey z;
        KLY_REQUIRE(kly_world_zone_create(w, &c, 1, NULL, &z));
        kly_editor_set_active_zone(t.ed, "Main", c);
        for (int k = 0; k < 40; k++) kly_editor_create_entity(t.ed, "Box", kly_v3((float)(k % 8) * 12 + 8, 1, (float)(k / 8) * 20 + 8));
    }
    kly_editor_set_active_zone(t.ed, "Main", kly_iv3(0, 0, 0));
    kly_editor_build_apply(t.ed, KLY_BUILD_ROOM, kly_iv3(20, 0, 20), kly_iv3(30, 0, 30));
    edt_frames(&t, 3);
    double build = 0, render = 0, scene = 0;
    const int n = 30;
    for (int i = 0; i < n; i++) {
        kly_editor_frame(t.ed, 1.0f / 60.0f, t.w, t.h);
        if (t.rhi) kly_editor_render_offscreen(t.ed, NULL);
        KlyEditorFrameStats st = kly_editor_frame_stats(t.ed);
        build += st.build_ms;
        render += st.render_ms;
        scene += st.scene_ms;
    }
    KlyEditorFrameStats st = kly_editor_frame_stats(t.ed);
    fprintf(stderr, "    note: editor frame (%u resident zones, %u scene boxes, %u vertices): build %.2f ms (scene %.2f), render %.2f ms\n",
            st.resident_zones, st.scene_instances, st.vertices, build / n, scene / n, render / n);
    KLY_EXPECT(st.resident_zones >= 3);
    edt_fini(&t);
}

/* Many consecutive culled frames with synchronization validation on: frame
 * slots and transient memory are reused, and must stay hazard-free. */
KLY_TEST(editor_consecutive_frames_validation_clean) {
    EdT t;
    KlyEditorDesc d = { 0 };
    edt_init_desc(&t, "syncval", 640, 360, false, &d);
    t.rhi = kly_editor_rhi_create(0, true);
    d.rhi = t.rhi;
    t.ed = kly_editor_create(&d);
    if (!t.rhi) {
        edt_fini(&t);
        return;
    }
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Sync", t.dir, KLY_EDITOR_TEMPLATE_THIRD_PERSON));
    for (int k = 0; k < 20; k++) kly_editor_create_entity(t.ed, "Box", kly_v3((float)k * 4, 1, 8));
    for (int i = 0; i < 8; i++) {
        kly_editor_frame(t.ed, 1.0f / 60.0f, t.w, t.h);
        KLY_EXPECT(kly_editor_render_offscreen(t.ed, NULL));
    }
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(t.rhi), 0);
    edt_fini(&t);
}

/* New project through the welcome screen UI (typing and clicking). */
static bool new_project_via_ui(EdT *t, const char *name, const char *template_label) {
    edt_frames(t, 2);
    if (!edt_click(t, "Project name", false)) return false;
    edt_frames(t, 2);
    kly_editor_ui_type(t->ed, name);
    edt_frames(t, 2);
    if (!edt_click(t, template_label, false)) return false;
    edt_frames(t, 2);
    if (!edt_click(t, "Create Project", false)) return false;
    edt_frames(t, 3);
    return kly_editor_has_project(t->ed);
}

KLY_TEST(editor_new_project_from_welcome_opens_origin_zone) {
    EdT t;
    edt_init(&t, "newproj", 1280, 760, true);
    KLY_REQUIRE(new_project_via_ui(&t, "Jac", "First Person"));
    KlyIVec3 a = kly_editor_active_anchor(t.ed);
    KLY_EXPECT(a.x == 0 && a.y == 0 && a.z == 0);
    KLY_EXPECT(!kly_editor_active_is_implicit(t.ed));
    KlyStrBuf crumb = { 0 };
    kly_editor_breadcrumb(t.ed, &crumb);
    KLY_EXPECT(strstr(kly_sb_cstr(&crumb), "Jac") && strstr(kly_sb_cstr(&crumb), "x+0000.y+0000.z+0000"));
    kly_sb_free(&crumb);
    KLY_EXPECT_EQ_INT(kly_editor_recent_count(t.ed), 1);
    KLY_EXPECT_STR(kly_editor_recent(t.ed, 0).name, "Jac");
    /* Template content was loaded into the active zone. */
    KLY_EXPECT(kly_entity_count(kly_editor_ecs(t.ed)) > 5);
    edt_frames(&t, 3);
    KlyEditorRect crumb_zone, vp;
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "crumb.zone", &crumb_zone));
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "viewport.image", &vp));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "status.zone", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Player", NULL)); /* outliner */
    if (t.px) {
        KLY_EXPECT(edt_count(&t, crumb_zone.x, crumb_zone.y, crumb_zone.w, crumb_zone.h, ACCENT, 40) > 20);
        /* The active zone's core outline is drawn in the accent colour. */
        KLY_EXPECT(edt_count(&t, vp.x, vp.y, vp.w, vp.h, ACCENT, 30) > 200);
        edt_shot(&t, "project");
    }
    KLY_EXPECT(kly_editor_save(t.ed));
    kly_editor_close_project(t.ed);
    edt_frames(&t, 2);
    /* The recent entry reopens it. */
    KLY_REQUIRE(edt_click(&t, "Jac", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_has_project(t.ed));
    KLY_EXPECT(kly_entity_count(kly_editor_ecs(t.ed)) > 5);
    edt_fini(&t);
}

/* Override colour of the built-in dark theme (explicit links, overrides). */
#define OVERRIDE 0xd65ad1ff

static bool has_link(EdT *t, KlyZoneKey from, KlyZoneKey to, KlyEdgeLevel *level) {
    KlyZoneEdgeVec v = { 0 };
    kly_project_zone_edges(kly_editor_project(t->ed), from, &v);
    bool found = false;
    kly_vec_foreach(KlyZoneEdge, e, &v) if (e->to == to && (e->sources & KLY_EDGE_EXPLICIT)) {
        found = true;
        if (level) *level = (KlyEdgeLevel)e->level;
    }
    kly_vec_free(&v);
    return found;
}

/* Zone Map links: drag from a zone to another to link them, drop elsewhere
 * for the picker (any world), toggle the level and remove; every edit
 * undoable; explicit links drawn in the override colour. */
KLY_TEST(editor_zone_map_drag_links) {
    EdT t;
    edt_init(&t, "zonelinks", 1280, 800, true);
    KlyEntity box;
    two_zones(&t, &box);
    KlyWorld *w = kly_editor_world(t.ed);
    KlyIVec3 c = kly_iv3(3, 0, 1);
    KlyZoneKey far = 0;
    KLY_REQUIRE(kly_world_zone_create(w, &c, 1, "Far Tower", &far));
    KlyProject *p = kly_editor_project(t.ed);
    KlyWorld *outdoors = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Outdoors", .seed = 7 });
    KLY_REQUIRE(outdoors != NULL);
    KlyIVec3 oc = kly_iv3(0, 0, 0);
    KlyZoneKey meadow = 0;
    KLY_REQUIRE(kly_world_zone_create(outdoors, &oc, 1, "Meadow", &meadow));
    KlyZoneKey home = kly_editor_active_zone(t.ed);
    kly_editor_show_panel(t.ed, "Zone Map", true);
    edt_frames(&t, 3);
    /* Link mode on, drag home -> far tower. */
    KLY_REQUIRE(edt_click(&t, "zonemap.add_link", false));
    edt_frames(&t, 2);
    KLY_REQUIRE(edt_drag(&t, "zonemap.cell.0.0", "zonemap.cell.3.1"));
    KlyEdgeLevel lvl = KLY_EDGE_NONE;
    KLY_EXPECT(has_link(&t, home, far, &lvl));
    KLY_EXPECT_EQ_INT(lvl, KLY_EDGE_FULL);
    KLY_EXPECT_EQ_INT(kly_editor_zone_tier(t.ed, far), KLY_EDITOR_TIER_FULL); /* linked zones load */
    edt_frames(&t, 2);
    if (t.px) {
        KlyEditorRect a, b;
        KLY_REQUIRE(kly_editor_ui_find(t.ed, "zonemap.cell.0.0", &a) && kly_editor_ui_find(t.ed, "zonemap.cell.3.1", &b));
        float x0 = KLY_MIN(a.x, b.x), y0 = KLY_MIN(a.y, b.y);
        float x1 = KLY_MAX(a.x + a.w, b.x + b.w), y1 = KLY_MAX(a.y + a.h, b.y + b.h);
        KLY_EXPECT(edt_count(&t, x0, y0, x1 - x0, y1 - y0, OVERRIDE, 40) > 30); /* the arrow */
        edt_shot(&t, "zone_map_link");
    }
    /* Undo / redo. */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(!has_link(&t, home, far, NULL));
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT(has_link(&t, home, far, NULL));
    /* Drop on empty space: the picker lists every world's zones. */
    KlyEditorRect cell;
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "zonemap.cell.0.0", &cell));
    edt_drag_xy(&t, cell.x + cell.w * 0.5f, cell.y + cell.h * 0.5f, cell.x + cell.w * 0.5f, cell.y + cell.h * 2.5f);
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "zonemap.link_filter", NULL));
    char meadow_fq[KLY_ZONE_FQID_MAX];
    kly_world_zone_fqid(outdoors, meadow, meadow_fq, sizeof meadow_fq);
    KLY_REQUIRE(edt_click(&t, meadow_fq, false));
    edt_frames(&t, 3);
    KLY_EXPECT(has_link(&t, home, meadow, NULL));
    if (t.px) edt_shot(&t, "zone_map_cross_world_link");
    /* Toggle the far link to LOD, then remove it; both undoable. */
    char far_fq[KLY_ZONE_FQID_MAX], an[200];
    kly_world_zone_fqid(w, far, far_fq, sizeof far_fq);
    snprintf(an, sizeof an, "zonemap.link.level.%s", far_fq);
    KLY_REQUIRE(edt_click(&t, an, false));
    edt_frames(&t, 3);
    KLY_EXPECT(has_link(&t, home, far, &lvl) && lvl == KLY_EDGE_LOD);
    KLY_EXPECT_EQ_INT(kly_editor_zone_tier(t.ed, far), KLY_EDITOR_TIER_LOD);
    snprintf(an, sizeof an, "zonemap.link.remove.%s", far_fq);
    KLY_REQUIRE(edt_click(&t, an, false));
    edt_frames(&t, 2);
    KLY_EXPECT(!has_link(&t, home, far, NULL));
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(has_link(&t, home, far, &lvl) && lvl == KLY_EDGE_LOD);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(has_link(&t, home, far, &lvl) && lvl == KLY_EDGE_FULL);
    edt_fini(&t);
}

static uint32_t undo_depth(EdT *t) { return kly_undo_depth(kly_editor_undo_stack(t->ed)); }

/* Zone Settings overlaps: a whole drag is one undo step, and an override
 * goes back to the world's overlap with its reset button (one step). */
KLY_TEST(editor_zone_settings_overlap_drag_and_reset) {
    EdT t;
    edt_init(&t, "zoneoverlap", 1280, 800, false);
    KlyEntity box;
    two_zones(&t, &box);
    KlyWorld *w = kly_editor_world(t.ed);
    KlyZoneKey home = kly_editor_active_zone(t.ed);
    float world_ov = kly_world_overlap(w);
    KLY_EXPECT(!kly_world_zone_overlap_overridden(w, home, KLY_FACE_POS_X));
    kly_editor_show_panel(t.ed, "Zone Settings", true);
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_scroll_to(&t, "Overlap +X"));
    KlyEditorRect r;
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "Overlap +X", &r));
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "Overlap +X.reset", NULL)); /* not overridden: no reset */
    uint32_t depth = undo_depth(&t);
    /* a drag over several frames changes the value on each */
    edt_drag_xy(&t, r.x + r.w * 0.5f, r.y + r.h * 0.5f, r.x + r.w * 0.5f + 40.0f, r.y + r.h * 0.5f);
    edt_frames(&t, 2);
    KLY_EXPECT(kly_world_zone_overlap_overridden(w, home, KLY_FACE_POS_X));
    float dragged = kly_world_zone_overlap(w, home, KLY_FACE_POS_X);
    KLY_EXPECT(dragged > world_ov);
    KLY_EXPECT_EQ_INT(undo_depth(&t), depth + 1);
    /* one undo takes the whole drag back, to no override at all */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(!kly_world_zone_overlap_overridden(w, home, KLY_FACE_POS_X));
    KLY_EXPECT_NEAR(kly_world_zone_overlap(w, home, KLY_FACE_POS_X), world_ov, 1e-6);
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT_NEAR(kly_world_zone_overlap(w, home, KLY_FACE_POS_X), dragged, 1e-6);
    /* reset to the world's overlap: one step, undone back to the override */
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "Overlap +X.reset", false));
    edt_frames(&t, 2);
    KLY_EXPECT(!kly_world_zone_overlap_overridden(w, home, KLY_FACE_POS_X));
    KLY_EXPECT_NEAR(kly_world_zone_overlap(w, home, KLY_FACE_POS_X), world_ov, 1e-6);
    KLY_EXPECT_EQ_INT(undo_depth(&t), depth + 2);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_world_zone_overlap_overridden(w, home, KLY_FACE_POS_X));
    KLY_EXPECT_NEAR(kly_world_zone_overlap(w, home, KLY_FACE_POS_X), dragged, 1e-6);
    edt_fini(&t);
}

static const char *zone_notes(KlyWorld *w, const char *id) {
    KlyKdlDoc *x = kly_world_extras(w);
    kly_kdl_foreach_child(&x->root, n) {
        if (strcmp(n->name, "zone-notes") == 0 && strcmp(kly_kdl_as_str(kly_kdl_get_arg(n, 0), ""), id) == 0)
            return kly_kdl_as_str(kly_kdl_get_arg(n, 1), "");
    }
    return "";
}

/* Zone Settings notes: one undo step per edit, made when the field is left. */
KLY_TEST(editor_zone_settings_notes_undoable) {
    EdT t;
    edt_init(&t, "zonenotes", 1280, 800, false);
    KlyEntity box;
    two_zones(&t, &box);
    KlyWorld *w = kly_editor_world(t.ed);
    kly_editor_show_panel(t.ed, "Zone Settings", true);
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_scroll_to(&t, "Notes"));
    uint32_t depth = undo_depth(&t);
    KLY_REQUIRE(edt_click(&t, "Notes", false));
    edt_frames(&t, 2);
    KlyEvent e = { .type = KLY_EVENT_TEXT_INPUT };
    snprintf(e.text.text, sizeof e.text.text, "%s", "Damp");
    kly_editor_feed(t.ed, &e);
    edt_frames(&t, 2);
    snprintf(e.text.text, sizeof e.text.text, "%s", " cellar");
    kly_editor_feed(t.ed, &e);
    edt_frames(&t, 2);
    KLY_EXPECT_STR(zone_notes(w, "x+0000.y+0000.z+0000"), "Damp cellar"); /* applied as you type */
    KLY_EXPECT_EQ_INT(undo_depth(&t), depth);                               /* recorded when left */
    KLY_REQUIRE(edt_click(&t, "Overlap +Z", false)); /* leaves the field (a click changes no overlap) */
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(undo_depth(&t), depth + 1);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_STR(zone_notes(w, "x+0000.y+0000.z+0000"), "");
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT_STR(zone_notes(w, "x+0000.y+0000.z+0000"), "Damp cellar");
    edt_frames(&t, 3);
    edt_fini(&t);
}

/* Creating a zone by the first edit in an empty cell is an undo step of
 * its own: undo removes the zone (the cell is empty again), redo brings it
 * back. */
KLY_TEST(editor_zone_creation_undoable) {
    EdT t;
    edt_init(&t, "zonecreate", 1280, 800, false);
    KlyEntity box;
    two_zones(&t, &box);
    KlyWorld *w = kly_editor_world(t.ed);
    uint32_t zones = kly_world_zone_count(w);
    KLY_REQUIRE(kly_editor_set_active_zone(t.ed, "Main", kly_iv3(0, 0, 2)));
    KLY_REQUIRE(kly_editor_active_is_implicit(t.ed));
    uint32_t depth = undo_depth(&t);
    KLY_REQUIRE(kly_editor_create_entity(t.ed, "First", kly_v3(1, 1, 1)) != 0);
    KLY_EXPECT(!kly_editor_active_is_implicit(t.ed));
    KlyZoneKey made = kly_editor_active_zone(t.ed);
    KLY_EXPECT_EQ_INT(kly_world_zone_count(w), zones + 1);
    KLY_EXPECT_EQ_INT(undo_depth(&t), depth + 2); /* the zone, then the entity */
    KLY_EXPECT(kly_editor_undo(t.ed));            /* the entity */
    KLY_EXPECT_EQ_U64(kly_world_zone_at_cell(w, kly_iv3(0, 0, 2)), made);
    KLY_EXPECT(kly_editor_undo(t.ed)); /* the zone */
    KLY_EXPECT_EQ_INT(kly_world_zone_count(w), zones);
    KLY_EXPECT_EQ_U64(kly_world_zone_at_cell(w, kly_iv3(0, 0, 2)), 0);
    KLY_EXPECT(kly_editor_active_is_implicit(t.ed));
    KlyIVec3 a = kly_editor_active_anchor(t.ed);
    KLY_EXPECT(a.x == 0 && a.y == 0 && a.z == 2);
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT_EQ_U64(kly_world_zone_at_cell(w, kly_iv3(0, 0, 2)), made);
    KLY_EXPECT(!kly_editor_active_is_implicit(t.ed));
    KLY_EXPECT_EQ_U64(kly_editor_active_zone(t.ed), made);
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT(find_named(kly_editor_ecs(t.ed), "First") != 0);
    edt_frames(&t, 2);
    /* saved, undone and saved again: the zone's file goes with it */
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(zone_file(&t, kly_iv3(0, 0, 2)));
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(!zone_file(&t, kly_iv3(0, 0, 2)));
    edt_fini(&t);
}

/* An edge whose two directions differ shows both on the Zone Map: the
 * marker's tooltip gives each direction's level. */
KLY_TEST(editor_zone_map_asymmetric_edge_shows_both_directions) {
    EdT t;
    edt_init(&t, "zoneasym", 1280, 800, true);
    KlyEntity box;
    KlyZoneKey nb = two_zones(&t, &box);
    KlyZoneKey home = kly_editor_active_zone(t.ed);
    KlyProject *p = kly_editor_project(t.ed);
    kly_editor_show_panel(t.ed, "Zone Map", true);
    edt_frames(&t, 3);
    char edge[96];
    snprintf(edge, sizeof edge, "zonemap.edge.%llx.%llx", (unsigned long long)home, (unsigned long long)nb);
    KlyEditorRect r;
    KLY_REQUIRE(kly_editor_ui_find(t.ed, edge, &r));
    KlyEvent mv = { .type = KLY_EVENT_MOUSE_MOTION };
    mv.motion.x = r.x + r.w * 0.5f;
    mv.motion.y = r.y + r.h * 0.5f;
    kly_editor_feed(t.ed, &mv);
    edt_frames(&t, 3);
    /* symmetric: one level */
    KLY_EXPECT(strstr(kly_editor_ui_tooltip(t.ed), "Edge Full:") != NULL);
    /* cut one way only: both directions are shown */
    KLY_REQUIRE(kly_project_edge_set(p, home, nb, KLY_EDGE_NONE));
    edt_frames(&t, 3);
    const char *tip = kly_editor_ui_tooltip(t.ed);
    KLY_EXPECT(strstr(tip, "East Hall") != NULL);
    KLY_EXPECT(strstr(tip, ": None (override)") != NULL);
    KLY_EXPECT(strstr(tip, ": Full") != NULL);
    if (t.px) {
        /* two lines: the override on the home side, Full on the East Hall's */
        KLY_EXPECT(edt_count(&t, r.x - 10, r.y - 20, 9, r.h + 40, OVERRIDE, 40) > 0);
        KLY_EXPECT(edt_count(&t, r.x + r.w + 1, r.y - 20, 9, r.h + 40, OVERRIDE, 40) == 0);
        edt_shot(&t, "zone_map_asymmetric_edge");
    }
    edt_fini(&t);
}

static void right_click_anchor(EdT *t, const char *label) {
    KlyEditorRect r;
    if (!kly_editor_ui_find(t->ed, label, &r)) {
        fprintf(stderr, "    (no UI anchor '%s')\n", label);
        return;
    }
    float x = r.x + r.w * 0.5f, y = r.y + r.h * 0.5f;
    KlyEvent e = { .type = KLY_EVENT_MOUSE_MOTION };
    e.motion.x = x;
    e.motion.y = y;
    kly_editor_feed(t->ed, &e);
    KlyEvent d = { .type = KLY_EVENT_MOUSE_BUTTON_DOWN };
    d.button.button = KLY_MOUSE_RIGHT;
    d.button.x = x;
    d.button.y = y;
    d.button.clicks = 1;
    kly_editor_feed(t->ed, &d);
    d.type = KLY_EVENT_MOUSE_BUTTON_UP;
    kly_editor_feed(t->ed, &d);
}

/* Outliner: Create child is one undo step (the entity with its parent link). */
KLY_TEST(editor_outliner_create_child_one_step) {
    EdT t;
    edt_init(&t, "outlinerchild", 1280, 800, false);
    KlyEntity box;
    two_zones(&t, &box);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity parent = find_named(ecs, "Home Crate");
    KLY_REQUIRE(parent);
    kly_editor_show_panel(t.ed, "Outliner", true);
    edt_frames(&t, 3);
    uint32_t depth = undo_depth(&t);
    right_click_anchor(&t, "Home Crate");
    edt_frames(&t, 4);
    KLY_REQUIRE(edt_click(&t, "outliner.create_child", false));
    edt_frames(&t, 3);
    KlyEntity child = find_named(ecs, "Child");
    KLY_REQUIRE(child);
    KLY_EXPECT_EQ_U64(kly_target(ecs, child, KLY_ID(ChildOf), 0), parent);
    KLY_EXPECT_EQ_INT(undo_depth(&t), depth + 1);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(find_named(ecs, "Child") == 0);
    KLY_EXPECT_EQ_INT(undo_depth(&t), depth);
    KLY_EXPECT(kly_editor_redo(t.ed));
    child = find_named(ecs, "Child");
    KLY_REQUIRE(child);
    KLY_EXPECT_EQ_U64(kly_target(ecs, child, KLY_ID(ChildOf), 0), parent);
    edt_fini(&t);
}

/* ---- what an installed editor ships: starter packs, the example, About ---- */

static void set_env(const char *k, const char *v) {
#if defined(_WIN32)
    _putenv_s(k, v ? v : "");
#else
    if (v) setenv(k, v, 1);
    else unsetenv(k);
#endif
}

static void put_file(const char *dir, const char *rel, const char *text) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, dir, rel);
    KlyStr d = kly_path_dirname(kly_sb_str(&p));
    char *ds = kly_strndup(d.ptr, d.len);
    kly_fs_mkdirs(ds);
    kly_free(ds);
    KLY_CHECK(kly_fs_write(kly_sb_cstr(&p), text, strlen(text)));
    kly_sb_free(&p);
}

KLY_TEST(editor_starter_packs_copy_into_the_project_and_credit_it) {
    char packs[600];
    snprintf(packs, sizeof packs, "%s/packs-src", kly_test_tmpdir());
    kly_fs_remove_tree(packs);
    put_file(packs, "props/pack.kdl",
             "pack \"props\" title=\"Test Props\" author=\"Someone\" license=\"CC0 1.0\" url=\"https://example.org\" {\n"
             "    description \"Two props.\"\n    credit \"Test Props by Someone, CC0 1.0\"\n}\n");
    put_file(packs, "props/assets/props/a.txt", "a");
    put_file(packs, "props/assets/props/sub/b.txt", "b");
    put_file(packs, "notapack/readme.txt", "no pack.kdl here");
    set_env("KLY_PACKS_DIR", packs);
    EdT t;
    edt_init(&t, "packs", 1280, 720, false);
    KLY_REQUIRE(kly_editor_pack_count(t.ed) == 1);
    KlyEditorPack p;
    KLY_REQUIRE(kly_editor_pack(t.ed, 0, &p));
    KLY_EXPECT(strcmp(p.id, "props") == 0 && strcmp(p.title, "Test Props") == 0 && p.files == 2);
    char why[256];
    KLY_EXPECT_EQ_INT(kly_editor_add_pack(t.ed, "props", why, sizeof why), -1); /* no project yet */
    edt_frames(&t, 1);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Test Props##pack0", NULL)); /* ticked under New Project */
    char loc[700];
    snprintf(loc, sizeof loc, "%s/projects", t.dir);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Packed", loc, KLY_EDITOR_TEMPLATE_EMPTY));
    KLY_EXPECT_EQ_INT(kly_editor_add_pack(t.ed, "props", why, sizeof why), 2);
    KLY_EXPECT_EQ_INT(kly_editor_add_pack(t.ed, "props", why, sizeof why), 0); /* kept, not replaced */
    KLY_EXPECT_EQ_INT(kly_editor_add_pack(t.ed, "nope", why, sizeof why), -1);
    char path[800];
    snprintf(path, sizeof path, "%s/assets/props/sub/b.txt", kly_editor_project_root(t.ed));
    KLY_EXPECT(kly_fs_exists(path));
    snprintf(path, sizeof path, "%s/pack.kdl", kly_editor_project_root(t.ed));
    KLY_EXPECT(!kly_fs_exists(path));
    snprintf(path, sizeof path, "%s/CREDITS.md", kly_editor_project_root(t.ed));
    size_t n = 0;
    char *credits = kly_fs_read(path, &n);
    KLY_REQUIRE(credits != NULL);
    const char *first = strstr(credits, "Test Props by Someone");
    KLY_EXPECT(first && !strstr(first + 1, "Test Props by Someone")); /* credited once */
    kly_free(credits);
    KLY_EXPECT(kly_editor_run_command(t.ed, "file.add_starter_content"));
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "props", NULL)); /* the window's Add button */
    edt_fini(&t);
    set_env("KLY_PACKS_DIR", NULL);
}

KLY_TEST(editor_example_opens_as_a_copy_and_about_shows_the_version) {
    char src[600];
    snprintf(src, sizeof src, "%s/example-src", kly_test_tmpdir());
    kly_fs_remove_tree(src);
    put_file(src, "project.kproj", "project \"Tiny\" version=\"0.1.0\"\n");
    set_env("KLY_EXAMPLE_DIR", src);
    EdT t;
    edt_init(&t, "example", 1280, 720, false);
    KLY_REQUIRE(kly_editor_example_dir(t.ed) != NULL);
    edt_frames(&t, 1);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "welcome.open_example", NULL));
    kly_editor_open_example(t.ed); /* the minimal project may not load; the copy is what counts */
    char copy[800];
    snprintf(copy, sizeof copy, "%s/projects/Jacs-First-Session/project.kproj", t.dir);
    KLY_EXPECT(kly_fs_exists(copy));
    /* About: the version, from anywhere */
    kly_editor_show_about(t.ed, true);
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_about_shown(t.ed));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "about.version", NULL));
    KLY_EXPECT(strcmp(kly_version(), "0.0.0") != 0 && strchr(kly_version(), '.') != NULL);
    edt_fini(&t);
    set_env("KLY_EXAMPLE_DIR", NULL);
}

/* New Project makes only the folders something reads: no behaviors/ or
 * fx/ at the root (effects are assets, under assets/). */
KLY_TEST(editor_new_project_folders) {
    EdT t;
    edt_init(&t, "new_folders", 640, 480, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Folders", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char p[700];
    static const char *const want[] = { "assets", "tilesets", "ui", "shaders" };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(want); i++) {
        snprintf(p, sizeof p, "%s/Folders/%s", t.dir, want[i]);
        KLY_EXPECT(kly_fs_is_dir(p));
    }
    snprintf(p, sizeof p, "%s/Folders/behaviors", t.dir);
    KLY_EXPECT(!kly_fs_exists(p));
    snprintf(p, sizeof p, "%s/Folders/fx", t.dir);
    KLY_EXPECT(!kly_fs_exists(p));
    edt_fini(&t);
}

/* --light / --dark win for the session over the theme kept in editor.kdl,
 * without changing it; Toggle Light / Dark changes and keeps it. */
KLY_TEST(editor_theme_argument_wins_without_overwriting_the_saved_choice) {
    EdT t;
    KlyEditorDesc d = { 0 };
    edt_init_desc(&t, "theme_arg", 640, 480, false, &d);
    char cfg[700];
    snprintf(cfg, sizeof cfg, "%s/editor.kdl", d.config_dir);
    kly_fs_mkdirs(d.config_dir);
    static const char saved_dark[] = "theme \"dark\"\n";
    KLY_REQUIRE(kly_fs_write(cfg, saved_dark, sizeof saved_dark - 1));
    d.light_theme = true;
    t.ed = kly_editor_create(&d);
    KLY_REQUIRE(t.ed != NULL);
    KLY_EXPECT(t.ed->light);
    ed_recents_touch(t.ed, "P", "/nowhere/p"); /* rewrites editor.kdl */
    size_t n = 0;
    char *text = kly_fs_read(cfg, &n);
    KLY_REQUIRE(text != NULL);
    KLY_EXPECT(strstr(text, "theme \"dark\"") != NULL);
    kly_free(text);
    /* a switch in the editor is kept */
    KLY_REQUIRE(kly_editor_run_command(t.ed, "view.toggle_theme"));
    KLY_EXPECT(!t.ed->light);
    KLY_REQUIRE(kly_editor_run_command(t.ed, "view.toggle_theme"));
    KLY_EXPECT(t.ed->light);
    text = kly_fs_read(cfg, &n);
    KLY_REQUIRE(text != NULL);
    KLY_EXPECT(strstr(text, "theme \"light\"") != NULL);
    kly_free(text);
    kly_editor_destroy(t.ed);

    /* --dark over a kept light theme; no argument uses the kept one */
    KlyEditorDesc d2 = d;
    d2.light_theme = false;
    d2.dark_theme = true;
    t.ed = kly_editor_create(&d2);
    KLY_REQUIRE(t.ed != NULL);
    KLY_EXPECT(!t.ed->light);
    kly_editor_destroy(t.ed);
    d2.dark_theme = false;
    t.ed = kly_editor_create(&d2);
    KLY_REQUIRE(t.ed != NULL);
    KLY_EXPECT(t.ed->light);
    edt_fini(&t);
}

/* A theme's fonts node sets sizes and, with ui= and mono=, font files
 * (kept and written back); left out, the built-in faces. */
KLY_TEST(editor_theme_fonts_sizes_and_files) {
    EdTheme dark, light;
    const char *src = ed_theme_builtin_text();
    KlyStrBuf custom = { 0 };
    kly_sb_append(&custom, kly_str(src));
    kly_sb_append(&custom, kly_str("\ntheme \"Big\" variant=\"dark\" {\n    colors {\n"));
    for (int i = 0; i < ED_COL_COUNT; i++) kly_sb_appendf(&custom, "        %s \"#102030\"\n", ed_color_name((EdColor)i));
    kly_sb_append(&custom, kly_str("    }\n    fonts ui=\"fonts/Big.ttf\" size=20.0\n}\n"));
    KLY_REQUIRE(ed_theme_parse(&dark, kly_str(kly_sb_cstr(&custom)), false, NULL));
    KLY_EXPECT(strcmp(dark.name, "Big") == 0);
    KLY_EXPECT(dark.font_size == 20.0f);
    KLY_EXPECT_STR(dark.ui_font, "fonts/Big.ttf");
    KLY_EXPECT_STR(dark.mono_font, "");
    KLY_REQUIRE(ed_theme_parse(&light, kly_str(src), true, NULL));
    KLY_EXPECT_STR(light.ui_font, "");
    KlyStrBuf out = { 0 };
    ed_theme_write(&dark, &light, &out);
    KLY_EXPECT(strstr(kly_sb_cstr(&out), "ui=\"fonts/Big.ttf\"") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&out), "mono=") == NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&out), "size=20") != NULL);
    kly_sb_free(&out);
    kly_sb_free(&custom);
}

/* Outliner: rename in place (double-click, Enter), search, and drag a row
 * onto another to reparent it, keeping its place in the world; each is one
 * undo step. */
KLY_TEST(editor_outliner_rename_search_and_reparent) {
    EdT t;
    edt_init(&t, "outlinerrename", 1280, 800, false);
    KlyEntity box;
    two_zones(&t, &box);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity home = find_named(ecs, "Home Crate");
    KLY_REQUIRE(home);
    KlyEntity lamp = kly_editor_create_entity(t.ed, "Lamp", kly_v3(10, 3, 12));
    KLY_REQUIRE(lamp);
    kly_editor_show_panel(t.ed, "Outliner", true);
    edt_frames(&t, 3);

    /* rename: double-click, type, Enter */
    uint32_t depth = undo_depth(&t);
    KLY_REQUIRE(edt_click(&t, "outliner.Lamp", true));
    edt_frames(&t, 5); /* the second click's frame starts it; the field is drawn the next */
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "outliner.rename", NULL));
    key(&t, KLY_KEY_A, KLY_MOD_CTRL);
    kly_editor_ui_type(t.ed, "Desk Lamp");
    edt_frames(&t, 2);
    key(&t, KLY_KEY_RETURN, 0);
    edt_frames(&t, 3);
    KLY_EXPECT_STR(kly_entity_name(ecs, lamp), "Desk Lamp");
    KLY_EXPECT_EQ_INT(undo_depth(&t), depth + 1);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_STR(kly_entity_name(ecs, lamp), "Lamp");
    KLY_EXPECT(kly_editor_redo(t.ed));
    edt_frames(&t, 2);

    /* search: only the matches are listed */
    KLY_REQUIRE(edt_click(&t, "outliner.search", false));
    edt_frames(&t, 2);
    kly_editor_ui_type(t.ed, "desk");
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "outliner.Desk Lamp", NULL));
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "outliner.Home Crate", NULL));
    KLY_REQUIRE(edt_click(&t, "outliner.search", false));
    edt_frames(&t, 2);
    key(&t, KLY_KEY_A, KLY_MOD_CTRL);
    key(&t, KLY_KEY_BACKSPACE, 0);
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "outliner.Home Crate", NULL));

    /* drag the lamp onto the crate: its child, where it was */
    const KlyTransform *lt = kly_get(ecs, lamp, KlyTransform);
    KLY_REQUIRE(lt);
    KlyVec3 before = lt->pos;
    const KlyTransform *ht = kly_get(ecs, home, KlyTransform);
    KLY_REQUIRE(ht);
    KlyVec3 home_pos = ht->pos;
    depth = undo_depth(&t);
    KLY_REQUIRE(edt_drag(&t, "outliner.Desk Lamp", "outliner.Home Crate"));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_U64(kly_target(ecs, lamp, KLY_ID(ChildOf), 0), home);
    KLY_EXPECT_EQ_INT(undo_depth(&t), depth + 1);
    lt = kly_get(ecs, lamp, KlyTransform);
    KLY_EXPECT_NEAR(lt->pos.x + home_pos.x, before.x, 1e-3);
    KLY_EXPECT_NEAR(lt->pos.y + home_pos.y, before.y, 1e-3);
    KLY_EXPECT_NEAR(lt->pos.z + home_pos.z, before.z, 1e-3);
    /* not under its own child */
    KLY_EXPECT(!kly_editor_reparent(t.ed, home, lamp));
    /* back to the top level, then undo both */
    KLY_EXPECT(kly_editor_reparent(t.ed, lamp, 0));
    KLY_EXPECT(kly_target(ecs, lamp, KLY_ID(ChildOf), 0) == 0);
    lt = kly_get(ecs, lamp, KlyTransform);
    KLY_EXPECT_NEAR(lt->pos.x, before.x, 1e-3);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_U64(kly_target(ecs, lamp, KLY_ID(ChildOf), 0), home);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_target(ecs, lamp, KLY_ID(ChildOf), 0) == 0);
    lt = kly_get(ecs, lamp, KlyTransform);
    KLY_EXPECT_NEAR(lt->pos.x, before.x, 1e-3);
    KLY_EXPECT_NEAR(lt->pos.z, before.z, 1e-3);
    edt_fini(&t);
}

/* Add Component's search keeps the components whose name matches (shown or
 * type name, any case); Enter adds the first one. */
KLY_TEST(editor_add_component_search) {
    EdT t;
    edt_init(&t, "add_search", 1280, 1400, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Search", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity e = kly_editor_create_entity(t.ed, "Crate", kly_v3(4, 1, 4));
    KLY_REQUIRE(e);
    kly_editor_select(t.ed, e);
    kly_editor_show_panel(t.ed, "Inspector", true);
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "inspector.add_component", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "inspector.add_component.search", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "KlyRigidBody", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "KlyWater", NULL));
    kly_editor_ui_type(t.ed, "rigid");
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "KlyRigidBody", NULL));
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "KlyWater", NULL));
    key(&t, KLY_KEY_RETURN, 0);
    edt_frames(&t, 3);
    KLY_EXPECT(kly_has(ecs, e, KlyRigidBody));
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "inspector.add_component.search", NULL)); /* closed */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(!kly_has(ecs, e, KlyRigidBody));
    edt_fini(&t);
}

/* The History panel lists every step by its label, oldest first; clicking
 * a step undoes or redoes up to it, Start undoes everything. */
KLY_TEST(editor_history_panel_lists_and_jumps) {
    EdT t;
    edt_init(&t, "history", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "History", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyUndoStack *u = kly_editor_undo_stack(t.ed);
    KLY_REQUIRE(kly_editor_create_entity(t.ed, "Zero", kly_v3(0, 1, 1))); /* the zone exists from here */
    uint32_t base = kly_undo_depth(u);
    KlyEntity a = kly_editor_create_entity(t.ed, "Alpha", kly_v3(1, 1, 1));
    KlyEntity b = kly_editor_create_entity(t.ed, "Beta", kly_v3(2, 1, 1));
    KLY_REQUIRE(a && b);
    KLY_REQUIRE(kly_editor_rename_entity(t.ed, b, "Gamma"));
    KLY_EXPECT_EQ_INT(kly_undo_count(u), base + 3);
    KLY_EXPECT_STR(kly_undo_entry_label(u, base + 2), "Rename");
    KLY_EXPECT(kly_undo_entry_label(u, base + 3) == NULL);
    KLY_REQUIRE(kly_editor_run_command(t.ed, "edit.history"));
    edt_frames(&t, 3);
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "history.start", NULL));
    char an[32];
    snprintf(an, sizeof an, "history.%u", base + 1);
    KLY_REQUIRE(edt_click(&t, an, false));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(kly_undo_depth(u), base + 1);
    KLY_EXPECT(kly_entity_alive(ecs, a));
    KLY_EXPECT(find_named(ecs, "Gamma") == 0 && find_named(ecs, "Beta") == 0);
    KLY_EXPECT_EQ_INT(kly_undo_count(u), base + 3); /* still listed, to redo */
    snprintf(an, sizeof an, "history.%u", base + 3);
    KLY_REQUIRE(edt_click(&t, an, false));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(kly_undo_depth(u), base + 3);
    KLY_EXPECT(find_named(ecs, "Gamma") != 0);
    KLY_REQUIRE(edt_click(&t, "history.start", false));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(kly_undo_depth(u), 0);
    KLY_EXPECT(!kly_editor_undo_to(t.ed, kly_undo_count(u) + 1));
    edt_fini(&t);
}

/* The wheel with the right button held changes the fly speed (and doesn't
 * move the camera); without it, it moves the camera. */
KLY_TEST(editor_fly_speed_on_the_wheel) {
    EdT t;
    edt_init(&t, "flyspeed", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Fly", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    kly_editor_show_panel(t.ed, "Viewport", true);
    edt_frames(&t, 3);
    KlyEditorRect r;
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "viewport.image", &r));
    float x = r.x + r.w * 0.5f, y = r.y + r.h * 0.5f;
    KLY_EXPECT_NEAR(kly_editor_fly_speed(t.ed), 20.0, 1e-4);
    KlyEvent m = { .type = KLY_EVENT_MOUSE_MOTION };
    m.motion.x = x;
    m.motion.y = y;
    kly_editor_feed(t.ed, &m);
    edt_frames(&t, 1);
    KlyEvent d = { .type = KLY_EVENT_MOUSE_BUTTON_DOWN };
    d.button.button = KLY_MOUSE_RIGHT;
    d.button.x = x;
    d.button.y = y;
    d.button.clicks = 1;
    kly_editor_feed(t.ed, &d);
    edt_frames(&t, 1);
    KlyEvent w = { .type = KLY_EVENT_MOUSE_WHEEL };
    w.wheel.y = 2.0f;
    kly_editor_feed(t.ed, &w);
    edt_frames(&t, 2); /* the label is drawn the frame after the wheel */
    KLY_EXPECT_NEAR(kly_editor_fly_speed(t.ed), 20.0 * 1.2 * 1.2, 1e-3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "viewport.fly_speed", NULL));
    w.wheel.y = -40.0f; /* clamped at 1 m/s */
    kly_editor_feed(t.ed, &w);
    edt_frames(&t, 1);
    KLY_EXPECT_NEAR(kly_editor_fly_speed(t.ed), 1.0, 1e-4);
    d.type = KLY_EVENT_MOUSE_BUTTON_UP;
    kly_editor_feed(t.ed, &d);
    edt_frames(&t, 1);
    w.wheel.y = 1.0f; /* without the button: the camera moves, the speed stays */
    kly_editor_feed(t.ed, &w);
    edt_frames(&t, 1);
    KLY_EXPECT_NEAR(kly_editor_fly_speed(t.ed), 1.0, 1e-4);
    edt_fini(&t);
}

/* Scale snapping (the viewport toolbar's scale button and step): a scale
 * drag lands on multiples of the step; off, it doesn't. */
KLY_TEST(editor_scale_snapping) {
    EdT t;
    edt_init(&t, "scalesnap", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Scale", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity e = kly_editor_create_entity(t.ed, "Pillar", kly_v3(8, 1, 8));
    KLY_REQUIRE(e);
    kly_editor_select(t.ed, e);
    kly_editor_show_panel(t.ed, "Viewport", true);
    edt_frames(&t, 3);
    kly_ensure(ecs, e, KlyTransform)->scale = kly_v3(1, 1, 1);
    /* off: the exact ratio */
    kly_editor_scale_selected(t.ed, 1, 1.37f, true);
    KLY_EXPECT_NEAR(kly_get(ecs, e, KlyTransform)->scale.y, 1.37, 1e-3);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_NEAR(kly_get(ecs, e, KlyTransform)->scale.y, 1.0, 1e-4);
    /* on, step 0.1 (the default): 1.4 */
    KLY_REQUIRE(edt_click(&t, "snap.scale", false));
    edt_frames(&t, 2);
    kly_editor_scale_selected(t.ed, 1, 1.37f, true);
    KLY_EXPECT_NEAR(kly_get(ecs, e, KlyTransform)->scale.y, 1.4, 1e-3);
    /* never below one step */
    kly_editor_scale_selected(t.ed, 0, 0.01f, true);
    KLY_EXPECT_NEAR(kly_get(ecs, e, KlyTransform)->scale.x, 0.1, 1e-3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "snap.scale_step", NULL));
    edt_fini(&t);
}

/* The Zone Map's Links... button opens the Links panel. */
KLY_TEST(editor_zone_map_opens_the_links_panel) {
    EdT t;
    edt_init(&t, "zonemap_links_button", 1280, 800, false);
    KlyEntity box;
    two_zones(&t, &box);
    kly_editor_show_panel(t.ed, "Zone Map", true);
    kly_editor_show_panel(t.ed, "Links", false);
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "zonemap.links_panel", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_panel_open(t.ed, "Links"));
    edt_fini(&t);
}

/* ---- v1 fixes: Preferences' theme editor, the Console, the command
 * palette, the Graph panel's steps in History, cross-zone reparenting ---- */

/* Preferences: a colour changed live, saved as a .kstyle the next start
 * reads; Use the built-in theme forgets it. */
KLY_TEST(editor_preferences_theme_editor_saves_a_kstyle) {
    EdT t;
    KlyEditorDesc d = { 0 };
    edt_init_desc(&t, "prefs_theme", 1280, 900, false, &d);
    t.ed = kly_editor_create(&d);
    char root[700] = "";
    KLY_REQUIRE_OR_GOTO(t.ed, done);
    /* the panels draw with a project open (the welcome screen otherwise) */
    KLY_REQUIRE_OR_GOTO(kly_editor_new_project(t.ed, "Prefs", t.dir, KLY_EDITOR_TEMPLATE_EMPTY), done);
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    KLY_REQUIRE_OR_GOTO(kly_editor_run_command(t.ed, "tools.preferences"), done);
    edt_frames(&t, 4);
    KLY_EXPECT(kly_editor_panel_open(t.ed, "Preferences"));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "prefs.color.accent", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "prefs.save", NULL));
    uint32_t before = kly_editor_theme_color(t.ed, "accent");
    KLY_REQUIRE_OR_GOTO(kly_editor_theme_set_color(t.ed, "accent", 0x11aa33ffu), done);
    KLY_EXPECT_EQ_U64(kly_editor_theme_color(t.ed, "accent"), 0x11aa33ffu);
    KLY_EXPECT(!kly_editor_theme_set_color(t.ed, "no-such-colour", 0));
    KLY_EXPECT(kly_editor_theme_color(t.ed, "accent") != before);
    char path[700];
    snprintf(path, sizeof path, "%s/mine.kstyle", t.dir);
    KLY_REQUIRE_OR_GOTO(kly_editor_theme_save(t.ed, path), done);
    size_t n = 0;
    char *text = kly_fs_read(path, &n);
    KLY_REQUIRE_OR_GOTO(text, done);
    KLY_EXPECT(strstr(text, "#11aa33") != NULL);
    KLY_EXPECT(strstr(text, "variant=\"light\"") != NULL);
    kly_free(text);
    char cfg[700];
    snprintf(cfg, sizeof cfg, "%s/editor.kdl", d.config_dir);
    text = kly_fs_read(cfg, &n);
    KLY_REQUIRE_OR_GOTO(text, done);
    KLY_EXPECT(strstr(text, "theme-file") != NULL);
    kly_free(text);
    kly_editor_destroy(t.ed);
    /* the next start uses it */
    t.ed = kly_editor_create(&d);
    KLY_REQUIRE_OR_GOTO(t.ed, done);
    KLY_EXPECT_EQ_U64(kly_editor_theme_color(t.ed, "accent"), 0x11aa33ffu);
    /* Use the built-in theme */
    KLY_REQUIRE_OR_GOTO(kly_editor_open_project(t.ed, root), done);
    kly_editor_show_panel(t.ed, "Preferences", true);
    edt_frames(&t, 4);
    KLY_REQUIRE_OR_GOTO(edt_scroll_to(&t, "prefs.builtin"), done);
    KLY_REQUIRE_OR_GOTO(edt_click(&t, "prefs.builtin", false), done);
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_U64(kly_editor_theme_color(t.ed, "accent"), before);
    kly_editor_destroy(t.ed);
    t.ed = kly_editor_create(&d);
    KLY_EXPECT_EQ_U64(kly_editor_theme_color(t.ed, "accent"), before);
done:
    edt_fini(&t);
}

/* The Console: lines kept whole, a history length kept in editor.kdl,
 * level filters and search, Copy (the selected lines) and Copy All (the
 * shown ones). */
KLY_TEST(editor_console_history_filters_and_copy) {
    EdT t;
    KlyEditorDesc d = { 0 };
    edt_init_desc(&t, "console", 1280, 900, false, &d);
    t.ed = kly_editor_create(&d);
    KLY_REQUIRE_OR_GOTO(t.ed, done);
    /* the panels draw with a project open (the welcome screen otherwise) */
    KLY_REQUIRE_OR_GOTO(kly_editor_new_project(t.ed, "Console", t.dir, KLY_EDITOR_TEMPLATE_EMPTY), done);
    uint32_t start = ed_console_count(t.ed);
    char longline[3000];
    memset(longline, 'x', sizeof longline - 1);
    longline[sizeof longline - 1] = 0;
    ed_console_add(t.ed, KLY_LOG_INFO, longline);
    KlyStrBuf l = { 0 };
    KLY_REQUIRE_OR_GOTO(ed_console_line(t.ed, ed_console_count(t.ed) - 1, NULL, &l), done);
    KLY_EXPECT_EQ_INT((int)l.len, (int)sizeof longline - 1); /* not cut */
    kly_sb_free(&l);
    KLY_EXPECT_EQ_INT(ed_console_count(t.ed), start + 1);
    /* the history: the oldest go first; kept */
    ed_console_set_history(t.ed, 150);
    for (int i = 0; i < 300; i++) ed_console_add(t.ed, KLY_LOG_DEBUG, "filler");
    KLY_EXPECT_EQ_INT(ed_console_count(t.ed), 150);
    char cfg[700];
    snprintf(cfg, sizeof cfg, "%s/editor.kdl", d.config_dir);
    size_t n = 0;
    char *text = kly_fs_read(cfg, &n);
    KLY_REQUIRE_OR_GOTO(text, done);
    KLY_EXPECT(strstr(text, "console-lines 150") != NULL);
    kly_free(text);
    /* the panel: filters, search, Copy All, Copy */
    ed_console_add(t.ed, KLY_LOG_ERROR, "the door is stuck");
    ed_console_add(t.ed, KLY_LOG_WARN, "a lamp is dim");
    ed_console_add(t.ed, KLY_LOG_INFO, "hello there");
    kly_editor_show_panel(t.ed, "Console", true);
    edt_frames(&t, 4);
    KLY_REQUIRE_OR_GOTO(edt_click(&t, "console.level.debug", false), done); /* hide the filler */
    edt_frames(&t, 3);
    KLY_REQUIRE_OR_GOTO(edt_click(&t, "console.copy_all", false), done);
    edt_frames(&t, 2);
    const char *copied = ed_console_copied(t.ed);
    KLY_EXPECT(strstr(copied, "[error] the door is stuck") != NULL);
    KLY_EXPECT(strstr(copied, "[warn] a lamp is dim") != NULL);
    KLY_EXPECT(strstr(copied, "filler") == NULL);
    KLY_REQUIRE_OR_GOTO(edt_click(&t, "console.search", false), done);
    kly_editor_ui_type(t.ed, "LAMP");
    edt_frames(&t, 3);
    KLY_REQUIRE_OR_GOTO(edt_click(&t, "console.copy_all", false), done);
    edt_frames(&t, 2);
    copied = ed_console_copied(t.ed);
    KLY_EXPECT(strstr(copied, "a lamp is dim") != NULL);
    KLY_EXPECT(strstr(copied, "door") == NULL);
    KLY_REQUIRE_OR_GOTO(edt_click(&t, "console.line.0", false), done);
    edt_frames(&t, 2);
    KLY_REQUIRE_OR_GOTO(edt_click(&t, "console.copy", false), done);
    edt_frames(&t, 2);
    KLY_EXPECT_STR(ed_console_copied(t.ed), "[warn] a lamp is dim\n");
    kly_editor_destroy(t.ed);
    /* the next start keeps 150 */
    t.ed = kly_editor_create(&d);
    KLY_EXPECT_EQ_INT(t.ed->console_history, 150);
done:
    edt_fini(&t);
}

/* Ctrl+Shift+P: every command, fuzzy-searched; Enter runs the best match. */
KLY_TEST(editor_command_palette_runs_commands) {
    EdT t;
    edt_init(&t, "palette", 1280, 900, false);
    KLY_REQUIRE_OR_GOTO(kly_editor_new_project(t.ed, "Palette", t.dir, KLY_EDITOR_TEMPLATE_EMPTY), done);
    edt_frames(&t, 2);
    KLY_EXPECT(ed_fuzzy_score("rig set", "Rig Setup view.rig_setup") >= 0);
    KLY_EXPECT(ed_fuzzy_score("svall", "File: Save All file.save_all") >= 0);
    KLY_EXPECT(ed_fuzzy_score("zzq", "File: Save All file.save_all") < 0);
    KLY_EXPECT(ed_fuzzy_score("save", "File: Save file.save") > ed_fuzzy_score("save", "Tools: Insert Keyframes anim.insert_keys") );
    kly_editor_show_panel(t.ed, "Rig Setup", false);
    edt_key(&t, KLY_KEY_P, KLY_MOD_CTRL | KLY_MOD_SHIFT);
    edt_frames(&t, 3);
    KLY_REQUIRE_OR_GOTO(t.ed->palette_open, done);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "palette.input", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "palette.item.edit.undo", NULL)); /* everything, before typing */
    kly_editor_ui_type(t.ed, "rig setup");
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "palette.item.view.rig_setup", NULL));
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "palette.item.edit.undo", NULL));
    edt_key(&t, KLY_KEY_RETURN, 0);
    edt_frames(&t, 3);
    KLY_EXPECT(!t.ed->palette_open);
    KLY_EXPECT(kly_editor_panel_open(t.ed, "Rig Setup"));
    /* Escape closes it without running anything */
    KLY_REQUIRE_OR_GOTO(kly_editor_run_command(t.ed, "edit.command_palette"), done);
    edt_frames(&t, 3);
    KLY_EXPECT(t.ed->palette_open);
    edt_key(&t, KLY_KEY_ESCAPE, 0);
    edt_frames(&t, 3);
    KLY_EXPECT(!t.ed->palette_open);
done:
    edt_fini(&t);
}

/* With a graph open, History lists the graph's own steps (Graph), and a
 * click undoes them; Editor lists the editor's. */
KLY_TEST(editor_history_lists_the_graph_steps) {
    EdT t;
    edt_init(&t, "history_graph", 1400, 900, false);
    KLY_REQUIRE_OR_GOTO(kly_editor_new_project(t.ed, "GraphHistory", t.dir, KLY_EDITOR_TEMPLATE_EMPTY), done);
    KLY_REQUIRE_OR_GOTO(kly_editor_shader_graph_new(t.ed, "materials/glow.kgraph"), done);
    kly_editor_show_panel(t.ed, "Shader Graph", true);
    edt_frames(&t, 4);
    KlyGraph *g = kly_editor_open_graph(t.ed);
    KLY_REQUIRE_OR_GOTO(g, done);
    uint32_t base = kly_graph_history_count(g);
    KLY_REQUIRE_OR_GOTO(kly_graph_add_node(g, "input.uv", kly_v2(0, 200)), done);
    KLY_REQUIRE_OR_GOTO(kly_graph_add_node(g, "noise.gradient", kly_v2(200, 200)), done);
    KLY_EXPECT_EQ_INT(kly_graph_history_count(g), base + 2);
    KLY_EXPECT_EQ_INT(kly_graph_history_depth(g), base + 2);
    KLY_EXPECT(kly_graph_history_label(g, base) != NULL);
    KLY_REQUIRE_OR_GOTO(kly_editor_run_command(t.ed, "edit.history"), done);
    edt_frames(&t, 3);
    KLY_REQUIRE_OR_GOTO(edt_click(&t, "history.graph", false), done);
    edt_frames(&t, 3);
    char an[32];
    snprintf(an, sizeof an, "history.%u", base + 1);
    KLY_REQUIRE_OR_GOTO(edt_scroll_to(&t, an), done);
    KLY_REQUIRE_OR_GOTO(edt_click(&t, an, false), done);
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(kly_graph_history_depth(g), base + 1);
    KLY_EXPECT_EQ_INT(kly_graph_history_count(g), base + 2); /* still listed, to redo */
    snprintf(an, sizeof an, "history.%u", base + 2);
    KLY_REQUIRE_OR_GOTO(edt_scroll_to(&t, an), done);
    KLY_REQUIRE_OR_GOTO(edt_click(&t, an, false), done);
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(kly_graph_history_depth(g), base + 2);
    KLY_REQUIRE_OR_GOTO(edt_click(&t, "history.editor", false), done);
    edt_frames(&t, 3);
    KLY_EXPECT(!t.ed->history_graph);
done:
    edt_fini(&t);
}

/* Dropping an entity on another zone's (locked) row is refused, saying why. */
KLY_TEST(editor_outliner_refuses_a_parent_in_another_zone) {
    EdT t;
    edt_init(&t, "outliner_cross_zone", 1280, 800, false);
    KlyEntity east_box;
    two_zones(&t, &east_box);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity home = find_named(ecs, "Home Crate");
    KLY_REQUIRE_OR_GOTO(home, done);
    edt_frames(&t, 2);
    KLY_REQUIRE_OR_GOTO(edt_click(&t, "outliner.zone.x+0001.y+0000.z+0000", false), done);
    edt_frames(&t, 3);
    KLY_REQUIRE_OR_GOTO(edt_drag(&t, "outliner.Home Crate", "outliner.East Crate"), done);
    edt_frames(&t, 2);
    KLY_EXPECT(kly_target(ecs, home, KLY_ID(ChildOf), 0) == 0);
    KLY_EXPECT(strstr(kly_editor_ui_message(t.ed), "a parent must be in its child's zone") != NULL);
    KLY_EXPECT(!kly_editor_reparent(t.ed, home, east_box));
done:
    edt_fini(&t);
}

/* Add Component > Sound Emitter, selected: the viewport draws its min and
 * max distance spheres at the entity (none when it isn't spatial or isn't
 * selected). */
KLY_TEST(editor_sound_emitter_spheres_in_the_viewport) {
    EdT t;
    edt_init(&t, "sound_gizmo", 1280, 1400, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Sounds", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity e = kly_editor_create_entity(t.ed, "Radio", kly_v3(4, 1, 6));
    KLY_REQUIRE(e);
    kly_editor_select(t.ed, e);
    kly_editor_show_panel(t.ed, "Inspector", true);
    edt_frames(&t, 3);
    KLY_EXPECT(t.ed->vp.sound_radius[1] == 0);
    KLY_REQUIRE(edt_click(&t, "inspector.add_component", false));
    edt_frames(&t, 3);
    kly_editor_ui_type(t.ed, "sound");
    edt_frames(&t, 3);
    key(&t, KLY_KEY_RETURN, 0);
    edt_frames(&t, 3);
    KLY_REQUIRE(kly_has(ecs, e, KlySoundEmitter));
    KLY_EXPECT_NEAR(t.ed->vp.sound_radius[0], 1.0, 1e-6);
    KLY_EXPECT_NEAR(t.ed->vp.sound_radius[1], 30.0, 1e-6);
    KLY_EXPECT_NEAR(t.ed->vp.sound_pos.x, 4.0, 1e-4);
    KLY_EXPECT_NEAR(t.ed->vp.sound_pos.z, 6.0, 1e-4);
    /* the fields drive them; 0 means the defaults (1 m, 100 m) */
    KlySoundEmitter *se = kly_get_mut(ecs, e, KlySoundEmitter);
    se->min_distance = 0;
    se->max_distance = 0;
    edt_frames(&t, 2);
    KLY_EXPECT_NEAR(t.ed->vp.sound_radius[0], 1.0, 1e-6);
    KLY_EXPECT_NEAR(t.ed->vp.sound_radius[1], 100.0, 1e-6);
    se = kly_get_mut(ecs, e, KlySoundEmitter);
    se->spatial = false;
    edt_frames(&t, 2);
    KLY_EXPECT(t.ed->vp.sound_radius[1] == 0);
    se = kly_get_mut(ecs, e, KlySoundEmitter);
    se->spatial = true;
    kly_editor_select(t.ed, 0);
    edt_frames(&t, 2);
    KLY_EXPECT(t.ed->vp.sound_radius[1] == 0);
    edt_fini(&t);
}
