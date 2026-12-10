/* Built-in shapes in a game (kly/assets.h, "built-in models"): a zone
 * whose entities reference the built-in models, in a project with no
 * asset files, gets their bodies (primitive colliders, and convex hulls
 * made from the built-in ramp, static and moving) and draws them; colliders
 * follow the entity's scale. */
#include "runtime_fixtures.h"
#include "kly/render.h"

#include <math.h>
#include <stdlib.h>

#define FLOOR_GUID 0x5a0001ull
#define CUBE_GUID 0x5a0002ull
#define RAMP_GUID 0x5a0003ull
#define HULL_GUID 0x5a0004ull
#define BALL_GUID 0x5a0005ull

/* One zone: a floor box, a static built-in cube and ramp (its collider the
 * ramp's hull), a moving ramp hull and a ball dropped from 3 m (the ball
 * onto the cube). with_cube = false leaves the cube's mesh out. */
static void shapes_project(const char *root, bool with_cube) {
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ .name = "Shapes" });
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main", .seed = 7 });
    KlyIVec3 c = kly_iv3(0, 0, 0);
    KlyZoneKey k = 0;
    KLY_CHECK(kly_world_zone_create(w, &c, 1, "Grey Box", &k));
    kly_project_set_start_zone(p, k);
    KLY_CHECK(kly_project_save(p, root));
    kly_project_destroy(p);
    char cube_mesh[96] = "";
    if (with_cube) snprintf(cube_mesh, sizeof cube_mesh, "    KlyStaticMesh asset=%llu mesh=0\n", (unsigned long long)KLY_BUILTIN_MODEL_CUBE);
    char text[4096];
    snprintf(text, sizeof text,
             "zone \"x+0000.y+0000.z+0000\" world=\"Main\"\n"
             "entity %llu {\n"
             "    KlyTransform { pos 64.0 -0.5 64.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
             "    KlyRigidBody motion=0 friction=0.5 gravity_factor=1.0 allow_sleeping=#true\n"
             "    KlyCollider type=1 { half_extents 64.0 0.5 64.0 }\n"
             "}\n"
             "entity %llu {\n"
             "    KlyTransform { pos 64.0 0.5 60.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
             "%s"
             "    KlyRigidBody motion=0 friction=0.2 gravity_factor=1.0 allow_sleeping=#true\n"
             "    KlyCollider type=1 { half_extents 0.5 0.5 0.5 }\n"
             "}\n"
             "entity %llu {\n"
             "    KlyTransform { pos 58.0 0.5 64.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
             "    KlyStaticMesh asset=%llu mesh=0\n"
             "    KlyRigidBody motion=0 friction=0.2 gravity_factor=1.0 allow_sleeping=#true\n"
             "    KlyCollider type=4 asset=%llu\n"
             "}\n"
             "entity %llu {\n"
             "    KlyTransform { pos 70.0 3.0 64.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
             "    KlyStaticMesh asset=%llu mesh=0\n"
             "    KlyRigidBody motion=2 friction=0.8 linear_damping=0.05 angular_damping=0.05 gravity_factor=1.0 allow_sleeping=#true\n"
             "    KlyCollider type=4 asset=%llu\n"
             "}\n"
             "entity %llu {\n"
             "    KlyTransform { pos 64.0 3.0 60.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
             "    KlyStaticMesh asset=%llu mesh=0\n"
             "    KlyRigidBody motion=2 friction=0.8 linear_damping=0.05 angular_damping=0.5 gravity_factor=1.0 allow_sleeping=#true\n"
             "    KlyCollider type=0 radius=0.5\n"
             "}\n",
             (unsigned long long)FLOOR_GUID, (unsigned long long)CUBE_GUID, cube_mesh, (unsigned long long)RAMP_GUID,
             (unsigned long long)KLY_BUILTIN_MODEL_RAMP, (unsigned long long)KLY_BUILTIN_MODEL_RAMP,
             (unsigned long long)HULL_GUID, (unsigned long long)KLY_BUILTIN_MODEL_RAMP,
             (unsigned long long)KLY_BUILTIN_MODEL_RAMP, (unsigned long long)BALL_GUID,
             (unsigned long long)KLY_BUILTIN_MODEL_SPHERE);
    rf_write(root, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone", text);
}

static bool has_body(KlyEcs *ecs, uint64_t guid) {
    KlyEntity e = kly_entity_by_guid(ecs, guid);
    const KlyPhysicsHandle *h = e ? kly_get(ecs, e, KlyPhysicsHandle) : NULL;
    return h && h->body != 0;
}

static float height_of(KlyEcs *ecs, uint64_t guid) {
    KlyEntity e = kly_entity_by_guid(ecs, guid);
    const KlyTransform *t = e ? kly_get(ecs, e, KlyTransform) : NULL;
    return t ? t->pos.y : -1000.0f;
}

KLY_TEST(runtime_builtin_shapes_get_bodies_without_asset_files) {
    char root[512];
    shapes_project(rf_dir("shapes_bodies", root, sizeof root), true);
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .assets = true, .cook_assets = true });
    KLY_REQUIRE(rt != NULL);
    KlyAssetDb *db = kly_runtime_assets(rt);
    KLY_REQUIRE(db != NULL);
    KLY_EXPECT_EQ_INT(kly_assets_count(db), 0); /* no asset files */
    KLY_REQUIRE(kly_runtime_new_game(rt));
    KLY_EXPECT(kly_runtime_settle(rt, 4));
    kly_runtime_run_ticks(rt, 240);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KLY_EXPECT(has_body(ecs, CUBE_GUID));
    KLY_EXPECT(has_body(ecs, RAMP_GUID)); /* a hull of the built-in ramp, static */
    KLY_EXPECT(has_body(ecs, HULL_GUID)); /* and moving */
    KLY_EXPECT(has_body(ecs, BALL_GUID));
    /* the moving ramp rests on the floor (its centre 0.5 m up), the ball on the cube */
    float hull_y = height_of(ecs, HULL_GUID), ball_y = height_of(ecs, BALL_GUID);
    fprintf(stderr, "    ramp at %.3f, ball at %.3f\n", hull_y, ball_y);
    KLY_EXPECT_NEAR(hull_y, 0.5, 0.1);
    KLY_EXPECT_NEAR(ball_y, 1.5, 0.1);
    kly_runtime_destroy(rt);
}

static void look_camera(KlyRuntime *rt, KlyVec3 eye, KlyVec3 at) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyWorld *w = kly_runtime_world(rt, "Main");
    KlyEntity e = kly_entity_new(ecs);
    kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), kly_world_zone_entity(w, kly_world_zone_at_cell(w, kly_iv3(0, 0, 0)))));
    kly_add_id(ecs, e, kly_pair(KLY_ID(InWorld), kly_world_entity(w)));
    kly_set(ecs, e, KlyTransform, { eye, kly_quat_look_rotation(kly_v3_norm(kly_v3_sub(at, eye)), kly_v3(0, 1, 0)), { 1, 1, 1 } });
    kly_entity_set_name(ecs, e, "test_cam");
    kly_set(ecs, e, KlyCamera, { 60.0f, 0.05f, 500.0f });
    kly_runtime_view_follow_camera(rt, 0, "test_cam");
}

/* The view of the cube from 3 m (NULL without a GPU). */
static uint8_t *render_cube(const char *name, bool with_cube, uint32_t w, uint32_t h) {
    char root[512];
    shapes_project(rf_dir(name, root, sizeof root), with_cube);
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .renderer = true, .assets = true, .cook_assets = true });
    if (!rt) return NULL;
    uint8_t *px = NULL;
    if (kly_runtime_renderer(rt)) {
        kly_setting_set_bool(kly_runtime_settings(rt), "render.post.auto_exposure", false);
        if (kly_runtime_new_game(rt) && kly_runtime_settle(rt, 4)) {
            look_camera(rt, kly_v3(64.0f, 1.5f, 63.0f), kly_v3(64.0f, 0.5f, 60.0f));
            kly_runtime_run_ticks(rt, 5);
            px = kly_alloc((size_t)w * h * 4);
            KlyRenderer *r = kly_runtime_renderer(rt);
            for (int i = 0; i < 8; i++) {
                kly_runtime_wait_resident(rt);
                kly_runtime_render_offscreen(rt, w, h, px);
                kly_renderer_wait_textures(r);
            }
            KLY_EXPECT(kly_runtime_render_offscreen(rt, w, h, px));
        }
    }
    kly_runtime_destroy(rt);
    return px;
}

KLY_TEST(runtime_builtin_cube_is_drawn) {
    enum { W = 96, H = 64 };
    uint8_t *with = render_cube("shapes_render", true, W, H);
    if (!with) {
        fprintf(stderr, "    note: no Vulkan device, built-in shape render skipped\n");
        return;
    }
    uint8_t *without = render_cube("shapes_render_none", false, W, H);
    KLY_REQUIRE(without != NULL);
    /* the middle third of the frame: the cube, or the floor and sky behind it */
    uint32_t differ = 0, n = 0, grey = 0;
    for (uint32_t y = H / 3; y < 2 * H / 3; y++)
        for (uint32_t x = W / 3; x < 2 * W / 3; x++, n++) {
            const uint8_t *a = &with[(y * W + x) * 4], *b = &without[(y * W + x) * 4];
            int d = abs(a[0] - b[0]) + abs(a[1] - b[1]) + abs(a[2] - b[2]);
            differ += d > 24;
            grey += abs(a[0] - a[2]) < 40 && a[1] > 20;
        }
    fprintf(stderr, "    %u of %u pixels differ with the cube, %u greyish\n", differ, n, grey);
    KLY_EXPECT(differ > n / 4);
    KLY_EXPECT(grey > n / 4);
    kly_free(with);
    kly_free(without);
}

/* ---- colliders follow the entity's scale ---- */

#define SLAB_GUID 0x5a0101ull
#define CORNER_GUID 0x5a0102ull
#define BIG_BALL_GUID 0x5a0103ull
#define BIG_RAMP_GUID 0x5a0104ull

/* One zone: a floor box; a built-in cube scaled 4 x 1 x 4 (its collider
 * the cube's own 0.5 m box) with a small ball (never sleeping) dropped
 * near its corner; a ball scaled 2x (collider radius 0.5); and a moving
 * built-in ramp hull scaled 2x. */
static void scaled_project(const char *root) {
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ .name = "Scaled" });
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main", .seed = 7 });
    KlyIVec3 c = kly_iv3(0, 0, 0);
    KlyZoneKey k = 0;
    KLY_CHECK(kly_world_zone_create(w, &c, 1, "Scaled", &k));
    kly_project_set_start_zone(p, k);
    KLY_CHECK(kly_project_save(p, root));
    kly_project_destroy(p);
    char text[4096];
    snprintf(text, sizeof text,
             "zone \"x+0000.y+0000.z+0000\" world=\"Main\"\n"
             "entity %llu {\n"
             "    KlyTransform { pos 64.0 -0.5 64.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
             "    KlyRigidBody motion=0 friction=0.5 gravity_factor=1.0 allow_sleeping=#true\n"
             "    KlyCollider type=1 { half_extents 64.0 0.5 64.0 }\n"
             "}\n"
             "entity %llu {\n"
             "    KlyTransform { pos 64.0 0.5 64.0; rot 0.0 0.0 0.0 1.0; scale 4.0 1.0 4.0 }\n"
             "    KlyStaticMesh asset=%llu mesh=0\n"
             "    KlyRigidBody motion=0 friction=0.5 gravity_factor=1.0 allow_sleeping=#true\n"
             "    KlyCollider type=1 { half_extents 0.5 0.5 0.5 }\n"
             "}\n"
             "entity %llu {\n"
             "    KlyTransform { pos 65.6 3.0 65.6; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
             "    KlyRigidBody motion=2 friction=0.8 angular_damping=0.5 gravity_factor=1.0 allow_sleeping=#false\n"
             "    KlyCollider type=0 radius=0.25\n"
             "}\n"
             "entity %llu {\n"
             "    KlyTransform { pos 56.0 3.0 56.0; rot 0.0 0.0 0.0 1.0; scale 2.0 2.0 2.0 }\n"
             "    KlyStaticMesh asset=%llu mesh=0\n"
             "    KlyRigidBody motion=2 friction=0.8 angular_damping=0.5 gravity_factor=1.0 allow_sleeping=#true\n"
             "    KlyCollider type=0 radius=0.5\n"
             "}\n"
             "entity %llu {\n"
             "    KlyTransform { pos 72.0 3.0 56.0; rot 0.0 0.0 0.0 1.0; scale 2.0 2.0 2.0 }\n"
             "    KlyStaticMesh asset=%llu mesh=0\n"
             "    KlyRigidBody motion=2 friction=0.8 linear_damping=0.05 angular_damping=0.05 gravity_factor=1.0 allow_sleeping=#true\n"
             "    KlyCollider type=4 asset=%llu\n"
             "}\n",
             (unsigned long long)FLOOR_GUID, (unsigned long long)SLAB_GUID, (unsigned long long)KLY_BUILTIN_MODEL_CUBE,
             (unsigned long long)CORNER_GUID, (unsigned long long)BIG_BALL_GUID,
             (unsigned long long)KLY_BUILTIN_MODEL_SPHERE, (unsigned long long)BIG_RAMP_GUID,
             (unsigned long long)KLY_BUILTIN_MODEL_RAMP, (unsigned long long)KLY_BUILTIN_MODEL_RAMP);
    rf_write(root, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone", text);
}

static KlyRuntime *scaled_runtime(const char *name) {
    char root[512];
    scaled_project(rf_dir(name, root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .assets = true, .cook_assets = true });
    if (!rt) return NULL;
    KLY_EXPECT(kly_runtime_new_game(rt));
    KLY_EXPECT(kly_runtime_settle(rt, 4));
    kly_runtime_run_ticks(rt, 240);
    return rt;
}

/* The body's shape bounds (relative to its position). */
static KlyAabb body_bounds(KlyRuntime *rt, uint64_t guid) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity e = kly_entity_by_guid(ecs, guid);
    const KlyPhysicsHandle *h = e ? kly_get(ecs, e, KlyPhysicsHandle) : NULL;
    KlyPhysicsWorld *pw = kly_runtime_physics_world(rt, kly_runtime_world(rt, "Main"));
    const KlyShape *s = h && h->body && pw ? kly_physics_body_shape(pw, h->body) : NULL;
    return s ? kly_physics_shape_bounds(s) : (KlyAabb){ { 0, 0, 0 }, { 0, 0, 0 } };
}

KLY_TEST(runtime_scaled_cube_holds_a_ball_at_its_corner) {
    KlyRuntime *rt = scaled_runtime("scaled_slab");
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KLY_EXPECT(has_body(ecs, SLAB_GUID));
    KlyAabb b = body_bounds(rt, SLAB_GUID);
    fprintf(stderr, "    slab %.3f..%.3f x %.3f..%.3f, ball at %.3f\n", b.min.x, b.max.x, b.min.y, b.max.y,
            height_of(ecs, CORNER_GUID));
    KLY_EXPECT_NEAR(b.max.x, 2.0, 0.01); /* 0.5 x 4 */
    KLY_EXPECT_NEAR(b.max.y, 0.5, 0.01);
    KLY_EXPECT_NEAR(b.max.z, 2.0, 0.01);
    /* 1.6 m from the centre along X and Z: on the slab's top (1 m) */
    KLY_EXPECT_NEAR(height_of(ecs, CORNER_GUID), 1.25, 0.05);
    kly_runtime_destroy(rt);
}

KLY_TEST(runtime_scaled_sphere_collider_grows_with_the_entity) {
    KlyRuntime *rt = scaled_runtime("scaled_ball");
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KLY_EXPECT(has_body(ecs, BIG_BALL_GUID));
    KlyAabb b = body_bounds(rt, BIG_BALL_GUID);
    fprintf(stderr, "    ball radius %.3f, at %.3f\n", b.max.x, height_of(ecs, BIG_BALL_GUID));
    KLY_EXPECT_NEAR(b.max.x, 1.0, 0.01);
    KLY_EXPECT_NEAR(height_of(ecs, BIG_BALL_GUID), 1.0, 0.05); /* resting on the floor */
    kly_runtime_destroy(rt);
}

KLY_TEST(runtime_scaled_ramp_hull_rests_at_its_scaled_size) {
    KlyRuntime *rt = scaled_runtime("scaled_ramp");
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KLY_EXPECT(has_body(ecs, BIG_RAMP_GUID));
    KlyAabb b = body_bounds(rt, BIG_RAMP_GUID);
    fprintf(stderr, "    ramp %.3f..%.3f x %.3f..%.3f, at %.3f\n", b.min.x, b.max.x, b.min.y, b.max.y,
            height_of(ecs, BIG_RAMP_GUID));
    KLY_EXPECT_NEAR(b.max.x - b.min.x, 2.0, 0.02);
    KLY_EXPECT_NEAR(b.max.y - b.min.y, 2.0, 0.02);
    KLY_EXPECT_NEAR(height_of(ecs, BIG_RAMP_GUID), 1.0, 0.1); /* its centre, 2 m tall */
    kly_runtime_destroy(rt);
}

KLY_TEST(runtime_scale_change_makes_the_body_again) {
    KlyRuntime *rt = scaled_runtime("scaled_change");
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity slab = kly_entity_by_guid(ecs, SLAB_GUID);
    KLY_REQUIRE(slab);
    KLY_REQUIRE(kly_get(ecs, slab, KlyPhysicsHandle) != NULL);
    uint64_t made = kly_get(ecs, slab, KlyPhysicsHandle)->made_from;
    KLY_EXPECT_NEAR(height_of(ecs, CORNER_GUID), 1.25, 0.05);
    /* shrunk to 2 x 1 x 2: the ball's corner (1.6 m out) is off it now */
    kly_get_mut(ecs, slab, KlyTransform)->scale = kly_v3(2, 1, 2);
    kly_runtime_run_ticks(rt, 180);
    KLY_EXPECT(has_body(ecs, SLAB_GUID));
    KLY_REQUIRE(kly_get(ecs, slab, KlyPhysicsHandle) != NULL);
    KLY_EXPECT(kly_get(ecs, slab, KlyPhysicsHandle)->made_from != made);
    KlyAabb b = body_bounds(rt, SLAB_GUID);
    fprintf(stderr, "    slab now %.3f wide, ball at %.3f\n", b.max.x, height_of(ecs, CORNER_GUID));
    KLY_EXPECT_NEAR(b.max.x, 1.0, 0.01);
    KLY_EXPECT_NEAR(height_of(ecs, CORNER_GUID), 0.25, 0.05); /* fell to the floor */
    /* a negative or zero scale counts as its size (no mirroring), at least a tiny one */
    kly_get_mut(ecs, slab, KlyTransform)->scale = kly_v3(-2, 1, 2);
    kly_runtime_run_ticks(rt, 2);
    KLY_EXPECT_NEAR(body_bounds(rt, SLAB_GUID).max.x, 1.0, 0.01);
    kly_get_mut(ecs, slab, KlyTransform)->scale = kly_v3(2, 0, 2);
    kly_runtime_run_ticks(rt, 2);
    KLY_EXPECT(has_body(ecs, SLAB_GUID));
    KLY_EXPECT(body_bounds(rt, SLAB_GUID).max.y < 0.01f);
    kly_runtime_destroy(rt);
}
