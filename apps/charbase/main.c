/* klyto-charbase: generates the character creator's base files.
 *
 *   klyto-charbase <out-dir> [--seed N] [--variation MM]
 *
 * Writes <out-dir>/humanoid.kcbase (template, skeleton, shape and expression
 * targets) and <out-dir>/humanoid_anatomy.kcbase (the anatomy targets,
 * loaded by games only when nudity is enabled). The files are generated at
 * build time (`zig build charbase`), never committed; the same seed and
 * generator version give the same bytes on every platform. */
#include "kly/character.h"
#include "kly/fs.h"
#include "kly/mem.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    const char *out = NULL;
    KlyCharBaseDesc desc = { .anatomy = true };
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) desc.seed = strtoull(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--variation") == 0 && i + 1 < argc) desc.variation = (float)atof(argv[++i]);
        else if (!out) out = argv[i];
        else {
            fprintf(stderr, "usage: klyto-charbase <out-dir> [--seed N] [--variation MM]\n");
            return 2;
        }
    }
    if (!out) {
        fprintf(stderr, "usage: klyto-charbase <out-dir> [--seed N] [--variation MM]\n");
        return 2;
    }
    if (!kly_fs_mkdirs(out)) {
        fprintf(stderr, "klyto-charbase: cannot create %s\n", out);
        return 1;
    }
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
