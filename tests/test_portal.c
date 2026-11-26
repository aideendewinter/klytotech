/* Portal tests: frame math, the swept centre test, links and their files,
 * traversal across zones and worlds (with and without physics), moving
 * portals, deterministic ordering and streaming inputs. */
#include "kly_test.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/portal.h"
#include "kly/render_view.h"

#include <stdio.h>

#define DT (1.0f / 60.0f)

static bool v3_near(KlyVec3 a, KlyVec3 b, float eps) { return kly_v3_near(a, b, eps); }

/* A 2 x 3 m door: right +X, up +Y, so the mesh-space normal is +Z. */
static KlyPortalFace door(void) {
    return (KlyPortalFace){ { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 1.0f, 1.5f } };
}

static KlyTransform xf_at(KlyVec3 p, KlyQuat r) { return (KlyTransform){ p, r, { 1, 1, 1 } }; }

/* ---- frame math ------------------------------------------------------------- */

KLY_TEST(portal_frame_axes_follow_face) {
    KlyPortalFace f = door();
    KlyPortalFrame fr = kly_portal_frame_from(xf_at(kly_v3(3, 1, 2), kly_quat_identity()), &f);
    /* Local -Z is the outward normal (+Z here), +Y the up axis. */
    KLY_EXPECT(v3_near(kly_portal_xf_dir(fr.pose, kly_v3(0, 0, -1)), kly_v3(0, 0, 1), 1e-6f));
    KLY_EXPECT(v3_near(kly_portal_xf_dir(fr.pose, kly_v3(0, 1, 0)), kly_v3(0, 1, 0), 1e-6f));
    KLY_EXPECT(v3_near(fr.pose.pos, kly_v3(3, 1, 2), 0));
    KLY_EXPECT_NEAR(fr.half_extents.x, 1.0, 0);
    KLY_EXPECT_NEAR(fr.half_extents.y, 1.5, 0);
    /* Scale folds into the extents, the pose stays rigid. */
    KlyTransform t = xf_at(kly_v3(0, 0, 0), kly_quat_axis_angle(kly_v3(0, 1, 0), 0.5f));
    t.scale = kly_v3(2, 3, 1);
    fr = kly_portal_frame_from(t, &f);
    KLY_EXPECT_NEAR(fr.half_extents.x, 2.0, 1e-6);
    KLY_EXPECT_NEAR(fr.half_extents.y, 4.5, 1e-6);
    KLY_EXPECT_NEAR(kly_quat_dot(fr.pose.rot, fr.pose.rot), 1.0, 1e-6);
}

KLY_TEST(portal_link_xf_matches_render_view) {
    KlyPortalXf a = { kly_quat_axis_angle(kly_v3(0, 1, 0), 0.3f), { 4, 1, -2 } };
    KlyPortalXf b = { kly_quat_norm(kly_quat_mul(kly_quat_axis_angle(kly_v3(0, 1, 0), 2.0f),
                                                 kly_quat_axis_angle(kly_v3(1, 0, 0), 0.2f))), { -7, 3, 9 } };
    KlyPortalXf l = kly_portal_link_xf(a, b);
    KlyMat4 m = kly_portal_link_transform(kly_portal_xf_matrix(a), kly_portal_xf_matrix(b));
    KLY_EXPECT(kly_mat4_near(kly_portal_xf_matrix(l), m, 1e-5f));
    /* A point in front of A (local -Z) maps behind B; one behind A (just
     * crossed) comes out in front of B. */
    KlyVec3 front_a = kly_portal_xf_point(a, kly_v3(0.2f, 0.5f, -1));
    KlyVec3 lb = kly_portal_xf_point(kly_portal_xf_inverse(b), kly_portal_xf_point(l, front_a));
    KLY_EXPECT(v3_near(lb, kly_v3(-0.2f, 0.5f, 1), 1e-5f));
    KlyVec3 behind_a = kly_portal_xf_point(a, kly_v3(0, 0, 0.5f));
    lb = kly_portal_xf_point(kly_portal_xf_inverse(b), kly_portal_xf_point(l, behind_a));
    KLY_EXPECT(lb.z < 0);
    /* Round trip through the partner's link is the identity. */
    KlyPortalXf back = kly_portal_xf_mul(kly_portal_link_xf(b, a), l);
    KLY_EXPECT(v3_near(kly_portal_xf_point(back, kly_v3(1, 2, 3)), kly_v3(1, 2, 3), 1e-4f));
}

/* ---- the swept centre test --------------------------------------------------- */

/* Portal at the origin facing +Z (front = z > 0 in zone space). */
static KlyPortalFrame frame_at(float z) {
    KlyPortalFace f = door();
    return kly_portal_frame_from(xf_at(kly_v3(0, 0, z), kly_quat_identity()), &f);
}

KLY_TEST(portal_sweep_edge_cases) {
    KlyPortalFrame f = frame_at(0);
    float t = -1;
    KLY_EXPECT(kly_portal_sweep(&f, &f, kly_v3(0, 0, 1), kly_v3(0, 0, -1), &t));
    KLY_EXPECT_NEAR(t, 0.5, 1e-6);
    /* High speed: one step from 500 m in front to 500 m behind still hits. */
    KLY_EXPECT(kly_portal_sweep(&f, &f, kly_v3(0.5f, 0, 500), kly_v3(0.5f, 0, -500), &t));
    /* Grazing: moving along the plane never crosses. */
    KLY_EXPECT(!kly_portal_sweep(&f, &f, kly_v3(-0.5f, 0, 0), kly_v3(0.5f, 0, 0), &t));
    /* Ending exactly on the plane is not a crossing; leaving it backwards is. */
    KLY_EXPECT(!kly_portal_sweep(&f, &f, kly_v3(0, 0, 1), kly_v3(0, 0, 0), &t));
    KLY_EXPECT(kly_portal_sweep(&f, &f, kly_v3(0, 0, 0), kly_v3(0, 0, -0.1f), &t));
    KLY_EXPECT_NEAR(t, 0.0, 0);
    /* Outside the rectangle (x beyond 1, y beyond 1.5), and on its edge. */
    KLY_EXPECT(!kly_portal_sweep(&f, &f, kly_v3(1.01f, 0, 1), kly_v3(1.01f, 0, -1), &t));
    KLY_EXPECT(!kly_portal_sweep(&f, &f, kly_v3(0, -1.6f, 1), kly_v3(0, -1.6f, -1), &t));
    KLY_EXPECT(kly_portal_sweep(&f, &f, kly_v3(1, 1.5f, 1), kly_v3(1, 1.5f, -1), &t));
    /* Diagonal through the rectangle although both ends are outside it. */
    KLY_EXPECT(kly_portal_sweep(&f, &f, kly_v3(3, 0, 2), kly_v3(-3, 0, -2), &t));
    /* Backwards (from behind to the front) does nothing. */
    KLY_EXPECT(!kly_portal_sweep(&f, &f, kly_v3(0, 0, -1), kly_v3(0, 0, 1), &t));
    /* Staying in front or behind. */
    KLY_EXPECT(!kly_portal_sweep(&f, &f, kly_v3(0, 0, 2), kly_v3(0, 0, 1), &t));
    KLY_EXPECT(!kly_portal_sweep(&f, &f, kly_v3(0, 0, -2), kly_v3(0, 0, -1), &t));
}

KLY_TEST(portal_sweep_moving_portal) {
    /* A standing point; the portal moves from z = -1 (point in front) to
     * z = +1 (point behind): the portal swept over it. */
    KlyPortalFrame f0 = frame_at(-1), f1 = frame_at(1);
    float t;
    KLY_EXPECT(kly_portal_sweep(&f0, &f1, kly_v3(0, 0, 0), kly_v3(0, 0, 0), &t));
    KLY_EXPECT_NEAR(t, 0.5, 1e-6);
    /* Moving away from the point never crosses it. */
    KLY_EXPECT(!kly_portal_sweep(&f1, &f0, kly_v3(0, 0, 0), kly_v3(0, 0, 0), &t));
    /* Point and portal moving together: no relative motion. */
    KLY_EXPECT(!kly_portal_sweep(&f0, &f1, kly_v3(0, 0, 0), kly_v3(0, 0, 2), &t));
    /* A turning portal: rotated 90 degrees, the point ends up to the side. */
    KlyPortalFace d = door();
    KlyPortalFrame turned = kly_portal_frame_from(xf_at(kly_v3(0, 0, 0), kly_quat_axis_angle(kly_v3(0, 1, 0), 1.5707964f)), &d);
    KlyPortalFrame here = frame_at(0);
    KLY_EXPECT(!kly_portal_sweep(&here, &turned, kly_v3(0, 0, 0.5f), kly_v3(0, 0, 0.5f), &t));
}

/* ---- scenes ---------------------------------------------------------------------- */

typedef struct Scene {
    KlyEcs *ecs;
    KlyProject *project;
    KlyWorld *main, *out;
    KlyZoneKey hall, far_room, field;
    KlyPortalSystem *sys;
    KlyPhysicsEcs *phys[2];
    uint32_t crossed;
    KlyPortalCrossing last;
} Scene;

static KlyPhysicsEcs *scene_physics(void *user, KlyWorld *w) {
    Scene *s = user;
    return w == s->main ? s->phys[0] : (w == s->out ? s->phys[1] : NULL);
}

static void scene_cross(void *user, const KlyPortalCrossing *c) {
    Scene *s = user;
    s->crossed++;
    s->last = *c;
}

static KlyZoneKey zone(KlyWorld *w, KlyIVec3 cell) {
    KlyZoneKey k = 0;
    KLY_CHECK(kly_world_zone_create(w, &cell, 1, NULL, &k));
    return k;
}

static void scene_init(Scene *s) {
    memset(s, 0, sizeof *s);
    s->ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    s->project = kly_project_create(&(KlyProjectDesc){ .name = "Portals", .ecs = s->ecs });
    s->main = kly_project_world_create(s->project, &(KlyWorldDesc){ .key = "Main" });
    s->out = kly_project_world_create(s->project, &(KlyWorldDesc){ .key = "Outdoors" });
    s->hall = zone(s->main, kly_iv3(0, 0, 0));
    s->far_room = zone(s->main, kly_iv3(10, 0, 0));
    s->field = zone(s->out, kly_iv3(3, 0, -2));
    s->sys = kly_portal_system_create(&(KlyPortalSystemDesc){ .project = s->project, .physics = scene_physics,
                                                              .on_cross = scene_cross, .user = s });
}

static void scene_free(Scene *s) {
    kly_portal_system_destroy(s->sys);
    kly_project_destroy(s->project);
    kly_ecs_destroy(s->ecs);
}

static KlyWorld *world_of(Scene *s, KlyZoneKey z) {
    KlyWorld *w = NULL;
    kly_project_zone_resolve(s->project, z, &w);
    return w;
}

static void place(Scene *s, KlyEntity e, KlyZoneKey z, KlyTransform t) {
    KlyWorld *w = world_of(s, z);
    kly_set_id(s->ecs, e, KLY_ID(KlyTransform), &t);
    kly_add_id(s->ecs, e, kly_pair(KLY_ID(InZone), kly_world_zone_entity(w, z)));
    kly_add_id(s->ecs, e, kly_pair(KLY_ID(InWorld), kly_world_entity(w)));
}

static KlyEntity portal(Scene *s, uint64_t guid, KlyZoneKey z, KlyTransform t) {
    KlyEntity e = kly_entity_new(s->ecs);
    kly_entity_set_guid(s->ecs, e, guid);
    place(s, e, z, t);
    KlyPortalFace f = door();
    kly_portal_set_face(s->ecs, e, &f);
    return e;
}

static KlyEntity traveller(Scene *s, uint64_t guid, KlyZoneKey z, KlyVec3 pos, KlyVec3 vel) {
    KlyEntity e = kly_entity_new(s->ecs);
    if (guid) kly_entity_set_guid(s->ecs, e, guid);
    place(s, e, z, xf_at(pos, kly_quat_identity()));
    kly_set(s->ecs, e, KlyPortalTraveller, { .linear_velocity = vel });
    return e;
}

static const KlyTransform *tr(Scene *s, KlyEntity e) { return kly_get(s->ecs, e, KlyTransform); }

static KlyEntity zone_of(Scene *s, KlyEntity e) { return kly_target(s->ecs, e, KLY_ID(InZone), 0); }

/* Moves travellers by their velocity, then runs the portal step. */
static uint32_t tick(Scene *s, const KlyEntity *es, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        KlyTransform *t = kly_get_mut(s->ecs, es[i], KlyTransform);
        const KlyPortalTraveller *tv = kly_get(s->ecs, es[i], KlyPortalTraveller);
        t->pos = kly_v3_add(t->pos, kly_v3_scale(tv->linear_velocity, DT));
    }
    return kly_portal_step(s->sys);
}

/* A in the hall at (64, 1, 64) facing +Z; B in the Outdoors field at
 * (10, 1, 20) facing -X (turned 90 degrees about Y... mesh normal +Z
 * rotated by -90 degrees gives -X). */
static void link_hall_field(Scene *s, KlyEntity *a, KlyEntity *b, uint32_t flags) {
    *a = portal(s, 0xa000, s->hall, xf_at(kly_v3(64, 1, 64), kly_quat_identity()));
    *b = portal(s, 0xb000, s->field, xf_at(kly_v3(10, 1, 20), kly_quat_axis_angle(kly_v3(0, 1, 0), -1.5707964f)));
    KLY_CHECK(kly_portal_link(s->sys, *a, *b, flags));
}

/* ---- links ------------------------------------------------------------------------ */

KLY_TEST(portal_link_edges_and_mirrors) {
    Scene s;
    scene_init(&s);
    KlyEntity a, b;
    link_hall_field(&s, &a, &b, 0);
    KLY_EXPECT_EQ_INT(kly_portal_link_count(s.sys), 1);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(s.project, s.hall, s.field), KLY_EDGE_LOD);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(s.project, s.field, s.hall), KLY_EDGE_LOD);
    const KlyPortal *pa = kly_get(s.ecs, a, KlyPortal);
    KLY_EXPECT_EQ_U64(pa->link, 0xb000);
    KLY_EXPECT_EQ_INT(pa->link_flags, KLY_PORTAL_LINKED | KLY_PORTAL_SOURCE);
    KLY_EXPECT_EQ_INT(kly_portal_count(s.sys), 2);
    const KlyPortalInfo *ia = kly_portal_find(s.sys, 0xa000);
    KLY_REQUIRE(ia && ia->active);
    KLY_EXPECT(ia->world == s.main && ia->zone.key == s.hall);
    /* The render snapshot: both ends, sorted by GUID, with their links. */
    uint32_t ns;
    const KlyPortalSurface *ps = kly_portal_surfaces(s.sys, &ns);
    KLY_REQUIRE(ns == 2);
    KLY_EXPECT_EQ_U64(ps[0].guid, 0xa000);
    KLY_EXPECT_EQ_U64(ps[1].partner, 0xa000);
    KLY_EXPECT(ps[1].world == s.out && kly_iv3_eq(ps[1].anchor, kly_iv3(3, 0, -2)));
    KLY_EXPECT(kly_iv3_eq(ps[0].cell_size, kly_world_cell_size(s.main)));
    KLY_EXPECT(kly_mat4_near(kly_portal_xf_matrix(ps[0].link), kly_portal_xf_matrix(ia->link), 0));
    KLY_EXPECT(v3_near(kly_portal_rebase(ps[0].cell_size, kly_iv3(1, 0, -1), kly_iv3(0, 0, 0)), kly_v3(128, 0, -128), 0));
    /* Each portal links at most once; a portal never links to itself. */
    KlyEntity c = portal(&s, 0xc000, s.far_room, xf_at(kly_v3(5, 1, 5), kly_quat_identity()));
    KLY_EXPECT(!kly_portal_link(s.sys, a, c, 0));
    KLY_EXPECT(!kly_portal_link(s.sys, c, c, 0));
    KLY_EXPECT(kly_portal_unlink(s.sys, 0xb000));
    KLY_EXPECT(!kly_portal_unlink(s.sys, 0xb000));
    KLY_EXPECT_EQ_INT(kly_project_edge_level(s.project, s.hall, s.field), KLY_EDGE_NONE);
    KLY_EXPECT_EQ_INT(kly_get(s.ecs, a, KlyPortal)->link_flags, 0);
    KLY_EXPECT_EQ_INT(kly_portal_count(s.sys), 0);
    /* One-way: the edge goes source -> destination only. */
    KLY_EXPECT(kly_portal_link(s.sys, c, a, KLY_PORTAL_ONE_WAY));
    KLY_EXPECT_EQ_INT(kly_project_edge_level(s.project, s.far_room, s.hall), KLY_EDGE_LOD);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(s.project, s.hall, s.far_room), KLY_EDGE_NONE);
    KlyPortalLink l;
    KLY_REQUIRE(kly_portal_find_link(s.sys, 0xa000, &l));
    KLY_EXPECT_EQ_U64(l.a, 0xc000); /* the source stays first */
    KLY_EXPECT_EQ_INT(kly_get(s.ecs, a, KlyPortal)->link_flags, KLY_PORTAL_LINKED | KLY_PORTAL_ONE_WAY);
    scene_free(&s);
    /* The system removed its edges on destroy (checked through a fresh one). */
}

KLY_TEST(portal_link_files_round_trip) {
    Scene s;
    scene_init(&s);
    KlyEntity a, b;
    link_hall_field(&s, &a, &b, 0);
    KlyEntity c = portal(&s, 0xc000, s.hall, xf_at(kly_v3(10, 1, 10), kly_quat_identity()));
    KlyEntity d = portal(&s, 0xd000, s.far_room, xf_at(kly_v3(5, 1, 5), kly_quat_identity()));
    KLY_REQUIRE(kly_portal_link(s.sys, d, c, KLY_PORTAL_ONE_WAY));
    KlyStrBuf world = { 0 }, links = { 0 };
    kly_world_write_kworld(s.main, &world);
    kly_project_write_links(s.project, &links);
    /* In-world links go to the .kworld, cross-world ones to links.klinks. */
    KLY_EXPECT(strstr(kly_sb_cstr(&world), "zone-a=\"w:Main/x+0010.y+0000.z+0000\"") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&world), "one-way=#true") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&world), "w:Outdoors") == NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&links), "zone-b=\"w:Outdoors/x+0003.y+0000.z-0002\"") != NULL);
    /* Rewriting after an unrelated edit gives the same bytes. */
    KLY_REQUIRE(kly_portal_unlink(s.sys, 0xc000));
    KLY_REQUIRE(kly_portal_link(s.sys, d, c, KLY_PORTAL_ONE_WAY));
    KlyStrBuf world2 = { 0 };
    kly_world_write_kworld(s.main, &world2);
    KLY_EXPECT_STR(kly_sb_cstr(&world2), kly_sb_cstr(&world));

    /* Save, load into a new project, and the links (and edges) come back. */
    char root[512];
    snprintf(root, sizeof root, "%s/portal_links", kly_test_tmpdir());
    KLY_REQUIRE(kly_project_save(s.project, root));
    KlyEcs *ecs2 = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyStrBuf err = { 0 };
    KlyProject *p2 = kly_project_load(root, ecs2, &err);
    KLY_REQUIRE(p2);
    KlyPortalSystem *sys2 = kly_portal_system_create(&(KlyPortalSystemDesc){ .project = p2 });
    KLY_EXPECT_EQ_INT(kly_portal_link_count(sys2), 2);
    KlyPortalLink l0 = kly_portal_link_at(sys2, 0), l1 = kly_portal_link_at(sys2, 1);
    KLY_EXPECT_EQ_U64(l0.a, 0xa000);
    KLY_EXPECT_EQ_U64(l0.b, 0xb000);
    KLY_EXPECT_EQ_U64(l0.zone_b, s.field);
    KLY_EXPECT_EQ_U64(l1.a, 0xd000);
    KLY_EXPECT_EQ_INT(l1.flags, KLY_PORTAL_ONE_WAY);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p2, s.hall, s.field), KLY_EDGE_LOD);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p2, s.far_room, s.hall), KLY_EDGE_LOD);
    /* Writing again reproduces the files exactly. */
    KlyStrBuf world3 = { 0 }, links3 = { 0 };
    kly_world_write_kworld(kly_project_world(p2, "Main"), &world3);
    kly_project_write_links(p2, &links3);
    KLY_EXPECT_STR(kly_sb_cstr(&world3), kly_sb_cstr(&world));
    KLY_EXPECT_STR(kly_sb_cstr(&links3), kly_sb_cstr(&links));
    kly_portal_system_destroy(sys2);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p2, s.hall, s.field), KLY_EDGE_NONE);
    kly_project_destroy(p2);
    kly_ecs_destroy(ecs2);
    kly_sb_free(&err);
    kly_sb_free(&world);
    kly_sb_free(&world2);
    kly_sb_free(&world3);
    kly_sb_free(&links);
    kly_sb_free(&links3);
    (void)a, (void)b;
    scene_free(&s);
}

KLY_TEST(portal_link_keeps_malformed_nodes) {
    Scene s;
    scene_init(&s);
    KlyKdlDoc *x = kly_world_extras(s.main);
    KlyKdlNode *bad = kly_kdl_add(x, NULL, "portal");
    kly_kdl_prop(x, bad, "a", kly_kdl_uint(5)); /* no b, no zones */
    kly_kdl_add(x, NULL, "environment");
    KlyEntity a, b;
    link_hall_field(&s, &a, &b, 0);
    KlyEntity c = portal(&s, 0xc000, s.hall, xf_at(kly_v3(10, 1, 10), kly_quat_identity()));
    KlyEntity d = portal(&s, 0xd000, s.far_room, xf_at(kly_v3(5, 1, 5), kly_quat_identity()));
    KLY_REQUIRE(kly_portal_link(s.sys, c, d, 0));
    uint32_t portals = 0, env = 0;
    kly_kdl_foreach_child(&x->root, n) {
        portals += strcmp(n->name, "portal") == 0;
        env += strcmp(n->name, "environment") == 0;
    }
    KLY_EXPECT_EQ_INT(portals, 2); /* the malformed one and c-d */
    KLY_EXPECT_EQ_INT(env, 1);
    (void)a, (void)b;
    scene_free(&s);
}

KLY_TEST(portal_moving_to_another_zone_moves_edges) {
    Scene s;
    scene_init(&s);
    KlyEntity a, b;
    link_hall_field(&s, &a, &b, 0);
    kly_add_id(s.ecs, a, kly_pair(KLY_ID(InZone), kly_world_zone_entity(s.main, s.far_room)));
    kly_portal_sync(s.sys);
    KlyPortalLink l;
    KLY_REQUIRE(kly_portal_find_link(s.sys, 0xa000, &l));
    KLY_EXPECT_EQ_U64(l.zone_a, s.far_room);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(s.project, s.hall, s.field), KLY_EDGE_NONE);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(s.project, s.far_room, s.field), KLY_EDGE_LOD);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(s.project, s.field, s.far_room), KLY_EDGE_LOD);
    KlyStrBuf world = { 0 };
    kly_project_write_links(s.project, &world);
    KLY_EXPECT(strstr(kly_sb_cstr(&world), "w:Main/x+0010.y+0000.z+0000") != NULL);
    kly_sb_free(&world);
    scene_free(&s);
}

KLY_TEST(portal_link_transform_follows_moving_portals) {
    Scene s;
    scene_init(&s);
    KlyEntity a, b;
    link_hall_field(&s, &a, &b, 0);
    KlyPortalXf before = kly_portal_find(s.sys, 0xa000)->link;
    /* Animate A: rotate it a quarter turn over a few steps. */
    for (int i = 1; i <= 4; ++i) {
        kly_get_mut(s.ecs, a, KlyTransform)->rot = kly_quat_axis_angle(kly_v3(0, 1, 0), 0.3926991f * (float)i);
        kly_portal_step(s.sys);
    }
    const KlyPortalInfo *ia = kly_portal_find(s.sys, 0xa000), *ib = kly_portal_find(s.sys, 0xb000);
    KlyPortalXf want = kly_portal_link_xf(ia->frame.pose, ib->frame.pose);
    KLY_EXPECT(kly_mat4_near(kly_portal_xf_matrix(ia->link), kly_portal_xf_matrix(want), 1e-5f));
    KLY_EXPECT(!kly_mat4_near(kly_portal_xf_matrix(ia->link), kly_portal_xf_matrix(before), 1e-2f));
    /* A's centre maps onto B's centre whatever the pose. */
    KLY_EXPECT(v3_near(kly_portal_xf_point(ia->link, ia->frame.pose.pos), ib->frame.pose.pos, 1e-4f));
    scene_free(&s);
}

/* ---- traversal ---------------------------------------------------------------------- */

KLY_TEST(portal_traversal_across_worlds_with_attached_camera) {
    Scene s;
    scene_init(&s);
    KlyEntity a, b;
    link_hall_field(&s, &a, &b, 0);
    /* Walking into A (towards -Z) at 3 m/s, turning slowly. */
    KlyEntity p = traveller(&s, 0x1, s.hall, kly_v3(64.3f, 1.2f, 64.22f), kly_v3(0, 0, -3));
    kly_get_mut(s.ecs, p, KlyPortalTraveller)->angular_velocity = kly_v3(0, 0.5f, 0);
    KlyEntity cam = kly_entity_new(s.ecs);
    place(&s, cam, s.hall, xf_at(kly_v3(64.3f, 2.8f, 64.22f), kly_quat_identity()));
    kly_add_id(s.ecs, cam, kly_pair(KLY_ID(KlyAttachedTo), p));
    KlyEntity es[1] = { p };
    uint32_t crossings = 0;
    int steps = 0;
    while (!crossings && steps < 20) {
        crossings = tick(&s, es, 1);
        steps++;
        /* The camera follows the player. */
        if (!crossings) {
            KlyTransform *ct = kly_get_mut(s.ecs, cam, KlyTransform);
            ct->pos = kly_v3_add(tr(&s, p)->pos, kly_v3(0, 1.6f, 0));
        }
    }
    KLY_REQUIRE(crossings == 1);
    KLY_EXPECT_EQ_INT(steps, 5); /* 0.22 m at 0.05 m per step: behind the plane on step 5 */
    KLY_EXPECT_EQ_INT(s.crossed, 1);
    KLY_EXPECT_EQ_U64(s.last.portal, 0xa000);
    KLY_EXPECT_EQ_U64(s.last.exit, 0xb000);
    KLY_EXPECT(s.last.from_world == s.main && s.last.to_world == s.out);
    KLY_EXPECT_EQ_U64(s.last.to_zone, s.field);
    /* Now in Outdoors, in front of B (which faces -X), moving out along -X. */
    KLY_EXPECT(zone_of(&s, p) == kly_world_zone_entity(s.out, s.field));
    KLY_EXPECT(kly_target(s.ecs, p, KLY_ID(InWorld), 0) == kly_world_entity(s.out));
    const KlyPortalTraveller *tv = kly_get(s.ecs, p, KlyPortalTraveller);
    KLY_EXPECT(v3_near(tv->linear_velocity, kly_v3(-3, 0, 0), 1e-5f));
    KLY_EXPECT(v3_near(tv->angular_velocity, kly_v3(0, 0.5f, 0), 1e-5f));
    KLY_EXPECT_EQ_U64(tv->last_portal, 0xa000);
    KLY_EXPECT_EQ_INT(tv->crossings, 1);
    KlyVec3 pos = tr(&s, p)->pos;
    KLY_EXPECT_NEAR(pos.x, 10.0 - 0.03, 1e-4); /* 3 cm behind A = 3 cm in front of B */
    KLY_EXPECT_NEAR(pos.y, 1.2, 1e-4);
    KLY_EXPECT_NEAR(pos.z, 20.0 - 0.3, 1e-4); /* 0.3 m right of A's centre = right of B's */
    /* Facing: forward (-Z) was into A, now it points out of B (-X). */
    KlyVec3 fwd = kly_quat_rotate(tr(&s, p)->rot, kly_v3(0, 0, -1));
    KLY_EXPECT(v3_near(fwd, kly_v3(-1, 0, 0), 1e-5f));
    /* The camera came along in the same step: 1.6 m above and 5 cm behind
     * (it was placed before the player's last move), now along +X. */
    KLY_EXPECT(zone_of(&s, cam) == kly_world_zone_entity(s.out, s.field));
    KLY_EXPECT(kly_target(s.ecs, cam, KLY_ID(InWorld), 0) == kly_world_entity(s.out));
    KLY_EXPECT(v3_near(kly_v3_sub(tr(&s, cam)->pos, pos), kly_v3(0.05f, 1.6f, 0), 1e-4f));
    KLY_EXPECT(v3_near(kly_quat_rotate(tr(&s, cam)->rot, kly_v3(0, 0, -1)), kly_v3(-1, 0, 0), 1e-5f));
    /* Walking on: no second crossing (B's back is behind us). */
    for (int i = 0; i < 30; ++i) KLY_EXPECT_EQ_INT(tick(&s, es, 1), 0);
    scene_free(&s);
}

KLY_TEST(portal_traversal_round_trip_and_back_face) {
    Scene s;
    scene_init(&s);
    KlyEntity a = portal(&s, 0xa000, s.hall, xf_at(kly_v3(20, 1, 20), kly_quat_identity()));
    KlyEntity b = portal(&s, 0xb000, s.far_room, xf_at(kly_v3(30, 1, 30), kly_quat_identity()));
    KLY_REQUIRE(kly_portal_link(s.sys, a, b, 0));
    /* Into A at 600 m/s (10 m per step): still caught. */
    KlyEntity p = traveller(&s, 0x1, s.hall, kly_v3(20, 1, 25), kly_v3(0, 0, -600));
    KlyEntity es[1] = { p };
    KLY_EXPECT_EQ_INT(kly_portal_step(s.sys), 0); /* first sight: the sweep starts here */
    KLY_EXPECT_EQ_INT(tick(&s, es, 1), 1);
    KLY_EXPECT(zone_of(&s, p) == kly_world_zone_entity(s.main, s.far_room));
    /* Out of B's front: B faces +Z too, so we now travel +Z away from it. */
    KLY_EXPECT(v3_near(kly_get(s.ecs, p, KlyPortalTraveller)->linear_velocity, kly_v3(0, 0, 600), 1e-3f));
    KLY_EXPECT(tr(&s, p)->pos.z > 30.0f);
    /* Turn around and walk back into B: back in the hall, in front of A. */
    kly_get_mut(s.ecs, p, KlyPortalTraveller)->linear_velocity = kly_v3(0, 0, -600);
    KLY_EXPECT_EQ_INT(tick(&s, es, 1), 1);
    KLY_EXPECT(zone_of(&s, p) == kly_world_zone_entity(s.main, s.hall));
    KLY_EXPECT(tr(&s, p)->pos.z > 20.0f);
    /* Walking around A and into its back face does nothing. */
    KlyTransform *t = kly_get_mut(s.ecs, p, KlyTransform);
    t->pos = kly_v3(20, 1, 15);
    kly_portal_traveller_reset(s.ecs, p); /* a teleport is not motion */
    kly_get_mut(s.ecs, p, KlyPortalTraveller)->linear_velocity = kly_v3(0, 0, 60);
    for (int i = 0; i < 12; ++i) KLY_EXPECT_EQ_INT(tick(&s, es, 1), 0);
    KLY_EXPECT(tr(&s, p)->pos.z > 20.0f);
    KLY_EXPECT(zone_of(&s, p) == kly_world_zone_entity(s.main, s.hall));
    scene_free(&s);
}

KLY_TEST(portal_traversal_outside_rect_and_one_way) {
    Scene s;
    scene_init(&s);
    KlyEntity a = portal(&s, 0xa000, s.hall, xf_at(kly_v3(20, 1, 20), kly_quat_identity()));
    KlyEntity b = portal(&s, 0xb000, s.far_room, xf_at(kly_v3(30, 1, 30), kly_quat_identity()));
    KLY_REQUIRE(kly_portal_link(s.sys, a, b, KLY_PORTAL_ONE_WAY));
    KlyEntity p = traveller(&s, 0x1, s.hall, kly_v3(20, 1, 21), kly_v3(0, 0, -60));
    KlyEntity q = traveller(&s, 0x2, s.hall, kly_v3(21.5f, 1, 21), kly_v3(0, 0, -60)); /* beside the door */
    KlyEntity es[2] = { p, q };
    for (int i = 0; i < 4; ++i) KLY_EXPECT_EQ_INT(tick(&s, es, 2), 0);
    KLY_EXPECT(tr(&s, p)->pos.z < 20.0f);
    KLY_EXPECT(zone_of(&s, p) == kly_world_zone_entity(s.main, s.hall));
    /* Two-way: p (inside) crosses, q (outside the rectangle) never does. */
    KLY_REQUIRE(kly_portal_unlink(s.sys, 0xa000));
    KLY_REQUIRE(kly_portal_link(s.sys, a, b, 0));
    kly_get_mut(s.ecs, p, KlyTransform)->pos = kly_v3(20, 1, 21);
    kly_get_mut(s.ecs, q, KlyTransform)->pos = kly_v3(21.5f, 1, 21);
    kly_portal_traveller_reset(s.ecs, p);
    kly_portal_traveller_reset(s.ecs, q);
    uint32_t n = 0;
    for (int i = 0; i < 4; ++i) n += tick(&s, es, 2);
    KLY_EXPECT_EQ_INT(n, 1);
    KLY_EXPECT(zone_of(&s, p) == kly_world_zone_entity(s.main, s.far_room));
    KLY_EXPECT(zone_of(&s, q) == kly_world_zone_entity(s.main, s.hall));
    scene_free(&s);
}

KLY_TEST(portal_traversal_moving_portal_sweeps_over_entity) {
    Scene s;
    scene_init(&s);
    KlyEntity a = portal(&s, 0xa000, s.hall, xf_at(kly_v3(20, 1, 18), kly_quat_identity()));
    KlyEntity b = portal(&s, 0xb000, s.far_room, xf_at(kly_v3(30, 1, 30), kly_quat_identity()));
    KLY_REQUIRE(kly_portal_link(s.sys, a, b, 0));
    KlyEntity p = traveller(&s, 0x1, s.hall, kly_v3(20, 1, 20), kly_v3(0, 0, 0));
    KlyEntity es[1] = { p };
    tick(&s, es, 1);
    /* The door slides +Z through the standing entity, 0.5 m per step. */
    uint32_t n = 0;
    for (int i = 0; i < 8 && !n; ++i) {
        kly_get_mut(s.ecs, a, KlyTransform)->pos.z += 0.5f;
        n = tick(&s, es, 1);
    }
    KLY_EXPECT_EQ_INT(n, 1);
    KLY_EXPECT(zone_of(&s, p) == kly_world_zone_entity(s.main, s.far_room));
    scene_free(&s);
}

KLY_TEST(portal_traversal_order_is_deterministic) {
    /* Same scene, travellers created in opposite orders: same crossing
     * order (by GUID), same final state. */
    uint64_t hashes[2];
    for (int run = 0; run < 2; ++run) {
        Scene s;
        scene_init(&s);
        KlyEntity a, b;
        link_hall_field(&s, &a, &b, 0);
        KlyEntity es[3];
        uint64_t guids[3] = { 0x30, 0x10, 0x20 };
        for (int i = 0; i < 3; ++i) {
            int k = run ? 2 - i : i;
            es[k] = traveller(&s, guids[k], s.hall, kly_v3(64.0f + 0.3f * (float)k, 1, 64.05f), kly_v3(0, 0, -6));
        }
        kly_portal_step(s.sys);
        uint32_t n = tick(&s, es, 3);
        KLY_EXPECT_EQ_INT(n, 3);
        uint32_t count;
        const KlyPortalCrossing *c = kly_portal_crossings(s.sys, &count);
        KLY_REQUIRE(count == 3);
        KLY_EXPECT_EQ_U64(kly_entity_guid(s.ecs, c[0].entity), 0x10);
        KLY_EXPECT_EQ_U64(kly_entity_guid(s.ecs, c[1].entity), 0x20);
        KLY_EXPECT_EQ_U64(kly_entity_guid(s.ecs, c[2].entity), 0x30);
        uint64_t h = 0;
        for (int i = 0; i < 3; ++i) {
            const KlyTransform *t = tr(&s, kly_entity_by_guid(s.ecs, guids[i]));
            h = kly_hash_combine(h, kly_hash_bytes(t, sizeof *t, 0));
        }
        hashes[run] = h;
        scene_free(&s);
    }
    KLY_EXPECT_EQ_U64(hashes[0], hashes[1]);
}

KLY_TEST(portal_traversal_moves_physics_bodies_between_worlds) {
    Scene s;
    scene_init(&s);
    KlyPhysics *phys = kly_physics_create(NULL);
    KlyPhysicsWorld *pw[2] = { kly_physics_world_create(phys, &(KlyPhysicsWorldDesc){ .has_gravity = true }),
                               kly_physics_world_create(phys, &(KlyPhysicsWorldDesc){ .has_gravity = true }) };
    KlyWorld *worlds[2] = { s.main, s.out };
    for (int i = 0; i < 2; ++i) {
        s.phys[i] = kly_physics_ecs_bind(s.ecs, &(KlyPhysicsEcsDesc){ .world = pw[i], .world_entity = kly_world_entity(worlds[i]),
                                                                      .transform = KLY_ID(KlyTransform), .module = 50 + (uint32_t)i });
    }
    /* Outdoors physics has its origin 1000 m away from the field's anchor. */
    kly_physics_ecs_set_zone_offset(s.phys[1], kly_world_zone_entity(s.out, s.field), kly_dv3(1000, 0, 0));
    KlyEntity a, b;
    link_hall_field(&s, &a, &b, 0);
    KlyEntity ball = traveller(&s, 0x1, s.hall, kly_v3(64.2f, 1.0f, 64.5f), kly_v3(0, 0, 0));
    KlyRigidBody rb = kly_rigid_body_default(KLY_MOTION_DYNAMIC);
    rb.linear_velocity = kly_v3(0, 0, -6);
    rb.gravity_factor = 0;
    rb.linear_damping = 0;
    rb.allow_sleeping = false;
    kly_set_id(s.ecs, ball, KLY_ID(KlyRigidBody), &rb);
    kly_set(s.ecs, ball, KlyCollider, { .type = KLY_SHAPE_SPHERE, .radius = 0.2f });
    uint32_t n = 0;
    int steps = 0;
    while (!n && steps < 30) {
        kly_ecs_progress(s.ecs, DT);
        n = kly_portal_step(s.sys);
        steps++;
    }
    KLY_REQUIRE(n == 1);
    /* Just through, the ball still straddles: its ghost is back in Main. */
    KlyWorld *gw = NULL;
    KLY_EXPECT(kly_portal_ghost(s.sys, ball, &gw, NULL) && gw == s.main);
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(pw[0]), 1);
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(pw[1]), 1);
    const KlyPhysicsHandle *h = kly_get(s.ecs, ball, KlyPhysicsHandle);
    KLY_REQUIRE(h && h->world == (uint64_t)(uintptr_t)pw[1]);
    KlyVec3 v = kly_physics_body_linear_velocity(pw[1], h->body);
    KLY_EXPECT(v3_near(v, kly_v3(-6, 0, 0), 1e-3f));
    /* Physics space = zone-local + 1000 m in x. */
    KlyVec3 bp = kly_physics_body_position(pw[1], h->body), lp = tr(&s, ball)->pos;
    KLY_EXPECT(v3_near(bp, kly_v3(lp.x + 1000.0f, lp.y, lp.z), 1e-3f));
    /* The body keeps simulating in Outdoors and the transform follows it. */
    KlyVec3 before = lp;
    for (int i = 0; i < 10; ++i) {
        kly_ecs_progress(s.ecs, DT);
        KLY_EXPECT_EQ_INT(kly_portal_step(s.sys), 0);
    }
    KLY_EXPECT_NEAR(tr(&s, ball)->pos.x, before.x - 1.0, 2e-3);
    KLY_EXPECT_NEAR(tr(&s, ball)->pos.z, before.z, 1e-3);
    KLY_EXPECT_EQ_INT(kly_portal_ghost_count(s.sys), 0); /* clear of the plane */
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(pw[0]), 0);
    kly_physics_ecs_unbind(s.phys[0]);
    kly_physics_ecs_unbind(s.phys[1]);
    kly_physics_world_destroy(pw[0]);
    kly_physics_world_destroy(pw[1]);
    scene_free(&s);
    kly_physics_destroy(phys);
}

/* An object partly through a portal has a kinematic ghost on the far side
 * at the link transform of its pose; it and the ghost pass the portal's
 * frame (no collision between the passing and frame layers); the ghost
 * changes sides when the centre crosses and goes once the object is clear,
 * restoring its layer. */
KLY_TEST(portal_ghost_body_while_straddling) {
    Scene s;
    scene_init(&s);
    KlyPhysics *phys = kly_physics_create(NULL);
    KlyPhysicsWorld *pw[2] = { kly_physics_world_create(phys, &(KlyPhysicsWorldDesc){ .has_gravity = true }),
                               kly_physics_world_create(phys, &(KlyPhysicsWorldDesc){ .has_gravity = true }) };
    KlyWorld *worlds[2] = { s.main, s.out };
    for (int i = 0; i < 2; ++i)
        s.phys[i] = kly_physics_ecs_bind(s.ecs, &(KlyPhysicsEcsDesc){ .world = pw[i], .world_entity = kly_world_entity(worlds[i]),
                                                                      .transform = KLY_ID(KlyTransform), .module = 60 + (uint32_t)i });
    kly_physics_ecs_set_zone_offset(s.phys[1], kly_world_zone_entity(s.out, s.field), kly_dv3(1000, 0, 0));
    KlyEntity a, b;
    link_hall_field(&s, &a, &b, 0);
    /* A's frame: a static slab around the opening. */
    KlyRigidBody fr = kly_rigid_body_default(KLY_MOTION_STATIC);
    kly_set_id(s.ecs, a, KLY_ID(KlyRigidBody), &fr);
    kly_set(s.ecs, a, KlyCollider, { .type = KLY_SHAPE_BOX, .half_extents = { 2.0f, 2.0f, 0.05f } });
    KlyEntity ball = traveller(&s, 0x1, s.hall, kly_v3(64.2f, 1.0f, 64.8f), kly_v3(0, 0, 0));
    KlyRigidBody rb = kly_rigid_body_default(KLY_MOTION_DYNAMIC);
    rb.linear_velocity = kly_v3(0, 0, -1.2f);
    rb.gravity_factor = 0;
    rb.linear_damping = 0;
    rb.allow_sleeping = false;
    kly_set_id(s.ecs, ball, KLY_ID(KlyRigidBody), &rb);
    kly_set(s.ecs, ball, KlyCollider, { .type = KLY_SHAPE_SPHERE, .radius = 0.2f });
    kly_ecs_progress(s.ecs, DT);
    kly_portal_step(s.sys);
    const KlyPhysicsHandle *h = kly_get(s.ecs, ball, KlyPhysicsHandle);
    KLY_REQUIRE(h);
    uint32_t own_layer = kly_physics_body_layer(pw[0], h->body);
    KLY_EXPECT_EQ_INT(kly_portal_ghost_count(s.sys), 0); /* 0.8 m away */
    const KlyPhysicsHandle *fh = kly_get(s.ecs, a, KlyPhysicsHandle);
    KLY_REQUIRE(fh);
    KLY_EXPECT_EQ_INT(kly_physics_body_layer(pw[0], fh->body), KLY_LAYER_PORTAL_FRAME);
    KLY_EXPECT(!kly_physics_world_layers_collide(pw[0], KLY_LAYER_PORTAL_PASSING, KLY_LAYER_PORTAL_FRAME));
    /* Approach until the bounds reach the plane. */
    int steps = 0;
    while (!kly_portal_ghost_count(s.sys) && steps++ < 120) {
        kly_ecs_progress(s.ecs, DT);
        kly_portal_step(s.sys);
    }
    KLY_REQUIRE(kly_portal_ghost_count(s.sys) == 1);
    KlyWorld *gw = NULL;
    KlyBodyId gb = 0;
    KLY_REQUIRE(kly_portal_ghost(s.sys, ball, &gw, &gb));
    KLY_EXPECT(gw == s.out);
    KLY_EXPECT(zone_of(&s, ball) == kly_world_zone_entity(s.main, s.hall)); /* not through yet */
    KLY_EXPECT(tr(&s, ball)->pos.z > 64.0f && tr(&s, ball)->pos.z < 64.4f);
    h = kly_get(s.ecs, ball, KlyPhysicsHandle);
    KLY_EXPECT_EQ_INT(kly_physics_body_layer(pw[0], h->body), KLY_LAYER_PORTAL_PASSING);
    KLY_EXPECT_EQ_INT(kly_physics_body_layer(pw[1], gb), KLY_LAYER_PORTAL_PASSING);
    KLY_EXPECT_EQ_INT(kly_physics_body_motion(pw[1], gb), KLY_MOTION_KINEMATIC);
    /* The ghost sits where the link puts the ball (Outdoors physics is +1000 m in x). */
    const KlyPortalInfo *ia = kly_portal_find(s.sys, kly_portal_guid(s.ecs, a));
    KLY_REQUIRE(ia);
    KlyVec3 want = kly_portal_xf_point(ia->link, tr(&s, ball)->pos);
    KlyVec3 got = kly_physics_body_position(pw[1], gb);
    KLY_EXPECT(v3_near(got, kly_v3(want.x + 1000.0f, want.y, want.z), 0.05f));
    /* Drawing the ghost: the ball's centre is on the near side of the near
     * plane (not through yet), its image through the link on the far
     * plane's clipped side, and the portal centre on both planes. */
    {
        KlyPortalGhostView gv;
        KLY_REQUIRE(kly_portal_ghost_view(s.sys, ball, &gv));
        KLY_EXPECT(gv.world == s.out);
        KLY_EXPECT(gv.portal == 0xa000 || gv.portal == 0xb000); /* the entrance it pokes through */
        KlyVec3 c = tr(&s, ball)->pos, gc = kly_portal_xf_point(gv.xf, c);
        float near_c = gv.near_plane.x * c.x + gv.near_plane.y * c.y + gv.near_plane.z * c.z + gv.near_plane.w;
        float far_c = gv.far_plane.x * gc.x + gv.far_plane.y * gc.y + gv.far_plane.z * gc.z + gv.far_plane.w;
        KLY_EXPECT(near_c > 0 && near_c < 1.0f); /* within the straddle reach */
        KLY_EXPECT_NEAR(far_c, -near_c, 1e-4);            /* the same point, cut on the other side */
        KlyVec3 nrm = kly_v3(gv.near_plane.x, gv.near_plane.y, gv.near_plane.z);
        KlyVec3 behind = kly_v3_sub(c, kly_v3_scale(nrm, 2 * near_c)); /* mirrored through the plane */
        KlyVec3 gb2 = kly_portal_xf_point(gv.xf, behind);
        KLY_EXPECT(gv.far_plane.x * gb2.x + gv.far_plane.y * gb2.y + gv.far_plane.z * gb2.z + gv.far_plane.w > 0);
        KLY_EXPECT(!kly_portal_ghost_view(s.sys, a, &gv));
    }
    /* Through the plane: the ball is in Outdoors, its ghost back in Main. */
    steps = 0;
    while (zone_of(&s, ball) != kly_world_zone_entity(s.out, s.field) && steps++ < 120) {
        kly_ecs_progress(s.ecs, DT);
        kly_portal_step(s.sys);
    }
    KLY_REQUIRE(zone_of(&s, ball) == kly_world_zone_entity(s.out, s.field));
    KLY_EXPECT(kly_portal_ghost(s.sys, ball, &gw, &gb) && gw == s.main);
    KLY_EXPECT_EQ_INT(kly_physics_body_layer(pw[0], gb), KLY_LAYER_PORTAL_PASSING);
    /* Clear of the plane: no ghost, the body is back on its own layer. */
    steps = 0;
    while (kly_portal_ghost_count(s.sys) && steps++ < 120) {
        kly_ecs_progress(s.ecs, DT);
        kly_portal_step(s.sys);
    }
    KLY_EXPECT_EQ_INT(kly_portal_ghost_count(s.sys), 0);
    h = kly_get(s.ecs, ball, KlyPhysicsHandle);
    KLY_REQUIRE(h && h->world == (uint64_t)(uintptr_t)pw[1]);
    KLY_EXPECT_EQ_INT(kly_physics_body_layer(pw[1], h->body), own_layer);
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(pw[0]), 1); /* the frame only */
    /* The ball moved at constant speed all along: the frame never stopped it. */
    KLY_EXPECT(v3_near(kly_physics_body_linear_velocity(pw[1], h->body), kly_v3(-1.2f, 0, 0), 1e-3f));
    kly_portal_ghosts_clear(s.sys);
    kly_physics_ecs_unbind(s.phys[0]);
    kly_physics_ecs_unbind(s.phys[1]);
    kly_physics_world_destroy(pw[0]);
    kly_physics_world_destroy(pw[1]);
    scene_free(&s);
    kly_physics_destroy(phys);
}

KLY_TEST(portal_relocate_carries_attachment_tree) {
    Scene s;
    scene_init(&s);
    KlyEntity p = traveller(&s, 0x1, s.hall, kly_v3(5, 1, 5), kly_v3(1, 0, 0));
    KlyEntity item = kly_entity_new(s.ecs), gem = kly_entity_new(s.ecs), other = kly_entity_new(s.ecs);
    place(&s, item, s.hall, xf_at(kly_v3(5.5f, 1, 5), kly_quat_identity()));
    place(&s, gem, s.far_room, xf_at(kly_v3(5.5f - 1280.0f, 1, 5), kly_quat_identity())); /* same spot, from x+0010 */
    place(&s, other, s.hall, xf_at(kly_v3(9, 1, 9), kly_quat_identity()));
    kly_add_id(s.ecs, item, kly_pair(KLY_ID(KlyAttachedTo), p));
    kly_add_id(s.ecs, gem, kly_pair(KLY_ID(KlyAttachedTo), item));
    KlyZoneRef dst = kly_world_zone_ref(s.out, s.field);
    KLY_REQUIRE(kly_portal_relocate(s.sys, p, s.out, dst, (KlyPortalXf){ kly_quat_identity(), { 1, 0, 0 } }, true));
    KLY_EXPECT(zone_of(&s, p) == kly_world_zone_entity(s.out, s.field));
    KLY_EXPECT(zone_of(&s, item) == kly_world_zone_entity(s.out, s.field));
    KLY_EXPECT(zone_of(&s, gem) == kly_world_zone_entity(s.out, s.field));
    KLY_EXPECT(zone_of(&s, other) == kly_world_zone_entity(s.main, s.hall));
    /* The gem's position was rebased from x+0010 into the hall's frame. */
    KLY_EXPECT(v3_near(tr(&s, gem)->pos, kly_v3(5.5f + 1, 1, 5), 1e-4f));
    KLY_EXPECT(v3_near(tr(&s, item)->pos, kly_v3(5.5f + 1, 1, 5), 1e-4f));
    KLY_EXPECT_EQ_INT(s.crossed, 1);
    KLY_EXPECT_EQ_U64(s.last.portal, 0);
    scene_free(&s);
}

/* ---- streaming ------------------------------------------------------------------------ */

static bool no_content(void *user, const KlyZoneRef *z) {
    KLY_UNUSED(user), KLY_UNUSED(z);
    return false;
}
static bool no_read(void *user, const KlyZoneRef *z, KlyZoneBlob *out) {
    KLY_UNUSED(user), KLY_UNUSED(z), KLY_UNUSED(out);
    return false;
}

KLY_TEST(portal_streaming_promotes_destinations) {
    Scene s;
    scene_init(&s);
    KlyEntity a, b;
    link_hall_field(&s, &a, &b, 0);
    KlyZoneRef hall = kly_world_zone_ref(s.main, s.hall);
    KlyZoneKey out[4];
    /* Within 32 m of A. */
    KlyPortalFocus f = { .world = s.main, .zone = hall, .focus = kly_v3(64, 1, 90) };
    KLY_EXPECT_EQ_INT(kly_portal_promoted_zones(s.sys, &f, 1, out, 4), 1);
    KLY_EXPECT_EQ_U64(out[0], s.field);
    /* 40 m away, no camera: not promoted. */
    f.focus = kly_v3(64, 1, 104);
    KLY_EXPECT_EQ_INT(kly_portal_promoted_zones(s.sys, &f, 1, out, 4), 0);
    /* A camera there looking at A: the 3 m door covers ~7% of a 60 degree
     * view at 40 m, under the 10% threshold; at 20 m... still near. Use a
     * 25 degree lens: 3 / 40 / (2 tan 12.5) = 17%. */
    f.has_camera = true;
    f.camera = kly_v3(64, 1, 104);
    f.camera_rot = kly_quat_identity(); /* looks down -Z, at A */
    f.fov_y_rad = 25.0f * KLY_DEG2RAD;
    KLY_EXPECT_EQ_INT(kly_portal_promoted_zones(s.sys, &f, 1, out, 4), 1);
    f.fov_y_rad = 60.0f * KLY_DEG2RAD;
    KLY_EXPECT_EQ_INT(kly_portal_promoted_zones(s.sys, &f, 1, out, 4), 0);
    /* Looking away, or from behind the portal, never promotes. */
    f.fov_y_rad = 25.0f * KLY_DEG2RAD;
    f.camera_rot = kly_quat_axis_angle(kly_v3(0, 1, 0), KLY_PI);
    KLY_EXPECT_EQ_INT(kly_portal_promoted_zones(s.sys, &f, 1, out, 4), 0);
    f.camera = kly_v3(64, 1, 24);
    f.focus = f.camera;
    f.camera_rot = kly_quat_axis_angle(kly_v3(0, 1, 0), KLY_PI);
    KLY_EXPECT_EQ_INT(kly_portal_promoted_zones(s.sys, &f, 1, out, 4), 0);

    /* Fed to the streamer: the field becomes Full; otherwise the portal edge
     * keeps it at LOD. */
    KlyStreamer *st = kly_stream_create(&(KlyStreamDesc){ .project = s.project,
                                                          .loader = { .has_content = no_content, .read_zone = no_read } });
    kly_stream_set_view(st, 0, &(KlyStreamView){ .active = hall, .focus = { { 0, 0, 0 }, { 64, 1, 90 } } });
    f = (KlyPortalFocus){ .world = s.main, .zone = hall, .focus = kly_v3(64, 1, 90) };
    KLY_EXPECT_EQ_INT(kly_portal_update_streaming(s.sys, st, &f, 1), 1);
    kly_stream_tick(st, 0.0);
    KLY_EXPECT_EQ_INT(kly_stream_zone_tier(st, s.field), KLY_TIER_FULL);
    f.focus = kly_v3(0, 1, 0);
    kly_stream_set_view(st, 0, &(KlyStreamView){ .active = hall, .focus = { { 0, 0, 0 }, { 0, 1, 0 } } });
    KLY_EXPECT_EQ_INT(kly_portal_update_streaming(s.sys, st, &f, 1), 0);
    kly_stream_tick(st, 1.0 / 60.0);
    KLY_EXPECT_EQ_INT(kly_stream_zone_tier(st, s.field), KLY_TIER_LOD);
    kly_stream_destroy(st);
    scene_free(&s);
}

KLY_TEST(portal_components_are_reflected) {
    const KlyTypeDesc *t = KlyPortal__kly_desc();
    uint32_t transient = 0;
    bool guid = false;
    for (uint32_t i = 0; i < t->field_count; ++i) {
        transient += t->fields[i].transient;
        if (!strcmp(t->fields[i].name, "guid")) guid = !t->fields[i].transient;
        if (!strcmp(t->fields[i].name, "mesh")) KLY_EXPECT(t->fields[i].asset_ref && !t->fields[i].transient);
        if (!strcmp(t->fields[i].name, "plane")) KLY_EXPECT(t->fields[i].transient);
    }
    KLY_EXPECT(guid);
    KLY_EXPECT_EQ_INT(transient, 8);
    /* Transient caches never reach the state hash. */
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    kly_portal_register(ecs);
    KlyEntity e = kly_entity_new(ecs);
    kly_set(ecs, e, KlyPortal, { .mesh = 7, .guid = 9 });
    uint64_t h0 = kly_ecs_state_hash(ecs);
    KlyPortalFace f = door();
    kly_portal_set_face(ecs, e, &f);
    KLY_EXPECT_EQ_U64(kly_ecs_state_hash(ecs), h0);
    kly_ecs_destroy(ecs);
}
