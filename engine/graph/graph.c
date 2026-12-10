/* Klytotech node graphs — storage, queries, editing and the undo stack.
 *
 * Items live in per-kind vectors sorted by id. Every change goes through
 * graph_set_item, which records (before, after) copies of the item into the
 * open transaction, so undo and redo are just "set the item back". */
#include "graph_internal.h"

#include <stdio.h>

/* ---- sorted item vectors ---- */

static uint32_t lower_bound(const KlyVecRaw *v, size_t elem_size, KlyGraphId id) {
    uint32_t lo = 0, hi = v->len;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        KlyGraphId m = *(const KlyGraphId *)((const char *)v->data + elem_size * mid);
        if (m < id) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

uint32_t graph_find(const KlyVecRaw *v, size_t elem_size, KlyGraphId id) {
    uint32_t i = lower_bound(v, elem_size, id);
    if (i < v->len && *(const KlyGraphId *)((const char *)v->data + elem_size * i) == id) return i;
    return UINT32_MAX;
}

static KlyVecRaw *kind_vec(const KlyGraph *g, ItemKind kind, size_t *elem_size) {
    switch (kind) {
    case ITEM_NODE: *elem_size = sizeof(Node); return kly_vec_raw(&g->nodes);
    case ITEM_LINK: *elem_size = sizeof(Link); return kly_vec_raw(&g->links);
    case ITEM_COMMENT: *elem_size = sizeof(Comment); return kly_vec_raw(&g->comments);
    case ITEM_GROUP: *elem_size = sizeof(Group); return kly_vec_raw(&g->groups);
    case ITEM_SUBGRAPH: *elem_size = sizeof(Subgraph); return kly_vec_raw(&g->subs);
    default: kly_panic("bad item kind");
    }
}

static void *kind_find(const KlyGraph *g, ItemKind kind, KlyGraphId id) {
    size_t es;
    KlyVecRaw *v = kind_vec(g, kind, &es);
    uint32_t i = graph_find(v, es, id);
    return i == UINT32_MAX ? NULL : (char *)v->data + es * i;
}

Node *graph_node_ptr(const KlyGraph *g, KlyGraphId id) { return kind_find(g, ITEM_NODE, id); }
Link *graph_link_ptr(const KlyGraph *g, KlyGraphId id) { return kind_find(g, ITEM_LINK, id); }
Group *graph_group_ptr(const KlyGraph *g, KlyGraphId id) { return kind_find(g, ITEM_GROUP, id); }
Subgraph *graph_sub_ptr(const KlyGraph *g, KlyGraphId id) { return kind_find(g, ITEM_SUBGRAPH, id); }

/* ---- items ---- */

static KlyTypeRegistry *types_of(const KlyGraph *g) { return g->type->reg->types; }

static void pins_cache_free(Node *n) {
    kly_vec_foreach(KlyGraphPin, p, &n->pins) {
        kly_free((void *)p->name);
        kly_free((void *)p->type);
    }
    kly_vec_free(&n->pins);
    n->pins_epoch = 0;
}

static void *props_new(const KlyGraph *g, KlyTypeId type) {
    const KlyTypeDesc *d = kly_types_get(types_of(g), type);
    void *p = kly_alloc_aligned(d->size ? d->size : 1, d->align ? d->align : 1);
    kly_value_init(types_of(g), type, p, 1);
    return p;
}

static void props_free(const KlyGraph *g, KlyTypeId type, void *p) {
    if (!p) return;
    kly_value_fini(types_of(g), type, p, 1);
    kly_free_aligned(p);
}

void graph_item_free(const KlyGraph *g, Item *it) {
    switch (it->kind) {
    case ITEM_NODE: {
        Node *n = &it->node;
        if (n->props) props_free(g, graph_node_type(g->type, n->type)->props, n->props);
        if (n->raw) {
            kly_kdl_free(n->raw);
            kly_free(n->raw);
        }
        kly_free(n->type_name);
        pins_cache_free(n);
        break;
    }
    case ITEM_LINK:
        kly_free(it->link.from_pin);
        kly_free(it->link.to_pin);
        break;
    case ITEM_COMMENT: kly_free(it->comment.text); break;
    case ITEM_GROUP: kly_free(it->group.title); break;
    case ITEM_SUBGRAPH: kly_free(it->sub.name); break; /* the graph is owned by the root's list */
    default: break;
    }
    memset(it, 0, sizeof *it);
}

void graph_item_copy(const KlyGraph *g, Item *dst, const Item *src) {
    *dst = *src;
    switch (src->kind) {
    case ITEM_NODE: {
        Node *n = &dst->node;
        n->type_name = kly_strdup(src->node.type_name);
        n->pins = (KlyGraphPinList){ 0 };
        n->pins_epoch = 0;
        if (src->node.props) {
            KlyTypeId t = graph_node_type(g->type, n->type)->props;
            n->props = props_new(g, t);
            kly_value_copy(types_of(g), t, n->props, src->node.props, 1);
        }
        if (src->node.raw) {
            n->raw = KLY_NEW(KlyKdlDoc);
            kly_kdl_init(n->raw);
            kly_kdl_foreach_child(&src->node.raw->root, c) graph_kdl_copy(n->raw, NULL, c);
        }
        break;
    }
    case ITEM_LINK:
        dst->link.from_pin = kly_strdup(src->link.from_pin);
        dst->link.to_pin = kly_strdup(src->link.to_pin);
        break;
    case ITEM_COMMENT: dst->comment.text = kly_strdup(src->comment.text ? src->comment.text : ""); break;
    case ITEM_GROUP: dst->group.title = kly_strdup(src->group.title ? src->group.title : ""); break;
    case ITEM_SUBGRAPH: dst->sub.name = src->sub.name ? kly_strdup(src->sub.name) : NULL; break;
    default: break;
    }
}

/* Whether node id of h is an instance of subgraph sub: the live node, else
 * (deleted, its links waiting in an undo stack) the node as h's undo and
 * redo stacks hold it. */
static bool node_is_instance(const KlyGraph *h, const Node *n, KlyGraphId sub) {
    return n && n->type == h->type->node_subgraph && n->props && ((const KlyGraphSubgraphRef *)n->props)->subgraph == sub;
}

static bool txns_instance(const KlyGraph *h, const TxnVec *v, KlyGraphId id, KlyGraphId sub, bool *found) {
    kly_vec_foreach(const Txn, t, v) kly_vec_foreach(const Op, op, &t->ops) {
        if (op->kind != ITEM_NODE || op->id != id) continue;
        const Item *it = op->has_before ? &op->before : op->has_after ? &op->after : NULL;
        if (!it) continue;
        *found = true;
        return node_is_instance(h, &it->node, sub);
    }
    return false;
}

static bool is_instance(const KlyGraph *h, KlyGraphId id, KlyGraphId sub) {
    const Node *n = graph_node_ptr(h, id);
    if (n) return node_is_instance(h, n, sub);
    bool found = false;
    bool r = txns_instance(h, &h->undo, id, sub, &found);
    if (!found) r = txns_instance(h, &h->redo, id, sub, &found);
    return r;
}

static void pin_follow(KlyGraph *h, Link *l, bool input, KlyGraphId sub, const char *from, const char *to) {
    char **pin = input ? &l->to_pin : &l->from_pin;
    if (!*pin || strcmp(*pin, from) != 0 || !is_instance(h, input ? l->to : l->from, sub)) return;
    kly_free(*pin);
    *pin = kly_strdup(to);
}

static void txns_follow(KlyGraph *h, TxnVec *v, bool input, KlyGraphId sub, const char *from, const char *to) {
    kly_vec_foreach(Txn, t, v) kly_vec_foreach(Op, op, &t->ops) {
        if (op->kind != ITEM_LINK) continue;
        if (op->has_before) pin_follow(h, &op->before.link, input, sub, from, to);
        if (op->has_after) pin_follow(h, &op->after.link, input, sub, from, to);
    }
}

/* A subgraph port's name is the instances' pin name: when a port of g is
 * renamed (an edit, an undo or a redo), the links to and from the pin on
 * g's instances, in the root and every subgraph, follow it (pins keep
 * their wires by identity, not by name), and so do the links the undo and
 * redo stacks hold (a deleted wire comes back on the pin's new name). Not
 * recorded: it follows the port both ways. */
static void port_renamed(const KlyGraph *g, const Node *port, const char *from, const char *to) {
    if (!g->sub_id || !from || !to || !strcmp(from, to)) return;
    bool input = port->type == g->type->node_input;
    if (!input && port->type != g->type->node_output) return;
    KlyGraph *root = g->root;
    for (uint32_t k = 0; k <= root->subs.len; k++) {
        KlyGraph *h = k == 0 ? root : root->subs.data[k - 1].graph;
        if (!h) continue;
        kly_vec_foreach(Link, l, &h->links) pin_follow(h, l, input, g->sub_id, from, to);
        txns_follow(h, &h->undo, input, g->sub_id, from, to);
        txns_follow(h, &h->redo, input, g->sub_id, from, to);
        kly_vec_foreach(Op, op, &h->open.ops) {
            if (op->kind != ITEM_LINK) continue;
            if (op->has_before) pin_follow(h, &op->before.link, input, g->sub_id, from, to);
            if (op->has_after) pin_follow(h, &op->after.link, input, g->sub_id, from, to);
        }
    }
}

static const char *port_name(const KlyGraph *g, const Node *n) {
    if (n->type != g->type->node_input && n->type != g->type->node_output) return NULL;
    return n->props ? ((const KlyGraphPort *)n->props)->name : NULL;
}

static void raw_set(const KlyGraph *g, ItemKind kind, KlyGraphId id, const Item *value) {
    size_t es;
    KlyVecRaw *v = kind_vec(g, kind, &es);
    uint32_t i = lower_bound(v, es, id);
    bool exists = i < v->len && *(KlyGraphId *)((char *)v->data + es * i) == id;
    if (kind == ITEM_NODE && exists && value) {
        const Node *was = (const Node *)((char *)v->data + es * i);
        const char *from = port_name(g, was), *to = port_name(g, &value->node);
        if (from && to && strcmp(from, to)) {
            char *f = kly_strdup(from);
            port_renamed(g, &value->node, f, to);
            kly_free(f);
        }
    }
    if (exists) {
        Item old = { .kind = kind };
        memcpy(&old.node, (char *)v->data + es * i, es);
        graph_item_free(g, &old);
        if (!value) {
            memmove((char *)v->data + es * i, (char *)v->data + es * (i + 1), es * (v->len - i - 1));
            v->len--;
        }
    } else if (value) {
        if (v->len == v->cap) kly_vec_grow_raw(v, v->len + 1, es);
        memmove((char *)v->data + es * (i + 1), (char *)v->data + es * i, es * (v->len - i));
        v->len++;
    }
    if (value) {
        Item copy;
        graph_item_copy(g, &copy, value);
        memcpy((char *)v->data + es * i, &copy.node, es);
        if (kind == ITEM_SUBGRAPH && copy.sub.name && copy.sub.graph) { /* the item carries the name */
            kly_free(copy.sub.graph->name);
            copy.sub.graph->name = kly_strdup(copy.sub.name);
        }
    }
    g->root->epoch++;
}

static void op_free(const KlyGraph *g, Op *op) {
    if (op->has_before) graph_item_free(g, &op->before);
    if (op->has_after) graph_item_free(g, &op->after);
}

static void txn_free(const KlyGraph *g, Txn *t) {
    kly_vec_foreach(Op, op, &t->ops) op_free(g, op);
    kly_vec_free(&t->ops);
    kly_free(t->label);
    t->label = NULL;
}

static void txns_clear(const KlyGraph *g, TxnVec *v) {
    kly_vec_foreach(Txn, t, v) txn_free(g, t);
    kly_vec_clear(v);
}

static bool live_copy(const KlyGraph *g, ItemKind kind, KlyGraphId id, Item *out) {
    const void *p = kind_find(g, kind, id);
    if (!p) return false;
    size_t es;
    kind_vec(g, kind, &es);
    Item tmp = { .kind = kind };
    memcpy(&tmp.node, p, es);
    graph_item_copy(g, out, &tmp);
    return true;
}

void graph_set_item(KlyGraph *g, ItemKind kind, KlyGraphId id, const Item *value) {
    if (!g->recording) {
        raw_set(g, kind, id, value);
        return;
    }
    bool own_txn = g->depth == 0;
    if (own_txn) kly_graph_begin(g, "Edit");
    Op *existing = NULL;
    kly_vec_foreach(Op, op, &g->open.ops) if (op->kind == kind && op->id == id) existing = op;
    if (existing) {
        /* Coalesce: keep the original before, replace the after. */
        if (existing->has_after) graph_item_free(g, &existing->after);
        existing->has_after = value != NULL;
        if (value) graph_item_copy(g, &existing->after, value);
    } else {
        Op op = { .kind = kind, .id = id };
        op.has_before = live_copy(g, kind, id, &op.before);
        op.has_after = value != NULL;
        if (value) graph_item_copy(g, &op.after, value);
        kly_vec_push(&g->open.ops, op);
    }
    raw_set(g, kind, id, value);
    if (own_txn) kly_graph_end(g);
}

void kly_graph_begin(KlyGraph *g, const char *label) {
    if (g->depth++ == 0) {
        g->open.label = kly_strdup(label ? label : "Edit");
        memset(&g->open.ops, 0, sizeof g->open.ops);
    }
}

void kly_graph_end(KlyGraph *g) {
    KLY_CHECK(g->depth > 0);
    if (--g->depth) return;
    if (!g->open.ops.len || !g->recording) {
        txn_free(g, &g->open);
        return;
    }
    txns_clear(g, &g->redo);
    kly_vec_push(&g->undo, g->open);
    g->open = (Txn){ 0 };
}

static void txn_apply(KlyGraph *g, const Txn *t, bool forward) {
    for (uint32_t k = 0; k < t->ops.len; ++k) {
        const Op *op = &t->ops.data[forward ? k : t->ops.len - 1 - k];
        bool has = forward ? op->has_after : op->has_before;
        raw_set(g, op->kind, op->id, has ? (forward ? &op->after : &op->before) : NULL);
    }
}

bool kly_graph_undo(KlyGraph *g) {
    if (g->depth || !g->undo.len) return false;
    Txn t = kly_vec_pop(&g->undo);
    txn_apply(g, &t, false);
    kly_vec_push(&g->redo, t);
    return true;
}

bool kly_graph_redo(KlyGraph *g) {
    if (g->depth || !g->redo.len) return false;
    Txn t = kly_vec_pop(&g->redo);
    txn_apply(g, &t, true);
    kly_vec_push(&g->undo, t);
    return true;
}

bool kly_graph_can_undo(const KlyGraph *g) { return g->undo.len > 0; }
bool kly_graph_can_redo(const KlyGraph *g) { return g->redo.len > 0; }
const char *kly_graph_undo_label(const KlyGraph *g) { return g->undo.len ? kly_vec_last(&g->undo).label : NULL; }

uint32_t kly_graph_history_count(const KlyGraph *g) { return g->undo.len + g->redo.len; }
uint32_t kly_graph_history_depth(const KlyGraph *g) { return g->undo.len; }
const char *kly_graph_history_label(const KlyGraph *g, uint32_t i) {
    if (i < g->undo.len) return g->undo.data[i].label;
    i -= g->undo.len;
    return i < g->redo.len ? g->redo.data[g->redo.len - 1 - i].label : NULL; /* redo's top is the next step */
}

void kly_graph_clear_history(KlyGraph *g) {
    txns_clear(g, &g->undo);
    txns_clear(g, &g->redo);
}

/* ---- lifecycle ---- */

KlyGraph *graph_new(const KlyGraphType *type, KlyGraph *root, bool recording) {
    KlyGraph *g = KLY_NEW(KlyGraph);
    g->type = type;
    g->root = root ? root : g;
    g->next_id = 1;
    g->recording = recording;
    ((KlyGraphType *)type)->live_graphs++;
    return g;
}

KlyGraph *kly_graph_create(const KlyGraphType *type) {
    KLY_CHECK(type);
    return graph_new(type, NULL, true);
}

static void graph_free_contents(KlyGraph *g) {
    kly_graph_clear_history(g);
    txn_free(g, &g->open);
    kly_vec_foreach(Node, n, &g->nodes) {
        Item it = { .kind = ITEM_NODE, .node = *n };
        graph_item_free(g, &it);
    }
    kly_vec_foreach(Link, l, &g->links) {
        Item it = { .kind = ITEM_LINK, .link = *l };
        graph_item_free(g, &it);
    }
    kly_vec_foreach(Comment, c, &g->comments) kly_free(c->text);
    kly_vec_foreach(Group, gr, &g->groups) kly_free(gr->title);
    kly_vec_foreach(Subgraph, sb, &g->subs) kly_free(sb->name);
    kly_vec_free(&g->nodes);
    kly_vec_free(&g->links);
    kly_vec_free(&g->comments);
    kly_vec_free(&g->groups);
    kly_vec_free(&g->subs);
    kly_vec_free(&g->undo);
    kly_vec_free(&g->redo);
    kly_free(g->name);
}

void kly_graph_destroy(KlyGraph *g) {
    if (!g) return;
    KLY_CHECK(g->root == g);
    graph_free_contents(g);
    kly_vec_foreach(KlyGraph *, s, &g->all_subgraphs) {
        graph_free_contents(*s);
        ((KlyGraphType *)(*s)->type)->live_graphs--;
        kly_free(*s);
    }
    kly_vec_free(&g->all_subgraphs);
    ((KlyGraphType *)g->type)->live_graphs--;
    kly_free(g);
}

KlyGraphId graph_alloc_id(KlyGraph *g) { return g->root->next_id++; }

void graph_bump_id(KlyGraph *g, KlyGraphId used) {
    if (used >= g->root->next_id) g->root->next_id = used + 1;
}

const KlyGraphType *kly_graph_get_type(const KlyGraph *g) { return g->type; }
const KlyGraph *kly_graph_root(const KlyGraph *g) { return g->root; }
KlyGraphId kly_graph_subgraph_id(const KlyGraph *g) { return g->sub_id; }

/* ---- nodes and pins ---- */

void graph_node_init(const KlyGraph *g, Node *n, KlyGraphId id, uint32_t type, const char *type_name) {
    memset(n, 0, sizeof *n);
    n->id = id;
    n->type = type;
    n->type_name = (char *)type_name; /* borrowed: copied by graph_set_item */
    const NodeType *nt = graph_node_type(g->type, type);
    if (nt && nt->props) n->props = props_new(g, nt->props);
}

/* Releases a node built with graph_node_init (borrowed type name). */
static void node_init_release(const KlyGraph *g, Node *n) {
    const NodeType *nt = graph_node_type(g->type, n->type);
    if (nt && n->props) props_free(g, nt->props, n->props);
    n->props = NULL;
}

const KlyGraphPin *graph_find_pin(const KlyGraphPinList *pins, const char *name) {
    kly_vec_foreach(KlyGraphPin, p, pins) if (strcmp(p->name, name) == 0) return p;
    return NULL;
}

const KlyGraphPinList *graph_node_pins(const KlyGraph *g, const Node *cn) {
    Node *n = (Node *)cn; /* the pin cache is logically const */
    if (n->pins_epoch == g->root->epoch && n->pins_epoch) return &n->pins;
    pins_cache_free(n);
    const NodeType *nt = graph_node_type(g->type, n->type);
    if (nt) {
        KlyGraphPinList tmp = { 0 };
        for (uint32_t i = 0; i < nt->pin_count; ++i) kly_vec_push(&tmp, nt->pins[i]);
        if (nt->dynamic_pins) nt->dynamic_pins(g, n->id, &tmp, nt->user);
        kly_vec_foreach(KlyGraphPin, p, &tmp) {
            KlyGraphPin c = *p;
            c.name = kly_strdup(p->name);
            c.type = kly_strdup(p->type);
            kly_vec_push(&n->pins, c);
        }
        kly_vec_free(&tmp);
    }
    n->pins_epoch = g->root->epoch;
    return &n->pins;
}

const KlyGraphPort *graph_port_props(const KlyGraph *g, const Node *n) {
    if (n->type != g->type->node_input && n->type != g->type->node_output) return NULL;
    return n->props;
}

static KlyGraphNode node_view(const KlyGraph *g, const Node *n) {
    const NodeType *nt = graph_node_type(g->type, n->type);
    return (KlyGraphNode){ .id = n->id, .type = n->type_name, .known = nt != NULL, .pos = n->pos,
                           .group = n->group, .props_type = nt ? nt->props : 0, .props = n->props,
                           .origin = n->origin };
}

uint32_t kly_graph_node_count(const KlyGraph *g) { return g->nodes.len; }
KlyGraphNode kly_graph_node_at(const KlyGraph *g, uint32_t i) { return node_view(g, &g->nodes.data[i]); }
bool kly_graph_node(const KlyGraph *g, KlyGraphId id, KlyGraphNode *out) {
    const Node *n = graph_node_ptr(g, id);
    if (n && out) *out = node_view(g, n);
    return n != NULL;
}

uint32_t kly_graph_node_pins(const KlyGraph *g, KlyGraphId id, const KlyGraphPin **out) {
    const Node *n = graph_node_ptr(g, id);
    if (!n) {
        *out = NULL;
        return 0;
    }
    const KlyGraphPinList *p = graph_node_pins(g, n);
    *out = p->data;
    return p->len;
}

const KlyGraphPin *kly_graph_node_pin(const KlyGraph *g, KlyGraphId id, const char *pin) {
    const Node *n = graph_node_ptr(g, id);
    return n ? graph_find_pin(graph_node_pins(g, n), pin) : NULL;
}

static KlyGraphLink link_view(const Link *l) {
    return (KlyGraphLink){ l->id, l->from, l->from_pin, l->to, l->to_pin };
}
uint32_t kly_graph_link_count(const KlyGraph *g) { return g->links.len; }
KlyGraphLink kly_graph_link_at(const KlyGraph *g, uint32_t i) { return link_view(&g->links.data[i]); }
bool kly_graph_link(const KlyGraph *g, KlyGraphId id, KlyGraphLink *out) {
    const Link *l = graph_link_ptr(g, id);
    if (l && out) *out = link_view(l);
    return l != NULL;
}

KlyGraphId kly_graph_input_source(const KlyGraph *g, KlyGraphId node, const char *pin, const char **out_pin) {
    kly_vec_foreach(Link, l, &g->links) if (l->to == node && strcmp(l->to_pin, pin) == 0) {
        if (out_pin) *out_pin = l->from_pin;
        return l->from;
    }
    if (out_pin) *out_pin = NULL;
    return 0;
}

uint32_t kly_graph_comment_count(const KlyGraph *g) { return g->comments.len; }
KlyGraphComment kly_graph_comment_at(const KlyGraph *g, uint32_t i) {
    const Comment *c = &g->comments.data[i];
    return (KlyGraphComment){ c->id, c->text, c->pos, c->size };
}
static KlyGraphGroup group_view(const Group *gr) {
    return (KlyGraphGroup){ gr->id, gr->title, gr->color, gr->pos, gr->size };
}
uint32_t kly_graph_group_count(const KlyGraph *g) { return g->groups.len; }
KlyGraphGroup kly_graph_group_at(const KlyGraph *g, uint32_t i) { return group_view(&g->groups.data[i]); }
bool kly_graph_group(const KlyGraph *g, KlyGraphId id, KlyGraphGroup *out) {
    const Group *gr = graph_group_ptr(g, id);
    if (gr && out) *out = group_view(gr);
    return gr != NULL;
}
uint32_t kly_graph_subgraph_count(const KlyGraph *g) { return g->subs.len; }
KlyGraph *kly_graph_subgraph_at(KlyGraph *g, uint32_t i) { return g->subs.data[i].graph; }
KlyGraph *kly_graph_subgraph(KlyGraph *g, KlyGraphId id) {
    Subgraph *s = graph_sub_ptr(g->root, id);
    return s ? s->graph : NULL;
}
const char *kly_graph_subgraph_name(const KlyGraph *s) { return s->name ? s->name : ""; }

/* ---- editing ---- */

static void set_node(KlyGraph *g, const Node *n) {
    Item it = { .kind = ITEM_NODE, .node = *n };
    graph_set_item(g, ITEM_NODE, n->id, &it);
}

KlyGraphId kly_graph_add_node(KlyGraph *g, const char *type, KlyVec2 pos) {
    uint32_t t = graph_find_node_type(g->type, type);
    if (t == NODE_TYPE_UNKNOWN) {
        kly_log_warn("graph '%s': unknown node type '%s'", g->type->name, type);
        return 0;
    }
    Node n;
    graph_node_init(g, &n, graph_alloc_id(g), t, type);
    n.pos = pos;
    kly_graph_begin(g, "Add node");
    set_node(g, &n);
    kly_graph_end(g);
    node_init_release(g, &n);
    return n.id;
}

/* Applies fn to a temporary copy of a live node and stores the result. */
static bool edit_node(KlyGraph *g, KlyGraphId id, const char *label, void (*fn)(KlyGraph *, Node *, const void *),
                      const void *arg) {
    if (!graph_node_ptr(g, id)) return false;
    Item tmp;
    live_copy(g, ITEM_NODE, id, &tmp);
    fn(g, &tmp.node, arg);
    kly_graph_begin(g, label);
    graph_set_item(g, ITEM_NODE, id, &tmp);
    kly_graph_end(g);
    graph_item_free(g, &tmp);
    return true;
}

static void do_move(KlyGraph *g, Node *n, const void *arg) { n->pos = *(const KlyVec2 *)arg; }
static void do_props(KlyGraph *g, Node *n, const void *arg) {
    if (!n->props) return;
    kly_value_copy(types_of(g), graph_node_type(g->type, n->type)->props, n->props, arg, 1);
}
static void do_group(KlyGraph *g, Node *n, const void *arg) { n->group = *(const KlyGraphId *)arg; }

bool kly_graph_move_node(KlyGraph *g, KlyGraphId node, KlyVec2 pos) {
    return edit_node(g, node, "Move node", do_move, &pos);
}

bool kly_graph_set_props(KlyGraph *g, KlyGraphId node, const void *value) {
    const Node *n = graph_node_ptr(g, node);
    if (!n || !n->props || !value) return false;
    return edit_node(g, node, "Edit properties", do_props, value);
}

bool kly_graph_set_node_group(KlyGraph *g, KlyGraphId node, KlyGraphId group) {
    if (group && !graph_group_ptr(g, group)) return false;
    return edit_node(g, node, "Group", do_group, &group);
}

bool kly_graph_remove(KlyGraph *g, KlyGraphId id) {
    bool ok = true;
    kly_graph_begin(g, "Delete");
    if (graph_node_ptr(g, id)) {
        for (uint32_t i = g->links.len; i-- > 0;) {
            const Link *l = &g->links.data[i];
            if (l->from == id || l->to == id) graph_set_item(g, ITEM_LINK, l->id, NULL);
        }
        graph_set_item(g, ITEM_NODE, id, NULL);
    } else if (graph_link_ptr(g, id)) {
        graph_set_item(g, ITEM_LINK, id, NULL);
    } else if (kind_find(g, ITEM_COMMENT, id)) {
        graph_set_item(g, ITEM_COMMENT, id, NULL);
    } else if (graph_group_ptr(g, id)) {
        KlyGraphId none = 0;
        for (uint32_t i = 0; i < g->nodes.len; ++i)
            if (g->nodes.data[i].group == id) edit_node(g, g->nodes.data[i].id, "Ungroup", do_group, &none);
        graph_set_item(g, ITEM_GROUP, id, NULL);
    } else if (graph_sub_ptr(g, id)) {
        graph_set_item(g, ITEM_SUBGRAPH, id, NULL);
    } else {
        ok = false;
    }
    kly_graph_end(g);
    return ok;
}

/* True if `target` is reachable from `start` by following links forward. */
static bool reaches(const KlyGraph *g, KlyGraphId start, KlyGraphId target) {
    if (start == target) return true;
    KlyGraphIdList stack = { 0 };
    KlyMap seen = { 0 };
    bool found = false;
    kly_vec_push(&stack, start);
    kly_map_set(&seen, start, 1);
    while (stack.len && !found) {
        KlyGraphId cur = kly_vec_pop(&stack);
        kly_vec_foreach(Link, l, &g->links) {
            if (l->from != cur) continue;
            if (l->to == target) {
                found = true;
                break;
            }
            if (kly_map_set(&seen, l->to, 1)) kly_vec_push(&stack, l->to);
        }
    }
    kly_vec_free(&stack);
    kly_map_free(&seen);
    return found;
}

static KlyGraphConnectResult check_connect(const KlyGraph *g, KlyGraphId from, const char *from_pin, KlyGraphId to,
                                           const char *to_pin, const Conversion **conv) {
    *conv = NULL;
    const Node *a = graph_node_ptr(g, from), *b = graph_node_ptr(g, to);
    if (!a || !b) return KLY_GRAPH_ERR_NO_NODE;
    const KlyGraphPin *pa = graph_find_pin(graph_node_pins(g, a), from_pin);
    const KlyGraphPin *pb = graph_find_pin(graph_node_pins(g, b), to_pin);
    if (!pa || !pb) return KLY_GRAPH_ERR_NO_PIN;
    if (pa->dir != KLY_GRAPH_PIN_OUT || pb->dir != KLY_GRAPH_PIN_IN) return KLY_GRAPH_ERR_DIRECTION;
    kly_vec_foreach(Link, l, &g->links) if (l->from == from && l->to == to && strcmp(l->from_pin, from_pin) == 0 &&
                                            strcmp(l->to_pin, to_pin) == 0) return KLY_GRAPH_ERR_DUPLICATE;
    if (!g->type->desc.allow_cycles && reaches(g, to, from)) return KLY_GRAPH_ERR_CYCLE;
    if (graph_pin_types_compatible(g->type, pa->type, pb->type)) return KLY_GRAPH_CONNECTED;
    *conv = graph_find_conversion(g->type, pa->type, pb->type);
    return *conv ? KLY_GRAPH_CONNECTED_CONVERTED : KLY_GRAPH_ERR_TYPE;
}

KlyGraphConnectResult kly_graph_can_connect(const KlyGraph *g, KlyGraphId from, const char *from_pin, KlyGraphId to,
                                            const char *to_pin) {
    const Conversion *conv;
    return check_connect(g, from, from_pin, to, to_pin, &conv);
}

static KlyGraphId add_link(KlyGraph *g, KlyGraphId from, const char *from_pin, KlyGraphId to, const char *to_pin) {
    const KlyGraphPin *pin = kly_graph_node_pin(g, to, to_pin);
    if (pin && !pin->multi) {
        for (uint32_t i = g->links.len; i-- > 0;) {
            const Link *l = &g->links.data[i];
            if (l->to == to && strcmp(l->to_pin, to_pin) == 0) graph_set_item(g, ITEM_LINK, l->id, NULL);
        }
    }
    Item it = { .kind = ITEM_LINK, .link = { graph_alloc_id(g), from, to, (char *)from_pin, (char *)to_pin } };
    graph_set_item(g, ITEM_LINK, it.link.id, &it);
    return it.link.id;
}

static const char *first_pin(const KlyGraph *g, KlyGraphId node, KlyGraphPinDir dir) {
    const KlyGraphPin *pins;
    uint32_t n = kly_graph_node_pins(g, node, &pins);
    for (uint32_t i = 0; i < n; ++i)
        if (pins[i].dir == dir) return pins[i].name;
    return NULL;
}

KlyGraphConnectResult kly_graph_connect(KlyGraph *g, KlyGraphId from, const char *from_pin, KlyGraphId to,
                                        const char *to_pin, KlyGraphId *out_link) {
    const Conversion *conv;
    KlyGraphConnectResult r = check_connect(g, from, from_pin, to, to_pin, &conv);
    if (r != KLY_GRAPH_CONNECTED && r != KLY_GRAPH_CONNECTED_CONVERTED) return r;
    /* Pin names may point into a pin cache that edits below refresh. */
    char *fp = kly_strdup(from_pin), *tp = kly_strdup(to_pin);
    from_pin = fp;
    to_pin = tp;
    kly_graph_begin(g, "Connect");
    KlyGraphId link;
    if (conv) {
        KlyVec2 pa = graph_node_ptr(g, from)->pos, pb = graph_node_ptr(g, to)->pos;
        KlyGraphId c = kly_graph_add_node(g, graph_node_type(g->type, conv->node_type)->name,
                                          kly_v2((pa.x + pb.x) * 0.5f, (pa.y + pb.y) * 0.5f));
        char *in_name = kly_strdup(first_pin(g, c, KLY_GRAPH_PIN_IN));
        add_link(g, from, from_pin, c, in_name);
        kly_free(in_name);
        char *out_name = kly_strdup(first_pin(g, c, KLY_GRAPH_PIN_OUT));
        link = add_link(g, c, out_name, to, to_pin);
        kly_free(out_name);
    } else {
        link = add_link(g, from, from_pin, to, to_pin);
    }
    kly_graph_end(g);
    kly_free(fp);
    kly_free(tp);
    if (out_link) *out_link = link;
    return r;
}

KlyGraphId kly_graph_add_comment(KlyGraph *g, const char *text, KlyVec2 pos, KlyVec2 size) {
    Item it = { .kind = ITEM_COMMENT, .comment = { graph_alloc_id(g), (char *)(text ? text : ""), pos, size } };
    kly_graph_begin(g, "Add comment");
    graph_set_item(g, ITEM_COMMENT, it.comment.id, &it);
    kly_graph_end(g);
    return it.comment.id;
}

KlyGraphId kly_graph_add_group(KlyGraph *g, const char *title, uint32_t color, KlyVec2 pos, KlyVec2 size,
                               const KlyGraphId *members, uint32_t member_count) {
    Item it = { .kind = ITEM_GROUP, .group = { graph_alloc_id(g), (char *)(title ? title : ""), color, pos, size } };
    kly_graph_begin(g, "Group");
    graph_set_item(g, ITEM_GROUP, it.group.id, &it);
    for (uint32_t i = 0; i < member_count; ++i) kly_graph_set_node_group(g, members[i], it.group.id);
    kly_graph_end(g);
    return it.group.id;
}

bool kly_graph_move_group(KlyGraph *g, KlyGraphId group, KlyVec2 delta) {
    if (!graph_group_ptr(g, group)) return false;
    kly_graph_begin(g, "Move group");
    Item it;
    live_copy(g, ITEM_GROUP, group, &it);
    it.group.pos = kly_v2(it.group.pos.x + delta.x, it.group.pos.y + delta.y);
    graph_set_item(g, ITEM_GROUP, group, &it);
    graph_item_free(g, &it);
    for (uint32_t i = 0; i < g->nodes.len; ++i) {
        const Node *n = &g->nodes.data[i];
        if (n->group != group) continue;
        KlyVec2 p = kly_v2(n->pos.x + delta.x, n->pos.y + delta.y);
        kly_graph_move_node(g, n->id, p);
    }
    kly_graph_end(g);
    return true;
}

KlyGraphId kly_graph_add_subgraph(KlyGraph *g, const char *name) {
    KlyGraph *root = g->root;
    KlyGraph *s = graph_new(root->type, root, root->recording);
    s->sub_id = graph_alloc_id(root);
    s->name = kly_strdup(name ? name : "");
    kly_vec_push(&root->all_subgraphs, s);
    Item it = { .kind = ITEM_SUBGRAPH, .sub = { s->sub_id, s, s->name } };
    kly_graph_begin(root, "Add subgraph");
    graph_set_item(root, ITEM_SUBGRAPH, s->sub_id, &it);
    kly_graph_end(root);
    return s->sub_id;
}

bool kly_graph_rename_subgraph(KlyGraph *g, KlyGraphId subgraph, const char *name) {
    KlyGraph *root = g->root;
    const Subgraph *cur = graph_sub_ptr(root, subgraph);
    if (!cur || !name || !name[0]) return false;
    for (uint32_t i = 0; i < root->subs.len; ++i)
        if (root->subs.data[i].id != subgraph && !strcmp(kly_graph_subgraph_name(root->subs.data[i].graph), name)) return false;
    if (!strcmp(kly_graph_subgraph_name(cur->graph), name)) return true;
    Item it = { .kind = ITEM_SUBGRAPH, .sub = { subgraph, cur->graph, (char *)name } };
    kly_graph_begin(root, "Rename subgraph");
    graph_set_item(root, ITEM_SUBGRAPH, subgraph, &it);
    kly_graph_end(root);
    return true;
}

KlyGraphId kly_graph_add_instance(KlyGraph *g, KlyGraphId subgraph, KlyVec2 pos) {
    if (!graph_sub_ptr(g->root, subgraph)) return 0;
    Node n;
    graph_node_init(g, &n, graph_alloc_id(g), g->type->node_subgraph, KLY_GRAPH_NODE_SUBGRAPH);
    n.pos = pos;
    ((KlyGraphSubgraphRef *)n.props)->subgraph = subgraph;
    kly_graph_begin(g, "Add subgraph instance");
    set_node(g, &n);
    kly_graph_end(g);
    node_init_release(g, &n);
    return n.id;
}

/* ---- collapse to subgraph ---- */

typedef struct CollapsePort {
    KlyGraphId src;     /* source node (outside for inputs, inside for outputs) */
    char *src_pin;
    char *name, *type;
    KlyGraphId node;    /* the port node in the subgraph */
} CollapsePort;
typedef KlyVec(CollapsePort) CollapsePortVec;

typedef struct CrossLink {
    KlyGraphId from, to;
    char *from_pin, *to_pin;
} CrossLink;
typedef KlyVec(CrossLink) CrossLinkVec;

static CollapsePort *port_of(CollapsePortVec *v, KlyGraphId src, const char *pin) {
    kly_vec_foreach(CollapsePort, p, v) if (p->src == src && !strcmp(p->src_pin, pin)) return p;
    return NULL;
}

static bool port_name_taken(const CollapsePortVec *v, const char *name) {
    kly_vec_foreach(const CollapsePort, p, v) if (p->name && !strcmp(p->name, name)) return true;
    return false;
}

static char *unique_port_name(const CollapsePortVec *v, const char *want) {
    char buf[96];
    snprintf(buf, sizeof buf, "%s", want && want[0] ? want : "value");
    for (uint32_t k = 2; port_name_taken(v, buf) && k < 1000; k++) snprintf(buf, sizeof buf, "%s_%u", want, k);
    return kly_strdup(buf);
}

static char *pin_type_of(const KlyGraph *g, KlyGraphId node, const char *pin, KlyGraphPinTypeFn resolve, void *user,
                         const char *fallback) {
    const char *t = resolve ? resolve(user, g, node, pin) : NULL;
    if (!t || !t[0]) {
        const KlyGraphPin *p = kly_graph_node_pin(g, node, pin);
        t = p ? p->type : NULL;
    }
    if ((!t || !t[0] || !strcmp(t, KLY_GRAPH_PIN_ANY)) && fallback) t = fallback;
    return kly_strdup(t ? t : KLY_GRAPH_PIN_ANY);
}

static void link_raw(KlyGraph *g, KlyGraphId from, const char *from_pin, KlyGraphId to, const char *to_pin) {
    KlyGraphConnectResult r = kly_graph_connect(g, from, from_pin, to, to_pin, NULL);
    if (r == KLY_GRAPH_CONNECTED || r == KLY_GRAPH_CONNECTED_CONVERTED) return;
    /* keep the structure even where the framework can't type-check it */
    Item it = { .kind = ITEM_LINK, .link = { graph_alloc_id(g), from, to, (char *)from_pin, (char *)to_pin } };
    graph_set_item(g, ITEM_LINK, it.link.id, &it);
}

KlyGraphId kly_graph_collapse(KlyGraph *g, const KlyGraphId *nodes, uint32_t count, const char *name,
                              KlyGraphPinTypeFn resolve, void *user, KlyGraphId *out_instance) {
    if (out_instance) *out_instance = 0;
    KlyMap sel = { 0 };
    KlyVec2 mn = kly_v2(1e30f, 1e30f), mx = kly_v2(-1e30f, -1e30f);
    for (uint32_t i = 0; i < count; ++i) {
        const Node *n = graph_node_ptr(g, nodes[i]);
        if (!n || n->type == g->type->node_input || n->type == g->type->node_output) continue;
        kly_map_set(&sel, n->id, 1);
        mn = kly_v2(KLY_MIN(mn.x, n->pos.x), KLY_MIN(mn.y, n->pos.y));
        mx = kly_v2(KLY_MAX(mx.x, n->pos.x), KLY_MAX(mx.y, n->pos.y));
    }
    if (!sel.count) {
        kly_map_free(&sel);
        return 0;
    }
    /* the crossing links and their ports, before anything changes */
    CollapsePortVec ins = { 0 }, outs = { 0 };
    CrossLinkVec in_links = { 0 }, out_links = { 0 };
    kly_vec_foreach(Link, l, &g->links) {
        bool a = kly_map_has(&sel, l->from), b = kly_map_has(&sel, l->to);
        if (a == b) continue;
        CrossLink c = { l->from, l->to, kly_strdup(l->from_pin), kly_strdup(l->to_pin) };
        if (b) { /* entering */
            kly_vec_push(&in_links, c);
            if (!port_of(&ins, l->from, l->from_pin)) {
                const KlyGraphPin *inner = kly_graph_node_pin(g, l->to, l->to_pin);
                const char *want = strcmp(l->from_pin, "out") && strcmp(l->from_pin, "value") ? l->from_pin : l->to_pin;
                CollapsePort p = { l->from, kly_strdup(l->from_pin), unique_port_name(&ins, want),
                                   pin_type_of(g, l->from, l->from_pin, resolve, user, inner ? inner->type : NULL), 0 };
                kly_vec_push(&ins, p);
            }
        } else { /* leaving */
            kly_vec_push(&out_links, c);
            if (!port_of(&outs, l->from, l->from_pin)) {
                const KlyGraphPin *outer = kly_graph_node_pin(g, l->to, l->to_pin);
                const char *want = strcmp(l->from_pin, "out") ? l->from_pin : "value";
                CollapsePort p = { l->from, kly_strdup(l->from_pin), unique_port_name(&outs, want),
                                   pin_type_of(g, l->from, l->from_pin, resolve, user, outer ? outer->type : NULL), 0 };
                kly_vec_push(&outs, p);
            }
        }
    }
    KlyGraph *root = g->root;
    kly_graph_begin(g, "Collapse to subgraph");
    if (root != g) kly_graph_begin(root, "Collapse to subgraph");
    KlyGraphId sid = kly_graph_add_subgraph(root, name && name[0] ? name : "subgraph");
    if (root != g) kly_graph_end(root);
    KlyGraph *sub = kly_graph_subgraph(root, sid);
    /* the nodes, moved (new ids: ids are unique across the file) */
    KlyMap remap = { 0 };
    KlyVec2 shift = kly_v2(220.0f - mn.x, -mn.y);
    for (uint32_t i = 0; i < g->nodes.len; ++i) {
        const Node *n = &g->nodes.data[i];
        if (!kly_map_has(&sel, n->id)) continue;
        Item tmp;
        live_copy(g, ITEM_NODE, n->id, &tmp);
        KlyGraphId nid = graph_alloc_id(g);
        kly_map_set(&remap, n->id, nid);
        tmp.node.id = nid;
        tmp.node.group = 0;
        tmp.node.pos = kly_v2(tmp.node.pos.x + shift.x, tmp.node.pos.y + shift.y);
        graph_set_item(sub, ITEM_NODE, nid, &tmp);
        graph_item_free(g, &tmp);
    }
    for (uint32_t i = 0; i < g->links.len; ++i) {
        const Link *l = &g->links.data[i];
        if (!kly_map_has(&sel, l->from) || !kly_map_has(&sel, l->to)) continue;
        Item it = { .kind = ITEM_LINK, .link = { graph_alloc_id(g), (KlyGraphId)kly_map_get_or(&remap, l->from, 0),
                                                 (KlyGraphId)kly_map_get_or(&remap, l->to, 0), l->from_pin, l->to_pin } };
        graph_set_item(sub, ITEM_LINK, it.link.id, &it);
    }
    /* the ports, wired inside */
    for (uint32_t pass = 0; pass < 2; ++pass) {
        CollapsePortVec *v = pass ? &outs : &ins;
        for (uint32_t i = 0; i < v->len; ++i) {
            CollapsePort *p = &v->data[i];
            Node n;
            graph_node_init(sub, &n, graph_alloc_id(g), pass ? sub->type->node_output : sub->type->node_input,
                            pass ? KLY_GRAPH_NODE_OUTPUT : KLY_GRAPH_NODE_INPUT);
            KlyGraphPort *pp = n.props;
            pp->name = kly_strdup(p->name);
            pp->type = kly_strdup(p->type);
            n.pos = pass ? kly_v2(mx.x + shift.x + 260.0f, 110.0f * (float)i) : kly_v2(0, 110.0f * (float)i);
            set_node(sub, &n);
            node_init_release(sub, &n);
            p->node = n.id;
        }
    }
    kly_vec_foreach(CrossLink, c, &in_links) {
        CollapsePort *p = port_of(&ins, c->from, c->from_pin);
        link_raw(sub, p->node, "value", (KlyGraphId)kly_map_get_or(&remap, c->to, 0), c->to_pin);
    }
    kly_vec_foreach(CollapsePort, p, &outs)
        link_raw(sub, (KlyGraphId)kly_map_get_or(&remap, p->src, 0), p->src_pin, p->node, "value");
    kly_graph_clear_history(sub); /* its content comes and goes with the subgraph item */
    /* the instance where the nodes were, wired to the same outside pins */
    for (uint32_t i = 0; i < count; ++i)
        if (kly_map_has(&sel, nodes[i])) kly_graph_remove(g, nodes[i]);
    KlyGraphId inst = kly_graph_add_instance(g, sid, kly_v2((mn.x + mx.x) * 0.5f, (mn.y + mx.y) * 0.5f));
    kly_vec_foreach(CollapsePort, p, &ins) link_raw(g, p->src, p->src_pin, inst, p->name);
    kly_vec_foreach(CrossLink, c, &out_links) {
        CollapsePort *p = port_of(&outs, c->from, c->from_pin);
        link_raw(g, inst, p->name, c->to, c->to_pin);
    }
    kly_graph_end(g);
    if (out_instance) *out_instance = inst;
    for (uint32_t pass = 0; pass < 2; ++pass) {
        CollapsePortVec *v = pass ? &outs : &ins;
        kly_vec_foreach(CollapsePort, p, v) {
            kly_free(p->src_pin);
            kly_free(p->name);
            kly_free(p->type);
        }
        kly_vec_free(v);
        CrossLinkVec *cl = pass ? &out_links : &in_links;
        kly_vec_foreach(CrossLink, c, cl) {
            kly_free(c->from_pin);
            kly_free(c->to_pin);
        }
        kly_vec_free(cl);
    }
    kly_map_free(&remap);
    kly_map_free(&sel);
    return sid;
}
