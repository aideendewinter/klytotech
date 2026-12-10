/* klyto-drive: runs the editor headless and performs a plain-text list of
 * UI steps against it (docs/manual/reference/drive.md).
 *
 * A step file has one step per line: a verb and its arguments, separated
 * by spaces; "double quotes" keep spaces in an argument (\" \\ \n \t
 * inside them); a # that starts a word begins a comment; blank lines are
 * ignored. ${NAME} is replaced by a variable (STEPS_DIR: the folder of the
 * file it is written in; others from the command line), $$ is a dollar
 * sign. `include FILE` reads another step file in place.
 *
 * The steps act through the UI only (clicks on named anchors, typing, keys,
 * drags, the mouse wheel, menus). The only others start the editor, wait,
 * capture screenshots, check what the UI shows, and quit. */
#ifndef KLY_DRIVE_H
#define KLY_DRIVE_H

#include "kly/base.h"
#include "kly/mem.h"

#include <stdio.h>

#define DRIVE_MAX_ARGS 16

typedef enum DriveVerb {
    DRIVE_START,
    DRIVE_START_WELCOME,
    DRIVE_CLICK,
    DRIVE_DCLICK,
    DRIVE_RCLICK,
    DRIVE_HOVER,
    DRIVE_TYPE,
    DRIVE_PASTE,
    DRIVE_KEY,
    DRIVE_HOLD,
    DRIVE_LOOK,
    DRIVE_WAIT_TICKS,
    DRIVE_DRAG,
    DRIVE_DRAG_XY,
    DRIVE_SCROLL_TO,
    DRIVE_SCROLL,
    DRIVE_MENU,
    DRIVE_WAIT,
    DRIVE_WAIT_UNTIL,
    DRIVE_WAIT_GONE,
    DRIVE_WAIT_BUILD,
    DRIVE_SHOT,
    DRIVE_EXPECT_ANCHOR,
    DRIVE_EXPECT_NO_ANCHOR,
    DRIVE_EXPECT_TEXT,
    DRIVE_EXPECT_MESSAGE,
    DRIVE_EXPECT_NO_PROBLEMS,
    DRIVE_EXPECT_SAVED,
    DRIVE_LIST_ANCHORS,
    DRIVE_QUIT,
    DRIVE_VERB_COUNT,
} DriveVerb;

typedef struct DriveStep {
    DriveVerb verb;
    const char *file;    /* the step file it was read from (owned by the script) */
    uint32_t line;       /* 1-based */
    uint32_t argc;
    char *argv[DRIVE_MAX_ARGS];
    char *text;          /* the line as written (trimmed), for messages */
} DriveStep;

typedef struct DriveVar {
    const char *name, *value;
} DriveVar;

typedef struct DriveScript {
    KlyVec(DriveStep) steps;
    KlyVec(char *) files;      /* absolute paths of the files read */
    char error[2048];          /* why parsing failed: "file:line: ..." */
} DriveScript;

/* Reads a step file (and the files it includes). Relative paths of
 * `start` and `include` resolve against the folder of the file they are
 * written in. False with script->error set on the first error. */
bool drive_parse_file(DriveScript *s, const char *path, const DriveVar *vars, uint32_t var_count);
/* The same for text in memory; name is used in messages and base_dir for
 * relative paths (and STEPS_DIR). */
bool drive_parse_text(DriveScript *s, const char *text, const char *name, const char *base_dir, const DriveVar *vars,
                      uint32_t var_count);
void drive_script_free(DriveScript *s);
const char *drive_verb_name(DriveVerb v);

typedef struct DriveOptions {
    const char *out_dir;       /* shots (and the failure shot) go here; required */
    const char *config_dir;    /* the editor's preferences; NULL: <out_dir>/config, emptied first */
    const char *projects_dir;  /* New Project's default location; NULL: <out_dir>/projects */
    const char *project;       /* overrides the folder of `start` steps (and starts there when none does) */
    uint32_t width, height;    /* 0: 1600 x 900 */
    uint32_t settle_frames;    /* frames after each UI action; 0: 3 */
    uint32_t find_frames;      /* frames a step waits for its anchor to appear; 0: 30 */
    bool no_gpu;               /* build frames without rendering (shots are skipped) */
    bool verbose;              /* echo each step */
    bool game_modules;         /* build and host the project's game modules (the editor does) */
    FILE *log;                 /* messages; NULL: stderr */
} DriveOptions;

/* Runs the steps. 0 when every step passed; 1 at the first failure (its
 * file:line, the step and why are logged, and <out_dir>/failure.png is
 * written when there is a GPU). */
int drive_run(const DriveScript *s, const DriveOptions *o);

/* Prints the anchors of the editor's current frame (after starting it on
 * project, or on the welcome screen when NULL): the `--anchors` mode. */
int drive_list_anchors_mode(const DriveOptions *o, const char *prefix);

#endif
