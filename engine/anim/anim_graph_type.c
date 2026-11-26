/* The `animation` graph type: node set, pins and the compiler that turns a
 * .kgraph into KlyAnimGraph runtime data (see anim_graph.h). */
#include "anim_internal.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "kly/fs.h"

KLY_COMPONENT_IMPL(KlyAnimNodeParameter, KLY_ANIM_NODE_PARAMETER_FIELDS)
KLY_COMPONENT_IMPL(KlyAnimNodeMachine, KLY_ANIM_NODE_MACHINE_FIELDS)
KLY_COMPONENT_IMPL(KlyAnimNodeBlend1D, KLY_ANIM_NODE_BLEND1D_FIELDS)
KLY_COMPONENT_IMPL(KlyAnimNodeBlend2D, KLY_ANIM_NODE_BLEND2D_FIELDS)
KLY_COMPONENT_IMPL(KlyAnimNodeDirect, KLY_ANIM_NODE_DIRECT_FIELDS)
KLY_COMPONENT_IMPL(KlyAnimNodeSyncMotion, KLY_ANIM_NODE_SYNC_MOTION_FIELDS)

/* Node props with defaults other than zero. */
#define DESC_WITH_CTOR(T, FIELDS, CTOR)                                                                      \
    KlyTypeId T##__kly_type;                                                                                 \
    const KlyTypeDesc *T##__kly_desc(void) {                                                                 \
        typedef T KLY_CUR_TYPE_;                                                                             \
        static const KlyFieldDesc fields[] = { FIELDS(KLY_DESC_FIELD_) };                                   \
        static const KlyTypeDesc desc = { .name = #T, .kind = KLY_KIND_STRUCT, .size = sizeof(T),             \
                                          .align = _Alignof(T), .fields = fields,                            \
                                          .field_count = KLY_ARRAY_COUNT(fields), .hooks = { .ctor = CTOR } }; \
        return &desc;                                                                                        \
    }

static void layer_ctor(void *p, uint32_t n, const KlyTypeDesc *t) {
    KLY_UNUSED(t);
    KlyAnimNodeLayer *v = p;
    for (uint32_t i = 0; i < n; i++) memset(&v[i], 0, sizeof v[i]), v[i].weight = 1.0f;
}
static void state_ctor(void *p, uint32_t n, const KlyTypeDesc *t) {
    KLY_UNUSED(t);
    KlyAnimNodeState *v = p;
    for (uint32_t i = 0; i < n; i++) memset(&v[i], 0, sizeof v[i]), v[i].speed = 1.0f;
}
static void clip_ctor(void *p, uint32_t n, const KlyTypeDesc *t) {
    KLY_UNUSED(t);
    KlyAnimNodeClip *v = p;
    for (uint32_t i = 0; i < n; i++) memset(&v[i], 0, sizeof v[i]), v[i].loop = true, v[i].speed = 1.0f;
}
static void transition_ctor(void *p, uint32_t n, const KlyTypeDesc *t) {
    KLY_UNUSED(t);
    KlyAnimNodeTransition *v = p;
    for (uint32_t i = 0; i < n; i++) memset(&v[i], 0, sizeof v[i]), v[i].duration = 0.25f, v[i].exit_time = 0.75f;
}
DESC_WITH_CTOR(KlyAnimNodeLayer, KLY_ANIM_NODE_LAYER_FIELDS, layer_ctor)
DESC_WITH_CTOR(KlyAnimNodeState, KLY_ANIM_NODE_STATE_FIELDS, state_ctor)
DESC_WITH_CTOR(KlyAnimNodeClip, KLY_ANIM_NODE_CLIP_FIELDS, clip_ctor)
DESC_WITH_CTOR(KlyAnimNodeTransition, KLY_ANIM_NODE_TRANSITION_FIELDS, transition_ctor)

#define PIN_MOTION "motion"
#define PIN_FLOW "flow"
#define PIN_MACHINE "machine"
#define MAX_CHILD_PINS 32u

static const char *const child_pin_names[MAX_CHILD_PINS] = {
    "child0", "child1", "child2", "child3", "child4", "child5", "child6", "child7", "child8", "child9", "child10",
    "child11", "child12", "child13", "child14", "child15", "child16", "child17", "child18", "child19", "child20",
    "child21", "child22", "child23", "child24", "child25", "child26", "child27", "child28", "child29", "child30",
    "child31",
};

static uint32_t count_list(const char *s) {
    uint32_t n = 0;
    bool in = false;
    for (; s && *s; s++) {
        bool sep = *s == ',' || *s == ' ';
        if (!sep && !in) n++;
        in = !sep;
    }
    return n;
}

/* blend nodes: one input pin per child (thresholds / positions / params) */
static void blend_pins(const KlyGraph *g, KlyGraphId node, KlyGraphPinList *out, void *user) {
    KlyGraphNode n;
    if (!kly_graph_node(g, node, &n) || !n.props) return;
    uint32_t count = 0;
    switch ((uintptr_t)user) {
    case 1: count = ((const KlyAnimNodeBlend1D *)n.props)->thresholds.len; break;
    case 2: count = ((const KlyAnimNodeBlend2D *)n.props)->positions.len / 2; break;
    default: count = count_list(((const KlyAnimNodeDirect *)n.props)->params); break;
    }
    if (count > MAX_CHILD_PINS) count = MAX_CHILD_PINS;
    for (uint32_t i = 0; i < count; i++)
        kly_vec_push(out, (KlyGraphPin){ .name = child_pin_names[i], .type = PIN_MOTION, .dir = KLY_GRAPH_PIN_IN,
                                         .field = UINT32_MAX });
}

static bool compile_cb(KlyGraphCompileCtx *ctx);

KlyGraphType *kly_anim_graph_type_register(KlyGraphRegistry *reg) {
    KlyTypeRegistry *types = kly_graph_registry_types(reg);
#define REG(T) (T##__kly_type = kly_types_find(types, #T) ? kly_types_find(types, #T) : kly_types_register(types, T##__kly_desc()))
    KlyTypeId tp = REG(KlyAnimNodeParameter), tl = REG(KlyAnimNodeLayer), tm = REG(KlyAnimNodeMachine);
    KlyTypeId ts = REG(KlyAnimNodeState), tt = REG(KlyAnimNodeTransition), tc = REG(KlyAnimNodeClip);
    KlyTypeId t1 = REG(KlyAnimNodeBlend1D), t2 = REG(KlyAnimNodeBlend2D), td = REG(KlyAnimNodeDirect);
    KlyTypeId tsm = REG(KlyAnimNodeSyncMotion);
#undef REG
    KlyGraphType *t = kly_graph_type_register(reg, &(KlyGraphTypeDesc){ .name = KLY_ANIM_GRAPH_TYPE, .version = 1,
                                                                        .allow_cycles = true, .compile = compile_cb });
    if (!t) return NULL;
    kly_graph_type_add_pin_type(t, PIN_MOTION, 0x66cc99ffu);
    kly_graph_type_add_pin_type(t, PIN_FLOW, 0xe0e0e0ffu);
    kly_graph_type_add_pin_type(t, PIN_MACHINE, 0x9966ccffu);
    static const KlyGraphPin layer_pins[] = { { .name = "states", .type = PIN_MACHINE, .dir = KLY_GRAPH_PIN_OUT } };
    static const KlyGraphPin machine_pins[] = {
        { .name = "parent", .type = PIN_MACHINE, .dir = KLY_GRAPH_PIN_IN, .required = true },
        { .name = "states", .type = PIN_MACHINE, .dir = KLY_GRAPH_PIN_OUT },
        { .name = "enter", .type = PIN_FLOW, .dir = KLY_GRAPH_PIN_IN, .multi = true },
        { .name = "exit", .type = PIN_FLOW, .dir = KLY_GRAPH_PIN_OUT },
    };
    static const KlyGraphPin state_pins[] = {
        { .name = "parent", .type = PIN_MACHINE, .dir = KLY_GRAPH_PIN_IN, .required = true },
        { .name = "motion", .type = PIN_MOTION, .dir = KLY_GRAPH_PIN_IN },
        { .name = "enter", .type = PIN_FLOW, .dir = KLY_GRAPH_PIN_IN, .multi = true },
        { .name = "exit", .type = PIN_FLOW, .dir = KLY_GRAPH_PIN_OUT },
    };
    static const KlyGraphPin any_pins[] = {
        { .name = "parent", .type = PIN_MACHINE, .dir = KLY_GRAPH_PIN_IN, .required = true },
        { .name = "exit", .type = PIN_FLOW, .dir = KLY_GRAPH_PIN_OUT },
    };
    static const KlyGraphPin exit_pins[] = { { .name = "enter", .type = PIN_FLOW, .dir = KLY_GRAPH_PIN_IN, .multi = true } };
    static const KlyGraphPin trans_pins[] = {
        { .name = "from", .type = PIN_FLOW, .dir = KLY_GRAPH_PIN_IN, .required = true },
        { .name = "to", .type = PIN_FLOW, .dir = KLY_GRAPH_PIN_OUT },
    };
    static const KlyGraphPin motion_out[] = { { .name = "motion", .type = PIN_MOTION, .dir = KLY_GRAPH_PIN_OUT } };
    static const KlyGraphPin sync_pins[] = {
        { .name = "layer", .type = PIN_MACHINE, .dir = KLY_GRAPH_PIN_IN, .required = true },
        { .name = "motion", .type = PIN_MOTION, .dir = KLY_GRAPH_PIN_IN, .required = true },
    };
    bool ok = true;
#define NODE(...) ok = kly_graph_type_add_node(t, &(KlyGraphNodeTypeDesc){ __VA_ARGS__ }) && ok
    NODE(.name = "anim.parameter", .title = "Parameter", .category = "Parameters", .props = tp);
    NODE(.name = "anim.layer", .title = "Layer", .category = "Layers", .props = tl, .pins = layer_pins, .pin_count = 1);
    NODE(.name = "anim.machine", .title = "Sub-State Machine", .category = "States", .props = tm, .pins = machine_pins,
         .pin_count = 4);
    NODE(.name = "anim.state", .title = "State", .category = "States", .props = ts, .pins = state_pins, .pin_count = 4);
    NODE(.name = "anim.any_state", .title = "Any State", .category = "States", .pins = any_pins, .pin_count = 2);
    NODE(.name = "anim.exit", .title = "Exit", .category = "States", .pins = exit_pins, .pin_count = 1);
    NODE(.name = "anim.transition", .title = "Transition", .category = "States", .props = tt, .pins = trans_pins,
         .pin_count = 2);
    NODE(.name = "anim.clip", .title = "Clip", .category = "Motions", .props = tc, .pins = motion_out, .pin_count = 1);
    NODE(.name = "anim.blend1d", .title = "Blend Tree 1D", .category = "Motions", .props = t1, .pins = motion_out,
         .pin_count = 1, .dynamic_pins = blend_pins, .user = (void *)1);
    NODE(.name = "anim.blend2d", .title = "Blend Tree 2D", .category = "Motions", .props = t2, .pins = motion_out,
         .pin_count = 1, .dynamic_pins = blend_pins, .user = (void *)2);
    NODE(.name = "anim.direct", .title = "Direct Blend", .category = "Motions", .props = td, .pins = motion_out,
         .pin_count = 1, .dynamic_pins = blend_pins, .user = (void *)3);
    NODE(.name = "anim.sync_motion", .title = "Synced Motion", .category = "Layers", .props = tsm, .pins = sync_pins,
         .pin_count = 2);
#undef NODE
    return ok ? t : NULL;
}

/* ---- the compiler ---- */

typedef struct NodeMap {
    KlyGraphId node;
    uint32_t index;
} NodeMap;

typedef struct Comp {
    const KlyGraph *g;
    KlyGraphDiagList *diags;
    KlyAnimGraph *ag;
    KlyVec(NodeMap) layers;   /* layer node -> layer */
    KlyVec(NodeMap) machines; /* layer / machine node -> machine */
    KlyVec(NodeMap) states;
    KlyVec(NodeMap) motions;
    KlyVec(NodeMap) anys;     /* any-state node -> layer */
    bool failed;
} Comp;

static uint32_t map_get(const void *vec, KlyGraphId node) {
    const KlyVec(NodeMap) *v = vec;
    for (uint32_t i = 0; i < v->len; i++)
        if (v->data[i].node == node) return v->data[i].index;
    return KLY_ANIM_NONE;
}

#define ERR(node, ...)                                                       \
    do {                                                                     \
        kly_graph_report(c->diags, c->g, (node), KLY_GRAPH_ERROR, __VA_ARGS__); \
        c->failed = true;                                                    \
    } while (0)

static const char *str_or(const char *s, const char *d) { return s && *s ? s : d; }

static bool is_type(const KlyGraphNode *n, const char *t) { return strcmp(n->type, t) == 0; }

static uint32_t param_index(Comp *c, KlyGraphId node, const char *name, bool required) {
    if (!name || !*name) {
        if (required) ERR(node, "no parameter named");
        return KLY_ANIM_NONE;
    }
    uint32_t p = kly_anim_graph_find_param(c->ag, name);
    if (p == KLY_ANIM_NONE) ERR(node, "unknown parameter '%s'", name);
    return p;
}

static uint32_t build_motion(Comp *c, KlyGraphId node, uint32_t depth);

static uint32_t motion_input(Comp *c, KlyGraphId node, const char *pin, uint32_t depth) {
    KlyGraphId src = kly_graph_input_source(c->g, node, pin, NULL);
    return src ? build_motion(c, src, depth + 1) : KLY_ANIM_NONE;
}

static uint32_t build_motion(Comp *c, KlyGraphId node, uint32_t depth) {
    uint32_t have = map_get(&c->motions, node);
    if (have != KLY_ANIM_NONE) return have;
    if (depth > 32) {
        ERR(node, "motions nested too deep");
        return KLY_ANIM_NONE;
    }
    KlyGraphNode n;
    if (!kly_graph_node(c->g, node, &n) || !n.props) return KLY_ANIM_NONE;
    uint32_t m = KLY_ANIM_NONE;
    KlyAnimGraph *ag = c->ag;
    if (is_type(&n, "anim.clip")) {
        const KlyAnimNodeClip *p = n.props;
        if (!p->clip) ERR(node, "clip has no asset");
        m = kly_anim_graph_add_clip(ag, p->clip, p->loop, p->speed);
    } else if (is_type(&n, "anim.blend1d")) {
        const KlyAnimNodeBlend1D *p = n.props;
        m = kly_anim_graph_add_blend(ag, KLY_MOTION_BLEND_1D, param_index(c, node, p->param, true), KLY_ANIM_NONE);
        kly_vec_push(&c->motions, ((NodeMap){ node, m }));
        for (uint32_t i = 0; i < p->thresholds.len && i < MAX_CHILD_PINS; i++) {
            uint32_t ch = motion_input(c, node, child_pin_names[i], depth);
            if (ch == KLY_ANIM_NONE) ERR(node, "child %u is not connected", i);
            else kly_anim_graph_add_child_1d(ag, m, ch, p->thresholds.data[i]);
        }
    } else if (is_type(&n, "anim.blend2d")) {
        const KlyAnimNodeBlend2D *p = n.props;
        const char *mode = str_or(p->mode, "directional");
        KlyAnimMotionType type = strcmp(mode, "simple") == 0      ? KLY_MOTION_BLEND_2D_SIMPLE
                                 : strcmp(mode, "cartesian") == 0 ? KLY_MOTION_BLEND_2D_CARTESIAN
                                                                  : KLY_MOTION_BLEND_2D_DIRECTIONAL;
        if (strcmp(mode, "simple") && strcmp(mode, "cartesian") && strcmp(mode, "directional"))
            ERR(node, "unknown 2D mode '%s'", mode);
        m = kly_anim_graph_add_blend(ag, type, param_index(c, node, p->param_x, true), param_index(c, node, p->param_y, true));
        kly_vec_push(&c->motions, ((NodeMap){ node, m }));
        for (uint32_t i = 0; i + 1 < p->positions.len + 1 && 2 * i + 1 < p->positions.len && i < MAX_CHILD_PINS; i++) {
            uint32_t ch = motion_input(c, node, child_pin_names[i], depth);
            if (ch == KLY_ANIM_NONE) ERR(node, "child %u is not connected", i);
            else kly_anim_graph_add_child_2d(ag, m, ch, kly_v2(p->positions.data[2 * i], p->positions.data[2 * i + 1]));
        }
    } else if (is_type(&n, "anim.direct")) {
        const KlyAnimNodeDirect *p = n.props;
        m = kly_anim_graph_add_blend(ag, KLY_MOTION_BLEND_DIRECT, KLY_ANIM_NONE, KLY_ANIM_NONE);
        kly_vec_push(&c->motions, ((NodeMap){ node, m }));
        const char *s = p->params ? p->params : "";
        uint32_t i = 0;
        while (*s && i < MAX_CHILD_PINS) {
            while (*s == ',' || *s == ' ') s++;
            if (!*s) break;
            char name[128];
            size_t k = 0;
            while (*s && *s != ',' && *s != ' ' && k + 1 < sizeof name) name[k++] = *s++;
            name[k] = 0;
            while (*s && *s != ',' && *s != ' ') s++;
            uint32_t ch = motion_input(c, node, child_pin_names[i], depth);
            uint32_t pi = param_index(c, node, name, true);
            if (ch == KLY_ANIM_NONE) ERR(node, "child %u is not connected", i);
            else if (pi != KLY_ANIM_NONE) kly_anim_graph_add_child_direct(ag, m, ch, pi);
            i++;
        }
    } else {
        ERR(node, "'%s' is not a motion", n.type);
        return KLY_ANIM_NONE;
    }
    if (m != KLY_ANIM_NONE) {
        ag->motions.data[m].node = node;
        if (map_get(&c->motions, node) == KLY_ANIM_NONE) kly_vec_push(&c->motions, ((NodeMap){ node, m }));
    }
    return m;
}

/* Condition text: terms joined by &&: `name`, `!name`, `name op number`. */
static void parse_conditions(Comp *c, KlyGraphId node, uint32_t ti, const char *text) {
    const char *s = text ? text : "";
    while (*s) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        bool neg = false;
        if (*s == '!') neg = true, s++;
        while (*s == ' ') s++;
        char name[128];
        size_t k = 0;
        while (*s && (isalnum((unsigned char)*s) || *s == '_' || *s == '.') && k + 1 < sizeof name) name[k++] = *s++;
        name[k] = 0;
        if (!k) {
            ERR(node, "condition: expected a parameter name");
            return;
        }
        uint32_t p = param_index(c, node, name, true);
        while (*s == ' ') s++;
        KlyAnimCondOp op = neg ? KLY_COND_IF_NOT : KLY_COND_IF;
        float value = 0.0f;
        if (*s == '>' || *s == '<' || (s[0] == '=' && s[1] == '=') || (s[0] == '!' && s[1] == '=')) {
            if (neg) {
                ERR(node, "condition: '!' with a comparison");
                return;
            }
            op = *s == '>' ? KLY_COND_GREATER : *s == '<' ? KLY_COND_LESS : *s == '=' ? KLY_COND_EQUALS : KLY_COND_NOT_EQUAL;
            s += (op == KLY_COND_EQUALS || op == KLY_COND_NOT_EQUAL) ? 2 : 1;
            while (*s == ' ') s++;
            char *end = NULL;
            double v = strtod(s, &end);
            if (end == s || !isfinite(v)) {
                ERR(node, "condition: expected a number after the operator");
                return;
            }
            value = (float)v;
            s = end;
        }
        if (p != KLY_ANIM_NONE) kly_anim_graph_add_condition(c->ag, ti, p, op, value);
        while (*s == ' ') s++;
        if (!*s) break;
        if (s[0] == '&' && s[1] == '&') {
            s += 2;
            continue;
        }
        ERR(node, "condition: expected '&&' at '%.16s'", s);
        return;
    }
}

static KlyAnimInterruption parse_interruption(Comp *c, KlyGraphId node, const char *s) {
    static const char *const names[] = { "none", "source", "destination", "source_then_destination",
                                         "destination_then_source" };
    const char *v = str_or(s, "none");
    for (int i = 0; i < 5; i++)
        if (strcmp(v, names[i]) == 0) return (KlyAnimInterruption)i;
    ERR(node, "unknown interruption source '%s'", v);
    return KLY_INTERRUPT_NONE;
}

typedef struct Ordered {
    KlyGraphId id;
    int32_t key;
} Ordered;

static int cmp_ordered(const void *x, const void *y) {
    const Ordered *a = x, *b = y;
    if (a->key != b->key) return a->key < b->key ? -1 : 1;
    return a->id < b->id ? -1 : a->id > b->id;
}

/* Machine index of a node feeding a `parent` / `layer` pin. */
static uint32_t parent_machine(Comp *c, KlyGraphId node, const char *pin) {
    KlyGraphId src = kly_graph_input_source(c->g, node, pin, NULL);
    return src ? map_get(&c->machines, src) : KLY_ANIM_NONE;
}

static KlyAnimGraph *compile_graph(const KlyGraph *g, KlyGraphDiagList *diags) {
    Comp cc = { .g = g, .diags = diags }, *c = &cc;
    c->ag = kly_anim_graph_create("");
    KlyAnimGraph *ag = c->ag;
    uint32_t nn = kly_graph_node_count(g);
    /* parameters */
    for (uint32_t i = 0; i < nn; i++) {
        KlyGraphNode n = kly_graph_node_at(g, i);
        if (!is_type(&n, "anim.parameter") || !n.props) continue;
        const KlyAnimNodeParameter *p = n.props;
        const char *t = str_or(p->type, "float");
        KlyAnimParamType type = strcmp(t, "int") == 0 ? KLY_ANIM_PARAM_INT : strcmp(t, "bool") == 0 ? KLY_ANIM_PARAM_BOOL
                                : strcmp(t, "trigger") == 0                                    ? KLY_ANIM_PARAM_TRIGGER
                                                                                               : KLY_ANIM_PARAM_FLOAT;
        if (strcmp(t, "float") && strcmp(t, "int") && strcmp(t, "bool") && strcmp(t, "trigger"))
            ERR(n.id, "unknown parameter type '%s'", t);
        uint32_t pi = kly_anim_graph_add_param(ag, p->name, type, p->value);
        if (pi == KLY_ANIM_NONE) ERR(n.id, "parameter '%s': empty or duplicate name", p->name ? p->name : "");
        else ag->params.data[pi].node = n.id;
    }
    /* layers, by order then node id */
    KlyVec(Ordered) ord = { 0 };
    for (uint32_t i = 0; i < nn; i++) {
        KlyGraphNode n = kly_graph_node_at(g, i);
        if (is_type(&n, "anim.layer") && n.props) kly_vec_push(&ord, ((Ordered){ n.id, ((const KlyAnimNodeLayer *)n.props)->order }));
    }
    if (ord.len > 1) qsort(ord.data, ord.len, sizeof *ord.data, cmp_ordered);
    kly_vec_foreach(Ordered, o, &ord) {
        KlyGraphNode n;
        kly_graph_node(g, o->id, &n);
        const KlyAnimNodeLayer *p = n.props;
        const char *blend = str_or(p->blend, "override");
        if (strcmp(blend, "override") && strcmp(blend, "additive")) ERR(n.id, "unknown layer blend '%s'", blend);
        uint32_t li = kly_anim_graph_add_layer(ag, str_or(p->name, "Base"),
                                               strcmp(blend, "additive") == 0 ? KLY_LAYER_ADDITIVE : KLY_LAYER_OVERRIDE,
                                               p->weight);
        ag->layers.data[li].node = n.id;
        ag->machines.data[ag->layers.data[li].machine].node = n.id;
        if (p->mask && *p->mask) kly_anim_graph_set_layer_mask(ag, li, p->mask, p->mask_children);
        const char *aref = str_or(p->additive_reference, "rest"), *root = str_or(p->root_motion, "auto");
        KlyAnimLayerOptions lo = { KLY_ADDITIVE_REST, KLY_LAYER_ROOT_AUTO, p->sync_timing };
        if (strcmp(aref, "first_frame") == 0) lo.additive_ref = KLY_ADDITIVE_FIRST_FRAME;
        else if (strcmp(aref, "rest") != 0) ERR(n.id, "unknown additive reference '%s'", aref);
        if (strcmp(root, "on") == 0) lo.root_motion = KLY_LAYER_ROOT_ON;
        else if (strcmp(root, "off") == 0) lo.root_motion = KLY_LAYER_ROOT_OFF;
        else if (strcmp(root, "auto") != 0) ERR(n.id, "unknown root motion '%s'", root);
        kly_anim_graph_set_layer_options(ag, li, &lo);
        kly_vec_push(&c->layers, ((NodeMap){ n.id, li }));
        kly_vec_push(&c->machines, ((NodeMap){ n.id, ag->layers.data[li].machine }));
    }
    if (!ord.len) kly_graph_report(diags, g, 0, KLY_GRAPH_ERROR, "the graph has no layer"), c->failed = true;
    /* sub-state machines, parents first (bounded passes) */
    for (uint32_t pass = 0; pass < nn + 1; pass++) {
        bool progress = false, pending = false;
        for (uint32_t i = 0; i < nn; i++) {
            KlyGraphNode n = kly_graph_node_at(g, i);
            if (!is_type(&n, "anim.machine") || map_get(&c->machines, n.id) != KLY_ANIM_NONE) continue;
            uint32_t parent = parent_machine(c, n.id, "parent");
            if (parent == KLY_ANIM_NONE) {
                pending = true;
                continue;
            }
            const KlyAnimNodeMachine *p = n.props;
            uint32_t m = kly_anim_graph_add_machine(ag, parent, str_or(p ? p->name : NULL, "Machine"));
            ag->machines.data[m].node = n.id;
            if (p) ag->machines.data[m].exit_only = p->exit_only;
            kly_vec_push(&c->machines, ((NodeMap){ n.id, m }));
            progress = true;
        }
        if (!pending) break;
        if (!progress) {
            for (uint32_t i = 0; i < nn; i++) {
                KlyGraphNode n = kly_graph_node_at(g, i);
                if (is_type(&n, "anim.machine") && map_get(&c->machines, n.id) == KLY_ANIM_NONE)
                    ERR(n.id, "sub-state machine is not inside a layer");
            }
            break;
        }
    }
    /* states */
    for (uint32_t i = 0; i < nn; i++) {
        KlyGraphNode n = kly_graph_node_at(g, i);
        if (!is_type(&n, "anim.state") || !n.props) continue;
        const KlyAnimNodeState *p = n.props;
        uint32_t m = parent_machine(c, n.id, "parent");
        if (m == KLY_ANIM_NONE) {
            ERR(n.id, "state '%s' is not inside a layer or sub-state machine", str_or(p->name, ""));
            continue;
        }
        uint32_t motion = motion_input(c, n.id, "motion", 0);
        uint32_t s = kly_anim_graph_add_state(ag, m, str_or(p->name, ""), motion);
        if (s == KLY_ANIM_NONE) {
            ERR(n.id, "state '%s': empty or duplicate name in its layer", str_or(p->name, ""));
            continue;
        }
        KlyAnimState *st = &ag->states.data[s];
        st->speed = p->speed;
        st->cycle_offset = p->cycle_offset;
        st->speed_param = p->speed_param && *p->speed_param ? param_index(c, n.id, p->speed_param, true) : KLY_ANIM_NONE;
        st->node = n.id;
        if (p->is_default) kly_anim_graph_set_default(ag, m, s);
        kly_vec_push(&c->states, ((NodeMap){ n.id, s }));
    }
    /* machines' default_state names */
    for (uint32_t i = 0; i < nn; i++) {
        KlyGraphNode n = kly_graph_node_at(g, i);
        if (!is_type(&n, "anim.machine") || !n.props) continue;
        const KlyAnimNodeMachine *p = n.props;
        uint32_t m = map_get(&c->machines, n.id);
        if (m == KLY_ANIM_NONE || !p->default_state || !*p->default_state) continue;
        uint32_t s = kly_anim_graph_find_state(ag, ag->machines.data[m].layer, p->default_state);
        if (s == KLY_ANIM_NONE) ERR(n.id, "default state '%s' not found", p->default_state);
        else kly_anim_graph_set_default(ag, m, s);
    }
    /* any-state nodes */
    for (uint32_t i = 0; i < nn; i++) {
        KlyGraphNode n = kly_graph_node_at(g, i);
        if (!is_type(&n, "anim.any_state")) continue;
        uint32_t m = parent_machine(c, n.id, "parent");
        if (m == KLY_ANIM_NONE) ERR(n.id, "any state is not inside a layer");
        else kly_vec_push(&c->anys, ((NodeMap){ n.id, ag->machines.data[m].layer }));
    }
    /* layer sync and synced motions */
    kly_vec_foreach(NodeMap, lm, &c->layers) {
        KlyGraphNode n;
        kly_graph_node(g, lm->node, &n);
        const KlyAnimNodeLayer *p = n.props;
        if (!p->sync || !*p->sync) continue;
        uint32_t src = kly_anim_graph_find_layer(ag, p->sync);
        if (src == KLY_ANIM_NONE || src == lm->index) ERR(n.id, "sync layer '%s' not found", p->sync);
        else kly_anim_graph_set_layer_sync(ag, lm->index, src);
    }
    for (uint32_t i = 0; i < nn; i++) {
        KlyGraphNode n = kly_graph_node_at(g, i);
        if (!is_type(&n, "anim.sync_motion") || !n.props) continue;
        const KlyAnimNodeSyncMotion *p = n.props;
        KlyGraphId ln = kly_graph_input_source(g, n.id, "layer", NULL);
        uint32_t layer = ln ? map_get(&c->layers, ln) : KLY_ANIM_NONE;
        if (layer == KLY_ANIM_NONE || ag->layers.data[layer].sync == KLY_ANIM_NONE) {
            ERR(n.id, "synced motion is not connected to a synced layer");
            continue;
        }
        uint32_t s = kly_anim_graph_find_state(ag, ag->layers.data[layer].sync, p->state);
        uint32_t motion = motion_input(c, n.id, "motion", 0);
        if (s == KLY_ANIM_NONE) ERR(n.id, "state '%s' not found in the source layer", p->state ? p->state : "");
        else if (motion != KLY_ANIM_NONE) kly_anim_graph_sync_motion(ag, layer, s, motion);
    }
    /* transitions, by priority then node id */
    kly_vec_clear(&ord);
    for (uint32_t i = 0; i < nn; i++) {
        KlyGraphNode n = kly_graph_node_at(g, i);
        if (is_type(&n, "anim.transition") && n.props)
            kly_vec_push(&ord, ((Ordered){ n.id, ((const KlyAnimNodeTransition *)n.props)->priority }));
    }
    if (ord.len > 1) qsort(ord.data, ord.len, sizeof *ord.data, cmp_ordered);
    kly_vec_foreach(Ordered, o, &ord) {
        KlyGraphNode n;
        kly_graph_node(g, o->id, &n);
        const KlyAnimNodeTransition *p = n.props;
        KlyGraphId from_node = kly_graph_input_source(g, n.id, "from", NULL);
        uint32_t from = KLY_ANIM_NONE, layer = KLY_ANIM_NONE;
        if (from_node) {
            uint32_t v;
            if ((v = map_get(&c->states, from_node)) != KLY_ANIM_NONE) from = v;
            else if ((v = map_get(&c->anys, from_node)) != KLY_ANIM_NONE) from = KLY_ANIM_ANY_STATE, layer = v;
            else if ((v = map_get(&c->machines, from_node)) != KLY_ANIM_NONE) from = KLY_ANIM_FROM_MACHINE | v;
        }
        /* the first link (by id) out of `to` */
        uint32_t to = KLY_ANIM_NONE, targets = 0;
        for (uint32_t li = 0; li < kly_graph_link_count(g); li++) {
            KlyGraphLink l = kly_graph_link_at(g, li);
            if (l.from != n.id || strcmp(l.from_pin, "to") != 0) continue;
            if (targets++) continue;
            KlyGraphNode tn;
            if (!kly_graph_node(g, l.to, &tn)) continue;
            uint32_t v;
            if (is_type(&tn, "anim.exit")) to = KLY_ANIM_TO_EXIT;
            else if ((v = map_get(&c->states, l.to)) != KLY_ANIM_NONE) to = v;
            else if ((v = map_get(&c->machines, l.to)) != KLY_ANIM_NONE) to = KLY_ANIM_FROM_MACHINE | v;
        }
        if (targets > 1) kly_graph_report(diags, g, n.id, KLY_GRAPH_WARNING, "transition has %u targets; the first is used", targets);
        if (from == KLY_ANIM_NONE || to == KLY_ANIM_NONE) {
            ERR(n.id, "transition needs a source and a destination");
            continue;
        }
        KlyAnimTransitionDesc d = { .duration = p->duration, .fixed_duration = p->fixed_duration, .offset = p->offset,
                                    .has_exit_time = p->has_exit_time, .exit_time = p->exit_time,
                                    .interruption = parse_interruption(c, n.id, p->interruption),
                                    .ordered_interruption = p->ordered, .can_transition_to_self = p->can_self };
        uint32_t ti = kly_anim_graph_add_transition(ag, layer, from, to, &d);
        if (ti == KLY_ANIM_NONE) {
            ERR(n.id, "transition crosses layers");
            continue;
        }
        ag->transitions.data[ti].node = n.id;
        parse_conditions(c, n.id, ti, p->conditions);
    }
    kly_vec_free(&ord);
    KlyStrBuf err = { 0 };
    if (!c->failed && !kly_anim_graph_finish(ag, &err)) {
        kly_graph_report(diags, g, 0, KLY_GRAPH_ERROR, "%.150s", kly_sb_cstr(&err));
        c->failed = true;
    }
    kly_sb_free(&err);
    kly_vec_free(&c->layers);
    kly_vec_free(&c->machines);
    kly_vec_free(&c->states);
    kly_vec_free(&c->motions);
    kly_vec_free(&c->anys);
    if (c->failed) {
        kly_anim_graph_destroy(ag);
        return NULL;
    }
    return ag;
}

static bool compile_cb(KlyGraphCompileCtx *ctx) {
    KlyAnimGraph *ag = compile_graph(ctx->graph, ctx->diags);
    if (!ag) return false;
    kly_anim_graph_write(ag, ctx->out);
    kly_anim_graph_destroy(ag);
    return true;
}

KlyAnimGraph *kly_anim_graph_compile(const KlyGraph *g, KlyGraphDiagList *diags) {
    KlyGraphCompiled out = { 0 };
    bool ok = kly_graph_compile(g, &out);
    if (diags)
        kly_vec_foreach(KlyGraphDiag, d, &out.diags) kly_vec_push(diags, *d);
    KlyAnimGraph *ag = ok ? kly_anim_graph_read(out.data.bytes.data, out.data.bytes.len, NULL) : NULL;
    kly_graph_compiled_free(&out);
    return ag;
}

KlyAnimGraph *anim_library_compile_kgraph(KlyStr text, const char *path) {
    KlyTypeRegistry *types = kly_types_create();
    KlyGraphRegistry *reg = kly_graph_registry_create(types);
    KlyAnimGraph *ag = NULL;
    if (kly_anim_graph_type_register(reg)) {
        KlyStrBuf errors = { 0 };
        KlyGraph *g = kly_graph_load(reg, text, &errors);
        if (g && strcmp(kly_graph_type_name(kly_graph_get_type(g)), KLY_ANIM_GRAPH_TYPE) == 0) {
            KlyGraphDiagList diags = { 0 };
            ag = kly_anim_graph_compile(g, &diags);
            if (!ag)
                kly_vec_foreach(KlyGraphDiag, d, &diags) if (d->severity == KLY_GRAPH_ERROR)
                    kly_log_warn("anim: %s: node %u: %s", path, d->node, d->msg);
            if (ag) {
                /* the graph's name: the file's base name */
                KlyStr stem = kly_path_stem(kly_path_filename(kly_str(path)));
                kly_free(ag->name);
                ag->name = kly_strndup(stem.ptr, stem.len);
            }
            kly_vec_free(&diags);
        }
        kly_graph_destroy(g);
        kly_sb_free(&errors);
    }
    kly_graph_registry_destroy(reg);
    kly_types_destroy(types);
    return ag;
}

KlyAnimGraph *kly_anim_graph_compile_text(KlyStr text, const char *path) {
    return anim_library_compile_kgraph(text, path ? path : "graph");
}

bool kly_anim_graph_cook(KlyStr source, KlyStrBuf *payload, char *err, size_t cap) {
    KlyTypeRegistry *types = kly_types_create();
    KlyGraphRegistry *reg = kly_graph_registry_create(types);
    bool ok = false;
    if (cap) err[0] = 0;
    if (kly_anim_graph_type_register(reg)) {
        KlyStrBuf errors = { 0 };
        KlyGraph *g = kly_graph_load(reg, source, &errors);
        if (!g) {
            snprintf(err, cap, "%s", errors.len ? kly_sb_cstr(&errors) : "cannot load the graph");
        } else if (strcmp(kly_graph_type_name(kly_graph_get_type(g)), KLY_ANIM_GRAPH_TYPE) != 0) {
            snprintf(err, cap, "not an animation graph");
        } else {
            KlyGraphDiagList diags = { 0 };
            KlyAnimGraph *ag = kly_anim_graph_compile(g, &diags);
            if (ag) {
                KlyBinWriter w = { 0 };
                kly_anim_graph_write(ag, &w);
                kly_sb_append(payload, (KlyStr){ (const char *)w.bytes.data, w.bytes.len });
                kly_bin_free(&w);
                kly_anim_graph_destroy(ag);
                ok = true;
            } else {
                const KlyGraphDiag *first = NULL;
                kly_vec_foreach(KlyGraphDiag, d, &diags) if (!first && d->severity == KLY_GRAPH_ERROR) first = d;
                snprintf(err, cap, "node %u: %s", first ? first->node : 0, first ? first->msg : "compile failed");
            }
            kly_vec_free(&diags);
        }
        kly_graph_destroy(g);
        kly_sb_free(&errors);
    }
    kly_graph_registry_destroy(reg);
    kly_types_destroy(types);
    return ok;
}

bool kly_anim_graph_is_cooked(const void *data, size_t size) {
    if (!data || size < 4) return false;
    uint32_t m;
    memcpy(&m, data, 4);
    return m == KLY_ANIM_GRAPH_MAGIC;
}
