/* Klytotech modules — the toolchain and engine headers a host builds game
 * modules with, a project's module build, and compiler diagnostics. */
#include "module_internal.h"

#include <stdio.h>
#include <stdlib.h>

/* <exe dir>/../<rel>, if it exists. */
static bool beside_exe(const char *rel, bool dir, char *out, size_t cap) {
    char exe[768];
    if (!kly_module_self_exe(exe, sizeof exe)) return false;
    KlyStr prefix = kly_path_dirname(kly_path_dirname(kly_str(exe)));
    char cand[1024];
    snprintf(cand, sizeof cand, "%.*s/%s", KLY_STR_ARG(prefix), rel);
    if (dir ? !kly_fs_is_dir(cand) : !kly_fs_exists(cand)) return false;
    snprintf(out, cap, "%s", cand);
    return true;
}

bool kly_module_find_zig(char *out, size_t cap) {
    const char *env = getenv("ZIG");
    if (env && *env) {
        snprintf(out, cap, "%s", env);
        return true;
    }
#if defined(_WIN32)
    if (beside_exe("toolchain/zig/zig.exe", false, out, cap)) return true;
#else
    if (beside_exe("toolchain/zig/zig", false, out, cap)) return true;
#endif
    snprintf(out, cap, "zig");
    return false;
}

bool kly_module_find_include(char *out, size_t cap) {
    const char *env = getenv("KLY_INCLUDE_DIR");
    if (env && *env) {
        snprintf(out, cap, "%s", env);
        return true;
    }
    if (beside_exe("include", true, out, cap)) return true;
    if (cap) out[0] = 0;
    return false;
}

/* ---- a project's modules ---- */

static int str_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void module_sources(const char *project, const char *name, KlyArgv *sources, KlyArgv *headers) {
    KlyStrBuf dir = { 0 };
    kly_sb_appendf(&dir, "%s/src/%s", project, name);
    KlyPathList names = { 0 };
    if (kly_fs_is_dir(kly_sb_cstr(&dir)) && kly_fs_list(kly_sb_cstr(&dir), &names)) {
        kly_vec_foreach(char *, n, &names) {
            KlyStr ext = kly_path_extension(kly_str(*n));
            if (!kly_str_eq_c(ext, "c") && !kly_str_eq_c(ext, "h")) continue;
            KlyStrBuf p = { 0 };
            kly_path_join(&p, kly_sb_cstr(&dir), *n);
            kly_vec_push(kly_str_eq_c(ext, "c") ? sources : headers, kly_strdup(kly_sb_cstr(&p)));
            kly_sb_free(&p);
        }
    }
    kly_fs_list_free(&names);
    if (!sources->len) {
        kly_sb_clear(&dir);
        kly_sb_appendf(&dir, "%s/src/%s.c", project, name);
        if (kly_fs_exists(kly_sb_cstr(&dir))) kly_vec_push(sources, kly_strdup(kly_sb_cstr(&dir)));
    }
    kly_sb_free(&dir);
    if (sources->len > 1) qsort(sources->data, sources->len, sizeof(char *), str_cmp);
    if (headers->len > 1) qsort(headers->data, headers->len, sizeof(char *), str_cmp);
}

bool kly_module_project_build_init(KlyProjectModuleBuild *b, const char *project, const char *name,
                                   const char *compiler, const char *include) {
    memset(b, 0, sizeof *b);
    if (compiler && *compiler) snprintf(b->zig, sizeof b->zig, "%s", compiler);
    else kly_module_find_zig(b->zig, sizeof b->zig);
    if (include && *include) snprintf(b->include, sizeof b->include, "%s", include);
    else kly_module_find_include(b->include, sizeof b->include);
    module_sources(project, name, &b->sources, &b->headers);
    kly_sb_appendf(&b->out_dir, "%s/.klyto/bin", project);
    kly_sb_appendf(&b->src_dir, "%s/src", project);
    b->incs[0] = kly_sb_cstr(&b->src_dir);
    b->incs[1] = b->include;
    b->desc = (KlyBuildDesc){ .compiler = KLY_COMPILER_ZIG_CC, .compiler_path = b->zig, .name = name,
                              .out_dir = kly_sb_cstr(&b->out_dir), .sources = (const char *const *)b->sources.data,
                              .source_count = b->sources.len, .include_dirs = b->incs,
                              .include_dir_count = b->include[0] ? 2 : 1, .debug = true };
    return b->sources.len > 0;
}

void kly_module_project_build_free(KlyProjectModuleBuild *b) {
    kly_module_argv_free(&b->sources);
    kly_module_argv_free(&b->headers);
    kly_sb_free(&b->out_dir);
    kly_sb_free(&b->src_dir);
    memset(b, 0, sizeof *b);
}

/* ---- diagnostics ---- */

static bool digits(const char *s, const char *end, uint32_t *v) {
    if (s >= end) return false;
    uint32_t n = 0;
    for (const char *c = s; c < end; ++c) {
        if (*c < '0' || *c > '9') return false;
        n = n * 10u + (uint32_t)(*c - '0');
    }
    *v = n;
    return true;
}

static char *dup_n(const char *s, size_t n) {
    char *d = kly_alloc(n + 1);
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

/* "<sev>: message" at s; false if s doesn't start with a severity. */
static bool severity(const char *s, const char *end, KlyDiagSeverity *sev, const char **msg) {
    static const struct { const char *word; KlyDiagSeverity sev; } words[] = {
        { "fatal error: ", KLY_DIAG_ERROR }, { "error: ", KLY_DIAG_ERROR },
        { "warning: ", KLY_DIAG_WARNING }, { "note: ", KLY_DIAG_NOTE } };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(words); ++i) {
        size_t n = strlen(words[i].word);
        if ((size_t)(end - s) >= n && memcmp(s, words[i].word, n) == 0) {
            *sev = words[i].sev;
            *msg = s + n;
            return true;
        }
    }
    return false;
}

/* One line: "file:line:col: sev: msg", "file:line: sev: msg" or
 * "<tool>: sev: msg" / "sev: msg". */
static bool parse_line(const char *s, const char *end, KlyModuleDiagnostic *d) {
    memset(d, 0, sizeof *d);
    const char *msg;
    KlyDiagSeverity sev;
    /* a location: the first ":<digits>:" (skips a drive letter's colon) */
    for (const char *c = s + 1; c < end; ++c) {
        if (*c != ':') continue;
        const char *l0 = c + 1, *l1 = l0;
        while (l1 < end && *l1 >= '0' && *l1 <= '9') l1++;
        if (l1 == l0 || l1 >= end || *l1 != ':') continue;
        uint32_t line = 0, col = 0;
        if (!digits(l0, l1, &line)) continue;
        const char *rest = l1 + 1;
        const char *c0 = rest, *c1 = rest;
        while (c1 < end && *c1 >= '0' && *c1 <= '9') c1++;
        if (c1 > c0 && c1 < end && *c1 == ':' && digits(c0, c1, &col)) rest = c1 + 1;
        while (rest < end && *rest == ' ') rest++;
        if (!severity(rest, end, &sev, &msg)) return false;
        d->severity = sev;
        d->file = dup_n(s, (size_t)(c - s));
        d->line = line;
        d->column = col;
        d->message = dup_n(msg, (size_t)(end - msg));
        return true;
    }
    /* no location: "error: ..." or "ld.lld: error: ..." */
    const char *p = s;
    if (!severity(p, end, &sev, &msg)) {
        const char *colon = memchr(s, ':', (size_t)(end - s));
        if (!colon || memchr(s, ' ', (size_t)(colon - s))) return false;
        p = colon + 1;
        while (p < end && *p == ' ') p++;
        if (!severity(p, end, &sev, &msg)) return false;
    }
    d->severity = sev;
    d->file = dup_n("", 0);
    d->message = dup_n(msg, (size_t)(end - msg));
    return true;
}

uint32_t kly_module_parse_diagnostics(const char *out, KlyModuleDiagnostics *diags) {
    uint32_t n = 0;
    if (!out) return 0;
    for (const char *s = out; *s;) {
        const char *e = strchr(s, '\n');
        if (!e) e = s + strlen(s);
        const char *t = e;
        if (t > s && t[-1] == '\r') t--;
        KlyModuleDiagnostic d;
        if (t > s && parse_line(s, t, &d)) {
            kly_vec_push(diags, d);
            n++;
        }
        s = *e ? e + 1 : e;
    }
    return n;
}

void kly_module_diagnostics_free(KlyModuleDiagnostics *d) {
    kly_vec_foreach(KlyModuleDiagnostic, x, d) {
        kly_free(x->file);
        kly_free(x->message);
    }
    kly_vec_free(d);
}
