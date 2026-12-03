/* The template cage: a closed polygon mesh around the body field, built
 * from rings swept along the skeleton. Ring vertices are placed by casting
 * from the bone axis onto the field, so the cage hugs the body; rings sit
 * at and around every joint, which become the edge loops that deform well
 * after subdivision. Limbs leave the torso through faces of its rings
 * (box-modelling extrusions), fingers through the faces of the knuckle
 * ring, and the face has inset eye sockets and a mouth with a closed lip
 * line and an interior, both placed analytically.
 *
 * Faces are built without regard to winding and oriented at the end by
 * walking the surface from one face of known orientation. */
#include "character_internal.h"

#define MAXR 16

typedef struct Cage {
    PolyMesh *m;
    const CharBody *b;
    CageOut *out;
} Cage;

static uint32_t vtx(Cage *cg, KlyVec3 p, bool fixed) { return poly_vertex(cg->m, p, fixed); }
static KlyVec3 vp(Cage *cg, uint32_t v) { return cg->m->pos.data[v]; }

static void face(Cage *cg, const uint32_t *idx, uint32_t n, uint8_t part, uint8_t band, uint16_t flags) {
    poly_face(cg->m, idx, n, (FaceTag){ part, band, flags });
}

static KlyVec3 surf(Cage *cg, KlyVec3 c, KlyVec3 d, uint32_t mask, float tmax) {
    KlyVec3 o;
    if (body_sdf(cg->b, c, mask) >= 0) return kly_v3_add(c, kly_v3_scale(d, 0.01f));
    body_ray(cg->b, c, d, mask, tmax, &o);
    return o;
}

static KlyVec3 perp_dir(KlyVec3 v, KlyVec3 axis) {
    return kly_v3_norm(kly_v3_sub(v, kly_v3_scale(axis, kly_v3_dot(v, axis))));
}

/* Polygons between a small ring S (m) and a large ring L (n), both closed,
 * same rotational direction, S[0] aligned with L[0]. */
static void bridge(Cage *cg, const uint32_t *S, uint32_t m, const uint32_t *L, uint32_t n, uint8_t part, uint8_t band,
                   uint16_t flags) {
    for (uint32_t i = 0; i < m; ++i) {
        uint32_t b0 = (2 * i * n + m) / (2 * m), b1 = (2 * (i + 1) * n + m) / (2 * m);
        uint32_t poly[MAXR + 4], k = 0;
        poly[k++] = S[i];
        poly[k++] = S[(i + 1) % m];
        for (uint32_t j = b1 + 1; j-- > b0;) poly[k++] = L[j % n];
        face(cg, poly, k, part, band, flags);
    }
}

/* Quads between two rings of the same size. */
static void band_quads(Cage *cg, const uint32_t *A, const uint32_t *B, uint32_t n, uint8_t part, uint8_t band,
                       uint16_t flags) {
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t q[4] = { A[i], A[(i + 1) % n], B[(i + 1) % n], B[i] };
        face(cg, q, 4, part, band, flags);
    }
}

typedef struct Tube {
    uint32_t nrings;
    KlyVec3 c[12], axis[12];
    uint32_t mask;
    uint8_t part, band0;
    float even, tmax;
} Tube;

/* Sweeps rings from a base loop; rings[k][i] receives the vertex ids. */
static void tube(Cage *cg, const uint32_t *base, uint32_t n, const Tube *t, uint32_t rings[][MAXR]) {
    KlyVec3 a0 = kly_v3_norm(t->axis[0]);
    KlyVec3 d[MAXR], o = t->c[0];
    for (uint32_t i = 0; i < n; ++i) d[i] = perp_dir(kly_v3_sub(vp(cg, base[i]), o), a0);
    /* even out the angular spacing, keeping the order */
    KlyVec3 u = d[0], w = kly_v3_cross(a0, u);
    float ang[MAXR], acc = 0;
    ang[0] = 0;
    for (uint32_t i = 1; i < n; ++i) {
        float a = cm_atan2(kly_v3_dot(d[i], w), kly_v3_dot(d[i], u));
        float prev = ang[i - 1];
        while (a < prev - KLY_PI) a += 2 * KLY_PI;
        while (a > prev + KLY_PI) a -= 2 * KLY_PI;
        ang[i] = a;
    }
    acc = ang[n - 1] - ang[0];
    float sgn = acc >= 0 ? 1.0f : -1.0f;
    for (uint32_t i = 0; i < n; ++i) {
        float e = sgn * 2.0f * KLY_PI * (float)i / (float)n;
        float a = cm_lerp(ang[i], e, t->even);
        d[i] = kly_v3_add(kly_v3_scale(u, cm_cos(a)), kly_v3_scale(w, cm_sin(a)));
    }
    for (uint32_t k = 0; k < t->nrings; ++k) {
        KlyQuat q = cm_quat_between(a0, kly_v3_norm(t->axis[k]));
        for (uint32_t i = 0; i < n; ++i)
            rings[k][i] = vtx(cg, surf(cg, t->c[k], kly_quat_rotate(q, d[i]), t->mask, t->tmax), false);
        band_quads(cg, k ? rings[k - 1] : base, rings[k], n, t->part, (uint8_t)(t->band0 + k), 0);
    }
}

static void cap(Cage *cg, const uint32_t *ring, uint32_t n, uint8_t part, uint8_t band, uint16_t flags) {
    face(cg, ring, n, part, band, flags);
}

static void set_loop(Cage *cg, CutLoop l, const uint32_t *ring, uint32_t n, uint8_t band) {
    U32Vec *v = &cg->out->loops[l];
    kly_vec_clear(v);
    for (uint32_t i = 0; i < n; ++i) kly_vec_push(v, ring[i]);
    cg->out->cut_band[l] = band;
}

/* ---- limbs ---- */

static void build_arm(Cage *cg, int side, const uint32_t *socket) {
    const CharBody *b = cg->b;
    int o = side ? J_SIDE_OFFSET : 0, go = side ? (G_ARM_R - G_ARM_L) : 0;
    KlyVec3 sh = b->joint[J_ARM_L + o], el = b->joint[J_FOREARM_L + o], wr = b->joint[J_HAND_L + o];
    KlyVec3 ua = kly_v3_norm(kly_v3_sub(el, sh)), fa = kly_v3_norm(kly_v3_sub(wr, el));
    Tube t = { .nrings = 7, .mask = GB(G_ARM_L + go), .part = (uint8_t)(G_ARM_L + go), .band0 = 0, .even = 0.6f,
               .tmax = 0.2f };
    const float at[7] = { 0.07f, 0.32f, 0.70f, 1.0f, 0.25f, 0.62f, 1.0f };
    for (int k = 0; k < 7; ++k) {
        if (k < 4) {
            t.c[k] = kly_v3_lerp(sh, el, at[k]);
            t.axis[k] = k == 3 ? kly_v3_norm(kly_v3_add(ua, fa)) : ua;
        } else {
            t.c[k] = kly_v3_lerp(el, wr, at[k]);
            t.axis[k] = fa;
        }
    }
    uint32_t A[7][MAXR];
    tube(cg, socket, 6, &t, A);
    set_loop(cg, side ? CUT_ARM_R_ROOT : CUT_ARM_L_ROOT, A[0], 6, 1);
    set_loop(cg, side ? CUT_ARM_R_MID : CUT_ARM_L_MID, A[3], 6, 4);
    set_loop(cg, side ? CUT_ARM_R_DIST : CUT_ARM_L_DIST, A[6], 6, 7);

    /* hand frame (as in body_eval) */
    KlyVec3 hax = fa;
    KlyVec3 hw = perp_dir(kly_v3(0, 0, 1), hax);
    KlyVec3 hpn = kly_v3_norm(kly_v3_cross(hw, hax));
    KlyVec3 pn_ref = side ? kly_v3(0.70710678f, -0.70710678f, 0) : kly_v3(-0.70710678f, -0.70710678f, 0);
    if (kly_v3_dot(hpn, pn_ref) < 0) hpn = kly_v3_neg(hpn);
    KlyVec3 hdo = kly_v3_neg(hpn);
    float hz = kly_v3_dist(wr, b->joint[J_MIDDLE1_L + o]) / 0.097f;
    float s = 0.0155f * hz;
    uint8_t hp = (uint8_t)(G_HAND_L + go);
    uint32_t mask = GB(hp);
    const float along[3] = { 0.012f, 0.045f, 0.083f };
    uint32_t P[3][MAXR];
    for (int k = 0; k < 3; ++k) {
        KlyVec3 c = kly_v3_add(wr, kly_v3_scale(hax, along[k] * hz));
        for (int j = 0; j < 10; ++j) {
            bool palmar = j < 5;
            float wj = palmar ? 2.0f - (float)j : -2.0f + (float)(j - 5);
            KlyVec3 sd = palmar ? hpn : hdo;
            KlyVec3 dir = sd;
            if (wj > 1.5f || wj < -1.5f) dir = kly_v3_norm(kly_v3_add(sd, kly_v3_scale(hw, wj > 0 ? 0.9f : -0.9f)));
            KlyVec3 org = kly_v3_add(c, kly_v3_scale(hw, 0.8f * wj * s));
            P[k][j] = vtx(cg, surf(cg, org, dir, mask, 0.08f), false);
        }
    }
    bridge(cg, A[6], 6, P[0], 10, hp, 0, FL_PALM);
    /* palm sides; the +w side from P0 to P2 grows the thumb */
    for (int k = 0; k < 2; ++k)
        for (int i = 0; i < 10; ++i) {
            if (i == 9) continue;
            uint32_t q[4] = { P[k][i], P[k][(i + 1) % 10], P[k + 1][(i + 1) % 10], P[k + 1][i] };
            face(cg, q, 4, hp, (uint8_t)(k + 1), FL_PALM);
        }
    /* thumb */
    {
        int j1 = J_THUMB1_L + o;
        KlyVec3 t1 = b->joint[j1], t2 = b->joint[j1 + 1], t3 = b->joint[j1 + 2], tip = b->tail[j1 + 2];
        /* The thumb grows from the whole outer side of the hand, wrist to
         * knuckles (it lies along it: grown from the side's first face
         * alone, its root's ring and the side's next face cross, and the
         * fitted root folds into a spike by the thumb), the side's far edge
         * the web to the index finger's root. Corners: P0 back, P0 palm,
         * P1 palm, P2 palm, P2 back, P1 back. */
        uint32_t base[6] = { P[0][9], P[0][0], P[1][0], P[2][0], P[2][9], P[1][9] };
        uint8_t tp = (uint8_t)(G_THUMB_L + go);
        /* the rings along it to a round tip: the knuckle, between it and
         * the joint, the joint and near the end (a short square end would
         * read as a wedge); each ring's corners on its diagonals between
         * the back of the hand and the palm and between the web (towards
         * the index finger) and the outside of the thumb */
        KlyVec3 c[6], axis[6];
        c[1] = t2;
        c[2] = kly_v3_lerp(t2, t3, 0.55f);
        c[3] = t3;
        c[4] = kly_v3_lerp(t3, tip, 0.62f);
        c[5] = kly_v3_lerp(t3, tip, 0.92f);
        axis[1] = kly_v3_norm(kly_v3_sub(t3, t1));
        axis[2] = kly_v3_norm(kly_v3_sub(t3, t2));
        axis[3] = kly_v3_norm(kly_v3_sub(tip, t2));
        axis[4] = axis[5] = kly_v3_norm(kly_v3_sub(tip, t3));
        uint32_t R[6][MAXR];
        float web_sign = 0;
        KlyVec3 dir1[6];
        for (int k = 1; k < 6; ++k) {
            KlyVec3 dors = perp_dir(hdo, axis[k]), web = kly_v3_norm(kly_v3_cross(axis[k], dors));
            if (k == 1) web_sign = kly_v3_dot(web, kly_v3_sub(b->joint[J_INDEX1_L + o], t2)) >= 0 ? 1.0f : -1.0f;
            web = kly_v3_scale(web, web_sign);
            /* (corners: outside back, outside palm, web palm, web back) */
            const float sw[4] = { -1, -1, 1, 1 }, sd[4] = { 1, -1, -1, 1 };
            for (int i = 0; i < 4; ++i) {
                KlyVec3 dir = kly_v3_norm(kly_v3_add(kly_v3_scale(web, sw[i]), kly_v3_scale(dors, sd[i])));
                R[k][i] = vtx(cg, surf(cg, c[k], dir, GB(tp), 0.05f), false);
            }
            if (k == 1) {
                /* the base's corners' places round the knuckle: the
                 * middle ones straight to the palm and the back */
                const float bw[6] = { -1, -1, 0, 1, 1, 0 }, bd[6] = { 1, -1, -1, -1, 1, 1 };
                for (int i = 0; i < 6; ++i) dir1[i] = kly_v3_norm(kly_v3_add(kly_v3_scale(web, bw[i]), kly_v3_scale(dors, bd[i])));
            }
        }
        /* The root's ring halfway from each base corner to its place round
         * the knuckle, on the hand and thumb together (the nearest point of
         * their surface; the thumb's cones start inside the palm). */
        uint32_t Q[6];
        for (int i = 0; i < 6; ++i) {
            KlyVec3 x = kly_v3_lerp(vp(cg, base[i]), surf(cg, t2, dir1[i], GB(tp), 0.05f), 0.5f);
            for (int it = 0; it < 24; ++it) {
                float f = body_sdf(b, x, GB(tp) | GB(hp));
                if (fabsf(f) < 1e-5f) break;
                KlyVec3 g = body_sdf_grad(b, x, GB(tp) | GB(hp));
                float gl = kly_v3_len(g);
                if (gl < 1e-9f) break;
                x = kly_v3_sub(x, kly_v3_scale(g, f / gl));
            }
            Q[i] = vtx(cg, x, false);
        }
        band_quads(cg, base, Q, 6, tp, 0, 0);
        /* six round the root to four round the knuckle */
        {
            uint32_t f0[4] = { Q[0], Q[1], R[1][1], R[1][0] }, f1[4] = { Q[1], Q[2], R[1][2], R[1][1] };
            uint32_t f2[5] = { Q[2], Q[3], Q[4], R[1][3], R[1][2] }, f3[5] = { Q[4], Q[5], Q[0], R[1][0], R[1][3] };
            face(cg, f0, 4, tp, 1, 0);
            face(cg, f1, 4, tp, 1, 0);
            face(cg, f2, 5, tp, 1, 0);
            face(cg, f3, 5, tp, 1, 0);
        }
        for (int k = 2; k < 6; ++k) band_quads(cg, R[k - 1], R[k], 4, tp, (uint8_t)k, 0);
        /* the last ring close to the end, so the small cap is the tip's
         * round dome (a cap reaching back along the tip reads as a wedge) */
        cap(cg, R[5], 4, tp, 6, 0);
    }
    /* fingers from the knuckle ring */
    for (int f = 0; f < 4; ++f) {
        int j1 = J_INDEX1_L + o + 3 * f;
        KlyVec3 f1 = b->joint[j1], f2 = b->joint[j1 + 1], f3 = b->joint[j1 + 2], tip = b->tail[j1 + 2];
        uint32_t base[4] = { P[2][f], P[2][f + 1], P[2][8 - f], P[2][9 - f] };
        Tube ft = { .nrings = 4, .mask = GB(G_INDEX_L + go + f), .part = (uint8_t)(G_INDEX_L + go + f), .band0 = 0,
                    .even = 0.8f, .tmax = 0.04f };
        ft.c[0] = f2;
        ft.c[1] = f3;
        ft.c[2] = kly_v3_lerp(f3, tip, 0.55f);
        ft.c[3] = kly_v3_lerp(f3, tip, 0.92f);
        ft.axis[0] = kly_v3_norm(kly_v3_sub(f3, f1));
        ft.axis[1] = kly_v3_norm(kly_v3_sub(tip, f2));
        ft.axis[2] = ft.axis[3] = kly_v3_norm(kly_v3_sub(tip, f3));
        uint32_t R[4][MAXR];
        tube(cg, base, 4, &ft, R);
        /* the last ring close to the end: the cap is the fingertip's round
         * dome, not a wedge */
        cap(cg, R[3], 4, ft.part, 4, 0);
    }
}

static void build_leg(Cage *cg, int side, const uint32_t *base) {
    const CharBody *b = cg->b;
    int o = side ? J_LEG_OFFSET : 0, go = side ? 2 : 0;
    KlyVec3 hip = b->joint[J_UPLEG_L + o], kn = b->joint[J_LEG_L + o], an = b->joint[J_FOOT_L + o];
    KlyVec3 th = kly_v3_norm(kly_v3_sub(kn, hip)), sh = kly_v3_norm(kly_v3_sub(an, kn));
    Tube t = { .nrings = 7, .mask = GB(G_LEG_L + go), .part = (uint8_t)(G_LEG_L + go), .band0 = 0, .even = 0.65f,
               .tmax = 0.25f };
    const float at[7] = { 0.14f, 0.50f, 0.82f, 1.0f, 0.20f, 0.58f, 0.97f };
    for (int k = 0; k < 7; ++k) {
        if (k < 4) {
            t.c[k] = kly_v3_lerp(hip, kn, at[k]);
            t.axis[k] = k == 3 ? kly_v3_norm(kly_v3_add(th, sh)) : th;
        } else {
            t.c[k] = kly_v3_lerp(kn, an, at[k]);
            t.axis[k] = sh;
        }
    }
    uint32_t L[7][MAXR];
    tube(cg, base, 8, &t, L);
    set_loop(cg, side ? CUT_LEG_R_ROOT : CUT_LEG_L_ROOT, L[0], 8, 1);
    set_loop(cg, side ? CUT_LEG_R_MID : CUT_LEG_L_MID, L[3], 8, 4);
    set_loop(cg, side ? CUT_LEG_R_DIST : CUT_LEG_L_DIST, L[6], 8, 7);

    /* foot block under the ankle */
    uint8_t fp = (uint8_t)(G_FOOT_L + go);
    uint32_t mask = GB(fp);
    KlyVec3 hc = kly_v3(an.x, 0.036f, an.z + 0.004f);
    uint32_t H[MAXR];
    int front = 0;
    float best = -2;
    for (int i = 0; i < 8; ++i) {
        KlyVec3 d = perp_dir(kly_v3_sub(vp(cg, L[6][i]), an), kly_v3(0, 1, 0));
        float fz = d.z;
        if (fz > best) {
            best = fz;
            front = i;
        }
        /* the front stays short of the toes; the heel and sides reach the surface */
        H[i] = vtx(cg, surf(cg, hc, d, mask, d.z > 0.3f ? 0.05f : 0.12f), false);
    }
    for (int i = 0; i < 8; ++i) {
        int i1 = (i + 1) % 8;
        if (i == front || i1 == front) continue; /* the two front faces grow the toes */
        uint32_t q[4] = { L[6][i], L[6][i1], H[i1], H[i] };
        face(cg, q, 4, fp, 0, 0);
    }
    cap(cg, H, 8, fp, 0, FL_SOLE);
    int fm = (front + 7) % 8, fq = (front + 1) % 8;
    uint32_t base6[6] = { L[6][fm], L[6][front], L[6][fq], H[fq], H[front], H[fm] };
    KlyVec3 toe = b->joint[J_TOE_L + o], tip = b->land[side ? L_TOETIP_R : L_TOETIP_L];
    Tube ft = { .nrings = 3, .mask = mask, .part = fp, .band0 = 1, .even = 0.0f, .tmax = 0.08f };
    ft.c[0] = kly_v3_lerp(kly_v3(an.x, 0.036f, an.z), toe, 0.50f);
    ft.c[1] = kly_v3_lerp(kly_v3(an.x, 0.028f, an.z), toe, 0.95f);
    ft.c[2] = kly_v3_add(kly_v3_lerp(toe, tip, 0.78f), kly_v3(0, -0.002f, 0));
    for (int k = 0; k < 3; ++k) ft.axis[k] = kly_v3(0, 0, 1);
    uint32_t F[3][MAXR];
    tube(cg, base6, 6, &ft, F);
    cap(cg, F[2], 6, fp, 4, 0);
}

/* ---- face insets ---- */

KlyVec3 char_eye_rim_dir(float phi) {
    const float D = KLY_DEG2RAD;
    float c = cm_cos(phi), s = cm_sin(phi);
    /* the corners: the outer one a little higher than the inner (a gentle
     * upward tilt), the inner reaching a little further round towards the
     * nose */
    float az_c = c >= 0 ? 61.0f * D : 64.0f * D;
    float el_c = (c >= 0 ? 3.0f : -1.5f) * D * c * c;
    float w = 1.0f - c * c; /* 0 at the corners, 1 across the middle */
    float el;
    if (s >= 0) /* the upper lid: heavy, an arc peaking a little to the inside, over the iris's upper part */
        el = el_c + 20.0f * D * cm_pow(w, 0.62f) * (1.0f - 0.12f * c);
    else /* the lower lid: flatter, lowest a little to the outside, at the iris's bottom */
        el = el_c - 40.0f * D * cm_pow(w, 0.80f) * (1.0f + 0.08f * c);
    float az = c * az_c;
    float ce = cm_cos(el);
    return kly_v3(ce * cm_sin(az), cm_sin(el), ce * cm_cos(az));
}

static void build_eye(Cage *cg, int side, const uint32_t *outer) {
    const CharBody *b = cg->b;
    KlyVec3 e = b->joint[side ? J_EYE_R : J_EYE_L];
    float r = b->eye_radius;
    KlyVec3 xo = kly_v3(side ? -1.0f : 1.0f, 0, 0), yu = kly_v3(0, 1, 0), zf = kly_v3(0, 0, 1);
    static const float phi_deg[8] = { 225, 270, 315, 0, 45, 90, 135, 180 };
    uint32_t rim[8], s1[8], s2[8];
    for (int i = 0; i < 8; ++i) {
        float ph = phi_deg[i] * KLY_DEG2RAD;
        float c = cm_cos(ph), s = cm_sin(ph);
        float a1 = 95.0f * KLY_DEG2RAD, a2 = 135.0f * KLY_DEG2RAD;
        KlyVec3 dp = kly_v3_add(kly_v3_scale(xo, c), kly_v3_scale(yu, s));
        KlyVec3 rd = char_eye_rim_dir(ph);
        KlyVec3 d0 = kly_v3_add(kly_v3_add(kly_v3_scale(xo, rd.x), kly_v3_scale(yu, rd.y)), kly_v3_scale(zf, rd.z));
        KlyVec3 d1 = kly_v3_add(kly_v3_scale(dp, cm_sin(a1)), kly_v3_scale(zf, cm_cos(a1)));
        KlyVec3 d2 = kly_v3_add(kly_v3_scale(dp, cm_sin(a2)), kly_v3_scale(zf, cm_cos(a2)));
        rim[i] = vtx(cg, kly_v3_add(e, kly_v3_scale(d0, r * CHAR_LID_RIM)), true);
        s1[i] = vtx(cg, kly_v3_add(e, kly_v3_scale(d1, r * 1.10f)), true);
        s2[i] = vtx(cg, kly_v3_add(e, kly_v3_scale(d2, r * 1.04f)), true);
    }
    for (int i = 0; i < 8; ++i) {
        int i1 = (i + 1) % 8;
        bool upper = phi_deg[i] <= 180 && phi_deg[i1] <= 180 && !(phi_deg[i] == 0 && phi_deg[i1] == 180);
        uint32_t q[4] = { outer[i], outer[i1], rim[i1], rim[i] };
        face(cg, q, 4, G_HEAD, 0, upper ? FL_LID_UPPER : FL_LID_LOWER);
    }
    band_quads(cg, rim, s1, 8, G_HEAD, 0, FL_EYE_SOCKET);
    band_quads(cg, s1, s2, 8, G_HEAD, 0, FL_EYE_SOCKET);
    cap(cg, s2, 8, G_HEAD, 0, FL_EYE_SOCKET);
}

static void build_mouth(Cage *cg, const uint32_t *outer) {
    const CharBody *b = cg->b;
    KlyVec3 m = b->land[L_MOUTH], ml = b->land[L_MOUTH_L];
    float cx = ml.x;
    /* loop order: lower-right, lower-mid, lower-left, left corner, upper-left, upper-mid, upper-right, right corner */
    static const float xs[8] = { -0.55f, 0, 0.55f, 1.0f, 0.55f, 0, -0.55f, -1.0f };
    static const float yv[8] = { -0.0095f, -0.0105f, -0.0095f, 0, 0.0080f, 0.0092f, 0.0080f, 0 };
    static const float yc[8] = { -0.0004f, -0.0004f, -0.0004f, 0, 0.0004f, 0.0004f, 0.0004f, 0 }; /* nearly closed at rest */
    static const float yb[8] = { -0.012f, -0.014f, -0.012f, 0, 0.009f, 0.010f, 0.009f, 0 };
    uint32_t V[8], C[8], B[8];
    uint32_t mask = GB(G_HEAD);
    for (int i = 0; i < 8; ++i) {
        float x = xs[i] * cx, y = (i == 3 || i == 7) ? ml.y : m.y + yv[i];
        KlyVec3 p = surf(cg, kly_v3(x, y, m.z - 0.05f), kly_v3(0, 0, 1), mask, 0.1f);
        V[i] = vtx(cg, p, false);
        float zc = (i == 3 || i == 7) ? ml.z - 0.002f : m.z - 0.003f;
        C[i] = vtx(cg, kly_v3(xs[i] * cx * ((i == 3 || i == 7) ? 0.94f : 0.9f), (i == 3 || i == 7) ? ml.y : m.y + yc[i], zc), true);
        B[i] = vtx(cg, kly_v3(xs[i] * cx * 0.85f, m.y + yb[i], m.z - 0.022f), true);
    }
    for (int i = 0; i < 8; ++i) {
        int i1 = (i + 1) % 8;
        bool upper = (i >= 3 && i <= 6);
        uint16_t lf = upper ? FL_LIP_UPPER : FL_LIP_LOWER;
        uint32_t q0[4] = { outer[i], outer[i1], V[i1], V[i] };
        face(cg, q0, 4, G_HEAD, 0, lf);
        uint32_t q1[4] = { V[i], V[i1], C[i1], C[i] };
        face(cg, q1, 4, G_HEAD, 0, lf);
        uint32_t q2[4] = { C[i], C[i1], B[i1], B[i] };
        face(cg, q2, 4, G_HEAD, 0, (uint16_t)(FL_MOUTH_IN | lf));
    }
    cap(cg, B, 8, G_HEAD, 0, FL_MOUTH_IN);
}

/* ---- orientation ---- */

static void orient(PolyMesh *m) {
    uint32_t nf = poly_face_count(m);
    KlyMap emap = { 0 }; /* directed edge (a,b) -> face */
    for (uint32_t f = 0; f < nf; ++f)
        for (uint32_t i = m->fstart.data[f]; i < m->fstart.data[f + 1]; ++i) {
            uint32_t a = m->fidx.data[i], b = m->fidx.data[i + 1 < m->fstart.data[f + 1] ? i + 1 : m->fstart.data[f]];
            uint64_t key = a < b ? ((uint64_t)a << 32 | b) : ((uint64_t)b << 32 | a);
            uint64_t *slot = kly_map_get_ptr(&emap, key);
            if (slot) *slot = (*slot & 0xffffffffull) | ((uint64_t)(f + 1) << 32);
            else kly_map_set(&emap, key, f);
        }
    /* seed: the face whose centroid is furthest along +x must face +x */
    uint32_t seed = 0;
    float best = -1e9f;
    for (uint32_t f = 0; f < nf; ++f) {
        KlyVec3 c = kly_v3(0, 0, 0);
        uint32_t s = m->fstart.data[f], e = m->fstart.data[f + 1];
        for (uint32_t i = s; i < e; ++i) c = kly_v3_add(c, m->pos.data[m->fidx.data[i]]);
        c = kly_v3_scale(c, 1.0f / (float)(e - s));
        if (c.x > best) {
            best = c.x;
            seed = f;
        }
    }
    uint8_t *done = kly_calloc(nf, 1);
    uint32_t *queue = kly_alloc(sizeof(uint32_t) * nf);
    {
        uint32_t s = m->fstart.data[seed], e = m->fstart.data[seed + 1];
        KlyVec3 n = kly_v3(0, 0, 0);
        for (uint32_t i = s; i < e; ++i) {
            KlyVec3 p = m->pos.data[m->fidx.data[i]], q = m->pos.data[m->fidx.data[i + 1 < e ? i + 1 : s]];
            n = kly_v3_add(n, kly_v3_cross(p, q));
        }
        if (n.x < 0) /* reverse */
            for (uint32_t i = s, j = e - 1; i < j; ++i, --j) {
                uint32_t t = m->fidx.data[i];
                m->fidx.data[i] = m->fidx.data[j];
                m->fidx.data[j] = t;
            }
    }
    uint32_t qh = 0, qt = 0;
    queue[qt++] = seed;
    done[seed] = 1;
    while (qh < qt) {
        uint32_t f = queue[qh++];
        uint32_t s = m->fstart.data[f], e = m->fstart.data[f + 1];
        for (uint32_t i = s; i < e; ++i) {
            uint32_t a = m->fidx.data[i], b = m->fidx.data[i + 1 < e ? i + 1 : s];
            uint64_t key = a < b ? ((uint64_t)a << 32 | b) : ((uint64_t)b << 32 | a);
            uint64_t v = 0;
            kly_map_get(&emap, key, &v);
            uint32_t f0 = (uint32_t)v, f1 = (uint32_t)(v >> 32);
            uint32_t g = (f0 == f) ? (f1 ? f1 - 1 : UINT32_MAX) : f0;
            if (g == UINT32_MAX || done[g]) continue;
            /* g must traverse the edge as b -> a */
            uint32_t gs = m->fstart.data[g], ge = m->fstart.data[g + 1];
            bool same = false;
            for (uint32_t k = gs; k < ge; ++k)
                if (m->fidx.data[k] == a && m->fidx.data[k + 1 < ge ? k + 1 : gs] == b) same = true;
            if (same)
                for (uint32_t x = gs, y = ge - 1; x < y; ++x, --y) {
                    uint32_t t = m->fidx.data[x];
                    m->fidx.data[x] = m->fidx.data[y];
                    m->fidx.data[y] = t;
                }
            done[g] = 1;
            queue[qt++] = g;
        }
    }
    kly_free(queue);
    kly_free(done);
    kly_map_free(&emap);
}

/* ---- the whole cage ---- */

void cage_build(const CharBody *b, CageOut *out) {
    memset(out, 0, sizeof *out);
    poly_init(&out->mesh);
    Cage cg = { &out->mesh, b, out };
    Cage *c = &cg;

    /* torso rings: 12 directions, 0 = front (+z), 3 = left (+x) */
    enum { TN = 12, TR = 7 };
    KlyVec3 td[TN];
    for (int i = 0; i < TN; ++i) {
        float a = (float)i * (2.0f * KLY_PI / TN);
        td[i] = kly_v3(cm_sin(a), 0, cm_cos(a));
    }
    float upleg_y = b->joint[J_UPLEG_L].y, arm_y = b->joint[J_ARM_L].y;
    float ty[TR] = { upleg_y - 0.03f, b->joint[J_HIPS].y, b->joint[J_SPINE].y, b->joint[J_SPINE1].y,
                     b->joint[J_SPINE2].y, arm_y - 0.065f, arm_y + 0.035f };
    uint32_t R[TR][MAXR];
    for (int k = 0; k < TR; ++k) {
        KlyVec3 ctr = kly_v3(0, ty[k], -0.012f);
        for (int i = 0; i < TN; ++i) R[k][i] = vtx(c, surf(c, ctr, td[i], GB(G_TORSO), 0.35f), false);
    }
    for (int k = 0; k + 1 < TR; ++k)
        for (int i = 0; i < TN; ++i) {
            /* arm sockets: two side faces between the armpit and shoulder rings */
            if (k == 5 && ((i >= 2 && i <= 3) || (i >= 8 && i <= 9))) continue;
            uint32_t q[4] = { R[k][i], R[k][(i + 1) % TN], R[k + 1][(i + 1) % TN], R[k + 1][i] };
            face(c, q, 4, G_TORSO, (uint8_t)(k + 1), 0);
        }
    /* legs from the bottom: two polygons split by the crotch */
    KlyVec3 crotch;
    if (!body_ray(b, kly_v3(0, b->joint[J_HIPS].y - 0.04f, -0.012f), kly_v3(0, -1, 0), GB(G_TORSO), 0.3f, &crotch))
        crotch = kly_v3(0, upleg_y - 0.07f, -0.012f);
    uint32_t cv = vtx(c, crotch, false);
    uint32_t legL[8] = { R[0][0], R[0][1], R[0][2], R[0][3], R[0][4], R[0][5], R[0][6], cv };
    uint32_t legR[8] = { R[0][0], R[0][11], R[0][10], R[0][9], R[0][8], R[0][7], R[0][6], cv };
    build_leg(c, 0, legL);
    build_leg(c, 1, legR);
    uint32_t sockL[6] = { R[5][2], R[5][3], R[5][4], R[6][4], R[6][3], R[6][2] };
    uint32_t sockR[6] = { R[5][10], R[5][9], R[5][8], R[6][8], R[6][9], R[6][10] };
    build_arm(c, 0, sockL);
    build_arm(c, 1, sockR);

    /* neck */
    KlyVec3 nj = b->joint[J_NECK], hj = b->joint[J_HEAD];
    Tube nt = { .nrings = 2, .mask = GB(G_NECK), .part = G_NECK, .band0 = 0, .even = 0.5f, .tmax = 0.15f };
    nt.c[0] = kly_v3_lerp(nj, hj, 0.15f);
    nt.c[1] = kly_v3_lerp(nj, hj, 0.85f);
    nt.axis[0] = nt.axis[1] = kly_v3_norm(kly_v3_sub(hj, nj));
    uint32_t N[2][MAXR];
    tube(c, R[TR - 1], TN, &nt, N);

    /* head rings: 16 directions */
    enum { HN = 16, HR = 10 };
    KlyVec3 hc = b->land[L_HEAD_CENTER];
    float yc = b->land[L_CHIN].y, ym = b->land[L_MOUTH].y, yn = b->land[L_NOSE_TIP].y - 0.010f, ye = b->joint[J_EYE_L].y;
    float ytop = b->land[L_HEAD_TOP].y;
    float hy[HR] = { yc + 0.008f, ym - 0.013f, ym, ym + 0.011f, yn, ye - 0.017f, ye, ye + 0.017f, ye + 0.034f,
                     ytop - 0.042f };
    uint32_t H[HR][MAXR];
    for (int k = 0; k < HR; ++k) {
        KlyVec3 ctr = kly_v3(0, hy[k], hc.z - 0.01f);
        uint32_t mask = GB(G_HEAD) | (k <= 1 ? GB(G_NECK) : 0);
        for (int j = 0; j < HN; ++j) {
            bool skip = (k == 2 && j == 0) || (k == 6 && (j == 1 || j == 15));
            if (skip) {
                H[k][j] = UINT32_MAX;
                continue;
            }
            float a = (float)j * (2.0f * KLY_PI / HN);
            H[k][j] = vtx(c, surf(c, ctr, kly_v3(cm_sin(a), 0, cm_cos(a)), mask, 0.2f), false);
        }
    }
    bridge(c, N[1], TN, H[0], HN, G_HEAD, 0, 0);
    for (int k = 0; k + 1 < HR; ++k)
        for (int j = 0; j < HN; ++j) {
            bool mouth = (k == 1 || k == 2) && (j == 15 || j == 0);
            bool eyeL = (k == 5 || k == 6) && (j == 0 || j == 1);
            bool eyeR = (k == 5 || k == 6) && (j == 14 || j == 15);
            if (mouth || eyeL || eyeR) continue;
            uint32_t q[4] = { H[k][j], H[k][(j + 1) % HN], H[k + 1][(j + 1) % HN], H[k + 1][j] };
            face(c, q, 4, G_HEAD, (uint8_t)(k + 1), 0);
        }
    uint32_t mo[8] = { H[1][15], H[1][0], H[1][1], H[2][1], H[3][1], H[3][0], H[3][15], H[2][15] };
    build_mouth(c, mo);
    uint32_t eL[8] = { H[5][0], H[5][1], H[5][2], H[6][2], H[7][2], H[7][1], H[7][0], H[6][0] };
    uint32_t eR[8] = { H[5][0], H[5][15], H[5][14], H[6][14], H[7][14], H[7][15], H[7][0], H[6][0] };
    build_eye(c, 0, eL);
    build_eye(c, 1, eR);
    /* crown: 16 -> 8 -> cap */
    uint32_t top[8];
    for (int j = 0; j < 8; ++j) {
        float a = (float)j * (2.0f * KLY_PI / 8);
        top[j] = vtx(c, surf(c, kly_v3(0, ytop - 0.013f, hc.z - 0.012f), kly_v3(cm_sin(a), 0, cm_cos(a)), GB(G_HEAD), 0.2f),
                     false);
    }
    bridge(c, top, 8, H[HR - 1], HN, G_HEAD, HR, 0);
    cap(c, top, 8, G_HEAD, HR + 1, 0);

    /* right-side flag */
    PolyMesh *m = &out->mesh;
    for (uint32_t f = 0; f < poly_face_count(m); ++f) {
        KlyVec3 ctr = kly_v3(0, 0, 0);
        uint32_t s = m->fstart.data[f], e = m->fstart.data[f + 1];
        for (uint32_t i = s; i < e; ++i) ctr = kly_v3_add(ctr, m->pos.data[m->fidx.data[i]]);
        if (ctr.x < 0) m->ftag.data[f].flags |= FL_SIDE_R;
    }
    orient(m);
}

void cage_free(CageOut *c) {
    poly_free(&c->mesh);
    for (int i = 0; i < CUT_COUNT; ++i) kly_vec_free(&c->loops[i]);
}
