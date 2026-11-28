/* Static vertex offsets on the CPU: the part of a graph's vertex offset
 * that depends on neither time nor the view, compiled at generation into a
 * small program (KlyMaterialShaderData.offset_program) and evaluated by
 * kly_shader_graph_static_offset. Physics, foliage placement, HLOD
 * meshes and the drawn vertices of terrain layers use it, so it must be
 * deterministic: only correctly rounded IEEE operations and the module's
 * own transcendentals built from them (sg_dsin and the rest, sg_eval.c:
 * never libm), no FMA contraction (the engine builds with
 * -ffp-contract=off), evaluated in a fixed order.
 *
 * Splitting. The offset's expression is split into addends at Add and
 * Subtract nodes (through reroutes and conversions): an addend that reads
 * time, the camera, the view direction or a camera-relative / view-space
 * input is animated (drawn by the GPU only); the others are static and
 * summed in graph order. When a static addend can't be evaluated on the
 * CPU (texture samples, custom code, matrices, tangents), there is no
 * program at all and generation reports a warning on it.
 *
 * CPU-evaluable nodes: constants, float / vector / colour / bool
 * parameters (read from the material's parameter block), position and
 * normal in object or world space, UV sets, vertex colour, conversions,
 * swizzles, split / combine, the exact math ops (sg_op_exact), round,
 * fmod, rsqrt, reflect, the transcendental ops (sin, cos, tan, their
 * inverses, atan2, pow, exp, exp2, log, log2: deterministic, sg_eval.c),
 * value noise, gradient noise and fractal noise (2D and 3D), Voronoi,
 * checker, gradient ramp, blend modes, hue / saturation, contrast, HSV
 * conversions, rim, fresnel, branch / compare / logic. */
#include "sg_internal.h"

#include "kly/assets.h"
#include "kly/log.h"

#include <math.h>
#include <stdatomic.h>

#define PROG_MAGIC 0x464f4753u /* "SGOF" */
#define PROG_VERSION 1u
#define INSTR_WORDS 21u
#define MAX_INSTRS 4096u

enum { OI_CONST, OI_INPUT, OI_PARAM, OI_CAST, OI_SWIZZLE, OI_OP, OI_SAMPLE, OI_KIND_COUNT };
enum { OIN_POS_OS, OIN_POS_WS, OIN_NORMAL_OS, OIN_NORMAL_WS, OIN_UV0, OIN_UV1, OIN_COLOR, OIN_COUNT };

/* One instruction; register i is instruction i's result (4 lanes). */
typedef struct OInstr {
    uint32_t kind, op, dim, k, nin;
    uint32_t arg;  /* INPUT: OIN_*; PARAM: word offset; CAST: source type; SWIZZLE: lanes (2 bits each); OP: mode;
                    * SAMPLE: the texture parameter's word offset (k: the sampler, c: the fallback, src: uv, lod) */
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
    case SG_OP_POW:
    case SG_OP_EXP:
    case SG_OP_EXP2:
    case SG_OP_LOG:
    case SG_OP_LOG2:
    case SG_OP_SIN:
    case SG_OP_COS:
    case SG_OP_TAN:
    case SG_OP_ASIN:
    case SG_OP_ACOS:
    case SG_OP_ATAN:
    case SG_OP_ATAN2:
    case SG_OP_FRESNEL:
    case SG_OP_VALUE_NOISE:
    case SG_OP_VALUE_NOISE3:
    case SG_OP_GRADIENT_NOISE:
    case SG_OP_FBM:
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

/* What an unset texture parameter samples as (KlyMaterialTexDefault; sg_codegen.c's table). */
static const float g_tex_fallback[4][4] = { { 1, 1, 1, 1 }, { 0, 0, 0, 1 }, { 0.5f, 0.5f, 0.5f, 1 }, { 0.5f, 0.5f, 1, 1 } };

/* The node a pin is connected to, through reroutes (0 = none). */
static KlyGraphId source_of(const KlyGraph *g, KlyGraphId node, const char *pin, KlyGraphNode *out) {
    const char *sp = NULL;
    KlyGraphId src = kly_graph_input_source(g, node, pin, &sp);
    for (int depth = 0; src && depth < 64; depth++) {
        if (!kly_graph_node(g, src, out) || !out->known) return 0;
        if (strcmp(out->type, "graph.reroute") != 0) return src;
        src = kly_graph_input_source(g, src, "in", &sp);
    }
    return 0;
}

/* A texture sample (Sample Texture 2D, its LOD variant): a texture
 * parameter's image, read on the CPU from the material's cooked image
 * (kly_shader_graph_static_offset_images), with the sampler's filter and
 * wrap; an unset texture is its default colour. */
static OVal compile_sample(Oc *oc, const KlyGraphNode *n, const SgNodeDef *d, uint32_t k) {
    uint32_t t = d->out[k].type;
    if (strcmp(d->name, "texture.sample") != 0 && strcmp(d->name, "texture.sample_lod") != 0) return bad(oc, n->id, t, OF_GPU);
    KlyGraphNode tn, sn;
    const float *fallback = g_tex_fallback[0];
    uint32_t param = UINT32_MAX, sampler = 0;
    if (source_of(oc->g, n->id, "texture", &tn)) {
        const SgNodeDef *td = sg_node_find(tn.type);
        if (!td || td->kind != SG_K_PARAM || td->out[0].type != SG_T_TEX) return bad(oc, n->id, t, OF_GPU);
        const KlyMaterialParam *p = kly_material_shader_param(oc->sd, sg_prop_str(td, tn.props, "name"));
        if (p && p->type == KLY_MPARAM_TEXTURE) {
            param = p->offset;
            fallback = g_tex_fallback[p->tex_default & 3];
        }
    }
    if (source_of(oc->g, n->id, "sampler", &sn)) {
        const SgNodeDef *sd = sg_node_find(sn.type);
        if (!sd || sd->kind != SG_K_SAMPLER) return bad(oc, n->id, t, OF_GPU);
        sampler = (uint32_t)(sg_prop_int(sd, sn.props, "filter", 0) * 3 + sg_prop_int(sd, sn.props, "wrap", 0));
        if (sampler > 5) return bad(oc, n->id, t, OF_GPU);
    }
    int ui = sg_node_in_index(d, "uv"), li = sg_node_in_index(d, "lod");
    OVal uv = cast_val(oc, in_val(oc, n, d, (uint32_t)ui, NULL), SG_T_VEC2);
    OVal lod = li >= 0 ? cast_val(oc, in_val(oc, n, d, (uint32_t)li, NULL), SG_T_FLOAT) : konst(oc, SG_T_FLOAT, NULL);
    if (uv.flags | lod.flags) return (OVal){ 0, t, uv.flags | lod.flags };
    OVal rgba;
    if (param == UINT32_MAX) {
        rgba = konst(oc, SG_T_COLOR, fallback);
    } else {
        OInstr in = { .kind = OI_SAMPLE, .arg = param, .k = sampler, .nin = 2, .type = SG_T_COLOR };
        memcpy(in.c, fallback, sizeof in.c);
        in.src[0] = uv.reg;
        in.src[1] = lod.reg;
        rgba = (OVal){ emit(oc, in), SG_T_COLOR, 0 };
    }
    /* the output: the sample ($0) or a swizzle of it ($0.rgb, $0.r, ...) */
    const char *tm = d->out[k].tmpl, *dot = tm ? strchr(tm, '.') : NULL;
    if (!dot) return cast_val(oc, rgba, t);
    size_t len = strlen(dot + 1);
    if (len < 1 || len > 4) return bad(oc, n->id, t, OF_GPU);
    uint32_t lanes = 0;
    for (size_t i = 0; i < len; i++) lanes |= (uint32_t)((strchr("rgba", dot[1 + i]) - "rgba") & 3) << (2 * i);
    OInstr sw = { .kind = OI_SWIZZLE, .arg = lanes, .dim = (uint32_t)len, .type = dim_type((uint32_t)len), .nin = 1 };
    sw.src[0] = rgba.reg;
    return cast_val(oc, (OVal){ emit(oc, sw), dim_type((uint32_t)len), 0 }, t);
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
    case SG_K_SAMPLE: return compile_sample(oc, n, d, k);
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
    SgOffsetTermVec *dyn;  /* the animated addends (NULL = not recorded) */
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

/* chain[0] is the outermost cast (to vec3), chain[nc - 1] the innermost;
 * node and pin: where the addend comes from (0 for a default). */
static void add_term(Oc *oc, OVal v, bool neg, const uint32_t *chain, uint32_t nc, KlyGraphId node, const char *pin,
                     Terms *out) {
    if (v.flags & OF_DYN) {
        out->animated = true;
        if (out->dyn && node) {
            SgOffsetTerm t = { .node = node, .pin = pin, .neg = neg, .nc = nc };
            memcpy(t.chain, chain, sizeof(uint32_t) * nc);
            kly_vec_push(out->dyn, t);
        }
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
                        add_term(oc, konst(oc, d->in[i].type, c), neg != flip, chain, nc + 1, 0, NULL, out);
                }
            }
            oc->depth--;
            return;
        }
    }
    add_term(oc, compile(oc, node, pin), neg, chain, nc, node, pin, out);
}

void sg_offset_animated_terms(const KlyGraph *flat, KlyGraphId master, const KlyMaterialShaderData *sd, SgOffsetTermVec *out) {
    Oc oc = { .g = flat, .sd = sd };
    Terms terms = { .dyn = out };
    const char *sp = NULL;
    KlyGraphId src = kly_graph_input_source(flat, master, "vertex_offset", &sp);
    if (src) {
        uint32_t chain[MAX_CHAIN] = { SG_T_VEC3 };
        collect(&oc, src, sp, false, chain, 1, &terms);
    }
    kly_vec_free(&terms.regs);
    kly_vec_free(&oc.code);
    kly_vec_free(&oc.vals);
    kly_map_free(&oc.memo);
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
        if (in.kind == OI_SAMPLE && (in.k > 5 || in.nin != 2)) return false;
        if ((in.kind == OI_CAST && (in.arg >= SG_T_COUNT || in.type >= SG_T_COUNT)) || (in.kind == OI_PARAM && in.type > 4))
            return false;
    }
    *count = n;
    *result = p[3];
    return true;
}

static void lanes3(float *dst, KlyVec3 v) { dst[0] = v.x, dst[1] = v.y, dst[2] = v.z, dst[3] = 0; }

/* ---- texture samples on the CPU ----
 * Filtering in float, in a fixed order, from the cooked mips (box filtered
 * at cook time): bilinear (or nearest) within a level, linear between the
 * two levels around lod; wrap per the sampler. Deterministic everywhere,
 * like the rest of the program: the GPU's sampler isn't specified bit for
 * bit, which is why the drawn terrain takes these values too. */

static int64_t wrap_index(int64_t i, int64_t n, uint32_t wrap) {
    if (wrap == 1) return i < 0 ? 0 : i >= n ? n - 1 : i; /* clamp */
    int64_t m = i % n;
    if (m < 0) m += n;
    if (wrap == 2 && (((i < 0 ? -i - 1 : i) / n) & 1)) m = n - 1 - m; /* mirror */
    return m;
}

static void texel_at(const KlyShaderOffsetMip *m, int64_t x, int64_t y, uint32_t wrap, float *out) {
    const float *p = m->rgba + ((size_t)wrap_index(y, m->height, wrap) * m->width + (size_t)wrap_index(x, m->width, wrap)) * 4;
    memcpy(out, p, 16);
}

static bool sample_mip(const KlyShaderOffsetMip *m, float u, float v, uint32_t sampler, float *out) {
    uint32_t wrap = sampler % 3;
    float x = u * (float)m->width, y = v * (float)m->height;
    if (!(fabsf(x) < 1e9f) || !(fabsf(y) < 1e9f)) return false; /* NaN, inf, absurdly far */
    if (sampler >= 3) { /* nearest */
        texel_at(m, (int64_t)floorf(x), (int64_t)floorf(y), wrap, out);
        return true;
    }
    x -= 0.5f, y -= 0.5f;
    float fx = floorf(x), fy = floorf(y), tx = x - fx, ty = y - fy;
    int64_t ix = (int64_t)fx, iy = (int64_t)fy;
    float a[4], b[4], c[4], e[4];
    texel_at(m, ix, iy, wrap, a);
    texel_at(m, ix + 1, iy, wrap, b);
    texel_at(m, ix, iy + 1, wrap, c);
    texel_at(m, ix + 1, iy + 1, wrap, e);
    for (int k = 0; k < 4; k++) {
        float top = a[k] + (b[k] - a[k]) * tx, bot = c[k] + (e[k] - c[k]) * tx;
        out[k] = top + (bot - top) * ty;
    }
    return true;
}

static void sample_image(const KlyShaderOffsetImage *im, float u, float v, float lod, uint32_t sampler, const float *fallback,
                         float *out) {
    memcpy(out, fallback, 16);
    if (!im->mip_count) return;
    float l = lod > 0.0f ? fminf(lod, (float)(im->mip_count - 1)) : 0.0f;
    if (!(l == l)) l = 0.0f;
    uint32_t l0 = (uint32_t)floorf(l), l1 = l0 + 1 < im->mip_count ? l0 + 1 : l0;
    float t = l - (float)l0, s0[4], s1[4];
    if (!sample_mip(&im->mips[l0], u, v, sampler, s0)) return;
    if (l1 == l0 || t == 0.0f) {
        memcpy(out, s0, 16);
        return;
    }
    if (!sample_mip(&im->mips[l1], u, v, sampler, s1)) return;
    for (int k = 0; k < 4; k++) out[k] = s0[k] + (s1[k] - s0[k]) * t;
}

bool kly_shader_graph_static_offset(const KlyMaterialShaderData *sh, const uint32_t *params, uint32_t param_words,
                                    const KlyShaderOffsetPoint *pts, uint32_t count, KlyVec3 *out) {
    return kly_shader_graph_static_offset_images(sh, params, param_words, NULL, 0, pts, count, out);
}

bool kly_shader_graph_static_offset_images(const KlyMaterialShaderData *sh, const uint32_t *params, uint32_t param_words,
                                           const KlyShaderOffsetImage *images, uint32_t image_count,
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
            case OI_SAMPLE: {
                const KlyShaderOffsetImage *im = NULL;
                for (uint32_t m = 0; m < image_count && !im; m++)
                    if (images[m].param == in->arg) im = &images[m];
                float t[4];
                if (im) sample_image(im, reg[in->src[0]][0], reg[in->src[0]][1], reg[in->src[1]][0], in->k, in->c, t);
                else memcpy(t, in->c, 16); /* no image: the parameter's default */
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
    KlyShaderOffsetImage images[8]; /* the textures its program samples (mips owned) */
    uint32_t image_count;
    _Atomic bool warned;      /* sideways static offsets logged */
} TerrainLayerOffset;

static void image_free(KlyShaderOffsetImage *im) {
    for (uint32_t m = 0; m < im->mip_count; m++) kly_free((float *)im->mips[m].rgba);
    memset(im, 0, sizeof *im);
}

uint32_t kly_shader_graph_static_offset_textures(const KlyMaterialShaderData *sh, uint32_t *params, uint32_t cap) {
    uint32_t n, result, found = 0;
    if (!sh || !program_valid(sh->offset_program, sh->offset_words, &n, &result)) return 0;
    for (uint32_t i = 0; i < n; i++) {
        OInstr in;
        get_instr(sh->offset_program + 4 + i * INSTR_WORDS, &in);
        if (in.kind != OI_SAMPLE) continue;
        bool seen = false;
        for (uint32_t k = 0; k < found && k < cap; k++) seen = seen || params[k] == in.arg;
        if (seen) continue;
        if (found < cap) params[found] = in.arg;
        found++;
    }
    return found;
}

typedef struct TerrainOffsets {
    TerrainLayerOffset layers[KLY_TERRAIN_MAX_LAYERS];
} TerrainOffsets;

static void terrain_offsets_free(void *user) {
    TerrainOffsets *to = user;
    for (uint32_t l = 0; l < KLY_TERRAIN_MAX_LAYERS; l++) {
        kly_material_shader_free(&to->layers[l].sh);
        kly_free(to->layers[l].params);
        for (uint32_t i = 0; i < to->layers[l].image_count; i++) image_free(&to->layers[l].images[i]);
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
        if (!kly_shader_graph_static_offset_images(&lo->sh, lo->params, lo->words, lo->images, lo->image_count, sp, n, out + at))
            return false;
    }
    /* a heightfield moves vertically only: x and z are dropped, from the
     * drawn terrain too (it is the collided one), so say so once */
    bool sideways = false;
    for (uint32_t i = 0; i < count && !sideways; i++) sideways = out[i].x != 0.0f || out[i].z != 0.0f;
    if (sideways && !atomic_exchange(&((TerrainLayerOffset *)lo)->warned, true))
        kly_log_warn("terrain: layer %u's material moves the terrain sideways in its static vertex offset; a terrain "
                     "moves vertically only (x and z are dropped, drawn and collided alike)", layer);
    return true;
}

KlyTerrainOffsets *kly_shader_graph_terrain_offsets(const KlyTerrainSettings *s, KlyShaderGraphMaterialFn lookup,
                                                    void *user) {
    return kly_shader_graph_terrain_offsets_ex(s, lookup, NULL, user);
}

/* The images a layer's program samples: false when one can't be read. */
static bool layer_images(TerrainLayerOffset *lo, const KlyMaterialShaderData *sh, const KlyMaterialFile *mat, uint32_t layer,
                         KlyShaderGraphImageFn image, void *user) {
    uint32_t params[8], n = kly_shader_graph_static_offset_textures(sh, params, 8);
    if (n > 8) return false;
    for (uint32_t i = 0; i < n; i++) {
        const KlyMaterialParam *p = NULL;
        for (uint32_t k = 0; k < sh->param_count && !p; k++)
            if (sh->params[k].type == KLY_MPARAM_TEXTURE && sh->params[k].offset == params[i]) p = &sh->params[k];
        uint64_t guid = 0;
        float unused[4];
        if (p) kly_material_param_value(sh, mat, p->name, unused, &guid);
        if (!p || !guid) continue; /* unset: the parameter's default colour */
        KlyShaderOffsetImage *im = &lo->images[lo->image_count];
        memset(im, 0, sizeof *im);
        if (!image || !image(user, guid, p->linear != 0, im)) {
            kly_log_warn("terrain: layer %u's material samples image %016llx in its static vertex offset, which can't be read "
                         "on the CPU; physics ignores that layer's offset",
                         layer, (unsigned long long)guid);
            return false;
        }
        im->param = params[i];
        lo->image_count++;
    }
    return true;
}

KlyTerrainOffsets *kly_shader_graph_terrain_offsets_ex(const KlyTerrainSettings *s, KlyShaderGraphMaterialFn lookup,
                                                       KlyShaderGraphImageFn image, void *user) {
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
        if (!layer_images(lo, sh, mat, l, image, user)) {
            kly_material_shader_free(&lo->sh);
            kly_free(lo->params);
            for (uint32_t i = 0; i < lo->image_count; i++) image_free(&lo->images[i]);
            memset(lo, 0, sizeof *lo);
            continue;
        }
        layers |= 1u << l;
        key = kly_hash_combine(key, l);
        key = kly_hash_combine(key, kly_hash_bytes(lo->sh.offset_program, sizeof(uint32_t) * lo->sh.offset_words, 0));
        key = kly_hash_combine(key, kly_hash_bytes(lo->params, sizeof(uint32_t) * lo->words, 0));
        for (uint32_t i = 0; i < lo->image_count; i++)
            for (uint32_t m = 0; m < lo->images[i].mip_count; m++) {
                const KlyShaderOffsetMip *mp = &lo->images[i].mips[m];
                key = kly_hash_combine(key, kly_hash_bytes(mp->rgba, sizeof(float) * 4 * mp->width * mp->height, lo->images[i].param));
            }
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

typedef struct CookedCtx {
    KlyAssetDb *db;
    CookedMat *m;
    uint64_t live_graph;                 /* a graph whose live generation replaces its cooked data (0 = none) */
    const KlyMaterialShaderData *live;
} CookedCtx;

static bool cooked_material(void *user, uint64_t kmat, const KlyMaterialShaderData **shader, const KlyMaterialFile **material) {
    CookedCtx *u = user;
    KlyAssetDb *db = u->db;
    CookedMat *m = u->m;
    /* the previous layer's data was copied already */
    kly_material_file_free(&m->file);
    kly_material_shader_free(&m->shader);
    memset(m, 0, sizeof *m);
    kly_material_file_init(&m->file);
    m->have_file = read_cooked(db, kmat, KLY_COOKED_MATERIAL_KIND, &m->file, NULL);
    if (m->have_file && u->live && m->file.shader == u->live_graph) {
        kly_material_shader_copy(&m->shader, u->live);
        m->have_shader = true;
    } else {
        m->have_shader = m->have_file && read_cooked(db, m->file.shader, KLY_COOKED_SHADER_KIND, NULL, &m->shader);
    }
    if (!m->have_shader) {
        kly_log_warn("terrain: layer material %llu isn't cooked: physics ignores its vertex offset", (unsigned long long)kmat);
        return false;
    }
    *shader = &m->shader;
    *material = &m->file;
    return true;
}

/* sRGB -> linear for 8-bit values: the standard curve, through the
 * module's deterministic pow. */
static void srgb_table(float *t) {
    for (int i = 0; i < 256; i++) {
        double v = (double)i / 255.0;
        t[i] = (float)(v <= 0.04045 ? v / 12.92 : sg_dpow((v + 0.055) / 1.055, 2.4));
    }
}

static float half_float(uint16_t h) {
    uint32_t sign = (uint32_t)(h >> 15) << 31, e = (h >> 10) & 0x1f, m = h & 0x3ff, bits;
    if (e == 0) {
        float f = (float)m * (1.0f / 16777216.0f); /* subnormal: m * 2^-24, exact */
        return sign ? -f : f;
    }
    bits = e == 31 ? sign | 0x7f800000u | (m << 13) : sign | ((e + 112) << 23) | (m << 13);
    float f;
    memcpy(&f, &bits, 4);
    return f;
}

/* A cooked image's mips as linear float RGBA. */
static bool cooked_image(void *user, uint64_t guid, bool linear, KlyShaderOffsetImage *out) {
    CookedCtx *u = user;
    KlyMappedFile f;
    if (!guid || !kly_assets_map(u->db, guid, &f)) return false;
    KlyImageView v;
    bool ok = kly_cooked_image_view(f.data, f.size, &v);
    uint32_t fmt = ok ? v.info->format : 0;
    ok = ok && (fmt == KLY_PIXEL_RGBA8_UNORM || fmt == KLY_PIXEL_RGBA8_SRGB || fmt == KLY_PIXEL_RGBA16_FLOAT ||
                fmt == KLY_PIXEL_RGBA32_FLOAT);
    uint32_t bpp = fmt == KLY_PIXEL_RGBA32_FLOAT ? 16 : fmt == KLY_PIXEL_RGBA16_FLOAT ? 8 : 4;
    float srgb[256];
    if (fmt == KLY_PIXEL_RGBA8_SRGB) srgb_table(srgb);
    for (uint32_t m = 0; ok && m < v.info->mip_count && m < 16; m++) {
        const KlyCookedMip *mip = &v.mips[m];
        size_t px = (size_t)mip->width * mip->height;
        if (!px || mip->offset + px * bpp > v.pixels_size) {
            ok = false;
            break;
        }
        const uint8_t *src = v.pixels + mip->offset;
        float *rgba = KLY_NEW_ARRAY(float, px * 4);
        for (size_t i = 0; i < px * 4; i++) {
            if (fmt == KLY_PIXEL_RGBA32_FLOAT) {
                memcpy(&rgba[i], src + i * 4, 4);
            } else if (fmt == KLY_PIXEL_RGBA16_FLOAT) {
                uint16_t h;
                memcpy(&h, src + i * 2, 2);
                rgba[i] = half_float(h);
            } else {
                bool decode = fmt == KLY_PIXEL_RGBA8_SRGB && !linear && i % 4 != 3; /* alpha stays linear */
                rgba[i] = decode ? srgb[src[i]] : (float)src[i] / 255.0f;
            }
        }
        out->mips[m] = (KlyShaderOffsetMip){ mip->width, mip->height, rgba };
        out->mip_count = m + 1;
    }
    kly_cooked_unmap(&f);
    if (!ok || !out->mip_count) image_free(out);
    return ok && out->mip_count;
}

KlyTerrainOffsets *kly_shader_graph_terrain_offsets_cooked(const KlyTerrainSettings *s, KlyAssetDb *db) {
    return kly_shader_graph_terrain_offsets_live(s, db, 0, NULL);
}

KlyTerrainOffsets *kly_shader_graph_terrain_offsets_live(const KlyTerrainSettings *s, KlyAssetDb *db, uint64_t graph,
                                                         const KlyMaterialShaderData *live) {
    bool any = false;
    for (uint32_t l = 0; l < s->layer_count; ++l) any = any || s->layers[l].material;
    if (!db || !any) return NULL;
    CookedMat m;
    memset(&m, 0, sizeof m);
    CookedCtx u = { db, &m, graph, live };
    KlyTerrainOffsets *o = kly_shader_graph_terrain_offsets_ex(s, cooked_material, cooked_image, &u);
    kly_material_file_free(&m.file);
    kly_material_shader_free(&m.shader);
    return o;
}
