/* Terrain of a world: settings, columns, resident tiles, sample access
 * across seams, editing limits, streaming references, saving, raycasts. */
#include "terrain_internal.h"

#include "kly/fs.h"
#include "kly/world.h"

#include <stdio.h>
#include <stdlib.h>

/* ---- columns ---- */

uint64_t kly_terrain_column_key(KlyTerrainColumn c) {
    return ((uint64_t)((uint32_t)c.z ^ 0x80000000u) << 32) | (uint64_t)((uint32_t)c.x ^ 0x80000000u);
}

KlyTerrainColumn kly_terrain_column_of_key(uint64_t key) {
    return kly_terrain_column((int32_t)((uint32_t)key ^ 0x80000000u), (int32_t)((uint32_t)(key >> 32) ^ 0x80000000u));
}

static void fmt_coord(char axis, int32_t v, KlyStrBuf *sb) {
    int64_t a = v < 0 ? -(int64_t)v : v;
    kly_sb_appendf(sb, "%c%c%04lld", axis, v < 0 ? '-' : '+', (long long)a);
}

void kly_terrain_column_format(KlyTerrainColumn c, char *buf, size_t cap) {
    KlyStrBuf sb = { 0 };
    fmt_coord('x', c.x, &sb);
    kly_sb_append_char(&sb, '.');
    fmt_coord('z', c.z, &sb);
    snprintf(buf, cap, "%s", kly_sb_cstr(&sb));
    kly_sb_free(&sb);
}

/* One canonical coordinate: axis, sign, >= 4 digits, no needless zeros,
 * no "-0000". Advances *p. */
static bool parse_coord(const char **p, const char *end, char axis, int32_t *out) {
    const char *s = *p;
    if (end - s < 6 || s[0] != axis || (s[1] != '+' && s[1] != '-')) return false;
    bool neg = s[1] == '-';
    const char *d = s + 2;
    const char *e = d;
    while (e < end && *e >= '0' && *e <= '9') e++;
    size_t n = (size_t)(e - d);
    if (n < 4 || n > 10 || (n > 4 && d[0] == '0')) return false;
    int64_t v = 0;
    for (const char *c = d; c < e; ++c) v = v * 10 + (*c - '0');
    if (neg && v == 0) return false;
    if (neg) v = -v;
    if (v < INT32_MIN || v > INT32_MAX) return false;
    *out = (int32_t)v;
    *p = e;
    return true;
}

bool kly_terrain_column_parse(KlyStr s, KlyTerrainColumn *out) {
    const char *p = s.ptr, *end = s.ptr + s.len;
    KlyTerrainColumn c;
    if (!parse_coord(&p, end, 'x', &c.x) || p >= end || *p++ != '.' || !parse_coord(&p, end, 'z', &c.z) || p != end)
        return false;
    if (out) *out = c;
    return true;
}

/* ---- settings ---- */

static void layer_set(KlyTerrainLayer *l, const char *name, float r, float g, float b, float detail, KlyTerrainStyle style) {
    memset(l, 0, sizeof *l);
    snprintf(l->name, sizeof l->name, "%s", name);
    l->color = kly_v4(r, g, b, 1.0f);
    l->detail = detail;
    l->style = style;
}

KlyTerrainSettings kly_terrain_settings_default(void) {
    KlyTerrainSettings s;
    memset(&s, 0, sizeof s);
    s.resolution = KLY_TERRAIN_DEFAULT_RESOLUTION;
    s.height_min = -256.0f;
    s.height_max = 768.0f;
    s.layer_count = 4;
    layer_set(&s.layers[0], "grass", 0.20f, 0.36f, 0.10f, 0.35f, KLY_TERRAIN_STYLE_GRASS);
    layer_set(&s.layers[1], "dirt", 0.36f, 0.26f, 0.16f, 0.30f, KLY_TERRAIN_STYLE_DIRT);
    layer_set(&s.layers[2], "rock", 0.42f, 0.41f, 0.40f, 0.50f, KLY_TERRAIN_STYLE_ROCK);
    layer_set(&s.layers[3], "sand", 0.74f, 0.66f, 0.46f, 0.20f, KLY_TERRAIN_STYLE_SAND);
    s.wind = (KlyTerrainWind){ 1.0f, 0.0f };
    return s;
}

static bool res_valid(uint32_t r) {
    if (r < KLY_TERRAIN_MIN_RESOLUTION || r > KLY_TERRAIN_MAX_RESOLUTION) return false;
    uint32_t q = r - 1;
    return (q & (q - 1)) == 0;
}

bool kly_terrain_settings_valid(const KlyTerrainSettings *s, KlyStrBuf *err) {
    if (!res_valid(s->resolution)) {
        if (err) kly_sb_appendf(err, "resolution %u is not 2^n + 1 in [17, 1025]", s->resolution);
        return false;
    }
    if (!(s->height_max > s->height_min) || !isfinite(s->height_min) || !isfinite(s->height_max)) {
        if (err) kly_sb_appendf(err, "height range %g..%g is empty", (double)s->height_min, (double)s->height_max);
        return false;
    }
    if (s->layer_count < 1 || s->layer_count > KLY_TERRAIN_MAX_LAYERS) {
        if (err) kly_sb_appendf(err, "%u splat layers (1..%u)", s->layer_count, KLY_TERRAIN_MAX_LAYERS);
        return false;
    }
    if (s->foliage_count > KLY_TERRAIN_MAX_FOLIAGE) {
        if (err) kly_sb_appendf(err, "%u foliage types (at most %u)", s->foliage_count, KLY_TERRAIN_MAX_FOLIAGE);
        return false;
    }
    for (uint32_t i = 0; i < s->foliage_count; ++i) {
        const KlyFoliageType *f = &s->foliage[i];
        if (f->layer >= s->layer_count || !(f->density >= 0) || f->density > 100 || f->shape >= KLY_FOLIAGE_SHAPE_COUNT ||
            !(f->min_scale > 0) || f->max_scale < f->min_scale || !(f->size > 0) || !(f->lod_distance[0] >= 0) ||
            !(f->lod_distance[1] >= 0) || !(f->max_distance >= 0) || !(f->wind > -1e9f) || !(f->clearance >= 0) ||
            f->clearance > 1e4f) {
            if (err) kly_sb_appendf(err, "foliage \"%s\" is invalid", f->name);
            return false;
        }
    }
    for (uint32_t i = 0; i < s->layer_count; ++i)
        if (s->layers[i].style >= KLY_TERRAIN_STYLE_COUNT) {
            if (err) kly_sb_appendf(err, "layer \"%s\" has no style %u", s->layers[i].name, s->layers[i].style);
            return false;
        }
    if (!(s->wind.strength >= 0) || !(s->wind.strength <= 100) || !(fabsf(s->wind.direction_deg) <= 1e6f)) {
        if (err) kly_sb_appendf(err, "wind strength %g is invalid", (double)s->wind.strength);
        return false;
    }
    return true;
}

/* Floats are written through their shortest float text, so 0.22f reads
 * "0.22" rather than its exact double expansion. */
static KlyKdlValue fval(float f) {
    char buf[48];
    kly_format_float(f, buf, sizeof buf);
    return kly_kdl_float(strtod(buf, NULL));
}

static void color_node(KlyKdlDoc *doc, KlyKdlNode *parent, KlyVec4 c) {
    KlyKdlNode *n = kly_kdl_add(doc, parent, "color");
    kly_kdl_arg(doc, n, fval(c.x));
    kly_kdl_arg(doc, n, fval(c.y));
    kly_kdl_arg(doc, n, fval(c.z));
    kly_kdl_arg(doc, n, fval(c.w));
}

static void stem_node(KlyKdlDoc *doc, KlyKdlNode *parent, KlyVec4 c) {
    KlyKdlNode *n = kly_kdl_add(doc, parent, "stem-color");
    kly_kdl_arg(doc, n, fval(c.x));
    kly_kdl_arg(doc, n, fval(c.y));
    kly_kdl_arg(doc, n, fval(c.z));
    kly_kdl_arg(doc, n, fval(c.w));
}

void kly_terrain_settings_write(const KlyTerrainSettings *s, KlyKdlDoc *doc, KlyKdlNode *parent) {
    KlyKdlNode *n = kly_kdl_add(doc, parent, "terrain");
    kly_kdl_prop(doc, n, "resolution", kly_kdl_int(s->resolution));
    kly_kdl_prop(doc, n, "height-min", fval(s->height_min));
    kly_kdl_prop(doc, n, "height-max", fval(s->height_max));
    for (uint32_t i = 0; i < s->layer_count; ++i) {
        KlyKdlNode *l = kly_kdl_add(doc, n, "layer");
        kly_kdl_arg(doc, l, kly_kdl_str(doc, s->layers[i].name));
        kly_kdl_prop(doc, l, "detail", fval(s->layers[i].detail));
        if (s->layers[i].style)
            kly_kdl_prop(doc, l, "style", kly_kdl_str(doc, kly_terrain_style_name((KlyTerrainStyle)s->layers[i].style)));
        if (s->layers[i].material) kly_kdl_prop(doc, l, "material", kly_kdl_uint(s->layers[i].material));
        color_node(doc, l, s->layers[i].color);
    }
    for (uint32_t i = 0; i < s->foliage_count; ++i) {
        const KlyFoliageType *f = &s->foliage[i];
        KlyKdlNode *l = kly_kdl_add(doc, n, "foliage");
        kly_kdl_arg(doc, l, kly_kdl_str(doc, f->name));
        kly_kdl_prop(doc, l, "shape", kly_kdl_str(doc, kly_foliage_shape_name((KlyFoliageShape)f->shape)));
        kly_kdl_prop(doc, l, "layer", kly_kdl_int(f->layer));
        kly_kdl_prop(doc, l, "density", fval(f->density));
        kly_kdl_prop(doc, l, "min-slope", fval(f->min_slope_deg));
        kly_kdl_prop(doc, l, "max-slope", fval(f->max_slope_deg));
        kly_kdl_prop(doc, l, "min-height", fval(f->min_height));
        kly_kdl_prop(doc, l, "max-height", fval(f->max_height));
        kly_kdl_prop(doc, l, "min-scale", fval(f->min_scale));
        kly_kdl_prop(doc, l, "max-scale", fval(f->max_scale));
        kly_kdl_prop(doc, l, "size", fval(f->size));
        kly_kdl_prop(doc, l, "hlod", kly_kdl_bool(f->hlod));
        if (f->material) kly_kdl_prop(doc, l, "material", kly_kdl_uint(f->material));
        if (f->mesh) kly_kdl_prop(doc, l, "mesh", kly_kdl_uint(f->mesh));
        if (f->wind != 0) kly_kdl_prop(doc, l, "wind", fval(f->wind));
        if (f->lod_distance[0] > 0) kly_kdl_prop(doc, l, "lod1", fval(f->lod_distance[0]));
        if (f->lod_distance[1] > 0) kly_kdl_prop(doc, l, "lod2", fval(f->lod_distance[1]));
        if (f->max_distance > 0) kly_kdl_prop(doc, l, "distance", fval(f->max_distance));
        if (f->clearance > 0) kly_kdl_prop(doc, l, "clearance", fval(f->clearance));
        color_node(doc, l, f->color);
        if (f->stem_color.w > 0) stem_node(doc, l, f->stem_color);
    }
    KlyTerrainWind dw = kly_terrain_settings_default().wind;
    if (s->wind.strength != dw.strength || s->wind.direction_deg != dw.direction_deg) {
        KlyKdlNode *w = kly_kdl_add(doc, n, "wind");
        kly_kdl_prop(doc, w, "strength", fval(s->wind.strength));
        kly_kdl_prop(doc, w, "direction", fval(s->wind.direction_deg));
    }
}

static KlyVec4 read_color(const KlyKdlNode *n, const char *name, KlyVec4 dflt) {
    const KlyKdlNode *c = kly_kdl_child(n, name);
    if (!c) return dflt;
    return kly_v4((float)kly_kdl_as_float(kly_kdl_get_arg(c, 0), dflt.x), (float)kly_kdl_as_float(kly_kdl_get_arg(c, 1), dflt.y),
                  (float)kly_kdl_as_float(kly_kdl_get_arg(c, 2), dflt.z), (float)kly_kdl_as_float(kly_kdl_get_arg(c, 3), dflt.w));
}

static float prop_f(const KlyKdlNode *n, const char *key, float dflt) {
    return (float)kly_kdl_as_float(kly_kdl_get_prop(n, key), dflt);
}

bool kly_terrain_settings_read(KlyTerrainSettings *out, const KlyKdlNode *node, KlyStrBuf *err) {
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.resolution = (uint32_t)kly_kdl_as_int(kly_kdl_get_prop(node, "resolution"), s.resolution);
    s.height_min = prop_f(node, "height-min", s.height_min);
    s.height_max = prop_f(node, "height-max", s.height_max);
    uint32_t layers = 0, foliage = 0;
    kly_kdl_foreach_child(node, c) {
        if (strcmp(c->name, "layer") == 0) {
            if (layers == KLY_TERRAIN_MAX_LAYERS) {
                if (err) kly_sb_appendf(err, "line %u: more than %u layers", c->line, KLY_TERRAIN_MAX_LAYERS);
                return false;
            }
            KlyTerrainLayer *l = &s.layers[layers++];
            memset(l, 0, sizeof *l);
            snprintf(l->name, sizeof l->name, "%s", kly_kdl_as_str(kly_kdl_get_arg(c, 0), ""));
            l->detail = prop_f(c, "detail", 0.3f);
            l->material = kly_kdl_as_uint(kly_kdl_get_prop(c, "material"), 0);
            l->color = read_color(c, "color", kly_v4(0.5f, 0.5f, 0.5f, 1.0f));
            const char *style = kly_kdl_as_str(kly_kdl_get_prop(c, "style"), "plain");
            l->style = KLY_TERRAIN_STYLE_COUNT;
            for (uint32_t k = 0; k < KLY_TERRAIN_STYLE_COUNT; ++k)
                if (strcmp(style, kly_terrain_style_name((KlyTerrainStyle)k)) == 0) l->style = k;
        } else if (strcmp(c->name, "foliage") == 0) {
            if (foliage == KLY_TERRAIN_MAX_FOLIAGE) {
                if (err) kly_sb_appendf(err, "line %u: more than %u foliage types", c->line, KLY_TERRAIN_MAX_FOLIAGE);
                return false;
            }
            KlyFoliageType *f = &s.foliage[foliage++];
            memset(f, 0, sizeof *f);
            snprintf(f->name, sizeof f->name, "%s", kly_kdl_as_str(kly_kdl_get_arg(c, 0), ""));
            const char *shape = kly_kdl_as_str(kly_kdl_get_prop(c, "shape"), "grass");
            f->shape = KLY_FOLIAGE_SHAPE_COUNT;
            for (uint32_t k = 0; k < KLY_FOLIAGE_SHAPE_COUNT; ++k)
                if (strcmp(shape, kly_foliage_shape_name((KlyFoliageShape)k)) == 0) f->shape = k;
            f->layer = (uint32_t)kly_kdl_as_int(kly_kdl_get_prop(c, "layer"), 0);
            f->density = prop_f(c, "density", 0.1f);
            f->min_slope_deg = prop_f(c, "min-slope", 0);
            f->material = kly_kdl_as_uint(kly_kdl_get_prop(c, "material"), 0);
            f->max_slope_deg = prop_f(c, "max-slope", 90);
            f->min_height = prop_f(c, "min-height", -1e9f);
            f->max_height = prop_f(c, "max-height", 1e9f);
            f->min_scale = prop_f(c, "min-scale", 1);
            f->max_scale = prop_f(c, "max-scale", 1);
            f->size = prop_f(c, "size", 1);
            f->hlod = kly_kdl_as_bool(kly_kdl_get_prop(c, "hlod"), false);
            f->color = read_color(c, "color", kly_v4(0.3f, 0.5f, 0.2f, 1.0f));
            f->stem_color = read_color(c, "stem-color", kly_v4(0, 0, 0, 0));
            f->mesh = kly_kdl_as_uint(kly_kdl_get_prop(c, "mesh"), 0);
            f->wind = prop_f(c, "wind", 0);
            f->lod_distance[0] = prop_f(c, "lod1", 0);
            f->lod_distance[1] = prop_f(c, "lod2", 0);
            f->max_distance = prop_f(c, "distance", 0);
            f->clearance = prop_f(c, "clearance", 0);
        } else if (strcmp(c->name, "wind") == 0) {
            s.wind.strength = prop_f(c, "strength", s.wind.strength);
            s.wind.direction_deg = prop_f(c, "direction", s.wind.direction_deg);
        }
    }
    if (layers) s.layer_count = layers;
    s.foliage_count = foliage;
    if (!kly_terrain_settings_valid(&s, err)) return false;
    *out = s;
    return true;
}

bool kly_terrain_settings_from_world(KlyWorld *w, KlyTerrainSettings *out) {
    *out = kly_terrain_settings_default();
    const KlyKdlNode *n = w ? kly_kdl_child(&kly_world_extras(w)->root, "terrain") : NULL;
    if (!n) return true;
    KlyStrBuf err = { 0 };
    bool ok = kly_terrain_settings_read(out, n, &err);
    if (!ok) {
        kly_log_error("world %s: terrain settings: %s", kly_world_key(w), kly_sb_cstr(&err));
        *out = kly_terrain_settings_default();
    }
    kly_sb_free(&err);
    return ok;
}

void kly_terrain_settings_to_world(KlyWorld *w, const KlyTerrainSettings *s) {
    /* in the old node's place, else last */
    KlyKdlDoc d;
    kly_kdl_init(&d);
    kly_terrain_settings_write(s, &d, NULL);
    const char *after[64];
    uint32_t n = 0;
    kly_project_write_lock(kly_world_project(w));
    bool have = kly_kdl_child(&kly_world_extras(w)->root, "terrain") != NULL;
    if (!have)
        for (KlyKdlNode *c = kly_world_extras(w)->root.first_child; c && n < KLY_ARRAY_COUNT(after); c = c->next) after[n++] = c->name;
    kly_project_write_unlock(kly_world_project(w));
    kly_world_extras_set(w, "terrain", d.root.first_child, after, n);
    kly_kdl_free(&d);
}

uint16_t kly_terrain_quantize(const KlyTerrainSettings *s, double h) {
    double range = (double)s->height_max - (double)s->height_min;
    double q = (h - (double)s->height_min) / range * 65535.0;
    if (!(q > 0)) return 0;
    if (q >= 65535.0) return 65535;
    return (uint16_t)floor(q + 0.5);
}

float kly_terrain_dequantize(const KlyTerrainSettings *s, uint16_t q) {
    double range = (double)s->height_max - (double)s->height_min;
    return (float)((double)s->height_min + (double)q * range / 65535.0);
}

/* ---- tile data ---- */

void kly_terrain_tile_data_init(KlyTerrainTileData *d, const KlyTerrainSettings *s, KlyTerrainColumn c, double height) {
    memset(d, 0, sizeof *d);
    d->column = c;
    d->resolution = s->resolution;
    d->layer_count = s->layer_count;
    d->height_min = s->height_min;
    d->height_max = s->height_max;
    size_t n = (size_t)s->resolution * s->resolution;
    d->heights = KLY_NEW_ARRAY(uint16_t, n);
    d->splat = KLY_NEW_ARRAY(uint8_t, n * s->layer_count);
    d->holes = KLY_NEW_ARRAY(uint8_t, terrain_hole_bytes(s->resolution));
    uint16_t q = kly_terrain_quantize(s, height);
    for (size_t i = 0; i < n; ++i) {
        d->heights[i] = q;
        d->splat[i * s->layer_count] = 255;
    }
}

void kly_terrain_tile_data_free(KlyTerrainTileData *d) {
    if (!d) return;
    kly_free(d->heights);
    kly_free(d->splat);
    kly_free(d->holes);
    memset(d, 0, sizeof *d);
}

uint64_t kly_terrain_tile_data_hash(const KlyTerrainTileData *d) {
    size_t n = (size_t)d->resolution * d->resolution;
    uint64_t h = kly_hash_combine(kly_terrain_column_key(d->column), ((uint64_t)d->resolution << 8) | d->layer_count);
    if (!d->heights) return h;
    h = kly_hash_bytes(d->heights, n * 2, h);
    h = kly_hash_bytes(d->splat, n * d->layer_count, h);
    return kly_hash_bytes(d->holes, terrain_hole_bytes(d->resolution), h);
}

void terrain_tile_data_copy(KlyTerrainTileData *dst, const KlyTerrainTileData *src) {
    *dst = *src;
    size_t n = (size_t)src->resolution * src->resolution;
    dst->heights = KLY_NEW_ARRAY(uint16_t, n);
    dst->splat = KLY_NEW_ARRAY(uint8_t, n * src->layer_count);
    dst->holes = KLY_NEW_ARRAY(uint8_t, terrain_hole_bytes(src->resolution));
    memcpy(dst->heights, src->heights, n * 2);
    memcpy(dst->splat, src->splat, n * src->layer_count);
    memcpy(dst->holes, src->holes, terrain_hole_bytes(src->resolution));
}

void terrain_splat_normalize(const float *w, uint32_t layers, uint8_t *out) {
    float sum = 0;
    for (uint32_t i = 0; i < layers; ++i) sum += w[i] > 0 ? w[i] : 0;
    if (!(sum > 0)) {
        memset(out, 0, layers);
        out[0] = 255;
        return;
    }
    float frac[KLY_TERRAIN_MAX_LAYERS];
    uint32_t total = 0;
    for (uint32_t i = 0; i < layers; ++i) {
        float v = (w[i] > 0 ? w[i] : 0) * 255.0f / sum;
        float f = floorf(v);
        out[i] = (uint8_t)f;
        frac[i] = v - f;
        total += out[i];
    }
    /* Hand the remainder to the largest fractions (ties: lower layer). */
    while (total < 255) {
        uint32_t best = 0;
        for (uint32_t i = 1; i < layers; ++i)
            if (frac[i] > frac[best]) best = i;
        out[best]++;
        frac[best] = -1.0f;
        total++;
    }
}

/* ---- tiles ---- */

uint32_t kly_terrain_chunk_quads(uint32_t resolution) {
    uint32_t q = resolution - 1;
    return q < KLY_TERRAIN_CHUNK_QUADS ? q : KLY_TERRAIN_CHUNK_QUADS;
}

KlyTerrainTile *terrain_tile_new(KlyTerrain *t, KlyTerrainTileData *d) {
    KlyTerrainTile *tile = KLY_NEW(KlyTerrainTile);
    tile->data = *d;
    memset(d, 0, sizeof *d);
    tile->uid = ++t->next_uid;
    tile->chunks = t->chunks;
    tile->chunk_rev = KLY_NEW_ARRAY(uint32_t, (size_t)t->chunks * t->chunks);
    terrain_tile_touch_all(tile);
    return tile;
}

void terrain_tile_touch_all(KlyTerrainTile *tile) {
    tile->revision++;
    tile->splat_rev++;
    tile->holes_rev++;
    for (uint32_t i = 0; i < tile->chunks * tile->chunks; ++i) tile->chunk_rev[i]++;
}

void terrain_tile_free(KlyTerrain *t, KlyTerrainTile *tile) {
    KLY_UNUSED(t);
    kly_terrain_tile_data_free(&tile->data);
    kly_free(tile->chunk_rev);
    kly_free(tile->off_y);
    kly_free(tile);
}

bool terrain_tile_data_matches(const KlyTerrain *t, const KlyTerrainTileData *d) {
    return d->heights && d->resolution == t->res && d->layer_count == t->s.layer_count &&
           d->height_min == t->s.height_min && d->height_max == t->s.height_max;
}

KlyTerrainTile *terrain_insert(KlyTerrain *t, KlyTerrainTileData *d) {
    KlyTerrainTile *tile = terrain_tile_new(t, d);
    kly_map_set(&t->index, kly_terrain_column_key(tile->data.column), t->tiles.len);
    kly_vec_push(&t->tiles, tile);
    return tile;
}

static void terrain_layout(KlyTerrain *t);

KlyTerrain *kly_terrain_create(const KlyTerrainDesc *desc) {
    KlyTerrainSettings s;
    if (desc->settings) s = *desc->settings;
    else kly_terrain_settings_from_world(desc->world, &s);
    KlyStrBuf err = { 0 };
    if (!kly_terrain_settings_valid(&s, &err)) {
        kly_log_error("terrain: %s", kly_sb_cstr(&err));
        kly_sb_free(&err);
        return NULL;
    }
    kly_sb_free(&err);
    KlyTerrain *t = KLY_NEW(KlyTerrain);
    t->world = desc->world;
    t->s = s;
    t->root = desc->root ? kly_strdup(desc->root) : NULL;
    terrain_layout(t);
    kly_mutex_init(&t->offsets_lock);
    return t;
}

void kly_terrain_destroy(KlyTerrain *t) {
    if (!t) return;
    kly_terrain_detach_physics(t);
    kly_vec_foreach(KlyTerrainTile *, tp, &t->tiles) terrain_tile_free(t, *tp);
    kly_vec_free(&t->tiles);
    kly_map_free(&t->index);
    kly_map_free(&t->col_refs);
    kly_map_free(&t->zones_loaded);
    kly_map_free(&t->editable);
    terrain_foliage_free(t);
    kly_terrain_offsets_release(t->offsets);
    kly_mutex_destroy(&t->offsets_lock);
    kly_free(t->root);
    kly_free(t);
}

const KlyTerrainSettings *kly_terrain_settings(const KlyTerrain *t) { return &t->s; }

static int key_cmp(const void *a, const void *b);

/* Derived sizes of a resolution and the world's cell size. */
static void terrain_layout(KlyTerrain *t) {
    t->res = t->s.resolution;
    t->q = t->s.resolution - 1;
    t->chunk_q = kly_terrain_chunk_quads(t->s.resolution);
    t->chunks = t->q / t->chunk_q;
    KlyIVec3 cs = t->world ? kly_world_cell_size(t->world) : kly_iv3(128, 64, 128);
    t->tile_x = cs.x;
    t->tile_z = cs.z;
    t->sx = (double)cs.x / t->q;
    t->sz = (double)cs.z / t->q;
}

bool kly_terrain_set_settings(KlyTerrain *t, const KlyTerrainSettings *s) {
    KlyStrBuf err = { 0 };
    bool ok = kly_terrain_settings_valid(s, &err);
    if (ok && t->tiles.len &&
        (s->resolution != t->s.resolution || s->height_min != t->s.height_min || s->height_max != t->s.height_max ||
         s->layer_count != t->s.layer_count)) {
        kly_sb_appendf(&err, "resolution, height range and layer count can't change on a terrain with tiles");
        ok = false;
    }
    if (!ok) kly_log_error("terrain: %s", kly_sb_cstr(&err));
    kly_sb_free(&err);
    if (!ok) return false;
    t->s = *s;
    if (!t->tiles.len) terrain_layout(t);
    kly_vec_foreach(KlyTerrainTile *, tp, &t->tiles) (*tp)->splat_rev++; /* layer colours */
    t->foliage_rev++;
    return true;
}

bool kly_terrain_remap_layers(KlyTerrain *t, const KlyTerrainSettings *s, const int32_t *from) {
    KlyStrBuf err = { 0 };
    bool ok = kly_terrain_settings_valid(s, &err);
    if (ok && (s->resolution != t->s.resolution || s->height_min != t->s.height_min || s->height_max != t->s.height_max)) {
        kly_sb_appendf(&err, "resolution and height range can't change on a live terrain");
        ok = false;
    }
    for (uint32_t k = 0; ok && k < s->layer_count; ++k)
        if (from[k] >= (int32_t)t->s.layer_count) {
            kly_sb_appendf(&err, "layer %u comes from layer %d, which doesn't exist", k, from[k]);
            ok = false;
        }
    if (!ok) kly_log_error("terrain: %s", kly_sb_cstr(&err));
    kly_sb_free(&err);
    if (!ok) return false;
    uint32_t L0 = t->s.layer_count, L1 = s->layer_count;
    size_t n = (size_t)t->res * t->res;
    kly_vec_foreach(KlyTerrainTile *, tp, &t->tiles) {
        KlyTerrainTile *tile = *tp;
        uint8_t *dst = KLY_NEW_ARRAY(uint8_t, n * L1);
        for (size_t i = 0; i < n; ++i) {
            const uint8_t *src = &tile->data.splat[i * L0];
            float w[KLY_TERRAIN_MAX_LAYERS];
            for (uint32_t k = 0; k < L1; ++k) w[k] = from[k] >= 0 ? (float)src[from[k]] : 0.0f;
            terrain_splat_normalize(w, L1, &dst[i * L1]);
        }
        kly_free(tile->data.splat);
        tile->data.splat = dst;
        tile->data.layer_count = L1;
        tile->uid = ++t->next_uid; /* GPU copies are laid out per layer count */
        tile->dirty = true;
        terrain_tile_touch_all(tile);
    }
    t->s = *s;
    t->foliage_rev++;
    return true;
}

bool kly_terrain_tile_set_splat(KlyTerrain *t, KlyTerrainColumn c, const uint8_t *splat) {
    KlyTerrainTile *tile = kly_terrain_tile(t, c);
    if (!tile || !splat) return false;
    size_t n = (size_t)t->res * t->res * t->s.layer_count;
    if (memcmp(tile->data.splat, splat, n) == 0) return true;
    memcpy(tile->data.splat, splat, n);
    tile->dirty = true;
    terrain_tile_touch_all(tile); /* layer materials' offsets follow the weights */
    return true;
}

uint32_t kly_terrain_file_columns(const KlyWorld *w, const char *root, KlyTerrainColumn *out, uint32_t cap) {
    if (!w || !root) return 0;
    KlyStrBuf dir = { 0 };
    kly_sb_appendf(&dir, "%s/worlds/%s/terrain", root, kly_world_key(w));
    KlyPathList names = { 0 };
    uint32_t n = 0;
    if (kly_fs_is_dir(kly_sb_cstr(&dir)) && kly_fs_list(kly_sb_cstr(&dir), &names)) {
        KlyVec(uint64_t) keys = { 0 };
        kly_vec_foreach(char *, name, &names) {
            KlyStr f = kly_str(*name);
            KlyTerrainColumn c;
            if (!kly_str_eq_c(kly_path_extension(f), "kterr") || !kly_terrain_column_parse(kly_path_stem(f), &c)) continue;
            kly_vec_push(&keys, kly_terrain_column_key(c));
        }
        qsort(keys.data, keys.len, sizeof *keys.data, key_cmp);
        n = keys.len;
        for (uint32_t i = 0; out && i < n && i < cap; ++i) out[i] = kly_terrain_column_of_key(keys.data[i]);
        kly_vec_free(&keys);
    }
    kly_fs_list_free(&names);
    kly_sb_free(&dir);
    return n;
}

KlyWorld *kly_terrain_world(const KlyTerrain *t) { return t->world; }
KlyVec2 kly_terrain_spacing(const KlyTerrain *t) { return kly_v2((float)t->sx, (float)t->sz); }
KlyVec2 kly_terrain_tile_size(const KlyTerrain *t) { return kly_v2((float)t->tile_x, (float)t->tile_z); }

KlyTerrainColumn kly_terrain_column_at(const KlyTerrain *t, double x, double z) {
    return kly_terrain_column((int32_t)floor(x / t->tile_x), (int32_t)floor(z / t->tile_z));
}

KlyDVec3 kly_terrain_column_origin(const KlyTerrain *t, KlyTerrainColumn c) {
    return kly_dv3((double)c.x * t->tile_x, 0.0, (double)c.z * t->tile_z);
}

KlyDVec3 kly_terrain_zone_origin(const KlyTerrain *t, KlyZoneKey zone) {
    if (!t->world || !(zone = kly_world_zone_resolve(t->world, zone))) return kly_dv3(0, 0, 0);
    return kly_world_cell_origin(t->world, kly_world_zone_anchor(t->world, zone));
}

uint32_t kly_terrain_tile_count(const KlyTerrain *t) { return t->tiles.len; }
KlyTerrainTile *kly_terrain_tile_at(const KlyTerrain *t, uint32_t i) { return i < t->tiles.len ? t->tiles.data[i] : NULL; }

KlyTerrainTile *kly_terrain_tile(const KlyTerrain *t, KlyTerrainColumn c) {
    uint64_t i;
    return kly_map_get(&t->index, kly_terrain_column_key(c), &i) ? t->tiles.data[i] : NULL;
}

static int key_cmp(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

uint32_t kly_terrain_columns(const KlyTerrain *t, KlyTerrainColumn *out, uint32_t cap) {
    uint32_t n = t->tiles.len;
    if (!out || !cap) return n;
    uint64_t *keys = KLY_NEW_ARRAY(uint64_t, n ? n : 1);
    for (uint32_t i = 0; i < n; ++i) keys[i] = kly_terrain_column_key(t->tiles.data[i]->data.column);
    qsort(keys, n, sizeof *keys, key_cmp);
    for (uint32_t i = 0; i < n && i < cap; ++i) out[i] = kly_terrain_column_of_key(keys[i]);
    kly_free(keys);
    return n;
}

KlyTerrainColumn kly_terrain_tile_column(const KlyTerrainTile *tile) { return tile->data.column; }
const KlyTerrainTileData *kly_terrain_tile_data(const KlyTerrainTile *tile) { return &tile->data; }
uint64_t kly_terrain_tile_uid(const KlyTerrainTile *tile) { return tile->uid; }
uint32_t kly_terrain_tile_revision(const KlyTerrainTile *tile) { return tile->revision; }
uint32_t kly_terrain_tile_splat_revision(const KlyTerrainTile *tile) { return tile->splat_rev; }
uint32_t kly_terrain_tile_holes_revision(const KlyTerrainTile *tile) { return tile->holes_rev; }
bool kly_terrain_tile_dirty(const KlyTerrainTile *tile) { return tile->dirty; }

const uint32_t *kly_terrain_tile_chunk_revisions(const KlyTerrainTile *tile, uint32_t *chunks) {
    if (chunks) *chunks = tile->chunks;
    return tile->chunk_rev;
}

uint64_t kly_terrain_hash(const KlyTerrain *t) {
    uint32_t n = t->tiles.len;
    KlyTerrainColumn *cols = KLY_NEW_ARRAY(KlyTerrainColumn, n ? n : 1);
    kly_terrain_columns(t, cols, n);
    uint64_t h = kly_hash_u64(n);
    for (uint32_t i = 0; i < n; ++i) h = kly_hash_combine(h, kly_terrain_tile_data_hash(&kly_terrain_tile(t, cols[i])->data));
    kly_free(cols);
    return h;
}

/* ---- sample ownership ---- */

void terrain_owners(const KlyTerrain *t, int64_t gx, int64_t gz, TerrainOwners *out) {
    int64_t q = t->q;
    int64_t cx = terrain_floordiv(gx, q), cz = terrain_floordiv(gz, q);
    int64_t i = gx - cx * q, j = gz - cz * q;
    int64_t xs[2][2] = { { cx, i }, { cx - 1, q } }, zs[2][2] = { { cz, j }, { cz - 1, q } };
    uint32_t nx = i == 0 ? 2 : 1, nz = j == 0 ? 2 : 1;
    out->count = 0;
    for (uint32_t a = 0; a < nz; ++a)
        for (uint32_t b = 0; b < nx; ++b) {
            out->cols[out->count] = kly_terrain_column((int32_t)xs[b][0], (int32_t)zs[a][0]);
            out->local[out->count] = (uint32_t)(zs[a][1] * t->res + xs[b][1]);
            out->count++;
        }
}

KlyTerrainTile *terrain_find_sample(const KlyTerrain *t, int64_t gx, int64_t gz, uint32_t *local) {
    TerrainOwners o;
    terrain_owners(t, gx, gz, &o);
    for (uint32_t k = 0; k < o.count; ++k) {
        KlyTerrainTile *tile = kly_terrain_tile(t, o.cols[k]);
        if (tile) {
            if (local) *local = o.local[k];
            return tile;
        }
    }
    return NULL;
}

void terrain_touch_rect(KlyTerrain *t, int64_t gx0, int64_t gz0, int64_t gx1, int64_t gz1, bool heights, bool splat,
                        bool holes) {
    KLY_UNUSED(splat), KLY_UNUSED(holes);
    if (!heights) return;
    gx0--, gz0--, gx1++, gz1++;
    int64_t q = t->q, cq = t->chunk_q;
    for (int64_t cz = terrain_floordiv(gz0, q) - 1; cz <= terrain_floordiv(gz1, q); ++cz)
        for (int64_t cx = terrain_floordiv(gx0, q) - 1; cx <= terrain_floordiv(gx1, q); ++cx) {
            KlyTerrainTile *tile = kly_terrain_tile(t, kly_terrain_column((int32_t)cx, (int32_t)cz));
            if (!tile) continue;
            int64_t li0 = gx0 - cx * q, li1 = gx1 - cx * q, lj0 = gz0 - cz * q, lj1 = gz1 - cz * q;
            if (li1 < 0 || lj1 < 0 || li0 > q || lj0 > q) continue;
            li0 = KLY_MAX(li0, 0), lj0 = KLY_MAX(lj0, 0), li1 = KLY_MIN(li1, q), lj1 = KLY_MIN(lj1, q);
            int64_t ci0 = li0 > 0 ? (li0 - 1) / cq : 0, cj0 = lj0 > 0 ? (lj0 - 1) / cq : 0;
            int64_t ci1 = KLY_MIN(li1 / cq, (int64_t)tile->chunks - 1), cj1 = KLY_MIN(lj1 / cq, (int64_t)tile->chunks - 1);
            for (int64_t cj = cj0; cj <= cj1; ++cj)
                for (int64_t ci = ci0; ci <= ci1; ++ci) tile->chunk_rev[cj * tile->chunks + ci]++;
        }
}

/* Copies every border sample of `tile` from a resident neighbour holding it. */
static void sync_edges_from_neighbours(KlyTerrain *t, KlyTerrainTile *tile) {
    KlyTerrainColumn c = tile->data.column;
    int64_t q = t->q, bx = (int64_t)c.x * q, bz = (int64_t)c.z * q;
    uint32_t L = t->s.layer_count;
    KlyTerrainTileData *d = &tile->data;
    for (int64_t j = 0; j <= q; ++j)
        for (int64_t i = 0; i <= q; i += (j == 0 || j == q) ? 1 : q) {
            TerrainOwners o;
            terrain_owners(t, bx + i, bz + j, &o);
            uint32_t self = (uint32_t)(j * t->res + i);
            for (uint32_t k = 0; k < o.count; ++k) {
                if (kly_terrain_column_eq(o.cols[k], c)) continue;
                KlyTerrainTile *n = kly_terrain_tile(t, o.cols[k]);
                if (!n) continue;
                uint32_t l = o.local[k];
                d->heights[self] = n->data.heights[l];
                memcpy(&d->splat[(size_t)self * L], &n->data.splat[(size_t)l * L], L);
                terrain_hole_put(d->holes, self, terrain_hole_get(n->data.holes, l));
                break;
            }
        }
}

bool kly_terrain_tile_adopt(KlyTerrain *t, KlyTerrainTileData *d) {
    if (!terrain_tile_data_matches(t, d)) {
        kly_log_error("terrain: tile data doesn't match the world's terrain settings");
        return false;
    }
    if (kly_terrain_tile(t, d->column)) kly_terrain_tile_remove(t, d->column);
    KlyTerrainTile *tile = terrain_insert(t, d);
    sync_edges_from_neighbours(t, tile);
    KlyTerrainColumn c = tile->data.column;
    int64_t q = t->q;
    terrain_touch_rect(t, (int64_t)c.x * q, (int64_t)c.z * q, (int64_t)c.x * q + q, (int64_t)c.z * q + q, true, true, true);
    if (t->pw) terrain_physics_add(t, tile);
    return true;
}

KlyTerrainTile *kly_terrain_tile_create(KlyTerrain *t, KlyTerrainColumn c, double height) {
    KlyTerrainTile *tile = kly_terrain_tile(t, c);
    if (tile) return tile;
    KlyTerrainTileData d;
    kly_terrain_tile_data_init(&d, &t->s, c, height);
    tile = terrain_insert(t, &d);
    sync_edges_from_neighbours(t, tile);
    /* Edges without a neighbour run straight between their corners (which
     * may come from diagonal neighbours); then a Coons patch from the four
     * edges fills the interior, so the tile meets its neighbours without a
     * step. */
    uint32_t r = t->res, q = t->q;
    uint16_t *h = tile->data.heights;
    float c00 = h[0], c10 = h[q], c01 = h[q * r], c11 = h[q * r + q];
    bool has[4] = { kly_terrain_tile(t, kly_terrain_column(c.x - 1, c.z)) != NULL,
                    kly_terrain_tile(t, kly_terrain_column(c.x + 1, c.z)) != NULL,
                    kly_terrain_tile(t, kly_terrain_column(c.x, c.z - 1)) != NULL,
                    kly_terrain_tile(t, kly_terrain_column(c.x, c.z + 1)) != NULL };
    for (uint32_t k = 1; k < q; ++k) {
        float u = (float)k / (float)q;
        if (!has[0]) h[k * r] = (uint16_t)floorf(c00 + (c01 - c00) * u + 0.5f);
        if (!has[1]) h[k * r + q] = (uint16_t)floorf(c10 + (c11 - c10) * u + 0.5f);
        if (!has[2]) h[k] = (uint16_t)floorf(c00 + (c10 - c00) * u + 0.5f);
        if (!has[3]) h[q * r + k] = (uint16_t)floorf(c01 + (c11 - c01) * u + 0.5f);
    }
    for (uint32_t j = 1; j < q; ++j)
        for (uint32_t i = 1; i < q; ++i) {
            float u = (float)i / (float)q, v = (float)j / (float)q;
            float L = h[j * r], R = h[j * r + q], B = h[i], T = h[q * r + i];
            float p = (1 - u) * L + u * R + (1 - v) * B + v * T -
                      ((1 - u) * (1 - v) * c00 + u * (1 - v) * c10 + (1 - u) * v * c01 + u * v * c11);
            p = KLY_CLAMP(p, 0.0f, 65535.0f);
            h[j * r + i] = (uint16_t)floorf(p + 0.5f);
        }
    tile->dirty = true;
    int64_t qq = t->q;
    terrain_touch_rect(t, (int64_t)c.x * qq, (int64_t)c.z * qq, (int64_t)c.x * qq + qq, (int64_t)c.z * qq + qq, true, true, true);
    if (t->pw) terrain_physics_add(t, tile);
    return tile;
}

bool kly_terrain_tile_remove(KlyTerrain *t, KlyTerrainColumn c) {
    uint64_t key = kly_terrain_column_key(c), i;
    if (!kly_map_get(&t->index, key, &i)) return false;
    KlyTerrainTile *tile = t->tiles.data[i];
    terrain_physics_remove(t, tile);
    kly_map_remove(&t->index, key);
    uint32_t last = t->tiles.len - 1;
    if ((uint32_t)i != last) {
        t->tiles.data[i] = t->tiles.data[last];
        kly_map_set(&t->index, kly_terrain_column_key(t->tiles.data[i]->data.column), i);
    }
    t->tiles.len--;
    terrain_tile_free(t, tile);
    int64_t q = t->q;
    terrain_touch_rect(t, (int64_t)c.x * q, (int64_t)c.z * q, (int64_t)c.x * q + q, (int64_t)c.z * q + q, true, false, false);
    return true;
}

/* ---- sample access ---- */

void kly_terrain_sample_of(const KlyTerrain *t, double x, double z, int64_t *gx, int64_t *gz) {
    if (gx) *gx = (int64_t)floor(x / t->sx);
    if (gz) *gz = (int64_t)floor(z / t->sz);
}

double kly_terrain_sample_x(const KlyTerrain *t, int64_t gx) { return (double)gx * t->sx; }
double kly_terrain_sample_z(const KlyTerrain *t, int64_t gz) { return (double)gz * t->sz; }

bool kly_terrain_get_height(const KlyTerrain *t, int64_t gx, int64_t gz, float *out) {
    uint32_t l;
    KlyTerrainTile *tile = terrain_find_sample(t, gx, gz, &l);
    if (!tile) return false;
    if (out) *out = kly_terrain_dequantize(&t->s, tile->data.heights[l]);
    return true;
}

bool kly_terrain_get_hole(const KlyTerrain *t, int64_t gx, int64_t gz, bool *out) {
    uint32_t l;
    KlyTerrainTile *tile = terrain_find_sample(t, gx, gz, &l);
    if (!tile) return false;
    if (out) *out = terrain_hole_get(tile->data.holes, l);
    return true;
}

bool kly_terrain_get_splat(const KlyTerrain *t, int64_t gx, int64_t gz, uint8_t out[KLY_TERRAIN_MAX_LAYERS]) {
    uint32_t l;
    KlyTerrainTile *tile = terrain_find_sample(t, gx, gz, &l);
    if (!tile) return false;
    memset(out, 0, KLY_TERRAIN_MAX_LAYERS);
    memcpy(out, &tile->data.splat[(size_t)l * t->s.layer_count], t->s.layer_count);
    return true;
}

uint32_t kly_terrain_set_height(KlyTerrain *t, int64_t gx, int64_t gz, double height) {
    uint16_t v = kly_terrain_quantize(&t->s, height);
    TerrainOwners o;
    terrain_owners(t, gx, gz, &o);
    uint32_t written = 0;
    bool changed = false;
    for (uint32_t k = 0; k < o.count; ++k) {
        KlyTerrainTile *tile = kly_terrain_tile(t, o.cols[k]);
        if (!tile) continue;
        written++;
        if (tile->data.heights[o.local[k]] == v) continue;
        tile->data.heights[o.local[k]] = v;
        tile->revision++;
        tile->dirty = true;
        changed = true;
    }
    if (changed) terrain_touch_rect(t, gx, gz, gx, gz, true, false, false);
    return written;
}

uint32_t kly_terrain_set_hole(KlyTerrain *t, int64_t gx, int64_t gz, bool hole) {
    TerrainOwners o;
    terrain_owners(t, gx, gz, &o);
    uint32_t written = 0;
    for (uint32_t k = 0; k < o.count; ++k) {
        KlyTerrainTile *tile = kly_terrain_tile(t, o.cols[k]);
        if (!tile) continue;
        written++;
        if (terrain_hole_get(tile->data.holes, o.local[k]) == hole) continue;
        terrain_hole_put(tile->data.holes, o.local[k], hole);
        tile->revision++;
        tile->holes_rev++;
        tile->dirty = true;
    }
    return written;
}

uint32_t kly_terrain_set_splat(KlyTerrain *t, int64_t gx, int64_t gz, const uint8_t *weights) {
    uint32_t L = t->s.layer_count;
    float w[KLY_TERRAIN_MAX_LAYERS];
    uint8_t norm[KLY_TERRAIN_MAX_LAYERS];
    for (uint32_t i = 0; i < L; ++i) w[i] = weights[i];
    terrain_splat_normalize(w, L, norm);
    TerrainOwners o;
    terrain_owners(t, gx, gz, &o);
    uint32_t written = 0;
    for (uint32_t k = 0; k < o.count; ++k) {
        KlyTerrainTile *tile = kly_terrain_tile(t, o.cols[k]);
        if (!tile) continue;
        written++;
        uint8_t *dst = &tile->data.splat[(size_t)o.local[k] * L];
        if (memcmp(dst, norm, L) == 0) continue;
        memcpy(dst, norm, L);
        tile->revision++;
        tile->splat_rev++;
        tile->dirty = true;
    }
    return written;
}

/* Heights of the quad containing (x, z) and the fractions inside it. */
static bool quad_at(const KlyTerrain *t, double x, double z, float h[4], float *fx, float *fz, int64_t *gx, int64_t *gz) {
    double px = x / t->sx, pz = z / t->sz;
    int64_t ix = (int64_t)floor(px), iz = (int64_t)floor(pz);
    *fx = (float)(px - (double)ix);
    *fz = (float)(pz - (double)iz);
    if (gx) *gx = ix;
    if (gz) *gz = iz;
    return kly_terrain_get_height(t, ix, iz, &h[0]) && kly_terrain_get_height(t, ix + 1, iz, &h[1]) &&
           kly_terrain_get_height(t, ix, iz + 1, &h[2]) && kly_terrain_get_height(t, ix + 1, iz + 1, &h[3]);
}

bool kly_terrain_sculpted_height_at(const KlyTerrain *t, double x, double z, float *out) {
    float h[4], fx, fz;
    if (!quad_at(t, x, z, h, &fx, &fz, NULL, NULL)) return false;
    /* The triangles physics and rendering use: split along (0,0)-(1,1). */
    float v = fz > fx ? h[0] + fz * (h[2] - h[0]) + fx * (h[3] - h[2]) : h[0] + fx * (h[1] - h[0]) + fz * (h[3] - h[1]);
    if (out) *out = v;
    return true;
}

bool kly_terrain_hole_at(const KlyTerrain *t, double x, double z) {
    float h[4], fx, fz;
    int64_t gx, gz;
    if (!quad_at(t, x, z, h, &fx, &fz, &gx, &gz)) return true;
    bool a = false, b = false, c = false;
    kly_terrain_get_hole(t, gx, gz, &a);
    kly_terrain_get_hole(t, gx + 1, gz + 1, &b);
    if (fz > fx) kly_terrain_get_hole(t, gx, gz + 1, &c);
    else kly_terrain_get_hole(t, gx + 1, gz, &c);
    return a || b || c;
}

KlyVec3 kly_terrain_normal_at(const KlyTerrain *t, double x, double z) {
    float hl, hr, hd, hu, hc = 0;
    kly_terrain_height_at(t, x, z, &hc);
    if (!kly_terrain_height_at(t, x - t->sx, z, &hl)) hl = hc;
    if (!kly_terrain_height_at(t, x + t->sx, z, &hr)) hr = hc;
    if (!kly_terrain_height_at(t, x, z - t->sz, &hd)) hd = hc;
    if (!kly_terrain_height_at(t, x, z + t->sz, &hu)) hu = hc;
    return kly_v3_norm(kly_v3((float)(-(hr - hl) / (2 * t->sx)), 1.0f, (float)(-(hu - hd) / (2 * t->sz))));
}

/* ---- raycast ---- */

bool kly_terrain_raycast(const KlyTerrain *t, KlyDVec3 o, KlyVec3 dir, double max_distance, KlyTerrainHit *hit) {
    double len = sqrt((double)dir.x * dir.x + (double)dir.y * dir.y + (double)dir.z * dir.z);
    if (!(len > 0) || !t->tiles.len) return false;
    double dx = dir.x / len, dy = dir.y / len, dz = dir.z / len;
    /* Clip to the slab of heights actually present (on the offset surface). */
    uint16_t lo = 65535, hi = 0;
    float olo = 0, ohi = 0;
    kly_vec_foreach(KlyTerrainTile *, tp, &t->tiles) {
        size_t n = (size_t)t->res * t->res;
        const float *off = terrain_tile_offsets(t, *tp);
        for (size_t i = 0; i < n; ++i) {
            uint16_t v = (*tp)->data.heights[i];
            lo = v < lo ? v : lo;
            hi = v > hi ? v : hi;
            if (off) olo = fminf(olo, off[i]), ohi = fmaxf(ohi, off[i]);
        }
    }
    double ymin = kly_terrain_dequantize(&t->s, lo) + olo - 0.01, ymax = kly_terrain_dequantize(&t->s, hi) + ohi + 0.01;
    double t0 = 0, t1 = max_distance;
    if (fabs(dy) < 1e-12) {
        if (o.y < ymin || o.y > ymax) return false;
    } else {
        double a = (ymin - o.y) / dy, b = (ymax - o.y) / dy;
        if (a > b) {
            double tmp = a;
            a = b;
            b = tmp;
        }
        t0 = KLY_MAX(t0, a);
        t1 = KLY_MIN(t1, b);
    }
    if (t0 > t1) return false;
    double step = KLY_MIN(t->sx, t->sz) * 0.5;
    double prev = t0;
    bool prev_above = true;
    for (double s = t0; s <= t1 + step; s += step) {
        double d = KLY_MIN(s, t1);
        double x = o.x + dx * d, y = o.y + dy * d, z = o.z + dz * d;
        float h;
        bool on = kly_terrain_height_at(t, x, z, &h) && !kly_terrain_hole_at(t, x, z);
        bool above = !on || y > h;
        if (!above && prev_above && d > t0) {
            /* Bisect between prev and d. */
            double a = prev, b = d;
            for (int it = 0; it < 24; ++it) {
                double m = (a + b) * 0.5;
                float hm;
                double mx = o.x + dx * m, mz = o.z + dz * m;
                bool onm = kly_terrain_height_at(t, mx, mz, &hm) && !kly_terrain_hole_at(t, mx, mz);
                if (onm && o.y + dy * m <= hm) b = m;
                else a = m;
            }
            if (hit) {
                hit->distance = b;
                hit->point = kly_dv3(o.x + dx * b, o.y + dy * b, o.z + dz * b);
                hit->normal = kly_terrain_normal_at(t, hit->point.x, hit->point.z);
                hit->column = kly_terrain_column_at(t, hit->point.x, hit->point.z);
            }
            return true;
        }
        if (!above && d <= t0) prev_above = false; /* starts below: not a hit until it surfaces */
        else prev_above = above;
        prev = d;
        if (d >= t1) break;
    }
    return false;
}

/* ---- editing limits ---- */

void kly_terrain_set_editable(KlyTerrain *t, const KlyTerrainColumn *cols, uint32_t count) {
    kly_map_clear(&t->editable);
    t->limit = cols != NULL;
    for (uint32_t i = 0; i < count; ++i) kly_map_set(&t->editable, kly_terrain_column_key(cols[i]), 1);
}

bool kly_terrain_column_editable(const KlyTerrain *t, KlyTerrainColumn c) {
    return !t->limit || kly_map_has(&t->editable, kly_terrain_column_key(c));
}

typedef KlyVec(uint64_t) KeyVec;

static void add_zone_columns(KlyWorld *w, KlyZoneKey zone, KeyVec *keys) {
    uint32_t n;
    const KlyIVec3 *cells = kly_world_zone_cells(w, zone, &n);
    for (uint32_t i = 0; i < n; ++i) kly_vec_push(keys, kly_terrain_column_key(kly_terrain_column(cells[i].x, cells[i].z)));
}

static uint32_t emit_sorted_unique(KeyVec *keys, KlyTerrainColumn *out, uint32_t cap) {
    if (keys->len) qsort(keys->data, keys->len, sizeof(uint64_t), key_cmp);
    uint32_t n = 0;
    for (uint32_t i = 0; i < keys->len; ++i) {
        if (i && keys->data[i] == keys->data[i - 1]) continue;
        if (out && n < cap) out[n] = kly_terrain_column_of_key(keys->data[i]);
        n++;
    }
    return n;
}

uint32_t kly_terrain_zone_columns(KlyWorld *w, KlyZoneKey zone, KlyTerrainColumn *out, uint32_t cap) {
    KeyVec keys = { 0 };
    zone = kly_world_zone_resolve(w, zone);
    if (zone) add_zone_columns(w, zone, &keys);
    uint32_t n = emit_sorted_unique(&keys, out, cap);
    kly_vec_free(&keys);
    return n;
}

uint32_t kly_terrain_editable_columns(KlyProject *p, KlyWorld *w, KlyZoneKey active, KlyTerrainColumn *out, uint32_t cap) {
    KeyVec keys = { 0 };
    active = kly_world_zone_resolve(w, active);
    if (active) {
        add_zone_columns(w, active, &keys);
        KlyZoneEdgeVec edges = { 0 };
        kly_project_zone_edges(p, active, &edges);
        kly_vec_foreach(KlyZoneEdge, e, &edges) {
            if (e->level != KLY_EDGE_FULL || e->to_world != w) continue;
            add_zone_columns(w, e->to, &keys);
        }
        kly_vec_free(&edges);
    }
    uint32_t n = emit_sorted_unique(&keys, out, cap);
    kly_vec_free(&keys);
    return n;
}

/* ---- streaming ---- */

void kly_terrain_tile_path(const KlyWorld *w, const char *root, KlyTerrainColumn c, KlyStrBuf *out) {
    char col[48];
    kly_terrain_column_format(c, col, sizeof col);
    kly_sb_appendf(out, "%s/worlds/%s/terrain/%s.kterr", root ? root : ".", kly_world_key(w), col);
}

bool kly_terrain_read_zone(KlyWorld *w, const KlyTerrainSettings *s, const char *root, KlyZoneKey zone,
                           KlyTerrainZoneBlob *out) {
    memset(out, 0, sizeof *out);
    out->zone = zone;
    if (!root) return true;
    KlyTerrainColumn cols[64];
    uint32_t n = kly_terrain_zone_columns(w, zone, cols, 64);
    KlyTerrainColumn *all = cols;
    if (n > 64) {
        all = KLY_NEW_ARRAY(KlyTerrainColumn, n);
        kly_terrain_zone_columns(w, zone, all, n);
    }
    out->tiles = KLY_NEW_ARRAY(KlyTerrainTileData, n ? n : 1);
    for (uint32_t i = 0; i < n; ++i) {
        KlyStrBuf path = { 0 };
        kly_terrain_tile_path(w, root, all[i], &path);
        bool exists = false;
        KlyTerrainTileData d;
        if (kly_terrain_tile_read_file(kly_sb_cstr(&path), &d, &exists)) {
            if (d.resolution != s->resolution || d.layer_count != s->layer_count || d.height_min != s->height_min ||
                d.height_max != s->height_max || !kly_terrain_column_eq(d.column, all[i])) {
                kly_log_error("terrain: %s doesn't match the world's terrain settings; skipped", kly_sb_cstr(&path));
                kly_terrain_tile_data_free(&d);
            } else {
                out->tiles[out->count++] = d;
            }
        }
        kly_sb_free(&path);
    }
    if (all != cols) kly_free(all);
    return true;
}

void kly_terrain_zone_blob_free(KlyTerrainZoneBlob *b) {
    if (!b) return;
    for (uint32_t i = 0; i < b->count; ++i) kly_terrain_tile_data_free(&b->tiles[i]);
    kly_free(b->tiles);
    memset(b, 0, sizeof *b);
}

size_t kly_terrain_zone_blob_bytes(const KlyTerrainZoneBlob *b) {
    size_t n = 0;
    for (uint32_t i = 0; i < b->count; ++i) {
        size_t s = (size_t)b->tiles[i].resolution * b->tiles[i].resolution;
        n += s * 2 + s * b->tiles[i].layer_count + terrain_hole_bytes(b->tiles[i].resolution);
    }
    return n;
}

void kly_terrain_zone_loaded(KlyTerrain *t, KlyZoneKey zone, const KlyTerrainZoneBlob *blob) {
    if (!kly_map_has(&t->zones_loaded, zone)) {
        kly_map_set(&t->zones_loaded, zone, 1);
        KlyTerrainColumn cols[64];
        uint32_t n = kly_terrain_zone_columns(t->world, zone, cols, 64);
        for (uint32_t i = 0; i < n && i < 64; ++i) {
            uint64_t key = kly_terrain_column_key(cols[i]);
            uint64_t refs = kly_map_get_or(&t->col_refs, key, 0) + 1;
            kly_map_set(&t->col_refs, key, refs);
            if (kly_terrain_tile(t, cols[i]) || !blob) continue;
            for (uint32_t k = 0; k < blob->count; ++k)
                if (blob->tiles[k].heights && kly_terrain_column_eq(blob->tiles[k].column, cols[i])) {
                    KlyTerrainTileData copy;
                    terrain_tile_data_copy(&copy, &blob->tiles[k]);
                    if (!kly_terrain_tile_adopt(t, &copy)) kly_terrain_tile_data_free(&copy);
                    break;
                }
        }
    }
}

void kly_terrain_zone_unloaded(KlyTerrain *t, KlyZoneKey zone) {
    if (!kly_map_remove(&t->zones_loaded, zone)) return;
    KlyTerrainColumn cols[64];
    uint32_t n = kly_terrain_zone_columns(t->world, zone, cols, 64);
    for (uint32_t i = 0; i < n && i < 64; ++i) {
        uint64_t key = kly_terrain_column_key(cols[i]);
        uint64_t refs = kly_map_get_or(&t->col_refs, key, 0);
        if (refs > 1) {
            kly_map_set(&t->col_refs, key, refs - 1);
            continue;
        }
        kly_map_remove(&t->col_refs, key);
        KlyTerrainTile *tile = kly_terrain_tile(t, cols[i]);
        if (tile && !tile->pinned) kly_terrain_tile_remove(t, cols[i]);
    }
    terrain_foliage_drop(t, zone);
}

uint32_t kly_terrain_column_refs(const KlyTerrain *t, KlyTerrainColumn c) {
    return (uint32_t)kly_map_get_or(&t->col_refs, kly_terrain_column_key(c), 0);
}

bool kly_terrain_save(KlyTerrain *t) {
    if (!t->root || !t->world) return false;
    bool ok = true;
    uint32_t n = t->tiles.len;
    KlyTerrainColumn *cols = KLY_NEW_ARRAY(KlyTerrainColumn, n ? n : 1);
    kly_terrain_columns(t, cols, n);
    for (uint32_t i = 0; i < n; ++i) {
        KlyTerrainTile *tile = kly_terrain_tile(t, cols[i]);
        if (!tile->dirty) continue;
        KlyStrBuf path = { 0 };
        kly_terrain_tile_path(t->world, t->root, cols[i], &path);
        if (kly_terrain_tile_write_file(kly_sb_cstr(&path), &tile->data)) tile->dirty = false;
        else ok = false;
        kly_sb_free(&path);
    }
    kly_free(cols);
    return ok;
}

uint32_t kly_terrain_load_columns(KlyTerrain *t, const KlyTerrainColumn *cols, uint32_t count) {
    if (!t->root || !t->world) return 0;
    uint32_t loaded = 0;
    for (uint32_t i = 0; i < count; ++i) {
        KlyTerrainTile *have = kly_terrain_tile(t, cols[i]);
        if (have) {
            have->pinned = true;
            continue;
        }
        KlyStrBuf path = { 0 };
        kly_terrain_tile_path(t->world, t->root, cols[i], &path);
        KlyTerrainTileData d;
        bool exists;
        if (kly_terrain_tile_read_file(kly_sb_cstr(&path), &d, &exists)) {
            if (kly_terrain_column_eq(d.column, cols[i]) && kly_terrain_tile_adopt(t, &d)) {
                kly_terrain_tile(t, cols[i])->pinned = true;
                loaded++;
            }
            kly_terrain_tile_data_free(&d);
        }
        kly_sb_free(&path);
    }
    return loaded;
}
