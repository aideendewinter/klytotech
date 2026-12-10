/* Klytotech — compiling the character base (tools only).
 *
 * The base files the engine reads (kly/character.h, the base) are compiled
 * from the MakeHuman assets (CC0) by klyto-charbase at build time. This is
 * that compiler's entry point, linked into the tools (klyto-charbase,
 * klyto-build, the editor) and the tests that drive it (the
 * klytotech_charbuild library), never into games or the players.
 * Deterministic: the same inputs give the same bytes everywhere. */
#ifndef KLY_CHAR_BUILD_H
#define KLY_CHAR_BUILD_H

#include "character.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyCharBuildDesc {
    const char *mh;        /* the makehuman package (or its makehuman/data) */
    const char *faceunits; /* the face units package */
    const char *system;    /* the system assets package (eyes, teeth, ...) */
} KlyCharBuildDesc;

/* Compiles the base with its anatomy and young ages targets, as the files
 * would load it; NULL (err set) on failure. */
KlyCharBase *kly_char_base_generate(const KlyCharBuildDesc *desc, char *err, size_t errn);

/* A project's own character parts and wear (part.kpart folders and .mhclo
 * files under assets/) compiled into .klyto/cooked/character/project
 * before a game build packages it: registers the step with
 * kly_game_build_set_sources_step (kly/gamebuild.h). klyto-build and the
 * editor's --build-game call it before kly_game_build_main. */
void kly_char_build_register_game_build_step(void);

KLY_EXTERN_C_END

#endif
