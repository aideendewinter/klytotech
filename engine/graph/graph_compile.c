/* Klytotech node graphs — validation, subgraph flattening and compilation.
 *
 * Everything here is a pure function of graph content: node order comes
 * from ids, never from insertion or link order, so the same graph always
 * compiles to the same bytes. */
#include "graph_internal.h"

/* ---- dependency order ---- */

/* Kahn's algorithm with the ready set ordered by node id. Writes node ids in
 * dependency order; returns how many were ordered (fewer than node count
 * means the rest sit on or behind a cycle). */
static uint32_t topo_order(const KlyGraph *g, KlyGraphIdList *order) {
    uint32_t n = g->nodes.len;
    uint32_t *indeg = KLY_NEW_ARRAY(uint32_t, n ? n : 1);
    uint32_t *first = KLY_NEW_ARRAY(uint32_t, n + 1);
    uint32_t *adj = KLY_NEW_ARRAY(uint32_t, g->links.len ? g->links.len : 1);
    /* Outgoing adjacency by counting sort over source index. */
    kly_vec_foreach(Link, l, &g->links) {
        uint32_t a = graph_find(kly_vec_raw(&g->nodes), sizeof(Node), l->from);
        uint32_t b = graph_find(kly_vec_raw(&g->nodes), sizeof(Node), l->to);
        if (a == UINT32_MAX || b == UINT32_MAX) continue;
        first[a + 1]++;
        indeg[b]++;
    }
    for (uint32_t i = 0; i < n; ++i) first[i + 1] += first[i];
    uint32_t *fill = KLY_NEW_ARRAY(uint32_t, n ? n : 1);
    kly_vec_foreach(Link, l, &g->links) {
        uint32_t a = graph_find(kly_vec_raw(&g->nodes), sizeof(Node), l->from);
        uint32_t b = graph_find(kly_vec_raw(&g->nodes), sizeof(Node), l->to);
        if (a == UINT32_MAX || b == UINT32_MAX) continue;
        adj[first[a] + fill[a]++] = b;
    }
    /* Ready set: node indices kept sorted descending so the smallest pops. */
    KlyVec(uint32_t) ready = { 0 };
    for (uint32_t i = n; i-- > 0;)
        if (!indeg[i]) kly_vec_push(&ready, i);
    uint32_t done = 0;
    while (ready.len) {
        uint32_t i = kly_vec_pop(&ready);
        kly_vec_push(order, g->nodes.data[i].id);
        done++;
        for (uint32_t k = first[i]; k < first[i + 1]; ++k) {
            uint32_t b = adj[k];
            if (--indeg[b]) continue;
            uint32_t pos = 0;
            while (pos < ready.len && ready.data[pos] > b) pos++;
            kly_vec_insert_at(&ready, pos, b);
        }
    }
    kly_vec_free(&ready);
    kly_free(indeg);
    kly_free(first);
    kly_free(adj);
    kly_free(fill);
    return done;
}

/* ---- subgraph references ---- */

static uint32_t subgraph_ref(const KlyGraph *g, const Node *n) {
    if (n->type != g->type->node_subgraph || !n->props) return 0;
    return ((const KlyGraphSubgraphRef *)n->props)->subgraph;
}

/* Which subgraphs (transitively) instantiate themselves. Computed once per
 * validation or flatten with Tarjan's strongly connected components over the
 * "instantiates" edges, so it is linear in subgraphs plus instance nodes even
 * when a subgraph is referenced many times (a naive walk is exponential). */
typedef struct SubCycles {
    const KlyGraph *root;
    bool *on_cycle; /* by index in root->subs */
} SubCycles;

static uint32_t sub_index(const KlyGraph *root, KlyGraphId id) {
    const Subgraph *s = graph_sub_ptr(root, id);
    return s ? (uint32_t)(s - root->subs.data) : UINT32_MAX;
}

static SubCycles sub_cycles(const KlyGraph *root) {
    uint32_t n = root->subs.len;
    SubCycles sc = { root, KLY_NEW_ARRAY(bool, n ? n : 1) };
    uint32_t *first = KLY_NEW_ARRAY(uint32_t, n + 1);
    for (uint32_t i = 0; i < n; ++i) {
        const KlyGraph *sg = root->subs.data[i].graph;
        kly_vec_foreach(Node, nd, &sg->nodes) first[i + 1] += sub_index(root, subgraph_ref(sg, nd)) != UINT32_MAX;
    }
    for (uint32_t i = 0; i < n; ++i) first[i + 1] += first[i];
    uint32_t *adj = KLY_NEW_ARRAY(uint32_t, first[n] ? first[n] : 1);
    for (uint32_t i = 0, k = 0; i < n; ++i) {
        const KlyGraph *sg = root->subs.data[i].graph;
        kly_vec_foreach(Node, nd, &sg->nodes) {
            uint32_t j = sub_index(root, subgraph_ref(sg, nd));
            if (j == UINT32_MAX) continue;
            adj[k++] = j;
            if (j == i) sc.on_cycle[i] = true;
        }
    }
    /* Iterative Tarjan: index/low per vertex, an explicit call stack holding
     * each vertex's next edge, and the SCC stack. */
    uint32_t *index = KLY_NEW_ARRAY(uint32_t, n ? n : 1), *low = KLY_NEW_ARRAY(uint32_t, n ? n : 1);
    uint32_t *edge = KLY_NEW_ARRAY(uint32_t, n ? n : 1), *call = KLY_NEW_ARRAY(uint32_t, n ? n : 1);
    uint32_t *stack = KLY_NEW_ARRAY(uint32_t, n ? n : 1);
    bool *on_stack = KLY_NEW_ARRAY(bool, n ? n : 1);
    uint32_t next_index = 1, sp = 0, cp = 0; /* index 0 = unvisited */
    for (uint32_t root_v = 0; root_v < n; ++root_v) {
        if (index[root_v]) continue;
        call[cp++] = root_v;
        index[root_v] = low[root_v] = next_index++;
        edge[root_v] = first[root_v];
        stack[sp++] = root_v;
        on_stack[root_v] = true;
        while (cp) {
            uint32_t v = call[cp - 1];
            if (edge[v] < first[v + 1]) {
                uint32_t w = adj[edge[v]++];
                if (!index[w]) {
                    index[w] = low[w] = next_index++;
                    edge[w] = first[w];
                    stack[sp++] = w;
                    on_stack[w] = true;
                    call[cp++] = w;
                } else if (on_stack[w] && index[w] < low[v]) {
                    low[v] = index[w];
                }
                continue;
            }
            cp--;
            if (cp && low[v] < low[call[cp - 1]]) low[call[cp - 1]] = low[v];
            if (low[v] != index[v]) continue;
            uint32_t base = sp;
            do on_stack[stack[--base]] = false;
            while (stack[base] != v);
            if (sp - base > 1)
                for (uint32_t k = base; k < sp; ++k) sc.on_cycle[stack[k]] = true;
            sp = base;
        }
    }
    kly_free(first);
    kly_free(adj);
    kly_free(index);
    kly_free(low);
    kly_free(edge);
    kly_free(call);
    kly_free(stack);
    kly_free(on_stack);
    return sc;
}

/* True if subgraph `sid` (transitively) instantiates itself. */
static bool sub_recursive(const SubCycles *sc, KlyGraphId sid) {
    uint32_t i = sub_index(sc->root, sid);
    return i != UINT32_MAX && sc->on_cycle[i];
}

/* ---- validation ---- */

static void validate_one(const KlyGraph *g, const SubCycles *cycles, KlyGraphDiagList *out) {
    const KlyGraphType *t = g->type;
    kly_vec_foreach(Node, n, &g->nodes) {
        if (n->type == NODE_TYPE_UNKNOWN) {
            kly_graph_report(out, g, n->id, KLY_GRAPH_ERROR, "unknown node type '%s'", n->type_name);
            continue;
        }
        uint32_t ref = subgraph_ref(g, n);
        if (n->type == t->node_subgraph) {
            if (!graph_sub_ptr(g->root, ref))
                kly_graph_report(out, g, n->id, KLY_GRAPH_ERROR, "missing subgraph %u", ref);
            else if (ref == g->sub_id || sub_recursive(cycles, ref))
                kly_graph_report(out, g, n->id, KLY_GRAPH_ERROR, "subgraph %u instantiates itself", ref);
        }
        const KlyGraphPinList *pins = graph_node_pins(g, n);
        kly_vec_foreach(KlyGraphPin, p, pins) {
            if (p->dir != KLY_GRAPH_PIN_IN) continue;
            uint32_t links = 0;
            kly_vec_foreach(Link, l, &g->links) links += l->to == n->id && strcmp(l->to_pin, p->name) == 0;
            if (links > 1 && !p->multi)
                kly_graph_report(out, g, n->id, KLY_GRAPH_ERROR, "input '%s' has %u links", p->name, links);
            if (!links && p->required)
                kly_graph_report(out, g, n->id, KLY_GRAPH_ERROR, "input '%s' is not connected", p->name);
        }
        const KlyGraphPort *port = graph_port_props(g, n);
        if (port) {
            if (!port->name || !port->name[0])
                kly_graph_report(out, g, n->id, KLY_GRAPH_ERROR, "port has no name");
            else
                kly_vec_foreach(Node, m, &g->nodes) {
                    if (m->id >= n->id || m->type != n->type) continue;
                    const KlyGraphPort *other = graph_port_props(g, m);
                    if (other->name && strcmp(other->name, port->name) == 0)
                        kly_graph_report(out, g, n->id, KLY_GRAPH_ERROR, "duplicate port '%s'", port->name);
                }
        }
    }
    kly_vec_foreach(Link, l, &g->links) {
        const Node *a = graph_node_ptr(g, l->from), *b = graph_node_ptr(g, l->to);
        KlyGraphId at = b ? l->to : l->from;
        if (!a || !b) {
            kly_graph_report(out, g, a || b ? at : 0, KLY_GRAPH_ERROR, "link %u has a missing node", l->id);
            continue;
        }
        if (a->type == NODE_TYPE_UNKNOWN || b->type == NODE_TYPE_UNKNOWN) continue;
        const KlyGraphPin *pa = graph_find_pin(graph_node_pins(g, a), l->from_pin);
        const KlyGraphPin *pb = graph_find_pin(graph_node_pins(g, b), l->to_pin);
        if (!pa || pa->dir != KLY_GRAPH_PIN_OUT)
            kly_graph_report(out, g, l->from, KLY_GRAPH_ERROR, "no output pin '%s'", l->from_pin);
        else if (!pb || pb->dir != KLY_GRAPH_PIN_IN)
            kly_graph_report(out, g, l->to, KLY_GRAPH_ERROR, "no input pin '%s'", l->to_pin);
        else if (!graph_pin_types_compatible(t, pa->type, pb->type))
            kly_graph_report(out, g, l->to, KLY_GRAPH_ERROR, "input '%s' expects %s, got %s", l->to_pin, pb->type,
                             pa->type);
    }
    if (!t->desc.allow_cycles) {
        KlyGraphIdList order = { 0 };
        if (topo_order(g, &order) < g->nodes.len) {
            KlyMap ordered = { 0 };
            kly_vec_foreach(KlyGraphId, id, &order) kly_map_set(&ordered, *id, 1);
            kly_vec_foreach(Node, n, &g->nodes) if (!kly_map_has(&ordered, n->id))
                kly_graph_report(out, g, n->id, KLY_GRAPH_ERROR, "node is part of a cycle");
            kly_map_free(&ordered);
        }
        kly_vec_free(&order);
    }
    kly_vec_foreach(Rule, r, &t->rules) r->fn(g, out, r->user);
}

static bool diag_less(const KlyGraphDiag *a, const KlyGraphDiag *b) {
    return a->subgraph != b->subgraph ? a->subgraph < b->subgraph : a->node < b->node;
}

uint32_t kly_graph_validate(const KlyGraph *g, KlyGraphDiagList *out) {
    g = g->root;
    uint32_t start = out->len;
    SubCycles cycles = sub_cycles(g);
    validate_one(g, &cycles, out);
    kly_vec_foreach(Subgraph, s, &g->subs) validate_one(s->graph, &cycles, out);
    kly_free(cycles.on_cycle);
    /* Stable insertion sort of what we added (lists are short). */
    for (uint32_t i = start + 1; i < out->len; ++i) {
        KlyGraphDiag d = out->data[i];
        uint32_t j = i;
        while (j > start && diag_less(&d, &out->data[j - 1])) {
            out->data[j] = out->data[j - 1];
            j--;
        }
        out->data[j] = d;
    }
    uint32_t errors = 0;
    for (uint32_t i = start; i < out->len; ++i) errors += out->data[i].severity == KLY_GRAPH_ERROR;
    return errors;
}

/* ---- flattening ---- */

typedef struct Endpoint {
    KlyGraphId node;
    const char *pin;
} Endpoint;
typedef KlyVec(Endpoint) EndpointVec;

static void add_flat_link(KlyGraph *flat, Endpoint a, Endpoint b) {
    Item it = { .kind = ITEM_LINK, .link = { graph_alloc_id(flat), a.node, b.node, (char *)a.pin, (char *)b.pin } };
    graph_set_item(flat, ITEM_LINK, it.link.id, &it);
}

static void copy_node(KlyGraph *dst, const KlyGraph *src, const Node *n, KlyGraphId id, KlyGraphId origin) {
    Item it = { .kind = ITEM_NODE, .node = *n };
    it.node.id = id;
    it.node.origin = origin;
    it.node.group = 0;
    it.node.pins = (KlyGraphPinList){ 0 };
    it.node.pins_epoch = 0;
    KLY_UNUSED(src);
    graph_set_item(dst, ITEM_NODE, id, &it);
}

/* Inlines one subgraph instance node of flat. */
static void inline_instance(KlyGraph *flat, const KlyGraph *root, const Node *inst_in) {
    Node inst = *inst_in; /* the live node goes away below */
    KlyGraphId sid = inst.id;
    KlyGraphId origin = inst.origin ? inst.origin : sid;
    const KlyGraph *sg = graph_sub_ptr(root, subgraph_ref(flat, &inst))->graph;
    const KlyGraphType *t = sg->type;
    KlyMap map = { 0 };
    kly_vec_foreach(Node, n, &sg->nodes) {
        if (n->type == t->node_input || n->type == t->node_output) continue;
        KlyGraphId id = graph_alloc_id(flat);
        kly_map_set(&map, n->id, id);
        copy_node(flat, sg, n, id, origin);
    }
    /* Snapshot the instance's outer links (copies, the vector changes). */
    KlyVec(Link) outer = { 0 };
    kly_vec_foreach(Link, l, &flat->links) if (l->from == sid || l->to == sid) kly_vec_push(&outer, *l);
    EndpointVec srcs = { 0 }, dsts = { 0 };
    kly_vec_foreach(Link, l, &sg->links) {
        kly_vec_clear(&srcs);
        kly_vec_clear(&dsts);
        const Node *a = graph_node_ptr(sg, l->from), *b = graph_node_ptr(sg, l->to);
        if (!a || !b) continue;
        if (a->type == t->node_input) {
            const KlyGraphPort *p = a->props;
            kly_vec_foreach(Link, o, &outer) if (o->to == sid && p->name && strcmp(o->to_pin, p->name) == 0)
                kly_vec_push(&srcs, (Endpoint){ o->from, o->from_pin });
        } else {
            kly_vec_push(&srcs, (Endpoint){ (KlyGraphId)kly_map_get_or(&map, a->id, 0), l->from_pin });
        }
        if (b->type == t->node_output) {
            const KlyGraphPort *p = b->props;
            kly_vec_foreach(Link, o, &outer) if (o->from == sid && p->name && strcmp(o->from_pin, p->name) == 0)
                kly_vec_push(&dsts, (Endpoint){ o->to, o->to_pin });
        } else {
            kly_vec_push(&dsts, (Endpoint){ (KlyGraphId)kly_map_get_or(&map, b->id, 0), l->to_pin });
        }
        kly_vec_foreach(Endpoint, s, &srcs) kly_vec_foreach(Endpoint, d, &dsts) add_flat_link(flat, *s, *d);
    }
    kly_vec_foreach(Link, o, &outer) graph_set_item(flat, ITEM_LINK, o->id, NULL);
    graph_set_item(flat, ITEM_NODE, sid, NULL);
    kly_vec_free(&outer);
    kly_vec_free(&srcs);
    kly_vec_free(&dsts);
    kly_map_free(&map);
}

KlyGraph *kly_graph_flatten(const KlyGraph *g, KlyGraphDiagList *diags) {
    const KlyGraph *root = g->root;
    /* Reject missing and recursive references up front. */
    bool ok = true;
    SubCycles cycles = sub_cycles(root);
    for (int pass = -1; pass < (int)root->subs.len; ++pass) {
        const KlyGraph *sg = pass < 0 ? g : root->subs.data[pass].graph;
        kly_vec_foreach(Node, n, &sg->nodes) {
            uint32_t r = subgraph_ref(sg, n);
            if (n->type != sg->type->node_subgraph) continue;
            if (!graph_sub_ptr(root, r)) {
                kly_graph_report(diags, sg, n->id, KLY_GRAPH_ERROR, "missing subgraph %u", r);
                ok = false;
            } else if (sub_recursive(&cycles, r)) {
                kly_graph_report(diags, sg, n->id, KLY_GRAPH_ERROR, "subgraph %u instantiates itself", r);
                ok = false;
            }
        }
    }
    kly_free(cycles.on_cycle);
    if (!ok) return NULL;
    KlyGraph *flat = graph_new(g->type, NULL, false);
    flat->next_id = root->next_id;
    kly_vec_foreach(Node, n, &g->nodes) copy_node(flat, g, n, n->id, n->origin);
    kly_vec_foreach(Link, l, &g->links) {
        Item it = { .kind = ITEM_LINK, .link = *l };
        graph_set_item(flat, ITEM_LINK, l->id, &it);
    }
    for (;;) {
        const Node *inst = NULL;
        kly_vec_foreach(Node, n, &flat->nodes) if (n->type == flat->type->node_subgraph) {
            inst = n;
            break;
        }
        if (!inst) break;
        inline_instance(flat, root, inst);
    }
    flat->recording = true;
    return flat;
}

/* ---- compile ---- */

bool kly_graph_compile(const KlyGraph *g, KlyGraphCompiled *out) {
    memset(out, 0, sizeof *out);
    const KlyGraphType *t = g->type;
    if (!t->desc.compile) {
        kly_graph_report(&out->diags, g, 0, KLY_GRAPH_ERROR, "graph type '%s' has no compiler", t->name);
        return false;
    }
    if (kly_graph_validate(g, &out->diags)) return false;
    KlyGraph *flat = kly_graph_flatten(g, &out->diags);
    if (!flat) return false;
    KlyGraphIdList order = { 0 };
    uint32_t done = topo_order(flat, &order);
    if (done < flat->nodes.len) {
        KlyMap seen = { 0 };
        kly_vec_foreach(KlyGraphId, id, &order) kly_map_set(&seen, *id, 1);
        kly_vec_foreach(Node, n, &flat->nodes) if (!kly_map_has(&seen, n->id)) kly_vec_push(&order, n->id);
        kly_map_free(&seen);
    }
    KlyGraphCompileCtx ctx = { .graph = flat, .source = g, .order = order.data, .order_count = order.len,
                               .out = &out->data, .diags = &out->diags, .user = t->desc.user };
    bool ok = t->desc.compile(&ctx);
    kly_vec_foreach(KlyGraphDiag, d, &out->diags) ok = ok && d->severity != KLY_GRAPH_ERROR;
    out->hash = kly_hash_bytes(out->data.bytes.data, out->data.bytes.len, 0);
    kly_vec_free(&order);
    kly_graph_destroy(flat);
    return ok;
}

void kly_graph_compiled_free(KlyGraphCompiled *c) {
    kly_bin_free(&c->data);
    kly_vec_free(&c->diags);
}
