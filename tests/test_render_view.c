/* View math tests: camera-relative offsets, portal link transforms, virtual
 * cameras, oblique near planes, screen rectangles, view budgets, pools. */
#include "kly_test.h"
#include "kly/render_view.h"

static float clip_depth(KlyMat4 proj, KlyVec3 p, float *w) {
    KlyVec4 c = kly_mat4_mul_v4(proj, kly_v4(p.x, p.y, p.z, 1));
    if (w) *w = c.w;
    return c.z / c.w;
}

static KlyVec3 mat_pos(KlyMat4 m) { return kly_v3(m.m[12], m.m[13], m.m[14]); }

KLY_TEST(render_zone_offset_is_exact_far_from_origin) {
    KlyDVec3 cell = kly_dv3(128, 64, 128);
    KlyIVec3 cam = kly_iv3(3000000, -2, -7000000);
    KlyVec3 local = kly_v3(10.5f, 2.0f, 3.25f);
    KlyVec3 o = kly_render_zone_offset(kly_iv3(3000001, -2, -7000000), cam, local, cell);
    KLY_EXPECT(o.x == 117.5f && o.y == -2.0f && o.z == -3.25f);
    o = kly_render_zone_offset(kly_iv3(2999999, -1, -7000002), cam, local, cell);
    KLY_EXPECT(o.x == -138.5f && o.y == 62.0f && o.z == -259.25f);
    /* Extreme cells do not overflow. */
    o = kly_render_zone_offset(kly_iv3(INT32_MAX, 0, 0), kly_iv3(INT32_MIN, 0, 0), kly_v3(0, 0, 0), cell);
    KLY_EXPECT_NEAR(o.x, 4294967295.0 * 128.0, 1e9);
}

static KlyMat4 portal_at(KlyVec3 pos, float yaw_deg) {
    return kly_mat4_trs(pos, kly_quat_axis_angle(kly_v3(0, 1, 0), yaw_deg * KLY_DEG2RAD), kly_v3(1, 1, 1));
}

KLY_TEST(render_portal_link_maps_front_to_front) {
    KlyMat4 a = portal_at(kly_v3(0, 0, 0), 0), b = portal_at(kly_v3(10, 2, -4), 90);
    KlyMat4 l = kly_portal_link_transform(a, b);
    /* A point 1 m in front of A (A's -Z) appears 1 m behind B: that's where
     * the virtual camera sits to look out of B's front. */
    KlyVec3 p = kly_mat4_mul_point(l, kly_v3(0.5f, 1, -1));
    KlyVec3 want = kly_mat4_mul_point(b, kly_v3(-0.5f, 1, 1));
    KLY_EXPECT(kly_v3_near(p, want, 1e-5f));
    /* Walking into A (+Z) means walking out of B's front (B's -Z). */
    KlyVec3 d = kly_mat4_mul_dir(l, kly_v3(0, 0, 1));
    KLY_EXPECT(kly_v3_near(d, kly_mat4_mul_dir(b, kly_v3(0, 0, -1)), 1e-5f));
    /* The reverse link undoes it. */
    KlyMat4 back = kly_mat4_mul(kly_portal_link_transform(b, a), l);
    KLY_EXPECT(kly_mat4_near(back, kly_mat4_identity(), 1e-5f));
}

KLY_TEST(render_portal_virtual_camera) {
    KlyMat4 a = portal_at(kly_v3(0, 0, 0), 0), b = portal_at(kly_v3(20, 0, 0), 180);
    /* Camera 3 m in front of A, looking into it (+Z). */
    KlyMat4 cam_world = kly_mat4_trs(kly_v3(0, 1, -3), kly_quat_look_rotation(kly_v3(0, 0, 1), kly_v3(0, 1, 0)),
                                     kly_v3(1, 1, 1));
    KlyMat4 view = kly_mat4_inverse(cam_world);
    KlyMat4 vv = kly_portal_virtual_view(view, kly_portal_link_transform(a, b));
    KlyMat4 vcam = kly_mat4_inverse(vv);
    KLY_EXPECT(kly_v3_near(mat_pos(vcam), kly_mat4_mul_point(b, kly_v3(0, 1, 3)), 1e-4f));
    /* It looks out of B's front: B's -Z in world. */
    KlyVec3 fwd = kly_mat4_mul_dir(vcam, kly_v3(0, 0, -1));
    KLY_EXPECT(kly_v3_near(fwd, kly_mat4_mul_dir(b, kly_v3(0, 0, -1)), 1e-4f));
}

KLY_TEST(render_oblique_near_plane) {
    KlyMat4 proj = kly_mat4_perspective(60 * KLY_DEG2RAD, 1.5f, 0.1f, 100.0f);
    /* Plane z = -5 in view space; the visible side is further away. */
    KlyVec4 c = kly_v4(0, 0, -1, -5);
    KlyMat4 ob = kly_projection_oblique(proj, c);
    /* x, y and w rows are untouched, so the side planes don't move. */
    for (int col = 0; col < 4; col++) {
        KLY_EXPECT(ob.m[col * 4 + 0] == proj.m[col * 4 + 0]);
        KLY_EXPECT(ob.m[col * 4 + 1] == proj.m[col * 4 + 1]);
        KLY_EXPECT(ob.m[col * 4 + 3] == proj.m[col * 4 + 3]);
    }
    float w;
    KLY_EXPECT_NEAR(clip_depth(ob, kly_v3(1, -1, -5), &w), 0.0, 1e-5); /* on the plane */
    KLY_EXPECT(w > 0);
    float dmid = clip_depth(ob, kly_v3(0, 0, -20), NULL);
    KLY_EXPECT(dmid > 0.0f && dmid < 1.0f);
    KLY_EXPECT(clip_depth(ob, kly_v3(0, 0, -3), NULL) < 0.0f); /* between camera and plane: clipped */
    /* Depth still increases with distance. */
    KLY_EXPECT(clip_depth(ob, kly_v3(0, 0, -40), NULL) > dmid);

    /* Tilted plane through (0,0,-5): points on it sit at depth 0. */
    KlyVec3 n = kly_v3_norm(kly_v3(0.4f, 0.2f, -1.0f));
    KlyVec4 ct = kly_v4(n.x, n.y, n.z, -kly_v3_dot(n, kly_v3(0, 0, -5)));
    KlyMat4 obt = kly_projection_oblique(proj, ct);
    KlyVec3 t = kly_v3_cross(n, kly_v3(0, 1, 0)); /* a direction within the plane */
    KlyVec3 on = kly_v3_add(kly_v3(0, 0, -5), kly_v3_scale(kly_v3_norm(t), 1.5f));
    KLY_EXPECT_NEAR(clip_depth(obt, on, NULL), 0.0, 1e-4);
    KLY_EXPECT(clip_depth(obt, kly_v3_add(kly_v3(0, 0, -5), kly_v3_scale(n, -1)), NULL) < 0.0f);
    float far_side = clip_depth(obt, kly_v3_add(kly_v3(0, 0, -5), kly_v3_scale(n, 10)), NULL);
    KLY_EXPECT(far_side > 0.0f && far_side <= 1.0f);
}

KLY_TEST(render_portal_view_clips_behind_destination) {
    KlyMat4 a = portal_at(kly_v3(0, 0, 0), 0), b = portal_at(kly_v3(50, 0, 0), 0);
    KlyMat4 cam_world = kly_mat4_trs(kly_v3(0, 0, -4), kly_quat_look_rotation(kly_v3(0, 0, 1), kly_v3(0, 1, 0)),
                                     kly_v3(1, 1, 1));
    KlyMat4 proj = kly_mat4_perspective(70 * KLY_DEG2RAD, 1.0f, 0.1f, 200.0f), vv, vp;
    kly_portal_view(kly_mat4_inverse(cam_world), proj, a, b, 0.01f, &vv, &vp);
    KlyMat4 vpm = kly_mat4_mul(vp, vv);
    /* The virtual camera is 4 m behind B (B local +Z); B's front is -Z. */
    KlyVec4 behind = kly_mat4_mul_v4(vpm, kly_v4(50, 0, 2, 1));   /* between camera and B */
    KlyVec4 front = kly_mat4_mul_v4(vpm, kly_v4(50, 0, -10, 1));  /* through the portal */
    KLY_EXPECT(behind.w > 0 && behind.z < 0);
    KLY_EXPECT(front.w > 0 && front.z / front.w > 0 && front.z / front.w < 1);
}

KLY_TEST(render_portal_screen_rect) {
    KlyMat4 view = kly_mat4_look_at(kly_v3(0, 0, 5), kly_v3(0, 0, 0), kly_v3(0, 1, 0));
    KlyMat4 vp = kly_mat4_mul(kly_mat4_perspective(90 * KLY_DEG2RAD, 1, 0.1f, 100), view);
    KlyVec3 quad[4] = { { -1, -1, 0 }, { 1, -1, 0 }, { 1, 1, 0 }, { -1, 1, 0 } };
    KlyScreenRect r;
    KLY_REQUIRE(kly_portal_screen_rect(vp, quad, 4, 1000, 1000, &r));
    KLY_EXPECT_NEAR(r.x0, 400, 0.5);
    KLY_EXPECT_NEAR(r.x1, 600, 0.5);
    KLY_EXPECT_NEAR(r.y0, 400, 0.5);
    KLY_EXPECT_NEAR(r.y1, 600, 0.5);
    KlyVec3 behind[4] = { { -1, -1, 9 }, { 1, -1, 9 }, { 1, 1, 9 }, { -1, 1, 9 } };
    KLY_EXPECT(!kly_portal_screen_rect(vp, behind, 4, 1000, 1000, &r));
    KlyVec3 crossing[4] = { { -1, -1, 9 }, { 1, -1, 9 }, { 1, 1, 0 }, { -1, 1, 0 } };
    KLY_REQUIRE(kly_portal_screen_rect(vp, crossing, 4, 1000, 1000, &r));
    KLY_EXPECT(r.x0 == 0 && r.x1 == 1000);
    KlyVec3 off[4] = { { 50, -1, 0 }, { 52, -1, 0 }, { 52, 1, 0 }, { 50, 1, 0 } };
    KLY_EXPECT(!kly_portal_screen_rect(vp, off, 4, 1000, 1000, &r));
}

KLY_TEST(render_portal_budget) {
    KlyPortalBudget b;
    kly_portal_budget_init(&b, 0, 0);
    KLY_EXPECT_EQ_INT(b.max_depth, 2);
    KLY_EXPECT_EQ_INT(b.max_views, 6);
    uint64_t keys[7];
    for (int i = 0; i < 7; i++) keys[i] = kly_portal_view_key(0, 100 + i);
    kly_portal_budget_begin_frame(&b);
    for (int i = 0; i < 6; i++) KLY_EXPECT_EQ_INT(kly_portal_budget_request(&b, keys[i], 1), KLY_PORTAL_RENDER);
    KLY_EXPECT_EQ_INT(kly_portal_budget_request(&b, keys[6], 1), KLY_PORTAL_FALLBACK); /* never rendered */
    /* Next frame the seventh portal is largest and goes first. */
    kly_portal_budget_begin_frame(&b);
    KLY_EXPECT_EQ_INT(kly_portal_budget_request(&b, keys[6], 1), KLY_PORTAL_RENDER);
    for (int i = 0; i < 5; i++) KLY_EXPECT_EQ_INT(kly_portal_budget_request(&b, keys[i], 1), KLY_PORTAL_RENDER);
    KLY_EXPECT_EQ_INT(kly_portal_budget_request(&b, keys[5], 1), KLY_PORTAL_PREVIOUS_FRAME);
    /* Recursion limit: depth 3 is never rendered. */
    uint64_t deep = kly_portal_view_key(kly_portal_view_key(keys[0], 7), 8);
    KLY_EXPECT_EQ_INT(kly_portal_budget_request(&b, deep, 3), KLY_PORTAL_FALLBACK);
    kly_portal_budget_begin_frame(&b);
    KLY_EXPECT_EQ_INT(kly_portal_budget_request(&b, keys[5], 2), KLY_PORTAL_RENDER);
    kly_portal_budget_begin_frame(&b);
    kly_portal_budget_begin_frame(&b);
    /* Two frames since it rendered: last frame's image is gone. */
    b.views_used = b.max_views;
    KLY_EXPECT_EQ_INT(kly_portal_budget_request(&b, keys[5], 1), KLY_PORTAL_FALLBACK);
    /* Keys depend on the whole path. */
    KLY_EXPECT(kly_portal_view_key(kly_portal_view_key(0, 1), 2) != kly_portal_view_key(kly_portal_view_key(0, 2), 1));
    KLY_EXPECT(kly_portal_view_key(0, 1) != kly_portal_view_key(kly_portal_view_key(0, 1), 1));
    kly_portal_budget_free(&b);
}

KLY_TEST(render_portal_target_pool) {
    KlyPortalPool p = { 0 };
    bool is_new, prev;
    kly_portal_pool_begin_frame(&p); /* frame 1 */
    uint32_t s1 = kly_portal_pool_acquire(&p, 11, 100, 50, &is_new, &prev);
    KLY_EXPECT(is_new && !prev);
    KLY_EXPECT_EQ_INT(p.slots.data[s1].width, 128);
    KLY_EXPECT_EQ_INT(p.slots.data[s1].height, 64);
    uint32_t s3 = kly_portal_pool_acquire(&p, 33, 300, 300, &is_new, &prev);
    KLY_EXPECT(is_new && s3 != s1);
    kly_portal_pool_begin_frame(&p); /* frame 2: 33 not drawn */
    KLY_EXPECT_EQ_INT(kly_portal_pool_acquire(&p, 11, 110, 60, &is_new, &prev), s1); /* same bucket */
    KLY_EXPECT(!is_new && prev);
    KLY_EXPECT_EQ_INT(kly_portal_pool_find(&p, 33), s3); /* still holds last frame's image */
    uint32_t s2 = kly_portal_pool_acquire(&p, 22, 300, 300, &is_new, &prev);
    KLY_EXPECT(s2 != s3 && is_new); /* 33's slot may still be needed */
    kly_portal_pool_begin_frame(&p); /* frame 3: 33 has been idle a full frame */
    KLY_EXPECT_EQ_INT(kly_portal_pool_find(&p, 33), UINT32_MAX);
    uint32_t s4 = kly_portal_pool_acquire(&p, 44, 260, 290, &is_new, &prev);
    KLY_EXPECT_EQ_INT(s4, s3);
    KLY_EXPECT(!is_new && !prev); /* texture reused, contents are 33's */
    /* Resizing a live view keeps its slot but needs a new texture. */
    KLY_EXPECT_EQ_INT(kly_portal_pool_acquire(&p, 11, 500, 60, &is_new, &prev), s1);
    KLY_EXPECT(is_new && !prev);
    kly_portal_pool_free(&p);
}
