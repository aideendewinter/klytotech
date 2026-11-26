/* Shader graph assets (.kgraph "graph" and .kmat "material" importers)
 * and node previews evaluated on the CPU. */
#include "sg_internal.h"

#include "kly/anim_graph.h"
#include "kly/assets.h"
#include "kly/kdl.h"

#include <math.h>
#include <stdio.h>

/* ---- .kgraph ---- */

bool kly_shader_graph_file_type(KlyStr text, char *type, size_t cap) {
    if (cap) type[0] = 0;
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    bool ok = kly_kdl_parse(&doc, text);
    const KlyKdlNode *g = ok ? kly_kdl_child(&doc.root, "graph") : NULL;
    if (g) snprintf(type, cap, "%s", kly_kdl_as_str(kly_kdl_get_prop(g, "type"), ""));
    kly_kdl_free(&doc);
    return g != NULL;
}

bool kly_shader_graph_diagnose(KlyStr text, const char *log, KlyGraphDiagList *out) {
    KlyTypeRegistry *types = kly_types_create();
    KlyGraphRegistry *reg = kly_graph_registry_create(types);
    kly_shader_graph_register(reg);
    KlyStrBuf errors = { 0 };
    KlyGraph *g = kly_graph_load(reg, text, &errors);
    bool ok = false;
    if (!g) {
        KlyGraphDiag d = { .severity = KLY_GRAPH_ERROR };
        snprintf(d.msg, sizeof d.msg, "%s", errors.len ? kly_sb_cstr(&errors) : "cannot load the graph");
        kly_vec_push(out, d);
    } else {
        KlyShaderGraphOutput o;
        ok = kly_shader_graph_generate(g, &o);
        if (ok) sg_map_diagnostics(g, &o.lines, log ? log : "", &o.diags);
        kly_vec_foreach(KlyGraphDiag, d, &o.diags) kly_vec_push(out, *d);
        kly_shader_graph_output_free(&o);
        kly_graph_destroy(g);
    }
    kly_sb_free(&errors);
    kly_graph_registry_destroy(reg);
    kly_types_destroy(types);
    return ok;
}

/* A shader graph's cook depends on whether its module's SPIR-V is cached
 * (a runtime cooks without compiling): when a background compile fills the
 * cache and reimports the graph, its cook key changes and it cooks again,
 * now with the SPIR-V, which later sessions find. */
static uint64_t salt_kgraph(const void *src, size_t size) {
    char type[64];
    if (!kly_shader_graph_file_type((KlyStr){ (const char *)src, size }, type, sizeof type) ||
        strcmp(type, KLY_SHADER_GRAPH_TYPE) != 0)
        return 0;
    KlyTypeRegistry *types = kly_types_create();
    KlyGraphRegistry *reg = kly_graph_registry_create(types);
    kly_shader_graph_register(reg);
    KlyStrBuf errors = { 0 };
    KlyGraph *g = kly_graph_load(reg, (KlyStr){ (const char *)src, size }, &errors);
    kly_sb_free(&errors);
    uint64_t salt = 0;
    if (g) {
        KlyShaderGraphOutput out;
        if (kly_shader_graph_generate(g, &out) && kly_shader_graph_cached(out.source, NULL)) salt = 0x73706972766ull; /* "spirv" */
        kly_shader_graph_output_free(&out);
        kly_graph_destroy(g);
    }
    kly_graph_registry_destroy(reg);
    kly_types_destroy(types);
    return salt;
}

/* A shader graph cooks to its compiled data (KLY_COOKED_SHADER_KIND):
 * generated module, layout, flags and, when slangc runs, SPIR-V. Without
 * slangc the cook still succeeds (the material falls back to the built-in
 * shader until it is cooked with one); generation and Slang errors fail it.
 * Animation graphs cook to their runtime binary form (kly_anim_graph_cook);
 * other graph types cook to a marker (their own loaders read the source). */
static bool cook_kgraph(const void *src, size_t size, const KlyKdlNode *settings, KlyStrBuf *payload, char *err, size_t cap) {
    KLY_UNUSED(settings);
    char type[64];
    if (!kly_shader_graph_file_type((KlyStr){ (const char *)src, size }, type, sizeof type)) {
        snprintf(err, cap, "not a .kgraph file");
        return false;
    }
    if (strcmp(type, KLY_ANIM_GRAPH_TYPE) == 0) return kly_anim_graph_cook((KlyStr){ (const char *)src, size }, payload, err, cap);
    if (strcmp(type, KLY_SHADER_GRAPH_TYPE) != 0) {
        kly_sb_appendf(payload, "graph %s\n", type);
        return true;
    }
    KlyTypeRegistry *types = kly_types_create();
    KlyGraphRegistry *reg = kly_graph_registry_create(types);
    kly_shader_graph_register(reg);
    KlyStrBuf errors = { 0 };
    KlyGraph *g = kly_graph_load(reg, (KlyStr){ (const char *)src, size }, &errors);
    bool ok = false;
    if (!g) {
        snprintf(err, cap, "%s", errors.len ? kly_sb_cstr(&errors) : "cannot load the graph");
    } else {
        KlyShaderGraphOutput out;
        ok = kly_shader_graph_generate(g, &out);
        /* SPIR-V from the caches (shipped with the project, or .klyto), else
         * slangc when there is one and cooks compile (a runtime compiles in
         * the background instead, kly_shader_graph_set_cook_compiles) */
        if (ok && (kly_shader_graph_cached(out.source, NULL) ||
                   (kly_shader_graph_cook_compiles() && kly_shader_graph_slangc_available()))) {
            KlyStrBuf log = { 0 };
            ok = kly_shader_graph_compile_spirv(&out, NULL, &log);
            if (!ok) sg_map_diagnostics(g, &out.lines, kly_sb_cstr(&log), &out.diags);
            kly_sb_free(&log);
        }
        /* the vertex offset's static part runs on the GPU only: say so */
        kly_vec_foreach(KlyGraphDiag, d, &out.diags) if (ok && d->severity == KLY_GRAPH_WARNING &&
                                                       (out.data.flags & KLY_MATERIAL_SHADER_GPU_OFFSET))
            kly_log_warn("shader graph: node %u: %s", d->node, d->msg);
        if (ok) {
            out.data.source = out.source;
            kly_material_shader_write(&out.data, payload);
            out.data.source = NULL;
        } else {
            const KlyGraphDiag *first = NULL;
            kly_vec_foreach(KlyGraphDiag, d, &out.diags) if (!first && d->severity == KLY_GRAPH_ERROR) first = d;
            snprintf(err, cap, "node %u: %s", first ? first->node : 0, first ? first->msg : "compile failed");
        }
        kly_shader_graph_output_free(&out);
        kly_graph_destroy(g);
    }
    kly_sb_free(&errors);
    kly_graph_registry_destroy(reg);
    kly_types_destroy(types);
    return ok;
}

/* .kmat cooks to its canonical text. */
static bool cook_kmat(const void *src, size_t size, const KlyKdlNode *settings, KlyStrBuf *payload, char *err, size_t cap) {
    KLY_UNUSED(settings);
    KlyMaterialFile m;
    KlyStrBuf errors = { 0 };
    bool ok = kly_material_file_read(&m, (KlyStr){ (const char *)src, size }, &errors);
    if (ok) kly_material_file_write(&m, payload);
    else snprintf(err, cap, "%s", errors.len ? kly_sb_cstr(&errors) : "not a .kmat file");
    kly_sb_free(&errors);
    kly_material_file_free(&m);
    return ok;
}

static int g_graph_type, g_mat_type;

int kly_shader_graph_register_importers(void) {
    g_graph_type = (int)kly_assets_register_importer(&(KlyAssetImporter){
        .extension = "kgraph", .type_name = "graph", .version = 2, .kind = KLY_COOKED_SHADER_KIND, .cook = cook_kgraph,
        .salt = salt_kgraph });
    g_mat_type = (int)kly_assets_register_importer(&(KlyAssetImporter){
        .extension = "kmat", .type_name = "material", .version = 1, .kind = KLY_COOKED_MATERIAL_KIND, .cook = cook_kmat });
    return g_graph_type;
}

int kly_shader_graph_material_type(void) { return g_mat_type; }

/* ---- previews ---- */

typedef struct PvVal {
    uint32_t t;
    float c[4];
} PvVal;

typedef struct Pv {
    const KlyGraph *g;
    float uv[2], pos[3], n[3], view[3], time;
    KlyMap memo; /* (node << 8 | output) -> index + 1 */
    KlyVec(PvVal) vals;
    uint32_t depth;
    bool fail;
} Pv;

static bool pv_eval(Pv *pv, KlyGraphId node, const char *pin, PvVal *out);

static PvVal pv_input(Pv *pv, const KlyGraphNode *n, const SgNodeDef *d, uint32_t k, bool *conn) {
    const char *sp = NULL;
    KlyGraphId src = kly_graph_input_source(pv->g, n->id, d->in[k].name, &sp);
    PvVal v = { d->in[k].type, { 0 } };
    if (conn) *conn = src != 0;
    if (src) {
        if (!pv_eval(pv, src, sp, &v)) pv->fail = true;
        return v;
    }
    switch (d->in[k].def) {
    case SG_D_VALUE: sg_in_default(d, n->props, k, v.c); break;
    case SG_D_UV: v.t = SG_T_VEC2, v.c[0] = pv->uv[0], v.c[1] = pv->uv[1]; break;
    case SG_D_POS_WS: v.t = SG_T_VEC3, memcpy(v.c, pv->pos, 12); break;
    case SG_D_NORMAL_WS: v.t = SG_T_VEC3, memcpy(v.c, pv->n, 12); break;
    case SG_D_VIEW_DIR: v.t = SG_T_VEC3, memcpy(v.c, pv->view, 12); break;
    default: pv->fail = true; break;
    }
    return v;
}

static void pv_cast(PvVal *v, uint32_t to) {
    if (to == SG_T_DYN || v->t == to) return;
    uint32_t n = v->t == SG_T_DYN ? 4 : sg_type_dim(v->t);
    if (n == 1 && sg_type_dim(to) > 1) {
        for (int i = 1; i < 4; i++) v->c[i] = v->c[0];
        if (to == SG_T_COLOR) v->c[3] = 1;
    } else if (n < sg_type_dim(to)) {
        for (uint32_t i = n; i < 4; i++) v->c[i] = i == 3 ? 1.0f : 0.0f;
    }
    v->t = to;
}

static bool pv_node(Pv *pv, const KlyGraphNode *n, const SgNodeDef *d, uint32_t k, PvVal *out) {
    out->t = d->out[k].type;
    memset(out->c, 0, sizeof out->c);
    switch (d->kind) {
    case SG_K_CONST:
        if (strcmp(d->name, "const.pi") == 0) out->c[0] = 3.14159265f;
        else sg_prop_vec(d, n->props, "value", out->c);
        return true;
    case SG_K_PARAM:
        if (d->out[0].type == SG_T_TEX) return false;
        sg_prop_vec(d, n->props, "value", out->c);
        return true;
    case SG_K_CONV: {
        PvVal v = pv_input(pv, n, d, 0, NULL);
        pv_cast(&v, d->out[0].type);
        *out = v;
        return !pv->fail;
    }
    case SG_K_SWIZZLE: {
        PvVal v = pv_input(pv, n, d, 0, NULL);
        pv_cast(&v, SG_T_VEC4);
        const char *mask = sg_prop_str(d, n->props, "mask");
        size_t len = strlen(mask);
        if (len < 1 || len > 4) return false;
        for (size_t i = 0; i < len; i++) {
            const char *p = strchr("xyzwrgba", mask[i]);
            if (!p || !mask[i]) return false;
            out->c[i] = v.c[(p - "xyzwrgba") & 3];
        }
        out->t = len == 1 ? SG_T_FLOAT : len == 2 ? SG_T_VEC2 : len == 3 ? SG_T_VEC3 : SG_T_VEC4;
        return true;
    }
    case SG_K_GENERIC: break;
    default: return false;
    }
    /* inputs nodes */
    if (strncmp(d->name, "input.", 6) == 0) {
        const char *nm = d->name + 6;
        if (strcmp(nm, "uv") == 0 || strcmp(nm, "screen") == 0) out->c[0] = pv->uv[0], out->c[1] = pv->uv[1];
        else if (strcmp(nm, "position") == 0) memcpy(out->c, pv->pos, 12);
        else if (strcmp(nm, "normal") == 0) memcpy(out->c, pv->n, 12);
        else if (strcmp(nm, "view_dir") == 0) memcpy(out->c, pv->view, 12);
        else if (strcmp(nm, "vertex_color") == 0) out->c[0] = out->c[1] = out->c[2] = out->c[3] = 1;
        else if (strcmp(nm, "time") == 0) out->c[0] = k == 0 ? pv->time : k == 1 ? sinf(pv->time) : k == 2 ? cosf(pv->time) : 0;
        else if (strcmp(nm, "front_face") == 0) out->c[0] = 1;
        else return false;
        return true;
    }
    if (!d->op) return false;
    SgEvalIn ei = { 0 };
    uint32_t dim = 0;
    bool color = false;
    PvVal ins[SG_MAX_IN];
    for (uint32_t i = 0; i < d->nin; i++) {
        bool conn = false;
        ins[i] = pv_input(pv, n, d, i, &conn);
        if (d->in[i].type == SG_T_DYN && conn) {
            uint32_t w = ins[i].t == SG_T_DYN ? 4 : sg_type_dim(ins[i].t);
            color = color || ins[i].t == SG_T_COLOR;
            if (w > dim) dim = w;
        }
    }
    if (pv->fail) return false;
    if (!dim) dim = 1;
    for (uint32_t i = 0; i < d->nin; i++) {
        uint32_t t = d->in[i].type == SG_T_DYN ? (dim == 1 ? SG_T_FLOAT : dim == 2 ? SG_T_VEC2 : dim == 3 ? SG_T_VEC3 : SG_T_VEC4)
                                               : d->in[i].type;
        pv_cast(&ins[i], t);
        memcpy(ei.v[i], ins[i].c, sizeof ei.v[i]);
    }
    ei.dim = dim;
    if (sg_node_prop_index(d, "mode") >= 0) ei.mode = sg_prop_int(d, n->props, "mode", 0);
    if (sg_node_prop_index(d, "op") >= 0) ei.mode = sg_prop_int(d, n->props, "op", 0);
    if (sg_node_prop_index(d, "octaves") >= 0) ei.p[0] = (float)sg_prop_int(d, n->props, "octaves", 4);
    if (sg_node_prop_index(d, "pos0") >= 0) {
        static const char *pos[4] = { "pos0", "pos1", "pos2", "pos3" };
        for (int i = 0; i < 4; i++) ei.p[i] = sg_prop_float(d, n->props, pos[i], 0);
    }
    float r[SG_MAX_OUT][4];
    if (!sg_eval_op(d->op, &ei, r)) return false;
    memcpy(out->c, r[k], sizeof out->c);
    if (d->out[k].type == SG_T_DYN) out->t = color && dim == 4 ? SG_T_COLOR : dim == 1 ? SG_T_FLOAT : dim == 2 ? SG_T_VEC2 : dim == 3 ? SG_T_VEC3 : SG_T_VEC4;
    return true;
}

static bool pv_eval(Pv *pv, KlyGraphId node, const char *pin, PvVal *out) {
    KlyGraphNode n;
    if (!kly_graph_node(pv->g, node, &n) || !n.known || pv->depth > 256) return false;
    if (strcmp(n.type, "graph.reroute") == 0) {
        const char *sp = NULL;
        KlyGraphId src = kly_graph_input_source(pv->g, n.id, "in", &sp);
        return src && pv_eval(pv, src, sp, out);
    }
    const SgNodeDef *d = sg_node_find(n.type);
    if (!d) return false;
    int k = sg_node_out_index(d, pin);
    if (k < 0) return false;
    uint64_t key = ((uint64_t)node << 8) | (uint32_t)k;
    uint64_t at = kly_map_get_or(&pv->memo, key, 0);
    if (at) {
        *out = pv->vals.data[at - 1];
        return true;
    }
    pv->depth++;
    bool ok = pv_node(pv, &n, d, (uint32_t)k, out) && !pv->fail;
    pv->depth--;
    if (!ok) return false;
    kly_vec_push(&pv->vals, *out);
    kly_map_set(&pv->memo, key, pv->vals.len);
    return true;
}

/* Whether everything upstream of the node evaluates on the CPU. */
bool kly_shader_graph_previewable(const KlyGraph *g, KlyGraphId node) {
    KlyGraphNode n;
    if (!kly_graph_node(g, node, &n) || !n.known) return false;
    const SgNodeDef *d = sg_node_find(n.type);
    if (!d || !d->nout || d->kind == SG_K_MASTER) return false;
    Pv pv = { .g = g, .uv = { 0.5f, 0.5f }, .n = { 0, 0, 1 }, .view = { 0, 0, 1 } };
    PvVal v;
    bool ok = pv_eval(&pv, node, d->out[0].name, &v);
    kly_map_free(&pv.memo);
    kly_vec_free(&pv.vals);
    return ok;
}

static uint8_t to8(float v) {
    if (!(v > 0.0f)) return 0;
    if (v >= 1.0f) return 255;
    return (uint8_t)(v * 255.0f + 0.5f);
}

bool kly_shader_graph_preview(const KlyGraph *g, KlyGraphId node, const char *pin, uint32_t size, float time, uint8_t *rgba) {
    KlyGraphNode n;
    if (!size || !kly_graph_node(g, node, &n) || !n.known) return false;
    const SgNodeDef *d = sg_node_find(n.type);
    if (!d || !d->nout) return false;
    if (!pin) pin = d->out[0].name;
    Pv pv = { .g = g, .time = time };
    bool ok = true;
    for (uint32_t y = 0; y < size && ok; y++)
        for (uint32_t x = 0; x < size && ok; x++) {
            float u = ((float)x + 0.5f) / (float)size, v = ((float)y + 0.5f) / (float)size;
            /* a unit sphere facing the viewer; uv across the swatch */
            float sx = u * 2.0f - 1.0f, sy = 1.0f - v * 2.0f, r2 = sx * sx + sy * sy;
            uint8_t *px = rgba + ((size_t)y * size + x) * 4;
            float sz = r2 < 1.0f ? sqrtf(1.0f - r2) : 0.0f;
            pv.uv[0] = u;
            pv.uv[1] = 1.0f - v;
            pv.n[0] = sx, pv.n[1] = sy, pv.n[2] = sz;
            if (r2 >= 1.0f) {
                float l = sqrtf(r2);
                pv.n[0] = sx / l, pv.n[1] = sy / l, pv.n[2] = 0;
            }
            memcpy(pv.pos, pv.n, sizeof pv.pos);
            pv.view[0] = 0, pv.view[1] = 0, pv.view[2] = 1;
            kly_map_clear(&pv.memo);
            kly_vec_clear(&pv.vals);
            PvVal out;
            ok = pv_eval(&pv, node, pin, &out);
            if (!ok) break;
            uint32_t dim = out.t == SG_T_DYN ? 4 : sg_type_dim(out.t);
            float c[3] = { out.c[0], dim > 1 ? out.c[1] : out.c[0], dim > 2 ? out.c[2] : (dim == 2 ? 0.0f : out.c[0]) };
            px[0] = to8(c[0]);
            px[1] = to8(c[1]);
            px[2] = to8(c[2]);
            px[3] = 255;
        }
    kly_map_free(&pv.memo);
    kly_vec_free(&pv.vals);
    return ok;
}
