/* Shader graph internals, shared by the files in engine/shadergraph only.
 *
 *   sg_nodes.c    pin types, the node table, node props types, registration,
 *                 validation rules
 *   sg_codegen.c  graph -> Slang module (typing, folding, DCE, layout)
 *   sg_eval.c     CPU evaluation of node ops (constant folding, previews)
 *   sg_offset.c   the vertex offset's static part as a CPU program
 *   sg_compile.c  slangc: contract sources, cache, error mapping
 *   sg_assets.c   .kgraph / .kmat importers */
#ifndef KLY_SG_INTERNAL_H
#define KLY_SG_INTERNAL_H

#include "kly/log.h"
#include "kly/mem.h"
#include "kly/reflect.h"
#include "kly/shader_graph.h"

/* Value types. COLOR is vec4 data with its own pins; DYN resolves per node. */
enum {
    SG_T_NONE,
    SG_T_FLOAT,
    SG_T_VEC2,
    SG_T_VEC3,
    SG_T_VEC4,
    SG_T_COLOR,
    SG_T_BOOL,
    SG_T_MAT3,
    SG_T_MAT4,
    SG_T_TEX,
    SG_T_SAMPLER,
    SG_T_DYN,
    SG_T_COUNT,
};

const char *sg_type_pin_name(uint32_t t); /* "float", ..., "vector" */
uint32_t sg_type_from_pin(const char *name); /* SG_T_NONE if unknown */
const char *sg_type_slang(uint32_t t);    /* "float3", "uint" (textures, samplers) ... */
uint32_t sg_type_dim(uint32_t t);         /* lanes of numeric types (bool 1), 0 otherwise */
bool sg_type_numeric(uint32_t t);         /* float .. color */

/* Defaults of unconnected inputs. */
enum {
    SG_D_VALUE,     /* the prop of the same name */
    SG_D_NONE,      /* nothing (textures: unset; required otherwise) */
    SG_D_UV,        /* mesh UV */
    SG_D_POS_WS,    /* world position */
    SG_D_NORMAL_WS, /* surface normal */
    SG_D_VIEW_DIR,  /* surface to eye */
    SG_D_VIEW_TS,   /* view direction in tangent space (fragment) */
};

/* Node kinds with their own code generation. */
enum {
    SG_K_GENERIC,
    SG_K_CONST,
    SG_K_PARAM,
    SG_K_MASTER,
    SG_K_CUSTOM,
    SG_K_SWIZZLE,
    SG_K_SAMPLE,
    SG_K_SAMPLER,
    SG_K_CONV,
    SG_K_REROUTE,
};

/* Stages a node may run in. */
enum { SG_STAGE_ANY, SG_STAGE_FRAGMENT };
enum { SG_VERTEX, SG_FRAGMENT };

/* Masters. */
enum { SG_M_PBR = 1, SG_M_TOON, SG_M_UNLIT };

/* Prop kinds of node properties that aren't input defaults. */
enum {
    SG_P_NONE,
    SG_P_FLOAT,
    SG_P_INT,
    SG_P_BOOL,
    SG_P_VEC2,
    SG_P_VEC3,
    SG_P_VEC4,
    SG_P_COLOR,
    SG_P_STRING,
    SG_P_ENUM,
    SG_P_ASSET,
};

typedef struct SgPinDef {
    const char *name;
    uint8_t type;
    uint8_t def;      /* SG_D_* (inputs) */
    float v[4];       /* default value */
    const char *tmpl; /* outputs: expression template ("|" separates per-space variants) */
} SgPinDef;

typedef struct SgPropDef {
    const char *name;
    uint8_t kind;          /* SG_P_* */
    const char *enum_type; /* SG_P_ENUM: registered enum name */
    float v[4];            /* default number(s) */
    const char *s;         /* default string */
    float lo, hi;          /* range (lo == hi = none) */
} SgPropDef;

#define SG_MAX_IN 10
#define SG_MAX_OUT 7
#define SG_MAX_PROPS 7

/* Evaluation ops (sg_eval.c). */
enum {
    SG_OP_NONE,
    /* exact: folded on constants */
    SG_OP_ADD, SG_OP_SUB, SG_OP_MUL, SG_OP_DIV, SG_OP_NEG, SG_OP_ABS, SG_OP_SIGN, SG_OP_FLOOR, SG_OP_CEIL,
    SG_OP_FRAC, SG_OP_MIN, SG_OP_MAX, SG_OP_CLAMP, SG_OP_SATURATE, SG_OP_LERP, SG_OP_INVLERP, SG_OP_STEP,
    SG_OP_SMOOTHSTEP, SG_OP_SQRT, SG_OP_ONE_MINUS, SG_OP_RECIP, SG_OP_REMAP, SG_OP_DOT, SG_OP_LENGTH,
    SG_OP_DISTANCE, SG_OP_NORMALIZE, SG_OP_CROSS, SG_OP_SPLIT, SG_OP_COMBINE, SG_OP_POSTERIZE, SG_OP_LUMINANCE,
    SG_OP_BRANCH, SG_OP_COMPARE, SG_OP_AND, SG_OP_OR, SG_OP_NOT, SG_OP_CONTRAST,
    SG_OP_EXACT_END,
    /* previews only (libm, procedural) */
    SG_OP_ROUND, SG_OP_FMOD, SG_OP_RSQRT, SG_OP_POW, SG_OP_EXP, SG_OP_EXP2, SG_OP_LOG, SG_OP_LOG2, SG_OP_SIN,
    SG_OP_COS, SG_OP_TAN, SG_OP_ASIN, SG_OP_ACOS, SG_OP_ATAN, SG_OP_ATAN2, SG_OP_REFLECT, SG_OP_VALUE_NOISE,
    SG_OP_VALUE_NOISE3, SG_OP_GRADIENT_NOISE, SG_OP_GRADIENT_NOISE3, SG_OP_VORONOI, SG_OP_FBM, SG_OP_FBM3,
    SG_OP_CHECKER, SG_OP_RAMP, SG_OP_HUE_SAT, SG_OP_BLEND, SG_OP_FRESNEL, SG_OP_RIM, SG_OP_RGB_HSV, SG_OP_HSV_RGB,
    SG_OP_COUNT,
};

typedef struct SgNodeDef {
    const char *name, *title, *category;
    uint8_t kind;   /* SG_K_* */
    uint8_t stage;  /* SG_STAGE_* */
    uint8_t master; /* SG_M_* for output nodes */
    uint16_t op;    /* SG_OP_* */
    SgPinDef in[SG_MAX_IN];
    SgPinDef out[SG_MAX_OUT];
    SgPropDef props[SG_MAX_PROPS];
    /* derived at registration */
    uint8_t nin, nout, nprops;
} SgNodeDef;

/* A node type's props layout: one field per valued input, then the props. */
typedef struct SgLayout {
    uint32_t in_off[SG_MAX_IN];     /* UINT32_MAX = no field */
    uint32_t prop_off[SG_MAX_PROPS];
    uint32_t size;
} SgLayout;

uint32_t sg_node_count(void);
const SgNodeDef *sg_node_at(uint32_t i);
const SgNodeDef *sg_node_find(const char *name);
const SgLayout *sg_node_layout(const SgNodeDef *d);
int sg_node_prop_index(const SgNodeDef *d, const char *name); /* -1 if none */
int sg_node_in_index(const SgNodeDef *d, const char *name);
int sg_node_out_index(const SgNodeDef *d, const char *name);

/* Prop accessors on a node's props block (NULL props: the defaults). */
void sg_in_default(const SgNodeDef *d, const void *props, uint32_t in, float out[4]);
float sg_prop_float(const SgNodeDef *d, const void *props, const char *name, float dflt);
int64_t sg_prop_int(const SgNodeDef *d, const void *props, const char *name, int64_t dflt);
void sg_prop_vec(const SgNodeDef *d, const void *props, const char *name, float out[4]);
const char *sg_prop_str(const SgNodeDef *d, const void *props, const char *name);
uint64_t sg_prop_asset(const SgNodeDef *d, const void *props, const char *name);

/* Custom Slang nodes: "float a, vec3 b" declarations. */
typedef struct SgDecl {
    char name[32];
    uint32_t type;
} SgDecl;
/* Parses a declaration list; false (with a message) on errors. */
bool sg_parse_decls(const char *s, SgDecl *out, uint32_t cap, uint32_t *count, char *err, size_t errcap);
bool sg_ident_ok(const char *s);

/* ---- evaluation (sg_eval.c) ---- */

typedef struct SgEvalIn {
    float v[SG_MAX_IN][4];
    uint32_t dim; /* resolved width of DYN pins */
    int64_t mode; /* enum prop (blend mode, compare op) */
    float p[4];   /* extra numeric props (octaves, lacunarity, ...) */
} SgEvalIn;

/* out[k] receives output k. False when the op can't be evaluated. */
bool sg_eval_op(uint32_t op, const SgEvalIn *in, float out[SG_MAX_OUT][4]);
static inline bool sg_op_exact(uint32_t op) { return op > SG_OP_NONE && op < SG_OP_EXACT_END; }
/* Transcendental ops (exp, exp2, log, log2, sin, cos, tan, asin, acos,
 * atan, rsqrt, round, pow) at points where the result is exact and every
 * implementation agrees (sg_eval.c); false otherwise. */
bool sg_eval_exact_special(uint32_t op, const SgEvalIn *in, float out[SG_MAX_OUT][4]);

/* ---- numbers ---- */

/* Shortest decimal that reads back as the same float ("1.0", "0.25", "(-2.5)"). */
void sg_format_float(float v, char *buf, size_t cap);

/* Deterministic transcendentals (sg_eval.c): the same bits on every host,
 * unlike libm; what CPU evaluation of nodes uses (static offsets). */
double sg_dsin(double x);
double sg_dcos(double x);
double sg_dexp(double x);
double sg_dlog(double x);
double sg_datan(double x);
double sg_datan2(double y, double x);
double sg_dpow(double a, double b);

/* ---- codegen (sg_codegen.c) ---- */

/* A node preview's module: that node output's value as an unlit colour
 * (sg_generate with a preview, kly_shader_graph_preview_generate). */
typedef struct SgPreviewReq {
    KlyGraphId node;
    const char *pin;
    /* a node of a subgraph opened on its own: the instances from the root
     * down to it (path[0] in the root), whose inputs it is previewed with */
    const KlyGraphId *path;
    uint32_t path_len;
} SgPreviewReq;
bool sg_generate(const KlyGraph *g, KlyShaderGraphOutput *out, bool validated, const SgPreviewReq *preview);
void sg_register_rules(KlyGraphType *t);

/* ---- static offsets (sg_offset.c) ---- */

/* Compiles the static part of the master's vertex offset into
 * sd->offset_program (sd's params and flags are set); sets the
 * STATIC / ANIMATED / GPU_OFFSET flags and warns in diags when the static
 * part can't run on the CPU. */
void sg_offset_compile(const KlyGraph *g, KlyGraphId master, KlyMaterialShaderData *sd, KlyGraphDiagList *diags);
/* The animated addends of the master's vertex offset in the flattened
 * graph, split as sg_offset_compile splits it: each is (node, pin) cast
 * through chain (innermost last, chain[0] = vec3) and negated when neg.
 * Their sum is what the GPU adds where the CPU's static part is already
 * in the vertices (sg_vertex_offset_animated: terrain layers). */
#define SG_OFFSET_CHAIN 32u
typedef struct SgOffsetTerm {
    KlyGraphId node;
    const char *pin;
    bool neg;
    uint32_t nc;
    uint32_t chain[SG_OFFSET_CHAIN];
} SgOffsetTerm;
typedef KlyVec(SgOffsetTerm) SgOffsetTermVec;
void sg_offset_animated_terms(const KlyGraph *flat, KlyGraphId master, const KlyMaterialShaderData *sd, SgOffsetTermVec *out);

/* ---- compile (sg_compile.c) ---- */

/* Writes the contract sources (kly_material, render_common, ...) into dir
 * when missing or different. */
bool sg_write_contract(const char *dir);
uint64_t sg_contract_hash(void);
/* Maps slangc's machine-readable diagnostics onto nodes. */
void sg_map_diagnostics(const KlyGraph *g, const KlyShaderGraphLineList *lines, const char *log, KlyGraphDiagList *diags);

#endif
