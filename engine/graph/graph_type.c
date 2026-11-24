/* Klytotech node graphs — graph type registry: node sets, pin types,
 * conversions and rules. */
#include "graph_internal.h"

#include <stdarg.h>
#include <stdio.h>

static const KlyFieldDesc port_fields[] = {
    { .name = "name", .type = KLY_TYPE_STRING, .offset = offsetof(KlyGraphPort, name) },
    { .name = "type", .type = KLY_TYPE_STRING, .offset = offsetof(KlyGraphPort, type) },
};
static const KlyTypeDesc port_desc = {
    .name = "KlyGraphPort", .kind = KLY_KIND_STRUCT, .size = sizeof(KlyGraphPort),
    .align = _Alignof(KlyGraphPort), .fields = port_fields, .field_count = KLY_ARRAY_COUNT(port_fields),
};
static const KlyFieldDesc subref_fields[] = {
    { .name = "subgraph", .type = KLY_TYPE_U32, .offset = offsetof(KlyGraphSubgraphRef, subgraph) },
};
static const KlyTypeDesc subref_desc = {
    .name = "KlyGraphSubgraphRef", .kind = KLY_KIND_STRUCT, .size = sizeof(KlyGraphSubgraphRef),
    .align = _Alignof(KlyGraphSubgraphRef), .fields = subref_fields, .field_count = KLY_ARRAY_COUNT(subref_fields),
};

KlyGraphRegistry *kly_graph_registry_create(KlyTypeRegistry *types) {
    KLY_CHECK(types);
    KlyGraphRegistry *reg = KLY_NEW(KlyGraphRegistry);
    reg->types = types;
    reg->port_type = kly_types_register(types, &port_desc);
    reg->subgraph_ref_type = kly_types_register(types, &subref_desc);
    KLY_CHECK(reg->port_type && reg->subgraph_ref_type);
    return reg;
}

static void type_free(KlyGraphType *t) {
    kly_vec_foreach(NodeType, n, &t->nodes) {
        for (uint32_t i = 0; i < n->pin_count; ++i) {
            kly_free((void *)n->pins[i].name);
            kly_free((void *)n->pins[i].type);
        }
        kly_free(n->pins);
        kly_free(n->name);
        kly_free(n->title);
        kly_free(n->category);
    }
    kly_vec_free(&t->nodes);
    kly_vec_foreach(PinType, p, &t->pin_types) kly_free(p->name);
    kly_vec_free(&t->pin_types);
    kly_vec_foreach(Conversion, c, &t->conversions) {
        kly_free(c->from);
        kly_free(c->to);
    }
    kly_vec_free(&t->conversions);
    kly_vec_free(&t->rules);
    kly_free(t->name);
    kly_free(t);
}

void kly_graph_registry_destroy(KlyGraphRegistry *reg) {
    if (!reg) return;
    for (uint32_t i = 0; i < reg->graph_types.len; ++i) {
        KlyGraphType *t = reg->graph_types.data[i];
        if (t->live_graphs) kly_log_warn("graph type '%s' destroyed with %u live graph(s)", t->name, t->live_graphs);
        type_free(t);
    }
    kly_vec_free(&reg->graph_types);
    kly_free(reg);
}

KlyTypeRegistry *kly_graph_registry_types(const KlyGraphRegistry *reg) { return reg->types; }

/* ---- built-in node types ---- */

static void port_pins(const KlyGraph *g, KlyGraphId node, KlyGraphPinList *out, void *user) {
    bool is_input = user != NULL;
    KlyGraphNode n;
    if (!kly_graph_node(g, node, &n)) return;
    const KlyGraphPort *port = n.props;
    const char *type = port && port->type && port->type[0] ? port->type : KLY_GRAPH_PIN_ANY;
    /* Inside the subgraph, an input port produces a value and an output
     * port consumes one. */
    kly_vec_push(out, (KlyGraphPin){ .name = "value", .type = type,
                                     .dir = is_input ? KLY_GRAPH_PIN_OUT : KLY_GRAPH_PIN_IN,
                                     .field = UINT32_MAX });
}

static void subgraph_pins(const KlyGraph *g, KlyGraphId node, KlyGraphPinList *out, void *user) {
    KLY_UNUSED(user);
    KlyGraphNode n;
    if (!kly_graph_node(g, node, &n) || !n.props) return;
    const KlyGraphSubgraphRef *ref = n.props;
    const Subgraph *s = graph_sub_ptr(g->root, ref->subgraph);
    if (!s) return;
    const KlyGraph *sg = s->graph;
    const KlyGraphType *t = sg->type;
    for (int pass = 0; pass < 2; ++pass) {
        uint32_t want = pass == 0 ? t->node_input : t->node_output;
        kly_vec_foreach(Node, sn, &sg->nodes) {
            if (sn->type != want) continue;
            const KlyGraphPort *port = sn->props;
            if (!port->name || !port->name[0]) continue;
            kly_vec_push(out, (KlyGraphPin){
                                  .name = port->name,
                                  .type = port->type && port->type[0] ? port->type : KLY_GRAPH_PIN_ANY,
                                  .dir = pass == 0 ? KLY_GRAPH_PIN_IN : KLY_GRAPH_PIN_OUT,
                                  .field = UINT32_MAX });
        }
    }
}

static uint32_t add_node_unchecked(KlyGraphType *t, const KlyGraphNodeTypeDesc *d, const KlyGraphPin *pins,
                                   uint32_t pin_count) {
    NodeType *n = kly_vec_push_zero(&t->nodes);
    n->name = kly_strdup(d->name);
    n->title = kly_strdup(d->title ? d->title : d->name);
    n->category = kly_strdup(d->category ? d->category : "");
    n->props = d->props;
    n->dynamic_pins = d->dynamic_pins;
    n->user = d->user;
    n->hidden = d->hidden;
    n->pin_count = pin_count;
    n->pins = KLY_NEW_ARRAY(KlyGraphPin, pin_count ? pin_count : 1);
    for (uint32_t i = 0; i < pin_count; ++i) {
        n->pins[i] = pins[i];
        n->pins[i].name = kly_strdup(pins[i].name);
        n->pins[i].type = kly_strdup(pins[i].type);
    }
    return t->nodes.len - 1;
}

KlyGraphType *kly_graph_type_register(KlyGraphRegistry *reg, const KlyGraphTypeDesc *desc) {
    KLY_CHECK(desc && desc->name);
    if (kly_graph_type_find(reg, desc->name)) {
        kly_log_error("graph type '%s' is already registered", desc->name);
        return NULL;
    }
    KlyGraphType *t = KLY_NEW(KlyGraphType);
    t->reg = reg;
    t->desc = *desc;
    t->name = kly_strdup(desc->name);
    t->desc.name = t->name;
    t->node_input = add_node_unchecked(
        t, &(KlyGraphNodeTypeDesc){ .name = KLY_GRAPH_NODE_INPUT, .title = "Input", .category = "Subgraph",
                                    .props = reg->port_type, .dynamic_pins = port_pins, .user = (void *)1 },
        NULL, 0);
    t->node_output = add_node_unchecked(
        t, &(KlyGraphNodeTypeDesc){ .name = KLY_GRAPH_NODE_OUTPUT, .title = "Output", .category = "Subgraph",
                                    .props = reg->port_type, .dynamic_pins = port_pins },
        NULL, 0);
    t->node_subgraph = add_node_unchecked(
        t, &(KlyGraphNodeTypeDesc){ .name = KLY_GRAPH_NODE_SUBGRAPH, .title = "Subgraph", .category = "Subgraph",
                                    .props = reg->subgraph_ref_type, .dynamic_pins = subgraph_pins },
        NULL, 0);
    kly_vec_push(&reg->graph_types, t);
    return t;
}

const KlyGraphType *kly_graph_type_find(const KlyGraphRegistry *reg, const char *name) {
    for (uint32_t i = 0; i < reg->graph_types.len; ++i)
        if (strcmp(reg->graph_types.data[i]->name, name) == 0) return reg->graph_types.data[i];
    return NULL;
}

uint32_t kly_graph_registry_remove_module(KlyGraphRegistry *reg, uint32_t module) {
    uint32_t removed = 0;
    for (uint32_t i = 0; i < reg->graph_types.len;) {
        KlyGraphType *t = reg->graph_types.data[i];
        if (t->desc.module != module) {
            ++i;
            continue;
        }
        if (t->live_graphs) {
            kly_log_warn("graph type '%s' kept: %u graph(s) still open", t->name, t->live_graphs);
            ++i;
            continue;
        }
        type_free(t);
        kly_vec_remove_at(&reg->graph_types, i);
        removed++;
    }
    return removed;
}

const char *kly_graph_type_name(const KlyGraphType *t) { return t->name; }

static const PinType *find_pin_type(const KlyGraphType *t, const char *name) {
    kly_vec_foreach(PinType, p, &t->pin_types) if (strcmp(p->name, name) == 0) return p;
    return NULL;
}

bool kly_graph_type_add_pin_type(KlyGraphType *t, const char *name, uint32_t rgba) {
    if (!name || find_pin_type(t, name) || strcmp(name, KLY_GRAPH_PIN_ANY) == 0) return false;
    kly_vec_push(&t->pin_types, (PinType){ kly_strdup(name), rgba });
    return true;
}

uint32_t kly_graph_type_pin_color(const KlyGraphType *t, const char *name) {
    const PinType *p = name ? find_pin_type(t, name) : NULL;
    return p ? p->color : 0x808080ffu;
}

static bool pin_type_known(const KlyGraphType *t, const char *name) {
    return strcmp(name, KLY_GRAPH_PIN_ANY) == 0 || find_pin_type(t, name) != NULL;
}

bool kly_graph_type_add_node(KlyGraphType *t, const KlyGraphNodeTypeDesc *d) {
    KLY_CHECK(d && d->name);
    if (graph_find_node_type(t, d->name) != NODE_TYPE_UNKNOWN) {
        kly_log_error("graph type '%s': node type '%s' already exists", t->name, d->name);
        return false;
    }
    KlyGraphPinList pins = { 0 };
    bool ok = true;
    if (d->props) {
        const KlyTypeDesc *td = kly_types_get(t->reg->types, d->props);
        if (!td || td->kind != KLY_KIND_STRUCT) {
            kly_log_error("graph type '%s': node '%s' props is not a registered struct", t->name, d->name);
            ok = false;
        }
        for (uint32_t i = 0; ok && i < td->field_count; ++i) {
            const KlyFieldDesc *f = &td->fields[i];
            KlyGraphPinDir dir;
            const char *pin;
            if (strncmp(f->name, "in_", 3) == 0) dir = KLY_GRAPH_PIN_IN, pin = f->name + 3;
            else if (strncmp(f->name, "out_", 4) == 0) dir = KLY_GRAPH_PIN_OUT, pin = f->name + 4;
            else continue;
            kly_vec_push(&pins, (KlyGraphPin){ .name = pin, .type = f->type_desc->name, .dir = dir, .field = i });
        }
    }
    for (uint32_t i = 0; i < d->pin_count; ++i) {
        KlyGraphPin p = d->pins[i];
        p.field = UINT32_MAX;
        kly_vec_push(&pins, p);
    }
    for (uint32_t i = 0; ok && i < pins.len; ++i) {
        if (!pin_type_known(t, pins.data[i].type)) {
            kly_log_error("graph type '%s': node '%s' pin '%s' has unregistered pin type '%s'", t->name, d->name,
                          pins.data[i].name, pins.data[i].type);
            ok = false;
        }
        for (uint32_t k = 0; ok && k < i; ++k)
            if (strcmp(pins.data[k].name, pins.data[i].name) == 0 && pins.data[k].dir == pins.data[i].dir) {
                kly_log_error("graph type '%s': node '%s' has duplicate pin '%s'", t->name, d->name,
                              pins.data[i].name);
                ok = false;
            }
    }
    if (ok) add_node_unchecked(t, d, pins.data, pins.len);
    kly_vec_free(&pins);
    return ok;
}

bool kly_graph_type_add_conversion(KlyGraphType *t, const char *from, const char *to, const char *node_type) {
    uint32_t nt = graph_find_node_type(t, node_type);
    if (nt == NODE_TYPE_UNKNOWN || graph_find_conversion(t, from, to)) return false;
    const NodeType *n = &t->nodes.data[nt];
    uint32_t ins = 0, outs = 0;
    for (uint32_t i = 0; i < n->pin_count; ++i) {
        if (n->pins[i].dir == KLY_GRAPH_PIN_IN && ins++ == 0 && !graph_pin_types_compatible(t, from, n->pins[i].type))
            return false;
        if (n->pins[i].dir == KLY_GRAPH_PIN_OUT && outs++ == 0 && !graph_pin_types_compatible(t, n->pins[i].type, to))
            return false;
    }
    if (ins != 1 || outs != 1) {
        kly_log_error("conversion node '%s' needs exactly one input and one output", node_type);
        return false;
    }
    kly_vec_push(&t->conversions, (Conversion){ kly_strdup(from), kly_strdup(to), nt });
    return true;
}

void kly_graph_type_add_rule(KlyGraphType *t, KlyGraphRuleFn fn, void *user) {
    kly_vec_push(&t->rules, (Rule){ fn, user });
}

uint32_t kly_graph_type_node_count(const KlyGraphType *t) { return t->nodes.len; }

bool kly_graph_type_node_info(const KlyGraphType *t, uint32_t index, KlyGraphNodeInfo *out) {
    if (index >= t->nodes.len) return false;
    const NodeType *n = &t->nodes.data[index];
    *out = (KlyGraphNodeInfo){ n->name, n->title, n->category, n->props, n->hidden, n->pins, n->pin_count };
    return true;
}

/* ---- internal ---- */

const NodeType *graph_node_type(const KlyGraphType *t, uint32_t index) {
    return index < t->nodes.len ? &t->nodes.data[index] : NULL;
}

uint32_t graph_find_node_type(const KlyGraphType *t, const char *name) {
    for (uint32_t i = 0; i < t->nodes.len; ++i)
        if (strcmp(t->nodes.data[i].name, name) == 0) return i;
    return NODE_TYPE_UNKNOWN;
}

bool graph_pin_types_compatible(const KlyGraphType *t, const char *from, const char *to) {
    if (strcmp(from, to) == 0 || strcmp(from, KLY_GRAPH_PIN_ANY) == 0 || strcmp(to, KLY_GRAPH_PIN_ANY) == 0)
        return true;
    return t->desc.can_connect && t->desc.can_connect(t, from, to, t->desc.user);
}

const Conversion *graph_find_conversion(const KlyGraphType *t, const char *from, const char *to) {
    kly_vec_foreach(Conversion, c, &t->conversions) if (strcmp(c->from, from) == 0 && strcmp(c->to, to) == 0) return c;
    return NULL;
}

/* ---- diagnostics ---- */

void kly_graph_report(KlyGraphDiagList *out, const KlyGraph *g, KlyGraphId node, KlyGraphSeverity sev,
                      const char *fmt, ...) {
    if (!out) return;
    KlyGraphDiag *d = kly_vec_push_zero(out);
    d->subgraph = g ? g->sub_id : 0;
    d->node = node;
    d->severity = sev;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(d->msg, sizeof d->msg, fmt, ap);
    va_end(ap);
}

uint32_t kly_graph_diag_count(const KlyGraphDiagList *l, KlyGraphId subgraph, KlyGraphId node,
                              KlyGraphSeverity min) {
    uint32_t n = 0;
    kly_vec_foreach(KlyGraphDiag, d, l) n += d->subgraph == subgraph && d->node == node && d->severity >= min;
    return n;
}
