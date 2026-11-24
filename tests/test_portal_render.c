/* Portal rendering tests: planning on the CPU (culling, sorting, budget,
 * recursion, quality, extrusion, steady-state allocation), then a linked
 * portal rendered on a headless Vulkan device (lavapipe when available). */
#include "kly_test.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/portal_render.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

enum { W = 64, H = 64 };

/* Two fake worlds: the renderer only compares world pointers. */
static int g_main_tag, g_out_tag;
#define MAIN ((KlyWorld *)&g_main_tag)
#define OUT ((KlyWorld *)&g_out_tag)
#define CELL ((KlyIVec3){ 128, 64, 128 })
#define HALL ((KlyIVec3){ 0, 0, 0 })
#define FIELD ((KlyIVec3){ 3, 0, -2 })

typedef struct Scene {
    KlyPortalSurface s[16];
    uint32_t n;
} Scene;

/* A frame whose front (outward normal) points along yaw from +Z. */
static KlyPortalFrame frame(KlyVec3 pos, float yaw, KlyVec2 half) {
    return (KlyPortalFrame){ { kly_quat_axis_angle(kly_v3(0, 1, 0), yaw + KLY_PI), pos }, half };
}

static int surf_cmp(const void *x, const void *y) {
    const KlyPortalSurface *a = x, *b = y;
    return a->guid < b->guid ? -1 : (a->guid > b->guid ? 1 : 0);
}

/* Links portal ga in world wa to gb in wb (two-way), keeping the array
 * sorted by GUID as kly_portal_surfaces does. */
static void link(Scene *sc, uint64_t ga, KlyWorld *wa, KlyIVec3 za, KlyPortalFrame fa, uint64_t gb, KlyWorld *wb,
                 KlyIVec3 zb, KlyPortalFrame fb) {
    uint32_t flags = KLY_PORTAL_LINKED | KLY_PORTAL_SOURCE;
    sc->s[sc->n++] = (KlyPortalSurface){ ga, gb, wa, za, CELL, fa, kly_portal_link_xf(fa.pose, fb.pose), flags, 0 };
    sc->s[sc->n++] = (KlyPortalSurface){ gb, ga, wb, zb, CELL, fb, kly_portal_link_xf(fb.pose, fa.pose), flags, 0 };
    qsort(sc->s, sc->n, sizeof sc->s[0], surf_cmp);
}

/* A in the hall facing +Z (towards a camera at the origin), B in the field
 * facing -X. */
static void link_pair(Scene *sc, uint64_t ga, KlyVec3 pa, uint64_t gb, KlyVec3 pb, KlyVec2 half) {
    link(sc, ga, MAIN, HALL, frame(pa, 0, half), gb, OUT, FIELD, frame(pb, -1.5707964f, half));
}

static KlyPortalCamera camera(KlyVec3 pos) {
    return (KlyPortalCamera){ .world = MAIN, .anchor = HALL, .pos = pos, .rot = kly_quat_identity(),
                              .proj = kly_mat4_perspective(60 * KLY_DEG2RAD, (float)W / H, 0.1f, 200.0f),
                              .near_m = 0.1f, .width = W, .height = H };
}

static uint32_t plan(KlyPortalRenderer *pr, const Scene *sc, const KlyPortalCamera *cam) {
    return kly_portal_plan(pr, sc->s, sc->n, cam);
}

/* ---- planning ------------------------------------------------------------------- */

KLY_TEST(portal_plan_virtual_camera_and_rect) {
    Scene s = { 0 };
    link_pair(&s, 0xa, kly_v3(0, 1, -5), 0xb, kly_v3(10, 1, 20), kly_v2(1, 1.5f));
    KlyPortalRenderer *pr = kly_portal_renderer_create(NULL, NULL, NULL);
    KlyPortalCamera cam = camera(kly_v3(0, 1, 0));
    KLY_REQUIRE(plan(pr, &s, &cam) == 1);
    uint32_t n;
    const KlyPortalView *v = kly_portal_planned(pr, &n);
    KLY_EXPECT_EQ_INT(v->decision, KLY_PORTAL_RENDER);
    KLY_EXPECT_EQ_INT(v->depth, 1);
    KLY_EXPECT_EQ_U64(v->portal, 0xa);
    KLY_EXPECT(!v->extruded);
    /* Centred on screen, 2 m wide at 5 m with a 60 degree lens: ~22 px. */
    KLY_EXPECT_NEAR((v->rect.x0 + v->rect.x1) * 0.5, W / 2.0, 0.5);
    KLY_EXPECT_NEAR(v->rect.x1 - v->rect.x0, 2.0 / (2.0 * 5.0 * tan(30.0 * KLY_DEG2RAD)) * W, 1.0);
    KLY_EXPECT(v->width >= v->rect.x1 - v->rect.x0 && v->width % 64 == 0);
    /* The virtual camera sits 5 m behind B, looking out through it (-X). */
    KLY_EXPECT(v->world == OUT);
    KLY_EXPECT(kly_iv3_eq(v->cell, kly_iv3(3, 0, -2)));
    KLY_EXPECT(kly_v3_near(v->cam_local, kly_v3(15, 1, 20), 1e-4f));
    KLY_EXPECT(kly_v3_near(kly_quat_rotate(v->cam_rot, kly_v3(0, 0, -1)), kly_v3(-1, 0, 0), 1e-5f));
    /* The projection is oblique on B's plane: B's centre is just past the
     * near plane, anything between the virtual camera and B is clipped. */
    KlyMat4 vvp = kly_mat4_mul(v->proj, v->view);
    KlyVec4 cb = kly_mat4_mul_v4(vvp, kly_v4(10 - 15, 0, 0, 1));
    KLY_EXPECT(cb.z / cb.w >= 0.0f && cb.z / cb.w < 0.05f);
    KlyVec4 cin = kly_mat4_mul_v4(vvp, kly_v4(-2, 0, 0, 1)); /* inside the wall behind B */
    KLY_EXPECT(cin.z < 0.0f);
    KlyVec4 cout = kly_mat4_mul_v4(vvp, kly_v4(-9, 0, 0, 1)); /* in front of B */
    KLY_EXPECT(cout.z / cout.w > 0.0f && cout.z / cout.w < 1.0f);
    /* ...and cropped: A's screen rectangle maps onto the target from its origin. */
    KlyVec4 ca = kly_mat4_mul_v4(kly_mat4_mul(v->proj, v->view), kly_v4(10 - 15, 1.5f, 1.0f, 1));
    float tx = (ca.x / ca.w * 0.5f + 0.5f) * (float)v->width;
    KlyVec4 sa = kly_mat4_mul_v4(kly_mat4_mul(cam.proj, kly_mat4_identity()), kly_v4(-1, 1.5f, -5, 1));
    float sx = (sa.x / sa.w * 0.5f + 0.5f) * (float)W;
    KLY_EXPECT_NEAR(tx, (sx - (float)v->origin[0]) * v->scale, 1e-2);
    kly_portal_renderer_destroy(pr);
}

KLY_TEST(portal_plan_culls_and_sorts) {
    Scene s = { 0 };
    link_pair(&s, 0xa, kly_v3(0, 1, -5), 0xb, kly_v3(10, 1, 20), kly_v2(1, 1.5f));
    link_pair(&s, 0xc, kly_v3(3, 1, -20), 0xd, kly_v3(10, 1, 40), kly_v2(1, 1.5f));   /* smaller on screen */
    link_pair(&s, 0xe, kly_v3(0, 1, 30), 0xf, kly_v3(10, 1, 60), kly_v2(1, 1.5f));    /* behind the camera */
    link_pair(&s, 0x10, kly_v3(80, 1, -5), 0x11, kly_v3(10, 1, 80), kly_v2(1, 1.5f)); /* off to the side */
    /* A portal facing away from the camera (yaw 180) is never looked into. */
    link(&s, 0x12, MAIN, HALL, frame(kly_v3(-3, 1, -8), KLY_PI, kly_v2(1, 1.5f)), 0x13, OUT, FIELD,
         frame(kly_v3(10, 1, 100), 0, kly_v2(1, 1.5f)));
    KlyPortalRenderer *pr = kly_portal_renderer_create(NULL, NULL, NULL);
    KlyPortalCamera cam = camera(kly_v3(0, 1, 0));
    KLY_REQUIRE(plan(pr, &s, &cam) == 2);
    uint32_t n;
    const KlyPortalView *v = kly_portal_planned(pr, &n);
    KLY_EXPECT_EQ_U64(v[0].portal, 0xa); /* largest first */
    KLY_EXPECT_EQ_U64(v[1].portal, 0xc);
    KLY_EXPECT(v[0].area > v[1].area);
    kly_portal_renderer_destroy(pr);
}

KLY_TEST(portal_plan_budget_and_recursion) {
    Scene s = { 0 };
    /* Two portals in the hall facing each other: a corridor of reflections. */
    link(&s, 0xa, MAIN, HALL, frame(kly_v3(0, 1, -5), 0, kly_v2(3, 3)), 0xb, MAIN, HALL,
         frame(kly_v3(0, 1, 5), KLY_PI, kly_v2(3, 3)));
    KlyPortalRenderer *pr = kly_portal_renderer_create(NULL, NULL, NULL);
    KlyPortalCamera cam = camera(kly_v3(0, 1, 0));
    uint32_t n = plan(pr, &s, &cam);
    const KlyPortalView *v = kly_portal_planned(pr, &n);
    /* Depth 1 and 2 render; the portal seen at depth 3 falls back. */
    KLY_REQUIRE(n == 3);
    KLY_EXPECT_EQ_INT(v[0].depth, 1);
    KLY_EXPECT_EQ_INT(v[0].decision, KLY_PORTAL_RENDER);
    KLY_EXPECT_EQ_INT(v[1].depth, 2);
    KLY_EXPECT_EQ_INT(v[1].parent, 0);
    KLY_EXPECT_EQ_INT(v[1].decision, KLY_PORTAL_RENDER);
    KLY_EXPECT_EQ_INT(v[2].depth, 3);
    KLY_EXPECT_EQ_INT(v[2].decision, KLY_PORTAL_FALLBACK);
    KLY_EXPECT(v[0].key != v[1].key && v[1].key != v[2].key);
    /* The view budget caps views per frame. */
    KlySettings *st = kly_settings_create();
    kly_settings_register_engine_defaults(st);
    kly_setting_set_int(st, "render.portal.views_per_frame", 1);
    kly_setting_set_int(st, "render.portal.recursion_depth", 4);
    kly_portal_renderer_apply_settings(pr, st);
    n = plan(pr, &s, &cam);
    v = kly_portal_planned(pr, &n);
    KLY_REQUIRE(n == 2);
    KLY_EXPECT_EQ_INT(v[0].decision, KLY_PORTAL_RENDER);
    KLY_EXPECT_EQ_INT(v[1].decision, KLY_PORTAL_FALLBACK); /* never rendered: no previous image */
    KlyPortalRenderStats stats = kly_portal_render_stats(pr);
    KLY_EXPECT_EQ_INT(stats.rendered, 1);
    KLY_EXPECT_EQ_INT(stats.fallback, 1);
    /* Recursion depth 0: no views at all. */
    kly_setting_set_int(st, "render.portal.recursion_depth", 0);
    kly_portal_renderer_apply_settings(pr, st);
    n = plan(pr, &s, &cam);
    v = kly_portal_planned(pr, &n);
    KLY_REQUIRE(n == 1);
    KLY_EXPECT(v[0].decision != KLY_PORTAL_RENDER);
    kly_settings_destroy(st);
    kly_portal_renderer_destroy(pr);
}

KLY_TEST(portal_plan_quality_and_override) {
    Scene s = { 0 };
    link_pair(&s, 0xa, kly_v3(-2, 1, -5), 0xb, kly_v3(10, 1, 20), kly_v2(1, 1.5f));
    link_pair(&s, 0xc, kly_v3(2, 1, -5), 0xd, kly_v3(10, 1, 40), kly_v2(1, 1.5f));
    for (uint32_t i = 0; i < s.n; ++i)
        if (s.s[i].guid == 0xc) s.s[i].quality = KLY_PORTAL_QUALITY_FULL;
    KlySettings *st = kly_settings_create();
    kly_settings_register_engine_defaults(st);
    KLY_REQUIRE(kly_setting_set_enum(st, "render.portal.quality", "reduced"));
    kly_settings_apply_pending(st, KLY_APPLY_NEXT_FRAME);
    KlyPortalRenderer *pr = kly_portal_renderer_create(NULL, NULL, NULL);
    kly_portal_renderer_apply_settings(pr, st);
    KlyPortalCamera cam = camera(kly_v3(0, 1, 0));
    uint32_t n = plan(pr, &s, &cam);
    const KlyPortalView *v = kly_portal_planned(pr, &n);
    KLY_REQUIRE(n == 2);
    for (uint32_t i = 0; i < n; ++i) {
        bool full = v[i].portal == 0xc;
        KLY_EXPECT_EQ_INT(v[i].reduced, !full);
        KLY_EXPECT_NEAR(v[i].scale, full ? 1.0 : 0.5, 0);
    }
    kly_settings_destroy(st);
    kly_portal_renderer_destroy(pr);
}

KLY_TEST(portal_plan_extrudes_at_the_plane) {
    Scene s = { 0 };
    link_pair(&s, 0xa, kly_v3(0, 1, -5), 0xb, kly_v3(10, 1, 20), kly_v2(1, 1.5f));
    KlyPortalRenderer *pr = kly_portal_renderer_create(NULL, NULL, NULL);
    /* 5 cm in front of the plane, inside the rectangle: the near plane would
     * cut the face open, so it becomes a box covering the whole screen. */
    KlyPortalCamera cam = camera(kly_v3(0.3f, 1.2f, -4.95f));
    uint32_t n = plan(pr, &s, &cam);
    const KlyPortalView *v = kly_portal_planned(pr, &n);
    KLY_REQUIRE(n == 1);
    KLY_EXPECT(v[0].extruded);
    KLY_EXPECT_NEAR(v[0].rect.x0, 0, 0);
    KLY_EXPECT_NEAR(v[0].rect.x1, W, 0);
    KLY_EXPECT_EQ_INT(kly_portal_render_stats(pr).extruded, 1);
    /* Further back it is a plain quad. */
    cam = camera(kly_v3(0.3f, 1.2f, -4.0f));
    plan(pr, &s, &cam);
    v = kly_portal_planned(pr, &n);
    KLY_EXPECT(!v[0].extruded);
    kly_portal_renderer_destroy(pr);
}

KLY_TEST(portal_plan_steady_state_does_not_allocate) {
    Scene s = { 0 };
    link_pair(&s, 0xa, kly_v3(0, 1, -5), 0xb, kly_v3(10, 1, 20), kly_v2(1, 1.5f));
    link_pair(&s, 0xc, kly_v3(3, 1, -20), 0xd, kly_v3(10, 1, 40), kly_v2(1, 1.5f));
    KlyPortalRenderer *pr = kly_portal_renderer_create(NULL, NULL, NULL);
    KlyPortalCamera cam = camera(kly_v3(0, 1, 0));
    for (int i = 0; i < 2; ++i) plan(pr, &s, &cam);
    int64_t live = kly_mem_live_allocations();
    for (int i = 0; i < 20; ++i) {
        cam.pos.x = 0.01f * (float)i;
        KLY_EXPECT_EQ_INT(plan(pr, &s, &cam), 2);
    }
    KLY_EXPECT_EQ_INT(kly_mem_live_allocations(), live);
    kly_portal_renderer_destroy(pr);
}

/* ---- GPU ------------------------------------------------------------------------------ */

/* frames: frames in flight. Tests spanning three frames use three, so no
 * frame slot (and its transient memory) is reused: synchronization
 * validation reports a write-after-write on reused transient buffers whose
 * first write has no barrier (an RHI matter, independent of portals). */
static KlyRhi *gpu(uint32_t frames) {
    static bool noted;
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "test_portal_render", .validation = KLY_RHI_VALIDATION_ON,
                                                .frames_in_flight = frames });
    if (!noted) {
        fprintf(stderr, "    note: %s\n", rhi ? "portal GPU tests on a Vulkan device" : "no Vulkan device, portal GPU tests skipped");
        noted = true;
    }
    return rhi;
}

static void gpu_done(KlyRhi *rhi) {
    kly_rhi_wait_idle(rhi);
    uint32_t live[4];
    kly_rhi_live_counts(rhi, live);
    KLY_EXPECT_EQ_INT(live[0] + live[1] + live[2] + live[3], 0);
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(rhi), 0);
    kly_rhi_destroy(rhi);
}

typedef struct CopyTex { KlyRgTexture src; KlyRgBuffer dst; } CopyTex;

static void exec_copy_tex(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const CopyTex *d = data;
    kly_cmd_copy_texture_to_buffer(cmd, kly_rg_get_texture(ctx, d->src), 0, 0, kly_rg_get_buffer(ctx, d->dst), 0);
}

static void readback_tex(KlyRenderGraph *g, KlyRgTexture t, KlyBuffer dst) {
    CopyTex d = { t, kly_rg_import_buffer(g, "readback", dst, 0, KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ) };
    KlyRgPass p = kly_rg_add_pass(g, "readback", KLY_QUEUE_GRAPHICS, exec_copy_tex, &d, sizeof d);
    kly_rg_use_texture(g, p, t, KLY_RHI_ACCESS_TRANSFER_READ);
    kly_rg_use_buffer(g, p, d.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
}

typedef struct Rgba8 { uint8_t r, g, b, a; } Rgba8;

/* A 24-vertex box with outward normals, CCW front faces. */
typedef struct Box {
    KlyVec3 pos[24], nrm[24];
    uint32_t idx[36];
} Box;

static void make_box(Box *b, KlyVec3 half) {
    static const float faces[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    for (int f = 0; f < 6; f++) {
        KlyVec3 n = kly_v3(faces[f][0], faces[f][1], faces[f][2]);
        KlyVec3 u = fabsf(n.y) > 0.5f ? kly_v3(1, 0, 0) : kly_v3(0, 1, 0);
        KlyVec3 v = kly_v3_cross(n, u);
        for (int k = 0; k < 4; k++) {
            float su = (k == 1 || k == 2) ? 1.0f : -1.0f, sv = (k >= 2) ? 1.0f : -1.0f;
            b->pos[f * 4 + k] = kly_v3_mul(kly_v3_add(n, kly_v3_add(kly_v3_scale(u, su), kly_v3_scale(v, sv))), half);
            b->nrm[f * 4 + k] = n;
        }
        uint32_t o = (uint32_t)f * 4, tri[6] = { o, o + 1, o + 2, o, o + 2, o + 3 };
        memcpy(&b->idx[f * 6], tri, sizeof tri);
    }
}

typedef struct GpuScene {
    Scene s;
    KlyRenderZone *box_zone;
    KlyViewZone vz;
    uint32_t requests;
} GpuScene;

/* Outdoors: blue sky and a green box in front of B; Main: red, empty. */
static bool scene_fn(void *user, const KlyPortalSceneRequest *req, KlyRenderView *v) {
    GpuScene *gs = user;
    gs->requests++;
    v->sun_direction = kly_v3(1, 0, 0);
    v->sun_color = kly_v3(0.8f, 0.8f, 0.8f);
    v->ambient = kly_v3(0.2f, 0.2f, 0.2f);
    if (req->world == OUT) {
        KlyIVec3 cs = CELL;
        gs->vz = (KlyViewZone){ gs->box_zone, kly_render_zone_offset(kly_iv3(3, 0, -2), req->camera_cell, req->camera_local,
                                                                    kly_dv3(cs.x, cs.y, cs.z)) };
        v->zones = &gs->vz;
        v->zone_count = 1;
        v->clear_color = kly_v4(0, 0, 1, 1);
        v->cull_flags = KLY_CULL_FRUSTUM;
    } else {
        v->clear_color = kly_v4(1, 0, 0, 1);
    }
    return true;
}

static Rgba8 px(const Rgba8 *img, int x, int y) { return img[y * W + x]; }
static bool is_green(Rgba8 p) { return p.g > 200 && p.r < 60 && p.b < 60; }
static bool is_red(Rgba8 p) { return p.r > 200 && p.g < 60 && p.b < 60; }

KLY_TEST(portal_render_shows_destination_inside_rect) {
    KlyRhi *rhi = gpu(3);
    if (!rhi) return;
    GpuScene gs = { 0 };
    link_pair(&gs.s, 0xa, kly_v3(0, 1, -5), 0xb, kly_v3(10, 1, 20), kly_v2(1, 1.5f));
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    Box box;
    make_box(&box, kly_v3(1, 1, 1));
    KlyCookMesh mesh = { 1, { .positions = box.pos, .normals = box.nrm, .vertex_count = 24, .indices = box.idx, .index_count = 36 } };
    KlyCookInstance inst = { 0, kly_mat4_translate(kly_v3(6, 1, 20)), 1 };
    KlyMaterialDesc mat = { .base_color = { 0, 1, 0, 1 }, .base_color_texture = KLY_BINDLESS_NONE };
    KlyZoneBatch batch;
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &mesh, .mesh_count = 1, .instances = &inst, .instance_count = 1,
                                                  .materials = &mat, .material_count = 1 }, &batch));
    gs.box_zone = kly_renderer_zone_create(r, &batch, &mat, 1);
    KlyPortalRenderer *pr = kly_portal_renderer_create(rhi, r, &(KlyPortalRendererDesc){ .scene = scene_fn, .user = &gs,
                                                                                         .fallback_color = { 0.5f, 0.5f, 0.5f, 1 } });
    KLY_REQUIRE(pr);
    KlySettings *st = kly_settings_create();
    kly_settings_register_engine_defaults(st);
    KlyPortalCamera cam = camera(kly_v3(0, 1, 0));
    KlyBuffer host[3];
    for (int f = 0; f < 3; ++f) host[f] = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = W * H * 4, .memory = KLY_MEMORY_READBACK, .name = "host" });
    KlyRenderGraph *g = kly_rg_create(rhi);
    KlyPortalDecision decisions[3];
    /* Frame 0 renders the view; with recursion depth 0, frame 1 reuses it
     * (previous frame) and frame 2 falls back. */
    for (int f = 0; f < 3; ++f) {
        if (f == 1) {
            kly_setting_set_int(st, "render.portal.recursion_depth", 0);
            kly_portal_renderer_apply_settings(pr, st);
        }
        kly_rg_reset(g);
        kly_rhi_frame_begin(rhi);
        KlyRenderView mv = { .view = kly_mat4_identity(), .proj = cam.proj, .width = W, .height = H };
        KlyPortalSceneRequest req = { MAIN, cam.anchor, cam.pos, false, 0, 0 };
        scene_fn(&gs, &req, &mv);
        KlyViewOutputs vo = kly_render_add_view(g, r, &mv, "main");
        KlyRgTexture out = kly_portal_render(g, pr, gs.s.s, gs.s.n, &cam, vo.color, vo.depth);
        readback_tex(g, out, host[f]);
        KlySyncPoint sp = kly_rg_execute(g);
        kly_rhi_frame_end(rhi);
        kly_rhi_sync_wait(rhi, sp);
        uint32_t n;
        decisions[f] = kly_portal_planned(pr, &n)->decision;
        KLY_EXPECT_EQ_INT(n, 1);
    }
    KLY_EXPECT_EQ_INT(decisions[0], KLY_PORTAL_RENDER);
    KLY_EXPECT_EQ_INT(decisions[1], KLY_PORTAL_PREVIOUS_FRAME);
    KLY_EXPECT_EQ_INT(decisions[2], KLY_PORTAL_FALLBACK);
    uint32_t n;
    const KlyPortalView *v = kly_portal_planned(pr, &n);
    int cx = W / 2, cy = H / 2;
    int rx0 = (int)ceilf(v->rect.x0) + 1, rx1 = (int)floorf(v->rect.x1) - 2, ry0 = (int)ceilf(v->rect.y0) + 1;
    for (int f = 0; f < 2; ++f) {
        const Rgba8 *img = kly_rhi_buffer_map(rhi, host[f]);
        /* Through the portal: the destination's green box in the middle and
         * its blue sky towards the rectangle's edge; Main's red outside. */
        KLY_EXPECT(is_green(px(img, cx, cy)));
        Rgba8 sky = px(img, rx0, ry0);
        KLY_EXPECT(sky.b > 200 && sky.r < 60);
        KLY_EXPECT(is_red(px(img, 2, 2)));
        KLY_EXPECT(is_red(px(img, rx0 - 3, cy)));
        KLY_EXPECT(is_red(px(img, rx1 + 4, cy)));
        uint32_t green = 0, red = 0;
        for (int i = 0; i < W * H; ++i) {
            green += is_green(img[i]);
            red += is_red(img[i]);
        }
        KLY_EXPECT(green > 20 && red > W * H / 2);
    }
    const Rgba8 *fb = kly_rhi_buffer_map(rhi, host[2]);
    Rgba8 c = px(fb, cx, cy);
    KLY_EXPECT(abs(c.r - 128) < 3 && abs(c.g - 128) < 3 && abs(c.b - 128) < 3);
    KLY_EXPECT(is_red(px(fb, 2, 2)));
    KLY_EXPECT_EQ_INT(gs.requests, 3 + 1); /* main view each frame + one portal view */
    kly_rg_destroy(g);
    for (int f = 0; f < 3; ++f) kly_rhi_buffer_destroy(rhi, host[f]);
    kly_settings_destroy(st);
    kly_portal_renderer_destroy(pr);
    kly_renderer_zone_destroy(r, gs.box_zone);
    kly_zone_batch_free(&batch);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

KLY_TEST(portal_render_recursive_views_on_gpu) {
    KlyRhi *rhi = gpu(0);
    if (!rhi) return;
    GpuScene gs = { 0 };
    /* Facing portals in the hall: views nest two deep, then fall back. */
    link(&gs.s, 0xa, MAIN, HALL, frame(kly_v3(0, 1, -5), 0, kly_v2(3, 3)), 0xb, MAIN, HALL,
         frame(kly_v3(0, 1, 5), KLY_PI, kly_v2(3, 3)));
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KlyPortalRenderer *pr = kly_portal_renderer_create(rhi, r, &(KlyPortalRendererDesc){ .scene = scene_fn, .user = &gs,
                                                                                         .fallback_color = { 0, 1, 0, 1 } });
    KlyPortalCamera cam = camera(kly_v3(0, 1, 0));
    KlyBuffer host = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = W * H * 4, .memory = KLY_MEMORY_READBACK, .name = "host" });
    KlyRenderGraph *g = kly_rg_create(rhi);
    kly_rhi_frame_begin(rhi);
    KlyRenderView mv = { .view = kly_mat4_identity(), .proj = cam.proj, .width = W, .height = H };
    KlyPortalSceneRequest req = { MAIN, cam.anchor, cam.pos, false, 0, 0 };
    scene_fn(&gs, &req, &mv);
    KlyViewOutputs vo = kly_render_add_view(g, r, &mv, "main");
    readback_tex(g, kly_portal_render(g, pr, gs.s.s, gs.s.n, &cam, vo.color, vo.depth), host);
    KlySyncPoint sp = kly_rg_execute(g);
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, sp);
    KlyPortalRenderStats stats = kly_portal_render_stats(pr);
    KLY_EXPECT_EQ_INT(stats.rendered, 2);
    KLY_EXPECT_EQ_INT(stats.fallback, 1);
    /* The innermost (depth 3) surface shows the fallback colour in the
     * middle of the screen; the rest is the red hall. */
    const Rgba8 *img = kly_rhi_buffer_map(rhi, host);
    KLY_EXPECT(is_green(px(img, W / 2, H / 2)));
    KLY_EXPECT(is_red(px(img, 1, 1)));
    kly_rg_destroy(g);
    kly_rhi_buffer_destroy(rhi, host);
    kly_portal_renderer_destroy(pr);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}
