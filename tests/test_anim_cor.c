/* Centre-of-rotation skinning (CPU reference): the precomputed centres
 * (kly_anim_compute_centers), the deformer's mode against linear blending
 * on a bent and a twisted tube, rigid motion, one-influence vertices, the
 * mesh contract and the deformed bounds. */
#include "kly_test.h"
#include "kly/anim.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define PI 3.14159265358979f

/* A closed tube along +Y (y = 0..2, radius 0.2): RINGS rings of SEG
 * vertices, a centre vertex capping each end. Joint 0 ("base") at the
 * origin, joint 1 ("tip") at y = 1; the tip's weight rises smoothly over
 * y = 0.7..1.3. */
#define RINGS 33u
#define SEG 16u
#define TUBE_VC (RINGS * SEG + 2u)
#define TUBE_IC ((RINGS - 1u) * SEG * 6u + SEG * 6u)
#define TUBE_R 0.2f

typedef struct CorTube {
    KlyVec3 pos[TUBE_VC], centers[TUBE_VC];
    uint32_t idx[TUBE_IC];
    KlyVertexSkin skin[TUBE_VC];
    uint32_t vc, ic;
} CorTube;

static float tip_weight(float y) {
    float x = (y - 0.7f) / 0.6f;
    x = x < 0 ? 0 : x > 1 ? 1 : x;
    return x * x * (3.0f - 2.0f * x);
}

static void tube_build(CorTube *t) {
    memset(t, 0, sizeof *t);
    for (uint32_t r = 0; r < RINGS; r++)
        for (uint32_t s = 0; s < SEG; s++) {
            float a = (float)s / (float)SEG * 2.0f * PI, y = 2.0f * (float)r / (float)(RINGS - 1);
            uint32_t v = r * SEG + s;
            t->pos[v] = kly_v3(TUBE_R * cosf(a), y, TUBE_R * sinf(a));
            float w = tip_weight(y);
            t->skin[v] = (KlyVertexSkin){ { 0, 1, 0, 0 }, { 1.0f - w, w, 0, 0 } };
        }
    uint32_t bot = RINGS * SEG, top = bot + 1;
    t->pos[bot] = kly_v3(0, 0, 0);
    t->pos[top] = kly_v3(0, 2, 0);
    t->skin[bot] = (KlyVertexSkin){ { 0, 0, 0, 0 }, { 1, 0, 0, 0 } };
    t->skin[top] = (KlyVertexSkin){ { 1, 0, 0, 0 }, { 1, 0, 0, 0 } };
    t->vc = TUBE_VC;
    for (uint32_t r = 0; r + 1 < RINGS; r++)
        for (uint32_t s = 0; s < SEG; s++) {
            uint32_t a = r * SEG + s, b = r * SEG + (s + 1) % SEG, c = a + SEG, d = b + SEG;
            uint32_t q[6] = { a, c, b, b, c, d };
            for (int k = 0; k < 6; k++) t->idx[t->ic++] = q[k];
        }
    for (uint32_t s = 0; s < SEG; s++) {
        uint32_t s1 = (s + 1) % SEG, l = (RINGS - 1) * SEG;
        uint32_t q[6] = { bot, s, s1, top, l + s1, l + s };
        for (int k = 0; k < 6; k++) t->idx[t->ic++] = q[k];
    }
}

static KlyAnimMesh *tube_anim_mesh(CorTube *t, bool centers) {
    static const char *joints[2] = { "base", "tip" };
    KlyAnimMeshDesc d = { 0 };
    d.name = "cor tube";
    d.id = 77;
    d.geometry = (KlyMeshData){ .positions = t->pos, .vertex_count = t->vc, .indices = t->idx, .index_count = t->ic };
    d.skin = t->skin;
    d.joints = (KlySkinDesc){ 2, joints, NULL };
    d.centers = centers ? t->centers : NULL;
    return kly_anim_mesh_create(&d);
}

/* The tip turned by `angle` about `axis` through the joint at (0, 1, 0). */
static void tube_palette(KlyVec3 axis, float angle, KlyMat4 *pal) {
    pal[0] = kly_mat4_identity();
    pal[1] = kly_mat4_mul(kly_mat4_translate(kly_v3(0, 1, 0)),
                          kly_mat4_mul(kly_mat4_from_quat(kly_quat_axis_angle(axis, angle)), kly_mat4_translate(kly_v3(0, -1, 0))));
}

/* Enclosed volume (divergence theorem over the closed surface). */
static double volume(const KlyVec3 *p, const uint32_t *idx, uint32_t ic) {
    double v = 0;
    for (uint32_t i = 0; i < ic; i += 3) {
        KlyVec3 a = p[idx[i]], b = p[idx[i + 1]], c = p[idx[i + 2]];
        KlyVec3 x = kly_v3_cross(b, c);
        v += ((double)a.x * x.x + (double)a.y * x.y + (double)a.z * x.z) / 6.0;
    }
    return fabs(v);
}

KLY_TEST(anim_cor_centers_on_the_axis_and_deterministic) {
    static CorTube t;
    tube_build(&t);
    static KlyVec3 again[TUBE_VC];
    KLY_REQUIRE(kly_anim_compute_centers(t.pos, t.vc, t.idx, t.ic, t.skin, NULL, 0.0f, t.centers));
    KLY_REQUIRE(kly_anim_compute_centers(t.pos, t.vc, t.idx, t.ic, t.skin, NULL, KLY_ANIM_CENTERS_SIGMA, again));
    /* two runs: the same bytes (sigma 0 is the default) */
    KLY_EXPECT(memcmp(t.centers, again, sizeof again) == 0);
    uint32_t blended = 0;
    for (uint32_t v = 0; v < t.vc; v++) {
        float w = t.skin[v].weights[1];
        if (w <= 0.0f || w >= 1.0f) {
            /* one influence: its own position */
            KLY_EXPECT(memcmp(&t.centers[v], &t.pos[v], sizeof(KlyVec3)) == 0);
            continue;
        }
        blended++;
        /* a blended vertex's centre is near the bone axis (the ring's
         * centroids average out around it), and inside the blend zone */
        KlyVec3 c = t.centers[v];
        KLY_EXPECT(sqrtf(c.x * c.x + c.z * c.z) < 0.1f * TUBE_R);
        KLY_EXPECT(c.y > 0.55f && c.y < 1.45f);
    }
    KLY_EXPECT(blended >= 8 * SEG);
    /* rings with the same weights share centres (symmetry about the axis) */
    uint32_t r = RINGS / 2;
    KLY_EXPECT(kly_v3_near(t.centers[r * SEG], t.centers[r * SEG + SEG / 2], 1e-5f));
    /* the second stream counts like the first: weights split over both */
    static KlyVertexSkin s1[TUBE_VC], s2[TUBE_VC];
    for (uint32_t v = 0; v < t.vc; v++) {
        /* each joint's weight by joint, not by slot (the top cap's vertex
         * names the tip in slot 0) */
        float w0 = 0.0f, w1 = 0.0f;
        for (int k = 0; k < 4; k++) {
            if (t.skin[v].joints[k] == 0) w0 += t.skin[v].weights[k];
            else w1 += t.skin[v].weights[k];
        }
        s1[v] = (KlyVertexSkin){ { 1, 0, 0, 0 }, { 0.5f * w1, w0, 0, 0 } };
        s2[v] = (KlyVertexSkin){ { 1, 0, 0, 0 }, { 0.5f * w1, 0, 0, 0 } };
    }
    KLY_REQUIRE(kly_anim_compute_centers(t.pos, t.vc, t.idx, t.ic, s1, s2, 0.0f, again));
    /* (the same sorted, merged influences: the same bytes) */
    KLY_EXPECT(memcmp(again, t.centers, sizeof again) == 0);
    /* bad input */
    uint32_t bad[3] = { 0, 1, TUBE_VC };
    KLY_EXPECT(!kly_anim_compute_centers(t.pos, t.vc, bad, 3, t.skin, NULL, 0.0f, again));
    KLY_EXPECT(!kly_anim_compute_centers(NULL, t.vc, t.idx, t.ic, t.skin, NULL, 0.0f, again));
    /* no skin: every centre is its vertex */
    KLY_REQUIRE(kly_anim_compute_centers(t.pos, t.vc, t.idx, t.ic, NULL, NULL, 0.0f, again));
    KLY_EXPECT(memcmp(again, t.pos, sizeof again) == 0);
}

KLY_TEST(anim_cor_keeps_volume_better_than_linear) {
    static CorTube t;
    tube_build(&t);
    KLY_REQUIRE(kly_anim_compute_centers(t.pos, t.vc, t.idx, t.ic, t.skin, NULL, 0.0f, t.centers));
    KlyAnimMesh *m = tube_anim_mesh(&t, true);
    KLY_REQUIRE(m);
    static KlyVec3 lbs[TUBE_VC], cor[TUBE_VC];
    double rest = volume(t.pos, t.idx, t.ic);
    /* a 90 degree bend about Z, and a 120 degree twist about the bone */
    struct { KlyVec3 axis; float angle; } cases[2] = { { { 0, 0, 1 }, PI / 2 }, { { 0, 1, 0 }, PI * 2 / 3 } };
    for (int c = 0; c < 2; c++) {
        KlyMat4 pal[2];
        tube_palette(cases[c].axis, cases[c].angle, pal);
        kly_anim_deform(m, NULL, pal, KLY_SKINNING_LINEAR, &(KlyDeformOut){ lbs, NULL, NULL });
        kly_anim_deform(m, NULL, pal, KLY_SKINNING_CENTER_OF_ROTATION, &(KlyDeformOut){ cor, NULL, NULL });
        double el = fabs(volume(lbs, t.idx, t.ic) - rest) / rest, ec = fabs(volume(cor, t.idx, t.ic) - rest) / rest;
        printf("    cor tube case %d: volume change linear %.2f%%, centres of rotation %.2f%%\n", c, el * 100.0, ec * 100.0);
        KLY_EXPECT(el > 0.01);       /* linear blending loses volume at the joint */
        KLY_EXPECT(ec < 0.5 * el);   /* centres of rotation much less */
        /* the narrowest cross-section near the joint: linear blending
         * collapses it (candy wrapper on the twist), CoR keeps the radius */
        float min_l = 1e9f, min_c = 1e9f;
        for (uint32_t r = 0; r < RINGS; r++) {
            float y = 2.0f * (float)r / (float)(RINGS - 1);
            if (y < 0.8f || y > 1.2f) continue;
            for (uint32_t s = 0; s < SEG / 2; s++) {
                uint32_t a = r * SEG + s, b = a + SEG / 2;
                min_l = fminf(min_l, kly_v3_dist(lbs[a], lbs[b]));
                min_c = fminf(min_c, kly_v3_dist(cor[a], cor[b]));
            }
        }
        KLY_EXPECT(min_c > min_l);
        /* the deformed bounds hold the centre-of-rotation output */
        KlyAabb bb = kly_anim_deformed_bounds(m, NULL, pal);
        for (uint32_t v = 0; v < t.vc; v++) KLY_EXPECT(kly_aabb_contains(bb, (KlyAabb){ cor[v], cor[v] }));
    }
    kly_anim_mesh_destroy(m);
}

KLY_TEST(anim_cor_rigid_and_one_influence) {
    static CorTube t;
    tube_build(&t);
    KLY_REQUIRE(kly_anim_compute_centers(t.pos, t.vc, t.idx, t.ic, t.skin, NULL, 0.0f, t.centers));
    KlyAnimMesh *m = tube_anim_mesh(&t, true);
    KLY_REQUIRE(m);
    static KlyVec3 out[TUBE_VC], nrm[TUBE_VC], lbs[TUBE_VC], lnrm[TUBE_VC];
    /* every joint the same rigid motion (with a uniform scale): exact */
    KlyMat4 rigid = kly_mat4_mul(kly_mat4_translate(kly_v3(1, -2, 0.5f)),
                                 kly_mat4_mul(kly_mat4_from_quat(kly_quat_axis_angle(kly_v3_norm(kly_v3(1, 2, -1)), 1.1f)),
                                              kly_mat4_scale(kly_v3(1.5f, 1.5f, 1.5f))));
    KlyMat4 pal[2] = { rigid, rigid };
    kly_anim_deform(m, NULL, pal, KLY_SKINNING_CENTER_OF_ROTATION, &(KlyDeformOut){ out, nrm, NULL });
    KlyMeshData g = kly_anim_mesh_geometry(m);
    for (uint32_t v = 0; v < t.vc; v++) {
        KLY_EXPECT(kly_v3_near(out[v], kly_mat4_mul_point(rigid, t.pos[v]), 1e-5f));
        KLY_EXPECT(kly_v3_near(nrm[v], kly_v3_norm(kly_mat4_mul_dir(rigid, g.normals[v])), 1e-5f));
    }
    /* one influence: linear blending's position (the centre is the vertex) */
    tube_palette(kly_v3(0, 0, 1), PI / 3, pal);
    kly_anim_deform(m, NULL, pal, KLY_SKINNING_CENTER_OF_ROTATION, &(KlyDeformOut){ out, nrm, NULL });
    kly_anim_deform(m, NULL, pal, KLY_SKINNING_LINEAR, &(KlyDeformOut){ lbs, lnrm, NULL });
    uint32_t single = 0;
    for (uint32_t v = 0; v < t.vc; v++) {
        float w = t.skin[v].weights[1];
        if (w > 0.0f && w < 1.0f) continue;
        single++;
        KLY_EXPECT(kly_v3_near(out[v], lbs[v], 0.0f)); /* bit-equal but for the sign of zero */
        KLY_EXPECT(kly_v3_near(nrm[v], lnrm[v], 1e-5f));
    }
    KLY_EXPECT(single > RINGS * SEG / 2);
    kly_anim_mesh_destroy(m);
}

KLY_TEST(anim_cor_mesh_contract) {
    static CorTube t;
    tube_build(&t);
    KLY_REQUIRE(kly_anim_compute_centers(t.pos, t.vc, t.idx, t.ic, t.skin, NULL, 0.0f, t.centers));
    KlyAnimMesh *m = tube_anim_mesh(&t, true), *plain = tube_anim_mesh(&t, false);
    KLY_REQUIRE(m && plain);
    KLY_REQUIRE(kly_anim_mesh_centers(m));
    KLY_EXPECT(kly_anim_mesh_centers(m) != t.centers); /* copied */
    KLY_EXPECT(memcmp(kly_anim_mesh_centers(m), t.centers, sizeof t.centers) == 0);
    KLY_EXPECT(kly_anim_mesh_centers(plain) == NULL);
    KLY_EXPECT(kly_anim_mesh_hash(m) != kly_anim_mesh_hash(plain));
    /* without centres the mode skins linearly */
    static KlyVec3 a[TUBE_VC], b[TUBE_VC];
    KlyMat4 pal[2];
    tube_palette(kly_v3(0, 0, 1), PI / 2, pal);
    kly_anim_deform(plain, NULL, pal, KLY_SKINNING_CENTER_OF_ROTATION, &(KlyDeformOut){ a, NULL, NULL });
    kly_anim_deform(plain, NULL, pal, KLY_SKINNING_LINEAR, &(KlyDeformOut){ b, NULL, NULL });
    KLY_EXPECT(memcmp(a, b, sizeof a) == 0);
    /* a re-bake with other centres: the skin changed, the same topology */
    KlyVec3 keep = t.centers[RINGS / 2 * SEG];
    t.centers[RINGS / 2 * SEG] = kly_v3(0, 1.1f, 0);
    KlyAnimMesh *m2 = tube_anim_mesh(&t, true);
    KLY_REQUIRE(m2);
    KLY_EXPECT_EQ_INT(kly_anim_mesh_assign(m, m2), KLY_ANIM_MESH_CHANGED_SKIN);
    KLY_EXPECT(kly_v3_near(kly_anim_mesh_centers(m)[RINGS / 2 * SEG], kly_v3(0, 1.1f, 0), 0));
    /* centres present or not is topology */
    KlyAnimMesh *p2 = tube_anim_mesh(&t, false);
    KLY_EXPECT_EQ_U64(kly_anim_mesh_assign(m, p2), UINT32_MAX);
    kly_anim_mesh_destroy(p2);
    t.centers[RINGS / 2 * SEG] = keep;
    /* rejected: a non-finite centre, centres without skin */
    t.centers[3].y = NAN;
    KLY_EXPECT(tube_anim_mesh(&t, true) == NULL);
    t.centers[3] = t.pos[3];
    static const char *joints[2] = { "base", "tip" };
    KlyAnimMeshDesc d = { 0 };
    d.geometry = (KlyMeshData){ .positions = t.pos, .vertex_count = t.vc, .indices = t.idx, .index_count = t.ic };
    d.joints = (KlySkinDesc){ 2, joints, NULL };
    d.centers = t.centers;
    KLY_EXPECT(kly_anim_mesh_create(&d) == NULL);
    kly_anim_mesh_destroy(m);
    kly_anim_mesh_destroy(plain);
}
