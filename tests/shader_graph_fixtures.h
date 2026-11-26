/* Shader graphs built through the graph API for the shader graph suites
 * (test_shader_graph.c, test_shader_graph_render.c, test_editor_shader.c).
 * Node props are reflected structs built at registration, so values are
 * set by field name through the type registry. */
#ifndef KLY_SHADER_GRAPH_FIXTURES_H
#define KLY_SHADER_GRAPH_FIXTURES_H

#include "kly/graph.h"
#include "kly/mem.h"
#include "kly/reflect.h"
#include "kly/shader_graph.h"

#include <stdio.h>
#include <string.h>

typedef struct SgEnv {
    KlyTypeRegistry *types;
    KlyGraphRegistry *reg;
    const KlyGraphType *type;
} SgEnv;

static inline SgEnv sg_env(void) {
    SgEnv e;
    e.types = kly_types_create();
    e.reg = kly_graph_registry_create(e.types);
    e.type = kly_shader_graph_register(e.reg);
    return e;
}

static inline void sg_env_free(SgEnv *e) {
    kly_graph_registry_destroy(e->reg);
    kly_types_destroy(e->types);
}

/* Sets one props field of a node: numbers (floats, vectors, ints, bools,
 * enums, asset GUIDs) from v[0..n), or a string. */
static inline bool sg_set(const SgEnv *e, KlyGraph *g, KlyGraphId node, const char *field, const float *v, uint32_t n,
                          const char *s) {
    KlyGraphNode nd;
    if (!kly_graph_node(g, node, &nd) || !nd.props_type) return false;
    const KlyTypeDesc *td = kly_types_get(e->types, nd.props_type);
    const KlyFieldDesc *f = NULL;
    for (uint32_t i = 0; td && i < td->field_count; i++)
        if (strcmp(td->fields[i].name, field) == 0) f = &td->fields[i];
    if (!f) return false;
    uint8_t *buf = kly_alloc(td->size);
    kly_value_init(e->types, nd.props_type, buf, 1);
    kly_value_copy(e->types, nd.props_type, buf, nd.props, 1);
    uint8_t *p = buf + f->offset;
    const KlyTypeDesc *ft = kly_types_get(e->types, f->type);
    switch (f->type) {
    case KLY_TYPE_F32: *(float *)p = v[0]; break;
    case KLY_TYPE_VEC2:
    case KLY_TYPE_VEC3:
    case KLY_TYPE_VEC4: memcpy(p, v, sizeof(float) * n); break;
    case KLY_TYPE_BOOL: *(bool *)p = v[0] != 0; break;
    case KLY_TYPE_I32: *(int32_t *)p = (int32_t)v[0]; break;
    case KLY_TYPE_ASSET: *(uint64_t *)p = (uint64_t)v[0]; break;
    case KLY_TYPE_STRING:
        kly_free(*(char **)p);
        *(char **)p = kly_strdup(s ? s : "");
        break;
    default:
        if (ft && ft->kind == KLY_KIND_ENUM) *(int32_t *)p = (int32_t)v[0];
        break;
    }
    bool ok = kly_graph_set_props(g, node, buf);
    kly_value_fini(e->types, nd.props_type, buf, 1);
    kly_free(buf);
    return ok;
}

static inline bool sg_setf(const SgEnv *e, KlyGraph *g, KlyGraphId node, const char *field, float a) {
    return sg_set(e, g, node, field, &a, 1, NULL);
}
static inline bool sg_set4(const SgEnv *e, KlyGraph *g, KlyGraphId node, const char *field, float a, float b, float c, float d) {
    float v[4] = { a, b, c, d };
    return sg_set(e, g, node, field, v, 4, NULL);
}
static inline bool sg_set3(const SgEnv *e, KlyGraph *g, KlyGraphId node, const char *field, float a, float b, float c) {
    float v[3] = { a, b, c };
    return sg_set(e, g, node, field, v, 3, NULL);
}
static inline bool sg_sets(const SgEnv *e, KlyGraph *g, KlyGraphId node, const char *field, const char *s) {
    return sg_set(e, g, node, field, NULL, 0, s);
}

static inline KlyGraphId sg_add(KlyGraph *g, const char *type, float x, float y) {
    return kly_graph_add_node(g, type, kly_v2(x, y));
}

static inline bool sg_link(KlyGraph *g, KlyGraphId a, const char *ap, KlyGraphId b, const char *bp) {
    KlyGraphConnectResult r = kly_graph_connect(g, a, ap, b, bp, NULL);
    return r == KLY_GRAPH_CONNECTED || r == KLY_GRAPH_CONNECTED_CONVERTED;
}

/* A PBR material equivalent to built-in factors: constant colour,
 * metallic, roughness, emissive through the output node. */
static inline KlyGraph *sg_graph_pbr_constant(const SgEnv *e, const float base[4], float metallic, float roughness) {
    KlyGraph *g = kly_graph_create(e->type);
    KlyGraphId out = sg_add(g, "output.pbr", 400, 0);
    KlyGraphId c = sg_add(g, "const.color", 0, 0);
    sg_set(e, g, c, "value", base, 4, NULL);
    sg_link(g, c, "out", out, "base_color");
    KlyGraphId m = sg_add(g, "const.float", 0, 100);
    sg_setf(e, g, m, "value", metallic);
    sg_link(g, m, "out", out, "metallic");
    sg_setf(e, g, out, "roughness", roughness);
    return g;
}

/* "Pond": parameters, gradient noise ripples on the normal, fresnel tint,
 * vertex waves from time (the example's water). */
static inline KlyGraph *sg_graph_pond(const SgEnv *e) {
    KlyGraph *g = kly_graph_create(e->type);
    KlyGraphId out = sg_add(g, "output.pbr", 900, 0);
    KlyGraphId deep = sg_add(g, "param.color", 0, 0);
    sg_sets(e, g, deep, "name", "deep_color");
    sg_sets(e, g, deep, "group", "Water");
    sg_set4(e, g, deep, "value", 0.02f, 0.12f, 0.16f, 1);
    KlyGraphId shallow = sg_add(g, "param.color", 0, 120);
    sg_sets(e, g, shallow, "name", "shallow_color");
    sg_sets(e, g, shallow, "group", "Water");
    sg_set4(e, g, shallow, "value", 0.1f, 0.45f, 0.5f, 1);
    KlyGraphId fres = sg_add(g, "util.fresnel", 200, 60);
    sg_setf(e, g, fres, "power", 3);
    KlyGraphId mix = sg_add(g, "math.lerp", 400, 0);
    sg_link(g, deep, "out", mix, "a");
    sg_link(g, shallow, "out", mix, "b");
    sg_link(g, fres, "out", mix, "t");
    sg_link(g, mix, "out", out, "base_color");
    KlyGraphId rough = sg_add(g, "const.float", 400, 200);
    sg_setf(e, g, rough, "value", 0.08f);
    sg_link(g, rough, "out", out, "roughness");
    /* ripples: two scrolling noise samples bend the normal */
    KlyGraphId time = sg_add(g, "input.time", 0, 300);
    KlyGraphId speed = sg_add(g, "param.float", 0, 400);
    sg_sets(e, g, speed, "name", "wave_speed");
    sg_sets(e, g, speed, "group", "Waves");
    sg_setf(e, g, speed, "value", 0.6f);
    sg_setf(e, g, speed, "max", 4);
    KlyGraphId t = sg_add(g, "math.multiply", 200, 300);
    sg_link(g, time, "time", t, "a");
    sg_link(g, speed, "out", t, "b");
    KlyGraphId uv = sg_add(g, "input.uv", 0, 500);
    KlyGraphId scroll = sg_add(g, "math.add", 400, 400);
    sg_link(g, uv, "uv", scroll, "a");
    sg_link(g, t, "out", scroll, "b");
    KlyGraphId n1 = sg_add(g, "noise.gradient", 600, 400);
    sg_setf(e, g, n1, "scale", 6);
    sg_link(g, scroll, "out", n1, "uv");
    KlyGraphId nx = sg_add(g, "math.remap", 700, 400);
    sg_link(g, n1, "out", nx, "in");
    sg_set4(e, g, nx, "out_min", -0.25f, -0.25f, -0.25f, -0.25f);
    sg_set4(e, g, nx, "out_max", 0.25f, 0.25f, 0.25f, 0.25f);
    KlyGraphId nrm = sg_add(g, "math.combine", 800, 400);
    sg_link(g, nx, "out", nrm, "x");
    sg_link(g, nx, "out", nrm, "y");
    sg_setf(e, g, nrm, "z", 1);
    sg_link(g, nrm, "xyz", out, "normal");
    /* vertex waves: object-space y from a sine of x and time */
    KlyGraphId pos = sg_add(g, "input.position", 0, 700);
    sg_setf(e, g, pos, "space", 0);
    KlyGraphId split = sg_add(g, "math.split", 200, 700);
    sg_link(g, pos, "position", split, "in");
    KlyGraphId phase = sg_add(g, "math.add", 400, 700);
    sg_link(g, split, "x", phase, "a");
    sg_link(g, t, "out", phase, "b");
    KlyGraphId wave = sg_add(g, "math.sin", 500, 700);
    sg_link(g, phase, "out", wave, "in");
    KlyGraphId amp = sg_add(g, "param.float", 500, 800);
    sg_sets(e, g, amp, "name", "wave_height");
    sg_sets(e, g, amp, "group", "Waves");
    sg_setf(e, g, amp, "value", 0.03f);
    KlyGraphId h = sg_add(g, "math.multiply", 600, 700);
    sg_link(g, wave, "out", h, "a");
    sg_link(g, amp, "out", h, "b");
    KlyGraphId off = sg_add(g, "math.combine", 700, 700);
    sg_link(g, h, "out", off, "y");
    sg_setf(e, g, off, "w", 0);
    sg_link(g, off, "xyz", out, "vertex_offset");
    return g;
}

/* "Portal frame": unlit emissive bands scrolling with time, a rim, a
 * subgraph (pulse) and a custom Slang node. */
static inline KlyGraph *sg_graph_portal(const SgEnv *e) {
    KlyGraph *g = kly_graph_create(e->type);
    /* subgraph: pulse(t, rate) = 0.5 + 0.5 * sin(t * rate) */
    KlyGraphId sid = kly_graph_add_subgraph(g, "pulse");
    KlyGraph *sg = kly_graph_subgraph(g, sid);
    KlyGraphId pin_t = sg_add(sg, KLY_GRAPH_NODE_INPUT, 0, 0);
    KlyGraphPort pt = { "t", "float" };
    kly_graph_set_props(sg, pin_t, &pt);
    KlyGraphId pin_r = sg_add(sg, KLY_GRAPH_NODE_INPUT, 0, 100);
    KlyGraphPort pr = { "rate", "float" };
    kly_graph_set_props(sg, pin_r, &pr);
    KlyGraphId mul = sg_add(sg, "math.multiply", 200, 0);
    sg_link(sg, pin_t, "value", mul, "a");
    sg_link(sg, pin_r, "value", mul, "b");
    KlyGraphId s = sg_add(sg, "math.sin", 300, 0);
    sg_link(sg, mul, "out", s, "in");
    KlyGraphId half = sg_add(sg, "math.remap", 400, 0);
    sg_link(sg, s, "out", half, "in");
    sg_set4(e, sg, half, "in_min", -1, -1, -1, -1);
    KlyGraphId pout = sg_add(sg, KLY_GRAPH_NODE_OUTPUT, 600, 0);
    KlyGraphPort po = { "value", "float" };
    kly_graph_set_props(sg, pout, &po);
    sg_link(sg, half, "out", pout, "value");
    /* main graph */
    KlyGraphId out = sg_add(g, "output.unlit", 900, 0);
    KlyGraphId glow = sg_add(g, "param.color", 0, 0);
    sg_sets(e, g, glow, "name", "glow");
    sg_set4(e, g, glow, "value", 0.4f, 0.8f, 2.5f, 1);
    KlyGraphId time = sg_add(g, "input.time", 0, 200);
    KlyGraphId inst = sg_add(g, KLY_GRAPH_NODE_SUBGRAPH, 200, 200);
    KlyGraphSubgraphRef ref = { sid };
    kly_graph_set_props(g, inst, &ref);
    sg_link(g, time, "time", inst, "t");
    KlyGraphId rate = sg_add(g, "const.float", 0, 300);
    sg_setf(e, g, rate, "value", 3);
    sg_link(g, rate, "out", inst, "rate");
    /* custom: bands = frac(uv.y * 8 - t) */
    KlyGraphId cust = sg_add(g, "custom.slang", 200, 400);
    sg_sets(e, g, cust, "inputs", "float2 uv, float t");
    sg_sets(e, g, cust, "outputs", "float bands");
    sg_sets(e, g, cust, "code", "float f = frac(uv.y * 8.0 - t);\nbands = smoothstep(0.0, 0.2, f) * (1.0 - smoothstep(0.5, 0.7, f));");
    KlyGraphId uv = sg_add(g, "input.uv", 0, 400);
    sg_link(g, uv, "uv", cust, "uv");
    sg_link(g, time, "time", cust, "t");
    KlyGraphId k = sg_add(g, "math.multiply", 400, 300);
    sg_link(g, inst, "value", k, "a");
    sg_link(g, cust, "bands", k, "b");
    KlyGraphId c = sg_add(g, "math.multiply", 600, 100);
    sg_link(g, glow, "out", c, "a");
    sg_link(g, k, "out", c, "b");
    sg_link(g, c, "out", out, "color");
    /* dead: never reaches the output */
    KlyGraphId dead = sg_add(g, "noise.voronoi", 0, 700);
    KLY_UNUSED(dead);
    return g;
}

/* Toon output with wrap, bands and a ramp parameter; masked alpha from a
 * checker (alpha clip). */
static inline KlyGraph *sg_graph_toon(const SgEnv *e) {
    KlyGraph *g = kly_graph_create(e->type);
    KlyGraphId out = sg_add(g, "output.toon", 600, 0);
    sg_setf(e, g, out, "blend", 1); /* masked */
    KlyGraphId col = sg_add(g, "param.color", 0, 0);
    sg_sets(e, g, col, "name", "tint");
    sg_set4(e, g, col, "value", 0.9f, 0.5f, 0.3f, 1);
    sg_link(g, col, "out", out, "base_color");
    KlyGraphId ramp = sg_add(g, "param.texture", 0, 100);
    sg_sets(e, g, ramp, "name", "ramp");
    sg_link(g, ramp, "out", out, "ramp");
    sg_setf(e, g, out, "bands", 3);
    sg_setf(e, g, out, "wrap", 0.4f);
    KlyGraphId chk = sg_add(g, "pattern.checker", 200, 200);
    sg_set4(e, g, chk, "color_a", 0, 0, 0, 0);
    sg_set4(e, g, chk, "color_b", 1, 1, 1, 1);
    KlyGraphId a = sg_add(g, "math.swizzle", 400, 200);
    sg_sets(e, g, a, "mask", "a");
    sg_link(g, chk, "out", a, "in");
    sg_link(g, a, "out", out, "alpha");
    /* constants that fold: (2 * 0.25) + 0.25 = 0.75 roughness */
    KlyGraphId c2 = sg_add(g, "const.float", 0, 300);
    sg_setf(e, g, c2, "value", 2);
    KlyGraphId mul = sg_add(g, "math.multiply", 200, 300);
    sg_link(g, c2, "out", mul, "a");
    sg_set4(e, g, mul, "b", 0.25f, 0.25f, 0.25f, 0.25f);
    KlyGraphId add = sg_add(g, "math.add", 300, 300);
    sg_link(g, mul, "out", add, "a");
    sg_set4(e, g, add, "b", 0.25f, 0.25f, 0.25f, 0.25f);
    sg_link(g, add, "out", out, "roughness");
    return g;
}

/* "Bump": a terrain layer lifted by 0.5 m plus value noise of the world
 * position times the "amp" parameter (static: physics follows it), plus,
 * when animated, a ripple of sin(time) * 0.25 (visual only); with
 * `texture`, the noise is also scaled by a texture sample (GPU only). */
static inline KlyGraph *sg_graph_bump(const SgEnv *e, bool animated, bool texture) {
    KlyGraph *g = kly_graph_create(e->type);
    KlyGraphId out = sg_add(g, "output.pbr", 900, 0);
    sg_set4(e, g, out, "base_color", 0.3f, 0.5f, 0.2f, 1);
    KlyGraphId pos = sg_add(g, "input.position", 0, 0);
    KlyGraphId noise = sg_add(g, "noise.value3", 150, 0);
    sg_setf(e, g, noise, "scale", 0.125f);
    sg_link(g, pos, "position", noise, "position");
    KlyGraphId amp = sg_add(g, "param.float", 150, 100);
    sg_sets(e, g, amp, "name", "amp");
    sg_setf(e, g, amp, "value", 1);
    sg_setf(e, g, amp, "max", 8);
    KlyGraphId mul = sg_add(g, "math.multiply", 300, 0);
    sg_link(g, noise, "out", mul, "a");
    sg_link(g, amp, "out", mul, "b");
    KlyGraphId src = mul;
    if (texture) {
        KlyGraphId tp = sg_add(g, "param.texture", 150, 200);
        sg_sets(e, g, tp, "name", "mask");
        KlyGraphId smp = sg_add(g, "texture.sample", 300, 200);
        sg_link(g, tp, "out", smp, "texture");
        KlyGraphId m2 = sg_add(g, "math.multiply", 400, 100);
        sg_link(g, mul, "out", m2, "a");
        sg_link(g, smp, "r", m2, "b");
        src = m2;
    }
    KlyGraphId lift = sg_add(g, "math.add", 500, 0);
    sg_link(g, src, "out", lift, "a");
    sg_set4(e, g, lift, "b", 0.5f, 0.5f, 0.5f, 0.5f);
    KlyGraphId comb = sg_add(g, "math.combine", 600, 0);
    sg_link(g, lift, "out", comb, "y");
    if (!animated) {
        sg_link(g, comb, "xyz", out, "vertex_offset");
        return g;
    }
    KlyGraphId time = sg_add(g, "input.time", 300, 300);
    KlyGraphId wave = sg_add(g, "math.multiply", 450, 300);
    sg_link(g, time, "sin", wave, "a");
    sg_set4(e, g, wave, "b", 0.25f, 0.25f, 0.25f, 0.25f);
    KlyGraphId comb2 = sg_add(g, "math.combine", 600, 300);
    sg_link(g, wave, "out", comb2, "y");
    KlyGraphId sum = sg_add(g, "math.add", 750, 100);
    sg_link(g, comb, "xyz", sum, "a");
    sg_link(g, comb2, "xyz", sum, "b");
    sg_link(g, sum, "out", out, "vertex_offset");
    return g;
}

#endif
