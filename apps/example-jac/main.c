/* klyto-example-jac: regenerates examples/jac (see examples/jac/gen_jac.c). */
#include "kly/base.h"

#include <stdio.h>

bool kly_example_jac_generate(const char *dir);

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "examples/jac";
    if (!kly_example_jac_generate(dir)) {
        fprintf(stderr, "klyto-example-jac: failed to write %s\n", dir);
        return 1;
    }
    printf("wrote %s\n", dir);
    return 0;
}
