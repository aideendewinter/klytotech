/* Shader graph modules -> SPIR-V with slangc: the material contract's
 * sources written next to the module, a cache keyed by the module, the
 * contract and the compiler flags, and slangc's machine-readable
 * diagnostics mapped back onto nodes. Tooling only: games load cooked
 * SPIR-V and never get here. */
#include "sg_internal.h"

#include "kly/fs.h"
#include "kly/module.h"
#include "kly/rhi.h"
#include "kly/thread.h"

#include <stdio.h>
#include <stdlib.h>

static const char *const g_contract[] = { "bindless", "render_common", "lighting", "kly_material", "material_entries" };
static const char *const g_entries[][2] = {
    { "vs_main", "vertex" },   { "fs_lit", "fragment" },      { "fs_basic", "fragment" },   { "fs_depth", "fragment" },
    { "fs_mask", "fragment" }, { "vs_velocity", "vertex" },   { "fs_velocity", "fragment" },
    { "vs_terrain_layer", "vertex" }, { "fs_terrain_surface", "fragment" }, { "cs_terrain_offset", "compute" },
    { "vs_foliage", "vertex" }, { "vs_foliage_velocity", "vertex" }, { "vs_bake", "vertex" }, { "fs_bake", "fragment" },
};
#define SLANGC_FLAGS "-target spirv -fvk-use-entrypoint-name -O2 -matrix-layout-column-major"

/* Process-wide state, guarded by a spin lock (cooks run on job threads). */
static atomic_flag g_lock = ATOMIC_FLAG_INIT;
static char g_cache_dir[1024];
static char g_slangc_checked[1024];
static int g_slangc_ok = -1;
static _Atomic uint32_t g_tmp_counter;

static void lock(void) {
    while (atomic_flag_test_and_set_explicit(&g_lock, memory_order_acquire)) {}
}
static void unlock(void) { atomic_flag_clear_explicit(&g_lock, memory_order_release); }

/* Looked up once per value of $KLY_SLANGC (tests set it at run time). */
const char *kly_shader_graph_slangc(void) {
    static char found[1024], env_seen[1024];
    static bool known;
    const char *e = getenv("KLY_SLANGC");
    lock();
    if (!known || strcmp(env_seen, e ? e : "") != 0) {
        kly_module_find_slangc(found, sizeof found);
        snprintf(env_seen, sizeof env_seen, "%s", e ? e : "");
        known = true;
    }
    unlock();
    return found;
}

bool kly_shader_graph_slangc_available(void) {
    const char *path = kly_shader_graph_slangc();
    lock();
    bool known = g_slangc_ok >= 0 && strcmp(g_slangc_checked, path) == 0;
    int ok = g_slangc_ok;
    unlock();
    if (known) return ok == 1;
    KlyStrBuf log = { 0 };
    int code = -1;
    const char *argv[] = { path, "-v", NULL };
    bool ran = kly_module_run_process(argv, &log, &code); // determinism: tooling, outside the simulation
    kly_sb_free(&log);
    lock();
    snprintf(g_slangc_checked, sizeof g_slangc_checked, "%s", path);
    g_slangc_ok = ran && code == 0;
    ok = g_slangc_ok;
    unlock();
    return ok == 1;
}

void kly_shader_graph_set_cache_dir(const char *dir) {
    lock();
    snprintf(g_cache_dir, sizeof g_cache_dir, "%s", dir ? dir : "");
    unlock();
}

static void default_cache_dir(char *out, size_t cap) {
    const char *t = getenv("TMPDIR");
#if defined(_WIN32)
    if (!t) t = getenv("TEMP");
#endif
    snprintf(out, cap, "%s/klyto-shaders", t && *t ? t : "/tmp");
}

const char *kly_shader_graph_cache_dir(void) {
    static _Thread_local char dir[1024];
    lock();
    snprintf(dir, sizeof dir, "%s", g_cache_dir);
    unlock();
    if (!dir[0]) default_cache_dir(dir, sizeof dir);
    return dir;
}

/* The project's shipped shader cache (committed with the project). */
static char g_ship_dir[1024];

void kly_shader_graph_set_shipped_dir(const char *dir) {
    lock();
    snprintf(g_ship_dir, sizeof g_ship_dir, "%s", dir ? dir : "");
    unlock();
}

const char *kly_shader_graph_shipped_dir(void) { return g_ship_dir[0] ? g_ship_dir : NULL; }

static bool copy_file(const char *from, const char *to) {
    size_t n = 0;
    char *bytes = kly_fs_read(from, &n);
    if (!bytes) return false;
    char tmp[1240];
    snprintf(tmp, sizeof tmp, "%s.%u.tmp", to, atomic_fetch_add(&g_tmp_counter, 1));
    bool ok = kly_fs_write(tmp, bytes, n) && kly_fs_rename(tmp, to);
    if (!ok) kly_fs_remove(tmp);
    kly_free(bytes);
    return ok;
}

bool kly_shader_graph_cached(const char *source, const KlyShaderCompileDesc *desc) {
    if (!source) return false;
    uint64_t key = kly_shader_graph_cache_key(source);
    char path[1200];
    snprintf(path, sizeof path, "%s/%016llx.spv", desc && desc->cache_dir ? desc->cache_dir : kly_shader_graph_cache_dir(),
             (unsigned long long)key);
    if (kly_fs_exists(path)) return true;
    char ship[1024];
    lock();
    snprintf(ship, sizeof ship, "%s", g_ship_dir);
    unlock();
    if (!ship[0]) return false;
    snprintf(path, sizeof path, "%s/%016llx.spv", ship, (unsigned long long)key);
    return kly_fs_exists(path);
}

uint64_t sg_contract_hash(void) {
    uint64_t h = 0x6b6d6174636f6eull;
    for (size_t i = 0; i < KLY_ARRAY_COUNT(g_contract); i++) {
        size_t n = 0;
        const char *s = kly_shader_source(g_contract[i], &n);
        h = kly_hash_bytes(s ? s : "", s ? n : 0, kly_hash_combine(h, kly_hash_cstr(g_contract[i])));
    }
    return h;
}

uint64_t kly_shader_graph_cache_key(const char *source) {
    uint64_t h = kly_hash_bytes(source, strlen(source), sg_contract_hash());
    for (size_t i = 0; i < KLY_ARRAY_COUNT(g_entries); i++) h = kly_hash_combine(h, kly_hash_cstr(g_entries[i][0]));
    return kly_hash_combine(h, kly_hash_cstr(SLANGC_FLAGS));
}

bool sg_write_contract(const char *dir) {
    if (!kly_fs_mkdirs(dir)) return false;
    bool ok = true;
    lock();
    for (size_t i = 0; i < KLY_ARRAY_COUNT(g_contract) && ok; i++) {
        size_t n = 0;
        const char *s = kly_shader_source(g_contract[i], &n);
        if (!s) {
            kly_log_error("shader graph: the engine has no embedded %s.slang", g_contract[i]);
            ok = false;
            break;
        }
        char path[1200];
        snprintf(path, sizeof path, "%s/%s.slang", dir, g_contract[i]);
        size_t have_n = 0;
        char *have = kly_fs_read(path, &have_n);
        bool same = have && have_n == n && memcmp(have, s, n) == 0;
        kly_free(have);
        if (same) continue;
        char tmp[1240];
        snprintf(tmp, sizeof tmp, "%s.%u.tmp", path, atomic_fetch_add(&g_tmp_counter, 1));
        ok = kly_fs_write(tmp, s, n) && kly_fs_rename(tmp, path);
    }
    unlock();
    return ok;
}

/* ---- diagnostics ---- */

static void report_at(const KlyGraph *root, KlyGraphId sub, KlyGraphId node, KlyGraphSeverity sev, KlyGraphDiagList *diags,
                      const char *msg) {
    const KlyGraph *g = sub ? kly_graph_subgraph((KlyGraph *)root, sub) : root;
    if (!g) g = root, node = 0;
    kly_graph_report(diags, g, node, sev, "%s", msg);
}

/* One row of slangc's machine-readable output: code, severity, file,
 * line, column, end line, end column, message (tab separated). */
typedef struct DiagRow {
    char buf[1024];
    char *f[8];
    bool ok;
} DiagRow;

static const char *next_row(const char *p, DiagRow *r) {
    const char *eol = strchr(p, '\n');
    size_t len = eol ? (size_t)(eol - p) : strlen(p);
    snprintf(r->buf, sizeof r->buf, "%.*s", (int)KLY_MIN(len, sizeof r->buf - 1), p);
    uint32_t nf = 0;
    for (char *s = r->buf; nf < 8;) {
        r->f[nf++] = s;
        char *tab = strchr(s, '\t');
        if (!tab) break;
        *tab = 0;
        s = tab + 1;
    }
    size_t l = nf ? strlen(r->f[nf - 1]) : 0;
    if (l && r->f[nf - 1][l - 1] == '\r') r->f[nf - 1][l - 1] = 0;
    r->ok = nf == 8;
    return p + len + (eol ? 1 : 0);
}

void sg_map_diagnostics(const KlyGraph *g, const KlyShaderGraphLineList *lines, const char *log, KlyGraphDiagList *diags) {
    uint32_t mapped = 0, errors = 0;
    const char *p = log ? log : "";
    DiagRow row, peek;
    while (*p) {
        p = next_row(p, &row);
        if (!row.ok) continue;
        char **f = row.f;
        bool err = strcmp(f[1], "error") == 0, warn = strcmp(f[1], "warning") == 0;
        if (!err && !warn) continue;
        /* the span row that follows names the culprit ("undefined identifier 'x'") */
        if (*p) {
            const char *q = next_row(p, &peek);
            if (peek.ok && strcmp(peek.f[1], "span") == 0 && strcmp(peek.f[0], f[0]) == 0 && peek.f[7][0]) {
                f[7] = peek.f[7];
                p = q;
            }
        }
        errors += err;
        uint32_t line = (uint32_t)strtoul(f[3], NULL, 10);
        KlyGraphSeverity sev = err ? KLY_GRAPH_ERROR : KLY_GRAPH_WARNING;
        char msg[160];
        unsigned sub = 0, node = 0;
        if (sscanf(f[2], "sgnode-%u-%u", &sub, &node) == 2) {
            snprintf(msg, sizeof msg, "Slang (code line %u): %s", line, f[7]);
            report_at(g, sub, node, sev, diags, msg);
            mapped++;
            continue;
        }
        if (strcmp(f[2], "sg-graph") == 0) {
            const KlyShaderGraphLine *hit = NULL;
            kly_vec_foreach(const KlyShaderGraphLine, l, lines) if (l->line == line) hit = l;
            snprintf(msg, sizeof msg, "Slang: %s", f[7]);
            if (hit) report_at(g, hit->subgraph, hit->node, sev, diags, msg);
            else kly_graph_report(diags, g, 0, sev, "Slang (generated line %u): %s", line, f[7]);
            mapped++;
            continue;
        }
        if (!err) continue; /* warnings in the contract are not the graph's */
        const char *base = strrchr(f[2], '/');
        kly_graph_report(diags, g, 0, sev, "Slang (%s:%u): %s", base ? base + 1 : f[2], line, f[7]);
        mapped++;
    }
    if (!mapped && log && log[0] && !errors) {
        /* unstructured output (another slangc): the first line */
        const char *eol = strchr(log, '\n');
        kly_graph_report(diags, g, 0, KLY_GRAPH_ERROR, "slangc: %.*s", (int)KLY_MIN(eol ? (size_t)(eol - log) : strlen(log), 140u),
                         log);
    }
}

/* ---- compile ---- */

bool kly_shader_graph_compile_spirv(KlyShaderGraphOutput *out, const KlyShaderCompileDesc *desc, KlyStrBuf *log) {
    if (!out->source) return false;
    kly_free(out->data.spirv);
    out->data.spirv = NULL;
    out->data.spirv_size = 0;
    const char *slangc = desc && desc->slangc ? desc->slangc : kly_shader_graph_slangc();
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", desc && desc->cache_dir ? desc->cache_dir : kly_shader_graph_cache_dir());
    uint64_t key = kly_shader_graph_cache_key(out->source);
    char spv[1200], src[1200], inc[1200], tmp[1240], sgdir[1100];
    snprintf(sgdir, sizeof sgdir, "%s/sg", dir);
    snprintf(spv, sizeof spv, "%s/%016llx.spv", dir, (unsigned long long)key);
    char ship[1024], shipped[1200];
    lock();
    snprintf(ship, sizeof ship, "%s", g_ship_dir);
    unlock();
    shipped[0] = 0;
    if (ship[0]) snprintf(shipped, sizeof shipped, "%s/%016llx.spv", ship, (unsigned long long)key);
    /* the shipped cache first: a project copied without .klyto never runs slangc */
    if (!kly_fs_exists(spv) && shipped[0] && kly_fs_exists(shipped)) {
        if (!kly_fs_mkdirs(dir) || !copy_file(shipped, spv)) snprintf(spv, sizeof spv, "%s", shipped);
    }
    if (!kly_fs_exists(spv)) {
        if (!sg_write_contract(sgdir)) {
            KlyGraphDiag d = { .severity = KLY_GRAPH_ERROR };
            snprintf(d.msg, sizeof d.msg, "cannot write the material contract to %.100s", sgdir);
            kly_vec_push(&out->diags, d);
            return false;
        }
        snprintf(src, sizeof src, "%s/%016llx.slang", sgdir, (unsigned long long)key);
        snprintf(inc, sizeof inc, "-I%s", sgdir);
        snprintf(tmp, sizeof tmp, "%s.%u.tmp", spv, atomic_fetch_add(&g_tmp_counter, 1));
        if (!kly_fs_write(src, out->source, strlen(out->source))) return false;
        const char *argv[16 + 4 * KLY_ARRAY_COUNT(g_entries)];
        uint32_t n = 0;
        argv[n++] = slangc;
        argv[n++] = src;
        argv[n++] = "-target";
        argv[n++] = "spirv";
        for (size_t i = 0; i < KLY_ARRAY_COUNT(g_entries); i++) {
            argv[n++] = "-entry";
            argv[n++] = g_entries[i][0];
            argv[n++] = "-stage";
            argv[n++] = g_entries[i][1];
        }
        argv[n++] = "-fvk-use-entrypoint-name";
        argv[n++] = "-O2";
        argv[n++] = "-matrix-layout-column-major";
        argv[n++] = "-enable-machine-readable-diagnostics";
        argv[n++] = inc;
        argv[n++] = "-o";
        argv[n++] = tmp;
        argv[n] = NULL;
        KlyStrBuf output = { 0 };
        int code = -1;
        bool ran = kly_module_run_process(argv, &output, &code); // determinism: tooling, outside the simulation
        if (log) kly_sb_append(log, kly_sb_str(&output));
        bool ok = ran && code == 0 && kly_fs_rename(tmp, spv);
        if (!ok) {
            kly_fs_remove(tmp);
            KlyGraphDiag d = { .severity = KLY_GRAPH_ERROR };
            if (!ran) snprintf(d.msg, sizeof d.msg, "cannot run slangc (%s); set KLY_SLANGC", slangc);
            else if (!log) snprintf(d.msg, sizeof d.msg, "slangc failed: %.120s", kly_sb_cstr(&output));
            if (d.msg[0]) kly_vec_push(&out->diags, d);
        }
        kly_sb_free(&output);
        if (!ok) return false;
        /* and into the shipped cache, so the project carries it */
        if (shipped[0] && !kly_fs_exists(shipped) && kly_fs_mkdirs(ship)) copy_file(spv, shipped);
    }
    size_t size = 0;
    char *code = kly_fs_read(spv, &size);
    if (!code || size < 20 || size % 4) {
        kly_free(code);
        return false;
    }
    out->data.spirv = (uint32_t *)(void *)code;
    out->data.spirv_size = size;
    return true;
}

bool kly_shader_graph_build(const KlyGraph *g, const KlyShaderCompileDesc *desc, KlyShaderGraphOutput *out) {
    if (!kly_shader_graph_generate(g, out)) return false;
    KlyStrBuf log = { 0 };
    bool ok = kly_shader_graph_compile_spirv(out, desc, &log);
    if (!ok) {
        sg_map_diagnostics(g, &out->lines, kly_sb_cstr(&log), &out->diags);
        bool any = false;
        kly_vec_foreach(KlyGraphDiag, d, &out->diags) any = any || d->severity == KLY_GRAPH_ERROR;
        if (!any) kly_graph_report(&out->diags, g, 0, KLY_GRAPH_ERROR, "slangc failed");
    }
    kly_sb_free(&log);
    return ok;
}

void kly_shader_graph_map_errors(const KlyGraph *g, KlyShaderGraphOutput *out, const char *log) {
    sg_map_diagnostics(g, &out->lines, log, &out->diags);
}

/* ---- background compiles ---- */

static _Atomic int g_cook_compiles = 1;

void kly_shader_graph_set_cook_compiles(bool on) { atomic_store(&g_cook_compiles, on ? 1 : 0); }
bool kly_shader_graph_cook_compiles(void) { return atomic_load(&g_cook_compiles) != 0; }

struct KlyShaderCompileJob {
    KlyShaderGraphOutput out;
    char slangc[1024], cache[1024];
    KlyStrBuf log;
    KlyThread thread;
    bool threaded, ok;
    _Atomic int done;
};

static void job_main(void *arg) {
    KlyShaderCompileJob *j = arg;
    KlyShaderCompileDesc d = { j->slangc[0] ? j->slangc : NULL, j->cache[0] ? j->cache : NULL };
    j->ok = kly_shader_graph_compile_spirv(&j->out, &d, &j->log);
    atomic_store(&j->done, 1);
}

KlyShaderCompileJob *kly_shader_graph_compile_start(const char *source, const KlyShaderCompileDesc *desc) {
    if (!source) return NULL;
    KlyShaderCompileJob *j = KLY_NEW(KlyShaderCompileJob);
    j->out.source = kly_strdup(source);
    snprintf(j->slangc, sizeof j->slangc, "%s", desc && desc->slangc ? desc->slangc : "");
    /* the directory now (the process-wide one may change before the thread reads it) */
    snprintf(j->cache, sizeof j->cache, "%s", desc && desc->cache_dir ? desc->cache_dir : kly_shader_graph_cache_dir());
    j->threaded = kly_thread_start(&j->thread, "shader compile", job_main, j, KLY_THREAD_PRIORITY_LOW);
    if (!j->threaded) job_main(j); /* no threads: inline */
    return j;
}

bool kly_shader_graph_compile_done(const KlyShaderCompileJob *j) { return !j || atomic_load(&j->done) != 0; }

bool kly_shader_graph_compile_finish(KlyShaderCompileJob *j, uint32_t **spirv, size_t *spirv_size, KlyStrBuf *log) {
    if (spirv) *spirv = NULL;
    if (spirv_size) *spirv_size = 0;
    if (!j) return false;
    if (j->threaded) kly_thread_join(&j->thread);
    bool ok = j->ok;
    if (ok && spirv) { /* handed over */
        *spirv = j->out.data.spirv;
        if (spirv_size) *spirv_size = j->out.data.spirv_size;
        j->out.data.spirv = NULL;
        j->out.data.spirv_size = 0;
    }
    if (log) kly_sb_append(log, kly_sb_str(&j->log));
    kly_sb_free(&j->log);
    kly_shader_graph_output_free(&j->out);
    kly_free(j);
    return ok;
}
