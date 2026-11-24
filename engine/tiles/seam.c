/* Order-independent generation of lattice blocks: vertices, edges, faces,
 * then interiors, each seeded from the keys of the blocks it touches. */
#include "tiles/tiles_internal.h"

#include <stdlib.h>

KlyCellBox kly_wfc_lattice_block_box(const KlyWfcLattice *l, int32_t bx, int32_t by, int32_t bz) {
    const int32_t *s = l->block_tiles;
    return kly_cell_box(bx * s[0], by * s[1], bz * s[2], (bx + 1) * s[0], (by + 1) * s[1], (bz + 1) * s[2]);
}

/* A seam element: per axis either a band around lattice plane `id` (the two
 * tiles either side of it) or the inner run of block `id`. */
typedef struct Element {
    bool band[3];
    int32_t id[3];
    int k;                 /* number of banded axes */
} Element;

static KlyCellBox element_box(const KlyWfcLattice *l, const Element *e) {
    KlyCellBox b;
    for (int a = 0; a < 3; ++a) {
        int32_t S = l->block_tiles[a];
        if (e->band[a]) {
            b.min[a] = e->id[a] * S - 1;
            b.max[a] = e->id[a] * S + 1;
        } else {
            b.min[a] = e->id[a] * S + 1;
            b.max[a] = e->id[a] * S + S - 1;
        }
    }
    return b;
}

static uint64_t element_seed(const KlyWfcLattice *l, const Element *e) {
    uint64_t keys[8];
    uint32_t n = 0;
    int32_t lo[3], hi[3];
    for (int a = 0; a < 3; ++a) {
        lo[a] = e->band[a] ? e->id[a] - 1 : e->id[a];
        hi[a] = e->id[a];
    }
    for (int32_t y = lo[1]; y <= hi[1]; ++y)
        for (int32_t z = lo[2]; z <= hi[2]; ++z)
            for (int32_t x = lo[0]; x <= hi[0]; ++x) keys[n++] = l->key(l->key_user, x, y, z);
    uint64_t id = 0x656c656dull;
    for (int a = 0; a < 3; ++a) {
        id = kly_hash_combine(id, e->band[a] ? 1u : 0u);
        id = kly_hash_combine(id, (uint64_t)(uint32_t)e->id[a]);
    }
    return kly_wfc_seam_seed(l->world_seed, keys, n, id);
}

typedef struct BufCtx {
    const KlyTileGrid *buf;
} BufCtx;

static KlyTileCell buf_outside(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer) {
    return kly_tile_grid_get(((const BufCtx *)user)->buf, x, y, z, layer);
}

static int element_cmp(const void *pa, const void *pb) {
    const Element *a = pa, *b = pb;
    if (a->k != b->k) return a->k > b->k ? -1 : 1;
    for (int i = 0; i < 3; ++i) {
        if (a->band[i] != b->band[i]) return a->band[i] ? -1 : 1;
        if (a->id[i] != b->id[i]) return a->id[i] < b->id[i] ? -1 : 1;
    }
    return 0;
}

bool kly_wfc_lattice_solve(KlyWfc *w, const KlyWfcLattice *l, int32_t bx, int32_t by, int32_t bz, KlyTileGrid *out,
                           KlyWfcResult *r) {
    KLY_CHECK(l->ts && l->ts->compiled && l->key);
    for (int a = 0; a < 3; ++a) KLY_CHECK(l->block_tiles[a] >= 3);
    kly_vec_clear(&r->failures);
    r->ok = true;
    r->decisions = r->backtracks = r->restarts = 0;
    int32_t b[3] = { bx, by, bz };
    /* The 27 elements touching this block: per axis low band, inner run, high band. */
    Element els[27];
    int ne = 0;
    for (int i = 0; i < 27; ++i) {
        int c[3] = { i % 3, (i / 3) % 3, i / 9 };
        Element e = { { false, false, false }, { 0, 0, 0 }, 0 };
        for (int a = 0; a < 3; ++a) {
            e.band[a] = c[a] != 1;
            e.id[a] = c[a] == 2 ? b[a] + 1 : b[a];
            e.k += e.band[a];
        }
        els[ne++] = e;
    }
    qsort(els, (size_t)ne, sizeof(Element), element_cmp);

    KlyTileGrid *buf = kly_tile_grid_create();
    BufCtx ctx = { buf };
    KlyWfcResult er = { 0 };
    KlyCellBox own = kly_wfc_lattice_block_box(l, bx, by, bz);
    for (int i = 0; i < ne; ++i) {
        KlyCellBox eb = element_box(l, &els[i]);
        uint64_t vol = kly_cell_box_volume(eb);
        if (!vol) continue;
        KlyTileCell *cells = KLY_NEW_ARRAY(KlyTileCell, vol * KLY_TILE_LAYER_COUNT);
        KlyTileIntent *intents = l->intent ? KLY_NEW_ARRAY(KlyTileIntent, vol) : NULL;
        for (uint64_t k = 0; k < vol * KLY_TILE_LAYER_COUNT; ++k) cells[k] = kly_tile_cell(KLY_TILE_SOLVE, 0);
        if (intents) {
            for (int32_t y = eb.min[1]; y < eb.max[1]; ++y)
                for (int32_t z = eb.min[2]; z < eb.max[2]; ++z)
                    for (int32_t x = eb.min[0]; x < eb.max[0]; ++x)
                        l->intent(l->intent_user, x, y, z, &intents[kly_wfc_cell_index(eb, x, y, z)]);
        }
        KlyWfcProblem p = { 0 };
        p.ts = l->ts;
        p.box = eb;
        for (uint32_t ly = 0; ly < KLY_TILE_LAYER_COUNT; ++ly) p.cells[ly] = cells + (uint64_t)ly * vol;
        p.intents = intents;
        p.outside = buf_outside;
        p.outside_user = &ctx;
        p.ground_y = l->ground_y;
        p.seed = element_seed(l, &els[i]);
        kly_wfc_solve(w, &p, &er);
        r->decisions += er.decisions;
        r->backtracks += er.backtracks;
        r->restarts += er.restarts;
        kly_vec_foreach(KlyWfcFailure, f, &er.failures) {
            if (kly_cell_box_contains(own, f->cell.x, f->cell.y, f->cell.z)) kly_vec_push(&r->failures, *f);
        }
        for (int32_t y = eb.min[1]; y < eb.max[1]; ++y)
            for (int32_t z = eb.min[2]; z < eb.max[2]; ++z)
                for (int32_t x = eb.min[0]; x < eb.max[0]; ++x)
                    for (uint32_t ly = 0; ly < KLY_TILE_LAYER_COUNT; ++ly)
                        kly_tile_grid_set(buf, x, y, z, ly, p.cells[ly][kly_wfc_cell_index(eb, x, y, z)]);
        kly_free(cells);
        kly_free(intents);
    }
    kly_wfc_result_free(&er);
    /* Copy only this block's own tiles out. */
    for (int32_t y = own.min[1]; y < own.max[1]; ++y)
        for (int32_t z = own.min[2]; z < own.max[2]; ++z)
            for (int32_t x = own.min[0]; x < own.max[0]; ++x)
                for (uint32_t ly = 0; ly < KLY_TILE_LAYER_COUNT; ++ly)
                    kly_tile_grid_set(out, x, y, z, ly, kly_tile_grid_get(buf, x, y, z, ly));
    kly_tile_grid_destroy(buf);
    r->ok = r->failures.len == 0;
    return r->ok;
}
