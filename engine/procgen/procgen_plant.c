/* Procedural nature meshes (see kly/procgen.h): grass clumps, flowers,
 * bushes, broadleaf trees, pines and rocks, each at a few levels of
 * detail. The look comes from soft shapes rather than geometric detail:
 * normals are bent outwards from a clump's or canopy's centre (a
 * hemisphere for grass, a sphere for a crown), so a clump of cards shades
 * like one rounded mass and no card reads as a plane; cut-out cards break
 * the silhouettes of solid canopy blobs. */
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
                 float ao0, float ao1, float flare) {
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
            vtx(m, add(path[i], mul(rd, r)), rd, kly_v2(u, along / (KLY_PI * radius[0] * 1.5f)), KLY_PROC_SLOT_BARK,
                pg_lerp(bend0, bend1, s), pg_lerp(ao0, ao1, s), 0);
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

static void tree(Mesh *m, uint32_t seed, uint32_t lod) {
    uint32_t st = seed * 0xc2b2ae35u + 3u;
    /* trunk */
    float th = pg_rand(&st, 0.4f, 0.52f), lean_a = pg_rand(&st, 0, 6.2831f), lean = pg_rand(&st, 0.02f, 0.06f);
    KlyVec3 trunk[5];
    float tr[5], r0 = 0.045f;
    for (int i = 0; i < 5; ++i) {
        float s = (float)i / 4.0f;
        float wob = 0.012f * sinf(s * 5.0f + (float)seed);
        trunk[i] = v3(cosf(lean_a) * lean * s * s + wob, th * s, sinf(lean_a) * lean * s * s);
        tr[i] = r0 * (1.0f - 0.45f * s);
    }
    /* branches and crown puffs */
    Puff puffs[24];
    uint32_t np = 0;
    KlyVec3 bpath[8][4];
    float brad[8][4];
    uint32_t nb = 3u + seed % 3u;
    float spin = pg_rand(&st, 0, 6.2831f);
    for (uint32_t i = 0; i < nb; ++i) {
        float t = pg_rand(&st, 0.6f, 0.95f);
        KlyVec3 at = along_path(trunk, 5, t);
        float az = spin + (float)i / (float)nb * 6.2831f + pg_rand(&st, -0.4f, 0.4f);
        float el = pg_rand(&st, 0.45f, 0.9f), len = pg_rand(&st, 0.2f, 0.3f);
        KlyVec3 dir = v3(cosf(az) * cosf(el), sinf(el), sinf(az) * cosf(el));
        float rb = r0 * (1.0f - 0.45f * t) * 0.6f;
        for (int k = 0; k < 4; ++k) {
            float s = (float)k / 3.0f;
            bpath[i][k] = add(add(at, mul(dir, len * s)), v3(0, 0.05f * s * s, 0));
            brad[i][k] = rb * (1.0f - 0.6f * s);
        }
        puffs[np++] = (Puff){ add(bpath[i][3], v3(0, 0.04f, 0)), pg_rand(&st, 0.15f, 0.2f) };
        /* a smaller puff part way along, off to the side */
        if (np < 23) {
            KlyVec3 side = norm(kly_v3_cross(dir, v3(0, 1, 0)));
            float sgn = (i & 1) ? 1.0f : -1.0f;
            puffs[np++] = (Puff){ add(along_path(bpath[i], 4, 0.6f), add(mul(side, 0.08f * sgn), v3(0, 0.07f, 0))),
                                  pg_rand(&st, 0.11f, 0.14f) };
        }
    }
    puffs[np++] = (Puff){ add(trunk[4], v3(0, 0.16f, 0)), pg_rand(&st, 0.19f, 0.23f) };
    /* the crown's centre (puffs weighted by volume) and reach */
    KlyVec3 crown = v3(0, 0, 0);
    float wsum = 0, reach = 0;
    for (uint32_t i = 0; i < np; ++i) {
        float w = puffs[i].r * puffs[i].r * puffs[i].r;
        crown = add(crown, mul(puffs[i].c, w));
        wsum += w;
    }
    crown = mul(crown, 1.0f / wsum);
    for (uint32_t i = 0; i < np; ++i) reach = KLY_MAX(reach, kly_v3_dist(puffs[i].c, crown) + puffs[i].r);
    /* wood */
    tube(m, trunk, tr, 5, lod == 0 ? 8u : lod == 1 ? 6u : 5u, 0.0f, 0.3f, 0.55f, 0.75f, 0.35f);
    if (lod < 2)
        for (uint32_t i = 0; i < nb; ++i) tube(m, bpath[i], brad[i], 4, lod == 0 ? 5u : 4u, 0.3f, 0.6f, 0.7f, 0.65f, 0.0f);
    /* crown */
    if (lod < 2) {
        for (uint32_t i = 0; i < np; ++i) blob(m, puffs[i], 0.85f, 1, crown, reach, KLY_PROC_SLOT_CANOPY, 0.75f, 1.0f);
        uint32_t cst = seed * 31u + 5u;
        for (uint32_t i = 0; i < np; ++i) {
            uint32_t count = (uint32_t)(puffs[i].r * puffs[i].r * (lod == 0 ? 300.0f : 110.0f)) + 2u;
            blob_cards(m, puffs[i], count, crown, reach, KLY_PROC_SLOT_LEAF_CARD, &cst, 0.9f);
        }
    } else {
        /* far: the crown as a few large blobs, no cards */
        Puff big[3] = { { add(crown, v3(0, 0.05f, 0)), reach * 0.72f },
                        { add(crown, v3(reach * 0.35f, -0.04f, reach * 0.1f)), reach * 0.5f },
                        { add(crown, v3(-reach * 0.3f, -0.02f, -reach * 0.25f)), reach * 0.5f } };
        for (int i = 0; i < 3; ++i) blob(m, big[i], 0.82f, 1, crown, reach, KLY_PROC_SLOT_CANOPY, 0.75f, 1.0f);
    }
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

static void pine(Mesh *m, uint32_t seed, uint32_t lod) {
    uint32_t st = seed * 0x165667b1u + 5u;
    KlyVec3 trunk[4];
    float tr[4];
    float lean_a = pg_rand(&st, 0, 6.2831f), lean = pg_rand(&st, 0.0f, 0.025f);
    for (int i = 0; i < 4; ++i) {
        float s = (float)i / 3.0f;
        trunk[i] = v3(cosf(lean_a) * lean * s, 0.97f * s, sinf(lean_a) * lean * s);
        tr[i] = 0.032f * (1.0f - 0.85f * s);
    }
    tube(m, trunk, tr, 4, lod == 0 ? 7u : lod == 1 ? 5u : 4u, 0.0f, 0.4f, 0.5f, 0.8f, 0.4f);
    uint32_t tiers = lod == 0 ? 6u + seed % 3u : lod == 1 ? 5u : 3u;
    float y0 = pg_rand(&st, 0.16f, 0.22f), spin = pg_rand(&st, 0, 6.2831f);
    uint32_t sides = lod == 2 ? 7u : 8u;
    for (uint32_t t = 0; t < tiers; ++t) {
        float f = (float)t / (float)tiers;
        float y = y0 + (0.92f - y0) * f;
        float r = 0.34f * powf(1.0f - f, 0.85f) + 0.05f;
        float droop = 0.1f + 0.22f * r;
        if (lod == 2) r *= 1.08f, droop *= 1.3f;
        KlyVec3 axis = along_path(trunk, 4, y / 0.97f);
        float apex = y + (lod == 2 ? droop * 0.9f : droop * 0.45f);
        float bend = 0.2f + 0.6f * f;
        /* the solid tier: a cone out and down, closed underneath */
        uint32_t top = vtx(m, v3(axis.x, apex, axis.z), v3(0, 1, 0), kly_v2(0.5f, 1), KLY_PROC_SLOT_NEEDLE_FILL, bend * 0.5f,
                           0.85f, 0);
        uint32_t bottom = vtx(m, v3(axis.x, KLY_MAX(y - droop * 0.55f, 0.01f), axis.z), v3(0, -1, 0), kly_v2(0.5f, 0), KLY_PROC_SLOT_NEEDLE_FILL,
                              bend * 0.5f, 0.45f, 0);
        uint32_t ring = m->verts.len;
        float tw = spin + (float)t * 0.7f;
        for (uint32_t k = 0; k < sides; ++k) {
            float a = tw + (float)k / (float)sides * 6.2831f;
            float rr = r * (0.88f + 0.24f * kly_procgen_unit(kly_procgen_hash((int32_t)t, (int32_t)k, 3, seed)));
            KlyVec3 p = v3(axis.x + cosf(a) * rr, KLY_MAX(y - droop, 0.02f), axis.z + sinf(a) * rr);
            KlyVec3 n = norm(v3(cosf(a), 0.75f, sinf(a)));
            vtx(m, p, n, kly_v2((float)k / (float)sides, 0), KLY_PROC_SLOT_NEEDLE_FILL, bend, 0.8f, 0);
        }
        /* underneath: the same rim with normals out and down */
        uint32_t under = m->verts.len;
        for (uint32_t k = 0; k < sides; ++k) {
            KlyProcVertex v = m->verts.data[ring + k];
            v.normal = norm(v3(v.normal.x, -0.35f, v.normal.z));
            v.ao = (uint8_t)(v.ao * 2u / 3u);
            kly_vec_push(&m->verts, v);
        }
        for (uint32_t k = 0; k < sides; ++k) {
            uint32_t a = ring + k, b = ring + (k + 1) % sides;
            tri(m, top, b, a);
            tri(m, bottom, under + k, under + (k + 1) % sides);
        }
        if (lod == 2) continue;
        /* needle sprays along the tier, reaching past its rim */
        uint32_t cards = lod == 0 ? 8u : 5u;
        for (uint32_t k = 0; k < cards; ++k) {
            float a = tw + ((float)k + 0.5f) / (float)cards * 6.2831f + pg_rand(&st, -0.2f, 0.2f);
            KlyVec3 out = v3(cosf(a), 0, sinf(a)), side = v3(-out.z, 0, out.x);
            float reach = r * pg_rand(&st, 1.05f, 1.22f), w = r * pg_rand(&st, 0.32f, 0.42f) + 0.02f;
            KlyVec3 root = add(v3(axis.x, apex - 0.02f, axis.z), mul(out, 0.02f));
            KlyVec3 tip = add(add(v3(axis.x, KLY_MAX(y - droop * 1.15f, 0.01f), axis.z), mul(out, reach)), v3(0, 0.01f, 0));
            KlyVec3 n = norm(v3(out.x, 0.8f, out.z));
            float lift = 0.012f;
            uint32_t i0 = vtx(m, add(sub(root, mul(side, w * 0.3f)), v3(0, lift, 0)), n, kly_v2(0, 0), KLY_PROC_SLOT_NEEDLE_CARD,
                              bend * 0.6f, 0.75f, KLY_PROC_VERTEX_CARD);
            uint32_t i1 = vtx(m, add(add(root, mul(side, w * 0.3f)), v3(0, lift, 0)), n, kly_v2(1, 0), KLY_PROC_SLOT_NEEDLE_CARD,
                              bend * 0.6f, 0.75f, KLY_PROC_VERTEX_CARD);
            uint32_t i2 = vtx(m, add(add(tip, mul(side, w)), v3(0, lift, 0)), n, kly_v2(1, 1), KLY_PROC_SLOT_NEEDLE_CARD, bend,
                              1.0f, KLY_PROC_VERTEX_CARD);
            uint32_t i3 = vtx(m, add(sub(tip, mul(side, w)), v3(0, lift, 0)), n, kly_v2(0, 1), KLY_PROC_SLOT_NEEDLE_CARD, bend,
                              1.0f, KLY_PROC_VERTEX_CARD);
            quad2(m, i0, i1, i2, i3);
        }
    }
    /* the leader at the top */
    KlyVec3 tip = trunk[3];
    float r = 0.045f;
    uint32_t apex = vtx(m, add(tip, v3(0, 0.08f, 0)), v3(0, 1, 0), kly_v2(0.5f, 1), KLY_PROC_SLOT_NEEDLE_FILL, 0.9f, 0.95f, 0);
    uint32_t ring = m->verts.len;
    for (uint32_t k = 0; k < 5; ++k) {
        float a = (float)k / 5.0f * 6.2831f;
        vtx(m, add(tip, v3(cosf(a) * r, -0.03f, sinf(a) * r)), norm(v3(cosf(a), 0.6f, sinf(a))), kly_v2(0, 0),
            KLY_PROC_SLOT_NEEDLE_FILL, 0.85f, 0.85f, 0);
    }
    for (uint32_t k = 0; k < 5; ++k) tri(m, apex, ring + (k + 1) % 5, ring + k);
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

uint32_t kly_procgen_plant_lods(KlyProcPlant kind) {
    return kind == KLY_PROC_GRASS || kind == KLY_PROC_FLOWER ? 2u : KLY_PROCGEN_LODS;
}

void kly_procgen_plant(KlyProcPlant kind, uint32_t seed, uint32_t lod, KlyProcMesh *out) {
    memset(out, 0, sizeof *out);
    uint32_t lods = kly_procgen_plant_lods(kind);
    if (lod >= lods) lod = lods - 1;
    switch (kind) {
    case KLY_PROC_GRASS: grass(out, seed, lod); break;
    case KLY_PROC_FLOWER: flower(out, seed, lod); break;
    case KLY_PROC_BUSH: bush(out, seed, lod); break;
    case KLY_PROC_TREE: tree(out, seed, lod); break;
    case KLY_PROC_PINE: pine(out, seed, lod); break;
    case KLY_PROC_ROCK: rock(out, seed, lod); break;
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
    static const char *const names[KLY_PROC_PLANT_COUNT] = { "grass", "flower", "bush", "tree", "pine", "rock" };
    return (uint32_t)kind < KLY_PROC_PLANT_COUNT ? names[kind] : "?";
}
