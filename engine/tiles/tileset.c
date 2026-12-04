/* Tileset model, variant transforms and compilation into solver tables. */
#include "tiles/tiles_internal.h"

#include <math.h>

/* ---- boxes ---- */

KlyCellBox kly_cell_box_union(KlyCellBox a, KlyCellBox b) {
    if (kly_cell_box_empty(a)) return b;
    if (kly_cell_box_empty(b)) return a;
    for (int i = 0; i < 3; ++i) {
        a.min[i] = KLY_MIN(a.min[i], b.min[i]);
        a.max[i] = KLY_MAX(a.max[i], b.max[i]);
    }
    return a;
}

KlyCellBox kly_cell_box_intersect(KlyCellBox a, KlyCellBox b) {
    for (int i = 0; i < 3; ++i) {
        a.min[i] = KLY_MAX(a.min[i], b.min[i]);
        a.max[i] = KLY_MIN(a.max[i], b.max[i]);
    }
    return a;
}

bool kly_cell_box_overlaps(KlyCellBox a, KlyCellBox b) {
    return !kly_cell_box_empty(kly_cell_box_intersect(a, b));
}

/* ---- transforms ----
 * The horizontal faces form a ring in quarter-turn order: +X, -Z, -X, +Z.
 * A quarter turn (right-hand rule around +Y) advances one step; the mirror
 * x -> -x maps ring index h to 2 - h. An xform mirrors first, then rotates. */

static const uint8_t face_to_ring[KLY_TILE_FACE_COUNT] = { 0, 2, 0xff, 0xff, 3, 1 };
static const uint8_t ring_to_face[4] = { KLY_FACE_PX, KLY_FACE_NZ, KLY_FACE_NX, KLY_FACE_PZ };

uint32_t kly_xform_face(uint32_t f, uint8_t xform) {
    if (kly_face_is_vertical(f)) return f;
    uint32_t h = face_to_ring[f];
    if (xform & KLY_XFORM_MIRROR) h = (2u - h) & 3u;
    h = (h + (xform & KLY_XFORM_ROT_MASK)) & 3u;
    return ring_to_face[h];
}

uint8_t kly_xform_inverse(uint8_t x) {
    x &= KLY_XFORM_MASK;
    if (x & KLY_XFORM_MIRROR) return x; /* (R^r M)^2 = identity */
    return (uint8_t)((4u - x) & 3u);
}

uint8_t kly_xform_compose(uint8_t a, uint8_t b) {
    /* R^ra M^ma R^rb M^mb = R^(ra + (ma ? -rb : rb)) M^(ma ^ mb) */
    uint32_t ra = a & 3u, rb = b & 3u;
    bool ma = (a & KLY_XFORM_MIRROR) != 0, mb = (b & KLY_XFORM_MIRROR) != 0;
    uint32_t r = (ra + (ma ? 4u - rb : rb)) & 3u;
    return kly_xform(r, ma != mb);
}

uint8_t kly_xform_corners(uint8_t corners, uint8_t xform) {
    uint8_t out = 0;
    for (uint32_t i = 0; i < 8; ++i) {
        if (!(corners & (1u << i))) continue;
        uint32_t dx = i & 1u, dz = (i >> 1) & 1u, dy = i >> 2;
        if (xform & KLY_XFORM_MIRROR) dx = 1u - dx;
        for (uint32_t r = 0; r < (xform & 3u); ++r) {
            uint32_t nx = dz, nz = 1u - dx; /* (x, z) -> (z, -x) */
            dx = nx;
            dz = nz;
        }
        out |= (uint8_t)(1u << (dx + 2u * dz + 4u * dy));
    }
    return out;
}

uint8_t kly_xform_connects(uint8_t connects, uint8_t xform) {
    uint8_t out = 0;
    for (uint32_t k = 0; k < 8; ++k) {
        if (!(connects & (1u << k))) continue;
        uint32_t j = k;
        if (xform & KLY_XFORM_MIRROR) j = (4u - j) & 7u;
        j = (j + 2u * (xform & 3u)) & 7u;
        out |= (uint8_t)(1u << j);
    }
    return out;
}

int kly_connect_index(int32_t dx, int32_t dz) {
    static const int8_t table[3][3] = {
        /* dz = -1, 0, +1 */
        { 3, 4, 5 }, /* dx = -1 */
        { 2, -1, 6 }, /* dx = 0 */
        { 1, 0, 7 }, /* dx = +1 */
    };
    if (dx < -1 || dx > 1 || dz < -1 || dz > 1) return -1;
    return table[dx + 1][dz + 1];
}

const char *kly_tile_layer_name(uint32_t layer) {
    static const char *names[KLY_TILE_LAYER_COUNT] = { "structure", "opening", "trim", "decor" };
    return layer < KLY_TILE_LAYER_COUNT ? names[layer] : "?";
}

const char *kly_tile_state_name(uint32_t state) {
    static const char *names[3] = { "auto", "manual", "pinned" };
    return state < 3 ? names[state] : "?";
}

/* ---- errors ---- */

void tiles_error(KlyTilesetError *err, uint32_t line, const char *fmt, ...) {
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    /* Callers get the message; keep the log quiet (debug) so probing loaders
     * and tests don't spam. kly_tileset_load logs failures as errors. */
    if (line) kly_log_debug("ktiles:%u: %s", line, msg);
    else kly_log_debug("ktiles: %s", msg);
    if (err) {
        snprintf(err->msg, sizeof err->msg, "%s", msg);
        err->line = line;
    }
}

/* ---- model ---- */

void tiles_tiledef_init(KlyTileDef *t, const char *name, uint32_t layer) {
    memset(t, 0, sizeof *t);
    t->name = kly_strdup(name);
    t->weight = 1;
    t->layer = (uint8_t)layer;
    t->rotations = 1;
    t->host_layer = -1;
    for (int f = 0; f < KLY_TILE_FACE_COUNT; ++f) t->faces[f].socket = 0xFFFF;
}

void tiles_tiledef_free(KlyTileDef *t) {
    kly_free(t->name);
    kly_free(t->mesh);
    kly_free(t->material);
    kly_free(t->spawn);
    kly_vec_free(&t->needs);
    kly_vec_free(&t->host);
    kly_vec_free(&t->not_host);
}

void kly_tileset_init(KlyTileset *ts, const char *name) {
    memset(ts, 0, sizeof *ts);
    ts->name = kly_strdup(name ? name : "tileset");
    ts->version = 1;
    ts->grid[0] = ts->grid[1] = ts->grid[2] = 1.0;
}

void kly_tileset_free(KlyTileset *ts) {
    if (!ts) return;
    kly_free(ts->name);
    kly_vec_foreach(KlySocketDef, s, &ts->sockets) kly_free(s->name);
    kly_vec_free(&ts->sockets);
    kly_vec_free(&ts->compat);
    for (uint32_t i = 0; i < ts->tag_count; ++i) kly_free(ts->tags[i]);
    kly_vec_foreach(KlyTileDef, t, &ts->tiles) tiles_tiledef_free(t);
    kly_vec_free(&ts->tiles);
    if (ts->compiled) tiles_compiled_free(ts->compiled);
    memset(ts, 0, sizeof *ts);
}

static void copy_list(KlyTileIndexList *dst, const KlyTileIndexList *src) {
    memset(dst, 0, sizeof *dst);
    for (uint32_t i = 0; i < src->len; ++i) kly_vec_push(dst, src->data[i]);
}

void kly_tileset_copy(KlyTileset *dst, const KlyTileset *src) {
    kly_tileset_init(dst, src->name);
    dst->version = src->version;
    memcpy(dst->grid, src->grid, sizeof dst->grid);
    for (uint32_t i = 0; i < src->sockets.len; ++i) {
        KlySocketDef s = src->sockets.data[i];
        s.name = kly_strdup(s.name);
        kly_vec_push(&dst->sockets, s);
    }
    for (uint32_t i = 0; i < src->compat.len; ++i) kly_vec_push(&dst->compat, src->compat.data[i]);
    for (uint32_t i = 0; i < src->tag_count; ++i) dst->tags[i] = kly_strdup(src->tags[i]);
    dst->tag_count = src->tag_count;
    for (uint32_t i = 0; i < src->tiles.len; ++i) {
        const KlyTileDef *s = &src->tiles.data[i];
        KlyTileDef t = *s;
        t.name = kly_strdup(s->name);
        t.mesh = s->mesh ? kly_strdup(s->mesh) : NULL;
        t.material = s->material ? kly_strdup(s->material) : NULL;
        t.spawn = s->spawn ? kly_strdup(s->spawn) : NULL;
        copy_list(&t.needs, &s->needs);
        copy_list(&t.host, &s->host);
        copy_list(&t.not_host, &s->not_host);
        kly_vec_push(&dst->tiles, t);
    }
}

int32_t kly_tileset_add_socket(KlyTileset *ts, const char *name, bool vertical, KlySocketSymmetry sym) {
    int32_t existing = kly_tileset_find_socket(ts, name);
    if (existing >= 0) return existing;
    if (ts->sockets.len >= 0xFFFE) return -1;
    KlySocketDef s = { 0 };
    s.name = kly_strdup(name);
    s.vertical = vertical;
    s.symmetry = (uint8_t)sym;
    s.self = true;
    kly_vec_push(&ts->sockets, s);
    return (int32_t)ts->sockets.len - 1;
}

void kly_tileset_add_compat(KlyTileset *ts, uint32_t a, uint32_t b) {
    if (a > b) { uint32_t t = a; a = b; b = t; }
    kly_vec_foreach(KlySocketPair, p, &ts->compat) if (p->a == a && p->b == b) return;
    kly_vec_push(&ts->compat, (KlySocketPair){ (uint16_t)a, (uint16_t)b });
}

int32_t kly_tileset_find_tag(const KlyTileset *ts, const char *name) {
    for (uint32_t i = 0; i < ts->tag_count; ++i)
        if (strcmp(ts->tags[i], name) == 0) return (int32_t)i;
    return -1;
}

int32_t kly_tileset_tag(KlyTileset *ts, const char *name) {
    int32_t t = kly_tileset_find_tag(ts, name);
    if (t >= 0) return t;
    if (ts->tag_count >= KLY_TILE_MAX_TAGS) return -1;
    ts->tags[ts->tag_count] = kly_strdup(name);
    return (int32_t)ts->tag_count++;
}

KlyTileDef *kly_tileset_add_tile(KlyTileset *ts, const char *name, uint32_t layer) {
    KlyTileDef *t = kly_vec_push_zero(&ts->tiles);
    tiles_tiledef_init(t, name, layer);
    return t;
}

int32_t kly_tileset_find_socket(const KlyTileset *ts, const char *name) {
    for (uint32_t i = 0; i < ts->sockets.len; ++i)
        if (strcmp(ts->sockets.data[i].name, name) == 0) return (int32_t)i;
    return -1;
}

int32_t kly_tileset_find_tile(const KlyTileset *ts, const char *name) {
    for (uint32_t i = 0; i < ts->tiles.len; ++i)
        if (strcmp(ts->tiles.data[i].name, name) == 0) return (int32_t)i;
    return -1;
}

bool kly_tileset_check_grid(const KlyTileset *ts, const double cell[3], KlyTilesetError *err) {
    static const char axis[3] = { 'X', 'Y', 'Z' };
    for (int i = 0; i < 3; ++i) {
        double u = ts->grid[i];
        if (!(u > 0.0) || !(cell[i] > 0.0)) {
            tiles_error(err, 0, "grid unit and cell size must be positive (%c)", axis[i]);
            return false;
        }
        double n = cell[i] / u;
        double r = floor(n + 0.5);
        /* exact multiple up to rounding of the decimal inputs */
        if (r < 1.0 || fabs(n - r) > 1e-9 * KLY_MAX(1.0, r)) {
            tiles_error(err, 0, "grid unit %g does not divide cell size %g on %c", u, cell[i], axis[i]);
            return false;
        }
        if (r > KLY_TILES_PER_CELL_MAX) {
            tiles_error(err, 0, "grid unit %g gives %.0f tiles per %g m cell on %c (at most %d)", u, r, cell[i],
                        axis[i], KLY_TILES_PER_CELL_MAX);
            return false;
        }
    }
    return true;
}

bool kly_tileset_tiles_per_cell(const KlyTileset *ts, const double cell[3], int32_t out[3], KlyTilesetError *err) {
    KlyTilesetError local;
    if (!kly_tileset_check_grid(ts, cell, err ? err : &local)) return false;
    for (int i = 0; i < 3; ++i) out[i] = (int32_t)floor(cell[i] / ts->grid[i] + 0.5);
    return true;
}

/* ---- socket matching ---- */

uint8_t tiles_canonical_orient(uint8_t o, uint8_t sym) {
    /* Orientation g is equivalent to g*h for every h in the socket's
     * stabiliser, so reduce to a coset representative. */
    switch (sym) {
    case KLY_SOCKET_SYM_ALL: return 0;
    case KLY_SOCKET_SYM_ROT2: return (uint8_t)((o & 1u) | (o & KLY_XFORM_MIRROR));
    case KLY_SOCKET_SYM_MIRROR: return (uint8_t)(o & 3u);
    case KLY_SOCKET_SYM_AXIS: return (uint8_t)(o & 1u);
    case KLY_SOCKET_SYM_NONE: return (uint8_t)(o & KLY_XFORM_MASK);
    default: return (uint8_t)(o & 1u); /* horizontal: flip bit */
    }
}

static bool labels_compatible(const KlyTileset *ts, uint32_t a, uint32_t b) {
    const KlySocketDef *sa = &ts->sockets.data[a], *sb = &ts->sockets.data[b];
    if (sa->any || sb->any) return true;
    if (a == b) return sa->self;
    uint32_t lo = KLY_MIN(a, b), hi = KLY_MAX(a, b);
    kly_vec_foreach(KlySocketPair, p, &ts->compat) if (p->a == lo && p->b == hi) return true;
    return false;
}

bool tiles_socket_match(const KlyTileset *ts, KlySocketRef a, KlySocketRef b, bool vertical) {
    if (!labels_compatible(ts, a.socket, b.socket)) return false;
    const KlySocketDef *sa = &ts->sockets.data[a.socket], *sb = &ts->sockets.data[b.socket];
    if (sa->any || sb->any) return true;
    if (!vertical) {
        /* Asymmetric profiles meet their mirror image. */
        if (sa->symmetry == KLY_SOCKET_ASYMMETRIC && sb->symmetry == KLY_SOCKET_ASYMMETRIC)
            return ((a.orient ^ b.orient) & 1u) != 0;
        return true;
    }
    if (sa->symmetry == KLY_SOCKET_SYM_ALL || sb->symmetry == KLY_SOCKET_SYM_ALL) return true;
    return tiles_canonical_orient(a.orient, sa->symmetry) == tiles_canonical_orient(b.orient, sb->symmetry);
}

/* ---- compilation ---- */

static void layer_free(LayerTables *L) {
    kly_free(L->variants);
    kly_free(L->weights);
    for (int f = 0; f < KLY_TILE_FACE_COUNT; ++f) kly_free(L->prop[f]);
    kly_free(L->corners);
    kly_free(L->connects);
    kly_free(L->height_min);
    kly_free(L->height_max);
    kly_free(L->need_mask);
    kly_free(L->need_faces);
    kly_free(L->tile_max);
    for (int h = 0; h < KLY_TILE_LAYER_COUNT; ++h) kly_free(L->hosted[h]);
}

void tiles_compiled_free(KlyTilesetCompiled *c) {
    for (int l = 0; l < KLY_TILE_LAYER_COUNT; ++l) layer_free(&c->layer[l]);
    kly_free(c->variant_of);
    kly_free(c);
}

bool kly_tileset_is_compiled(const KlyTileset *ts) { return ts->compiled != NULL; }
uint64_t kly_tile_spawn_guid(const char *world_key, int32_t x, int32_t y, int32_t z, uint32_t layer) {
    uint64_t h = kly_hash_combine(kly_hash_cstr(world_key ? world_key : ""), 0x74696c6573706177ull); /* "tilespaw" */
    h = kly_hash_combine(h, ((uint64_t)(uint32_t)x << 32) | (uint32_t)z);
    h = kly_hash_combine(h, ((uint64_t)(uint32_t)y << 8) | layer);
    return h ? h : 1;
}

uint64_t kly_tileset_hash(const KlyTileset *ts) { return ts->compiled ? ts->compiled->hash : 0; }

uint32_t kly_tileset_variant_count(const KlyTileset *ts, uint32_t layer) {
    return ts->compiled && layer < KLY_TILE_LAYER_COUNT ? ts->compiled->layer[layer].count : 0;
}

const KlyTileVariant *kly_tileset_variant(const KlyTileset *ts, uint32_t layer, uint32_t i) {
    if (!ts->compiled || layer >= KLY_TILE_LAYER_COUNT || i >= ts->compiled->layer[layer].count) return NULL;
    return &ts->compiled->layer[layer].variants[i];
}

int32_t kly_tileset_find_variant(const KlyTileset *ts, KlyTileCell c) {
    if (!ts->compiled) return -1;
    return tiles_variant_of(ts, c);
}

bool kly_tileset_compatible(const KlyTileset *ts, uint32_t layer, uint32_t a, uint32_t face, uint32_t b) {
    const LayerTables *L = tiles_layer(ts, layer);
    if (a >= L->count || b >= L->count) return false;
    return tmask_test(&L->prop[face][a], b);
}

static bool list_has(const KlyTileIndexList *l, uint32_t v) {
    for (uint32_t i = 0; i < l->len; ++i)
        if (l->data[i] == v) return true;
    return false;
}

static bool validate(const KlyTileset *ts, KlyTilesetError *err) {
    if (ts->tiles.len >= KLY_TILE_SOLVE) {
        tiles_error(err, 0, "too many tiles (%u)", ts->tiles.len);
        return false;
    }
    for (uint32_t i = 0; i < ts->compat.len; ++i) {
        KlySocketPair p = ts->compat.data[i];
        if (p.a >= ts->sockets.len || p.b >= ts->sockets.len) {
            tiles_error(err, 0, "compat pair %u references an unknown socket", i);
            return false;
        }
        const KlySocketDef *a = &ts->sockets.data[p.a], *b = &ts->sockets.data[p.b];
        if (a->vertical != b->vertical) {
            tiles_error(err, a->line, "compat \"%s\" \"%s\": a vertical socket can't pair with a horizontal one",
                        a->name, b->name);
            return false;
        }
        if (a->vertical && a->symmetry != b->symmetry && a->symmetry != KLY_SOCKET_SYM_ALL &&
            b->symmetry != KLY_SOCKET_SYM_ALL) {
            tiles_error(err, a->line, "compat \"%s\" \"%s\": vertical sockets need the same symmetry", a->name,
                        b->name);
            return false;
        }
    }
    for (uint32_t i = 0; i < ts->tiles.len; ++i) {
        const KlyTileDef *t = &ts->tiles.data[i];
        if (t->layer >= KLY_TILE_LAYER_COUNT) {
            tiles_error(err, t->line, "tile \"%s\": bad layer", t->name);
            return false;
        }
        if (t->rotations != 1 && t->rotations != 2 && t->rotations != 4) {
            tiles_error(err, t->line, "tile \"%s\": rotations must be 1, 2 or 4", t->name);
            return false;
        }
        for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f) {
            uint16_t s = t->faces[f].socket;
            if (s >= ts->sockets.len) {
                tiles_error(err, t->line, "tile \"%s\": face %u has no socket", t->name, f);
                return false;
            }
            if (ts->sockets.data[s].vertical != kly_face_is_vertical(f)) {
                tiles_error(err, t->line, "tile \"%s\": socket \"%s\" is %s but used on a %s face", t->name,
                            ts->sockets.data[s].name, ts->sockets.data[s].vertical ? "vertical" : "horizontal",
                            kly_face_is_vertical(f) ? "vertical" : "horizontal");
                return false;
            }
        }
        for (uint32_t k = 0; k < t->needs.len; ++k) {
            uint32_t n = t->needs.data[k];
            if (n >= ts->tiles.len || ts->tiles.data[n].layer != t->layer) {
                tiles_error(err, t->line, "tile \"%s\": needs a tile of the same layer", t->name);
                return false;
            }
        }
        if (t->host_layer >= 0) {
            if (t->host_layer >= (int)t->layer) {
                tiles_error(err, t->line, "tile \"%s\": host layer must be below the tile's layer", t->name);
                return false;
            }
            for (uint32_t k = 0; k < t->host.len + t->not_host.len; ++k) {
                uint32_t h = k < t->host.len ? t->host.data[k] : t->not_host.data[k - t->host.len];
                if (h >= ts->tiles.len || ts->tiles.data[h].layer != (uint32_t)t->host_layer) {
                    tiles_error(err, t->line, "tile \"%s\": host tiles must be on layer %s", t->name,
                                kly_tile_layer_name((uint32_t)t->host_layer));
                    return false;
                }
            }
        }
        if (t->height_min > t->height_max && t->has_height) {
            tiles_error(err, t->line, "tile \"%s\": height min > max", t->name);
            return false;
        }
    }
    return true;
}

bool kly_tileset_compile(KlyTileset *ts, KlyTilesetError *err) {
    if (ts->compiled) {
        tiles_compiled_free(ts->compiled);
        ts->compiled = NULL;
    }
    if (!validate(ts, err)) return false;

    KlyTilesetCompiled *c = KLY_NEW(KlyTilesetCompiled);
    c->tile_count = ts->tiles.len;
    c->variant_of = (int16_t *)kly_alloc(sizeof(int16_t) * 8u * (ts->tiles.len ? ts->tiles.len : 1));
    for (uint32_t i = 0; i < 8u * ts->tiles.len; ++i) c->variant_of[i] = -1;

    /* Expand variants per layer, in tile order then mirror then rotation. */
    for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) {
        uint32_t n = 0;
        for (uint32_t i = 0; i < ts->tiles.len; ++i) {
            const KlyTileDef *t = &ts->tiles.data[i];
            if (t->layer == l) n += (uint32_t)t->rotations * (t->mirror ? 2u : 1u);
        }
        if (n > KLY_TILE_MAX_VARIANTS) {
            tiles_error(err, 0, "layer %s has %u variants (max %u)", kly_tile_layer_name(l), n,
                        KLY_TILE_MAX_VARIANTS);
            tiles_compiled_free(c);
            return false;
        }
        LayerTables *L = &c->layer[l];
        L->count = n;
        L->variants = KLY_NEW_ARRAY(KlyTileVariant, n ? n : 1);
        L->weights = KLY_NEW_ARRAY(uint32_t, n ? n : 1);
        uint32_t v = 0;
        for (uint32_t i = 0; i < ts->tiles.len; ++i) {
            const KlyTileDef *t = &ts->tiles.data[i];
            if (t->layer != l) continue;
            for (uint32_t m = 0; m < (t->mirror ? 2u : 1u); ++m) {
                for (uint32_t r = 0; r < t->rotations; ++r) {
                    uint8_t x = kly_xform(r, m != 0);
                    KlyTileVariant *var = &L->variants[v];
                    var->tile = (uint16_t)i;
                    var->xform = x;
                    var->weight = t->weight;
                    L->weights[v] = t->weight;
                    for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f) {
                        KlySocketRef s = t->faces[f];
                        uint32_t wf = kly_xform_face(f, x);
                        if (kly_face_is_vertical(f)) s.orient = kly_xform_compose(x, s.orient);
                        else s.orient = (uint8_t)((s.orient ^ (m ? 1u : 0u)) & 1u);
                        var->faces[wf] = s;
                    }
                    var->corners = kly_xform_corners(t->corners, x);
                    var->connects = kly_xform_connects(t->connects, x);
                    c->variant_of[i * 8u + x] = (int16_t)v;
                    tmask_set(&L->all, v);
                    v++;
                }
            }
        }
    }

    /* Per-layer tables. */
    for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) {
        LayerTables *L = &c->layer[l];
        uint32_t n = L->count;
        for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f) L->prop[f] = KLY_NEW_ARRAY(TMask, n ? n : 1);
        for (uint32_t v = 0; v < n; ++v) {
            const KlyTileVariant *var = &L->variants[v];
            const KlyTileDef *t = &ts->tiles.data[var->tile];
            L->layer_tags |= t->tags;
            for (uint32_t b = 0; b < KLY_TILE_MAX_TAGS; ++b)
                if (t->tags & (1u << b)) tmask_set(&L->tag[b], v);
            if (t->corner_rule != KLY_CORNERS_NONE) L->has_corners = true;
            if (t->has_connects) L->has_connects = true;
            if (t->flags & KLY_TILE_EXTERIOR_ONLY) tmask_set(&L->exterior_only, v);
            if (t->flags & KLY_TILE_GROUNDED) tmask_set(&L->grounded, v);
            if (!(t->flags & KLY_TILE_EMPTY)) tmask_set(&L->support, v);
            if (t->has_height) L->has_height = true;
            if (t->needs.len) L->has_need = true;
            if (t->max_count) L->has_max = true;
        }
        /* Adjacency: one symmetric relation, then the bitset tables. */
        for (uint32_t a = 0; a < n; ++a) {
            for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; f += 2) {
                uint32_t g = f + 1; /* opposite face */
                for (uint32_t b = 0; b < n; ++b) {
                    /* b sits across face f of a: a.faces[f] meets b.faces[g] */
                    bool ok = tiles_socket_match(ts, L->variants[a].faces[f], L->variants[b].faces[g],
                                                 kly_face_is_vertical(f));
                    if (ok && f == KLY_FACE_PY) {
                        /* b above a */
                        if (tmask_test(&L->grounded, b) && !tmask_test(&L->support, a)) ok = false;
                    }
                    if (ok) {
                        tmask_set(&L->prop[f][a], b);
                        tmask_set(&L->prop[g][b], a);
                    }
                }
            }
        }
        if (L->has_corners) {
            L->corners = KLY_NEW_ARRAY(TMask, 256);
            for (uint32_t v = 0; v < n; ++v) {
                const KlyTileDef *t = &ts->tiles.data[L->variants[v].tile];
                for (uint32_t mask = 0; mask < 256; ++mask) {
                    if (t->corner_rule == KLY_CORNERS_ANY ||
                        (t->corner_rule == KLY_CORNERS_MASK && L->variants[v].corners == mask))
                        tmask_set(&L->corners[mask], v);
                }
            }
        }
        if (L->has_connects) {
            L->connects = KLY_NEW_ARRAY(TMask, 256);
            for (uint32_t v = 0; v < n; ++v) {
                const KlyTileDef *t = &ts->tiles.data[L->variants[v].tile];
                if (t->has_connects) tmask_set(&L->connects[L->variants[v].connects], v);
            }
        }
        if (L->has_height) {
            L->height_min = KLY_NEW_ARRAY(int32_t, n);
            L->height_max = KLY_NEW_ARRAY(int32_t, n);
            for (uint32_t v = 0; v < n; ++v) {
                const KlyTileDef *t = &ts->tiles.data[L->variants[v].tile];
                L->height_min[v] = t->has_height ? t->height_min : INT32_MIN;
                L->height_max[v] = t->has_height ? t->height_max : INT32_MAX;
                if (t->has_height) tmask_set(&L->height_limited, v);
            }
        }
        if (L->has_need) {
            L->need_mask = KLY_NEW_ARRAY(TMask, n);
            L->need_faces = KLY_NEW_ARRAY(uint8_t, n);
            for (uint32_t v = 0; v < n; ++v) {
                const KlyTileDef *t = &ts->tiles.data[L->variants[v].tile];
                if (!t->needs.len) continue;
                tmask_set(&L->need_any, v);
                L->need_faces[v] = t->needs_faces ? t->needs_faces : 0x3f;
                for (uint32_t u = 0; u < n; ++u)
                    if (list_has(&t->needs, L->variants[u].tile)) tmask_set(&L->need_mask[v], u);
            }
        }
        if (L->has_max) {
            L->tile_max = KLY_NEW_ARRAY(uint32_t, ts->tiles.len);
            for (uint32_t i = 0; i < ts->tiles.len; ++i)
                if (ts->tiles.data[i].layer == l) L->tile_max[i] = ts->tiles.data[i].max_count;
        }
        /* Host rules against each lower layer. */
        for (uint32_t h = 0; h < l; ++h) {
            bool any = false;
            for (uint32_t v = 0; v < n; ++v)
                if (ts->tiles.data[L->variants[v].tile].host_layer == (int)h) any = true;
            if (!any) continue;
            const LayerTables *H = &c->layer[h];
            L->hosted[h] = KLY_NEW_ARRAY(TMask, H->count ? H->count : 1);
            for (uint32_t v = 0; v < n; ++v) {
                const KlyTileVariant *var = &L->variants[v];
                const KlyTileDef *t = &ts->tiles.data[var->tile];
                if (t->host_layer != (int)h) {
                    tmask_set(&L->hosted_none[h], v);
                    for (uint32_t hv = 0; hv < H->count; ++hv) tmask_set(&L->hosted[h][hv], v);
                    continue;
                }
                if (!t->host.len) tmask_set(&L->hosted_none[h], v); /* only "not-on" rules */
                for (uint32_t hv = 0; hv < H->count; ++hv) {
                    const KlyTileVariant *hvar = &H->variants[hv];
                    bool ok = true;
                    if (t->host.len && !list_has(&t->host, hvar->tile)) ok = false;
                    if (list_has(&t->not_host, hvar->tile)) ok = false;
                    if (ok && t->host_align && hvar->xform != var->xform) ok = false;
                    if (ok) tmask_set(&L->hosted[h][hv], v);
                }
            }
        }
    }

    ts->compiled = c;
    KlyStrBuf sb = { 0 };
    tiles_write(ts, &sb, false); /* the solve's inputs: spawns aren't */
    c->hash = kly_hash_bytes(sb.data, sb.len, 0x6b74696c6573ull);
    kly_sb_free(&sb);
    return true;
}
