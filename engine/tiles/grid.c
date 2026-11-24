/* Sparse chunked tile grid, validation and zone-section serialization. */
#include "tiles/tiles_internal.h"

#include <stdlib.h>

#define CHUNK_SHIFT 4
#define CHUNK_DIM (1 << CHUNK_SHIFT)
#define CHUNK_CELLS (CHUNK_DIM * CHUNK_DIM * CHUNK_DIM)
#define CHUNK_MASK (CHUNK_DIM - 1)

/* Chunks are keyed by their coordinates packed into 21 bits per axis
 * (tiles_pack_cell), which covers tiles in [-2^24, 2^24). Tile coordinates
 * reach +-2^30 (2^20 cells at up to KLY_TILES_PER_CELL_MAX tiles), so chunks
 * whose coordinates alias in the packed key share a map slot and are
 * chained, each holding its exact coordinates: lookups never alias, and a
 * grid with no aliasing chunks behaves (and iterates) exactly as a flat map. */
typedef struct Chunk {
    int32_t cx, cy, cz;
    struct Chunk *next;  /* next chunk with the same packed key */
    uint16_t *tile[KLY_TILE_LAYER_COUNT];
    uint8_t *xform[KLY_TILE_LAYER_COUNT];
    uint32_t count[KLY_TILE_LAYER_COUNT];
} Chunk;

struct KlyTileGrid {
    KlyMap chunks;  /* packed chunk coord -> Chunk* */
    uint64_t total;
};

static inline uint32_t local_index(int32_t x, int32_t y, int32_t z) {
    return ((uint32_t)(y & CHUNK_MASK) * CHUNK_DIM + (uint32_t)(z & CHUNK_MASK)) * CHUNK_DIM + (uint32_t)(x & CHUNK_MASK);
}

static uint64_t chunk_key(int32_t cx, int32_t cy, int32_t cz) { return tiles_pack_cell(cx, cy, cz); }

static Chunk *find_chunk(const KlyTileGrid *g, int32_t x, int32_t y, int32_t z) {
    int32_t cx = x >> CHUNK_SHIFT, cy = y >> CHUNK_SHIFT, cz = z >> CHUNK_SHIFT;
    uint64_t v;
    if (!kly_map_get(&g->chunks, chunk_key(cx, cy, cz), &v)) return NULL;
    for (Chunk *c = (Chunk *)(uintptr_t)v; c; c = c->next)
        if (c->cx == cx && c->cy == cy && c->cz == cz) return c;
    return NULL;
}

/* Every chunk: map slots in insertion order, then each slot's chain. */
#define FOR_EACH_CHUNK(g, c)                                                                   \
    for (uint32_t ci_ = 0; ci_ < (g)->chunks.count; ++ci_)                                     \
        for (Chunk *c = (Chunk *)(uintptr_t)(g)->chunks.values[ci_]; c; c = c->next)

KlyTileGrid *kly_tile_grid_create(void) { return KLY_NEW(KlyTileGrid); }

static void chunk_free(Chunk *c) {
    for (int l = 0; l < KLY_TILE_LAYER_COUNT; ++l) {
        kly_free(c->tile[l]);
        kly_free(c->xform[l]);
    }
    kly_free(c);
}

void kly_tile_grid_clear(KlyTileGrid *g) {
    for (uint32_t i = 0; i < g->chunks.count; ++i)
        for (Chunk *c = (Chunk *)(uintptr_t)g->chunks.values[i], *next; c; c = next) {
            next = c->next;
            chunk_free(c);
        }
    kly_map_clear(&g->chunks);
    g->total = 0;
}

void kly_tile_grid_destroy(KlyTileGrid *g) {
    if (!g) return;
    kly_tile_grid_clear(g);
    kly_map_free(&g->chunks);
    kly_free(g);
}

KlyTileCell kly_tile_grid_get(const KlyTileGrid *g, int32_t x, int32_t y, int32_t z, uint32_t layer) {
    Chunk *c = find_chunk(g, x, y, z);
    if (!c || layer >= KLY_TILE_LAYER_COUNT || !c->tile[layer]) return KLY_TILE_CELL_NONE;
    uint32_t i = local_index(x, y, z);
    return kly_tile_cell(c->tile[layer][i], c->xform[layer][i]);
}

bool kly_tile_grid_set(KlyTileGrid *g, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell v) {
    KLY_CHECK(layer < KLY_TILE_LAYER_COUNT);
    if (v.tile >= KLY_TILE_SOLVE) v = KLY_TILE_CELL_NONE;
    uint64_t key = chunk_key(x >> CHUNK_SHIFT, y >> CHUNK_SHIFT, z >> CHUNK_SHIFT);
    Chunk *c = find_chunk(g, x, y, z);
    uint32_t i = local_index(x, y, z);
    if (v.tile == KLY_TILE_NONE) {
        if (!c || !c->tile[layer] || c->tile[layer][i] == KLY_TILE_NONE) return false;
        c->tile[layer][i] = KLY_TILE_NONE;
        c->xform[layer][i] = 0;
        g->total--;
        if (--c->count[layer] == 0) {
            kly_free(c->tile[layer]);
            kly_free(c->xform[layer]);
            c->tile[layer] = NULL;
            c->xform[layer] = NULL;
            bool empty = true;
            for (int l = 0; l < KLY_TILE_LAYER_COUNT; ++l)
                if (c->count[l]) empty = false;
            if (empty) {
                Chunk *head = (Chunk *)(uintptr_t)kly_map_get_or(&g->chunks, key, 0);
                if (head == c) {
                    if (c->next) kly_map_set(&g->chunks, key, (uint64_t)(uintptr_t)c->next);
                    else kly_map_remove(&g->chunks, key);
                } else {
                    Chunk *p = head;
                    while (p->next != c) p = p->next;
                    p->next = c->next;
                }
                chunk_free(c);
            }
        }
        return true;
    }
    if (!c) {
        c = KLY_NEW(Chunk);
        c->cx = x >> CHUNK_SHIFT;
        c->cy = y >> CHUNK_SHIFT;
        c->cz = z >> CHUNK_SHIFT;
        uint64_t hv;
        if (kly_map_get(&g->chunks, key, &hv)) {
            Chunk *p = (Chunk *)(uintptr_t)hv;
            while (p->next) p = p->next;
            p->next = c;
        } else {
            kly_map_set(&g->chunks, key, (uint64_t)(uintptr_t)c);
        }
    }
    if (!c->tile[layer]) {
        c->tile[layer] = (uint16_t *)kly_alloc(sizeof(uint16_t) * CHUNK_CELLS);
        for (uint32_t k = 0; k < CHUNK_CELLS; ++k) c->tile[layer][k] = KLY_TILE_NONE;
        c->xform[layer] = (uint8_t *)kly_calloc(CHUNK_CELLS, 1);
    }
    if (c->tile[layer][i] == v.tile && c->xform[layer][i] == v.xform) return false;
    if (c->tile[layer][i] == KLY_TILE_NONE) {
        c->count[layer]++;
        g->total++;
    }
    c->tile[layer][i] = v.tile;
    c->xform[layer][i] = v.xform;
    return true;
}

uint64_t kly_tile_grid_count(const KlyTileGrid *g) { return g->total; }

/* Entries in a box, sorted (layer, y, z, x). */
typedef struct Entry {
    int32_t x, y, z;
    uint32_t layer;
    KlyTileCell c;
} Entry;
typedef KlyVec(Entry) EntryVec;

static int entry_cmp(const void *pa, const void *pb) {
    const Entry *a = pa, *b = pb;
    if (a->layer != b->layer) return a->layer < b->layer ? -1 : 1;
    if (a->y != b->y) return a->y < b->y ? -1 : 1;
    if (a->z != b->z) return a->z < b->z ? -1 : 1;
    if (a->x != b->x) return a->x < b->x ? -1 : 1;
    return 0;
}

static void collect(const KlyTileGrid *g, KlyCellBox box, EntryVec *out) {
    FOR_EACH_CHUNK(g, c) {
        KlyCellBox cb = kly_cell_box(c->cx * CHUNK_DIM, c->cy * CHUNK_DIM, c->cz * CHUNK_DIM, (c->cx + 1) * CHUNK_DIM,
                                     (c->cy + 1) * CHUNK_DIM, (c->cz + 1) * CHUNK_DIM);
        KlyCellBox ib = kly_cell_box_intersect(cb, box);
        if (kly_cell_box_empty(ib)) continue;
        for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) {
            if (!c->tile[l]) continue;
            for (int32_t y = ib.min[1]; y < ib.max[1]; ++y)
                for (int32_t z = ib.min[2]; z < ib.max[2]; ++z)
                    for (int32_t x = ib.min[0]; x < ib.max[0]; ++x) {
                        uint32_t i = local_index(x, y, z);
                        if (c->tile[l][i] == KLY_TILE_NONE) continue;
                        kly_vec_push(out, (Entry){ x, y, z, l, kly_tile_cell(c->tile[l][i], c->xform[l][i]) });
                    }
        }
    }
    if (out->len > 1) qsort(out->data, out->len, sizeof(Entry), entry_cmp);
}

bool kly_tile_grid_bounds(const KlyTileGrid *g, KlyCellBox *out) {
    bool any = false;
    KlyCellBox b = { { 0, 0, 0 }, { 0, 0, 0 } };
    FOR_EACH_CHUNK(g, c) {
        for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) {
            if (!c->tile[l]) continue;
            for (uint32_t i = 0; i < CHUNK_CELLS; ++i) {
                if (c->tile[l][i] == KLY_TILE_NONE) continue;
                int32_t x = c->cx * CHUNK_DIM + (int32_t)(i & CHUNK_MASK);
                int32_t z = c->cz * CHUNK_DIM + (int32_t)((i >> CHUNK_SHIFT) & CHUNK_MASK);
                int32_t y = c->cy * CHUNK_DIM + (int32_t)(i >> (2 * CHUNK_SHIFT));
                KlyCellBox cb = kly_cell_box(x, y, z, x + 1, y + 1, z + 1);
                b = any ? kly_cell_box_union(b, cb) : cb;
                any = true;
            }
        }
    }
    if (out) *out = b;
    return any;
}

uint64_t kly_tile_grid_hash(const KlyTileGrid *g, KlyCellBox box) {
    EntryVec v = { 0 };
    collect(g, box, &v);
    uint64_t h = 0x74696c65ull;
    kly_vec_foreach(Entry, e, &v) {
        uint64_t k = tiles_pack_cell(e->x, e->y, e->z) ^ ((uint64_t)e->layer << 63);
        h = kly_hash_combine(h, k);
        /* Coordinates past 21 bits add their high bits, so far tiles don't
         * alias near ones (and hashes of near content are unchanged). */
        uint64_t hi = ((uint64_t)((uint32_t)e->x >> 21) | ((uint64_t)((uint32_t)e->y >> 21) << 11) |
                       ((uint64_t)((uint32_t)e->z >> 21) << 22));
        bool near = tiles_sext21((uint64_t)(uint32_t)e->x) == e->x && tiles_sext21((uint64_t)(uint32_t)e->y) == e->y &&
                    tiles_sext21((uint64_t)(uint32_t)e->z) == e->z;
        if (!near) h = kly_hash_combine(h, hi);
        h = kly_hash_combine(h, ((uint64_t)e->c.tile << 8) | e->c.xform);
    }
    kly_vec_free(&v);
    return h;
}

void kly_tile_grid_copy_box(KlyTileGrid *dst, const KlyTileGrid *src, KlyCellBox box) {
    EntryVec v = { 0 };
    collect(src, box, &v);
    kly_vec_foreach(Entry, e, &v) kly_tile_grid_set(dst, e->x, e->y, e->z, e->layer, e->c);
    kly_vec_free(&v);
}

void kly_tile_grid_visit(const KlyTileGrid *g, KlyCellBox box, KlyTileGridVisitFn fn, void *user) {
    EntryVec v = { 0 };
    collect(g, box, &v);
    kly_vec_foreach(Entry, e, &v) fn(user, e->x, e->y, e->z, e->layer, e->c);
    kly_vec_free(&v);
}

/* ---- validation ---- */

static inline bool cell_manual(KlyTileCell c) { return kly_tile_cell_state(c) == KLY_TILE_STATE_MANUAL; }

static bool violation(KlyTileViolation *out, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c,
                      KlyIVec3 other, uint32_t other_layer, KlyTileCell oc, uint32_t rule, uint32_t face) {
    if (out) {
        out->cell = kly_iv3(x, y, z);
        out->layer = layer;
        out->other = other;
        out->other_layer = other_layer;
        out->rule = (uint8_t)rule;
        out->face = (uint8_t)face;
        out->cause = (uint8_t)(cell_manual(c) || cell_manual(oc) ? KLY_CAUSE_OVERRIDE : KLY_CAUSE_SOLVER);
    }
    return false;
}

bool kly_tile_grid_check_cell(const KlyTileGrid *g, const KlyTileset *ts, int32_t x, int32_t y, int32_t z,
                              uint32_t layer, uint32_t rules, int32_t ground_y, KlyTileViolation *out) {
    KLY_CHECK(ts->compiled && layer < KLY_TILE_LAYER_COUNT);
    KlyTileCell c = kly_tile_grid_get(g, x, y, z, layer);
    if (c.tile == KLY_TILE_NONE) return true;
    const LayerTables *L = tiles_layer(ts, layer);
    KlyIVec3 self = kly_iv3(x, y, z);
    int32_t va = tiles_variant_of(ts, c);
    if (va < 0 || ts->tiles.data[c.tile].layer != layer)
        return (rules & KLY_RULE_VARIANT) ? violation(out, x, y, z, layer, c, self, layer, c, KLY_RULE_VARIANT, 0)
                                          : true; /* nothing else can be checked */
    if (rules & KLY_RULE_SOCKET) {
        for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f) {
            KlyIVec3 o = kly_iv3(x + kly_face_dx(f), y + kly_face_dy(f), z + kly_face_dz(f));
            KlyTileCell n = kly_tile_grid_get(g, o.x, o.y, o.z, layer);
            if (n.tile == KLY_TILE_NONE) continue;
            int32_t vb = tiles_variant_of(ts, n);
            if (vb < 0 || !tmask_test(&L->prop[f][va], (uint32_t)vb))
                return violation(out, x, y, z, layer, c, o, layer, n, KLY_RULE_SOCKET, f);
        }
    }
    if (rules & KLY_RULE_HOST) {
        for (uint32_t h = 0; h < layer; ++h) {
            if (!L->hosted[h]) continue;
            KlyTileCell hc = kly_tile_grid_get(g, x, y, z, h);
            int32_t hv = hc.tile == KLY_TILE_NONE ? -1 : tiles_variant_of(ts, hc);
            const TMask *allowed = hv < 0 ? &L->hosted_none[h] : &L->hosted[h][hv];
            if (!tmask_test(allowed, (uint32_t)va)) return violation(out, x, y, z, layer, c, self, h, hc, KLY_RULE_HOST, 0);
        }
    }
    if ((rules & KLY_RULE_GROUNDED) && y > ground_y && tmask_test(&L->grounded, (uint32_t)va) &&
        kly_tile_grid_get(g, x, y - 1, z, layer).tile == KLY_TILE_NONE)
        return violation(out, x, y, z, layer, c, self, layer, c, KLY_RULE_GROUNDED, 0);
    if ((rules & KLY_RULE_NEEDS) && L->has_need && tmask_test(&L->need_any, (uint32_t)va)) {
        bool ok = false;
        for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT && !ok; ++f) {
            if (!(L->need_faces[va] & (1u << f))) continue;
            KlyTileCell n = kly_tile_grid_get(g, x + kly_face_dx(f), y + kly_face_dy(f), z + kly_face_dz(f), layer);
            int32_t vb = n.tile == KLY_TILE_NONE ? -1 : tiles_variant_of(ts, n);
            if (vb >= 0 && tmask_test(&L->need_mask[va], (uint32_t)vb)) ok = true;
        }
        if (!ok) return violation(out, x, y, z, layer, c, self, layer, c, KLY_RULE_NEEDS, 0);
    }
    return true;
}

uint32_t kly_tile_grid_validate_ex(const KlyTileGrid *g, const KlyTileset *ts, KlyCellBox box, uint32_t rules,
                                   int32_t ground_y, KlyTileViolationList *out) {
    KLY_CHECK(ts->compiled);
    EntryVec v = { 0 };
    collect(g, box, &v);
    uint32_t violations = 0;
    kly_vec_foreach(Entry, e, &v) {
        KlyTileViolation tv;
        if (kly_tile_grid_check_cell(g, ts, e->x, e->y, e->z, e->layer, rules, ground_y, &tv)) continue;
        violations++;
        if (out) kly_vec_push(out, tv);
    }
    kly_vec_free(&v);
    return violations;
}

uint32_t kly_tile_grid_validate(const KlyTileGrid *g, const KlyTileset *ts, KlyCellBox box, KlyIVec3List *bad) {
    KLY_CHECK(ts->compiled);
    EntryVec v = { 0 };
    collect(g, box, &v);
    uint32_t violations = 0;
    kly_vec_foreach(Entry, e, &v) {
        if (kly_tile_grid_check_cell(g, ts, e->x, e->y, e->z, e->layer, KLY_RULES_BASIC, 0, NULL)) continue;
        violations++;
        if (bad) kly_vec_push(bad, kly_iv3(e->x, e->y, e->z));
    }
    kly_vec_free(&v);
    return violations;
}

/* ---- sections ---- */

static void collect_owned(const KlyTileGrid *g, const KlyTileSection *s, EntryVec *out) {
    collect(g, s->box, out);
    if (!s->owner) return;
    uint32_t w = 0;
    for (uint32_t i = 0; i < out->len; ++i) {
        Entry e = out->data[i];
        if (s->owner(s->owner_user, e.x, e.y, e.z) == s->owner_key) out->data[w++] = e;
    }
    out->len = w;
}

/* Rows: runs of entries with the same (layer, y, z), x gaps of up to 2 cells
 * bridged with empty cells. Calls fn(row_begin, row_end) on index ranges. */
#define ROW_GAP 2

static uint32_t row_end(const EntryVec *v, uint32_t b) {
    uint32_t e = b + 1;
    while (e < v->len && v->data[e].layer == v->data[b].layer && v->data[e].y == v->data[b].y &&
           v->data[e].z == v->data[b].z && v->data[e].x - v->data[e - 1].x <= ROW_GAP + 1)
        e++;
    return e;
}

KlyKdlNode *kly_tile_section_write_kdl(const KlyTileGrid *g, const KlyTileset *ts, const KlyTileSection *s,
                                       KlyKdlDoc *doc, KlyKdlNode *parent) {
    EntryVec v = { 0 };
    collect_owned(g, s, &v);
    KlyKdlNode *root = kly_kdl_add(doc, parent, "tiles");
    kly_kdl_prop(doc, root, "tileset", kly_kdl_str(doc, ts->name));
    kly_kdl_prop(doc, root, "version", kly_kdl_int(ts->version));
    KlyStrBuf tok = { 0 }, prev = { 0 };
    KlyKdlNode *layer_node = NULL;
    uint32_t cur_layer = UINT32_MAX;
    for (uint32_t b = 0; b < v.len;) {
        uint32_t e = row_end(&v, b);
        if (v.data[b].layer != cur_layer) {
            cur_layer = v.data[b].layer;
            layer_node = kly_kdl_add(doc, root, "layer");
            kly_kdl_arg(doc, layer_node, kly_kdl_str(doc, kly_tile_layer_name(cur_layer)));
        }
        KlyKdlNode *row = kly_kdl_add(doc, layer_node, "row");
        kly_kdl_prop(doc, row, "x", kly_kdl_int(v.data[b].x));
        kly_kdl_prop(doc, row, "y", kly_kdl_int(v.data[b].y));
        kly_kdl_prop(doc, row, "z", kly_kdl_int(v.data[b].z));
        /* expand into a dense run, then run-length encode identical tokens */
        uint32_t run = 0;
        int32_t x = v.data[b].x;
        uint32_t i = b;
        kly_sb_clear(&prev);
        while (i < e) {
            KlyTileCell c = KLY_TILE_CELL_NONE;
            if (v.data[i].x == x) c = v.data[i++].c;
            kly_sb_clear(&tok);
            tiles_format_cell(ts, c, &tok);
            if (run && strcmp(kly_sb_cstr(&tok), kly_sb_cstr(&prev)) == 0) {
                run++;
            } else {
                if (run) {
                    if (run > 1) kly_sb_appendf(&prev, "*%u", run);
                    kly_kdl_arg(doc, row, kly_kdl_str(doc, kly_sb_cstr(&prev)));
                }
                kly_sb_clear(&prev);
                kly_sb_append(&prev, kly_sb_str(&tok));
                run = 1;
            }
            x++;
        }
        if (run > 1) kly_sb_appendf(&prev, "*%u", run);
        kly_kdl_arg(doc, row, kly_kdl_str(doc, kly_sb_cstr(&prev)));
        b = e;
    }
    kly_sb_free(&tok);
    kly_sb_free(&prev);
    kly_vec_free(&v);
    return root;
}

static bool int32_coord(int64_t v) { return v >= INT32_MIN && v <= INT32_MAX; }

static bool section_read_kdl(KlyTileGrid *g, const KlyTileset *ts, const KlyKdlNode *node, KlyTilesetError *err);

/* Atomic, like the binary reader: rows go to a scratch grid and are copied
 * over only once the whole section parsed. */
bool kly_tile_section_read_kdl(KlyTileGrid *g, const KlyTileset *ts, const KlyKdlNode *node, KlyTilesetError *err) {
    KlyTileGrid *tmp = kly_tile_grid_create();
    bool ok = section_read_kdl(tmp, ts, node, err);
    if (ok) tiles_grid_merge(g, tmp);
    kly_tile_grid_destroy(tmp);
    return ok;
}

void tiles_grid_merge(KlyTileGrid *dst, const KlyTileGrid *src) {
    FOR_EACH_CHUNK(src, c) {
        for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) {
            if (!c->tile[l]) continue;
            for (uint32_t i = 0; i < CHUNK_CELLS; ++i) {
                if (c->tile[l][i] == KLY_TILE_NONE) continue;
                int32_t x = c->cx * CHUNK_DIM + (int32_t)(i & CHUNK_MASK);
                int32_t z = c->cz * CHUNK_DIM + (int32_t)((i >> CHUNK_SHIFT) & CHUNK_MASK);
                int32_t y = c->cy * CHUNK_DIM + (int32_t)(i >> (2 * CHUNK_SHIFT));
                kly_tile_grid_set(dst, x, y, z, l, kly_tile_cell(c->tile[l][i], c->xform[l][i]));
            }
        }
    }
}

static bool section_read_kdl(KlyTileGrid *g, const KlyTileset *ts, const KlyKdlNode *node, KlyTilesetError *err) {
    if (!node || strcmp(node->name, "tiles") != 0) {
        tiles_error(err, node ? node->line : 0, "expected a 'tiles' node");
        return false;
    }
    const char *tsn = kly_kdl_as_str(kly_kdl_get_prop(node, "tileset"), NULL);
    if (tsn && strcmp(tsn, ts->name) != 0)
        kly_log_warn("tiles section written with tileset \"%s\", reading with \"%s\"", tsn, ts->name);
    kly_kdl_foreach_child(node, ln) {
        if (strcmp(ln->name, "intent") == 0) continue; /* build intent: kly_tile_build_section_read_kdl */
        if (strcmp(ln->name, "layer") != 0) {
            tiles_error(err, ln->line, "unknown node '%s' in tiles", ln->name);
            return false;
        }
        const char *lname = kly_kdl_as_str(kly_kdl_get_arg(ln, 0), "");
        int layer = -1;
        for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l)
            if (strcmp(lname, kly_tile_layer_name(l)) == 0) layer = (int)l;
        if (layer < 0) {
            tiles_error(err, ln->line, "unknown layer \"%s\"", lname);
            return false;
        }
        kly_kdl_foreach_child(ln, row) {
            const KlyKdlValue *px = kly_kdl_get_prop(row, "x"), *py = kly_kdl_get_prop(row, "y"),
                              *pz = kly_kdl_get_prop(row, "z");
            if (strcmp(row->name, "row") != 0 || !px || !py || !pz || px->type != KLY_KDL_INT ||
                py->type != KLY_KDL_INT || pz->type != KLY_KDL_INT) {
                tiles_error(err, row->line, "expected 'row x=.. y=.. z=..'");
                return false;
            }
            if (!int32_coord(px->i) || !int32_coord(py->i) || !int32_coord(pz->i)) {
                tiles_error(err, row->line, "row position out of range");
                return false;
            }
            /* x runs along the row in 64 bits: a row may end at INT32_MAX */
            int64_t x = px->i;
            int32_t y = (int32_t)py->i, z = (int32_t)pz->i;
            for (const KlyKdlEntry *en = row->entries; en; en = en->next) {
                if (en->key) continue;
                if (en->value.type != KLY_KDL_STRING) {
                    tiles_error(err, row->line, "row entries must be strings");
                    return false;
                }
                KlyTileCell c;
                uint32_t rep;
                if (!tiles_parse_cell(ts, en->value.s, &c, &rep)) {
                    tiles_error(err, row->line, "bad tile \"%s\"", en->value.s);
                    return false;
                }
                if (c.tile != KLY_TILE_NONE && ts->tiles.data[c.tile].layer != (uint32_t)layer) {
                    tiles_error(err, row->line, "tile \"%s\" is not on layer %s", ts->tiles.data[c.tile].name, lname);
                    return false;
                }
                if (x + rep - 1 > INT32_MAX) {
                    tiles_error(err, row->line, "row runs past the end of the grid");
                    return false;
                }
                for (uint32_t k = 0; k < rep; ++k, ++x)
                    if (c.tile != KLY_TILE_NONE) kly_tile_grid_set(g, (int32_t)x, y, z, (uint32_t)layer, c);
            }
        }
    }
    return true;
}

#define TILES_BIN_MAGIC 0x534c544bu /* "KTLS" */
/* Version 2 adds the manual state (xform bit 6). The layout is unchanged:
 * version 1 files only ever had the pinned bit and read the same way.
 * Version 3 appends a length-prefixed intent block (empty for grid-only
 * sections; see kly_tile_build_section_write_bin). */
#define TILES_BIN_VERSION 3u
#define TILES_BIN_XFORM_VALID(xf) (((xf) & 0x38u) == 0 && ((xf) & KLY_TILE_STATE_BITS) != KLY_TILE_STATE_BITS)

void tiles_section_write_bin_ex(const KlyTileGrid *g, const KlyTileset *ts, const KlyTileSection *s,
                                const KlyBinWriter *intent, KlyBinWriter *w) {
    EntryVec v = { 0 };
    collect_owned(g, s, &v);
    /* name table: tiles used, in tile index order */
    uint32_t *slot = KLY_NEW_ARRAY(uint32_t, ts->tiles.len ? ts->tiles.len : 1);
    kly_vec_foreach(Entry, e, &v) slot[e->c.tile] = 1;
    uint32_t used = 0;
    for (uint32_t t = 0; t < ts->tiles.len; ++t)
        if (slot[t]) slot[t] = ++used;
    kly_bin_u32(w, TILES_BIN_MAGIC);
    kly_bin_varu(w, TILES_BIN_VERSION);
    kly_bin_varu(w, used);
    for (uint32_t t = 0; t < ts->tiles.len; ++t)
        if (slot[t]) kly_bin_str(w, ts->tiles.data[t].name);
    /* rows */
    uint32_t rows = 0;
    for (uint32_t b = 0; b < v.len; b = row_end(&v, b)) rows++;
    kly_bin_varu(w, rows);
    for (uint32_t b = 0; b < v.len;) {
        uint32_t e = row_end(&v, b);
        const Entry *f = &v.data[b];
        kly_bin_u8(w, (uint8_t)f->layer);
        kly_bin_vari(w, f->x);
        kly_bin_vari(w, f->y);
        kly_bin_vari(w, f->z);
        uint32_t len = (uint32_t)(v.data[e - 1].x - f->x + 1);
        kly_bin_varu(w, len);
        int32_t x = f->x;
        for (uint32_t i = b; i < e; ++x) {
            if (v.data[i].x == x) {
                kly_bin_varu(w, slot[v.data[i].c.tile]);
                kly_bin_u8(w, v.data[i].c.xform);
                i++;
            } else {
                kly_bin_varu(w, 0);
            }
        }
        b = e;
    }
    uint32_t n = intent ? intent->bytes.len : 0;
    kly_bin_varu(w, n);
    if (n) kly_bin_bytes(w, intent->bytes.data, n);
    kly_free(slot);
    kly_vec_free(&v);
}

void kly_tile_section_write_bin(const KlyTileGrid *g, const KlyTileset *ts, const KlyTileSection *s,
                                KlyBinWriter *w) {
    tiles_section_write_bin_ex(g, ts, s, NULL, w);
}

bool kly_tile_section_read_bin(KlyTileGrid *g, const KlyTileset *ts, KlyBinReader *r, KlyTilesetError *err) {
    return tiles_section_read_bin_ex(g, ts, r, err, NULL);
}

bool tiles_section_read_bin_ex(KlyTileGrid *g, const KlyTileset *ts, KlyBinReader *r, KlyTilesetError *err,
                               KlyBinReader *intent) {
    static const uint8_t no_intent[1] = { 0 };
    if (intent) *intent = kly_bin_reader(no_intent, 0);
    if (kly_bin_read_u32(r) != TILES_BIN_MAGIC || r->failed) {
        tiles_error(err, 0, "tiles sidecar: bad magic");
        return false;
    }
    uint64_t ver = kly_bin_read_varu(r);
    if (ver < 1 || ver > TILES_BIN_VERSION) {
        tiles_error(err, 0, "tiles sidecar: unsupported version %llu", (unsigned long long)ver);
        return false;
    }
    uint64_t used = kly_bin_read_varu(r);
    if (r->failed || used > ts->tiles.len + 1024u) {
        tiles_error(err, 0, "tiles sidecar: truncated");
        return false;
    }
    int32_t *map = KLY_NEW_ARRAY(int32_t, used + 1);
    bool ok = true;
    for (uint64_t i = 0; i < used && ok; ++i) {
        KlyStr name = kly_bin_read_str(r);
        char buf[160];
        if (r->failed || name.len >= sizeof buf) { ok = false; break; }
        memcpy(buf, name.ptr, name.len);
        buf[name.len] = 0;
        map[i + 1] = kly_tileset_find_tile(ts, buf);
        if (map[i + 1] < 0) {
            tiles_error(err, 0, "tiles sidecar: unknown tile \"%s\"", buf);
            kly_free(map);
            return false;
        }
    }
    uint64_t rows = ok ? kly_bin_read_varu(r) : 0;
    for (uint64_t ri = 0; ok && ri < rows; ++ri) {
        uint8_t layer = kly_bin_read_u8(r);
        int64_t x = kly_bin_read_vari(r), y = kly_bin_read_vari(r), z = kly_bin_read_vari(r);
        uint64_t len = kly_bin_read_varu(r);
        if (r->failed || layer >= KLY_TILE_LAYER_COUNT || len > (1u << 24) || !int32_coord(x) || !int32_coord(y) ||
            !int32_coord(z) || (len && x + (int64_t)len - 1 > INT32_MAX)) {
            ok = false;
            break;
        }
        for (uint64_t k = 0; k < len; ++k, ++x) {
            uint64_t id = kly_bin_read_varu(r);
            if (r->failed || id > used) { ok = false; break; }
            if (!id) continue;
            uint8_t xf = kly_bin_read_u8(r);
            if (ts->tiles.data[map[id]].layer != layer || !TILES_BIN_XFORM_VALID(xf) ||
                (ver == 1 && (xf & KLY_TILE_MANUAL))) {
                ok = false;
                break;
            }
            kly_tile_grid_set(g, (int32_t)x, (int32_t)y, (int32_t)z, layer, kly_tile_cell((uint16_t)map[id], xf));
        }
    }
    if (ok && ver >= 3) {
        uint64_t n = kly_bin_read_varu(r);
        const void *p = r->failed || n > kly_bin_remaining(r) ? NULL : kly_bin_read_bytes(r, (size_t)n);
        if (!p) ok = false;
        else if (intent) *intent = kly_bin_reader(p, (size_t)n);
    }
    if (!ok || r->failed) {
        tiles_error(err, 0, "tiles sidecar: truncated or corrupt");
        ok = false;
    }
    kly_free(map);
    return ok;
}
