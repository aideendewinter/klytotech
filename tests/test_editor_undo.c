/* Editor undo / redo over the type registry (kly/editor_undo.h) and the
 * pure tool math (kly/editor_tools.h). No window, no GPU. */
#include "kly_test.h"
#include "kly/ecs.h"
#include "kly/editor_tools.h"
#include "kly/editor_undo.h"
#include "kly/mem.h"

#define HEALTH_FIELDS(F)                          \
    F(float, current, KLY_RANGE(0.0, 100.0))      \
    F(float, max, KLY_RANGE(1.0, 100.0))          \
    F(KlyString, label, KLY_NONE)                 \
    F(uint64_t, target, KLY_ENTITY_REF)
KLY_COMPONENT(UHealth, HEALTH_FIELDS)
KLY_COMPONENT_IMPL(UHealth, HEALTH_FIELDS)
KLY_TAG(UMarker)
KLY_TAG_IMPL(UMarker)

static KlyEcs *mk(void) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ .editor = true });
    kly_register(ecs, UHealth);
    kly_register(ecs, UMarker);
    return ecs;
}

KLY_TEST(editor_undo_field_change_is_a_delta) {
    KlyEcs *ecs = mk();
    KlyUndoStack *u = kly_undo_create(ecs);
    KlyEntity e = kly_entity_new(ecs);
    UHealth *h = kly_ensure(ecs, e, UHealth);
    h->current = 10;
    h->max = 50;
    float v = 25;
    KLY_EXPECT(kly_undo_set_field(u, e, KLY_ID(UHealth), "current", &v));
    KLY_EXPECT(kly_get(ecs, e, UHealth)->current == 25);
    /* A later, unrecorded change to another field survives undoing this one. */
    kly_get_mut(ecs, e, UHealth)->max = 77;
    KLY_EXPECT(kly_undo_undo(u));
    KLY_EXPECT(kly_get(ecs, e, UHealth)->current == 10);
    KLY_EXPECT(kly_get(ecs, e, UHealth)->max == 77);
    KLY_EXPECT(kly_undo_redo(u));
    KLY_EXPECT(kly_get(ecs, e, UHealth)->current == 25);
    KLY_EXPECT(kly_entity_guid(ecs, e) != 0); /* assigned on first edit */
    kly_undo_destroy(u);
    kly_ecs_destroy(ecs);
}

KLY_TEST(editor_undo_gesture_coalesces) {
    KlyEcs *ecs = mk();
    KlyUndoStack *u = kly_undo_create(ecs);
    KlyEntity e = kly_entity_new(ecs);
    kly_ensure(ecs, e, UHealth)->current = 1;
    kly_undo_begin(u, "Drag");
    for (int i = 2; i <= 10; i++) {
        kly_undo_capture(u, e, KLY_ID(UHealth));
        kly_get_mut(ecs, e, UHealth)->current = (float)i;
        kly_undo_commit(u, e, KLY_ID(UHealth), "step");
    }
    kly_undo_end(u);
    KLY_EXPECT_EQ_INT(kly_undo_depth(u), 1);
    KLY_EXPECT_STR(kly_undo_label(u), "Drag");
    KLY_EXPECT(kly_undo_undo(u));
    KLY_EXPECT(kly_get(ecs, e, UHealth)->current == 1);
    KLY_EXPECT(kly_undo_redo(u));
    KLY_EXPECT(kly_get(ecs, e, UHealth)->current == 10);
    kly_undo_destroy(u);
    kly_ecs_destroy(ecs);
}

KLY_TEST(editor_undo_delete_restores_tree_and_references) {
    KlyEcs *ecs = mk();
    KlyUndoStack *u = kly_undo_create(ecs);
    KlyEntity parent = kly_undo_create_entity(u, "Parent", NULL, 0);
    KlyEntity child = kly_entity_new(ecs);
    kly_entity_set_name(ecs, child, "Child");
    kly_add_id(ecs, child, kly_pair(KLY_ID(ChildOf), parent));
    kly_add(ecs, child, UMarker);
    UHealth *h = kly_ensure(ecs, child, UHealth);
    h->current = 42;
    h->label = kly_strdup("hello");
    h->target = parent;
    KlyEntity other = kly_entity_new(ecs);
    kly_ensure(ecs, other, UHealth)->target = child; /* a reference from outside */
    KLY_EXPECT(kly_undo_delete_entity(u, parent));
    KLY_EXPECT(!kly_entity_alive(ecs, parent) && !kly_entity_alive(ecs, child));
    KLY_EXPECT(kly_undo_undo(u));
    /* Same handles, so references held elsewhere still resolve. */
    KLY_REQUIRE(kly_entity_alive(ecs, parent) && kly_entity_alive(ecs, child));
    KLY_EXPECT_STR(kly_entity_name(ecs, child), "Child");
    KLY_EXPECT(kly_has(ecs, child, UMarker));
    KLY_EXPECT(kly_target(ecs, child, KLY_ID(ChildOf), 0) == parent);
    const UHealth *r = kly_get(ecs, child, UHealth);
    KLY_EXPECT(r->current == 42 && r->target == parent && r->label && strcmp(r->label, "hello") == 0);
    KLY_EXPECT(kly_get(ecs, other, UHealth)->target == child);
    KLY_EXPECT(kly_undo_redo(u));
    KLY_EXPECT(!kly_entity_alive(ecs, child));
    /* Undo the delete, then the create. */
    KLY_EXPECT(kly_undo_undo(u));
    KLY_EXPECT(kly_undo_undo(u));
    KLY_EXPECT(!kly_entity_alive(ecs, parent));
    KLY_EXPECT(kly_undo_redo(u));
    KLY_EXPECT(kly_entity_alive(ecs, parent));
    kly_undo_destroy(u);
    kly_ecs_destroy(ecs);
}

KLY_TEST(editor_undo_add_remove_component) {
    KlyEcs *ecs = mk();
    KlyUndoStack *u = kly_undo_create(ecs);
    KlyEntity e = kly_entity_new(ecs);
    UHealth v = { .current = 5, .max = 9 };
    KLY_EXPECT(kly_undo_add_component(u, e, KLY_ID(UHealth), &v));
    KLY_EXPECT(kly_undo_remove_component(u, e, KLY_ID(UHealth)));
    KLY_EXPECT(!kly_has(ecs, e, UHealth));
    KLY_EXPECT(kly_undo_undo(u));
    KLY_EXPECT(kly_has(ecs, e, UHealth) && kly_get(ecs, e, UHealth)->max == 9);
    KLY_EXPECT(kly_undo_undo(u));
    KLY_EXPECT(!kly_has(ecs, e, UHealth));
    KLY_EXPECT(!kly_undo_can_undo(u));
    KLY_EXPECT(kly_undo_redo(u) && kly_get(ecs, e, UHealth)->current == 5);
    kly_undo_destroy(u);
    kly_ecs_destroy(ecs);
}

static int g_custom;
static void c_redo(void *d) { g_custom += *(int *)d; }
static void c_undo(void *d) { g_custom -= *(int *)d; }

KLY_TEST(editor_undo_custom_commands_and_owners) {
    KlyEcs *ecs = mk();
    KlyUndoStack *u = kly_undo_create(ecs);
    g_custom = 0;
    for (int i = 0; i < 3; i++) {
        int *d = kly_alloc(sizeof(int));
        *d = 5;
        g_custom += 5;
        kly_undo_push(u, &(KlyUndoCommandDesc){ .label = "Add", .redo = c_redo, .undo = c_undo, .free = kly_free,
                                                .data = d, .owner = i == 2 ? 7u : 0u });
    }
    KLY_EXPECT(kly_undo_undo(u));
    KLY_EXPECT_EQ_INT(g_custom, 10);
    KLY_EXPECT(kly_undo_redo(u));
    /* Unloading extension 7 drops its entry (and what follows). */
    kly_undo_remove_owner(u, 7);
    KLY_EXPECT_EQ_INT(kly_undo_depth(u), 2);
    KLY_EXPECT(!kly_undo_can_redo(u));
    kly_undo_destroy(u);
    kly_ecs_destroy(ecs);
}

/* ---- tool math ---- */

KLY_TEST(editor_snap_grid_and_angles) {
    KLY_EXPECT_NEAR(kly_snap_value(1.26f, 0.25f), 1.25f, 1e-6);
    KlyVec3 p = kly_snap_grid(kly_v3(0.4f, -0.6f, 2.51f), 0.5f);
    KLY_EXPECT_NEAR(p.x, 0.5, 1e-6);
    KLY_EXPECT_NEAR(p.y, -0.5, 1e-6);
    KLY_EXPECT_NEAR(p.z, 2.5, 1e-6);
    KLY_EXPECT_NEAR(kly_snap_angle(0.30f, 15.0f), 15.0f * KLY_DEG2RAD, 1e-6);
    KLY_EXPECT_NEAR(kly_snap_unit(1.0f, 0.25f), 0.25, 1e-6);
    KLY_EXPECT_NEAR(kly_snap_unit(1.0f, 0.0f), 1.0, 1e-6);
}

KLY_TEST(editor_snap_objects) {
    KlyMat4 box = kly_mat4_trs(kly_v3(10, 0, 0), kly_quat_identity(), kly_v3(2, 2, 2));
    KlySnapHit h;
    KLY_REQUIRE(kly_snap_object(KLY_SNAP_OBJECT_VERTEX, kly_v3(11.2f, 0.9f, 1.1f), &box, 1, 1.0f, &h));
    KLY_EXPECT(kly_v3_near(h.point, kly_v3(11, 1, 1), 1e-5f));
    KLY_REQUIRE(kly_snap_object(KLY_SNAP_OBJECT_EDGE, kly_v3(11.2f, 0.2f, 1.1f), &box, 1, 1.0f, &h));
    KLY_EXPECT(kly_v3_near(h.point, kly_v3(11, 0.2f, 1), 1e-5f));
    KLY_REQUIRE(kly_snap_object(KLY_SNAP_OBJECT_FACE, kly_v3(10.2f, 1.5f, 0.3f), &box, 1, 1.0f, &h));
    KLY_EXPECT(kly_v3_near(h.point, kly_v3(10.2f, 1, 0.3f), 1e-5f));
    KLY_EXPECT(kly_v3_near(h.normal, kly_v3(0, 1, 0), 1e-5f));
    KLY_REQUIRE(kly_snap_object(KLY_SNAP_OBJECT_PIVOT, kly_v3(10.5f, 0, 0), &box, 1, 1.0f, &h));
    KLY_EXPECT(kly_v3_near(h.point, kly_v3(10, 0, 0), 1e-5f));
    KLY_EXPECT(!kly_snap_object(KLY_SNAP_OBJECT_PIVOT, kly_v3(20, 0, 0), &box, 1, 1.0f, &h));
    /* Surface alignment turns +Y onto the normal. */
    KlyQuat q = kly_snap_align_to_normal(kly_quat_identity(), kly_v3(1, 0, 0));
    KLY_EXPECT(kly_v3_near(kly_quat_rotate(q, kly_v3(0, 1, 0)), kly_v3(1, 0, 0), 1e-5f));
}

KLY_TEST(editor_gizmo_rays) {
    float t, s;
    KLY_EXPECT(kly_ray_aabb(kly_v3(0, 0, -5), kly_v3(0, 0, 1), (KlyAabb){ kly_v3(-1, -1, -1), kly_v3(1, 1, 1) }, &t));
    KLY_EXPECT_NEAR(t, 4.0, 1e-5);
    KLY_EXPECT(!kly_ray_box(kly_v3(5, 5, -5), kly_v3(0, 0, 1), kly_mat4_identity(), &t));
    KLY_EXPECT(kly_ray_axis_closest(kly_v3(3, 5, 0), kly_v3(0, -1, 0), kly_v3(0, 0, 0), kly_v3(1, 0, 0), &s));
    KLY_EXPECT_NEAR(s, 3.0, 1e-4);
    KLY_EXPECT_NEAR(kly_point_segment_distance(kly_v2(5, 3), kly_v2(0, 0), kly_v2(10, 0)), 3.0, 1e-5);
}
