/* Terrain meshes on the CPU.
 *
 * Chunked geomipmapping: a tile is split into chunks of chunk_q quads; a
 * chunk at LOD l uses every 2^l-th sample. Neighbouring chunks (also across
 * tile seams) differ by at most one level, and a finer chunk collapses the
 * odd vertices of an edge it shares with a coarser chunk onto the even vertex
 * before them. Both sides then draw exactly the same edge segments between
 * the same samples, so there are no cracks and no T-junctions. The index
 * lists depend only on (chunk_q, lod, mask) and are shared by every chunk.
 *
 * HLOD meshes are the same grid at a fixed coarse step, with triangles over
 * holes dropped and one submesh per dominant splat layer. */
#include "terrain_internal.h"

#include "kly/fs.h"
#include "kly/world.h"

#include <stdlib.h>

/* ---- chunk index lists ---- */

uint32_t kly_terrain_lod_count(uint32_t chunk_quads) {
    uint32_t n = 1;
    while ((1u << n) <= chunk_quads) n++;
    return n;
}

void kly_terrain_chunk_indices(uint32_t cq, uint32_t lod, uint32_t mask, KlyTerrainIndexVec *out) {
    kly_vec_clear(out);
    uint32_t step = 1u << lod;
    if (step > cq) step = cq;
    uint32_t n = cq / step, V = cq + 1;
    /* Collapses odd vertices (in this level's steps) on stitched edges. */
#define SNAP(I, J, OUT)                                                            \
    do {                                                                           \
        uint32_t si_ = (I), sj_ = (J);                                             \
        if (((mask & 1u) && si_ == 0) || ((mask & 2u) && si_ == cq)) {             \
            if ((sj_ / step) & 1u) sj_ -= step;                                    \
        }                                                                          \
        if (((mask & 4u) && sj_ == 0) || ((mask & 8u) && sj_ == cq)) {             \
            if ((si_ / step) & 1u) si_ -= step;                                    \
        }                                                                          \
        (OUT) = sj_ * V + si_;                                                     \
    } while (0)
    for (uint32_t b = 0; b < n; ++b)
        for (uint32_t a = 0; a < n; ++a) {
            uint32_t i0 = a * step, i1 = i0 + step, j0 = b * step, j1 = j0 + step;
            uint32_t v00, v10, v01, v11;
            SNAP(i0, j0, v00);
            SNAP(i1, j0, v10);
            SNAP(i0, j1, v01);
            SNAP(i1, j1, v11);
            /* split along (i0, j0)-(i1, j1); counter-clockwise seen from +Y */
            if (v00 != v01 && v01 != v11 && v00 != v11) {
                kly_vec_push(out, v00);
                kly_vec_push(out, v01);
                kly_vec_push(out, v11);
            }
            if (v00 != v11 && v11 != v10 && v00 != v10) {
                kly_vec_push(out, v00);
                kly_vec_push(out, v11);
                kly_vec_push(out, v10);
            }
        }
#undef SNAP
}

/* ---- vertices ---- */

uint32_t kly_terrain_oct_encode(KlyVec3 n) {
    float s = fabsf(n.x) + fabsf(n.y) + fabsf(n.z);
    float x = s > 0 ? n.x / s : 0, y = s > 0 ? n.y / s : 0;
    if (n.z < 0) {
        float ox = (1.0f - fabsf(y)) * (x >= 0 ? 1.0f : -1.0f);
        float oy = (1.0f - fabsf(x)) * (y >= 0 ? 1.0f : -1.0f);
        x = ox, y = oy;
    }
    int32_t ix = (int32_t)lrintf(KLY_CLAMP(x, -1.0f, 1.0f) * 32767.0f);
    int32_t iy = (int32_t)lrintf(KLY_CLAMP(y, -1.0f, 1.0f) * 32767.0f);
    return ((uint32_t)(uint16_t)(int16_t)ix) | ((uint32_t)(uint16_t)(int16_t)iy << 16);
}

/* The drawn surface is the one physics collides with: heights plus the
 * layer materials' static offsets (terrain_tile_offsets), added the same
 * way (one float addition), normals from those heights. */
void kly_terrain_chunk_vertices(const KlyTerrain *t, const KlyTerrainTile *tile, uint32_t cx, uint32_t cz,
                                KlyTerrainVertex *out) {
    uint32_t cq = t->chunk_q, W = cq + 3, res = t->res;
    int64_t bi = (int64_t)cx * cq - 1, bj = (int64_t)cz * cq - 1; /* window origin (tile-local) */
    int64_t gx0 = (int64_t)tile->data.column.x * t->q, gz0 = (int64_t)tile->data.column.z * t->q;
    const float *off = terrain_tile_offsets(t, (KlyTerrainTile *)tile);
    float *win = KLY_NEW_ARRAY(float, (size_t)W * W);
    for (uint32_t j = 0; j < W; ++j)
        for (uint32_t i = 0; i < W; ++i) {
            int64_t li = bi + i, lj = bj + j;
            float h;
            if (li >= 0 && lj >= 0 && li < res && lj < res) {
                h = kly_terrain_dequantize(&t->s, tile->data.heights[lj * res + li]) + (off ? off[lj * res + li] : 0.0f);
            } else if (!terrain_surface_sample(t, gx0 + li, gz0 + lj, &h)) {
                /* no neighbour: extend the edge */
                int64_t ci = KLY_CLAMP(li, 0, (int64_t)res - 1), cj = KLY_CLAMP(lj, 0, (int64_t)res - 1);
                h = kly_terrain_dequantize(&t->s, tile->data.heights[cj * res + ci]) + (off ? off[cj * res + ci] : 0.0f);
            }
            win[j * W + i] = h;
        }
    float sx = (float)t->sx, sz = (float)t->sz;
    for (uint32_t j = 0; j <= cq; ++j)
        for (uint32_t i = 0; i <= cq; ++i) {
            uint32_t wi = i + 1, wj = j + 1;
            float h = win[wj * W + wi];
            float dx = (win[wj * W + wi + 1] - win[wj * W + wi - 1]) / (2 * sx);
            float dz = (win[(wj + 1) * W + wi] - win[(wj - 1) * W + wi]) / (2 * sz);
            KlyTerrainVertex *v = &out[j * (cq + 1) + i];
            v->x = (float)(bi + 1 + i) * sx;
            v->y = h;
            v->z = (float)(bj + 1 + j) * sz;
            v->normal = kly_terrain_oct_encode(kly_v3_norm(kly_v3(-dx, 1.0f, -dz)));
        }
    kly_free(win);
}

/* ---- LOD selection ---- */

static int lod_cmp(const void *a, const void *b) {
    uint64_t x = kly_terrain_column_key(((const KlyTerrainLodTile *)a)->column);
    uint64_t y = kly_terrain_column_key(((const KlyTerrainLodTile *)b)->column);
    return x < y ? -1 : x > y;
}

void kly_terrain_lods_free(KlyTerrainLodVec *v) {
    kly_vec_foreach(KlyTerrainLodTile, lt, v) {
        kly_free(lt->lod);
        kly_free(lt->mask);
    }
    kly_vec_free(v);
}

void kly_terrain_select_lods(const KlyTerrain *t, KlyDVec3 cam, const KlyTerrainLodParams *p, KlyTerrainLodVec *out) {
    kly_terrain_lods_free(out);
    uint32_t C = t->chunks, cq = t->chunk_q;
    uint32_t lods = kly_terrain_lod_count(cq);
    uint32_t max_lod = lods - 1;
    if (p && p->max_lod && p->max_lod < max_lod) max_lod = p->max_lod;
    double chunk_x = cq * t->sx, chunk_z = cq * t->sz;
    double d0 = p && p->lod0_distance > 0 ? p->lod0_distance : 2.0 * KLY_MAX(chunk_x, chunk_z);
    double radius = 0.5 * sqrt(chunk_x * chunk_x + chunk_z * chunk_z);
    kly_vec_foreach(KlyTerrainTile *, tp, &t->tiles) {
        KlyTerrainLodTile lt = { .column = (*tp)->data.column, .chunks = C };
        lt.lod = KLY_NEW_ARRAY(uint8_t, (size_t)C * C);
        lt.mask = KLY_NEW_ARRAY(uint8_t, (size_t)C * C);
        const KlyTerrainTileData *d = &(*tp)->data;
        KlyDVec3 o = kly_terrain_column_origin(t, d->column);
        for (uint32_t cz = 0; cz < C; ++cz)
            for (uint32_t cx = 0; cx < C; ++cx) {
                uint32_t mi = cx * cq + cq / 2, mj = cz * cq + cq / 2;
                double cy = kly_terrain_dequantize(&t->s, d->heights[mj * t->res + mi]);
                double dx = o.x + (cx + 0.5) * chunk_x - cam.x, dy = cy - cam.y, dz = o.z + (cz + 0.5) * chunk_z - cam.z;
                double dist = sqrt(dx * dx + dy * dy + dz * dz) - radius;
                uint32_t l = 0;
                if (dist > d0) l = (uint32_t)floor(log2(dist / d0)) + 1;
                lt.lod[cz * C + cx] = (uint8_t)KLY_MIN(l, max_lod);
            }
        kly_vec_push(out, lt);
    }
    if (out->len) qsort(out->data, out->len, sizeof *out->data, lod_cmp);
    KlyMap at = { 0 };
    for (uint32_t i = 0; i < out->len; ++i) kly_map_set(&at, kly_terrain_column_key(out->data[i].column), i);
    /* Neighbour of chunk (cx, cz) of tile i in direction k: tile index and chunk. */
#define NEIGHBOUR_LOD(I, CX, CZ, K, OUT_LOD)                                                  \
    do {                                                                                      \
        static const int ddx_[4] = { -1, 1, 0, 0 }, ddz_[4] = { 0, 0, -1, 1 };                 \
        int64_t nx_ = (int64_t)(CX) + ddx_[K], nz_ = (int64_t)(CZ) + ddz_[K];                 \
        KlyTerrainColumn c_ = out->data[I].column;                                            \
        if (nx_ < 0) c_.x--, nx_ += C;                                                        \
        if (nx_ >= C) c_.x++, nx_ -= C;                                                       \
        if (nz_ < 0) c_.z--, nz_ += C;                                                        \
        if (nz_ >= C) c_.z++, nz_ -= C;                                                       \
        uint64_t ni_;                                                                         \
        (OUT_LOD) = -1;                                                                       \
        if (kly_map_get(&at, kly_terrain_column_key(c_), &ni_))                               \
            (OUT_LOD) = out->data[ni_].lod[nz_ * C + nx_];                                    \
    } while (0)
    /* Relax: lower (refine) any chunk more than one level above a neighbour.
     * Levels only decrease, so this terminates. */
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t i = 0; i < out->len; ++i)
            for (uint32_t cz = 0; cz < C; ++cz)
                for (uint32_t cx = 0; cx < C; ++cx) {
                    uint8_t *l = &out->data[i].lod[cz * C + cx];
                    for (int k = 0; k < 4; ++k) {
                        int nl;
                        NEIGHBOUR_LOD(i, cx, cz, k, nl);
                        if (nl >= 0 && *l > nl + 1) {
                            *l = (uint8_t)(nl + 1);
                            changed = true;
                        }
                    }
                }
    }
    for (uint32_t i = 0; i < out->len; ++i)
        for (uint32_t cz = 0; cz < C; ++cz)
            for (uint32_t cx = 0; cx < C; ++cx) {
                uint8_t m = 0, l = out->data[i].lod[cz * C + cx];
                for (int k = 0; k < 4; ++k) {
                    int nl;
                    NEIGHBOUR_LOD(i, cx, cz, k, nl);
                    if (nl > (int)l) m |= (uint8_t)(1u << k);
                }
                out->data[i].mask[cz * C + cx] = m;
            }
#undef NEIGHBOUR_LOD
    kly_map_free(&at);
}

/* ---- simplified meshes ---- */

void kly_terrain_mesh_free(KlyTerrainMesh *m) {
    kly_vec_free(&m->positions);
    kly_vec_free(&m->normals);
    kly_vec_free(&m->uvs);
    kly_vec_free(&m->indices);
    memset(m, 0, sizeof *m);
}

typedef KlyVec(uint32_t) IndexVec;

/* Appends per-group index lists to m in group order and fills ranges. */
static void flush_groups(KlyTerrainMesh *m, IndexVec *groups, uint32_t count, uint32_t *ranges) {
    for (uint32_t g = 0; g < count; ++g) {
        ranges[g] = m->indices.len;
        for (uint32_t k = 0; k < groups[g].len; ++k) kly_vec_push(&m->indices, groups[g].data[k]);
        kly_vec_free(&groups[g]);
    }
    ranges[count] = m->indices.len;
}

/* off: per-sample static offsets added to the heights (NULL = none). */
static void mesh_grid(const KlyTerrainTileData *d, const float *off, KlyVec2 spacing, uint32_t step_log2, KlyVec3 origin,
                      KlyTerrainMesh *m, IndexVec *layer_groups) {
    uint32_t res = d->resolution, q = res - 1, L = d->layer_count;
    uint32_t step = 1u << step_log2;
    if (step > q) step = q;
    uint32_t n = q / step, V = n + 1, base = m->positions.len;
    float hscale = (d->height_max - d->height_min) / 65535.0f;
#define H(I, J) (d->height_min + (float)d->heights[(J) * res + (I)] * hscale + (off ? off[(J) * res + (I)] : 0.0f))
    for (uint32_t b = 0; b <= n; ++b)
        for (uint32_t a = 0; a <= n; ++a) {
            uint32_t i = a * step, j = b * step;
            uint32_t il = i >= step ? i - step : i, ir = i + step <= q ? i + step : i;
            uint32_t jd = j >= step ? j - step : j, ju = j + step <= q ? j + step : j;
            float dx = (H(ir, j) - H(il, j)) / ((float)(ir - il) * spacing.x);
            float dz = (H(i, ju) - H(i, jd)) / ((float)(ju - jd) * spacing.y);
            kly_vec_push(&m->positions, kly_v3(origin.x + (float)i * spacing.x, origin.y + H(i, j), origin.z + (float)j * spacing.y));
            kly_vec_push(&m->normals, kly_v3_norm(kly_v3(-dx, 1.0f, -dz)));
            kly_vec_push(&m->uvs, kly_v2((float)i / (float)q, (float)j / (float)q));
        }
    for (uint32_t b = 0; b < n; ++b)
        for (uint32_t a = 0; a < n; ++a) {
            uint32_t i0 = a * step, j0 = b * step;
            bool hole = false;
            for (uint32_t j = j0; j <= j0 + step && !hole; ++j)
                for (uint32_t i = i0; i <= i0 + step && !hole; ++i) hole = terrain_hole_get(d->holes, j * res + i);
            if (hole) continue;
            uint32_t v00 = base + b * V + a, v10 = v00 + 1, v01 = v00 + V, v11 = v01 + 1;
            uint32_t tris[2][3] = { { v00, v01, v11 }, { v00, v11, v10 } };
            uint32_t s00 = j0 * res + i0, s10 = s00 + step, s01 = s00 + step * res, s11 = s01 + step;
            uint32_t samples[2][3] = { { s00, s01, s11 }, { s00, s11, s10 } };
            for (int tri = 0; tri < 2; ++tri) {
                uint32_t sum[KLY_TERRAIN_MAX_LAYERS] = { 0 }, best = 0;
                for (int k = 0; k < 3; ++k)
                    for (uint32_t l = 0; l < L; ++l) sum[l] += d->splat[(size_t)samples[tri][k] * L + l];
                for (uint32_t l = 1; l < L; ++l)
                    if (sum[l] > sum[best]) best = l;
                for (int k = 0; k < 3; ++k) kly_vec_push(&layer_groups[best], tris[tri][k]);
            }
        }
#undef H
}

void kly_terrain_mesh_from_data(const KlyTerrainTileData *d, KlyVec2 spacing, uint32_t step_log2, KlyVec3 origin,
                                KlyTerrainMesh *out) {
    memset(out, 0, sizeof *out);
    IndexVec groups[KLY_TERRAIN_MAX_LAYERS] = { { 0 } };
    mesh_grid(d, NULL, spacing, step_log2, origin, out, groups);
    flush_groups(out, groups, d->layer_count, out->first_index);
    for (uint32_t l = d->layer_count; l <= KLY_TERRAIN_MAX_LAYERS; ++l) out->first_index[l] = out->indices.len;
}

/* ---- foliage shapes ---- */

const char *kly_foliage_shape_name(KlyFoliageShape s) {
    static const char *const names[KLY_FOLIAGE_SHAPE_COUNT] = { "grass", "bush",  "tree",       "rock",   "flower",
                                                                 "pine",  "birch", "round-tree", "spruce", "dead-tree",
                                                                 "reed" };
    return (uint32_t)s < KLY_FOLIAGE_SHAPE_COUNT ? names[s] : "grass";
}

bool kly_foliage_shape_is_tree(KlyFoliageShape s) {
    return (uint32_t)s < KLY_FOLIAGE_SHAPE_COUNT && kly_procgen_plant_is_tree(terrain_shape_plant(s));
}

uint32_t kly_foliage_shape_variants(KlyFoliageShape s) { return kly_foliage_shape_is_tree(s) ? KLY_FOLIAGE_VARIANTS : 3u; }

void terrain_variant_plant(uint32_t shape, uint32_t variant, uint32_t *seed, float *age) {
    uint32_t n = kly_foliage_shape_variants((KlyFoliageShape)shape);
    *seed = variant;
    *age = 1.0f;
    if (n == KLY_FOLIAGE_VARIANTS && variant >= KLY_FOLIAGE_VARIANTS - KLY_FOLIAGE_YOUNG_VARIANTS)
        *age = variant + 1 == KLY_FOLIAGE_VARIANTS ? 0.35f : 0.5f;
}

/* The instance's bits: a hash of its quantised position, so they never
 * depend on order or on other instances. */
static uint64_t instance_bits(const KlyFoliageInstance *in) {
    int64_t q[3] = { (int64_t)floorf(in->pos.x * 100.0f + 0.5f), (int64_t)floorf(in->pos.y * 100.0f + 0.5f),
                     (int64_t)floorf(in->pos.z * 100.0f + 0.5f) };
    return kly_hash_bytes(q, sizeof q, 0x466f6c69u);
}

uint32_t kly_foliage_instance_pick(const KlyFoliageInstance *in) { return (uint32_t)(instance_bits(in) >> 17); }

uint32_t kly_foliage_instance_variant(const KlyFoliageType *f, const KlyFoliageInstance *in) {
    if (f->mesh) return 0;
    uint32_t n = kly_foliage_shape_variants((KlyFoliageShape)f->shape);
    uint64_t bits = instance_bits(in);
    if (n != KLY_FOLIAGE_VARIANTS) return (uint32_t)(bits % n);
    uint32_t mature = KLY_FOLIAGE_VARIANTS - KLY_FOLIAGE_YOUNG_VARIANTS;
    float range = f->max_scale - f->min_scale;
    bool young = range > 1e-4f && (in->scale - f->min_scale) < 0.2f * range;
    return young ? mature + (uint32_t)(bits % KLY_FOLIAGE_YOUNG_VARIANTS) : (uint32_t)(bits % mature);
}

float kly_foliage_instance_random(const KlyFoliageInstance *in) {
    return (float)((instance_bits(in) >> 40) & 0xffffffu) / 16777216.0f;
}

const char *kly_terrain_style_name(KlyTerrainStyle s) {
    static const char *const names[KLY_TERRAIN_STYLE_COUNT] = { "plain", "grass", "dirt", "rock", "sand" };
    return (uint32_t)s < KLY_TERRAIN_STYLE_COUNT ? names[s] : "plain";
}

KlyProcPlant terrain_shape_plant(uint32_t shape) {
    static const KlyProcPlant plants[KLY_FOLIAGE_SHAPE_COUNT] = { KLY_PROC_GRASS,  KLY_PROC_BUSH,       KLY_PROC_TREE,
                                                                  KLY_PROC_ROCK,   KLY_PROC_FLOWER,     KLY_PROC_PINE,
                                                                  KLY_PROC_BIRCH,  KLY_PROC_ROUND_TREE, KLY_PROC_SPRUCE,
                                                                  KLY_PROC_DEAD_TREE, KLY_PROC_REED };
    return shape < KLY_FOLIAGE_SHAPE_COUNT ? plants[shape] : KLY_PROC_GRASS;
}

/* Per shape: the size its default distances are for, LOD 1 and 2 starts
 * and the far distance there (metres), default stem colour. */
typedef struct ShapeDefaults {
    float size, lod1, lod2, far;
    KlyVec4 stem;
} ShapeDefaults;

static const ShapeDefaults shape_defaults[KLY_FOLIAGE_SHAPE_COUNT] = {
    { 0.7f, 14.0f, 0.0f, 45.0f, { 0.20f, 0.34f, 0.10f, 1 } },   /* grass */
    { 1.4f, 22.0f, 60.0f, 220.0f, { 0.30f, 0.22f, 0.13f, 1 } }, /* bush */
    { 8.0f, 40.0f, 120.0f, 600.0f, { 0.34f, 0.24f, 0.15f, 1 } },/* tree */
    { 1.2f, 25.0f, 80.0f, 300.0f, { 0.22f, 0.30f, 0.10f, 1 } }, /* rock: moss */
    { 0.45f, 12.0f, 0.0f, 40.0f, { 0.18f, 0.36f, 0.10f, 1 } }, /* flower */
    { 9.0f, 40.0f, 120.0f, 600.0f, { 0.30f, 0.20f, 0.13f, 1 } },/* pine */
    { 10.0f, 40.0f, 120.0f, 600.0f, { 0.80f, 0.78f, 0.72f, 1 } },/* birch */
    { 5.0f, 32.0f, 100.0f, 450.0f, { 0.32f, 0.22f, 0.14f, 1 } }, /* round tree */
    { 11.0f, 40.0f, 120.0f, 600.0f, { 0.28f, 0.19f, 0.12f, 1 } },/* spruce */
    { 7.0f, 40.0f, 120.0f, 500.0f, { 0.42f, 0.38f, 0.33f, 1 } }, /* dead tree */
    { 1.4f, 18.0f, 0.0f, 60.0f, { 0.36f, 0.23f, 0.12f, 1 } },  /* reed: brown seed heads */
};

uint32_t kly_foliage_type_distances(const KlyFoliageType *f, float out[3]) {
    uint32_t sh = f->shape < KLY_FOLIAGE_SHAPE_COUNT ? f->shape : 0;
    const ShapeDefaults *d = &shape_defaults[sh];
    float k = sqrtf(f->size / d->size);
    k = KLY_CLAMP(k, 0.5f, 3.0f);
    uint32_t lods = kly_procgen_plant_lods(terrain_shape_plant(sh));
    out[0] = f->lod_distance[0] > 0 ? f->lod_distance[0] : d->lod1 * k;
    out[1] = f->lod_distance[1] > 0 ? f->lod_distance[1] : lods > 2 ? d->lod2 * k : 0.0f;
    out[2] = f->max_distance > 0 ? f->max_distance : d->far * k;
    return lods;
}

float kly_foliage_type_wind(const KlyFoliageType *f) {
    if (f->wind < 0) return 0.0f;
    if (f->wind > 0) return f->wind;
    return f->shape == KLY_FOLIAGE_ROCK ? 0.0f : 1.0f;
}

KlyVec4 kly_foliage_type_stem_color(const KlyFoliageType *f) {
    return f->stem_color.w > 0 ? f->stem_color : shape_defaults[f->shape < KLY_FOLIAGE_SHAPE_COUNT ? f->shape : 0].stem;
}

void kly_foliage_shape_mesh(KlyFoliageShape shape, KlyTerrainMesh *out) { kly_foliage_shape_variant_mesh(shape, 0, out); }

void kly_foliage_shape_variant_mesh(KlyFoliageShape shape, uint32_t variant, KlyTerrainMesh *out) {
    memset(out, 0, sizeof *out);
    KlyProcPlant plant = terrain_shape_plant(shape);
    uint32_t seed;
    float age;
    terrain_variant_plant(shape, variant % kly_foliage_shape_variants(shape), &seed, &age);
    KlyProcMesh m;
    kly_procgen_plant_aged(plant, seed, age, kly_procgen_plant_lods(plant) - 1, &m);
    kly_vec_foreach(KlyProcVertex, v, &m.verts) {
        kly_vec_push(&out->positions, v->pos);
        kly_vec_push(&out->normals, v->normal);
        kly_vec_push(&out->uvs, v->uv);
    }
    kly_vec_foreach(uint32_t, i, &m.indices) kly_vec_push(&out->indices, *i);
    kly_procgen_mesh_free(&m);
    out->first_index[0] = 0;
    for (uint32_t l = 1; l <= KLY_TERRAIN_MAX_LAYERS; ++l) out->first_index[l] = out->indices.len;
}

/* ---- HLOD ---- */

/* A shape variant at the level HLOD bakes use: the last one with cards
 * (one before the solid last level), with its slots. */
static void foliage_card_mesh(KlyFoliageShape shape, uint32_t variant, KlyProcMesh *out) {
    KlyProcPlant plant = terrain_shape_plant(shape);
    uint32_t seed;
    float age;
    terrain_variant_plant(shape, variant % kly_foliage_shape_variants(shape), &seed, &age);
    uint32_t lods = kly_procgen_plant_lods(plant);
    kly_procgen_plant_aged(plant, seed, age, lods >= 2 ? lods - 2 : 0, out);
}

/* The painterly texture of each slot in HLOD bakes (terrain_render.c's
 * slot textures; -1: drawn projected or flat, a colour). */
static const int32_t hlod_slot_texture[KLY_PROC_SLOT_COUNT] = {
    KLY_PROC_TEX_BLADE, KLY_PROC_TEX_BLADE, KLY_PROC_TEX_FLOWER, KLY_PROC_TEX_FLOWER, KLY_PROC_TEX_LEAVES, -1,
    KLY_PROC_TEX_NEEDLES, -1, KLY_PROC_TEX_BARK, -1, KLY_PROC_TEX_BIRCH_BARK,
};

KlyZoneKey kly_terrain_column_hlod_zone(KlyWorld *w, KlyTerrainColumn c, double median) {
    KlyIVec3 cs = kly_world_cell_size(w);
    int32_t cy = (int32_t)floor(median / cs.y);
    KlyZoneKey z = kly_world_zone_at_cell(w, kly_iv3(c.x, cy, c.z));
    if (z) return z;
    KlyZoneKey best = 0;
    int64_t best_d = INT64_MAX, best_y = 0;
    for (uint32_t i = 0, n = kly_world_zone_count(w); i < n; ++i) {
        KlyZoneKey k = kly_world_zone_at(w, i);
        uint32_t nc;
        const KlyIVec3 *cells = kly_world_zone_cells(w, k, &nc);
        for (uint32_t j = 0; j < nc; ++j) {
            if (cells[j].x != c.x || cells[j].z != c.z) continue;
            int64_t d = cells[j].y > cy ? (int64_t)cells[j].y - cy : (int64_t)cy - cells[j].y;
            if (d < best_d || (d == best_d && cells[j].y < best_y)) {
                best = k, best_d = d, best_y = cells[j].y;
            }
        }
    }
    return best;
}

static int u16_cmp(const void *a, const void *b) {
    return (int)*(const uint16_t *)a - (int)*(const uint16_t *)b;
}

static double median_height(const KlyTerrainTileData *d) {
    uint32_t res = d->resolution, step = (res - 1) / 16 ? (res - 1) / 16 : 1;
    uint16_t buf[17 * 17];
    uint32_t n = 0;
    for (uint32_t j = 0; j < res; j += step)
        for (uint32_t i = 0; i < res; i += step) buf[n++] = d->heights[j * res + i];
    qsort(buf, n, sizeof *buf, u16_cmp);
    return d->height_min + (double)buf[n / 2] * ((double)d->height_max - d->height_min) / 65535.0;
}

void kly_terrain_hlod_free(KlyTerrainHlod *h) {
    kly_terrain_mesh_free(&h->terrain);
    kly_terrain_mesh_free(&h->foliage);
    kly_vec_free(&h->models);
    kly_vec_free(&h->foliage_parts);
    memset(h, 0, sizeof *h);
}

bool kly_terrain_hlod_zone(KlyWorld *w, const KlyTerrainSettings *s, const char *root, KlyZoneKey zone,
                           const char *text, size_t len, const KlyTerrainOffsets *offsets, KlyTerrainHlod *out) {
    memset(out, 0, sizeof *out);
    zone = kly_world_zone_resolve(w, zone);
    if (!zone) return false;
    uint32_t L = s->layer_count, F = s->foliage_count;
    for (uint32_t l = 0; l < L; ++l) out->colors[l] = s->layers[l].color;
    for (uint32_t f = 0; f < F; ++f) out->colors[L + f] = s->foliage[f].color;
    out->material_count = L + F;
    KlyIVec3 anchor = kly_world_zone_anchor(w, zone), cs = kly_world_cell_size(w);
    IndexVec groups[KLY_TERRAIN_MAX_LAYERS] = { { 0 } };
    if (root) {
        KlyTerrainColumn local[64], *cols = local;
        uint32_t nc = kly_terrain_zone_columns(w, zone, local, 64);
        if (nc > 64) { /* a large zone */
            cols = KLY_NEW_ARRAY(KlyTerrainColumn, nc);
            kly_terrain_zone_columns(w, zone, cols, nc);
        }
        for (uint32_t i = 0; i < nc; ++i) {
            KlyStrBuf path = { 0 };
            kly_terrain_tile_path(w, root, cols[i], &path);
            KlyTerrainTileData d;
            bool exists;
            if (kly_terrain_tile_read_file(kly_sb_cstr(&path), &d, &exists)) {
                if (d.layer_count == L && kly_terrain_column_hlod_zone(w, cols[i], median_height(&d)) == zone) {
                    uint32_t q = d.resolution - 1, step_log2 = 0;
                    while ((q >> step_log2) > 16) step_log2++;
                    KlyVec3 origin = kly_v3((float)((int64_t)(cols[i].x - anchor.x) * cs.x), (float)(-(int64_t)anchor.y * cs.y),
                                            (float)((int64_t)(cols[i].z - anchor.z) * cs.z));
                    KlyVec2 spacing = kly_v2((float)cs.x / (float)q, (float)cs.z / (float)q);
                    /* the layers' static vertex offsets, as physics has them */
                    float *off = kly_terrain_offsets_layers(offsets) ? KLY_NEW_ARRAY(float, (size_t)d.resolution * d.resolution) : NULL;
                    KlyDVec3 co = kly_dv3((double)cols[i].x * cs.x, 0.0, (double)cols[i].z * cs.z);
                    if (off && !kly_terrain_offset_heights(offsets, &d, spacing, co, off)) {
                        kly_free(off);
                        off = NULL;
                    }
                    mesh_grid(&d, off, spacing, step_log2, origin, &out->terrain, groups);
                    kly_free(off);
                }
                kly_terrain_tile_data_free(&d);
            }
            kly_sb_free(&path);
        }
        if (cols != local) kly_free(cols);
    }
    flush_groups(&out->terrain, groups, L, out->terrain.first_index);
    for (uint32_t l = L; l <= KLY_TERRAIN_MAX_LAYERS; ++l) out->terrain.first_index[l] = out->terrain.indices.len;
    /* foliage marked for HLOD, as low meshes, grouped by type */
    KlyFoliageVec inst = { 0 };
    if (text && F) kly_terrain_foliage_from_zone_text(text, len, s, &inst);
    /* each (shape, variant) card-level mesh made once, when an instance needs it */
    KlyProcMesh shapes[KLY_FOLIAGE_SHAPE_COUNT][KLY_FOLIAGE_VARIANTS];
    bool made[KLY_FOLIAGE_SHAPE_COUNT][KLY_FOLIAGE_VARIANTS] = { { false } };
    KlyVec(uint32_t) by_slot[KLY_PROC_SLOT_COUNT] = { { 0 } };
    for (uint32_t f = 0; f < F; ++f) {
        out->foliage_ranges[f] = out->foliage.indices.len;
        if (!s->foliage[f].hlod) continue;
        if (s->foliage[f].mesh) { /* the model itself, placed by the caller */
            kly_vec_foreach(KlyFoliageInstance, fi, &inst) {
                if (fi->type != f) continue;
                float sc = fi->scale * s->foliage[f].size;
                KlyQuat q = { 0, sinf(fi->yaw * 0.5f), 0, cosf(fi->yaw * 0.5f) };
                kly_vec_push(&out->models, (KlyTerrainHlodModel){ s->foliage[f].mesh, kly_mat4_trs(fi->pos, q, kly_v3(sc, sc, sc)),
                                                                  kly_foliage_instance_pick(fi) });
            }
            continue;
        }
        uint32_t sh = s->foliage[f].shape < KLY_FOLIAGE_SHAPE_COUNT ? s->foliage[f].shape : 0;
        for (uint32_t k = 0; k < KLY_PROC_SLOT_COUNT; ++k) kly_vec_clear(&by_slot[k]);
        kly_vec_foreach(KlyFoliageInstance, fi, &inst) {
            if (fi->type != f) continue;
            uint32_t var = kly_foliage_instance_variant(&s->foliage[f], fi);
            if (!made[sh][var]) {
                foliage_card_mesh((KlyFoliageShape)sh, var, &shapes[sh][var]);
                made[sh][var] = true;
            }
            const KlyProcMesh *sm = &shapes[sh][var];
            float sc = fi->scale * s->foliage[f].size, c = cosf(fi->yaw), sn = sinf(fi->yaw);
            uint32_t base = out->foliage.positions.len;
            kly_vec_foreach(const KlyProcVertex, pv, &sm->verts) {
                KlyVec3 p = pv->pos, n = pv->normal;
                KlyVec3 rp = kly_v3(p.x * c + p.z * sn, p.y, -p.x * sn + p.z * c);
                kly_vec_push(&out->foliage.positions, kly_v3_add(fi->pos, kly_v3_scale(rp, sc)));
                kly_vec_push(&out->foliage.normals, kly_v3(n.x * c + n.z * sn, n.y, -n.x * sn + n.z * c));
                kly_vec_push(&out->foliage.uvs, pv->uv);
            }
            for (uint32_t k = 0; k + 2 < sm->indices.len; k += 3) {
                uint32_t slot = KLY_MIN((uint32_t)sm->verts.data[sm->indices.data[k]].slot, KLY_PROC_SLOT_COUNT - 1u);
                for (int j = 0; j < 3; ++j) kly_vec_push(&by_slot[slot], base + sm->indices.data[k + j]);
            }
        }
        /* a part per slot, in slot order */
        KlyVec4 tint = s->foliage[f].color, stem = kly_foliage_type_stem_color(&s->foliage[f]);
        for (uint32_t k = 0; k < KLY_PROC_SLOT_COUNT; ++k) {
            if (!by_slot[k].len) continue;
            KlyTerrainHlodPart part = { .type = f, .first = out->foliage.indices.len, .count = by_slot[k].len,
                                        .texture = hlod_slot_texture[k], .cutout = hlod_slot_texture[k] >= 0 && k <= KLY_PROC_SLOT_NEEDLE_CARD,
                                        .color = (k == KLY_PROC_SLOT_STEM || k == KLY_PROC_SLOT_BARK || k == KLY_PROC_SLOT_PALE_BARK) ? stem : tint };
            if (k == KLY_PROC_SLOT_FLOWER_CENTRE) part.color = kly_v4(0.95f, 0.6f, 0.12f, 1);
            if (k == KLY_PROC_SLOT_CANOPY || k == KLY_PROC_SLOT_NEEDLE_FILL) /* the masses: darker, untextured */
                part.color = kly_v4(tint.x * 0.72f, tint.y * 0.72f, tint.z * 0.72f, 1);
            part.color.w = 1;
            kly_vec_foreach(uint32_t, i, &by_slot[k]) kly_vec_push(&out->foliage.indices, *i);
            kly_vec_push(&out->foliage_parts, part);
        }
    }
    for (uint32_t k = 0; k < KLY_PROC_SLOT_COUNT; ++k) kly_vec_free(&by_slot[k]);
    for (uint32_t f = F; f <= KLY_TERRAIN_MAX_FOLIAGE; ++f) out->foliage_ranges[f] = out->foliage.indices.len;
    for (uint32_t k = 0; k < KLY_FOLIAGE_SHAPE_COUNT; ++k)
        for (uint32_t v = 0; v < KLY_FOLIAGE_VARIANTS; ++v)
            if (made[k][v]) kly_procgen_mesh_free(&shapes[k][v]);
    kly_vec_free(&inst);
    return out->terrain.indices.len || out->foliage.indices.len || out->models.len;
}

bool kly_foliage_type_is_tree(const KlyFoliageType *f) {
    if (f->mesh) return f->size * KLY_MAX(f->max_scale, f->min_scale) >= 3.0f;
    return f->shape < KLY_FOLIAGE_SHAPE_COUNT && kly_foliage_shape_variants((KlyFoliageShape)f->shape) == KLY_FOLIAGE_VARIANTS;
}

#define CROWD_CELL 12.0f /* metres: crowns of up to 6 m radius meet within a cell's neighbours */

typedef struct CrowdKey {
    int64_t cell;
    uint32_t i;
} CrowdKey;

static int crowd_key_cmp(const void *a, const void *b) {
    const CrowdKey *x = a, *y = b;
    if (x->cell != y->cell) return x->cell < y->cell ? -1 : 1;
    return x->i < y->i ? -1 : x->i > y->i;
}

static int64_t crowd_cell(int64_t cx, int64_t cz) { return (cx + (1ll << 30)) << 32 | (uint32_t)(cz + (1ll << 30)); }

/* A tree's crown: radius and height, metres. */
static void crown_of(const KlyFoliageType *f, const KlyFoliageInstance *in, float *radius, float *height) {
    float h = f->size * in->scale;
    *height = h;
    *radius = KLY_MIN(0.3f * h, 6.0f);
}

void kly_foliage_crowding(const KlyTerrainSettings *s, const KlyFoliageInstance *in, uint32_t n, float *crowd, float *age) {
    CrowdKey *keys = KLY_NEW_ARRAY(CrowdKey, n ? n : 1);
    uint32_t nk = 0;
    for (uint32_t i = 0; i < n; ++i) {
        crowd[i] = 0;
        age[i] = 0.5f;
        if (in[i].type >= s->foliage_count) continue;
        const KlyFoliageType *f = &s->foliage[in[i].type];
        if (!kly_foliage_type_is_tree(f)) continue;
        float range = f->max_scale - f->min_scale;
        if (range > 1e-4f) age[i] = KLY_CLAMP((in[i].scale - f->min_scale) / range, 0.0f, 1.0f);
        keys[nk++] = (CrowdKey){ crowd_cell((int64_t)floorf(in[i].pos.x / CROWD_CELL), (int64_t)floorf(in[i].pos.z / CROWD_CELL)), i };
    }
    if (nk > 1) qsort(keys, nk, sizeof *keys, crowd_key_cmp);
    for (uint32_t k = 0; k < nk; ++k) {
        uint32_t i = keys[k].i;
        const KlyFoliageInstance *a = &in[i];
        float ra, ha;
        crown_of(&s->foliage[a->type], a, &ra, &ha);
        int64_t cx = (int64_t)floorf(a->pos.x / CROWD_CELL), cz = (int64_t)floorf(a->pos.z / CROWD_CELL);
        float sum = 0;
        for (int64_t dx = -1; dx <= 1; ++dx)
            for (int64_t dz = -1; dz <= 1; ++dz) {
                CrowdKey probe = { crowd_cell(cx + dx, cz + dz), 0 };
                /* the first key of that cell */
                uint32_t lo = 0, hi = nk;
                while (lo < hi) {
                    uint32_t mid = (lo + hi) / 2;
                    if (crowd_key_cmp(&keys[mid], &probe) < 0) lo = mid + 1;
                    else hi = mid;
                }
                for (uint32_t m = lo; m < nk && keys[m].cell == probe.cell; ++m) {
                    uint32_t j = keys[m].i;
                    if (j == i) continue;
                    const KlyFoliageInstance *b = &in[j];
                    float rb, hb;
                    crown_of(&s->foliage[b->type], b, &rb, &hb);
                    float ddx = a->pos.x - b->pos.x, ddz = a->pos.z - b->pos.z;
                    float d = sqrtf(ddx * ddx + ddz * ddz), reach = ra + rb;
                    if (d >= reach) continue;
                    float overlap = 1.0f - d / reach;
                    /* a taller neighbour shades and squeezes; a shorter one less */
                    float w = hb >= ha ? 1.0f : KLY_CLAMP(hb / KLY_MAX(ha, 1e-3f), 0.0f, 1.0f) * 0.6f;
                    sum += overlap * w;
                }
            }
        crowd[i] = KLY_CLAMP(sum, 0.0f, 1.0f);
    }
    kly_free(keys);
}

static float srgb_dec(float c) { return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); }
static float srgb_enc(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * powf(c, 1.0f / 2.4f) - 0.055f; }

bool kly_terrain_hlod_part_image(const KlyTerrainHlodPart *p, uint8_t **rgba, uint32_t *width, uint32_t *height) {
    if (p->texture < 0 || p->texture >= KLY_PROC_TEX_COUNT) return false;
    KlyProcImage im;
    if (!kly_procgen_texture((KlyProcTexture)p->texture, TERRAIN_FOLIAGE_TEX_SIZE, TERRAIN_TEX_SEED + (uint32_t)p->texture, false,
                             NULL, &im))
        return false;
    uint32_t n = im.width * im.height;
    uint8_t lut[256];
    for (int i = 0; i < 256; ++i) lut[i] = (uint8_t)lrintf(KLY_CLAMP(srgb_enc(KLY_MIN(2.0f * srgb_dec((float)i / 255.0f), 1.0f)), 0.0f, 1.0f) * 255.0f);
    *rgba = kly_alloc((size_t)n * 4);
    for (uint32_t i = 0; i < n; ++i) {
        const uint8_t *s = im.pixels + (size_t)i * 4;
        uint8_t *d = *rgba + (size_t)i * 4;
        d[0] = lut[s[0]], d[1] = lut[s[1]], d[2] = lut[s[2]], d[3] = s[3];
    }
    *width = im.width;
    *height = im.height;
    kly_procgen_image_free(&im);
    return true;
}
