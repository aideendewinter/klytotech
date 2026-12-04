/* Klytotech modules — build runner: compiles module sources into a shared
 * library with zig cc or clang, as a child process. */
#include "module_internal.h"

#include "kly/thread.h"

#include <stdlib.h>

static void arg(KlyArgv *a, const char *s) { kly_vec_push(a, kly_strdup(s)); }

static void argf(KlyArgv *a, const char *prefix, const char *s) {
    KlyStrBuf sb = { 0 };
    kly_sb_append_c(&sb, prefix);
    kly_sb_append_c(&sb, s);
    kly_vec_push(a, sb.data); /* ownership moves into argv */
}

static const char *default_compiler(KlyCompiler c, char *buf, size_t cap) {
    if (c == KLY_COMPILER_ZIG_CC) {
        kly_module_find_zig(buf, cap);
        return buf;
    }
    const char *cc = getenv("CC");
    return cc && strstr(cc, "clang") ? cc : "clang";
}

/* The library extension of the build's target. */
static const char *lib_extension(const KlyBuildDesc *d) {
    if (d->compiler == KLY_COMPILER_ZIG_CC && d->target && d->target[0]) {
        if (strstr(d->target, "windows")) return ".dll";
        if (strstr(d->target, "macos")) return ".dylib";
        return ".so";
    }
    return kly_module_lib_extension();
}

void kly_module_build_argv(const KlyBuildDesc *d, const char *output_path, KlyArgv *a) {
    char zig[768];
    arg(a, d->compiler_path ? d->compiler_path : default_compiler(d->compiler, zig, sizeof zig));
    if (d->compiler == KLY_COMPILER_ZIG_CC) arg(a, "cc");
    if (d->compiler == KLY_COMPILER_ZIG_CC && d->target && d->target[0]) {
        arg(a, "-target");
        arg(a, d->target);
    }
    arg(a, "-shared");
    arg(a, "-fPIC");
    arg(a, "-std=c17");
    /* Only KLY_EXPORT symbols are visible, so generations never interpose. */
    arg(a, "-fvisibility=hidden");
    /* Same floating-point rules as the engine (docs/conventions.md). */
    arg(a, "-ffp-contract=off");
    arg(a, "-fno-fast-math");
    if (d->debug) {
        arg(a, "-O0");
        arg(a, "-g");
        /* Trap mode needs no sanitizer runtime, so the library loads into
         * any host. ASan needs the host's runtime: opt-in only. */
        arg(a, d->asan ? "-fsanitize=address,undefined" : "-fsanitize=undefined");
        arg(a, "-fsanitize-trap=undefined");
    } else {
        arg(a, "-O2");
    }
    for (uint32_t i = 0; i < d->include_dir_count; ++i) argf(a, "-I", d->include_dirs[i]);
    for (uint32_t i = 0; i < d->define_count; ++i) argf(a, "-D", d->defines[i]);
    for (uint32_t i = 0; i < d->extra_flag_count; ++i) arg(a, d->extra_flags[i]);
    for (uint32_t i = 0; i < d->source_count; ++i) arg(a, d->sources[i]);
    arg(a, "-o");
    arg(a, output_path);
    kly_vec_push(a, (char *)NULL);
}

void kly_module_argv_free(KlyArgv *a) {
    for (uint32_t i = 0; i < a->len; ++i) kly_free(a->data[i]);
    kly_vec_free(a);
}

void kly_module_build_result_free(KlyBuildResult *r) {
    kly_sb_free(&r->output_path);
    kly_sb_free(&r->command);
    kly_sb_free(&r->output);
}

bool kly_module_build(const KlyBuildDesc *d, uint32_t *build_number, KlyBuildResult *out) {
    KLY_CHECK(d && d->name && d->out_dir && build_number && out);
    memset(out, 0, sizeof *out);
    out->exit_code = -1;
    uint64_t t0 = kly_time_ns();
    if (!kly_fs_is_dir(d->out_dir) && !kly_fs_mkdirs(d->out_dir)) {
        kly_sb_appendf(&out->output, "cannot create output directory %s\n", d->out_dir);
        return false;
    }
    /* First unused number: never overwrite a library that may be mapped by
     * this or another process. */
    uint32_t n = *build_number;
    for (;; ++n) {
        kly_sb_clear(&out->output_path);
        kly_sb_appendf(&out->output_path, "%s/%s.%u%s", d->out_dir, d->name, n, lib_extension(d));
        if (!kly_fs_exists(kly_sb_cstr(&out->output_path))) break;
    }
    out->build_number = n;
    *build_number = n + 1;

    KlyArgv argv = { 0 };
    kly_module_build_argv(d, kly_sb_cstr(&out->output_path), &argv);
    for (uint32_t i = 0; argv.data[i]; ++i) {
        if (i) kly_sb_append_char(&out->command, ' ');
        kly_sb_append_c(&out->command, argv.data[i]);
    }
    bool started = kly_module_run_process((const char *const *)argv.data, &out->output, &out->exit_code);
    kly_module_argv_free(&argv);
    if (!started) {
        kly_sb_appendf(&out->output, "failed to start compiler: %s\n", kly_sb_cstr(&out->command));
        out->exit_code = -1;
    }
    out->ok = started && out->exit_code == 0 && kly_fs_exists(kly_sb_cstr(&out->output_path));
    if (started && out->exit_code == 127 && !out->output.len)
        kly_sb_appendf(&out->output, "compiler not found: %s\n", kly_sb_cstr(&out->command));
    out->duration_ns = kly_time_ns() - t0;
    return out->ok;
}
