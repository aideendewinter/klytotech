/* HLOD hierarchy: node keys, bounds, screen-space error and the per-tick
 * cut through the sparse hierarchy of LOD zones. */
#include "stream_internal.h"

#include <math.h>

/* ---- keys ---- */

KlyHlodKey kly_hlod_key(KlyWorld *w, KlyIVec3 c, uint32_t level) {
    KlyHlodKey k = { w, (uint8_t)level, { 0, 0, 0 } };
    k.block = kly_iv3(kly_hlod_shift(c.x, level), kly_hlod_shift(c.y, level), kly_hlod_shift(c.z, level));
    return k;
}

KlyHlodKey kly_hlod_parent(KlyHlodKey k) {
    KlyHlodKey p = { k.world, (uint8_t)(k.level + 1), { 0, 0, 0 } };
    p.block = kly_iv3(kly_hlod_shift(k.block.x, 1), kly_hlod_shift(k.block.y, 1), kly_hlod_shift(k.block.z, 1));
    return p;
}

uint64_t kly_hlod_id(KlyHlodKey k) {
    uint64_t h = kly_world_guid(kly_world_key(k.world));
    h = kly_hash_combine(h, k.level);
    h = kly_hash_combine(h, (uint32_t)k.block.x);
    h = kly_hash_combine(h, (uint32_t)k.block.y);
    return kly_hash_combine(h, (uint32_t)k.block.z);
}

void kly_hlod_bounds(KlyHlodKey k, KlyDVec3 *mn, KlyDVec3 *mx) {
    KlyIVec3 cs = kly_world_cell_size(k.world);
    double span = ldexp(1.0, k.level);
    *mn = kly_dv3(k.block.x * span * cs.x, k.block.y * span * cs.y, k.block.z * span * cs.z);
    *mx = kly_dv3((k.block.x + 1) * span * cs.x, (k.block.y + 1) * span * cs.y, (k.block.z + 1) * span * cs.z);
}

static double node_distance(KlyHlodKey k, KlyDVec3 p) {
    KlyDVec3 mn, mx;
    kly_hlod_bounds(k, &mn, &mx);
    double lo[3] = { mn.x, mn.y, mn.z }, hi[3] = { mx.x, mx.y, mx.z }, q[3] = { p.x, p.y, p.z }, d2 = 0;
    for (int a = 0; a < 3; ++a) {
        double e = q[a] < lo[a] ? lo[a] - q[a] : q[a] > hi[a] ? q[a] - hi[a] : 0;
        d2 += e * e;
    }
    return sqrt(d2);
}

double kly_hlod_screen_error(KlyHlodKey k, double error_m, KlyDVec3 camera, float fov_y, float screen_h) {
    if (fov_y <= 0) fov_y = 60.0f * KLY_DEG2RAD;
    if (screen_h <= 0) screen_h = 1080.0f;
    double d = node_distance(k, camera);
    if (d < 1e-3) return INFINITY;
    return error_m * screen_h / (2.0 * d * tan(fov_y * 0.5));
}

/* ---- node records ---- */

NodeRec *stream_node(const KlyStreamer *s, KlyHlodKey key) {
    uint64_t v;
    if (!key.world || !kly_map_get(&s->node_by_id, kly_hlod_id(key), &v)) return NULL;
    NodeRec *n = (NodeRec *)(uintptr_t)v;
    /* Ids are 64-bit hashes; a collision is a broken invariant, not data. */
    KLY_CHECK(n->key.world == key.world && n->key.level == key.level && kly_iv3_eq(n->key.block, key.block));
    return n;
}

NodeRec *stream_node_ensure(KlyStreamer *s, KlyHlodKey key) {
    NodeRec *n = stream_node(s, key);
    if (n) return n;
    n = KLY_NEW(NodeRec);
    n->key = key;
    n->id = kly_hlod_id(key);
    kly_map_set(&s->node_by_id, n->id, (uint64_t)(uintptr_t)n);
    kly_vec_push(&s->nodes, n);
    return n;
}

bool stream_node_ready(const KlyStreamer *s, const NodeRec *n) {
    return n->state == NODE_RESIDENT && (!s->desc.presentation || (n->rendered && n->alpha >= 1.0f));
}

/* ---- selection ---- */


static int pair_cmp(const void *a, const void *b) {
    const Pair *x = a, *y = b;
    if (x->parent != y->parent) return x->parent < y->parent ? -1 : 1;
    return x->child < y->child ? -1 : x->child > y->child;
}

static int key_order(const KlyHlodKey *x, const KlyHlodKey *y) {
    int r = strcmp(kly_world_key(x->world), kly_world_key(y->world));
    if (r) return r;
    if (x->level != y->level) return x->level < y->level ? -1 : 1;
    if (x->block.x != y->block.x) return x->block.x < y->block.x ? -1 : 1;
    if (x->block.y != y->block.y) return x->block.y < y->block.y ? -1 : 1;
    return x->block.z < y->block.z ? -1 : x->block.z > y->block.z;
}
static int key_cmp(const void *a, const void *b) { return key_order(a, b); }

typedef struct Cut {
    KlyStreamer *s;
    KlyMap nodes;             /* id -> index in keys */
    KeyVec keys;
    PairVec pairs;            /* sorted */
    KlyMap holds_full;        /* ids of nodes containing a Full zone */
    KeyVec out;
} Cut;

static void cut_add_node(Cut *c, KlyHlodKey k, uint64_t id) {
    if (kly_map_has(&c->nodes, id)) return; /* kly_map_set would overwrite the index */
    kly_map_set(&c->nodes, id, c->keys.len);
    kly_vec_push(&c->keys, k);
}

/* Largest projected error of the node from any view in its world. */
static double node_sse(const KlyStreamer *s, KlyHlodKey k) {
    double err = s->desc.loader.hlod_error ? s->desc.loader.hlod_error(s->desc.loader.user, k)
                                           : s->desc.hlod_error_m * ldexp(1.0, k.level);
    double best = 0;
    kly_vec_foreach(ViewSlot, vs, &s->views) {
        if (!vs->used || vs->view.active.world != k.world) continue;
        KlyDVec3 cam = stream_view_camera(&vs->view, k.world);
        best = KLY_MAX(best, kly_hlod_screen_error(k, err, cam, vs->view.fov_y_rad, vs->view.screen_height_px));
    }
    return best;
}

static double node_view_distance(const KlyStreamer *s, KlyHlodKey k) {
    double best = INFINITY;
    kly_vec_foreach(ViewSlot, vs, &s->views) {
        if (vs->used && vs->view.active.world == k.world)
            best = KLY_MIN(best, node_distance(k, stream_view_camera(&vs->view, k.world)));
    }
    return best;
}

static void cut_build(Cut *c) {
    KlyStreamer *s = c->s;
    kly_vec_foreach(ZoneRec *, zp, &s->wants) {
        ZoneRec *z = *zp;
        if (z->content != 1 || z->ref.implicit) continue;
        uint32_t max = kly_world_hlod_levels(z->ref.world);
        if (z->desired >= KLY_TIER_FULL) {
            for (uint32_t l = 1; l <= max; ++l)
                kly_map_set(&c->holds_full, kly_hlod_id(kly_hlod_key(z->ref.world, z->ref.anchor, l)), 1);
            continue;
        }
        if (z->desired != KLY_TIER_LOD) continue;
        uint64_t below = 0;
        for (uint32_t l = 0; l <= max; ++l) {
            KlyHlodKey k = kly_hlod_key(z->ref.world, z->ref.anchor, l);
            uint64_t id = kly_hlod_id(k);
            cut_add_node(c, k, id);
            if (l) kly_vec_push(&c->pairs, (Pair){ id, below });
            below = id;
        }
    }
    if (c->pairs.len > 1) qsort(c->pairs.data, c->pairs.len, sizeof(Pair), pair_cmp);
}

/* Top-down: keep a node if its error is small enough and it holds no Full
 * zone, else refine into its children. */
static void cut_walk(Cut *c) {
    KeyVec stack = c->s->scratch.cut_stack;
    kly_vec_clear(&stack);
    kly_vec_foreach(KlyHlodKey, k, &c->keys) if (k->level == kly_world_hlod_levels(k->world)) kly_vec_push(&stack, *k);
    if (stack.len > 1) qsort(stack.data, stack.len, sizeof(KlyHlodKey), key_cmp);
    while (stack.len) {
        KlyHlodKey k = kly_vec_pop(&stack);
        uint64_t id = kly_hlod_id(k);
        if (k.level == 0 || (!kly_map_has(&c->holds_full, id) && node_sse(c->s, k) <= c->s->desc.sse_threshold_px)) {
            kly_vec_push(&c->out, k);
            continue;
        }
        uint32_t lo = 0, hi = c->pairs.len;
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            if (c->pairs.data[mid].parent < id) lo = mid + 1;
            else hi = mid;
        }
        for (uint32_t i = lo; i < c->pairs.len && c->pairs.data[i].parent == id; ++i) {
            if (i > lo && c->pairs.data[i].child == c->pairs.data[i - 1].child) continue;
            uint64_t idx;
            if (kly_map_get(&c->nodes, c->pairs.data[i].child, &idx)) kly_vec_push(&stack, c->keys.data[idx]);
        }
    }
    c->s->scratch.cut_stack = stack;
}

static int rank_cmp(const void *a, const void *b) {
    const NodeRec *x = *(NodeRec *const *)a, *y = *(NodeRec *const *)b;
    if (x->dist != y->dist) return x->dist < y->dist ? -1 : 1;
    return x->id < y->id ? -1 : x->id > y->id;
}

/* Marks the cut as wanted, dropping the furthest nodes past the budget. */
static void cut_commit(KlyStreamer *s, KeyVec *cut) {
    NodeRecVec ranked = s->scratch.ranked;
    kly_vec_clear(&ranked);
    size_t total = 0;
    kly_vec_foreach(KlyHlodKey, k, cut) {
        NodeRec *n = stream_node_ensure(s, *k);
        if (n->selected) continue; /* listed twice */
        n->selected = true;
        n->dist = node_view_distance(s, *k);
        total += n->state == NODE_RESIDENT ? n->size : n->known_size;
        kly_vec_push(&ranked, n);
    }
    if (ranked.len > 1) qsort(ranked.data, ranked.len, sizeof(NodeRec *), rank_cmp);
    size_t used = 0, budget = s->desc.budget_lod;
    kly_vec_foreach(NodeRec *, r, &ranked) {
        NodeRec *n = *r;
        size_t sz = n->state == NODE_RESIDENT ? n->size : n->known_size;
        if (budget && total > budget && used + sz > budget) {
            n->selected = false;
            continue;
        }
        used += sz;
        n->want_tick = s->tick;
        kly_vec_push(&s->selected, n->key);
    }
    s->scratch.ranked = ranked;
    stream_sort_selected(s);
}

void stream_sort_selected(KlyStreamer *s) {
    if (s->selected.len > 1) qsort(s->selected.data, s->selected.len, sizeof(KlyHlodKey), key_cmp);
}

void stream_select_hlod(KlyStreamer *s) {
    kly_vec_clear(&s->selected);
    kly_vec_foreach(NodeRec *, n, &s->nodes) (*n)->selected = false;
    StreamScratch *sc = &s->scratch;
    Cut c = { .s = s, .nodes = sc->cut_nodes, .keys = sc->cut_keys, .pairs = sc->cut_pairs,
              .holds_full = sc->cut_full, .out = sc->cut_out };
    kly_map_clear(&c.nodes);
    kly_map_clear(&c.holds_full);
    kly_vec_clear(&c.keys);
    kly_vec_clear(&c.pairs);
    kly_vec_clear(&c.out);
    cut_build(&c);
    cut_walk(&c);
    cut_commit(s, &c.out);
    sc->cut_nodes = c.nodes;
    sc->cut_full = c.holds_full;
    sc->cut_keys = c.keys;
    sc->cut_pairs = c.pairs;
    sc->cut_out = c.out;
}
