/* klyto-charbase: compiles the character creator's base files from the
 * MakeHuman assets.
 *
 *   klyto-charbase <out-dir> --mh DIR --faceunits DIR --system DIR
 *                  [--wear-list FILE --licences DIR] [--parts DIR] [--emit-proxy-table FILE]
 *   klyto-charbase --base DIR --emit-proxy-table FILE
 *   klyto-charbase --base DIR --emit-part-guide FILE
 *
 * Writes <out-dir>/humanoid.kcbase (KCB2: mesh, UVs, skeleton, skin and
 * the core targets), humanoid_anatomy.kcbase (KCA2: the anatomy targets,
 * read by games only when a body needs them) and humanoid_young.kcbase
 * (KCY2: the baby-age corners, read only when young ages are on); see
 * docs/character-formats.md. The files are compiled at build time (`zig
 * build charbase`), never committed; the same packages give the same bytes
 * on every platform.
 *
 * With --wear-list, it converts the listed MakeHuman clothes and hair
 * from the --system package into <out-dir>/wear (docs/character-formats.md)
 * and writes their authors and licences to
 * <licences-dir>/makehuman-assets.txt.
 *
 * With --parts, it compiles each part source directory there
 * (assets/character/parts/<id>: part.kpart and its glb) against the base
 * into <out-dir>/parts/<id>.kpb. --emit-part-guide writes what the Blender
 * scripts that make those sources read (tools/blender/parts).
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
    fprintf(stderr, "usage: klyto-charbase <out-dir> --mh DIR --faceunits DIR --system DIR [--wear-list FILE --licences DIR] [--parts DIR] [--emit-proxy-table FILE]\n"
                    "       klyto-charbase --base DIR --emit-proxy-table FILE\n"
                    "       klyto-charbase --base DIR --emit-part-guide FILE\n");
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

/* The listed wear converted into out/wear, the licences into licences. */
static bool build_wear(const MhBuild *mb, uint64_t core_hash, const char *system, const char *list_path, const char *out,
                       const char *licences) {
    size_t n = 0;
    char *list = kly_fs_read(list_path, &n);
    if (!list) {
        fprintf(stderr, "klyto-charbase: cannot read %s\n", list_path);
        return false;
    }
    MhWearOut w;
    char err[512];
    bool ok = mh_wear_convert(mb, core_hash, system, list, n, &w, err, sizeof err);
    kly_free(list);
    if (!ok) {
        fprintf(stderr, "klyto-charbase: wear: %s\n", err);
        return false;
    }
    KlyStrBuf dir = { 0 };
    kly_path_join(&dir, out, "wear");
    ok = kly_fs_mkdirs(kly_sb_cstr(&dir));
    for (uint32_t i = 0; ok && i < w.files.len; ++i) ok = write_to(kly_sb_cstr(&dir), w.files.data[i].name, &w.files.data[i].bytes);
    if (ok && licences) {
        KlyCharBytes text = { 0 };
        kly_vec_resize(&text, (uint32_t)w.licences.len);
        if (w.licences.len) memcpy(text.data, w.licences.data, w.licences.len);
        ok = kly_fs_mkdirs(licences) && write_to(licences, "makehuman-assets.txt", &text);
        kly_vec_free(&text);
    }
    if (ok) printf("klyto-charbase: wear: %u files, %llu bytes -> %s\n", w.files.len, (unsigned long long)w.total, kly_sb_cstr(&dir));
    else fprintf(stderr, "klyto-charbase: wear: cannot write %s\n", kly_sb_cstr(&dir));
    kly_sb_free(&dir);
    mh_wear_out_free(&w);
    return ok;
}

/* The part sources under src compiled into out/parts. */
static bool build_parts(const CharBase *b, const char *src, const char *out) {
    KlyStrBuf dir = { 0 };
    kly_path_join(&dir, out, "parts");
    char err[512];
    int32_t n = part_compile_dir(b, src, kly_sb_cstr(&dir), err, sizeof err);
    if (n < 0) fprintf(stderr, "klyto-charbase: parts: %s\n", err);
    else printf("klyto-charbase: parts: %d -> %s\n", n, kly_sb_cstr(&dir));
    kly_sb_free(&dir);
    return n >= 0;
}

static bool build_mh(const MhBuildDesc *d, const char *out, const char *wear_list, const char *licences, const char *parts) {
    KlyCharBytes core = { 0 }, anat = { 0 }, young = { 0 };
    char err[512];
    MhBuild mb;
    bool built = mh_build_run(d, &mb, err, sizeof err), ok = built;
    if (ok && !char_base2_save(mb.base, &core, &anat, &young)) {
        snprintf(err, sizeof err, "the base could not be written (a target out of range)");
        ok = false;
    }
    if (!ok) fprintf(stderr, "klyto-charbase: %s\n", err);
    /* the limb bend correctives' shapes fitted on the base as read back
     * (over its macro corners), and the base written again with them */
    CharBase *fb = ok ? char_base2_load(core.data, core.len) : NULL;
    if (ok && !(fb && char_base2_load_extra(fb, anat.data, anat.len) && char_base2_load_extra(fb, young.data, young.len) &&
                char_bend_fit_table(fb) && char_base2_save(fb, &core, &anat, &young))) {
        fprintf(stderr, "klyto-charbase: the bend correctives could not be fitted\n");
        ok = false;
    }
    if (fb) kly_char_base_free((KlyCharBase *)fb);
    ok = ok && write_to(out, kly_char_base_file_names[0], &core) && write_to(out, kly_char_base_file_names[1], &anat) &&
         write_to(out, kly_char_base_file_names[2], &young);
    if (ok) {
        /* read back, as the engine will */
        CharBase *b = char_base2_load(core.data, core.len);
        if (b && b->bfit_n && char_base2_load_extra(b, anat.data, anat.len) && char_base2_load_extra(b, young.data, young.len)) {
            printf("klyto-charbase: %u + %u vertices, %u quads, %u + %u + %u targets, %u + %u + %u bytes, hash %016llx -> %s\n",
                   b->nv, b->nh, b->nf, b->nt, b->nt_anatomy, b->nt_young, core.len, anat.len, young.len,
                   (unsigned long long)b->hash, out);
        } else {
            fprintf(stderr, "klyto-charbase: the base does not read back\n");
            ok = false;
        }
        if (ok && wear_list && d->system) ok = build_wear(&mb, b->hash, d->system, wear_list, out, licences);
        if (ok && parts) ok = build_parts(b, parts, out);
        if (b) kly_char_base_free((KlyCharBase *)b);
    }
    if (built) mh_build_free(&mb);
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

static bool emit_part_guide(const char *base_dir, const char *file) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, base_dir, kly_char_base_file_names[0]);
    CharBase *b = (CharBase *)kly_char_base_read(kly_sb_cstr(&p));
    if (!b) fprintf(stderr, "klyto-charbase: cannot read %s\n", kly_sb_cstr(&p));
    kly_sb_free(&p);
    if (!b) return false;
    KlyStrBuf text = { 0 };
    part_guide_write(b, &text);
    bool ok = kly_fs_write(file, text.data, text.len);
    if (!ok) fprintf(stderr, "klyto-charbase: cannot write %s\n", file);
    else printf("klyto-charbase: part guide -> %s\n", file);
    kly_sb_free(&text);
    kly_char_base_free((KlyCharBase *)b);
    return ok;
}

int main(int argc, char **argv) {
    const char *out = NULL, *base = NULL, *proxy = NULL, *parts = NULL, *guide = NULL;
    MhBuildDesc mh = { 0 };
    const char *wear_list = NULL, *licences = NULL;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--mh") == 0 && i + 1 < argc) mh.mh = argv[++i];
        else if (strcmp(argv[i], "--faceunits") == 0 && i + 1 < argc) mh.faceunits = argv[++i];
        else if (strcmp(argv[i], "--system") == 0 && i + 1 < argc) mh.system = argv[++i];
        else if (strcmp(argv[i], "--wear-list") == 0 && i + 1 < argc) wear_list = argv[++i];
        else if (strcmp(argv[i], "--licences") == 0 && i + 1 < argc) licences = argv[++i];
        else if (strcmp(argv[i], "--base") == 0 && i + 1 < argc) base = argv[++i];
        else if (strcmp(argv[i], "--emit-proxy-table") == 0 && i + 1 < argc) proxy = argv[++i];
        else if (strcmp(argv[i], "--parts") == 0 && i + 1 < argc) parts = argv[++i];
        else if (strcmp(argv[i], "--emit-part-guide") == 0 && i + 1 < argc) guide = argv[++i];
        else if (!out && argv[i][0] != '-') out = argv[i];
        else return usage();
    }
    if (base) {
        if (out || mh.mh || (!proxy && !guide)) return usage();
        return (!proxy || emit_proxy_table(base, proxy)) && (!guide || emit_part_guide(base, guide)) ? 0 : 1;
    }
    if (!out || !mh.mh) return usage();
    if (!kly_fs_mkdirs(out)) {
        fprintf(stderr, "klyto-charbase: cannot create %s\n", out);
        return 1;
    }
    if (licences && !kly_fs_mkdirs(licences)) {
        fprintf(stderr, "klyto-charbase: cannot create %s\n", licences);
        return 1;
    }
    if (!build_mh(&mh, out, wear_list, licences, parts)) return 1;
    if (proxy && !emit_proxy_table(out, proxy)) return 1;
    return 0;
}
