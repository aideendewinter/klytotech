/* klyto-example-jac: regenerates examples/jac (see examples/jac/gen_jac.c).
 *
 *   klyto-example-jac [DIR]                       regenerate (default examples/jac)
 *   klyto-example-jac --art DIR DEP=PATH...       install fetched art packs into
 *                                                 DIR/assets/thirdparty (what
 *                                                 `zig build example-assets` runs) */
#include "kly/base.h"

#include <stdio.h>
#include <string.h>

bool kly_example_jac_generate(const char *dir);
bool kly_example_jac_install_art(const char *root, const char *dep, const char *pkg);

int main(int argc, char **argv) {
    if (argc > 2 && strcmp(argv[1], "--art") == 0) {
        for (int i = 3; i < argc; ++i) {
            char dep[128];
            const char *eq = strchr(argv[i], '=');
            if (!eq || (size_t)(eq - argv[i]) >= sizeof dep) {
                fprintf(stderr, "klyto-example-jac: expected DEP=PATH, got %s\n", argv[i]);
                return 2;
            }
            memcpy(dep, argv[i], (size_t)(eq - argv[i]));
            dep[eq - argv[i]] = 0;
            if (!kly_example_jac_install_art(argv[2], dep, eq + 1)) {
                fprintf(stderr, "klyto-example-jac: failed to install %s\n", dep);
                return 1;
            }
            printf("installed %s into %s/assets/thirdparty\n", dep, argv[2]);
        }
        return 0;
    }
    const char *dir = argc > 1 ? argv[1] : "examples/jac";
    if (!kly_example_jac_generate(dir)) {
        fprintf(stderr, "klyto-example-jac: failed to write %s\n", dir);
        return 1;
    }
    printf("wrote %s\n", dir);
    return 0;
}
