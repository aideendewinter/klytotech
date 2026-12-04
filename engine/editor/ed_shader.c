/* Klytotech editor — shader graphs: the Shader Graph panel, live
 * compilation, node previews and material assignment (see
 * kly/editor_shader.h).
 *
 * Live compilation. Each frame the open graph's content is hashed (its
 * .kgraph text); a change regenerates the module on the main thread (fast,
 * gives diagnostics and the parameter table at once) and queues a slangc
 * compile on a background thread. A finished compile is applied on the
 * main thread: the scene library gets the compiled data as an override of
 * the graph's cooked data and the renderer swaps the pipelines under the
 * graph's key, so viewport meshes with materials of the graph update; a
 * parameter layout or pipeline flag change also recooks the viewport's
 * zones. A compile that fails keeps the last good shader live and badges
 * the nodes the errors come from.
 *
 * UI anchors: shader.new, shader.edit.<file>, shader.compile, shader.live,
 * shader.preview, shader.shape.<n>, shader.param.<name>, shader.material.new,
 * shader.material.<file>. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/editor_ext.h"
#include "kly/editor_shader.h"
#include "kly/editor_tools.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/material.h"
#include "kly/runtime.h"
#include "kly/thread.h"

#include <math.h>
#include <stdio.h>

void ed_graph_view_set(KlyEditor *ed, KlyGraph *g, const char *type, const char *path);
const char *ed_graph_view_path(const KlyEditor *ed);

#define PREVIEW_CELLS 12u /* node swatches: cells per side */

typedef struct ShaderJob {
    KlyThread thread;
    atomic_int done;
    KlyShaderGraphOutput out; /* owned by the thread until done */
    KlyStrBuf log;
    bool ok;
    char cache[1024];
    uint64_t hash;
    bool threaded; /* false: ran inline (no thread to join) */
} ShaderJob;

typedef struct NodePreview {
    KlyGraphId sub, node;
    bool ok;
    uint8_t rgba[PREVIEW_CELLS * PREVIEW_CELLS * 4];
} NodePreview;

/* A node the CPU can't evaluate (texture samples, custom code, subgraph
 * instances, derivatives), previewed on the GPU: its preview module
 * (kly_shader_graph_preview_generate) compiled in the background, one at a
 * time, cached by the module's hash (so only edits upstream of the node
 * recompile it), and drawn by ed_gpu into the node's slot, a few a frame
 * (ED_NODE_PREVIEWS_PER_FRAME). Nodes of the root graph and of a subgraph
 * opened on its own (keyed by both ids), the latter with the inputs of the
 * instance it was opened through (else the first instance of it). */
typedef struct GpuPreview {
    KlyGraphId sub, node;
    uint64_t graph_hash;        /* graph content its module was generated from */
    uint64_t ctx_hash;          /* and the instance path (subgraphs) */
    uint64_t src_key;           /* the module's cache key (0 = not previewable) */
    char *source;               /* the module, until compiled */
    KlyMaterialShaderData data; /* layout, flags; SPIR-V once compiled */
    bool ready, failed;
    uint64_t stamp;             /* bumped for every new image (code, time) */
    uint32_t slot;              /* ed_gpu's target; UINT32_MAX = none yet */
} GpuPreview;

struct EdShader {
    KlyVec(char *) files;     /* shader .kgraph paths under assets/ */
    KlyVec(char *) materials; /* .kmat paths of the open graph */
    uint64_t files_frame;
    uint64_t hash;            /* open graph content at the last generation */
    const KlyGraph *graph;    /* the graph that hash belongs to */
    KlyShaderGraphOutput gen; /* latest generation: source, layout, diagnostics */
    bool generated;
    KlyGraphDiagList diags;   /* generation + compile */
    /* Slang errors reported by a runtime's background compiles (the play
     * process), per graph: (graph, diag) until the graph compiles here */
    KlyVec(struct RuntimeDiag { uint64_t graph; KlyGraphDiag d; }) runtime_diags;
    KlyMaterialShaderData live; /* latest good compile (with SPIR-V) */
    bool have_live, compiled;
    uint64_t live_hash;
    ShaderJob *job;
    bool pending;             /* an edit arrived while compiling */
    bool live_compile;
    uint32_t compiles;
    uint64_t key;             /* shader key of the open graph */
    uint32_t shape;
    float yaw;
    double compile_ms;
    uint64_t job_t0;
    char status[200];
    KlyVec(NodePreview) previews;
    uint64_t previews_hash;
    KlyVec(GpuPreview) gpu_previews;
    KlyShaderCompileJob *pv_job;  /* the preview compile in flight */
    uint32_t pv_index;
    uint64_t pv_key;
    uint64_t preview_model;       /* material preview shape 3 */
    uint32_t gpu_drawn;           /* GPU node previews drawn this frame (status) */
    uint64_t stamps;              /* GPU preview images requested so far */
    uint32_t slots_used;          /* ed_gpu node preview targets handed out */
    bool node_mesh;               /* node previews on the material preview's mesh */
    uint32_t gpu_drawn_last;
    float time;
    bool param_gesture;
    bool live_offsets;            /* the last generation had a static vertex offset (terrains use it) */
};

static bool is_shader_graph(const KlyGraph *g);

const KlyMaterialShaderData *ed_shader_live_data(KlyEditor *ed, uint64_t *graph) {
    EdShader *s = ed->shader;
    if (!s || !s->graph || !s->generated || !is_shader_graph(kly_editor_open_graph(ed))) return NULL;
    *graph = s->key;
    return &s->gen.data;
}

static EdShader *sh(KlyEditor *ed) {
    if (!ed->shader) {
        ed->shader = KLY_NEW(EdShader);
        ed->shader->live_compile = true;
    }
    return ed->shader;
}

static bool is_shader_graph(const KlyGraph *g) {
    return g && strcmp(kly_graph_type_name(kly_graph_get_type(g)), KLY_SHADER_GRAPH_TYPE) == 0;
}

static void gpu_preview_free(GpuPreview *p) {
    kly_free(p->source);
    p->source = NULL;
    kly_material_shader_free(&p->data);
}

static void gpu_previews_free(EdShader *s) {
    if (s->pv_job) kly_shader_graph_compile_finish(s->pv_job, NULL, NULL, NULL);
    s->pv_job = NULL;
    kly_vec_foreach(GpuPreview, p, &s->gpu_previews) gpu_preview_free(p);
    kly_vec_clear(&s->gpu_previews);
    s->slots_used = 0;
}

static void collect_preview(KlyEditor *ed, EdShader *s, bool wait);
static void start_preview(KlyEditor *ed, EdShader *s);

static void job_finish(ShaderJob *j) {
    if (j->threaded) kly_thread_join(&j->thread);
    j->threaded = false;
    kly_shader_graph_output_free(&j->out);
    kly_sb_free(&j->log);
    kly_free(j);
}

void ed_shader_free(KlyEditor *ed) {
    EdShader *s = ed->shader;
    if (!s) return;
    if (s->job) job_finish(s->job);
    kly_vec_foreach(char *, f, &s->files) kly_free(*f);
    kly_vec_free(&s->files);
    kly_vec_foreach(char *, f, &s->materials) kly_free(*f);
    kly_vec_free(&s->materials);
    kly_shader_graph_output_free(&s->gen);
    kly_material_shader_free(&s->live);
    kly_vec_free(&s->diags);
    kly_vec_free(&s->runtime_diags);
    kly_vec_free(&s->previews);
    gpu_previews_free(s);
    kly_vec_free(&s->gpu_previews);
    kly_free(s);
    ed->shader = NULL;
}

/* ---- the open graph ---- */

/* Shader key: the asset GUID of the graph's file, else a hash of its path. */
static uint64_t graph_key(KlyEditor *ed) {
    const char *path = ed_graph_view_path(ed);
    if (!path || !path[0]) return kly_hash_cstr("unsaved shader graph");
    size_t rl = strlen(ed->root);
    const char *rel = strncmp(path, ed->root, rl) == 0 ? path + rl + 1 : path;
    if (strncmp(rel, "assets/", 7) == 0) rel += 7;
    KlyAssetDb *db = kly_editor_assets(ed);
    uint64_t id = db ? kly_assets_find(db, rel) : 0;
    return id ? id : kly_hash_cstr(rel);
}

static uint64_t content_hash(const KlyGraph *g) {
    KlyStrBuf text = { 0 };
    kly_graph_save(g, &text);
    uint64_t h = kly_hash_bytes(text.data, text.len, 0x73686164ull);
    kly_sb_free(&text);
    return h;
}

static void compile_thread(void *arg) {
    ShaderJob *j = arg;
    j->ok = kly_shader_graph_compile_spirv(&j->out, &(KlyShaderCompileDesc){ .cache_dir = j->cache }, &j->log);
    atomic_store(&j->done, 1);
}

static void cache_dir(KlyEditor *ed, char *out, size_t cap) {
    if (ed->project) snprintf(out, cap, "%s/.klyto/shaders", ed->root);
    else snprintf(out, cap, "%s", kly_shader_graph_cache_dir());
}

static void start_job(KlyEditor *ed) {
    EdShader *s = sh(ed);
    if (s->job || !s->generated || !s->gen.source) return;
    ShaderJob *j = KLY_NEW(ShaderJob);
    j->out.source = kly_strdup(s->gen.source);
    kly_material_shader_copy(&j->out.data, &s->gen.data);
    kly_vec_foreach(KlyShaderGraphLine, l, &s->gen.lines) kly_vec_push(&j->out.lines, *l);
    cache_dir(ed, j->cache, sizeof j->cache);
    j->hash = s->hash;
    s->job_t0 = kly_time_ns(); // determinism: editor tooling timing
    j->threaded = kly_thread_start(&j->thread, "shader compile", compile_thread, j, KLY_THREAD_PRIORITY_LOW);
    if (!j->threaded) compile_thread(j); /* no threads: inline */
    s->job = j;
    snprintf(s->status, sizeof s->status, "Compiling...");
}

/* Pushes a compiled shader into the viewport: the scene library's data for
 * the graph and the renderer's pipelines. */
static void apply_live(KlyEditor *ed) {
    EdShader *s = sh(ed);
    EdSceneGpu *sg = ed->gpu ? ed_gpu_scene(ed->gpu) : NULL;
    if (sg) ed_scene_gpu_material_shader(sg, s->key, &s->live);
}

static void collect_job(KlyEditor *ed, bool wait) {
    EdShader *s = sh(ed);
    ShaderJob *j = s->job;
    if (!j) return;
    if (!wait && !atomic_load(&j->done)) return;
    if (j->threaded) kly_thread_join(&j->thread);
    j->threaded = false;
    s->job = NULL;
    s->compile_ms = (double)(kly_time_ns() - s->job_t0) / 1e6; // determinism: editor tooling timing
    KlyGraph *g = kly_editor_open_graph(ed);
    bool current = g == s->graph && j->hash == s->hash;
    if (j->ok) {
        kly_material_shader_free(&s->live);
        kly_material_shader_copy(&s->live, &j->out.data);
        s->live.source = kly_strdup(j->out.source);
        s->have_live = true;
        s->live_hash = j->hash;
        s->compiles++;
        apply_live(ed);
        if (current) s->compiled = true;
        /* the game's errors for this graph are obsolete now */
        uint32_t keep = 0;
        for (uint32_t i = 0; i < s->runtime_diags.len; i++)
            if (s->runtime_diags.data[i].graph != s->key) s->runtime_diags.data[keep++] = s->runtime_diags.data[i];
        s->runtime_diags.len = keep;
        snprintf(s->status, sizeof s->status, "Compiled in %.0f ms: %u parameter(s)", s->compile_ms, s->live.param_count);
    } else if (current && g) {
        /* the job's line table belongs to the source it compiled */
        kly_shader_graph_map_errors(g, &j->out, kly_sb_cstr(&j->log));
        kly_vec_foreach(KlyGraphDiag, d, &j->out.diags) kly_vec_push(&s->diags, *d);
        snprintf(s->status, sizeof s->status, "Slang errors: the last good shader stays live");
    }
    job_finish(j);
    if (s->pending) {
        s->pending = false;
        start_job(ed);
    }
}

/* Regenerates when the open graph changed; starts a compile when live. */
static void refresh(KlyEditor *ed, bool force) {
    EdShader *s = sh(ed);
    KlyGraph *g = kly_editor_open_graph(ed);
    if (!is_shader_graph(g)) {
        s->graph = NULL;
        return;
    }
    uint64_t h = content_hash(g);
    if (!force && g == s->graph && h == s->hash) return;
    bool new_graph = g != s->graph;
    if (s->graph != g) gpu_previews_free(s); /* another graph: other nodes */
    s->graph = g;
    s->hash = h;
    s->key = graph_key(ed);
    kly_shader_graph_output_free(&s->gen);
    s->generated = kly_shader_graph_generate(g, &s->gen);
    s->compiled = false;
    kly_vec_clear(&s->diags);
    kly_vec_foreach(KlyGraphDiag, d, &s->gen.diags) kly_vec_push(&s->diags, *d);
    for (uint32_t i = 0; i < s->runtime_diags.len; i++)
        if (s->runtime_diags.data[i].graph == s->key) kly_vec_push(&s->diags, s->runtime_diags.data[i].d);
    if (new_graph) s->files_frame = 0;
    if (!s->generated) {
        snprintf(s->status, sizeof s->status, "%u diagnostic(s)", s->diags.len);
        return;
    }
    /* terrain layers using this graph: their static offsets from the edit */
    if (s->gen.data.flags & (KLY_MATERIAL_SHADER_STATIC_OFFSET | KLY_MATERIAL_SHADER_VERTEX_OFFSET) || s->live_offsets) {
        s->live_offsets = (s->gen.data.flags & KLY_MATERIAL_SHADER_STATIC_OFFSET) != 0;
        ed_terrain_shader_changed(ed);
    }
    if (s->live_compile || force) {
        if (s->job) s->pending = true;
        else start_job(ed);
    }
}

void ed_shader_update(KlyEditor *ed) {
    if (!ed->shader && !is_shader_graph(kly_editor_open_graph(ed))) return;
    EdShader *s = sh(ed);
    collect_job(ed, false);
    s->gpu_drawn_last = s->gpu_drawn;
    s->gpu_drawn = 0;
    collect_preview(ed, s, false);
    start_preview(ed, s);
    if (ed->frame_index % 3 == 0) refresh(ed, false);
    s->time += 1.0f / 60.0f;
    ed_graph_view_set_extra_diags(ed, is_shader_graph(kly_editor_open_graph(ed)) ? &s->diags : NULL);
}

/* ---- node previews (drawn by the graph widget) ---- */

static NodePreview *preview_of(EdShader *s, const KlyGraph *g, KlyGraphId node) {
    KlyGraphId sub = kly_graph_subgraph_id(g);
    kly_vec_foreach(NodePreview, p, &s->previews) if (p->sub == sub && p->node == node) return p;
    NodePreview *p = kly_vec_push_zero(&s->previews);
    p->sub = sub;
    p->node = node;
    p->ok = kly_shader_graph_preview(g, node, NULL, PREVIEW_CELLS, s->time, p->rgba);
    return p;
}

static void cache_dir(KlyEditor *ed, char *out, size_t cap);

/* A finished preview compile: the node's preview gets its SPIR-V (if the
 * module is still the one it shows). wait: until it is done. */
static void collect_preview(KlyEditor *ed, EdShader *s, bool wait) {
    if (!s->pv_job || (!wait && !kly_shader_graph_compile_done(s->pv_job))) return;
    uint32_t *spirv = NULL;
    size_t size = 0;
    KlyStrBuf log = { 0 };
    bool ok = kly_shader_graph_compile_finish(s->pv_job, &spirv, &size, &log);
    if (!ok) kly_log_warn("editor: a node preview failed to compile: %s", kly_sb_cstr(&log));
    kly_sb_free(&log);
    s->pv_job = NULL;
    GpuPreview *p = s->pv_index < s->gpu_previews.len ? &s->gpu_previews.data[s->pv_index] : NULL;
    if (p && p->src_key == s->pv_key) {
        if (ok) {
            kly_free(p->data.spirv);
            p->data.spirv = spirv;
            p->data.spirv_size = size;
            spirv = NULL;
            p->ready = true;
            p->stamp = ++s->stamps;
        } else {
            p->failed = true; /* the panel shows the graph's own errors */
        }
        kly_free(p->source);
        p->source = NULL;
    }
    kly_free(spirv);
    KLY_UNUSED(ed);
}

/* Starts the next preview that needs compiling (one at a time). */
static void start_preview(KlyEditor *ed, EdShader *s) {
    if (s->pv_job) return;
    for (uint32_t i = 0; i < s->gpu_previews.len; i++) {
        GpuPreview *p = &s->gpu_previews.data[i];
        if (p->ready || p->failed || !p->source) continue;
        char cache[1024];
        cache_dir(ed, cache, sizeof cache);
        s->pv_job = kly_shader_graph_compile_start(p->source, &(KlyShaderCompileDesc){ .cache_dir = cache });
        s->pv_index = i;
        s->pv_key = p->src_key;
        return;
    }
}

/* The GPU preview of a node (NULL: none possible), its module regenerated
 * when the graph changed. */
static GpuPreview *gpu_preview_of(KlyEditor *ed, EdShader *s, const KlyGraph *g, KlyGraphId node, uint32_t *slot) {
    if (!ed->gpu || !kly_shader_graph_slangc_available()) return NULL;
    KlyGraphId sub = kly_graph_subgraph_id(g);
    GpuPreview *p = NULL;
    for (uint32_t i = 0; i < s->gpu_previews.len && !p; i++)
        if (s->gpu_previews.data[i].node == node && s->gpu_previews.data[i].sub == sub) p = &s->gpu_previews.data[i];
    if (!p) {
        if (s->gpu_previews.len >= ED_NODE_PREVIEW_MAX) return NULL;
        p = kly_vec_push_zero(&s->gpu_previews);
        p->sub = sub;
        p->node = node;
        p->slot = UINT32_MAX;
    }
    /* a subgraph opened through an instance: previewed with its inputs */
    const KlyGraphId *path = NULL;
    uint32_t path_len = sub && g == kly_editor_graph_shown(ed) ? kly_editor_graph_instance_path(ed, &path) : 0;
    uint64_t ctx = kly_hash_bytes(path, sizeof(KlyGraphId) * path_len, 0x70617468ull);
    if (p->graph_hash != s->hash || !p->graph_hash || p->ctx_hash != ctx) {
        p->graph_hash = s->hash;
        p->ctx_hash = ctx;
        KlyShaderGraphOutput out;
        uint64_t key = 0;
        if (kly_shader_graph_preview_generate_in(g, path, path_len, node, NULL, &out) && out.source)
            key = kly_shader_graph_cache_key(out.source);
        if (key != p->src_key) { /* something upstream of the node changed */
            gpu_preview_free(p);
            p->src_key = key;
            p->ready = p->failed = false;
            if (key) {
                p->source = out.source;
                out.source = NULL;
                p->data = out.data;
                out.data = (KlyMaterialShaderData){ 0 };
            }
        }
        kly_shader_graph_output_free(&out);
    }
    if (p->src_key && p->slot == UINT32_MAX && s->slots_used < ED_NODE_PREVIEW_MAX) p->slot = s->slots_used++;
    *slot = p->slot;
    return p->src_key && p->slot != UINT32_MAX ? p : NULL;
}

/* The node previews' view of the preview mesh: the material preview's,
 * in steps of a sixteenth of a turn, so they turn with it while each image
 * is redrawn once per step (a few a frame) rather than every frame. */
#define NODE_VIEW_STEPS 16.0f
static float node_view_yaw(const EdShader *s) {
    float step = 6.28318531f / NODE_VIEW_STEPS;
    return floorf(s->yaw / step) * step;
}

/* Under each previewable node: a swatch of its first output. Recomputed
 * when the graph changes and, for time-driven graphs, a few times a second. */
static void node_hook(KlyEditor *ed, const KlyGraph *g, KlyGraphId node, ImDrawList *dl, ImVec2 a, ImVec2 b, float zoom,
                      void *user) {
    KLY_UNUSED(user);
    EdShader *s = ed->shader;
    if (!s || !is_shader_graph(g)) return;
    uint64_t h = s->hash ^ ((uint64_t)kly_graph_subgraph_id(g) << 48);
    bool animated = s->gen.data.flags & KLY_MATERIAL_SHADER_USES_TIME;
    if (h != s->previews_hash || (animated && ed->frame_index % 15 == 0 && node == kly_graph_node_at(g, 0).id)) {
        kly_vec_clear(&s->previews);
        s->previews_hash = h;
    }
    NodePreview *p = preview_of(s, g, node);
    float size = 48.0f * zoom, cell = size / (float)PREVIEW_CELLS;
    ImVec2 o = ed_v2(a.x + 4 * zoom, b.y + 4 * zoom);
    if (!p->ok) { /* the GPU, when it can */
        uint32_t slot = 0;
        GpuPreview *gp = gpu_preview_of(ed, s, g, node, &slot);
        if (!gp) return;
        collect_preview(ed, s, false);
        start_preview(ed, s);
        if (!gp->ready) return;
        if (animated && ed->frame_index % 15 == 0) gp->stamp = ++s->stamps;
        /* the latest image of the slot (a new one renders in a later frame) */
        EdNodePreviewMesh mesh = { s->node_mesh, s->shape, s->preview_model, node_view_yaw(s) };
        uint64_t tex = ed_gpu_node_preview(ed->gpu, slot, kly_hash_combine(kly_hash_cstr("node preview"), slot), &gp->data,
                                           &mesh, gp->stamp);
        if (!tex) return;
        ImTextureRef_c ref = { NULL, tex };
        ImDrawList_AddImage(dl, ref, o, ed_v2(o.x + size, o.y + size), ed_v2(0, 0), ed_v2(1, 1), 0xffffffff);
        ImDrawList_AddRect(dl, o, ed_v2(o.x + size, o.y + size), 0x80ffffffu, 2, 1, 0);
        char an[64];
        snprintf(an, sizeof an, "graph.preview.%u", node);
        ed_kui_anchor_rect(an, o.x, o.y, size, size);
        s->gpu_drawn++;
        return;
    }
    for (uint32_t y = 0; y < PREVIEW_CELLS; y++)
        for (uint32_t x = 0; x < PREVIEW_CELLS; x++) {
            const uint8_t *c = &p->rgba[(y * PREVIEW_CELLS + x) * 4];
            ImU32 col = (ImU32)c[0] | ((ImU32)c[1] << 8) | ((ImU32)c[2] << 16) | 0xff000000u;
            ImDrawList_AddRectFilled(dl, ed_v2(o.x + (float)x * cell, o.y + (float)y * cell),
                                     ed_v2(o.x + (float)(x + 1) * cell, o.y + (float)(y + 1) * cell), col, 0, 0);
        }
    ImDrawList_AddRect(dl, o, ed_v2(o.x + size, o.y + size), 0x80ffffffu, 2, 1, 0);
    char an[64];
    snprintf(an, sizeof an, "graph.preview.%u", node);
    ed_kui_anchor_rect(an, o.x, o.y, size, size);
}

/* ---- files ---- */

static void scan(KlyEditor *ed, const char *dir, const char *rel, int depth) {
    EdShader *s = sh(ed);
    KlyPathList names = { 0 };
    if (depth > 12 || !kly_fs_list(dir, &names)) return;
    kly_vec_foreach(char *, nm, &names) {
        KlyStrBuf full = { 0 }, r = { 0 };
        kly_path_join(&full, dir, *nm);
        if (rel[0]) kly_path_join(&r, rel, *nm);
        else kly_sb_append_c(&r, *nm);
        size_t len = strlen(*nm);
        if (kly_fs_is_dir(kly_sb_cstr(&full))) {
            scan(ed, kly_sb_cstr(&full), kly_sb_cstr(&r), depth + 1);
        } else if (len > 7 && strcmp(*nm + len - 7, ".kgraph") == 0) {
            size_t n = 0;
            char *text = kly_fs_read(kly_sb_cstr(&full), &n);
            char type[64];
            if (text && kly_shader_graph_file_type((KlyStr){ text, n }, type, sizeof type) && strcmp(type, KLY_SHADER_GRAPH_TYPE) == 0)
                kly_vec_push(&s->files, kly_strdup(kly_sb_cstr(&r)));
            kly_free(text);
        } else if (len > 5 && strcmp(*nm + len - 5, ".kmat") == 0 && s->graph) {
            size_t n = 0;
            char *text = kly_fs_read(kly_sb_cstr(&full), &n);
            KlyMaterialFile m;
            if (text && kly_material_file_read(&m, (KlyStr){ text, n }, NULL) && m.shader == s->key)
                kly_vec_push(&s->materials, kly_strdup(kly_sb_cstr(&r)));
            kly_material_file_free(&m);
            kly_free(text);
        }
        kly_sb_free(&full);
        kly_sb_free(&r);
    }
    kly_fs_list_free(&names);
}

static void refresh_files(KlyEditor *ed) {
    EdShader *s = sh(ed);
    if (s->files_frame && ed->frame_index - s->files_frame < 120) return;
    s->files_frame = ed->frame_index ? ed->frame_index : 1;
    kly_vec_foreach(char *, f, &s->files) kly_free(*f);
    kly_vec_clear(&s->files);
    kly_vec_foreach(char *, f, &s->materials) kly_free(*f);
    kly_vec_clear(&s->materials);
    if (!ed->project) return;
    KlyStrBuf dir = { 0 };
    kly_path_join(&dir, ed->root, "assets");
    scan(ed, kly_sb_cstr(&dir), "", 0);
    kly_sb_free(&dir);
}

static bool abs_asset(KlyEditor *ed, const char *rel, KlyStrBuf *out) {
    if (!ed->project) return false;
    KlyStrBuf a = { 0 };
    kly_path_join(&a, ed->root, "assets");
    kly_path_join(out, kly_sb_cstr(&a), rel);
    kly_sb_free(&a);
    return true;
}

bool kly_editor_shader_graph_open(KlyEditor *ed, const char *rel_path) {
    KlyStrBuf full = { 0 }, err = { 0 };
    if (!abs_asset(ed, rel_path, &full)) return false;
    KlyGraph *g = kly_graph_load_file(ed->graphs, kly_sb_cstr(&full), &err);
    bool ok = is_shader_graph(g);
    if (ok) {
        ed_graph_view_set(ed, g, KLY_SHADER_GRAPH_TYPE, kly_sb_cstr(&full));
        snprintf(sh(ed)->status, sizeof sh(ed)->status, "Editing %s", rel_path);
        EdPanel *p = ed_find_panel(ed, "Shader Graph");
        if (p) p->open = true;
        refresh(ed, true);
    } else {
        if (g) kly_graph_destroy(g);
        snprintf(sh(ed)->status, sizeof sh(ed)->status, "Could not open %s: %s", rel_path,
                 err.len ? kly_sb_cstr(&err) : "not a shader graph");
    }
    kly_sb_free(&full);
    kly_sb_free(&err);
    return ok;
}

/* Sets one props field of a node (one undoable graph edit). */
static bool set_field(KlyEditor *ed, KlyGraph *g, KlyGraphId node, const char *field, const float *v, uint32_t n,
                      const char *str) {
    KlyGraphNode nd;
    if (!kly_graph_node(g, node, &nd) || !nd.props_type) return false;
    KlyTypeRegistry *types = kly_graph_registry_types(ed->graphs);
    const KlyTypeDesc *td = kly_types_get(types, nd.props_type);
    const KlyFieldDesc *f = NULL;
    for (uint32_t i = 0; td && i < td->field_count; i++)
        if (strcmp(td->fields[i].name, field) == 0) f = &td->fields[i];
    if (!f) return false;
    uint8_t *buf = kly_alloc(td->size);
    kly_value_init(types, nd.props_type, buf, 1);
    kly_value_copy(types, nd.props_type, buf, nd.props, 1);
    uint8_t *p = buf + f->offset;
    const KlyTypeDesc *ft = kly_types_get(types, f->type);
    switch (f->type) {
    case KLY_TYPE_F32: *(float *)p = v[0]; break;
    case KLY_TYPE_VEC2: memcpy(p, v, sizeof(float) * KLY_MIN(n, 2u)); break;
    case KLY_TYPE_VEC3: memcpy(p, v, sizeof(float) * KLY_MIN(n, 3u)); break;
    case KLY_TYPE_VEC4: memcpy(p, v, sizeof(float) * KLY_MIN(n, 4u)); break;
    case KLY_TYPE_BOOL: *(bool *)p = v[0] != 0; break;
    case KLY_TYPE_I32: *(int32_t *)p = (int32_t)v[0]; break;
    case KLY_TYPE_STRING:
        kly_free(*(char **)p);
        *(char **)p = kly_strdup(str ? str : "");
        break;
    default:
        if (ft && ft->kind == KLY_KIND_ENUM) *(int32_t *)p = (int32_t)v[0];
        break;
    }
    bool ok = kly_graph_set_props(g, node, buf);
    kly_value_fini(types, nd.props_type, buf, 1);
    kly_free(buf);
    return ok;
}

bool kly_editor_shader_graph_new(KlyEditor *ed, const char *rel_path) {
    const KlyGraphType *t = kly_graph_type_find(ed->graphs, KLY_SHADER_GRAPH_TYPE);
    KlyStrBuf full = { 0 };
    if (!t || !abs_asset(ed, rel_path, &full)) return false;
    KlyGraph *g = kly_graph_create(t);
    KlyGraphId out = kly_graph_add_node(g, "output.pbr", kly_v2(420, 0));
    KlyGraphId col = kly_graph_add_node(g, "param.color", kly_v2(0, 0));
    set_field(ed, g, col, "name", NULL, 0, "base_color");
    float grey[4] = { 0.8f, 0.8f, 0.8f, 1.0f };
    set_field(ed, g, col, "value", grey, 4, NULL);
    kly_graph_connect(g, col, "out", out, "base_color", NULL);
    kly_graph_clear_history(g);
    KlyStrBuf dir = { 0 };
    kly_sb_append(&dir, kly_path_dirname(kly_sb_str(&full)));
    kly_fs_mkdirs(kly_sb_cstr(&dir));
    bool ok = kly_graph_save_file(g, kly_sb_cstr(&full));
    if (ok) ed_files_synced(ed, kly_sb_cstr(&full)); /* the editor's own file, not an outside change */
    kly_graph_destroy(g);
    kly_sb_free(&dir);
    kly_sb_free(&full);
    if (ok && kly_editor_assets(ed)) kly_assets_scan(kly_editor_assets(ed));
    sh(ed)->files_frame = 0;
    return ok && kly_editor_shader_graph_open(ed, rel_path);
}

bool kly_editor_shader_graph_compile(KlyEditor *ed) {
    EdShader *s = sh(ed);
    collect_job(ed, true);
    refresh(ed, true);
    collect_job(ed, true);
    return s->compiled;
}

void kly_editor_shader_graph_wait(KlyEditor *ed) {
    if (!ed->shader) return;
    collect_job(ed, true);
    while (ed->shader->job) collect_job(ed, true);
}

KlyEditorShaderStatus kly_editor_shader_graph_status(const KlyEditor *ed) {
    KlyEditorShaderStatus st = { 0 };
    const EdShader *s = ed->shader;
    const KlyGraph *g = kly_editor_open_graph(ed);
    st.open = is_shader_graph(g);
    if (!s) return st;
    st.generated = s->generated;
    st.compiled = s->compiled;
    st.compiling = s->job != NULL;
    kly_vec_foreach(const KlyGraphDiag, d, &s->diags) {
        if (d->severity == KLY_GRAPH_ERROR) st.errors++;
        else st.warnings++;
    }
    st.params = s->gen.data.param_count;
    st.graph = s->key;
    st.compiles = s->compiles;
    st.source = s->gen.source;
    st.gpu_previews = s->gpu_drawn_last;
    st.preview_yaw = s->yaw;
    st.node_preview_yaw = node_view_yaw(s);
    kly_vec_foreach(const GpuPreview, p, &s->gpu_previews) st.gpu_previews_compiling += !p->ready && !p->failed && p->src_key;
    return st;
}

void ed_shader_runtime_diags(KlyEditor *ed, uint64_t graph, const KlyGraphDiag *diags, uint32_t count) {
    EdShader *s = sh(ed);
    uint32_t keep = 0;
    for (uint32_t i = 0; i < s->runtime_diags.len; i++)
        if (s->runtime_diags.data[i].graph != graph) s->runtime_diags.data[keep++] = s->runtime_diags.data[i];
    s->runtime_diags.len = keep;
    for (uint32_t i = 0; i < count; i++) {
        kly_vec_push_zero(&s->runtime_diags);
        kly_vec_last(&s->runtime_diags).graph = graph;
        kly_vec_last(&s->runtime_diags).d = diags[i];
    }
    if (graph == s->key) {
        for (uint32_t i = 0; i < count; i++) kly_vec_push(&s->diags, diags[i]); /* badged now, kept across regenerations */
        snprintf(s->status, sizeof s->status, "Slang errors in the game's compile");
    }
}

const KlyGraphDiagList *kly_editor_shader_graph_diags(const KlyEditor *ed) { return ed->shader ? &ed->shader->diags : NULL; }

void kly_editor_shader_graph_previews_wait(KlyEditor *ed) {
    EdShader *s = ed->shader;
    if (!s) return;
    for (;;) {
        collect_preview(ed, s, true);
        start_preview(ed, s);
        if (!s->pv_job) break;
    }
}

void kly_editor_shader_graph_node_previews_on_mesh(KlyEditor *ed, bool on) { sh(ed)->node_mesh = on; }

void kly_editor_shader_graph_preview_model(KlyEditor *ed, uint64_t model) {
    EdShader *s = sh(ed);
    s->preview_model = model;
    if (model) s->shape = 3;
    else if (s->shape == 3) s->shape = 0;
}

void kly_editor_shader_graph_preview_shape(KlyEditor *ed, uint32_t shape) {
    EdShader *s = sh(ed);
    s->shape = KLY_MIN(shape, s->preview_model ? 3u : 2u);
}

/* The name a param node exposes ("" for other nodes). */
static const char *param_name(KlyEditor *ed, const KlyGraphNode *nd) {
    if (strncmp(nd->type, "param.", 6) != 0 || !nd->props) return "";
    const KlyTypeDesc *td = kly_types_get(kly_graph_registry_types(ed->graphs), nd->props_type);
    for (uint32_t f = 0; td && f < td->field_count; f++)
        if (strcmp(td->fields[f].name, "name") == 0) {
            const char *nm = *(char *const *)((const uint8_t *)nd->props + td->fields[f].offset);
            return nm ? nm : "";
        }
    return "";
}

/* Every param node exposing `name`, in the root graph and its subgraphs. */
static uint32_t param_nodes(KlyEditor *ed, KlyGraph *g, const char *name, KlyGraph **gs, KlyGraphId *ids, uint32_t cap) {
    uint32_t n = 0;
    for (int pass = -1; pass < (int)kly_graph_subgraph_count(g); pass++) {
        KlyGraph *sg = pass < 0 ? g : kly_graph_subgraph_at(g, (uint32_t)pass);
        for (uint32_t i = 0; i < kly_graph_node_count(sg) && n < cap; i++) {
            KlyGraphNode nd = kly_graph_node_at(sg, i);
            if (strcmp(param_name(ed, &nd), name) != 0) continue;
            gs[n] = sg;
            ids[n] = nd.id;
            n++;
        }
    }
    return n;
}

bool kly_editor_shader_graph_set_param(KlyEditor *ed, const char *name, const float *v, uint32_t count) {
    KlyGraph *g = kly_editor_open_graph(ed);
    if (!is_shader_graph(g) || !name || !name[0]) return false;
    KlyGraph *gs[64];
    KlyGraphId ids[64];
    uint32_t n = param_nodes(ed, g, name, gs, ids, 64), done = 0;
    kly_graph_begin(g, "Set parameter");
    for (uint32_t i = 0; i < n; i++) done += set_field(ed, gs[i], ids[i], "value", v, count, NULL);
    kly_graph_end(g);
    return done > 0;
}

/* ---- materials ---- */

static void save_material(KlyEditor *ed, const char *rel, const KlyMaterialFile *m) {
    KlyStrBuf full = { 0 }, text = { 0 };
    if (abs_asset(ed, rel, &full)) {
        kly_material_file_write(m, &text);
        if (kly_fs_write(kly_sb_cstr(&full), text.data, text.len)) ed_files_synced(ed, kly_sb_cstr(&full));
    }
    kly_sb_free(&full);
    kly_sb_free(&text);
}

uint64_t kly_editor_material_new(KlyEditor *ed, const char *rel_path) {
    EdShader *s = sh(ed);
    KlyAssetDb *db = kly_editor_assets(ed);
    if (!is_shader_graph(kly_editor_open_graph(ed)) || !db) return 0;
    refresh(ed, false);
    KlyMaterialFile m;
    kly_material_file_init(&m);
    m.shader = s->key;
    save_material(ed, rel_path, &m);
    kly_material_file_free(&m);
    kly_assets_scan(db);
    s->files_frame = 0;
    return kly_assets_find(db, rel_path);
}

bool kly_editor_material_set(KlyEditor *ed, uint64_t material, const char *name, const float *v, uint32_t count) {
    KlyAssetDb *db = kly_editor_assets(ed);
    KlyAssetInfo info;
    if (!db || !kly_assets_info(db, material, &info)) return false;
    KlyStrBuf full = { 0 };
    abs_asset(ed, info.path, &full);
    size_t n = 0;
    char *text = kly_fs_read(kly_sb_cstr(&full), &n);
    KlyMaterialFile m;
    bool ok = text && kly_material_file_read(&m, (KlyStr){ text, n }, NULL);
    if (ok) {
        kly_material_file_set(&m, name, v, count);
        save_material(ed, info.path, &m);
        /* live: the viewport takes the new values before the recook */
        EdSceneGpu *sg = ed->gpu ? ed_gpu_scene(ed->gpu) : NULL;
        if (sg) ed_scene_gpu_material_file(sg, material, &m);
    }
    kly_material_file_free(&m);
    kly_free(text);
    kly_sb_free(&full);
    return ok;
}

bool kly_editor_assign_material(KlyEditor *ed, KlyEntity e, uint64_t material) {
    if (!e || !kly_get(ed->ecs, e, KlyStaticMesh)) return false;
    bool ok = kly_undo_set_field(ed->undo, e, KLY_ID(KlyStaticMesh), "material", &material);
    if (ok) {
        KlyZoneKey z = ed_entity_zone(ed, e);
        if (z) ed_zones_mark_dirty(ed, z);
    }
    return ok;
}

KlyEntity kly_editor_drop_material(KlyEditor *ed, float x, float y, uint64_t material) {
    KlyVec3 ro, rd;
    ed_viewport_ray(ed, x, y, &ro, &rd);
    float best = 1e30f;
    KlyEntity hit = 0;
    kly_vec_foreach(EdPickable, p, &ed->vp.pick) {
        float t;
        if (kly_get(ed->ecs, p->e, KlyStaticMesh) && kly_ray_box(ro, rd, p->model, &t) && t < best) best = t, hit = p->e;
    }
    if (hit && kly_editor_assign_material(ed, hit, material)) {
        ed->selected = hit;
        return hit;
    }
    return 0;
}

/* The material preview's model (shape 3): any model asset of the project. */
static void model_picker(KlyEditor *ed, EdShader *s) {
    KlyAssetDb *db = kly_editor_assets(ed);
    KlyAssetInfo cur;
    const char *label = s->preview_model && db && kly_assets_info(db, s->preview_model, &cur) ? cur.path : "Pick a model";
    if (igBeginCombo("##preview_model", label, 0)) {
        for (uint32_t i = 0; db && i < kly_assets_count(db); i++) {
            KlyAssetInfo info;
            if (!kly_assets_at(db, i, &info) || info.type != KLY_ASSET_MODEL) continue;
            if (igSelectable_Bool(info.path, info.ref == s->preview_model, 0, ed_v2(0, 0))) s->preview_model = info.ref;
        }
        igEndCombo();
    }
    ed_kui_anchor("shader.preview.model");
}

/* Material assets for the Inspector's picker of KlyStaticMesh.material. */
static uint32_t mat_count(void *user) {
    KlyEditor *ed = user;
    EdShader *s = sh(ed);
    KlyAssetDb *db = kly_editor_assets(ed);
    KLY_UNUSED(s);
    uint32_t n = 0;
    int t = kly_shader_graph_material_type();
    for (uint32_t i = 0; db && i < kly_assets_count(db); i++) {
        KlyAssetInfo info;
        n += kly_assets_at(db, i, &info) && (int)info.type == t;
    }
    return n;
}
static bool mat_at(KlyEditor *ed, uint32_t index, KlyAssetInfo *out) {
    KlyAssetDb *db = kly_editor_assets(ed);
    int t = kly_shader_graph_material_type();
    for (uint32_t i = 0, k = 0; db && i < kly_assets_count(db); i++) {
        if (!kly_assets_at(db, i, out) || (int)out->type != t) continue;
        if (k++ == index) return true;
    }
    return false;
}
static const char *mat_name(void *user, uint32_t index) {
    KlyAssetInfo info;
    return mat_at(user, index, &info) ? info.path : "";
}
static uint64_t mat_id(void *user, uint32_t index) {
    KlyAssetInfo info;
    return mat_at(user, index, &info) ? info.ref : 0;
}

bool ed_shader_ref_source(KlyEditor *ed, const char *comp, const char *field, KuiPickSource *out) {
    if (strcmp(comp, "KlyStaticMesh") != 0 || strcmp(field, "material") != 0) return false;
    *out = (KuiPickSource){ mat_count, mat_name, mat_id, ed };
    return true;
}

/* ---- panel ---- */

static void param_editor(KlyEditor *ed, EdShader *s, KlyGraph *g) {
    if (!s->gen.data.param_count) {
        kui_text_dim("No exposed parameters (add Parameter nodes).");
        return;
    }
    const char *group = NULL;
    bool open = false;
    for (uint32_t i = 0; i < s->gen.data.param_count; i++) {
        const KlyMaterialParam *p = &s->gen.data.params[i];
        if (!group || strcmp(group, p->group) != 0) {
            if (open) kui_props_end();
            group = p->group;
            kui_text_accent("%s", group[0] ? group : "Parameters");
            char id[64];
            snprintf(id, sizeof id, "sgparams.%s", group);
            open = kui_props_begin(id);
        }
        if (!open) continue;
        /* the first node of the parameter carries what is edited */
        KlyGraph *pg = NULL;
        KlyGraphId pid = 0;
        param_nodes(ed, g, p->name, &pg, &pid, 1);
        igPushID_Str(p->name);
        char an[96];
        snprintf(an, sizeof an, "shader.param.%s", p->name);
        bool changed = false;
        float v[4];
        memcpy(v, p->value, sizeof v);
        switch (p->type) {
        case KLY_MPARAM_COLOR: changed = kui_prop_color(p->name, v, true); break;
        case KLY_MPARAM_VECTOR: changed = kui_prop_vec(p->name, v, 4, 0.01f, 0, 0, NULL); break;
        case KLY_MPARAM_BOOL: {
            bool b = v[0] != 0;
            if ((changed = kui_prop_bool(p->name, &b))) v[0] = b ? 1.0f : 0.0f;
            break;
        }
        case KLY_MPARAM_TEXTURE: kui_prop_readonly(p->name, "texture (%s)", p->texture ? "asset" : "default"); break;
        default: {
            double d = v[0];
            double lo = p->min, hi = p->max;
            if ((changed = kui_prop_float(p->name, &d, lo < hi ? (hi - lo) / 200.0 : 0.01, lo, hi, NULL))) v[0] = (float)d;
            break;
        }
        }
        ed_kui_anchor(an);
        if (kui_edit_started() && pg && !s->param_gesture) {
            kly_graph_begin(g, "Edit parameter");
            s->param_gesture = true;
        }
        if (changed && pid) {
            /* every node of the parameter, so they never disagree */
            KlyGraph *gs[64];
            KlyGraphId ids[64];
            uint32_t n = param_nodes(ed, g, p->name, gs, ids, 64);
            for (uint32_t k = 0; k < n; k++) set_field(ed, gs[k], ids[k], "value", v, 4, NULL);
        }
        if (s->param_gesture && !igIsAnyItemActive()) {
            kly_graph_end(g);
            s->param_gesture = false;
        }
        igPopID();
    }
    if (open) kui_props_end();
}

void ed_shader_panel(KlyEditor *ed, void *user) {
    KLY_UNUSED(user);
    EdShader *s = sh(ed);
    refresh_files(ed);
    kui_heading("Shader graphs");
    if (kui_button(KUI_ICON_FILE " New")) {
        char rel[96];
        for (uint32_t i = 1; i < 1000; i++) {
            snprintf(rel, sizeof rel, "materials/shader_%u.kgraph", i);
            KlyStrBuf full = { 0 };
            abs_asset(ed, rel, &full);
            bool taken = kly_fs_exists(kly_sb_cstr(&full));
            kly_sb_free(&full);
            if (!taken) break;
        }
        kly_editor_shader_graph_new(ed, rel);
    }
    ed_kui_anchor("shader.new");
    kly_vec_foreach(char *, f, &s->files) {
        igPushID_Str(*f);
        if (kui_button("Edit")) kly_editor_shader_graph_open(ed, *f);
        char an[300];
        snprintf(an, sizeof an, "shader.edit.%s", *f);
        ed_kui_anchor(an);
        igSameLine(0, 8);
        kui_text("%s", *f);
        igPopID();
    }
    if (!s->files.len) kui_text_dim("No shader graphs under assets/.");
    KlyGraph *g = kly_editor_open_graph(ed);
    if (!is_shader_graph(g)) {
        kui_separator();
        kui_text_dim("Open a shader graph to compile and preview it.");
        return;
    }
    kui_separator();
    if (kui_button_primary("Compile")) kly_editor_shader_graph_compile(ed);
    ed_kui_anchor("shader.compile");
    kui_same_line();
    kui_checkbox("Live", &s->live_compile);
    ed_kui_anchor("shader.live");
    KlyEditorShaderStatus st = kly_editor_shader_graph_status(ed);
    if (st.errors) kui_text_error(KUI_ICON_ERROR " %u error(s)", st.errors);
    else if (st.compiling) kui_text_dim("Compiling...");
    else if (st.compiled) kui_text_dim("%s", s->status);
    else if (!kly_shader_graph_slangc_available()) kui_text_dim("Generated (slangc not found: set KLY_SLANGC to compile)");
    else kui_text_dim("%s", s->status);
    kly_vec_foreach(KlyGraphDiag, d, &s->diags)
        if (d->severity == KLY_GRAPH_ERROR) kui_text_error("node %u%s: %s", d->node, d->subgraph ? " (subgraph)" : "", d->msg);
        else kui_text_dim("node %u: %s", d->node, d->msg);
    /* material preview */
    kui_separator();
    kui_heading("Preview");
    static const char *shapes[4] = { "Sphere", "Plane", "Cube", "Model" };
    for (uint32_t i = 0; i < 4; i++) {
        if (i) kui_same_line();
        if (kui_radio(shapes[i], s->shape == i)) s->shape = i;
        char an[48];
        snprintf(an, sizeof an, "shader.shape.%u", i);
        ed_kui_anchor(an);
    }
    if (s->shape == 3) model_picker(ed, s);
    kui_checkbox("Node previews on this mesh", &s->node_mesh);
    ed_kui_anchor("shader.node_mesh");
    s->yaw += 0.01f;
    uint64_t tex = ed->gpu ? ed_gpu_material_preview(ed->gpu, s->key, s->have_live ? &s->live : &s->gen.data, s->shape, s->yaw,
                                                     s->shape == 3 ? s->preview_model : 0)
                           : 0;
    if (tex) {
        ImTextureRef_c ref = { NULL, tex };
        igImage(ref, ed_v2(192, 192), ed_v2(0, 0), ed_v2(1, 1));
    } else {
        igDummy(ed_v2(192, 192));
    }
    ed_kui_anchor("shader.preview");
    /* parameters */
    kui_separator();
    kui_heading("Parameters");
    param_editor(ed, s, g);
    /* materials using this graph */
    kui_separator();
    kui_heading("Materials");
    if (kui_button("New material")) {
        char rel[160];
        const char *path = ed_graph_view_path(ed);
        KlyStr stem = path ? kly_path_stem(kly_path_filename(kly_str(path))) : kly_str("material");
        for (uint32_t i = 0; i < 1000; i++) {
            snprintf(rel, sizeof rel, i ? "materials/%.*s_%u.kmat" : "materials/%.*s.kmat", KLY_STR_ARG(stem), i);
            KlyStrBuf full = { 0 };
            abs_asset(ed, rel, &full);
            bool taken = kly_fs_exists(kly_sb_cstr(&full));
            kly_sb_free(&full);
            if (!taken) break;
        }
        if (kly_editor_material_new(ed, rel)) ed_toast(ed, "Created %s: drag it onto a mesh in the viewport", rel);
    }
    ed_kui_anchor("shader.material.new");
    kly_vec_foreach(char *, f, &s->materials) {
        kui_text(KUI_ICON_FILE " %s", *f);
        char an[300];
        snprintf(an, sizeof an, "shader.material.%s", *f);
        ed_kui_anchor(an);
    }
}

void ed_shader_init(KlyEditor *ed) { ed_graph_view_set_node_hook(ed, node_hook, NULL); }

bool ed_shader_save(KlyEditor *ed) {
    KlyGraph *g = kly_editor_open_graph(ed);
    const char *path = ed_graph_view_path(ed);
    if (!is_shader_graph(g) || !path || !path[0]) return true;
    if (!ed_graph_view_unsaved(ed, NULL)) return true; /* unchanged */
    if (ed_files_blocked(ed, path)) return false;  /* changed on disk: waits for the prompt */
    bool ok = kly_graph_save_file(g, path);
    if (ok) ed_graph_view_mark_saved(ed), ed_files_synced(ed, path);
    if (ok && kly_editor_assets(ed)) kly_assets_scan(kly_editor_assets(ed));
    return ok;
}
