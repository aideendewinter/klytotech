#include "kly_test.h"
#include "kly/ecs.h"
#include "kly/job.h"
#include "kly/physics.h"

/* The world module will own the real Transform; any component with a
 * KlyVec3 pos and a KlyQuat rot works. */
#define TRANSFORM_FIELDS(F) F(KlyVec3, pos, KLY_NONE) F(KlyQuat, rot, KLY_NONE) F(KlyVec3, scale, KLY_NONE)
KLY_COMPONENT(Transform, TRANSFORM_FIELDS)
KLY_COMPONENT_IMPL(Transform, TRANSFORM_FIELDS)

#define DT (1.0f / 60.0f)

typedef struct Rig {
    KlyJobSystem *jobs;
    KlyEcs *ecs;
    KlyPhysics *phys;
    KlyPhysicsWorld *world;
    KlyPhysicsEcs *bind;
} Rig;

static Rig rig_make(uint32_t workers) {
    Rig r = { 0 };
    r.jobs = workers ? kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = workers }) : NULL;
    r.ecs = kly_ecs_create(&(KlyEcsDesc){ .jobs = r.jobs });
    kly_register(r.ecs, Transform);
    r.phys = kly_physics_create(&(KlyPhysicsDesc){ .jobs = r.jobs });
    r.world = kly_physics_world_create(r.phys, NULL);
    r.bind = kly_physics_ecs_bind(r.ecs, &(KlyPhysicsEcsDesc){ .world = r.world, .transform = KLY_ID(Transform), .module = 7 });
    return r;
}

static void rig_free(Rig *r) {
    kly_physics_ecs_unbind(r->bind);
    kly_physics_world_destroy(r->world);
    kly_ecs_destroy(r->ecs);
    kly_physics_destroy(r->phys);
    if (r->jobs) kly_jobs_destroy(r->jobs);
}

static KlyEntity spawn(KlyEcs *ecs, KlyVec3 pos, KlyMotionType motion, KlyShapeType shape, KlyVec3 size) {
    KlyEntity e = kly_entity_new(ecs);
    kly_set(ecs, e, Transform, { pos, kly_quat_identity(), kly_v3(1, 1, 1) });
    KlyRigidBody rb = kly_rigid_body_default(motion);
    kly_set_id(ecs, e, KLY_ID(KlyRigidBody), &rb);
    kly_set(ecs, e, KlyCollider, { .type = (uint32_t)shape, .half_extents = size, .radius = size.x, .half_height = size.y });
    return e;
}

static KlyEntity spawn_ground(KlyEcs *ecs) {
    return spawn(ecs, kly_v3(0, -1, 0), KLY_MOTION_STATIC, KLY_SHAPE_BOX, kly_v3(50, 1, 50));
}

static const Transform *tr(KlyEcs *ecs, KlyEntity e) { return kly_get(ecs, e, Transform); }

KLY_TEST(physics_ecs_handle_is_transient) {
    const KlyTypeDesc *t = KlyPhysicsHandle__kly_desc();
    KLY_REQUIRE(t->field_count >= 2);
    for (uint32_t i = 0; i < t->field_count; ++i) KLY_EXPECT(t->fields[i].transient);
    const KlyTypeDesc *rb = KlyRigidBody__kly_desc();
    for (uint32_t i = 0; i < rb->field_count; ++i) KLY_EXPECT(!rb->fields[i].transient);
    const KlyTypeDesc *col = KlyCollider__kly_desc();
    bool asset_ref = false;
    for (uint32_t i = 0; i < col->field_count; ++i) asset_ref |= col->fields[i].asset_ref;
    KLY_EXPECT(asset_ref);
}

KLY_TEST(physics_ecs_bodies_created_and_pulled) {
    Rig r = rig_make(0);
    KlyEntity ground = spawn_ground(r.ecs);
    KlyEntity box = spawn(r.ecs, kly_v3(0, 4, 0), KLY_MOTION_DYNAMIC, KLY_SHAPE_BOX, kly_v3(0.5f, 0.5f, 0.5f));
    KlyEntity ball = spawn(r.ecs, kly_v3(3, 2, 0), KLY_MOTION_DYNAMIC, KLY_SHAPE_SPHERE, kly_v3(0.5f, 0, 0));
    KlyEntity cap = spawn(r.ecs, kly_v3(-3, 2, 0), KLY_MOTION_DYNAMIC, KLY_SHAPE_CAPSULE, kly_v3(0.25f, 0.5f, 0));
    KlyEntity cyl = spawn(r.ecs, kly_v3(-6, 2, 0), KLY_MOTION_DYNAMIC, KLY_SHAPE_CYLINDER, kly_v3(0.5f, 0.5f, 0));
    kly_ecs_progress(r.ecs, DT);
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(r.world), 5);
    const KlyPhysicsHandle *h = kly_get(r.ecs, box, KlyPhysicsHandle);
    KLY_REQUIRE(h && h->body);
    KLY_EXPECT_EQ_U64(kly_physics_body_user_data(r.world, h->body), box);
    KLY_EXPECT(kly_has(r.ecs, ground, KlyPhysicsHandle));
    for (int i = 0; i < 180; ++i) kly_ecs_progress(r.ecs, DT);
    KLY_EXPECT_NEAR(tr(r.ecs, box)->pos.y, 0.5, 0.03);
    KLY_EXPECT_NEAR(tr(r.ecs, ball)->pos.y, 0.5, 0.03);
    KLY_EXPECT(tr(r.ecs, cap)->pos.y < 1.0f);
    KLY_EXPECT(tr(r.ecs, cyl)->pos.y < 1.0f);
    KLY_EXPECT_NEAR(tr(r.ecs, ground)->pos.y, -1.0, 0); /* statics never pulled */
    /* The ECS transform is exactly the body transform (zero offset). */
    KlyVec3 bp = kly_physics_body_position(r.world, kly_get(r.ecs, box, KlyPhysicsHandle)->body);
    KLY_EXPECT(memcmp(&bp, &tr(r.ecs, box)->pos, sizeof bp) == 0);
    rig_free(&r);
}

KLY_TEST(physics_ecs_creation_order_follows_guids) {
    Rig r = rig_make(0);
    enum { N = 6 };
    KlyEntity es[N];
    for (int i = 0; i < N; ++i) {
        es[i] = spawn(r.ecs, kly_v3((float)i * 2, 1, 0), KLY_MOTION_DYNAMIC, KLY_SHAPE_SPHERE, kly_v3(0.5f, 0, 0));
        /* GUIDs run opposite to entity creation order. */
        kly_entity_set_guid(r.ecs, es[i], 1000 - (uint64_t)i * 10);
    }
    kly_ecs_progress(r.ecs, DT);
    for (int i = 1; i < N; ++i) {
        KlyBodyId prev = kly_get(r.ecs, es[i - 1], KlyPhysicsHandle)->body;
        KlyBodyId cur = kly_get(r.ecs, es[i], KlyPhysicsHandle)->body;
        KLY_EXPECT(cur < prev);
    }
    rig_free(&r);
}

KLY_TEST(physics_ecs_kinematic_push_and_teleport) {
    Rig r = rig_make(0);
    spawn_ground(r.ecs);
    KlyEntity plat = spawn(r.ecs, kly_v3(0, 2, 0), KLY_MOTION_KINEMATIC, KLY_SHAPE_BOX, kly_v3(1, 0.1f, 1));
    KlyEntity box = spawn(r.ecs, kly_v3(10, 0.5f, 0), KLY_MOTION_DYNAMIC, KLY_SHAPE_BOX, kly_v3(0.5f, 0.5f, 0.5f));
    kly_ecs_progress(r.ecs, DT);
    KlyBodyId pb = kly_get(r.ecs, plat, KlyPhysicsHandle)->body;
    for (int i = 1; i <= 30; ++i) {
        kly_get_mut(r.ecs, plat, Transform)->pos.x = (float)i * 0.1f;
        kly_ecs_progress(r.ecs, DT);
        if (i == 15) KLY_EXPECT_NEAR(kly_physics_body_linear_velocity(r.world, pb).x, 6.0, 1e-3);
    }
    KLY_EXPECT_NEAR(kly_physics_body_position(r.world, pb).x, 3.0, 1e-5);
    KLY_EXPECT_NEAR(tr(r.ecs, plat)->pos.x, 3.0, 1e-5);

    /* Teleport a dynamic body by writing its transform. */
    for (int i = 0; i < 30; ++i) kly_ecs_progress(r.ecs, DT);
    kly_get_mut(r.ecs, box, Transform)->pos = kly_v3(-10, 5, 0);
    kly_ecs_progress(r.ecs, DT);
    KlyBodyId bb = kly_get(r.ecs, box, KlyPhysicsHandle)->body;
    KLY_EXPECT_NEAR(kly_physics_body_position(r.world, bb).x, -10.0, 1e-4);
    KLY_EXPECT(kly_physics_body_position(r.world, bb).y < 5.0f); /* and it fell one step */
    KLY_EXPECT(kly_physics_body_active(r.world, bb));
    rig_free(&r);
}

KLY_TEST(physics_ecs_zone_offsets) {
    Rig r = rig_make(0);
    KlyEntity zone_a = kly_entity_new(r.ecs), zone_b = kly_entity_new(r.ecs);
    /* Physics origin at zone A's anchor; zone B is the cell 128 m east. */
    kly_physics_ecs_set_zone_offset(r.bind, zone_a, kly_dv3(0, 0, 0));
    kly_physics_ecs_set_zone_offset(r.bind, zone_b, kly_dv3(128, 0, 0));
    kly_physics_ecs_set_default_offset(r.bind, kly_dv3(0, -64, 0));
    KLY_EXPECT_NEAR(kly_physics_ecs_zone_offset(r.bind, zone_b).x, 128.0, 0);
    KLY_EXPECT_NEAR(kly_physics_ecs_zone_offset(r.bind, kly_entity_new(r.ecs)).y, -64.0, 0); /* unknown zone */
    KLY_EXPECT_NEAR(kly_physics_ecs_zone_offset(r.bind, KLY_ENTITY_NULL).y, -64.0, 0);
    kly_physics_ecs_set_default_offset(r.bind, kly_dv3(0, 0, 0));
    KlyEntity ga = spawn_ground(r.ecs);
    kly_add_id(r.ecs, ga, kly_pair(KLY_ID(InZone), zone_a));
    KlyEntity gb = spawn_ground(r.ecs);
    kly_add_id(r.ecs, gb, kly_pair(KLY_ID(InZone), zone_b));
    KlyEntity box = spawn(r.ecs, kly_v3(5, 3, 0), KLY_MOTION_DYNAMIC, KLY_SHAPE_BOX, kly_v3(0.5f, 0.5f, 0.5f));
    kly_add_id(r.ecs, box, kly_pair(KLY_ID(InZone), zone_b));
    KlyEntity lift = spawn(r.ecs, kly_v3(-5, 3, 0), KLY_MOTION_KINEMATIC, KLY_SHAPE_BOX, kly_v3(1, 0.1f, 1));
    kly_add_id(r.ecs, lift, kly_pair(KLY_ID(InZone), zone_b));
    kly_ecs_progress(r.ecs, DT);
    KlyBodyId bb = kly_get(r.ecs, box, KlyPhysicsHandle)->body;
    KlyBodyId gbb = kly_get(r.ecs, gb, KlyPhysicsHandle)->body;
    KLY_EXPECT_NEAR(kly_physics_body_position(r.world, gbb).x, 128.0, 0);
    KLY_EXPECT_NEAR(kly_physics_body_position(r.world, bb).x, 133.0, 1e-4);
    for (int i = 0; i < 120; ++i) kly_ecs_progress(r.ecs, DT);
    /* Pulled back zone-local. */
    KLY_EXPECT_NEAR(tr(r.ecs, box)->pos.x, 5.0, 1e-3);
    KLY_EXPECT_NEAR(tr(r.ecs, box)->pos.y, 0.5, 0.03);

    /* Active zone becomes B: the world module rebases by old - new anchor
     * and updates the offsets. Zone-local transforms are unaffected. */
    kly_physics_rebase(r.world, kly_dv3(-128, 0, 0));
    kly_physics_ecs_set_zone_offset(r.bind, zone_a, kly_dv3(-128, 0, 0));
    kly_physics_ecs_set_zone_offset(r.bind, zone_b, kly_dv3(0, 0, 0));
    KlyVec3 before = tr(r.ecs, box)->pos;
    kly_get_mut(r.ecs, box, Transform); /* untouched by the caller */
    kly_physics_body_wake(r.world, bb);
    kly_ecs_progress(r.ecs, DT);
    KLY_EXPECT_NEAR(kly_physics_body_position(r.world, bb).x, 5.0, 1e-3);
    KLY_EXPECT_NEAR(kly_physics_body_position(r.world, gbb).x, 0.0, 0);
    /* The kinematic target was computed in the new frame after the shift:
     * no 128 m jump in one step. */
    KlyBodyId lb = kly_get(r.ecs, lift, KlyPhysicsHandle)->body;
    KLY_EXPECT_NEAR(kly_physics_body_linear_velocity(r.world, lb).x, 0.0, 1e-3);
    KLY_EXPECT_NEAR(kly_physics_body_position(r.world, lb).x, -5.0, 1e-4);
    KLY_EXPECT_NEAR(tr(r.ecs, box)->pos.x, before.x, 1e-3);
    KLY_EXPECT_NEAR(tr(r.ecs, box)->pos.y, before.y, 1e-2);
    rig_free(&r);
}

KLY_TEST(physics_ecs_removal_destroys_bodies) {
    Rig r = rig_make(0);
    KlyEntity a = spawn(r.ecs, kly_v3(0, 1, 0), KLY_MOTION_DYNAMIC, KLY_SHAPE_SPHERE, kly_v3(0.5f, 0, 0));
    KlyEntity b = spawn(r.ecs, kly_v3(3, 1, 0), KLY_MOTION_DYNAMIC, KLY_SHAPE_SPHERE, kly_v3(0.5f, 0, 0));
    kly_ecs_progress(r.ecs, DT);
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(r.world), 2);
    KlyBodyId ab = kly_get(r.ecs, a, KlyPhysicsHandle)->body;
    kly_entity_delete(r.ecs, a);
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(r.world), 1);
    KLY_EXPECT(!kly_physics_body_valid(r.world, ab));
    kly_remove(r.ecs, b, KlyRigidBody);
    kly_ecs_progress(r.ecs, DT);
    KLY_EXPECT(!kly_has(r.ecs, b, KlyPhysicsHandle));
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(r.world), 0);
    /* a removed collider too */
    KlyEntity c = spawn(r.ecs, kly_v3(6, 1, 0), KLY_MOTION_STATIC, KLY_SHAPE_BOX, kly_v3(1, 1, 1));
    kly_ecs_progress(r.ecs, DT);
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(r.world), 1);
    kly_remove(r.ecs, c, KlyCollider);
    kly_ecs_progress(r.ecs, DT);
    KLY_EXPECT(!kly_has(r.ecs, c, KlyPhysicsHandle));
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(r.world), 0);
    rig_free(&r);
}

/* Changing a body's settings or collider at run time makes the body again,
 * so it moves exactly like one made with them from the start (as a loaded
 * save makes it), its motion carried over. */
KLY_TEST(physics_ecs_changed_settings_remake_the_body) {
    KlyVec3 end[2];
    for (int run = 0; run < 2; ++run) {
        Rig r = rig_make(0);
        spawn_ground(r.ecs);
        KlyEntity box = spawn(r.ecs, kly_v3(0, 0.5f, 0), KLY_MOTION_DYNAMIC, KLY_SHAPE_BOX, kly_v3(0.5f, 0.5f, 0.5f));
        KlyRigidBody *rb = kly_get_mut(r.ecs, box, KlyRigidBody);
        rb->linear_velocity = kly_v3(4, 0, 0);
        rb->friction = 0.2f;
        for (int i = 0; i < 10; ++i) kly_ecs_progress(r.ecs, DT);
        KlyBodyId before = kly_get(r.ecs, box, KlyPhysicsHandle)->body;
        if (run == 0) {
            /* changed in place */
            kly_get_mut(r.ecs, box, KlyRigidBody)->friction = 1.5f;
            kly_get_mut(r.ecs, box, KlyCollider)->half_extents = kly_v3(0.5f, 0.5f, 0.25f);
            kly_ecs_progress(r.ecs, DT);
            const KlyPhysicsHandle *h = kly_get(r.ecs, box, KlyPhysicsHandle);
            KLY_REQUIRE(h && h->body);
            KLY_EXPECT(!kly_physics_body_valid(r.world, before) || h->body != before);
            KLY_EXPECT_NEAR(kly_physics_body_friction(r.world, h->body), 1.5f, 1e-6);
            KLY_EXPECT_EQ_INT(kly_physics_world_body_count(r.world), 2);
        } else {
            /* the same state through a fresh body (what a load does) */
            KlyRigidBody now = *kly_get(r.ecs, box, KlyRigidBody);
            KlyCollider col = *kly_get(r.ecs, box, KlyCollider);
            Transform t = *tr(r.ecs, box);
            kly_entity_delete(r.ecs, box);
            box = kly_entity_new(r.ecs);
            kly_set_id(r.ecs, box, KLY_ID(Transform), &t);
            now.friction = 1.5f;
            col.half_extents = kly_v3(0.5f, 0.5f, 0.25f);
            kly_set_id(r.ecs, box, KLY_ID(KlyRigidBody), &now);
            kly_set_id(r.ecs, box, KLY_ID(KlyCollider), &col);
            kly_ecs_progress(r.ecs, DT);
        }
        for (int i = 0; i < 30; ++i) kly_ecs_progress(r.ecs, DT);
        end[run] = tr(r.ecs, box)->pos;
        rig_free(&r);
    }
    KLY_EXPECT(memcmp(&end[0], &end[1], sizeof end[0]) == 0);
}

static KlyShape *g_asset_shape;
static KlyShape *resolve(void *user, uint64_t asset) {
    KLY_UNUSED(user);
    return asset == 0x5eed ? g_asset_shape : NULL;
}

KLY_TEST(physics_ecs_asset_colliders_and_world_filter) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    kly_register(ecs, Transform);
    KlyPhysics *phys = kly_physics_create(NULL);
    KlyPhysicsWorld *w1 = kly_physics_world_create(phys, NULL);
    KlyPhysicsWorld *w2 = kly_physics_world_create(phys, NULL);
    KlyEntity we1 = kly_entity_new(ecs), we2 = kly_entity_new(ecs);
    KlyPhysicsEcs *b1 = kly_physics_ecs_bind(ecs, &(KlyPhysicsEcsDesc){
        .world = w1, .world_entity = we1, .transform = KLY_ID(Transform), .resolve_shape = resolve, .module = 1 });
    KlyPhysicsEcs *b2 = kly_physics_ecs_bind(ecs, &(KlyPhysicsEcsDesc){
        .world = w2, .world_entity = we2, .transform = KLY_ID(Transform), .resolve_shape = resolve, .module = 2 });
    KlyVec3 pts[4] = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    g_asset_shape = kly_physics_shape_convex_hull(phys, pts, 4);
    KlyEntity e1 = spawn(ecs, kly_v3(0, 0, 0), KLY_MOTION_DYNAMIC, KLY_SHAPE_CONVEX_HULL, kly_v3(0, 0, 0));
    kly_get_mut(ecs, e1, KlyCollider)->asset = 0x5eed;
    kly_add_id(ecs, e1, kly_pair(KLY_ID(InWorld), we1));
    KlyEntity e2 = spawn(ecs, kly_v3(0, 0, 0), KLY_MOTION_DYNAMIC, KLY_SHAPE_SPHERE, kly_v3(1, 0, 0));
    kly_add_id(ecs, e2, kly_pair(KLY_ID(InWorld), we2));
    KlyEntity e3 = spawn(ecs, kly_v3(5, 0, 0), KLY_MOTION_DYNAMIC, KLY_SHAPE_SPHERE, kly_v3(1, 0, 0));
    kly_add_id(ecs, e3, kly_pair(KLY_ID(InWorld), we2));
    kly_ecs_progress(ecs, DT);
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(w1), 1);
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(w2), 2);
    KlyBodyId hb = kly_get(ecs, e1, KlyPhysicsHandle)->body;
    KLY_EXPECT(kly_physics_body_shape(w1, hb) == g_asset_shape);
    KLY_EXPECT(kly_physics_ecs_world(b2) == w2);

    /* Portal crossing: body moves to w1, handle follows, transform is pulled. */
    KLY_EXPECT(kly_physics_ecs_transfer(ecs, e3, w1, (KlyRigidTransform){ { 0, 0, 0, 1 }, { 50, 0, 0 } }));
    kly_remove_id(ecs, e3, kly_pair(KLY_ID(InWorld), we2));
    kly_add_id(ecs, e3, kly_pair(KLY_ID(InWorld), we1));
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(w1), 2);
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(w2), 1);
    kly_ecs_progress(ecs, DT);
    KLY_EXPECT_NEAR(tr(ecs, e3)->pos.x, 55.0, 1e-4);
    KLY_EXPECT(tr(ecs, e3)->pos.y < 0.0f);

    kly_physics_shape_release(g_asset_shape);
    kly_physics_ecs_unbind(b1);
    kly_physics_ecs_unbind(b2);
    kly_physics_world_destroy(w1);
    kly_physics_world_destroy(w2);
    kly_ecs_destroy(ecs); /* handles were forgotten by unbind: no dangling worlds */
    kly_physics_destroy(phys);
}

/* resolve_collider sees the collider type and the motion: a static mesh, a
 * dynamic hull. */
typedef struct ColliderCalls {
    KlyShape *hull, *mesh;
    uint32_t calls, last_motion;
} ColliderCalls;

static KlyShape *resolve_col(void *user, const KlyCollider *c, uint32_t motion) {
    ColliderCalls *cc = user;
    cc->calls++;
    cc->last_motion = motion;
    if (c->asset != 0x7ee) return NULL;
    return c->type == KLY_SHAPE_MESH ? cc->mesh : cc->hull;
}

KLY_TEST(physics_ecs_resolve_collider_by_type_and_motion) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    kly_register(ecs, Transform);
    KlyPhysics *phys = kly_physics_create(NULL);
    KlyPhysicsWorld *w = kly_physics_world_create(phys, NULL);
    KlyVec3 pts[4] = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    uint32_t tri[3] = { 0, 1, 2 };
    ColliderCalls cc = { kly_physics_shape_convex_hull(phys, pts, 4),
                         kly_physics_shape_mesh(phys, &(KlyMeshShapeDesc){ pts, 4, tri, 1 }), 0, 0 };
    KlyPhysicsEcs *b = kly_physics_ecs_bind(ecs, &(KlyPhysicsEcsDesc){
        .world = w, .transform = KLY_ID(Transform), .resolve_shape = resolve, .resolve_collider = resolve_col,
        .user = &cc, .module = 1 });
    KlyEntity wall = spawn(ecs, kly_v3(0, 0, 0), KLY_MOTION_STATIC, KLY_SHAPE_MESH, kly_v3(0, 0, 0));
    kly_get_mut(ecs, wall, KlyCollider)->asset = 0x7ee;
    kly_ecs_progress(ecs, DT);
    KLY_EXPECT_EQ_INT(cc.calls, 1);
    KLY_EXPECT_EQ_INT(cc.last_motion, KLY_MOTION_STATIC);
    KLY_EXPECT(kly_physics_body_shape(w, kly_get(ecs, wall, KlyPhysicsHandle)->body) == cc.mesh);
    KlyEntity rock = spawn(ecs, kly_v3(3, 0, 0), KLY_MOTION_DYNAMIC, KLY_SHAPE_CONVEX_HULL, kly_v3(0, 0, 0));
    kly_get_mut(ecs, rock, KlyCollider)->asset = 0x7ee;
    kly_ecs_progress(ecs, DT);
    KLY_EXPECT_EQ_INT(cc.calls, 2);
    KLY_EXPECT_EQ_INT(cc.last_motion, KLY_MOTION_DYNAMIC);
    KLY_EXPECT(kly_physics_body_shape(w, kly_get(ecs, rock, KlyPhysicsHandle)->body) == cc.hull);
    /* resolve_shape is not consulted when resolve_collider is set */
    KlyEntity other = spawn(ecs, kly_v3(6, 0, 0), KLY_MOTION_STATIC, KLY_SHAPE_CONVEX_HULL, kly_v3(0, 0, 0));
    kly_get_mut(ecs, other, KlyCollider)->asset = 0x5eed;
    kly_ecs_progress(ecs, DT);
    KLY_EXPECT(!kly_has(ecs, other, KlyPhysicsHandle));
    kly_physics_shape_release(cc.hull);
    kly_physics_shape_release(cc.mesh);
    kly_physics_ecs_unbind(b);
    kly_physics_world_destroy(w);
    kly_ecs_destroy(ecs);
    kly_physics_destroy(phys);
}

/* ---- determinism through the ECS ---- */

static uint64_t ecs_run(uint32_t workers) {
    Rig r = rig_make(workers);
    spawn_ground(r.ecs);
    for (int t = 0; t < 12; ++t)
        for (int i = 0; i < 6; ++i) {
            KlyEntity e = spawn(r.ecs, kly_v3((float)(t % 4) * 3.0f + (float)(i % 2) * 0.125f, 0.5f + (float)i,
                                              (float)(t / 4) * 3.0f),
                                KLY_MOTION_DYNAMIC, i % 3 ? KLY_SHAPE_BOX : KLY_SHAPE_SPHERE, kly_v3(0.5f, 0.5f, 0.5f));
            kly_entity_set_guid(r.ecs, e, kly_hash_u64((uint64_t)(t * 16 + i) + 1));
        }
    uint64_t h = 0;
    for (int i = 0; i < 150; ++i) {
        kly_ecs_progress(r.ecs, DT);
        h = kly_hash_combine(h, kly_ecs_state_hash(r.ecs));
    }
    h = kly_hash_combine(h, kly_physics_world_state_hash(r.world));
    rig_free(&r);
    return h;
}

KLY_TEST(physics_ecs_determinism_across_thread_counts) {
    uint64_t base = ecs_run(0);
    KLY_EXPECT_EQ_U64(ecs_run(0), base);
    KLY_EXPECT_EQ_U64(ecs_run(1), base);
    KLY_EXPECT_EQ_U64(ecs_run(3), base);
}

KLY_TEST(physics_ecs_state_hash_ignores_handles) {
    /* Same authored data, bodies created vs not: the ECS state hash only
     * differs through the (non-transient) Transform values, never through
     * the transient handle. */
    Rig r = rig_make(0);
    KlyEntity e = spawn(r.ecs, kly_v3(0, 0, 0), KLY_MOTION_STATIC, KLY_SHAPE_BOX, kly_v3(1, 1, 1));
    kly_ecs_progress(r.ecs, DT);
    uint64_t h1 = kly_ecs_state_hash(r.ecs);
    KlyPhysicsHandle *h = kly_get_mut(r.ecs, e, KlyPhysicsHandle);
    KLY_REQUIRE(h);
    KlyPhysicsHandle saved = *h;
    h->synced_pos = kly_v3(9, 9, 9);
    h->world = 12345;
    KLY_EXPECT_EQ_U64(kly_ecs_state_hash(r.ecs), h1);
    *h = saved;
    rig_free(&r);
}

/* kly_entity_relocate on a simulated entity and on the zone it is in: the
 * body keeps simulating (no second body), queries report the new handle,
 * the zone's offset follows the zone, and the run matches one without the
 * moves bit for bit. */
KLY_TEST(physics_ecs_bodies_follow_relocated_entities) {
    KlyVec3 final[2];
    for (int run = 0; run < 2; ++run) {
        Rig r = rig_make(0);
        KlyEntity zone = kly_entity_new(r.ecs);
        kly_physics_ecs_set_zone_offset(r.bind, zone, (KlyDVec3){ 0, 10, 0 });
        KlyEntity ground = spawn(r.ecs, kly_v3(0, -11, 0), KLY_MOTION_STATIC, KLY_SHAPE_BOX, kly_v3(50, 1, 50));
        kly_add_id(r.ecs, ground, kly_pair(KLY_ID(InZone), zone));
        KlyEntity box = spawn(r.ecs, kly_v3(0, -6, 0), KLY_MOTION_DYNAMIC, KLY_SHAPE_BOX, kly_v3(0.5f, 0.5f, 0.5f));
        kly_add_id(r.ecs, box, kly_pair(KLY_ID(InZone), zone));
        for (int i = 0; i < 20; ++i) kly_ecs_progress(r.ecs, DT);
        uint32_t bodies = kly_physics_world_body_count(r.world);
        if (run == 1) {
            KlyEntity filler = kly_entity_new(r.ecs); /* the moves take fresh indices */
            KLY_UNUSED(filler);
            KlyEntity nb = kly_entity_relocate(r.ecs, box);
            KlyEntity nz = kly_entity_relocate(r.ecs, zone);
            KLY_REQUIRE(nb && nz);
            box = nb, zone = nz;
            KLY_EXPECT_EQ_U64(kly_target(r.ecs, box, KLY_ID(InZone), 0), zone);
            KlyDVec3 off = kly_physics_ecs_zone_offset(r.bind, zone);
            KLY_EXPECT(off.y == 10.0);
        }
        const KlyPhysicsHandle *h = kly_get(r.ecs, box, KlyPhysicsHandle);
        KLY_REQUIRE(h && h->body);
        KLY_EXPECT_EQ_U64(kly_physics_body_user_data(r.world, h->body), box);
        for (int i = 0; i < 100; ++i) kly_ecs_progress(r.ecs, DT);
        KLY_EXPECT_EQ_INT(kly_physics_world_body_count(r.world), bodies);
        KlyRayHit hit;
        KLY_REQUIRE(kly_physics_raycast(r.world, kly_v3(0, 20, 0), kly_v3(0, -40, 0), NULL, &hit));
        KLY_EXPECT_EQ_U64(hit.user_data, box);
        final[run] = tr(r.ecs, box)->pos;
        KLY_EXPECT_NEAR(final[run].y, -9.5, 0.05); /* resting on the ground, zone-local */
        rig_free(&r);
    }
    KLY_EXPECT(memcmp(&final[0], &final[1], sizeof final[0]) == 0);
}
