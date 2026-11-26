/* Static vertex offsets on the CPU: the part of a graph's vertex offset
 * that depends on neither time nor the view, compiled at generation into a
 * small program (KlyMaterialShaderData.offset_program) and evaluated by
 * kly_shader_graph_static_offset. Physics, foliage placement and HLOD
 * meshes of terrain layers use it, so it must be deterministic: only
 * correctly rounded IEEE operations (no libm transcendental, no FMA
 * contraction: the engine builds with -ffp-contract=off), evaluated in a
 * fixed order.
 *
 * Splitting. The offset's expression is split into addends at Add and
 * Subtract nodes (through reroutes and conversions): an addend that reads
 * time, the camera, the view direction or a camera-relative / view-space
 * input is animated (drawn by the GPU only); the others are static and
 * summed in graph order. When a static addend can't be evaluated on the
 * CPU (texture samples, custom code, matrices, libm functions, tangents),
 * there is no program at all and generation reports a warning on it.
 *
 * CPU-evaluable nodes: constants, float / vector / colour / bool
 * parameters (read from the material's parameter block), position and
 * normal in object or world space, UV sets, vertex colour, conversions,
 * swizzles, split / combine, the exact math ops (sg_op_exact), round,
 * fmod, rsqrt, reflect, value noise (2D and 3D), gradient noise 3D,
 * fractal noise 3D, Voronoi, checker, gradient ramp, blend modes,
 * hue / saturation, contrast, HSV conversions, rim, branch / compare /
 * logic; transcendental ops (sin, cos, pow, exp, log, ...) only at exact
 * points of constant inputs, as constant folding does. */
#include "sg_internal.h"

#include "kly/assets.h"

#include <math.h>

#define PROG_MAGIC 0x464f4753u /* "SGOF" */
#define PROG_VERSION 1u
#define INSTR_WORDS 21u
#define MAX_INSTRS 4096u

enum { OI_CONST, OI_INPUT, OI_PARAM, OI_CAST, OI_SWIZZLE, OI_OP, OI_KIND_COUNT };
enum { OIN_POS_OS, OIN_POS_WS, OIN_NORMAL_OS, OIN_NORMAL_WS, OIN_UV0, OIN_UV1, OIN_COLOR, OIN_COUNT };

/* One instruction; register i is instruction i's result (4 lanes). */
typedef struct OInstr {
    uint32_t kind, op, dim, k, nin;
    uint32_t arg;  /* INPUT: OIN_*; PARAM: word offset; CAST: source type; SWIZZLE: lanes (2 bits each); OP: mode */
    uint32_t type; /* result type (SG_T_*); PARAM: words */
    float c[4];    /* CONST: value; PARAM: default; OP: extra props */
    uint32_t src[SG_MAX_IN];
} OInstr;

enum { OF_DYN = 1, OF_GPU = 2 };

typedef struct OVal {
    uint32_t reg, t;
    uint32_t flags; /* OF_*: the value can't be used (reg is meaningless) */
} OVal;

typedef struct Oc {
    const KlyGraph *g;
    const KlyMaterialShaderData *sd;
    KlyVec(OInstr) code;
    KlyVec(OVal) vals;
    KlyMap memo; /* (node << 8 | output) -> index + 1 into vals */
    uint32_t depth;
    KlyGraphId culprit; /* first node that only the GPU evaluates */
} Oc;

static uint32_t dim_type(uint32_t dim) {
    return dim <= 1 ? SG_T_FLOAT : dim == 2 ? SG_T_VEC2 : dim == 3 ? SG_T_VEC3 : SG_T_VEC4;
}

static uint32_t emit(Oc *oc, OInstr in) {
    kly_vec_push(&oc->code, in);
    return oc->code.len - 1;
}

static OVal bad(Oc *oc, KlyGraphId node, uint32_t t, uint32_t flags) {
    if ((flags & OF_GPU) && !oc->culprit) oc->culprit = node;
    return (OVal){ 0, t, flags };
}

static OVal konst(Oc *oc, uint32_t t, const float *c) {
    OInstr in = { .kind = OI_CONST, .type = t };
    if (c) memcpy(in.c, c, sizeof in.c);
    return (OVal){ emit(oc, in), t, 0 };
}

static OVal input_val(Oc *oc, uint32_t which, uint32_t t) {
    return (OVal){ emit(oc, (OInstr){ .kind = OI_INPUT, .arg = which, .type = t }), t, 0 };
}

static OVal cast_val(Oc *oc, OVal v, uint32_t to) {
    if (v.flags || to == SG_T_DYN || v.t == to) return v.flags ? (OVal){ 0, to == SG_T_DYN ? v.t : to, v.flags } : v;
    OInstr in = { .kind = OI_CAST, .arg = v.t, .type = to, .nin = 1 };
    in.src[0] = v.reg;
    return (OVal){ emit(oc, in), to, 0 };
}

/* What a value of type `from` reads as `to` (pv_cast in sg_assets.c,
 * cast() in sg_codegen.c: splat floats, pad with 0 and alpha 1). */
static void cast_lanes(float *c, uint32_t from, uint32_t to) {
    if (to == SG_T_DYN || from == to) return;
    uint32_t n = from == SG_T_DYN ? 4 : sg_type_dim(from);
    if (n == 1 && sg_type_dim(to) > 1) {
        for (int i = 1; i < 4; i++) c[i] = c[0];
        if (to == SG_T_COLOR) c[3] = 1;
    } else if (n < sg_type_dim(to)) {
        for (uint32_t i = n; i < 4; i++) c[i] = i == 3 ? 1.0f : 0.0f;
    }
}

static bool cpu_op(uint32_t op) {
    if (sg_op_exact(op)) return true;
    switch (op) {
    case SG_OP_ROUND:
    case SG_OP_FMOD:
    case SG_OP_RSQRT:
    case SG_OP_REFLECT:
    case SG_OP_VALUE_NOISE:
    case SG_OP_VALUE_NOISE3:
    case SG_OP_GRADIENT_NOISE3:
    case SG_OP_VORONOI:
    case SG_OP_FBM3:
    case SG_OP_CHECKER:
    case SG_OP_RAMP:
    case SG_OP_HUE_SAT:
    case SG_OP_BLEND:
    case SG_OP_RIM:
    case SG_OP_RGB_HSV:
    case SG_OP_HSV_RGB: return true;
    default: return false;
    }
}

static OVal compile(Oc *oc, KlyGraphId node, const char *pin);

static OVal in_val(Oc *oc, const KlyGraphNode *n, const SgNodeDef *d, uint32_t k, bool *conn) {
    const char *sp = NULL;
    KlyGraphId src = kly_graph_input_source(oc->g, n->id, d->in[k].name, &sp);
    if (conn) *conn = src != 0;
    if (src) return compile(oc, src, sp);
    switch (d->in[k].def) {
    case SG_D_VALUE: {
        float c[4] = { 0 };
        sg_in_default(d, n->props, k, c);
        return konst(oc, d->in[k].type, c);
    }
    case SG_D_UV: return input_val(oc, OIN_UV0, SG_T_VEC2);
    case SG_D_POS_WS: return input_val(oc, OIN_POS_WS, SG_T_VEC3);
    case SG_D_NORMAL_WS: return input_val(oc, OIN_NORMAL_WS, SG_T_VEC3);
    case SG_D_VIEW_DIR: return bad(oc, n->id, SG_T_VEC3, OF_DYN);
    default: return bad(oc, n->id, d->in[k].type, OF_GPU);
    }
}

static OVal compile_input_node(Oc *oc, const KlyGraphNode *n, const SgNodeDef *d, uint32_t k) {
    const char *nm = d->name + 6;
    int64_t space = sg_node_prop_index(d, "space") >= 0 ? sg_prop_int(d, n->props, "space", 1) : 0;
    uint32_t t = d->out[k].type;
    if (strcmp(nm, "uv") == 0) return input_val(oc, sg_prop_int(d, n->props, "set", 0) == 1 ? OIN_UV1 : OIN_UV0, t);
    if (strcmp(nm, "vertex_color") == 0) return input_val(oc, OIN_COLOR, t);
    if (strcmp(nm, "position") == 0) {
        if (space == 0) return input_val(oc, OIN_POS_OS, t);
        if (space == 1) return input_val(oc, OIN_POS_WS, t);
        return bad(oc, n->id, t, OF_DYN); /* camera-relative, view space */
    }
    if (strcmp(nm, "normal") == 0) {
        if (space == 0) return input_val(oc, OIN_NORMAL_OS, t);
        if (space == 1 || space == 2) return input_val(oc, OIN_NORMAL_WS, t);
        return bad(oc, n->id, t, OF_DYN);
    }
    if (strcmp(nm, "time") == 0 || strcmp(nm, "camera") == 0 || strcmp(nm, "view_dir") == 0 ||
        strcmp(nm, "screen") == 0)
        return bad(oc, n->id, t, OF_DYN);
    if (strcmp(nm, "tangent") == 0 && space == 3) return bad(oc, n->id, t, OF_DYN);
    return bad(oc, n->id, t, OF_GPU);
}

static OVal compile_op(Oc *oc, const KlyGraphNode *n, const SgNodeDef *d, uint32_t k) {
    OVal ins[SG_MAX_IN];
    uint32_t dim = 0, flags = 0;
    bool color = false;
    for (uint32_t i = 0; i < d->nin; i++) {
        bool conn = false;
        ins[i] = in_val(oc, n, d, i, &conn);
        flags |= ins[i].flags;
        if (d->in[i].type == SG_T_DYN && conn) {
            uint32_t w = ins[i].t == SG_T_DYN ? 4 : sg_type_dim(ins[i].t);
            color = color || ins[i].t == SG_T_COLOR;
            if (w > dim) dim = w;
        }
    }
    if (!dim) dim = 1;
    uint32_t ot = d->out[k].type;
    if (ot == SG_T_DYN) ot = color && dim == 4 ? SG_T_COLOR : dim_type(dim);
    if (flags & OF_DYN) return (OVal){ 0, ot, OF_DYN };
    if (flags) return (OVal){ 0, ot, flags };
    OInstr in = { .kind = OI_OP, .op = d->op, .dim = dim, .k = k, .nin = d->nin, .type = ot };
    bool all_const = true;
    for (uint32_t i = 0; i < d->nin; i++) {
        uint32_t t = d->in[i].type == SG_T_DYN ? dim_type(dim) : d->in[i].type;
        OVal v = cast_val(oc, ins[i], t);
        in.src[i] = v.reg;
        all_const = all_const && oc->code.data[v.reg].kind == OI_CONST;
    }
    if (sg_node_prop_index(d, "mode") >= 0) in.arg = (uint32_t)sg_prop_int(d, n->props, "mode", 0);
    if (sg_node_prop_index(d, "op") >= 0) in.arg = (uint32_t)sg_prop_int(d, n->props, "op", 0);
    if (sg_node_prop_index(d, "octaves") >= 0) in.c[0] = (float)sg_prop_int(d, n->props, "octaves", 4);
    if (sg_node_prop_index(d, "pos0") >= 0) {
        static const char *pos[4] = { "pos0", "pos1", "pos2", "pos3" };
        for (int i = 0; i < 4; i++) in.c[i] = sg_prop_float(d, n->props, pos[i], 0);
    }
    if (cpu_op(d->op)) return (OVal){ emit(oc, in), ot, 0 };
    /* a transcendental op: only at its exact points of constant inputs */
    if (all_const) {
        SgEvalIn ei = { .dim = dim, .mode = in.arg };
        for (uint32_t i = 0; i < d->nin; i++) memcpy(ei.v[i], oc->code.data[in.src[i]].c, sizeof ei.v[i]);
        float r[SG_MAX_OUT][4];
        if (sg_eval_exact_special(d->op, &ei, r)) return konst(oc, ot, r[k]);
    }
    return bad(oc, n->id, ot, OF_GPU);
}

static OVal compile_node(Oc *oc, const KlyGraphNode *n, const SgNodeDef *d, uint32_t k) {
    uint32_t t = d->out[k].type;
    switch (d->kind) {
    case SG_K_CONST: {
        float c[4] = { 0 };
        if (strcmp(d->name, "const.pi") == 0) c[0] = 3.14159265f;
        else sg_prop_vec(d, n->props, "value", c);
        return konst(oc, t, c);
    }
    case SG_K_PARAM: {
        if (t == SG_T_TEX) return bad(oc, n->id, t, OF_GPU);
        float def[4] = { 0 };
        sg_prop_vec(d, n->props, "value", def);
        const KlyMaterialParam *p = kly_material_shader_param(oc->sd, sg_prop_str(d, n->props, "name"));
        if (!p || p->type == KLY_MPARAM_TEXTURE) return konst(oc, t, def);
        OInstr in = { .kind = OI_PARAM, .arg = p->offset, .type = kly_material_param_words(p->type) };
        memcpy(in.c, p->value, sizeof in.c);
        uint32_t r = emit(oc, in);
        /* the block's words as the node's type (bools are 0 / 1 floats) */
        OInstr c = { .kind = OI_CAST, .arg = in.type == 1 ? SG_T_FLOAT : SG_T_VEC4, .type = t, .nin = 1 };
        c.src[0] = r;
        return (OVal){ emit(oc, c), t, 0 };
    }
    case SG_K_CONV:
    case SG_K_REROUTE: {
        OVal v = in_val(oc, n, d, 0, NULL);
        return d->kind == SG_K_CONV ? cast_val(oc, v, d->out[0].type) : v;
    }
    case SG_K_SWIZZLE: {
        OVal v = cast_val(oc, in_val(oc, n, d, 0, NULL), SG_T_VEC4);
        const char *mask = sg_prop_str(d, n->props, "mask");
        size_t len = mask ? strlen(mask) : 0;
        uint32_t lanes = 0;
        for (size_t i = 0; i < len && i < 4; i++) {
            const char *p = mask[i] ? strchr("xyzwrgba", mask[i]) : NULL;
            if (!p) return bad(oc, n->id, SG_T_FLOAT, OF_GPU);
            lanes |= (uint32_t)((p - "xyzwrgba") & 3) << (2 * i);
        }
        if (len < 1 || len > 4) return bad(oc, n->id, SG_T_FLOAT, OF_GPU);
        uint32_t ot = dim_type((uint32_t)len);
        if (v.flags) return (OVal){ 0, ot, v.flags };
        OInstr in = { .kind = OI_SWIZZLE, .arg = lanes, .dim = (uint32_t)len, .type = ot, .nin = 1 };
        in.src[0] = v.reg;
        return (OVal){ emit(oc, in), ot, 0 };
    }
    case SG_K_GENERIC:
        if (strncmp(d->name, "input.", 6) == 0) return compile_input_node(oc, n, d, k);
        if (d->op) return compile_op(oc, n, d, k);
        return bad(oc, n->id, t == SG_T_DYN ? SG_T_VEC4 : t, OF_GPU);
    default: return bad(oc, n->id, t == SG_T_DYN ? SG_T_VEC4 : t, OF_GPU);
    }
}

static OVal compile(Oc *oc, KlyGraphId node, const char *pin) {
    KlyGraphNode n;
    if (!kly_graph_node(oc->g, node, &n) || !n.known || oc->depth > 256) return bad(oc, node, SG_T_VEC4, OF_GPU);
    if (strcmp(n.type, "graph.reroute") == 0) {
        const char *sp = NULL;
        KlyGraphId src = kly_graph_input_source(oc->g, n.id, "in", &sp);
        return src ? compile(oc, src, sp) : bad(oc, node, SG_T_VEC4, OF_GPU);
    }
    const SgNodeDef *d = sg_node_find(n.type);
    int k = d ? sg_node_out_index(d, pin) : -1;
    if (k < 0) return bad(oc, node, SG_T_VEC4, OF_GPU);
    uint64_t key = ((uint64_t)node << 8) | (uint32_t)k;
    uint64_t at = kly_map_get_or(&oc->memo, key, 0);
    if (at) return oc->vals.data[at - 1];
    oc->depth++;
    OVal v = compile_node(oc, &n, d, (uint32_t)k);
    oc->depth--;
    kly_vec_push(&oc->vals, v);
    kly_map_set(&oc->memo, key, oc->vals.len);
    return v;
}

/* ---- splitting into addends ---- */

typedef struct Terms {
    KlyVec(uint32_t) regs; /* static addends, cast to vec3 and signed */
    bool animated, gpu;
} Terms;

#define MAX_CHAIN 32

/* The resolved type of an Add / Subtract (the widest connected input). */
static uint32_t sum_type(Oc *oc, const KlyGraphNode *n, const SgNodeDef *d) {
    uint32_t dim = 0;
    bool color = false;
    for (uint32_t i = 0; i < d->nin; i++) {
        const char *sp = NULL;
        KlyGraphId src = kly_graph_input_source(oc->g, n->id, d->in[i].name, &sp);
        if (!src) continue;
        OVal v = compile(oc, src, sp);
        uint32_t w = v.t == SG_T_DYN ? 4 : sg_type_dim(v.t);
        color = color || v.t == SG_T_COLOR;
        if (w > dim) dim = w;
    }
    if (!dim) dim = 1;
    return color && dim == 4 ? SG_T_COLOR : dim_type(dim);
}

/* chain[0] is the outermost cast (to vec3), chain[nc - 1] the innermost. */
static void add_term(Oc *oc, OVal v, bool neg, const uint32_t *chain, uint32_t nc, Terms *out) {
    if (v.flags & OF_DYN) {
        out->animated = true;
        return;
    }
    if (v.flags) {
        out->gpu = true;
        return;
    }
    for (uint32_t i = nc; i-- > 0;) v = cast_val(oc, v, chain[i]);
    if (neg) {
        OInstr in = { .kind = OI_OP, .op = SG_OP_NEG, .dim = 3, .nin = 1, .type = SG_T_VEC3 };
        in.src[0] = v.reg;
        v.reg = emit(oc, in);
    }
    kly_vec_push(&out->regs, v.reg);
}

static void collect(Oc *oc, KlyGraphId node, const char *pin, bool neg, uint32_t *chain, uint32_t nc, Terms *out) {
    KlyGraphNode n;
    if (kly_graph_node(oc->g, node, &n) && n.known && nc < MAX_CHAIN && oc->depth < 256) {
        if (strcmp(n.type, "graph.reroute") == 0) {
            const char *sp = NULL;
            KlyGraphId src = kly_graph_input_source(oc->g, n.id, "in", &sp);
            if (src) {
                oc->depth++;
                collect(oc, src, sp, neg, chain, nc, out);
                oc->depth--;
                return;
            }
        }
        const SgNodeDef *d = sg_node_find(n.type);
        bool sum = d && (strcmp(d->name, "math.add") == 0 || strcmp(d->name, "math.subtract") == 0);
        if (d && (sum || d->kind == SG_K_CONV)) {
            chain[nc] = sum ? sum_type(oc, &n, d) : d->out[0].type;
            oc->depth++;
            for (uint32_t i = 0; i < (sum ? 2u : 1u); i++) {
                const char *sp = NULL;
                KlyGraphId src = kly_graph_input_source(oc->g, n.id, d->in[i].name, &sp);
                bool flip = sum && i == 1 && strcmp(d->name, "math.subtract") == 0;
                if (src) {
                    collect(oc, src, sp, neg != flip, chain, nc + 1, out);
                } else {
                    float c[4] = { 0 };
                    sg_in_default(d, n.props, i, c);
                    if (c[0] != 0 || c[1] != 0 || c[2] != 0 || c[3] != 0)
                        add_term(oc, konst(oc, d->in[i].type, c), neg != flip, chain, nc + 1, out);
                }
            }
            oc->depth--;
            return;
        }
    }
    add_term(oc, compile(oc, node, pin), neg, chain, nc, out);
}

/* ---- program words ---- */

typedef KlyVec(uint32_t) WordVec;

static void put_instr(WordVec *w, const OInstr *in) {
    kly_vec_push(w, in->kind);
    kly_vec_push(w, in->op);
    kly_vec_push(w, in->dim);
    kly_vec_push(w, in->k);
    kly_vec_push(w, in->nin);
    kly_vec_push(w, in->arg);
    kly_vec_push(w, in->type);
    for (int i = 0; i < 4; i++) {
        uint32_t b;
        memcpy(&b, &in->c[i], 4);
        kly_vec_push(w, b);
    }
    for (int i = 0; i < SG_MAX_IN; i++) kly_vec_push(w, in->src[i]);
}

static void get_instr(const uint32_t *p, OInstr *in) {
    in->kind = p[0], in->op = p[1], in->dim = p[2], in->k = p[3], in->nin = p[4], in->arg = p[5], in->type = p[6];
    memcpy(in->c, p + 7, 16);
    memcpy(in->src, p + 11, sizeof in->src);
}

/* Keeps the instructions the result needs, renumbered in order. */
static void emit_program(Oc *oc, uint32_t result, KlyMaterialShaderData *sd) {
    uint32_t n = oc->code.len;
    uint8_t *live = kly_calloc(n, 1);
    uint32_t *remap = KLY_NEW_ARRAY(uint32_t, n);
    live[result] = 1;
    for (uint32_t i = n; i-- > 0;) {
        if (!live[i]) continue;
        const OInstr *in = &oc->code.data[i];
        for (uint32_t s = 0; s < in->nin; s++) live[in->src[s]] = 1;
    }
    WordVec w = { 0 };
    kly_vec_push(&w, PROG_MAGIC);
    kly_vec_push(&w, PROG_VERSION);
    kly_vec_push(&w, 0); /* count */
    kly_vec_push(&w, 0); /* result */
    uint32_t count = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (!live[i]) continue;
        OInstr in = oc->code.data[i];
        for (uint32_t s = 0; s < in.nin; s++) in.src[s] = remap[in.src[s]];
        remap[i] = count++;
        put_instr(&w, &in);
    }
    w.data[2] = count;
    w.data[3] = remap[result];
    sd->offset_program = w.data;
    sd->offset_words = w.len;
    kly_free(live);
    kly_free(remap);
}

void sg_offset_compile(const KlyGraph *graph, KlyGraphId master, KlyMaterialShaderData *sd, KlyGraphDiagList *diags) {
    sd->offset_program = NULL;
    sd->offset_words = 0;
    sd->flags &= ~(uint32_t)(KLY_MATERIAL_SHADER_STATIC_OFFSET | KLY_MATERIAL_SHADER_ANIMATED_OFFSET |
                             KLY_MATERIAL_SHADER_GPU_OFFSET);
    if (!(sd->flags & KLY_MATERIAL_SHADER_VERTEX_OFFSET)) return;
    KlyGraphDiagList fd = { 0 };
    KlyGraph *flat = kly_graph_flatten(graph, &fd);
    kly_vec_free(&fd);
    if (!flat) return;
    /* the flattened graph keeps the root's node ids for its own nodes */
    Oc oc = { .g = flat, .sd = sd };
    Terms terms = { 0 };
    const char *sp = NULL;
    KlyGraphId src = kly_graph_input_source(flat, master, "vertex_offset", &sp);
    if (src) {
        uint32_t chain[MAX_CHAIN] = { SG_T_VEC3 };
        collect(&oc, src, sp, false, chain, 1, &terms);
    }
    if (terms.animated) sd->flags |= KLY_MATERIAL_SHADER_ANIMATED_OFFSET;
    if (terms.gpu) {
        sd->flags |= KLY_MATERIAL_SHADER_GPU_OFFSET;
        KlyGraphNode cn;
        KlyGraphId at = master;
        if (oc.culprit && kly_graph_node(flat, oc.culprit, &cn)) at = cn.origin ? cn.origin : cn.id;
        const SgNodeDef *cd = kly_graph_node(graph, at, &cn) ? sg_node_find(cn.type) : NULL;
        kly_graph_report(diags, graph, at, KLY_GRAPH_WARNING,
                         "the vertex offset's static part needs the GPU here (%s): terrain physics, foliage and HLODs "
                         "don't follow it",
                         cd ? cd->title : kly_graph_node(graph, at, &cn) ? cn.type : "a subgraph");
    } else if (terms.regs.len && oc.code.len <= MAX_INSTRS) {
        uint32_t r = terms.regs.data[0];
        for (uint32_t i = 1; i < terms.regs.len; i++) {
            OInstr in = { .kind = OI_OP, .op = SG_OP_ADD, .dim = 3, .nin = 2, .type = SG_T_VEC3 };
            in.src[0] = r;
            in.src[1] = terms.regs.data[i];
            r = emit(&oc, in);
        }
        emit_program(&oc, r, sd);
        sd->flags |= KLY_MATERIAL_SHADER_STATIC_OFFSET;
    }
    kly_vec_free(&terms.regs);
    kly_vec_free(&oc.code);
    kly_vec_free(&oc.vals);
    kly_map_free(&oc.memo);
    kly_graph_destroy(flat);
}

/* ---- evaluation ---- */

static bool program_valid(const uint32_t *p, uint32_t words, uint32_t *count, uint32_t *result) {
    if (!p || words < 4 || p[0] != PROG_MAGIC || p[1] != PROG_VERSION) return false;
    uint32_t n = p[2];
    if (!n || n > MAX_INSTRS || words != 4 + n * INSTR_WORDS || p[3] >= n) return false;
    for (uint32_t i = 0; i < n; i++) {
        OInstr in;
        get_instr(p + 4 + i * INSTR_WORDS, &in);
        if (in.kind >= OI_KIND_COUNT || in.nin > SG_MAX_IN || in.dim > 4 || in.k >= SG_MAX_OUT) return false;
        for (uint32_t s = 0; s < in.nin; s++)
            if (in.src[s] >= i) return false;
        if (in.kind == OI_INPUT && in.arg >= OIN_COUNT) return false;
        if (in.kind == OI_OP && !cpu_op(in.op)) return false;
        if ((in.kind == OI_CAST && (in.arg >= SG_T_COUNT || in.type >= SG_T_COUNT)) || (in.kind == OI_PARAM && in.type > 4))
            return false;
    }
    *count = n;
    *result = p[3];
    return true;
}

static void lanes3(float *dst, KlyVec3 v) { dst[0] = v.x, dst[1] = v.y, dst[2] = v.z, dst[3] = 0; }

bool kly_shader_graph_static_offset(const KlyMaterialShaderData *sh, const uint32_t *params, uint32_t param_words,
                                    const KlyShaderOffsetPoint *pts, uint32_t count, KlyVec3 *out) {
    uint32_t n, result;
    if (!sh || !(sh->flags & KLY_MATERIAL_SHADER_STATIC_OFFSET) || !program_valid(sh->offset_program, sh->offset_words, &n, &result))
        return false;
    OInstr *code = KLY_NEW_ARRAY(OInstr, n);
    for (uint32_t i = 0; i < n; i++) get_instr(sh->offset_program + 4 + i * INSTR_WORDS, &code[i]);
    float(*reg)[4] = kly_alloc(sizeof(float) * 4 * n);
    for (uint32_t pi = 0; pi < count; pi++) {
        const KlyShaderOffsetPoint *pt = &pts[pi];
        for (uint32_t i = 0; i < n; i++) {
            const OInstr *in = &code[i];
            float *r = reg[i];
            switch (in->kind) {
            case OI_CONST: memcpy(r, in->c, 16); break;
            case OI_INPUT:
                switch (in->arg) {
                case OIN_POS_OS: lanes3(r, pt->pos_os); break;
                case OIN_POS_WS: lanes3(r, pt->pos_ws); break;
                case OIN_NORMAL_OS: lanes3(r, pt->normal_os); break;
                case OIN_NORMAL_WS: lanes3(r, pt->normal_ws); break;
                case OIN_UV0: r[0] = pt->uv.x, r[1] = pt->uv.y, r[2] = r[3] = 0; break;
                case OIN_UV1: r[0] = pt->uv1.x, r[1] = pt->uv1.y, r[2] = r[3] = 0; break;
                default: r[0] = pt->color.x, r[1] = pt->color.y, r[2] = pt->color.z, r[3] = pt->color.w; break;
                }
                break;
            case OI_PARAM:
                memcpy(r, in->c, 16);
                if (params && in->arg + in->type <= param_words)
                    for (uint32_t w = 0; w < in->type; w++) memcpy(&r[w], &params[in->arg + w], 4);
                break;
            case OI_CAST:
                memcpy(r, reg[in->src[0]], 16);
                cast_lanes(r, in->arg, in->type);
                break;
            case OI_SWIZZLE: {
                const float *s = reg[in->src[0]];
                float t[4] = { 0 };
                for (uint32_t l = 0; l < in->dim; l++) t[l] = s[(in->arg >> (2 * l)) & 3];
                memcpy(r, t, 16);
                break;
            }
            default: {
                SgEvalIn ei = { .dim = in->dim, .mode = in->arg };
                for (uint32_t s = 0; s < in->nin; s++) memcpy(ei.v[s], reg[in->src[s]], 16);
                memcpy(ei.p, in->c, 16);
                float o[SG_MAX_OUT][4];
                sg_eval_op(in->op, &ei, o);
                memcpy(r, o[in->k], 16);
                break;
            }
            }
        }
        out[pi] = kly_v3(reg[result][0], reg[result][1], reg[result][2]);
    }
    kly_free(reg);
    kly_free(code);
    return true;
}

/* ---- terrain layers ---- */

typedef struct TerrainLayerOffset {
    KlyMaterialShaderData sh; /* program and flags only */
    uint32_t *params;
    uint32_t words;
} TerrainLayerOffset;

typedef struct TerrainOffsets {
    TerrainLayerOffset layers[KLY_TERRAIN_MAX_LAYERS];
} TerrainOffsets;

static void terrain_offsets_free(void *user) {
    TerrainOffsets *to = user;
    for (uint32_t l = 0; l < KLY_TERRAIN_MAX_LAYERS; l++) {
        kly_material_shader_free(&to->layers[l].sh);
        kly_free(to->layers[l].params);
    }
    kly_free(to);
}

static bool terrain_offsets_eval(void *user, uint32_t layer, const KlyTerrainOffsetPoint *pts, uint32_t count,
                                 KlyVec3 *out) {
    TerrainOffsets *to = user;
    if (layer >= KLY_TERRAIN_MAX_LAYERS) return false;
    const TerrainLayerOffset *lo = &to->layers[layer];
    if (!lo->sh.offset_program) return false;
    enum { BATCH = 256 };
    KlyShaderOffsetPoint sp[BATCH];
    for (uint32_t at = 0; at < count; at += BATCH) {
        uint32_t n = count - at < BATCH ? count - at : BATCH;
        for (uint32_t i = 0; i < n; i++) {
            const KlyTerrainOffsetPoint *p = &pts[at + i];
            /* what cs_terrain_offset gives the graph (object space = the tile's) */
            sp[i] = (KlyShaderOffsetPoint){ .pos_os = p->local, .pos_ws = p->world, .normal_os = p->normal,
                                            .normal_ws = p->normal, .uv = p->uv, .uv1 = p->uv, .color = kly_v4(1, 1, 1, 1) };
        }
        if (!kly_shader_graph_static_offset(&lo->sh, lo->params, lo->words, sp, n, out + at)) return false;
    }
    return true;
}

KlyTerrainOffsets *kly_shader_graph_terrain_offsets(const KlyTerrainSettings *s, KlyShaderGraphMaterialFn lookup,
                                                    void *user) {
    TerrainOffsets *to = KLY_NEW(TerrainOffsets);
    uint32_t layers = 0;
    uint64_t key = 0x6f666673ull;
    for (uint32_t l = 0; l < s->layer_count && l < KLY_TERRAIN_MAX_LAYERS; l++) {
        const KlyMaterialShaderData *sh = NULL;
        const KlyMaterialFile *mat = NULL;
        if (!s->layers[l].material || !lookup(user, s->layers[l].material, &sh, &mat) || !sh) continue;
        if (!(sh->flags & KLY_MATERIAL_SHADER_STATIC_OFFSET) || !sh->offset_program) continue;
        TerrainLayerOffset *lo = &to->layers[l];
        lo->sh.flags = sh->flags;
        lo->sh.offset_words = sh->offset_words;
        lo->sh.offset_program = KLY_NEW_ARRAY(uint32_t, sh->offset_words);
        memcpy(lo->sh.offset_program, sh->offset_program, sizeof(uint32_t) * sh->offset_words);
        lo->words = sh->param_words;
        lo->params = KLY_NEW_ARRAY(uint32_t, sh->param_words ? sh->param_words : 1);
        if (sh->param_words) kly_material_params_pack(sh, mat, NULL, NULL, lo->params);
        layers |= 1u << l;
        key = kly_hash_combine(key, l);
        key = kly_hash_combine(key, kly_hash_bytes(lo->sh.offset_program, sizeof(uint32_t) * lo->sh.offset_words, 0));
        key = kly_hash_combine(key, kly_hash_bytes(lo->params, sizeof(uint32_t) * lo->words, 0));
    }
    if (!layers) {
        terrain_offsets_free(to);
        return NULL;
    }
    return kly_terrain_offsets_create(&(KlyTerrainOffsetsDesc){
        .eval = terrain_offsets_eval, .user = to, .free_user = terrain_offsets_free, .layers = layers, .key = key });
}

/* Through the asset database's cooked .kmat and .kgraph files. */
typedef struct CookedMat {
    KlyMaterialFile file;
    KlyMaterialShaderData shader;
    bool have_file, have_shader;
} CookedMat;

static bool read_cooked(KlyAssetDb *db, uint64_t guid, uint32_t kind, KlyMaterialFile *file, KlyMaterialShaderData *sh) {
    KlyMappedFile f;
    if (!guid || !kly_assets_map(db, guid, &f)) return false;
    const void *payload;
    size_t size;
    bool ok = kly_cooked_data_view(f.data, f.size, kind, &payload, &size) &&
              (file ? kly_material_file_read(file, (KlyStr){ payload, size }, NULL) : kly_material_shader_read(payload, size, sh));
    kly_cooked_unmap(&f);
    return ok;
}

static bool cooked_material(void *user, uint64_t kmat, const KlyMaterialShaderData **shader, const KlyMaterialFile **material) {
    void **u = user;
    KlyAssetDb *db = u[0];
    CookedMat *m = u[1];
    /* the previous layer's data was copied already */
    kly_material_file_free(&m->file);
    kly_material_shader_free(&m->shader);
    memset(m, 0, sizeof *m);
    kly_material_file_init(&m->file);
    m->have_file = read_cooked(db, kmat, KLY_COOKED_MATERIAL_KIND, &m->file, NULL);
    m->have_shader = m->have_file && read_cooked(db, m->file.shader, KLY_COOKED_SHADER_KIND, NULL, &m->shader);
    if (!m->have_shader) {
        kly_log_warn("terrain: layer material %llu isn't cooked: physics ignores its vertex offset", (unsigned long long)kmat);
        return false;
    }
    *shader = &m->shader;
    *material = &m->file;
    return true;
}

KlyTerrainOffsets *kly_shader_graph_terrain_offsets_cooked(const KlyTerrainSettings *s, KlyAssetDb *db) {
    bool any = false;
    for (uint32_t l = 0; l < s->layer_count; ++l) any = any || s->layers[l].material;
    if (!db || !any) return NULL;
    CookedMat m;
    memset(&m, 0, sizeof m);
    void *u[2] = { db, &m };
    KlyTerrainOffsets *o = kly_shader_graph_terrain_offsets(s, cooked_material, u);
    kly_material_file_free(&m.file);
    kly_material_shader_free(&m.shader);
    return o;
}
