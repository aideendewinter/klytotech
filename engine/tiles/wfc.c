/* WFC solver: lowest-entropy-first collapse, queue-based propagation over
 * 256-bit domains, bounded backtracking, local restarts. */
#include "tiles/tiles_internal.h"

#include <stdatomic.h>
#include <stdlib.h>

enum { ST_FREE, ST_FIXED, ST_ACTIVE, ST_FAILED };

typedef struct TrailEntry {
    uint32_t cell;
    TMask old;
} TrailEntry;

typedef struct Decision {
    uint32_t trail_pos;
    uint32_t cell;
    uint32_t variant;
} Decision;

typedef struct HeapEntry {
    uint64_t key;   /* count << 32 | noise */
    uint32_t cell;
} HeapEntry;

struct KlyWfc {
    /* sized to the padded box */
    uint32_t cap;
    TMask *dom;
    TMask *init;
    uint8_t *state;
    uint8_t *inq;
    uint32_t *noise;
    KlyVec(uint32_t) queue;
    KlyVec(TrailEntry) trail;
    KlyVec(Decision) decisions;
    KlyVec(HeapEntry) heap;
    KlyVec(uint32_t) bans;     /* tiles whose max count was just reached */
    uint32_t *tile_count;      /* per tile */
    uint32_t tile_cap;
    TMask *tile_mask;          /* per tile, variants of the tile in this layer */

    /* current solve */
    const KlyWfcProblem *p;
    const KlyTileset *ts;
    const LayerTables *L;
    uint32_t layer;
    int32_t px, py, pz;        /* padded size */
    int32_t off[KLY_TILE_FACE_COUNT];
    uint32_t n;                /* padded cell count */
    KlyRng rng;
    uint32_t backtracks, restarts, decisions_made;
    uint32_t bt_used;          /* backtracks since the last restart */
    uint32_t fail_cell;
    bool record;               /* trail recording on */
};

KlyWfc *kly_wfc_create(void) { return KLY_NEW(KlyWfc); }

void kly_wfc_destroy(KlyWfc *w) {
    if (!w) return;
    kly_free(w->dom);
    kly_free(w->init);
    kly_free(w->state);
    kly_free(w->inq);
    kly_free(w->noise);
    kly_vec_free(&w->queue);
    kly_vec_free(&w->trail);
    kly_vec_free(&w->decisions);
    kly_vec_free(&w->heap);
    kly_vec_free(&w->bans);
    kly_free(w->tile_count);
    kly_free(w->tile_mask);
    kly_free(w);
}

void kly_wfc_result_free(KlyWfcResult *r) {
    kly_vec_free(&r->failures);
    memset(r, 0, sizeof *r);
}

/* ---- seeds ---- */

uint64_t kly_wfc_region_seed(uint64_t base, KlyCellBox b) {
    uint64_t h = kly_hash_combine(base, 0x726567696f6eull);
    for (int i = 0; i < 3; ++i) {
        h = kly_hash_combine(h, (uint64_t)(uint32_t)b.min[i]);
        h = kly_hash_combine(h, (uint64_t)(uint32_t)b.max[i]);
    }
    return h;
}

uint64_t kly_wfc_zone_seed(uint64_t world_seed, uint64_t zone_key) { return kly_hash_combine(world_seed, zone_key); }

uint64_t kly_wfc_seam_seed(uint64_t world_seed, const uint64_t *keys, uint32_t count, uint64_t seam_id) {
    /* Sort a copy (insertion sort, count <= 8 in practice) so the order the
     * caller lists the zones in never matters. */
    uint64_t tmp[16];
    uint32_t n = KLY_MIN(count, 16u);
    for (uint32_t i = 0; i < n; ++i) {
        uint64_t k = keys[i];
        uint32_t j = i;
        while (j > 0 && tmp[j - 1] > k) { tmp[j] = tmp[j - 1]; j--; }
        tmp[j] = k;
    }
    uint64_t h = kly_hash_combine(world_seed, 0x7365616dull);
    for (uint32_t i = 0; i < n; ++i) h = kly_hash_combine(h, tmp[i]);
    return kly_hash_combine(h, seam_id);
}

/* ---- helpers ---- */

static void ensure(KlyWfc *w, uint32_t n, uint32_t tiles) {
    if (n > w->cap) {
        kly_free(w->dom);
        kly_free(w->init);
        kly_free(w->state);
        kly_free(w->inq);
        kly_free(w->noise);
        w->dom = (TMask *)kly_alloc(sizeof(TMask) * n);
        w->init = (TMask *)kly_alloc(sizeof(TMask) * n);
        w->state = (uint8_t *)kly_alloc(n);
        w->inq = (uint8_t *)kly_alloc(n);
        w->noise = (uint32_t *)kly_alloc(sizeof(uint32_t) * n);
        w->cap = n;
    }
    if (tiles > w->tile_cap) {
        kly_free(w->tile_count);
        kly_free(w->tile_mask);
        w->tile_count = (uint32_t *)kly_alloc(sizeof(uint32_t) * tiles);
        w->tile_mask = (TMask *)kly_alloc(sizeof(TMask) * tiles);
        w->tile_cap = tiles;
    }
}

static inline bool is_single(const TMask *m) {
    uint32_t c = 0;
    for (int i = 0; i < 4; ++i) {
        if (!m->w[i]) continue;
        if (m->w[i] & (m->w[i] - 1)) return false;
        c++;
    }
    return c == 1;
}

static inline void heap_push(KlyWfc *w, uint32_t cell, uint32_t count) {
    HeapEntry e = { ((uint64_t)count << 32) | w->noise[cell], cell };
    kly_vec_push(&w->heap, e);
    uint32_t i = w->heap.len - 1;
    HeapEntry *h = w->heap.data;
    while (i > 0) {
        uint32_t parent = (i - 1) / 2;
        if (h[parent].key < e.key || (h[parent].key == e.key && h[parent].cell < e.cell)) break;
        h[i] = h[parent];
        i = parent;
    }
    h[i] = e;
}

static inline bool heap_less(const HeapEntry *a, const HeapEntry *b) {
    return a->key < b->key || (a->key == b->key && a->cell < b->cell);
}

static bool heap_pop(KlyWfc *w, HeapEntry *out) {
    if (!w->heap.len) return false;
    HeapEntry *h = w->heap.data;
    *out = h[0];
    HeapEntry last = h[--w->heap.len];
    uint32_t n = w->heap.len, i = 0;
    if (n) {
        for (;;) {
            uint32_t l = 2 * i + 1, r = l + 1, m = i;
            const HeapEntry *best = &last;
            if (l < n && heap_less(&h[l], best)) { m = l; best = &h[l]; }
            if (r < n && heap_less(&h[r], best)) { m = r; }
            if (m == i) break;
            h[i] = h[m];
            i = m;
        }
        h[i] = last;
    }
    return true;
}

static inline void enqueue(KlyWfc *w, uint32_t c) {
    if (w->inq[c]) return;
    w->inq[c] = 1;
    kly_vec_push(&w->queue, c);
}

static void clear_queue(KlyWfc *w) {
    for (uint32_t i = 0; i < w->queue.len; ++i) w->inq[w->queue.data[i]] = 0;
    w->queue.len = 0;
    w->bans.len = 0;
}

/* Max-count bookkeeping when a cell becomes or stops being decided. */
static inline void count_change(KlyWfc *w, const TMask *old, const TMask *nw) {
    if (!w->L->has_max) return;
    bool os = is_single(old), ns = is_single(nw);
    if (os && (!ns || !tmask_eq(old, nw))) {
        uint32_t t = w->L->variants[tmask_first(old)].tile;
        w->tile_count[t]--;
    }
    if (ns && (!os || !tmask_eq(old, nw))) {
        uint32_t t = w->L->variants[tmask_first(nw)].tile;
        w->tile_count[t]++;
        uint32_t mx = w->L->tile_max[t];
        if (mx && w->tile_count[t] >= mx) kly_vec_push(&w->bans, t);
    }
}

static inline void set_dom(KlyWfc *w, uint32_t c, const TMask *nw) {
    if (w->record) {
        TrailEntry *te = kly_vec_push_zero(&w->trail);
        te->cell = c;
        te->old = w->dom[c];
    }
    count_change(w, &w->dom[c], nw);
    w->dom[c] = *nw;
    uint32_t cnt = tmask_count(nw);
    if (cnt > 1) heap_push(w, c, cnt);
}

static void undo_to(KlyWfc *w, uint32_t pos) {
    while (w->trail.len > pos) {
        TrailEntry te = w->trail.data[--w->trail.len];
        count_change(w, &w->dom[te.cell], &te.old);
        w->dom[te.cell] = te.old;
        uint32_t cnt = tmask_count(&te.old);
        if (cnt > 1 && w->state[te.cell] == ST_ACTIVE) heap_push(w, te.cell, cnt);
    }
    clear_queue(w);
}

static inline KlyIVec3 cell_coord(const KlyWfc *w, uint32_t c) {
    int32_t x = (int32_t)(c % (uint32_t)w->px);
    int32_t z = (int32_t)((c / (uint32_t)w->px) % (uint32_t)w->pz);
    int32_t y = (int32_t)(c / ((uint32_t)w->px * (uint32_t)w->pz));
    return kly_iv3(w->p->box.min[0] + x - 1, w->p->box.min[1] + y - 1, w->p->box.min[2] + z - 1);
}

/* Removes need-constrained variants of cell x that no neighbour can satisfy. */
static bool check_needs(KlyWfc *w, uint32_t x) {
    const LayerTables *L = w->L;
    if (w->state[x] != ST_ACTIVE || !tmask_intersects(&w->dom[x], &L->need_any)) return true;
    TMask cand = w->dom[x];
    tmask_and(&cand, &L->need_any);
    TMask remove;
    tmask_clear(&remove);
    TMASK_FOREACH(&cand, v) {
        bool ok = false;
        for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT && !ok; ++f) {
            if (!(L->need_faces[v] & (1u << f))) continue;
            uint32_t m = (uint32_t)((int32_t)x + w->off[f]);
            if ((w->state[m] == ST_ACTIVE || w->state[m] == ST_FIXED) && tmask_intersects(&w->dom[m], &L->need_mask[v]))
                ok = true;
        }
        if (!ok) tmask_set(&remove, v);
    }
    if (!tmask_any(&remove)) return true;
    TMask nw = w->dom[x];
    tmask_andnot(&nw, &remove);
    set_dom(w, x, &nw);
    if (!tmask_any(&nw)) {
        w->fail_cell = x;
        return false;
    }
    enqueue(w, x);
    return true;
}

static bool apply_bans(KlyWfc *w) {
    while (w->bans.len) {
        uint32_t t = kly_vec_pop(&w->bans);
        const TMask *tm = &w->tile_mask[t];
        uint32_t mx = w->L->tile_max[t];
        for (uint32_t c = 0; c < w->n; ++c) {
            if (w->state[c] != ST_ACTIVE || !tmask_intersects(&w->dom[c], tm)) continue;
            if (is_single(&w->dom[c])) {
                if (w->tile_count[t] > mx) {
                    w->fail_cell = c;
                    return false;
                }
                continue;
            }
            TMask nw = w->dom[c];
            tmask_andnot(&nw, tm);
            set_dom(w, c, &nw);
            if (!tmask_any(&nw)) {
                w->fail_cell = c;
                return false;
            }
            enqueue(w, c);
        }
    }
    return true;
}

static bool propagate(KlyWfc *w) {
    const LayerTables *L = w->L;
    uint32_t head = 0;
    for (;;) {
        if (w->bans.len && !apply_bans(w)) return false;
        if (head == w->queue.len) break;
        uint32_t c = w->queue.data[head++];
        w->inq[c] = 0;
        if (head > 4096 && head * 2 > w->queue.len) {
            /* compact the processed prefix */
            memmove(w->queue.data, w->queue.data + head, sizeof(uint32_t) * (w->queue.len - head));
            w->queue.len -= head;
            head = 0;
        }
        uint8_t sc = w->state[c];
        if (sc != ST_ACTIVE && sc != ST_FIXED) continue;
        const TMask dc = w->dom[c];
        for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f) {
            uint32_t nb = (uint32_t)((int32_t)c + w->off[f]);
            if (nb >= w->n || w->state[nb] != ST_ACTIVE) continue; /* padding cells sit at the edge */
            const TMask *dn = &w->dom[nb];
            const TMask *prop = L->prop[f];
            TMask allowed = { { 0, 0, 0, 0 } };
            bool covered = false;
            for (uint32_t wi = 0; wi < 4 && !covered; ++wi) {
                for (uint64_t bits = dc.w[wi]; bits; bits &= bits - 1) {
                    const TMask *pm = &prop[wi * 64 + (uint32_t)__builtin_ctzll(bits)];
                    allowed.w[0] |= pm->w[0];
                    allowed.w[1] |= pm->w[1];
                    allowed.w[2] |= pm->w[2];
                    allowed.w[3] |= pm->w[3];
                    if (tmask_subset(dn, &allowed)) { covered = true; break; }
                }
            }
            if (covered) continue;
            TMask nw = *dn;
            tmask_and(&nw, &allowed);
            set_dom(w, nb, &nw);
            if (!tmask_any(&nw)) {
                w->fail_cell = nb;
                clear_queue(w);
                return false;
            }
            enqueue(w, nb);
        }
        if (L->has_need) {
            if (!check_needs(w, c)) { clear_queue(w); return false; }
            for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f) {
                uint32_t nb = (uint32_t)((int32_t)c + w->off[f]);
                if (nb < w->n && !check_needs(w, nb)) { clear_queue(w); return false; }
            }
        }
    }
    w->queue.len = 0;
    return true;
}

static uint32_t choose(KlyWfc *w, uint32_t c) {
    const TMask *d = &w->dom[c];
    uint64_t total = 0;
    TMASK_FOREACH(d, v) total += w->L->weights[v];
    if (total == 0) return (uint32_t)tmask_first(d);
    uint64_t pick = total <= UINT32_MAX ? kly_rng_below(&w->rng, (uint32_t)total) : kly_rng_u64(&w->rng) % total;
    uint32_t chosen = (uint32_t)tmask_first(d);
    bool done = false;
    TMASK_FOREACH(d, v) {
        if (done) continue;
        uint32_t wt = w->L->weights[v];
        if (pick < wt) { chosen = v; done = true; }
        else pick -= wt;
    }
    return chosen;
}

/* Pops decisions until one alternative propagates cleanly. Returns false when
 * out of decisions or over the backtrack budget; the state is then rolled back
 * to the last consistent point. */
static bool backtrack(KlyWfc *w, uint32_t max_bt) {
    for (;;) {
        if (!w->decisions.len || w->bt_used >= max_bt) {
            undo_to(w, w->decisions.len ? kly_vec_last(&w->decisions).trail_pos : 0);
            return false;
        }
        Decision d = kly_vec_pop(&w->decisions);
        undo_to(w, d.trail_pos);
        w->backtracks++;
        w->bt_used++;
        TMask nw = w->dom[d.cell];
        tmask_reset(&nw, d.variant);
        set_dom(w, d.cell, &nw);
        if (!tmask_any(&nw)) {
            w->fail_cell = d.cell;
            continue;
        }
        enqueue(w, d.cell);
        if (propagate(w)) return true;
    }
}

static bool restart_ball(KlyWfc *w, uint32_t center, int32_t radius) {
    KlyIVec3 cc = cell_coord(w, center);
    int32_t cx = cc.x - w->p->box.min[0] + 1, cy = cc.y - w->p->box.min[1] + 1, cz = cc.z - w->p->box.min[2] + 1;
    int32_t x0 = KLY_MAX(cx - radius - 1, 0), x1 = KLY_MIN(cx + radius + 1, w->px - 1);
    int32_t y0 = KLY_MAX(cy - radius - 1, 0), y1 = KLY_MIN(cy + radius + 1, w->py - 1);
    int32_t z0 = KLY_MAX(cz - radius - 1, 0), z1 = KLY_MIN(cz + radius + 1, w->pz - 1);
    for (int32_t y = y0; y <= y1; ++y)
        for (int32_t z = z0; z <= z1; ++z)
            for (int32_t x = x0; x <= x1; ++x) {
                uint32_t c = (uint32_t)((y * w->pz + z) * w->px + x);
                bool inner = abs(x - cx) <= radius && abs(y - cy) <= radius && abs(z - cz) <= radius;
                if (inner && w->state[c] == ST_ACTIVE && !tmask_eq(&w->dom[c], &w->init[c])) set_dom(w, c, &w->init[c]);
                if (w->state[c] == ST_ACTIVE || w->state[c] == ST_FIXED) enqueue(w, c);
            }
    return propagate(w);
}

static void mark_failed(KlyWfc *w, uint32_t c) {
    TMask empty = { { 0, 0, 0, 0 } };
    bool rec = w->record;
    w->record = false;
    count_change(w, &w->dom[c], &empty);
    w->record = rec;
    w->dom[c] = empty;
    w->state[c] = ST_FAILED;
    w->bans.len = 0;
}

/* Initial propagation: cells that cannot be satisfied at all are failed one
 * at a time until the rest is consistent. */
static void initial_propagate(KlyWfc *w) {
    for (;;) {
        w->trail.len = 0;
        if (w->L->has_max) {
            for (uint32_t t = 0; t < w->ts->tiles.len; ++t)
                if (w->L->tile_max[t] && w->tile_count[t] >= w->L->tile_max[t]) kly_vec_push(&w->bans, t);
        }
        for (uint32_t c = 0; c < w->n; ++c)
            if (w->state[c] == ST_ACTIVE || w->state[c] == ST_FIXED) enqueue(w, c);
        if (propagate(w)) break;
        uint32_t f = w->fail_cell;
        undo_to(w, 0);
        mark_failed(w, f);
    }
    w->trail.len = 0;
}

static void push_failure(KlyWfcResult *r, KlyIVec3 c, uint32_t layer) {
    kly_vec_push(&r->failures, (KlyWfcFailure){ c, layer });
}

static void setup_layer(KlyWfc *w, KlyWfcResult *r) {
    const KlyWfcProblem *p = w->p;
    const LayerTables *L = w->L;
    const KlyTileset *ts = w->ts;
    KlyTileCell *cells = p->cells[w->layer];
    int32_t sx = w->px - 2, sz = w->pz - 2;
    for (uint32_t t = 0; t < ts->tiles.len; ++t) {
        w->tile_count[t] = 0;
        tmask_clear(&w->tile_mask[t]);
    }
    for (uint32_t v = 0; v < L->count; ++v) tmask_set(&w->tile_mask[L->variants[v].tile], v);

    uint64_t nseed = kly_hash_combine(p->seed, 0x6e6f697365ull + w->layer);
    for (int32_t y = 0; y < w->py; ++y)
        for (int32_t z = 0; z < w->pz; ++z)
            for (int32_t x = 0; x < w->px; ++x) {
                uint32_t c = (uint32_t)((y * w->pz + z) * w->px + x);
                int32_t gx = p->box.min[0] + x - 1, gy = p->box.min[1] + y - 1, gz = p->box.min[2] + z - 1;
                w->inq[c] = 0;
                w->noise[c] = (uint32_t)kly_hash_u64(nseed ^ tiles_pack_cell(gx, gy, gz));
                tmask_clear(&w->dom[c]);
                tmask_clear(&w->init[c]);
                bool inside = x > 0 && y > 0 && z > 0 && x < w->px - 1 && y < w->py - 1 && z < w->pz - 1;
                KlyTileCell v = KLY_TILE_CELL_NONE;
                if (inside) v = cells[((uint32_t)(y - 1) * (uint32_t)sz + (uint32_t)(z - 1)) * (uint32_t)sx + (uint32_t)(x - 1)];
                else if (p->outside) v = p->outside(p->outside_user, gx, gy, gz, w->layer);
                if (v.tile == KLY_TILE_SOLVE) {
                    w->state[c] = ST_ACTIVE;
                } else if (v.tile == KLY_TILE_NONE) {
                    w->state[c] = ST_FREE;
                } else {
                    int32_t var = tiles_variant_of(ts, v);
                    if (var < 0 || ts->tiles.data[v.tile].layer != w->layer) {
                        w->state[c] = ST_FREE;
                    } else {
                        w->state[c] = ST_FIXED;
                        tmask_set(&w->dom[c], (uint32_t)var);
                        if (inside && L->has_max) w->tile_count[v.tile]++;
                    }
                }
            }
    /* initial domains of active cells */
    for (int32_t y = 1; y < w->py - 1; ++y)
        for (int32_t z = 1; z < w->pz - 1; ++z)
            for (int32_t x = 1; x < w->px - 1; ++x) {
                uint32_t c = (uint32_t)((y * w->pz + z) * w->px + x);
                if (w->state[c] != ST_ACTIVE) continue;
                uint32_t bi = ((uint32_t)(y - 1) * (uint32_t)sz + (uint32_t)(z - 1)) * (uint32_t)sx + (uint32_t)(x - 1);
                int32_t gy = p->box.min[1] + y - 1;
                TMask d = L->all;
                if (p->intents) {
                    const KlyTileIntent *in = &p->intents[bi];
                    uint32_t rel = in->tags & L->layer_tags;
                    if (rel) {
                        TMask m = { { 0, 0, 0, 0 } };
                        for (uint32_t b = 0; b < KLY_TILE_MAX_TAGS; ++b)
                            if (rel & (1u << b)) tmask_or(&m, &L->tag[b]);
                        tmask_and(&d, &m);
                    }
                    if (L->has_corners && (in->flags & KLY_INTENT_HAS_CORNERS)) tmask_and(&d, &L->corners[in->corners]);
                    if (L->has_connects && (in->flags & KLY_INTENT_HAS_CONNECTS))
                        tmask_and(&d, &L->connects[in->connects]);
                    if (!(in->flags & KLY_INTENT_EXTERIOR)) tmask_andnot(&d, &L->exterior_only);
                }
                if (L->has_height) {
                    int32_t h = gy - p->ground_y;
                    TMask lim = L->height_limited;
                    tmask_and(&lim, &d);
                    TMASK_FOREACH(&lim, v) {
                        if (h < L->height_min[v] || h > L->height_max[v]) tmask_reset(&d, v);
                    }
                }
                uint32_t below = (uint32_t)((int32_t)c + w->off[KLY_FACE_NY]);
                if (gy > p->ground_y && w->state[below] == ST_FREE) tmask_andnot(&d, &L->grounded);
                for (uint32_t h = 0; h < w->layer; ++h) {
                    if (!L->hosted[h]) continue;
                    KlyTileCell hc = p->cells[h] ? p->cells[h][bi] : KLY_TILE_CELL_NONE;
                    int32_t hv = hc.tile < KLY_TILE_SOLVE ? tiles_variant_of(ts, hc) : -1;
                    tmask_and(&d, hv < 0 ? &L->hosted_none[h] : &L->hosted[h][hv]);
                }
                if (!tmask_any(&d)) {
                    if (w->layer == 0) {
                        w->state[c] = ST_FAILED;
                    } else {
                        w->state[c] = ST_FREE; /* nothing fits: the cell stays empty on this layer */
                    }
                    continue;
                }
                w->dom[c] = d;
                w->init[c] = d;
                if (L->has_max && is_single(&d)) w->tile_count[L->variants[tmask_first(&d)].tile]++;
            }
    (void)r;
}

static void solve_layer(KlyWfc *w, KlyWfcResult *r) {
    const KlyWfcProblem *p = w->p;
    uint32_t max_bt = p->max_backtracks ? p->max_backtracks : 256;
    uint32_t max_rs = p->max_restarts ? p->max_restarts : 6;
    w->trail.len = 0;
    w->decisions.len = 0;
    w->heap.len = 0;
    w->queue.len = 0;
    w->bans.len = 0;
    w->rng = kly_rng_seed(p->seed, 0x77666300u + w->layer);
    setup_layer(w, r);
    w->bt_used = 0;
    w->record = true;
    initial_propagate(w);
    for (uint32_t c = 0; c < w->n; ++c) {
        if (w->state[c] != ST_ACTIVE) continue;
        uint32_t cnt = tmask_count(&w->dom[c]);
        if (cnt > 1) heap_push(w, c, cnt);
    }
    uint32_t layer_restarts = 0;
    for (;;) {
        HeapEntry e;
        bool found = false;
        while (heap_pop(w, &e)) {
            if (w->state[e.cell] != ST_ACTIVE) continue;
            uint32_t cnt = tmask_count(&w->dom[e.cell]);
            if (cnt <= 1 || cnt != (uint32_t)(e.key >> 32)) continue;
            found = true;
            break;
        }
        if (!found) break;
        uint32_t c = e.cell;
        uint32_t v = choose(w, c);
        kly_vec_push(&w->decisions, (Decision){ w->trail.len, c, v });
        w->decisions_made++;
        TMask one = { { 0, 0, 0, 0 } };
        tmask_set(&one, v);
        set_dom(w, c, &one);
        enqueue(w, c);
        if (propagate(w)) continue;
        if (backtrack(w, max_bt)) continue;
        /* Backtracking exhausted: the state is consistent again. Commit it and
         * restart locally around the failure with a growing radius. */
        uint32_t fail = w->fail_cell;
        w->trail.len = 0;
        w->decisions.len = 0;
        bool fixed = false;
        while (layer_restarts < max_rs) {
            int32_t radius = 2 << layer_restarts;
            layer_restarts++;
            w->restarts++;
            w->rng = kly_rng_seed(kly_hash_combine(p->seed, w->restarts), 0x72737400u + w->layer);
            if (restart_ball(w, fail, radius)) {
                fixed = true;
                break;
            }
            uint32_t again = w->fail_cell;
            undo_to(w, 0);
            fail = again;
        }
        w->bt_used = 0; /* fresh budget after a restart or a reported failure */
        if (!fixed) {
            undo_to(w, 0);
            mark_failed(w, fail);
            layer_restarts = 0;
        }
        w->trail.len = 0;
        /* domains may have widened: refresh the heap */
        w->heap.len = 0;
        for (uint32_t k = 0; k < w->n; ++k) {
            if (w->state[k] != ST_ACTIVE) continue;
            uint32_t cnt = tmask_count(&w->dom[k]);
            if (cnt > 1) heap_push(w, k, cnt);
        }
    }
    w->record = false;
    /* write results */
    KlyTileCell *cells = p->cells[w->layer];
    int32_t sx = w->px - 2, sz = w->pz - 2;
    for (int32_t y = 1; y < w->py - 1; ++y)
        for (int32_t z = 1; z < w->pz - 1; ++z)
            for (int32_t x = 1; x < w->px - 1; ++x) {
                uint32_t c = (uint32_t)((y * w->pz + z) * w->px + x);
                uint32_t bi = ((uint32_t)(y - 1) * (uint32_t)sz + (uint32_t)(z - 1)) * (uint32_t)sx + (uint32_t)(x - 1);
                if (cells[bi].tile != KLY_TILE_SOLVE) continue;
                if (w->state[c] == ST_ACTIVE) {
                    const KlyTileVariant *var = &w->L->variants[tmask_first(&w->dom[c])];
                    cells[bi] = kly_tile_cell(var->tile, var->xform);
                } else {
                    if (w->state[c] == ST_FAILED) push_failure(r, cell_coord(w, c), w->layer);
                    cells[bi] = KLY_TILE_CELL_NONE;
                }
            }
}

static int failure_cmp(const void *pa, const void *pb) {
    const KlyWfcFailure *a = pa, *b = pb;
    if (a->layer != b->layer) return a->layer < b->layer ? -1 : 1;
    if (a->cell.y != b->cell.y) return a->cell.y < b->cell.y ? -1 : 1;
    if (a->cell.z != b->cell.z) return a->cell.z < b->cell.z ? -1 : 1;
    if (a->cell.x != b->cell.x) return a->cell.x < b->cell.x ? -1 : 1;
    return 0;
}

static _Atomic uint64_t solve_calls;

uint64_t kly_wfc_solve_count(void) { return atomic_load(&solve_calls); }

bool kly_wfc_solve(KlyWfc *w, const KlyWfcProblem *p, KlyWfcResult *r) {
    atomic_fetch_add(&solve_calls, 1);
    kly_vec_clear(&r->failures);
    r->ok = true;
    r->decisions = r->backtracks = r->restarts = 0;
    KLY_CHECK(p->ts && p->ts->compiled);
    if (kly_cell_box_empty(p->box)) return true;
    w->p = p;
    w->ts = p->ts;
    w->px = p->box.max[0] - p->box.min[0] + 2;
    w->py = p->box.max[1] - p->box.min[1] + 2;
    w->pz = p->box.max[2] - p->box.min[2] + 2;
    uint64_t n64 = (uint64_t)w->px * (uint64_t)w->py * (uint64_t)w->pz;
    KLY_CHECK(n64 < (1u << 30));
    w->n = (uint32_t)n64;
    w->off[KLY_FACE_PX] = 1;
    w->off[KLY_FACE_NX] = -1;
    w->off[KLY_FACE_PZ] = w->px;
    w->off[KLY_FACE_NZ] = -w->px;
    w->off[KLY_FACE_PY] = w->px * w->pz;
    w->off[KLY_FACE_NY] = -(w->px * w->pz);
    ensure(w, w->n, p->ts->tiles.len ? p->ts->tiles.len : 1);
    w->backtracks = w->restarts = w->decisions_made = 0;
    uint32_t total_bt = 0;
    for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) {
        if (!p->cells[l] || !p->ts->compiled->layer[l].count) {
            /* nothing to place: SOLVE cells become empty */
            if (p->cells[l]) {
                uint64_t vol = kly_cell_box_volume(p->box);
                for (uint64_t i = 0; i < vol; ++i)
                    if (p->cells[l][i].tile == KLY_TILE_SOLVE) p->cells[l][i] = KLY_TILE_CELL_NONE;
            }
            continue;
        }
        w->layer = l;
        w->L = &p->ts->compiled->layer[l];
        w->backtracks = 0;
        solve_layer(w, r);
        total_bt += w->backtracks;
    }
    r->decisions = w->decisions_made;
    r->backtracks = total_bt;
    r->restarts = w->restarts;
    if (r->failures.len > 1) qsort(r->failures.data, r->failures.len, sizeof(KlyWfcFailure), failure_cmp);
    r->ok = r->failures.len == 0;
    w->p = NULL;
    return r->ok;
}

/* ---- grid convenience ---- */

typedef struct GridCtx {
    const KlyTileGrid *g;
} GridCtx;

static KlyTileCell grid_outside(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer) {
    const GridCtx *ctx = user;
    return kly_tile_grid_get(ctx->g, x, y, z, layer);
}

bool kly_wfc_solve_grid(KlyWfc *w, const KlyTileset *ts, KlyTileGrid *g, const KlyWfcGridSolve *s, KlyWfcResult *r) {
    uint64_t vol = kly_cell_box_volume(s->box);
    if (!vol) {
        kly_vec_clear(&r->failures);
        r->ok = true;
        return true;
    }
    KlyTileCell *cells = KLY_NEW_ARRAY(KlyTileCell, vol * KLY_TILE_LAYER_COUNT);
    KlyTileIntent *intents = s->intent ? KLY_NEW_ARRAY(KlyTileIntent, vol) : NULL;
    KlyWfcProblem p = { 0 };
    p.ts = ts;
    p.box = s->box;
    p.seed = s->seed;
    p.ground_y = s->ground_y;
    GridCtx ctx = { g };
    p.outside = grid_outside;
    p.outside_user = &ctx;
    p.intents = intents;
    for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) p.cells[l] = cells + (uint64_t)l * vol;
    for (int32_t y = s->box.min[1]; y < s->box.max[1]; ++y)
        for (int32_t z = s->box.min[2]; z < s->box.max[2]; ++z)
            for (int32_t x = s->box.min[0]; x < s->box.max[0]; ++x) {
                uint32_t i = kly_wfc_cell_index(s->box, x, y, z);
                bool solve = true;
                if (intents) {
                    s->intent(s->intent_user, x, y, z, &intents[i]);
                    solve = (intents[i].flags & KLY_INTENT_PRESENT) != 0;
                }
                for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) {
                    KlyTileCell c = kly_tile_grid_get(g, x, y, z, l);
                    p.cells[l][i] = (solve && !kly_tile_cell_locked(c)) ? kly_tile_cell(KLY_TILE_SOLVE, 0) : c;
                }
            }
    /* Remember which cells we solve before the arrays are overwritten. */
    uint8_t *mask = (uint8_t *)kly_calloc(vol, KLY_TILE_LAYER_COUNT);
    for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l)
        for (uint64_t i = 0; i < vol; ++i) mask[l * vol + i] = p.cells[l][i].tile == KLY_TILE_SOLVE;
    bool ok = kly_wfc_solve(w, &p, r);
    for (int32_t y = s->box.min[1]; y < s->box.max[1]; ++y)
        for (int32_t z = s->box.min[2]; z < s->box.max[2]; ++z)
            for (int32_t x = s->box.min[0]; x < s->box.max[0]; ++x) {
                uint32_t i = kly_wfc_cell_index(s->box, x, y, z);
                for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l)
                    if (mask[l * vol + i]) kly_tile_grid_set(g, x, y, z, l, p.cells[l][i]);
            }
    kly_free(mask);
    kly_free(cells);
    kly_free(intents);
    return ok;
}
