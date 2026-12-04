/* Brushes, strokes and undo records.
 *
 * A dab reads the samples under the brush (plus a margin for smoothing and
 * erosion) from any resident tile holding them into a working buffer,
 * computes new values there, and writes each changed sample to every
 * resident tile holding it, so shared edges stay identical. A sample is
 * writable only when every column holding it is editable. All arithmetic is
 * plain float / double in a fixed order: the same brush on the same data
 * gives the same bytes. */
#include "terrain_internal.h"

#include <stdlib.h>

static const char *tool_names[KLY_TERRAIN_TOOL_COUNT] = { "Raise", "Lower", "Smooth", "Flatten", "Ramp",
                                                          "Noise", "Erode", "Paint", "Hole" };
static const char *falloff_names[KLY_FALLOFF_COUNT] = { "Smooth", "Linear", "Sphere", "Constant" };

const char *kly_terrain_tool_name(KlyTerrainTool t) { return (unsigned)t < KLY_TERRAIN_TOOL_COUNT ? tool_names[t] : "?"; }
const char *kly_terrain_falloff_name(KlyTerrainFalloff f) { return (unsigned)f < KLY_FALLOFF_COUNT ? falloff_names[f] : "?"; }

float kly_terrain_falloff(KlyTerrainFalloff f, float hardness, float d) {
    if (!(d < 1.0f)) return 0.0f;
    if (d < 0) d = 0;
    hardness = KLY_CLAMP(hardness, 0.0f, 1.0f);
    if (f == KLY_FALLOFF_CONSTANT || d <= hardness) return 1.0f;
    float x = (d - hardness) / (1.0f - hardness); /* 0 at the hard edge, 1 at the rim */
    switch (f) {
    case KLY_FALLOFF_LINEAR: return 1.0f - x;
    case KLY_FALLOFF_SPHERE: return sqrtf(KLY_MAX(0.0f, 1.0f - x * x));
    default: {
        float u = 1.0f - x;
        return u * u * (3.0f - 2.0f * u);
    }
    }
}

/* ---- noise ---- */

static float lattice(uint64_t seed, int64_t ix, int64_t iz) {
    uint64_t h = kly_hash_combine(kly_hash_combine(seed, (uint64_t)ix), (uint64_t)iz);
    return (float)(h >> 40) * (1.0f / 16777216.0f);
}

float terrain_value_noise(uint64_t seed, double x, double z, double cell) {
    double px = x / cell, pz = z / cell;
    int64_t ix = (int64_t)floor(px), iz = (int64_t)floor(pz);
    float fx = (float)(px - (double)ix), fz = (float)(pz - (double)iz);
    fx = fx * fx * (3.0f - 2.0f * fx);
    fz = fz * fz * (3.0f - 2.0f * fz);
    float a = lattice(seed, ix, iz), b = lattice(seed, ix + 1, iz), c = lattice(seed, ix, iz + 1), d = lattice(seed, ix + 1, iz + 1);
    float ab = a + (b - a) * fx, cd = c + (d - c) * fx;
    return ab + (cd - ab) * fz;
}

/* ---- strokes ---- */

typedef struct StrokeTile {
    KlyTerrainColumn col;
    KlyTerrainTileData before;  /* snapshot at first write (creation content when created) */
    bool created;
} StrokeTile;

struct KlyTerrainStroke {
    KlyTerrain *t;
    KlyVec(StrokeTile) tiles;
    KlyMap index;               /* column key -> index */
};

typedef struct UndoTile {
    KlyTerrainColumn col;
    bool created;
    KlyTerrainTileData created_data;
    KlyVec(uint32_t) h_idx;
    KlyVec(uint16_t) h_before, h_after;
    KlyVec(uint32_t) s_idx;
    KlyVec(uint8_t) s_before, s_after;  /* layer_count bytes per entry */
    KlyVec(uint32_t) o_idx;             /* holes toggled (after = !before) */
} UndoTile;

struct KlyTerrainUndo {
    KlyVec(UndoTile) tiles;
    uint32_t layers;
    uint32_t samples;
};

KlyTerrainStroke *kly_terrain_stroke_begin(KlyTerrain *t) {
    KlyTerrainStroke *s = KLY_NEW(KlyTerrainStroke);
    s->t = t;
    return s;
}

/* Snapshots a tile the first time the stroke writes to it. */
static void track(KlyTerrainStroke *s, KlyTerrainTile *tile, bool created) {
    uint64_t key = kly_terrain_column_key(tile->data.column);
    if (kly_map_has(&s->index, key)) return;
    StrokeTile st = { .col = tile->data.column, .created = created };
    terrain_tile_data_copy(&st.before, &tile->data);
    kly_map_set(&s->index, key, s->tiles.len);
    kly_vec_push(&s->tiles, st);
}

/* Working state of one dab over the inclusive sample rect [x0, x1] x [z0, z1]. */
typedef struct Dab {
    KlyTerrain *t;
    KlyTerrainStroke *s;
    int64_t x0, z0, x1, z1;
    uint32_t w, h;
    double *hv;                 /* heights (NaN = no sample) */
    uint8_t *writable;          /* inside the brush and editable */
    float *weight;              /* brush weight (strength * falloff), 0 outside */
    /* the columns the rect touches, looked up once */
    int64_t cx0, cz0;
    uint32_t nx, nz;
    KlyTerrainTile **tile;
    uint8_t *edit, *tracked;
} Dab;

static void dab_columns(Dab *d) {
    int64_t q = d->t->q;
    d->cx0 = terrain_floordiv(d->x0, q) - 1;
    d->cz0 = terrain_floordiv(d->z0, q) - 1;
    d->nx = (uint32_t)(terrain_floordiv(d->x1, q) - d->cx0 + 1);
    d->nz = (uint32_t)(terrain_floordiv(d->z1, q) - d->cz0 + 1);
    size_t n = (size_t)d->nx * d->nz;
    d->tile = KLY_NEW_ARRAY(KlyTerrainTile *, n);
    d->edit = KLY_NEW_ARRAY(uint8_t, n);
    d->tracked = KLY_NEW_ARRAY(uint8_t, n);
    for (uint32_t j = 0; j < d->nz; ++j)
        for (uint32_t i = 0; i < d->nx; ++i) {
            KlyTerrainColumn c = kly_terrain_column((int32_t)(d->cx0 + i), (int32_t)(d->cz0 + j));
            d->tile[j * d->nx + i] = kly_terrain_tile(d->t, c);
            d->edit[j * d->nx + i] = kly_terrain_column_editable(d->t, c);
        }
}

/* Resident tiles holding a sample (slots into the column table and local
 * indices); *editable = every column holding it may be edited. */
static uint32_t dab_owners(const Dab *d, int64_t gx, int64_t gz, uint32_t slot[4], uint32_t local[4], bool *editable) {
    int64_t q = d->t->q, res = d->t->res;
    int64_t cx = terrain_floordiv(gx, q), cz = terrain_floordiv(gz, q);
    int64_t i = gx - cx * q, j = gz - cz * q;
    int64_t xs[2][2] = { { cx, i }, { cx - 1, q } }, zs[2][2] = { { cz, j }, { cz - 1, q } };
    uint32_t nx = i == 0 ? 2 : 1, nz = j == 0 ? 2 : 1, n = 0;
    bool ed = true;
    for (uint32_t a = 0; a < nz; ++a)
        for (uint32_t b = 0; b < nx; ++b) {
            uint32_t s = (uint32_t)((zs[a][0] - d->cz0) * d->nx + (xs[b][0] - d->cx0));
            ed = ed && d->edit[s];
            if (!d->tile[s]) continue;
            slot[n] = s;
            local[n] = (uint32_t)(zs[a][1] * res + xs[b][1]);
            n++;
        }
    if (editable) *editable = ed;
    return n;
}

static KlyTerrainTile *dab_touch(Dab *d, uint32_t slot) {
    KlyTerrainTile *tile = d->tile[slot];
    if (!d->tracked[slot]) {
        track(d->s, tile, false);
        d->tracked[slot] = 1;
    }
    return tile;
}

/* Distance (normalised by the radius) of a point to the brush shape. */
static float brush_distance(const KlyTerrainBrush *b, double x, double z, double cx, double cz) {
    if (b->tool == KLY_TERRAIN_RAMP) {
        double ax = b->ramp_start.x, az = b->ramp_start.z, dx = b->ramp_end.x - ax, dz = b->ramp_end.z - az;
        double l2 = dx * dx + dz * dz, u = l2 > 0 ? ((x - ax) * dx + (z - az) * dz) / l2 : 0;
        u = KLY_CLAMP(u, 0.0, 1.0);
        double px = ax + dx * u - x, pz = az + dz * u - z;
        return (float)(sqrt(px * px + pz * pz) / b->radius);
    }
    double dx = x - cx, dz = z - cz;
    return (float)(sqrt(dx * dx + dz * dz) / b->radius);
}

static double ramp_target(const KlyTerrainBrush *b, double x, double z) {
    double ax = b->ramp_start.x, az = b->ramp_start.z, dx = b->ramp_end.x - ax, dz = b->ramp_end.z - az;
    double l2 = dx * dx + dz * dz, u = l2 > 0 ? ((x - ax) * dx + (z - az) * dz) / l2 : 0;
    u = KLY_CLAMP(u, 0.0, 1.0);
    return b->ramp_start.y + (b->ramp_end.y - b->ramp_start.y) * u;
}

/* Creates tiles in editable, empty columns the rect touches. */
static uint32_t create_tiles(KlyTerrainStroke *s, int64_t x0, int64_t z0, int64_t x1, int64_t z1, double height) {
    KlyTerrain *t = s->t;
    if (!t->limit) return 0; /* unlimited editing never invents tiles */
    uint32_t n = 0;
    int64_t q = t->q;
    for (int64_t cz = terrain_floordiv(z0, q); cz <= terrain_floordiv(z1 - 1, q); ++cz)
        for (int64_t cx = terrain_floordiv(x0, q); cx <= terrain_floordiv(x1 - 1, q); ++cx) {
            KlyTerrainColumn c = kly_terrain_column((int32_t)cx, (int32_t)cz);
            if (kly_terrain_tile(t, c) || !kly_terrain_column_editable(t, c)) continue;
            KlyTerrainTile *tile = kly_terrain_tile_create(t, c, height);
            track(s, tile, true);
            n++;
        }
    return n;
}

static void dab_free(Dab *d) {
    kly_free(d->hv);
    kly_free(d->writable);
    kly_free(d->weight);
    kly_free(d->tile);
    kly_free(d->edit);
    kly_free(d->tracked);
}

static void erode(double *hv, uint32_t w, uint32_t h, uint32_t iterations, double sx, double sz) {
    /* Thermal erosion, Jacobi style (order independent): material above the
     * talus slope slides to lower neighbours, conserving volume. */
    double talus_x = sx * 0.7, talus_z = sz * 0.7; /* ~35 degrees */
    size_t n = (size_t)w * h;
    double *delta = KLY_NEW_ARRAY(double, n);
    static const int nb[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
    for (uint32_t it = 0; it < iterations; ++it) {
        memset(delta, 0, n * sizeof *delta);
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i) {
                double c = hv[j * w + i];
                if (isnan(c)) continue;
                double d[4], total = 0, dmax = 0;
                for (int k = 0; k < 4; ++k) {
                    int64_t ni = (int64_t)i + nb[k][0], nj = (int64_t)j + nb[k][1];
                    d[k] = 0;
                    if (ni < 0 || nj < 0 || ni >= w || nj >= h) continue;
                    double v = hv[nj * w + ni];
                    if (isnan(v)) continue;
                    double ex = c - v - (k < 2 ? talus_x : talus_z);
                    if (ex > 0) {
                        d[k] = ex;
                        total += ex;
                        dmax = ex > dmax ? ex : dmax;
                    }
                }
                if (total <= 0) continue;
                double move = 0.25 * dmax;
                delta[j * w + i] -= move;
                for (int k = 0; k < 4; ++k)
                    if (d[k] > 0) delta[(j + nb[k][1]) * w + (i + nb[k][0])] += move * d[k] / total;
            }
        for (size_t k = 0; k < n; ++k)
            if (!isnan(hv[k])) hv[k] += delta[k];
    }
    kly_free(delta);
}

KlyTerrainDabResult kly_terrain_stroke_dab(KlyTerrainStroke *s, const KlyTerrainBrush *b, double x, double z) {
    KlyTerrainDabResult res = { 0 };
    KlyTerrain *t = s->t;
    if (!(b->radius > 0) || (unsigned)b->tool >= KLY_TERRAIN_TOOL_COUNT) return res;
    double r = b->radius;
    double bx0 = x - r, bz0 = z - r, bx1 = x + r, bz1 = z + r;
    if (b->tool == KLY_TERRAIN_RAMP) {
        bx0 = KLY_MIN(b->ramp_start.x, b->ramp_end.x) - r, bx1 = KLY_MAX(b->ramp_start.x, b->ramp_end.x) + r;
        bz0 = KLY_MIN(b->ramp_start.z, b->ramp_end.z) - r, bz1 = KLY_MAX(b->ramp_start.z, b->ramp_end.z) + r;
    }
    int64_t gx0 = (int64_t)floor(bx0 / t->sx), gz0 = (int64_t)floor(bz0 / t->sz);
    int64_t gx1 = (int64_t)ceil(bx1 / t->sx), gz1 = (int64_t)ceil(bz1 / t->sz);
    /* Tiles in editable empty columns, flat at the height under the brush. */
    float centre = 0;
    if (!kly_terrain_sculpted_height_at(t, x, z, &centre)) centre = KLY_CLAMP(0.0f, t->s.height_min, t->s.height_max);
    res.tiles_created = create_tiles(s, gx0, gz0, gx1, gz1, centre);

    uint32_t margin = b->tool == KLY_TERRAIN_SMOOTH ? 1 : b->tool == KLY_TERRAIN_ERODE ? (b->iterations ? b->iterations : 8) : 0;
    Dab d = { .t = t, .s = s, .x0 = gx0 - margin, .z0 = gz0 - margin, .x1 = gx1 + margin, .z1 = gz1 + margin };
    d.w = (uint32_t)(d.x1 - d.x0 + 1);
    d.h = (uint32_t)(d.z1 - d.z0 + 1);
    dab_columns(&d);
    size_t n = (size_t)d.w * d.h;
    bool heights = b->tool <= KLY_TERRAIN_ERODE;
    d.writable = KLY_NEW_ARRAY(uint8_t, n);
    d.weight = KLY_NEW_ARRAY(float, n);
    if (heights) d.hv = KLY_NEW_ARRAY(double, n);
    float strength = KLY_CLAMP(b->strength, 0.0f, 1.0f);
    uint32_t slot[4], local[4];
    for (uint32_t j = 0; j < d.h; ++j)
        for (uint32_t i = 0; i < d.w; ++i) {
            int64_t gx = d.x0 + i, gz = d.z0 + j;
            size_t k = (size_t)j * d.w + i;
            bool editable;
            uint32_t owners = dab_owners(&d, gx, gz, slot, local, &editable);
            if (heights)
                d.hv[k] = owners ? (double)kly_terrain_dequantize(&t->s, d.tile[slot[0]]->data.heights[local[0]]) : NAN;
            if (gx < gx0 || gx > gx1 || gz < gz0 || gz > gz1) continue;
            float f = kly_terrain_falloff(b->falloff, b->hardness, brush_distance(b, kly_terrain_sample_x(t, gx), kly_terrain_sample_z(t, gz), x, z));
            if (f <= 0) continue;
            if (!editable || !owners) {
                res.blocked++;
                continue;
            }
            d.writable[k] = 1;
            d.weight[k] = strength * f;
        }

    int64_t rect[4] = { INT64_MAX, INT64_MAX, INT64_MIN, INT64_MIN };
    if (heights) {
        double *src = d.hv;
        double *eroded = NULL;
        if (b->tool == KLY_TERRAIN_ERODE) {
            eroded = KLY_NEW_ARRAY(double, n);
            memcpy(eroded, src, n * sizeof *src);
            erode(eroded, d.w, d.h, margin, t->sx, t->sz);
        }
        double rate = r * 0.05;
        double amp = r * 0.05;
        double cell = b->noise_scale > 0 ? b->noise_scale : r * 0.5;
        for (uint32_t j = 0; j < d.h; ++j)
            for (uint32_t i = 0; i < d.w; ++i) {
                size_t k = (size_t)j * d.w + i;
                if (!d.writable[k] || isnan(src[k])) continue;
                int64_t gx = d.x0 + i, gz = d.z0 + j;
                double hcur = src[k], w = d.weight[k], nv = hcur;
                switch (b->tool) {
                case KLY_TERRAIN_RAISE: nv = hcur + w * rate; break;
                case KLY_TERRAIN_LOWER: nv = hcur - w * rate; break;
                case KLY_TERRAIN_SMOOTH: {
                    double sum = 0;
                    int cnt = 0;
                    for (int dz = -1; dz <= 1; ++dz)
                        for (int dx = -1; dx <= 1; ++dx) {
                            double v = src[(j + dz) * d.w + (i + dx)];
                            if (!isnan(v)) sum += v, cnt++;
                        }
                    nv = hcur + (sum / cnt - hcur) * w;
                    break;
                }
                case KLY_TERRAIN_FLATTEN: nv = hcur + ((double)b->target_height - hcur) * w; break;
                case KLY_TERRAIN_RAMP:
                    nv = hcur + (ramp_target(b, kly_terrain_sample_x(t, gx), kly_terrain_sample_z(t, gz)) - hcur) * w;
                    break;
                case KLY_TERRAIN_NOISE: {
                    double px = kly_terrain_sample_x(t, gx), pz = kly_terrain_sample_z(t, gz);
                    float nz = terrain_value_noise(b->seed, px, pz, cell) * 0.7f +
                               terrain_value_noise(b->seed ^ 0x9e3779b97f4a7c15ull, px, pz, cell * 0.5) * 0.3f;
                    nv = hcur + ((double)nz * 2.0 - 1.0) * amp * w;
                    break;
                }
                case KLY_TERRAIN_ERODE: nv = hcur + (eroded[k] - hcur) * w; break;
                default: break;
                }
                uint16_t qn = kly_terrain_quantize(&t->s, nv), qo = kly_terrain_quantize(&t->s, hcur);
                if (qn == qo) continue;
                uint32_t owners = dab_owners(&d, gx, gz, slot, local, NULL);
                for (uint32_t m = 0; m < owners; ++m) {
                    KlyTerrainTile *tile = d.tile[slot[m]];
                    if (tile->data.heights[local[m]] == qn) continue;
                    dab_touch(&d, slot[m])->data.heights[local[m]] = qn;
                    tile->revision++;
                    tile->dirty = true;
                }
                rect[0] = KLY_MIN(rect[0], gx), rect[1] = KLY_MIN(rect[1], gz);
                rect[2] = KLY_MAX(rect[2], gx), rect[3] = KLY_MAX(rect[3], gz);
                res.changed++;
            }
        kly_free(eroded);
        if (res.changed) terrain_touch_rect(t, rect[0], rect[1], rect[2], rect[3], true, false, false);
    } else {
        uint32_t L = t->s.layer_count;
        for (uint32_t j = 0; j < d.h; ++j)
            for (uint32_t i = 0; i < d.w; ++i) {
                size_t k = (size_t)j * d.w + i;
                if (!d.writable[k]) continue;
                int64_t gx = d.x0 + i, gz = d.z0 + j;
                uint32_t owners = dab_owners(&d, gx, gz, slot, local, NULL);
                if (!owners) continue;
                const KlyTerrainTile *src = d.tile[slot[0]];
                if (b->tool == KLY_TERRAIN_HOLE) {
                    bool want = !b->erase;
                    if (d.weight[k] < 0.5f || terrain_hole_get(src->data.holes, local[0]) == want) continue;
                    for (uint32_t m = 0; m < owners; ++m) {
                        KlyTerrainTile *tile = d.tile[slot[m]];
                        if (terrain_hole_get(tile->data.holes, local[m]) == want) continue;
                        terrain_hole_put(dab_touch(&d, slot[m])->data.holes, local[m], want);
                        tile->revision++;
                        tile->holes_rev++;
                        tile->dirty = true;
                    }
                    res.changed++;
                } else if (b->tool == KLY_TERRAIN_PAINT && b->layer < L) {
                    const uint8_t *cur = &src->data.splat[(size_t)local[0] * L];
                    float wv[KLY_TERRAIN_MAX_LAYERS];
                    float old = cur[b->layer], add = (255.0f - old) * d.weight[k];
                    float target = old + add;
                    float rest = 255.0f - old, scale = rest > 0 ? (255.0f - target) / rest : 0.0f;
                    for (uint32_t l = 0; l < L; ++l) wv[l] = l == b->layer ? target : (float)cur[l] * scale;
                    uint8_t nw[KLY_TERRAIN_MAX_LAYERS];
                    terrain_splat_normalize(wv, L, nw);
                    if (memcmp(nw, cur, L) == 0) continue;
                    for (uint32_t m = 0; m < owners; ++m) {
                        KlyTerrainTile *tile = d.tile[slot[m]];
                        uint8_t *dst = &tile->data.splat[(size_t)local[m] * L];
                        if (memcmp(dst, nw, L) == 0) continue;
                        memcpy(&dab_touch(&d, slot[m])->data.splat[(size_t)local[m] * L], nw, L);
                        tile->revision++;
                        tile->splat_rev++;
                        tile->dirty = true;
                    }
                    res.changed++;
                }
            }
    }
    dab_free(&d);
    return res;
}

KlyTerrainDabResult kly_terrain_stroke_heights(KlyTerrainStroke *s, int64_t gx0, int64_t gz0, uint32_t w, uint32_t h,
                                               const float *heights) {
    KlyTerrainDabResult res = { 0 };
    KlyTerrain *t = s->t;
    if (!w || !h || !heights) return res;
    int64_t gx1 = gx0 + w - 1, gz1 = gz0 + h - 1;
    res.tiles_created = create_tiles(s, gx0, gz0, gx1, gz1, KLY_CLAMP(0.0f, t->s.height_min, t->s.height_max));
    Dab d = { .t = t, .s = s, .x0 = gx0, .z0 = gz0, .x1 = gx1, .z1 = gz1, .w = w, .h = h };
    dab_columns(&d);
    uint32_t slot[4], local[4];
    int64_t rect[4] = { INT64_MAX, INT64_MAX, INT64_MIN, INT64_MIN };
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i) {
            float v = heights[(size_t)j * w + i];
            if (isnan(v)) continue;
            int64_t gx = gx0 + i, gz = gz0 + j;
            bool editable;
            uint32_t owners = dab_owners(&d, gx, gz, slot, local, &editable);
            if (!editable || !owners) {
                res.blocked++;
                continue;
            }
            uint16_t qn = kly_terrain_quantize(&t->s, (double)v);
            bool changed = false;
            for (uint32_t m = 0; m < owners; ++m) {
                KlyTerrainTile *tile = d.tile[slot[m]];
                if (tile->data.heights[local[m]] == qn) continue;
                dab_touch(&d, slot[m])->data.heights[local[m]] = qn;
                tile->revision++;
                tile->dirty = true;
                changed = true;
            }
            if (!changed) continue;
            rect[0] = KLY_MIN(rect[0], gx), rect[1] = KLY_MIN(rect[1], gz);
            rect[2] = KLY_MAX(rect[2], gx), rect[3] = KLY_MAX(rect[3], gz);
            res.changed++;
        }
    if (res.changed) terrain_touch_rect(t, rect[0], rect[1], rect[2], rect[3], true, false, false);
    dab_free(&d);
    return res;
}

/* ---- undo records ---- */

static void undo_tile_free(UndoTile *u) {
    kly_terrain_tile_data_free(&u->created_data);
    kly_vec_free(&u->h_idx);
    kly_vec_free(&u->h_before);
    kly_vec_free(&u->h_after);
    kly_vec_free(&u->s_idx);
    kly_vec_free(&u->s_before);
    kly_vec_free(&u->s_after);
    kly_vec_free(&u->o_idx);
}

void kly_terrain_undo_free(KlyTerrainUndo *u) {
    if (!u) return;
    kly_vec_foreach(UndoTile, ut, &u->tiles) undo_tile_free(ut);
    kly_vec_free(&u->tiles);
    kly_free(u);
}

KlyTerrainUndo *kly_terrain_stroke_end(KlyTerrainStroke *s) {
    KlyTerrain *t = s->t;
    KlyTerrainUndo *u = KLY_NEW(KlyTerrainUndo);
    u->layers = t->s.layer_count;
    uint32_t L = u->layers;
    size_t n = (size_t)t->res * t->res;
    kly_vec_foreach(StrokeTile, st, &s->tiles) {
        KlyTerrainTile *tile = kly_terrain_tile(t, st->col);
        UndoTile ut = { .col = st->col, .created = st->created };
        if (tile) {
            const KlyTerrainTileData *a = &st->before, *c = &tile->data;
            for (uint32_t i = 0; i < n; ++i) {
                if (a->heights[i] != c->heights[i]) {
                    kly_vec_push(&ut.h_idx, i);
                    kly_vec_push(&ut.h_before, a->heights[i]);
                    kly_vec_push(&ut.h_after, c->heights[i]);
                }
                if (memcmp(&a->splat[(size_t)i * L], &c->splat[(size_t)i * L], L) != 0) {
                    kly_vec_push(&ut.s_idx, i);
                    for (uint32_t l = 0; l < L; ++l) kly_vec_push(&ut.s_before, a->splat[(size_t)i * L + l]);
                    for (uint32_t l = 0; l < L; ++l) kly_vec_push(&ut.s_after, c->splat[(size_t)i * L + l]);
                }
                if (terrain_hole_get(a->holes, i) != terrain_hole_get(c->holes, i)) kly_vec_push(&ut.o_idx, i);
            }
        }
        if (st->created) {
            ut.created_data = st->before;
            memset(&st->before, 0, sizeof st->before);
        }
        u->samples += ut.h_idx.len + ut.s_idx.len + ut.o_idx.len;
        if (ut.created || ut.h_idx.len || ut.s_idx.len || ut.o_idx.len) kly_vec_push(&u->tiles, ut);
        else undo_tile_free(&ut);
    }
    kly_vec_foreach(StrokeTile, st, &s->tiles) kly_terrain_tile_data_free(&st->before);
    kly_vec_free(&s->tiles);
    kly_map_free(&s->index);
    kly_free(s);
    if (!u->tiles.len) {
        kly_terrain_undo_free(u);
        return NULL;
    }
    return u;
}

KlyTerrainDabResult kly_terrain_apply(KlyTerrain *t, const KlyTerrainBrush *b, double x, double z, KlyTerrainUndo **undo) {
    KlyTerrainStroke *s = kly_terrain_stroke_begin(t);
    KlyTerrainDabResult r = kly_terrain_stroke_dab(s, b, x, z);
    KlyTerrainUndo *u = kly_terrain_stroke_end(s);
    if (undo) *undo = u;
    else kly_terrain_undo_free(u);
    return r;
}

static void apply_values(KlyTerrain *t, KlyTerrainTile *tile, const UndoTile *ut, bool redo, uint32_t L) {
    const uint16_t *hv = redo ? ut->h_after.data : ut->h_before.data;
    const uint8_t *sv = redo ? ut->s_after.data : ut->s_before.data;
    int64_t rect[4] = { INT64_MAX, INT64_MAX, INT64_MIN, INT64_MIN };
    int64_t bx = (int64_t)tile->data.column.x * t->q, bz = (int64_t)tile->data.column.z * t->q;
    for (uint32_t k = 0; k < ut->h_idx.len; ++k) {
        uint32_t i = ut->h_idx.data[k];
        tile->data.heights[i] = hv[k];
        int64_t gx = bx + i % t->res, gz = bz + i / t->res;
        rect[0] = KLY_MIN(rect[0], gx), rect[1] = KLY_MIN(rect[1], gz);
        rect[2] = KLY_MAX(rect[2], gx), rect[3] = KLY_MAX(rect[3], gz);
    }
    for (uint32_t k = 0; k < ut->s_idx.len; ++k) memcpy(&tile->data.splat[(size_t)ut->s_idx.data[k] * L], &sv[(size_t)k * L], L);
    for (uint32_t k = 0; k < ut->o_idx.len; ++k) {
        uint32_t i = ut->o_idx.data[k];
        terrain_hole_put(tile->data.holes, i, !terrain_hole_get(tile->data.holes, i));
    }
    tile->revision++;
    if (ut->s_idx.len) tile->splat_rev++;
    if (ut->o_idx.len) tile->holes_rev++;
    tile->dirty = true;
    if (ut->h_idx.len) terrain_touch_rect(t, rect[0], rect[1], rect[2], rect[3], true, false, false);
}

void kly_terrain_undo_apply(KlyTerrain *t, const KlyTerrainUndo *u, bool redo) {
    if (!u) return;
    uint32_t n = u->tiles.len;
    for (uint32_t k = 0; k < n; ++k) {
        const UndoTile *ut = &u->tiles.data[redo ? k : n - 1 - k];
        if (!redo && ut->created) {
            kly_terrain_tile_remove(t, ut->col);
            continue;
        }
        if (redo && ut->created) {
            KlyTerrainTileData copy;
            terrain_tile_data_copy(&copy, &ut->created_data);
            kly_terrain_tile_adopt(t, &copy);
            kly_terrain_tile_data_free(&copy);
        }
        KlyTerrainTile *tile = kly_terrain_tile(t, ut->col);
        if (tile) apply_values(t, tile, ut, redo, u->layers);
    }
}

size_t kly_terrain_undo_bytes(const KlyTerrainUndo *u) {
    if (!u) return 0;
    size_t b = sizeof *u;
    kly_vec_foreach(const UndoTile, ut, &u->tiles) {
        b += sizeof *ut + ut->h_idx.len * 8 + ut->s_idx.len * (4 + 2 * u->layers) + ut->o_idx.len * 4;
        if (ut->created) {
            size_t n = (size_t)ut->created_data.resolution * ut->created_data.resolution;
            b += n * (2 + u->layers) + terrain_hole_bytes(ut->created_data.resolution);
        }
    }
    return b;
}

uint32_t kly_terrain_undo_samples(const KlyTerrainUndo *u) { return u ? u->samples : 0; }
