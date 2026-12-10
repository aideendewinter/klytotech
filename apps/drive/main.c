/* klyto-drive: runs the Klytotech editor headless and performs a step file
 * against its UI (docs/manual/reference/drive.md).
 *
 *   klyto-drive STEPS [--project DIR] [--out DIR] [--size WxH] [--set NAME=VALUE]...
 *               [--config DIR] [--projects DIR] [--settle N] [--no-gpu]
 *               [--no-game-modules] [--dry-run] [--verbose]
 *   klyto-drive --anchors [PREFIX] [--project DIR] [--size WxH]
 *   klyto-drive --play-child SHM | --generate-child REQUEST | --build-game ...
 *               (started by the editor it runs, as klyto-editor is)
 *
 * Never opens a window: DISPLAY and WAYLAND_DISPLAY are cleared and
 * KLY_HEADLESS=1 is set (for processes the editor starts too), and the
 * editor renders offscreen. */
#include "drive.h"

#include "kly/char_build.h"
#include "kly/editor.h"
#include "kly/gamebuild.h"

#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <unistd.h>
#endif

static void env_set(const char *name, const char *value) {
#if defined(_WIN32)
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

static int usage(int rc) {
    fprintf(rc ? stderr : stdout,
            "usage: klyto-drive STEPS [options]       perform a step file against the editor\n"
            "       klyto-drive --anchors [PREFIX] [--project DIR]   list the anchors on screen\n"
            "options:\n"
            "  --project DIR       the project of `start` steps (and started on when no step starts)\n"
            "  --out DIR           shots, the failure shot and the editor's config (default: drive-out)\n"
            "  --size WxH          the editor's size in pixels (default: 1600x900)\n"
            "  --set NAME=VALUE    a ${NAME} variable for the step file (OUT and PROJECTS are set)\n"
            "  --config DIR        the editor's preferences folder, kept (default: OUT/config, emptied)\n"
            "  --projects DIR      New Project's default location (default: OUT/projects)\n"
            "  --settle N          frames after each action (default: 3)\n"
            "  --no-gpu            build frames without rendering (no shots)\n"
            "  --no-game-modules   don't build or host the project's game modules\n"
            "  --dry-run           read the step file and stop\n"
            "  --verbose           print each step\n"
            "  --version, --help\n");
    return rc;
}

int main(int argc, char **argv) {
    /* Never a window: nothing here or in the processes the editor starts
     * reaches a display server. */
    env_set("DISPLAY", NULL);
    env_set("WAYLAND_DISPLAY", NULL);
    env_set("KLY_HEADLESS", "1");

    const char *steps = NULL, *anchors_prefix = NULL;
    bool anchors = false, dry_run = false;
    DriveOptions o = { .out_dir = "drive-out", .game_modules = true };
    DriveVar vars[34];
    uint32_t nvars = 0;
    char abs_out[1100], abs_projects[1100];
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        bool more = i + 1 < argc;
        if (!strcmp(a, "--version")) {
            printf("klyto-drive %s\n", kly_version());
            return 0;
        }
        if (!strcmp(a, "--help") || !strcmp(a, "-h")) return usage(0);
        /* the editor's child processes (play mode, generators, game builds) */
        if (!strcmp(a, "--build-game")) {
            kly_char_build_register_game_build_step();
            return kly_game_build_main(argc - i, argv + i);
        }
        if (!strcmp(a, "--play-child") && more) return kly_editor_play_child_main(argv[i + 1]);
        if (!strcmp(a, "--generate-child") && more) return kly_editor_gen_child_main(argv[i + 1]);
        if (!strncmp(a, "--include-dir=", 14)) { /* zig build drive: the checkout's engine headers */
#if defined(_WIN32)
            _putenv_s("KLY_INCLUDE_DIR", a + 14);
#else
            setenv("KLY_INCLUDE_DIR", a + 14, 1);
#endif
            continue;
        }
        /* zig build drive: the checkout's players and licences for Build
         * Game, unless the environment already names some */
        if (!strncmp(a, "--players-dir=", 14) || !strncmp(a, "--licenses-dir=", 15)) {
            const char *name = a[2] == 'p' ? "KLY_PLAYERS_DIR" : "KLY_LICENSES_DIR";
            const char *value = strchr(a, '=') + 1;
            const char *have = getenv(name);
            if (!have || !*have) {
#if defined(_WIN32)
                _putenv_s(name, value);
#else
                setenv(name, value, 1);
#endif
            }
            continue;
        }
        if (!strcmp(a, "--project") && more) o.project = argv[++i];
        else if (!strcmp(a, "--out") && more) o.out_dir = argv[++i];
        else if (!strcmp(a, "--config") && more) o.config_dir = argv[++i];
        else if (!strcmp(a, "--projects") && more) o.projects_dir = argv[++i];
        else if (!strcmp(a, "--settle") && more) o.settle_frames = (uint32_t)atoi(argv[++i]);
        else if (!strcmp(a, "--size") && more) {
            unsigned w = 0, h = 0;
            if (sscanf(argv[++i], "%ux%u", &w, &h) != 2 || w < 320 || h < 240 || w > 8192 || h > 8192) {
                fprintf(stderr, "klyto-drive: --size wants WIDTHxHEIGHT, like 1600x900\n");
                return 2;
            }
            o.width = w;
            o.height = h;
        } else if (!strcmp(a, "--set") && more) {
            char *eq = strchr(argv[++i], '=');
            if (!eq || eq == argv[i] || nvars >= 32) {
                fprintf(stderr, "klyto-drive: --set wants NAME=VALUE\n");
                return 2;
            }
            *eq = 0;
            vars[nvars++] = (DriveVar){ argv[i], eq + 1 };
        } else if (!strcmp(a, "--no-gpu")) o.no_gpu = true;
        else if (!strcmp(a, "--no-game-modules")) o.game_modules = false;
        else if (!strcmp(a, "--dry-run")) dry_run = true;
        else if (!strcmp(a, "--verbose") || !strcmp(a, "-v")) o.verbose = true;
        else if (!strcmp(a, "--anchors")) {
            anchors = true;
            if (more && argv[i + 1][0] != '-') anchors_prefix = argv[++i];
        } else if (a[0] != '-' && !steps) steps = a;
        else {
            fprintf(stderr, "klyto-drive: unknown argument %s\n", a);
            return usage(2);
        }
    }
    if (anchors) return drive_list_anchors_mode(&o, anchors_prefix);
    if (!steps) return usage(2);

    /* OUT and PROJECTS, as absolute paths (typed into the editor's fields) */
#if defined(_WIN32)
    if (!_fullpath(abs_out, o.out_dir, sizeof abs_out)) snprintf(abs_out, sizeof abs_out, "%s", o.out_dir);
#else
    char cwd[1024] = ".";
    if (o.out_dir[0] == '/' || !getcwd(cwd, sizeof cwd)) snprintf(abs_out, sizeof abs_out, "%s", o.out_dir);
    else snprintf(abs_out, sizeof abs_out, "%s/%s", cwd, o.out_dir);
#endif
    if (o.projects_dir) snprintf(abs_projects, sizeof abs_projects, "%s", o.projects_dir);
    else snprintf(abs_projects, sizeof abs_projects, "%s/projects", abs_out);
    o.out_dir = abs_out;
    o.projects_dir = abs_projects;
    vars[nvars++] = (DriveVar){ "OUT", abs_out };
    vars[nvars++] = (DriveVar){ "PROJECTS", abs_projects };

    DriveScript s = { 0 };
    if (!drive_parse_file(&s, steps, vars, nvars)) {
        fprintf(stderr, "%s\n", s.error);
        drive_script_free(&s);
        return 2;
    }
    int rc = 0;
    if (dry_run) {
        printf("%s: %u step%s\n", steps, s.steps.len, s.steps.len == 1 ? "" : "s");
        if (o.verbose)
            for (uint32_t i = 0; i < s.steps.len; i++) printf("%s:%u: %s\n", s.steps.data[i].file, s.steps.data[i].line, s.steps.data[i].text);
    } else {
        rc = drive_run(&s, &o);
    }
    drive_script_free(&s);
    return rc;
}
