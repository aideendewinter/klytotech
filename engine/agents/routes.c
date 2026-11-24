/* Klytotech agents — the coarse route graph and deterministic shortest paths. */
#include "agents_internal.h"

#include <math.h>
#include <stdlib.h>

KlyRouteGraph *kly_route_graph_create(void) { return KLY_NEW(KlyRouteGraph); }

void kly_route_graph_destroy(KlyRouteGraph *g) {
    if (!g) return;
    kly_vec_free(&g->nodes);
    kly_vec_free(&g->edges);
    kly_vec_free(&g->adj_start);
    kly_vec_free(&g->adj);
    kly_free(g);
}

KlyRouteGraph *kly_route_graph_clone(const KlyRouteGraph *src) {
    KlyRouteGraph *g = kly_route_graph_create();
    if (!src) return g;
    kly_vec_reserve(&g->nodes, src->nodes.len);
    if (src->nodes.len) memcpy(g->nodes.data, src->nodes.data, sizeof(KlyRouteNode) * src->nodes.len);
    g->nodes.len = src->nodes.len;
    kly_vec_reserve(&g->edges, src->edges.len);
    if (src->edges.len) memcpy(g->edges.data, src->edges.data, sizeof(KlyRouteEdge) * src->edges.len);
    g->edges.len = src->edges.len;
    g->adj_dirty = true;
    return g;
}

uint32_t kly_route_add_node(KlyRouteGraph *g, uint64_t zone_key, KlyDVec3 pos, uint64_t tag) {
    kly_vec_push(&g->nodes, ((KlyRouteNode){ zone_key, pos, tag }));
    g->adj_dirty = true;
    return g->nodes.len - 1;
}

uint64_t route_seconds_to_us(double s) {
    if (!(s > 0)) return 0;
    /* Huge and infinite durations ("never") saturate well below the u64
     * range, so adding them to simulation times can't wrap (llround of an
     * out-of-range value is unspecified, too). */
    if (s >= (double)ROUTE_MAX_US / 1e6) return ROUTE_MAX_US;
    return (uint64_t)llround(s * 1e6);
}

uint64_t route_add_us(uint64_t a, uint64_t b) { return a > UINT64_MAX - 1 - b ? UINT64_MAX - 1 : a + b; }

uint32_t kly_route_add_edge(KlyRouteGraph *g, uint32_t from, uint32_t to, double cost_s, uint32_t flags) {
    KLY_CHECK(from < g->nodes.len && to < g->nodes.len);
    kly_vec_push(&g->edges, ((KlyRouteEdge){ from, to, route_seconds_to_us(cost_s), flags, true }));
    g->adj_dirty = true;
    return g->edges.len - 1;
}

uint32_t kly_route_add_link(KlyRouteGraph *g, uint32_t a, uint32_t b, double cost_s, uint32_t flags) {
    uint32_t e = kly_route_add_edge(g, a, b, cost_s, flags);
    kly_route_add_edge(g, b, a, cost_s, flags);
    return e;
}

uint32_t kly_route_node_count(const KlyRouteGraph *g) { return g->nodes.len; }
uint32_t kly_route_edge_count(const KlyRouteGraph *g) { return g->edges.len; }
const KlyRouteNode *kly_route_node(const KlyRouteGraph *g, uint32_t n) {
    return n < g->nodes.len ? &g->nodes.data[n] : NULL;
}
const KlyRouteEdge *kly_route_edge(const KlyRouteGraph *g, uint32_t e) {
    return e < g->edges.len ? &g->edges.data[e] : NULL;
}

void kly_route_set_edge_enabled(KlyRouteGraph *g, uint32_t e, bool enabled) {
    if (e < g->edges.len) g->edges.data[e].enabled = enabled;
}

void kly_route_set_edge_cost(KlyRouteGraph *g, uint32_t e, double cost_s) {
    if (e < g->edges.len) g->edges.data[e].cost_us = route_seconds_to_us(cost_s);
}

/* Outgoing edges per node in edge-index order (CSR), rebuilt lazily. */
static void build_adjacency(KlyRouteGraph *g) {
    if (!g->adj_dirty) return;
    uint32_t n = g->nodes.len;
    kly_vec_resize(&g->adj_start, n + 1);
    memset(g->adj_start.data, 0, sizeof(uint32_t) * (n + 1));
    for (uint32_t i = 0; i < g->edges.len; ++i) g->adj_start.data[g->edges.data[i].from + 1]++;
    for (uint32_t i = 0; i < n; ++i) g->adj_start.data[i + 1] += g->adj_start.data[i];
    kly_vec_resize(&g->adj, g->edges.len);
    KlyVec(uint32_t) fill = { 0 };
    kly_vec_resize(&fill, n);
    for (uint32_t i = 0; i < g->edges.len; ++i) {
        uint32_t f = g->edges.data[i].from;
        g->adj.data[g->adj_start.data[f] + fill.data[f]++] = i;
    }
    kly_vec_free(&fill);
    g->adj_dirty = false;
}

void route_scratch_free(RouteScratch *s) {
    kly_vec_free(&s->dist);
    kly_vec_free(&s->prev);
    kly_vec_free(&s->heap);
    kly_vec_free(&s->done);
}

static bool heap_less(RouteHeapItem a, RouteHeapItem b) { return a.dist != b.dist ? a.dist < b.dist : a.node < b.node; }

static void heap_push(RouteScratch *s, uint64_t dist, uint32_t node) {
    kly_vec_push(&s->heap, ((RouteHeapItem){ dist, node }));
    uint32_t i = s->heap.len - 1;
    while (i) {
        uint32_t p = (i - 1) / 2;
        if (!heap_less(s->heap.data[i], s->heap.data[p])) break;
        RouteHeapItem t = s->heap.data[i];
        s->heap.data[i] = s->heap.data[p];
        s->heap.data[p] = t;
        i = p;
    }
}

static RouteHeapItem heap_pop(RouteScratch *s) {
    RouteHeapItem top = s->heap.data[0];
    s->heap.data[0] = s->heap.data[--s->heap.len];
    uint32_t i = 0, n = s->heap.len;
    for (;;) {
        uint32_t l = 2 * i + 1, r = l + 1, m = i;
        if (l < n && heap_less(s->heap.data[l], s->heap.data[m])) m = l;
        if (r < n && heap_less(s->heap.data[r], s->heap.data[m])) m = r;
        if (m == i) break;
        RouteHeapItem t = s->heap.data[i];
        s->heap.data[i] = s->heap.data[m];
        s->heap.data[m] = t;
        i = m;
    }
    return top;
}

bool route_find_path(KlyRouteGraph *g, uint32_t from, uint32_t to, RouteScratch *s, KlyRoutePath *out) {
    out->edges.len = 0;
    out->cost_us = 0;
    uint32_t n = g->nodes.len;
    if (from >= n || to >= n) return false;
    if (from == to) return true;
    build_adjacency(g);
    kly_vec_resize(&s->dist, n);
    kly_vec_resize(&s->prev, n);
    kly_vec_resize(&s->done, n);
    for (uint32_t i = 0; i < n; ++i) {
        s->dist.data[i] = UINT64_MAX;
        s->prev.data[i] = KLY_ROUTE_NONE;
        s->done.data[i] = 0;
    }
    s->heap.len = 0;
    s->dist.data[from] = 0;
    heap_push(s, 0, from);
    while (s->heap.len) {
        RouteHeapItem it = heap_pop(s);
        uint32_t u = it.node;
        if (s->done.data[u] || it.dist != s->dist.data[u]) continue;
        s->done.data[u] = 1;
        if (u == to) break;
        for (uint32_t k = g->adj_start.data[u]; k < g->adj_start.data[u + 1]; ++k) {
            uint32_t ei = g->adj.data[k];
            const KlyRouteEdge *e = &g->edges.data[ei];
            if (!e->enabled || s->done.data[e->to]) continue;
            uint64_t nd = route_add_us(it.dist, e->cost_us); /* UINT64_MAX means unreached */
            /* Equal distances keep the first predecessor found; nodes pop in
             * (distance, index) order and edges scan in index order, so the
             * choice depends only on the graph. */
            if (nd < s->dist.data[e->to]) {
                s->dist.data[e->to] = nd;
                s->prev.data[e->to] = ei;
                heap_push(s, nd, e->to);
            }
        }
    }
    if (s->dist.data[to] == UINT64_MAX) return false;
    for (uint32_t v = to; v != from;) {
        uint32_t ei = s->prev.data[v];
        kly_vec_push(&out->edges, ei);
        v = g->edges.data[ei].from;
    }
    for (uint32_t i = 0, j = out->edges.len - 1; i < j; ++i, --j) {
        uint32_t t = out->edges.data[i];
        out->edges.data[i] = out->edges.data[j];
        out->edges.data[j] = t;
    }
    out->cost_us = s->dist.data[to];
    return true;
}

bool kly_route_find_path(const KlyRouteGraph *g, uint32_t from, uint32_t to, KlyRoutePath *out) {
    RouteScratch s = { 0 };
    /* Adjacency is a cache: building it doesn't change the graph's meaning. */
    bool ok = route_find_path((KlyRouteGraph *)g, from, to, &s, out);
    route_scratch_free(&s);
    return ok;
}

void kly_route_path_free(KlyRoutePath *p) {
    kly_vec_free(&p->edges);
    p->cost_us = 0;
}

uint32_t kly_route_nearest_node(const KlyRouteGraph *g, uint64_t zone_key, KlyDVec3 pos) {
    uint32_t best = KLY_ROUTE_NONE;
    double bd = 0;
    for (uint32_t i = 0; i < g->nodes.len; ++i) {
        const KlyRouteNode *n = &g->nodes.data[i];
        if (zone_key && n->zone_key != zone_key) continue;
        double dx = n->pos.x - pos.x, dy = n->pos.y - pos.y, dz = n->pos.z - pos.z;
        double d = dx * dx + dy * dy + dz * dz;
        if (best == KLY_ROUTE_NONE || d < bd) {
            best = i;
            bd = d;
        }
    }
    return best;
}

uint64_t kly_route_graph_hash(const KlyRouteGraph *g) {
    uint64_t h = kly_hash_combine(g->nodes.len, g->edges.len);
    for (uint32_t i = 0; i < g->nodes.len; ++i) {
        const KlyRouteNode *n = &g->nodes.data[i];
        h = kly_hash_combine(h, n->zone_key);
        h = kly_hash_bytes(&n->pos, sizeof n->pos, h);
        h = kly_hash_combine(h, n->tag);
    }
    for (uint32_t i = 0; i < g->edges.len; ++i) {
        const KlyRouteEdge *e = &g->edges.data[i];
        h = kly_hash_combine(h, ((uint64_t)e->from << 32) | e->to);
        h = kly_hash_combine(h, e->cost_us);
        h = kly_hash_combine(h, e->flags);
    }
    return h;
}
