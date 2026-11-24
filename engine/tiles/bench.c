/* Tileset test bench and socket inference from a sample grid. */
#include "kly/thread.h"
#include "tiles/tiles_internal.h"

#include <stdlib.h>

void kly_tileset_unmatched_sockets(const KlyTileset *ts, KlyTileIndexList *out) {
    KLY_CHECK(ts->compiled);
    uint32_t ns = ts->sockets.len;
    uint8_t *used = (uint8_t *)kly_calloc(ns ? ns : 1, 1);
    uint8_t *matched = (uint8_t *)kly_calloc(ns ? ns : 1, 1);
    for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) {
        const LayerTables *L = tiles_layer(ts, l);
        for (uint32_t v = 0; v < L->count; ++v)
            for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f) {
                uint32_t s = L->variants[v].faces[f].socket;
                used[s] = 1;
                if (tmask_any(&L->prop[f][v])) matched[s] = 1;
            }
    }
    for (uint32_t s = 0; s < ns; ++s)
        if (used[s] && !matched[s]) kly_vec_push(out, s);
    kly_free(used);
    kly_free(matched);
}

void kly_tileset_bench_report_free(KlyTilesetBenchReport *r) {
    kly_vec_free(&r->placed);
    kly_vec_free(&r->never_placed);
    kly_vec_free(&r->unmatched_sockets);
    memset(r, 0, sizeof *r);
}

bool kly_tileset_bench(const KlyTileset *ts, const KlyTilesetBenchDesc *desc, KlyTilesetBenchReport *out) {
    KLY_CHECK(ts->compiled);
    memset(out, 0, sizeof *out);
    int32_t sx = desc && desc->size[0] > 0 ? desc->size[0] : 8;
    int32_t sy = desc && desc->size[1] > 0 ? desc->size[1] : 4;
    int32_t sz = desc && desc->size[2] > 0 ? desc->size[2] : 8;
    uint32_t runs = desc && desc->runs ? desc->runs : 32;
    uint64_t seed = desc ? desc->seed : 0;
    uint32_t lmask = desc && desc->layer_mask ? desc->layer_mask : 0xfu;
    KlyCellBox box = kly_cell_box(0, 0, 0, sx, sy, sz);
    uint64_t vol = kly_cell_box_volume(box);
    KlyTileCell *cells = KLY_NEW_ARRAY(KlyTileCell, vol * KLY_TILE_LAYER_COUNT);
    kly_vec_resize(&out->placed, ts->tiles.len);
    KlyWfc *w = kly_wfc_create();
    KlyWfcResult r = { 0 };
    uint64_t t0 = kly_time_ns(); // determinism: test-bench timing report only
    for (uint32_t run = 0; run < runs; ++run) {
        KlyWfcProblem p = { 0 };
        p.ts = ts;
        p.box = box;
        p.seed = kly_hash_combine(seed, run);
        for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) {
            p.cells[l] = cells + (uint64_t)l * vol;
            for (uint64_t i = 0; i < vol; ++i) p.cells[l][i] = kly_tile_cell(KLY_TILE_SOLVE, 0);
        }
        kly_wfc_solve(w, &p, &r);
        uint32_t fails = 0;
        kly_vec_foreach(KlyWfcFailure, f, &r.failures) if (lmask & (1u << f->layer)) fails++;
        out->failed_cells += fails;
        if (fails) out->failed_runs++;
        out->backtracks += r.backtracks;
        out->restarts += r.restarts;
        for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l)
            for (uint64_t i = 0; i < vol; ++i)
                if (p.cells[l][i].tile < ts->tiles.len) out->placed.data[p.cells[l][i].tile]++;
    }
    out->total_ns = kly_time_ns() - t0; // determinism: test-bench timing report only
    out->runs = runs;
    out->contradiction_rate = runs ? (double)out->failed_runs / (double)runs : 0.0;
    for (uint32_t t = 0; t < ts->tiles.len; ++t)
        if (!out->placed.data[t] && (lmask & (1u << ts->tiles.data[t].layer))) kly_vec_push(&out->never_placed, t);
    kly_tileset_unmatched_sockets(ts, &out->unmatched_sockets);
    kly_wfc_result_free(&r);
    kly_wfc_destroy(w);
    kly_free(cells);
    return out->failed_runs == 0;
}

/* ---- learn from example ---- */

typedef KlyVec(uint32_t) U32Vec;

static int u32_cmp(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

bool kly_tileset_learn(KlyTileset *out, const KlyTileset *kit, const KlyTileGrid *sample, KlyCellBox box,
                       uint32_t layer, KlyTilesetError *err) {
    KLY_CHECK(kit->compiled && layer < KLY_TILE_LAYER_COUNT);
    kly_tileset_copy(out, kit);
    uint32_t nfaces = kit->tiles.len * KLY_TILE_FACE_COUNT;
    KlyMap pairs = { 0 };
    /* Observed touching faces, in authored (tile, face) terms. */
    for (int32_t y = box.min[1]; y < box.max[1]; ++y)
        for (int32_t z = box.min[2]; z < box.max[2]; ++z)
            for (int32_t x = box.min[0]; x < box.max[0]; ++x) {
                KlyTileCell a = kly_tile_grid_get(sample, x, y, z, layer);
                if (a.tile >= kit->tiles.len) continue;
                for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; f += 2) {
                    int32_t nx = x + kly_face_dx(f), ny = y + kly_face_dy(f), nz = z + kly_face_dz(f);
                    if (!kly_cell_box_contains(box, nx, ny, nz)) continue;
                    KlyTileCell b = kly_tile_grid_get(sample, nx, ny, nz, layer);
                    if (b.tile >= kit->tiles.len) continue;
                    uint32_t fa = kly_xform_face(f, kly_xform_inverse(a.xform & KLY_XFORM_MASK));
                    uint32_t fb = kly_xform_face(f + 1, kly_xform_inverse(b.xform & KLY_XFORM_MASK));
                    uint32_t ia = a.tile * KLY_TILE_FACE_COUNT + fa, ib = b.tile * KLY_TILE_FACE_COUNT + fb;
                    kly_map_set(&pairs, ((uint64_t)ia << 32) | ib, 1);
                    kly_map_set(&pairs, ((uint64_t)ib << 32) | ia, 1);
                }
            }
    /* Partner lists per face. */
    U32Vec *partners = KLY_NEW_ARRAY(U32Vec, nfaces ? nfaces : 1);
    for (uint32_t i = 0; i < pairs.count; ++i) {
        uint64_t k = pairs.keys[i];
        kly_vec_push(&partners[k >> 32], (uint32_t)k);
    }
    for (uint32_t i = 0; i < nfaces; ++i)
        if (partners[i].len > 1) qsort(partners[i].data, partners[i].len, sizeof(uint32_t), u32_cmp);
    /* Group faces with identical partner lists into sockets. */
    int32_t *group = (int32_t *)kly_alloc(sizeof(int32_t) * (nfaces ? nfaces : 1));
    U32Vec reps = { 0 };  /* representative face per group */
    U32Vec gsock = { 0 }; /* socket per group */
    int32_t unmatched_h = -1, unmatched_v = -1;
    char name[64];
    bool ok = true;
    for (uint32_t t = 0; t < kit->tiles.len && ok; ++t) {
        if (kit->tiles.data[t].layer != layer) continue;
        for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f) {
            uint32_t id = t * KLY_TILE_FACE_COUNT + f;
            bool vertical = kly_face_is_vertical(f);
            group[id] = -1;
            if (!partners[id].len) {
                int32_t *um = vertical ? &unmatched_v : &unmatched_h;
                if (*um < 0) {
                    *um = kly_tileset_add_socket(out, vertical ? "unmatched_v" : "unmatched", vertical,
                                                 vertical ? KLY_SOCKET_SYM_ALL : KLY_SOCKET_SYMMETRIC);
                    out->sockets.data[*um].self = false;
                }
                out->tiles.data[t].faces[f] = (KlySocketRef){ (uint16_t)*um, 0 };
                continue;
            }
            int32_t g = -1;
            for (uint32_t r = 0; r < reps.len && g < 0; ++r) {
                const U32Vec *o = &partners[reps.data[r]];
                if (kly_face_is_vertical(reps.data[r] % KLY_TILE_FACE_COUNT) != vertical) continue;
                if (o->len == partners[id].len && memcmp(o->data, partners[id].data, o->len * sizeof(uint32_t)) == 0)
                    g = (int32_t)r;
            }
            if (g < 0) {
                g = (int32_t)reps.len;
                kly_vec_push(&reps, id);
                snprintf(name, sizeof name, "L%d", g);
                if (kly_tileset_find_socket(out, name) >= 0) snprintf(name, sizeof name, "learned_%d", g);
                if (kly_tileset_find_socket(out, name) >= 0) {
                    tiles_error(err, 0, "learn: socket name \"%s\" already exists", name);
                    ok = false;
                    break;
                }
                int32_t s = kly_tileset_add_socket(out, name, vertical,
                                                   vertical ? KLY_SOCKET_SYM_ALL : KLY_SOCKET_SYMMETRIC);
                out->sockets.data[s].self = false;
                kly_vec_push(&gsock, (uint32_t)s);
            }
            group[id] = g;
        }
    }
    if (ok) {
        /* Socket index of each group. */
        for (uint32_t t = 0; t < kit->tiles.len; ++t) {
            if (kit->tiles.data[t].layer != layer) continue;
            for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f) {
                uint32_t id = t * KLY_TILE_FACE_COUNT + f;
                if (group[id] < 0) continue;
                out->tiles.data[t].faces[f] = (KlySocketRef){ (uint16_t)gsock.data[group[id]], 0 };
            }
        }
        for (uint32_t i = 0; i < pairs.count; ++i) {
            uint32_t a = (uint32_t)(pairs.keys[i] >> 32), b = (uint32_t)pairs.keys[i];
            uint16_t sa = out->tiles.data[a / KLY_TILE_FACE_COUNT].faces[a % KLY_TILE_FACE_COUNT].socket;
            uint16_t sb = out->tiles.data[b / KLY_TILE_FACE_COUNT].faces[b % KLY_TILE_FACE_COUNT].socket;
            if (sa == sb) out->sockets.data[sa].self = true;
            else kly_tileset_add_compat(out, sa, sb);
        }
        ok = kly_tileset_compile(out, err);
    }
    for (uint32_t i = 0; i < nfaces; ++i) kly_vec_free(&partners[i]);
    kly_free(partners);
    kly_free(group);
    kly_vec_free(&reps);
    kly_vec_free(&gsock);
    kly_map_free(&pairs);
    return ok;
}
