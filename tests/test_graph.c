#include "kly_test.h"

#include <stdlib.h>
#include "kly/graph.h"
#include "kly/fs.h"
#include "kly/log.h"

/* ---- example graph type: float math compiled to register bytecode ---- */

#define MATH_CONST_FIELDS(F) F(float, value, KLY_NONE) F(float, out_value, KLY_NONE)
KLY_COMPONENT(MathConst, MATH_CONST_FIELDS)
KLY_COMPONENT_IMPL(MathConst, MATH_CONST_FIELDS)

#define MATH_BIN_FIELDS(F) F(float, in_a, KLY_NONE) F(float, in_b, KLY_NONE) F(float, out_result, KLY_NONE)
KLY_COMPONENT(MathBin, MATH_BIN_FIELDS)
KLY_COMPONENT_IMPL(MathBin, MATH_BIN_FIELDS)

#define MATH_INT_FIELDS(F) F(int32_t, value, KLY_NONE) F(int32_t, out_value, KLY_NONE)
KLY_COMPONENT(MathInt, MATH_INT_FIELDS)
KLY_COMPONENT_IMPL(MathInt, MATH_INT_FIELDS)

#define MATH_I2F_FIELDS(F) F(int32_t, in_value, KLY_NONE) F(float, out_value, KLY_NONE)
KLY_COMPONENT(MathI2F, MATH_I2F_FIELDS)
KLY_COMPONENT_IMPL(MathI2F, MATH_I2F_FIELDS)

#define MATH_PARAM_FIELDS(F) F(KlyString, name, KLY_NONE) F(float, out_value, KLY_NONE)
KLY_COMPONENT(MathParam, MATH_PARAM_FIELDS)
KLY_COMPONENT_IMPL(MathParam, MATH_PARAM_FIELDS)

#define MATH_OUT_FIELDS(F) F(float, in_value, KLY_NONE)
KLY_COMPONENT(MathOut, MATH_OUT_FIELDS)
KLY_COMPONENT_IMPL(MathOut, MATH_OUT_FIELDS)

#define MATH_VEC_FIELDS(F) F(KlyVec3, out_value, KLY_NONE)
KLY_COMPONENT(MathVec, MATH_VEC_FIELDS)
KLY_COMPONENT_IMPL(MathVec, MATH_VEC_FIELDS)

enum { OP_END, OP_CONST, OP_PARAM, OP_ADD, OP_MUL, OP_MOV, OP_OUT };

typedef struct Env {
    KlyGraphRegistry *reg;
    KlyTypeRegistry *types;
    KlyGraphType *math;
} Env;

typedef struct RegMap {
    KlyMap reg; /* node id -> register */
    uint32_t next;
} RegMap;

/* Operand: a register holding the linked output, or the pin's inline value. */
static void operand(KlyGraphCompileCtx *c, RegMap *m, KlyGraphId node, const char *pin, float inline_value) {
    KlyGraphId src = kly_graph_input_source(c->graph, node, pin, NULL);
    if (src) {
        kly_bin_u8(c->out, 0);
        kly_bin_varu(c->out, kly_map_get_or(&m->reg, src, 0));
    } else {
        kly_bin_u8(c->out, 1);
        kly_bin_f32(c->out, inline_value);
    }
}

static bool math_compile(KlyGraphCompileCtx *c) {
    RegMap m = { 0 };
    kly_bin_u32(c->out, 0x48544d4bu); /* "KMTH" */
    for (uint32_t i = 0; i < c->order_count; ++i) {
        KlyGraphNode n;
        kly_graph_node(c->graph, c->order[i], &n);
        uint32_t dst = m.next++;
        kly_map_set(&m.reg, n.id, dst);
        if (strcmp(n.type, "math.const") == 0) {
            kly_bin_u8(c->out, OP_CONST);
            kly_bin_varu(c->out, dst);
            kly_bin_f32(c->out, ((const MathConst *)n.props)->value);
        } else if (strcmp(n.type, "math.int") == 0) {
            kly_bin_u8(c->out, OP_CONST);
            kly_bin_varu(c->out, dst);
            kly_bin_f32(c->out, (float)((const MathInt *)n.props)->value);
        } else if (strcmp(n.type, "math.param") == 0) {
            kly_bin_u8(c->out, OP_PARAM);
            kly_bin_varu(c->out, dst);
            const char *name = ((const MathParam *)n.props)->name;
            kly_bin_str(c->out, name ? name : "");
        } else if (strcmp(n.type, "math.add") == 0 || strcmp(n.type, "math.mul") == 0) {
            const MathBin *b = n.props;
            kly_bin_u8(c->out, strcmp(n.type, "math.add") == 0 ? OP_ADD : OP_MUL);
            kly_bin_varu(c->out, dst);
            operand(c, &m, n.id, "a", b->in_a);
            operand(c, &m, n.id, "b", b->in_b);
        } else if (strcmp(n.type, "math.i2f") == 0) {
            kly_bin_u8(c->out, OP_MOV);
            kly_bin_varu(c->out, dst);
            operand(c, &m, n.id, "value", (float)((const MathI2F *)n.props)->in_value);
        } else if (strcmp(n.type, "math.output") == 0) {
            kly_bin_u8(c->out, OP_OUT);
            operand(c, &m, n.id, "value", ((const MathOut *)n.props)->in_value);
        } else {
            kly_graph_report(c->diags, c->graph, n.id, KLY_GRAPH_ERROR, "cannot compile '%s'", n.type);
        }
    }
    kly_bin_u8(c->out, OP_END);
    kly_map_free(&m.reg);
    return true;
}

static float read_operand(KlyBinReader *r, const float *regs) {
    return kly_bin_read_u8(r) == 0 ? regs[kly_bin_read_varu(r)] : kly_bin_read_f32(r);
}

/* The runtime: evaluates bytecode with a single named parameter. */
static float math_eval(const KlyGraphCompiled *c, const char *param, float value) {
    KlyBinReader r = kly_bin_reader(c->data.bytes.data, c->data.bytes.len);
    float regs[64] = { 0 }, out = NAN;
    if (kly_bin_read_u32(&r) != 0x48544d4bu) return NAN;
    for (;;) {
        uint8_t op = kly_bin_read_u8(&r);
        if (r.failed || op == OP_END) break;
        uint64_t dst = op == OP_OUT ? 0 : kly_bin_read_varu(&r);
        switch (op) {
        case OP_CONST: regs[dst] = kly_bin_read_f32(&r); break;
        case OP_PARAM: {
            KlyStr name = kly_bin_read_str(&r);
            regs[dst] = kly_str_eq_c(name, param) ? value : 0.0f;
            break;
        }
        case OP_ADD: {
            float a = read_operand(&r, regs), b = read_operand(&r, regs);
            regs[dst] = a + b;
            break;
        }
        case OP_MUL: {
            float a = read_operand(&r, regs), b = read_operand(&r, regs);
            regs[dst] = a * b;
            break;
        }
        case OP_MOV: regs[dst] = read_operand(&r, regs); break;
        case OP_OUT: out = read_operand(&r, regs); break;
        default: return NAN;
        }
    }
    return out;
}

/* Rule: the root graph has exactly one output. */
static void one_output_rule(const KlyGraph *g, KlyGraphDiagList *out, void *user) {
    KLY_UNUSED(user);
    if (kly_graph_subgraph_id(g)) return;
    uint32_t outputs = 0;
    for (uint32_t i = 0; i < kly_graph_node_count(g); ++i) {
        KlyGraphNode n = kly_graph_node_at(g, i);
        if (strcmp(n.type, "math.output") != 0) continue;
        if (outputs++) kly_graph_report(out, g, n.id, KLY_GRAPH_ERROR, "extra output");
    }
    if (!outputs) kly_graph_report(out, g, 0, KLY_GRAPH_ERROR, "graph has no output");
}

static Env env_make(void) {
    Env e;
    e.types = kly_types_create();
    e.reg = kly_graph_registry_create(e.types);
    KlyTypeId tc = kly_types_register(e.types, MathConst__kly_desc());
    KlyTypeId tb = kly_types_register(e.types, MathBin__kly_desc());
    KlyTypeId ti = kly_types_register(e.types, MathInt__kly_desc());
    KlyTypeId tif = kly_types_register(e.types, MathI2F__kly_desc());
    KlyTypeId tp = kly_types_register(e.types, MathParam__kly_desc());
    KlyTypeId to = kly_types_register(e.types, MathOut__kly_desc());
    KlyTypeId tv = kly_types_register(e.types, MathVec__kly_desc());
    e.math = kly_graph_type_register(e.reg, &(KlyGraphTypeDesc){ .name = "math", .version = 1,
                                                                  .compile = math_compile });
    KLY_CHECK(e.math);
    KLY_CHECK(kly_graph_type_add_pin_type(e.math, "f32", 0x66cc66ffu));
    KLY_CHECK(kly_graph_type_add_pin_type(e.math, "i32", 0x3399ffffu));
    KLY_CHECK(kly_graph_type_add_pin_type(e.math, "vec3", 0xffcc00ffu));
    KLY_CHECK(kly_graph_type_add_node(e.math, &(KlyGraphNodeTypeDesc){ .name = "math.const", .title = "Constant",
                                                                       .category = "Values", .props = tc }));
    KLY_CHECK(kly_graph_type_add_node(e.math, &(KlyGraphNodeTypeDesc){ .name = "math.int", .props = ti }));
    KLY_CHECK(kly_graph_type_add_node(e.math, &(KlyGraphNodeTypeDesc){ .name = "math.param", .props = tp }));
    KLY_CHECK(kly_graph_type_add_node(e.math, &(KlyGraphNodeTypeDesc){ .name = "math.add", .props = tb }));
    KLY_CHECK(kly_graph_type_add_node(e.math, &(KlyGraphNodeTypeDesc){ .name = "math.mul", .props = tb }));
    KLY_CHECK(kly_graph_type_add_node(e.math, &(KlyGraphNodeTypeDesc){ .name = "math.output", .props = to }));
    KLY_CHECK(kly_graph_type_add_node(e.math, &(KlyGraphNodeTypeDesc){ .name = "math.vec", .props = tv }));
    KLY_CHECK(kly_graph_type_add_node(e.math, &(KlyGraphNodeTypeDesc){ .name = "math.i2f", .props = tif,
                                                                       .hidden = true }));
    static const KlyGraphPin sink_pins[] = { { .name = "value", .type = "f32", .dir = KLY_GRAPH_PIN_IN,
                                               .required = true } };
    KLY_CHECK(kly_graph_type_add_node(e.math, &(KlyGraphNodeTypeDesc){ .name = "math.sink", .pins = sink_pins,
                                                                       .pin_count = 1 }));
    KLY_CHECK(kly_graph_type_add_conversion(e.math, "i32", "f32", "math.i2f"));
    kly_graph_type_add_rule(e.math, one_output_rule, NULL);
    return e;
}

static void env_free(Env *e) {
    kly_graph_registry_destroy(e->reg);
    kly_types_destroy(e->types);
}

static KlyGraphId add_const(KlyGraph *g, float v, float x) {
    KlyGraphId id = kly_graph_add_node(g, "math.const", kly_v2(x, 0));
    kly_graph_set_props(g, id, &(MathConst){ .value = v });
    return id;
}

/* (x + 2) * 3 -> output */
typedef struct Expr {
    KlyGraphId param, two, add, three, mul, out;
} Expr;

static Expr build_expr(KlyGraph *g) {
    Expr e;
    e.param = kly_graph_add_node(g, "math.param", kly_v2(0, 0));
    char name[] = "x";
    kly_graph_set_props(g, e.param, &(MathParam){ .name = name });
    e.two = add_const(g, 2, 0);
    e.add = kly_graph_add_node(g, "math.add", kly_v2(200, 0));
    e.three = add_const(g, 3, 200);
    e.mul = kly_graph_add_node(g, "math.mul", kly_v2(400, 0));
    e.out = kly_graph_add_node(g, "math.output", kly_v2(600, 0));
    KLY_CHECK(kly_graph_connect(g, e.param, "value", e.add, "a", NULL) == KLY_GRAPH_CONNECTED);
    KLY_CHECK(kly_graph_connect(g, e.two, "value", e.add, "b", NULL) == KLY_GRAPH_CONNECTED);
    KLY_CHECK(kly_graph_connect(g, e.add, "result", e.mul, "a", NULL) == KLY_GRAPH_CONNECTED);
    KLY_CHECK(kly_graph_connect(g, e.three, "value", e.mul, "b", NULL) == KLY_GRAPH_CONNECTED);
    KLY_CHECK(kly_graph_connect(g, e.mul, "result", e.out, "value", NULL) == KLY_GRAPH_CONNECTED);
    return e;
}

static char *save_str(const KlyGraph *g) {
    KlyStrBuf sb = { 0 };
    kly_graph_save(g, &sb);
    return sb.data;
}

/* ---- tests ---- */

KLY_TEST(graph_node_types_from_reflection) {
    Env e = env_make();
    KlyGraphNodeInfo info;
    bool found = false;
    for (uint32_t i = 0; i < kly_graph_type_node_count(e.math); ++i) {
        KLY_REQUIRE(kly_graph_type_node_info(e.math, i, &info));
        if (strcmp(info.name, "math.add") != 0) continue;
        found = true;
        KLY_REQUIRE(info.pin_count == 3);
        KLY_EXPECT_STR(info.pins[0].name, "a");
        KLY_EXPECT_STR(info.pins[0].type, "f32");
        KLY_EXPECT(info.pins[0].dir == KLY_GRAPH_PIN_IN);
        KLY_EXPECT_EQ_INT(info.pins[1].field, 1);
        KLY_EXPECT_STR(info.pins[2].name, "result");
        KLY_EXPECT(info.pins[2].dir == KLY_GRAPH_PIN_OUT);
    }
    KLY_EXPECT(found);
    /* Built-in subgraph node types exist in every graph type. */
    KLY_REQUIRE(kly_graph_type_node_info(e.math, 0, &info));
    KLY_EXPECT_STR(info.name, KLY_GRAPH_NODE_INPUT);
    KLY_EXPECT_EQ_U64(kly_graph_type_pin_color(e.math, "i32"), 0x3399ffffu);
    KLY_EXPECT_EQ_U64(kly_graph_type_pin_color(e.math, "nope"), 0x808080ffu);
    kly_log_set_stderr(false);
    /* Duplicate names, unknown pin types and taken graph type names fail. */
    KLY_EXPECT(!kly_graph_type_add_node(e.math, &(KlyGraphNodeTypeDesc){ .name = "math.add" }));
    static const KlyGraphPin bad[] = { { .name = "q", .type = "quaternion", .dir = KLY_GRAPH_PIN_IN } };
    KLY_EXPECT(!kly_graph_type_add_node(e.math, &(KlyGraphNodeTypeDesc){ .name = "math.bad", .pins = bad,
                                                                         .pin_count = 1 }));
    KLY_EXPECT(!kly_graph_type_register(e.reg, &(KlyGraphTypeDesc){ .name = "math" }));
    KLY_EXPECT(!kly_graph_type_add_conversion(e.math, "f32", "i32", "math.add")); /* two inputs */
    kly_log_set_stderr(true);
    KLY_EXPECT(kly_graph_type_find(e.reg, "math") == e.math);
    env_free(&e);
}

KLY_TEST(graph_connect_rules) {
    Env e = env_make();
    KlyGraph *g = kly_graph_create(e.math);
    KlyGraphId a = add_const(g, 1, 0), b = add_const(g, 2, 0);
    KlyGraphId add = kly_graph_add_node(g, "math.add", kly_v2(0, 0));
    KlyGraphId mul = kly_graph_add_node(g, "math.mul", kly_v2(0, 0));
    KlyGraphId vec = kly_graph_add_node(g, "math.vec", kly_v2(0, 0));
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, a, "nope", add, "a", NULL), KLY_GRAPH_ERR_NO_PIN);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, add, "a", a, "value", NULL), KLY_GRAPH_ERR_DIRECTION);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, vec, "value", add, "a", NULL), KLY_GRAPH_ERR_TYPE);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, 999, "value", add, "a", NULL), KLY_GRAPH_ERR_NO_NODE);
    KlyGraphId l1;
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, a, "value", add, "a", &l1), KLY_GRAPH_CONNECTED);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, a, "value", add, "a", NULL), KLY_GRAPH_ERR_DUPLICATE);
    /* A single-link input drops its previous link. */
    KlyGraphId l2;
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, b, "value", add, "a", &l2), KLY_GRAPH_CONNECTED);
    KLY_EXPECT(!kly_graph_link(g, l1, NULL));
    KLY_EXPECT_EQ_INT(kly_graph_link_count(g), 1);
    KLY_EXPECT_EQ_U64(kly_graph_input_source(g, add, "a", NULL), b);
    /* Cycles are rejected for this type. */
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, add, "result", mul, "a", NULL), KLY_GRAPH_CONNECTED);
    KLY_EXPECT_EQ_INT(kly_graph_can_connect(g, mul, "result", add, "b"), KLY_GRAPH_ERR_CYCLE);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, add, "result", add, "b", NULL), KLY_GRAPH_ERR_CYCLE);
    KLY_EXPECT_EQ_INT(kly_graph_link_count(g), 2);
    kly_graph_destroy(g);
    env_free(&e);
}

KLY_TEST(graph_implicit_conversion_node) {
    Env e = env_make();
    KlyGraph *g = kly_graph_create(e.math);
    KlyGraphId i = kly_graph_add_node(g, "math.int", kly_v2(0, 0));
    KlyGraphId add = kly_graph_add_node(g, "math.add", kly_v2(100, 50));
    uint32_t nodes = kly_graph_node_count(g);
    KlyGraphId link;
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, i, "value", add, "a", &link), KLY_GRAPH_CONNECTED_CONVERTED);
    KLY_EXPECT_EQ_INT(kly_graph_node_count(g), nodes + 1);
    KLY_EXPECT_EQ_INT(kly_graph_link_count(g), 2);
    KlyGraphLink l;
    KLY_REQUIRE(kly_graph_link(g, link, &l));
    KlyGraphNode conv;
    KLY_REQUIRE(kly_graph_node(g, l.from, &conv));
    KLY_EXPECT_STR(conv.type, "math.i2f");
    KLY_EXPECT_NEAR(conv.pos.x, 50, 0); /* placed between the two */
    KLY_EXPECT_STR(kly_graph_undo_label(g), "Connect");
    KLY_EXPECT(kly_graph_undo(g)); /* one step removes the node and both links */
    KLY_EXPECT_EQ_INT(kly_graph_node_count(g), nodes);
    KLY_EXPECT_EQ_INT(kly_graph_link_count(g), 0);
    kly_graph_destroy(g);
    env_free(&e);
}

KLY_TEST(graph_undo_redo) {
    Env e = env_make();
    KlyGraph *g = kly_graph_create(e.math);
    Expr x = build_expr(g);
    char *before = save_str(g);
    /* Remove a node: its links go with it, and undo brings both back. */
    KLY_EXPECT(kly_graph_remove(g, x.add));
    KLY_EXPECT(!kly_graph_node(g, x.add, NULL));
    KLY_EXPECT_EQ_INT(kly_graph_link_count(g), 2);
    KLY_EXPECT(kly_graph_undo(g));
    char *restored = save_str(g);
    KLY_EXPECT_STR(restored, before);
    KLY_EXPECT(kly_graph_redo(g));
    KLY_EXPECT(!kly_graph_node(g, x.add, NULL));
    KLY_EXPECT(kly_graph_undo(g));
    /* A drag gesture is one command; repeated moves coalesce. */
    kly_graph_begin(g, "Drag");
    for (int i = 1; i <= 10; ++i) kly_graph_move_node(g, x.mul, kly_v2(400 + i * 5.0f, 0));
    kly_graph_end(g);
    KlyGraphNode n;
    kly_graph_node(g, x.mul, &n);
    KLY_EXPECT_NEAR(n.pos.x, 450, 0);
    KLY_EXPECT_STR(kly_graph_undo_label(g), "Drag");
    KLY_EXPECT(kly_graph_undo(g));
    kly_graph_node(g, x.mul, &n);
    KLY_EXPECT_NEAR(n.pos.x, 400, 0);
    /* Props edits. */
    kly_graph_set_props(g, x.two, &(MathConst){ .value = 7 });
    kly_graph_node(g, x.two, &n);
    KLY_EXPECT_NEAR(((const MathConst *)n.props)->value, 7, 0);
    KLY_EXPECT(kly_graph_undo(g));
    kly_graph_node(g, x.two, &n);
    KLY_EXPECT_NEAR(((const MathConst *)n.props)->value, 2, 0);
    /* A new edit clears the redo stack. */
    KLY_EXPECT(kly_graph_can_redo(g));
    kly_graph_move_node(g, x.out, kly_v2(1, 1));
    KLY_EXPECT(!kly_graph_can_redo(g));
    /* Undo everything back to empty; ids are never reused afterwards. */
    while (kly_graph_undo(g)) {}
    KLY_EXPECT_EQ_INT(kly_graph_node_count(g), 0);
    KlyGraphId fresh = kly_graph_add_node(g, "math.const", kly_v2(0, 0));
    KLY_EXPECT(fresh > x.out);
    kly_free(before);
    kly_free(restored);
    kly_graph_destroy(g);
    env_free(&e);
}

KLY_TEST(graph_kgraph_round_trip) {
    Env e = env_make();
    KlyGraph *g = kly_graph_create(e.math);
    Expr x = build_expr(g);
    kly_graph_add_comment(g, "Scale \"x\"", kly_v2(0, -40), kly_v2(300, 30));
    KlyGraphId ids[] = { x.add, x.two };
    KlyGraphId grp = kly_graph_add_group(g, "Sum", 0x3366ffffu, kly_v2(-10, -10), kly_v2(400, 120), ids, 2);
    kly_graph_move_node(g, x.out, kly_v2(600.1f, -0.3f));
    KlyGraphId tail = kly_graph_add_node(g, "math.const", kly_v2(0, 0));
    kly_graph_remove(g, tail); /* the counter must still skip its id */
    char *text = save_str(g);
    KLY_EXPECT(strstr(text, "graph type=\"math\" version=1") != NULL);
    KLY_EXPECT(strstr(text, "x=600.1 y=-0.3") != NULL);
    KLY_EXPECT(strstr(text, "\"math.add\" x=200 y=0") != NULL);
    KLY_EXPECT(strstr(text, "out_") == NULL);       /* outputs are never saved */
    KLY_EXPECT(strstr(text, "in_a") == NULL);       /* defaults are not written */
    KLY_EXPECT(strstr(text, "props value=3.0") != NULL);
    KlyStrBuf errors = { 0 };
    KlyGraph *h = kly_graph_load(e.reg, kly_str(text), &errors);
    KLY_REQUIRE(h);
    KLY_EXPECT_EQ_INT(errors.len, 0);
    char *again = save_str(h);
    KLY_EXPECT_STR(again, text);
    KlyGraphNode n;
    KLY_REQUIRE(kly_graph_node(h, x.add, &n));
    KLY_EXPECT_EQ_U64(n.group, grp);
    KLY_EXPECT(!kly_graph_can_undo(h)); /* loading is not an edit */
    KLY_EXPECT(kly_graph_add_node(h, "math.const", kly_v2(0, 0)) > tail);
    KLY_EXPECT(kly_graph_undo(h));
    KlyGraphDiagList diags = { 0 };
    KLY_EXPECT_EQ_INT(kly_graph_validate(h, &diags), 0);
    kly_vec_free(&diags);
    /* File round trip. */
    KlyStrBuf path = { 0 };
    kly_path_join(&path, kly_test_tmpdir(), "expr.kgraph");
    KLY_EXPECT(kly_graph_save_file(g, kly_sb_cstr(&path)));
    KlyGraph *f = kly_graph_load_file(e.reg, kly_sb_cstr(&path), NULL);
    KLY_REQUIRE(f);
    char *ftext = save_str(f);
    KLY_EXPECT_STR(ftext, text);
    kly_free(ftext);
    kly_graph_destroy(f);
    kly_sb_free(&path);
    kly_sb_free(&errors);
    kly_free(text);
    kly_free(again);
    kly_graph_destroy(g);
    kly_graph_destroy(h);
    env_free(&e);
}

KLY_TEST(graph_unknown_node_types_survive) {
    Env e = env_make();
    const char *text = "graph type=\"math\" version=1 next-id=4 {\n"
                       "    node 1 \"ext.noise\" x=0 y=0 {\n"
                       "        props octaves=4 seed=\"abc\"\n"
                       "    }\n"
                       "    node 2 \"math.output\" x=0 y=0\n"
                       "    link 3 from=1 out=\"value\" to=2 in=\"value\"\n"
                       "}\n";
    KlyStrBuf errors = { 0 };
    KlyGraph *g = kly_graph_load(e.reg, kly_str(text), &errors);
    KLY_REQUIRE(g);
    KLY_EXPECT(strstr(kly_sb_cstr(&errors), "ext.noise") != NULL);
    char *out = save_str(g);
    KLY_EXPECT_STR(out, text);
    KlyGraphDiagList diags = { 0 };
    KLY_EXPECT(kly_graph_validate(g, &diags) >= 1);
    KLY_EXPECT_EQ_INT(kly_graph_diag_count(&diags, 0, 1, KLY_GRAPH_ERROR), 1);
    KlyGraphCompiled c;
    KLY_EXPECT(!kly_graph_compile(g, &c));
    kly_graph_compiled_free(&c);
    kly_vec_free(&diags);
    kly_free(out);
    kly_sb_free(&errors);
    kly_graph_destroy(g);
    /* Unknown graph types and broken text fail cleanly. */
    KlyStrBuf err2 = { 0 };
    KLY_EXPECT(!kly_graph_load(e.reg, kly_str("graph type=\"shader\"\n"), &err2));
    KLY_EXPECT(!kly_graph_load(e.reg, kly_str("graph {"), &err2));
    KLY_EXPECT(err2.len > 0);
    kly_sb_free(&err2);
    env_free(&e);
}

KLY_TEST(graph_validation_diagnostics) {
    Env e = env_make();
    KlyGraph *g = kly_graph_create(e.math);
    KlyGraphId sink = kly_graph_add_node(g, "math.sink", kly_v2(0, 0));
    KlyGraphDiagList d = { 0 };
    KLY_EXPECT_EQ_INT(kly_graph_validate(g, &d), 2); /* no output + unconnected required input */
    KLY_REQUIRE(d.len == 2);
    KLY_EXPECT_EQ_U64(d.data[0].node, 0); /* sorted by node */
    KLY_EXPECT_EQ_U64(d.data[1].node, sink);
    KLY_EXPECT(strstr(d.data[1].msg, "not connected") != NULL);
    kly_vec_clear(&d);
    KlyGraphId c = add_const(g, 1, 0);
    kly_graph_connect(g, c, "value", sink, "value", NULL);
    kly_graph_add_node(g, "math.output", kly_v2(0, 0));
    KlyGraphId o2 = kly_graph_add_node(g, "math.output", kly_v2(0, 0));
    KLY_EXPECT_EQ_INT(kly_graph_validate(g, &d), 1);
    KLY_EXPECT_EQ_INT(kly_graph_diag_count(&d, 0, o2, KLY_GRAPH_ERROR), 1);
    kly_vec_free(&d);
    kly_graph_destroy(g);
    env_free(&e);
}

KLY_TEST(graph_compile_and_evaluate) {
    Env e = env_make();
    KlyGraph *g = kly_graph_create(e.math);
    Expr x = build_expr(g);
    KlyGraphCompiled c;
    KLY_REQUIRE(kly_graph_compile(g, &c));
    KLY_EXPECT_NEAR(math_eval(&c, "x", 4), 18, 0);
    KLY_EXPECT_NEAR(math_eval(&c, "x", -2), 0, 0);
    /* Editing history does not change the output: delete + undo, redo + undo. */
    KLY_EXPECT(kly_graph_remove(g, x.add));
    KlyGraphCompiled broken;
    KLY_EXPECT(!kly_graph_compile(g, &broken) || math_eval(&broken, "x", 4) != 18);
    kly_graph_compiled_free(&broken);
    KLY_EXPECT(kly_graph_undo(g));
    KLY_EXPECT(kly_graph_redo(g));
    KLY_EXPECT(kly_graph_undo(g));
    KlyGraphCompiled c1;
    KLY_REQUIRE(kly_graph_compile(g, &c1));
    KLY_EXPECT_EQ_U64(c1.hash, c.hash);
    kly_graph_compiled_free(&c1);
    /* Deterministic: a save/load round trip compiles to the same bytes. */
    char *text = save_str(g);
    KlyGraph *h = kly_graph_load(e.reg, kly_str(text), NULL);
    KlyGraphCompiled c2;
    KLY_REQUIRE(kly_graph_compile(h, &c2));
    KLY_EXPECT_EQ_U64(c2.hash, c.hash);
    kly_graph_compiled_free(&c2);
    kly_graph_compiled_free(&c);
    kly_free(text);
    kly_graph_destroy(h);
    kly_graph_destroy(g);
    env_free(&e);
}

KLY_TEST(graph_compile_ignores_item_order) {
    Env e = env_make();
    /* The same graph with nodes and links listed in different orders. */
    const char *a = "graph type=\"math\" version=1 {\n"
                    "  node 1 \"math.param\" { props name=\"x\"; }\n"
                    "  node 2 \"math.const\" { props value=5.0; }\n"
                    "  node 3 \"math.add\"\n"
                    "  node 4 \"math.mul\" { props in_b=0.5; }\n"
                    "  node 5 \"math.output\"\n"
                    "  link 6 from=1 out=\"value\" to=3 in=\"a\"\n"
                    "  link 7 from=2 out=\"value\" to=3 in=\"b\"\n"
                    "  link 8 from=3 out=\"result\" to=4 in=\"a\"\n"
                    "  link 9 from=4 out=\"result\" to=5 in=\"value\"\n"
                    "}\n";
    const char *b = "graph type=\"math\" version=1 {\n"
                    "  link 9 from=4 out=\"result\" to=5 in=\"value\"\n"
                    "  node 5 \"math.output\"\n"
                    "  link 7 from=2 out=\"value\" to=3 in=\"b\"\n"
                    "  node 4 \"math.mul\" { props in_b=0.5; }\n"
                    "  link 8 from=3 out=\"result\" to=4 in=\"a\"\n"
                    "  node 3 \"math.add\"\n"
                    "  link 6 from=1 out=\"value\" to=3 in=\"a\"\n"
                    "  node 2 \"math.const\" { props value=5.0; }\n"
                    "  node 1 \"math.param\" { props name=\"x\"; }\n"
                    "}\n";
    KlyGraph *ga = kly_graph_load(e.reg, kly_str(a), NULL), *gb = kly_graph_load(e.reg, kly_str(b), NULL);
    KLY_REQUIRE(ga && gb);
    KlyGraphCompiled ca, cb;
    KLY_REQUIRE(kly_graph_compile(ga, &ca));
    KLY_REQUIRE(kly_graph_compile(gb, &cb));
    KLY_EXPECT_EQ_U64(ca.hash, cb.hash);
    KLY_EXPECT_NEAR(math_eval(&ca, "x", 3), 4, 0); /* (3 + 5) * 0.5 */
    char *sa = save_str(ga), *sb = save_str(gb);
    KLY_EXPECT_STR(sa, sb); /* canonical output too */
    kly_free(sa);
    kly_free(sb);
    kly_graph_compiled_free(&ca);
    kly_graph_compiled_free(&cb);
    kly_graph_destroy(ga);
    kly_graph_destroy(gb);
    env_free(&e);
}

KLY_TEST(graph_copy_paste_between_graphs) {
    Env e = env_make();
    KlyGraph *g = kly_graph_create(e.math);
    Expr x = build_expr(g);
    KlyGraphId sel[] = { x.two, x.add, x.three };
    KlyStrBuf clip = { 0 };
    kly_graph_copy(g, sel, 3, &clip);
    KlyGraph *h = kly_graph_create(e.math);
    KlyGraphId existing = add_const(h, 9, 0);
    KlyGraphIdList fresh = { 0 };
    KLY_REQUIRE(kly_graph_paste(h, kly_sb_str(&clip), kly_v2(10, 20), &fresh));
    KLY_EXPECT_EQ_INT(fresh.len, 3);
    KLY_EXPECT_EQ_INT(kly_graph_node_count(h), 4);
    KLY_EXPECT_EQ_INT(kly_graph_link_count(h), 1); /* only two->add is internal */
    kly_vec_foreach(KlyGraphId, id, &fresh) KLY_EXPECT(*id > existing);
    KlyGraphNode n;
    KLY_REQUIRE(kly_graph_node(h, fresh.data[1], &n));
    KLY_EXPECT_STR(n.type, "math.add");
    KLY_EXPECT_NEAR(n.pos.x, 210, 0);
    KLY_EXPECT_NEAR(n.pos.y, 20, 0);
    KLY_EXPECT(kly_graph_undo(h)); /* paste is one command */
    KLY_EXPECT_EQ_INT(kly_graph_node_count(h), 1);
    /* Pasting into a graph of another type is refused. */
    KlyGraphType *other = kly_graph_type_register(e.reg, &(KlyGraphTypeDesc){ .name = "other" });
    KlyGraph *o = kly_graph_create(other);
    kly_log_set_stderr(false);
    KLY_EXPECT(!kly_graph_paste(o, kly_sb_str(&clip), kly_v2(0, 0), NULL));
    kly_log_set_stderr(true);
    kly_graph_destroy(o);
    kly_vec_free(&fresh);
    kly_sb_free(&clip);
    kly_graph_destroy(g);
    kly_graph_destroy(h);
    env_free(&e);
}

KLY_TEST(graph_groups_and_comments) {
    Env e = env_make();
    KlyGraph *g = kly_graph_create(e.math);
    KlyGraphId a = add_const(g, 1, 0), b = add_const(g, 2, 100), c = add_const(g, 3, 200);
    KlyGraphId members[] = { a, b };
    KlyGraphId grp = kly_graph_add_group(g, "Pair", 0xff0000ffu, kly_v2(-10, -10), kly_v2(200, 50), members, 2);
    KLY_EXPECT(kly_graph_move_group(g, grp, kly_v2(5, 5)));
    KlyGraphNode n;
    kly_graph_node(g, b, &n);
    KLY_EXPECT_NEAR(n.pos.x, 105, 0);
    kly_graph_node(g, c, &n);
    KLY_EXPECT_NEAR(n.pos.x, 200, 0); /* not a member */
    KlyGraphGroup gr;
    KLY_REQUIRE(kly_graph_group(g, grp, &gr));
    KLY_EXPECT_NEAR(gr.pos.x, -5, 0);
    KLY_EXPECT(kly_graph_remove(g, grp));
    kly_graph_node(g, a, &n);
    KLY_EXPECT_EQ_U64(n.group, 0);
    KLY_EXPECT(kly_graph_undo(g));
    kly_graph_node(g, a, &n);
    KLY_EXPECT_EQ_U64(n.group, grp);
    KlyGraphId cm = kly_graph_add_comment(g, "note", kly_v2(1, 2), kly_v2(3, 4));
    KLY_EXPECT_EQ_INT(kly_graph_comment_count(g), 1);
    KLY_EXPECT_STR(kly_graph_comment_at(g, 0).text, "note");
    KLY_EXPECT(kly_graph_remove(g, cm));
    KLY_EXPECT_EQ_INT(kly_graph_comment_count(g), 0);
    KLY_EXPECT(!kly_graph_remove(g, 9999));
    kly_graph_destroy(g);
    env_free(&e);
}

/* Builds subgraph "Double": input x -> mul(b=2) -> output y. */
static KlyGraphId add_double_subgraph(KlyGraph *g) {
    KlyGraphId sid = kly_graph_add_subgraph(g, "Double");
    KlyGraph *s = kly_graph_subgraph(g, sid);
    KlyGraphId in = kly_graph_add_node(s, KLY_GRAPH_NODE_INPUT, kly_v2(0, 0));
    char xn[] = "x", yn[] = "y", ft[] = "f32";
    kly_graph_set_props(s, in, &(KlyGraphPort){ xn, ft });
    KlyGraphId mul = kly_graph_add_node(s, "math.mul", kly_v2(100, 0));
    kly_graph_set_props(s, mul, &(MathBin){ .in_b = 2 });
    KlyGraphId out = kly_graph_add_node(s, KLY_GRAPH_NODE_OUTPUT, kly_v2(200, 0));
    kly_graph_set_props(s, out, &(KlyGraphPort){ yn, ft });
    KLY_CHECK(kly_graph_connect(s, in, "value", mul, "a", NULL) == KLY_GRAPH_CONNECTED);
    KLY_CHECK(kly_graph_connect(s, mul, "result", out, "value", NULL) == KLY_GRAPH_CONNECTED);
    return sid;
}

KLY_TEST(graph_subgraphs_flatten_and_compile) {
    Env e = env_make();
    KlyGraph *g = kly_graph_create(e.math);
    KlyGraphId sid = add_double_subgraph(g);
    KlyGraphId p = kly_graph_add_node(g, "math.param", kly_v2(0, 0));
    char xn[] = "x";
    kly_graph_set_props(g, p, &(MathParam){ .name = xn });
    KlyGraphId i1 = kly_graph_add_node(g, KLY_GRAPH_NODE_SUBGRAPH, kly_v2(100, 0));
    KlyGraphId i2 = kly_graph_add_node(g, KLY_GRAPH_NODE_SUBGRAPH, kly_v2(200, 0));
    kly_graph_set_props(g, i1, &(KlyGraphSubgraphRef){ sid });
    kly_graph_set_props(g, i2, &(KlyGraphSubgraphRef){ sid });
    const KlyGraphPin *pins;
    KLY_REQUIRE(kly_graph_node_pins(g, i1, &pins) == 2); /* pins come from the ports */
    KLY_EXPECT_STR(pins[0].name, "x");
    KLY_EXPECT(pins[0].dir == KLY_GRAPH_PIN_IN);
    KLY_EXPECT_STR(pins[1].name, "y");
    KlyGraphId out = kly_graph_add_node(g, "math.output", kly_v2(300, 0));
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, p, "value", i1, "x", NULL), KLY_GRAPH_CONNECTED);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, i1, "y", i2, "x", NULL), KLY_GRAPH_CONNECTED);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, i2, "y", out, "value", NULL), KLY_GRAPH_CONNECTED);
    KlyGraph *flat = kly_graph_flatten(g, NULL);
    KLY_REQUIRE(flat);
    KLY_EXPECT_EQ_INT(kly_graph_node_count(flat), 4); /* param, two muls, output */
    uint32_t from_i1 = 0;
    for (uint32_t k = 0; k < kly_graph_node_count(flat); ++k) from_i1 += kly_graph_node_at(flat, k).origin == i1;
    KLY_EXPECT_EQ_INT(from_i1, 1);
    kly_graph_destroy(flat);
    KlyGraphCompiled c;
    KLY_REQUIRE(kly_graph_compile(g, &c));
    KLY_EXPECT_NEAR(math_eval(&c, "x", 3), 12, 0);
    /* Round trip with the subgraph. */
    char *text = save_str(g);
    KLY_EXPECT(strstr(text, "subgraph") != NULL);
    if (getenv("KLY_TEST_VERBOSE")) fputs(text, stderr);
    KlyGraph *h = kly_graph_load(e.reg, kly_str(text), NULL);
    KLY_REQUIRE(h);
    char *again = save_str(h);
    KLY_EXPECT_STR(again, text);
    KlyGraphCompiled c2;
    KLY_REQUIRE(kly_graph_compile(h, &c2));
    KLY_EXPECT_EQ_U64(c2.hash, c.hash);
    kly_graph_compiled_free(&c2);
    kly_graph_compiled_free(&c);
    kly_free(text);
    kly_free(again);
    kly_graph_destroy(h);
    kly_graph_destroy(g);
    env_free(&e);
}

KLY_TEST(graph_recursive_subgraph_rejected) {
    Env e = env_make();
    KlyGraph *g = kly_graph_create(e.math);
    KlyGraphId sid = add_double_subgraph(g);
    KlyGraph *s = kly_graph_subgraph(g, sid);
    KlyGraphId self = kly_graph_add_node(s, KLY_GRAPH_NODE_SUBGRAPH, kly_v2(0, 0));
    kly_graph_set_props(s, self, &(KlyGraphSubgraphRef){ sid });
    KlyGraphId missing = kly_graph_add_node(g, KLY_GRAPH_NODE_SUBGRAPH, kly_v2(0, 0));
    kly_graph_set_props(g, missing, &(KlyGraphSubgraphRef){ 4242 });
    kly_graph_add_node(g, "math.output", kly_v2(0, 0));
    KlyGraphDiagList d = { 0 };
    KLY_EXPECT_EQ_INT(kly_graph_validate(g, &d), 2);
    KLY_EXPECT_EQ_INT(kly_graph_diag_count(&d, 0, missing, KLY_GRAPH_ERROR), 1);
    KLY_EXPECT_EQ_INT(kly_graph_diag_count(&d, sid, self, KLY_GRAPH_ERROR), 1);
    KLY_EXPECT(kly_graph_flatten(g, NULL) == NULL);
    /* Undoing the subgraph's creation removes it from the root. */
    kly_vec_free(&d);
    KLY_EXPECT_EQ_INT(kly_graph_subgraph_count(g), 1);
    while (kly_graph_undo(g)) {}
    KLY_EXPECT_EQ_INT(kly_graph_subgraph_count(g), 0);
    kly_graph_destroy(g);
    env_free(&e);
}

static KlyGraphId port_node(KlyGraph *s, const char *type) {
    for (uint32_t k = 0; k < kly_graph_node_count(s); ++k)
        if (!strcmp(kly_graph_node_at(s, k).type, type)) return kly_graph_node_at(s, k).id;
    return 0;
}

static const char *pin_into(const KlyGraph *g, KlyGraphId to) {
    for (uint32_t k = 0; k < kly_graph_link_count(g); ++k)
        if (kly_graph_link_at(g, k).to == to) return kly_graph_link_at(g, k).to_pin;
    return NULL;
}

/* Renaming a subgraph's input or output keeps the wires on its instances
 * (they follow the pin, not its old name), through undo and redo too. */
KLY_TEST(graph_subgraph_port_rename_keeps_the_wires) {
    Env e = env_make();
    KlyGraph *g = kly_graph_create(e.math);
    KlyGraphId sid = add_double_subgraph(g);
    KlyGraph *s = kly_graph_subgraph(g, sid);
    KlyGraphId p = kly_graph_add_node(g, "math.param", kly_v2(0, 0));
    char xn[] = "x";
    kly_graph_set_props(g, p, &(MathParam){ .name = xn });
    KlyGraphId i1 = kly_graph_add_node(g, KLY_GRAPH_NODE_SUBGRAPH, kly_v2(100, 0));
    kly_graph_set_props(g, i1, &(KlyGraphSubgraphRef){ sid });
    KlyGraphId out = kly_graph_add_node(g, "math.output", kly_v2(300, 0));
    KLY_REQUIRE(kly_graph_connect(g, p, "value", i1, "x", NULL) == KLY_GRAPH_CONNECTED);
    KLY_REQUIRE(kly_graph_connect(g, i1, "y", out, "value", NULL) == KLY_GRAPH_CONNECTED);
    char amount[] = "amount", twice[] = "twice", ft[] = "f32";
    KLY_REQUIRE(kly_graph_set_props(s, port_node(s, KLY_GRAPH_NODE_INPUT), &(KlyGraphPort){ amount, ft }));
    KLY_REQUIRE(kly_graph_set_props(s, port_node(s, KLY_GRAPH_NODE_OUTPUT), &(KlyGraphPort){ twice, ft }));
    KLY_EXPECT_STR(pin_into(g, i1), "amount");
    const char *from_pin = NULL;
    KLY_EXPECT_EQ_U64(kly_graph_input_source(g, out, "value", &from_pin), i1);
    KLY_EXPECT_STR(from_pin, "twice");
    KlyGraphDiagList d = { 0 };
    KLY_EXPECT_EQ_INT(kly_graph_validate(g, &d), 0);
    KlyGraphCompiled c;
    KLY_REQUIRE(kly_graph_compile(g, &c));
    KLY_EXPECT_NEAR(math_eval(&c, "x", 3), 6, 0);
    kly_graph_compiled_free(&c);
    /* undo in the subgraph: the wires go back with the name */
    KLY_REQUIRE(kly_graph_undo(s));
    KLY_REQUIRE(kly_graph_undo(s));
    KLY_EXPECT_STR(pin_into(g, i1), "x");
    KLY_EXPECT_EQ_INT(kly_graph_validate(g, &d), 0);
    KLY_REQUIRE(kly_graph_redo(s));
    KLY_EXPECT_STR(pin_into(g, i1), "amount");
    kly_vec_free(&d);
    kly_graph_destroy(g);
    env_free(&e);
}

/* A wire deleted from an instance, then the port renamed, then the
 * deletion undone: the wire comes back on the port's new name (the undo
 * stack's copy follows the rename as the live wires do), and undoing the
 * rename takes it back to the old one. */
KLY_TEST(graph_subgraph_port_rename_follows_deleted_wires) {
    Env e = env_make();
    KlyGraph *g = kly_graph_create(e.math);
    KlyGraphId sid = add_double_subgraph(g);
    KlyGraph *s = kly_graph_subgraph(g, sid);
    KlyGraphId p = kly_graph_add_node(g, "math.param", kly_v2(0, 0));
    char xn[] = "x";
    kly_graph_set_props(g, p, &(MathParam){ .name = xn });
    KlyGraphId i1 = kly_graph_add_node(g, KLY_GRAPH_NODE_SUBGRAPH, kly_v2(100, 0));
    kly_graph_set_props(g, i1, &(KlyGraphSubgraphRef){ sid });
    KlyGraphId out = kly_graph_add_node(g, "math.output", kly_v2(300, 0));
    KLY_REQUIRE(kly_graph_connect(g, p, "value", i1, "x", NULL) == KLY_GRAPH_CONNECTED);
    KLY_REQUIRE(kly_graph_connect(g, i1, "y", out, "value", NULL) == KLY_GRAPH_CONNECTED);
    KlyGraphId wire = 0;
    for (uint32_t k = 0; k < kly_graph_link_count(g); ++k)
        if (kly_graph_link_at(g, k).to == i1) wire = kly_graph_link_at(g, k).id;
    KLY_REQUIRE(wire != 0);
    KLY_REQUIRE(kly_graph_remove(g, wire));
    KLY_EXPECT(pin_into(g, i1) == NULL);
    char amount[] = "amount", ft[] = "f32";
    KLY_REQUIRE(kly_graph_set_props(s, port_node(s, KLY_GRAPH_NODE_INPUT), &(KlyGraphPort){ amount, ft }));
    KLY_REQUIRE(kly_graph_undo(g)); /* the deletion */
    KLY_EXPECT_STR(pin_into(g, i1), "amount");
    KlyGraphDiagList d = { 0 };
    KLY_EXPECT_EQ_INT(kly_graph_validate(g, &d), 0);
    KlyGraphCompiled c;
    KLY_REQUIRE(kly_graph_compile(g, &c));
    KLY_EXPECT_NEAR(math_eval(&c, "x", 3), 6, 0);
    kly_graph_compiled_free(&c);
    /* redo the deletion, undo the rename, undo the deletion: the old name */
    KLY_REQUIRE(kly_graph_redo(g));
    KLY_REQUIRE(kly_graph_undo(s));
    KLY_REQUIRE(kly_graph_undo(g));
    KLY_EXPECT_STR(pin_into(g, i1), "x");
    KLY_EXPECT_EQ_INT(kly_graph_validate(g, &d), 0);
    kly_vec_free(&d);
    kly_graph_destroy(g);
    env_free(&e);
}

/* Subgraph i instantiates subgraph i+1 `fanout` times. */
static void add_subgraph_chain(KlyGraph *g, KlyGraphId *sids, uint32_t n, uint32_t fanout) {
    for (uint32_t i = 0; i < n; ++i) sids[i] = kly_graph_add_subgraph(g, "Level");
    for (uint32_t i = 0; i + 1 < n; ++i) {
        KlyGraph *s = kly_graph_subgraph(g, sids[i]);
        for (uint32_t k = 0; k < fanout; ++k) {
            KlyGraphId inst = kly_graph_add_node(s, KLY_GRAPH_NODE_SUBGRAPH, kly_v2(0, 0));
            kly_graph_set_props(s, inst, &(KlyGraphSubgraphRef){ sids[i + 1] });
        }
    }
    KlyGraphId top = kly_graph_add_node(g, KLY_GRAPH_NODE_SUBGRAPH, kly_v2(0, 0));
    kly_graph_set_props(g, top, &(KlyGraphSubgraphRef){ sids[0] });
    kly_graph_add_node(g, "math.output", kly_v2(0, 0)); /* the math type wants one */
}

/* Deep nesting is not recursion, and a subgraph referenced many times is
 * checked once (the old walk was exponential in the nesting depth). */
KLY_TEST(graph_subgraph_recursion_check_is_linear) {
    Env e = env_make();
    KlyGraph *g = kly_graph_create(e.math);
    KlyGraphId deep[80];
    add_subgraph_chain(g, deep, 80, 1);
    KlyGraphDiagList d = { 0 };
    KLY_EXPECT_EQ_INT(kly_graph_validate(g, &d), 0);
    KlyGraph *flat = kly_graph_flatten(g, NULL);
    KLY_EXPECT(flat != NULL);
    if (flat) kly_graph_destroy(flat);
    kly_vec_free(&d);
    kly_graph_destroy(g);

    /* 48 levels with two instances each: 2^48 paths. */
    g = kly_graph_create(e.math);
    KlyGraphId wide[48];
    add_subgraph_chain(g, wide, 48, 2);
    KLY_EXPECT_EQ_INT(kly_graph_validate(g, &d), 0);
    kly_vec_free(&d);
    /* Close a cycle 47 -> 40: the instances of 40..47 and the two in 39
     * (which reference a recursive subgraph) are reported. */
    KlyGraph *last = kly_graph_subgraph(g, wide[47]);
    KlyGraphId back = kly_graph_add_node(last, KLY_GRAPH_NODE_SUBGRAPH, kly_v2(0, 0));
    kly_graph_set_props(last, back, &(KlyGraphSubgraphRef){ wide[40] });
    KLY_EXPECT_EQ_INT(kly_graph_validate(g, &d), 2 * 8 + 1);
    KLY_EXPECT_EQ_INT(kly_graph_diag_count(&d, wide[47], back, KLY_GRAPH_ERROR), 1);
    KLY_EXPECT(kly_graph_flatten(g, NULL) == NULL);
    kly_vec_free(&d);
    kly_graph_destroy(g);
    env_free(&e);
}

/* Ids are unique across the root, its subgraphs and the subgraph ids. */
KLY_TEST(graph_load_rejects_ids_repeated_across_subgraphs) {
    Env e = env_make();
    const char *text = "graph type=\"math\" version=1 next-id=10 {\n"
                       "    node 1 \"math.const\" x=0.0 y=0.0\n"
                       "    node 2 \"math.const\" x=0.0 y=0.0\n"
                       "    subgraph 2 \"Clash\" {\n"
                       "    }\n"
                       "    subgraph 3 \"Inner\" {\n"
                       "        node 1 \"math.const\" x=0.0 y=0.0\n"
                       "        node 4 \"math.const\" x=0.0 y=0.0\n"
                       "        node 3 \"math.const\" x=0.0 y=0.0\n"
                       "    }\n"
                       "}\n";
    KlyStrBuf errors = { 0 };
    KlyGraph *g = kly_graph_load(e.reg, kly_str(text), &errors);
    KLY_REQUIRE(g);
    KLY_EXPECT(strstr(kly_sb_cstr(&errors), "duplicate subgraph id 2") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&errors), "duplicate id 1 dropped") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&errors), "duplicate id 3 dropped") != NULL);
    KLY_EXPECT_EQ_INT(kly_graph_node_count(g), 2);
    KLY_REQUIRE(kly_graph_subgraph_count(g) == 1);
    KlyGraph *inner = kly_graph_subgraph(g, 3);
    KLY_REQUIRE(inner);
    KLY_EXPECT_EQ_INT(kly_graph_node_count(inner), 1);
    kly_sb_free(&errors);
    kly_graph_destroy(g);
    env_free(&e);
}

KLY_TEST(graph_cycles_allowed_when_type_says_so) {
    Env e = env_make();
    KlyGraphType *fsm = kly_graph_type_register(e.reg, &(KlyGraphTypeDesc){ .name = "fsm", .allow_cycles = true });
    static const KlyGraphPin pins[] = { { .name = "enter", .type = "flow", .dir = KLY_GRAPH_PIN_IN, .multi = true },
                                        { .name = "next", .type = "flow", .dir = KLY_GRAPH_PIN_OUT } };
    KLY_REQUIRE(kly_graph_type_add_pin_type(fsm, "flow", 0xffffffffu));
    KLY_REQUIRE(kly_graph_type_add_node(fsm, &(KlyGraphNodeTypeDesc){ .name = "state", .pins = pins, .pin_count = 2 }));
    KlyGraph *g = kly_graph_create(fsm);
    KlyGraphId a = kly_graph_add_node(g, "state", kly_v2(0, 0)), b = kly_graph_add_node(g, "state", kly_v2(0, 0));
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, a, "next", b, "enter", NULL), KLY_GRAPH_CONNECTED);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, b, "next", a, "enter", NULL), KLY_GRAPH_CONNECTED);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, b, "next", b, "enter", NULL), KLY_GRAPH_CONNECTED);
    KlyGraphDiagList d = { 0 };
    KLY_EXPECT_EQ_INT(kly_graph_validate(g, &d), 0);
    kly_vec_free(&d);
    kly_graph_destroy(g);
    env_free(&e);
}

KLY_TEST(graph_registry_remove_module) {
    Env e = env_make();
    KlyGraphType *t = kly_graph_type_register(e.reg, &(KlyGraphTypeDesc){ .name = "quest", .module = 7 });
    KLY_REQUIRE(t);
    KlyGraph *g = kly_graph_create(t);
    kly_log_set_stderr(false);
    KLY_EXPECT_EQ_INT(kly_graph_registry_remove_module(e.reg, 7), 0); /* a graph is open */
    kly_log_set_stderr(true);
    kly_graph_destroy(g);
    KLY_EXPECT_EQ_INT(kly_graph_registry_remove_module(e.reg, 7), 1);
    KLY_EXPECT(kly_graph_type_find(e.reg, "quest") == NULL);
    KLY_EXPECT(kly_graph_type_find(e.reg, "math") != NULL);
    env_free(&e);
}

KLY_TEST(graph_live_debug_reports) {
    KlyGraphDebug *d = kly_graph_debug_create();
    KlyGraphDebugReport reps[] = {
        { .frame = 10, .node = 3 },
        { .frame = 10, .node = 3, .pin = "result", .value = { .kind = KLY_GRAPH_VALUE_FLOAT, .f = { 1.5f } } },
        { .frame = 12, .node = 5 },
        { .frame = 12, .node = 5, .pin = "count", .value = { .kind = KLY_GRAPH_VALUE_INT, .i = -42 } },
        { .frame = 11, .node = 3, .pin = "result", .value = { .kind = KLY_GRAPH_VALUE_FLOAT, .f = { 2.5f } } },
        { .frame = 9, .node = 3, .pin = "result", .value = { .kind = KLY_GRAPH_VALUE_FLOAT, .f = { 9.0f } } },
    };
    KlyBinWriter w = { 0 };
    kly_graph_debug_encode(reps, KLY_ARRAY_COUNT(reps), &w);
    KLY_REQUIRE(kly_graph_debug_decode(d, w.bytes.data, w.bytes.len));
    KLY_EXPECT_EQ_U64(kly_graph_debug_frame(d), 12);
    KLY_EXPECT(kly_graph_debug_active(d, 5, 0));
    KLY_EXPECT(!kly_graph_debug_active(d, 3, 1));
    KLY_EXPECT(kly_graph_debug_active(d, 3, 2));
    KLY_EXPECT(!kly_graph_debug_active(d, 77, 100));
    KLY_EXPECT_EQ_U64(kly_graph_debug_hits(d, 3), 1);
    KlyGraphValue v;
    KLY_REQUIRE(kly_graph_debug_pin(d, 3, "result", &v));
    KLY_EXPECT_NEAR(v.f[0], 2.5, 0); /* the stale frame-9 report is ignored */
    KLY_REQUIRE(kly_graph_debug_pin(d, 5, "count", &v));
    KLY_EXPECT_EQ_INT(v.i, -42);
    KLY_EXPECT(!kly_graph_debug_pin(d, 5, "nope", &v));
    /* Truncated or foreign data is rejected. */
    KLY_EXPECT(!kly_graph_debug_decode(d, w.bytes.data, w.bytes.len - 3));
    KLY_EXPECT(!kly_graph_debug_decode(d, "junkjunk", 8));
    kly_graph_debug_clear(d);
    KLY_EXPECT_EQ_U64(kly_graph_debug_hits(d, 3), 0);
    kly_bin_free(&w);
    kly_graph_debug_destroy(d);
}
