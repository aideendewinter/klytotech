/* Klytotech editor — the project's game modules in the editor process
 * (kly/editor_modules.h): built on a worker thread with the shared project
 * build, loaded into the editor's ECS through a types-only module host,
 * rebuilt and reloaded when their sources change.
 *
 * Wall-clock reads here pace the file watcher (a development tool), never
 * anything that is simulated or saved. */
#include "ed_internal.h"
#include "kly/ecs.h"
#include "kly/editor_modules.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/module.h"
#include "kly/thread.h"
#include "kly/world.h"

#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

/* Module ids in the editor's host: a range no other system tag uses. */
#define ED_MODULE_BASE 0x45440000u
#define ED_MODULE_DEBOUNCE_NS (200ull * 1000 * 1000)

/* One module's build on the worker; filled there, read after the join. */
typedef struct ModBuild {
    char name[64];
    uint32_t number;            /* in: first output number to try */
    bool ok;
    KlyStrBuf lib;              /* the library built */
    KlyStrBuf output;           /* compiler output, or why it didn't build */
    KlyArgv watch;              /* sources and headers, for the watcher */
    uint64_t ns;                /* presentation only */
} ModBuild;

typedef struct ModJob {
    char project[512];
    KlyVec(ModBuild) builds;
    _Atomic uint32_t done;
} ModJob;

typedef struct EdModule {
    char name[64];
    uint32_t id;                /* host module id, 0 = not loaded */
    uint32_t number;            /* next library number */
    uint32_t generation;
    bool due;                   /* build at the next opportunity */
    bool building;
    bool failed;
    KlyFileWatcher watch;
    KlyStrBuf output;
    KlyModuleDiagnostics diags;
} EdModule;

struct EdModules {
    KlyEditor *ed;
    KlyModuleHost *host;
    KlyVec(EdModule *) mods;
    KlyThread thread;
    bool threaded;              /* thread started (else the job ran inline) */
    ModJob *job;
    uint64_t revision;
};

static uint64_t now_ns(void) { return kly_time_ns(); } // determinism: file watcher pacing (editor tool)

/* ---- worker ---- */

static void build_one(const char *project, ModBuild *b) {
    KlyProjectModuleBuild pb;
    bool have = kly_module_project_build_init(&pb, project, b->name, NULL, NULL);
    for (uint32_t i = 0; i < pb.sources.len; i++) kly_vec_push(&b->watch, kly_strdup(pb.sources.data[i]));
    for (uint32_t i = 0; i < pb.headers.len; i++) kly_vec_push(&b->watch, kly_strdup(pb.headers.data[i]));
    if (!have) {
        kly_sb_appendf(&b->output, "no sources under src/%s/ or src/%s.c\n", b->name, b->name);
    } else {
        if (!pb.include[0])
            kly_sb_append_c(&b->output, "no engine include directory (set KLY_INCLUDE_DIR, or install the engine "
                                        "headers next to the editor)\n");
        KlyBuildResult br;
        uint32_t n = b->number;
        b->ok = kly_module_build(&pb.desc, &n, &br);
        b->number = n;
        kly_sb_append(&b->output, kly_sb_str(&br.output));
        kly_sb_append(&b->lib, kly_sb_str(&br.output_path));
        b->ns = br.duration_ns;
        kly_module_build_result_free(&br);
    }
    kly_module_project_build_free(&pb);
}

static void job_thread(void *arg) {
    ModJob *job = arg;
    kly_vec_foreach(ModBuild, b, &job->builds) build_one(job->project, b);
    atomic_store(&job->done, 1);
}

static void job_free(ModJob *job) {
    kly_vec_foreach(ModBuild, b, &job->builds) {
        kly_sb_free(&b->lib);
        kly_sb_free(&b->output);
        kly_module_argv_free(&b->watch);
    }
    kly_vec_free(&job->builds);
    kly_free(job);
}

/* ---- modules ---- */

static EdModule *find_module(EdModules *m, const char *name) {
    kly_vec_foreach(EdModule *, x, &m->mods) if (strcmp((*x)->name, name) == 0) return *x;
    return NULL;
}

/* Libraries left in .klyto/bin by earlier sessions (<name>.<n><ext>): a new
 * session builds its own. One still mapped elsewhere (Windows) stays. */
static void remove_old_libraries(const char *root, const char *name) {
    KlyStrBuf dir = { 0 };
    kly_sb_appendf(&dir, "%s/.klyto/bin", root);
    KlyPathList names = { 0 };
    if (kly_fs_is_dir(kly_sb_cstr(&dir)) && kly_fs_list(kly_sb_cstr(&dir), &names)) {
        size_t nl = strlen(name);
        kly_vec_foreach(char *, f, &names) {
            const char *s = *f;
            if (strncmp(s, name, nl) != 0 || s[nl] != '.') continue;
            const char *d = s + nl + 1, *e = d;
            while (*e >= '0' && *e <= '9') e++;
            if (e == d || *e != '.') continue;
            /* the library and what the toolchain writes beside it */
            if (strcmp(e, kly_module_lib_extension()) != 0 && strcmp(e, ".pdb") != 0 && strcmp(e, ".lib") != 0) continue;
            KlyStrBuf p = { 0 };
            kly_path_join(&p, kly_sb_cstr(&dir), s);
            kly_fs_remove(kly_sb_cstr(&p));
            kly_sb_free(&p);
        }
    }
    kly_fs_list_free(&names);
    kly_sb_free(&dir);
}

static EdModule *add_module(EdModules *m, const char *name) {
    EdModule *x = KLY_NEW(EdModule);
    snprintf(x->name, sizeof x->name, "%s", name);
    x->number = 1;
    x->due = true;
    kly_module_watcher_init(&x->watch, ED_MODULE_DEBOUNCE_NS);
    remove_old_libraries(m->ed->root, name);
    kly_vec_push(&m->mods, x);
    m->revision++;
    return x;
}

static void module_free(EdModule *x) {
    kly_module_watcher_free(&x->watch);
    kly_sb_free(&x->output);
    kly_module_diagnostics_free(&x->diags);
    kly_free(x);
}

/* Modules the project lists now that the editor doesn't host yet. */
static void sync_list(EdModules *m) {
    KlyProject *p = m->ed->project;
    for (uint32_t i = 0; i < kly_project_module_count(p); i++) {
        const char *name = kly_project_module(p, i);
        if (!find_module(m, name)) add_module(m, name);
    }
}

static void start_job(EdModules *m) {
    if (m->job) return;
    ModJob *job = NULL;
    kly_vec_foreach(EdModule *, xp, &m->mods) {
        EdModule *x = *xp;
        if (!x->due) continue;
        if (!job) {
            job = KLY_NEW(ModJob);
            snprintf(job->project, sizeof job->project, "%s", m->ed->root);
        }
        ModBuild *b = kly_vec_push_zero(&job->builds);
        snprintf(b->name, sizeof b->name, "%s", x->name);
        b->number = x->number;
        x->due = false;
        x->building = true;
    }
    if (!job) return;
    m->job = job;
    m->revision++;
    m->threaded = kly_thread_start(&m->thread, "module-build", job_thread, job, KLY_THREAD_PRIORITY_NORMAL);
    if (!m->threaded) job_thread(job); /* no thread: build here */
}

/* Re-arms a module's watcher on the files its build used. */
static void rewatch(EdModule *x, const KlyArgv *files) {
    kly_module_watcher_free(&x->watch);
    kly_module_watcher_init(&x->watch, ED_MODULE_DEBOUNCE_NS);
    for (uint32_t i = 0; i < files->len; i++) kly_module_watcher_add(&x->watch, files->data[i]);
}

static void console(KlyEditor *ed, int level, const char *fmt, ...) KLY_PRINTF(3, 4);
static void console(KlyEditor *ed, int level, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    ed_console_add(ed, level, buf);
}

/* A finished job: open new modules, queue reloads, record failures. */
static void finish_job(EdModules *m) {
    KlyEditor *ed = m->ed;
    ModJob *job = m->job;
    if (m->threaded) kly_thread_join(&m->thread);
    m->threaded = false;
    m->job = NULL;
    kly_vec_foreach(ModBuild, b, &job->builds) {
        EdModule *x = find_module(m, b->name);
        if (!x) continue;
        x->building = false;
        x->number = b->number;
        rewatch(x, &b->watch);
        kly_sb_clear(&x->output);
        kly_sb_append(&x->output, kly_sb_str(&b->output));
        kly_module_diagnostics_free(&x->diags);
        kly_module_parse_diagnostics(kly_sb_cstr(&b->output), &x->diags);
        if (!b->ok) {
            x->failed = true;
            if (x->id) kly_module_host_report_build_failure(m->host, x->id, kly_sb_cstr(&b->output), b->ns);
            console(ed, KLY_LOG_ERROR, "[modules] %s did not build%s:", x->name,
                    x->id ? " (the loaded version stays)" : "; its components are kept as written");
            if (b->output.len) ed_console_add(ed, KLY_LOG_ERROR, kly_sb_cstr(&b->output));
            ed_toast(ed, "Game module %s did not build (see the Console)", x->name);
            continue;
        }
        if (b->output.len) ed_console_add(ed, KLY_LOG_WARN, kly_sb_cstr(&b->output)); /* warnings */
        if (!x->id) {
            x->id = kly_module_host_open(m->host, x->name, kly_sb_cstr(&b->lib));
            x->failed = x->id == 0;
        } else {
            kly_module_host_request_reload(m->host, x->id, kly_sb_cstr(&b->lib), kly_sb_cstr(&b->output), b->ns);
        }
    }
    job_free(job);
    kly_module_host_apply_pending(m->host);
    /* What happened, from the host's reports. */
    uint32_t n = 0;
    const KlyModuleReport *reps = kly_module_host_reports(m->host, &n);
    bool loaded = false, relayout = false;
    for (uint32_t i = 0; i < n; i++) {
        const KlyModuleReport *r = &reps[i];
        EdModule *x = find_module(m, kly_sb_cstr(&r->module_name));
        if (r->event == KLY_MODULE_EVENT_BUILD) continue; /* reported above */
        if (!r->ok) {
            if (x) x->failed = true;
            console(ed, KLY_LOG_ERROR, "[modules] %s could not be loaded: %s", kly_sb_cstr(&r->module_name),
                    kly_sb_cstr(&r->error));
            continue;
        }
        if (r->event != KLY_MODULE_EVENT_LOAD && r->event != KLY_MODULE_EVENT_RELOAD) continue;
        if (x) {
            x->failed = false;
            x->generation = r->generation;
        }
        loaded = true;
        if (r->components_migrated || r->components_orphaned) relayout = true;
        console(ed, KLY_LOG_INFO, "[modules] %s %s: %u component(s), %u system(s) (not run in the editor)%s",
                kly_sb_cstr(&r->module_name), r->event == KLY_MODULE_EVENT_LOAD ? "loaded" : "reloaded",
                r->components_registered, r->systems_registered,
                r->components_migrated ? ", components migrated" : "");
        if (r->migration_warnings.len) ed_console_add(ed, KLY_LOG_WARN, kly_sb_cstr(&r->migration_warnings));
    }
    kly_module_host_clear_reports(m->host);
    if (loaded && ed->ecs) {
        uint32_t adopted = kly_zone_raw_resolve(ed->ecs);
        if (adopted) console(ed, KLY_LOG_INFO, "[modules] %u kept component(s) now read by their module", adopted);
    }
    if (relayout && ed->undo) {
        kly_undo_clear(ed->undo); /* entries hold values of the old layouts */
        ed_console_add(ed, KLY_LOG_INFO, "[modules] undo history cleared: a component's layout changed");
    }
    m->revision++;
}

/* ---- lifetime ---- */

EdModules *ed_modules_create(KlyEditor *ed) {
    if (ed->desc.no_game_modules || !ed->project || !ed->ecs) return NULL;
    EdModules *m = KLY_NEW(EdModules);
    m->ed = ed;
    m->host = kly_module_host_create(&(KlyModuleHostDesc){ .ecs = ed->ecs, .first_module_id = ED_MODULE_BASE,
                                                           .types_only = true });
    sync_list(m);
    start_job(m);
    return m;
}

void ed_modules_destroy(EdModules *m) {
    if (!m) return;
    if (m->job) {
        if (m->threaded) kly_thread_join(&m->thread);
        job_free(m->job);
    }
    /* unloads (orphaning the module's types: the ECS keeps their data
     * without hooks into the closed library) */
    kly_module_host_destroy(m->host);
    kly_vec_foreach(EdModule *, x, &m->mods) module_free(*x);
    kly_vec_free(&m->mods);
    kly_free(m);
}

void ed_modules_update(KlyEditor *ed) {
    EdModules *m = ed->modules;
    if (!m) return;
    if (m->job && atomic_load(&m->job->done)) finish_job(m);
    sync_list(m);
    uint64_t now = now_ns();
    kly_vec_foreach(EdModule *, xp, &m->mods) {
        EdModule *x = *xp;
        if (x->building || !x->watch.entries.len) continue;
        if (kly_module_watcher_poll(&x->watch, now)) {
            x->due = true;
            console(ed, KLY_LOG_INFO, "[modules] %s changed: rebuilding", x->name);
        }
    }
    start_job(m);
}

/* ---- API ---- */

static EdModule *module_at(const KlyEditor *ed, uint32_t i) {
    return ed->modules && i < ed->modules->mods.len ? ed->modules->mods.data[i] : NULL;
}

uint32_t kly_editor_module_count(const KlyEditor *ed) { return ed->modules ? ed->modules->mods.len : 0; }

bool kly_editor_module_info(const KlyEditor *ed, uint32_t i, KlyEditorModuleInfo *out) {
    EdModule *x = module_at(ed, i);
    if (!x) return false;
    KlyModuleHost *h = ed->modules->host;
    const char *lib = x->id ? kly_module_host_library(h, x->id) : NULL;
    *out = (KlyEditorModuleInfo){ .name = x->name, .loaded = x->id != 0, .building = x->building || x->due,
                                  .failed = x->failed, .generation = x->generation,
                                  .components = x->id ? kly_module_host_components(h, x->id, NULL) : 0,
                                  .systems = x->id ? kly_module_host_system_count(h, x->id) : 0,
                                  .library = lib ? lib : "", .output = kly_sb_cstr(&x->output) };
    return true;
}

bool kly_editor_module_system(const KlyEditor *ed, uint32_t i, uint32_t k, KlyModuleSystemInfo *out) {
    EdModule *x = module_at(ed, i);
    return x && x->id && kly_module_host_system_info(ed->modules->host, x->id, k, out);
}

uint32_t kly_editor_module_diagnostics(const KlyEditor *ed, uint32_t i, const KlyModuleDiagnostic **out) {
    EdModule *x = module_at(ed, i);
    if (out) *out = x ? x->diags.data : NULL;
    return x ? x->diags.len : 0;
}

uint64_t kly_editor_modules_revision(const KlyEditor *ed) { return ed->modules ? ed->modules->revision : 0; }

void kly_editor_modules_rebuild(KlyEditor *ed) {
    if (!ed->modules) return;
    kly_vec_foreach(EdModule *, x, &ed->modules->mods) (*x)->due = true;
    start_job(ed->modules);
}

bool kly_editor_modules_busy(const KlyEditor *ed) {
    if (!ed->modules) return false;
    if (ed->modules->job) return true;
    kly_vec_foreach(EdModule *, x, &ed->modules->mods) if ((*x)->due) return true;
    return false;
}

bool kly_editor_modules_wait(KlyEditor *ed, uint32_t timeout_ms) {
    EdModules *m = ed->modules;
    if (!m) return true;
    uint64_t t0 = now_ns();
    start_job(m);
    while (m->job) {
        if (atomic_load(&m->job->done)) {
            finish_job(m);
            start_job(m); /* anything that became due meanwhile */
            continue;
        }
        if ((now_ns() - t0) / 1000000u > timeout_ms) return false;
        kly_thread_sleep_ms(5);
    }
    return true;
}

KlyModuleHost *kly_editor_module_host(const KlyEditor *ed) { return ed->modules ? ed->modules->host : NULL; }
