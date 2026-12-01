/* Painterly procedural textures (see kly/procgen.h).
 *
 * Every texel is a pure function of (u, v), the size and the seed, so rows
 * can be generated on any thread in any order. Colours are tint
 * multipliers around 1 (stored halved). The painted look comes from:
 * - soft patches: low-frequency fbm shifting value and hue a little;
 * - strokes: short tapered dabs with bristle streaks, laid in a fixed
 *   order per layer (each layer a grid of cells holding at most one stroke
 *   that reaches no further than half a cell, so a texel only looks at the
 *   four nearest cells and a tile wraps seamlessly);
 * - edge darkening: shapes (blades, petals, leaves, rock facets) are
 *   darker towards their outlines, as a painter rims them.
 * The ground styles, barks and stone also make a height field, whose
 * slopes give their normal maps. */
#include "procgen_internal.h"

/* One texel: tint multiplier rgb, coverage, height. */
typedef struct Texel {
    float r, g, b, a, h;
} Texel;

typedef struct Gen {
    KlyProcTexture which;
    uint32_t size, seed;
    Texel *out;               /* size * size */
} Gen;

/* ---- strokes ---- */

typedef struct StrokeLayer {
    uint32_t cells;           /* per side (tiles) */
    float chance;             /* that a cell holds a stroke */
    float len[2], wid[2];     /* half length, half width, in cells (half length <= 0.5) */
    float angle, spread;      /* direction (radians) and its random spread */
    float value[2];           /* multiplier of the stroke's colour */
    float warm;               /* hue: +warm makes red up / blue down by up to this */
    float opacity;
    float height;             /* added to the height under the stroke */
    uint32_t seed;
} StrokeLayer;

typedef struct Stroke {
    float cx, cy, dx, dy, len, wid, value, warm, key;
} Stroke;

static bool stroke_of(const StrokeLayer *L, int32_t ix, int32_t iy, Stroke *s) {
    int32_t n = (int32_t)L->cells;
    int32_t wx = ((ix % n) + n) % n, wy = ((iy % n) + n) % n;
    uint32_t st = kly_procgen_hash(wx, wy, 17, L->seed);
    if (kly_procgen_unit(st) >= L->chance) return false;
    float len = pg_rand(&st, L->len[0], L->len[1]), wid = pg_rand(&st, L->wid[0], L->wid[1]);
    float reach = len > wid ? len : wid;
    float jx = pg_rand(&st, reach, 1.0f - reach), jy = pg_rand(&st, reach, 1.0f - reach);
    float ang = L->angle + pg_rand(&st, -L->spread, L->spread);
    s->cx = (float)ix + jx;
    s->cy = (float)iy + jy;
    s->dx = cosf(ang);
    s->dy = sinf(ang);
    s->len = len;
    s->wid = wid;
    s->value = pg_rand(&st, L->value[0], L->value[1]);
    s->warm = pg_rand(&st, -L->warm, L->warm);
    s->key = pg_rand(&st, 0.0f, 1.0f);
    return true;
}

/* Coverage of a stroke at a point (cell units): tapered ends, soft edges,
 * bristle streaks along its length. */
static float stroke_cover(const Stroke *s, float px, float py, uint32_t seed) {
    float rx = px - s->cx, ry = py - s->cy;
    float a = (rx * s->dx + ry * s->dy) / s->len, t = (-rx * s->dy + ry * s->dx) / s->wid;
    if (a <= -1.0f || a >= 1.0f) return 0.0f;
    float w = sqrtf(1.0f - a * a) * (0.75f + 0.25f * (a + 1.0f) * 0.5f); /* fuller at the start */
    float at = fabsf(t);
    if (at >= w) return 0.0f;
    float edge = pg_smooth(w, w * 0.6f, at) * pg_smooth(1.0f, 0.8f, fabsf(a));
    float bristle = 0.8f + 0.2f * kly_procgen_noise2(t * 3.0f + 7.0f, a * 0.7f, 0, seed);
    return edge * bristle;
}

/* Composites a layer's strokes over a texel (nearest four cells, in a
 * fixed order by each stroke's key). u, v in tile units [0, 1). */
static void strokes(const StrokeLayer *L, float u, float v, Texel *tx) {
    float px = u * (float)L->cells, py = v * (float)L->cells;
    int32_t x0 = (int32_t)floorf(px - 0.5f), y0 = (int32_t)floorf(py - 0.5f);
    Stroke s[4];
    int n = 0;
    for (int k = 0; k < 4; ++k) {
        Stroke c;
        if (!stroke_of(L, x0 + (k & 1), y0 + (k >> 1), &c)) continue;
        int i = n++;
        while (i > 0 && s[i - 1].key > c.key) s[i] = s[i - 1], i--;
        s[i] = c;
    }
    for (int k = 0; k < n; ++k) {
        float c = stroke_cover(&s[k], px, py, L->seed) * L->opacity;
        if (c <= 0.0f) continue;
        float r = s[k].value * (1.0f + s[k].warm), g = s[k].value, b = s[k].value * (1.0f - s[k].warm);
        tx->r = pg_lerp(tx->r, r, c);
        tx->g = pg_lerp(tx->g, g, c);
        tx->b = pg_lerp(tx->b, b, c);
        tx->h += c * L->height;
    }
}

/* Soft patches: value and hue drift over the tile. */
static void patches(Texel *tx, float u, float v, uint32_t period, float value, float warm, uint32_t seed) {
    float n = kly_procgen_fbm2(u * (float)period, v * (float)period, period, 3, seed) * 2.0f - 1.0f;
    float h = kly_procgen_fbm2(u * (float)period, v * (float)period, period, 2, seed + 99u) * 2.0f - 1.0f;
    float m = 1.0f + n * value;
    tx->r *= m * (1.0f + h * warm);
    tx->g *= m;
    tx->b *= m * (1.0f - h * warm);
}

static void scale_rgb(Texel *tx, float s) { tx->r *= s, tx->g *= s, tx->b *= s; }

/* ---- cut-out shapes (cards; not tiling) ---- */

static void blade(const Gen *g, float u, float v, Texel *tx) {
    float c = 0.5f + 0.035f * sinf(v * 3.0f + (float)(g->seed & 7u));
    float hw = 0.48f * powf(pg_clamp01(1.0f - powf(v, 2.4f)), 0.55f);
    float d = fabsf(u - c);
    float aa = 0.04f + 0.02f * v;
    tx->a = hw > 0 ? pg_smooth(hw, hw - aa, d) : 0.0f;
    float x = hw > 1e-3f ? d / hw : 1.0f;
    float rib = expf(-(x * x) * 30.0f);
    float m = 0.95f + 0.12f * rib - 0.32f * pg_smooth(0.45f, 1.0f, x); /* light midrib, dark rims */
    m *= 0.92f + 0.16f * kly_procgen_fbm2(u * 4.0f, v * 10.0f, 0, 2, g->seed); /* long streaks */
    tx->r = m * (1.0f + 0.06f * v);
    tx->g = m;
    tx->b = m * (1.0f - 0.08f * v);
}

static void flower(const Gen *g, float u, float v, Texel *tx) {
    float x = u - 0.5f, y = v - 0.5f;
    float r = sqrtf(x * x + y * y), th = atan2f(y, x);
    uint32_t petals = 5u + g->seed % 3u;
    float phase = (float)(g->seed % 13u) * 0.37f;
    float lobe = fabsf(cosf(((float)petals * th + phase) * 0.5f));
    float edge = 0.47f * (0.58f + 0.42f * sqrtf(lobe));
    tx->a = pg_smooth(edge, edge - 0.025f, r);
    float rr = r / edge;
    /* petal: light middle, darker towards the centre and the rim, a vein along it */
    float vein = expf(-powf((1.0f - lobe) * 6.0f, 2.0f));
    float m = 1.18f - 0.38f * pg_smooth(0.55f, 1.0f, rr) - 0.25f * pg_smooth(0.45f, 0.18f, rr) + 0.08f * vein;
    m *= 0.94f + 0.1f * kly_procgen_noise2(th * 3.0f + 20.0f, r * 18.0f, 0, g->seed);
    /* the centre: a dotted disc */
    float disc = pg_smooth(0.15f, 0.12f, r);
    float dots = kly_procgen_noise2(u * 48.0f, v * 48.0f, 0, g->seed + 5u);
    float cm = 1.0f - 0.35f * pg_smooth(0.55f, 0.75f, dots) - 0.3f * pg_smooth(0.06f, 0.14f, r);
    m = pg_lerp(m, cm, disc);
    tx->r = tx->g = tx->b = m;
    if (tx->a <= 0) tx->r = tx->g = tx->b = 0.6f;
}

/* Leaves round a spray: each a pointed oval from near the middle,
 * lighter midrib, darker rim; drawn in a fixed order. */
static void leaves(const Gen *g, float u, float v, Texel *tx) {
    tx->r = tx->g = tx->b = 0.55f; /* behind the leaves */
    tx->a = 0.0f;
    uint32_t st = g->seed * 2654435761u + 11u;
    int count = 13;
    for (int i = 0; i < count; ++i) {
        float ang = (float)i / (float)count * 2.0f * KLY_PI + pg_rand(&st, -0.3f, 0.3f);
        float r0 = pg_rand(&st, 0.02f, 0.14f);
        float len = pg_rand(&st, 0.22f, 0.34f), wid = pg_rand(&st, 0.075f, 0.11f);
        float val = pg_rand(&st, 0.8f, 1.18f), warm = pg_rand(&st, -0.08f, 0.1f);
        float bx = 0.5f + cosf(ang) * r0, by = 0.5f + sinf(ang) * r0;
        float dx = cosf(ang), dy = sinf(ang);
        float rx = u - bx, ry = v - by;
        float s = (rx * dx + ry * dy) / len, t = (-rx * dy + ry * dx);
        if (s <= 0.0f || s >= 1.0f) continue;
        float w = wid * powf(sinf(KLY_PI * s), 0.75f) * (1.0f - 0.25f * s);
        float at = fabsf(t);
        if (at >= w) continue;
        float cover = pg_smooth(w, w - 0.012f, at);
        float x = at / w;
        float m = val * (1.0f - 0.3f * pg_smooth(0.5f, 1.0f, x) + 0.12f * expf(-x * x * 60.0f)) * (0.88f + 0.2f * s);
        tx->r = pg_lerp(tx->r, m * (1.0f + warm), cover);
        tx->g = pg_lerp(tx->g, m, cover);
        tx->b = pg_lerp(tx->b, m * (1.0f - warm), cover);
        tx->a = tx->a + (1.0f - tx->a) * cover;
    }
}

/* A conifer spray: a twig up the middle with side twigs, each fringed by
 * short needles angled forwards. Inside the fringe the needles close into
 * a solid body (the spray reads as a mass from afar), the edge stays
 * ragged; darker inside and towards the root, lighter at the needles'
 * tips (new growth). */
typedef struct Twig {
    float x0, y0, dx, dy, len, reach;
} Twig;

static void needles(const Gen *g, float u, float v, Texel *tx) {
    tx->r = tx->g = tx->b = 0.5f;
    tx->a = 0.0f;
    Twig tw[9];
    int n = 0;
    uint32_t st = g->seed * 747796405u + 3u;
    for (int i = 0; i < 8; ++i) {
        float t0 = 0.12f + 0.095f * (float)i + pg_rand(&st, -0.02f, 0.02f), side = (i & 1) ? 1.0f : -1.0f;
        float ang = side * pg_rand(&st, 0.85f, 1.05f);
        float len = 0.44f * (1.0f - 0.55f * t0) * pg_rand(&st, 0.85f, 1.1f);
        tw[n++] = (Twig){ 0.5f, t0, sinf(ang), cosf(ang), len, 0.09f * (1.0f - 0.3f * t0) };
    }
    tw[n++] = (Twig){ 0.5f, 0.02f, 0.0f, 1.0f, 0.92f, 0.13f };
    const float sn = 0.77f, cs = 0.64f; /* needles leave their twig at 50 degrees, forwards */
    for (int i = 0; i < n; ++i) {
        const Twig *w = &tw[i];
        float rx = u - w->x0, ry = v - w->y0;
        float along = rx * w->dx + ry * w->dy, across = -rx * w->dy + ry * w->dx;
        float s = along / w->len;
        if (s < -0.05f || s > 1.15f) continue;
        float d = fabsf(across);
        float reach = w->reach * (1.0f - 0.55f * pg_clamp01(s)) * (s > 1.0f ? pg_clamp01(1.0f - (s - 1.0f) / 0.15f) : 1.0f);
        if (d > reach) continue;
        /* the twig itself */
        float cover = 0.0f, m = 0.0f;
        if (d < 0.009f && s > 0.0f && s < 1.0f) cover = 1.0f, m = 0.7f;
        /* the solid body inside the fringe */
        float body = pg_smooth(0.62f, 0.4f, d / KLY_MAX(reach, 1e-4f)) * pg_smooth(-0.05f, 0.05f, s);
        if (body > cover) cover = body, m = 0.68f + 0.12f * kly_procgen_noise2(u * 40.0f, v * 40.0f, 0, g->seed + 7u);
        /* the needle through this texel */
        float base = along - d * (cs / sn);
        float spacing = 0.017f;
        float k = floorf(base / spacing + 0.5f);
        uint32_t h = kly_procgen_hash((int32_t)k, i, 5, g->seed);
        float len = reach / sn * (0.7f + 0.4f * kly_procgen_unit(h));
        float sn_t = d / sn / KLY_MAX(len, 1e-4f);
        if (sn_t < 1.0f) {
            float dist = fabsf(base - k * spacing) * sn;
            float wid = 0.0095f * (1.0f - 0.5f * sn_t);
            float c = pg_smooth(wid, wid * 0.35f, dist);
            if (c > 0.0f) {
                float val = 0.78f + 0.4f * kly_procgen_unit(h * 2654435761u + 1u);
                float nm = val * (0.82f + 0.42f * sn_t);
                m = pg_lerp(m, nm, c * (cover > 0 ? 0.85f : 1.0f));
                cover = KLY_MAX(cover, c);
            }
        }
        if (cover <= 0.0f) continue;
        m *= 0.84f + 0.24f * v; /* darker at the root */
        tx->r = pg_lerp(tx->r, m * 1.02f, cover);
        tx->g = pg_lerp(tx->g, m, cover);
        tx->b = pg_lerp(tx->b, m * 0.9f, cover);
        tx->a = tx->a + (1.0f - tx->a) * cover;
    }
}

/* ---- tiles ---- */

static void bark(const Gen *g, float u, float v, Texel *tx) {
    /* vertical plates between furrows: ridged noise stretched along v */
    float wob = kly_procgen_fbm2(u * 4.0f, v * 2.0f, 4, 2, g->seed + 3u) * 0.6f;
    float n = kly_procgen_fbm2(u * 6.0f + wob, v * 1.0f, 6, 3, g->seed);
    float ridge = 1.0f - fabsf(n * 2.0f - 1.0f);
    float plate = pg_smooth(0.25f, 0.75f, ridge);
    float cracks = pg_smooth(0.62f, 0.7f, kly_procgen_noise2(u * 8.0f, v * 12.0f, 8, g->seed + 9u));
    tx->h = plate - 0.4f * cracks * plate;
    float m = 0.62f + 0.48f * plate - 0.18f * cracks * plate;
    tx->r = m * 1.03f, tx->g = m, tx->b = m * 0.95f;
    StrokeLayer L = { .cells = 12, .chance = 0.8f, .len = { 0.3f, 0.48f }, .wid = { 0.05f, 0.1f }, .angle = KLY_PI * 0.5f,
                      .spread = 0.15f, .value = { 0.75f, 1.2f }, .warm = 0.06f, .opacity = 0.35f, .height = 0.05f,
                      .seed = g->seed + 21u };
    strokes(&L, u, v, tx);
    tx->a = 1.0f;
}

/* Birch: pale, smooth bark with dark horizontal lenticels and a few dark
 * patches, u round the trunk, v up. */
static void birch_bark(const Gen *g, float u, float v, Texel *tx) {
    float n = kly_procgen_fbm2(u * 3.0f, v * 2.0f, 3, 3, g->seed);
    float m = 1.0f + 0.12f * (n - 0.5f);
    float patch = pg_smooth(0.64f, 0.74f, kly_procgen_fbm2(u * 4.0f, v * 3.0f, 4, 3, g->seed + 5u));
    tx->r = m, tx->g = m * 0.99f, tx->b = m * 0.96f;
    StrokeLayer L = { .cells = 9, .chance = 0.6f, .len = { 0.28f, 0.48f }, .wid = { 0.07f, 0.13f }, .angle = 0.0f,
                      .spread = 0.1f, .value = { 0.22f, 0.4f }, .warm = 0.04f, .opacity = 0.9f, .height = -0.4f,
                      .seed = g->seed + 11u };
    tx->h = 0.5f;
    strokes(&L, u, v, tx);
    StrokeLayer fine = { .cells = 17, .chance = 0.45f, .len = { 0.2f, 0.4f }, .wid = { 0.04f, 0.07f }, .angle = 0.0f,
                         .spread = 0.15f, .value = { 0.45f, 0.65f }, .warm = 0.03f, .opacity = 0.7f, .height = -0.2f,
                         .seed = g->seed + 13u };
    strokes(&fine, u, v, tx);
    scale_rgb(tx, 1.0f - 0.62f * patch);
    tx->h -= 0.3f * patch;
    tx->a = 1.0f;
}

static void stone(const Gen *g, float u, float v, Texel *tx, float scale) {
    uint32_t p = (uint32_t)(3.0f * scale);
    /* painted planes: fbm softly stepped into a few values */
    float n = kly_procgen_fbm2(u * (float)p, v * (float)p, p, 4, g->seed);
    float steps = 4.0f, q = n * steps, f = floorf(q);
    float stepped = (f + pg_smooth(0.35f, 0.65f, q - f)) / steps;
    float m = 0.7f + 0.55f * stepped;
    /* cracks: thin dark lines where ridged noise peaks */
    uint32_t cp = p * 2u;
    float c = 1.0f - fabsf(kly_procgen_fbm2(u * (float)cp, v * (float)cp, cp, 3, g->seed + 7u) * 2.0f - 1.0f);
    float crack = pg_smooth(0.9f, 0.97f, c);
    m *= 1.0f - 0.45f * crack;
    tx->h = stepped * 0.8f - 0.5f * crack;
    tx->r = m, tx->g = m * 0.99f, tx->b = m * 0.97f;
    patches(tx, u, v, p, 0.06f, 0.05f, g->seed + 2u);
    StrokeLayer L = { .cells = 10u * p / 3u + 4u, .chance = 0.7f, .len = { 0.25f, 0.45f }, .wid = { 0.1f, 0.2f },
                      .angle = 0.4f, .spread = 0.5f, .value = { 0.85f, 1.18f }, .warm = 0.05f, .opacity = 0.4f,
                      .height = 0.06f, .seed = g->seed + 31u };
    strokes(&L, u, v, tx);
    /* light speckles */
    float sp = kly_procgen_noise2(u * 96.0f, v * 96.0f, 96, g->seed + 13u);
    scale_rgb(tx, 1.0f + 0.1f * pg_smooth(0.8f, 0.9f, sp));
    tx->a = 1.0f;
}

static void ground_grass(const Gen *g, float u, float v, Texel *tx) {
    tx->r = tx->g = tx->b = 0.95f;
    patches(tx, u, v, 2, 0.12f, 0.1f, g->seed);
    /* blade dabs: many short upright strokes in four offset layers */
    for (uint32_t k = 0; k < 4; ++k) {
        StrokeLayer L = { .cells = 14u + 5u * k, .chance = 0.85f, .len = { 0.25f, 0.45f }, .wid = { 0.08f, 0.16f },
                          .angle = 1.3f * (float)k, .spread = KLY_PI, .value = { 0.88f, 1.16f },
                          .warm = 0.1f, .opacity = 0.55f, .height = 0.25f, .seed = g->seed + 100u * (k + 1u) };
        strokes(&L, u, v, tx);
    }
    tx->a = 1.0f;
}

static void ground_dirt(const Gen *g, float u, float v, Texel *tx) {
    tx->r = tx->g = tx->b = 1.0f;
    patches(tx, u, v, 3, 0.16f, 0.06f, g->seed);
    /* packed dirt: broad soft dabs of value laid flat, then finer
     * scuffed strokes, a few small pebbles (no pits: nothing round is
     * cut into it, the relief stays low) */
    float n = kly_procgen_fbm2(u * 12.0f, v * 12.0f, 12, 3, g->seed + 4u);
    tx->h = n * 0.15f;
    StrokeLayer packed = { .cells = 6, .chance = 0.9f, .len = { 0.35f, 0.5f }, .wid = { 0.18f, 0.3f }, .angle = 0.1f,
                           .spread = 0.6f, .value = { 0.88f, 1.1f }, .warm = 0.05f, .opacity = 0.45f, .height = 0.05f,
                           .seed = g->seed + 5u };
    strokes(&packed, u, v, tx);
    StrokeLayer scratch = { .cells = 14, .chance = 0.6f, .len = { 0.3f, 0.48f }, .wid = { 0.05f, 0.1f }, .angle = 0.2f,
                            .spread = 1.4f, .value = { 0.85f, 1.12f }, .warm = 0.06f, .opacity = 0.4f, .height = 0.05f,
                            .seed = g->seed + 7u };
    strokes(&scratch, u, v, tx);
    /* pebbles: small, sparse, lit on top, a soft shade below */
    for (uint32_t k = 0; k < 2; ++k) {
        uint32_t cells = 24u + 12u * k;
        float px = u * (float)cells, py = v * (float)cells;
        int32_t x0 = (int32_t)floorf(px - 0.5f), y0 = (int32_t)floorf(py - 0.5f);
        for (int c = 0; c < 4; ++c) {
            int32_t ix = x0 + (c & 1), iy = y0 + (c >> 1);
            int32_t wx = ((ix % (int32_t)cells) + (int32_t)cells) % (int32_t)cells, wy = ((iy % (int32_t)cells) + (int32_t)cells) % (int32_t)cells;
            uint32_t st = kly_procgen_hash(wx, wy, 41 + (int32_t)k, g->seed);
            if (kly_procgen_unit(st) > 0.1f) continue;
            float rad = pg_rand(&st, 0.08f, 0.17f);
            float cx = (float)ix + pg_rand(&st, rad + 0.02f, 0.98f - rad), cy = (float)iy + pg_rand(&st, rad + 0.02f, 0.98f - rad);
            float val = pg_rand(&st, 0.95f, 1.3f);
            float dx = (px - cx) / rad, dy = (py - cy) / (rad * 0.8f), d = sqrtf(dx * dx + dy * dy);
            if (d >= 1.0f) continue;
            float cover = pg_smooth(1.0f, 0.75f, d) * 0.85f;
            float m = val * (1.0f - 0.12f * pg_smooth(0.6f, 1.0f, d) + 0.12f * pg_smooth(0.3f, -0.6f, dy));
            tx->r = pg_lerp(tx->r, m * 0.98f, cover);
            tx->g = pg_lerp(tx->g, m * 0.98f, cover);
            tx->b = pg_lerp(tx->b, m * 1.02f, cover);
            tx->h += cover * sqrtf(pg_clamp01(1.0f - d * d)) * 0.12f;
        }
    }
    tx->a = 1.0f;
}

/* Rock: faceted cells (Voronoi), each a tilted plane of its own value,
 * dark cracks where cells meet, strata strokes. */
static void ground_rock(const Gen *g, float u, float v, Texel *tx) {
    uint32_t cells = 5;
    float px = u * (float)cells, py = v * (float)cells;
    int32_t ix = (int32_t)floorf(px), iy = (int32_t)floorf(py);
    float d1 = 1e9f, d2 = 1e9f;
    uint32_t best = 0;
    float bx = 0, by = 0;
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
            int32_t cx = ix + dx, cy = iy + dy;
            int32_t wx = ((cx % (int32_t)cells) + (int32_t)cells) % (int32_t)cells, wy = ((cy % (int32_t)cells) + (int32_t)cells) % (int32_t)cells;
            uint32_t st = kly_procgen_hash(wx, wy, 5, g->seed);
            float fx = (float)cx + pg_rand(&st, 0.1f, 0.9f), fy = (float)cy + pg_rand(&st, 0.1f, 0.9f);
            float ex = (px - fx) * 1.0f, ey = (py - fy) * 1.6f; /* strata: cells wider than tall */
            float d = sqrtf(ex * ex + ey * ey);
            if (d < d1) d2 = d1, d1 = d, best = st, bx = ex, by = ey;
            else if (d < d2) d2 = d;
        }
    uint32_t st = best;
    float val = pg_rand(&st, 0.78f, 1.2f), gx = pg_rand(&st, -0.5f, 0.5f), gy = pg_rand(&st, -0.2f, 0.6f);
    float plane = val + 0.25f * (gx * bx + gy * by);
    float edge = d2 - d1;
    float crack = pg_smooth(0.12f, 0.02f, edge);
    float m = plane * (1.0f - 0.5f * crack);
    tx->r = m, tx->g = m, tx->b = m * 1.02f;
    tx->h = 0.5f * plane + 0.2f * (gx * bx + gy * by) - 0.6f * crack;
    patches(tx, u, v, 2, 0.08f, 0.05f, g->seed + 3u);
    StrokeLayer L = { .cells = 16, .chance = 0.75f, .len = { 0.35f, 0.48f }, .wid = { 0.05f, 0.1f }, .angle = 0.05f,
                      .spread = 0.2f, .value = { 0.82f, 1.15f }, .warm = 0.05f, .opacity = 0.45f, .height = 0.05f,
                      .seed = g->seed + 17u };
    strokes(&L, u, v, tx);
    float sp = kly_procgen_noise2(u * 80.0f, v * 80.0f, 80, g->seed + 23u);
    scale_rgb(tx, 1.0f + 0.08f * pg_smooth(0.78f, 0.9f, sp) - 0.06f * pg_smooth(0.3f, 0.15f, sp));
    tx->a = 1.0f;
}

static void ground_sand(const Gen *g, float u, float v, Texel *tx) {
    tx->r = tx->g = tx->b = 1.0f;
    patches(tx, u, v, 2, 0.08f, 0.05f, g->seed);
    /* wind ripples: crests along a warped line, lit on one side */
    float warp = kly_procgen_fbm2(u * 3.0f, v * 3.0f, 3, 2, g->seed + 2u) * 2.0f;
    float ph = (u * 1.0f + v * 0.35f) * 9.0f + warp;
    float rip = 0.5f + 0.5f * sinf(ph * 2.0f * KLY_PI);
    float crest = powf(rip, 3.0f);
    scale_rgb(tx, 0.94f + 0.12f * crest);
    tx->h = crest * 0.5f;
    StrokeLayer L = { .cells = 12, .chance = 0.6f, .len = { 0.3f, 0.48f }, .wid = { 0.12f, 0.25f }, .angle = -0.3f,
                      .spread = 0.3f, .value = { 0.9f, 1.12f }, .warm = 0.05f, .opacity = 0.35f, .height = 0.05f,
                      .seed = g->seed + 5u };
    strokes(&L, u, v, tx);
    float sp = kly_procgen_noise2(u * 128.0f, v * 128.0f, 128, g->seed + 9u);
    scale_rgb(tx, 1.0f + 0.1f * (sp - 0.5f));
    tx->a = 1.0f;
}

static void texel(const Gen *g, float u, float v, Texel *tx) {
    memset(tx, 0, sizeof *tx);
    tx->r = tx->g = tx->b = 1.0f;
    tx->a = 1.0f;
    switch (g->which) {
    case KLY_PROC_TEX_BLADE: blade(g, u, v, tx); break;
    case KLY_PROC_TEX_FLOWER: flower(g, u, v, tx); break;
    case KLY_PROC_TEX_LEAVES: leaves(g, u, v, tx); break;
    case KLY_PROC_TEX_NEEDLES: needles(g, u, v, tx); break;
    case KLY_PROC_TEX_BARK: bark(g, u, v, tx); break;
    case KLY_PROC_TEX_STONE: stone(g, u, v, tx, 1.0f); break;
    case KLY_PROC_TEX_GROUND_GRASS: ground_grass(g, u, v, tx); break;
    case KLY_PROC_TEX_GROUND_DIRT: ground_dirt(g, u, v, tx); break;
    case KLY_PROC_TEX_GROUND_ROCK: ground_rock(g, u, v, tx); break;
    case KLY_PROC_TEX_GROUND_SAND: ground_sand(g, u, v, tx); break;
    case KLY_PROC_TEX_BIRCH_BARK: birch_bark(g, u, v, tx); break;
    default: break;
    }
}

static void gen_rows(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    const Gen *g = ctx;
    float inv = 1.0f / (float)g->size;
    for (uint32_t y = begin; y < end; ++y)
        for (uint32_t x = 0; x < g->size; ++x) texel(g, ((float)x + 0.5f) * inv, ((float)y + 0.5f) * inv, &g->out[(size_t)y * g->size + x]);
}

static bool has_normal_map(KlyProcTexture w) { return w >= KLY_PROC_TEX_BARK && w < KLY_PROC_TEX_COUNT; }
static bool cut_out(KlyProcTexture w) { return w <= KLY_PROC_TEX_NEEDLES; }

static uint8_t unorm8(float x) { return (uint8_t)(pg_clamp01(x) * 255.0f + 0.5f); }

bool kly_procgen_texture(KlyProcTexture which, uint32_t size, uint32_t seed, bool normal_map, KlyJobSystem *jobs,
                         KlyProcImage *out) {
    memset(out, 0, sizeof *out);
    if ((uint32_t)which >= KLY_PROC_TEX_COUNT || size < 16 || size > 4096 || (size & (size - 1)) || (normal_map && !has_normal_map(which)))
        return false;
    Gen g = { which, size, seed, KLY_NEW_ARRAY(Texel, (size_t)size * size) };
    kly_job_parallel_for(jobs, size, 16, gen_rows, &g);
    kly_procgen_image_init(out, size, size, false);
    uint8_t *px = out->pixels;
    if (!normal_map) {
        for (size_t i = 0; i < (size_t)size * size; ++i) {
            px[i * 4 + 0] = unorm8(g.out[i].r * 0.5f);
            px[i * 4 + 1] = unorm8(g.out[i].g * 0.5f);
            px[i * 4 + 2] = unorm8(g.out[i].b * 0.5f);
            px[i * 4 + 3] = unorm8(g.out[i].a);
        }
    } else {
        /* slopes of the height field (wrapping), scaled for a gentle relief */
        float k = (float)size / 64.0f * (which == KLY_PROC_TEX_GROUND_ROCK || which == KLY_PROC_TEX_STONE ? 1.2f
                                         : which == KLY_PROC_TEX_GROUND_GRASS ? 0.3f : 0.6f);
        for (uint32_t y = 0; y < size; ++y)
            for (uint32_t x = 0; x < size; ++x) {
                uint32_t xl = (x + size - 1) % size, xr = (x + 1) % size, yd = (y + size - 1) % size, yu = (y + 1) % size;
                float dx = (g.out[(size_t)y * size + xr].h - g.out[(size_t)y * size + xl].h) * 0.5f;
                float dy = (g.out[(size_t)yu * size + x].h - g.out[(size_t)yd * size + x].h) * 0.5f;
                KlyVec3 n = kly_v3_norm(kly_v3(-dx * k, -dy * k, 1.0f));
                uint8_t *p = &px[((size_t)y * size + x) * 4];
                p[0] = unorm8(n.x * 0.5f + 0.5f);
                p[1] = unorm8(n.y * 0.5f + 0.5f);
                p[2] = unorm8(n.z * 0.5f + 0.5f);
                p[3] = 255;
            }
    }
    kly_free(g.out);
    kly_procgen_image_mips(out, !normal_map && cut_out(which) ? KLY_PROCGEN_ALPHA_CUTOFF : 0.0f);
    return true;
}

const char *kly_procgen_texture_name(KlyProcTexture which) {
    static const char *const names[KLY_PROC_TEX_COUNT] = { "blade", "flower", "leaves", "needles", "bark",
                                                           "stone", "ground-grass", "ground-dirt", "ground-rock", "ground-sand", "birch-bark" };
    return (uint32_t)which < KLY_PROC_TEX_COUNT ? names[which] : "?";
}
