/* Klytotech modules — host: API table, load, reload and unload. */
#include "module_internal.h"

#include "kly/thread.h"
#include "kly/zonegen.h"

/* ---- log capture during a swap ----
 * The ECS reports migration problems through kly_log_warn; a temporary sink
 * collects them (and anything else logged by the module) for the report. */

typedef struct Capture {
    KlyModuleReport *report;
    int sink;
    KlyLogLevel saved_level;
} Capture;

static void capture_sink(KlyLogLevel level, const char *file, int line, const char *msg, void *user) {
    KLY_UNUSED(file);
    KLY_UNUSED(line);
    Capture *c = user;
    if (level < KLY_LOG_WARN) return;
    if (strncmp(msg, "migrating ", 10) == 0) {
        kly_sb_append_c(&c->report->migration_warnings, msg);
        kly_sb_append_char(&c->report->migration_warnings, '\n');
    }
    kly_sb_append_c(&c->report->log, level == KLY_LOG_WARN ? "warn: " : "error: ");
    kly_sb_append_c(&c->report->log, msg);
    kly_sb_append_char(&c->report->log, '\n');
}

static void capture_begin(Capture *c, KlyModuleReport *r) {
    c->report = r;
    c->saved_level = kly_log_get_level();
    /* Warnings must reach the sink even if the host silenced them. */
    if (c->saved_level > KLY_LOG_WARN) kly_log_set_level(KLY_LOG_WARN);
    c->sink = kly_log_add_sink(capture_sink, c);
}

static void capture_end(Capture *c) {
    if (c->sink >= 0) kly_log_remove_sink(c->sink);
    kly_log_set_level(c->saved_level);
}

/* ---- reports ---- */

static void report_free(KlyModuleReport *r) {
    kly_sb_free(&r->module_name);
    kly_sb_free(&r->library_path);
    kly_sb_free(&r->error);
    kly_sb_free(&r->migration_warnings);
    kly_sb_free(&r->log);
    kly_sb_free(&r->compiler_output);
}

static void report_init(KlyModuleReport *r, KlyModuleEvent ev, const Module *m, const char *lib) {
    memset(r, 0, sizeof *r);
    r->event = ev;
    r->ok = true;
    if (m) {
        r->module_id = m->ctx.module_id;
        r->generation = m->ctx.generation;
        kly_sb_append_c(&r->module_name, m->name);
    }
    if (lib) kly_sb_append_c(&r->library_path, lib);
}

static void report_push(KlyModuleHost *h, KlyModuleReport *r) {
    if (!r->ok) {
        kly_log_error("module '%s': %s", kly_sb_cstr(&r->module_name), kly_sb_cstr(&r->error));
    }
    kly_vec_push(&h->reports, *r);
}

/* ---- API table ---- */

static Module *mod_of(KlyModuleCtx *ctx) { return (Module *)(void *)ctx; }

static void ids_push_unique(ModIdVec *v, KlyId id) {
    for (uint32_t i = 0; i < v->len; ++i)
        if (v->data[i] == id) return;
    kly_vec_push(v, id);
}

static bool ids_has(const ModIdVec *v, KlyId id) {
    for (uint32_t i = 0; i < v->len; ++i)
        if (v->data[i] == id) return true;
    return false;
}

static KlyId api_component_register(KlyModuleCtx *ctx, const KlyComponentDesc *desc) {
    Module *m = mod_of(ctx);
    KlyId existing = kly_component_lookup(ctx->ecs, desc->type->name);
    uint64_t old_hash = existing ? kly_component_type(ctx->ecs, existing)->layout_hash : 0;
    KlyId id = kly_component_register(ctx->ecs, desc);
    if (existing && kly_component_type(ctx->ecs, id)->layout_hash != old_hash) m->loading_migrated++;
    ids_push_unique(&m->loading_components, id);
    return id;
}

static KlyId api_component_lookup(KlyModuleCtx *ctx, const char *name) {
    return kly_component_lookup(ctx->ecs, name);
}

static KlySystemId api_system_register(KlyModuleCtx *ctx, const KlySystemDesc *desc) {
    Module *m = mod_of(ctx);
    ModSystemInfo si = { kly_strdup(desc->name ? desc->name : "(unnamed)"), desc->phase, desc->main_thread };
    kly_vec_push(&m->loading_system_info, si);
    m->loading_systems++;
    /* gameplay never runs in a types-only host: recorded for display only */
    if (m->host->types_only) return KLY_MODULE_NO_SYSTEM;
    KlySystemDesc d = *desc;
    d.module = ctx->module_id;
    return kly_system_register(ctx->ecs, &d);
}

static KlyEntity api_entity_lookup(KlyModuleCtx *ctx, const char *name) {
    KlyModuleHost *h = mod_of(ctx)->host;
    if (!h->name_query) {
        KlyQueryDesc qd = { .terms = { { KLY_ID(KlyName), KLY_ACCESS_READ, KLY_OPER_AND } } };
        h->name_query = kly_query_new(h->ecs, &qd);
    }
    /* Lowest index wins, so the answer doesn't depend on archetype order. */
    KlyEntity best = KLY_ENTITY_NULL;
    KlyIter it = kly_query_iter(h->ecs, h->name_query);
    while (kly_query_next(&it)) {
        const KlyName *names = kly_field(&it, KlyName, 0);
        for (uint32_t i = 0; i < it.count; ++i) {
            if (!names[i].name || strcmp(names[i].name, name) != 0) continue;
            if (!best || kly_entity_index(it.entities[i]) < kly_entity_index(best)) best = it.entities[i];
        }
    }
    return best;
}

static uint32_t api_zone_generator_register(KlyModuleCtx *ctx, const struct KlyZoneGenDesc *desc) {
    Module *m = mod_of(ctx);
    if (!desc || !desc->name || !desc->name[0]) return 0;
    uint32_t id = 1;
    if (!m->host->types_only) {
        if (!m->host->zonegen || !desc->generate) {
            kly_log_warn("module '%s': zone generator '%s' refused (%s)", m->name, desc->name,
                         m->host->zonegen ? "no generate function" : "this host runs no zone generators");
            return 0;
        }
        id = kly_zone_generator_register(m->host->zonegen, desc);
        if (!id) return 0;
        kly_vec_push(&m->generators, id);
    }
    kly_vec_push(&m->generator_names, kly_strdup(desc->name));
    return id;
}

static void generators_drop(Module *m) {
    kly_vec_foreach(uint32_t, id, &m->generators) kly_zone_generator_unregister(m->host->zonegen, *id);
    kly_vec_clear(&m->generators);
    kly_vec_foreach(char *, n, &m->generator_names) kly_free(*n);
    kly_vec_clear(&m->generator_names);
}

static void api_log(KlyModuleCtx *ctx, KlyLogLevel level, const char *msg) {
    kly_log_impl(level, ctx->name ? ctx->name : "module", 0, "%s", msg);
}

static const KlyModuleApi g_api = {
    .size = sizeof(KlyModuleApi),
    .version = KLY_MODULE_API_VERSION,
    .component_register = api_component_register,
    .component_lookup = api_component_lookup,
    .system_register = api_system_register,
    .system_set_enabled = kly_system_set_enabled,
    .entity_new = kly_entity_new,
    .entity_delete = kly_entity_delete,
    .entity_alive = kly_entity_alive,
    .add_id = kly_add_id,
    .remove_id = kly_remove_id,
    .has_id = kly_has_id,
    .get_id = kly_get_id,
    .get_mut_id = kly_get_mut_id,
    .ensure_id = kly_ensure_id,
    .set_id = kly_set_id,
    .target = kly_target,
    .entity_set_name = kly_entity_set_name,
    .entity_name = kly_entity_name,
    .entity_lookup = api_entity_lookup,
    .query_new = kly_query_new,
    .query_free = kly_query_free,
    .query_iter = kly_query_iter,
    .query_next = kly_query_next,
    .query_count = kly_query_count,
    .log = api_log,
    .zone_generator_register = api_zone_generator_register,
};

const KlyModuleApi *kly_module_api(void) { return &g_api; }

/* ---- host ---- */

KlyModuleHost *kly_module_host_create(const KlyModuleHostDesc *desc) {
    KLY_CHECK(desc && desc->ecs);
    KlyModuleHost *h = KLY_NEW(KlyModuleHost);
    h->ecs = desc->ecs;
    h->user = desc->user;
    h->first_id = desc->first_module_id ? desc->first_module_id : 1;
    h->types_only = desc->types_only;
    h->zonegen = desc->zone_generators;
    return h;
}

static Module *host_module(const KlyModuleHost *h, uint32_t id) {
    if (id < h->first_id || id - h->first_id >= h->modules.len) return NULL;
    return h->modules.data[id - h->first_id];
}

static void system_infos_clear(ModSystemVec *v) {
    kly_vec_foreach(ModSystemInfo, si, v) kly_free(si->name);
    kly_vec_clear(v);
}

static void module_free(Module *m) {
    generators_drop(m);
    kly_vec_free(&m->generators);
    kly_vec_free(&m->generator_names);
    system_infos_clear(&m->systems);
    system_infos_clear(&m->loading_system_info);
    kly_vec_free(&m->systems);
    kly_vec_free(&m->loading_system_info);
    kly_free(m->name);
    kly_free(m->lib_path);
    kly_free(m->pending_path);
    kly_sb_free(&m->pending_output);
    kly_vec_free(&m->components);
    kly_vec_free(&m->loading_components);
    kly_free(m);
}

void kly_module_host_destroy(KlyModuleHost *h) {
    if (!h) return;
    for (uint32_t i = h->modules.len; i-- > 0;)
        if (h->modules.data[i]) kly_module_host_close(h, h->first_id + i);
    for (uint32_t i = 0; i < h->modules.len; ++i)
        if (h->modules.data[i]) module_free(h->modules.data[i]);
    kly_vec_free(&h->modules);
    kly_module_host_clear_reports(h);
    kly_vec_free(&h->reports);
    if (h->name_query) kly_query_free(h->ecs, h->name_query);
    kly_free(h);
}

/* Opens a library and resolves its entry points. */
static KlyDynLib *open_module_lib(const char *path, KlyModuleEntryFn *load, KlyModuleEntryFn *unload,
                                  KlyStrBuf *err) {
    KlyDynLib *lib = kly_module_lib_open(path, err);
    if (!lib) return NULL;
    const uint32_t *ver = kly_module_lib_symbol(lib, "kly_module_api_version");
    if (ver && *ver != KLY_MODULE_API_VERSION) {
        kly_sb_appendf(err, "%s was built against module API %u, host has %u", path, *ver,
                       KLY_MODULE_API_VERSION);
        kly_module_lib_close(lib);
        return NULL;
    }
    /* Function pointers can't be cast from void * in ISO C; go through memcpy. */
    void *ls = kly_module_lib_symbol(lib, "kly_module_load");
    void *us = kly_module_lib_symbol(lib, "kly_module_unload");
    if (!ls) {
        kly_sb_appendf(err, "%s does not export kly_module_load", path);
        kly_module_lib_close(lib);
        return NULL;
    }
    memcpy(load, &ls, sizeof ls);
    *unload = NULL;
    if (us) memcpy(unload, &us, sizeof us);
    return lib;
}

/* Clears hooks and observers that point into a library about to close, by
 * re-registering the component with its current layout (no migration). */
static void orphan_component(KlyEcs *ecs, KlyId id) {
    const KlyTypeDesc *t = kly_component_type(ecs, id);
    if (!t) return;
    KlyTypeDesc copy = *t;
    copy.hooks = (KlyTypeHooks){ 0 };
    kly_component_register(ecs, &(KlyComponentDesc){ .type = &copy, .flags = kly_component_flags(ecs, id) });
}

/* Runs load() with fresh bookkeeping and commits what it registered. */
static void run_load(Module *m, KlyModuleEntryFn load_fn, KlyModuleReport *r) {
    m->ctx.generation++;
    m->ctx.module_user = NULL;
    kly_vec_clear(&m->loading_components);
    system_infos_clear(&m->loading_system_info);
    m->loading_systems = 0;
    m->loading_migrated = 0;
    generators_drop(m);
    load_fn(&m->ctx);
    r->generation = m->ctx.generation;
    r->systems_registered = m->loading_systems;
    r->components_registered = m->loading_components.len;
    r->components_migrated = m->loading_migrated;
    for (uint32_t i = 0; i < m->components.len; ++i) {
        if (ids_has(&m->loading_components, m->components.data[i])) continue;
        orphan_component(m->ctx.ecs, m->components.data[i]);
        r->components_orphaned++;
    }
    /* Types that nest an orphaned (or re-registered) type still point at its
     * old descriptor, hooks and all: bring them up to date. */
    kly_ecs_refresh_types(m->ctx.ecs);
    ModIdVec tmp = m->components;
    m->components = m->loading_components;
    m->loading_components = tmp;
    kly_vec_clear(&m->loading_components);
    m->system_count = m->loading_systems;
    ModSystemVec st = m->systems;
    m->systems = m->loading_system_info;
    m->loading_system_info = st;
    system_infos_clear(&m->loading_system_info);
}

static void run_unload(Module *m, KlyModuleReport *r) {
    /* first, waiting for a generator running on a streaming thread: after
     * unload() its state is gone, then its code */
    generators_drop(m);
    if (m->unload_fn) m->unload_fn(&m->ctx);
    m->ctx.module_user = NULL;
    kly_systems_remove_module(m->ctx.ecs, m->ctx.module_id);
    r->systems_removed = m->system_count;
    m->system_count = 0;
}

static uint32_t open_module(KlyModuleHost *h, const char *name, const char *lib_path, KlyModuleEntryFn load_fn,
                            KlyModuleEntryFn unload_fn) {
    KlyModuleReport r;
    report_init(&r, KLY_MODULE_EVENT_LOAD, NULL, lib_path);
    kly_sb_append_c(&r.module_name, name);
    if (kly_module_host_find(h, name)) {
        r.ok = false;
        kly_sb_appendf(&r.error, "a module named '%s' is already open", name);
        report_push(h, &r);
        return 0;
    }
    KlyDynLib *lib = NULL;
    if (!load_fn) {
        lib = open_module_lib(lib_path, &load_fn, &unload_fn, &r.error);
        if (!lib) {
            r.ok = false;
            report_push(h, &r);
            return 0;
        }
    }
    Module *m = KLY_NEW(Module);
    m->host = h;
    m->name = kly_strdup(name);
    m->lib_path = kly_strdup(lib_path);
    m->lib = lib;
    m->load_fn = load_fn;
    m->unload_fn = unload_fn;
    m->open = true;
    m->ctx.ecs = h->ecs;
    m->ctx.api = &g_api;
    m->ctx.module_id = h->first_id + h->modules.len;
    m->ctx.name = m->name;
    m->ctx.host_user = h->user;
    m->ctx.flags = h->types_only ? KLY_MODULE_TYPES_ONLY : 0u;
    kly_vec_push(&h->modules, m);
    r.module_id = m->ctx.module_id;

    uint64_t t0 = kly_time_ns();
    Capture c;
    capture_begin(&c, &r);
    run_load(m, load_fn, &r);
    capture_end(&c);
    r.swap_ns = kly_time_ns() - t0;
    report_push(h, &r);
    return m->ctx.module_id;
}

uint32_t kly_module_host_open(KlyModuleHost *h, const char *name, const char *lib_path) {
    return open_module(h, name, lib_path, NULL, NULL);
}

uint32_t kly_module_host_open_static(KlyModuleHost *h, const char *name, KlyModuleEntryFn load,
                                     KlyModuleEntryFn unload) {
    if (!load) return 0;
    return open_module(h, name, "(static)", load, unload);
}

bool kly_module_host_close(KlyModuleHost *h, uint32_t id) {
    Module *m = host_module(h, id);
    if (!m || !m->open) return false;
    KlyModuleReport r;
    report_init(&r, KLY_MODULE_EVENT_UNLOAD, m, m->lib_path);
    uint64_t t0 = kly_time_ns();
    Capture c;
    capture_begin(&c, &r);
    run_unload(m, &r);
    for (uint32_t i = 0; i < m->components.len; ++i) orphan_component(h->ecs, m->components.data[i]);
    kly_ecs_refresh_types(h->ecs);
    r.components_orphaned = m->components.len;
    kly_vec_clear(&m->components);
    capture_end(&c);
    if (m->lib) kly_module_lib_close(m->lib);
    m->lib = NULL;
    m->open = false;
    r.swap_ns = kly_time_ns() - t0;
    report_push(h, &r);
    h->modules.data[id - h->first_id] = NULL;
    module_free(m);
    return true;
}

bool kly_module_host_request_reload(KlyModuleHost *h, uint32_t id, const char *lib_path,
                                    const char *compiler_output, uint64_t build_ns) {
    Module *m = host_module(h, id);
    if (!m || !m->open) return false;
    kly_free(m->pending_path);
    m->pending_path = kly_strdup(lib_path);
    kly_sb_clear(&m->pending_output);
    if (compiler_output) kly_sb_append_c(&m->pending_output, compiler_output);
    m->pending_build_ns = build_ns;
    m->pending = true;
    return true;
}

bool kly_module_host_reload_pending(const KlyModuleHost *h, uint32_t id) {
    const Module *m = host_module(h, id);
    return m && m->pending;
}

static bool apply_reload(KlyModuleHost *h, Module *m) {
    KlyModuleReport r;
    report_init(&r, KLY_MODULE_EVENT_RELOAD, m, m->pending_path);
    r.build_ns = m->pending_build_ns;
    kly_sb_append(&r.compiler_output, kly_sb_str(&m->pending_output));
    m->pending = false;

    /* Open the new library before touching the running one: if it can't be
     * loaded the old version keeps running. */
    uint64_t t0 = kly_time_ns();
    KlyModuleEntryFn load_fn, unload_fn;
    KlyDynLib *lib = open_module_lib(m->pending_path, &load_fn, &unload_fn, &r.error);
    if (!lib) {
        r.ok = false;
        r.swap_ns = kly_time_ns() - t0;
        report_push(h, &r);
        return false;
    }
    Capture c;
    capture_begin(&c, &r);
    run_unload(m, &r);
    run_load(m, load_fn, &r);
    capture_end(&c);
    /* Old code is unreachable now: systems are gone and hooks/observers were
     * either replaced by re-registration or orphaned. */
    if (m->lib) kly_module_lib_close(m->lib); /* a static module has none */
    m->lib = lib;
    m->load_fn = load_fn;
    m->unload_fn = unload_fn;
    kly_free(m->lib_path);
    m->lib_path = m->pending_path;
    m->pending_path = NULL;
    r.swap_ns = kly_time_ns() - t0;
    report_push(h, &r);
    return true;
}

uint32_t kly_module_host_apply_pending(KlyModuleHost *h) {
    uint32_t ok = 0;
    for (uint32_t i = 0; i < h->modules.len; ++i) {
        Module *m = h->modules.data[i];
        if (m && m->open && m->pending && apply_reload(h, m)) ok++;
    }
    return ok;
}

uint32_t kly_module_host_find(const KlyModuleHost *h, const char *name) {
    for (uint32_t i = 0; i < h->modules.len; ++i) {
        const Module *m = h->modules.data[i];
        if (m && strcmp(m->name, name) == 0) return m->ctx.module_id;
    }
    return 0;
}

const KlyModuleCtx *kly_module_host_ctx(const KlyModuleHost *h, uint32_t id) {
    const Module *m = host_module(h, id);
    return m ? &m->ctx : NULL;
}

const char *kly_module_host_library(const KlyModuleHost *h, uint32_t id) {
    const Module *m = host_module(h, id);
    return m ? m->lib_path : NULL;
}

uint32_t kly_module_host_system_count(const KlyModuleHost *h, uint32_t id) {
    const Module *m = host_module(h, id);
    return m ? m->system_count : 0;
}

bool kly_module_host_system_info(const KlyModuleHost *h, uint32_t id, uint32_t i, KlyModuleSystemInfo *out) {
    const Module *m = host_module(h, id);
    if (!m || i >= m->systems.len) return false;
    const ModSystemInfo *si = &m->systems.data[i];
    *out = (KlyModuleSystemInfo){ si->name, si->phase, si->main_thread };
    return true;
}

uint32_t kly_module_host_components(const KlyModuleHost *h, uint32_t id, const KlyId **ids) {
    const Module *m = host_module(h, id);
    if (ids) *ids = m ? m->components.data : NULL;
    return m ? m->components.len : 0;
}

bool kly_module_host_types_only(const KlyModuleHost *h) { return h->types_only; }

uint32_t kly_module_host_generator_count(const KlyModuleHost *h) {
    uint32_t n = 0;
    kly_vec_foreach(Module *, m, &h->modules) if (*m) n += (*m)->generator_names.len;
    return n;
}

const char *kly_module_host_generator_name(const KlyModuleHost *h, uint32_t i) {
    kly_vec_foreach(Module *, m, &h->modules) {
        if (!*m) continue;
        if (i < (*m)->generator_names.len) return (*m)->generator_names.data[i];
        i -= (*m)->generator_names.len;
    }
    return NULL;
}

const KlyModuleReport *kly_module_host_reports(const KlyModuleHost *h, uint32_t *count) {
    if (count) *count = h->reports.len;
    return h->reports.data;
}

const KlyModuleReport *kly_module_host_last_report(const KlyModuleHost *h) {
    return h->reports.len ? &h->reports.data[h->reports.len - 1] : NULL;
}

void kly_module_host_clear_reports(KlyModuleHost *h) {
    for (uint32_t i = 0; i < h->reports.len; ++i) report_free(&h->reports.data[i]);
    kly_vec_clear(&h->reports);
}

void kly_module_host_report_build_failure(KlyModuleHost *h, uint32_t id, const char *compiler_output,
                                          uint64_t build_ns) {
    const Module *m = host_module(h, id);
    KlyModuleReport r;
    report_init(&r, KLY_MODULE_EVENT_BUILD, m, NULL);
    r.ok = false;
    r.build_ns = build_ns;
    kly_sb_append_c(&r.error, "build failed");
    if (compiler_output) kly_sb_append_c(&r.compiler_output, compiler_output);
    report_push(h, &r);
}
