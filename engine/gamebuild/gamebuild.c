/* Klytotech — building a game (kly/gamebuild.h): cook, compile, lay out.
 *
 * The pipeline, in order: cook every asset with shader-graph compiles on
 * (so graphs carry their SPIR-V), check nothing failed; open the project in
 * a headless runtime (it must load; custom shift composites compile and the
 * character base cooks there); lay out the game folder (cooked data, raw
 * text assets, project files, shift SPIR-V, the asset index); compile the
 * game modules for the target; copy the player and the licences; write the
 * manifest last; zip. Wall-clock reads time the build log only. */
#include "kly/gamebuild.h"

#include "gamebuild_internal.h"

#include "kly/anim_graph.h"
#include "kly/assets.h"
#include "kly/character.h"
#include "kly/fs.h"
#include "kly/job.h"
#include "kly/kdl.h"
#include "kly/material.h"
#include "kly/module.h"
#include "kly/prefab.h"
#include "kly/runtime.h"
#include "kly/shader_graph.h"
#include "kly/shift_fx.h"
#include "kly/thread.h"
#include "kly/world.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#if !defined(_WIN32)
#include <sys/stat.h>
#endif

/* ---- targets ---- */

static const struct {
    const char *name, *label, *triple, *exe, *lib, *os;
} g_targets[KLY_BUILD_TARGET_COUNT] = {
    [KLY_BUILD_LINUX_X64] = { "x86_64-linux", "Linux x86_64", "x86_64-linux-gnu.2.28", "", ".so", "linux" },
    [KLY_BUILD_WINDOWS_X64] = { "x86_64-windows", "Windows x86_64", "x86_64-windows-gnu", ".exe", ".dll", "windows" },
};

KlyBuildTarget kly_build_target_host(void) {
#if defined(_WIN32)
    return KLY_BUILD_WINDOWS_X64;
#else
    return KLY_BUILD_LINUX_X64;
#endif
}

static KlyBuildTarget valid(KlyBuildTarget t) { return (unsigned)t < KLY_BUILD_TARGET_COUNT ? t : KLY_BUILD_LINUX_X64; }
const char *kly_build_target_name(KlyBuildTarget t) { return g_targets[valid(t)].name; }
const char *kly_build_target_label(KlyBuildTarget t) { return g_targets[valid(t)].label; }
const char *kly_build_target_triple(KlyBuildTarget t) { return g_targets[valid(t)].triple; }
const char *kly_build_target_exe_ext(KlyBuildTarget t) { return g_targets[valid(t)].exe; }
const char *kly_build_target_lib_ext(KlyBuildTarget t) { return g_targets[valid(t)].lib; }

bool kly_build_target_parse(const char *s, KlyBuildTarget *out) {
    for (uint32_t i = 0; s && i < KLY_BUILD_TARGET_COUNT; i++) {
        if (strcmp(s, g_targets[i].name) == 0 || strcmp(s, g_targets[i].label) == 0 || strcmp(s, g_targets[i].os) == 0 ||
            strcmp(s, g_targets[i].triple) == 0 || /* also without the glibc version */
            (strncmp(s, g_targets[i].triple, strlen(s)) == 0 && g_targets[i].triple[strlen(s)] == '.')) {
            *out = (KlyBuildTarget)i;
            return true;
        }
    }
    return false;
}

const char *kly_build_config_name(KlyBuildConfig c) { return c == KLY_BUILD_DEBUG ? "debug" : "release"; }

void kly_game_build_name(const char *title, KlyStrBuf *out) {
    size_t start = out->len;
    bool dash = false;
    for (const char *c = title ? title : ""; *c; c++) {
        char ch = *c;
        bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '.' ||
                  ch == '-';
        if (ch == ' ' || ch == '\t') {
            dash = out->len > start;
            continue;
        }
        if (!ok) continue;
        if (dash) kly_sb_append_char(out, '-');
        dash = false;
        kly_sb_append_char(out, ch);
    }
    /* no leading dots (hidden files), no trailing dots (Windows drops them) */
    while (out->len > start && out->data[start] == '.') {
        memmove(out->data + start, out->data + start + 1, out->len - start);
        out->len--;
    }
    while (out->len > start && out->data[out->len - 1] == '.') out->data[--out->len] = 0;
    if (out->len == start) kly_sb_append_c(out, "Game");
}

/* ---- lookups ---- */

static bool exe_dir(KlyStrBuf *out) {
    char exe[1024];
    if (!kly_module_self_exe(exe, sizeof exe)) return false;
    kly_sb_append(out, kly_path_dirname(kly_str(exe)));
    return true;
}

static bool exists_into(KlyStrBuf *out, const KlyStrBuf *cand, bool dir) {
    if (dir ? !kly_fs_is_dir(kly_sb_cstr(cand)) : !kly_fs_exists(kly_sb_cstr(cand))) return false;
    kly_sb_append(out, kly_sb_str(cand));
    return true;
}

bool kly_game_build_find_player(KlyBuildTarget t, KlyStrBuf *out) {
    KlyStrBuf c = { 0 }, dir = { 0 };
    bool found = false;
    const char *env = getenv("KLY_PLAYERS_DIR");
    if (env && *env) {
        kly_sb_appendf(&c, "%s/%s/klyto-player%s", env, kly_build_target_name(t), kly_build_target_exe_ext(t));
        found = exists_into(out, &c, false);
    }
    if (!found && exe_dir(&dir)) {
        kly_sb_clear(&c);
        kly_sb_appendf(&c, "%s/../players/%s/klyto-player%s", kly_sb_cstr(&dir), kly_build_target_name(t),
                       kly_build_target_exe_ext(t));
        found = exists_into(out, &c, false);
        if (!found && t == kly_build_target_host()) {
            kly_sb_clear(&c);
            kly_sb_appendf(&c, "%s/klyto-player%s", kly_sb_cstr(&dir), kly_build_target_exe_ext(t));
            found = exists_into(out, &c, false);
        }
    }
    kly_sb_free(&c);
    kly_sb_free(&dir);
    return found;
}

bool kly_game_build_find_licenses(KlyStrBuf *out) {
    KlyStrBuf c = { 0 }, dir = { 0 };
    bool found = false;
    const char *env = getenv("KLY_LICENSES_DIR");
    if (env && *env) {
        kly_sb_append_c(&c, env);
        found = exists_into(out, &c, true);
    }
    if (!found && exe_dir(&dir)) {
        kly_sb_clear(&c);
        kly_sb_appendf(&c, "%s/../share/klytotech/licenses", kly_sb_cstr(&dir));
        found = exists_into(out, &c, true);
    }
    kly_sb_free(&c);
    kly_sb_free(&dir);
    return found;
}

/* ---- the build log ---- */

typedef struct Gb {
    const KlyGameBuildDesc *d;
    KlyGameBuildResult *r;
    KlyMutex lock;              /* engine log lines arrive from cook threads */
    KlyStrBuf game, data;       /* the game folder and its data folder */
    char name[256];             /* the game's file name */
    char title[256], version[64];
    KlyPathList modules;        /* names, in load order */
    KlyPathList module_files;   /* their file names in modules/ */
    bool capture;               /* engine log lines go into the build log */
} Gb;

static void gb_line(Gb *g, KlyLogLevel level, const char *text) {
    kly_mutex_lock(&g->lock);
    kly_sb_append_c(&g->r->log, text);
    kly_sb_append_char(&g->r->log, '\n');
    if (g->d->log) g->d->log(g->d->user, level, text);
    kly_mutex_unlock(&g->lock);
}

static void gb_log(Gb *g, KlyLogLevel level, const char *fmt, ...) KLY_PRINTF(3, 4);
static void gb_log(Gb *g, KlyLogLevel level, const char *fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (level == KLY_LOG_ERROR) g->r->errors++;
    if (level == KLY_LOG_WARN) g->r->warnings++;
    /* "error: ..." / "warning: ...": the Problems panel's diagnostic lines */
    char line[2100];
    snprintf(line, sizeof line, "%s%s", level == KLY_LOG_ERROR ? "error: " : level == KLY_LOG_WARN ? "warning: " : "", buf);
    gb_line(g, level, line);
}

/* Engine log lines during the build (warnings and errors only): kept in
 * the log, marked so they read as the engine's, not as the build's
 * problems (they fail nothing by themselves). */
static void engine_sink(KlyLogLevel level, const char *file, int line, const char *msg, void *user) {
    KLY_UNUSED(file);
    KLY_UNUSED(line);
    Gb *g = user;
    if (!g->capture || level < KLY_LOG_WARN) return;
    char buf[2100];
    snprintf(buf, sizeof buf, "  [engine] %s %s", level == KLY_LOG_ERROR ? "(error)" : "(warning)", msg);
    gb_line(g, level, buf);
}

static void gb_progress(Gb *g, float f, const char *stage) {
    if (g->d->progress) g->d->progress(g->d->user, f, stage);
    gb_log(g, KLY_LOG_INFO, "== %s", stage);
}

/* ---- files ---- */

static bool make_executable(const char *path) {
#if defined(_WIN32)
    KLY_UNUSED(path);
    return true;
#else
    return chmod(path, 0755) == 0;
#endif
}

static bool parent_dirs(const char *path) {
    KlyStr d = kly_path_dirname(kly_str(path));
    char *ds = kly_strndup(d.ptr, d.len);
    bool ok = !ds[0] || kly_fs_mkdirs(ds);
    kly_free(ds);
    return ok;
}

bool gb_copy_file(const char *from, const char *to, bool exec) {
    size_t n = 0;
    char *bytes = kly_fs_read(from, &n);
    if (!bytes) return false;
    bool ok = parent_dirs(to) && kly_fs_write(to, bytes, n);
    kly_free(bytes);
    if (ok && exec) ok = make_executable(to);
    return ok;
}

static bool copy_checked(Gb *g, const char *from, const char *to, bool exec) {
    if (gb_copy_file(from, to, exec)) return true;
    gb_log(g, KLY_LOG_ERROR, "can't copy %s to %s", from, to);
    return false;
}

/* Copies a directory tree (every file). */
static bool copy_tree(Gb *g, const char *from, const char *to) {
    KlyPathList names = { 0 };
    bool ok = kly_fs_list(from, &names);
    kly_vec_foreach(char *, n, &names) {
        KlyStrBuf a = { 0 }, b = { 0 };
        kly_path_join(&a, from, *n);
        kly_path_join(&b, to, *n);
        if (kly_fs_is_dir(kly_sb_cstr(&a))) ok &= copy_tree(g, kly_sb_cstr(&a), kly_sb_cstr(&b));
        else ok &= copy_checked(g, kly_sb_cstr(&a), kly_sb_cstr(&b), false);
        kly_sb_free(&a);
        kly_sb_free(&b);
    }
    kly_fs_list_free(&names);
    return ok;
}

static bool ext_in(const char *name, const char *const *exts, uint32_t n) {
    KlyStr e = kly_path_extension(kly_str(name));
    for (uint32_t i = 0; i < n; i++) {
        size_t k = strlen(exts[i]);
        if (e.len != k) continue;
        bool same = true;
        for (size_t j = 0; j < k && same; j++) {
            char c = e.ptr[j];
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
            same = c == exts[i][j];
        }
        if (same) return true;
    }
    return false;
}

/* Source and tool files: never in a build. */
static const char *const g_source_exts[] = { "c", "h", "cc", "cpp", "hpp", "inl", "kgraph", "slang", "blend", "blend1",
                                             "py", "zig", "md", "kmeta", "tmp", "bak" };

bool gb_is_source(const char *name) { return ext_in(name, g_source_exts, KLY_ARRAY_COUNT(g_source_exts)); }

/* The project's own files the runtime reads (project.kproj, input.kdl,
 * links.klinks, worlds/, tilesets/, ui/ ...): everything but sources,
 * hidden and per-user files, and the folders the build handles itself. */
static bool skip_project_entry(const char *rel, const char *name, bool dir) {
    if (name[0] == '.') return true; /* .klyto, .git, editor temp files */
    if (!strchr(rel, '/')) {
        static const char *const top_dirs[] = { "assets", "scripts", "src", "shaders", "build", "builds" };
        static const char *const top_files[] = { "settings.user", "CREDITS.md", "LICENSE", "LICENSE.md", "LICENSE.txt" };
        if (dir)
            for (uint32_t i = 0; i < KLY_ARRAY_COUNT(top_dirs); i++)
                if (strcmp(name, top_dirs[i]) == 0) return true;
        if (!dir)
            for (uint32_t i = 0; i < KLY_ARRAY_COUNT(top_files); i++)
                if (strcmp(name, top_files[i]) == 0) return true;
    }
    return !dir && gb_is_source(name);
}

static bool copy_project_files(Gb *g, const char *from, const char *rel, const char *to, uint32_t *count) {
    KlyPathList names = { 0 };
    bool ok = kly_fs_list(from, &names);
    kly_vec_foreach(char *, n, &names) {
        KlyStrBuf a = { 0 }, b = { 0 }, r = { 0 };
        kly_path_join(&a, from, *n);
        kly_path_join(&b, to, *n);
        if (rel[0]) kly_sb_appendf(&r, "%s/%s", rel, *n);
        else kly_sb_append_c(&r, *n);
        bool dir = kly_fs_is_dir(kly_sb_cstr(&a));
        /* never the output folder itself, when it is inside the project */
        bool is_output = dir && strcmp(kly_sb_cstr(&a), g->d->output_dir) == 0;
        if (!is_output && !skip_project_entry(kly_sb_cstr(&r), *n, dir)) {
            if (dir) ok &= copy_project_files(g, kly_sb_cstr(&a), kly_sb_cstr(&r), kly_sb_cstr(&b), count);
            else if ((ok &= copy_checked(g, kly_sb_cstr(&a), kly_sb_cstr(&b), false))) (*count)++;
        }
        kly_sb_free(&a);
        kly_sb_free(&b);
        kly_sb_free(&r);
    }
    kly_fs_list_free(&names);
    return ok;
}

/* ---- step 1: cook every asset, graphs with their SPIR-V ---- */

/* A shader graph's cooked data without SPIR-V (a cooked build never compiles). */
static bool graph_lacks_spirv(const KlyAssetDb *db, KlyAssetRef ref) {
    KlyMappedFile f;
    if (!kly_assets_map(db, ref, &f)) return false;
    const void *payload = NULL;
    size_t size = 0;
    bool lacks = false;
    if (kly_cooked_data_view(f.data, f.size, KLY_COOKED_SHADER_KIND, &payload, &size) &&
        !kly_anim_graph_is_cooked(payload, size) && !(size >= 6 && memcmp(payload, "graph ", 6) == 0)) {
        KlyMaterialShaderData d;
        if (kly_material_shader_read(payload, size, &d)) {
            lacks = !d.spirv || !d.spirv_size;
            kly_material_shader_free(&d);
        }
    }
    kly_cooked_unmap(&f);
    return lacks;
}

static KlyGameBuildSourcesFn g_sources_fn;
static void *g_sources_user;

void kly_game_build_set_sources_step(KlyGameBuildSourcesFn fn, void *user) {
    g_sources_fn = fn;
    g_sources_user = user;
}

/* The project's own character parts and wear, compiled from what changed
 * (the step registered; the outputs land in .klyto/cooked/character,
 * which write_data copies). */
static bool compile_sources(Gb *g, KlyAssetDb *db) {
    if (!g_sources_fn) return true;
    uint32_t compiled = 0;
    KlyStrBuf err = { 0 };
    bool ok = g_sources_fn(g_sources_user, g->d->project, db, &compiled, &err);
    if (compiled) gb_log(g, KLY_LOG_INFO, "%u character part and wear source(s) compiled", compiled);
    for (const char *s = kly_sb_cstr(&err); *s;) {
        const char *e = strchr(s, '\n');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        if (n) gb_log(g, KLY_LOG_ERROR, "%.*s", (int)n, s);
        s += n + (e ? 1 : 0);
    }
    if (!ok && !err.len) gb_log(g, KLY_LOG_ERROR, "the project's character parts and wear didn't compile");
    kly_sb_free(&err);
    return ok;
}

static bool cook(Gb *g) {
    const char *project = g->d->project;
    kly_char_register_importer();
    kly_prefab_register_importer(); /* .kprefab: cooked and shipped like any asset */
    int graph_type = kly_shader_graph_register_importers();
    KlyStrBuf dir = { 0 };
    kly_path_join(&dir, project, ".klyto/shaders");
    kly_shader_graph_set_cache_dir(kly_sb_cstr(&dir));
    kly_sb_clear(&dir);
    kly_path_join(&dir, project, "shaders/compiled");
    kly_shader_graph_set_shipped_dir(kly_sb_cstr(&dir));
    kly_sb_free(&dir);
    kly_shader_graph_set_cook_compiles(true); /* ahead of time: graphs cook with their SPIR-V */
    kly_module_export_blends(project, NULL, NULL);
    KlyJobSystem *jobs = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = g->d->workers, .name = "kly-build" });
    KlyAssetDb *db = kly_assets_open(&(KlyAssetDbDesc){ .project_dir = project, .jobs = jobs });
    bool ok = db != NULL;
    if (db) {
        uint32_t n = kly_assets_cook(db);
        kly_assets_wait(db);
        gb_log(g, KLY_LOG_INFO, "%u asset(s), %u cooked now", kly_assets_count(db), n);
        bool slangc = kly_shader_graph_slangc_available();
        for (uint32_t i = 0; i < kly_assets_count(db); i++) {
            KlyAssetInfo info;
            if (!kly_assets_at(db, i, &info)) continue;
            if (info.cook_state == KLY_COOK_FAILED) {
                gb_log(g, KLY_LOG_ERROR, "assets/%s: %s", info.path, info.error ? info.error : "the cook failed");
                ok = false;
            } else if ((int)info.type == graph_type && graph_lacks_spirv(db, info.ref)) {
                gb_log(g, KLY_LOG_ERROR, "assets/%s: the shader graph has no compiled SPIR-V%s", info.path,
                       slangc ? "" : " (slangc not found: set KLY_SLANGC, or install the editor with its toolchain)");
                ok = false;
            }
        }
        if (!compile_sources(g, db)) ok = false;
        kly_assets_close(db);
    } else {
        gb_log(g, KLY_LOG_ERROR, "can't open the asset database of %s", project);
    }
    kly_jobs_destroy(jobs);
    kly_shader_graph_set_cook_compiles(false);
    return ok;
}

/* ---- step 2: the project in a runtime; the data folder ---- */

static bool prepare_game_dir(Gb *g) {
    const char *dir = kly_sb_cstr(&g->game);
    if (kly_fs_exists(dir)) {
        KlyStrBuf m = { 0 };
        kly_sb_appendf(&m, "%s/%s/%s", dir, KLY_GAME_BUILD_DATA_DIR, KLY_GAME_BUILD_MANIFEST);
        bool ours = kly_fs_exists(kly_sb_cstr(&m));
        kly_sb_free(&m);
        KlyPathList names = { 0 };
        bool empty = kly_fs_is_dir(dir) && kly_fs_list(dir, &names) && names.len == 0;
        kly_fs_list_free(&names);
        if (!ours && !empty) {
            gb_log(g, KLY_LOG_ERROR, "%s exists and is not a game build: move it away or choose another output folder", dir);
            return false;
        }
        if (ours && !kly_fs_remove_tree(dir)) {
            gb_log(g, KLY_LOG_ERROR, "can't remove the previous build in %s (is the game running?)", dir);
            return false;
        }
    }
    if (!kly_fs_mkdirs(kly_sb_cstr(&g->data))) {
        gb_log(g, KLY_LOG_ERROR, "can't create %s", kly_sb_cstr(&g->data));
        return false;
    }
    return true;
}

/* The manifest: written first as incomplete (marking the folder as a game
 * build), and again when everything is in. */
static bool write_manifest(Gb *g, bool complete) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    KlyKdlNode *h = kly_kdl_add(&d, &d.root, "klyto-build");
    kly_kdl_prop(&d, h, "version", kly_kdl_int(KLY_GAME_BUILD_VERSION));
    kly_kdl_prop(&d, h, "complete", kly_kdl_bool(complete));
    KlyKdlNode *n = kly_kdl_add(&d, &d.root, "game");
    kly_kdl_arg(&d, n, kly_kdl_str(&d, g->title));
    kly_kdl_prop(&d, n, "version", kly_kdl_str(&d, g->version));
    kly_kdl_prop(&d, n, "name", kly_kdl_str(&d, g->name));
    n = kly_kdl_add(&d, &d.root, "target");
    kly_kdl_arg(&d, n, kly_kdl_str(&d, kly_build_target_name(g->d->target)));
    kly_kdl_prop(&d, n, "config", kly_kdl_str(&d, kly_build_config_name(g->d->config)));
    for (uint32_t i = 0; complete && i < g->module_files.len; i++) {
        n = kly_kdl_add(&d, &d.root, "module");
        kly_kdl_arg(&d, n, kly_kdl_str(&d, g->modules.data[i]));
        kly_kdl_prop(&d, n, "file", kly_kdl_str(&d, g->module_files.data[i]));
    }
    KlyStrBuf p = { 0 };
    kly_path_join(&p, kly_sb_cstr(&g->data), KLY_GAME_BUILD_MANIFEST);
    bool ok = kly_kdl_write_file(&d, kly_sb_cstr(&p));
    if (!ok) gb_log(g, KLY_LOG_ERROR, "can't write %s", kly_sb_cstr(&p));
    kly_sb_free(&p);
    kly_kdl_free(&d);
    return ok;
}

/* Files a model names by relative URI (external buffers, images): cooked
 * into the model, so not shipped as raw assets. Paths relative to assets/. */
static void model_references(const KlyAssetDb *db, const char *assets_dir, KlyMap *refs) {
    for (uint32_t i = 0; i < kly_assets_count(db); i++) {
        KlyAssetInfo info;
        if (!kly_assets_at(db, i, &info) || info.type != KLY_ASSET_MODEL) continue;
        KlyStrBuf abs = { 0 };
        kly_path_join(&abs, assets_dir, info.path);
        KlyPathList list = { 0 };
        kly_assets_model_references(kly_sb_cstr(&abs), &list);
        KlyStr dir = kly_path_dirname(kly_str(info.path));
        kly_vec_foreach(char *, r, &list) {
            /* folder-relative, "." and ".." resolved against the model's folder */
            char path[1024];
            snprintf(path, sizeof path, "%.*s%s%s", KLY_STR_ARG(dir), dir.len ? "/" : "", *r);
            char out[1024];
            size_t o = 0;
            for (const char *s = path; *s;) {
                const char *e = strchr(s, '/');
                size_t len = e ? (size_t)(e - s) : strlen(s);
                if (len == 1 && s[0] == '.') {
                } else if (len == 2 && s[0] == '.' && s[1] == '.') {
                    while (o && out[o - 1] != '/') o--;
                    if (o) o--;
                } else if (len) {
                    if (o) out[o++] = '/';
                    memcpy(out + o, s, len);
                    o += len;
                }
                s = e ? e + 1 : s + len;
            }
            out[o] = 0;
            kly_map_set(refs, kly_hash_cstr(out), 1);
        }
        kly_fs_list_free(&list);
        kly_sb_free(&abs);
    }
}

typedef struct IndexFilter {
    KlyMap *model_refs;
} IndexFilter;

/* Which assets a build ships (and indexes): every cooked one, and the raw
 * ones that aren't sources or a model's external files. */
static bool ship_asset(void *user, const KlyAssetInfo *info) {
    IndexFilter *f = user;
    if (info->type != KLY_ASSET_UNKNOWN) return true;
    if (gb_is_source(info->path)) return false;
    return !kly_map_get(f->model_refs, kly_hash_cstr(info->path), NULL);
}

static bool write_data(Gb *g, KlyRuntime *rt) {
    const char *project = g->d->project;
    KlyAssetDb *db = kly_runtime_assets(rt);
    if (!db) {
        gb_log(g, KLY_LOG_ERROR, "the project's assets didn't open");
        return false;
    }
    KlyStrBuf assets_dir = { 0 }, a = { 0 }, b = { 0 };
    kly_path_join(&assets_dir, project, "assets");
    KlyMap refs = { 0 };
    model_references(db, kly_sb_cstr(&assets_dir), &refs);
    IndexFilter filter = { &refs };
    bool ok = true;
    uint32_t cooked = 0, raw = 0;
    for (uint32_t i = 0; i < kly_assets_count(db); i++) {
        KlyAssetInfo info;
        if (!kly_assets_at(db, i, &info) || !ship_asset(&filter, &info)) continue;
        kly_sb_clear(&a);
        kly_sb_clear(&b);
        if (info.type != KLY_ASSET_UNKNOWN) {
            if (!kly_assets_cooked_path(db, info.ref, &a)) {
                gb_log(g, KLY_LOG_ERROR, "assets/%s is not cooked", info.path);
                ok = false;
                continue;
            }
            kly_sb_appendf(&b, "%s/%s/%.*s", kly_sb_cstr(&g->data), KLY_GAME_BUILD_COOKED_DIR,
                           KLY_STR_ARG(kly_path_filename(kly_sb_str(&a))));
            ok &= copy_checked(g, kly_sb_cstr(&a), kly_sb_cstr(&b), false);
            cooked++;
        } else {
            /* the file as it is, with its sidecar (GUIDs of clips and splines) */
            kly_path_join(&a, kly_sb_cstr(&assets_dir), info.path);
            kly_sb_appendf(&b, "%s/assets/%s", kly_sb_cstr(&g->data), info.path);
            ok &= copy_checked(g, kly_sb_cstr(&a), kly_sb_cstr(&b), false);
            kly_sb_append_c(&a, ".kmeta");
            kly_sb_append_c(&b, ".kmeta");
            if (kly_fs_exists(kly_sb_cstr(&a))) ok &= copy_checked(g, kly_sb_cstr(&a), kly_sb_cstr(&b), false);
            raw++;
        }
    }
    gb_log(g, KLY_LOG_INFO, "%u cooked file(s), %u asset file(s) as they are", cooked, raw);
    kly_sb_clear(&b);
    kly_path_join(&b, kly_sb_cstr(&g->data), KLY_GAME_BUILD_ASSET_INDEX);
    KlyStrBuf err = { 0 };
    if (!kly_assets_write_index(db, kly_sb_cstr(&b), ship_asset, &filter, &err)) {
        gb_log(g, KLY_LOG_ERROR, "the asset index: %s", kly_sb_cstr(&err));
        ok = false;
    }
    kly_sb_free(&err);

    /* the character base (cooked by the runtime when characters are used) */
    kly_sb_clear(&a);
    kly_path_join(&a, project, ".klyto/cooked/character");
    if (kly_fs_is_dir(kly_sb_cstr(&a))) {
        kly_sb_clear(&b);
        kly_sb_appendf(&b, "%s/%s/character", kly_sb_cstr(&g->data), KLY_GAME_BUILD_COOKED_DIR);
        ok &= copy_tree(g, kly_sb_cstr(&a), kly_sb_cstr(&b));
        /* not the record of the project's own items' compiles: it names
         * the developer's source paths (the game reads none of it) */
        kly_sb_appendf(&b, "/" KLY_CHAR_PROJECT_ITEMS_DIR "/" KLY_CHAR_PROJECT_STATE_FILE);
        kly_fs_remove(kly_sb_cstr(&b));
    }

    /* custom shift composites, compiled */
    for (uint32_t i = 0; i < kly_assets_count(db); i++) {
        KlyAssetInfo info;
        if (!kly_assets_at(db, i, &info) || !kly_str_eq_c(kly_path_extension(kly_str(info.path)), "kfx")) continue;
        kly_sb_clear(&a);
        kly_path_join(&a, kly_sb_cstr(&assets_dir), info.path);
        KlyShiftFx fx;
        KlyStrBuf fx_err = { 0 }, spv = { 0 }, rel = { 0 };
        if (kly_shift_fx_load(kly_sb_cstr(&a), &fx, &fx_err) && fx.builtin == KLY_FX_CUSTOM) {
            if (kly_runtime_shift_shader_spirv(rt, fx.composite, kly_sb_cstr(&a), &spv)) {
                kly_runtime_shift_shader_file(fx.composite, &rel);
                kly_sb_clear(&b);
                kly_path_join(&b, kly_sb_cstr(&g->data), kly_sb_cstr(&rel));
                ok &= copy_checked(g, kly_sb_cstr(&spv), kly_sb_cstr(&b), false);
            } else {
                gb_log(g, KLY_LOG_ERROR, "assets/%s: the shift composite \"%s\" didn't compile (slangc from $KLY_SLANGC or PATH)",
                       info.path, fx.composite);
                ok = false;
            }
        }
        kly_sb_free(&fx_err);
        kly_sb_free(&spv);
        kly_sb_free(&rel);
    }

    /* the project's own files */
    uint32_t files = 0;
    ok &= copy_project_files(g, project, "", kly_sb_cstr(&g->data), &files);
    gb_log(g, KLY_LOG_INFO, "%u project file(s)", files);
    kly_map_free(&refs);
    kly_sb_free(&assets_dir);
    kly_sb_free(&a);
    kly_sb_free(&b);
    return ok;
}

/* ---- step 3: game modules for the target ---- */

static bool build_modules(Gb *g, const KlyProject *proj) {
    const char *project = g->d->project;
    bool scripts_listed = false;
    for (uint32_t i = 0; i < kly_project_module_count(proj); i++) {
        const char *m = kly_project_module(proj, i);
        scripts_listed |= strcmp(m, KLY_SCRIPTS_MODULE) == 0;
        kly_vec_push(&g->modules, kly_strdup(m));
    }
    if (!scripts_listed && kly_module_project_has_scripts(project)) kly_vec_push(&g->modules, kly_strdup(KLY_SCRIPTS_MODULE));
    if (!g->modules.len) {
        gb_log(g, KLY_LOG_INFO, "no game modules or scripts");
        return true;
    }
    KlyStrBuf stage = { 0 }, to = { 0 };
    kly_sb_appendf(&stage, "%s/.klyto/build/%s-%s", project, kly_build_target_name(g->d->target),
                   kly_build_config_name(g->d->config));
    kly_fs_remove_tree(kly_sb_cstr(&stage));
    bool ok = true;
    for (uint32_t i = 0; i < g->modules.len; i++) {
        const char *name = g->modules.data[i];
        KlyProjectModuleBuild pb;
        if (!kly_module_project_build_init(&pb, project, name, g->d->compiler, g->d->engine_include)) {
            gb_log(g, KLY_LOG_ERROR, "game module '%s' has no sources (src/%s/*.c or src/%s.c)", name, name, name);
            kly_module_project_build_free(&pb);
            ok = false;
            continue;
        }
        if (!pb.include[0]) gb_log(g, KLY_LOG_WARN, "no engine include directory for module builds (set KLY_INCLUDE_DIR)");
        pb.desc.out_dir = kly_sb_cstr(&stage);
        pb.desc.debug = g->d->config == KLY_BUILD_DEBUG;
        pb.desc.target = kly_build_target_triple(g->d->target);
        uint32_t number = 1;
        KlyBuildResult br;
        bool built = kly_module_build(&pb.desc, &number, &br);
        gb_log(g, KLY_LOG_INFO, "%s", kly_sb_cstr(&br.command));
        if (br.output.len) gb_line(g, built ? KLY_LOG_INFO : KLY_LOG_ERROR, kly_sb_cstr(&br.output));
        if (built) {
            char file[128];
            snprintf(file, sizeof file, "%s%s", name, kly_build_target_lib_ext(g->d->target));
            kly_sb_clear(&to);
            kly_sb_appendf(&to, "%s/%s/%s", kly_sb_cstr(&g->game), KLY_GAME_BUILD_MODULE_DIR, file);
            ok &= copy_checked(g, kly_sb_cstr(&br.output_path), kly_sb_cstr(&to), false);
            kly_vec_push(&g->module_files, kly_strdup(file));
            gb_log(g, KLY_LOG_INFO, "game module %s: %s (%.1f s)", name, file, (double)br.duration_ns / 1e9);
        } else {
            gb_log(g, KLY_LOG_ERROR, "game module '%s' did not compile", name);
            ok = false;
        }
        kly_module_build_result_free(&br);
        kly_module_project_build_free(&pb);
    }
    kly_sb_free(&stage);
    kly_sb_free(&to);
    return ok;
}

/* ---- step 4: player and licences ---- */

#define MINGW_NOTICE "mingw-w64.txt" /* build.zig's player_notices */

/* The acknowledgements the engine's libraries ask for in a game's
 * documentation (kly_engine_credit_lines), added to the game's copy of the
 * project's credits (licenses/project/<file>, made if the project has
 * none) unless it carries them already. The project's own file is never
 * changed. */
static bool add_engine_credits(Gb *g, const char *licenses, const char *file) {
    KlyStrBuf p = { 0 }, text = { 0 };
    kly_sb_appendf(&p, "%s/project/%s", licenses, file);
    size_t n = 0;
    char *cur = kly_fs_read(kly_sb_cstr(&p), &n);
    if (cur) kly_sb_append(&text, (KlyStr){ cur, n });
    kly_free(cur);
    uint32_t count = 0, added = 0;
    const char *const *lines = kly_engine_credit_lines(&count);
    for (uint32_t i = 0; i < count; i++) {
        if (text.len && strstr(kly_sb_cstr(&text), lines[i])) continue;
        if (!added) {
            if (text.len && text.data[text.len - 1] != '\n') kly_sb_append_char(&text, '\n');
            if (text.len) kly_sb_append_char(&text, '\n');
            kly_sb_append_c(&text, "## Engine\n\n");
        }
        kly_sb_appendf(&text, "%s\n", lines[i]);
        added++;
    }
    bool ok = true;
    if (added) {
        kly_sb_clear(&p);
        kly_sb_appendf(&p, "%s/project", licenses);
        kly_fs_mkdirs(kly_sb_cstr(&p));
        kly_sb_appendf(&p, "/%s", file);
        ok = kly_fs_write(kly_sb_cstr(&p), text.data, text.len);
        if (ok) gb_log(g, KLY_LOG_INFO, "credits: added the engine's acknowledgements to licenses/project/%s", file);
        else gb_log(g, KLY_LOG_ERROR, "cannot write %s", kly_sb_cstr(&p));
    }
    kly_sb_free(&p);
    kly_sb_free(&text);
    return ok;
}

/* The project's own character parts and wear (compiled by the editor into
 * .klyto/cooked/character/project): their licences as
 * licenses/project/character-items.txt, and a line each added to the
 * game's copy of the project's credits, under its own heading, unless the
 * credits carry it already. */
static bool add_item_credits(Gb *g, const char *licenses, const char *file) {
    KlyStrBuf own = { 0 }, p = { 0 }, text = { 0 };
    kly_sb_appendf(&own, "%s/.klyto/cooked/character/" KLY_CHAR_PROJECT_ITEMS_DIR, g->d->project);
    bool ok = true;
    kly_path_join(&p, kly_sb_cstr(&own), KLY_CHAR_PROJECT_LICENCES_FILE);
    if (kly_fs_exists(kly_sb_cstr(&p))) {
        KlyStrBuf to = { 0 };
        kly_sb_appendf(&to, "%s/project/character-items.txt", licenses);
        ok &= copy_checked(g, kly_sb_cstr(&p), kly_sb_cstr(&to), false);
        kly_sb_free(&to);
    }
    kly_sb_clear(&p);
    kly_path_join(&p, kly_sb_cstr(&own), KLY_CHAR_PROJECT_CREDITS_FILE);
    size_t n = 0;
    char *lines = kly_fs_read(kly_sb_cstr(&p), &n);
    kly_sb_clear(&p);
    kly_sb_appendf(&p, "%s/project/%s", licenses, file);
    size_t cn = 0;
    char *cur = lines ? kly_fs_read(kly_sb_cstr(&p), &cn) : NULL;
    if (cur) kly_sb_append(&text, (KlyStr){ cur, cn });
    kly_free(cur);
    uint32_t added = 0;
    for (const char *l = lines, *end = lines ? lines + n : NULL; l && l < end;) {
        const char *e = memchr(l, '\n', (size_t)(end - l));
        if (!e) e = end;
        char line[600];
        snprintf(line, sizeof line, "%.*s", (int)(e - l), l);
        l = e < end ? e + 1 : end;
        if (!line[0] || (text.len && strstr(kly_sb_cstr(&text), line))) continue;
        if (!added) {
            if (text.len && text.data[text.len - 1] != '\n') kly_sb_append_char(&text, '\n');
            if (text.len) kly_sb_append_char(&text, '\n');
            kly_sb_append_c(&text, "## Character parts and wear\n\n");
        }
        kly_sb_appendf(&text, "%s\n", line);
        added++;
    }
    kly_free(lines);
    if (added) {
        kly_sb_clear(&own);
        kly_sb_appendf(&own, "%s/project", licenses);
        kly_fs_mkdirs(kly_sb_cstr(&own));
        bool w = kly_fs_write(kly_sb_cstr(&p), text.data, text.len);
        if (w) gb_log(g, KLY_LOG_INFO, "credits: added %u character part and wear item(s) to licenses/project/%s", added, file);
        else gb_log(g, KLY_LOG_ERROR, "cannot write %s", kly_sb_cstr(&p));
        ok &= w;
    }
    kly_sb_free(&own);
    kly_sb_free(&p);
    kly_sb_free(&text);
    return ok;
}

static bool copy_licenses(Gb *g, const char *engine_licenses) {
    KlyStrBuf to = { 0 }, a = { 0 }, b = { 0 };
    kly_path_join(&to, kly_sb_cstr(&g->game), KLY_GAME_BUILD_LICENSE_DIR);
    bool ok = copy_tree(g, engine_licenses, kly_sb_cstr(&to));
    /* the mingw-w64 runtime is linked into Windows games only: other
     * targets ship neither its notice nor its index line */
    if (g->d->target != KLY_BUILD_WINDOWS_X64) {
        kly_sb_clear(&a);
        kly_sb_appendf(&a, "%s/third-party/" MINGW_NOTICE, kly_sb_cstr(&to));
        kly_fs_remove(kly_sb_cstr(&a));
        kly_sb_clear(&a);
        kly_sb_appendf(&a, "%s/third-party/README.txt", kly_sb_cstr(&to));
        size_t n = 0;
        char *text = kly_fs_read(kly_sb_cstr(&a), &n);
        if (text) {
            for (const char *line = text; line < text + n;) {
                const char *end = memchr(line, '\n', (size_t)(text + n - line));
                size_t len = end ? (size_t)(end - line) + 1 : (size_t)(text + n - line);
                char buf[512];
                snprintf(buf, sizeof buf, "%.*s", (int)len, line);
                if (!strstr(buf, ", " MINGW_NOTICE)) kly_sb_append(&b, (KlyStr){ line, len });
                line += len;
            }
            ok &= kly_fs_write(kly_sb_cstr(&a), b.data ? b.data : "", b.len);
            kly_sb_clear(&b);
            kly_free(text);
        }
    }
    /* the project's credits and licence files */
    KlyPathList names = { 0 };
    kly_fs_list(g->d->project, &names);
    char credits[64] = { 0 }; /* the first CREDITS* file, by name */
    kly_vec_foreach(char *, n, &names) {
        if (strncmp(*n, "CREDITS", 7) != 0 && strncmp(*n, "LICENSE", 7) != 0 && strncmp(*n, "NOTICE", 6) != 0) continue;
        kly_sb_clear(&a);
        kly_sb_clear(&b);
        kly_path_join(&a, g->d->project, *n);
        if (kly_fs_is_dir(kly_sb_cstr(&a))) continue;
        kly_sb_appendf(&b, "%s/project/%s", kly_sb_cstr(&to), *n);
        ok &= copy_checked(g, kly_sb_cstr(&a), kly_sb_cstr(&b), false);
        if (!strncmp(*n, "CREDITS", 7) && strlen(*n) < sizeof credits && (!credits[0] || strcmp(*n, credits) < 0))
            snprintf(credits, sizeof credits, "%s", *n);
    }
    kly_fs_list_free(&names);
    ok &= add_item_credits(g, kly_sb_cstr(&to), credits[0] ? credits : "CREDITS.md");
    ok &= add_engine_credits(g, kly_sb_cstr(&to), credits[0] ? credits : "CREDITS.md");
    kly_sb_free(&to);
    kly_sb_free(&a);
    kly_sb_free(&b);
    return ok;
}

/* ---- the build ---- */

static bool run(Gb *g) {
    const KlyGameBuildDesc *d = g->d;
    KlyStrBuf player = { 0 }, licenses = { 0 };
    bool ok = false;
    KlyRuntime *rt = NULL;
    uint64_t t0 = kly_time_ns(); // determinism: build log timing only
    gb_log(g, KLY_LOG_INFO, "Building %s for %s (%s)", d->project, kly_build_target_label(d->target),
           kly_build_config_name(d->config));
    KlyStrBuf kproj = { 0 };
    kly_path_join(&kproj, d->project, "project.kproj");
    bool has_project = kly_fs_exists(kly_sb_cstr(&kproj));
    kly_sb_free(&kproj);
    if (!has_project) {
        gb_log(g, KLY_LOG_ERROR, "%s is not a project (no project.kproj)", d->project);
        goto done;
    }
    if (d->player) kly_sb_append_c(&player, d->player);
    if (!player.len && !kly_game_build_find_player(d->target, &player)) {
        gb_log(g, KLY_LOG_ERROR, "no player for %s: the editor's install has one per target in players/%s/ "
                                 "(in a development build: zig build players)",
               kly_build_target_label(d->target), kly_build_target_name(d->target));
        goto done;
    }
    if (!kly_fs_exists(kly_sb_cstr(&player))) {
        gb_log(g, KLY_LOG_ERROR, "the player %s doesn't exist", kly_sb_cstr(&player));
        goto done;
    }
    if (d->licenses_dir) kly_sb_append_c(&licenses, d->licenses_dir);
    if (!licenses.len && !kly_game_build_find_licenses(&licenses)) {
        gb_log(g, KLY_LOG_ERROR, "the engine's licence files aren't installed (share/klytotech/licenses; set KLY_LICENSES_DIR)");
        goto done;
    }
    gb_log(g, KLY_LOG_INFO, "player: %s", kly_sb_cstr(&player));

    gb_progress(g, 0.05f, "Cooking assets");
    if (!cook(g)) goto done;

    gb_progress(g, 0.35f, "Loading the project");
    rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = d->project, .workers = KLY_RUNTIME_NO_THREADS,
                                               .settings_path = "", .assets = true, .cook_assets = true });
    if (!rt) {
        gb_log(g, KLY_LOG_ERROR, "the project doesn't load or a shift composite didn't compile (see the log above)");
        goto done;
    }
    const KlyProject *proj = kly_runtime_project(rt);
    snprintf(g->title, sizeof g->title, "%s", kly_project_name(proj) ? kly_project_name(proj) : "");
    snprintf(g->version, sizeof g->version, "%s", kly_project_version(proj) ? kly_project_version(proj) : "");
    KlyStrBuf name = { 0 };
    kly_game_build_name(g->title, &name);
    snprintf(g->name, sizeof g->name, "%s", kly_sb_cstr(&name));
    kly_sb_free(&name);
    kly_sb_appendf(&g->game, "%s/%s%s%s-%s", d->output_dir, g->name, g->version[0] ? "-" : "", g->version,
                   kly_build_target_name(d->target));
    kly_path_join(&g->data, kly_sb_cstr(&g->game), KLY_GAME_BUILD_DATA_DIR);
    kly_sb_append(&g->r->game_dir, kly_sb_str(&g->game));
    if (!kly_fs_mkdirs(d->output_dir) || !prepare_game_dir(g) || !write_manifest(g, false)) goto done;

    gb_progress(g, 0.45f, "Writing the game data");
    if (!write_data(g, rt)) goto done;

    gb_progress(g, 0.6f, "Compiling game modules");
    if (!build_modules(g, proj)) goto done;
    kly_runtime_destroy(rt);
    rt = NULL;

    gb_progress(g, 0.85f, "Copying the player and licences");
    kly_sb_appendf(&g->r->executable, "%s/%s%s", kly_sb_cstr(&g->game), g->name, kly_build_target_exe_ext(d->target));
    if (!copy_checked(g, kly_sb_cstr(&player), kly_sb_cstr(&g->r->executable), true)) goto done;
    if (!copy_licenses(g, kly_sb_cstr(&licenses))) goto done;
    if (!write_manifest(g, true)) goto done;

    if (d->zip) {
        gb_progress(g, 0.9f, "Writing the zip");
        kly_sb_appendf(&g->r->zip_path, "%s.zip", kly_sb_cstr(&g->game));
        KlyStrBuf err = { 0 };
        char exe_name[300];
        snprintf(exe_name, sizeof exe_name, "%s%s", g->name, kly_build_target_exe_ext(d->target));
        if (!gb_zip_dir(kly_sb_cstr(&g->game), kly_sb_cstr(&g->r->zip_path), exe_name, &err)) {
            gb_log(g, KLY_LOG_ERROR, "the zip: %s", kly_sb_cstr(&err));
            kly_sb_free(&err);
            goto done;
        }
        kly_sb_free(&err);
    }
    ok = true;
done:
    if (rt) kly_runtime_destroy(rt);
    kly_sb_free(&player);
    kly_sb_free(&licenses);
    double secs = (double)(kly_time_ns() - t0) / 1e9; // determinism: build log timing only
    if (ok) gb_log(g, KLY_LOG_INFO, "Built %s in %.1f s", kly_sb_cstr(&g->r->executable), secs);
    else gb_log(g, KLY_LOG_INFO, "The build failed (%u error(s), %.1f s)", g->r->errors, secs);
    return ok;
}

bool kly_game_build(const KlyGameBuildDesc *desc, KlyGameBuildResult *out) {
    memset(out, 0, sizeof *out);
    if (!desc || !desc->project || !desc->output_dir || (unsigned)desc->target >= KLY_BUILD_TARGET_COUNT) {
        kly_sb_append_c(&out->log, "error: a build needs a project, an output folder and a target\n");
        out->errors = 1;
        return false;
    }
    Gb g = { .d = desc, .r = out, .capture = true };
    kly_mutex_init(&g.lock);
    int sink = kly_log_add_sink(engine_sink, &g);
    out->ok = run(&g);
    g.capture = false;
    kly_log_remove_sink(sink);
    if (out->errors && out->ok) out->ok = false;
    kly_mutex_destroy(&g.lock);
    kly_sb_free(&g.game);
    kly_sb_free(&g.data);
    kly_fs_list_free(&g.modules);
    kly_fs_list_free(&g.module_files);
    return out->ok;
}

void kly_game_build_result_free(KlyGameBuildResult *r) {
    kly_sb_free(&r->game_dir);
    kly_sb_free(&r->executable);
    kly_sb_free(&r->zip_path);
    kly_sb_free(&r->log);
}

/* ---- the player's side ---- */

bool kly_game_build_is_cooked(const char *data_dir) {
    if (!data_dir) return false;
    KlyStrBuf p = { 0 };
    kly_path_join(&p, data_dir, KLY_GAME_BUILD_MANIFEST);
    bool ok = kly_fs_exists(kly_sb_cstr(&p));
    kly_sb_free(&p);
    return ok;
}

bool kly_game_build_find_data(KlyStrBuf *out) {
    KlyStrBuf dir = { 0 }, c = { 0 };
    bool found = false;
    if (exe_dir(&dir)) {
        kly_path_join(&c, kly_sb_cstr(&dir), KLY_GAME_BUILD_DATA_DIR);
        if (kly_game_build_is_cooked(kly_sb_cstr(&c))) {
            kly_sb_append(out, kly_sb_str(&c));
            found = true;
        }
    }
    kly_sb_free(&dir);
    kly_sb_free(&c);
    return found;
}

bool kly_game_build_check(const char *data_dir, KlyStrBuf *why) {
    KlyStrBuf p = { 0 };
    KlyKdlDoc d;
    kly_kdl_init(&d);
    bool ok = false;
    uint32_t missing = 0;
    kly_path_join(&p, data_dir, KLY_GAME_BUILD_MANIFEST);
    if (!kly_kdl_parse_file(&d, kly_sb_cstr(&p))) {
        kly_sb_appendf(why, "this game's data is missing or damaged (%s can't be read)", kly_sb_cstr(&p));
        goto done;
    }
    const KlyKdlNode *h = kly_kdl_child(&d.root, "klyto-build");
    const KlyKdlNode *tn = kly_kdl_child(&d.root, "target");
    if (!h || kly_kdl_as_int(kly_kdl_get_prop(h, "version"), 0) != KLY_GAME_BUILD_VERSION) {
        kly_sb_appendf(why, "this game was built by another engine version (%s)", kly_sb_cstr(&p));
        goto done;
    }
    if (!kly_kdl_as_bool(kly_kdl_get_prop(h, "complete"), false)) {
        kly_sb_appendf(why, "this game's build didn't finish: build it again");
        goto done;
    }
    const char *target = tn ? kly_kdl_as_str(kly_kdl_get_arg(tn, 0), "") : "";
    KlyBuildTarget t;
    if (!kly_build_target_parse(target, &t) || t != kly_build_target_host()) {
        kly_sb_appendf(why, "this game is built for %s, not for this system (%s)", target[0] ? target : "another system",
                       kly_build_target_label(kly_build_target_host()));
        goto done;
    }
    /* the asset index and every cooked file it names */
    KlyKdlDoc idx;
    kly_kdl_init(&idx);
    kly_sb_clear(&p);
    kly_path_join(&p, data_dir, KLY_GAME_BUILD_ASSET_INDEX);
    if (!kly_kdl_parse_file(&idx, kly_sb_cstr(&p))) {
        kly_sb_appendf(why, "this game's asset index is missing or damaged (%s)", kly_sb_cstr(&p));
        kly_kdl_free(&idx);
        goto done;
    }
    kly_kdl_foreach_child(&idx.root, n) {
        if (strcmp(n->name, "asset") != 0) continue;
        uint64_t guid = kly_kdl_as_uint(kly_kdl_get_arg(n, 0), 0);
        uint64_t key = kly_kdl_as_uint(kly_kdl_get_prop(n, "key"), 0);
        if (!key) continue;
        kly_sb_clear(&p);
        kly_sb_appendf(&p, "%s/%s/%016llx-%016llx.kc", data_dir, KLY_GAME_BUILD_COOKED_DIR, (unsigned long long)guid,
                       (unsigned long long)key);
        if (!kly_fs_exists(kly_sb_cstr(&p)) && missing++ == 0)
            kly_sb_appendf(why, "this game's data is incomplete: %s (%s) is missing",
                           kly_kdl_as_str(kly_kdl_get_prop(n, "path"), "?"), kly_sb_cstr(&p));
    }
    kly_kdl_free(&idx);
    if (missing) {
        if (missing > 1) kly_sb_appendf(why, " (and %u more)", missing - 1);
        goto done;
    }
    /* the modules */
    kly_kdl_foreach_child(&d.root, n) {
        if (strcmp(n->name, "module") != 0) continue;
        const char *file = kly_kdl_as_str(kly_kdl_get_prop(n, "file"), "");
        kly_sb_clear(&p);
        kly_sb_append(&p, kly_path_dirname(kly_str(data_dir)));
        kly_sb_appendf(&p, "%s%s/%s", p.len ? "/" : "", KLY_GAME_BUILD_MODULE_DIR, file);
        if (!file[0] || !kly_fs_exists(kly_sb_cstr(&p))) {
            kly_sb_appendf(why, "this game's code is missing: %s", kly_sb_cstr(&p));
            goto done;
        }
    }
    ok = true;
done:
    kly_kdl_free(&d);
    kly_sb_free(&p);
    return ok;
}
