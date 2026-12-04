/* Shader graph -> Slang module (see kly/shader_graph.h).
 *
 * Code is generated on demand from the output node: each function (the
 * vertex offset, the surface, one per subgraph and stage, one per custom
 * node) evaluates node outputs recursively, memoised per (node, output),
 * appending one statement per non-trivial value in dependency order. A
 * value is either a constant (folded on the CPU when the op is exact) or
 * an expression; temporaries are named after node ids. Every input is in
 * pin order and every node in id order where order matters, so the output
 * depends only on graph content. */
#include "sg_internal.h"

#include "kly/render.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct Val {
    uint8_t t;      /* SG_T_* (DYN only for unconnected defaults) */
    bool cst;       /* constant: c[] holds it */
    bool frag;      /* needs the fragment stage */
    bool from_param;
    uint8_t texdef; /* textures: KlyMaterialTexDefault */
    float c[4];
    float pdef[4];  /* from_param: the parameter's default */
    const char *e;  /* expression (non-constants) */
} Val;

typedef struct LineRec {
    uint32_t line; /* 0-based within its chunk */
    KlyGraphId sub, node;
} LineRec;
typedef KlyVec(LineRec) LineVec;

typedef struct Chunk {
    KlyStrBuf text;
    LineVec lines;
    uint32_t line_count;
    bool reset_after; /* custom code: restore the generated file's line numbering */
} Chunk;

typedef struct Param {
    char name[48], group[32];
    uint32_t mtype; /* KLY_MPARAM_* */
    uint32_t sgt;   /* SG_T_* of the output */
    float def[4];
    float lo, hi;
    uint64_t texture;
    uint32_t texdef;
    bool linear;
    uint32_t offset;
} Param;

typedef struct Gen {
    const KlyGraph *root;
    KlyGraphDiagList *diags;
    KlyArena arena;
    KlyVec(Chunk) chunks; /* helper functions, in emission order */
    KlyMap done;          /* emitted helpers (key -> 1) */
    KlyVec(Param) params;
    uint32_t param_words;
    bool failed;
    bool uses_time;
    uint32_t folded;
    uint32_t simplified;
    KlyMap emitted;       /* (sub, node) with code */
} Gen;

typedef struct Fn {
    Gen *gen;
    const KlyGraph *g;
    KlyGraphId sub;
    uint32_t stage; /* SG_VERTEX / SG_FRAGMENT */
    const char *ctx;
    Chunk *out;     /* body chunk (owned by the caller) */
    KlyMap memo;    /* (node << 8 | output) -> index + 1 into vals */
    KlyVec(Val) vals;
    /* subgraph functions: inputs by port name */
    const char *const *port_names;
    const Val *port_vals;
    uint32_t port_count;
    uint32_t depth;
} Fn;

#define ERR(fn, node, ...)                                                          \
    do {                                                                            \
        kly_graph_report((fn)->gen->diags, (fn)->g, (node), KLY_GRAPH_ERROR, __VA_ARGS__); \
        (fn)->gen->failed = true;                                                   \
    } while (0)

static char *astr(Gen *g, const char *s) { return kly_arena_strdup(&g->arena, kly_str(s)); }

static char *afmt(Gen *g, const char *fmt, ...) KLY_PRINTF(2, 3);
static char *afmt(Gen *g, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char tmp[512];
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < (int)sizeof tmp) return astr(g, tmp);
    char *big = kly_arena_alloc(&g->arena, (size_t)n + 1, 1);
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    return big;
}

/* ---- chunks ---- */

static void chunk_line(Chunk *c, KlyGraphId sub, KlyGraphId node, const char *fmt, ...) KLY_PRINTF(4, 5);
static void chunk_line(Chunk *c, KlyGraphId sub, KlyGraphId node, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char tmp[1024];
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n >= (int)sizeof tmp) {
        char *big = kly_alloc((size_t)n + 1);
        va_start(ap, fmt);
        vsnprintf(big, (size_t)n + 1, fmt, ap);
        va_end(ap);
        kly_sb_append_c(&c->text, big);
        kly_free(big);
    } else {
        kly_sb_append_c(&c->text, tmp);
    }
    kly_sb_append_char(&c->text, '\n');
    if (node) kly_vec_push(&c->lines, ((LineRec){ c->line_count, sub, node }));
    c->line_count++;
}

/* Text with embedded newlines (custom code): lines are counted, not mapped. */
static void chunk_text(Chunk *c, const char *s) {
    kly_sb_append_c(&c->text, s);
    for (; *s; s++) c->line_count += *s == '\n';
    if (c->text.len && c->text.data[c->text.len - 1] != '\n') {
        kly_sb_append_char(&c->text, '\n');
        c->line_count++;
    }
}

static void chunk_free(Chunk *c) {
    kly_sb_free(&c->text);
    kly_vec_free(&c->lines);
}

/* ---- literals and casts ---- */

static uint32_t dim_type(uint32_t dim) {
    static const uint32_t t[5] = { SG_T_FLOAT, SG_T_FLOAT, SG_T_VEC2, SG_T_VEC3, SG_T_VEC4 };
    return t[dim > 4 ? 4 : dim];
}

static char *lit(Gen *g, const Val *v) {
    char p[4][48];
    switch (v->t) {
    case SG_T_BOOL: return astr(g, v->c[0] != 0 ? "true" : "false");
    case SG_T_TEX: return v->c[0] < 0 ? astr(g, "SG_NONE") : afmt(g, "%uu", (uint32_t)v->c[0]);
    case SG_T_SAMPLER: return afmt(g, "%uu", (uint32_t)v->c[0]);
    default: break;
    }
    uint32_t n = sg_type_dim(v->t);
    if (!n) return astr(g, "0");
    for (uint32_t i = 0; i < n; i++) sg_format_float(v->c[i], p[i], sizeof p[i]);
    if (n == 1) return astr(g, p[0]);
    bool same = true;
    for (uint32_t i = 1; i < n; i++) same = same && strcmp(p[i], p[0]) == 0;
    if (same) return afmt(g, "%s(%s)", sg_type_slang(v->t), p[0]);
    if (n == 2) return afmt(g, "float2(%s, %s)", p[0], p[1]);
    if (n == 3) return afmt(g, "float3(%s, %s, %s)", p[0], p[1], p[2]);
    return afmt(g, "float4(%s, %s, %s, %s)", p[0], p[1], p[2], p[3]);
}

static const char *expr(Gen *g, const Val *v) { return v->cst ? lit(g, v) : v->e; }

static bool castable(uint32_t from, uint32_t to) {
    if (from == to) return true;
    bool a = sg_type_numeric(from) || from == SG_T_BOOL || from == SG_T_DYN;
    bool b = sg_type_numeric(to) || to == SG_T_BOOL;
    return a && b;
}

/* Converts a value between fixed types (see kly/shader_graph.h). */
static Val cast(Gen *g, Val v, uint32_t to) {
    if (v.t == to || to == SG_T_DYN || to == SG_T_NONE) return v;
    if ((v.t == SG_T_COLOR && to == SG_T_VEC4) || (v.t == SG_T_VEC4 && to == SG_T_COLOR)) {
        v.t = (uint8_t)to;
        return v;
    }
    if (v.cst) {
        Val r = v;
        r.t = (uint8_t)to;
        uint32_t n = v.t == SG_T_DYN ? 4 : sg_type_dim(v.t), m = sg_type_dim(to);
        float src[4];
        memcpy(src, v.c, sizeof src);
        if (v.t == SG_T_BOOL) src[0] = src[0] != 0 ? 1.0f : 0.0f;
        if (to == SG_T_BOOL) {
            r.c[0] = src[0] != 0 ? 1.0f : 0.0f;
            r.c[1] = r.c[2] = r.c[3] = 0;
            return r;
        }
        for (uint32_t i = 0; i < 4; i++) {
            if (v.t == SG_T_DYN) r.c[i] = src[i];
            else if (n == 1 || v.t == SG_T_BOOL) r.c[i] = (to == SG_T_COLOR && i == 3) ? 1.0f : src[0];
            else if (i < n) r.c[i] = src[i];
            else r.c[i] = i == 3 ? 1.0f : 0.0f;
        }
        for (uint32_t i = m; i < 4; i++) r.c[i] = 0;
        return r;
    }
    const char *e = v.e;
    const char *ts = sg_type_slang(to);
    char *out = NULL;
    uint32_t n = sg_type_dim(v.t);
    if (v.t == SG_T_BOOL) {
        out = to == SG_T_FLOAT ? afmt(g, "(%s ? 1.0 : 0.0)", e) : afmt(g, "%s(%s ? 1.0 : 0.0)", ts, e);
        if (to == SG_T_COLOR) out = afmt(g, "float4(float3(%s ? 1.0 : 0.0), 1.0)", e);
    } else if (to == SG_T_BOOL) {
        out = n == 1 ? afmt(g, "(%s != 0.0)", e) : afmt(g, "(%s.x != 0.0)", e);
    } else if (n == 1) {
        out = to == SG_T_COLOR ? afmt(g, "float4(float3(%s), 1.0)", e) : afmt(g, "%s(%s)", ts, e);
    } else {
        uint32_t m = sg_type_dim(to);
        static const char *sw[5] = { "", ".x", ".xy", ".xyz", ".xyzw" };
        if (m < n) out = afmt(g, "%s%s", e, sw[m]);
        else if (n == 2 && m == 3) out = afmt(g, "float3(%s, 0.0)", e);
        else if (n == 2) out = afmt(g, "float4(%s, 0.0, 1.0)", e);
        else out = afmt(g, "float4(%s, 1.0)", e); /* vec3 -> vec4 / colour */
    }
    v.e = out;
    v.t = (uint8_t)to;
    return v;
}

static Val cst_val(uint32_t t, const float *c) {
    Val v = { .t = (uint8_t)t, .cst = true };
    if (c) memcpy(v.c, c, sizeof v.c);
    return v;
}

static Val expr_val(uint32_t t, const char *e) { return (Val){ .t = (uint8_t)t, .e = e }; }

/* An identifier, member access or literal: used in place, no temporary. */
static bool simple(const char *e) {
    for (const char *s = e; *s; s++)
        if (!(isalnum((unsigned char)*s) || *s == '_' || *s == '.')) return false;
    return true;
}

/* ---- the node of a pin ---- */

static const SgNodeDef *node_def(const KlyGraphNode *n) { return n->known ? sg_node_find(n->type) : NULL; }

static bool is_type(const KlyGraphNode *n, const char *t) { return strcmp(n->type, t) == 0; }

static Val eval(Fn *fn, KlyGraphId node, const char *pin);

/* Writes `T name = expr;` for node and returns the temporary. */
static Val temp(Fn *fn, KlyGraphId node, uint32_t k, Val v) {
    if (v.cst || simple(v.e)) return v;
    char *name = k ? afmt(fn->gen, "n%u_%u", node, k) : afmt(fn->gen, "n%u", node);
    chunk_line(fn->out, fn->sub, node, "    %s %s = %s;", sg_type_slang(v.t), name, v.e);
    kly_map_set(&fn->gen->emitted, ((uint64_t)fn->sub << 32) | node, 1);
    v.e = name;
    return v;
}

/* A context input ("$c.uv" and friends). */
static Val ctx_val(Fn *fn, uint32_t t, const char *field) { return expr_val(t, afmt(fn->gen, "%s.%s", fn->ctx, field)); }

static Val semantic_default(Fn *fn, KlyGraphId node, uint32_t def, uint32_t type) {
    switch (def) {
    case SG_D_UV: return ctx_val(fn, SG_T_VEC2, "uv");
    case SG_D_POS_WS: return ctx_val(fn, SG_T_VEC3, "pos_ws");
    case SG_D_NORMAL_WS: return ctx_val(fn, SG_T_VEC3, "normal_ws");
    case SG_D_VIEW_DIR: return ctx_val(fn, SG_T_VEC3, "view_dir");
    case SG_D_VIEW_TS: {
        if (fn->stage != SG_FRAGMENT) ERR(fn, node, "the tangent-space view direction needs the fragment stage");
        Val v = expr_val(SG_T_VEC3, afmt(fn->gen, "sg_world_to_tangent(%s, %s.view_dir)", fn->ctx, fn->ctx));
        v.frag = true;
        return v;
    }
    default: break;
    }
    float none[4] = { -1, 0, 0, 0 };
    if (type == SG_T_TEX) return cst_val(SG_T_TEX, none);
    if (type == SG_T_SAMPLER) return cst_val(SG_T_SAMPLER, NULL);
    if (type == SG_T_MAT3) return expr_val(SG_T_MAT3, "float3x3(1, 0, 0, 0, 1, 0, 0, 0, 1)");
    if (type == SG_T_MAT4) return expr_val(SG_T_MAT4, "float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1)");
    return cst_val(type, NULL);
}

/* An input's value: its link's source, else its default. */
static Val input(Fn *fn, const KlyGraphNode *n, const SgNodeDef *d, uint32_t k, bool *connected) {
    const char *src_pin = NULL;
    KlyGraphId src = kly_graph_input_source(fn->g, n->id, d->in[k].name, &src_pin);
    if (connected) *connected = src != 0;
    if (src) return eval(fn, src, src_pin);
    if (d->in[k].def == SG_D_VALUE) {
        float v[4];
        sg_in_default(d, n->props, k, v);
        return cst_val(d->in[k].type, v);
    }
    return semantic_default(fn, n->id, d->in[k].def, d->in[k].type);
}

/* ---- parameters ---- */

static Param *find_param(Gen *g, const char *name) {
    kly_vec_foreach(Param, p, &g->params) if (strcmp(p->name, name) == 0) return p;
    return NULL;
}

static uint32_t param_mtype(const char *node_type) {
    if (strcmp(node_type, "param.vector") == 0) return KLY_MPARAM_VECTOR;
    if (strcmp(node_type, "param.color") == 0) return KLY_MPARAM_COLOR;
    if (strcmp(node_type, "param.texture") == 0) return KLY_MPARAM_TEXTURE;
    if (strcmp(node_type, "param.bool") == 0) return KLY_MPARAM_BOOL;
    return KLY_MPARAM_FLOAT;
}

static void collect_params_of(Gen *g, const KlyGraph *gr) {
    for (uint32_t i = 0; i < kly_graph_node_count(gr); i++) {
        KlyGraphNode n = kly_graph_node_at(gr, i);
        const SgNodeDef *d = node_def(&n);
        if (!d || d->kind != SG_K_PARAM) continue;
        const char *name = sg_prop_str(d, n.props, "name");
        if (!name[0]) {
            kly_graph_report(g->diags, gr, n.id, KLY_GRAPH_ERROR, "parameter has no name");
            g->failed = true;
            continue;
        }
        uint32_t mt = param_mtype(n.type);
        Param *p = find_param(g, name);
        if (p) {
            if (p->mtype != mt) {
                kly_graph_report(g->diags, gr, n.id, KLY_GRAPH_ERROR, "parameter '%s' is used with two types", name);
                g->failed = true;
            }
            continue;
        }
        Param np = { .mtype = mt, .sgt = d->out[0].type };
        snprintf(np.name, sizeof np.name, "%s", name);
        snprintf(np.group, sizeof np.group, "%s", sg_prop_str(d, n.props, "group"));
        if (mt == KLY_MPARAM_TEXTURE) {
            np.texture = sg_prop_asset(d, n.props, "texture");
            np.texdef = (uint32_t)sg_prop_int(d, n.props, "fallback", 0);
            np.linear = sg_prop_int(d, n.props, "linear", 0) != 0 || np.texdef == KLY_MTEX_NORMAL;
        } else {
            sg_prop_vec(d, n.props, "value", np.def);
            if (mt == KLY_MPARAM_FLOAT) {
                np.lo = sg_prop_float(d, n.props, "min", 0);
                np.hi = sg_prop_float(d, n.props, "max", 0);
            }
        }
        kly_vec_push(&g->params, np);
    }
}

static int param_cmp(const void *a, const void *b) { return strcmp(((const Param *)a)->name, ((const Param *)b)->name); }

/* Every param node of the graph and its subgraphs; the block layout puts
 * 4-word values first, then single words, each group by name. */
static void collect_params(Gen *g) {
    collect_params_of(g, g->root);
    for (uint32_t s = 0; s < kly_graph_subgraph_count(g->root); s++)
        collect_params_of(g, kly_graph_subgraph_at((KlyGraph *)g->root, s));
    if (g->params.len) qsort(g->params.data, g->params.len, sizeof(Param), param_cmp);
    uint32_t off = 0;
    for (int pass = 0; pass < 2; pass++)
        kly_vec_foreach(Param, p, &g->params) {
            uint32_t w = kly_material_param_words(p->mtype);
            if ((w == 4) != (pass == 0)) continue;
            p->offset = off;
            off += w;
        }
    g->param_words = off;
}

/* ---- templates ---- */

typedef struct Tmpl {
    const SgNodeDef *d;
    const KlyGraphNode *n;
    const Val *ins;   /* cast to their pin types */
    uint32_t dyn_t;
    const char *main; /* $0 */
} Tmpl;

static char *expand(Fn *fn, const char *s, size_t len, const Tmpl *t) {
    KlyStrBuf b = { 0 };
    for (size_t i = 0; i < len;) {
        if (s[i] != '$') {
            kly_sb_append_char(&b, s[i++]);
            continue;
        }
        size_t j = ++i;
        while (j < len && (isalnum((unsigned char)s[j]) || s[j] == '_')) j++;
        char id[48];
        snprintf(id, sizeof id, "%.*s", (int)(j - i), s + i);
        i = j;
        if (strcmp(id, "T") == 0) kly_sb_append_c(&b, sg_type_slang(t->dyn_t));
        else if (strcmp(id, "c") == 0) kly_sb_append_c(&b, fn->ctx);
        else if (strcmp(id, "m") == 0) kly_sb_appendf(&b, "%s.m", fn->ctx);
        else if (strcmp(id, "0") == 0) kly_sb_append_c(&b, t->main ? t->main : "0");
        else {
            int k = sg_node_in_index(t->d, id);
            if (k >= 0) {
                kly_sb_append_c(&b, expr(fn->gen, &t->ins[k]));
                continue;
            }
            int p = sg_node_prop_index(t->d, id);
            if (p >= 0) {
                const SgPropDef *pd = &t->d->props[p];
                if (pd->kind == SG_P_FLOAT) {
                    char f[48];
                    sg_format_float(sg_prop_float(t->d, t->n->props, id, 0), f, sizeof f);
                    kly_sb_append_c(&b, f);
                } else {
                    kly_sb_appendf(&b, "%lld", (long long)sg_prop_int(t->d, t->n->props, id, 0));
                }
                continue;
            }
            kly_sb_appendf(&b, "$%s", id); /* a template bug: slangc will say so */
        }
    }
    char *r = astr(fn->gen, kly_sb_cstr(&b));
    kly_sb_free(&b);
    return r;
}

/* Which "|" alternative of an output template a node uses. */
static uint32_t variant(const SgNodeDef *d, const void *props) {
    if (sg_node_prop_index(d, "space") >= 0) return (uint32_t)sg_prop_int(d, props, "space", 0);
    if (sg_node_prop_index(d, "op") >= 0) return (uint32_t)sg_prop_int(d, props, "op", 0);
    if (sg_node_prop_index(d, "point") >= 0) return (uint32_t)sg_prop_int(d, props, "point", 0);
    if (sg_node_prop_index(d, "set") >= 0) return (uint32_t)sg_prop_int(d, props, "set", 0); /* UV set */
    return 0;
}

static char *expand_variant(Fn *fn, const char *tmpl, uint32_t which, const Tmpl *t) {
    const char *s = tmpl;
    for (uint32_t i = 0; i < which; i++) {
        const char *bar = strchr(s, '|');
        if (!bar) break;
        s = bar + 1;
    }
    const char *end = strchr(s, '|');
    return expand(fn, s, end ? (size_t)(end - s) : strlen(s), t);
}

/* ---- node kinds ---- */

static const float g_fallbacks[4][4] = { { 1, 1, 1, 1 }, { 0, 0, 0, 1 }, { 0.5f, 0.5f, 0.5f, 1 }, { 0.5f, 0.5f, 1, 1 } };

static Val node_value(Fn *fn, const KlyGraphNode *n, const SgNodeDef *d, uint32_t k);

/* ---- algebraic simplification ----
 * Partially constant expressions are rewritten when a constant makes part
 * of the operation an identity (x + 0, x * 1, lerp(a, b, 0), pow(x, 1),
 * a branch on a constant condition, ...) or lets the constant part be
 * computed once (a remap with constant ranges becomes one multiply-add
 * with the scale and offset folded; a division by a power of two a
 * multiplication). Constants are combined with single IEEE operations
 * (correctly rounded everywhere), so the output still only depends on the
 * graph. Rewrites can change rounding in the last place (remap), never
 * the value of an exact expression. */

static bool all_lanes(const Val *v, uint32_t dim, float x) {
    if (!v->cst) return false;
    uint32_t n = v->t == SG_T_BOOL ? 1 : dim;
    for (uint32_t i = 0; i < n; i++)
        if (v->c[i] != x) return false;
    return true;
}

static bool power_of_two(float x) {
    uint32_t bits;
    memcpy(&bits, &x, sizeof bits);
    uint32_t e = (bits >> 23) & 0xff;
    return x != 0.0f && (bits & 0x7fffffu) == 0 && e > 1 && e < 253; /* normal, with a normal reciprocal */
}

static Val cst_lanes(uint32_t t, const float *c, uint32_t dim) {
    Val v = cst_val(t, NULL);
    for (uint32_t i = 0; i < 4; i++) v.c[i] = c[i < dim ? i : 0];
    for (uint32_t i = dim; i < 4; i++) v.c[i] = t == SG_T_COLOR ? c[i] : 0.0f;
    return v;
}

static bool simplify(Fn *fn, uint32_t op, const Val *in, uint32_t t, uint32_t dim, Val *out) {
    Gen *g = fn->gen;
    switch (op) {
    case SG_OP_ADD:
        if (all_lanes(&in[1], dim, 0.0f)) return *out = in[0], true;
        if (all_lanes(&in[0], dim, 0.0f)) return *out = in[1], true;
        return false;
    case SG_OP_SUB:
        if (all_lanes(&in[1], dim, 0.0f)) return *out = in[0], true;
        if (all_lanes(&in[0], dim, 0.0f)) return *out = expr_val(t, afmt(g, "(-%s)", expr(g, &in[1]))), true;
        return false;
    case SG_OP_MUL:
        for (int s = 0; s < 2; s++) {
            if (all_lanes(&in[s], dim, 1.0f)) return *out = in[1 - s], true;
            if (all_lanes(&in[s], dim, -1.0f)) return *out = expr_val(t, afmt(g, "(-%s)", expr(g, &in[1 - s]))), true;
        }
        return false;
    case SG_OP_DIV: {
        if (all_lanes(&in[1], dim, 1.0f)) return *out = in[0], true;
        if (!in[1].cst) return false;
        float r[4] = { 0, 0, 0, 0 };
        for (uint32_t i = 0; i < dim; i++) {
            if (!power_of_two(in[1].c[i])) return false;
            r[i] = 1.0f / in[1].c[i]; /* exact: x / 2^k == x * 2^-k */
        }
        Val rv = cst_lanes(t, r, dim);
        *out = expr_val(t, afmt(g, "(%s * %s)", expr(g, &in[0]), lit(g, &rv)));
        return true;
    }
    case SG_OP_LERP:
        if (all_lanes(&in[2], dim, 0.0f)) return *out = in[0], true;
        if (all_lanes(&in[2], dim, 1.0f)) return *out = in[1], true;
        if (in[0].cst && in[1].cst && memcmp(in[0].c, in[1].c, sizeof(float) * dim) == 0) return *out = in[0], true;
        return false;
    case SG_OP_CLAMP:
        if (!in[0].cst && all_lanes(&in[1], dim, 0.0f) && all_lanes(&in[2], dim, 1.0f))
            return *out = expr_val(t, afmt(g, "saturate(%s)", expr(g, &in[0]))), true;
        return false;
    case SG_OP_POW:
        if (in[0].cst || !in[1].cst) return false;
        if (all_lanes(&in[1], dim, 1.0f)) return *out = in[0], true;
        if (all_lanes(&in[1], dim, 0.0f)) {
            float one[4] = { 1, 1, 1, 1 };
            return *out = cst_lanes(t, one, dim), true;
        }
        if (all_lanes(&in[1], dim, 2.0f)) {
            const char *x = expr(g, &in[0]);
            return *out = expr_val(t, afmt(g, "(%s * %s)", x, x)), true;
        }
        if (all_lanes(&in[1], dim, 0.5f)) return *out = expr_val(t, afmt(g, "sqrt(%s)", expr(g, &in[0]))), true;
        return false;
    case SG_OP_REMAP:
    case SG_OP_INVLERP: {
        /* remap: out_min + (x - in_min) * (out_max - out_min) / (in_max - in_min)
         * inverse lerp: (x - a) / (b - a) */
        bool remap = op == SG_OP_REMAP;
        const Val *x = remap ? &in[0] : &in[2], *lo = remap ? &in[1] : &in[0], *hi = remap ? &in[2] : &in[1];
        if (x->cst || !lo->cst || !hi->cst || (remap && (!in[3].cst || !in[4].cst))) return false;
        float scale[4] = { 0, 0, 0, 0 }, off[4] = { 0, 0, 0, 0 }, den[4] = { 0, 0, 0, 0 };
        bool unit = true, no_off = true, no_lo = true, pow2 = true;
        for (uint32_t i = 0; i < dim; i++) {
            den[i] = hi->c[i] - lo->c[i];
            if (den[i] == 0.0f || !isfinite(den[i])) return false;
            float num = remap ? in[4].c[i] - in[3].c[i] : 1.0f;
            scale[i] = num / den[i];
            if (!isfinite(scale[i])) return false;
            off[i] = remap ? in[3].c[i] : 0.0f;
            unit = unit && scale[i] == 1.0f;
            no_off = no_off && off[i] == 0.0f;
            no_lo = no_lo && lo->c[i] == 0.0f;
            pow2 = pow2 && power_of_two(den[i]);
        }
        const char *e = expr(g, x);
        if (!no_lo) e = afmt(g, "(%s - %s)", e, lit(g, lo));
        if (!remap && !pow2) {
            /* keep the division (1 / (b - a) would round) with b - a folded */
            Val dv = cst_lanes(t, den, dim);
            e = afmt(g, "(%s / %s)", e, lit(g, &dv));
        } else if (!unit) {
            Val sv = cst_lanes(t, scale, dim);
            e = afmt(g, "(%s * %s)", e, lit(g, &sv));
        }
        if (!no_off) {
            Val ov = cst_lanes(t, off, dim);
            e = afmt(g, "(%s + %s)", e, lit(g, &ov));
        }
        *out = expr_val(t, e);
        return true;
    }
    case SG_OP_BRANCH:
        if (!in[0].cst) return false;
        return *out = in[0].c[0] != 0 ? in[1] : in[2], true;
    case SG_OP_AND:
        if (in[0].cst) return *out = in[0].c[0] != 0 ? in[1] : in[0], true;
        if (in[1].cst) return *out = in[1].c[0] != 0 ? in[0] : in[1], true;
        return false;
    case SG_OP_OR:
        if (in[0].cst) return *out = in[0].c[0] != 0 ? in[0] : in[1], true;
        if (in[1].cst) return *out = in[1].c[0] != 0 ? in[1] : in[0], true;
        return false;
    default: return false;
    }
}

/* Values of every output of a generic node (k = the one asked for; the
 * others are computed when asked). */
static Val generic(Fn *fn, const KlyGraphNode *n, const SgNodeDef *d, uint32_t k) {
    Gen *g = fn->gen;
    if (d->stage == SG_STAGE_FRAGMENT && fn->stage == SG_VERTEX)
        ERR(fn, n->id, "'%s' is only available in the fragment stage (it feeds the vertex offset)", d->title);
    Val ins[SG_MAX_IN];
    bool conn[SG_MAX_IN] = { 0 };
    uint32_t dim = 0;
    bool any_color = false, frag = d->stage == SG_STAGE_FRAGMENT;
    for (uint32_t i = 0; i < d->nin; i++) {
        ins[i] = input(fn, n, d, i, &conn[i]);
        frag = frag || ins[i].frag;
        if (d->in[i].type == SG_T_DYN && conn[i]) {
            uint32_t w = ins[i].t == SG_T_DYN ? 4 : sg_type_dim(ins[i].t);
            any_color = any_color || ins[i].t == SG_T_COLOR;
            if (w > dim) dim = w;
        }
    }
    if (!dim) dim = 1;
    uint32_t dyn_t = any_color && dim == 4 ? SG_T_COLOR : dim_type(dim);
    bool all_cst = true;
    for (uint32_t i = 0; i < d->nin; i++) {
        uint32_t pt = d->in[i].type == SG_T_DYN ? dyn_t : d->in[i].type;
        if (!castable(ins[i].t, pt) && ins[i].t != pt) {
            ERR(fn, n->id, "input '%s' can't take a %s", d->in[i].name, sg_type_pin_name(ins[i].t));
            ins[i] = cst_val(pt, NULL);
        }
        ins[i] = cast(g, ins[i], pt);
        all_cst = all_cst && ins[i].cst;
    }
    uint32_t out_t = d->out[k].type == SG_T_DYN ? dyn_t : d->out[k].type;
    /* constant folding: exact ops on constants, and transcendental ones
     * where their result is exact (sg_eval_exact_special) */
    if (all_cst && d->op != SG_OP_NONE) {
        SgEvalIn ei = { .dim = dim };
        for (uint32_t i = 0; i < d->nin; i++) memcpy(ei.v[i], ins[i].c, sizeof ei.v[i]);
        ei.mode = sg_node_prop_index(d, "op") >= 0 ? sg_prop_int(d, n->props, "op", 0) : 0;
        float out[SG_MAX_OUT][4];
        if (sg_op_exact(d->op) ? sg_eval_op(d->op, &ei, out) : sg_eval_exact_special(d->op, &ei, out)) {
            g->folded++;
            return cst_val(out_t, out[k]);
        }
    }
    /* partially constant expressions: algebraic simplification */
    if (!all_cst && k == 0 && d->nout == 1) {
        Val sv;
        if (simplify(fn, d->op, ins, out_t, dim, &sv)) {
            g->simplified++;
            sv.frag = sv.frag || frag;
            return sv.cst ? sv : temp(fn, n->id, k, sv);
        }
    }
    Tmpl t = { d, n, ins, dyn_t, NULL };
    Val v = expr_val(out_t, expand_variant(fn, d->out[k].tmpl, variant(d, n->props), &t));
    v.frag = frag;
    if (strstr(d->out[k].tmpl, "$m.time")) g->uses_time = true;
    return temp(fn, n->id, k, v);
}

static Val sample(Fn *fn, const KlyGraphNode *n, const SgNodeDef *d, uint32_t k) {
    Gen *g = fn->gen;
    Val ins[SG_MAX_IN];
    bool frag = false;
    for (uint32_t i = 0; i < d->nin; i++) {
        ins[i] = cast(g, input(fn, n, d, i, NULL), d->in[i].type);
        frag = frag || ins[i].frag;
    }
    int ti = sg_node_in_index(d, "texture"), si = sg_node_in_index(d, "sampler");
    const float *fb = g_fallbacks[ins[ti].texdef & 3];
    char fbs[96];
    snprintf(fbs, sizeof fbs, "%s", lit(g, &(Val){ .t = SG_T_VEC4, .cst = true, .c = { fb[0], fb[1], fb[2], fb[3] } }));
    Tmpl t = { d, n, ins, SG_T_VEC4, NULL };
    if (ins[ti].cst) { /* unset texture: its fallback */
        t.main = lit(g, &(Val){ .t = SG_T_VEC4, .cst = true, .c = { fb[0], fb[1], fb[2], fb[3] } });
        Val c = cst_val(SG_T_VEC4, fb);
        if (d->out[k].tmpl[0] == '$' && d->out[k].tmpl[1] == '0' && !d->out[k].tmpl[2]) return cast(g, c, d->out[k].type);
        float out[4] = { 0 };
        const char *sw = strchr(d->out[k].tmpl, '.');
        for (int i = 0; sw && sw[1 + i] && i < 4; i++) out[i] = fb[strchr("rgba", sw[1 + i]) - "rgba"];
        if (!sw) memcpy(out, fb, sizeof out);
        return cst_val(d->out[k].type, out);
    }
    /* one sample per node and function, shared by its outputs */
    uint64_t key = ((uint64_t)n->id << 8) | 0xffu;
    uint64_t at = kly_map_get_or(&fn->memo, key, 0);
    const char *main;
    if (at) {
        main = fn->vals.data[at - 1].e;
    } else {
        const char *m = afmt(g, "%s.m", fn->ctx);
        bool vtx = fn->stage == SG_VERTEX;
        char *call;
        if (strcmp(d->name, "texture.triplanar") == 0)
            call = afmt(g, "sg_triplanar(%s, %s, %s, %s, %s, %s, %s, %s, %s)", m, expr(g, &ins[ti]), expr(g, &ins[si]),
                        expr(g, &ins[1]), expr(g, &ins[2]), expr(g, &ins[4]), expr(g, &ins[5]), fbs, vtx ? "true" : "false");
        else if (strcmp(d->name, "texture.sample_lod") == 0 || vtx)
            call = afmt(g, "sg_sample_level(%s, %s, %s, %s, %s, %s)", m, expr(g, &ins[ti]), expr(g, &ins[si]), expr(g, &ins[1]),
                        d->nin > 3 ? expr(g, &ins[3]) : "0.0", fbs);
        else
            call = afmt(g, "sg_sample(%s, %s, %s, %s, %s)", m, expr(g, &ins[ti]), expr(g, &ins[si]), expr(g, &ins[1]), fbs);
        Val s = temp(fn, n->id, 0, expr_val(SG_T_VEC4, call));
        main = s.e;
        kly_vec_push(&fn->vals, s);
        kly_map_set(&fn->memo, key, fn->vals.len);
    }
    t.main = main;
    Val v = expr_val(d->out[k].type, expand(fn, d->out[k].tmpl, strlen(d->out[k].tmpl), &t));
    v.frag = frag;
    return v; /* swizzles of the sample: no temporaries */
}

static Val swizzle(Fn *fn, const KlyGraphNode *n, const SgNodeDef *d) {
    Gen *g = fn->gen;
    const char *mask = sg_prop_str(d, n->props, "mask");
    size_t len = strlen(mask);
    char sw[5] = { 0 };
    bool ok = len >= 1 && len <= 4;
    for (size_t i = 0; ok && i < len; i++) {
        const char *p = strchr("xyzwrgba", mask[i]);
        ok = p && mask[i];
        if (ok) sw[i] = "xyzwxyzw"[p - "xyzwrgba"];
    }
    if (!ok) {
        ERR(fn, n->id, "swizzle mask '%s' is not 1-4 of xyzw / rgba", mask);
        return cst_val(SG_T_FLOAT, NULL);
    }
    Val in = cast(g, input(fn, n, d, 0, NULL), SG_T_VEC4);
    uint32_t t = dim_type((uint32_t)len);
    if (in.cst) {
        float c[4] = { 0 };
        for (size_t i = 0; i < len; i++) c[i] = in.c[strchr("xyzw", sw[i]) - "xyzw"];
        g->folded++;
        return cst_val(t, c);
    }
    Val v = expr_val(t, afmt(g, "%s.%s", in.e, sw));
    v.frag = in.frag;
    return temp(fn, n->id, 0, v);
}

static Val param(Fn *fn, const KlyGraphNode *n, const SgNodeDef *d) {
    Gen *g = fn->gen;
    Param *p = find_param(g, sg_prop_str(d, n->props, "name"));
    if (!p) return cst_val(d->out[0].type, NULL);
    const char *m = afmt(g, "%s.m", fn->ctx);
    Val v;
    Val def = cst_val(p->mtype == KLY_MPARAM_FLOAT || p->mtype == KLY_MPARAM_BOOL ? SG_T_FLOAT : SG_T_VEC4, p->def);
    switch (p->mtype) {
    case KLY_MPARAM_TEXTURE:
        v = expr_val(SG_T_TEX, afmt(g, "sg_param_tex(%s, %u)", m, p->offset));
        v.texdef = (uint8_t)p->texdef;
        break;
    case KLY_MPARAM_BOOL: v = expr_val(SG_T_BOOL, afmt(g, "(sg_param1(%s, %u, %s) != 0.0)", m, p->offset, lit(g, &def))); break;
    case KLY_MPARAM_FLOAT: v = expr_val(SG_T_FLOAT, afmt(g, "sg_param1(%s, %u, %s)", m, p->offset, lit(g, &def))); break;
    default: v = expr_val(d->out[0].type, afmt(g, "sg_param4(%s, %u, %s)", m, p->offset, lit(g, &def))); break;
    }
    v = temp(fn, n->id, 0, v);
    v.from_param = true;
    memcpy(v.pdef, p->def, sizeof v.pdef);
    v.texdef = (uint8_t)p->texdef;
    return v;
}

static Val constant(const KlyGraphNode *n, const SgNodeDef *d) {
    float c[4] = { 0 };
    if (strcmp(d->name, "const.pi") == 0) c[0] = 3.14159265f;
    else sg_prop_vec(d, n->props, "value", c);
    return cst_val(d->out[0].type, c);
}

static Val sampler_state(const KlyGraphNode *n, const SgNodeDef *d) {
    float c[4] = { (float)(sg_prop_int(d, n->props, "filter", 0) * 3 + sg_prop_int(d, n->props, "wrap", 0)), 0, 0, 0 };
    return cst_val(SG_T_SAMPLER, c);
}

/* ---- custom Slang nodes ---- */

static Val custom(Fn *fn, const KlyGraphNode *n, const SgNodeDef *d, const char *pin) {
    Gen *g = fn->gen;
    SgDecl ins[16], outs[16];
    uint32_t ni = 0, no = 0;
    char err[96];
    if (!sg_parse_decls(sg_prop_str(d, n->props, "inputs"), ins, 16, &ni, err, sizeof err) ||
        !sg_parse_decls(sg_prop_str(d, n->props, "outputs"), outs, 16, &no, err, sizeof err)) {
        ERR(fn, n->id, "custom node: %s", err);
        return cst_val(SG_T_FLOAT, NULL);
    }
    int k = -1;
    for (uint32_t i = 0; i < no; i++)
        if (strcmp(outs[i].name, pin) == 0) k = (int)i;
    if (k < 0) {
        ERR(fn, n->id, "custom node has no output '%s'", pin);
        return cst_val(SG_T_FLOAT, NULL);
    }
    /* the function, once per node */
    uint64_t fkey = kly_hash_combine(0x63757374ull, ((uint64_t)fn->sub << 32) | n->id);
    if (!kly_map_has(&g->done, fkey)) {
        kly_map_set(&g->done, fkey, 1);
        Chunk c = { 0 };
        KlyStrBuf sig = { 0 };
        kly_sb_appendf(&sig, "void sg_custom_%u(SgMaterial m", n->id);
        for (uint32_t i = 0; i < ni; i++) kly_sb_appendf(&sig, ", %s %s", sg_type_slang(ins[i].type), ins[i].name);
        for (uint32_t i = 0; i < no; i++) kly_sb_appendf(&sig, ", out %s %s", sg_type_slang(outs[i].type), outs[i].name);
        kly_sb_append_c(&sig, ") {");
        chunk_line(&c, fn->sub, n->id, "// custom node %u", n->id);
        chunk_line(&c, fn->sub, n->id, "%s", kly_sb_cstr(&sig));
        for (uint32_t i = 0; i < no; i++) {
            Val z = cst_val(outs[i].type, NULL);
            if (outs[i].type == SG_T_TEX) z.c[0] = -1;
            if (outs[i].type == SG_T_MAT3 || outs[i].type == SG_T_MAT4) continue;
            chunk_line(&c, fn->sub, n->id, "    %s = %s;", outs[i].name, lit(g, &z));
        }
        chunk_line(&c, 0, 0, "#line 1 \"sgnode-%u-%u\"", fn->sub, n->id);
        chunk_text(&c, sg_prop_str(d, n->props, "code"));
        c.reset_after = true;
        chunk_line(&c, 0, 0, "}");
        kly_sb_free(&sig);
        kly_vec_push(&g->chunks, c);
    }
    /* the call, once per node and function */
    uint64_t key = ((uint64_t)n->id << 8) | 0xfeu;
    if (!kly_map_has(&fn->memo, key)) {
        kly_map_set(&fn->memo, key, 1);
        KlyStrBuf call = { 0 };
        kly_sb_appendf(&call, "sg_custom_%u(%s.m", n->id, fn->ctx);
        for (uint32_t i = 0; i < ni; i++) {
            const char *sp = NULL;
            KlyGraphId src = kly_graph_input_source(fn->g, n->id, ins[i].name, &sp);
            Val v = src ? eval(fn, src, sp) : cst_val(ins[i].type, NULL);
            if (!src && ins[i].type == SG_T_TEX) v.c[0] = -1;
            if (!src && (ins[i].type == SG_T_MAT3 || ins[i].type == SG_T_MAT4)) v = semantic_default(fn, n->id, SG_D_NONE, ins[i].type);
            if (!castable(v.t, ins[i].type) && v.t != ins[i].type) ERR(fn, n->id, "input '%s' can't take a %s", ins[i].name, sg_type_pin_name(v.t));
            else v = cast(g, v, ins[i].type);
            kly_sb_appendf(&call, ", %s", expr(g, &v));
        }
        for (uint32_t i = 0; i < no; i++) {
            chunk_line(fn->out, fn->sub, n->id, "    %s n%u_%s;", sg_type_slang(outs[i].type), n->id, outs[i].name);
            kly_sb_appendf(&call, ", n%u_%s", n->id, outs[i].name);
        }
        chunk_line(fn->out, fn->sub, n->id, "    %s);", kly_sb_cstr(&call));
        kly_map_set(&g->emitted, ((uint64_t)fn->sub << 32) | n->id, 1);
        kly_sb_free(&call);
    }
    return expr_val(outs[k].type, afmt(g, "n%u_%s", n->id, outs[k].name));
}

/* ---- subgraphs ---- */

typedef struct Port {
    KlyGraphId node;
    const char *name;
    uint32_t type;
} Port;
typedef KlyVec(Port) PortVec;

/* Input (or output) ports of a subgraph, by node id. */
static void ports(const KlyGraph *sg, bool outputs, PortVec *out) {
    for (uint32_t i = 0; i < kly_graph_node_count(sg); i++) {
        KlyGraphNode n = kly_graph_node_at(sg, i);
        if (!is_type(&n, outputs ? KLY_GRAPH_NODE_OUTPUT : KLY_GRAPH_NODE_INPUT) || !n.props) continue;
        const KlyGraphPort *p = n.props;
        kly_vec_push(out, ((Port){ n.id, p->name ? p->name : "", sg_type_from_pin(p->type) }));
    }
}

/* Emits sg_sub<id>_<stage> (and its output struct) once. */
static bool subgraph_function(Fn *caller, KlyGraph *sg, KlyGraphId sid, const PortVec *in, const PortVec *outs) {
    Gen *g = caller->gen;
    uint64_t key = kly_hash_combine(0x737562ull, ((uint64_t)sid << 1) | caller->stage);
    if (kly_map_has(&g->done, key)) return true;
    kly_map_set(&g->done, key, 1);
    uint64_t skey = kly_hash_combine(0x737472ull, sid);
    if (!kly_map_has(&g->done, skey)) {
        kly_map_set(&g->done, skey, 1);
        Chunk c = { 0 };
        chunk_line(&c, 0, 0, "// subgraph %u \"%s\"", sid, kly_graph_subgraph_name(sg));
        chunk_line(&c, 0, 0, "struct SgSub%uOut {", sid);
        kly_vec_foreach(const Port, p, outs) chunk_line(&c, sid, p->node, "    %s %s;", sg_type_slang(p->type), p->name);
        if (!outs->len) chunk_line(&c, 0, 0, "    float unused;");
        chunk_line(&c, 0, 0, "};");
        kly_vec_push(&g->chunks, c);
    }
    Chunk body = { 0 };
    Fn f = { .gen = g, .g = sg, .sub = sid, .stage = caller->stage, .ctx = caller->ctx, .out = &body, .depth = caller->depth + 1 };
    const char *names[64];
    Val vals[64];
    uint32_t np = 0;
    KlyStrBuf sig = { 0 };
    kly_sb_appendf(&sig, "SgSub%uOut sg_sub%u_%s(%s %s", sid, sid, caller->stage == SG_VERTEX ? "v" : "p",
                   caller->stage == SG_VERTEX ? "SgVertex" : "SgPixel", caller->ctx);
    kly_vec_foreach(const Port, p, in) {
        if (np >= 64) break;
        names[np] = p->name;
        vals[np] = expr_val(p->type, afmt(g, "a_%s", p->name));
        kly_sb_appendf(&sig, ", %s a_%s", sg_type_slang(p->type), p->name);
        np++;
    }
    kly_sb_append_c(&sig, ") {");
    f.port_names = names;
    f.port_vals = vals;
    f.port_count = np;
    chunk_line(&body, 0, 0, "%s", kly_sb_cstr(&sig));
    chunk_line(&body, 0, 0, "    SgSub%uOut o;", sid);
    kly_vec_foreach(const Port, p, outs) {
        const char *sp = NULL;
        KlyGraphId src = kly_graph_input_source(sg, p->node, "value", &sp);
        Val v = src ? eval(&f, src, sp) : cst_val(p->type, NULL);
        if (!castable(v.t, p->type) && v.t != p->type) ERR(&f, p->node, "output '%s' can't take a %s", p->name, sg_type_pin_name(v.t));
        else v = cast(g, v, p->type);
        chunk_line(&body, sid, p->node, "    o.%s = %s;", p->name, expr(g, &v));
    }
    chunk_line(&body, 0, 0, "    return o;");
    chunk_line(&body, 0, 0, "}");
    kly_sb_free(&sig);
    kly_map_free(&f.memo);
    kly_vec_free(&f.vals);
    kly_vec_push(&g->chunks, body); /* after any function it calls */
    return true;
}

static Val subgraph_call(Fn *fn, const KlyGraphNode *n, const char *pin) {
    Gen *g = fn->gen;
    uint32_t sid = n->props ? ((const KlyGraphSubgraphRef *)n->props)->subgraph : 0;
    KlyGraph *sg = kly_graph_subgraph((KlyGraph *)g->root, sid);
    if (!sg) {
        ERR(fn, n->id, "missing subgraph %u", sid);
        return cst_val(SG_T_FLOAT, NULL);
    }
    if (fn->depth > 16) {
        ERR(fn, n->id, "subgraphs nest too deeply");
        return cst_val(SG_T_FLOAT, NULL);
    }
    PortVec in = { 0 }, outs = { 0 };
    ports(sg, false, &in);
    ports(sg, true, &outs);
    Val r = cst_val(SG_T_FLOAT, NULL);
    bool ok = true;
    for (uint32_t pass = 0; pass < 2; pass++)
        kly_vec_foreach(Port, p, pass ? &outs : &in) {
            if (!sg_ident_ok(p->name) || !p->type || p->type == SG_T_DYN) {
                ERR(fn, n->id, "subgraph %u: port '%s' needs a name and a fixed type", sid, p->name);
                ok = false;
            }
        }
    if (ok) {
        subgraph_function(fn, sg, sid, &in, &outs);
        uint64_t key = ((uint64_t)n->id << 8) | 0xfdu;
        if (!kly_map_has(&fn->memo, key)) {
            kly_map_set(&fn->memo, key, 1);
            KlyStrBuf call = { 0 };
            kly_sb_appendf(&call, "    SgSub%uOut n%u = sg_sub%u_%s(%s", sid, n->id, sid, fn->stage == SG_VERTEX ? "v" : "p", fn->ctx);
            kly_vec_foreach(Port, p, &in) {
                const char *sp = NULL;
                KlyGraphId src = kly_graph_input_source(fn->g, n->id, p->name, &sp);
                Val v = src ? eval(fn, src, sp) : cst_val(p->type, NULL);
                if (!src && p->type == SG_T_TEX) v.c[0] = -1;
                if (!castable(v.t, p->type) && v.t != p->type) ERR(fn, n->id, "input '%s' can't take a %s", p->name, sg_type_pin_name(v.t));
                else v = cast(g, v, p->type);
                kly_sb_appendf(&call, ", %s", expr(g, &v));
            }
            kly_sb_append_c(&call, ");");
            chunk_line(fn->out, fn->sub, n->id, "%s", kly_sb_cstr(&call));
            kly_map_set(&g->emitted, ((uint64_t)fn->sub << 32) | n->id, 1);
            kly_sb_free(&call);
        }
        kly_vec_foreach(Port, p, &outs) if (strcmp(p->name, pin) == 0) r = expr_val(p->type, afmt(g, "n%u.%s", n->id, p->name));
    }
    kly_vec_free(&in);
    kly_vec_free(&outs);
    return r;
}

/* ---- evaluation ---- */

static Val node_value(Fn *fn, const KlyGraphNode *n, const SgNodeDef *d, uint32_t k) {
    switch (d->kind) {
    case SG_K_CONST: return constant(n, d);
    case SG_K_PARAM: return param(fn, n, d);
    case SG_K_SAMPLER: return sampler_state(n, d);
    case SG_K_SWIZZLE: return swizzle(fn, n, d);
    case SG_K_SAMPLE: return sample(fn, n, d, k);
    case SG_K_CONV: {
        Val v = input(fn, n, d, 0, NULL);
        return cast(fn->gen, v, d->out[0].type);
    }
    case SG_K_MASTER:
        ERR(fn, n->id, "an output node has no outputs to connect");
        return cst_val(SG_T_FLOAT, NULL);
    default: return generic(fn, n, d, k);
    }
}

static Val eval(Fn *fn, KlyGraphId node, const char *pin) {
    KlyGraphNode n;
    if (!kly_graph_node(fn->g, node, &n)) return cst_val(SG_T_FLOAT, NULL);
    if (is_type(&n, KLY_GRAPH_NODE_INPUT)) {
        const KlyGraphPort *p = n.props;
        for (uint32_t i = 0; p && p->name && i < fn->port_count; i++)
            if (strcmp(fn->port_names[i], p->name) == 0) return fn->port_vals[i];
        return cst_val(SG_T_FLOAT, NULL);
    }
    if (is_type(&n, KLY_GRAPH_NODE_SUBGRAPH)) return subgraph_call(fn, &n, pin);
    if (is_type(&n, "graph.reroute")) {
        const char *sp = NULL;
        KlyGraphId src = kly_graph_input_source(fn->g, n.id, "in", &sp);
        return src ? eval(fn, src, sp) : cst_val(SG_T_FLOAT, NULL);
    }
    const SgNodeDef *d = node_def(&n);
    if (!d) {
        ERR(fn, node, "unknown node type '%s'", n.type);
        return cst_val(SG_T_FLOAT, NULL);
    }
    if (d->kind == SG_K_CUSTOM) return custom(fn, &n, d, pin);
    int k = sg_node_out_index(d, pin);
    if (k < 0) {
        ERR(fn, node, "no output '%s'", pin);
        return cst_val(SG_T_FLOAT, NULL);
    }
    uint64_t key = ((uint64_t)node << 8) | (uint32_t)k;
    uint64_t at = kly_map_get_or(&fn->memo, key, 0);
    if (at) return fn->vals.data[at - 1];
    if (fn->depth > 4096) {
        ERR(fn, node, "graph too deep");
        return cst_val(SG_T_FLOAT, NULL);
    }
    fn->depth++;
    Val v = node_value(fn, &n, d, (uint32_t)k);
    fn->depth--;
    if (strcmp(d->name, "input.time") == 0) fn->gen->uses_time = true;
    kly_vec_push(&fn->vals, v);
    kly_map_set(&fn->memo, key, fn->vals.len);
    return v;
}

/* ---- the material functions ---- */

typedef struct Master {
    KlyGraphNode n;
    const SgNodeDef *d;
} Master;

static bool find_master(Gen *g, Master *m) {
    uint32_t found = 0;
    for (uint32_t i = 0; i < kly_graph_node_count(g->root); i++) {
        KlyGraphNode n = kly_graph_node_at(g->root, i);
        const SgNodeDef *d = node_def(&n);
        if (!d || d->kind != SG_K_MASTER) continue;
        if (!found++) m->n = n, m->d = d;
    }
    return found == 1;
}

/* A master input, cast to its pin type, with its connection state. */
static Val master_in(Fn *fn, const Master *m, const char *pin, bool *connected) {
    int k = sg_node_in_index(m->d, pin);
    if (k < 0) {
        if (connected) *connected = false;
        return cst_val(SG_T_FLOAT, NULL);
    }
    Val v = input(fn, &m->n, m->d, (uint32_t)k, connected);
    uint32_t t = m->d->in[k].type;
    if (!castable(v.t, t) && v.t != t) {
        ERR(fn, m->n.id, "input '%s' can't take a %s", pin, sg_type_pin_name(v.t));
        return cst_val(t, NULL);
    }
    return cast(fn->gen, v, t);
}

/* The rgb of a colour value. */
static const char *rgb(Gen *g, const Val *v) {
    if (v->cst) return lit(g, &(Val){ .t = SG_T_VEC3, .cst = true, .c = { v->c[0], v->c[1], v->c[2] } });
    return afmt(g, "%s.rgb", v->e);
}

static void fallback_of(const Val *v, float *out, uint32_t n) {
    if (v->cst) memcpy(out, v->c, sizeof(float) * n);
    else if (v->from_param) memcpy(out, v->pdef, sizeof(float) * n);
}

/* ---- node previews inside a subgraph ---- */

#define PV_MAX_DEPTH 16u
#define PV_MAX_PORTS 64u

/* The subgraph a node instantiates (0 = none). */
static KlyGraphId instance_sub(const KlyGraph *g, KlyGraphId node) {
    KlyGraphNode n;
    if (!kly_graph_node(g, node, &n) || !is_type(&n, KLY_GRAPH_NODE_SUBGRAPH) || !n.props) return 0;
    return ((const KlyGraphSubgraphRef *)n.props)->subgraph;
}

/* The first instance chain from g down to the subgraph `target`, depth
 * first in node order (the representative a subgraph opened on its own is
 * previewed in); its length, 0 = none. */
static uint32_t find_path(KlyGraph *root, const KlyGraph *g, KlyGraphId target, KlyGraphId *path, uint32_t depth) {
    if (depth >= PV_MAX_DEPTH) return 0;
    for (uint32_t i = 0; i < kly_graph_node_count(g); i++) {
        KlyGraphNode n = kly_graph_node_at(g, i);
        KlyGraphId sid = instance_sub(g, n.id);
        if (!sid) continue;
        path[depth] = n.id;
        if (sid == target) return depth + 1;
        const KlyGraph *sg = kly_graph_subgraph(root, sid);
        uint32_t r = sg ? find_path(root, sg, target, path, depth + 1) : 0;
        if (r) return r;
    }
    return 0;
}

/* What the instances on the path pass a subgraph opened on its own: each
 * level is a function of the one above (sg_pv_in<L>, emitted as helper
 * chunks), so the subgraph's nodes preview with the values the instance
 * gives them. Constants pass as they are (folded downstream); the rest
 * reads `pvi.<port>` (*level = the last function, which the surface calls
 * into pvi). False when the path doesn't lead to view (then: zeros). */
static bool instance_inputs(Gen *g, const KlyGraph *view, const KlyGraphId *path, uint32_t len, const PortVec *view_in,
                            Val *vals, uint32_t *level) {
    KlyGraph *root = (KlyGraph *)g->root;
    if (!len || len > PV_MAX_DEPTH) return false;
    const KlyGraph *at = root;
    for (uint32_t i = 0; i < len && at; i++) {
        KlyGraphId sid = instance_sub(at, path[i]);
        at = sid ? kly_graph_subgraph(root, sid) : NULL;
    }
    if (at != view) return false;
    const char *names[PV_MAX_PORTS];
    Val prev[PV_MAX_PORTS];
    bool prev_cst[PV_MAX_PORTS];
    uint32_t np = 0;
    at = root;
    KlyGraphId at_sub = 0;
    for (uint32_t L = 0; L < len; L++) {
        KlyGraphId sid = instance_sub(at, path[L]);
        KlyGraph *sg = kly_graph_subgraph(root, sid);
        PortVec in = { 0 };
        ports(sg, false, &in);
        Chunk c = { 0 };
        chunk_line(&c, 0, 0, "// node previews: what instance %u passes subgraph %u", path[L], sid);
        chunk_line(&c, 0, 0, "struct SgPvIn%u {", L);
        kly_vec_foreach(const Port, p, &in)
            if (sg_ident_ok(p->name) && p->type && p->type != SG_T_DYN) chunk_line(&c, 0, 0, "    %s %s;", sg_type_slang(p->type), p->name);
        chunk_line(&c, 0, 0, "    float unused;");
        chunk_line(&c, 0, 0, "};");
        chunk_line(&c, 0, 0, "SgPvIn%u sg_pv_in%u(SgPixel p) {", L, L);
        if (L) chunk_line(&c, 0, 0, "    SgPvIn%u a = sg_pv_in%u(p);", L - 1, L - 1);
        chunk_line(&c, 0, 0, "    SgPvIn%u o;", L);
        chunk_line(&c, 0, 0, "    o.unused = 0.0;");
        Fn f = { .gen = g, .g = at, .sub = at_sub, .stage = SG_FRAGMENT, .ctx = "p", .out = &c, .depth = L + 1 };
        Val pv[PV_MAX_PORTS];
        for (uint32_t i = 0; i < np; i++) pv[i] = prev_cst[i] ? prev[i] : expr_val(prev[i].t, afmt(g, "a.%s", names[i]));
        f.port_names = names;
        f.port_vals = pv;
        f.port_count = np;
        const char *nn[PV_MAX_PORTS];
        Val nv[PV_MAX_PORTS];
        bool nc[PV_MAX_PORTS];
        uint32_t nn_count = 0;
        kly_vec_foreach(const Port, p, &in) {
            if (nn_count >= PV_MAX_PORTS || !sg_ident_ok(p->name) || !p->type || p->type == SG_T_DYN) continue;
            const char *sp = NULL;
            KlyGraphId src = kly_graph_input_source(at, path[L], p->name, &sp);
            Val v = src ? eval(&f, src, sp) : cst_val(p->type, NULL);
            if (!castable(v.t, p->type) && v.t != p->type) v = cst_val(p->type, NULL), src = 0;
            else v = cast(g, v, p->type);
            if (!src && p->type == SG_T_TEX) v.c[0] = -1; /* no texture: a sample's default */
            nn[nn_count] = p->name;
            nv[nn_count] = v;
            nc[nn_count] = v.cst;
            if (!v.cst) chunk_line(&c, at_sub, path[L], "    o.%s = %s;", p->name, expr(g, &v));
            nn_count++;
        }
        chunk_line(&c, 0, 0, "    return o;");
        chunk_line(&c, 0, 0, "}");
        kly_map_free(&f.memo);
        kly_vec_free(&f.vals);
        kly_vec_free(&in);
        kly_vec_push(&g->chunks, c); /* after any function it calls */
        for (uint32_t i = 0; i < nn_count; i++) names[i] = nn[i], prev[i] = nv[i], prev_cst[i] = nc[i];
        np = nn_count;
        at = sg;
        at_sub = sid;
    }
    /* the view's ports, by name */
    uint32_t k = 0;
    kly_vec_foreach(const Port, pt, view_in) {
        if (k >= PV_MAX_PORTS) break;
        for (uint32_t i = 0; i < np; i++)
            if (strcmp(names[i], pt->name) == 0)
                vals[k] = prev_cst[i] ? prev[i] : expr_val(prev[i].t, afmt(g, "pvi.%s", names[i]));
        k++;
    }
    *level = len - 1;
    return true;
}

bool sg_generate(const KlyGraph *graph, KlyShaderGraphOutput *out, bool validated, const SgPreviewReq *pv) {
    memset(out, 0, sizeof *out);
    /* a preview of a node inside a subgraph opened on its own: the subgraph's
     * body with the inputs an instance passes it (the path's, else the
     * first instance found; none: zeros), in the root's context */
    const KlyGraph *view = graph;
    if (pv) graph = kly_graph_root(view);
    KlyGraphId view_sub = kly_graph_subgraph_id(view);
    if (!validated && kly_graph_validate(graph, &out->diags)) return false;
    Gen g = { .root = graph, .diags = &out->diags };
    kly_arena_init(&g.arena, 16384);
    collect_params(&g);
    Master m;
    memset(&m, 0, sizeof m);
    if (pv) {
        /* a node preview: an unlit surface showing the node's value, the
         * graph's own output (if any) left out */
        m.d = sg_node_find("output.unlit");
        m.n.id = pv->node;
        m.n.props = NULL;
    } else if (!find_master(&g, &m)) {
        if (!kly_graph_diag_count(&out->diags, 0, 0, KLY_GRAPH_ERROR))
            kly_graph_report(&out->diags, graph, 0, KLY_GRAPH_ERROR, "the graph needs exactly one output node (PBR, Toon or Unlit)");
        g.failed = true;
    }
    Chunk vbody = { 0 }, abody = { 0 }, sbody = { 0 };
    KlyMaterialShaderData *sd = &out->data;
    uint32_t model = KLY_MATERIAL_MODEL_PBR;
    bool vertex_offset = false;
    if (!g.failed) {
        model = m.d->master == SG_M_TOON ? KLY_MATERIAL_MODEL_TOON : m.d->master == SG_M_UNLIT ? KLY_MATERIAL_MODEL_UNLIT
                                                                                             : KLY_MATERIAL_MODEL_PBR;
        int64_t blend = pv ? 0 : sg_prop_int(m.d, m.n.props, "blend", 0);
        bool ds = !pv && sg_prop_int(m.d, m.n.props, "double_sided", 0) != 0;
        /* masked: the alpha test dithered under temporal AA (hair cards, foliage) */
        bool dither = !pv && blend == 1 && sg_prop_int(m.d, m.n.props, "alpha_dither", 0) != 0;
        bool nworld = !pv && sg_prop_int(m.d, m.n.props, "normal_space", 0) == 1;
        bool oworld = !pv && sg_prop_int(m.d, m.n.props, "offset_space", 0) == 1;
        /* vertex stage */
        Fn vf = { .gen = &g, .g = graph, .stage = SG_VERTEX, .ctx = "v", .out = &vbody };
        chunk_line(&vbody, 0, 0, "float3 sg_vertex_offset(SgVertex v) {");
        Val off = pv ? cst_val(SG_T_VEC3, NULL) : master_in(&vf, &m, "vertex_offset", NULL);
        vertex_offset = !(off.cst && off.c[0] == 0 && off.c[1] == 0 && off.c[2] == 0);
        chunk_line(&vbody, 0, vertex_offset ? m.n.id : 0, "    return %s;", expr(&g, &off));
        chunk_line(&vbody, 0, 0, "}");
        /* Its animated addends alone (split as the CPU's static part is,
         * kly/shader_graph.h): what cs_terrain_offset adds where the CPU
         * has put the static part into the terrain's vertices. */
        chunk_line(&abody, 0, 0, "float3 sg_vertex_offset_animated(SgVertex v) {");
        Val aoff = cst_val(SG_T_VEC3, NULL);
        KlyGraphDiagList fd = { 0 };
        KlyGraph *flat = !pv && vertex_offset && !g.failed ? kly_graph_flatten(graph, &fd) : NULL;
        kly_vec_free(&fd);
        if (flat) {
            SgOffsetTermVec terms = { 0 };
            sg_offset_animated_terms(flat, m.n.id, sd, &terms);
            /* the same nodes as above (their diagnostics are reported there) */
            KlyGraphDiagList scratch = { 0 }, *keep = g.diags;
            g.diags = &scratch;
            Fn af = { .gen = &g, .g = flat, .stage = SG_VERTEX, .ctx = "v", .out = &abody };
            bool first = true;
            kly_vec_foreach(const SgOffsetTerm, t, &terms) {
                Val v = eval(&af, t->node, t->pin);
                for (uint32_t i = t->nc; i-- > 0;) v = cast(&g, v, t->chain[i]);
                const char *e = expr(&g, &v);
                if (first) aoff = t->neg ? expr_val(SG_T_VEC3, afmt(&g, "(-(%s))", e)) : v;
                else aoff = expr_val(SG_T_VEC3, afmt(&g, "(%s %s (%s))", expr(&g, &aoff), t->neg ? "-" : "+", e));
                first = false;
            }
            g.diags = keep;
            kly_vec_free(&scratch);
            kly_map_free(&af.memo);
            kly_vec_free(&af.vals);
            kly_vec_free(&terms);
            kly_graph_destroy(flat);
        }
        chunk_line(&abody, 0, 0, "    return %s;", expr(&g, &aoff));
        chunk_line(&abody, 0, 0, "}");
        kly_vec_clear(&abody.lines); /* the flattened graph's ids aren't the graph's */
        /* fragment stage */
        Fn sf = { .gen = &g, .g = graph, .stage = SG_FRAGMENT, .ctx = "p", .out = &sbody };
        PortVec view_in = { 0 };
        const char *view_names[64];
        Val view_vals[64];
        if (pv && view_sub) {
            sf.g = view;
            sf.sub = view_sub;
            ports(view, false, &view_in);
            uint32_t np = 0;
            kly_vec_foreach(const Port, pt, &view_in) {
                if (np >= 64) break;
                view_names[np] = pt->name;
                view_vals[np] = cst_val(pt->type && pt->type != SG_T_DYN ? pt->type : SG_T_FLOAT, NULL);
                if (pt->type == SG_T_TEX) view_vals[np].c[0] = -1; /* no texture: the sample's default */
                np++;
            }
            sf.port_names = view_names;
            sf.port_vals = view_vals;
            sf.port_count = np;
        }
        KlyGraphId found[PV_MAX_DEPTH];
        const KlyGraphId *path = pv ? pv->path : NULL;
        uint32_t path_len = pv && pv->path ? pv->path_len : 0;
        uint32_t pv_level = 0;
        bool pv_ctx = pv && view_sub && instance_inputs(&g, view, path, path_len, &view_in, view_vals, &pv_level);
        if (pv && view_sub && !pv_ctx) { /* no path, or one that doesn't lead here: the first instance */
            path_len = find_path((KlyGraph *)graph, graph, view_sub, found, 0);
            pv_ctx = instance_inputs(&g, view, found, path_len, &view_in, view_vals, &pv_level);
        }
        chunk_line(&sbody, 0, 0, "SgSurface sg_surface(SgPixel p) {");
        if (pv_ctx) chunk_line(&sbody, 0, 0, "    SgPvIn%u pvi = sg_pv_in%u(p);", pv_level, pv_level);
        chunk_line(&sbody, 0, 0, "    SgSurface s = sg_surface_default();");
        Val base;
        if (pv) { /* the value as a colour: floats grey, vectors xyz as rgb, clamped */
            Val v = eval(&sf, pv->node, pv->pin);
            if (v.t == SG_T_BOOL) v = cast(&g, v, SG_T_FLOAT);
            if (!castable(v.t, SG_T_VEC3) && v.t != SG_T_VEC3) {
                ERR(&sf, pv->node, "a %s output can't be previewed", sg_type_pin_name(v.t));
                v = cst_val(SG_T_VEC3, NULL);
            }
            v = cast(&g, v, SG_T_VEC3);
            base = expr_val(SG_T_COLOR, afmt(&g, "float4(saturate(%s), 1.0)", expr(&g, &v)));
        } else {
            base = master_in(&sf, &m, model == KLY_MATERIAL_MODEL_UNLIT ? "color" : "base_color", NULL);
        }
        chunk_line(&sbody, 0, m.n.id, "    s.base_color = %s;", rgb(&g, &base));
        Val alpha = pv ? cst_val(SG_T_FLOAT, (float[4]){ 1 }) : master_in(&sf, &m, "alpha", NULL);
        chunk_line(&sbody, 0, m.n.id, "    s.alpha = %s;", expr(&g, &alpha));
        Val cutoff = pv ? cst_val(SG_T_FLOAT, (float[4]){ 0.5f }) : master_in(&sf, &m, "alpha_cutoff", NULL);
        chunk_line(&sbody, 0, m.n.id, "    s.alpha_cutoff = %s;", expr(&g, &cutoff));
        Val metallic = cst_val(SG_T_FLOAT, NULL), roughness = cst_val(SG_T_FLOAT, (float[4]){ 0.5f }),
            emissive = cst_val(SG_T_COLOR, NULL);
        if (model != KLY_MATERIAL_MODEL_UNLIT) {
            if (model == KLY_MATERIAL_MODEL_PBR) {
                metallic = master_in(&sf, &m, "metallic", NULL);
                chunk_line(&sbody, 0, m.n.id, "    s.metallic = %s;", expr(&g, &metallic));
            }
            roughness = master_in(&sf, &m, "roughness", NULL);
            chunk_line(&sbody, 0, m.n.id, "    s.roughness = %s;", expr(&g, &roughness));
            Val normal = master_in(&sf, &m, "normal", NULL);
            chunk_line(&sbody, 0, m.n.id, "    s.normal = %s;", expr(&g, &normal));
            emissive = master_in(&sf, &m, "emissive", NULL);
            chunk_line(&sbody, 0, m.n.id, "    s.emissive = %s;", rgb(&g, &emissive));
            if (model == KLY_MATERIAL_MODEL_PBR) {
                Val occ = master_in(&sf, &m, "occlusion", NULL);
                chunk_line(&sbody, 0, m.n.id, "    s.occlusion = %s;", expr(&g, &occ));
            } else {
                Val wrap = master_in(&sf, &m, "wrap", NULL);
                chunk_line(&sbody, 0, m.n.id, "    s.wrap = %s;", expr(&g, &wrap));
                Val bands = master_in(&sf, &m, "bands", NULL);
                chunk_line(&sbody, 0, m.n.id, "    s.toon = %s;", expr(&g, &bands));
                Val ramp = master_in(&sf, &m, "ramp", NULL);
                chunk_line(&sbody, 0, m.n.id, "    s.ramp = %s;", expr(&g, &ramp));
                chunk_line(&sbody, 0, m.n.id, "    s.ramp_sampler = %uu;",
                           sg_prop_int(m.d, m.n.props, "ramp_filter", 0) == 1 ? 4u : 1u);
            }
        }
        chunk_line(&sbody, 0, 0, "    return s;");
        chunk_line(&sbody, 0, 0, "}");
        kly_map_free(&vf.memo);
        kly_vec_free(&vf.vals);
        kly_map_free(&sf.memo);
        kly_vec_free(&sf.vals);
        kly_vec_free(&view_in);
        /* flags, cutoff, fallback */
        sd->model = model;
        sd->flags = (ds ? KLY_RENDER_MATERIAL_DOUBLE_SIDED : 0) | (blend == 1 ? KLY_RENDER_MATERIAL_ALPHA_MASK : 0) |
                    (dither ? KLY_RENDER_MATERIAL_ALPHA_DITHER : 0) |
                    (blend == 2 ? KLY_RENDER_MATERIAL_ALPHA_BLEND : 0) |
                    (model == KLY_MATERIAL_MODEL_UNLIT ? KLY_RENDER_MATERIAL_UNLIT : 0) |
                    (vertex_offset ? KLY_MATERIAL_SHADER_VERTEX_OFFSET : 0) | (g.uses_time ? KLY_MATERIAL_SHADER_USES_TIME : 0);
        sd->alpha_cutoff = cutoff.cst ? cutoff.c[0] : 0.5f;
        sd->fallback_color = kly_v4(0.8f, 0.8f, 0.8f, 1.0f);
        fallback_of(&base, &sd->fallback_color.x, 4);
        if (alpha.cst) sd->fallback_color.w = alpha.c[0];
        sd->fallback_metallic = 0.0f;
        sd->fallback_roughness = 0.5f;
        fallback_of(&metallic, &sd->fallback_metallic, 1);
        fallback_of(&roughness, &sd->fallback_roughness, 1);
        fallback_of(&emissive, &sd->fallback_emissive.x, 3);
        if (!g.failed) {
            /* assemble */
            KlyStrBuf src = { 0 };
            uint32_t line = 1;
#define EMIT(...)                                  \
    do {                                           \
        kly_sb_appendf(&src, __VA_ARGS__);         \
        kly_sb_append_char(&src, '\n');            \
        line++;                                    \
    } while (0)
            EMIT("#line 2 \"sg-graph\"");
            EMIT("// Klytotech shader graph (generated from a .kgraph; do not edit).");
            EMIT("import kly_material;");
            EMIT("%s", "");
            static const char *models[3] = { "SG_MODEL_PBR", "SG_MODEL_TOON", "SG_MODEL_UNLIT" };
            EMIT("static const uint SG_MODEL = %s;", models[model]);
            EMIT("static const bool SG_ALPHA_CLIP = %s;", blend == 1 ? "true" : "false");
            EMIT("static const bool SG_VERTEX_OFFSET = %s;", vertex_offset ? "true" : "false");
            EMIT("static const bool SG_OFFSET_WORLD = %s;", oworld ? "true" : "false");
            EMIT("static const bool SG_NORMAL_WORLD = %s;", nworld ? "true" : "false");
            if (g.params.len) {
                EMIT("%s", "");
                EMIT("// parameters (word offsets in the parameter block):");
                static const char *kinds[5] = { "float", "vector", "color", "texture", "bool" };
                kly_vec_foreach(Param, p, &g.params) EMIT("//   %-24s %-7s @%u", p->name, kinds[p->mtype], p->offset);
            }
            Chunk *parts[3] = { &vbody, &abody, &sbody };
            for (uint32_t i = 0; i < g.chunks.len + 3; i++) {
                Chunk *c = i < g.chunks.len ? &g.chunks.data[i] : parts[i - g.chunks.len];
                EMIT("%s", "");
                kly_vec_foreach(LineRec, r, &c->lines)
                    kly_vec_push(&out->lines, ((KlyShaderGraphLine){ line + r->line, r->sub, r->node }));
                kly_sb_append(&src, kly_sb_str(&c->text));
                line += c->line_count;
                if (c->reset_after) {
                    /* custom code reported its own lines; back to the module's */
                    kly_sb_appendf(&src, "#line %u \"sg-graph\"\n", line + 1);
                    line++;
                }
            }
            EMIT("%s", "");
            EMIT("#include \"material_entries.slang\"");
#undef EMIT
            out->source = kly_strdup(kly_sb_cstr(&src));
            kly_sb_free(&src);
            sd->source_hash = kly_hash_bytes(out->source, strlen(out->source), 0x5367ull);
        }
    }
    /* the parameter table (also on failure, for the editor's list) */
    sd->param_words = g.param_words;
    sd->param_count = g.params.len;
    sd->params = KLY_NEW_ARRAY(KlyMaterialParam, g.params.len ? g.params.len : 1);
    for (uint32_t i = 0; i < g.params.len; i++) {
        const Param *p = &g.params.data[i];
        KlyMaterialParam *mp = &sd->params[i];
        snprintf(mp->name, sizeof mp->name, "%s", p->name);
        snprintf(mp->group, sizeof mp->group, "%s", p->group);
        mp->type = p->mtype;
        mp->offset = p->offset;
        memcpy(mp->value, p->def, sizeof mp->value);
        mp->min = p->lo;
        mp->max = p->hi;
        mp->texture = p->texture;
        mp->tex_default = p->texdef;
        mp->linear = p->linear;
        mp->order = i;
    }
    if (!g.failed && !pv) sg_offset_compile(graph, m.n.id, sd, &out->diags);
    out->folded = g.folded;
    out->simplified = g.simplified;
    out->emitted = g.emitted.count;
    kly_vec_foreach(Chunk, c, &g.chunks) chunk_free(c);
    kly_vec_free(&g.chunks);
    chunk_free(&vbody);
    chunk_free(&abody);
    chunk_free(&sbody);
    kly_map_free(&g.done);
    kly_map_free(&g.emitted);
    kly_vec_free(&g.params);
    kly_arena_free(&g.arena);
    kly_vec_foreach(KlyGraphDiag, d, &out->diags) g.failed = g.failed || d->severity == KLY_GRAPH_ERROR;
    if (g.failed) {
        kly_free(out->source);
        out->source = NULL;
    }
    return !g.failed;
}

bool kly_shader_graph_generate(const KlyGraph *g, KlyShaderGraphOutput *out) {
    if (!g || strcmp(kly_graph_type_name(kly_graph_get_type(g)), KLY_SHADER_GRAPH_TYPE) != 0) {
        memset(out, 0, sizeof *out);
        if (g) kly_graph_report(&out->diags, g, 0, KLY_GRAPH_ERROR, "not a shader graph");
        return false;
    }
    return sg_generate(g, out, false, NULL);
}

bool kly_shader_graph_preview_generate_in(const KlyGraph *g, const KlyGraphId *instances, uint32_t count, KlyGraphId node,
                                          const char *pin, KlyShaderGraphOutput *out) {
    memset(out, 0, sizeof *out);
    if (!g || strcmp(kly_graph_type_name(kly_graph_get_type(g)), KLY_SHADER_GRAPH_TYPE) != 0) return false;
    KlyGraphNode n;
    if (!kly_graph_node(g, node, &n)) return false;
    if (strcmp(n.type, KLY_GRAPH_NODE_OUTPUT) == 0) return false; /* a subgraph's output port */
    const SgNodeDef *d = node_def(&n);
    if (d && (d->kind == SG_K_MASTER || !d->nout)) return false;
    if (!pin) { /* the first output */
        const KlyGraphPin *pins;
        uint32_t np = kly_graph_node_pins(g, node, &pins);
        for (uint32_t i = 0; i < np && !pin; i++)
            if (pins[i].dir == KLY_GRAPH_PIN_OUT) pin = pins[i].name;
        if (!pin) return false;
    }
    SgPreviewReq pv = { node, pin, instances, instances ? count : 0 };
    return sg_generate(g, out, false, &pv);
}

bool kly_shader_graph_preview_generate(const KlyGraph *g, KlyGraphId node, const char *pin, KlyShaderGraphOutput *out) {
    return kly_shader_graph_preview_generate_in(g, NULL, 0, node, pin, out);
}

void kly_shader_graph_output_free(KlyShaderGraphOutput *o) {
    if (!o) return;
    kly_free(o->source);
    kly_material_shader_free(&o->data);
    kly_vec_free(&o->diags);
    kly_vec_free(&o->lines);
    memset(o, 0, sizeof *o);
}

/* ---- validation rules ---- */

static void rule(const KlyGraph *g, KlyGraphDiagList *out, void *user) {
    KLY_UNUSED(user);
    bool sub = kly_graph_subgraph_id(g) != 0;
    uint32_t masters = 0;
    for (uint32_t i = 0; i < kly_graph_node_count(g); i++) {
        KlyGraphNode n = kly_graph_node_at(g, i);
        const SgNodeDef *d = node_def(&n);
        if (!d) continue;
        if (d->kind == SG_K_MASTER) {
            if (sub) kly_graph_report(out, g, n.id, KLY_GRAPH_ERROR, "output nodes belong to the main graph, not a subgraph");
            else if (masters++) kly_graph_report(out, g, n.id, KLY_GRAPH_ERROR, "a second output node (only one is used)");
        }
        if (d->kind == SG_K_SWIZZLE) {
            const char *mask = sg_prop_str(d, n.props, "mask");
            size_t len = strlen(mask);
            bool ok = len >= 1 && len <= 4;
            for (size_t k = 0; ok && k < len; k++) ok = strchr("xyzwrgba", mask[k]) != NULL;
            if (!ok) kly_graph_report(out, g, n.id, KLY_GRAPH_ERROR, "swizzle mask '%s' is not 1-4 of xyzw / rgba", mask);
        }
        if (d->kind == SG_K_CUSTOM) {
            SgDecl decl[16];
            uint32_t c;
            char err[96];
            if (!sg_parse_decls(sg_prop_str(d, n.props, "inputs"), decl, 16, &c, err, sizeof err))
                kly_graph_report(out, g, n.id, KLY_GRAPH_ERROR, "inputs: %s", err);
            if (!sg_parse_decls(sg_prop_str(d, n.props, "outputs"), decl, 16, &c, err, sizeof err))
                kly_graph_report(out, g, n.id, KLY_GRAPH_ERROR, "outputs: %s", err);
            else if (!c)
                kly_graph_report(out, g, n.id, KLY_GRAPH_WARNING, "a custom node without outputs does nothing");
        }
        if (d->kind == SG_K_PARAM && !sg_prop_str(d, n.props, "name")[0])
            kly_graph_report(out, g, n.id, KLY_GRAPH_ERROR, "parameter has no name");
    }
    if (!sub && !masters) kly_graph_report(out, g, 0, KLY_GRAPH_ERROR, "the graph needs an output node (PBR, Toon or Unlit)");
}

void sg_register_rules(KlyGraphType *t) { kly_graph_type_add_rule(t, rule, NULL); }

/* The type a node's output evaluates to (dynamic "vector" pins resolved
 * from their inputs), as a pin type name; NULL when it can't be told. In
 * a subgraph, its input ports take their declared types. */
const char *kly_shader_graph_pin_type(const KlyGraph *g, KlyGraphId node, const char *pin) {
    if (!g || !pin || strcmp(kly_graph_type_name(kly_graph_get_type(g)), KLY_SHADER_GRAPH_TYPE) != 0) return NULL;
    KlyGraphDiagList diags = { 0 };
    Gen gen = { .root = kly_graph_root(g), .diags = &diags };
    kly_arena_init(&gen.arena, 4096);
    collect_params(&gen);
    Chunk body = { 0 };
    Fn f = { .gen = &gen, .g = g, .sub = kly_graph_subgraph_id(g), .stage = SG_FRAGMENT, .ctx = "p", .out = &body };
    PortVec in = { 0 };
    const char *names[64];
    Val vals[64];
    if (f.sub) {
        ports(g, false, &in);
        uint32_t n = 0;
        kly_vec_foreach(Port, p, &in) {
            if (n >= 64) break;
            names[n] = p->name;
            vals[n] = expr_val(p->type ? (uint8_t)p->type : SG_T_FLOAT, afmt(&gen, "a_%s", p->name));
            n++;
        }
        f.port_names = names;
        f.port_vals = vals;
        f.port_count = n;
    }
    Val v = eval(&f, node, pin);
    const char *name = v.t && v.t != SG_T_DYN ? sg_type_pin_name(v.t) : NULL;
    kly_vec_free(&in);
    kly_map_free(&f.memo);
    kly_vec_free(&f.vals);
    chunk_free(&body);
    kly_vec_foreach(Chunk, c, &gen.chunks) chunk_free(c);
    kly_vec_free(&gen.chunks);
    kly_map_free(&gen.done);
    kly_map_free(&gen.emitted);
    kly_vec_free(&gen.params);
    kly_arena_free(&gen.arena);
    kly_vec_free(&diags);
    return name;
}
