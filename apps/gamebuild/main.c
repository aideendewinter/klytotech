/* klyto-build: builds a game from a project (see kly_game_build_main in
 * gamebuild.h), compiling the project's own character parts and wear
 * first (kly/char_build.h). */
#include "kly/char_build.h"
#include "kly/gamebuild.h"

int main(int argc, char **argv) {
    kly_char_build_register_game_build_step();
    return kly_game_build_main(argc, argv);
}
