/* Klytotech editor — the project's game modules in the editor process
 * (kly/editor_modules.h): built on a worker thread with the shared project
 * build, loaded into the editor's ECS through a types-only module host,
 * rebuilt and reloaded when their sources change.
 *
 * Wall-clock reads here pace the file watcher (a development tool), never
 * anything that is simulated or saved. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/ecs.h"
#include "kly/editor_modules.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/module.h"
#include "kly/platform.h"
#include "kly/thread.h"
#include "kly/world.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

/* A component to add once its script's module has loaded (New Script). */
/* the module host (generator names for World Settings) */
const KlyModuleHost *ed_modules_host(const KlyEditor *ed);

typedef struct PendingAttach {
    uint64_t guid;
    char name[64];
} PendingAttach;

struct EdModules {
    KlyEditor *ed;
    KlyModuleHost *host;
    KlyVec(EdModule *) mods;
    KlyVec(PendingAttach) attach;
    uint32_t scripts_poll;      /* frames since scripts/ was looked at */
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

static void console(KlyEditor *ed, int level, const char *fmt, ...) KLY_PRINTF(3, 4);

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

/* Modules the project lists now that the editor doesn't host yet, and
 * the scripts module once scripts/ has a source (looked at every second
 * or so, and right away after New Script). */
static void sync_list(EdModules *m, bool scripts_now) {
    KlyProject *p = m->ed->project;
    for (uint32_t i = 0; i < kly_project_module_count(p); i++) {
        const char *name = kly_project_module(p, i);
        if (!find_module(m, name)) add_module(m, name);
    }
    if (find_module(m, KLY_SCRIPTS_MODULE)) return;
    if (!scripts_now && ++m->scripts_poll < 60) return;
    m->scripts_poll = 0;
    if (kly_module_project_has_scripts(m->ed->root)) add_module(m, KLY_SCRIPTS_MODULE);
}

/* New Script's components, once their module has them. */
static void attach_pending(EdModules *m) {
    KlyEditor *ed = m->ed;
    for (uint32_t i = 0; i < m->attach.len;) {
        PendingAttach *pa = &m->attach.data[i];
        KlyId id = kly_component_lookup(ed->ecs, pa->name);
        if (!id) {
            i++;
            continue;
        }
        KlyEntity e = pa->guid ? kly_entity_by_guid(ed->ecs, pa->guid) : 0;
        if (e && !kly_has_id(ed->ecs, e, id) && ed->undo) {
            kly_undo_add_component(ed->undo, e, id, NULL);
            ed_zones_mark_dirty(ed, ed_entity_zone(ed, e));
            console(ed, KLY_LOG_INFO, "[scripts] %s added to %s", pa->name, kly_entity_name(ed->ecs, e) ? kly_entity_name(ed->ecs, e) : "the entity");
        }
        kly_vec_remove_at(&m->attach, i);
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
            /* A failure the compiler reported no error lines for (it didn't
             * start, it crashed, the link failed): one error that says so,
             * with the output's first line, so Problems and the error
             * counts never claim every module built. */
            bool has_error = false;
            kly_vec_foreach(KlyModuleDiagnostic, d, &x->diags) has_error |= d->severity == KLY_DIAG_ERROR;
            if (!has_error) {
                const char *out = kly_sb_cstr(&b->output);
                size_t len = strcspn(out, "\n");
                char msg[512];
                if (len) snprintf(msg, sizeof msg, "the build failed: %.*s (the Console has the whole output)", (int)(len < 400 ? len : 400), out);
                else snprintf(msg, sizeof msg, "the build failed without any output");
                kly_vec_push(&x->diags, ((KlyModuleDiagnostic){ .severity = KLY_DIAG_ERROR, .file = kly_strdup(""), .message = kly_strdup(msg) }));
            }
            if (x->id) kly_module_host_report_build_failure(m->host, x->id, kly_sb_cstr(&b->output), b->ns);
            console(ed, KLY_LOG_ERROR, "[modules] %s did not build%s:", x->name,
                    x->id ? " (the loaded version stays)" : "; its components are kept as written");
            if (b->output.len) ed_console_add(ed, KLY_LOG_ERROR, kly_sb_cstr(&b->output));
            ed_toast(ed, "Game module %s did not build (see Problems)", x->name);
            kly_editor_show_panel(ed, "Problems", true); /* as a failed Build Game does */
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
    bool loaded = false, relayout = false, reloaded = false;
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
        reloaded |= r->event == KLY_MODULE_EVENT_RELOAD;
        if (r->components_migrated || r->components_orphaned) relayout = true;
        console(ed, KLY_LOG_INFO, "[modules] %s %s: %u component(s), %u system(s) (not run in the editor)%s",
                kly_sb_cstr(&r->module_name), r->event == KLY_MODULE_EVENT_LOAD ? "loaded" : "reloaded",
                r->components_registered, r->systems_registered,
                r->components_migrated ? ", components migrated" : "");
        if (r->migration_warnings.len) ed_console_add(ed, KLY_LOG_WARN, kly_sb_cstr(&r->migration_warnings));
    }
    kly_module_host_clear_reports(m->host);
    if (loaded && ed->ecs) {
        uint32_t adopted = ed_zones_adopt_raw(ed);
        if (adopted) console(ed, KLY_LOG_INFO, "[modules] %u kept component(s) now read by their module", adopted);
    }
    if (relayout && ed->undo) {
        kly_undo_clear(ed->undo); /* entries hold values of the old layouts */
        ed_console_add(ed, KLY_LOG_INFO, "[modules] undo history cleared: a component's layout changed");
    }
    attach_pending(m);
    m->revision++;
    /* a reloaded generator: zones baked from it are baked again */
    if (reloaded && kly_module_host_generator_count(m->host)) ed_gen_modules_reloaded(ed);
}

/* ---- lifetime ---- */

EdModules *ed_modules_create(KlyEditor *ed) {
    if (ed->desc.no_game_modules || !ed->project || !ed->ecs) return NULL;
    EdModules *m = KLY_NEW(EdModules);
    m->ed = ed;
    m->host = kly_module_host_create(&(KlyModuleHostDesc){ .ecs = ed->ecs, .first_module_id = ED_MODULE_BASE,
                                                           .types_only = true });
    sync_list(m, true);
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
    kly_vec_free(&m->attach);
    kly_free(m);
}

void ed_modules_update(KlyEditor *ed) {
    EdModules *m = ed->modules;
    if (!m) return;
    if (m->job && atomic_load(&m->job->done)) finish_job(m);
    sync_list(m, false);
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

/* Paths equal up to the kind of slash. */
static bool path_eq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        char x = *a == '\\' ? '/' : *a, y = *b == '\\' ? '/' : *b;
        if (x != y) return false;
    }
    return *a == *b;
}

void ed_modules_source_saved(KlyEditor *ed, const char *abs) {
    EdModules *m = ed->modules;
    if (!m) return;
    const char *rel = ed_files_rel(ed, abs);
    bool script = strncmp(rel, "scripts/", 8) == 0 || strncmp(rel, "scripts\\", 8) == 0;
    bool any = false;
    kly_vec_foreach(EdModule *, xp, &m->mods) {
        EdModule *x = *xp;
        bool uses = script && strcmp(x->name, KLY_SCRIPTS_MODULE) == 0;
        kly_vec_foreach(KlyWatchEntry, w, &x->watch.entries) uses |= path_eq(w->path, abs);
        if (!uses || x->due) continue;
        x->due = true; /* one in flight builds again when it is done */
        any = true;
        console(ed, KLY_LOG_INFO, "[modules] %s saved: rebuilding %s", rel, x->name);
    }
    if (any) {
        start_job(m);
        m->revision++;
    }
}

/* ---- scripts ---- */

static void script_path(const KlyEditor *ed, const char *name, KlyStrBuf *out) {
    kly_sb_appendf(out, "%s/scripts/%s.c", ed->root, name);
}

bool kly_editor_new_script(KlyEditor *ed, const char *name, KlyEntity e, char *why, size_t why_cap) {
    if (why && why_cap) why[0] = 0;
#define FAIL(...)                                                                                  \
    do {                                                                                           \
        if (why && why_cap) snprintf(why, why_cap, __VA_ARGS__);                                   \
        return false;                                                                              \
    } while (0)
    if (!ed->project) FAIL("No project is open");
    if (!kly_module_script_name_valid(name))
        FAIL("A script name is a C identifier (letters, digits, _; not starting with a digit or Kly)");
    if (ed->ecs && kly_component_lookup(ed->ecs, name)) FAIL("There is already a component named %s", name);
    KlyStrBuf p = { 0 };
    script_path(ed, name, &p);
    if (kly_fs_exists(kly_sb_cstr(&p))) {
        kly_sb_free(&p);
        FAIL("scripts/%s.c already exists", name);
    }
    KlyStrBuf dir = { 0 };
    kly_sb_appendf(&dir, "%s/scripts", ed->root);
    kly_fs_mkdirs(kly_sb_cstr(&dir));
    kly_sb_free(&dir);
    char *src = kly_module_script_template(name);
    bool ok = kly_fs_write(kly_sb_cstr(&p), src, strlen(src));
    kly_free(src);
    if (!ok) {
        kly_sb_free(&p);
        FAIL("Could not write scripts/%s.c", name);
    }
#undef FAIL
    console(ed, KLY_LOG_INFO, "[scripts] created %s: building", kly_sb_cstr(&p));
    /* open it where the user writes code (the opener knows where) */
    kly_editor_open_source(ed, kly_sb_cstr(&p), 0);
    kly_sb_free(&p);
    EdModules *m = ed->modules;
    if (m) {
        PendingAttach pa = { .guid = e && ed->ecs ? kly_entity_guid(ed->ecs, e) : 0 };
        snprintf(pa.name, sizeof pa.name, "%s", name);
        if (pa.guid) kly_vec_push(&m->attach, pa);
        sync_list(m, true);
        EdModule *x = find_module(m, KLY_SCRIPTS_MODULE);
        if (x) x->due = true;
        start_job(m);
        m->revision++;
    }
    ed_toast(ed, "Script %s created: compiling", name);
    return true;
}

bool kly_editor_new_header(KlyEditor *ed, const char *name, char *why, size_t why_cap) {
    if (why && why_cap) why[0] = 0;
    if (!ed->project) {
        if (why && why_cap) snprintf(why, why_cap, "No project is open");
        return false;
    }
    bool valid = name && (isalpha((unsigned char)name[0]) || name[0] == '_') && strlen(name) < 64;
    for (const char *c = name; valid && *c; c++) valid = isalnum((unsigned char)*c) || *c == '_';
    if (!valid) {
        if (why && why_cap) snprintf(why, why_cap, "A header name is a C identifier (letters, digits, _; not starting with a digit)");
        return false;
    }
    KlyStrBuf p = { 0 };
    kly_sb_appendf(&p, "%s/scripts/%s.h", ed->root, name);
    if (kly_fs_exists(kly_sb_cstr(&p))) {
        if (why && why_cap) snprintf(why, why_cap, "scripts/%s.h already exists", name);
        kly_sb_free(&p);
        return false;
    }
    KlyStrBuf dir = { 0 };
    kly_sb_appendf(&dir, "%s/scripts", ed->root);
    kly_fs_mkdirs(kly_sb_cstr(&dir));
    kly_sb_free(&dir);
    KlyStrBuf text = { 0 };
    char guard[80];
    size_t k = 0;
    for (const char *c = name; *c && k + 3 < sizeof guard; c++) guard[k++] = (char)toupper((unsigned char)*c);
    guard[k] = 0;
    kly_sb_appendf(&text,
                   "/* %s.h: shared by the project's scripts (#include \"%s.h\"). */\n"
                   "#ifndef %s_H\n#define %s_H\n\n#include \"kly/script.h\"\n\n#endif\n",
                   name, name, guard, guard);
    bool ok = kly_fs_write(kly_sb_cstr(&p), kly_sb_cstr(&text), text.len);
    kly_sb_free(&text);
    if (ok) {
        console(ed, KLY_LOG_INFO, "[scripts] created %s", kly_sb_cstr(&p));
        kly_editor_open_source(ed, kly_sb_cstr(&p), 0);
        ed_toast(ed, "Header %s.h created", name);
    } else if (why && why_cap) {
        snprintf(why, why_cap, "Could not write scripts/%s.h", name);
    }
    kly_sb_free(&p);
    return ok;
}

void kly_editor_new_script_dialog(KlyEditor *ed, bool header) {
    if (!ed->project) return;
    ed->new_source_open = true;
    ed->new_source_header = header;
    ed->new_source_focus = true;
    ed->new_source_error[0] = 0;
    snprintf(ed->new_source, sizeof ed->new_source, "%s", header ? "Shared" : "NewScript");
}

/* The dialog itself, drawn over everything. */
void ed_new_source_draw(KlyEditor *ed) {
    if (!ed->new_source_open) return;
    if (!igIsPopupOpen_Str("New Script##new_source", 0)) igOpenPopup_Str("New Script##new_source", 0);
    igSetNextWindowSize(ed_v2(420, 0), ImGuiCond_Appearing);
    if (!igBeginPopupModal("New Script##new_source", NULL, ImGuiWindowFlags_AlwaysAutoResize)) return;
    if (igRadioButton_Bool("Script (.c)", !ed->new_source_header)) ed->new_source_header = false;
    ed_kui_anchor("new_source.script");
    igSameLine(0, -1);
    if (igRadioButton_Bool("Header (.h)", ed->new_source_header)) ed->new_source_header = true;
    ed_kui_anchor("new_source.header");
    igSetNextItemWidth(260);
    if (ed->new_source_focus) igSetKeyboardFocusHere(0);
    ed->new_source_focus = false;
    bool enter = igInputText("##new_source_name", ed->new_source, sizeof ed->new_source, ImGuiInputTextFlags_EnterReturnsTrue,
                             NULL, NULL);
    ed_kui_anchor("new_source.name");
    igTextDisabled("scripts/%s.%s%s", ed->new_source, ed->new_source_header ? "h" : "c",
                   ed->new_source_header ? "" : ": a component to add to entities");
    bool create = kui_button_primary("Create") || enter;
    ed_kui_anchor("new_source.create");
    igSameLine(0, -1);
    bool cancel = kui_button("Cancel") || igIsKeyPressed_Bool(ImGuiKey_Escape, false);
    if (create) {
        bool ok = ed->new_source_header
                      ? kly_editor_new_header(ed, ed->new_source, ed->new_source_error, sizeof ed->new_source_error)
                      : kly_editor_new_script(ed, ed->new_source, 0, ed->new_source_error, sizeof ed->new_source_error);
        if (ok) cancel = true;
    }
    if (ed->new_source_error[0]) kui_text_error("%s", ed->new_source_error);
    if (cancel) {
        ed->new_source_open = false;
        igCloseCurrentPopup();
    }
    igEndPopup();
}

uint32_t kly_editor_scripts_pending(const KlyEditor *ed) { return ed->modules ? ed->modules->attach.len : 0; }

uint32_t kly_editor_scripts(const KlyEditor *ed, KlyPathList *names) {
    if (!ed->project) return 0;
    KlyStrBuf dir = { 0 };
    kly_sb_appendf(&dir, "%s/scripts", ed->root);
    KlyPathList files = { 0 };
    uint32_t n = 0;
    if (kly_fs_is_dir(kly_sb_cstr(&dir)) && kly_fs_list(kly_sb_cstr(&dir), &files)) {
        kly_vec_foreach(char *, f, &files) {
            if (!kly_str_eq_c(kly_path_extension(kly_str(*f)), "c")) continue;
            kly_vec_push(names, kly_strdup(*f));
            n++;
        }
    }
    kly_fs_list_free(&files);
    kly_sb_free(&dir);
    return n;
}

bool kly_editor_open_source(KlyEditor *ed, const char *path, uint32_t line) { return kly_editor_open_source_at(ed, path, line, 0); }

bool kly_editor_open_source_at(KlyEditor *ed, const char *path, uint32_t line, uint32_t column) {
    if (!path || !path[0]) return false;
    char abs[1024];
    if (path[0] == '/' || (path[0] && path[1] == ':')) snprintf(abs, sizeof abs, "%s", path);
    else snprintf(abs, sizeof abs, "%s/%s", ed->root, path);
    /* the hook a built-in code editor takes first, then the host's, then the system's */
    ed->open_column = column; /* the opener reads it (its signature has the line only) */
    bool opened = ed->open_source && ed->open_source(ed->open_source_user, ed, abs, line);
    ed->open_column = 0;
    if (opened) return true;
    if (ed->host.open_file && ed->host.open_file(ed->host.user, ed, abs, line)) return true;
    char url[1100];
    snprintf(url, sizeof url, "file://%s%s", abs[0] == '/' ? "" : "/", abs);
    bool ok = kly_platform_open_url(url);
    if (!ok) ed_toast(ed, "Could not open %s", abs);
    return ok;
}

void kly_editor_set_source_opener(KlyEditor *ed, KlyEditorOpenSourceFn fn, void *user) {
    ed->open_source = fn;
    ed->open_source_user = user;
}

/* ---- the Problems panel: every module's last build diagnostics ---- */

uint32_t kly_editor_problem_count(const KlyEditor *ed, uint32_t *errors) {
    uint32_t n = 0, e = 0;
    if (ed->modules)
        kly_vec_foreach(EdModule *, x, &ed->modules->mods) kly_vec_foreach(KlyModuleDiagnostic, d, &(*x)->diags) {
            if (d->severity == KLY_DIAG_NOTE) continue;
            n++;
            e += d->severity == KLY_DIAG_ERROR;
        }
    uint32_t be = 0;
    n += ed_gamebuild_problem_count(ed, &be); /* the last game build's */
    e += be;
    if (errors) *errors = e;
    return n;
}

void ed_problems_panel(KlyEditor *ed, void *user) {
    KLY_UNUSED(user);
    EdModules *m = ed->modules;
    uint32_t errors = 0, n = kly_editor_problem_count(ed, &errors);
    int row = 0;
    if (!m || !m->mods.len) {
        if (!ed_gamebuild_problem_count(ed, NULL)) kui_text_dim("No game modules or scripts in this project.");
        ed_gamebuild_problems(ed, &row);
        return;
    }
    if (kly_editor_modules_busy(ed)) kui_text_dim("Building...");
    else if (!n) kui_text_dim("No problems: every module and script built.");
    else kui_text("%u error(s), %u warning(s)", errors, n - errors);
    igSameLine(0, 12);
    igBeginDisabled(kly_editor_modules_busy(ed));
    if (igSmallButton(KUI_ICON_REDO " Rebuild")) kly_editor_modules_rebuild(ed);
    igEndDisabled();
    ed_kui_anchor("problems.rebuild");
    if (n) {
        igSameLine(0, 12);
        kui_text_dim("click a problem to open it at its line");
    }
    kui_separator();
    ed_gamebuild_problems(ed, &row);
    kly_vec_foreach(EdModule *, xp, &m->mods) {
        EdModule *x = *xp;
        kly_vec_foreach(KlyModuleDiagnostic, d, &x->diags) {
            const char *icon = d->severity == KLY_DIAG_ERROR     ? KUI_ICON_ERROR
                               : d->severity == KLY_DIAG_WARNING ? KUI_ICON_WARNING
                                                                 : " ";
            /* paths relative to the project read better */
            const char *file = ed_files_rel(ed, d->file);
            char label[1200];
            if (d->line) snprintf(label, sizeof label, "%s %s:%u: %s##p%d", icon, file, d->line, d->message, row++);
            else snprintf(label, sizeof label, "%s %s%s%s##p%d", icon, file, file[0] ? ": " : "", d->message, row++);
            if (d->severity == KLY_DIAG_ERROR) igPushStyleColor_Vec4(ImGuiCol_Text, (ImVec4){ 1.0f, 0.5f, 0.45f, 1.0f });
            bool open = igSelectable_Bool(label, false, ImGuiSelectableFlags_AllowDoubleClick, (ImVec2){ 0, 0 });
            if (d->severity == KLY_DIAG_ERROR) igPopStyleColor(1);
            char an[32];
            snprintf(an, sizeof an, "problem.%d", row - 1);
            ed_kui_anchor(an);
            if (open && d->file[0]) kly_editor_open_source_at(ed, d->file, d->line, d->column);
            if (igIsItemHovered(0)) igSetTooltip("%s (module %s): click to open", d->file[0] ? d->file : "link", x->name);
        }
    }
}

const KlyModuleHost *ed_modules_host(const KlyEditor *ed) { return ed->modules ? ed->modules->host : NULL; }
