/* klyto-charbase: compiles the character creator's base files from the
 * MakeHuman assets.
 *
 *   klyto-charbase <out-dir> --mh DIR --faceunits DIR --system DIR
 *                  [--emit-proxy-table FILE]
 *   klyto-charbase --base DIR --emit-proxy-table FILE
 *
 * Writes <out-dir>/humanoid.kcbase (KCB2: mesh, UVs, skeleton, skin and
 * the core targets), humanoid_anatomy.kcbase (KCA2: the anatomy targets,
 * read by games only when a body needs them) and humanoid_young.kcbase
 * (KCY2: the baby-age corners, read only when young ages are on); see
 * docs/character-formats.md. The files are compiled at build time (`zig
 * build charbase`), never committed; the same packages give the same bytes
 * on every platform.
 *
 * --emit-proxy-table writes the stand-ins' rest table
 * (engine/character/char_proxy_rest.inc, committed) from the base just
 * compiled, or from the base files in --base DIR. */
#include "kly/character.h"
#include "kly/fs.h"
#include "kly/mem.h"
#include "character/build/mh_build.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int usage(void) {
    fprintf(stderr, "usage: klyto-charbase <out-dir> --mh DIR --faceunits DIR --system DIR [--emit-proxy-table FILE]\n"
                    "       klyto-charbase --base DIR --emit-proxy-table FILE\n");
    return 2;
}

static bool write_to(const char *dir, const char *name, const KlyCharBytes *bytes) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, dir, name);
    bool ok = kly_fs_write(kly_sb_cstr(&p), bytes->data, bytes->len);
    if (!ok) fprintf(stderr, "klyto-charbase: cannot write %s\n", kly_sb_cstr(&p));
    kly_sb_free(&p);
    return ok;
}

static bool build_mh(const MhBuildDesc *d, const char *out) {
    KlyCharBytes core = { 0 }, anat = { 0 }, young = { 0 };
    char err[512];
    bool ok = mh_build_files(d, &core, &anat, &young, err, sizeof err);
    if (!ok) fprintf(stderr, "klyto-charbase: %s\n", err);
    ok = ok && write_to(out, kly_char_base_file_names[0], &core) && write_to(out, kly_char_base_file_names[1], &anat) &&
         write_to(out, kly_char_base_file_names[2], &young);
    if (ok) {
        /* read back, as the engine will */
        CharBase *b = char_base2_load(core.data, core.len);
        if (b && char_base2_load_extra(b, anat.data, anat.len) && char_base2_load_extra(b, young.data, young.len)) {
            printf("klyto-charbase: %u + %u vertices, %u quads, %u + %u + %u targets, %u + %u + %u bytes, hash %016llx -> %s\n",
                   b->nv, b->nh, b->nf, b->nt, b->nt_anatomy, b->nt_young, core.len, anat.len, young.len,
                   (unsigned long long)b->hash, out);
        } else {
            fprintf(stderr, "klyto-charbase: the base does not read back\n");
            ok = false;
        }
        if (b) kly_char_base_free((KlyCharBase *)b);
    }
    kly_vec_free(&core);
    kly_vec_free(&anat);
    kly_vec_free(&young);
    return ok;
}

static bool emit_proxy_table(const char *base_dir, const char *file) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, base_dir, kly_char_base_file_names[0]);
    CharBase *b = (CharBase *)kly_char_base_read(kly_sb_cstr(&p));
    if (!b) fprintf(stderr, "klyto-charbase: cannot read %s\n", kly_sb_cstr(&p));
    kly_sb_free(&p);
    if (!b) return false;
    CharProxyRest *r = kly_alloc(sizeof *r);
    char_proxy_rest_compute(b, r);
    KlyStrBuf text = { 0 };
    char_proxy_rest_emit(r, &text);
    bool ok = kly_fs_write(file, text.data, text.len);
    if (!ok) fprintf(stderr, "klyto-charbase: cannot write %s\n", file);
    else printf("klyto-charbase: stand-in table -> %s\n", file);
    kly_sb_free(&text);
    kly_free(r);
    kly_char_base_free((KlyCharBase *)b);
    return ok;
}

int main(int argc, char **argv) {
    const char *out = NULL, *base = NULL, *proxy = NULL;
    MhBuildDesc mh = { 0 };
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--mh") == 0 && i + 1 < argc) mh.mh = argv[++i];
        else if (strcmp(argv[i], "--faceunits") == 0 && i + 1 < argc) mh.faceunits = argv[++i];
        else if (strcmp(argv[i], "--system") == 0 && i + 1 < argc) mh.system = argv[++i];
        else if (strcmp(argv[i], "--base") == 0 && i + 1 < argc) base = argv[++i];
        else if (strcmp(argv[i], "--emit-proxy-table") == 0 && i + 1 < argc) proxy = argv[++i];
        else if (!out && argv[i][0] != '-') out = argv[i];
        else return usage();
    }
    if (base) {
        if (out || mh.mh || !proxy) return usage();
        return emit_proxy_table(base, proxy) ? 0 : 1;
    }
    if (!out || !mh.mh) return usage();
    if (!kly_fs_mkdirs(out)) {
        fprintf(stderr, "klyto-charbase: cannot create %s\n", out);
        return 1;
    }
    if (!build_mh(&mh, out)) return 1;
    if (proxy && !emit_proxy_table(out, proxy)) return 1;
    return 0;
}
