/* Shader graphs compiled in the background. The runtime turns cook
 * compiles off (kly_shader_graph_set_cook_compiles), so a graph whose
 * module is in neither the project's cache (.klyto/shaders) nor its
 * shipped cache (shaders/compiled) cooks at once without SPIR-V and its
 * materials draw with the fallback factors. Here, once per frame
 * boundary, such graphs get a compile on a thread of their own; a
 * finished compile becomes the scene library's data for the graph (an
 * override until the graph recooks) and its shader is swapped in, so the
 * pipelines change under every material using it, like a hot reload. The
 * SPIR-V lands in the caches too, so the next cook of the graph carries
 * it. Nothing waits unless asked to
 * (kly_runtime_wait_shaders). Presentation only: the simulation never
 * sees which shader draws. */
#include "kly/assets.h"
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

struct RtShaders {
    KlyVec(RtShaderJob) jobs;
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
    if (!lib || !rt->assets) return;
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
        } else {
            s->failed++;
            kly_log_warn("runtime: shader graph %016llx failed to compile; its materials keep their fallback:\n%s",
                         (unsigned long long)j->guid, kly_sb_cstr(&log));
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

void rt_shaders_destroy(KlyRuntime *rt) {
    if (!rt->shaders) return;
    kly_vec_foreach(RtShaderJob, j, &rt->shaders->jobs) kly_shader_graph_compile_finish(j->job, NULL, NULL, NULL);
    kly_vec_free(&rt->shaders->jobs);
    kly_vec_free(&rt->shaders->tried);
    kly_free(rt->shaders);
    rt->shaders = NULL;
}
