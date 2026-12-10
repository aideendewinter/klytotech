/* Klytotech assets — built-in models (kly/assets.h, "built-in models").
 *
 * The grey-box shapes and their grid image are cooked files made in
 * memory with the cooked file writer, once per process, on first use.
 * Generation is deterministic: angles come from a polynomial sine (basic
 * IEEE operations only, no libm, no contraction into fused multiply-adds),
 * so every machine makes the same bytes. Bump BUILTIN_VERSION whenever the
 * output changes: it is the shapes' cook key, which caches key on. */
#pragma STDC FP_CONTRACT OFF /* before the includes: their inline math too */

#include "assets_internal.h"

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define BUILTIN_VERSION 1u
#define SEGMENTS 32u          /* around the sphere, cylinder and capsule */
#define SPHERE_RINGS 16u
#define CAPSULE_RINGS 8u      /* per half sphere */
#define GRID_SIZE 128u        /* texels per metre of the grid image */

static const char *const g_names[KLY_BUILTIN_SHAPE_COUNT] = { "", "Cube", "Sphere", "Cylinder", "Capsule", "Plane", "Ramp" };

const char *kly_builtin_shape_name(KlyBuiltinShape shape) {
    return shape > KLY_BUILTIN_NONE && shape < KLY_BUILTIN_SHAPE_COUNT ? g_names[shape] : "";
}

/* ---- deterministic trigonometry ---- */

#define PI_D 3.14159265358979323846

/* sin(x) for |x| <= pi/2: Taylor terms to x^23 (error far below a float's). */
static double sin_poly(double x) {
    double x2 = x * x, term = x, sum = x;
    for (int k = 1; k <= 11; k++) {
        term = -term * x2 / (double)((2 * k) * (2 * k + 1));
        sum += term;
    }
    return sum;
}

/* sin and cos of 2*pi * num / den (num, den >= 0), reduced to the first
 * quadrant exactly in integers. */
static void turn(uint32_t num, uint32_t den, float *s, float *c) {
    uint32_t q4 = num * 4u / den, r = num * 4u % den; /* quadrant, remainder */
    q4 &= 3u;
    double a = PI_D * 0.5 * (double)r / (double)den; /* 0 <= a < pi/2 */
    double sa = sin_poly(a), ca = sin_poly(PI_D * 0.5 - a);
    double sv, cv;
    switch (q4) {
    case 0: sv = sa, cv = ca; break;
    case 1: sv = ca, cv = -sa; break;
    case 2: sv = -sa, cv = -ca; break;
    default: sv = -ca, cv = sa; break;
    }
    *s = (float)sv;
    *c = (float)cv;
}

/* ---- mesh building ---- */

typedef KlyVec(KlyCookedVertex) VertVec;
typedef KlyVec(uint32_t) IdxVec;

typedef struct Mesh {
    VertVec v;
    IdxVec i;
} Mesh;

static KlyVec3 v3norm(KlyVec3 a) {
    float l = sqrtf(a.x * a.x + a.y * a.y + a.z * a.z);
    return l > 0 ? kly_v3(a.x / l, a.y / l, a.z / l) : a;
}

static uint32_t vertex(Mesh *m, KlyVec3 p, KlyVec3 n, KlyVec3 t, float w, float u, float v) {
    KlyCookedVertex cv = { { p.x, p.y, p.z }, { n.x, n.y, n.z }, { t.x, t.y, t.z, w }, { u, v } };
    kly_vec_push(&m->v, cv);
    return m->v.len - 1;
}

/* Handedness of a tangent frame: +1 when cross(n, t) points along b. */
static float handedness(KlyVec3 n, KlyVec3 t, KlyVec3 b) {
    return kly_v3_dot(kly_v3_cross(n, t), b) < 0 ? -1.0f : 1.0f;
}

/* A triangle, counter-clockwise seen from outside. */
static void tri(Mesh *m, uint32_t a, uint32_t b, uint32_t c) {
    kly_vec_push(&m->i, a);
    kly_vec_push(&m->i, b);
    kly_vec_push(&m->i, c);
}

/* A flat convex polygon (counter-clockwise seen from outside) with UVs
 * projected on unit axes U and V from `origin` (metres), the normal
 * cross(U, V). */
static void poly(Mesh *m, const KlyVec3 *pts, uint32_t n, KlyVec3 origin, KlyVec3 U, KlyVec3 V) {
    KlyVec3 nrm = v3norm(kly_v3_cross(U, V));
    uint32_t base = m->v.len;
    for (uint32_t k = 0; k < n; k++) {
        KlyVec3 d = kly_v3_sub(pts[k], origin);
        vertex(m, pts[k], nrm, U, 1.0f, kly_v3_dot(d, U), kly_v3_dot(d, V));
    }
    for (uint32_t k = 1; k + 1 < n; k++) tri(m, base, base + k, base + k + 1);
}

/* A square face of the unit cube: corner p0, unit edges U and V. */
static void quad(Mesh *m, KlyVec3 p0, KlyVec3 U, KlyVec3 V) {
    KlyVec3 pts[4] = { p0, kly_v3_add(p0, U), kly_v3_add(kly_v3_add(p0, U), V), kly_v3_add(p0, V) };
    poly(m, pts, 4, p0, U, V);
}

static void gen_cube(Mesh *m) {
    quad(m, kly_v3(0.5f, -0.5f, 0.5f), kly_v3(0, 0, -1), kly_v3(0, 1, 0));   /* +X */
    quad(m, kly_v3(-0.5f, -0.5f, -0.5f), kly_v3(0, 0, 1), kly_v3(0, 1, 0));  /* -X */
    quad(m, kly_v3(-0.5f, 0.5f, 0.5f), kly_v3(1, 0, 0), kly_v3(0, 0, -1));   /* +Y */
    quad(m, kly_v3(-0.5f, -0.5f, -0.5f), kly_v3(1, 0, 0), kly_v3(0, 0, 1));  /* -Y */
    quad(m, kly_v3(-0.5f, -0.5f, 0.5f), kly_v3(1, 0, 0), kly_v3(0, 1, 0));   /* +Z */
    quad(m, kly_v3(0.5f, -0.5f, -0.5f), kly_v3(-1, 0, 0), kly_v3(0, 1, 0));  /* -Z */
}

static void gen_plane(Mesh *m) { quad(m, kly_v3(-0.5f, 0.0f, 0.5f), kly_v3(1, 0, 0), kly_v3(0, 0, -1)); }

static void gen_ramp(Mesh *m) {
    const float h = 0.5f;
    quad(m, kly_v3(-h, -h, -h), kly_v3(1, 0, 0), kly_v3(0, 0, 1)); /* bottom */
    quad(m, kly_v3(h, -h, -h), kly_v3(-1, 0, 0), kly_v3(0, 1, 0)); /* back (-Z) */
    const float r = 0.70710678118654752f;
    KlyVec3 slope[4] = { kly_v3(-h, -h, h), kly_v3(h, -h, h), kly_v3(h, h, -h), kly_v3(-h, h, -h) };
    poly(m, slope, 4, slope[0], kly_v3(1, 0, 0), kly_v3(0, r, -r));
    KlyVec3 px[3] = { kly_v3(h, -h, h), kly_v3(h, -h, -h), kly_v3(h, h, -h) };
    poly(m, px, 3, px[0], kly_v3(0, 0, -1), kly_v3(0, 1, 0)); /* +X side */
    KlyVec3 nx[3] = { kly_v3(-h, -h, -h), kly_v3(-h, -h, h), kly_v3(-h, h, -h) };
    poly(m, nx, 3, nx[0], kly_v3(0, 0, 1), kly_v3(0, 1, 0)); /* -X side */
}

/* A ring of a surface of revolution about Y at height y and radius r;
 * normal direction (ny, nr) in the (up, outward) plane, smooth; u = arc
 * length around (metres, at radius 0.5), v given, growing downwards
 * (v_down) or upwards. Returns its first vertex (SEGMENTS + 1 of them:
 * the seam is doubled). */
static uint32_t ring(Mesh *m, float y, float r, float ny, float nr, float v, bool v_down) {
    uint32_t first = m->v.len;
    for (uint32_t s = 0; s <= SEGMENTS; s++) {
        float sn, cs;
        turn(s % SEGMENTS, SEGMENTS, &sn, &cs);
        /* around +Y, counter-clockwise seen from above: x = sin, z = cos */
        KlyVec3 p = kly_v3(r * sn, y, r * cs);
        KlyVec3 n = v3norm(kly_v3(nr * sn, ny, nr * cs));
        KlyVec3 t = kly_v3(cs, 0, -sn); /* direction of increasing angle */
        KlyVec3 b = kly_v3(ny * sn, -nr, ny * cs); /* down the meridian */
        if (!v_down) b = kly_v3_scale(b, -1.0f);
        float u = (float)((double)s / SEGMENTS * PI_D * 0.5); /* circumference pi at radius 0.5 */
        vertex(m, p, n, t, handedness(n, t, b), u, v);
    }
    return first;
}

/* Joins two rings (a above b) with outward triangles; a ring of radius 0
 * (a pole) gets one triangle per segment. */
static void band(Mesh *m, uint32_t a, uint32_t b, bool a_pole, bool b_pole) {
    for (uint32_t s = 0; s < SEGMENTS; s++) {
        uint32_t a0 = a + s, a1 = a + s + 1, b0 = b + s, b1 = b + s + 1;
        /* (orient() makes every triangle face outwards afterwards) */
        if (!a_pole) tri(m, a0, b0, a1);
        if (!b_pole) tri(m, a1, b0, b1);
    }
}

static void gen_sphere(Mesh *m) {
    uint32_t prev = 0;
    for (uint32_t r = 0; r <= SPHERE_RINGS; r++) {
        float sn, cs; /* theta = pi * r / RINGS from the top */
        turn(r, SPHERE_RINGS * 2u, &sn, &cs);
        uint32_t cur = ring(m, 0.5f * cs, 0.5f * sn, cs, sn, (float)((double)r / SPHERE_RINGS * PI_D * 0.5), true);
        if (r) band(m, prev, cur, r == 1, r == SPHERE_RINGS);
        prev = cur;
    }
}

static void gen_capsule(Mesh *m) {
    /* top half sphere, then the bottom one; the band between the two
     * equators is the 1 m cylinder */
    uint32_t prev = 0;
    for (uint32_t r = 0; r <= CAPSULE_RINGS * 2u + 1u; r++) {
        bool bottom = r > CAPSULE_RINGS;
        uint32_t k = bottom ? r - 1u : r; /* theta step: 0 .. 2*RINGS */
        float sn, cs;
        turn(k, CAPSULE_RINGS * 4u, &sn, &cs);
        float y = (bottom ? -0.5f : 0.5f) + 0.5f * cs;
        double arc = (double)k / (CAPSULE_RINGS * 2u) * PI_D * 0.5 + (bottom ? 1.0 : 0.0);
        uint32_t cur = ring(m, y, 0.5f * sn, cs, sn, (float)arc, true);
        if (r) band(m, prev, cur, r == 1, r == CAPSULE_RINGS * 2u + 1u);
        prev = cur;
    }
}

static void cap(Mesh *m, float y, bool top) {
    KlyVec3 n = kly_v3(0, top ? 1.0f : -1.0f, 0);
    KlyVec3 U = kly_v3(1, 0, 0), V = top ? kly_v3(0, 0, -1) : kly_v3(0, 0, 1);
    KlyVec3 origin = kly_v3(-0.5f, y, top ? 0.5f : -0.5f);
    uint32_t centre = 0;
    for (uint32_t s = 0; s <= SEGMENTS; s++) {
        KlyVec3 p = kly_v3(0, y, 0);
        if (s < SEGMENTS) {
            float sn, cs;
            turn(s, SEGMENTS, &sn, &cs);
            p = kly_v3(0.5f * sn, y, 0.5f * cs);
        }
        KlyVec3 d = kly_v3_sub(p, origin);
        uint32_t i = vertex(m, p, n, U, 1.0f, kly_v3_dot(d, U), kly_v3_dot(d, V));
        if (s == SEGMENTS) centre = i;
    }
    uint32_t first = centre - SEGMENTS;
    for (uint32_t s = 0; s < SEGMENTS; s++) {
        uint32_t a = first + s, b = first + (s + 1) % SEGMENTS;
        if (top) tri(m, centre, a, b);
        else tri(m, centre, b, a);
    }
}

static void gen_cylinder(Mesh *m) {
    uint32_t top = ring(m, 0.5f, 0.5f, 0.0f, 1.0f, 1.0f, false);
    uint32_t bottom = ring(m, -0.5f, 0.5f, 0.0f, 1.0f, 0.0f, false);
    band(m, top, bottom, false, false);
    cap(m, 0.5f, true);
    cap(m, -0.5f, false);
}

/* Fixes every triangle's winding to face along its vertices' normals (a
 * ring's direction of travel is easy to get backwards; this makes it
 * impossible to). */
static void orient(Mesh *m) {
    for (uint32_t t = 0; t + 2 < m->i.len; t += 3) {
        const KlyCookedVertex *a = &m->v.data[m->i.data[t]], *b = &m->v.data[m->i.data[t + 1]], *c = &m->v.data[m->i.data[t + 2]];
        KlyVec3 pa = kly_v3(a->position[0], a->position[1], a->position[2]);
        KlyVec3 pb = kly_v3(b->position[0], b->position[1], b->position[2]);
        KlyVec3 pc = kly_v3(c->position[0], c->position[1], c->position[2]);
        KlyVec3 n = kly_v3(a->normal[0] + b->normal[0] + c->normal[0], a->normal[1] + b->normal[1] + c->normal[1],
                           a->normal[2] + b->normal[2] + c->normal[2]);
        if (kly_v3_dot(kly_v3_cross(kly_v3_sub(pb, pa), kly_v3_sub(pc, pa)), n) < 0) {
            uint32_t x = m->i.data[t + 1];
            m->i.data[t + 1] = m->i.data[t + 2];
            m->i.data[t + 2] = x;
        }
    }
}

/* ---- cooked files ---- */

static uint64_t builtin_key(uint64_t guid) { return kly_hash_combine(0x6b6c796275696c74ull + BUILTIN_VERSION, guid); }

static void *finish(CookWriter *w, size_t *size) {
    CookOutput out = { 0 };
    cw_finish(w, &out);
    cw_free(w);
    /* process-lifetime bytes: plain malloc, outside the engine's
     * allocation count (16-byte aligned, as the readers need 8) */
    void *p = malloc(out.bytes.len);
    if (p) memcpy(p, out.bytes.data, out.bytes.len);
    *size = p ? out.bytes.len : 0;
    kly_vec_free(&out.bytes);
    return p;
}

static void *cook_shape(KlyBuiltinShape shape, size_t *size) {
    Mesh m = { 0 };
    switch (shape) {
    case KLY_BUILTIN_CUBE: gen_cube(&m); break;
    case KLY_BUILTIN_SPHERE: gen_sphere(&m); break;
    case KLY_BUILTIN_CYLINDER: gen_cylinder(&m); break;
    case KLY_BUILTIN_CAPSULE: gen_capsule(&m); break;
    case KLY_BUILTIN_PLANE: gen_plane(&m); break;
    case KLY_BUILTIN_RAMP: gen_ramp(&m); break;
    default: return NULL;
    }
    orient(&m);
    uint64_t guid = kly_builtin_model(shape);
    CookWriter w;
    cw_init(&w, KLY_COOKED_MODEL, guid, builtin_key(guid));
    KlyCookedSubmesh sm = { 0, m.i.len, 0, m.v.len, 0, KLY_SUBMESH_HAS_UV | KLY_SUBMESH_HAS_TANGENTS,
                            { 1e30f, 1e30f, 1e30f }, { -1e30f, -1e30f, -1e30f } };
    kly_vec_foreach(const KlyCookedVertex, v, &m.v) {
        for (int k = 0; k < 3; k++) {
            if (v->position[k] < sm.aabb_min[k]) sm.aabb_min[k] = v->position[k];
            if (v->position[k] > sm.aabb_max[k]) sm.aabb_max[k] = v->position[k];
        }
    }
    const char *name = kly_builtin_shape_name(shape);
    KlyCookedMesh mesh = { 0, 0, 1, 0 };
    KlyCookedMaterial mat = { .alpha_mode = KLY_ALPHA_OPAQUE, .alpha_cutoff = 0.5f, .base_color = { 1, 1, 1, 1 },
                              .metallic = 0.0f, .roughness = 0.9f,
                              .base_color_tex = { KLY_BUILTIN_IMAGE_GRID, 0, 1.0f },
                              .normal_tex = { 0, 0, 1.0f }, .occlusion_tex = { 0, 0, 1.0f } };
    KlyCookedNode node = { 0, -1, 0, 0, { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 } };
    cw_section(&w, KLY_FOURCC('V', 'E', 'R', 'T'), m.v.len, m.v.data, sizeof(KlyCookedVertex) * m.v.len);
    cw_section(&w, KLY_FOURCC('I', 'N', 'D', 'X'), m.i.len, m.i.data, sizeof(uint32_t) * m.i.len);
    cw_section(&w, KLY_FOURCC('S', 'U', 'B', 'M'), 1, &sm, sizeof sm);
    mesh.name = cw_str(&w, name);
    cw_section(&w, KLY_FOURCC('M', 'E', 'S', 'H'), 1, &mesh, sizeof mesh);
    mat.name = cw_str(&w, "Grey-box");
    cw_section(&w, KLY_FOURCC('M', 'A', 'T', 'L'), 1, &mat, sizeof mat);
    node.name = cw_str(&w, name);
    cw_section(&w, KLY_FOURCC('N', 'O', 'D', 'E'), 1, &node, sizeof node);
    kly_vec_free(&m.v);
    kly_vec_free(&m.i);
    return finish(&w, size);
}

/* The grid: light grey, a faint checker of 0.5 m squares, a darker line
 * along every metre (one texel each side of the tile's edge), sRGB, with
 * a box-filtered mip chain. */
static void *cook_grid(size_t *size) {
    KlyVec(uint8_t) px = { 0 };
    KlyCookedMip mips[16];
    uint32_t n = 0, w = GRID_SIZE;
    kly_vec_resize(&px, w * w * 4);
    for (uint32_t y = 0; y < w; y++)
        for (uint32_t x = 0; x < w; x++) {
            bool line = x == 0 || y == 0 || x == w - 1 || y == w - 1;
            bool check = ((x < w / 2) != (y < w / 2));
            uint8_t g = line ? 120 : check ? 176 : 186;
            uint8_t *p = &px.data[(y * w + x) * 4];
            p[0] = p[1] = p[2] = g;
            p[3] = 255;
        }
    mips[n++] = (KlyCookedMip){ w, w, 0, (uint64_t)w * w * 4 };
    while (w > 1) {
        uint32_t d = w / 2, at = px.len;
        uint64_t src = mips[n - 1].offset;
        kly_vec_resize(&px, at + d * d * 4);
        for (uint32_t y = 0; y < d; y++)
            for (uint32_t x = 0; x < d; x++)
                for (uint32_t c = 0; c < 4; c++) {
                    const uint8_t *s = px.data + src;
                    uint32_t sum = s[((2 * y) * w + 2 * x) * 4 + c] + s[((2 * y) * w + 2 * x + 1) * 4 + c] +
                                   s[((2 * y + 1) * w + 2 * x) * 4 + c] + s[((2 * y + 1) * w + 2 * x + 1) * 4 + c];
                    px.data[at + (y * d + x) * 4 + c] = (uint8_t)((sum + 2) / 4);
                }
        mips[n++] = (KlyCookedMip){ d, d, at, (uint64_t)d * d * 4 };
        w = d;
    }
    KlyCookedImageInfo info = { GRID_SIZE, GRID_SIZE, n, KLY_PIXEL_RGBA8_SRGB, 0, { 0, 0, 0 } };
    CookWriter cw;
    cw_init(&cw, KLY_COOKED_IMAGE, KLY_BUILTIN_IMAGE_GRID, builtin_key(KLY_BUILTIN_IMAGE_GRID));
    cw_section(&cw, KLY_FOURCC('I', 'M', 'G', 'I'), 1, &info, sizeof info);
    cw_section(&cw, KLY_FOURCC('M', 'I', 'P', 'S'), n, mips, sizeof(KlyCookedMip) * n);
    cw_section(&cw, KLY_FOURCC('P', 'I', 'X', 'L'), px.len, px.data, px.len);
    kly_vec_free(&px);
    return finish(&cw, size);
}

void *builtin_generate(uint64_t guid, size_t *size) {
    *size = 0;
    if (guid == KLY_BUILTIN_IMAGE_GRID) return cook_grid(size);
    KlyBuiltinShape shape = kly_builtin_model_shape(guid);
    return shape ? cook_shape(shape, size) : NULL;
}

/* ---- the process-wide set ---- */

static atomic_flag g_lock = ATOMIC_FLAG_INIT;
static atomic_bool g_ready;
static void *g_data[KLY_BUILTIN_SHAPE_COUNT + 1]; /* [SHAPE_COUNT] = the grid */
static size_t g_size[KLY_BUILTIN_SHAPE_COUNT + 1];

static void ensure(void) {
    if (atomic_load_explicit(&g_ready, memory_order_acquire)) return;
    while (atomic_flag_test_and_set_explicit(&g_lock, memory_order_acquire)) {}
    if (!atomic_load_explicit(&g_ready, memory_order_relaxed)) {
        for (uint32_t s = KLY_BUILTIN_CUBE; s < KLY_BUILTIN_SHAPE_COUNT; s++)
            g_data[s] = builtin_generate(kly_builtin_model((KlyBuiltinShape)s), &g_size[s]);
        g_data[KLY_BUILTIN_SHAPE_COUNT] = builtin_generate(KLY_BUILTIN_IMAGE_GRID, &g_size[KLY_BUILTIN_SHAPE_COUNT]);
        atomic_store_explicit(&g_ready, true, memory_order_release);
    }
    atomic_flag_clear_explicit(&g_lock, memory_order_release);
}

bool kly_builtin_asset_data(uint64_t guid, const void **data, size_t *size) {
    uint32_t slot = guid == KLY_BUILTIN_IMAGE_GRID ? KLY_BUILTIN_SHAPE_COUNT : (uint32_t)kly_builtin_model_shape(guid);
    if (!slot) return false;
    ensure();
    if (!g_data[slot]) return false;
    *data = g_data[slot];
    *size = g_size[slot];
    return true;
}

uint64_t builtin_cook_key(uint64_t guid) {
    const void *d;
    size_t n;
    return kly_builtin_asset_data(guid, &d, &n) ? builtin_key(guid) : 0;
}

/* ---- UVs of scaled instances ---- */

static float axis_scale(KlyVec3 dir, KlyVec3 s) {
    KlyVec3 d = kly_v3(dir.x * s.x, dir.y * s.y, dir.z * s.z);
    return sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
}

KlyVec2 kly_builtin_model_uv(uint64_t model, const KlyCookedVertex *v, KlyVec3 scale) {
    KlyBuiltinShape shape = kly_builtin_model_shape(model);
    KlyVec2 uv = kly_v2(v->uv[0], v->uv[1]);
    if (!shape) return uv;
    KlyVec3 s = kly_v3(fabsf(scale.x), fabsf(scale.y), fabsf(scale.z));
    bool curved = shape == KLY_BUILTIN_SPHERE || shape == KLY_BUILTIN_CAPSULE ||
                  (shape == KLY_BUILTIN_CYLINDER && fabsf(v->normal[1]) < 0.5f);
    if (curved) return kly_v2(uv.x * 0.5f * (s.x + s.z), uv.y * s.y);
    KlyVec3 n = kly_v3(v->normal[0], v->normal[1], v->normal[2]);
    KlyVec3 t = kly_v3(v->tangent[0], v->tangent[1], v->tangent[2]);
    KlyVec3 b = kly_v3_scale(kly_v3_cross(n, t), v->tangent[3]);
    return kly_v2(uv.x * axis_scale(t, s), uv.y * axis_scale(b, s));
}
