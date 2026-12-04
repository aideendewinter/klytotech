/* Shader graphs compiled in the background. The runtime turns cook
 * compiles off (kly_shader_graph_set_cook_compiles), so a graph whose
 * module is in neither the project's cache (.klyto/shaders) nor its
 * shipped cache (shaders/compiled) cooks at once without SPIR-V and its
 * materials draw with the fallback factors. Here, once per frame
 * boundary, such graphs get a compile on a thread of their own; a
 * finished compile becomes the scene library's data for the graph (an
 * override until the graph recooks) and its shader is swapped in, so the
 * pipelines change under every material using it, like a hot reload. The
 * SPIR-V lands in the caches too, and the graph is recooked (with
 * cook_assets: a source project), so its cooked data carries the SPIR-V
 * and later sessions draw it from the start. A failed compile's Slang
 * errors are mapped onto the graph's nodes (kly_runtime_shader_error; the
 * editor's play process passes them on as badges). Nothing waits unless asked to
 * (kly_runtime_wait_shaders). Presentation only: the simulation never
 * sees which shader draws. */
#include "kly/assets.h"
#include "kly/fs.h"
#include "kly/graph.h"
#include "kly/log.h"
#include "kly/material.h"
#include "kly/render_assets.h"
#include "kly/shader_graph.h"

#include "runtime_internal.h"

typedef struct RtShaderJob {
    uint64_t guid;   /* graph asset */
    uint64_t key;    /* its module's cache key */
    KlyShaderCompileJob *job;
} RtShaderJob;

typedef struct RtShaderError {
    uint64_t graph;
    KlyGraphDiagList diags;
} RtShaderError;

struct RtShaders {
    KlyVec(RtShaderJob) jobs;
    KlyVec(RtShaderError) errors; /* failed compiles, in the order they finished */
    KlyVec(uint64_t) tried; /* cache keys compiled (or failed) this session: never twice */
    uint32_t compiled, failed;
};

static RtShaders *shaders(KlyRuntime *rt) {
    if (!rt->shaders) rt->shaders = KLY_NEW(RtShaders);
    return rt->shaders;
}

static bool tried(const RtShaders *s, uint64_t key) {
    kly_vec_foreach(uint64_t, k, &s->tried) if (*k == key) return true;
    return false;
}

/* Graph assets loaded without SPIR-V get a compile (asset order). */
static void start_compiles(KlyRuntime *rt, RtShaders *s) {
    KlySceneAssets *lib = rt->render ? rt_render_scene(rt->render) : NULL;
    if (!lib || !rt->assets || rt->desc.cooked) return; /* a cooked build compiled its graphs */
    KlyAssetType graph = (KlyAssetType)kly_shader_graph_register_importers();
    uint32_t n = kly_assets_count(rt->assets);
    for (uint32_t i = 0; i < n; i++) {
        KlyAssetInfo info;
        if (!kly_assets_at(rt->assets, i, &info) || info.type != graph) continue;
        const KlyMaterialShaderData *sh = kly_scene_assets_shader(lib, (uint64_t)info.ref);
        if (!sh || sh->spirv || !sh->source) continue;
        uint64_t key = kly_shader_graph_cache_key(sh->source);
        if (tried(s, key)) continue;
        if (!kly_shader_graph_slangc_available()) return; /* nothing to compile with: the fallback stays */
        kly_vec_push(&s->tried, key);
        kly_vec_push(&s->jobs, ((RtShaderJob){ (uint64_t)info.ref, key, kly_shader_graph_compile_start(sh->source, NULL) }));
    }
}

/* Finished compiles swap their graphs' shaders in; wait: every compile. */
static void collect(KlyRuntime *rt, RtShaders *s, bool wait) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < s->jobs.len; i++) {
        RtShaderJob *j = &s->jobs.data[i];
        if (!wait && !kly_shader_graph_compile_done(j->job)) {
            s->jobs.data[n++] = *j;
            continue;
        }
        KlyStrBuf log = { 0 };
        uint32_t *spirv = NULL;
        size_t size = 0;
        KlySceneAssets *lib = rt_render_scene(rt->render);
        const KlyMaterialShaderData *sh = lib ? kly_scene_assets_shader(lib, j->guid) : NULL;
        if (kly_shader_graph_compile_finish(j->job, &spirv, &size, &log)) {
            s->compiled++;
            /* still the module that compiled (no recook meanwhile): its code now */
            if (sh && !sh->spirv && sh->source && kly_shader_graph_cache_key(sh->source) == j->key) {
                KlyMaterialShaderData d;
                kly_material_shader_copy(&d, sh);
                d.spirv = spirv;
                d.spirv_size = size;
                spirv = NULL;
                kly_scene_assets_set_shader(lib, j->guid, &d);
                kly_material_shader_free(&d);
                kly_scene_assets_apply_shader(lib, rt_render_renderer(rt->render), j->guid);
            }
            kly_free(spirv);
            /* written back: the graph recooks from the cache with its SPIR-V */
            if (rt->desc.cook_assets) kly_assets_reimport(rt->assets, (KlyAssetRef)j->guid);
        } else {
            s->failed++;
            kly_log_warn("runtime: shader graph %016llx failed to compile; its materials keep their fallback:\n%s",
                         (unsigned long long)j->guid, kly_sb_cstr(&log));
            /* the errors on the graph's nodes, from its source */
            RtShaderError e = { .graph = j->guid };
            KlyAssetInfo info;
            if (rt->project_path && kly_assets_info(rt->assets, (KlyAssetRef)j->guid, &info)) {
                KlyStrBuf path = { 0 };
                kly_sb_appendf(&path, "%s/assets/%s", rt->project_path, info.path);
                size_t len = 0;
                char *text = kly_fs_read(kly_sb_cstr(&path), &len);
                if (text) kly_shader_graph_diagnose((KlyStr){ text, len }, kly_sb_cstr(&log), &e.diags);
                kly_free(text);
                kly_sb_free(&path);
            }
            kly_vec_push(&s->errors, e);
        }
        kly_sb_free(&log);
    }
    s->jobs.len = n;
}

void rt_shaders_poll(KlyRuntime *rt) {
    if (!rt->render || !rt->assets) return;
    RtShaders *s = shaders(rt);
    collect(rt, s, false);
    start_compiles(rt, s);
}

uint32_t kly_runtime_wait_shaders(KlyRuntime *rt) {
    if (!rt || !rt->render || !rt->assets) return 0;
    RtShaders *s = shaders(rt);
    uint32_t before = s->compiled;
    start_compiles(rt, s);
    collect(rt, s, true);
    return s->compiled - before;
}

uint32_t rt_shaders_compiling(const KlyRuntime *rt) { return rt->shaders ? rt->shaders->jobs.len : 0; }

uint32_t kly_runtime_shader_error_count(const KlyRuntime *rt) { return rt->shaders ? rt->shaders->errors.len : 0; }

const KlyGraphDiagList *kly_runtime_shader_error(const KlyRuntime *rt, uint32_t index, uint64_t *graph) {
    if (!rt->shaders || index >= rt->shaders->errors.len) return NULL;
    if (graph) *graph = rt->shaders->errors.data[index].graph;
    return &rt->shaders->errors.data[index].diags;
}

void rt_shaders_destroy(KlyRuntime *rt) {
    if (!rt->shaders) return;
    kly_vec_foreach(RtShaderJob, j, &rt->shaders->jobs) kly_shader_graph_compile_finish(j->job, NULL, NULL, NULL);
    kly_vec_free(&rt->shaders->jobs);
    kly_vec_free(&rt->shaders->tried);
    kly_vec_foreach(RtShaderError, e, &rt->shaders->errors) kly_vec_free(&e->diags);
    kly_vec_free(&rt->shaders->errors);
    kly_free(rt->shaders);
    rt->shaders = NULL;
}

/* ---- terrain layers' static vertex offsets ----
 * Physics, foliage, HLOD bakes and the drawn terrain see the static part
 * of the layer materials' vertex offsets (kly/terrain.h). They are read
 * from the cooked graphs and materials before any zone loads or physics
 * attaches, so heightfield bodies never depend on when a cook or a
 * compile finished. A hot reload (a layer's graph or .kmat recooked,
 * kly_runtime_poll_assets) reads them again at the frame boundary and
 * applies new ones at the start of the next tick, before anything of that
 * tick runs: every tick simulates with one set of offsets, bodies are
 * rebuilt in column order (kly_terrain_set_offsets), stored foliage keeps
 * its height above the surface, and the HLOD nodes of the zones over
 * resident tiles rebake. Which tick that is depends on when the cook
 * finished, like any hot reload: an edit, not part of a recorded
 * session. */
void rt_terrain_offsets_setup(KlyRuntime *rt, RtWorld *rw) {
    if (!rt->assets || !rw->terrain) return;
    KlyTerrainOffsets *o = kly_shader_graph_terrain_offsets_cooked(kly_terrain_settings(rw->terrain), rt->assets);
    kly_terrain_set_offsets(rw->terrain, o);
    kly_terrain_offsets_release(o);
}

void rt_terrain_offsets_reload(KlyRuntime *rt) {
    if (!rt->assets) return;
    kly_vec_foreach(RtWorld *, rwp, &rt->worlds) {
        RtWorld *rw = *rwp;
        if (!rw->terrain) continue;
        KlyTerrainOffsets *o = kly_shader_graph_terrain_offsets_cooked(kly_terrain_settings(rw->terrain), rt->assets);
        uint64_t have = rw->offsets_pending ? kly_terrain_offsets_key(rw->offsets_next)
                                            : kly_terrain_offsets_key(kly_terrain_offsets(rw->terrain));
        if (kly_terrain_offsets_key(o) == have) {
            kly_terrain_offsets_release(o);
            continue;
        }
        kly_terrain_offsets_release(rw->offsets_next);
        rw->offsets_next = o;
        rw->offsets_pending = true;
    }
}

/* The zones over the terrain's resident tiles: their level-0 HLODs (and
 * parents) hold its surface. */
static void terrain_hlods_stale(KlyRuntime *rt, RtWorld *rw) {
    if (!rt->stream) return;
    uint32_t nt = kly_terrain_tile_count(rw->terrain);
    KlyTerrainColumn *cols = KLY_NEW_ARRAY(KlyTerrainColumn, nt ? nt : 1);
    kly_terrain_columns(rw->terrain, cols, nt);
    for (uint32_t i = 0, n = kly_world_zone_count(rw->world); i < n; ++i) {
        KlyZoneKey k = kly_world_zone_at(rw->world, i);
        uint32_t nc;
        const KlyIVec3 *cells = kly_world_zone_cells(rw->world, k, &nc);
        bool over = false;
        for (uint32_t j = 0; j < nc && !over; ++j)
            for (uint32_t c = 0; c < nt && !over; ++c) over = cells[j].x == cols[c].x && cells[j].z == cols[c].z;
        if (over) kly_stream_zone_changed(rt->stream, rw->world, k);
    }
    kly_free(cols);
}

void rt_terrain_offsets_apply(KlyRuntime *rt) {
    kly_vec_foreach(RtWorld *, rwp, &rt->worlds) {
        RtWorld *rw = *rwp;
        if (!rw->offsets_pending) continue;
        rw->offsets_pending = false;
        if (rw->terrain) {
            kly_terrain_set_offsets(rw->terrain, rw->offsets_next);
            terrain_hlods_stale(rt, rw);
            kly_log_info("runtime: terrain layer materials' static offsets reloaded (tick %llu)", (unsigned long long)rt->tick);
        }
        kly_terrain_offsets_release(rw->offsets_next);
        rw->offsets_next = NULL;
    }
}
