/* klyto-charbase: generates the character creator's base files.
 *
 *   klyto-charbase <out-dir> [--seed N] [--variation MM]
 *                  [--mh <dir> --faceunits <dir> --system <dir>]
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
 * still loads. */
#include "kly/character.h"
#include "kly/fs.h"
#include "kly/mem.h"
#include "character/build/mh_build.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int usage(void) {
    fprintf(stderr, "usage: klyto-charbase <out-dir> [--seed N] [--variation MM] [--mh DIR --faceunits DIR --system DIR]\n");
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
        if (b) kly_char_base_free((KlyCharBase *)b);
    }
    kly_vec_free(&core);
    kly_vec_free(&anat);
    kly_vec_free(&young);
    return ok;
}

int main(int argc, char **argv) {
    const char *out = NULL;
    KlyCharBaseDesc desc = { .anatomy = true };
    MhBuildDesc mh = { 0 };
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) desc.seed = strtoull(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--variation") == 0 && i + 1 < argc) desc.variation = (float)atof(argv[++i]);
        else if (strcmp(argv[i], "--mh") == 0 && i + 1 < argc) mh.mh = argv[++i];
        else if (strcmp(argv[i], "--faceunits") == 0 && i + 1 < argc) mh.faceunits = argv[++i];
        else if (strcmp(argv[i], "--system") == 0 && i + 1 < argc) mh.system = argv[++i];
        else if (!out && argv[i][0] != '-') out = argv[i];
        else return usage();
    }
    if (!out) return usage();
    if (!kly_fs_mkdirs(out)) {
        fprintf(stderr, "klyto-charbase: cannot create %s\n", out);
        return 1;
    }
    if (mh.mh && !build_mh(&mh, out)) return 1;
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
