#include "kly_test.h"
#include "kly/job.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/physics.h"
#include "kly/thread.h"

#include <stdlib.h>

/* ---- helpers ---- */

static KlyQuat qid(void) { return kly_quat_identity(); }

static KlyBodyId add_ground(KlyPhysicsWorld *w, KlyPhysics *p) {
    KlyShape *s = kly_physics_shape_box(p, kly_v3(50, 1, 50));
    KlyBodyDesc d = kly_physics_body_desc(s, KLY_MOTION_STATIC);
    d.position = kly_v3(0, -1, 0);
    d.user_data = 1;
    KlyBodyId id = kly_physics_body_create(w, &d);
    kly_physics_shape_release(s);
    return id;
}

static KlyBodyId add_box(KlyPhysicsWorld *w, KlyPhysics *p, KlyVec3 pos, uint64_t user) {
    KlyShape *s = kly_physics_shape_box(p, kly_v3(0.5f, 0.5f, 0.5f));
    KlyBodyDesc d = kly_physics_body_desc(s, KLY_MOTION_DYNAMIC);
    d.position = pos;
    d.user_data = user;
    KlyBodyId id = kly_physics_body_create(w, &d);
    kly_physics_shape_release(s);
    return id;
}

static bool vec_bits_eq(KlyVec3 a, KlyVec3 b) { return memcmp(&a, &b, sizeof a) == 0; }

/* A deterministic scene: towers of boxes plus spheres dropped on them. The
 * descriptors are passed to the batch call in a scrambled order to check
 * that creation order depends only on sort keys. */
static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

/* out (optional, towers * (height + 1) + 1 entries): ground, then every body
 * in sort-key order. */
static void build_stack_scene_ids(KlyPhysics *p, KlyPhysicsWorld *w, int towers, int height, KlyBodyId *out) {
    KlyBodyId ground = add_ground(w, p);
    KlyShape *box = kly_physics_shape_box(p, kly_v3(0.5f, 0.5f, 0.5f));
    KlyShape *ball = kly_physics_shape_sphere(p, 0.4f);
    int n = towers * height + towers;
    KlyBodyDesc *descs = kly_alloc(sizeof(KlyBodyDesc) * (size_t)n);
    KlyBodyId *ids = kly_alloc(sizeof(KlyBodyId) * (size_t)n);
    int k = 0;
    for (int t = 0; t < towers; ++t) {
        float x = (float)(t % 8) * 3.0f - 10.0f, z = (float)(t / 8) * 3.0f - 10.0f;
        for (int i = 0; i < height; ++i) {
            KlyBodyDesc d = kly_physics_body_desc(box, KLY_MOTION_DYNAMIC);
            /* Slight, exactly representable offsets so towers topple. */
            d.position = kly_v3(x + (float)(i % 3) * 0.0625f, 0.5f + (float)i * 1.0f, z);
            d.sort_key = (uint64_t)(t * 1000 + i);
            d.user_data = d.sort_key + 100;
            descs[k++] = d;
        }
        KlyBodyDesc d = kly_physics_body_desc(ball, KLY_MOTION_DYNAMIC);
        d.position = kly_v3(x + 0.25f, (float)height + 3.0f, z);
        d.linear_velocity = kly_v3(0.5f, -2.0f, 0.25f);
        d.sort_key = (uint64_t)(t * 1000 + 999);
        d.user_data = d.sort_key + 100;
        d.restitution = 0.25f;
        descs[k++] = d;
    }
    /* Scramble (fixed permutation). */
    for (int i = n - 1; i > 0; --i) {
        int j = (int)((uint32_t)(i * 2654435761u) % (uint32_t)(i + 1));
        KlyBodyDesc t = descs[i];
        descs[i] = descs[j];
        descs[j] = t;
    }
    KLY_EXPECT_EQ_INT(kly_physics_body_create_batch(w, descs, (uint32_t)n, ids), n);
    if (out) {
        /* (sort_key << 32 | id) sorts by key. */
        uint64_t *keyed = kly_alloc(sizeof(uint64_t) * (size_t)n);
        for (int i = 0; i < n; ++i) keyed[i] = (descs[i].sort_key << 32) | ids[i];
        qsort(keyed, (size_t)n, sizeof *keyed, cmp_u64);
        out[0] = ground;
        for (int i = 0; i < n; ++i) out[i + 1] = (KlyBodyId)(uint32_t)keyed[i];
        kly_free(keyed);
    }
    kly_free(descs);
    kly_free(ids);
    kly_physics_shape_release(box);
    kly_physics_shape_release(ball);
}

static void build_stack_scene(KlyPhysics *p, KlyPhysicsWorld *w, int towers, int height) {
    build_stack_scene_ids(p, w, towers, height, NULL);
}

static uint64_t f32_bits(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

/* Field by field: struct padding is not part of the value. */
static uint64_t events_hash(const KlyContactEvent *ev, uint32_t n) {
    uint64_t h = n;
    for (uint32_t i = 0; i < n; ++i) {
        const KlyContactEvent *e = &ev[i];
        uint64_t v[] = { (uint64_t)e->type, e->body_a, e->body_b, e->user_a, e->user_b, e->sub_a, e->sub_b,
                         f32_bits(e->point.x), f32_bits(e->point.y), f32_bits(e->point.z), f32_bits(e->normal.x),
                         f32_bits(e->normal.y), f32_bits(e->normal.z), f32_bits(e->penetration), e->sensor };
        for (size_t k = 0; k < KLY_ARRAY_COUNT(v); ++k) h = kly_hash_combine(h, v[k]);
    }
    return h;
}

/* Runs the stack scene and returns a hash of every step's state. */
static uint64_t run_stack_scene(uint32_t workers, int steps, int towers, int height) {
    KlyJobSystem *js = workers ? kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = workers }) : NULL;
    KlyPhysics *p = kly_physics_create(&(KlyPhysicsDesc){ .jobs = js });
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    build_stack_scene(p, w, towers, height);
    uint64_t h = 0;
    for (int i = 0; i < steps; ++i) {
        kly_physics_world_step(w);
        h = kly_hash_combine(h, kly_physics_world_state_hash(w));
        uint32_t nev;
        const KlyContactEvent *ev = kly_physics_world_contacts(w, &nev);
        h = kly_hash_combine(h, events_hash(ev, nev));
    }
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
    if (js) kly_jobs_destroy(js);
    return h;
}

/* ---- context and worlds ---- */

KLY_TEST(physics_create_destroy_no_leaks) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *a = kly_physics_world_create(p, NULL);
    KlyPhysicsWorld *b = kly_physics_world_create(p, &(KlyPhysicsWorldDesc){ .max_bodies = 128 });
    KLY_EXPECT(kly_physics_world_context(a) == p);
    KLY_EXPECT_NEAR(kly_physics_world_fixed_dt(a), 1.0 / 60.0, 1e-9);
    KLY_EXPECT_NEAR(kly_physics_world_gravity(a).y, -9.81, 1e-6);
    add_box(a, p, kly_v3(0, 0, 0), 7);
    kly_physics_world_step(a);
    kly_physics_world_destroy(a);  /* with a body still in it */
    kly_physics_world_destroy(b);
    kly_physics_destroy(p);
}

KLY_TEST(physics_gravity_free_fall) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, &(KlyPhysicsWorldDesc){
        .has_gravity = true, .gravity = kly_v3(0, -10, 0) });
    KlyShape *s = kly_physics_shape_sphere(p, 0.5f);
    KlyBodyDesc d = kly_physics_body_desc(s, KLY_MOTION_DYNAMIC);
    d.linear_damping = 0;
    d.position = kly_v3(0, 100, 0);
    KlyBodyId b = kly_physics_body_create(w, &d);
    for (int i = 0; i < 60; ++i) kly_physics_world_step(w);
    KLY_EXPECT_EQ_U64(kly_physics_world_step_count(w), 60);
    /* Symplectic Euler: v = g t, y = y0 + g dt^2 n(n+1)/2. */
    KLY_EXPECT_NEAR(kly_physics_body_linear_velocity(w, b).y, -10.0, 1e-3);
    KLY_EXPECT_NEAR(kly_physics_body_position(w, b).y, 100.0 - 10.0 * (1.0 / 3600.0) * 60 * 61 / 2, 1e-3);
    kly_physics_world_set_gravity(w, kly_v3(0, 0, 0));
    KLY_EXPECT_NEAR(kly_physics_world_gravity(w).y, 0, 0);
    kly_physics_shape_release(s);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

KLY_TEST(physics_advance_runs_fixed_steps) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    KLY_EXPECT_EQ_INT(kly_physics_world_advance(w, 1.0 / 60.0), 1);
    KLY_EXPECT_EQ_INT(kly_physics_world_advance(w, 0.5 / 60.0), 0);
    KLY_EXPECT_EQ_INT(kly_physics_world_advance(w, 0.5 / 60.0), 1);
    KLY_EXPECT_EQ_INT(kly_physics_world_advance(w, 3.0 / 60.0), 3);
    KLY_EXPECT_EQ_U64(kly_physics_world_step_count(w), 5);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

/* ---- shapes ---- */

KLY_TEST(physics_shapes_all_types) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyShape *sphere = kly_physics_shape_sphere(p, 1.0f);
    KlyShape *box = kly_physics_shape_box(p, kly_v3(1, 2, 3));
    KlyShape *cap = kly_physics_shape_capsule(p, 1.0f, 0.5f);
    KlyShape *cyl = kly_physics_shape_cylinder(p, 1.0f, 0.5f);
    KlyVec3 pts[8];
    for (int i = 0; i < 8; ++i) pts[i] = kly_v3(i & 1 ? 1.0f : -1.0f, i & 2 ? 1.0f : -1.0f, i & 4 ? 1.0f : -1.0f);
    KlyShape *hull = kly_physics_shape_convex_hull(p, pts, 8);
    KlyVec3 verts[4] = { { -10, 0, -10 }, { 10, 0, -10 }, { 10, 0, 10 }, { -10, 0, 10 } };
    uint32_t idx[6] = { 0, 2, 1, 0, 3, 2 };
    KlyShape *mesh = kly_physics_shape_mesh(p, &(KlyMeshShapeDesc){ verts, 4, idx, 2 });
    float heights[16 * 16];
    for (int i = 0; i < 16 * 16; ++i) heights[i] = (float)(i % 16) * 0.125f;
    KlyShape *hf = kly_physics_shape_heightfield(p, &(KlyHeightfieldDesc){
        heights, 16, kly_v3(-8, 0, -8), kly_v3(1, 1, 1) });
    KlyCompoundChild kids[2] = { { sphere, kly_v3(0, 1, 0), qid() }, { box, kly_v3(0, -2, 0), qid() } };
    KlyShape *comp = kly_physics_shape_compound(p, kids, 2);

    KLY_REQUIRE(sphere && box && cap && cyl && hull && mesh && hf && comp);
    KLY_EXPECT_EQ_INT(kly_physics_shape_type(sphere), KLY_SHAPE_SPHERE);
    KLY_EXPECT_EQ_INT(kly_physics_shape_type(box), KLY_SHAPE_BOX);
    KLY_EXPECT_EQ_INT(kly_physics_shape_type(cap), KLY_SHAPE_CAPSULE);
    KLY_EXPECT_EQ_INT(kly_physics_shape_type(cyl), KLY_SHAPE_CYLINDER);
    KLY_EXPECT_EQ_INT(kly_physics_shape_type(hull), KLY_SHAPE_CONVEX_HULL);
    KLY_EXPECT_EQ_INT(kly_physics_shape_type(mesh), KLY_SHAPE_MESH);
    KLY_EXPECT_EQ_INT(kly_physics_shape_type(hf), KLY_SHAPE_HEIGHTFIELD);
    KLY_EXPECT_EQ_INT(kly_physics_shape_type(comp), KLY_SHAPE_COMPOUND);
    KLY_EXPECT_NEAR(kly_physics_shape_volume(box), 48.0, 1e-3);
    KLY_EXPECT_NEAR(kly_physics_shape_volume(hull), 8.0, 0.05);
    KlyAabb bb = kly_physics_shape_bounds(cap);
    KLY_EXPECT_NEAR(bb.max.y, 1.5, 1e-4);
    KLY_EXPECT_NEAR(bb.min.x, -0.5, 1e-4);
    KlyAabb cb = kly_physics_shape_bounds(comp);
    KLY_EXPECT_NEAR(cb.min.y, -4.0, 1e-4);
    KLY_EXPECT_NEAR(cb.max.y, 2.0, 1e-4);

    /* Invalid input is rejected, not crashed on. */
    kly_log_set_level(KLY_LOG_ERROR + 1);
    KLY_EXPECT(kly_physics_shape_sphere(p, 0) == NULL);
    KLY_EXPECT(kly_physics_shape_box(p, kly_v3(1, -1, 1)) == NULL);
    KLY_EXPECT(kly_physics_shape_convex_hull(p, pts, 3) == NULL);
    uint32_t bad[3] = { 0, 1, 9 };
    KLY_EXPECT(kly_physics_shape_mesh(p, &(KlyMeshShapeDesc){ verts, 4, bad, 1 }) == NULL);
    KLY_EXPECT(kly_physics_shape_heightfield(p, &(KlyHeightfieldDesc){ heights, 3, { 0 }, { 1, 1, 1 } }) == NULL);
    kly_log_set_level(KLY_LOG_WARN);
    /* Any count from 4 works (terrain tiles use 2^n + 1). */
    KlyShape *odd = kly_physics_shape_heightfield(p, &(KlyHeightfieldDesc){ heights, 15, { 0 }, { 1, 1, 1 } });
    KLY_EXPECT(odd != NULL);
    kly_physics_shape_release(odd);

    KlyShape *all[] = { sphere, box, cap, cyl, hull, mesh, hf, comp };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(all); ++i) kly_physics_shape_release(all[i]);
    kly_physics_destroy(p);
}

KLY_TEST(physics_shape_cache_shares_identical_shapes) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyShape *a = kly_physics_shape_box(p, kly_v3(1, 1, 1));
    KlyShape *b = kly_physics_shape_box(p, kly_v3(1, 1, 1));
    KlyShape *c = kly_physics_shape_box(p, kly_v3(1, 1, 2));
    KlyShape *s = kly_physics_shape_sphere(p, 1.0f);
    KLY_EXPECT(a == b);
    KLY_EXPECT(a != c);
    KLY_EXPECT((void *)s != (void *)a);
    KLY_EXPECT(kly_physics_shape_hash(a) == kly_physics_shape_hash(b));
    KLY_EXPECT(kly_physics_shape_hash(a) != kly_physics_shape_hash(c));
    KLY_EXPECT_EQ_INT(kly_physics_shape_cache_count(p), 3);

    /* Meshes are hashed by content, not by pointer. */
    KlyVec3 v1[3] = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 0, 1 } }, v2[3];
    memcpy(v2, v1, sizeof v1);
    uint32_t idx[3] = { 0, 2, 1 };
    KlyShape *m1 = kly_physics_shape_mesh(p, &(KlyMeshShapeDesc){ v1, 3, idx, 1 });
    KlyShape *m2 = kly_physics_shape_mesh(p, &(KlyMeshShapeDesc){ v2, 3, idx, 1 });
    KLY_EXPECT(m1 && m1 == m2);
    /* Compounds of the same children share too. */
    KlyCompoundChild kids[1] = { { a, kly_v3(0, 1, 0), qid() } };
    KlyShape *k1 = kly_physics_shape_compound(p, kids, 1);
    KlyShape *k2 = kly_physics_shape_compound(p, kids, 1);
    KLY_EXPECT(k1 && k1 == k2);

    /* Bodies built from the same desc share one shape. */
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    KlyBodyId b1 = add_box(w, p, kly_v3(0, 0, 0), 1);
    KlyBodyId b2 = add_box(w, p, kly_v3(5, 0, 0), 2);
    KLY_EXPECT(kly_physics_body_shape(w, b1) == kly_physics_body_shape(w, b2));

    KlyShape *rel[] = { a, b, c, s, m1, m2, k1, k2 };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(rel); ++i) kly_physics_shape_release(rel[i]);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

/* ---- bodies ---- */

KLY_TEST(physics_body_properties_roundtrip) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, &(KlyPhysicsWorldDesc){ .has_gravity = true });
    KlyShape *s = kly_physics_shape_box(p, kly_v3(1, 1, 1));
    KlyBodyDesc d = kly_physics_body_desc(s, KLY_MOTION_DYNAMIC);
    d.position = kly_v3(1, 2, 3);
    d.mass = 12.5f;
    d.friction = 0.7f;
    d.restitution = 0.3f;
    d.user_data = 0xabcdef;
    d.linear_velocity = kly_v3(1, 0, 0);
    KlyBodyId b = kly_physics_body_create(w, &d);
    KLY_REQUIRE(b != KLY_BODY_NONE);
    KLY_EXPECT(kly_physics_body_valid(w, b));
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(w), 1);
    KLY_EXPECT(vec_bits_eq(kly_physics_body_position(w, b), kly_v3(1, 2, 3)));
    KLY_EXPECT_NEAR(kly_physics_body_mass(w, b), 12.5, 1e-4);
    KLY_EXPECT_NEAR(kly_physics_body_friction(w, b), 0.7, 1e-6);
    KLY_EXPECT_NEAR(kly_physics_body_restitution(w, b), 0.3, 1e-6);
    KLY_EXPECT_EQ_U64(kly_physics_body_user_data(w, b), 0xabcdef);
    KLY_EXPECT_EQ_INT(kly_physics_body_motion(w, b), KLY_MOTION_DYNAMIC);
    KLY_EXPECT_EQ_INT(kly_physics_body_layer(w, b), KLY_LAYER_DYNAMIC);
    KLY_EXPECT(kly_physics_body_active(w, b));
    KLY_EXPECT_NEAR(kly_physics_body_linear_velocity(w, b).x, 1, 1e-6);

    kly_physics_body_set_friction(w, b, 0.1f);
    kly_physics_body_set_restitution(w, b, 0.9f);
    kly_physics_body_set_user_data(w, b, 42);
    kly_physics_body_set_angular_velocity(w, b, kly_v3(0, 2, 0));
    kly_physics_body_set_layer(w, b, KLY_LAYER_USER + 1);
    KLY_EXPECT_NEAR(kly_physics_body_friction(w, b), 0.1, 1e-6);
    KLY_EXPECT_NEAR(kly_physics_body_restitution(w, b), 0.9, 1e-6);
    KLY_EXPECT_EQ_U64(kly_physics_body_user_data(w, b), 42);
    KLY_EXPECT_NEAR(kly_physics_body_angular_velocity(w, b).y, 2, 1e-6);
    KLY_EXPECT_EQ_INT(kly_physics_body_layer(w, b), KLY_LAYER_USER + 1);

    kly_physics_body_set_motion(w, b, KLY_MOTION_KINEMATIC);
    KLY_EXPECT_EQ_INT(kly_physics_body_motion(w, b), KLY_MOTION_KINEMATIC);
    kly_physics_body_set_transform(w, b, kly_v3(5, 5, 5), kly_quat_identity());
    KLY_EXPECT(vec_bits_eq(kly_physics_body_position(w, b), kly_v3(5, 5, 5)));

    /* Sleep/wake. */
    kly_physics_body_set_motion(w, b, KLY_MOTION_DYNAMIC);
    kly_physics_body_sleep(w, b);
    KLY_EXPECT(!kly_physics_body_active(w, b));
    kly_physics_body_wake(w, b);
    KLY_EXPECT(kly_physics_body_active(w, b));

    /* Static bodies report zero mass and stay inactive. */
    KlyBodyDesc sd = kly_physics_body_desc(s, KLY_MOTION_STATIC);
    KlyBodyId st = kly_physics_body_create(w, &sd);
    KLY_EXPECT_NEAR(kly_physics_body_mass(w, st), 0, 0);
    KLY_EXPECT(!kly_physics_body_active(w, st));
    KLY_EXPECT_EQ_INT(kly_physics_body_layer(w, st), KLY_LAYER_STATIC);

    kly_physics_body_destroy(w, b);
    KLY_EXPECT(!kly_physics_body_valid(w, b));
    KLY_EXPECT(!kly_physics_body_valid(w, KLY_BODY_NONE));
    kly_physics_body_destroy(w, b); /* double destroy is a no-op */
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(w), 1);
    kly_physics_shape_release(s);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

KLY_TEST(physics_forces_and_impulses) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, &(KlyPhysicsWorldDesc){ .has_gravity = true });
    KlyShape *s = kly_physics_shape_sphere(p, 0.5f);
    KlyBodyDesc d = kly_physics_body_desc(s, KLY_MOTION_DYNAMIC);
    d.mass = 2.0f;
    d.linear_damping = 0;
    d.angular_damping = 0;
    KlyBodyId b = kly_physics_body_create(w, &d);
    kly_physics_body_add_impulse(w, b, kly_v3(4, 0, 0)); /* dv = 2 */
    KLY_EXPECT_NEAR(kly_physics_body_linear_velocity(w, b).x, 2.0, 1e-5);
    kly_physics_body_add_force(w, b, kly_v3(0, 0, 120)); /* a = 60, one step: dv = 1 */
    kly_physics_world_step(w);
    KLY_EXPECT_NEAR(kly_physics_body_linear_velocity(w, b).z, 1.0, 1e-4);
    kly_physics_world_step(w); /* forces only last one step */
    KLY_EXPECT_NEAR(kly_physics_body_linear_velocity(w, b).z, 1.0, 1e-4);
    kly_physics_body_add_angular_impulse(w, b, kly_v3(0, 1, 0));
    KLY_EXPECT(kly_physics_body_angular_velocity(w, b).y > 0.0f);
    kly_physics_body_add_torque(w, b, kly_v3(1, 0, 0));
    kly_physics_body_add_impulse_at(w, b, kly_v3(0, 0, 1), kly_v3(0.5f, 0, 0));
    kly_physics_body_add_force_at(w, b, kly_v3(0, 0, 1), kly_v3(0.5f, 0, 0));
    kly_physics_world_step(w);
    KLY_EXPECT(kly_physics_body_angular_velocity(w, b).x > 0.0f);
    kly_physics_shape_release(s);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

KLY_TEST(physics_batch_create_sorted_by_key) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    KlyShape *s = kly_physics_shape_sphere(p, 0.5f);
    KlyBodyDesc d[5];
    uint64_t keys[5] = { 50, 10, 40, 20, 30 };
    for (int i = 0; i < 5; ++i) {
        d[i] = kly_physics_body_desc(s, KLY_MOTION_DYNAMIC);
        d[i].sort_key = keys[i];
        d[i].user_data = keys[i];
        d[i].position = kly_v3((float)i * 2, 0, 0);
        d[i].start_asleep = i == 2;
    }
    KlyBodyId ids[5];
    KLY_EXPECT_EQ_INT(kly_physics_body_create_batch(w, d, 5, ids), 5);
    /* Ids are handed out in key order, independent of input order. */
    for (int i = 0; i < 5; ++i)
        for (int j = 0; j < 5; ++j)
            if (keys[i] < keys[j]) KLY_EXPECT(ids[i] < ids[j]);
    for (int i = 0; i < 5; ++i) KLY_EXPECT_EQ_U64(kly_physics_body_user_data(w, ids[i]), keys[i]);
    KLY_EXPECT(!kly_physics_body_active(w, ids[2]));
    KLY_EXPECT(kly_physics_body_active(w, ids[0]));

    kly_physics_body_destroy_batch(w, ids, 5);
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(w), 0);
    kly_physics_shape_release(s);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

KLY_TEST(physics_world_full_is_an_error_not_a_crash) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, &(KlyPhysicsWorldDesc){ .max_bodies = 4 });
    KlyShape *s = kly_physics_shape_sphere(p, 0.5f);
    KlyBodyDesc d[6];
    for (int i = 0; i < 6; ++i) {
        d[i] = kly_physics_body_desc(s, KLY_MOTION_DYNAMIC);
        d[i].sort_key = (uint64_t)i;
    }
    KlyBodyId ids[6];
    kly_log_set_level(KLY_LOG_ERROR + 1);
    KLY_EXPECT_EQ_INT(kly_physics_body_create_batch(w, d, 6, ids), 4);
    KLY_EXPECT(ids[3] != KLY_BODY_NONE && ids[4] == KLY_BODY_NONE && ids[5] == KLY_BODY_NONE);
    KLY_EXPECT(kly_physics_body_create(w, &d[0]) == KLY_BODY_NONE);
    kly_log_set_level(KLY_LOG_WARN);
    kly_physics_shape_release(s);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

KLY_TEST(physics_box_rests_on_ground_and_sleeps) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    add_ground(w, p);
    KlyBodyId b = add_box(w, p, kly_v3(0, 3, 0), 2);
    for (int i = 0; i < 240; ++i) kly_physics_world_step(w);
    /* Jolt allows a few cm of penetration slop. */
    KLY_EXPECT_NEAR(kly_physics_body_position(w, b).y, 0.5, 0.03);
    KLY_EXPECT(!kly_physics_body_active(w, b));
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

KLY_TEST(physics_kinematic_moves_to_target) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    KlyShape *s = kly_physics_shape_box(p, kly_v3(1, 0.25f, 1));
    KlyBodyDesc d = kly_physics_body_desc(s, KLY_MOTION_KINEMATIC);
    KlyBodyId k = kly_physics_body_create(w, &d);
    KLY_EXPECT_EQ_INT(kly_physics_body_layer(w, k), KLY_LAYER_KINEMATIC);
    kly_physics_body_move_kinematic(w, k, kly_v3(1, 0, 0), qid());
    KLY_EXPECT_NEAR(kly_physics_body_linear_velocity(w, k).x, 60.0, 1e-3);
    kly_physics_world_step(w);
    KLY_EXPECT_NEAR(kly_physics_body_position(w, k).x, 1.0, 1e-5);
    kly_physics_shape_release(s);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

KLY_TEST(physics_layers_filter_collisions) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    KLY_EXPECT(!kly_physics_world_layers_collide(w, KLY_LAYER_STATIC, KLY_LAYER_STATIC));
    KLY_EXPECT(kly_physics_world_layers_collide(w, KLY_LAYER_STATIC, KLY_LAYER_DYNAMIC));
    KLY_EXPECT(!kly_physics_world_layers_collide(w, KLY_LAYER_SENSOR, KLY_LAYER_SENSOR));
    KLY_EXPECT(!kly_physics_world_layers_collide(w, KLY_LAYER_CHARACTER, KLY_LAYER_CHARACTER));
    KLY_EXPECT(kly_physics_world_layers_collide(w, KLY_LAYER_USER, KLY_LAYER_DYNAMIC));
    add_ground(w, p);
    /* A box on a user layer that ignores statics falls through the ground. */
    kly_physics_world_set_layers_collide(w, KLY_LAYER_USER, KLY_LAYER_STATIC, false);
    KLY_EXPECT(!kly_physics_world_layers_collide(w, KLY_LAYER_STATIC, KLY_LAYER_USER));
    KlyShape *s = kly_physics_shape_box(p, kly_v3(0.5f, 0.5f, 0.5f));
    KlyBodyDesc d = kly_physics_body_desc(s, KLY_MOTION_DYNAMIC);
    d.position = kly_v3(0, 2, 0);
    d.layer = KLY_LAYER_USER;
    KlyBodyId ghost = kly_physics_body_create(w, &d);
    d.layer = KLY_LAYER_AUTO;
    d.position = kly_v3(4, 2, 0);
    KlyBodyId solid = kly_physics_body_create(w, &d);
    for (int i = 0; i < 120; ++i) kly_physics_world_step(w);
    KLY_EXPECT(kly_physics_body_position(w, ghost).y < -5.0f);
    KLY_EXPECT_NEAR(kly_physics_body_position(w, solid).y, 0.5, 0.03);
    kly_physics_shape_release(s);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

/* ---- contact events ---- */

KLY_TEST(physics_contact_events_sorted_and_paired) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    KlyBodyId ground = add_ground(w, p);
    KlyBodyId boxes[3];
    for (int i = 0; i < 3; ++i) boxes[i] = add_box(w, p, kly_v3((float)i * 3.0f - 3.0f, 1.0f + (float)i, 0), 10 + (uint64_t)i);
    int begins = 0;
    bool sorted = true, ordered_pair = true, normal_ok = true;
    for (int s = 0; s < 120; ++s) {
        kly_physics_world_step(w);
        uint32_t n;
        const KlyContactEvent *ev = kly_physics_world_contacts(w, &n);
        for (uint32_t i = 0; i < n; ++i) {
            if (ev[i].body_a >= ev[i].body_b) ordered_pair = false;
            if (i > 0 && (ev[i - 1].body_a > ev[i].body_a ||
                          (ev[i - 1].body_a == ev[i].body_a && ev[i - 1].body_b > ev[i].body_b)))
                sorted = false;
            if (ev[i].type == KLY_CONTACT_BEGIN) {
                begins++;
                KLY_EXPECT(ev[i].body_a == ground);
                KLY_EXPECT_EQ_U64(ev[i].user_a, 1);
                KLY_EXPECT(ev[i].user_b >= 10 && ev[i].user_b <= 12);
                /* From the ground (a) up into the box (b). */
                if (ev[i].normal.y < 0.9f) normal_ok = false;
                KLY_EXPECT(!ev[i].sensor);
            }
        }
    }
    KLY_EXPECT(begins >= 3);
    KLY_EXPECT(sorted && ordered_pair && normal_ok);
    /* Lifting a box ends its contact on the next step. (Sleeping pairs keep
     * their contacts silently, so wake it first.) */
    kly_physics_body_wake(w, boxes[0]);
    kly_physics_world_step(w);
    kly_physics_body_set_transform(w, boxes[0], kly_v3(-3, 10, 0), qid());
    kly_physics_world_step(w);
    uint32_t n;
    const KlyContactEvent *ev = kly_physics_world_contacts(w, &n);
    int ends = 0;
    for (uint32_t i = 0; i < n; ++i)
        if (ev[i].type == KLY_CONTACT_END) {
            ends++;
            KLY_EXPECT(ev[i].body_a == ground && ev[i].body_b == boxes[0]);
            KLY_EXPECT_EQ_U64(ev[i].user_b, 10);
        }
    KLY_EXPECT(ends >= 1);
    /* Destroying an awake box ends its contact and still reports its user
     * data, although the body is gone. */
    kly_physics_body_wake(w, boxes[1]);
    kly_physics_world_step(w);
    kly_physics_body_destroy(w, boxes[1]);
    kly_physics_world_step(w);
    ev = kly_physics_world_contacts(w, &n);
    ends = 0;
    for (uint32_t i = 0; i < n; ++i)
        if (ev[i].type == KLY_CONTACT_END && ev[i].body_b == boxes[1]) {
            ends++;
            KLY_EXPECT_EQ_U64(ev[i].user_b, 11);
        }
    KLY_EXPECT(ends >= 1);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

KLY_TEST(physics_sensor_reports_overlap_without_collision) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    KlyShape *zone = kly_physics_shape_box(p, kly_v3(2, 2, 2));
    KlyBodyDesc d = kly_physics_body_desc(zone, KLY_MOTION_STATIC);
    d.sensor = true;
    d.user_data = 99;
    KlyBodyId sensor = kly_physics_body_create(w, &d);
    KLY_EXPECT_EQ_INT(kly_physics_body_layer(w, sensor), KLY_LAYER_SENSOR);
    KlyBodyId ball = add_box(w, p, kly_v3(0, 6, 0), 5);
    bool began = false, ended = false;
    for (int s = 0; s < 120; ++s) {
        kly_physics_world_step(w);
        uint32_t n;
        const KlyContactEvent *ev = kly_physics_world_contacts(w, &n);
        for (uint32_t i = 0; i < n; ++i) {
            KLY_EXPECT(ev[i].sensor);
            if (ev[i].type == KLY_CONTACT_BEGIN) began = true;
            if (ev[i].type == KLY_CONTACT_END) ended = true;
        }
    }
    KLY_EXPECT(began && ended);
    KLY_EXPECT(kly_physics_body_position(w, ball).y < -4.0f); /* fell straight through */
    kly_physics_shape_release(zone);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

KLY_TEST(physics_persisted_contacts_optional) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, &(KlyPhysicsWorldDesc){ .report_persisted_contacts = true });
    add_ground(w, p);
    KlyBodyId b = add_box(w, p, kly_v3(0, 0.5f, 0), 3);
    kly_physics_body_wake(w, b);
    int persists = 0;
    for (int s = 0; s < 10; ++s) {
        kly_physics_world_step(w);
        uint32_t n;
        const KlyContactEvent *ev = kly_physics_world_contacts(w, &n);
        for (uint32_t i = 0; i < n; ++i) persists += ev[i].type == KLY_CONTACT_PERSIST;
    }
    KLY_EXPECT(persists >= 5);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

/* ---- queries ---- */

KLY_TEST(physics_raycast_closest_and_all) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    KlyBodyId ground = add_ground(w, p);
    KlyBodyId near_box = add_box(w, p, kly_v3(0, 2, 0), 20);
    KlyBodyId far_box = add_box(w, p, kly_v3(0, 5, 0), 21);
    KlyRayHit hit;
    KLY_REQUIRE(kly_physics_raycast(w, kly_v3(0, -10, 0), kly_v3(0, 20, 0), NULL, &hit));
    /* From below, the ground is first. */
    KLY_EXPECT(hit.body == ground);
    KLY_EXPECT_NEAR(hit.fraction, 8.0 / 20.0, 1e-4);
    KLY_EXPECT_NEAR(hit.point.y, -2.0, 1e-4);
    KLY_EXPECT_NEAR(hit.normal.y, -1.0, 1e-4);

    KLY_REQUIRE(kly_physics_raycast(w, kly_v3(0, 10, 0), kly_v3(0, -20, 0), NULL, &hit));
    KLY_EXPECT(hit.body == far_box);
    KLY_EXPECT_EQ_U64(hit.user_data, 21);
    KLY_EXPECT_NEAR(hit.point.y, 5.5, 1e-4);
    KLY_EXPECT_NEAR(hit.normal.y, 1.0, 1e-4);

    KlyRayHit hits[8];
    uint32_t n = kly_physics_raycast_all(w, kly_v3(0, 10, 0), kly_v3(0, -20, 0), NULL, hits, 8);
    KLY_EXPECT_EQ_INT(n, 3);
    KLY_EXPECT(hits[0].body == far_box && hits[1].body == near_box && hits[2].body == ground);
    for (uint32_t i = 1; i < n; ++i) KLY_EXPECT(hits[i - 1].fraction <= hits[i].fraction);
    /* Cap truncates output but reports the total. */
    KLY_EXPECT_EQ_INT(kly_physics_raycast_all(w, kly_v3(0, 10, 0), kly_v3(0, -20, 0), NULL, hits, 1), 3);

    /* Filters: ignore a body; restrict layers. */
    KlyQueryFilter f = { .ignore_body = far_box };
    KLY_REQUIRE(kly_physics_raycast(w, kly_v3(0, 10, 0), kly_v3(0, -20, 0), &f, &hit));
    KLY_EXPECT(hit.body == near_box);
    f = (KlyQueryFilter){ .layer_mask = KLY_LAYER_BIT(KLY_LAYER_STATIC) };
    KLY_REQUIRE(kly_physics_raycast(w, kly_v3(0, 10, 0), kly_v3(0, -20, 0), &f, &hit));
    KLY_EXPECT(hit.body == ground);
    KLY_EXPECT(!kly_physics_raycast(w, kly_v3(30, 10, 30), kly_v3(0, 1, 0), NULL, &hit));
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

KLY_TEST(physics_raycast_ties_break_by_body_id) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    /* Two coincident boxes: same fraction, order by id. */
    KlyBodyId a = add_box(w, p, kly_v3(0, 0, 0), 1);
    KlyBodyId b = add_box(w, p, kly_v3(0, 0, 0), 2);
    KlyRayHit hits[4];
    KLY_EXPECT_EQ_INT(kly_physics_raycast_all(w, kly_v3(0, 5, 0), kly_v3(0, -10, 0), NULL, hits, 4), 2);
    KLY_EXPECT(hits[0].body == KLY_MIN(a, b) && hits[1].body == KLY_MAX(a, b));
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

KLY_TEST(physics_raycast_heightfield_and_mesh) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    float heights[8 * 8];
    for (int i = 0; i < 64; ++i) heights[i] = 2.0f;
    heights[3 * 8 + 3] = KLY_HEIGHTFIELD_HOLE;
    KlyShape *hf = kly_physics_shape_heightfield(p, &(KlyHeightfieldDesc){ heights, 8, kly_v3(0, 0, 0), kly_v3(1, 1, 1) });
    KlyBodyDesc d = kly_physics_body_desc(hf, KLY_MOTION_STATIC);
    KlyBodyId terrain = kly_physics_body_create(w, &d);
    KlyRayHit hit;
    KLY_REQUIRE(kly_physics_raycast(w, kly_v3(1.5f, 10, 1.5f), kly_v3(0, -20, 0), NULL, &hit));
    KLY_EXPECT(hit.body == terrain);
    KLY_EXPECT_NEAR(hit.point.y, 2.0, 1e-4);
    KLY_EXPECT_NEAR(hit.normal.y, 1.0, 1e-4);
    /* Cells touching the hole sample are open. */
    KLY_EXPECT(!kly_physics_raycast(w, kly_v3(3.25f, 10, 3.25f), kly_v3(0, -20, 0), NULL, &hit));

    KlyVec3 verts[3] = { { 20, 1, 20 }, { 30, 1, 20 }, { 20, 1, 30 } };
    uint32_t idx[3] = { 0, 2, 1 };
    KlyShape *mesh = kly_physics_shape_mesh(p, &(KlyMeshShapeDesc){ verts, 3, idx, 1 });
    d = kly_physics_body_desc(mesh, KLY_MOTION_STATIC);
    KlyBodyId mb = kly_physics_body_create(w, &d);
    KLY_REQUIRE(kly_physics_raycast(w, kly_v3(22, 5, 22), kly_v3(0, -10, 0), NULL, &hit));
    KLY_EXPECT(hit.body == mb);
    KLY_EXPECT_NEAR(hit.point.y, 1.0, 1e-4);
    kly_physics_shape_release(hf);
    kly_physics_shape_release(mesh);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

KLY_TEST(physics_shape_cast_and_overlap) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    KlyBodyId ground = add_ground(w, p);
    KlyBodyId b1 = add_box(w, p, kly_v3(5, 0.5f, 0), 31);
    KlyBodyId b2 = add_box(w, p, kly_v3(-5, 0.5f, 0), 32);
    KlyShape *ball = kly_physics_shape_sphere(p, 0.5f);

    KlyShapeCastHit hits[8];
    KlyQueryFilter dyn = { .layer_mask = KLY_LAYER_BIT(KLY_LAYER_DYNAMIC) };
    uint32_t n = kly_physics_shape_cast(w, ball, kly_v3(0, 0.5f, 0), qid(), kly_v3(10, 0, 0), &dyn, hits, 8);
    KLY_REQUIRE(n == 1);
    KLY_EXPECT(hits[0].body == b1);
    KLY_EXPECT_EQ_U64(hits[0].user_data, 31);
    /* Sphere surface meets the box face at x = 4.5: centre travels 4 m. */
    KLY_EXPECT_NEAR(hits[0].fraction, 0.4, 2e-3);
    KLY_EXPECT_NEAR(hits[0].normal.x, -1.0, 1e-3);
    KLY_EXPECT_NEAR(hits[0].point.x, 4.5, 2e-3);

    /* Starting inside the ground and moving into it: hit at fraction 0. */
    n = kly_physics_shape_cast(w, ball, kly_v3(20, 0.25f, 20), qid(), kly_v3(0, -1, 0), NULL, hits, 8);
    KLY_REQUIRE(n >= 1);
    KLY_EXPECT(hits[0].body == ground);
    KLY_EXPECT_NEAR(hits[0].fraction, 0.0, 1e-6);
    KLY_EXPECT(hits[0].penetration > 0.2f);

    KlyOverlapHit ov[8];
    n = kly_physics_overlap_sphere(w, kly_v3(0, 0.5f, 0), 6.0f, NULL, ov, 8);
    KLY_EXPECT_EQ_INT(n, 3);
    for (uint32_t i = 1; i < n; ++i) KLY_EXPECT(ov[i - 1].body < ov[i].body);
    n = kly_physics_overlap_sphere(w, kly_v3(0, 0.5f, 0), 6.0f, &dyn, ov, 8);
    KLY_EXPECT_EQ_INT(n, 2);
    KLY_EXPECT(ov[0].body == KLY_MIN(b1, b2) && ov[1].body == KLY_MAX(b1, b2));
    KlyShape *probe = kly_physics_shape_box(p, kly_v3(1, 1, 1));
    n = kly_physics_overlap_shape(w, probe, kly_v3(-5, 0.5f, 0), qid(), &dyn, ov, 8);
    KLY_EXPECT_EQ_INT(n, 1);
    KLY_EXPECT(ov[0].body == b2 && ov[0].user_data == 32);
    KLY_EXPECT_EQ_INT(kly_physics_overlap_sphere(w, kly_v3(0, 30, 0), 1.0f, NULL, ov, 8), 0);
    kly_physics_shape_release(probe);
    kly_physics_shape_release(ball);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

/* ---- character controller ---- */

static KlyCharacter *make_character(KlyPhysics *p, KlyPhysicsWorld *w, KlyVec3 pos, bool inner) {
    KlyShape *cap = kly_physics_shape_capsule(p, 0.5f, 0.3f);
    KlyCharacter *ch = kly_physics_character_create(w, &(KlyCharacterDesc){
        .shape = cap, .position = pos, .inner_body = inner, .user_data = 77 });
    kly_physics_shape_release(cap);
    return ch;
}

KLY_TEST(physics_character_falls_lands_and_walks) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    KlyBodyId ground = add_ground(w, p);
    KlyCharacter *ch = make_character(p, w, kly_v3(0, 3, 0), false);
    KLY_REQUIRE(ch);
    KLY_EXPECT_EQ_U64(kly_physics_character_user_data(ch), 77);
    KLY_EXPECT_EQ_INT(kly_physics_character_ground(ch), KLY_GROUND_IN_AIR);
    for (int i = 0; i < 90; ++i) kly_physics_world_step(w);
    KLY_EXPECT_EQ_INT(kly_physics_character_ground(ch), KLY_GROUND_ON_GROUND);
    KLY_EXPECT(kly_physics_character_ground_body(ch) == ground);
    KLY_EXPECT_NEAR(kly_physics_character_ground_normal(ch).y, 1.0, 1e-3);
    /* Capsule origin rests half_height + radius above the floor. */
    KLY_EXPECT_NEAR(kly_physics_character_position(ch).y, 0.8, 0.05);

    kly_physics_character_move(ch, kly_v3(2, 0, 0));
    for (int i = 0; i < 60; ++i) kly_physics_world_step(w);
    KLY_EXPECT_NEAR(kly_physics_character_position(ch).x, 2.0, 0.1);
    KLY_EXPECT_NEAR(kly_physics_character_position(ch).y, 0.8, 0.05);

    /* Jump. */
    kly_physics_character_move(ch, kly_v3(0, 5, 0));
    kly_physics_world_step(w);
    kly_physics_character_move(ch, kly_v3(0, 0, 0));
    for (int i = 0; i < 10; ++i) kly_physics_world_step(w);
    KLY_EXPECT(kly_physics_character_position(ch).y > 1.2f);
    KLY_EXPECT_EQ_INT(kly_physics_character_ground(ch), KLY_GROUND_IN_AIR);
    for (int i = 0; i < 90; ++i) kly_physics_world_step(w);
    KLY_EXPECT_EQ_INT(kly_physics_character_ground(ch), KLY_GROUND_ON_GROUND);

    kly_physics_character_set_position(ch, kly_v3(10, 0.8f, 10));
    KLY_EXPECT(vec_bits_eq(kly_physics_character_position(ch), kly_v3(10, 0.8f, 10)));
    /* A restored upward velocity carries into the next steps like a jump. */
    kly_physics_character_set_velocity(ch, kly_v3(0, 4, 0));
    KLY_EXPECT(vec_bits_eq(kly_physics_character_velocity(ch), kly_v3(0, 4, 0)));
    for (int i = 0; i < 10; ++i) kly_physics_world_step(w);
    KLY_EXPECT(kly_physics_character_position(ch).y > 1.2f);
    kly_physics_character_destroy(ch);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

/* Walking over a small loose ball: the ball spins under the foot, and its
 * surface speed must not carry the character off (it used to fling the
 * player metres up). Something as heavy as the character still would. */
KLY_TEST(physics_character_is_not_flung_by_a_light_ball_underfoot) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    add_ground(w, p);
    KlyShape *ball = kly_physics_shape_sphere(p, 0.15f);
    KlyBodyDesc d = kly_physics_body_desc(ball, KLY_MOTION_DYNAMIC);
    d.position = kly_v3(1.5f, 0.15f, 0.1f); /* met off centre: it rolls aside */
    d.mass = 0.3f;
    d.friction = 0.6f;
    kly_physics_body_create(w, &d);
    KlyCharacter *ch = make_character(p, w, kly_v3(0, 0.8f, 0), false);
    for (int i = 0; i < 10; ++i) kly_physics_world_step(w);
    float top = 0;
    kly_physics_character_move(ch, kly_v3(4, 0, 0));
    for (int i = 0; i < 120; ++i) {
        kly_physics_world_step(w);
        top = KLY_MAX(top, kly_physics_character_position(ch).y);
    }
    /* at most up on the ball (0.3 m), never thrown (it reached 2.7 m) */
    KLY_EXPECT(top < 1.3f);
    KLY_EXPECT(kly_physics_character_position(ch).x > 7.0f);
    kly_physics_character_destroy(ch);
    kly_physics_shape_release(ball);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

KLY_TEST(physics_character_steps_up_and_respects_slope_limit) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    add_ground(w, p);
    /* A 0.25 m step at x = 2 and a 0.8 m wall at z = 2. */
    KlyShape *step = kly_physics_shape_box(p, kly_v3(2, 0.125f, 4));
    KlyBodyDesc d = kly_physics_body_desc(step, KLY_MOTION_STATIC);
    d.position = kly_v3(4, 0.125f, -6);
    kly_physics_body_create(w, &d);
    KlyCharacter *ch = make_character(p, w, kly_v3(0, 0.8f, -6), false);
    for (int i = 0; i < 10; ++i) kly_physics_world_step(w);
    kly_physics_character_move(ch, kly_v3(2, 0, 0));
    for (int i = 0; i < 120; ++i) kly_physics_world_step(w);
    KlyVec3 pos = kly_physics_character_position(ch);
    KLY_EXPECT(pos.x > 3.0f);
    KLY_EXPECT_NEAR(pos.y, 1.05, 0.06); /* on top of the step */

    /* A 60 degree ramp (steeper than the 50 degree default) blocks walking up. */
    KlyShape *ramp = kly_physics_shape_box(p, kly_v3(4, 0.25f, 2));
    KlyBodyDesc rd = kly_physics_body_desc(ramp, KLY_MOTION_STATIC);
    rd.position = kly_v3(-6, 0, 6);
    /* 60 degrees about z: sin(30), cos(30) as exact literals. */
    rd.rotation = (KlyQuat){ 0, 0, 0.5f, 0.8660254f };
    kly_physics_body_create(w, &rd);
    KlyCharacter *c2 = make_character(p, w, kly_v3(-1, 0.8f, 6), false);
    for (int i = 0; i < 10; ++i) kly_physics_world_step(w);
    kly_physics_character_move(c2, kly_v3(-2, 0, 0));
    for (int i = 0; i < 180; ++i) kly_physics_world_step(w);
    KLY_EXPECT(kly_physics_character_position(c2).y < 1.6f);
    kly_physics_character_destroy(c2);
    kly_physics_character_destroy(ch);
    kly_physics_shape_release(step);
    kly_physics_shape_release(ramp);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

KLY_TEST(physics_character_inner_body_visible_to_queries) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    add_ground(w, p);
    KlyCharacter *ch = make_character(p, w, kly_v3(0, 0.8f, 0), true);
    KlyBodyId inner = kly_physics_character_inner_body(ch);
    KLY_REQUIRE(inner != KLY_BODY_NONE);
    KLY_EXPECT_EQ_INT(kly_physics_body_layer(w, inner), KLY_LAYER_CHARACTER);
    kly_physics_world_step(w);
    KlyRayHit hit;
    KLY_REQUIRE(kly_physics_raycast(w, kly_v3(-5, 0.8f, 0), kly_v3(10, 0, 0), NULL, &hit));
    KLY_EXPECT(hit.body == inner);
    KLY_EXPECT_EQ_U64(hit.user_data, 77);
    kly_physics_character_destroy(ch);
    KLY_EXPECT(!kly_physics_body_valid(w, inner));
    /* World destroy also cleans up characters left behind. */
    make_character(p, w, kly_v3(3, 0.8f, 0), true);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

/* Queries can include character controllers (KLY_QUERY_CHARACTERS), with
 * no inner body: hits carry the character's id and user data, bodies come
 * first at a tie, and the asking character can be left out. */
KLY_TEST(physics_queries_include_characters_on_request) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    add_ground(w, p);
    KlyBodyId far = add_box(w, p, kly_v3(6, 0.8f, 0), 41);
    KlyCharacter *ch = make_character(p, w, kly_v3(0, 0.8f, 0), false);
    KlyCharacter *other = make_character(p, w, kly_v3(-3, 0.8f, 0), false);
    KLY_REQUIRE(ch && other);
    KLY_EXPECT(kly_physics_character_id(ch) != 0);
    KLY_EXPECT(kly_physics_character_id(ch) != kly_physics_character_id(other));
    kly_physics_world_step(w);
    KlyRayHit rh[8];
    /* without the flag: only the box */
    uint32_t n = kly_physics_raycast_all(w, kly_v3(-10, 0.8f, 0), kly_v3(20, 0, 0), NULL, rh, 8);
    KLY_EXPECT_EQ_INT(n, 1);
    KLY_EXPECT(n && rh[0].body == far && rh[0].character == 0);
    /* with it: the other character, this one, then the box, nearest first */
    KlyQueryFilter f = { .flags = KLY_QUERY_CHARACTERS };
    n = kly_physics_raycast_all(w, kly_v3(-10, 0.8f, 0), kly_v3(20, 0, 0), &f, rh, 8);
    KLY_REQUIRE(n == 3);
    KLY_EXPECT_EQ_INT(rh[0].character, kly_physics_character_id(other));
    KLY_EXPECT_EQ_INT(rh[1].character, kly_physics_character_id(ch));
    KLY_EXPECT_EQ_U64(rh[1].user_data, 77);
    KLY_EXPECT(rh[2].body == far);
    KLY_EXPECT(rh[0].fraction < rh[1].fraction && rh[1].fraction < rh[2].fraction);
    KLY_EXPECT_NEAR(rh[1].point.x, -0.3, 1e-3);  /* the capsule's side */
    KLY_EXPECT_NEAR(rh[1].normal.x, -1.0, 1e-3);
    /* the asking character left out; a mask without Character leaves both out */
    f.ignore_character = ch;
    n = kly_physics_raycast_all(w, kly_v3(-10, 0.8f, 0), kly_v3(20, 0, 0), &f, rh, 8);
    KLY_EXPECT_EQ_INT(n, 2);
    KlyQueryFilter dyn = { .layer_mask = KLY_LAYER_BIT(KLY_LAYER_DYNAMIC), .flags = KLY_QUERY_CHARACTERS };
    KLY_EXPECT_EQ_INT(kly_physics_raycast_all(w, kly_v3(-10, 0.8f, 0), kly_v3(20, 0, 0), &dyn, rh, 8), 1);
    /* shape casts and overlaps */
    KlyShape *ball = kly_physics_shape_query(KLY_SHAPE_SPHERE, kly_v3(0, 0, 0), 0.25f, 0);
    KLY_REQUIRE(ball != NULL);
    KlyShapeCastHit sh[8];
    KlyQueryFilter all = { .flags = KLY_QUERY_CHARACTERS };
    n = kly_physics_shape_cast(w, ball, kly_v3(-10, 0.8f, 0), qid(), kly_v3(20, 0, 0), &all, sh, 8);
    KLY_REQUIRE(n == 3);
    KLY_EXPECT_EQ_INT(sh[0].character, kly_physics_character_id(other));
    KLY_EXPECT(sh[2].body == far);
    KlyOverlapHit ov[8];
    n = kly_physics_overlap_shape(w, ball, kly_v3(0, 0.8f, 0), qid(), &all, ov, 8);
    KLY_EXPECT_EQ_INT(n, 1);
    KLY_EXPECT(n && ov[0].character == kly_physics_character_id(ch));
    n = kly_physics_overlap_shape(w, ball, kly_v3(0, 0.8f, 0), qid(), NULL, ov, 8);
    KLY_EXPECT_EQ_INT(n, 0);
    kly_physics_shape_release(ball);
    /* a capsule query shape with no height is a sphere */
    KlyShape *cap = kly_physics_shape_query(KLY_SHAPE_CAPSULE, kly_v3(0, 0, 0), 0.25f, 0);
    KLY_EXPECT(cap != NULL);
    if (cap) kly_physics_shape_release(cap);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

/* A body's collide mask (KlyBodyDesc.collide_mask): it meets only the
 * layers in it, whichever body of a pair has the mask. */
KLY_TEST(physics_body_collide_mask) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    add_ground(w, p);
    KlyShape *s = kly_physics_shape_box(p, kly_v3(0.5f, 0.5f, 0.5f));
    KlyBodyDesc d = kly_physics_body_desc(s, KLY_MOTION_DYNAMIC);
    d.position = kly_v3(-3, 2, 0);
    KlyBodyId plain = kly_physics_body_create(w, &d);
    d.position = kly_v3(3, 2, 0);
    d.collide_mask = KLY_LAYER_BIT(KLY_LAYER_DYNAMIC); /* not Static: through the ground */
    KlyBodyId masked = kly_physics_body_create(w, &d);
    /* a box resting on a masked one, both off the ground: they meet
     * (Dynamic is in the mask) and fall through together */
    d.position = kly_v3(3, 3.01f, 0);
    d.collide_mask = KLY_LAYER_BIT(KLY_LAYER_DYNAMIC);
    KlyBodyId above = kly_physics_body_create(w, &d);
    kly_physics_shape_release(s);
    for (int i = 0; i < 120; i++) kly_physics_world_step(w);
    KLY_EXPECT(kly_physics_body_position(w, above).y > kly_physics_body_position(w, masked).y + 0.9f);
    KLY_EXPECT(kly_physics_body_position(w, plain).y > 0.3f);  /* rests */
    KLY_EXPECT(kly_physics_body_position(w, masked).y < -3.0f); /* fell through */
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

/* ---- rebasing ---- */

KLY_TEST(physics_rebase_is_deferred_and_exact) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, &(KlyPhysicsWorldDesc){ .has_gravity = true });
    KlyShape *box = kly_physics_shape_box(p, kly_v3(0.5f, 0.5f, 0.5f));
    KlyShape *cap = kly_physics_shape_capsule(p, 0.5f, 0.25f);
    enum { N = 64 };
    KlyBodyId ids[N];
    KlyVec3 before[N];
    for (int i = 0; i < N; ++i) {
        KlyBodyDesc d = kly_physics_body_desc(i % 2 ? box : cap, i % 3 == 0 ? KLY_MOTION_STATIC : KLY_MOTION_DYNAMIC);
        /* Non-trivial mantissas, including ones that need rounding after the shift. */
        /* Spread out so nothing touches; non-trivial mantissas, including
         * ones that need rounding after the shift. */
        d.position = kly_v3(3.1f * (float)(i % 8) - 3.3f, 17.0f + 3.37f * (float)(i / 8), -0.013f * (float)(i * i));
        d.rotation = kly_quat_norm((KlyQuat){ 0.1f * (float)(i % 5), 0.2f, 0.0f, 1.0f });
        ids[i] = kly_physics_body_create(w, &d);
    }
    for (int i = 0; i < N; ++i) before[i] = kly_physics_body_position(w, ids[i]);
    KlyQuat rot_before = kly_physics_body_rotation(w, ids[1]);

    KlyDVec3 off = kly_dv3(-128.0, 64.0, 256.0); /* cell-size multiples: powers of two */
    kly_physics_rebase(w, off);
    KLY_EXPECT(kly_physics_rebase_pending(w));
    /* Deferred: nothing moves until the step boundary. */
    KLY_EXPECT(vec_bits_eq(kly_physics_body_position(w, ids[0]), before[0]));

    /* Apply it with gravity off and velocities zero so only the shift acts. */
    kly_physics_world_set_gravity(w, kly_v3(0, 0, 0));
    kly_physics_world_step(w);
    KLY_EXPECT(!kly_physics_rebase_pending(w));
    KlyDVec3 total = kly_physics_world_origin_offset(w);
    KLY_EXPECT(total.x == off.x && total.y == off.y && total.z == off.z);
    bool exact = true;
    for (int i = 0; i < N; ++i) {
        KlyVec3 got = kly_physics_body_position(w, ids[i]);
        KlyVec3 want = kly_v3((float)((double)before[i].x + off.x), (float)((double)before[i].y + off.y),
                              (float)((double)before[i].z + off.z));
        if (!vec_bits_eq(got, want)) {
            exact = false;
            fprintf(stderr, "    body %d: got (%.9g %.9g %.9g) want (%.9g %.9g %.9g)\n", i, got.x, got.y, got.z,
                    want.x, want.y, want.z);
        }
    }
    KLY_EXPECT(exact);
    KlyQuat rot_after = kly_physics_body_rotation(w, ids[1]);
    KLY_EXPECT(memcmp(&rot_before, &rot_after, sizeof rot_after) == 0);

    /* Rebase there and back with values exactly representable at both
     * magnitudes: round trip is the identity. */
    KlyBodyDesc d = kly_physics_body_desc(box, KLY_MOTION_DYNAMIC);
    d.position = kly_v3(1.5f, 2.25f, -3.125f);
    KlyBodyId probe = kly_physics_body_create(w, &d);
    kly_physics_rebase(w, kly_dv3(1024, -2048, 4096));
    kly_physics_rebase(w, kly_dv3(0, 0, 0)); /* calls accumulate */
    kly_physics_world_step(w);
    KLY_EXPECT(vec_bits_eq(kly_physics_body_position(w, probe), kly_v3(1025.5f, -2045.75f, 4092.875f)));
    kly_physics_rebase(w, kly_dv3(-1024, 2048, -4096));
    kly_physics_world_step(w);
    KLY_EXPECT(vec_bits_eq(kly_physics_body_position(w, probe), kly_v3(1.5f, 2.25f, -3.125f)));
    kly_physics_shape_release(box);
    kly_physics_shape_release(cap);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

/* Simulates a scene with an optional rebase at step `at`; returns positions
 * relative to the original origin. stacks = toppling towers (chaotic);
 * otherwise separate bodies bouncing and sliding plus a walking character. */
static void rebase_trajectory(bool stacks, bool rebase, KlyDVec3 off, int at, int steps, KlyVec3 *out,
                              int *count, uint64_t *hash_out) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    KlyBodyId ids[64];
    int n;
    if (stacks) {
        build_stack_scene_ids(p, w, 4, 5, ids);
        n = 1 + 4 * 6;
    } else {
        ids[0] = add_ground(w, p);
        KlyShape *ball = kly_physics_shape_sphere(p, 0.5f);
        KlyShape *box = kly_physics_shape_box(p, kly_v3(0.5f, 0.25f, 0.5f));
        for (int i = 0; i < 16; ++i) {
            KlyBodyDesc d = kly_physics_body_desc(i % 2 ? ball : box, KLY_MOTION_DYNAMIC);
            d.position = kly_v3((float)(i % 4) * 5.0f - 7.5f, 1.0f + (float)(i / 4) * 0.75f, (float)(i / 4) * 5.0f - 7.5f);
            d.linear_velocity = kly_v3(0.25f * (float)(i % 3), 0.0f, 1.5f - 0.125f * (float)i);
            d.angular_velocity = kly_v3(0.0f, 0.5f * (float)(i % 2), 0.0f);
            d.restitution = 0.5f;
            d.allow_sleeping = false;
            ids[1 + i] = kly_physics_body_create(w, &d);
        }
        kly_physics_shape_release(ball);
        kly_physics_shape_release(box);
        n = 17;
    }
    KlyCharacter *ch = make_character(p, w, kly_v3(12, 0.8f, 12), false);
    kly_physics_character_move(ch, kly_v3(-1, 0, -0.5f));
    for (int i = 0; i < steps; ++i) {
        if (rebase && i == at) kly_physics_rebase(w, off);
        kly_physics_world_step(w);
    }
    KlyDVec3 o = kly_physics_world_origin_offset(w);
    for (int i = 0; i < n; ++i) {
        KlyVec3 v = kly_physics_body_position(w, ids[i]);
        out[i] = kly_v3((float)((double)v.x - o.x), (float)((double)v.y - o.y), (float)((double)v.z - o.z));
    }
    KlyVec3 c = kly_physics_character_position(ch);
    out[n] = kly_v3((float)((double)c.x - o.x), (float)((double)c.y - o.y), (float)((double)c.z - o.z));
    *count = n + 1;
    *hash_out = kly_physics_world_state_hash(w);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
}

static double trajectory_deviation(bool stacks, int steps) {
    KlyVec3 a[64], b[64];
    uint64_t ha, hb;
    int na, nb;
    rebase_trajectory(stacks, false, kly_dv3(0, 0, 0), 0, steps, a, &na, &ha);
    rebase_trajectory(stacks, true, kly_dv3(-256.0, 0.0, 512.0), 60, steps, b, &nb, &hb);
    KLY_EXPECT_EQ_INT(na, nb);
    double worst = 0;
    for (int i = 0; i < na; ++i) {
        worst = fmax(worst, fabs((double)a[i].x - b[i].x));
        worst = fmax(worst, fabs((double)a[i].y - b[i].y));
        worst = fmax(worst, fabs((double)a[i].z - b[i].z));
    }
    return worst;
}

KLY_TEST(physics_rebase_trajectory_matches_unrebased_run) {
    /* Not bit-exact by nature: after the shift, positions sit at a larger
     * magnitude where floats are coarser (ulp 2^-14 m at 256-512 m instead
     * of ~2^-22 m near the origin), so every integration step rounds
     * differently. Right after the shift the difference is one ulp of the
     * new magnitude; bounces, friction and tumbling boxes then amplify it
     * (measured: ~5 mm after 3 s for the smooth scene, ~2.5 cm after 3 s
     * of toppling towers). The world module rebases near the player, where
     * this is the price of keeping the active zone at full precision. */
    double smooth_just_after = trajectory_deviation(false, 61);
    double smooth = trajectory_deviation(false, 240);
    double chaotic = trajectory_deviation(true, 180);
    if (getenv("KLY_TEST_VERBOSE"))
        fprintf(stderr, "    rebase deviation: smooth %.3g m after 1 step, %.3g m after 3 s; stacks %.3g m\n",
                smooth_just_after, smooth, chaotic);
    KLY_EXPECT(smooth_just_after <= 1.0 / 4096.0);
    KLY_EXPECT(smooth < 0.02);
    KLY_EXPECT(chaotic < 0.25);
    /* A zero shift is a no-op: bit-identical state. */
    KlyVec3 a[64], c[64];
    uint64_t ha, hc;
    int na, nc;
    rebase_trajectory(true, false, kly_dv3(0, 0, 0), 0, 120, a, &na, &ha);
    rebase_trajectory(true, true, kly_dv3(0, 0, 0), 60, 120, c, &nc, &hc);
    KLY_EXPECT_EQ_U64(hc, ha);
}

/* ---- transfer ---- */

KLY_TEST(physics_transfer_between_worlds_applies_transform) {
    KlyPhysics *p = kly_physics_create(NULL);
    KlyPhysicsWorld *src = kly_physics_world_create(p, NULL);
    KlyPhysicsWorld *dst = kly_physics_world_create(p, NULL);
    KlyShape *s = kly_physics_shape_box(p, kly_v3(0.5f, 0.25f, 1.0f));
    KlyBodyDesc d = kly_physics_body_desc(s, KLY_MOTION_DYNAMIC);
    d.position = kly_v3(1, 2, 3);
    d.linear_velocity = kly_v3(4, 0, 0);
    d.angular_velocity = kly_v3(0, 0, 1);
    d.mass = 3.0f;
    d.friction = 0.6f;
    d.user_data = 555;
    d.layer = KLY_LAYER_USER + 2;
    KlyBodyId b = kly_physics_body_create(src, &d);
    /* 90 degrees about Y (exact literals) and a large translation. */
    KlyRigidTransform xf = { { 0, 0.70710678f, 0, 0.70710678f }, { 10000.0, -5.0, 0.5 } };
    KlyBodyId nb = kly_physics_body_transfer(src, b, dst, xf);
    KLY_REQUIRE(nb != KLY_BODY_NONE);
    KLY_EXPECT(!kly_physics_body_valid(src, b));
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(src), 0);
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(dst), 1);
    /* R_y(90): (x, y, z) -> (z, y, -x). */
    KlyVec3 pos = kly_physics_body_position(dst, nb);
    KLY_EXPECT_NEAR(pos.x, 10003.0, 1e-3);
    KLY_EXPECT_NEAR(pos.y, -3.0, 1e-5);
    KLY_EXPECT_NEAR(pos.z, -0.5, 1e-5);
    KlyVec3 v = kly_physics_body_linear_velocity(dst, nb);
    KLY_EXPECT_NEAR(v.x, 0, 1e-5);
    KLY_EXPECT_NEAR(v.z, -4.0, 1e-5);
    KlyVec3 av = kly_physics_body_angular_velocity(dst, nb);
    KLY_EXPECT_NEAR(av.x, 1.0, 1e-5);
    KLY_EXPECT_NEAR(av.z, 0.0, 1e-5);
    KlyQuat r = kly_physics_body_rotation(dst, nb);
    KLY_EXPECT_NEAR(fabs(r.y), 0.70710678, 1e-5);
    KLY_EXPECT_NEAR(kly_physics_body_mass(dst, nb), 3.0, 1e-4);
    KLY_EXPECT_NEAR(kly_physics_body_friction(dst, nb), 0.6, 1e-6);
    KLY_EXPECT_EQ_U64(kly_physics_body_user_data(dst, nb), 555);
    KLY_EXPECT_EQ_INT(kly_physics_body_layer(dst, nb), KLY_LAYER_USER + 2);
    KLY_EXPECT(kly_physics_body_shape(dst, nb) == (const KlyShape *)s);
    KLY_EXPECT(kly_physics_body_active(dst, nb));
    /* It keeps simulating in its new world. */
    kly_physics_world_step(dst);
    KLY_EXPECT(kly_physics_body_position(dst, nb).z < -0.5f);

    /* Same-world teleport through a portal. */
    KlyBodyId again = kly_physics_body_transfer(dst, nb, dst, (KlyRigidTransform){ { 0, 0, 0, 1 }, { -10000, 0, 0 } });
    KLY_EXPECT(again != KLY_BODY_NONE && kly_physics_body_valid(dst, again));
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(dst), 1);
    KLY_EXPECT_NEAR(kly_physics_body_position(dst, again).x, 3.0, 2e-3);
    KLY_EXPECT(kly_physics_body_transfer(src, b, dst, xf) == KLY_BODY_NONE); /* stale id */
    kly_physics_shape_release(s);
    kly_physics_world_destroy(src);
    kly_physics_world_destroy(dst);
    kly_physics_destroy(p);
}

/* ---- determinism ---- */

KLY_TEST(physics_determinism_identical_runs) {
    uint64_t a = run_stack_scene(0, 120, 8, 6);
    uint64_t b = run_stack_scene(0, 120, 8, 6);
    KLY_EXPECT_EQ_U64(a, b);
}

KLY_TEST(physics_determinism_across_thread_counts) {
    uint64_t base = run_stack_scene(0, 120, 16, 6);
    uint32_t counts[] = { 1, 2, 3, 7 };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(counts); ++i) {
        uint64_t h = run_stack_scene(counts[i], 120, 16, 6);
        if (h != base) fprintf(stderr, "    %u workers diverged\n", counts[i]);
        KLY_EXPECT_EQ_U64(h, base);
    }
}

/* Recorded checksum of 300 steps of the stack scene (positions, rotations,
 * velocities, activity and contact events, every step). Jolt is built with
 * JPH_CROSS_PLATFORM_DETERMINISTIC and our code with -ffp-contract=off and
 * no libm in the simulation path, so this value must match on every
 * platform and thread count. If a Jolt upgrade changes it, re-record and say
 * so in the commit. */
#define STACK_SCENE_CHECKSUM 0xa23cf886d413a290ull

KLY_TEST(physics_determinism_recorded_checksum) {
    uint64_t h = run_stack_scene(2, 300, 8, 8);
    if (STACK_SCENE_CHECKSUM == 0 || getenv("KLY_TEST_VERBOSE"))
        fprintf(stderr, "    stack scene checksum: 0x%016llxull\n", (unsigned long long)h);
    KLY_EXPECT_EQ_U64(h, STACK_SCENE_CHECKSUM);
}

/* ---- performance ---- */

static void perf_run(uint32_t workers) {
    KlyJobSystem *js = workers ? kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = workers }) : NULL;
    KlyPhysics *p = kly_physics_create(&(KlyPhysicsDesc){ .jobs = js });
    KlyPhysicsWorld *w = kly_physics_world_create(p, NULL);
    uint64_t t0 = kly_time_ns();
    build_stack_scene(p, w, 100, 9); /* 100 towers x (9 boxes + 1 ball) = 1000 */
    uint64_t t1 = kly_time_ns();
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(w), 1001);
    int64_t allocs_before = 0;
    uint64_t worst = 0, early = 0, total = 0;
    enum { STEPS = 300, EARLY = 120 };
    for (int i = 0; i < STEPS; ++i) {
        if (i == 100) allocs_before = kly_mem_live_allocations();
        uint64_t s = kly_time_ns();
        kly_physics_world_step(w);
        uint64_t e = kly_time_ns() - s;
        total += e;
        if (i < EARLY) early += e;
        if (e > worst) worst = e;
    }
    int64_t alloc_delta = kly_mem_live_allocations() - allocs_before;
    fprintf(stderr,
            "    1000 bodies, %u workers: batch create %.2f ms; step avg %.3f ms (first %d steps, all awake: %.3f ms), "
            "worst %.3f ms; live allocation delta %lld\n",
            workers, (double)(t1 - t0) / 1e6, (double)total / STEPS / 1e6, EARLY, (double)early / EARLY / 1e6,
            (double)worst / 1e6, (long long)alloc_delta);
    /* Steady state: no net allocations per step. */
    KLY_EXPECT(alloc_delta <= 0);
    kly_physics_world_destroy(w);
    kly_physics_destroy(p);
    if (js) kly_jobs_destroy(js);
}

KLY_TEST(physics_perf_1000_bodies) {
    perf_run(0);
    perf_run(3);
}

