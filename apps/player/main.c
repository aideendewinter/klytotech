/* klyto-player: runs a Klytotech project (see kly_player_main in runtime.h). */
#include "kly/runtime.h"

#include "../common/win_console.h"

int main(int argc, char **argv) {
    kly_app_attach_console();
    return kly_player_main(argc, argv);
}
