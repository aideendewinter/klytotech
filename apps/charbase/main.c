/* klyto-charbase: generates the character creator's base files.
 *
 *   klyto-charbase <out-dir> [--seed N] [--variation MM]
 *                  [--mh <dir> --faceunits <dir> --system <dir>]
 *                  [--wear-list <file> --licences <dir>]
 *
 * Writes <out-dir>/humanoid.kcbase (template, skeleton, shape and expression
 * targets) and <out-dir>/humanoid_anatomy.kcbase (the anatomy targets,
 * loaded by games only when nudity is enabled). The files are generated at
 * build time (`zig build charbase`), never committed; the same seed and
 * generator version give the same bytes on every platform.
 *
 * With --mh (the MakeHuman package; --faceunits and --system: its face
 * units and system assets), it also compiles the MakeHuman base into
 * humanoid.kcb2, humanoid_anatomy.kcb2 and humanoid_young.kcb2
 * (docs/character-formats.md), next to the procedural base the engine
 * still loads. With --wear-list (and --system), it converts the listed
 * MakeHuman clothes and hair into <out-dir>/wear (docs/character-formats.md)
 * and writes their authors and licences to
 * <licences-dir>/makehuman-assets.txt. */
#include "kly/character.h"
#include "kly/fs.h"
#include "kly/mem.h"
#include "character/build/mh_build.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int usage(void) {
    fprintf(stderr, "usage: klyto-charbase <out-dir> [--seed N] [--variation MM] [--mh DIR --faceunits DIR --system DIR] [--wear-list FILE --licences DIR]\n");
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

static bool build_mh(const MhBuildDesc *d, const char *out, const char *wear_list, const char *licences) {
    KlyCharBytes core = { 0 }, anat = { 0 }, young = { 0 };
    char err[512];
    MhBuild mb;
    bool built = mh_build_run(d, &mb, err, sizeof err), ok = built;
    if (ok && !char_base2_save(mb.base, &core, &anat, &young)) {
        snprintf(err, sizeof err, "the base could not be written (a target out of range)");
        ok = false;
    }
    if (!ok) fprintf(stderr, "klyto-charbase: MakeHuman base: %s\n", err);
    ok = ok && write_to(out, "humanoid.kcb2", &core) && write_to(out, "humanoid_anatomy.kcb2", &anat) &&
         write_to(out, "humanoid_young.kcb2", &young);
    if (ok) {
        /* read back, as the engine will */
        CharBase *b = char_base2_load(core.data, core.len);
        if (b && char_base2_load_extra(b, anat.data, anat.len) && char_base2_load_extra(b, young.data, young.len)) {
            printf("klyto-charbase: MakeHuman base: %u + %u vertices, %u quads, %u + %u + %u targets, %u + %u + %u bytes, "
                   "hash %016llx -> %s\n",
                   b->nv, b->nh, b->nf, b->nt, b->nt_anatomy, b->nt_young, core.len, anat.len, young.len,
                   (unsigned long long)b->hash, out);
        } else {
            fprintf(stderr, "klyto-charbase: the MakeHuman base does not read back\n");
            ok = false;
        }
        if (ok && wear_list && d->system) ok = build_wear(&mb, b->hash, d->system, wear_list, out, licences);
        if (b) kly_char_base_free((KlyCharBase *)b);
    }
    if (built) mh_build_free(&mb);
    kly_vec_free(&core);
    kly_vec_free(&anat);
    kly_vec_free(&young);
    return ok;
}

int main(int argc, char **argv) {
    const char *out = NULL;
    KlyCharBaseDesc desc = { .anatomy = true };
    MhBuildDesc mh = { 0 };
    const char *wear_list = NULL, *licences = NULL;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) desc.seed = strtoull(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--variation") == 0 && i + 1 < argc) desc.variation = (float)atof(argv[++i]);
        else if (strcmp(argv[i], "--mh") == 0 && i + 1 < argc) mh.mh = argv[++i];
        else if (strcmp(argv[i], "--faceunits") == 0 && i + 1 < argc) mh.faceunits = argv[++i];
        else if (strcmp(argv[i], "--system") == 0 && i + 1 < argc) mh.system = argv[++i];
        else if (strcmp(argv[i], "--wear-list") == 0 && i + 1 < argc) wear_list = argv[++i];
        else if (strcmp(argv[i], "--licences") == 0 && i + 1 < argc) licences = argv[++i];
        else if (!out && argv[i][0] != '-') out = argv[i];
        else return usage();
    }
    if (!out) return usage();
    if (!kly_fs_mkdirs(out)) {
        fprintf(stderr, "klyto-charbase: cannot create %s\n", out);
        return 1;
    }
    if (licences && !kly_fs_mkdirs(licences)) {
        fprintf(stderr, "klyto-charbase: cannot create %s\n", licences);
        return 1;
    }
    if (mh.mh && !build_mh(&mh, out, wear_list, licences)) return 1;
    KlyCharBase *b = kly_char_base_generate(&desc);
    if (!b) return 1;
    KlyStrBuf core = { 0 }, anat = { 0 };
    kly_path_join(&core, out, "humanoid.kcbase");
    kly_path_join(&anat, out, "humanoid_anatomy.kcbase");
    bool ok = kly_char_base_write(b, kly_sb_cstr(&core), kly_sb_cstr(&anat));
    KlyCharBaseInfo info;
    kly_char_base_info(b, &info);
    printf("klyto-charbase: %u vertices, %u triangles, %u joints, %u + %u targets, hash %016llx -> %s\n", info.vertex_count,
           info.triangle_count, info.joint_count, info.target_count, info.anatomy_target_count,
           (unsigned long long)kly_char_base_hash(b), out);
    kly_sb_free(&core);
    kly_sb_free(&anat);
    kly_char_base_free(b);
    return ok ? 0 : 1;
}
