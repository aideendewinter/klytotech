/* Procedural nature meshes (see kly/procgen.h): grass clumps, flowers,
 * bushes, rocks, reeds and tree species (broadleaves: oak, birch, a small round
 * tree, a dead tree; conifers: pine, spruce), each at a few levels of
 * detail. The look comes from soft shapes rather than geometric detail:
 * normals are bent outwards from a clump's or crown's centre (a
 * hemisphere for grass, the crown model for trees), so a clump of cards
 * shades like one rounded mass and no card reads as a plane; cut-out
 * cards break the silhouettes of solid canopy masses. */
#include "procgen_internal.h"

typedef KlyProcMesh Mesh;

static uint8_t u8(float x) { return (uint8_t)(pg_clamp01(x) * 255.0f + 0.5f); }

static uint32_t vtx(Mesh *m, KlyVec3 p, KlyVec3 n, KlyVec2 uv, uint32_t slot, float bend, float ao, uint32_t flags) {
    KlyProcVertex v = { p, kly_v3_norm(n), uv, (uint8_t)slot, u8(bend), u8(ao), (uint8_t)flags };
    kly_vec_push(&m->verts, v);
    return m->verts.len - 1;
}

static void tri(Mesh *m, uint32_t a, uint32_t b, uint32_t c) {
    kly_vec_push(&m->indices, a);
    kly_vec_push(&m->indices, b);
    kly_vec_push(&m->indices, c);
}

/* A quad a b c d (counter-clockwise from the front) drawn from both sides:
 * the back triangles share the vertices (normals are bent, never flipped). */
static void quad2(Mesh *m, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    tri(m, a, b, c), tri(m, a, c, d);
    tri(m, a, c, b), tri(m, a, d, c);
}

static KlyVec3 v3(float x, float y, float z) { return kly_v3(x, y, z); }
static KlyVec3 add(KlyVec3 a, KlyVec3 b) { return kly_v3_add(a, b); }
static KlyVec3 sub(KlyVec3 a, KlyVec3 b) { return kly_v3_sub(a, b); }
static KlyVec3 mul(KlyVec3 a, float s) { return kly_v3_scale(a, s); }
static KlyVec3 norm(KlyVec3 a) { return kly_v3_norm(a); }

/* An orthonormal pair perpendicular to d. */
static void basis(KlyVec3 d, KlyVec3 *t, KlyVec3 *b) {
    KlyVec3 ref = fabsf(d.y) < 0.9f ? v3(0, 1, 0) : v3(1, 0, 0);
    *t = norm(kly_v3_cross(ref, d));
    *b = kly_v3_cross(d, *t);
}

/* A random direction (uniform on the sphere) from a hash state. */
static KlyVec3 rand_dir(uint32_t *st) {
    float z = pg_rand(st, -1.0f, 1.0f), a = pg_rand(st, 0.0f, 2.0f * KLY_PI);
    float r = sqrtf(1.0f - z * z);
    return v3(r * cosf(a), z, r * sinf(a));
}

/* Scales a mesh so its highest point is at y = 1. */
static void unit_height(Mesh *m) {
    float top = 1e-6f;
    kly_vec_foreach(KlyProcVertex, v, &m->verts) top = v->pos.y > top ? v->pos.y : top;
    kly_vec_foreach(KlyProcVertex, v, &m->verts) v->pos = mul(v->pos, 1.0f / top);
}

/* ---- grass and flowers ---- */

/* A hemisphere normal over a clump: up, tilted out with the position. */
static KlyVec3 clump_normal(KlyVec3 p, float tilt) {
    KlyVec3 out = norm(sub(p, v3(0, -0.7f, 0)));
    return norm(kly_v3_lerp(v3(0, 1, 0), out, tilt));
}

typedef struct Blade {
    KlyVec3 base;
    float azimuth, lean, curl, height, width, twist;
} Blade;

/* A curved strip: `segs` segments from base to tip, u across, v up. */
static void blade_strip(Mesh *m, const Blade *b, uint32_t segs, uint32_t slot, float ao_root) {
    KlyVec3 horiz = v3(cosf(b->azimuth), 0, sinf(b->azimuth));
    KlyVec3 side0 = v3(-horiz.z, 0, horiz.x);
    float len = b->height / cosf(KLY_MIN(b->lean + b->curl * 0.5f, 1.3f));
    KlyVec3 p = b->base;
    uint32_t prev[2] = { 0, 0 };
    for (uint32_t i = 0; i <= segs; ++i) {
        float s = (float)i / (float)segs;
        float ang = b->lean + b->curl * s;
        KlyVec3 dir = add(mul(horiz, sinf(ang)), v3(0, cosf(ang), 0));
        float tw = b->twist * s;
        KlyVec3 side = add(mul(side0, cosf(tw)), mul(norm(kly_v3_cross(dir, side0)), sinf(tw)));
        float w = b->width * (1.0f - 0.35f * s) * 0.5f;
        KlyVec3 l = sub(p, mul(side, w)), r = add(p, mul(side, w));
        float bend = powf(s, 1.5f), ao = pg_lerp(ao_root, 1.0f, powf(s, 0.7f));
        uint32_t il = vtx(m, l, clump_normal(l, 0.55f), kly_v2(0, s), slot, bend, ao, KLY_PROC_VERTEX_CARD);
        uint32_t ir = vtx(m, r, clump_normal(r, 0.55f), kly_v2(1, s), slot, bend, ao, KLY_PROC_VERTEX_CARD);
        if (i) quad2(m, prev[0], prev[1], ir, il);
        prev[0] = il, prev[1] = ir;
        if (i < segs) p = add(p, mul(norm(add(mul(horiz, sinf(ang + b->curl / (float)segs * 0.5f)),
                                                 v3(0, cosf(ang + b->curl / (float)segs * 0.5f), 0))),
                                     len / (float)segs));
    }
}

static Blade random_blade(uint32_t *st, float az, float r_max, float h_lo, float h_hi, float w_lo, float w_hi, float lean_hi) {
    Blade b;
    float r = pg_rand(st, 0.0f, r_max), a = pg_rand(st, 0.0f, 2.0f * KLY_PI);
    b.base = v3(cosf(a) * r, 0, sinf(a) * r);
    b.azimuth = az;
    b.lean = pg_rand(st, 0.1f, lean_hi);
    b.curl = pg_rand(st, 0.2f, 0.6f);
    b.height = pg_rand(st, h_lo, h_hi);
    b.width = pg_rand(st, w_lo, w_hi);
    b.twist = pg_rand(st, -0.7f, 0.7f);
    return b;
}

static void grass(Mesh *m, uint32_t seed, uint32_t lod) {
    uint32_t st = seed * 0x9e3779b9u + 1u;
    uint32_t n = 5u + seed % 5u;
    float spin = pg_rand(&st, 0.0f, 2.0f * KLY_PI);
    for (uint32_t i = 0; i < n; ++i) {
        float az = spin + (float)i / (float)n * 2.0f * KLY_PI + pg_rand(&st, -0.35f, 0.35f);
        Blade b = random_blade(&st, az, 0.12f, 0.55f, 1.0f, 0.12f, 0.17f, 0.55f);
        if (i == 0) b.height = 1.0f, b.lean = 0.15f; /* the clump's height */
        if (lod && (i & 1u)) continue; /* every other blade */
        if (lod) b.width *= 1.35f; /* fewer, wider blades keep the clump's mass */
        blade_strip(m, &b, lod ? 2u : 4u, KLY_PROC_SLOT_BLADE, 0.45f);
    }
    unit_height(m);
}

/* A flat card centred on c with normal-ish axis `up` and half size h;
 * uv over [u0, u1]^2. */
static void head_card(Mesh *m, KlyVec3 c, KlyVec3 up, float h, float u0, float u1, uint32_t slot, KlyVec3 n, float spin) {
    KlyVec3 t, b;
    basis(up, &t, &b);
    KlyVec3 tx = add(mul(t, cosf(spin)), mul(b, sinf(spin))), bx = kly_v3_cross(up, tx);
    uint32_t i[4];
    static const float cx[4] = { -1, 1, 1, -1 }, cy[4] = { -1, -1, 1, 1 };
    for (int k = 0; k < 4; ++k) {
        KlyVec3 p = add(c, add(mul(tx, cx[k] * h), mul(bx, cy[k] * h)));
        i[k] = vtx(m, p, n, kly_v2(cx[k] > 0 ? u1 : u0, cy[k] > 0 ? u1 : u0), slot, 1.0f, 1.0f, KLY_PROC_VERTEX_CARD);
    }
    quad2(m, i[0], i[1], i[2], i[3]);
}

static void flower(Mesh *m, uint32_t seed, uint32_t lod) {
    uint32_t st = seed * 0x85ebca6bu + 7u;
    float spin = pg_rand(&st, 0.0f, 2.0f * KLY_PI);
    /* leaves round the foot */
    uint32_t leaves = lod ? 0u : 3u + seed % 2u;
    for (uint32_t i = 0; i < leaves; ++i) {
        Blade b = random_blade(&st, spin + (float)i * 2.0f * KLY_PI / (float)leaves, 0.06f, 0.3f, 0.5f, 0.09f, 0.13f, 0.75f);
        blade_strip(m, &b, 3, KLY_PROC_SLOT_STEM, 0.5f);
    }
    /* stems with heads */
    uint32_t stems = 2u + seed % 2u;
    for (uint32_t i = 0; i < stems; ++i) {
        Blade b = random_blade(&st, spin + 1.3f + (float)i * 2.0f * KLY_PI / (float)stems, 0.08f, 0.72f, 0.95f, 0.035f,
                               0.045f, 0.32f);
        b.curl = pg_rand(&st, 0.05f, 0.3f);
        b.twist = 0;
        if (i == 0) b.height = 0.95f, b.lean = 0.12f;
        uint32_t first = m->verts.len;
        blade_strip(m, &b, lod ? 2u : 3u, KLY_PROC_SLOT_STEM, 0.5f);
        /* the tip: the middle of the strip's last row */
        uint32_t last = m->verts.len;
        KLY_ASSERT(last - first >= 4);
        (void)first; /* only the assertion reads it (compiled out in ReleaseFast) */
        KlyVec3 tip = kly_v3_scale(add(m->verts.data[last - 1].pos, m->verts.data[last - 2].pos), 0.5f);
        KlyVec3 below = kly_v3_scale(add(m->verts.data[last - 4].pos, m->verts.data[last - 3].pos), 0.5f);
        KlyVec3 dir = norm(sub(tip, below));
        /* heads nod outwards, so they show from the side as well as from above */
        float nod = pg_rand(&st, 0.0f, 6.2831f);
        KlyVec3 up = norm(add(add(v3(0, 1.0f, 0), mul(dir, 0.6f)), v3(cosf(nod) * 0.55f, 0, sinf(nod) * 0.55f)));
        float size = pg_rand(&st, 0.17f, 0.21f), turn = pg_rand(&st, 0.0f, 6.28f);
        KlyVec3 n = norm(add(up, v3(0, 0.6f, 0)));
        head_card(m, add(tip, mul(up, 0.01f)), up, size, 0.0f, 1.0f, KLY_PROC_SLOT_PETAL, n, turn);
        head_card(m, add(tip, mul(up, 0.022f)), up, size * 0.36f, 0.32f, 0.68f, KLY_PROC_SLOT_FLOWER_CENTRE, n, turn);
    }
    unit_height(m);
}

/* ---- solid shapes ---- */

/* Icosphere: 12 vertices, 20 faces, each face split into four `level`
 * times (edge midpoints shared). Unit radius. */
typedef KlyVec(KlyVec3) PointVec;
typedef KlyVec(uint32_t) IndexVec;

static uint32_t midpoint(PointVec *pts, KlyMap *cache, uint32_t a, uint32_t b) {
    uint64_t key = a < b ? ((uint64_t)a << 32) | b : ((uint64_t)b << 32) | a;
    uint64_t v;
    if (kly_map_get(cache, key, &v)) return (uint32_t)v;
    KlyVec3 p = norm(kly_v3_scale(add(pts->data[a], pts->data[b]), 0.5f));
    kly_vec_push(pts, p);
    kly_map_set(cache, key, pts->len - 1);
    return pts->len - 1;
}

static void icosphere(uint32_t level, PointVec *pts, IndexVec *idx) {
    const float t = 1.6180340f;
    static const int f[20][3] = { { 0, 11, 5 }, { 0, 5, 1 }, { 0, 1, 7 }, { 0, 7, 10 }, { 0, 10, 11 }, { 1, 5, 9 }, { 5, 11, 4 },
                                  { 11, 10, 2 }, { 10, 7, 6 }, { 7, 1, 8 }, { 3, 9, 4 }, { 3, 4, 2 }, { 3, 2, 6 }, { 3, 6, 8 },
                                  { 3, 8, 9 }, { 4, 9, 5 }, { 2, 4, 11 }, { 6, 2, 10 }, { 8, 6, 7 }, { 9, 8, 1 } };
    KlyVec3 base[12] = { { -1, t, 0 }, { 1, t, 0 }, { -1, -t, 0 }, { 1, -t, 0 }, { 0, -1, t }, { 0, 1, t },
                         { 0, -1, -t }, { 0, 1, -t }, { t, 0, -1 }, { t, 0, 1 }, { -t, 0, -1 }, { -t, 0, 1 } };
    for (int i = 0; i < 12; ++i) kly_vec_push(pts, norm(base[i]));
    for (int i = 0; i < 20; ++i)
        for (int k = 0; k < 3; ++k) kly_vec_push(idx, (uint32_t)f[i][k]);
    for (uint32_t l = 0; l < level; ++l) {
        KlyMap cache = { 0 };
        IndexVec next = { 0 };
        for (uint32_t i = 0; i < idx->len; i += 3) {
            uint32_t a = idx->data[i], b = idx->data[i + 1], c = idx->data[i + 2];
            uint32_t ab = midpoint(pts, &cache, a, b), bc = midpoint(pts, &cache, b, c), ca = midpoint(pts, &cache, c, a);
            uint32_t q[12] = { a, ab, ca, b, bc, ab, c, ca, bc, ab, bc, ca };
            for (int k = 0; k < 12; ++k) kly_vec_push(&next, q[k]);
        }
        kly_map_free(&cache);
        kly_vec_free(idx);
        *idx = next;
    }
    /* counter-clockwise seen from outside */
    for (uint32_t i = 0; i < idx->len; i += 3) {
        KlyVec3 a = pts->data[idx->data[i]], b = pts->data[idx->data[i + 1]], c = pts->data[idx->data[i + 2]];
        if (kly_v3_dot(kly_v3_cross(sub(b, a), sub(c, a)), add(add(a, b), c)) < 0) {
            uint32_t t2 = idx->data[i + 1];
            idx->data[i + 1] = idx->data[i + 2];
            idx->data[i + 2] = t2;
        }
    }
}

typedef struct Puff {
    KlyVec3 c;
    float r;
} Puff;

/* Appends a canopy blob: an ellipsoid whose normals lean towards the
 * direction from the whole crown's centre (one rounded mass). */
static void blob(Mesh *m, Puff p, float squash, uint32_t level, KlyVec3 crown, float crown_r, uint32_t slot, float bend,
                 float ground_ao) {
    PointVec pts = { 0 };
    IndexVec idx = { 0 };
    icosphere(level, &pts, &idx);
    uint32_t base = m->verts.len;
    for (uint32_t i = 0; i < pts.len; ++i) {
        KlyVec3 d = pts.data[i];
        KlyVec3 pos = add(p.c, v3(d.x * p.r, d.y * p.r * squash, d.z * p.r));
        KlyVec3 out = sub(pos, crown);
        float dist = kly_v3_len(out);
        KlyVec3 n = norm(add(mul(d, 0.45f), mul(dist > 1e-5f ? mul(out, 1.0f / dist) : d, 0.55f)));
        float nd = kly_v3_dot(n, d);
        if (nd < 0.25f) n = norm(add(n, mul(d, (0.25f - nd) * 2.0f))); /* never facing into the blob */
        float ao = 0.42f + 0.58f * pg_clamp01(0.5f + 0.5f * (dist / crown_r) * (0.55f + 0.45f * n.y));
        ao *= pg_lerp(ground_ao, 1.0f, pg_smooth(0.0f, 0.4f, pos.y));
        vtx(m, pos, n, kly_v2(d.x * 0.5f + 0.5f, d.y * 0.5f + 0.5f), slot, bend * pg_smooth(0.0f, 0.5f, pos.y), ao, 0);
    }
    for (uint32_t i = 0; i < idx.len; ++i) kly_vec_push(&m->indices, base + idx.data[i]);
    kly_vec_free(&pts);
    kly_vec_free(&idx);
}

/* Leaf sprays scattered over a blob's surface, mostly on its outer, upper
 * side; normals as the crown's. */
static void blob_cards(Mesh *m, Puff p, uint32_t count, KlyVec3 crown, float crown_r, uint32_t slot, uint32_t *st, float bend) {
    for (uint32_t i = 0; i < count; ++i) {
        KlyVec3 d = rand_dir(st);
        KlyVec3 away = norm(sub(p.c, crown));
        if (kly_v3_len2(sub(p.c, crown)) < 1e-6f) away = v3(0, 1, 0);
        d = norm(add(d, mul(add(away, v3(0, 0.6f, 0)), 0.7f)));
        KlyVec3 c = add(p.c, mul(d, p.r * pg_rand(st, 0.75f, 1.0f)));
        float h = p.r * pg_rand(st, 0.55f, 0.8f);
        KlyVec3 facing = norm(add(d, mul(rand_dir(st), 0.8f)));
        KlyVec3 t, b;
        basis(facing, &t, &b);
        float spin = pg_rand(st, 0.0f, 6.2831f);
        KlyVec3 tx = add(mul(t, cosf(spin)), mul(b, sinf(spin))), bx = kly_v3_cross(facing, tx);
        uint32_t ix[4];
        static const float cx[4] = { -1, 1, 1, -1 }, cy[4] = { -1, -1, 1, 1 };
        for (int k = 0; k < 4; ++k) {
            KlyVec3 pos = add(c, add(mul(tx, cx[k] * h), mul(bx, cy[k] * h)));
            KlyVec3 out = sub(pos, crown);
            float dist = kly_v3_len(out);
            KlyVec3 n = norm(add(mul(d, 0.4f), mul(dist > 1e-5f ? mul(out, 1.0f / dist) : d, 0.6f)));
            float ao = 0.5f + 0.5f * pg_clamp01(0.45f + 0.55f * (dist / crown_r) * (0.6f + 0.4f * n.y));
            ix[k] = vtx(m, pos, n, kly_v2(cx[k] * 0.5f + 0.5f, cy[k] * 0.5f + 0.5f), slot, bend, ao, KLY_PROC_VERTEX_CARD);
        }
        quad2(m, ix[0], ix[1], ix[2], ix[3]);
    }
}

/* A tapered tube along a polyline with smooth normals; bark uv (u round,
 * v along, about square texels). */
static void tube(Mesh *m, const KlyVec3 *path, const float *radius, uint32_t n, uint32_t sides, float bend0, float bend1,
                 float ao0, float ao1, float flare, uint32_t slot) {
    uint32_t base = m->verts.len;
    float along = 0;
    KlyVec3 t = v3(1, 0, 0), b;
    for (uint32_t i = 0; i < n; ++i) {
        KlyVec3 d = norm(sub(path[i + 1 < n ? i + 1 : i], path[i ? i - 1 : 0]));
        if (i == 0) basis(d, &t, &b);
        /* parallel transport of the frame keeps the seam straight */
        t = norm(sub(t, mul(d, kly_v3_dot(t, d))));
        b = kly_v3_cross(d, t);
        if (i) along += kly_v3_dist(path[i], path[i - 1]);
        float s = (float)i / (float)(n - 1);
        float r = radius[i] * (i == 0 ? 1.0f + flare : 1.0f);
        for (uint32_t k = 0; k <= sides; ++k) {
            float a = (float)k / (float)sides * 2.0f * KLY_PI;
            KlyVec3 rd = add(mul(t, cosf(a)), mul(b, sinf(a)));
            float u = (float)k / (float)sides * 2.0f;
            vtx(m, add(path[i], mul(rd, r)), rd, kly_v2(u, along / (KLY_PI * radius[0] * 1.5f)), slot, pg_lerp(bend0, bend1, s),
                pg_lerp(ao0, ao1, s), 0);
        }
    }
    for (uint32_t i = 0; i + 1 < n; ++i)
        for (uint32_t k = 0; k < sides; ++k) {
            uint32_t a = base + i * (sides + 1) + k, c = a + sides + 1;
            tri(m, a, a + 1, c), tri(m, a + 1, c + 1, c);
        }
}

static KlyVec3 along_path(const KlyVec3 *p, uint32_t n, float t) {
    float x = t * (float)(n - 1);
    uint32_t i = (uint32_t)x;
    if (i >= n - 1) return p[n - 1];
    return kly_v3_lerp(p[i], p[i + 1], x - (float)i);
}

static KlyVec3 norm_or(KlyVec3 a, KlyVec3 fallback) {
    float l = kly_v3_len(a);
    return l > 1e-6f ? mul(a, 1.0f / l) : fallback;
}

/* Unit icospheres by subdivision level, made once per plant. */
typedef struct Ico {
    PointVec pts[3];
    IndexVec idx[3];
} Ico;

static void ico_get(Ico *ico, uint32_t level, PointVec **pts, IndexVec **idx) {
    if (!ico->pts[level].len) icosphere(level, &ico->pts[level], &ico->idx[level]);
    *pts = &ico->pts[level];
    *idx = &ico->idx[level];
}

static void ico_free(Ico *ico) {
    for (int i = 0; i < 3; ++i) kly_vec_free(&ico->pts[i]), kly_vec_free(&ico->idx[i]);
}

/* ---- the soft-mass shading model of tree crowns ----
 * A crown is shaded as one rounded mass made of a few clumps: normals of
 * its leafy geometry (solid clumps and the sprays over them) blend the
 * clump's sphere with the crown's (an ellipsoid round a broadleaf crown, a
 * cone round a conifer), tipped up a little towards the sky, so the cards
 * of a clump light as the clump does and the clumps as the crown does.
 * Occlusion darkens the inside and the underside of the crown. */
typedef struct Crown {
    bool cone;                /* conifer: a cone round the axis */
    KlyVec3 c, r;             /* ellipsoid: centre, radii */
    float base, top, width;   /* cone: its lowest and highest heights, radius at the base */
    KlyVec3 lean;             /* cone: the axis' offset per unit height */
    float lump;               /* masses pushed in and out by noise (share of their radius) */
    uint32_t seed;
} Crown;

static float cone_radius(const Crown *k, float y) {
    float f = pg_clamp01((k->top - y) / (k->top - k->base));
    return k->width * powf(f, 0.9f) + 0.02f;
}

/* Outward direction of the crown's mass at p, and depth (0 inside .. 1 on its surface). */
static KlyVec3 crown_dir(const Crown *k, KlyVec3 p, float *depth) {
    if (k->cone) {
        KlyVec3 axis = mul(k->lean, p.y);
        KlyVec3 rad = v3(p.x - axis.x, 0, p.z - axis.z);
        float rl = kly_v3_len(rad);
        if (depth) *depth = rl / cone_radius(k, p.y);
        KlyVec3 out = rl > 1e-5f ? mul(rad, 1.0f / rl) : v3(0, 0, 0);
        return norm(add(out, v3(0, 0.55f, 0)));
    }
    KlyVec3 d = sub(p, k->c);
    KlyVec3 q = v3(d.x / k->r.x, d.y / k->r.y, d.z / k->r.z);
    if (depth) *depth = kly_v3_len(q);
    return norm_or(v3(q.x / k->r.x, q.y / k->r.y, q.z / k->r.z), v3(0, 1, 0));
}

/* Normal and occlusion of leafy geometry at p in a clump centred at q
 * (`share` of the clump's own sphere). */
static KlyVec3 leaf_shade(const Crown *k, KlyVec3 q, KlyVec3 p, float share, float *ao) {
    float depth;
    KlyVec3 cd = crown_dir(k, p, &depth);
    KlyVec3 n = norm(add(add(mul(norm_or(sub(p, q), cd), share), mul(cd, 1.0f - share)), v3(0, 0.12f, 0)));
    float a = pg_lerp(0.42f, 1.0f, pg_smooth(0.25f, 1.05f, depth));
    a *= 0.82f + 0.18f * (0.5f + 0.5f * n.y);
    float low = k->cone ? pg_smooth(k->base - 0.05f, k->base + 0.25f, p.y) : pg_smooth(k->c.y - k->r.y, k->c.y + 0.2f * k->r.y, p.y);
    *ao = a * pg_lerp(0.7f, 1.0f, low);
    return n;
}

/* An ellipsoid of leafy mass: centre c, axes ax, ay, az (scaled), shaded
 * by the crown model; never facing into itself. */
static void mass(Mesh *m, Ico *ico, uint32_t level, KlyVec3 c, KlyVec3 ax, KlyVec3 ay, KlyVec3 az, const Crown *k, uint32_t slot,
                 float bend_lo, float bend_hi, float ao_scale) {
    PointVec *pts;
    IndexVec *idx;
    ico_get(ico, level, &pts, &idx);
    uint32_t base = m->verts.len;
    for (uint32_t i = 0; i < pts->len; ++i) {
        KlyVec3 d = pts->data[i];
        float bump = k->lump > 0 ? 1.0f + k->lump * (kly_procgen_fbm3(add(mul(d, 1.8f), mul(c, 9.0f)), 2, k->seed) - 0.5f) * 2.0f : 1.0f;
        KlyVec3 pos = add(c, mul(add(add(mul(ax, d.x), mul(ay, d.y)), mul(az, d.z)), bump));
        /* the surface's own normal: the unit sphere's through the axes' inverse
         * transpose (the axes are orthogonal) */
        KlyVec3 sn = norm_or(add(add(mul(ax, d.x / kly_v3_len2(ax)), mul(ay, d.y / kly_v3_len2(ay))), mul(az, d.z / kly_v3_len2(az))), d);
        float ao;
        KlyVec3 n = leaf_shade(k, c, pos, 0.5f, &ao);
        float nd = kly_v3_dot(n, sn);
        if (nd < 0.3f) n = norm(add(n, mul(sn, (0.3f - nd) * 2.0f)));
        float h = k->cone ? pg_clamp01(pos.y) : pg_clamp01((pos.y - (k->c.y - k->r.y)) / (2.0f * k->r.y));
        vtx(m, pos, n, kly_v2(d.x * 0.5f + 0.5f, d.y * 0.5f + 0.5f), slot, pg_lerp(bend_lo, bend_hi, h), ao * ao_scale, KLY_PROC_VERTEX_TRIPLANAR);
    }
    for (uint32_t i = 0; i < idx->len; ++i) kly_vec_push(&m->indices, base + idx->data[i]);
}

/* A spray card from `root` to `tip` (u across along `side`, v root to tip),
 * `segs` segments sagging by `sag` at the tip, half width w0 at the root
 * and w1 at the tip; shaded by the crown model round clump centre q. */
static void spray(Mesh *m, KlyVec3 root, KlyVec3 tip, KlyVec3 side, float w0, float w1, float sag, uint32_t segs, const Crown *k,
                  KlyVec3 q, uint32_t slot, float bend0, float bend1) {
    uint32_t prev[2] = { 0, 0 };
    for (uint32_t i = 0; i <= segs; ++i) {
        float s = (float)i / (float)segs;
        KlyVec3 p = sub(kly_v3_lerp(root, tip, s), v3(0, sag * s * s, 0));
        p.y = KLY_MAX(p.y, 0.012f); /* low sprays rest on the ground */
        float w = pg_lerp(w0, w1, s);
        uint32_t ix[2];
        for (int e = 0; e < 2; ++e) {
            KlyVec3 pos = add(p, mul(side, e ? w : -w));
            float ao;
            KlyVec3 n = leaf_shade(k, q, pos, 0.35f, &ao);
            ix[e] = vtx(m, pos, n, kly_v2((float)e, s), slot, pg_lerp(bend0, bend1, s), ao, KLY_PROC_VERTEX_CARD);
        }
        if (i) quad2(m, prev[0], prev[1], ix[1], ix[0]);
        prev[0] = ix[0], prev[1] = ix[1];
    }
}

/* A square leaf card centred on c facing `facing` (spun by `spin`), half size h. */
static void leaf_card(Mesh *m, KlyVec3 c, KlyVec3 facing, float spin, float h, const Crown *k, KlyVec3 q, float bend) {
    KlyVec3 t, b;
    basis(facing, &t, &b);
    KlyVec3 tx = add(mul(t, cosf(spin)), mul(b, sinf(spin))), bx = kly_v3_cross(facing, tx);
    static const float cx[4] = { -1, 1, 1, -1 }, cy[4] = { -1, -1, 1, 1 };
    uint32_t ix[4];
    for (int i = 0; i < 4; ++i) {
        KlyVec3 pos = add(c, add(mul(tx, cx[i] * h), mul(bx, cy[i] * h)));
        float ao;
        KlyVec3 n = leaf_shade(k, q, pos, 0.35f, &ao);
        ix[i] = vtx(m, pos, n, kly_v2(cx[i] * 0.5f + 0.5f, cy[i] * 0.5f + 0.5f), KLY_PROC_SLOT_LEAF_CARD, bend, ao,
                    KLY_PROC_VERTEX_CARD);
    }
    quad2(m, ix[0], ix[1], ix[2], ix[3]);
}

/* Keeps the shaded normals of solid parts within reach of their surface:
 * a vertex whose crown-model normal turns more than about 75 degrees
 * from its triangles' (area-weighted) normal is bent back towards it, so
 * no solid face is lit as if it faced away (back faces are culled). */
static void settle_normals(Mesh *m) {
    /* nothing below the ground: low clumps and pads rest on it */
    kly_vec_foreach(KlyProcVertex, v, &m->verts) v->pos.y = KLY_MAX(v->pos.y, 0.0f);
    KlyVec(KlyVec3) acc = { 0 };
    kly_vec_resize(&acc, m->verts.len);
    memset(acc.data, 0, sizeof(KlyVec3) * acc.len);
    for (uint32_t i = 0; i < m->indices.len; i += 3) {
        uint32_t a = m->indices.data[i], b = m->indices.data[i + 1], c = m->indices.data[i + 2];
        if (m->verts.data[a].flags & KLY_PROC_VERTEX_CARD) continue;
        KlyVec3 fn = kly_v3_cross(sub(m->verts.data[b].pos, m->verts.data[a].pos), sub(m->verts.data[c].pos, m->verts.data[a].pos));
        acc.data[a] = add(acc.data[a], fn), acc.data[b] = add(acc.data[b], fn), acc.data[c] = add(acc.data[c], fn);
    }
    for (uint32_t i = 0; i < m->verts.len; ++i) {
        KlyProcVertex *v = &m->verts.data[i];
        if ((v->flags & KLY_PROC_VERTEX_CARD) || kly_v3_len2(acc.data[i]) < 1e-14f) continue;
        KlyVec3 g = norm(acc.data[i]);
        for (int k = 0; k < 6 && kly_v3_dot(v->normal, g) < 0.3f; ++k) v->normal = norm(add(v->normal, mul(g, 0.6f)));
    }
    kly_vec_free(&acc);
    /* thin masses: a face can still turn from its corners' normals; bend them to it */
    for (int pass = 0; pass < 4; ++pass)
        for (uint32_t i = 0; i < m->indices.len; i += 3) {
            KlyProcVertex *a = &m->verts.data[m->indices.data[i]], *b = &m->verts.data[m->indices.data[i + 1]],
                          *c = &m->verts.data[m->indices.data[i + 2]];
            if (a->flags & KLY_PROC_VERTEX_CARD) continue;
            KlyVec3 fn = kly_v3_cross(sub(b->pos, a->pos), sub(c->pos, a->pos));
            if (kly_v3_len2(fn) < 1e-14f) continue;
            fn = norm(fn);
            if (kly_v3_dot(fn, add(add(a->normal, b->normal), c->normal)) > 0.15f) continue;
            a->normal = norm(add(a->normal, mul(fn, 0.5f)));
            b->normal = norm(add(b->normal, mul(fn, 0.5f)));
            c->normal = norm(add(c->normal, mul(fn, 0.5f)));
        }
}

/* ---- broadleaf trees ----
 * A trunk with an S-curve and a lean rises into a crown: an ellipsoid
 * (asymmetric, offset with the lean) filled by a core mass and covered by
 * clumps, each a solid mass under leaf sprays; limbs run from the trunk
 * into the clumps. Species differ by these proportions (below); the seed
 * varies them all, and `age` < 1 makes a young tree: thinner, with a
 * smaller, sparser crown higher up. */
typedef struct Broadleaf {
    float trunk_r;            /* trunk radius at the foot (height 1) */
    float curve, lean;        /* trunk S-curve and lean */
    float crown_r, crown_ry;  /* crown's horizontal radius, vertical / horizontal */
    float trunk_end;          /* where the trunk ends, in crown radii above the crown's centre */
    uint32_t clumps;          /* clumps round the crown */
    float clump_r;            /* their radius / the crown's */
    float core;               /* the core mass / the crown (0: none) */
    float cards, card;        /* leaf sprays per clump (a clump of 0.185 radius), half size / clump radius */
    float hang;               /* sprays lower on the clumps, more upright (birch) */
    uint32_t limbs;           /* main limbs */
    float limb_up;            /* how steeply limbs rise */
    uint32_t bark;            /* KlyProcSlot of trunk and limbs */
    bool bare;                /* no leaves: forked limbs and twigs (a dead tree) */
} Broadleaf;

static const Broadleaf OAK = { 0.05f, 0.035f, 0.05f, 0.44f, 0.78f, -0.15f, 9, 0.42f, 0.62f, 1.0f, 0.68f, 0.0f, 4, 0.35f,
                               KLY_PROC_SLOT_BARK, false };
static const Broadleaf BIRCH = { 0.024f, 0.03f, 0.045f, 0.21f, 1.85f, 0.55f, 13, 0.4f, 0.3f, 1.25f, 0.62f, 0.6f, 6, 0.75f,
                                 KLY_PROC_SLOT_PALE_BARK, false };
static const Broadleaf ROUND = { 0.055f, 0.02f, 0.04f, 0.5f, 0.82f, -0.3f, 10, 0.44f, 0.7f, 1.1f, 0.62f, 0.0f, 3, 0.3f,
                                 KLY_PROC_SLOT_BARK, false };
static const Broadleaf DEAD = { 0.045f, 0.05f, 0.07f, 0.4f, 0.85f, 0.1f, 0, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 5, 0.45f,
                                KLY_PROC_SLOT_BARK, true };

/* A limb from `from` towards `to`, rising, with taper; optionally forking
 * (bare trees) into twigs. */
static void limb(Mesh *m, KlyVec3 from, KlyVec3 to, float r0, float rise, uint32_t sides, uint32_t slot, uint32_t *st, uint32_t forks,
                 float bend0) {
    KlyVec3 p[4];
    float r[4];
    KlyVec3 d = sub(to, from);
    for (int k = 0; k < 4; ++k) {
        float s = (float)k / 3.0f;
        p[k] = add(add(from, mul(d, s)), v3(0, rise * sinf(s * KLY_PI) * kly_v3_len(d), 0));
        r[k] = r0 * (1.0f - 0.62f * s);
    }
    float bend1 = KLY_MIN(bend0 + 0.3f, 0.85f);
    tube(m, p, r, 4, sides, bend0, bend1, 0.72f, 0.82f, 0.0f, slot);
    if (!forks) return;
    /* twigs from the outer half, fanning out and up */
    KlyVec3 dn = norm(d), t, b;
    basis(dn, &t, &b);
    uint32_t n = 2u + (*st >> 7) % 2u;
    for (uint32_t i = 0; i < n; ++i) {
        float at = pg_rand(st, 0.45f, 0.85f), len = kly_v3_len(d) * pg_rand(st, 0.35f, 0.6f);
        float a = pg_rand(st, 0.0f, 6.2831f);
        KlyVec3 dir = norm(add(add(dn, mul(add(mul(t, cosf(a)), mul(b, sinf(a))), 0.9f)), v3(0, 0.35f, 0)));
        KlyVec3 o = along_path(p, 4, at);
        limb(m, o, add(o, mul(dir, len)), r0 * (1.0f - 0.62f * at) * 0.7f, rise * 0.5f, sides > 3 ? sides - 1 : 3, slot, st,
             forks - 1, KLY_MIN(bend1, 0.8f));
    }
}

static void broadleaf(Mesh *m, const Broadleaf *sp, uint32_t seed, float age, uint32_t lod, uint32_t salt) {
    uint32_t st = seed * 0xc2b2ae35u + salt;
    Ico ico = { 0 };
    float young = pg_clamp01(1.0f - age); /* 0 mature .. 1 seedling */
    /* proportions of this variant */
    float cr = sp->crown_r * pg_rand(&st, 0.86f, 1.12f) * (1.0f - 0.35f * young);
    float asym = pg_rand(&st, -0.16f, 0.16f);
    Crown k = { .cone = false, .lump = 0.14f, .seed = seed * 7u + salt };
    k.r = v3(cr * (1.0f + asym), cr * sp->crown_ry * pg_rand(&st, 0.9f, 1.1f), cr * (1.0f - asym));
    float lean_a = pg_rand(&st, 0, 6.2831f), lean = sp->lean * pg_rand(&st, 0.3f, 1.4f) * (1.0f - 0.5f * young);
    KlyVec3 lean_dir = v3(cosf(lean_a), 0, sinf(lean_a)), lean_side = v3(-lean_dir.z, 0, lean_dir.x);
    k.c = add(v3(0, 1.0f - k.r.y, 0), mul(lean_dir, lean * 0.9f));
    float trunk_r = sp->trunk_r * pg_rand(&st, 0.85f, 1.15f) * (1.0f - 0.4f * young);
    float curve = sp->curve * pg_rand(&st, -1.0f, 1.0f), phase = pg_rand(&st, 0, 6.2831f);
    /* trunk: from the foot into the crown */
    KlyVec3 top = add(k.c, v3(0, sp->trunk_end * k.r.y, 0));
    KlyVec3 trunk[7];
    for (int i = 0; i < 7; ++i) {
        float s = (float)i / 6.0f;
        trunk[i] = add(v3(0, top.y * s, 0), add(mul(lean_dir, lean * 0.9f * powf(s, 1.6f)), mul(lean_side, curve * sinf(s * 3.6f + phase) * s)));
    }
    uint32_t tpts = lod == 2 ? 4u : 7u;
    KlyVec3 tp[7];
    float trr[7];
    for (uint32_t i = 0; i < tpts; ++i) {
        float s = (float)i / (float)(tpts - 1);
        tp[i] = along_path(trunk, 7, s);
        trr[i] = trunk_r * (1.0f - (sp->bare ? 0.88f : 0.6f) * s) * (sp->bark == KLY_PROC_SLOT_PALE_BARK ? 1.0f - 0.25f * s : 1.0f);
    }
    tube(m, tp, trr, tpts, lod == 0 ? 9u : lod == 1 ? 6u : 5u, 0.0f, 0.3f, 0.5f, 0.75f, 0.35f, sp->bark);
    /* clumps round the crown: a spiral over its upper four fifths */
    int32_t ncl = sp->clumps ? (int32_t)((float)sp->clumps * (1.0f - 0.4f * young) + 0.5f) + (int32_t)(seed % 3u) - 1 : 0;
    uint32_t nc = (uint32_t)KLY_CLAMP(ncl, 0, 20);
    Puff clumps[20];
    float spin = pg_rand(&st, 0, 6.2831f);
    for (uint32_t i = 0; i < nc; ++i) {
        float y = 1.0f - ((float)i + 0.5f) / (float)nc * 1.55f;
        float a = spin + (float)i * 2.39996f + pg_rand(&st, -0.35f, 0.35f);
        float rr = sqrtf(KLY_MAX(1.0f - y * y, 0.0f));
        KlyVec3 d = v3(cosf(a) * rr, y, sinf(a) * rr);
        float rad = sp->clump_r * pg_rand(&st, 0.8f, 1.2f);
        float out = (1.0f - rad * 0.85f) * pg_rand(&st, 0.88f, 1.08f);
        clumps[i].c = add(k.c, v3(d.x * k.r.x * out, d.y * k.r.y * out, d.z * k.r.z * out));
        clumps[i].r = rad * cr;
    }
    /* limbs: from the upper trunk into clumps round the sides */
    uint32_t nl = sp->limbs + (seed >> 3) % 2u;
    if (young > 0.5f && nl > 2) nl -= 1;
    if (lod < 2 || sp->bare) {
        for (uint32_t i = 0; i < nl; ++i) {
            KlyVec3 to;
            if (nc) {
                uint32_t ci = 1u + (i * (nc - 1u)) / nl; /* skip the top clump */
                to = kly_v3_lerp(k.c, clumps[ci].c, 0.85f);
            } else {
                float a = spin + (float)i / (float)nl * 6.2831f + pg_rand(&st, -0.4f, 0.4f);
                float el = pg_rand(&st, -0.1f, 0.8f);
                to = add(k.c, v3(cosf(a) * cosf(el) * k.r.x, sinf(el) * k.r.y, sinf(a) * cosf(el) * k.r.z));
            }
            float at = pg_rand(&st, 0.62f, 0.86f);
            KlyVec3 from = along_path(trunk, 7, at);
            /* lower limbs leave nearer the bottom of the crown */
            if (sp->limb_up < 0.5f) from = along_path(trunk, 7, pg_lerp(0.5f, 0.75f, pg_rand(&st, 0, 1)));
            float r0 = trunk_r * (1.0f - 0.6f * at) * 0.75f;
            limb(m, from, to, r0, sp->limb_up * 0.3f, lod == 0 ? 5u : lod == 1 ? 4u : 3u, sp->bark, &st,
                 sp->bare ? (lod == 0 ? 2u : lod == 1 ? 1u : 0u) : 0u, 0.25f);
        }
    }
    if (!sp->bare) {
        /* the core and the clumps' solid masses */
        uint32_t lv = lod == 2 ? 0u : 1u;
        float bend_lo = 0.45f, bend_hi = 0.75f;
        if (sp->core > 0)
            mass(m, &ico, 1, k.c, v3(k.r.x * sp->core, 0, 0), v3(0, k.r.y * sp->core, 0), v3(0, 0, k.r.z * sp->core), &k,
                 KLY_PROC_SLOT_CANOPY, bend_lo, bend_hi, 0.85f);
        for (uint32_t i = 0; i < nc; ++i) {
            float r = clumps[i].r * (lod == 2 ? 1.08f : 0.84f); /* under the sprays, which make the outline */
            mass(m, &ico, lv, clumps[i].c, v3(r, 0, 0), v3(0, r * 0.86f, 0), v3(0, 0, r), &k, KLY_PROC_SLOT_CANOPY, bend_lo, bend_hi,
                 0.8f);
        }
        /* leaf sprays over the clumps, mostly on their outer, upper side */
        if (lod < 2) {
            uint32_t cst = seed * 31u + 5u + salt;
            for (uint32_t i = 0; i < nc; ++i) {
                Puff p = clumps[i];
                float rel = p.r / 0.185f;
                uint32_t count = (uint32_t)(sp->cards * 20.0f * rel * rel * (lod == 0 ? 1.0f : 0.35f)) + (lod == 0 ? 5u : 2u);
                KlyVec3 away = norm_or(sub(p.c, k.c), v3(0, 1, 0));
                for (uint32_t c = 0; c < count; ++c) {
                    KlyVec3 d = rand_dir(&cst);
                    KlyVec3 bias = add(away, v3(0, 0.3f - 1.0f * sp->hang, 0));
                    d = norm(add(d, mul(bias, 0.75f)));
                    KlyVec3 at = add(p.c, mul(d, p.r * pg_rand(&cst, 0.85f, 1.12f)));
                    float h = p.r * sp->card * pg_rand(&cst, 0.8f, 1.15f) * (lod == 0 ? 1.0f : 1.4f);
                    KlyVec3 facing = norm(add(d, mul(rand_dir(&cst), 0.8f)));
                    if (sp->hang > 0) facing = norm(v3(facing.x, facing.y * (1.0f - sp->hang), facing.z));
                    float spin2 = pg_rand(&cst, 0.0f, 6.2831f);
                    leaf_card(m, at, facing, spin2, h, &k, p.c, 0.9f);
                }
            }
        }
    }
    ico_free(&ico);
    settle_normals(m);
    unit_height(m);
}

/* ---- conifers ----
 * A trunk, tiers of branches round it within a cone, and a soft leader of
 * needle sprays at the top (no bare stick: the trunk ends inside it). A
 * pine's tiers are open whorls of branches, each ending in a pad of
 * needles; a spruce's are dense skirts that overlap into one cone. */
typedef struct Conifer {
    float base;               /* height of the lowest branches */
    float width;              /* the cone's radius there */
    uint32_t tiers;
    float trunk_r;
    float droop;              /* how far sprays sag at their tips */
    float irregular;          /* 0 even tiers .. 1 gaps and ragged lengths */
} Conifer;

static const Conifer PINE = { 0.24f, 0.36f, 6, 0.034f, 0.22f, 0.75f };
static const Conifer SPRUCE = { 0.07f, 0.3f, 11, 0.03f, 0.3f, 0.25f };

/* The leader: a few needle sprays round a slim core converging on a tip
 * that leans a little. */
static void leader(Mesh *m, Ico *ico, const Crown *k, KlyVec3 at, float h, float w, KlyVec3 lean, uint32_t lod, float spin) {
    KlyVec3 tip = add(add(at, v3(0, h, 0)), mul(lean, h));
    KlyVec3 mid = add(at, v3(lean.x * h * 0.25f, h * 0.55f, lean.z * h * 0.25f));
    uint32_t n = lod == 0 ? 4u : lod == 1 ? 3u : 0u;
    /* the core: a slim spindle */
    float cr = w * 0.55f;
    KlyVec3 ax = norm(sub(tip, at));
    KlyVec3 t, b;
    basis(ax, &t, &b);
    mass(m, ico, lod == 2 ? 0u : 1u, add(at, mul(sub(tip, at), 0.38f)), mul(b, cr), mul(ax, kly_v3_dist(tip, at) * 0.45f),
         mul(t, cr), k, KLY_PROC_SLOT_NEEDLE_FILL, 0.85f, 1.0f, 1.0f);
    for (uint32_t i = 0; i < n; ++i) {
        float a = spin + (float)i / (float)n * 6.2831f;
        KlyVec3 out = v3(cosf(a), 0, sinf(a)), side = v3(-out.z, 0, out.x);
        KlyVec3 root = add(at, add(mul(out, w * 0.9f), v3(0, -h * 0.12f, 0)));
        /* two segments: up the side, then in to the tip */
        KlyVec3 p1 = add(mid, mul(out, w * 0.55f));
        spray(m, root, p1, side, w * 0.9f, w * 0.75f, 0.0f, 1, k, at, KLY_PROC_SLOT_NEEDLE_CARD, 0.8f, 0.9f);
        spray(m, p1, tip, side, w * 0.75f, w * 0.12f, -0.0f, lod == 0 ? 2u : 1u, k, at, KLY_PROC_SLOT_NEEDLE_CARD, 0.9f, 1.0f);
    }
}

static void pine_tree(Mesh *m, uint32_t seed, float age, uint32_t lod) {
    const Conifer *sp = &PINE;
    uint32_t st = seed * 0x165667b1u + 5u;
    Ico ico = { 0 };
    float young = pg_clamp01(1.0f - age);
    float lean_a = pg_rand(&st, 0, 6.2831f), lean = pg_rand(&st, 0.0f, 0.03f);
    Crown k = { .cone = true };
    k.lean = v3(cosf(lean_a) * lean, 0, sinf(lean_a) * lean);
    k.base = sp->base * pg_rand(&st, 0.8f, 1.25f) * (1.0f - 0.5f * young);
    k.top = 0.86f;
    k.width = sp->width * pg_rand(&st, 0.85f, 1.15f) * (1.0f - 0.2f * young);
    uint32_t tiers = sp->tiers + seed % 3u - (young > 0.4f ? 2u : 0u);
    float trunk_r = sp->trunk_r * pg_rand(&st, 0.85f, 1.15f) * (1.0f - 0.35f * young);
    float lead_h = 0.16f + 0.04f * young;
    /* trunk: ends inside the leader */
    KlyVec3 trunk[5];
    float tr[5];
    float trunk_top = 1.0f - lead_h * 0.7f;
    for (int i = 0; i < 5; ++i) {
        float s = (float)i / 4.0f, y = trunk_top * s;
        float wob = 0.008f * sinf(s * 5.0f + (float)seed);
        trunk[i] = add(mul(k.lean, y), v3(wob, y, 0));
        tr[i] = trunk_r * (1.0f - 0.8f * s);
    }
    tube(m, trunk, tr, 5, lod == 0 ? 7u : lod == 1 ? 5u : 4u, 0.0f, 0.4f, 0.5f, 0.8f, 0.4f, KLY_PROC_SLOT_BARK);
    /* whorls: irregular heights, branch counts and lengths */
    float span = k.top - k.base;
    float spin = pg_rand(&st, 0, 6.2831f);
    for (uint32_t t = 0; t < tiers; ++t) {
        float f = (float)t / (float)(tiers - 1);
        float y = k.base + span * (1.0f - powf(1.0f - f, 1.35f)) + (t && t + 1 < tiers ? pg_rand(&st, -0.35f, 0.35f) * span / (float)tiers * sp->irregular : 0);
        float r = KLY_MAX(cone_radius(&k, y) * pg_rand(&st, 0.85f, 1.1f), 0.075f); /* the top whorls hide the trunk */
        KlyVec3 axis = add(mul(k.lean, y), v3(0, y, 0));
        uint32_t nb = 3u + (uint32_t)(r / k.width * 3.0f) + (kly_procgen_hash((int32_t)t, 1, 2, seed) & 1u);
        float tw = spin + (float)t * 2.1f;
        float bend = 0.25f + 0.55f * f;
        if (lod == 2) {
            /* far: the whorl as a drooping cone, its rim out to the branches' reach */
            uint32_t sides = 7;
            float droop = 0.08f + 0.18f * r;
            uint32_t apex = vtx(m, add(axis, v3(0, droop * 0.9f, 0)), v3(0, 1, 0), kly_v2(0.5f, 1), KLY_PROC_SLOT_NEEDLE_FILL, bend * 0.5f,
                                0.8f, 0);
            uint32_t bottom = vtx(m, add(axis, v3(0, -droop * 0.6f, 0)), v3(0, -1, 0), kly_v2(0.5f, 0), KLY_PROC_SLOT_NEEDLE_FILL,
                                  bend * 0.5f, 0.45f, 0);
            uint32_t ring = m->verts.len;
            for (uint32_t s = 0; s < sides; ++s) {
                float a = tw + (float)s / (float)sides * 6.2831f;
                float rr = r * (0.8f + 0.35f * kly_procgen_unit(kly_procgen_hash((int32_t)t, (int32_t)s, 3, seed)));
                KlyVec3 p = add(axis, v3(cosf(a) * rr, -droop, sinf(a) * rr));
                float ao;
                KlyVec3 n = leaf_shade(&k, axis, p, 0.3f, &ao);
                vtx(m, p, n, kly_v2((float)s / (float)sides, 0), KLY_PROC_SLOT_NEEDLE_FILL, bend, ao, 0);
            }
            uint32_t under = m->verts.len;
            for (uint32_t s = 0; s < sides; ++s) {
                KlyProcVertex v = m->verts.data[ring + s];
                v.normal = norm(v3(v.normal.x, -0.35f, v.normal.z));
                v.ao = (uint8_t)(v.ao * 2u / 3u);
                kly_vec_push(&m->verts, v);
            }
            for (uint32_t s = 0; s < sides; ++s) {
                tri(m, apex, ring + (s + 1) % sides, ring + s);
                tri(m, bottom, under + s, under + (s + 1) % sides);
            }
            continue;
        }
        for (uint32_t bi = 0; bi < nb; ++bi) {
            uint32_t h = kly_procgen_hash((int32_t)t, (int32_t)bi, 7, seed);
            if (t > 0 && t + 2 < tiers && kly_procgen_unit(h) < 0.18f * sp->irregular) continue; /* a gap */
            float a = tw + (float)bi / (float)nb * 6.2831f + pg_rand(&st, -0.35f, 0.35f);
            KlyVec3 out = v3(cosf(a), 0, sinf(a)), side = v3(-out.z, 0, out.x);
            float len = r * pg_rand(&st, 1.0f - 0.3f * sp->irregular, 1.12f);
            float rise = (0.5f - f) * -0.25f * len + 0.04f * len; /* low branches sag, high ones rise */
            KlyVec3 root = add(axis, mul(out, trunk_r * 0.5f));
            KlyVec3 end = add(add(axis, mul(out, len)), v3(0, rise, 0));
            if (lod == 0 && len > 0.08f) {
                KlyVec3 bp[3] = { root, add(kly_v3_lerp(root, end, 0.5f), v3(0, 0.015f, 0)), kly_v3_lerp(root, end, 0.85f) };
                float br[3] = { trunk_r * 0.32f, trunk_r * 0.22f, trunk_r * 0.12f };
                tube(m, bp, br, 3, 3, bend * 0.4f, bend * 0.8f, 0.6f, 0.75f, 0.0f, KLY_PROC_SLOT_BARK);
            }
            /* the pad: a flattened mass along the branch's outer part */
            KlyVec3 pc = add(kly_v3_lerp(root, end, 0.62f), v3(0, 0.01f, 0));
            float pa = len * 0.34f, pb = len * 0.24f + 0.01f, pv = 0.02f + len * 0.1f;
            KlyVec3 along = norm(sub(end, root)); /* the pad follows the branch's sag or rise */
            mass(m, &ico, 0, pc, mul(along, pa), mul(norm(kly_v3_cross(side, along)), pv), mul(side, pb), &k, KLY_PROC_SLOT_NEEDLE_FILL, bend * 0.7f,
                 bend, 0.95f);
            /* sprays fanned over the pad, sagging past its end */
            uint32_t ns = lod == 0 ? 6u : 3u;
            for (uint32_t s = 0; s < ns; ++s) {
                float fan = ((float)s + 0.5f) / (float)ns - 0.5f;
                float aa = a + fan * (lod == 0 ? 1.1f : 0.8f) + pg_rand(&st, -0.12f, 0.12f);
                KlyVec3 o2 = v3(cosf(aa), 0, sinf(aa));
                float roll = fan * 1.3f; /* the outer sprays roll up their side, so they show from the side too */
                KlyVec3 s2 = add(mul(v3(-o2.z, 0, o2.x), cosf(roll)), v3(0, sinf(roll), 0));
                /* two layers: over the pad and hanging under its edge */
                float layer = (s & 1u) ? -0.5f : 0.7f;
                KlyVec3 r0 = add(add(axis, mul(o2, len * 0.2f)), v3(0, pv * layer + rise * 0.2f, 0));
                KlyVec3 r1 = add(add(axis, mul(o2, len * pg_rand(&st, 1.02f, 1.18f))), v3(0, rise + pv * layer * 0.6f, 0));
                float w = len * (lod == 0 ? 0.3f : 0.4f) + 0.012f;
                spray(m, r0, r1, s2, w * 0.7f, w, sp->droop * len, lod == 0 ? 2u : 1u, &k, pc, KLY_PROC_SLOT_NEEDLE_CARD, bend * 0.7f,
                      KLY_MIN(bend + 0.15f, 1.0f));
            }
        }
    }
    /* the leader on the trunk's top */
    KlyVec3 lat = add(mul(k.lean, trunk_top - lead_h * 0.2f), v3(0, trunk_top - lead_h * 0.2f, 0));
    float la = pg_rand(&st, 0, 6.2831f);
    KlyVec3 tilt = v3(cosf(la) * 0.18f, 0, sinf(la) * 0.18f);
    leader(m, &ico, &k, lat, 1.0f - lat.y, 0.045f, tilt, lod, spin);
    ico_free(&ico);
    settle_normals(m);
    unit_height(m);
}

static void spruce_tree(Mesh *m, uint32_t seed, float age, uint32_t lod) {
    const Conifer *sp = &SPRUCE;
    uint32_t st = seed * 0x2545f491u + 17u;
    Ico ico = { 0 };
    float young = pg_clamp01(1.0f - age);
    float lean_a = pg_rand(&st, 0, 6.2831f), lean = pg_rand(&st, 0.0f, 0.02f);
    Crown k = { .cone = true };
    k.lean = v3(cosf(lean_a) * lean, 0, sinf(lean_a) * lean);
    k.base = sp->base * pg_rand(&st, 0.7f, 1.5f) * (1.0f - 0.6f * young);
    k.top = 0.9f;
    k.width = sp->width * pg_rand(&st, 0.88f, 1.14f) * (1.0f - 0.15f * young);
    uint32_t tiers = sp->tiers + seed % 4u - (young > 0.4f ? 4u : 0u);
    if (lod == 2) tiers = (tiers + 1u) / 2u;
    float trunk_r = sp->trunk_r * pg_rand(&st, 0.85f, 1.15f) * (1.0f - 0.35f * young);
    /* trunk: up to the second skirt */
    {
        KlyVec3 trunk[3] = { v3(0, 0, 0), add(mul(k.lean, 0.2f), v3(0, 0.2f, 0)), add(mul(k.lean, 0.4f), v3(0, 0.4f, 0)) };
        float tr[3] = { trunk_r, trunk_r * 0.8f, trunk_r * 0.6f };
        tube(m, trunk, tr, 3, lod == 0 ? 7u : 5u, 0.0f, 0.25f, 0.45f, 0.6f, 0.45f, KLY_PROC_SLOT_BARK);
    }
    uint32_t sides = lod == 0 ? 11u : lod == 1 ? 8u : 6u;
    float span = k.top - k.base, step = span / (float)tiers;
    float spin = pg_rand(&st, 0, 6.2831f);
    float ytop_last = k.top;
    for (uint32_t t = 0; t < tiers; ++t) {
        float f = (float)t / (float)tiers;
        float ybot = k.base + step * (float)t + pg_rand(&st, -0.2f, 0.2f) * step * sp->irregular;
        float h = step * 1.75f;
        float ytop = ybot + h;
        float r = cone_radius(&k, ybot + 0.15f * h);
        float droop = sp->droop * 0.35f * r;
        KlyVec3 axb = mul(k.lean, ybot), axt = mul(k.lean, ytop);
        float tw = spin + (float)t * 1.3f;
        float bend = 0.2f + 0.65f * f;
        /* rings: inner top (a), the skirt's shoulder (b), the rim (c), tucked under (d) */
        uint32_t ring[4];
        static const float ring_r[4] = { 0.16f, 0.62f, 1.0f, 0.5f };
        float ring_y[4] = { ytop, ytop - h * 0.5f, ybot - droop, ybot + h * 0.12f };
        float ring_ao[4] = { 0.55f, 0.85f, 1.0f, 0.42f };
        uint32_t apex = vtx(m, add(axt, v3(0, ytop + h * 0.05f, 0)), v3(0, 1, 0), kly_v2(0.5f, 1), KLY_PROC_SLOT_NEEDLE_FILL, bend * 0.6f,
                            0.5f, 0);
        for (uint32_t q = 0; q < 4; ++q) {
            if (lod == 2 && q == 1) {
                ring[q] = UINT32_MAX;
                continue;
            }
            ring[q] = m->verts.len;
            for (uint32_t s = 0; s < sides; ++s) {
                float a = tw + (float)s / (float)sides * 6.2831f;
                float jit = 0.84f + 0.32f * kly_procgen_unit(kly_procgen_hash((int32_t)t, (int32_t)s, 11, seed));
                float rr = r * ring_r[q] * (q == 2 ? jit : q == 1 ? 0.92f + 0.16f * jit * 0.5f : 1.0f);
                KlyVec3 ax = kly_v3_lerp(axb, axt, (ring_y[q] - ybot) / h);
                KlyVec3 p = add(ax, v3(cosf(a) * rr, ring_y[q] - (q == 2 ? droop * (jit - 0.84f) : 0.0f), sinf(a) * rr));
                KlyVec3 out = v3(cosf(a), 0, sinf(a));
                float ao;
                KlyVec3 n = leaf_shade(&k, add(ax, v3(0, ring_y[q], 0)), p, 0.3f, &ao);
                if (q == 3) n = norm(add(mul(out, 0.6f), v3(0, -0.8f, 0)));
                vtx(m, p, n, kly_v2((float)s / (float)sides, (float)q / 3.0f), KLY_PROC_SLOT_NEEDLE_FILL,
                    q == 2 ? bend : bend * 0.7f, ao * ring_ao[q] * pg_lerp(0.8f, 1.0f, f), 0);
            }
        }
        uint32_t under = vtx(m, add(axb, v3(0, ybot + h * 0.2f, 0)), v3(0, -1, 0), kly_v2(0.5f, 0), KLY_PROC_SLOT_NEEDLE_FILL, bend * 0.6f,
                             0.35f, 0);
        /* the rim again for the underside, its normals out and down */
        uint32_t rim_under = m->verts.len;
        for (uint32_t s = 0; s < sides; ++s) {
            KlyProcVertex v = m->verts.data[ring[2] + s];
            v.normal = norm(v3(v.normal.x, -0.45f, v.normal.z));
            v.ao = (uint8_t)(v.ao * 3u / 4u);
            kly_vec_push(&m->verts, v);
        }
        uint32_t seq[5];
        uint32_t ns = 0;
        for (uint32_t q = 0; q < 4; ++q) {
            if (q == 3) seq[ns++] = rim_under;
            if (ring[q] != UINT32_MAX) seq[ns++] = ring[q];
        }
        for (uint32_t s = 0; s < sides; ++s) {
            uint32_t s1 = (s + 1) % sides;
            tri(m, apex, seq[0] + s1, seq[0] + s);
            for (uint32_t q = 0; q + 1 < ns; ++q) {
                if (seq[q + 1] == rim_under) continue; /* the same positions */
                uint32_t a0 = seq[q] + s, a1 = seq[q] + s1, b0 = seq[q + 1] + s, b1 = seq[q + 1] + s1;
                tri(m, a0, a1, b1), tri(m, a0, b1, b0);
            }
            tri(m, under, seq[ns - 1] + s, seq[ns - 1] + s1);
        }
        if (lod == 2) {
            ytop_last = ytop;
            continue;
        }
        /* sprays round the skirt, from its shoulder out and down past the rim */
        uint32_t nc = (uint32_t)((float)sides * (0.5f + 0.9f * r / k.width) * (lod == 0 ? 1.0f : 0.5f)) + 2u;
        for (uint32_t c = 0; c < nc; ++c) {
            float a = tw + ((float)c + 0.5f) / (float)nc * 6.2831f + pg_rand(&st, -0.15f, 0.15f);
            KlyVec3 out = v3(cosf(a), 0, sinf(a)), side = v3(-out.z, 0, out.x);
            float w = 6.2831f * r / (float)nc * (lod == 0 ? 0.62f : 0.7f) + 0.01f;
            KlyVec3 axm = kly_v3_lerp(axb, axt, 0.5f);
            KlyVec3 r0 = add(axm, add(mul(out, r * 0.45f), v3(0, ytop - h * 0.35f, 0)));
            KlyVec3 r1 = add(axb, add(mul(out, r * pg_rand(&st, 1.05f, 1.2f)), v3(0, ybot - droop * 0.6f, 0)));
            spray(m, r0, r1, side, w * 0.7f, w, droop * 0.8f, lod == 0 ? 2u : 1u, &k, add(axm, v3(0, ybot + h * 0.4f, 0)),
                  KLY_PROC_SLOT_NEEDLE_CARD, bend * 0.7f, KLY_MIN(bend + 0.15f, 1.0f));
        }
        ytop_last = ytop;
    }
    /* the leader over the top skirt */
    float ly = ytop_last - 0.03f;
    float la = pg_rand(&st, 0, 6.2831f);
    KlyVec3 tilt = v3(cosf(la) * 0.15f, 0, sinf(la) * 0.15f);
    leader(m, &ico, &k, add(mul(k.lean, ly), v3(0, ly, 0)), KLY_MAX(1.0f - ly, 0.06f), 0.04f, tilt, lod, spin);
    ico_free(&ico);
    settle_normals(m);
    unit_height(m);
}

static void bush(Mesh *m, uint32_t seed, uint32_t lod) {
    uint32_t st = seed * 0x27d4eb2fu + 9u;
    uint32_t n = 3u + seed % 3u;
    Puff puffs[6];
    float spin = pg_rand(&st, 0, 6.2831f);
    puffs[0] = (Puff){ v3(0, 0.45f, 0), pg_rand(&st, 0.38f, 0.44f) };
    for (uint32_t i = 1; i < n; ++i) {
        float a = spin + (float)i / (float)(n - 1) * 6.2831f + pg_rand(&st, -0.4f, 0.4f), r = pg_rand(&st, 0.18f, 0.3f);
        puffs[i] = (Puff){ v3(cosf(a) * r, pg_rand(&st, 0.28f, 0.42f), sinf(a) * r), pg_rand(&st, 0.26f, 0.34f) };
    }
    KlyVec3 crown = v3(0, 0.3f, 0);
    float reach = 0.75f;
    if (lod < 2) {
        for (uint32_t i = 0; i < n; ++i) blob(m, puffs[i], 0.8f, 1, crown, reach, KLY_PROC_SLOT_CANOPY, 0.5f, 0.5f);
        uint32_t cst = seed * 17u + 1u;
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t count = (uint32_t)(puffs[i].r * puffs[i].r * (lod == 0 ? 90.0f : 35.0f)) + 2u;
            blob_cards(m, puffs[i], count, crown, reach, KLY_PROC_SLOT_LEAF_CARD, &cst, 0.7f);
        }
    } else {
        for (uint32_t i = 0; i < n && i < 3; ++i) blob(m, puffs[i], 0.8f, 0, crown, reach, KLY_PROC_SLOT_CANOPY, 0.5f, 0.5f);
    }
    unit_height(m);
}

/* A boulder: an icosphere pushed in and out by 3D noise of its direction
 * (the same shape at every level), squashed, sunk a little into the
 * ground; normals smoothed over the displaced surface. */
static void rock(Mesh *m, uint32_t seed, uint32_t lod) {
    PointVec pts = { 0 };
    IndexVec idx = { 0 };
    icosphere(lod == 0 ? 2u : lod == 1 ? 1u : 0u, &pts, &idx);
    uint32_t st = seed * 0x7feb352du + 13u;
    KlyVec3 sq = v3(pg_rand(&st, 0.85f, 1.05f), pg_rand(&st, 0.55f, 0.75f), pg_rand(&st, 0.7f, 0.95f));
    float yaw = pg_rand(&st, 0, 6.2831f), cy = cosf(yaw), sy = sinf(yaw);
    KlyVec3 off = v3(pg_rand(&st, 0, 50), pg_rand(&st, 0, 50), pg_rand(&st, 0, 50));
    uint32_t base = m->verts.len;
    float lowest = 1e9f;
    KlyVec(KlyVec3) pos = { 0 };
    for (uint32_t i = 0; i < pts.len; ++i) {
        KlyVec3 d = pts.data[i];
        float big = kly_procgen_fbm3(add(mul(d, 1.1f), off), 2, seed) - 0.5f;
        float small = kly_procgen_fbm3(add(mul(d, 3.0f), off), 2, seed + 1u) - 0.5f;
        /* soft planes: big noise flattened where it is high (chiselled facets) */
        float r = 0.5f * (1.0f + 0.55f * big + 0.12f * small);
        KlyVec3 p = v3(d.x * r * sq.x, d.y * r * sq.y, d.z * r * sq.z);
        p = v3(p.x * cy + p.z * sy, p.y, -p.x * sy + p.z * cy);
        if (p.y < 0) p.y *= 0.55f; /* a flatter underside */
        lowest = KLY_MIN(lowest, p.y);
        kly_vec_push(&pos, p);
    }
    float sink = -lowest - 0.18f * (0.5f * sq.y);
    KlyVec(KlyVec3) nrm = { 0 };
    kly_vec_resize(&nrm, pos.len);
    memset(nrm.data, 0, sizeof(KlyVec3) * nrm.len);
    for (uint32_t i = 0; i < idx.len; i += 3) {
        uint32_t a = idx.data[i], b = idx.data[i + 1], c = idx.data[i + 2];
        KlyVec3 fn = kly_v3_cross(sub(pos.data[b], pos.data[a]), sub(pos.data[c], pos.data[a])); /* area weighted */
        nrm.data[a] = add(nrm.data[a], fn), nrm.data[b] = add(nrm.data[b], fn), nrm.data[c] = add(nrm.data[c], fn);
    }
    for (uint32_t i = 0; i < pos.len; ++i) {
        KlyVec3 p = add(pos.data[i], v3(0, sink, 0));
        float ao = 0.45f + 0.55f * pg_smooth(-0.05f, 0.35f, p.y);
        vtx(m, p, nrm.data[i], kly_v2(0, 0), KLY_PROC_SLOT_STONE, 0.0f, ao, KLY_PROC_VERTEX_TRIPLANAR);
    }
    for (uint32_t i = 0; i < idx.len; i += 3) tri(m, base + idx.data[i], base + idx.data[i + 1], base + idx.data[i + 2]);
    kly_vec_free(&pos);
    kly_vec_free(&nrm);
    kly_vec_free(&pts);
    kly_vec_free(&idx);
}

/* ---- reeds ---- */

/* A reed clump (bulrush): long, narrow, nearly upright leaves, a few
 * bending over near their tips, round a few straight stalks, each topped
 * by a brown seed head (a cigar-shaped spike, bark slot: the stem colour)
 * and a thin spike above it. */
static void reed(Mesh *m, uint32_t seed, uint32_t lod) {
    uint32_t st = seed * 0xc2b2ae35u + 13u;
    float spin = pg_rand(&st, 0.0f, 2.0f * KLY_PI);
    uint32_t leaves = 7u + seed % 4u;
    for (uint32_t i = 0; i < leaves; ++i) {
        float az = spin + (float)i / (float)leaves * 2.0f * KLY_PI + pg_rand(&st, -0.4f, 0.4f);
        Blade b = random_blade(&st, az, 0.07f, 0.55f, 0.92f, 0.035f, 0.05f, 0.18f);
        b.curl = pg_rand(&st, 0.02f, 0.18f);
        if (i % 3u == 2u) b.curl = pg_rand(&st, 0.35f, 0.6f), b.height *= 0.8f; /* bent over near the tip */
        b.twist = pg_rand(&st, -0.35f, 0.35f);
        if (lod && (i & 1u)) continue;
        if (lod) b.width *= 1.4f;
        blade_strip(m, &b, lod ? 2u : 5u, KLY_PROC_SLOT_BLADE, 0.4f);
    }
    uint32_t stalks = 2u + seed % 2u;
    for (uint32_t i = 0; i < stalks; ++i) {
        float a = spin + 0.7f + (float)i * 2.0f * KLY_PI / (float)stalks + pg_rand(&st, -0.3f, 0.3f);
        float r = pg_rand(&st, 0.0f, 0.05f), lean = pg_rand(&st, 0.02f, 0.09f);
        float h = i == 0 ? 1.0f : pg_rand(&st, 0.8f, 0.95f);
        KlyVec3 foot = v3(cosf(a) * r, 0, sinf(a) * r);
        KlyVec3 dir = norm(v3(cosf(a) * lean, 1.0f, sinf(a) * lean));
        /* the stalk: a thin straight strip up to under the head */
        Blade s = { foot, a, lean, 0.0f, h * 0.78f, 0.016f, 0.0f };
        blade_strip(m, &s, lod ? 1u : 3u, KLY_PROC_SLOT_BLADE, 0.45f);
        /* the head: rounded at both ends, about a seventh of the height */
        KlyVec3 h0 = add(foot, mul(dir, h * 0.77f));
        float len = h * 0.15f, rad = h * 0.02f;
        KlyVec3 path[5];
        float radius[5] = { rad * 0.35f, rad * 0.9f, rad, rad * 0.9f, rad * 0.35f };
        for (uint32_t k = 0; k < 5; ++k) path[k] = add(h0, mul(dir, len * (float)k / 4.0f));
        tube(m, path, radius, 5, lod ? 4u : 6u, 0.8f, 0.9f, 0.7f, 0.95f, 0.0f, KLY_PROC_SLOT_BARK);
        /* the spike above it, to the top (both levels: it sets the height) */
        Blade tip = { path[4], a, lean, 0.0f, h - (h0.y + len * dir.y), 0.008f, 0.0f };
        blade_strip(m, &tip, 1u, KLY_PROC_SLOT_BLADE, 0.9f);
    }
    unit_height(m);
}

uint32_t kly_procgen_plant_lods(KlyProcPlant kind) {
    return kind == KLY_PROC_GRASS || kind == KLY_PROC_FLOWER || kind == KLY_PROC_REED ? 2u : KLY_PROCGEN_LODS;
}

void kly_procgen_plant(KlyProcPlant kind, uint32_t seed, uint32_t lod, KlyProcMesh *out) {
    kly_procgen_plant_aged(kind, seed, 1.0f, lod, out);
}

void kly_procgen_plant_aged(KlyProcPlant kind, uint32_t seed, float age, uint32_t lod, KlyProcMesh *out) {
    memset(out, 0, sizeof *out);
    age = age > 0.05f ? (age < 1.0f ? age : 1.0f) : 0.05f;
    uint32_t lods = kly_procgen_plant_lods(kind);
    if (lod >= lods) lod = lods - 1;
    switch (kind) {
    case KLY_PROC_GRASS: grass(out, seed, lod); break;
    case KLY_PROC_FLOWER: flower(out, seed, lod); break;
    case KLY_PROC_BUSH: bush(out, seed, lod); break;
    case KLY_PROC_TREE: broadleaf(out, &OAK, seed, age, lod, 3u); break;
    case KLY_PROC_PINE: pine_tree(out, seed, age, lod); break;
    case KLY_PROC_BIRCH: broadleaf(out, &BIRCH, seed, age, lod, 11u); break;
    case KLY_PROC_ROUND_TREE: broadleaf(out, &ROUND, seed, age, lod, 23u); break;
    case KLY_PROC_SPRUCE: spruce_tree(out, seed, age, lod); break;
    case KLY_PROC_DEAD_TREE: broadleaf(out, &DEAD, seed, age, lod, 37u); break;
    case KLY_PROC_ROCK: rock(out, seed, lod); break;
    case KLY_PROC_REED: reed(out, seed, lod); break;
    default: break;
    }
}

void kly_procgen_mesh_free(KlyProcMesh *m) {
    kly_vec_free(&m->verts);
    kly_vec_free(&m->indices);
}

uint64_t kly_procgen_mesh_hash(const KlyProcMesh *m) {
    uint64_t h = kly_hash_bytes(m->verts.data, sizeof(KlyProcVertex) * m->verts.len, m->verts.len);
    return kly_hash_combine(h, kly_hash_bytes(m->indices.data, sizeof(uint32_t) * m->indices.len, m->indices.len));
}

const char *kly_procgen_plant_name(KlyProcPlant kind) {
    static const char *const names[KLY_PROC_PLANT_COUNT] = { "grass", "flower", "bush", "tree", "pine", "rock",
                                                                 "birch", "round-tree", "spruce", "dead-tree", "reed" };
    return (uint32_t)kind < KLY_PROC_PLANT_COUNT ? names[kind] : "?";
}
