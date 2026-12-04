/* Klytotech — klyto-build: the game build's command line (kly/gamebuild.h).
 * apps/gamebuild/main.c only forwards argc/argv here; the editor runs the same
 * code in a child process (klyto-editor --build-game), reading the --log
 * file as it grows. */
#include "kly/gamebuild.h"

#include "kly/fs.h"
#include "kly/thread.h"

#include <stdio.h>
#include <stdlib.h>

typedef struct Cli {
    FILE *log;
    bool quiet, progress;
} Cli;

static void usage(void) {
    fprintf(stderr,
            "usage: klyto-build --version\n"
            "       klyto-build PROJECT [-o DIR] [--target linux|windows] [--debug] [--zip]\n"
            "                   [--player FILE] [--workers N] [--log FILE] [--progress] [--quiet]\n"
            "  Builds the game for a target (default: this system) into DIR/<Game>-<version>-<target>/\n"
            "  (default DIR: PROJECT/builds): cooked data, compiled shaders and game modules, the player\n"
            "  renamed to the game, licences; --zip also zips it. --debug compiles the game modules\n"
            "  with debug info and checks. --log appends every line (and with --progress the\n"
            "  \"@progress <fraction> <stage>\" lines) to FILE as the build goes.\n");
}

static void on_log(void *user, KlyLogLevel level, const char *text) {
    Cli *c = user;
    if (c->log) {
        fprintf(c->log, "%s\n", text);
        fflush(c->log);
    }
    if (!c->quiet || level >= KLY_LOG_ERROR) {
        FILE *f = level >= KLY_LOG_WARN ? stderr : stdout;
        fprintf(f, "%s\n", text);
        fflush(f);
    }
}

static void on_progress(void *user, float fraction, const char *stage) {
    Cli *c = user;
    if (!c->progress) return;
    char line[300];
    snprintf(line, sizeof line, "@progress %.3f %s", (double)fraction, stage);
    if (c->log) {
        fprintf(c->log, "%s\n", line);
        fflush(c->log);
    }
    if (!c->quiet) {
        printf("%s\n", line);
        fflush(stdout);
    }
}

int kly_game_build_main(int argc, char **argv) {
    KlyGameBuildDesc d = { .target = kly_build_target_host(), .config = KLY_BUILD_RELEASE };
    Cli c = { 0 };
    const char *log_path = NULL;
    for (int i = 1; i < argc; i++) {
        const char *s = argv[i], *next = i + 1 < argc ? argv[i + 1] : NULL;
        if (strcmp(s, "--version") == 0) {
            printf("klyto-build %s\n", kly_version());
            return 0;
        }
        if ((strcmp(s, "-o") == 0 || strcmp(s, "--output") == 0) && next) d.output_dir = next, ++i;
        else if (strcmp(s, "--target") == 0 && next) {
            if (!kly_build_target_parse(next, &d.target)) {
                fprintf(stderr, "klyto-build: unknown target \"%s\" (linux or windows)\n", next);
                return 2;
            }
            ++i;
        } else if (strcmp(s, "--debug") == 0) d.config = KLY_BUILD_DEBUG;
        else if (strcmp(s, "--release") == 0) d.config = KLY_BUILD_RELEASE;
        else if (strcmp(s, "--zip") == 0) d.zip = true;
        else if (strcmp(s, "--player") == 0 && next) d.player = next, ++i;
        else if (strcmp(s, "--workers") == 0 && next) d.workers = (uint32_t)atoi(next), ++i;
        else if (strcmp(s, "--log") == 0 && next) log_path = next, ++i;
        else if (strcmp(s, "--progress") == 0) c.progress = true;
        else if (strcmp(s, "--quiet") == 0) c.quiet = true;
        else if (s[0] != '-' && !d.project) d.project = s;
        else {
            fprintf(stderr, "klyto-build: bad argument \"%s\"\n", s);
            usage();
            return 2;
        }
    }
    if (!d.project) {
        usage();
        return 2;
    }
    KlyStrBuf out = { 0 };
    if (!d.output_dir) {
        kly_path_join(&out, d.project, "builds");
        d.output_dir = kly_sb_cstr(&out);
    }
    if (log_path) {
        c.log = fopen(log_path, "ab");
        if (!c.log) fprintf(stderr, "klyto-build: can't write the log %s\n", log_path);
    }
    d.log = on_log;
    d.progress = on_progress;
    d.user = &c;
    if (c.quiet) kly_log_set_stderr(false); /* engine lines are in the build log */
    KlyGameBuildResult r;
    bool ok = kly_game_build(&d, &r);
    char line[1200];
    if (ok) snprintf(line, sizeof line, "@result ok %s", kly_sb_cstr(&r.executable));
    else snprintf(line, sizeof line, "@result failed %u", r.errors);
    if (c.log) {
        fprintf(c.log, "%s\n", line);
        if (ok && r.zip_path.len) fprintf(c.log, "@zip %s\n", kly_sb_cstr(&r.zip_path));
        fclose(c.log);
    }
    if (c.progress && !c.quiet) printf("%s\n", line);
    kly_game_build_result_free(&r);
    kly_sb_free(&out);
    return ok ? 0 : 1;
}
