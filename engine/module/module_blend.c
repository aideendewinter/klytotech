/* Klytotech modules — .blend files through Blender, headless.
 *
 * The engine doesn't read .blend files itself: their format (SDNA, a
 * self-describing dump of Blender's in-memory structs) changes with every
 * Blender release and only Blender knows how to evaluate what it holds
 * (modifiers, drivers, constraints, NLA, geometry nodes). Instead a .blend
 * under assets/ is exported by Blender in the background,
 *
 *   blender --background --factory-startup FILE.blend
 *           --python-exit-code 1 --python tools/blender/blend_export.py -- OUT
 *
 * into <file>.blend.export/ next to it (a .glb of its meshes and
 * armatures, one .kanim per action), which the asset database and the
 * animation library then import like any other source. A stamp in that
 * folder keeps the .blend's size, mtime and content hash and the script's
 * hash: an unchanged file isn't exported again; a failure (no Blender) is
 * noted there too and reported once, until the file changes. */
#include "module_internal.h"

#include "kly/fs.h"
#include "kly/log.h"

#include <stdio.h>
#include <stdlib.h>

#define STAMP_NAME ".stamp" /* dot files: the asset database skips them */
#define STAMP_VERSION 1u

static bool ends_with(const char *s, const char *suffix) {
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && strcmp(s + n - m, suffix) == 0;
}

/* The export script: the option, $KLY_BLENDER_SCRIPT, the editor install's
 * share/klytotech/blender/blend_export.py, else
 * tools/blender/blend_export.py under the project, the working directory
 * or one of its three parents (an engine checkout). NULL if none. */
static char *find_script(const char *project, const char *opt) {
    const char *env = getenv("KLY_BLENDER_SCRIPT");
    if (opt && opt[0]) return kly_fs_exists(opt) ? kly_strdup(opt) : NULL;
    if (env && env[0]) return kly_fs_exists(env) ? kly_strdup(env) : NULL;
    char installed[1024];
    if (kly_module_install_path("share/klytotech/blender/blend_export.py", false, installed, sizeof installed))
        return kly_strdup(installed); /* the editor install's copy */
    const char *rel = "tools/blender/blend_export.py";
    KlyStrBuf p = { 0 };
    kly_path_join(&p, project, rel);
    if (kly_fs_exists(kly_sb_cstr(&p))) return p.data;
    const char *ups[4] = { "", "../", "../../", "../../../" };
    for (int i = 0; i < 4; i++) {
        kly_sb_clear(&p);
        kly_sb_appendf(&p, "%s%s", ups[i], rel);
        if (kly_fs_exists(kly_sb_cstr(&p))) return p.data;
    }
    kly_sb_free(&p);
    return NULL;
}

static const char *blender_exe(const KlyBlendExport *opt) {
    const char *env = getenv("KLY_BLENDER");
    if (opt && opt->blender && opt->blender[0]) return opt->blender;
    return env && env[0] ? env : "blender";
}

static uint64_t file_hash(const char *path, uint64_t *size) {
    size_t n = 0;
    char *data = kly_fs_read(path, &n);
    *size = n;
    uint64_t h = data ? kly_hash_bytes(data, n, 0x626c656e64ull) : 0;
    kly_free(data);
    return h;
}

/* stamp: "<version> <size> <mtime> <hash> <script hash>" */
static bool stamp_read(const char *path, uint64_t v[5]) {
    size_t n = 0;
    char *t = kly_fs_read(path, &n);
    if (!t) return false;
    unsigned long long a[5];
    bool ok = sscanf(t, "%llu %llu %llu %llx %llx", &a[0], &a[1], &a[2], &a[3], &a[4]) == 5;
    kly_free(t);
    for (int i = 0; ok && i < 5; i++) v[i] = a[i];
    return ok;
}

KlyBlendResult kly_module_export_blend(const char *blend_path, const char *out_dir, const KlyBlendExport *opt,
                                       const char *project_dir, KlyStrBuf *log) {
    char *script = find_script(project_dir ? project_dir : ".", opt ? opt->script : NULL);
    if (!script) {
        if (log) kly_sb_appendf(log, "%s: tools/blender/blend_export.py not found (set KLY_BLENDER_SCRIPT)\n", blend_path);
        return KLY_BLEND_FAILED;
    }
    uint64_t size = 0, ssize = 0, mtime = kly_fs_mtime(blend_path);
    uint64_t script_hash = file_hash(script, &ssize);
    KlyStrBuf sp = { 0 };
    kly_path_join(&sp, out_dir, STAMP_NAME);
    uint64_t st[5] = { 0 };
    bool have = stamp_read(kly_sb_cstr(&sp), st) && st[0] == STAMP_VERSION && st[4] == script_hash;
    uint64_t hash = 0;
    if (have && mtime && st[2] == mtime) {
        /* not touched since its export (else the content decides, below) */
        kly_sb_free(&sp);
        kly_free(script);
        return KLY_BLEND_UP_TO_DATE;
    }
    hash = file_hash(blend_path, &size);
    if (!hash && !size) {
        if (log) kly_sb_appendf(log, "%s: can't read it\n", blend_path);
        kly_sb_free(&sp);
        kly_free(script);
        return KLY_BLEND_FAILED;
    }
    if (have && st[3] == hash && st[1] == size) {
        /* touched, not changed: the stamp takes the new time */
        char text[160];
        int n = snprintf(text, sizeof text, "%u %llu %llu %llx %llx\n", STAMP_VERSION, (unsigned long long)size,
                         (unsigned long long)mtime, (unsigned long long)hash, (unsigned long long)script_hash);
        kly_fs_write(kly_sb_cstr(&sp), text, (size_t)n);
        kly_sb_free(&sp);
        kly_free(script);
        return KLY_BLEND_UP_TO_DATE;
    }
    /* failed before at this mtime (no Blender, a broken file): not again
     * until the file changes, reported once */
    KlyStrBuf fp = { 0 };
    kly_path_join(&fp, out_dir, ".failed");
    {
        size_t n = 0;
        char *t = kly_fs_read(kly_sb_cstr(&fp), &n);
        unsigned long long fm = 0, fs = 0;
        int fc = 0;
        bool same = t && sscanf(t, "%llu %llx %d", &fm, &fs, &fc) == 3 && fm == mtime && fs == script_hash;
        kly_free(t);
        if (same) {
            kly_sb_free(&fp);
            kly_sb_free(&sp);
            kly_free(script);
            return fc == KLY_BLEND_NO_BLENDER ? KLY_BLEND_NO_BLENDER : KLY_BLEND_FAILED;
        }
    }
    kly_fs_mkdirs(out_dir);
    const char *exe = blender_exe(opt);
    const char *argv[] = { exe, "--background", "--factory-startup", blend_path, "--python-exit-code", "1",
                           "--python", script, "--", out_dir, NULL };
    KlyStrBuf output = { 0 };
    int code = -1;
    KlyBlendResult r = KLY_BLEND_EXPORTED;
    KlyStrBuf mp = { 0 };
    kly_path_join(&mp, out_dir, ".manifest");
    remove(kly_sb_cstr(&mp));
    if (!kly_module_run_process(argv, &output, &code)) {
        if (log)
            kly_sb_appendf(log, "%s: Blender (%s) can't be started: install Blender 3.6+ or set KLY_BLENDER; the file's "
                                "meshes and actions aren't imported\n",
                           blend_path, exe);
        r = KLY_BLEND_NO_BLENDER;
    } else {
        size_t n = 0;
        char *manifest = kly_fs_read(kly_sb_cstr(&mp), &n);
        bool ok = code == 0 && manifest && strstr(manifest, "ok\n");
        kly_free(manifest);
        if (!ok) {
            if (log) kly_sb_appendf(log, "%s: Blender's export failed (exit %d):\n%s\n", blend_path, code, kly_sb_cstr(&output));
            r = code == 127 ? KLY_BLEND_NO_BLENDER : KLY_BLEND_FAILED;
        } else {
            char text[160];
            int tn = snprintf(text, sizeof text, "%u %llu %llu %llx %llx\n", STAMP_VERSION, (unsigned long long)size,
                              (unsigned long long)mtime, (unsigned long long)hash, (unsigned long long)script_hash);
            kly_fs_write(kly_sb_cstr(&sp), text, (size_t)tn);
        }
    }
    if (r != KLY_BLEND_EXPORTED) {
        char text[96];
        int tn = snprintf(text, sizeof text, "%llu %llx %d\n", (unsigned long long)mtime, (unsigned long long)script_hash,
                          (int)r);
        kly_fs_write(kly_sb_cstr(&fp), text, (size_t)tn);
    } else {
        remove(kly_sb_cstr(&fp));
    }
    kly_sb_free(&fp);
    kly_sb_free(&mp);
    kly_sb_free(&output);
    kly_sb_free(&sp);
    kly_free(script);
    return r;
}

static void scan(const char *dir, uint32_t depth, KlyPathList *out) {
    KlyPathList names = { 0 };
    if (depth > 32 || !kly_fs_list(dir, &names)) return;
    for (uint32_t i = 0; i < names.len; i++) {
        KlyStrBuf p = { 0 };
        kly_path_join(&p, dir, names.data[i]);
        if (kly_fs_is_dir(kly_sb_cstr(&p))) {
            if (!ends_with(names.data[i], ".blend.export")) scan(kly_sb_cstr(&p), depth + 1, out);
            kly_sb_free(&p);
        } else if (ends_with(names.data[i], ".blend")) {
            kly_vec_push(out, p.data);
        } else {
            kly_sb_free(&p);
        }
    }
    kly_fs_list_free(&names);
}

uint32_t kly_module_export_blends(const char *project_dir, const KlyBlendExport *opt, uint32_t *failed) {
    KlyStrBuf assets = { 0 };
    kly_path_join(&assets, project_dir, "assets");
    KlyPathList files = { 0 };
    scan(kly_sb_cstr(&assets), 0, &files);
    uint32_t exported = 0, bad = 0;
    for (uint32_t i = 0; i < files.len; i++) {
        KlyStrBuf out = { 0 }, log = { 0 };
        kly_sb_appendf(&out, "%s.export", files.data[i]);
        KlyBlendResult r = kly_module_export_blend(files.data[i], kly_sb_cstr(&out), opt, project_dir, &log);
        if (r == KLY_BLEND_EXPORTED) {
            exported++;
            kly_log_info("blend: exported %s", files.data[i]);
        } else if (r != KLY_BLEND_UP_TO_DATE) {
            bad++;
            if (log.len) kly_log_error("blend: %s", kly_sb_cstr(&log)); /* else reported when it first failed */
        }
        kly_sb_free(&out);
        kly_sb_free(&log);
    }
    kly_fs_list_free(&files);
    kly_sb_free(&assets);
    if (failed) *failed = bad;
    return exported;
}
