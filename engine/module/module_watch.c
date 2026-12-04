/* Klytotech modules — polling file watcher and the watch → build → reload
 * driver. */
#include "module_internal.h"

/* ---- file watcher ---- */

static uint64_t default_mtime(const char *path, void *user) {
    KLY_UNUSED(user);
    return kly_fs_mtime(path);
}

void kly_module_watcher_init(KlyFileWatcher *w, uint64_t debounce_ns) {
    memset(w, 0, sizeof *w);
    w->debounce_ns = debounce_ns;
    w->mtime_fn = default_mtime;
}

void kly_module_watcher_free(KlyFileWatcher *w) {
    for (uint32_t i = 0; i < w->entries.len; ++i) kly_free(w->entries.data[i].path);
    kly_vec_free(&w->entries);
    kly_fs_list_free(&w->changed);
    memset(w, 0, sizeof *w);
}

/* Lower bound by bytewise comparison (same order as kly_fs_list). */
static uint32_t entry_lower_bound(const KlyFileWatcher *w, const char *path, bool *found) {
    uint32_t lo = 0, hi = w->entries.len;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        int c = strcmp(w->entries.data[mid].path, path);
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    *found = lo < w->entries.len && strcmp(w->entries.data[lo].path, path) == 0;
    return lo;
}

void kly_module_watcher_add(KlyFileWatcher *w, const char *path) {
    bool found;
    uint32_t at = entry_lower_bound(w, path, &found);
    if (found) return;
    KlyMtimeFn fn = w->mtime_fn ? w->mtime_fn : default_mtime;
    KlyWatchEntry e = { kly_strdup(path), fn(path, w->mtime_user) };
    kly_vec_insert_at(&w->entries, at, e);
}

uint32_t kly_module_watcher_add_dir(KlyFileWatcher *w, const char *dir, const char *ext) {
    KlyPathList names = { 0 };
    if (!kly_fs_list(dir, &names)) return 0;
    uint32_t added = 0;
    KlyStrBuf p = { 0 };
    for (uint32_t i = 0; i < names.len; ++i) {
        if (ext && !kly_str_eq_c(kly_path_extension(kly_str(names.data[i])), ext)) continue;
        kly_sb_clear(&p);
        kly_path_join(&p, dir, names.data[i]);
        if (kly_fs_is_dir(kly_sb_cstr(&p))) continue;
        kly_module_watcher_add(w, kly_sb_cstr(&p));
        added++;
    }
    kly_sb_free(&p);
    kly_fs_list_free(&names);
    return added;
}

static void changed_insert(KlyPathList *list, const char *path) {
    uint32_t lo = 0, hi = list->len;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (strcmp(list->data[mid], path) < 0) lo = mid + 1;
        else hi = mid;
    }
    if (lo < list->len && strcmp(list->data[lo], path) == 0) return;
    kly_vec_insert_at(list, lo, kly_strdup(path));
}

bool kly_module_watcher_poll(KlyFileWatcher *w, uint64_t now_ns) {
    if (w->fired) {
        for (uint32_t i = 0; i < w->changed.len; ++i) kly_free(w->changed.data[i]);
        kly_vec_clear(&w->changed);
        w->fired = false;
    }
    KlyMtimeFn fn = w->mtime_fn ? w->mtime_fn : default_mtime;
    for (uint32_t i = 0; i < w->entries.len; ++i) {
        KlyWatchEntry *e = &w->entries.data[i];
        uint64_t m = fn(e->path, w->mtime_user);
        if (m == e->mtime) continue;
        /* Any difference counts (including going back in time, appearing
         * or disappearing): editors and VCS checkouts do all of these. */
        e->mtime = m;
        changed_insert(&w->changed, e->path);
        w->has_pending = true;
        w->last_change = now_ns;
    }
    /* Debounce: an editor saving several files, or saving twice, yields one
     * rebuild once things have been quiet for debounce_ns. */
    if (w->has_pending && now_ns >= w->last_change && now_ns - w->last_change >= w->debounce_ns) {
        w->has_pending = false;
        w->fired = true;
        return true;
    }
    return false;
}

/* ---- watch → build → reload ---- */

struct KlyHotReload {
    KlyModuleHost *host;
    char *module_name;
    KlyBuildDesc build;
    /* Owned copies of the build description's strings. */
    char *compiler_path, *build_name, *out_dir;
    char *project, *engine_include;  /* a project module: sources listed again per build */
    KlyArgv sources, include_dirs, defines, extra_flags;
    KlyFileWatcher watcher;
    uint32_t build_number;
    uint32_t module_id;
};

static const char *const *copy_list(KlyArgv *dst, const char *const *src, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) kly_vec_push(dst, kly_strdup(src[i]));
    return (const char *const *)dst->data;
}

KlyHotReload *kly_module_hot_reload_create(const KlyHotReloadDesc *d) {
    KLY_CHECK(d && d->host && d->module_name && d->build.name && d->build.out_dir);
    KlyHotReload *hr = KLY_NEW(KlyHotReload);
    hr->host = d->host;
    hr->module_name = kly_strdup(d->module_name);
    hr->build = d->build;
    hr->compiler_path = d->build.compiler_path ? kly_strdup(d->build.compiler_path) : NULL;
    hr->build_name = kly_strdup(d->build.name);
    hr->out_dir = kly_strdup(d->build.out_dir);
    hr->build.compiler_path = hr->compiler_path;
    hr->build.name = hr->build_name;
    hr->build.out_dir = hr->out_dir;
    hr->build.sources = copy_list(&hr->sources, d->build.sources, d->build.source_count);
    hr->build.include_dirs = copy_list(&hr->include_dirs, d->build.include_dirs, d->build.include_dir_count);
    hr->build.defines = copy_list(&hr->defines, d->build.defines, d->build.define_count);
    hr->build.extra_flags = copy_list(&hr->extra_flags, d->build.extra_flags, d->build.extra_flag_count);
    hr->project = d->project ? kly_strdup(d->project) : NULL;
    hr->engine_include = d->engine_include ? kly_strdup(d->engine_include) : NULL;
    kly_module_watcher_init(&hr->watcher, d->debounce_ns ? d->debounce_ns : 200ull * 1000 * 1000);
    for (uint32_t i = 0; i < d->build.source_count; ++i) kly_module_watcher_add(&hr->watcher, d->build.sources[i]);
    for (uint32_t i = 0; i < d->watch_extra_count; ++i) kly_module_watcher_add(&hr->watcher, d->watch_extra[i]);
    return hr;
}

void kly_module_hot_reload_destroy(KlyHotReload *hr) {
    if (!hr) return;
    if (hr->module_id && kly_module_host_ctx(hr->host, hr->module_id))
        kly_module_host_close(hr->host, hr->module_id);
    kly_free(hr->module_name);
    kly_free(hr->compiler_path);
    kly_free(hr->build_name);
    kly_free(hr->out_dir);
    kly_free(hr->project);
    kly_free(hr->engine_include);
    kly_module_argv_free(&hr->sources);
    kly_module_argv_free(&hr->include_dirs);
    kly_module_argv_free(&hr->defines);
    kly_module_argv_free(&hr->extra_flags);
    kly_module_watcher_free(&hr->watcher);
    kly_free(hr);
}

uint32_t kly_module_hot_reload_start(KlyHotReload *hr) {
    if (hr->module_id) return hr->module_id;
    KlyBuildResult br;
    if (!kly_module_build(&hr->build, &hr->build_number, &br)) {
        kly_module_host_report_build_failure(hr->host, 0, kly_sb_cstr(&br.output), br.duration_ns);
        kly_module_build_result_free(&br);
        return 0;
    }
    hr->module_id = kly_module_host_open(hr->host, hr->module_name, kly_sb_cstr(&br.output_path));
    /* Attach the build to the load report. */
    if (hr->host->reports.len) {
        KlyModuleReport *r = &hr->host->reports.data[hr->host->reports.len - 1];
        r->build_ns = br.duration_ns;
        kly_sb_append(&r->compiler_output, kly_sb_str(&br.output));
    }
    kly_module_build_result_free(&br);
    return hr->module_id;
}

/* A project module's sources, listed again (files added or removed), and
 * the watcher re-armed on them. */
static void relist(KlyHotReload *hr) {
    KlyProjectModuleBuild pb;
    kly_module_project_build_init(&pb, hr->project, hr->module_name, hr->compiler_path, hr->engine_include);
    kly_module_argv_free(&hr->sources);
    hr->build.sources = copy_list(&hr->sources, pb.desc.sources, pb.desc.source_count);
    hr->build.source_count = pb.desc.source_count;
    uint64_t debounce = hr->watcher.debounce_ns;
    kly_module_watcher_free(&hr->watcher);
    kly_module_watcher_init(&hr->watcher, debounce);
    for (uint32_t i = 0; i < pb.sources.len; ++i) kly_module_watcher_add(&hr->watcher, pb.sources.data[i]);
    for (uint32_t i = 0; i < pb.headers.len; ++i) kly_module_watcher_add(&hr->watcher, pb.headers.data[i]);
    kly_module_project_build_free(&pb);
}

bool kly_module_hot_reload_poll(KlyHotReload *hr, uint64_t now_ns) {
    if (!kly_module_watcher_poll(&hr->watcher, now_ns)) return false;
    if (!hr->module_id || !kly_module_host_ctx(hr->host, hr->module_id)) return false;
    if (hr->project) relist(hr);
    KlyBuildResult br;
    bool ok = kly_module_build(&hr->build, &hr->build_number, &br);
    if (ok)
        ok = kly_module_host_request_reload(hr->host, hr->module_id, kly_sb_cstr(&br.output_path),
                                            kly_sb_cstr(&br.output), br.duration_ns);
    else
        kly_module_host_report_build_failure(hr->host, hr->module_id, kly_sb_cstr(&br.output), br.duration_ns);
    kly_module_build_result_free(&br);
    return ok;
}

uint32_t kly_module_hot_reload_module(const KlyHotReload *hr) { return hr->module_id; }
const KlyFileWatcher *kly_module_hot_reload_watcher(const KlyHotReload *hr) { return &hr->watcher; }
