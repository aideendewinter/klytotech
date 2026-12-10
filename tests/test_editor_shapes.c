/* Grey-boxing in the editor: Add Shape makes an entity of a built-in shape
 * (kly/assets.h, "built-in models") with its mesh, the collider that fits
 * it and a static body, named after the shape, as one undo step; the Edit
 * menu's Shape submenu and the Outliner's Shape button run it; a zone
 * holding shapes saves, reopens and saves again to the same bytes, and a
 * built-in model is no file the editor can move or delete. */
#include "test_editor_util.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/physics.h"
#include "kly/runtime.h"
#include "kly/world.h"

static KlyEntity find_named(KlyEcs *ecs, const char *name) {
    for (uint32_t i = 1; i < 4096; i++) {
        KlyEntity e = kly_entity_from_index(ecs, i);
        if (e && kly_entity_name(ecs, e) && strcmp(kly_entity_name(ecs, e), name) == 0) return e;
    }
    return 0;
}

/* e is a grey-box entity of `shape`. */
static void expect_shape(KlyEcs *ecs, KlyEntity e, KlyBuiltinShape shape) {
    KLY_REQUIRE(e && kly_entity_alive(ecs, e));
    const KlyStaticMesh *sm = kly_get(ecs, e, KlyStaticMesh);
    const KlyCollider *col = kly_get(ecs, e, KlyCollider);
    const KlyRigidBody *rb = kly_get(ecs, e, KlyRigidBody);
    const KlyTransform *t = kly_get(ecs, e, KlyTransform);
    KLY_REQUIRE(sm && col && rb && t);
    KLY_EXPECT_EQ_U64(sm->asset, kly_builtin_model(shape));
    KLY_EXPECT_EQ_INT(sm->mesh, 0);
    KLY_EXPECT_EQ_U64(sm->material, 0);
    KlyCollider want = kly_builtin_shape_collider(shape);
    KLY_EXPECT_EQ_INT(col->type, want.type);
    KLY_EXPECT(memcmp(&col->half_extents, &want.half_extents, sizeof want.half_extents) == 0);
    KLY_EXPECT(col->radius == want.radius && col->half_height == want.half_height);
    KLY_EXPECT_EQ_U64(col->asset, want.asset);
    KLY_EXPECT_EQ_INT(rb->motion, KLY_MOTION_STATIC);
    KLY_EXPECT_NEAR(rb->gravity_factor, 1.0, 0.0);
    KLY_EXPECT(rb->allow_sleeping);
    KLY_EXPECT(t->scale.x == 1.0f && t->scale.y == 1.0f && t->scale.z == 1.0f);
    KLY_EXPECT(t->rot.w == 1.0f);
    KLY_EXPECT(kly_target(ecs, e, KLY_ID(InZone), 0) != 0);
}

KLY_TEST(editor_add_shape_makes_grey_box_entities_with_undo) {
    EdT t;
    edt_init(&t, "add_shape", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Shapes", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    static const char *const names[] = { "", "Cube", "Sphere", "Cylinder", "Capsule", "Plane", "Ramp" };
    for (uint32_t s = KLY_BUILTIN_CUBE; s < KLY_BUILTIN_SHAPE_COUNT; s++) {
        KlyVec3 at = kly_v3(4.0f + 3.0f * (float)s, 2.0f, 6.0f);
        KlyEntity e = kly_editor_add_shape(t.ed, s, at);
        expect_shape(ecs, e, (KlyBuiltinShape)s);
        KLY_EXPECT_STR(kly_entity_name(ecs, e), names[s]);
        KLY_EXPECT_EQ_U64(kly_editor_selected(t.ed), e);
        const KlyTransform *tr = kly_get(ecs, e, KlyTransform);
        KLY_EXPECT_NEAR(tr->pos.x, at.x, 1e-4);
        KLY_EXPECT_NEAR(tr->pos.y, at.y, 1e-4);
    }
    edt_frames(&t, 16); /* the unsaved state is refreshed every 15 frames */
    KLY_EXPECT(kly_editor_dirty(t.ed));
    /* a second cube: the name is taken */
    KlyEntity c2 = kly_editor_add_shape(t.ed, KLY_BUILTIN_CUBE, kly_v3(30, 1, 30));
    expect_shape(ecs, c2, KLY_BUILTIN_CUBE);
    KLY_EXPECT_STR(kly_entity_name(ecs, c2), "Cube_2");
    /* one undo step: the entity and everything on it */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(!kly_entity_alive(ecs, c2));
    KLY_EXPECT(find_named(ecs, "Cube_2") == 0);
    KLY_EXPECT(kly_editor_undo(t.ed)); /* the ramp */
    KLY_EXPECT(find_named(ecs, "Ramp") == 0);
    KLY_EXPECT(kly_editor_redo(t.ed));
    expect_shape(ecs, find_named(ecs, "Ramp"), KLY_BUILTIN_RAMP);
    KLY_EXPECT(kly_editor_redo(t.ed));
    expect_shape(ecs, find_named(ecs, "Cube_2"), KLY_BUILTIN_CUBE);
    /* nothing but a shape */
    KLY_EXPECT(kly_editor_add_shape(t.ed, KLY_BUILTIN_NONE, kly_v3(1, 1, 1)) == 0);
    KLY_EXPECT(kly_editor_add_shape(t.ed, KLY_BUILTIN_SHAPE_COUNT, kly_v3(1, 1, 1)) == 0);
    edt_fini(&t);
}

KLY_TEST(editor_shape_commands_menu_and_outliner_button) {
    EdT t;
    edt_init(&t, "shape_ui", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Shapes", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    /* the commands (palette, scripts of the editor) */
    KLY_EXPECT(kly_editor_run_command(t.ed, "shape.sphere"));
    expect_shape(ecs, kly_editor_selected(t.ed), KLY_BUILTIN_SPHERE);
    KLY_EXPECT(kly_editor_run_command(t.ed, "shape.plane"));
    expect_shape(ecs, kly_editor_selected(t.ed), KLY_BUILTIN_PLANE);
    /* Edit > Shape > Ramp */
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "Edit", false));
    edt_frames(&t, 2);
    KLY_REQUIRE(edt_click(&t, "edit.shape", false));
    edt_frames(&t, 2);
    KLY_REQUIRE(edt_click(&t, "shape.ramp", false));
    edt_frames(&t, 2);
    expect_shape(ecs, find_named(ecs, "Ramp"), KLY_BUILTIN_RAMP);
    /* the Outliner's Shape button */
    /* Right after a menu closes, a click that also moves the mouse onto the
     * button isn't taken (the button hasn't seen the hover yet): the
     * second click, with the mouse already there, opens the popup. */
    KLY_REQUIRE_OR_GOTO(edt_click(&t, "outliner.add_shape", false), done);
    edt_frames(&t, 3);
    if (!edt_click(&t, "outliner.shape.Cylinder", false)) {
        KLY_REQUIRE_OR_GOTO(edt_click(&t, "outliner.add_shape", false), done);
        edt_frames(&t, 3);
        KLY_REQUIRE_OR_GOTO(edt_click(&t, "outliner.shape.Cylinder", false), done);
    }
    edt_frames(&t, 2);
    expect_shape(ecs, find_named(ecs, "Cylinder"), KLY_BUILTIN_CYLINDER);
done:
    edt_fini(&t);
}

/* Placing a built-in model like a dropped asset stands it on the point. */
KLY_TEST(editor_place_builtin_model_stands_the_shape_on_the_point) {
    EdT t;
    edt_init(&t, "place_shape", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Shapes", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity e = kly_editor_place_asset(t.ed, KLY_BUILTIN_MODEL_CAPSULE, kly_v3(10, 3, 10));
    expect_shape(ecs, e, KLY_BUILTIN_CAPSULE);
    KLY_EXPECT_STR(kly_entity_name(ecs, e), "Capsule");
    KLY_EXPECT_NEAR(kly_get(ecs, e, KlyTransform)->pos.y, 4.0, 1e-4); /* 2 m tall, centred */
    /* no file behind it: nothing to move or delete */
    KLY_EXPECT(!kly_editor_asset_delete(t.ed, KLY_BUILTIN_MODEL_CAPSULE));
    KLY_EXPECT(!kly_editor_asset_move(t.ed, KLY_BUILTIN_MODEL_CAPSULE, "shapes/capsule.glb"));
    edt_fini(&t);
}

static char *zone_text(EdT *t, size_t *n) {
    KlyStrBuf p = { 0 };
    kly_project_zone_path(kly_editor_world(t->ed), kly_editor_active_anchor(t->ed), kly_editor_project_root(t->ed), &p);
    char *text = kly_fs_read(kly_sb_cstr(&p), n);
    kly_sb_free(&p);
    return text;
}

KLY_TEST(editor_shapes_save_and_reload_to_the_same_bytes) {
    EdT t;
    edt_init(&t, "shape_save", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Shapes", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KLY_REQUIRE(kly_editor_add_shape(t.ed, KLY_BUILTIN_CUBE, kly_v3(4, 0.5f, 4)));
    KLY_REQUIRE(kly_editor_add_shape(t.ed, KLY_BUILTIN_RAMP, kly_v3(8, 0.5f, 4)));
    KlyEntity plane = kly_editor_add_shape(t.ed, KLY_BUILTIN_PLANE, kly_v3(6, 0, 10));
    KLY_REQUIRE(plane);
    kly_get_mut(kly_editor_ecs(t.ed), plane, KlyTransform)->scale = kly_v3(8, 1, 8);
    KLY_REQUIRE(kly_editor_save(t.ed));
    size_t n1 = 0, n2 = 0;
    char *first = zone_text(&t, &n1);
    KLY_REQUIRE(first != NULL);
    /* the zone stores the GUIDs like any model reference */
    char want[96];
    snprintf(want, sizeof want, "KlyStaticMesh asset=%llu", (unsigned long long)KLY_BUILTIN_MODEL_CUBE);
    KLY_EXPECT(strstr(first, want) != NULL);
    snprintf(want, sizeof want, "asset=%llu", (unsigned long long)KLY_BUILTIN_MODEL_RAMP);
    KLY_EXPECT(strstr(first, want) != NULL);
    /* reopened: the same entities */
    char root[600];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    kly_editor_close_project(t.ed);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    expect_shape(ecs, find_named(ecs, "Cube"), KLY_BUILTIN_CUBE);
    expect_shape(ecs, find_named(ecs, "Ramp"), KLY_BUILTIN_RAMP);
    KlyEntity p2 = find_named(ecs, "Plane");
    KLY_REQUIRE(p2);
    KLY_EXPECT_NEAR(kly_get(ecs, p2, KlyTransform)->scale.x, 8.0, 0.0);
    /* an edit taken back, then saved: the file is written again, byte for byte */
    KLY_REQUIRE(kly_editor_add_shape(t.ed, KLY_BUILTIN_SPHERE, kly_v3(12, 0.5f, 12)));
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_REQUIRE(kly_editor_save(t.ed));
    char *second = zone_text(&t, &n2);
    KLY_REQUIRE(second != NULL);
    KLY_EXPECT_EQ_U64(n2, n1);
    KLY_EXPECT(n1 == n2 && memcmp(first, second, n1) == 0);
    kly_free(first);
    kly_free(second);
    edt_fini(&t);
}
