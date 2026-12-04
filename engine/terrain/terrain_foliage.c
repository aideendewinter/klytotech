/* Foliage: scatter rules over columns, instances stored per zone, and the
 * "foliage" zone section.
 *
 * Scattering walks a jittered grid per rule (cell = 1 / sqrt(density))
 * over the column and draws a fixed number of random values per grid cell
 * from a KlyRng seeded by (world seed, column, rule), so an accepted or
 * rejected candidate never shifts the others. A candidate survives with
 * probability equal to its layer's splat weight, off holes and inside the
 * slope and height limits. Instances belong to the zone owning the cell
 * they stand in. */
#include "terrain_internal.h"

#include "kly/job.h"
#include "kly/rng.h"
#include "kly/world.h"

#include <math.h>
#include <stdlib.h>

/* ---- per-zone storage ---- */

void terrain_foliage_free(KlyTerrain *t) {
    kly_vec_foreach(TerrainFoliageZone, fz, &t->foliage) kly_vec_free(&fz->inst);
    kly_vec_free(&t->foliage);
    kly_map_free(&t->foliage_index);
}

void terrain_foliage_drop(KlyTerrain *t, KlyZoneKey zone) {
    uint64_t i;
    if (!kly_map_get(&t->foliage_index, zone, &i)) return;
    kly_vec_free(&t->foliage.data[i].inst);
    kly_map_remove(&t->foliage_index, zone);
    uint32_t last = t->foliage.len - 1;
    if ((uint32_t)i != last) {
        t->foliage.data[i] = t->foliage.data[last];
        kly_map_set(&t->foliage_index, t->foliage.data[i].zone, i);
    }
    t->foliage.len--;
    t->foliage_rev++;
}

/* Stored precision: centimetres, tenths of a degree, percent. */
static KlyFoliageInstance quantize(KlyFoliageInstance in) {
    KlyFoliageInstance o = in;
    o.pos = kly_v3(roundf(in.pos.x * 100.0f) / 100.0f, roundf(in.pos.y * 100.0f) / 100.0f, roundf(in.pos.z * 100.0f) / 100.0f);
    float deg = in.yaw * (180.0f / KLY_PI);
    deg = fmodf(deg, 360.0f);
    if (deg < 0) deg += 360.0f;
    int32_t tenth = (int32_t)lrintf(deg * 10.0f) % 3600;
    o.yaw = (float)tenth / 10.0f * (KLY_PI / 180.0f);
    o.scale = (float)lrintf(in.scale * 100.0f) / 100.0f;
    return o;
}

void kly_terrain_set_foliage(KlyTerrain *t, KlyZoneKey zone, const KlyFoliageInstance *inst, uint32_t count) {
    terrain_foliage_drop(t, zone);
    t->foliage_rev++;
    if (!count) return;
    TerrainFoliageZone fz = { .zone = zone };
    kly_vec_reserve(&fz.inst, count);
    for (uint32_t i = 0; i < count; ++i) kly_vec_push(&fz.inst, quantize(inst[i]));
    kly_map_set(&t->foliage_index, zone, t->foliage.len);
    kly_vec_push(&t->foliage, fz);
}

/* The offset surface's height under every stored instance, in storage
 * order (NaN where no resident tile is under it). */
float *terrain_foliage_surface(const KlyTerrain *t) {
    size_t n = 0;
    kly_vec_foreach(TerrainFoliageZone, fz, &t->foliage) n += fz->inst.len;
    if (!n || !t->world) return NULL;
    float *h = KLY_NEW_ARRAY(float, n);
    size_t k = 0;
    kly_vec_foreach(TerrainFoliageZone, fz, &t->foliage) {
        KlyDVec3 zo = kly_world_cell_origin(t->world, kly_world_zone_anchor(t->world, fz->zone));
        kly_vec_foreach(KlyFoliageInstance, fi, &fz->inst) {
            float s;
            h[k++] = kly_terrain_surface_height_at(t, zo.x + fi->pos.x, zo.z + fi->pos.z, &s) ? s : NAN;
        }
    }
    return h;
}

void terrain_foliage_follow(KlyTerrain *t, const float *before) {
    float *after = before ? terrain_foliage_surface(t) : NULL;
    if (!after) return;
    size_t k = 0;
    kly_vec_foreach(TerrainFoliageZone, fz, &t->foliage) kly_vec_foreach(KlyFoliageInstance, fi, &fz->inst) {
        float d = after[k] - before[k];
        k++;
        if (!isfinite(d) || d == 0.0f) continue; /* not resident, or not moved */
        KlyFoliageInstance q = *fi;
        q.pos.y += d;
        *fi = quantize(q);
    }
    t->foliage_rev++;
    kly_free(after);
}

const KlyFoliageInstance *kly_terrain_foliage(const KlyTerrain *t, KlyZoneKey zone, uint32_t *count) {
    uint64_t i;
    if (!kly_map_get(&t->foliage_index, zone, &i)) {
        if (count) *count = 0;
        return NULL;
    }
    if (count) *count = t->foliage.data[i].inst.len;
    return t->foliage.data[i].inst.data;
}

static int key_cmp(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

uint32_t kly_terrain_foliage_zones(const KlyTerrain *t, KlyZoneKey *out, uint32_t cap) {
    uint32_t n = t->foliage.len;
    if (!out || !cap) return n;
    KlyZoneKey *keys = KLY_NEW_ARRAY(KlyZoneKey, n ? n : 1);
    for (uint32_t i = 0; i < n; ++i) keys[i] = t->foliage.data[i].zone;
    qsort(keys, n, sizeof *keys, key_cmp);
    memcpy(out, keys, sizeof *keys * KLY_MIN(n, cap));
    kly_free(keys);
    return n;
}

uint32_t kly_terrain_foliage_revision(const KlyTerrain *t) { return t->foliage_rev; }

/* ---- scattering ---- */

/* Cosine of an angle in degrees from + - * / only (Taylor series in double
 * after reduction to [0, 180]), so slope limits are the same bits whatever
 * the platform's libm: scattered foliage is saved in files. */
static float cos_deg(float deg) {
    double x = fmod(fabs((double)deg), 360.0);
    if (x > 180.0) x = 360.0 - x;
    double r = x * (3.14159265358979323846 / 180.0), r2 = r * r, term = 1.0, sum = 1.0;
    for (int k = 1; k <= 16; ++k) {
        term *= -r2 / (double)((2 * k - 1) * (2 * k));
        sum += term;
    }
    return (float)sum;
}

static float splat_weight(const KlyTerrainTileData *d, uint32_t layer, double li, double lj) {
    uint32_t res = d->resolution, L = d->layer_count;
    uint32_t i = (uint32_t)KLY_MIN(li, (double)(res - 2)), j = (uint32_t)KLY_MIN(lj, (double)(res - 2));
    float fx = (float)(li - i), fz = (float)(lj - j);
    float a = d->splat[((size_t)j * res + i) * L + layer], b = d->splat[((size_t)j * res + i + 1) * L + layer];
    float c = d->splat[((size_t)(j + 1) * res + i) * L + layer], e = d->splat[((size_t)(j + 1) * res + i + 1) * L + layer];
    float ab = a + (b - a) * fx, ce = c + (e - c) * fx;
    return (ab + (ce - ab) * fz) / 255.0f;
}

/* The offset surface's normal from central differences. */
static KlyVec3 surface_normal(const KlyTerrain *t, double x, double z, float hc) {
    if (!kly_terrain_offsets_layers(t->offsets)) return kly_terrain_normal_at(t, x, z);
    float hl, hr, hd, hu;
    if (!kly_terrain_surface_height_at(t, x - t->sx, z, &hl)) hl = hc;
    if (!kly_terrain_surface_height_at(t, x + t->sx, z, &hr)) hr = hc;
    if (!kly_terrain_surface_height_at(t, x, z - t->sz, &hd)) hd = hc;
    if (!kly_terrain_surface_height_at(t, x, z + t->sz, &hu)) hu = hc;
    return kly_v3_norm(kly_v3((float)(-(hr - hl) / (2 * t->sx)), 1.0f, (float)(-(hu - hd) / (2 * t->sz))));
}

void kly_terrain_scatter_column(const KlyTerrain *t, KlyTerrainColumn c, KlyFoliageVec *out) {
    const KlyTerrainTile *tile = kly_terrain_tile(t, c);
    if (!tile) return;
    const KlyTerrainTileData *d = &tile->data;
    KlyDVec3 o = kly_terrain_column_origin(t, c);
    uint64_t seed = kly_hash_combine(t->world ? kly_world_seed(t->world) : 0, kly_terrain_column_key(c));
    for (uint32_t f = 0; f < t->s.foliage_count; ++f) {
        const KlyFoliageType *ft = &t->s.foliage[f];
        if (!(ft->density > 0)) continue;
        double g = 1.0 / sqrt((double)ft->density);
        uint32_t nx = (uint32_t)ceil(t->tile_x / g), nz = (uint32_t)ceil(t->tile_z / g);
        KlyRng rng = kly_rng_seed(kly_hash_combine(seed, kly_hash_cstr(ft->name)), f);
        float cos_min = cos_deg(ft->max_slope_deg), cos_max = cos_deg(ft->min_slope_deg);
        for (uint32_t gj = 0; gj < nz; ++gj)
            for (uint32_t gi = 0; gi < nx; ++gi) {
                /* five draws per cell, always */
                float r0 = kly_rng_f32(&rng), r1 = kly_rng_f32(&rng), r2 = kly_rng_f32(&rng);
                float r3 = kly_rng_f32(&rng), r4 = kly_rng_f32(&rng);
                double px = ((double)gi + r0) * g, pz = ((double)gj + r1) * g;
                if (px >= t->tile_x || pz >= t->tile_z) continue;
                if (r2 >= splat_weight(d, ft->layer, px / t->sx, pz / t->sz)) continue;
                double wx = o.x + px, wz = o.z + pz;
                /* on the offset surface (the layers' static vertex offsets), like physics */
                float h;
                if (!kly_terrain_surface_height_at(t, wx, wz, &h) || kly_terrain_hole_at(t, wx, wz)) continue;
                if (h < ft->min_height || h > ft->max_height) continue;
                KlyVec3 n = surface_normal(t, wx, wz, h);
                if (n.y < cos_min - 1e-6f || n.y > cos_max + 1e-6f) continue;
                KlyFoliageInstance fi = {
                    .pos = kly_v3((float)px, h, (float)pz),
                    .yaw = r3 * 2.0f * KLY_PI,
                    /* trees: mostly mature, a tail of young ones */
                    .scale = ft->min_scale + (ft->max_scale - ft->min_scale) *
                                                 (kly_foliage_shape_is_tree((KlyFoliageShape)ft->shape) && !ft->mesh
                                                      ? 1.0f - (1.0f - r4) * (1.0f - r4)
                                                      : r4),
                    .type = f,
                };
                kly_vec_push(out, fi);
            }
    }
}

/* Columns scattered once each, on workers when there are any: every
 * column's instances land in their own vector, so the order of the
 * workers never shows. */
typedef struct ScatterJob {
    const KlyTerrain *t;
    const KlyTerrainColumn *cols;
    KlyFoliageVec *out;
} ScatterJob;

static void scatter_range(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    (void)chunk;
    ScatterJob *j = ctx;
    for (uint32_t i = begin; i < end; ++i) kly_terrain_scatter_column(j->t, j->cols[i], &j->out[i]);
}

/* A zone's scattered instances (from the column results), its pinned ones
 * kept after them; scattered instances of a type with a clearance too
 * close to a pinned one are dropped. Returns the scattered count. */
static uint32_t zone_gather(KlyTerrain *t, KlyZoneKey zone, const KlyTerrainColumn *cols, const KlyFoliageVec *res,
                            uint32_t ncols) {
    KlyWorld *w = t->world;
    KlyIVec3 anchor = kly_world_zone_anchor(w, zone), cs = kly_world_cell_size(w);
    KlyDVec3 zo = kly_world_cell_origin(w, anchor);
    KlyTerrainColumn local[64], *mine_cols = local;
    uint32_t nc = kly_terrain_zone_columns(w, zone, local, 64);
    if (nc > 64) { /* a large zone */
        mine_cols = KLY_NEW_ARRAY(KlyTerrainColumn, nc);
        kly_terrain_zone_columns(w, zone, mine_cols, nc);
    }
    KlyFoliageVec pinned = { 0 }, mine = { 0 };
    uint32_t have;
    const KlyFoliageInstance *old = kly_terrain_foliage(t, zone, &have);
    for (uint32_t i = 0; i < have; ++i)
        if (old[i].pinned && old[i].type < t->s.foliage_count) kly_vec_push(&pinned, old[i]);
    for (uint32_t i = 0; i < nc; ++i) {
        uint32_t k = 0; /* the column's results (both lists are sorted by key) */
        while (k < ncols && !kly_terrain_column_eq(cols[k], mine_cols[i])) k++;
        if (k == ncols) continue;
        KlyDVec3 co = kly_terrain_column_origin(t, mine_cols[i]);
        kly_vec_foreach(const KlyFoliageInstance, fi, &res[k]) {
            double wx = co.x + fi->pos.x, wy = fi->pos.y, wz = co.z + fi->pos.z;
            /* the zone of the cell it stands in; below a column's lowest
             * zone or above its highest (a hollow under the ground floor),
             * the column's nearest, as for the column's HLOD */
            KlyIVec3 cell = kly_iv3(mine_cols[i].x, (int32_t)floor(wy / cs.y), mine_cols[i].z);
            KlyZoneKey at = kly_world_zone_at_cell(w, cell);
            if (!at) at = kly_terrain_column_hlod_zone(w, mine_cols[i], wy);
            if (at != zone) continue;
            KlyFoliageInstance z = *fi;
            z.pos = kly_v3((float)(wx - zo.x), (float)(wy - zo.y), (float)(wz - zo.z));
            float clear = t->s.foliage[z.type].clearance;
            bool crowded = false;
            for (uint32_t p = 0; clear > 0 && p < pinned.len && !crowded; ++p) {
                float dx = z.pos.x - pinned.data[p].pos.x, dz = z.pos.z - pinned.data[p].pos.z;
                crowded = dx * dx + dz * dz < clear * clear;
            }
            if (!crowded) kly_vec_push(&mine, z);
        }
    }
    if (mine_cols != local) kly_free(mine_cols);
    uint32_t n = mine.len;
    kly_vec_foreach(const KlyFoliageInstance, p, &pinned) kly_vec_push(&mine, *p);
    kly_terrain_set_foliage(t, zone, mine.data, mine.len);
    kly_vec_free(&pinned);
    kly_vec_free(&mine);
    return n;
}

uint32_t kly_terrain_scatter_zones(KlyTerrain *t, const KlyZoneKey *zones, uint32_t count, KlyJobSystem *js) {
    KlyWorld *w = t->world;
    if (!w || !count) return 0;
    /* every column of the zones, sorted by key, once */
    KlyVec(uint64_t) keys = { 0 };
    KlyVec(KlyZoneKey) real = { 0 };
    for (uint32_t z = 0; z < count; ++z) {
        KlyZoneKey zone = kly_world_zone_resolve(w, zones[z]);
        if (!zone) continue;
        kly_vec_push(&real, zone);
        uint32_t nc = kly_terrain_zone_columns(w, zone, NULL, 0);
        KlyTerrainColumn *cols = KLY_NEW_ARRAY(KlyTerrainColumn, nc ? nc : 1);
        kly_terrain_zone_columns(w, zone, cols, nc);
        for (uint32_t i = 0; i < nc; ++i) {
            uint64_t k = kly_terrain_column_key(cols[i]);
            bool dup = false;
            kly_vec_foreach(uint64_t, e, &keys) dup |= *e == k;
            if (!dup) kly_vec_push(&keys, k);
        }
        kly_free(cols);
    }
    qsort(keys.data, keys.len, sizeof *keys.data, key_cmp);
    uint32_t ncols = keys.len;
    KlyTerrainColumn *cols = KLY_NEW_ARRAY(KlyTerrainColumn, ncols ? ncols : 1);
    for (uint32_t i = 0; i < ncols; ++i) cols[i] = kly_terrain_column_of_key(keys.data[i]);
    KlyFoliageVec *res = KLY_NEW_ARRAY(KlyFoliageVec, ncols ? ncols : 1);
    ScatterJob job = { t, cols, res };
    if (js && ncols > 1) kly_job_parallel_for(js, ncols, 1, scatter_range, &job);
    else scatter_range(&job, 0, ncols, 0);
    uint32_t total = 0;
    kly_vec_foreach(KlyZoneKey, z, &real) total += zone_gather(t, *z, cols, res, ncols);
    for (uint32_t i = 0; i < ncols; ++i) kly_vec_free(&res[i]);
    kly_free(res);
    kly_free(cols);
    kly_vec_free(&keys);
    kly_vec_free(&real);
    return total;
}

uint32_t kly_terrain_scatter_zone(KlyTerrain *t, KlyZoneKey zone) { return kly_terrain_scatter_zones(t, &zone, 1, NULL); }

/* ---- the zone section ---- */

void kly_terrain_foliage_write(const KlyFoliageInstance *inst, uint32_t count, const KlyTerrainSettings *s, KlyKdlDoc *doc,
                               KlyKdlNode *section) {
    if (!count) return;
    KlyKdlNode *root = kly_kdl_add(doc, section, "foliage");
    kly_kdl_prop(doc, root, "version", kly_kdl_int(1));
    for (uint32_t f = 0; f < s->foliage_count; ++f) {
        KlyKdlNode *tn = NULL;
        for (uint32_t i = 0; i < count; ++i) {
            if (inst[i].type != f) continue;
            if (!tn) {
                tn = kly_kdl_add(doc, root, "type");
                kly_kdl_arg(doc, tn, kly_kdl_str(doc, s->foliage[f].name));
            }
            KlyFoliageInstance q = quantize(inst[i]);
            KlyKdlNode *n = kly_kdl_add(doc, tn, q.pinned ? "p" : "i");
            kly_kdl_arg(doc, n, kly_kdl_int(lrintf(q.pos.x * 100.0f)));
            kly_kdl_arg(doc, n, kly_kdl_int(lrintf(q.pos.y * 100.0f)));
            kly_kdl_arg(doc, n, kly_kdl_int(lrintf(q.pos.z * 100.0f)));
            kly_kdl_arg(doc, n, kly_kdl_int(lrintf(q.yaw * (1800.0f / KLY_PI)) % 3600));
            kly_kdl_arg(doc, n, kly_kdl_int(lrintf(q.scale * 100.0f)));
        }
    }
}

bool kly_terrain_foliage_read(const KlyKdlNode *section, const KlyTerrainSettings *s, KlyFoliageVec *out, KlyStrBuf *err) {
    const KlyKdlNode *root = kly_kdl_child(section, "foliage");
    if (!root) return true;
    int64_t version = kly_kdl_as_int(kly_kdl_get_prop(root, "version"), 0);
    if (version != 1) {
        if (err) kly_sb_appendf(err, "line %u: foliage version %lld is not supported\n", root->line, (long long)version);
        return false;
    }
    kly_kdl_foreach_child(root, tn) {
        if (strcmp(tn->name, "type") != 0) continue;
        const char *name = kly_kdl_as_str(kly_kdl_get_arg(tn, 0), "");
        uint32_t f = UINT32_MAX;
        for (uint32_t k = 0; k < s->foliage_count; ++k)
            if (strcmp(s->foliage[k].name, name) == 0) f = k;
        if (f == UINT32_MAX) {
            kly_log_warn("foliage: unknown type \"%s\" (line %u) skipped", name, tn->line);
            continue;
        }
        kly_kdl_foreach_child(tn, n) {
            bool pinned = strcmp(n->name, "p") == 0;
            if (strcmp(n->name, "i") != 0 && !pinned) continue;
            if (n->arg_count != 5) {
                if (err) kly_sb_appendf(err, "line %u: a foliage instance needs 5 values\n", n->line);
                return false;
            }
            int64_t v[5];
            for (uint32_t k = 0; k < 5; ++k) v[k] = kly_kdl_as_int(kly_kdl_get_arg(n, k), 0);
            KlyFoliageInstance fi = {
                .pos = kly_v3((float)v[0] / 100.0f, (float)v[1] / 100.0f, (float)v[2] / 100.0f),
                .yaw = (float)v[3] / 10.0f * (KLY_PI / 180.0f),
                .scale = (float)v[4] / 100.0f,
                .type = f,
                .pinned = pinned,
            };
            kly_vec_push(out, fi);
        }
    }
    return true;
}

bool kly_terrain_foliage_from_zone_text(const char *text, size_t len, const KlyTerrainSettings *s, KlyFoliageVec *out) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    bool ok = kly_kdl_parse(&doc, (KlyStr){ text, len });
    if (ok)
        kly_kdl_foreach_child(&doc.root, n) {
            if (strcmp(n->name, "section") != 0 || strcmp(kly_kdl_as_str(kly_kdl_get_arg(n, 0), ""), "foliage") != 0) continue;
            ok = kly_terrain_foliage_read(n, s, out, NULL);
        }
    kly_kdl_free(&doc);
    return ok;
}

static void section_write(void *user, KlyWorld *w, KlyZoneKey zone, KlyKdlDoc *doc, KlyKdlNode *node) {
    const KlyTerrainSectionHook *h = user;
    KlyTerrain *t = h->lookup(h->user, w);
    if (!t) return;
    uint32_t n;
    const KlyFoliageInstance *inst = kly_terrain_foliage(t, zone, &n);
    kly_terrain_foliage_write(inst, n, &t->s, doc, node);
}

static bool section_read(void *user, KlyWorld *w, KlyZoneKey zone, const KlyKdlNode *node, KlyStrBuf *err) {
    const KlyTerrainSectionHook *h = user;
    KlyTerrain *t = h->lookup(h->user, w);
    if (!t) return true;
    KlyFoliageVec v = { 0 };
    bool ok = kly_terrain_foliage_read(node, &t->s, &v, err);
    if (ok) kly_terrain_set_foliage(t, zone, v.data, v.len);
    kly_vec_free(&v);
    return ok;
}

/* A zone read that failed after this section: the zone has no foliage. */
static void section_discard(void *user, KlyWorld *w, KlyZoneKey zone) {
    const KlyTerrainSectionHook *h = user;
    KlyTerrain *t = h->lookup(h->user, w);
    if (t) kly_terrain_set_foliage(t, zone, NULL, 0);
}

bool kly_terrain_register_foliage_section(KlyProject *p, const KlyTerrainSectionHook *hook) {
    return kly_project_register_zone_section(p, &(KlyZoneSectionDesc){
        .name = "foliage", .write = section_write, .read = section_read, .user = (void *)hook,
        .discard = section_discard });
}

bool kly_terrain_foliage_sways(const KlyTerrain *t) {
    if (!t || t->s.wind.strength <= 0 || !t->foliage.len) return false;
    for (uint32_t f = 0; f < t->s.foliage_count; ++f)
        if (kly_foliage_type_wind(&t->s.foliage[f]) > 0) return true;
    return false;
}
