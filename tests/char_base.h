/* The generated character base for test suites, made once per build: `zig
 * build test` runs klyto-charbase before the suites listed in build.zig's
 * `char_base_suites` and passes them its output directory (--char-base=<dir>;
 * tests/test_main.c sets KLY_TEST_CHAR_BASE), so they read the base files
 * instead of each generating the base again (tens of seconds in Debug).
 * Without it (tools/sanitize.sh, executables run by hand) a suite generates
 * the base once for the process. test_character still generates bases
 * itself and checks them against this one. */
#ifndef KLY_TEST_CHAR_BASE_H
#define KLY_TEST_CHAR_BASE_H

#include "kly_test.h"
#include "kly/character.h"
#include "kly/fs.h"
#include "kly/mem.h"

#include <stdio.h>
#include <stdlib.h>

/* The build's base files ($KLY_TEST_CHAR_BASE/humanoid.kcbase and
 * humanoid_anatomy.kcbase), or NULL when there are none. */
static inline const char *test_char_base_prebuilt(void) {
    const char *dir = getenv("KLY_TEST_CHAR_BASE");
    if (!dir || !dir[0]) return NULL;
    char core[700], anat[700];
    snprintf(core, sizeof core, "%s/humanoid.kcbase", dir);
    snprintf(anat, sizeof anat, "%s/humanoid_anatomy.kcbase", dir);
    return kly_fs_exists(core) && kly_fs_exists(anat) ? dir : NULL;
}

/* A directory holding humanoid.kcbase and humanoid_anatomy.kcbase (the
 * cooked base files a shipped game reads): the build's, else generated
 * into the test's temporary directory once. Treat it as read-only. */
static inline const char *test_char_base_dir(void) {
    static char dir[512];
    if (dir[0]) return dir;
    const char *pre = test_char_base_prebuilt();
    if (pre) {
        snprintf(dir, sizeof dir, "%s", pre);
        return dir;
    }
    kly_test_allow_leaks();
    snprintf(dir, sizeof dir, "%s/test_char_base", kly_test_tmpdir());
    kly_fs_mkdirs(dir);
    char core[700], anat[700];
    snprintf(core, sizeof core, "%s/humanoid.kcbase", dir);
    snprintf(anat, sizeof anat, "%s/humanoid_anatomy.kcbase", dir);
    KlyCharBase *b = kly_char_base_generate(&(KlyCharBaseDesc){ .anatomy = true });
    KLY_CHECK(b && kly_char_base_write(b, core, anat));
    kly_char_base_free(b);
    return dir;
}

/* The default base with anatomy, for the process (never freed). */
static inline const KlyCharBase *test_char_base(void) {
    static KlyCharBase *base;
    kly_test_allow_leaks();
    if (base) return base;
    const char *pre = test_char_base_prebuilt();
    if (pre) {
        char core[700], anat[700];
        snprintf(core, sizeof core, "%s/humanoid.kcbase", pre);
        snprintf(anat, sizeof anat, "%s/humanoid_anatomy.kcbase", pre);
        base = kly_char_base_read(core);
        size_t n = 0;
        char *d = base ? kly_fs_read(anat, &n) : NULL;
        KLY_CHECK(base && d && kly_char_base_load_anatomy(base, d, n));
        kly_free(d);
    } else {
        base = kly_char_base_generate(&(KlyCharBaseDesc){ .anatomy = true });
        KLY_CHECK(base != NULL);
    }
    return base;
}

#endif
