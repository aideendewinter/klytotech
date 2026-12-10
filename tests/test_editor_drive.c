/* klyto-drive: the step file parser (quoting, comments, variables,
 * include, errors with file:line) and a run that makes a project through
 * the editor's UI and checks the files it saved. */
#include "kly_test.h"

#include "../apps/drive/drive.c"

#include "kly/fs.h"

#include <stdio.h>
#include <string.h>

static bool parse(DriveScript *s, const char *text) {
    memset(s, 0, sizeof *s);
    static const DriveVar vars[] = { { "NAME", "Beacon" }, { "DIR", "/tmp/x y" } };
    return drive_parse_text(s, text, "test.steps", kly_test_tmpdir(), vars, 2);
}

KLY_TEST(drive_parse_words_quotes_and_comments) {
    DriveScript s;
    KLY_REQUIRE(parse(&s, "# a comment\n"
                          "\n"
                          "   click   \"Create Project\"   # trailing comment\n"
                          "click Browse...##open\n"
                          "type \"a \\\"quoted\\\" word\\\\ and\\ttab\"\n"
                          "key CTRL+S enter Esc\n"
                          "expect-text inspector.name \"\"\n"));
    KLY_REQUIRE(s.steps.len == 5);
    DriveStep *st = s.steps.data;
    KLY_EXPECT(st[0].verb == DRIVE_CLICK && st[0].argc == 1);
    KLY_EXPECT_STR(st[0].argv[0], "Create Project");
    KLY_EXPECT_EQ_INT(st[0].line, 3);
    KLY_EXPECT_STR(st[0].text, "click   \"Create Project\"   # trailing comment");
    KLY_EXPECT_STR(st[1].argv[0], "Browse...##open"); /* '#' inside a word is not a comment */
    KLY_EXPECT_STR(st[2].argv[0], "a \"quoted\" word\\ and\ttab");
    KLY_EXPECT(st[3].verb == DRIVE_KEY && st[3].argc == 3);
    KLY_EXPECT(st[4].verb == DRIVE_EXPECT_TEXT && st[4].argc == 2 && st[4].argv[1][0] == 0);
    KLY_EXPECT_STR(st[0].file, "test.steps");
    drive_script_free(&s);
}

KLY_TEST(drive_parse_variables_and_paths) {
    DriveScript s;
    KLY_REQUIRE(parse(&s, "type \"${NAME} costs $$5\"\n"
                          "type ${DIR}/file\n"
                          "start project\n"
                          "start /abs/project\n"
                          "shot ${NAME}\n"));
    KLY_REQUIRE(s.steps.len == 5);
    KLY_EXPECT_STR(s.steps.data[0].argv[0], "Beacon costs $5");
    KLY_EXPECT_STR(s.steps.data[1].argv[0], "/tmp/x y/file"); /* a variable's spaces stay in its word */
    char want[1200];
    snprintf(want, sizeof want, "%s/project", kly_test_tmpdir());
    KLY_EXPECT_STR(s.steps.data[2].argv[0], want); /* relative to the step file */
    KLY_EXPECT_STR(s.steps.data[3].argv[0], "/abs/project");
    KLY_EXPECT_STR(s.steps.data[4].argv[0], "Beacon");
    drive_script_free(&s);
}

KLY_TEST(drive_parse_include) {
    char dir[1024], sub[1100], main_path[1100], inc_path[1100];
    snprintf(dir, sizeof dir, "%s/drive_include", kly_test_tmpdir());
    snprintf(sub, sizeof sub, "%s/parts", dir);
    kly_fs_mkdirs(sub);
    snprintf(main_path, sizeof main_path, "%s/main.steps", dir);
    snprintf(inc_path, sizeof inc_path, "%s/parts/inc.steps", dir);
    const char *main_text = "start-welcome\ninclude parts/inc.steps\nquit\n";
    const char *inc_text = "# included\nclick \"${STEPS_DIR}\"\nwait 2\n";
    KLY_REQUIRE(kly_fs_write(main_path, main_text, strlen(main_text)));
    KLY_REQUIRE(kly_fs_write(inc_path, inc_text, strlen(inc_text)));
    DriveScript s = { 0 };
    KLY_REQUIRE(drive_parse_file(&s, main_path, NULL, 0));
    KLY_REQUIRE(s.steps.len == 4);
    KLY_EXPECT(s.steps.data[0].verb == DRIVE_START_WELCOME);
    KLY_EXPECT(s.steps.data[1].verb == DRIVE_CLICK);
    KLY_EXPECT_STR(s.steps.data[1].argv[0], sub); /* STEPS_DIR: the included file's folder */
    KLY_EXPECT_EQ_INT(s.steps.data[1].line, 2);
    KLY_EXPECT(strstr(s.steps.data[1].file, "inc.steps") != NULL);
    KLY_EXPECT(s.steps.data[2].verb == DRIVE_WAIT && s.steps.data[2].line == 3);
    KLY_EXPECT(s.steps.data[3].verb == DRIVE_QUIT && s.steps.data[3].line == 3);
    KLY_EXPECT(strstr(s.steps.data[3].file, "main.steps") != NULL);
    drive_script_free(&s);

    /* an error in an included file names it, its line and where it was included */
    const char *bad = "wait 1\nclik nothing\n";
    KLY_REQUIRE(kly_fs_write(inc_path, bad, strlen(bad)));
    memset(&s, 0, sizeof s);
    KLY_EXPECT(!drive_parse_file(&s, main_path, NULL, 0));
    KLY_EXPECT(strstr(s.error, "inc.steps:2: unknown step 'clik' (did you mean click?)") != NULL);
    KLY_EXPECT(strstr(s.error, "included from") && strstr(s.error, "main.steps:2"));
    drive_script_free(&s);

    /* parameters: variables inside the included file only, shadowing outer ones */
    const char *pmain = "include parts/inc.steps WHO=Pebble \"AT=1 2\" NAME=Inner\ntype ${NAME}\n";
    const char *pinc = "type \"${WHO} at ${AT}, ${NAME}\"\n";
    KLY_REQUIRE(kly_fs_write(main_path, pmain, strlen(pmain)));
    KLY_REQUIRE(kly_fs_write(inc_path, pinc, strlen(pinc)));
    static const DriveVar outer[] = { { "NAME", "Outer" } };
    memset(&s, 0, sizeof s);
    KLY_REQUIRE(drive_parse_file(&s, main_path, outer, 1));
    KLY_REQUIRE(s.steps.len == 2);
    KLY_EXPECT_STR(s.steps.data[0].argv[0], "Pebble at 1 2, Inner");
    KLY_EXPECT_STR(s.steps.data[1].argv[0], "Outer"); /* gone after the include */
    drive_script_free(&s);
    const char *pbad = "include parts/inc.steps WHO\n";
    KLY_REQUIRE(kly_fs_write(main_path, pbad, strlen(pbad)));
    memset(&s, 0, sizeof s);
    KLY_EXPECT(!drive_parse_file(&s, main_path, NULL, 0));
    KLY_EXPECT(strstr(s.error, "main.steps:1: include's arguments are NAME=VALUE, not 'WHO'") != NULL);
    drive_script_free(&s);
    KLY_REQUIRE(kly_fs_write(main_path, main_text, strlen(main_text)));

    /* a file that includes itself stops */
    const char *loop = "include inc.steps\n";
    KLY_REQUIRE(kly_fs_write(inc_path, loop, strlen(loop)));
    memset(&s, 0, sizeof s);
    KLY_EXPECT(!drive_parse_file(&s, main_path, NULL, 0));
    KLY_EXPECT(strstr(s.error, "nested more than 16 deep") != NULL);
    drive_script_free(&s);
    kly_fs_remove_tree(dir);
}

static void expect_error(const char *text, const char *want) {
    DriveScript s;
    bool ok = parse(&s, text);
    KLY_EXPECT(!ok);
    if (!strstr(s.error, want)) kly_test_fail(__FILE__, __LINE__, "error \"%s\" lacks \"%s\"", s.error, want);
    drive_script_free(&s);
}

KLY_TEST(drive_parse_errors_have_line_numbers) {
    expect_error("wait 1\n\nclick\n", "test.steps:3: click takes 1 argument, not 0: click ANCHOR");
    expect_error("click a b\n", "test.steps:1: click takes 1 argument, not 2");
    expect_error("key\n", "test.steps:1: key takes at least 1 argument, not 0");
    expect_error("type \"open\n", "test.steps:1: a quote that is never closed");
    expect_error("type \"a\"b\n", "test.steps:1: text right after a closing quote");
    expect_error("dclik x\n", "unknown step 'dclik' (did you mean dclick?)");
    expect_error("frobnicate\n", "test.steps:1: unknown step 'frobnicate'");
    expect_error("key CTRL+NOPE\n", "test.steps:1: unknown key 'NOPE'");
    expect_error("key HYPER+S\n", "'HYPER' is not a modifier");
    expect_error("type ${MISSING}\n", "test.steps:1: unknown variable ${MISSING} (known: STEPS_DIR, NAME, DIR");
    expect_error("wait soon\n", "test.steps:1: 'soon' is not a frame count");
    expect_error("wait-until x 2.5\n", "'2.5' is not a frame count");
    expect_error("wait-build 30\n", "wait-build takes seconds");
    expect_error("drag-xy 1 2 x 4\n", "'x' is not a number");
    expect_error("menu Save\n", "a menu path names the menu and the item");
    expect_error("include nowhere.steps\n", "test.steps:1: cannot read");
    expect_error("shot ../escape\n", "a shot's name is a file name inside the output folder");

    expect_error("hold W soon\n", "'soon' is not a tick count or a time in seconds");
    expect_error("wait-ticks 1.5s\n", "'1.5s' is not a tick count");
    expect_error("hold NOPE 5\n", "unknown key 'NOPE'");

    DriveScript s;
    KLY_EXPECT(parse(&s, "wait 2.5s\nwait-until x 30s\nwait-build 120s\nwait 10\nscroll viewport.image -1.5\n"));
    drive_script_free(&s);
    /* playtest steps: holds in ticks or seconds, looks, waits in game ticks */
    KLY_REQUIRE(parse(&s, "hold W 60\nhold F 0.5s\nlook -85 20\nwait-ticks 30\n"));
    KLY_REQUIRE(s.steps.len == 4);
    KLY_EXPECT(s.steps.data[0].verb == DRIVE_HOLD && s.steps.data[1].verb == DRIVE_HOLD);
    KLY_EXPECT(s.steps.data[2].verb == DRIVE_LOOK && s.steps.data[3].verb == DRIVE_WAIT_TICKS);
    drive_script_free(&s);
}

/* ---- a run through the editor's UI ---- */

static bool tree_has(const char *dir, const char *needle) {
    KlyPathList names = { 0 };
    if (!kly_fs_list(dir, &names)) return false;
    bool found = false;
    kly_vec_foreach(char *, n, &names) {
        if (found) break;
        KlyStrBuf p = { 0 };
        kly_path_join(&p, dir, *n);
        if (kly_fs_is_dir(kly_sb_cstr(&p))) {
            if ((*n)[0] != '.') found = tree_has(kly_sb_cstr(&p), needle);
        } else {
            char *text = kly_fs_read(kly_sb_cstr(&p), NULL);
            found = text && strstr(text, needle);
            kly_free(text);
        }
        kly_sb_free(&p);
    }
    kly_fs_list_free(&names);
    return found;
}

KLY_TEST(drive_new_project_through_the_ui) {
    char dir[1024], projects[1100], steps[1200];
    snprintf(dir, sizeof dir, "%s/drive_run", kly_test_tmpdir());
    kly_fs_remove_tree(dir);
    snprintf(projects, sizeof projects, "%s/projects", dir);
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    snprintf(steps, sizeof steps, "%.*s%sfixtures/drive/new_project.steps", (int)tests.len, tests.ptr, tests.len ? "/" : "");
    DriveVar vars[] = { { "PROJECTS", projects } };
    DriveScript s = { 0 };
    KLY_REQUIRE(drive_parse_file(&s, steps, vars, 1));
    DriveOptions o = { .out_dir = dir, .projects_dir = projects, .width = 1600, .height = 900 };
    KLY_EXPECT_EQ_INT(drive_run(&s, &o), 0);
    drive_script_free(&s);

    /* what the editor saved */
    char root[1200], world[1300];
    snprintf(root, sizeof root, "%s/DriveTest", projects);
    KLY_EXPECT(kly_fs_exists(root));
    snprintf(world, sizeof world, "%s/worlds", root);
    KLY_EXPECT(tree_has(world, "KlyName name=\"Beacon\""));
    KLY_EXPECT(tree_has(world, "scale 2.5 1.0 1.0"));
    KLY_EXPECT(tree_has(world, "KlyPlayerStart")); /* the First Person template */
    kly_fs_remove_tree(dir);
}

/* A failing step stops the run with its file:line and the closest anchors. */
KLY_TEST(drive_failure_names_the_step) {
    char dir[1024], log_path[1100];
    snprintf(dir, sizeof dir, "%s/drive_fail", kly_test_tmpdir());
    kly_fs_remove_tree(dir);
    kly_fs_mkdirs(dir);
    snprintf(log_path, sizeof log_path, "%s/log.txt", dir);
    DriveScript s;
    KLY_REQUIRE(parse(&s, "start-welcome\nclick \"Create Projekt\"\nquit\n"));
    FILE *log = fopen(log_path, "wb");
    KLY_REQUIRE(log);
    DriveOptions o = { .out_dir = dir, .no_gpu = true, .find_frames = 2, .log = log };
    KLY_EXPECT_EQ_INT(drive_run(&s, &o), 1);
    fclose(log);
    drive_script_free(&s);
    char *text = kly_fs_read(log_path, NULL);
    KLY_REQUIRE(text);
    KLY_EXPECT(strstr(text, "test.steps:2: step failed: click \"Create Projekt\"") != NULL);
    KLY_EXPECT(strstr(text, "no anchor 'Create Projekt'") != NULL);
    KLY_EXPECT(strstr(text, "    Create Project") != NULL); /* the closest name */
    kly_free(text);
    kly_fs_remove_tree(dir);
}
