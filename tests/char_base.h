/* The character base for test suites: `zig build test` runs klyto-charbase
 * (on the MakeHuman packages) before the suites listed in build.zig's
 * `char_base_suites` and passes them its output directory
 * (--char-base=<dir>; tests/test_main.c sets KLY_TEST_CHAR_BASE). Run by
 * hand (or by tools/sanitize.sh), a suite reads $KLY_TEST_CHAR_BASE, else
 * $KLY_CHAR_BASE_DIR; the engine no longer generates a base, so without
 * either the suites that need one fail. */
#ifndef KLY_TEST_CHAR_BASE_H
#define KLY_TEST_CHAR_BASE_H

#include "kly_test.h"
#include "kly/character.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/mem.h"

#include <stdio.h>
#include <stdlib.h>

/* The base files' directory (humanoid.kcbase and its anatomy and young
 * files: what a shipped game reads), or NULL when there are none. */
static inline const char *test_char_base_prebuilt(void) {
    static const char *const vars[2] = { "KLY_TEST_CHAR_BASE", "KLY_CHAR_BASE_DIR" };
    for (int i = 0; i < 2; ++i) {
        const char *dir = getenv(vars[i]);
        if (!dir || !dir[0]) continue;
        bool all = true;
        for (int f = 0; f < 3; ++f) {
            char p[700];
            snprintf(p, sizeof p, "%s/%s", dir, kly_char_base_file_names[f]);
            all = all && kly_fs_exists(p);
        }
        if (all) return dir;
    }
    return NULL;
}

/* The base files' directory. Treat it as read-only. */
static inline const char *test_char_base_dir(void) {
    const char *dir = test_char_base_prebuilt();
    if (!dir) kly_log_error("test: no character base ($KLY_TEST_CHAR_BASE or $KLY_CHAR_BASE_DIR; run klyto-charbase)");
    KLY_CHECK(dir != NULL);
    return dir;
}

/* The base with its anatomy and young files, for the process (never
 * freed). */
static inline const KlyCharBase *test_char_base(void) {
    static KlyCharBase *base;
    kly_test_allow_leaks();
    if (base) return base;
    const char *dir = test_char_base_dir();
    char p[700];
    snprintf(p, sizeof p, "%s/%s", dir, kly_char_base_file_names[0]);
    base = kly_char_base_read(p);
    KLY_CHECK(base != NULL);
    for (int f = 1; f < 3; ++f) {
        snprintf(p, sizeof p, "%s/%s", dir, kly_char_base_file_names[f]);
        size_t n = 0;
        char *d = kly_fs_read(p, &n);
        KLY_CHECK(d && (f == 1 ? kly_char_base_load_anatomy(base, d, n) : kly_char_base_load_young(base, d, n)));
        kly_free(d);
    }
    return base;
}

#endif
