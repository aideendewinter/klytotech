/* kly/char_build.h: the MakeHuman base compiled and read back, so a
 * generated base is exactly what its files load as. */
#include "kly/char_build.h"
#include "mh_build.h"

#include <stdio.h>

KlyCharBase *kly_char_base_generate(const KlyCharBuildDesc *desc, char *err, size_t errn) {
    if (!desc) return NULL;
    MhBuildDesc d = { desc->mh, desc->faceunits, desc->system };
    KlyCharBytes core = { 0 }, anat = { 0 }, young = { 0 };
    if (!mh_build_files(&d, &core, &anat, &young, err, errn)) return NULL;
    CharBase *b = char_base2_load(core.data, core.len);
    if (b && !(char_base2_load_extra(b, anat.data, anat.len) && char_base2_load_extra(b, young.data, young.len))) {
        kly_char_base_free((KlyCharBase *)b);
        b = NULL;
    }
    if (!b && err) snprintf(err, errn, "the compiled base does not read back");
    kly_vec_free(&core);
    kly_vec_free(&anat);
    kly_vec_free(&young);
    return (KlyCharBase *)b;
}

#include "char_sources.h"
#include "kly/gamebuild.h"

void kly_char_build_register_game_build_step(void) { kly_game_build_set_sources_step(char_sources_game_build_step, NULL); }
