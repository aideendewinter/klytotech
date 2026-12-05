/* Klytotech modules — the toolchain and engine headers a host builds game
 * modules with, a project's module build, and compiler diagnostics. */
#include "module_internal.h"

#include <stdio.h>
#include <stdlib.h>

bool kly_module_install_path(const char *rel, bool dir, char *out, size_t cap) {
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
    if (kly_module_install_path("toolchain/zig/zig.exe", false, out, cap)) return true;
#else
    if (kly_module_install_path("toolchain/zig/zig", false, out, cap)) return true;
#endif
    snprintf(out, cap, "zig");
    return false;
}

bool kly_module_find_slangc(char *out, size_t cap) {
    const char *env = getenv("KLY_SLANGC");
    if (env && *env) {
        snprintf(out, cap, "%s", env);
        return true;
    }
#if defined(_WIN32)
    if (kly_module_install_path("toolchain/slang/bin/slangc.exe", false, out, cap)) return true;
#else
    if (kly_module_install_path("toolchain/slang/bin/slangc", false, out, cap)) return true;
#endif
    snprintf(out, cap, "slangc");
    return false;
}

bool kly_module_find_include(char *out, size_t cap) {
    const char *env = getenv("KLY_INCLUDE_DIR");
    if (env && *env) {
        snprintf(out, cap, "%s", env);
        return true;
    }
    if (kly_module_install_path("include", true, out, cap)) return true;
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

/* ---- scripts ---- */

static char *sb_take(KlyStrBuf *sb) {
    char *s = kly_strdup(kly_sb_cstr(sb));
    kly_sb_free(sb);
    return s;
}

/* <project>/scripts/ *.c and *.h, sorted. */
static void script_files(const char *project, KlyArgv *sources, KlyArgv *headers) {
    KlyStrBuf dir = { 0 };
    kly_sb_appendf(&dir, "%s/scripts", project);
    KlyPathList names = { 0 };
    if (kly_fs_is_dir(kly_sb_cstr(&dir)) && kly_fs_list(kly_sb_cstr(&dir), &names)) {
        kly_vec_foreach(char *, n, &names) {
            KlyStr ext = kly_path_extension(kly_str(*n));
            bool c = kly_str_eq_c(ext, "c");
            if (!c && !kly_str_eq_c(ext, "h")) continue;
            if (!c && !headers) continue;
            KlyStrBuf p = { 0 };
            kly_path_join(&p, kly_sb_cstr(&dir), *n);
            kly_vec_push(c ? sources : headers, kly_strdup(kly_sb_cstr(&p)));
            kly_sb_free(&p);
        }
    }
    kly_fs_list_free(&names);
    kly_sb_free(&dir);
    if (sources->len > 1) qsort(sources->data, sources->len, sizeof(char *), str_cmp);
    if (headers && headers->len > 1) qsort(headers->data, headers->len, sizeof(char *), str_cmp);
}

static bool ident_start(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool ident_char(char c) { return ident_start(c) || (c >= '0' && c <= '9'); }

/* KLY_SCRIPT(Name or KLY_SCRIPT_DEFINE(Name at the start of a line (after blanks). */
static void scan_scripts(const char *text, KlyPathList *names) {
    static const char kw[] = "KLY_SCRIPT";
    for (const char *line = text; line && *line;) {
        const char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (strncmp(s, kw, sizeof kw - 1) == 0) {
            const char *p = s + sizeof kw - 1;
            if (strncmp(p, "_DEFINE", 7) == 0) p += 7; /* KLY_SCRIPT_DEFINE: its type is in a header */
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '(') {
                p++;
                while (*p == ' ' || *p == '\t') p++;
                const char *n0 = p;
                while (ident_char(*p)) p++;
                if (p > n0 && ident_start(*n0)) {
                    char name[128];
                    snprintf(name, sizeof name, "%.*s", (int)(p - n0), n0);
                    kly_vec_push(names, kly_strdup(name));
                }
            }
        }
        line = strchr(line, '\n');
        if (line) line++;
    }
}

bool kly_module_project_has_scripts(const char *project) {
    if (!project) return false;
    KlyArgv src = { 0 };
    script_files(project, &src, NULL);
    bool any = src.len > 0;
    kly_module_argv_free(&src);
    return any;
}

static uint32_t names_of(const KlyArgv *sources, KlyPathList *names) {
    uint32_t n0 = names->len;
    for (uint32_t i = 0; i < sources->len; i++) {
        char *text = kly_fs_read(sources->data[i], NULL);
        if (text) scan_scripts(text, names);
        kly_free(text);
    }
    return names->len - n0;
}

uint32_t kly_module_project_script_names(const char *project, KlyPathList *names) {
    KlyArgv src = { 0 };
    script_files(project, &src, NULL);
    uint32_t n = names_of(&src, names);
    kly_module_argv_free(&src);
    return n;
}

/* The glue: registers every script the sources declare. */
static void write_glue(const char *project, const KlyArgv *sources, KlyStrBuf *path) {
    KlyPathList names = { 0 };
    names_of(sources, &names);
    KlyStrBuf g = { 0 };
    kly_sb_append_c(&g, "/* Generated from scripts/ (kly/script.h) at every build: don't edit. */\n"
                        "#include \"kly/script.h\"\n\n");
    kly_vec_foreach(char *, n, &names) kly_sb_appendf(&g, "extern const KlyScriptDef %s__kly_script;\n", *n);
    kly_sb_append_c(&g, "\nstatic const KlyScriptDef *const kly_scripts_[] = {\n");
    kly_vec_foreach(char *, n, &names) kly_sb_appendf(&g, "    &%s__kly_script,\n", *n);
    if (!names.len) kly_sb_append_c(&g, "    NULL,\n");
    kly_sb_append_c(&g, "};\n\nKLY_SCRIPTS_MODULE_DEFINE(kly_scripts_)\n");
    kly_fs_list_free(&names);
    KlyStrBuf dir = { 0 };
    kly_sb_appendf(&dir, "%s/.klyto/gen", project);
    kly_fs_mkdirs(kly_sb_cstr(&dir));
    kly_sb_appendf(path, "%s/scripts_module.c", kly_sb_cstr(&dir));
    size_t n = 0;
    char *old = kly_fs_read(kly_sb_cstr(path), &n);
    if (!old || n != g.len || memcmp(old, g.data, n) != 0) kly_fs_write(kly_sb_cstr(path), g.data, g.len);
    kly_free(old);
    kly_sb_free(&dir);
    kly_sb_free(&g);
}

bool kly_module_script_name_valid(const char *name) {
    if (!name || !ident_start(name[0])) return false;
    size_t n = 0;
    for (const char *c = name; *c; c++, n++)
        if (!ident_char(*c)) return false;
    if (n > 60) return false;
    static const char *reserved[] = { "auto", "break", "case", "char", "const", "continue", "default", "do",
                                      "double", "else", "enum", "extern", "float", "for", "goto", "if", "inline",
                                      "int", "long", "register", "restrict", "return", "short", "signed",
                                      "sizeof", "static", "struct", "switch", "typedef", "union", "unsigned",
                                      "void", "volatile", "while", "bool", "true", "false" };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(reserved); i++)
        if (strcmp(name, reserved[i]) == 0) return false;
    return strncmp(name, "Kly", 3) != 0 && strncmp(name, "kly", 3) != 0;
}

char *kly_module_script_template(const char *n) {
    KlyStrBuf s = { 0 };
    kly_sb_appendf(&s,
        "/* %s: a component script (kly/script.h). Fields are what the Inspector\n"
        " * shows and zone files save; delete the callbacks you don't need (from\n"
        " * the KLY_SCRIPT list too). */\n"
        "#include \"kly/script.h\"\n"
        "\n"
        "#define %s_FIELDS(F)                                    \\\n"
        "    F(float, speed, KLY_RANGE(0, 100) KLY_UNITS(\"m/s\")) \\\n"
        "    F(bool, verbose, KLY_NONE)\n"
        "KLY_SCRIPT(%s, %s_FIELDS, on_start, on_update, on_late_update, on_destroy,\n"
        "           on_trigger_enter, on_trigger_exit, on_collision_enter)\n"
        "KLY_DEFAULTS(%s, .speed = 1)\n"
        "\n"
        "/* Once, before its first update. */\n"
        "static void %s_on_start(KlyScript *s, %s *self) {\n"
        "    if (self->verbose) kly_print(s, \"started on %%s\", kly_name(s, kly_self(s)));\n"
        "}\n"
        "\n"
        "/* Every tick (s->dt seconds). */\n"
        "static void %s_on_update(KlyScript *s, %s *self, float dt) {\n"
        "    (void)s, (void)self, (void)dt;\n"
        "}\n"
        "\n"
        "/* Every tick, after every script's on_update. */\n"
        "static void %s_on_late_update(KlyScript *s, %s *self, float dt) {\n"
        "    (void)s, (void)self, (void)dt;\n"
        "}\n"
        "\n"
        "/* The component or its entity goes away. */\n"
        "static void %s_on_destroy(KlyScript *s, %s *self) {\n"
        "    (void)s, (void)self;\n"
        "}\n"
        "\n"
        "/* A sensor (trigger) collider started / stopped touching this entity. */\n"
        "static void %s_on_trigger_enter(KlyScript *s, %s *self, KlyEntity other) {\n"
        "    if (self->verbose) kly_print(s, \"%%s entered\", kly_name(s, other));\n"
        "}\n"
        "\n"
        "static void %s_on_trigger_exit(KlyScript *s, %s *self, KlyEntity other) {\n"
        "    (void)s, (void)self, (void)other;\n"
        "}\n"
        "\n"
        "/* A solid body started touching this entity. */\n"
        "static void %s_on_collision_enter(KlyScript *s, %s *self, const KlyCollision *c) {\n"
        "    (void)s, (void)self, (void)c;\n"
        "}\n",
        n, n, n, n, n, n, n, n, n, n, n, n, n, n, n, n, n, n, n);
    return sb_take(&s);
}

bool kly_module_project_build_init(KlyProjectModuleBuild *b, const char *project, const char *name,
                                   const char *compiler, const char *include) {
    memset(b, 0, sizeof *b);
    if (compiler && *compiler) snprintf(b->zig, sizeof b->zig, "%s", compiler);
    else kly_module_find_zig(b->zig, sizeof b->zig);
    if (include && *include) snprintf(b->include, sizeof b->include, "%s", include);
    else kly_module_find_include(b->include, sizeof b->include);
    kly_sb_appendf(&b->out_dir, "%s/.klyto/bin", project);
    kly_sb_appendf(&b->src_dir, "%s/src", project);
    uint32_t ninc = 0;
    if (strcmp(name, KLY_SCRIPTS_MODULE) == 0) {
        script_files(project, &b->sources, &b->headers);
        kly_sb_appendf(&b->scripts_dir, "%s/scripts", project);
        if (b->sources.len) {
            KlyStrBuf glue = { 0 };
            write_glue(project, &b->sources, &glue);
            kly_vec_push(&b->sources, sb_take(&glue));
        }
        kly_vec_push(&b->headers, kly_strdup(kly_sb_cstr(&b->scripts_dir))); /* files added or removed */
        b->incs[ninc++] = kly_sb_cstr(&b->scripts_dir);
    } else {
        module_sources(project, name, &b->sources, &b->headers);
    }
    b->incs[ninc++] = kly_sb_cstr(&b->src_dir);
    if (b->include[0]) b->incs[ninc++] = b->include;
    b->desc = (KlyBuildDesc){ .compiler = KLY_COMPILER_ZIG_CC, .compiler_path = b->zig, .name = name,
                              .out_dir = kly_sb_cstr(&b->out_dir), .sources = (const char *const *)b->sources.data,
                              .source_count = b->sources.len, .include_dirs = b->incs,
                              .include_dir_count = ninc, .debug = true };
    return b->sources.len > 0;
}

void kly_module_project_build_free(KlyProjectModuleBuild *b) {
    kly_module_argv_free(&b->sources);
    kly_module_argv_free(&b->headers);
    kly_sb_free(&b->out_dir);
    kly_sb_free(&b->src_dir);
    kly_sb_free(&b->scripts_dir);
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
