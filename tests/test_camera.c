/* Cameras: damping math, the transposer, orbital input, third person with
 * collision pull-in, dolly projection and auto-dolly, the framing
 * transposer, composer dead / soft zones, group framing, Perlin noise
 * determinism, impulses, confiners, brains (priority, recency ties, custom
 * blends, cuts, interrupted blends, timeline overrides), state-driven
 * cameras, frame transforms (portals) and relocation, presentation
 * interpolation. */
#include "kly_test.h"
#include "kly/camera.h"
#include "kly/log.h"

#include <math.h>
#include <stdio.h>

#define DT (1.0f / 60.0f)
#define DEG (3.14159265358979f / 180.0f)

typedef struct World {
    KlyEcs *ecs;
    KlyAnimLibrary *lib;
    KlyCameraSystem *cams;
    KlyPhysicsWorld *pw;
    float input_x;
    /* frame_xf test: entities in "other" frames, related by `link` */
    KlyEntity other[4];
    uint32_t other_count;
    KlyPortalXf link;           /* other frame -> main frame */
    bool linked;
} World;

static float test_input(void *user, const char *action) {
    World *w = user;
    return strcmp(action, "look_x") == 0 ? w->input_x : 0.0f;
}

static KlyPhysicsWorld *test_physics(void *user, KlyEntity e, KlyVec3 *off) {
    KLY_UNUSED(e);
    World *w = user;
    *off = kly_v3(0, 0, 0);
    return w->pw;
}

static bool in_other(const World *w, KlyEntity e) {
    for (uint32_t i = 0; i < w->other_count; i++)
        if (w->other[i] == e) return true;
    return false;
}

static bool test_frame_xf(void *user, KlyEntity from, KlyEntity to, KlyPortalXf *out) {
    World *w = user;
    bool a = in_other(w, from), b = in_other(w, to);
    if (a == b) {
        *out = kly_portal_xf_identity();
        return true;
    }
    if (!w->linked) return false;
    *out = a ? w->link : kly_portal_xf_inverse(w->link);
    return true;
}

static bool test_relocate(void *user, KlyEntity e, KlyEntity ref, KlyTransform local) {
    World *w = user;
    bool want_other = in_other(w, ref);
    if (want_other && !in_other(w, e)) w->other[w->other_count++] = e;
    if (!want_other)
        for (uint32_t i = 0; i < w->other_count; i++)
            if (w->other[i] == e) w->other[i] = w->other[--w->other_count];
    *kly_get_mut(w->ecs, e, KlyTransform) = local;
    return true;
}

static void world_init(World *w) {
    memset(w, 0, sizeof *w);
    w->ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    w->lib = kly_anim_library_create();
    kly_anim_register_components(w->ecs);
    w->cams = kly_camera_create(&(KlyCameraDesc){ .ecs = w->ecs, .library = w->lib, .no_system = true,
                                                  .env = { .input = test_input, .frame_xf = test_frame_xf,
                                                           .relocate = test_relocate, .user = w } });
}

static void world_free(World *w) {
    kly_camera_destroy(w->cams);
    kly_ecs_destroy(w->ecs);
    kly_anim_library_destroy(w->lib);
}

static KlyEntity entity(World *w, uint64_t guid, KlyVec3 pos) {
    KlyEntity e = kly_entity_new(w->ecs);
    kly_entity_set_guid(w->ecs, e, guid);
    kly_set(w->ecs, e, KlyTransform, { pos, { 0, 0, 0, 1 }, { 1, 1, 1 } });
    return e;
}

static KlyEntity vcam(World *w, uint64_t guid, KlyVec3 pos, int32_t priority) {
    KlyEntity e = entity(w, guid, pos);
    KlyVirtualCamera *v = kly_ensure(w->ecs, e, KlyVirtualCamera);
    v->priority = priority;
    return e;
}

static void tick(World *w, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) kly_camera_tick(w->cams, DT);
}

static const KlyTransform *xf(World *w, KlyEntity e) { return kly_get(w->ecs, e, KlyTransform); }
static KlyVec3 fwd(World *w, KlyEntity e) { return kly_quat_rotate(xf(w, e)->rot, kly_v3(0, 0, -1)); }

/* ---- damping and curves ---- */

KLY_TEST(camera_damping_matches_cinemachine) {
    KLY_EXPECT_NEAR(kly_camera_damp(1.0f, 0.5f, 0.5f), 0.99, 1e-6); /* 99% after the damping time */
    KLY_EXPECT_NEAR(kly_camera_damp(2.0f, 1.0f, 0.25f), 2.0 * (1.0 - pow(0.01, 0.25)), 1e-5);
    KLY_EXPECT(kly_camera_damp(3.0f, 0.0f, DT) == 3.0f);
    KLY_EXPECT(kly_camera_damp(3.0f, 1.0f, 0.0f) == 0.0f);
    float rem = 1.0f; /* frame-rate independent */
    for (int i = 0; i < 30; i++) rem -= kly_camera_damp(rem, 0.8f, DT);
    KLY_EXPECT_NEAR(rem, 1.0f - kly_camera_damp(1.0f, 0.8f, 30 * DT), 1e-5);
    for (int s = KLY_CAM_BLEND_LINEAR; s <= KLY_CAM_BLEND_HARD_OUT; s++) {
        KLY_EXPECT_NEAR(kly_camera_blend_curve((KlyCamBlendStyle)s, 0), 0, 1e-6);
        KLY_EXPECT_NEAR(kly_camera_blend_curve((KlyCamBlendStyle)s, 1), 1, 1e-6);
    }
    KLY_EXPECT_NEAR(kly_camera_blend_curve(KLY_CAM_BLEND_EASE_IN_OUT, 0.25f), 0.15625, 1e-6);
    KLY_EXPECT(kly_camera_blend_curve(KLY_CAM_BLEND_HARD_IN, 0.2f) > 0.4f);
    KLY_EXPECT(kly_camera_blend_curve(KLY_CAM_BLEND_HARD_OUT, 0.2f) < 0.01f);
}

/* ---- bodies ---- */

KLY_TEST(camera_transposer_follows_with_damping) {
    World w;
    world_init(&w);
    KlyEntity t = entity(&w, 0x10, kly_v3(0, 0, 0));
    KlyEntity c = vcam(&w, 0x20, kly_v3(0, 0, 0), 10);
    kly_get_mut(w.ecs, c, KlyVirtualCamera)->follow = 0x10;
    kly_set(w.ecs, c, KlyCamFollow, { .offset = { 0, 2, 5 }, .binding = KLY_CAM_BIND_WORLD, .damping = { 0.5f, 0, 1.0f } });
    tick(&w, 1); /* the first tick snaps */
    KLY_EXPECT(kly_v3_near(xf(&w, c)->pos, kly_v3(0, 2, 5), 1e-5f));
    kly_get_mut(w.ecs, t, KlyTransform)->pos = kly_v3(4, 1, -8);
    tick(&w, 30); /* 0.5 s */
    KlyVec3 p = xf(&w, c)->pos;
    KLY_EXPECT_NEAR(p.x, 4.0 * 0.99, 1e-3);       /* 0.5 s damping: 99% after 0.5 s */
    KLY_EXPECT_NEAR(p.y, 3.0, 1e-5);              /* undamped */
    KLY_EXPECT_NEAR(p.z, 5.0 - 8.0 * 0.9, 1e-3);  /* 1 s damping: 90% after 0.5 s */
    KlyCamFollow *f = kly_get_mut(w.ecs, c, KlyCamFollow);
    f->binding = KLY_CAM_BIND_TARGET_YAW, f->damping = kly_v3(0, 0, 0);
    kly_get_mut(w.ecs, t, KlyTransform)->rot = kly_quat_axis_angle(kly_v3(0, 1, 0), 90 * DEG);
    tick(&w, 1);
    KLY_EXPECT(kly_v3_near(xf(&w, c)->pos, kly_v3(4 + 5, 3, -8), 1e-4f)); /* the offset turned with the heading */
    world_free(&w);
}

KLY_TEST(camera_orbital_input_and_look_at) {
    World w;
    world_init(&w);
    entity(&w, 0x10, kly_v3(1, 0, 1));
    KlyEntity c = vcam(&w, 0x20, kly_v3(0, 0, 0), 10);
    kly_get_mut(w.ecs, c, KlyVirtualCamera)->follow = 0x10;
    KlyCamOrbital *o = kly_ensure(w.ecs, c, KlyCamOrbital);
    o->radius = 4, o->height = 0, o->elevation = 0, o->speed_x = 90;
    o->input_x = kly_strdup("look_x");
    tick(&w, 1);
    KLY_EXPECT(kly_v3_near(xf(&w, c)->pos, kly_v3(1, 0, 5), 1e-4f)); /* heading 0: behind, on +Z */
    w.input_x = 1.0f; /* 1 s right at 90 deg/s */
    tick(&w, 60);
    w.input_x = 0;
    KLY_EXPECT_NEAR(kly_get(w.ecs, c, KlyCamOrbital)->heading, -90, 1e-2);
    KLY_EXPECT(kly_v3_near(xf(&w, c)->pos, kly_v3(1 - 4, 0, 1), 1e-3f));
    KLY_EXPECT(kly_v3_near(fwd(&w, c), kly_v3(1, 0, 0), 1e-3f));
    world_free(&w);
}

KLY_TEST(camera_third_person_rig_and_collision_pull_in) {
    KlyPhysics *phys = kly_physics_create(&(KlyPhysicsDesc){ 0 });
    KLY_REQUIRE(phys != NULL);
    World w;
    world_init(&w);
    w.pw = kly_physics_world_create(phys, &(KlyPhysicsWorldDesc){ 0 });
    kly_camera_destroy(w.cams);
    w.cams = kly_camera_create(&(KlyCameraDesc){ .ecs = w.ecs, .library = w.lib, .physics = phys, .no_system = true,
                                                 .env = { .physics = test_physics, .input = test_input, .user = &w } });
    entity(&w, 0x10, kly_v3(0, 0, 0));
    KlyEntity c = vcam(&w, 0x20, kly_v3(0, 0, 0), 10);
    kly_get_mut(w.ecs, c, KlyVirtualCamera)->follow = 0x10;
    KlyCamThirdPerson *tp = kly_ensure(w.ecs, c, KlyCamThirdPerson);
    tp->shoulder = kly_v3(0.5f, 1.5f, 0), tp->arm = 0, tp->distance = 4, tp->damping = kly_v3(0, 0, 0);
    tp->damping_into = 0, tp->damping_out = 0.5f, tp->radius = 0.2f;
    tick(&w, 1);
    KLY_EXPECT(kly_v3_near(xf(&w, c)->pos, kly_v3(0.5f, 1.5f, 4), 1e-4f)); /* right shoulder, 4 m back */
    KLY_EXPECT(kly_v3_near(fwd(&w, c), kly_v3(0, 0, -1), 1e-5f));
    /* a wall 1 m thick from z = 2 to 3 behind the character */
    KlyShape *box = kly_physics_shape_box(phys, kly_v3(5, 5, 0.5f));
    KlyBodyDesc bd = kly_physics_body_desc(box, KLY_MOTION_STATIC);
    bd.position = kly_v3(0, 0, 2.5f);
    KlyBodyId wall = kly_physics_body_create(w.pw, &bd);
    kly_physics_world_step(w.pw);
    tick(&w, 1);
    float d = kly_get(w.ecs, c, KlyCamThirdPerson)->distance_now;
    KLY_EXPECT_NEAR(d, 2.0f - 0.2f, 0.06f); /* the sphere stops in front of the wall: instant pull-in */
    KLY_EXPECT(xf(&w, c)->pos.z < 2.0f - 0.15f);
    /* the wall goes: back out with 0.5 s damping */
    kly_physics_body_destroy(w.pw, wall);
    kly_physics_world_step(w.pw);
    tick(&w, 15);
    d = kly_get(w.ecs, c, KlyCamThirdPerson)->distance_now;
    float expect = 4.0f - (4.0f - 1.8f) * powf(0.01f, 0.25f / 0.5f);
    KLY_EXPECT_NEAR(d, expect, 0.08f);
    /* yaw input turns the rig about the target */
    kly_get_mut(w.ecs, c, KlyCamThirdPerson)->input_x = kly_strdup("look_x");
    w.input_x = 1.0f;
    tick(&w, 30); /* 0.5 s at 180 deg/s */
    w.input_x = 0;
    KLY_EXPECT_NEAR(kly_get(w.ecs, c, KlyCamThirdPerson)->yaw, -90, 0.05);
    KLY_EXPECT(kly_v3_near(fwd(&w, c), kly_v3(1, 0, 0), 1e-3f));
    world_free(&w);
    kly_physics_shape_release(box);
    kly_physics_world_destroy(w.pw);
    kly_physics_destroy(phys);
}

KLY_TEST(camera_dolly_projection_and_auto_dolly) {
    World w;
    world_init(&w);
    KlyVec3 pts[2] = { { 0, 0, 0 }, { 10, 0, 0 } };
    kly_anim_library_add_spline(w.lib, 0x5b1, kly_spline_create(&(KlySplineDesc){ .type = KLY_SPLINE_POLYLINE, .points = pts,
                                                                                   .point_count = 2 }));
    const KlySpline *sp = kly_anim_library_spline(w.lib, 0x5b1);
    KLY_EXPECT_NEAR(kly_camera_spline_closest(sp, kly_v3(3, 5, -2)), 0.3, 1e-4);
    KLY_EXPECT_NEAR(kly_camera_spline_closest(sp, kly_v3(-4, 0, 0)), 0.0, 1e-4);
    KLY_EXPECT_NEAR(kly_camera_spline_closest(sp, kly_v3(12, 1, 0)), 1.0, 1e-4);
    KlyEntity t = entity(&w, 0x10, kly_v3(3, 0, 5));
    KlyEntity c = vcam(&w, 0x20, kly_v3(0, 0, 0), 10);
    KlyVirtualCamera *v = kly_get_mut(w.ecs, c, KlyVirtualCamera);
    v->follow = 0x10, v->look_at = 0x10;
    kly_set(w.ecs, c, KlyCamDolly, { .path = 0x5b1, .auto_dolly = true, .damping = 0.5f, .offset = { 0, 1, 0 } });
    kly_add(w.ecs, c, KlyCamHardLookAt);
    tick(&w, 1);
    KLY_EXPECT(kly_v3_near(xf(&w, c)->pos, kly_v3(3, 1, 0), 1e-3f)); /* snapped to the projection */
    KLY_EXPECT(kly_v3_near(fwd(&w, c), kly_v3_norm(kly_v3(0, -1, 5)), 1e-3f));
    kly_get_mut(w.ecs, t, KlyTransform)->pos = kly_v3(7, 0, 5);
    tick(&w, 30); /* damped along the path: 99% after 0.5 s */
    KLY_EXPECT_NEAR(kly_get(w.ecs, c, KlyCamDolly)->position, 0.3 + 0.4 * 0.99, 2e-3);
    world_free(&w);
}

KLY_TEST(camera_framing_transposer_zones) {
    World w;
    world_init(&w);
    KlyEntity t = entity(&w, 0x10, kly_v3(0, 0, -5));
    KlyEntity c = vcam(&w, 0x20, kly_v3(0, 0, 0), 10);
    kly_get_mut(w.ecs, c, KlyVirtualCamera)->follow = 0x10;
    KlyCamFraming *f = kly_ensure(w.ecs, c, KlyCamFraming);
    f->distance = 5, f->dead_w = 0.2f, f->dead_h = 0.2f, f->soft_w = 0.6f, f->soft_h = 0.6f;
    f->damping = kly_v3(1, 1, 1);
    tick(&w, 1);
    KLY_EXPECT(kly_v3_near(xf(&w, c)->pos, kly_v3(0, 0, 0), 1e-5f));
    /* a small step inside the dead zone: the camera stays */
    kly_get_mut(w.ecs, t, KlyTransform)->pos = kly_v3(0.2f, 0, -5);
    tick(&w, 1);
    KLY_EXPECT(kly_v3_near(xf(&w, c)->pos, kly_v3(0, 0, 0), 1e-5f));
    /* far outside the soft zone: after one tick the target is on its edge */
    kly_get_mut(w.ecs, t, KlyTransform)->pos = kly_v3(8, 0, -5);
    tick(&w, 1);
    KlyCameraState cs;
    KLY_REQUIRE(kly_camera_state(w.cams, c, &cs));
    KlyVec2 sp;
    KLY_REQUIRE(kly_camera_screen_point(&cs, 16.0f / 9.0f, kly_v3(8, 0, -5), &sp));
    KLY_EXPECT(sp.x <= 0.5f + 0.6f * 0.5f + 1e-3f);
    KLY_EXPECT(sp.x > 0.5f + 0.2f * 0.5f);
    world_free(&w);
}

KLY_TEST(camera_composer_dead_and_soft_zones) {
    World w;
    world_init(&w);
    KlyEntity t = entity(&w, 0x10, kly_v3(0, 0, -10));
    KlyEntity c = vcam(&w, 0x20, kly_v3(0, 0, 0), 10);
    kly_get_mut(w.ecs, c, KlyVirtualCamera)->look_at = 0x10;
    KlyCamComposer *k = kly_ensure(w.ecs, c, KlyCamComposer);
    k->dead_w = 0.2f, k->dead_h = 0.2f, k->soft_w = 0.6f, k->soft_h = 0.6f, k->damping_h = 1, k->damping_v = 1;
    tick(&w, 1);
    KLY_EXPECT(kly_v3_near(fwd(&w, c), kly_v3(0, 0, -1), 1e-5f)); /* centred */
    KlyQuat before = xf(&w, c)->rot;
    kly_get_mut(w.ecs, t, KlyTransform)->pos = kly_v3(1, 0.5f, -10); /* inside the dead zone */
    tick(&w, 1);
    KLY_EXPECT(fabsf(kly_quat_dot(before, xf(&w, c)->rot)) > 0.999999f);
    kly_get_mut(w.ecs, t, KlyTransform)->pos = kly_v3(12, 0, -10); /* way outside the soft zone */
    tick(&w, 1);
    KlyCameraState cs;
    KLY_REQUIRE(kly_camera_state(w.cams, c, &cs));
    KlyVec2 sp;
    KLY_REQUIRE(kly_camera_screen_point(&cs, 16.0f / 9.0f, kly_v3(12, 0, -10), &sp));
    KLY_EXPECT_NEAR(sp.x, 0.5 + 0.3, 2e-2); /* on the soft zone's edge (one damped step further in) */
    KLY_EXPECT(sp.x > 0.5f + 0.1f);
    KLY_EXPECT_NEAR(sp.y, 0.5, 1e-3); /* the horizon stays level */
    /* undamped, it lands on the dead zone's edge */
    k = kly_get_mut(w.ecs, c, KlyCamComposer);
    k->damping_h = 0, k->damping_v = 0;
    tick(&w, 1);
    KLY_REQUIRE(kly_camera_state(w.cams, c, &cs));
    KLY_REQUIRE(kly_camera_screen_point(&cs, 16.0f / 9.0f, kly_v3(12, 0, -10), &sp));
    KLY_EXPECT_NEAR(sp.x, 0.5 + 0.1, 2e-3);
    world_free(&w);
}

KLY_TEST(camera_group_framing_zooms_to_fit) {
    World w;
    world_init(&w);
    entity(&w, 0x31, kly_v3(-3, 0, -20));
    entity(&w, 0x32, kly_v3(3, 0, -20));
    KlyEntity g = entity(&w, 0x30, kly_v3(0, 0, 0));
    KlyCamTargetGroup *tg = kly_ensure(w.ecs, g, KlyCamTargetGroup);
    kly_vec_push(&tg->members, ((KlyCamGroupMember){ 0x31, 1, 1 }));
    kly_vec_push(&tg->members, ((KlyCamGroupMember){ 0x32, 1, 1 }));
    KlyEntity c = vcam(&w, 0x20, kly_v3(0, 0, 0), 10);
    kly_get_mut(w.ecs, c, KlyVirtualCamera)->look_at = 0x30;
    KlyCamGroupFraming *gf = kly_ensure(w.ecs, c, KlyCamGroupFraming);
    gf->size = 0.5f, gf->damping = 0;
    tick(&w, 1);
    /* radius 3 + 1 at 20 m filling half the screen height */
    float want = 2.0f * atanf(4.0f / (20.0f * 0.5f)) / DEG;
    KlyCameraState cs;
    KLY_REQUIRE(kly_camera_state(w.cams, c, &cs));
    KLY_EXPECT_NEAR(cs.fov_deg, want, 1e-3);
    KLY_EXPECT(kly_v3_near(fwd(&w, c), kly_v3(0, 0, -1), 1e-5f)); /* at the centre */
    world_free(&w);
}

/* ---- noise, impulses, confiners ---- */

KLY_TEST(camera_noise_is_deterministic_perlin) {
    for (int i = -5; i < 5; i++) KLY_EXPECT(kly_camera_noise(7, 0, (float)i) == 0.0f); /* zero on the lattice */
    float lo = 0, hi = 0;
    uint64_t h1 = 0, h2 = 0;
    for (int i = 0; i < 2000; i++) {
        float t = i * 0.0137f;
        float a = kly_camera_noise(7, 1, t), b = kly_camera_noise(7, 1, t), c = kly_camera_noise(8, 1, t);
        KLY_EXPECT(a == b);
        h1 = kly_hash_bytes(&a, 4, h1), h2 = kly_hash_bytes(&c, 4, h2);
        lo = fminf(lo, a), hi = fmaxf(hi, a);
    }
    KLY_EXPECT(h1 != h2); /* seeds give different streams */
    KLY_EXPECT(lo >= -1.0f && hi <= 1.0f && hi - lo > 0.5f);
    /* noise on a camera shakes it without drifting its damped state */
    World w;
    world_init(&w);
    KlyEntity c = vcam(&w, 0x20, kly_v3(1, 2, 3), 10);
    kly_set(w.ecs, c, KlyCamNoise, { .pos_amplitude = { 0.1f, 0.1f, 0 }, .pos_frequency = { 2, 3, 0 },
                                     .rot_amplitude = { 1, 1, 0 }, .rot_frequency = { 1, 1, 0 }, .amplitude_gain = 1,
                                     .frequency_gain = 1, .seed = 5 });
    float maxd = 0;
    for (int i = 0; i < 120; i++) {
        tick(&w, 1);
        maxd = fmaxf(maxd, kly_v3_dist(xf(&w, c)->pos, kly_v3(1, 2, 3)));
    }
    KLY_EXPECT(maxd > 0.01f && maxd < 0.2f);
    kly_get_mut(w.ecs, c, KlyCamNoise)->amplitude_gain = 0;
    tick(&w, 1);
    KLY_EXPECT(kly_v3_near(xf(&w, c)->pos, kly_v3(1, 2, 3), 1e-5f)); /* no drift */
    world_free(&w);
}

KLY_TEST(camera_impulse_source_and_listener) {
    World w;
    world_init(&w);
    KlyEntity src = entity(&w, 0x40, kly_v3(0, 0, 5));
    KlyCamImpulseSource *is = kly_ensure(w.ecs, src, KlyCamImpulseSource);
    is->velocity = kly_v3(0, 0.5f, 0), is->frequency = 0, is->duration = 0.5f, is->attack = 0, is->decay = 0;
    is->radius = 10, is->dissipation = 10;
    KlyEntity c = vcam(&w, 0x20, kly_v3(0, 0, 0), 10);
    kly_ensure(w.ecs, c, KlyCamImpulseListener);
    tick(&w, 1);
    KLY_EXPECT_NEAR(xf(&w, c)->pos.y, 0, 1e-6);
    KLY_EXPECT(kly_camera_impulse(w.ecs, src));
    tick(&w, 1);
    KLY_EXPECT_NEAR(xf(&w, c)->pos.y, 0.5, 1e-5); /* a bump, full strength within the radius */
    tick(&w, 40);
    KLY_EXPECT_NEAR(xf(&w, c)->pos.y, 0, 1e-6); /* over after 0.5 s */
    KLY_EXPECT(!kly_get(w.ecs, src, KlyCamImpulseSource)->active);
    /* far away: dissipated */
    kly_get_mut(w.ecs, c, KlyTransform)->pos = kly_v3(0, 0, -10); /* 15 m: half */
    tick(&w, 1);
    kly_camera_impulse(w.ecs, src);
    tick(&w, 1);
    KLY_EXPECT_NEAR(xf(&w, c)->pos.y, 0.25, 1e-4);
    world_free(&w);
}

KLY_TEST(camera_confiner_box_and_volume) {
    World w;
    world_init(&w);
    entity(&w, 0x10, kly_v3(20, 0, 0));
    KlyEntity c = vcam(&w, 0x20, kly_v3(0, 0, 0), 10);
    kly_get_mut(w.ecs, c, KlyVirtualCamera)->follow = 0x10;
    kly_set(w.ecs, c, KlyCamFollow, { .offset = { 0, 0, 5 }, .binding = KLY_CAM_BIND_WORLD });
    kly_set(w.ecs, c, KlyCamConfiner, { .shape = KLY_CAM_CONFINE_BOX, .min = { -5, -1, -5 }, .max = { 5, 3, 5 } });
    tick(&w, 1);
    KLY_EXPECT(kly_v3_near(xf(&w, c)->pos, kly_v3(5, 0, 5), 1e-5f));
    /* an oriented volume: a box turned 90 degrees, 2 x 10 m */
    KlyEntity vol = entity(&w, 0x50, kly_v3(0, 0, 0));
    kly_get_mut(w.ecs, vol, KlyTransform)->rot = kly_quat_axis_angle(kly_v3(0, 1, 0), 90 * DEG);
    kly_set(w.ecs, c, KlyCamConfiner, { .shape = KLY_CAM_CONFINE_VOLUME, .volume = 0x50, .half_extents = { 5, 5, 1 } });
    tick(&w, 1);
    KLY_EXPECT(kly_v3_near(xf(&w, c)->pos, kly_v3(1, 0, 5), 1e-4f));
    world_free(&w);
}

/* ---- brains ---- */

static KlyEntity brain(World *w, uint64_t guid) {
    KlyEntity b = entity(w, guid, kly_v3(0, 0, 0));
    KlyCameraBrain *br = kly_ensure(w->ecs, b, KlyCameraBrain);
    br->default_style = KLY_CAM_BLEND_LINEAR;
    br->default_time = 1.0f;
    return b;
}

KLY_TEST(camera_brain_priority_recency_and_blends) {
    World w;
    world_init(&w);
    KlyEntity a = vcam(&w, 0xa, kly_v3(0, 0, 0), 10);
    KlyEntity b = vcam(&w, 0xb, kly_v3(10, 0, 0), 5);
    KlyEntity br = brain(&w, 0xb0);
    tick(&w, 1);
    float blend;
    KLY_EXPECT(kly_camera_brain_live(w.cams, br, &blend) == a); /* highest priority, cut in */
    KLY_EXPECT(blend == 1.0f);
    KLY_EXPECT(kly_v3_near(xf(&w, br)->pos, kly_v3(0, 0, 0), 1e-6f));
    /* b's priority rises: linear blend over 1 s */
    kly_get_mut(w.ecs, b, KlyVirtualCamera)->priority = 20;
    tick(&w, 1);
    KLY_EXPECT(kly_camera_brain_live(w.cams, br, &blend) == b);
    tick(&w, 30);
    KLY_EXPECT_NEAR(xf(&w, br)->pos.x, 10.0 * 30 * DT, 1e-3);
    tick(&w, 30);
    KLY_EXPECT_NEAR(xf(&w, br)->pos.x, 10.0, 1e-4);
    /* a tie: the most recently activated wins */
    kly_get_mut(w.ecs, a, KlyVirtualCamera)->priority = 20; /* a changed priority now: more recent */
    tick(&w, 1);
    KLY_EXPECT(kly_camera_brain_live(w.cams, br, NULL) == a);
    kly_get_mut(w.ecs, b, KlyVirtualCamera)->enabled = false;
    tick(&w, 1);
    kly_get_mut(w.ecs, b, KlyVirtualCamera)->enabled = true; /* re-enabled: most recent again */
    tick(&w, 1);
    KLY_EXPECT(kly_camera_brain_live(w.cams, br, NULL) == b);
    /* a custom cut for b -> a */
    KlyCameraBrain *bb = kly_get_mut(w.ecs, br, KlyCameraBrain);
    kly_vec_push(&bb->blends, ((KlyCamBlendRule){ 0xb, 0xa, KLY_CAM_BLEND_CUT, 0, 0 }));
    uint32_t cuts = bb->cuts;
    tick(&w, 60);
    kly_get_mut(w.ecs, a, KlyVirtualCamera)->priority = 30;
    tick(&w, 1);
    KLY_EXPECT(kly_v3_near(xf(&w, br)->pos, kly_v3(0, 0, 0), 1e-5f));
    KLY_EXPECT_EQ_INT(kly_get(w.ecs, br, KlyCameraBrain)->cuts, cuts + 1);
    world_free(&w);
}

KLY_TEST(camera_brain_interrupted_blend_continues_from_a_snapshot) {
    World w;
    world_init(&w);
    vcam(&w, 0xa, kly_v3(0, 0, 0), 10);
    KlyEntity b = vcam(&w, 0xb, kly_v3(10, 0, 0), 5);
    KlyEntity c = vcam(&w, 0xc, kly_v3(0, 10, 0), 1);
    KlyEntity br = brain(&w, 0xb0);
    tick(&w, 1);
    kly_get_mut(w.ecs, b, KlyVirtualCamera)->priority = 20;
    tick(&w, 31); /* half way to b: x = 5 */
    KlyVec3 mid = xf(&w, br)->pos;
    KLY_EXPECT_NEAR(mid.x, 5.0, 0.01);
    kly_get_mut(w.ecs, c, KlyVirtualCamera)->priority = 30;
    tick(&w, 1);
    const KlyCameraBrain *bb = kly_get(w.ecs, br, KlyCameraBrain);
    KLY_EXPECT(bb->from_snapshot);
    /* from the frozen mid point towards c */
    KLY_EXPECT_NEAR(xf(&w, br)->pos.x, mid.x, 1e-4);
    tick(&w, 30);
    KlyVec3 p = xf(&w, br)->pos;
    KLY_EXPECT_NEAR(p.x, mid.x * 0.5, 0.01);
    KLY_EXPECT_NEAR(p.y, 5.0, 0.01);
    tick(&w, 31);
    KLY_EXPECT(kly_v3_near(xf(&w, br)->pos, kly_v3(0, 10, 0), 1e-4f));
    KLY_EXPECT(!kly_get(w.ecs, br, KlyCameraBrain)->from_snapshot);
    world_free(&w);
}

KLY_TEST(camera_brain_timeline_override_and_presentation) {
    World w;
    world_init(&w);
    vcam(&w, 0xa, kly_v3(0, 0, 0), 10);
    KlyEntity cut1 = vcam(&w, 0xc1, kly_v3(0, 4, 0), 0);
    KlyEntity cut2 = vcam(&w, 0xc2, kly_v3(8, 4, 0), 0);
    kly_get_mut(w.ecs, cut1, KlyVirtualCamera)->enabled = false; /* timeline-only cameras still update */
    (void)cut2;
    KlyEntity br = brain(&w, 0xb0);
    tick(&w, 1);
    KLY_REQUIRE(kly_camera_brain_override(w.ecs, br, 0xc1, 0xc2, 0.5f, 0.5f));
    tick(&w, 1);
    KLY_EXPECT(kly_v3_near(xf(&w, br)->pos, kly_v3(2, 2, 0), 1e-5f)); /* half of (4, 4, 0) over (0, 0, 0) */
    tick(&w, 1); /* the override lasts one tick */
    KLY_EXPECT(kly_v3_near(xf(&w, br)->pos, kly_v3(0, 0, 0), 1e-5f));
    /* presentation interpolates between the last two ticks */
    kly_camera_brain_override(w.ecs, br, 0xc2, 0, 0, 1);
    tick(&w, 1);
    KlyCameraState cs;
    KLY_REQUIRE(kly_camera_brain_present(w.cams, br, 0.25f, &cs));
    KLY_EXPECT(kly_v3_near(cs.pos, kly_v3(2, 1, 0), 1e-5f));
    world_free(&w);
}

/* with_rule: a per-state blend rule (explore -> aim over 1 s) overrides the 0.5 s default */
static void state_driven(bool with_rule) {
    World w;
    world_init(&w);
    KlyAnimGraph *g = kly_anim_graph_create("cams");
    uint32_t p = kly_anim_graph_add_param(g, "aim", KLY_ANIM_PARAM_BOOL, 0);
    uint32_t l = kly_anim_graph_add_layer(g, "Base", KLY_LAYER_OVERRIDE, 1);
    uint32_t m = kly_anim_graph_layer_machine(g, l);
    uint32_t s0 = kly_anim_graph_add_state(g, m, "explore", KLY_ANIM_NONE);
    uint32_t s1 = kly_anim_graph_add_state(g, m, "aim", KLY_ANIM_NONE);
    uint32_t t = kly_anim_graph_add_transition(g, l, s0, s1, &(KlyAnimTransitionDesc){ .duration = 0, .fixed_duration = true });
    kly_anim_graph_add_condition(g, t, p, KLY_COND_IF, 0);
    KLY_REQUIRE(kly_anim_graph_finish(g, NULL));
    kly_anim_library_add_graph(w.lib, 0x9a, g);
    KlyAnim *anim = kly_anim_create(&(KlyAnimDesc){ .ecs = w.ecs, .library = w.lib, .no_system = true });
    KlyEntity hero = entity(&w, 0x10, kly_v3(0, 0, 0));
    kly_ensure(w.ecs, hero, KlyAnimator)->graph = 0x9a;
    kly_animator_init(anim, hero);
    vcam(&w, 0xe1, kly_v3(0, 2, 6), 0);
    vcam(&w, 0xe2, kly_v3(1, 1.5f, 2), 0);
    KlyEntity sdc = vcam(&w, 0xd0, kly_v3(0, 0, 0), 10);
    KlyStateDrivenCamera *sd = kly_ensure(w.ecs, sdc, KlyStateDrivenCamera);
    sd->animator = 0x10;
    kly_vec_push(&sd->cameras, ((KlyCamStateCam){ kly_strdup("explore"), 0xe1 }));
    kly_vec_push(&sd->cameras, ((KlyCamStateCam){ kly_strdup("aim"), 0xe2 }));
    sd->blend_style = KLY_CAM_BLEND_LINEAR, sd->blend_time = 0.5f;
    if (with_rule) kly_vec_push(&sd->blends, ((KlyCamBlendRule){ 0xe1, 0xe2, KLY_CAM_BLEND_LINEAR, 1.0f, 0, 0 }));
    KlyEntity br = brain(&w, 0xb0);
    kly_anim_tick(anim, DT);
    tick(&w, 1);
    KLY_EXPECT(kly_camera_brain_live(w.cams, br, NULL) == sdc); /* children are managed, not offered */
    KLY_EXPECT(kly_v3_near(xf(&w, br)->pos, kly_v3(0, 2, 6), 1e-5f));
    kly_animator_set_bool(w.ecs, hero, "aim", true);
    kly_anim_tick(anim, DT);
    tick(&w, 1);
    KLY_EXPECT_EQ_U64(kly_get(w.ecs, sdc, KlyStateDrivenCamera)->live, 0xe2);
    for (int i = 0; i < 15; i++) kly_anim_tick(anim, DT), tick(&w, 1);
    KLY_EXPECT_NEAR(xf(&w, br)->pos.z, 6.0 + (2.0 - 6.0) * (with_rule ? 0.25 : 0.5), 1e-3);
    kly_anim_destroy(anim);
    world_free(&w);
}

KLY_TEST(camera_state_driven_camera_follows_animator_states) {
    state_driven(false);
    state_driven(true);
}

/* ---- frames: portals, relocation ---- */

KLY_TEST(camera_follows_a_target_through_a_portal_link) {
    World w;
    world_init(&w);
    /* the other frame is the main one turned 180 degrees and moved by (100, 0, 0) */
    KlyQuat r = kly_quat_axis_angle(kly_v3(0, 1, 0), 180 * DEG);
    w.link = (KlyPortalXf){ r, kly_v3(100, 0, 0) };
    w.linked = true;
    KlyEntity t = entity(&w, 0x10, kly_v3(0, 0, 0));
    KlyEntity c = vcam(&w, 0x20, kly_v3(0, 0, 0), 10);
    kly_get_mut(w.ecs, c, KlyVirtualCamera)->follow = 0x10;
    KlyCamThirdPerson *tp = kly_ensure(w.ecs, c, KlyCamThirdPerson);
    tp->shoulder = kly_v3(0, 1, 0), tp->arm = 0, tp->distance = 3, tp->collide = false, tp->damping = kly_v3(0, 0, 0);
    tick(&w, 1);
    KLY_EXPECT(kly_v3_near(xf(&w, c)->pos, kly_v3(0, 1, 3), 1e-5f));
    /* the target crosses: now in the other frame at local (0,0,0) -> main (100, 0, 0) turned */
    w.other[w.other_count++] = t;
    tick(&w, 1);
    KLY_EXPECT(kly_v3_near(xf(&w, c)->pos, kly_v3(100, 1, 3), 1e-4f)); /* still behind it, in its own frame */
    /* the camera crosses too: the runtime moves it and reports the transform */
    KlyPortalXf inv = kly_portal_xf_inverse(w.link);
    KlyTransform *ct = kly_get_mut(w.ecs, c, KlyTransform);
    ct->pos = kly_portal_xf_point(inv, ct->pos);
    ct->rot = kly_quat_norm(kly_quat_mul(inv.rot, ct->rot));
    w.other[w.other_count++] = c;
    kly_camera_on_relocate(w.cams, c, inv);
    tick(&w, 1);
    /* the yaw turned with it: still behind the target, no jump */
    KLY_EXPECT(kly_v3_near(xf(&w, c)->pos, kly_v3(0, 1, -3), 1e-4f));
    KLY_EXPECT_NEAR(fabsf(kly_get(w.ecs, c, KlyCamThirdPerson)->yaw), 180, 1e-2);
    world_free(&w);
}

KLY_TEST(camera_relocates_next_to_a_target_in_an_unrelated_frame) {
    World w;
    world_init(&w);
    KlyEntity t = entity(&w, 0x10, kly_v3(5, 0, 5));
    KlyEntity c = vcam(&w, 0x20, kly_v3(0, 0, 0), 10);
    kly_get_mut(w.ecs, c, KlyVirtualCamera)->follow = 0x10;
    kly_set(w.ecs, c, KlyCamFollow, { .offset = { 0, 2, 4 }, .binding = KLY_CAM_BIND_WORLD, .damping = { 1, 1, 1 } });
    KlyEntity br = brain(&w, 0xb0);
    tick(&w, 2);
    uint32_t cuts = kly_get(w.ecs, br, KlyCameraBrain)->cuts;
    /* a world shift: the target is somewhere unrelated */
    w.other[w.other_count++] = t;
    kly_get_mut(w.ecs, t, KlyTransform)->pos = kly_v3(-30, 0, 2);
    tick(&w, 1);
    KLY_EXPECT(in_other(&w, c) && in_other(&w, br)); /* both moved with it */
    KLY_EXPECT(kly_v3_near(xf(&w, c)->pos, kly_v3(-30, 2, 6), 1e-4f)); /* same offset, no damping (a cut) */
    KLY_EXPECT_EQ_INT(kly_get(w.ecs, br, KlyCameraBrain)->cuts, cuts + 1);
    KlyCameraState cs;
    KLY_REQUIRE(kly_camera_brain_present(w.cams, br, 0.5f, &cs));
    KLY_EXPECT(kly_v3_near(cs.pos, kly_v3(-30, 2, 6), 1e-4f)); /* never interpolated across the cut */
    world_free(&w);
}

/* ---- deoccluder, blend hints, attachments, paired worlds, framing options ---- */

#include "kly/portal.h"

/* A camera 10 m from its look-at target with a wall between: sphere casts
 * from the physics world's own context (no KlyCameraDesc.physics). */
static float deocclusion(KlyCamDeoccludeStrategy strategy, float wall_half_x, KlyVec3 *out) {
    KlyPhysics *phys = kly_physics_create(&(KlyPhysicsDesc){ 0 });
    World w;
    world_init(&w);
    w.pw = kly_physics_world_create(phys, &(KlyPhysicsWorldDesc){ 0 });
    kly_camera_destroy(w.cams);
    w.cams = kly_camera_create(&(KlyCameraDesc){ .ecs = w.ecs, .library = w.lib, .no_system = true,
                                                 .env = { .physics = test_physics, .user = &w } });
    entity(&w, 0x10, kly_v3(0, 1, 0));
    KlyEntity c = vcam(&w, 0x20, kly_v3(0, 1, 10), 10);
    kly_get_mut(w.ecs, c, KlyVirtualCamera)->look_at = 0x10;
    kly_ensure(w.ecs, c, KlyCamHardLookAt);
    KlyCamDeoccluder *d = kly_ensure(w.ecs, c, KlyCamDeoccluder);
    d->strategy = strategy, d->damping_into = 0, d->damping_out = 0;
    KlyShape *box = kly_physics_shape_box(phys, kly_v3(wall_half_x, 5, 0.5f));
    KlyBodyDesc bd = kly_physics_body_desc(box, KLY_MOTION_STATIC);
    bd.position = kly_v3(0, 1, 5);
    kly_physics_body_create(w.pw, &bd);
    kly_physics_world_step(w.pw);
    tick(&w, 2);
    *out = xf(&w, c)->pos;
    float facing = kly_v3_dot(fwd(&w, c), kly_v3_norm(kly_v3_sub(kly_v3(0, 1, 0), *out)));
    KLY_EXPECT(kly_get(w.ecs, c, KlyCamDeoccluder)->occluded);
    world_free(&w);
    kly_physics_shape_release(box);
    kly_physics_world_destroy(w.pw);
    kly_physics_destroy(phys);
    return facing;
}

KLY_TEST(camera_deoccluder_pulls_in_or_goes_around) {
    KlyVec3 p;
    /* pull forward: just in front of the wall's near face (z = 4.5), minus the radius */
    float facing = deocclusion(KLY_CAM_DEOCCLUDE_PULL_FORWARD, 5, &p);
    KLY_EXPECT(p.z > 4.0f && p.z < 4.5f);
    KLY_EXPECT_NEAR(p.x, 0, 1e-4);
    KLY_EXPECT_NEAR(facing, 1, 1e-4); /* still looking at the target */
    /* preserve height: a narrow wall is passed around at the same height and distance */
    facing = deocclusion(KLY_CAM_DEOCCLUDE_PRESERVE_HEIGHT, 0.8f, &p);
    KLY_EXPECT_NEAR(kly_v3_dist(p, kly_v3(0, 1, 0)), 10, 1e-3);
    KLY_EXPECT_NEAR(p.y, 1, 1e-4);
    KLY_EXPECT(fabsf(p.x) > 1.0f);
    KLY_EXPECT_NEAR(facing, 1, 1e-4);
}

KLY_TEST(camera_brain_blend_orbits_the_look_at_target) {
    for (int hint = 0; hint < 2; hint++) {
        World w;
        world_init(&w);
        entity(&w, 0x10, kly_v3(0, 0, 0));
        KlyEntity a = vcam(&w, 0x21, kly_v3(10, 0, 0), 10);
        KlyEntity b = vcam(&w, 0x22, kly_v3(0, 0, 10), 0);
        kly_get_mut(w.ecs, a, KlyVirtualCamera)->look_at = 0x10;
        kly_get_mut(w.ecs, b, KlyVirtualCamera)->look_at = 0x10;
        kly_ensure(w.ecs, a, KlyCamHardLookAt);
        kly_ensure(w.ecs, b, KlyCamHardLookAt);
        KlyEntity br = brain(&w, 0xb0);
        kly_get_mut(w.ecs, br, KlyCameraBrain)->default_hint = hint ? KLY_CAM_HINT_SPHERICAL : KLY_CAM_HINT_LINEAR;
        tick(&w, 1);
        kly_get_mut(w.ecs, b, KlyVirtualCamera)->priority = 20;
        tick(&w, 31); /* half way through the 1 s linear blend */
        float r = kly_v3_len(xf(&w, br)->pos);
        if (hint) {
            KLY_EXPECT_NEAR(r, 10, 1e-2); /* on the circle around the target */
            KlyVec3 to = kly_v3_norm(kly_v3_neg(xf(&w, br)->pos));
            KLY_EXPECT(kly_v3_dot(fwd(&w, br), to) > 0.9999f); /* and looking at it */
        } else {
            KLY_EXPECT(r < 7.2f); /* the straight line cuts the corner */
        }
        world_free(&w);
    }
}

KLY_TEST(camera_attached_cameras_turn_with_a_relocated_entity) {
    World w;
    world_init(&w);
    kly_portal_register(w.ecs);
    KlyEntity hero = entity(&w, 0x10, kly_v3(0, 0, 0));
    KlyEntity c = vcam(&w, 0x20, kly_v3(0, 0, 0), 10);
    kly_get_mut(w.ecs, c, KlyVirtualCamera)->follow = 0x10;
    kly_ensure(w.ecs, c, KlyCamThirdPerson)->yaw = 10;
    kly_add_id(w.ecs, c, kly_pair(KlyAttachedTo__kly_type, hero));
    KlyEntity loose = vcam(&w, 0x21, kly_v3(0, 0, 0), 0);
    kly_ensure(w.ecs, loose, KlyCamOrbital)->heading = 10;
    tick(&w, 1);
    KlyPortalXf xf90 = { kly_quat_axis_angle(kly_v3(0, 1, 0), 90 * DEG), { 0, 0, 0 } };
    kly_camera_on_relocate(w.cams, hero, xf90);
    KLY_EXPECT_NEAR(kly_get(w.ecs, c, KlyCamThirdPerson)->yaw, 100, 1e-3);   /* attached: turned */
    KLY_EXPECT_NEAR(kly_get(w.ecs, loose, KlyCamOrbital)->heading, 10, 0); /* unrelated: not */
    world_free(&w);
}

/* Paired worlds: the "other" frame is the main one moved by (100, 0, 0). */
static bool test_pair_xf(void *user, KlyEntity from, KlyEntity to, KlyPortalXf *out) {
    World *w = user;
    bool a = in_other(w, from), b = in_other(w, to);
    *out = (KlyPortalXf){ kly_quat_identity(), kly_v3(a == b ? 0 : a ? -100.0f : 100.0f, 0, 0) };
    return true;
}

KLY_TEST(camera_relocation_through_paired_worlds_keeps_blending) {
    World w;
    world_init(&w);
    KlyCameraEnv env = { .input = test_input, .frame_xf = test_frame_xf, .relocate = test_relocate,
                         .pair_xf = test_pair_xf, .user = &w };
    kly_camera_set_env(w.cams, &env);
    KlyEntity t = entity(&w, 0x10, kly_v3(5, 0, 5));
    KlyEntity c = vcam(&w, 0x20, kly_v3(0, 0, 0), 10);
    KlyVirtualCamera *v = kly_get_mut(w.ecs, c, KlyVirtualCamera);
    v->follow = 0x10, v->relocate_blend = true;
    kly_set(w.ecs, c, KlyCamFollow, { .offset = { 0, 2, 4 }, .binding = KLY_CAM_BIND_WORLD, .damping = { 1, 1, 1 } });
    KlyEntity br = brain(&w, 0xb0);
    kly_get_mut(w.ecs, br, KlyCameraBrain)->relocate_blend = true;
    tick(&w, 30);
    KlyVec3 before = xf(&w, c)->pos;
    uint32_t cuts = kly_get(w.ecs, br, KlyCameraBrain)->cuts;
    /* a world shift into the paired world: same place there */
    w.other[w.other_count++] = t;
    kly_get_mut(w.ecs, t, KlyTransform)->pos = kly_v3(106, 0, 5); /* (and a metre further on) */
    tick(&w, 1);
    KLY_EXPECT(in_other(&w, c) && in_other(&w, br));
    KlyVec3 after = xf(&w, c)->pos;
    /* still damped towards the target (no snap): a small step from the mapped position */
    KLY_EXPECT(kly_v3_dist(after, kly_v3_add(before, kly_v3(100, 0, 0))) < 0.3f);
    KLY_EXPECT(!kly_v3_near(after, kly_v3(106, 2, 9), 1e-1f)); /* a cut would sit at the offset */
    KLY_EXPECT_EQ_INT(kly_get(w.ecs, br, KlyCameraBrain)->cuts, cuts); /* no cut */
    world_free(&w);
}

KLY_TEST(camera_framing_transposer_rotation_options) {
    World w;
    world_init(&w);
    KlyEntity t = entity(&w, 0x10, kly_v3(0, 0, 0));
    kly_get_mut(w.ecs, t, KlyTransform)->rot = kly_quat_axis_angle(kly_v3(0, 1, 0), 90 * DEG);
    KlyEntity c = vcam(&w, 0x20, kly_v3(0, 0, 0), 10);
    kly_get_mut(w.ecs, c, KlyVirtualCamera)->follow = 0x10;
    KlyCamFraming *f = kly_ensure(w.ecs, c, KlyCamFraming);
    f->rotation = KLY_CAM_FRAMING_TARGET_YAW, f->yaw = 0, f->pitch = -30;
    tick(&w, 1);
    /* the target's heading (facing -X), looking down 30 degrees, the target centred 5 m ahead */
    KlyVec3 fw = fwd(&w, c);
    KLY_EXPECT(kly_v3_near(fw, kly_v3(-cosf(30 * DEG), -sinf(30 * DEG), 0), 1e-4f));
    KLY_EXPECT(kly_v3_near(kly_v3_add(xf(&w, c)->pos, kly_v3_scale(fw, 5)), kly_v3(0, 0, 0), 1e-3f));
    kly_get_mut(w.ecs, c, KlyCamFraming)->rotation = KLY_CAM_FRAMING_FIXED;
    tick(&w, 1);
    KLY_EXPECT(kly_v3_near(fwd(&w, c), kly_v3(0, -sinf(30 * DEG), -cosf(30 * DEG)), 1e-4f));
    world_free(&w);
}

KLY_TEST(camera_group_framing_fits_the_bounds) {
    World w;
    world_init(&w);
    entity(&w, 0x31, kly_v3(-3, 0, -20));
    entity(&w, 0x32, kly_v3(3, 0, -20));
    KlyEntity g = entity(&w, 0x30, kly_v3(0, 0, 0));
    KlyCamTargetGroup *tg = kly_ensure(w.ecs, g, KlyCamTargetGroup);
    kly_vec_push(&tg->members, ((KlyCamGroupMember){ 0x31, 1, 1 }));
    kly_vec_push(&tg->members, ((KlyCamGroupMember){ 0x32, 1, 1 }));
    KlyEntity c = vcam(&w, 0x20, kly_v3(0, 0, 0), 10);
    kly_get_mut(w.ecs, c, KlyVirtualCamera)->look_at = 0x30;
    KlyCamGroupFraming *gf = kly_ensure(w.ecs, c, KlyCamGroupFraming);
    gf->size = 0.5f, gf->damping = 0, gf->fit = KLY_CAM_FIT_BOX;
    tick(&w, 1);
    /* box x +-4 (members +-3, radius 1), nearest face 19 m away: the width (16:9) decides */
    float want = 2.0f * atanf((4.0f / (16.0f / 9.0f)) / (19.0f * 0.5f)) / DEG;
    KlyCameraState cs;
    KLY_REQUIRE(kly_camera_state(w.cams, c, &cs));
    KLY_EXPECT_NEAR(cs.fov_deg, want, 1e-3);
    /* the box's near corners project on the framed size */
    for (int k = 0; k < 2; k++) {
        KlyVec2 sp;
        KLY_REQUIRE(kly_camera_screen_point(&cs, 0, kly_v3(k ? 4.0f : -4.0f, 1, -19), &sp));
        KLY_EXPECT(fabsf(sp.x - 0.5f) <= 0.25f + 1e-4f && fabsf(sp.y - 0.5f) <= 0.25f + 1e-4f);
    }
    /* dolly: the distance that fits */
    kly_get_mut(w.ecs, c, KlyCamGroupFraming)->mode = KLY_CAM_GROUP_DOLLY;
    tick(&w, 1);
    float th = tanf(60 * 0.5f * DEG);
    float dz = 1 + (4.0f / (16.0f / 9.0f)) / (0.5f * th); /* centre to camera: the near face plus the fit */
    KLY_EXPECT_NEAR(kly_v3_dist(xf(&w, c)->pos, kly_v3(0, 0, -20)), dz, 1e-2);
    world_free(&w);
}

/* ---- deoccluder options (Cinemachine's) and blend hints without a look-at target ---- */

KLY_TAG(TestFoliage)
KLY_TAG_IMPL(TestFoliage)

typedef struct DeoScene {
    KlyPhysics *phys;
    World w;
    KlyEntity cam, wall_e;
    KlyBodyId wall;
    KlyShape *box;
} DeoScene;

/* Target at (0, 1, 0), camera at (0, 1, 10) looking at it, a wide wall
 * (an entity, its body's user data) centred at z = wall_z. */
static void deo_scene(DeoScene *d, float wall_z) {
    memset(d, 0, sizeof *d);
    d->phys = kly_physics_create(&(KlyPhysicsDesc){ 0 });
    world_init(&d->w);
    kly_register(d->w.ecs, TestFoliage);
    d->w.pw = kly_physics_world_create(d->phys, &(KlyPhysicsWorldDesc){ 0 });
    kly_camera_destroy(d->w.cams);
    d->w.cams = kly_camera_create(&(KlyCameraDesc){ .ecs = d->w.ecs, .library = d->w.lib, .no_system = true,
                                                    .env = { .physics = test_physics, .user = &d->w } });
    entity(&d->w, 0x10, kly_v3(0, 1, 0));
    d->cam = vcam(&d->w, 0x20, kly_v3(0, 1, 10), 10);
    kly_get_mut(d->w.ecs, d->cam, KlyVirtualCamera)->look_at = 0x10;
    kly_ensure(d->w.ecs, d->cam, KlyCamHardLookAt);
    KlyCamDeoccluder *dc = kly_ensure(d->w.ecs, d->cam, KlyCamDeoccluder);
    dc->damping_into = 0, dc->damping_out = 0;
    d->wall_e = entity(&d->w, 0x30, kly_v3(0, 1, wall_z));
    d->box = kly_physics_shape_box(d->phys, kly_v3(5, 5, 0.25f));
    KlyBodyDesc bd = kly_physics_body_desc(d->box, KLY_MOTION_STATIC);
    bd.position = kly_v3(0, 1, wall_z);
    bd.user_data = d->wall_e;
    d->wall = kly_physics_body_create(d->w.pw, &bd);
    kly_physics_world_step(d->w.pw);
}

static void deo_free(DeoScene *d) {
    world_free(&d->w);
    kly_physics_shape_release(d->box);
    kly_physics_world_destroy(d->w.pw);
    kly_physics_destroy(d->phys);
}

static KlyCamDeoccluder *deo(DeoScene *d) { return kly_get_mut(d->w.ecs, d->cam, KlyCamDeoccluder); }
static float cam_z(DeoScene *d) { return xf(&d->w, d->cam)->pos.z; }

KLY_TEST(camera_deoccluder_minimum_occlusion_time_and_detect_only) {
    DeoScene d;
    deo_scene(&d, 5);
    deo(&d)->min_occlusion_time = 0.5f;
    tick(&d.w, 10); /* blocked, but not long enough */
    KLY_EXPECT(deo(&d)->blocked);
    KLY_EXPECT(!deo(&d)->occluded);
    KLY_EXPECT_NEAR(cam_z(&d), 10, 1e-4);
    tick(&d.w, 25); /* 35 ticks: past 0.5 s */
    KLY_EXPECT(deo(&d)->occluded);
    KLY_EXPECT(cam_z(&d) < 5);
    deo_free(&d);
    /* detect only: reported, never avoided */
    deo_scene(&d, 5);
    deo(&d)->detect_only = true;
    tick(&d.w, 3);
    KLY_EXPECT(deo(&d)->blocked && deo(&d)->occluded);
    KLY_EXPECT_NEAR(cam_z(&d), 10, 1e-4);
    deo_free(&d);
}

KLY_TEST(camera_deoccluder_ignores_tags_layers_near_and_far_obstacles) {
    for (int variant = 0; variant < 5; variant++) {
        DeoScene d;
        /* variants 2: the wall right behind the target; 3: far out, near the camera */
        deo_scene(&d, variant == 2 ? 0.8f : variant == 3 ? 8.0f : 5.0f);
        KlyCamDeoccluder *dc = deo(&d);
        if (variant == 0) {
            kly_add(d.w.ecs, d.wall_e, TestFoliage);
            dc = deo(&d);
            dc->ignore_tag = kly_strdup("TestFoliage");
        } else if (variant == 1) {
            dc->ignore_layers = KLY_LAYER_BIT(KLY_LAYER_STATIC);
        } else if (variant == 2) {
            dc->min_target_distance = 1.5f;
        } else if (variant == 3) {
            dc->distance_limit = 6.0f;
        }
        tick(&d.w, 3);
        if (variant < 4) {
            KLY_EXPECT(!deo(&d)->blocked);
            KLY_EXPECT_NEAR(cam_z(&d), 10, 1e-4);
        } else { /* the same wall without options blocks */
            KLY_EXPECT(deo(&d)->blocked && deo(&d)->occluded);
            KLY_EXPECT(cam_z(&d) < 5);
        }
        deo_free(&d);
    }
    /* the tag on an ancestor (a prefab root) counts; dozens of ignored
     * leaves in front don't hide the wall behind them */
    {
        DeoScene d;
        deo_scene(&d, 5);
        KlyEntity root = entity(&d.w, 0x31, kly_v3(0, 1, 5));
        kly_add(d.w.ecs, root, TestFoliage);
        kly_add_id(d.w.ecs, d.wall_e, kly_pair(KLY_ID(ChildOf), root));
        deo(&d)->ignore_tag = kly_strdup("TestFoliage");
        tick(&d.w, 3);
        KLY_EXPECT(!deo(&d)->blocked);
        deo_free(&d);
        deo_scene(&d, 8); /* the wall near the camera, 24 tagged leaves between it and the target */
        KlyShape *leaf = kly_physics_shape_box(d.phys, kly_v3(5, 5, 0.02f));
        for (int i = 0; i < 24; i++) {
            KlyEntity le = entity(&d.w, 0x100 + (uint64_t)i, kly_v3(0, 1, 2.0f + 0.2f * (float)i));
            kly_add(d.w.ecs, le, TestFoliage);
            KlyBodyDesc bd = kly_physics_body_desc(leaf, KLY_MOTION_STATIC);
            bd.position = kly_v3(0, 1, 2.0f + 0.2f * (float)i);
            bd.user_data = le;
            kly_physics_body_create(d.w.pw, &bd);
        }
        kly_physics_shape_release(leaf);
        kly_physics_world_step(d.w.pw);
        deo(&d)->ignore_tag = kly_strdup("TestFoliage");
        tick(&d.w, 3);
        KLY_EXPECT(deo(&d)->blocked); /* the wall at z = 8, behind the 24 leaves as seen from the target */
        deo_free(&d);
    }
    /* without the options, the near and the far wall block too */
    for (int variant = 0; variant < 2; variant++) {
        DeoScene d;
        deo_scene(&d, variant ? 8.0f : 0.8f);
        tick(&d.w, 3);
        KLY_EXPECT(deo(&d)->blocked);
        deo_free(&d);
    }
}

KLY_TEST(camera_deoccluder_smoothing_holds_the_nearest_position) {
    for (int smooth = 0; smooth < 2; smooth++) {
        DeoScene d;
        deo_scene(&d, 5);
        deo(&d)->smoothing_time = smooth ? 0.5f : 0.0f;
        tick(&d.w, 3);
        float in = cam_z(&d);
        KLY_EXPECT(in < 5);
        kly_physics_body_destroy(d.w.pw, d.wall);
        kly_physics_world_step(d.w.pw);
        tick(&d.w, 10); /* 0.17 s after the obstacle went */
        KLY_EXPECT(!deo(&d)->blocked);
        if (smooth) KLY_EXPECT_NEAR(cam_z(&d), in, 1e-4);
        else KLY_EXPECT_NEAR(cam_z(&d), 10, 1e-4);
        tick(&d.w, 30); /* past the hold */
        KLY_EXPECT_NEAR(cam_z(&d), 10, 1e-4);
        deo_free(&d);
    }
}

/* Blends between cameras without look-at targets: spherical around the
 * other camera's target or the brain's last target, or around points
 * along the cameras' forward axes. */
static KlyEntity looker(World *w, uint64_t guid, KlyVec3 pos, KlyVec3 dir) {
    KlyEntity c = vcam(w, guid, pos, 0);
    kly_get_mut(w->ecs, c, KlyTransform)->rot = kly_quat_look_rotation(dir, kly_v3(0, 1, 0));
    return c;
}

KLY_TEST(camera_blend_hints_without_a_look_at_target) {
    for (int mode = 0; mode < 2; mode++) {
        World w;
        world_init(&w);
        entity(&w, 0x10, kly_v3(0, 0, 0));
        KlyEntity c0 = vcam(&w, 0x21, kly_v3(10, 0, 0), 10);
        kly_get_mut(w.ecs, c0, KlyVirtualCamera)->look_at = 0x10;
        kly_ensure(w.ecs, c0, KlyCamHardLookAt);
        /* b: no target, looking along -X (its forward point at 10 m is (-10, 0, 10)) */
        KlyEntity b = looker(&w, 0x22, kly_v3(0, 0, 10), kly_v3(-1, 0, 0));
        KlyEntity br = brain(&w, 0xb0);
        KlyCameraBrain *bc = kly_get_mut(w.ecs, br, KlyCameraBrain);
        bc->default_hint = KLY_CAM_HINT_SPHERICAL;
        bc->hint_pivot = mode ? KLY_CAM_PIVOT_FORWARD : KLY_CAM_PIVOT_PREVIOUS_TARGET;
        tick(&w, 1);
        KLY_EXPECT_EQ_U64(kly_get(w.ecs, br, KlyCameraBrain)->last_target, 0x10);
        kly_get_mut(w.ecs, b, KlyVirtualCamera)->priority = 20;
        tick(&w, 31);
        float r = kly_v3_len(xf(&w, br)->pos);
        if (!mode) KLY_EXPECT_NEAR(r, 10, 1e-2); /* b pivots on c0's target */
        else KLY_EXPECT(fabsf(r - 10) > 0.5f);   /* the pivot moves towards b's forward point */
        tick(&w, 40); /* done */
        KLY_EXPECT(kly_v3_near(xf(&w, br)->pos, kly_v3(0, 0, 10), 1e-4f));
        /* d: no target either; previous-target mode pivots on the brain's last target */
        KlyEntity dcam = looker(&w, 0x23, kly_v3(-10, 0, 0), kly_v3(1, 0, 0));
        kly_get_mut(w.ecs, dcam, KlyVirtualCamera)->priority = 30;
        tick(&w, 31);
        r = kly_v3_len(xf(&w, br)->pos);
        if (!mode) KLY_EXPECT_NEAR(r, 10, 1e-2);
        else KLY_EXPECT(fabsf(r - 10) > 0.5f);
        world_free(&w);
    }
}
