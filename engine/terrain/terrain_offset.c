/* Static vertex offsets of the layer materials on the CPU (kly/terrain.h
 * "static vertex offsets"): the offset surface physics, foliage placement
 * and HLOD meshes use. A tile's offsets are a pure function of its own
 * samples, its column and the offsets' functions, so they never depend on
 * which neighbours are resident or in what order tiles arrived. */
#include "terrain_internal.h"

#include "kly/thread.h"

#include <math.h>

struct KlyTerrainOffsets {
    KlyTerrainOffsetsDesc d;
    _Atomic uint32_t refs;
};

KlyTerrainOffsets *kly_terrain_offsets_create(const KlyTerrainOffsetsDesc *d) {
    KlyTerrainOffsets *o = KLY_NEW(KlyTerrainOffsets);
    o->d = *d;
    atomic_store(&o->refs, 1);
    return o;
}

KlyTerrainOffsets *kly_terrain_offsets_retain(KlyTerrainOffsets *o) {
    if (o) atomic_fetch_add(&o->refs, 1);
    return o;
}

void kly_terrain_offsets_release(KlyTerrainOffsets *o) {
    if (!o || atomic_fetch_sub(&o->refs, 1) != 1) return;
    if (o->d.free_user) o->d.free_user(o->d.user);
    kly_free(o);
}

uint64_t kly_terrain_offsets_key(const KlyTerrainOffsets *o) { return o ? o->d.key : 0; }
uint32_t kly_terrain_offsets_layers(const KlyTerrainOffsets *o) { return o && o->d.eval ? o->d.layers : 0; }

static float wrap_world(double v) { return (float)(v - floor(v / 4096.0) * 4096.0); }

bool kly_terrain_offset_heights(const KlyTerrainOffsets *o, const KlyTerrainTileData *d, KlyVec2 spacing,
                                KlyDVec3 origin, float *out) {
    uint32_t res = d->resolution, q = res - 1, L = d->layer_count;
    size_t n = (size_t)res * res;
    memset(out, 0, sizeof(float) * n);
    uint32_t layers = kly_terrain_offsets_layers(o);
    for (uint32_t l = L; l < 32; ++l) layers &= ~(1u << l);
    if (!layers) return false;
    double range = (double)d->height_max - (double)d->height_min;
    float *h = KLY_NEW_ARRAY(float, n);
    for (size_t i = 0; i < n; ++i) h[i] = (float)((double)d->height_min + (double)d->heights[i] * range / 65535.0);
    KlyTerrainOffsetPoint *pts = KLY_NEW_ARRAY(KlyTerrainOffsetPoint, n);
    float size_x = spacing.x * (float)q, size_z = spacing.y * (float)q;
    for (uint32_t j = 0; j < res; ++j)
        for (uint32_t i = 0; i < res; ++i) {
            size_t k = (size_t)j * res + i;
            KlyVec3 local = kly_v3((float)i * spacing.x, h[k], (float)j * spacing.y);
            /* central differences inside the tile; none across its border,
             * so a sample shared with a neighbour has the same normal there */
            float dx = i == 0 || i == q ? 0.0f : (h[k + 1] - h[k - 1]) / (2.0f * spacing.x);
            float dz = j == 0 || j == q ? 0.0f : (h[k + res] - h[k - res]) / (2.0f * spacing.y);
            KlyTerrainOffsetPoint *p = &pts[k];
            p->local = local;
            p->world = kly_v3(wrap_world(origin.x + (double)i * spacing.x), wrap_world(origin.y + (double)h[k]),
                              wrap_world(origin.z + (double)j * spacing.y));
            p->normal = kly_v3_norm(kly_v3(-dx, 1.0f, -dz));
            p->uv = kly_v2(local.x / size_x, local.z / size_z);
        }
    KlyVec3 *off = KLY_NEW_ARRAY(KlyVec3, n);
    bool any = false;
    for (uint32_t l = 0; l < L; ++l) {
        if (!(layers & (1u << l))) continue;
        if (!o->d.eval(o->d.user, l, pts, (uint32_t)n, off)) continue;
        any = true;
        /* the layer's share at the sample, as the GPU pass weights it */
        for (size_t k = 0; k < n; ++k) {
            uint8_t w = d->splat[k * L + l];
            if (w && isfinite(off[k].y)) out[k] += ((float)w / 255.0f) * off[k].y; /* NaN (pow of a negative base) moves nothing */
        }
    }
    kly_free(off);
    kly_free(pts);
    kly_free(h);
    return any;
}

/* ---- the terrain's ---- */

void kly_terrain_set_offsets(KlyTerrain *t, KlyTerrainOffsets *o) {
    if (o == t->offsets) return;
    /* stored foliage keeps its height above the surface */
    float *before = terrain_foliage_surface(t);
    kly_terrain_offsets_retain(o);
    kly_terrain_offsets_release(t->offsets);
    t->offsets = o;
    t->offsets_gen++;
    t->foliage_rev++;
    terrain_foliage_follow(t, before);
    kly_free(before);
    /* bodies follow at once, in column order */
    kly_terrain_sync_physics(t);
}

KlyTerrainOffsets *kly_terrain_offsets(const KlyTerrain *t) { return t->offsets; }

const float *terrain_tile_offsets(const KlyTerrain *t, KlyTerrainTile *tile) {
    if (!kly_terrain_offsets_layers(t->offsets)) return NULL;
    KlyTerrain *mt = (KlyTerrain *)t;
    kly_mutex_lock(&mt->offsets_lock);
    if (!tile->off_y || tile->off_rev != tile->revision || tile->off_gen != t->offsets_gen) {
        if (!tile->off_y) tile->off_y = KLY_NEW_ARRAY(float, (size_t)t->res * t->res);
        tile->off_any = kly_terrain_offset_heights(t->offsets, &tile->data, kly_terrain_spacing(t),
                                                   kly_terrain_column_origin(t, tile->data.column), tile->off_y);
        tile->off_rev = tile->revision;
        tile->off_gen = t->offsets_gen;
    }
    const float *r = tile->off_any ? tile->off_y : NULL;
    kly_mutex_unlock(&mt->offsets_lock);
    return r;
}

bool terrain_surface_sample(const KlyTerrain *t, int64_t gx, int64_t gz, float *out) {
    uint32_t l;
    KlyTerrainTile *tile = terrain_find_sample(t, gx, gz, &l);
    if (!tile) return false;
    const float *off = terrain_tile_offsets(t, tile);
    *out = kly_terrain_dequantize(&t->s, tile->data.heights[l]) + (off ? off[l] : 0.0f);
    return true;
}

bool kly_terrain_height_at(const KlyTerrain *t, double x, double z, float *out) {
    return kly_terrain_surface_height_at(t, x, z, out);
}

bool kly_terrain_surface_height_at(const KlyTerrain *t, double x, double z, float *out) {
    float h;
    if (!kly_terrain_sculpted_height_at(t, x, z, &h)) return false;
    double px = x / t->sx, pz = z / t->sz;
    int64_t ix = (int64_t)floor(px), iz = (int64_t)floor(pz);
    /* the tile of the quad: its four samples are all in it */
    KlyTerrainColumn c = kly_terrain_column((int32_t)terrain_floordiv(ix, t->q), (int32_t)terrain_floordiv(iz, t->q));
    KlyTerrainTile *tile = kly_terrain_tile(t, c);
    const float *off = tile ? terrain_tile_offsets(t, tile) : NULL;
    if (off) {
        uint32_t i = (uint32_t)(ix - (int64_t)c.x * t->q), j = (uint32_t)(iz - (int64_t)c.z * t->q);
        float fx = (float)(px - (double)ix), fz = (float)(pz - (double)iz);
        const float *o0 = off + (size_t)j * t->res + i, *o2 = o0 + t->res;
        float o[4] = { o0[0], o0[1], o2[0], o2[1] };
        h += fz > fx ? o[0] + fz * (o[2] - o[0]) + fx * (o[3] - o[2]) : o[0] + fx * (o[1] - o[0]) + fz * (o[3] - o[1]);
    }
    if (out) *out = h;
    return true;
}
