/* Klytotech editor — the Build Game panel: the project built into a game
 * players run (kly/gamebuild.h).
 *
 * The build runs in a child process (KlyEditorDesc.build_child_exe, by
 * default this executable with --build-game): it uses process-wide engine
 * state the editor holds too, and a build that fails badly must not take
 * the editor down. The child appends its log to
 * <project>/.klyto/build/gamebuild.log ("@progress <fraction> <stage>",
 * the log lines, "@result ok <exe>" / "@result failed <n>", "@zip <path>");
 * the panel reads what was added every frame. Error and warning lines
 * (compiler output, failed cooks) go to the Problems panel. The panel's
 * settings are kept in <project>/.klyto/gamebuild.kdl. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "ed_ipc.h"
#include "kly/editor_modules.h"
#include "kly/fs.h"
#include "kly/gamebuild.h"
#include "kly/kdl.h"
#include "kly/log.h"
#include "kly/module.h"
#include "kly/platform.h"

#include <stdio.h>
#include <stdlib.h>

typedef struct EdGameBuild {
    /* settings */
    int64_t target, config;
    bool zip;
    char output[1024];
    /* the build in flight or last finished */
    EdProc *proc;
    KlyEditorGameBuildState state;
    char log_path[1100];
    size_t log_read;            /* bytes of the log file taken in */
    KlyStrBuf log;              /* lines shown */
    KlyStrBuf partial;          /* a line not finished yet */
    float progress;
    char stage[128];
    bool result_ok;
    bool cancelled;             /* the last build was cancelled (not failed) */
    char game_dir[1100], exe[1100], zip_path[1100];
    KlyModuleDiagnostics diags;
    uint32_t errors;
    bool scroll;                /* keep the log at its end */
    EdProc *run;                /* the game, started by Run */
} EdGameBuild;

static EdGameBuild *gb(KlyEditor *ed) {
    if (!ed->gamebuild) {
        EdGameBuild *g = KLY_NEW(EdGameBuild);
        g->target = kly_build_target_host();
        g->config = KLY_BUILD_RELEASE;
        if (ed->root[0]) snprintf(g->output, sizeof g->output, "%s/builds", ed->root);
        /* the project's last settings */
        char path[700];
        snprintf(path, sizeof path, "%s/.klyto/gamebuild.kdl", ed->root);
        KlyKdlDoc d;
        kly_kdl_init(&d);
        if (ed->root[0] && kly_fs_exists(path) && kly_kdl_parse_file(&d, path)) {
            const KlyKdlNode *n;
            KlyBuildTarget t;
            if ((n = kly_kdl_child(&d.root, "target")) && kly_build_target_parse(kly_kdl_as_str(kly_kdl_get_arg(n, 0), ""), &t))
                g->target = t;
            if ((n = kly_kdl_child(&d.root, "config")))
                g->config = strcmp(kly_kdl_as_str(kly_kdl_get_arg(n, 0), ""), "debug") == 0 ? KLY_BUILD_DEBUG : KLY_BUILD_RELEASE;
            if ((n = kly_kdl_child(&d.root, "zip"))) g->zip = kly_kdl_as_bool(kly_kdl_get_arg(n, 0), false);
            if ((n = kly_kdl_child(&d.root, "output")) && kly_kdl_as_str(kly_kdl_get_arg(n, 0), "")[0])
                snprintf(g->output, sizeof g->output, "%s", kly_kdl_as_str(kly_kdl_get_arg(n, 0), ""));
        }
        kly_kdl_free(&d);
        ed->gamebuild = g;
    }
    return ed->gamebuild;
}

static void save_settings(KlyEditor *ed) {
    EdGameBuild *g = gb(ed);
    if (!ed->root[0]) return;
    KlyKdlDoc d;
    kly_kdl_init(&d);
    kly_kdl_arg(&d, kly_kdl_add(&d, NULL, "target"), kly_kdl_str(&d, kly_build_target_name((KlyBuildTarget)g->target)));
    kly_kdl_arg(&d, kly_kdl_add(&d, NULL, "config"), kly_kdl_str(&d, kly_build_config_name((KlyBuildConfig)g->config)));
    kly_kdl_arg(&d, kly_kdl_add(&d, NULL, "zip"), kly_kdl_bool(g->zip));
    kly_kdl_arg(&d, kly_kdl_add(&d, NULL, "output"), kly_kdl_str(&d, g->output));
    char dir[700], path[720];
    snprintf(dir, sizeof dir, "%s/.klyto", ed->root);
    kly_fs_mkdirs(dir);
    snprintf(path, sizeof path, "%s/gamebuild.kdl", dir);
    if (!kly_kdl_write_file(&d, path)) kly_log_warn("editor: can't write %s", path);
    kly_kdl_free(&d);
}

const char *ed_gamebuild_output(KlyEditor *ed) { return gb(ed)->output; }

void ed_gamebuild_output_picked(KlyEditor *ed, const char *path) {
    EdGameBuild *g = gb(ed);
    snprintf(g->output, sizeof g->output, "%s", path);
    save_settings(ed);
}

static void clear_result(EdGameBuild *g) {
    kly_sb_clear(&g->log);
    kly_sb_clear(&g->partial);
    kly_module_diagnostics_free(&g->diags);
    g->errors = 0;
    g->log_read = 0;
    g->progress = 0;
    g->stage[0] = g->game_dir[0] = g->exe[0] = g->zip_path[0] = 0;
    g->result_ok = false;
}

/* One line of the child's log. */
static void take_line(EdGameBuild *g, const char *line) {
    if (strncmp(line, "@progress ", 10) == 0) {
        char *end = NULL;
        double f = strtod(line + 10, &end);
        g->progress = (float)KLY_CLAMP(f, 0.0, 1.0);
        while (end && *end == ' ') end++;
        snprintf(g->stage, sizeof g->stage, "%s", end ? end : "");
        return;
    }
    if (strncmp(line, "@result ok ", 11) == 0) {
        g->result_ok = true;
        snprintf(g->exe, sizeof g->exe, "%s", line + 11);
        KlyStr d = kly_path_dirname(kly_str(g->exe));
        snprintf(g->game_dir, sizeof g->game_dir, "%.*s", KLY_STR_ARG(d));
        return;
    }
    if (strncmp(line, "@result ", 8) == 0) return;
    if (strncmp(line, "@zip ", 5) == 0) {
        snprintf(g->zip_path, sizeof g->zip_path, "%s", line + 5);
        return;
    }
    kly_sb_append_c(&g->log, line);
    kly_sb_append_char(&g->log, '\n');
    g->scroll = true;
}

static void read_log(EdGameBuild *g) {
    size_t size = 0;
    char *d = g->log_path[0] ? kly_fs_read(g->log_path, &size) : NULL;
    if (d && size > g->log_read) {
        kly_sb_append(&g->partial, (KlyStr){ d + g->log_read, size - g->log_read });
        g->log_read = size;
        /* the complete lines */
        char *s = g->partial.data, *end = s + g->partial.len;
        char *nl;
        while (s < end && (nl = memchr(s, '\n', (size_t)(end - s)))) {
            *nl = 0;
            if (nl > s && nl[-1] == '\r') nl[-1] = 0;
            take_line(g, s);
            s = nl + 1;
        }
        size_t rest = (size_t)(end - s);
        memmove(g->partial.data, s, rest);
        g->partial.len = rest;
        if (g->partial.data) g->partial.data[rest] = 0;
    }
    kly_free(d);
}

static void finish(KlyEditor *ed, int code) {
    EdGameBuild *g = gb(ed);
    read_log(g);
    if (g->partial.len) {
        char *last = kly_strdup(kly_sb_cstr(&g->partial));
        kly_sb_clear(&g->partial);
        take_line(g, last);
        kly_free(last);
    }
    ed_proc_free(g->proc);
    g->proc = NULL;
    kly_module_diagnostics_free(&g->diags);
    kly_module_parse_diagnostics(kly_sb_cstr(&g->log), &g->diags);
    g->errors = 0;
    kly_vec_foreach(KlyModuleDiagnostic, d, &g->diags) g->errors += d->severity == KLY_DIAG_ERROR;
    bool ok = code == 0 && g->result_ok;
    g->state = ok ? KLY_EDITOR_GAME_BUILD_SUCCEEDED : KLY_EDITOR_GAME_BUILD_FAILED;
    if (ok) {
        g->progress = 1.0f;
        snprintf(g->stage, sizeof g->stage, "Done");
        ed_toast(ed, "Game built: %s", g->game_dir);
    } else {
        if (!g->errors) {
            /* died without saying why (a crash, killed): a problem of its own */
            char msg[160];
            snprintf(msg, sizeof msg, "error: the build stopped (exit code %d) before it finished\n", code);
            kly_sb_append_c(&g->log, msg);
            kly_module_parse_diagnostics(msg, &g->diags);
            g->errors = 1;
        }
        snprintf(g->stage, sizeof g->stage, "Failed");
        ed_toast(ed, "Game build failed: %u error%s (see Problems)", g->errors, g->errors == 1 ? "" : "s");
        kly_editor_show_panel(ed, "Problems", true);
    }
}

void ed_gamebuild_update(KlyEditor *ed) {
    EdGameBuild *g = ed->gamebuild;
    if (!g) return;
    if (g->run) {
        int code;
        if (ed_proc_poll(g->run, &code)) {
            ed_proc_free(g->run);
            g->run = NULL;
        }
    }
    if (!g->proc) return;
    read_log(g);
    int code = 0;
    if (ed_proc_poll(g->proc, &code)) finish(ed, code);
}

void ed_gamebuild_free(KlyEditor *ed) {
    EdGameBuild *g = ed->gamebuild;
    if (!g) return;
    if (g->proc) {
        ed_proc_kill(g->proc); /* the folder is left incomplete: players refuse it */
        ed_proc_wait(g->proc, 5000, NULL);
        ed_proc_free(g->proc);
    }
    ed_proc_free(g->run);
    kly_sb_free(&g->log);
    kly_sb_free(&g->partial);
    kly_module_diagnostics_free(&g->diags);
    kly_free(g);
    ed->gamebuild = NULL;
}

/* ---- public API ---- */

KlyEditorGameBuildSettings kly_editor_game_build_settings(KlyEditor *ed) {
    EdGameBuild *g = gb(ed);
    return (KlyEditorGameBuildSettings){ .target = (uint32_t)g->target, .config = (uint32_t)g->config, .zip = g->zip,
                                         .output_dir = g->output };
}

void kly_editor_set_game_build_settings(KlyEditor *ed, const KlyEditorGameBuildSettings *s) {
    EdGameBuild *g = gb(ed);
    if (s->target < KLY_BUILD_TARGET_COUNT) g->target = s->target;
    g->config = s->config == KLY_BUILD_DEBUG ? KLY_BUILD_DEBUG : KLY_BUILD_RELEASE;
    g->zip = s->zip;
    if (s->output_dir) snprintf(g->output, sizeof g->output, "%s", s->output_dir);
    save_settings(ed);
}

bool kly_editor_build_game(KlyEditor *ed) {
    if (!ed->project || !ed->root[0]) return false;
    EdGameBuild *g = gb(ed);
    if (g->proc) return false;
    kly_editor_save_all(ed); /* the build reads the files */
    save_settings(ed);
    /* the project's character parts and wear: the editor's compiles in
     * flight finish first (the build compiles what changed since itself,
     * with the same code, and copies the cooked character folder) */
    kly_editor_assets_poll(ed);
    ed_asset_charsrc_wait(ed);
    clear_result(g);
    g->cancelled = false;
    char dir[700];
    snprintf(dir, sizeof dir, "%s/.klyto/build", ed->root);
    kly_fs_mkdirs(dir);
    snprintf(g->log_path, sizeof g->log_path, "%s/gamebuild.log", dir);
    kly_fs_remove(g->log_path);

    /* klyto-build's arguments (after its name) */
    const char *args[16];
    uint32_t n = 0;
    args[n++] = ed->root;
    args[n++] = "-o";
    args[n++] = g->output[0] ? g->output : dir;
    args[n++] = "--target";
    args[n++] = kly_build_target_name((KlyBuildTarget)g->target);
    args[n++] = g->config == KLY_BUILD_DEBUG ? "--debug" : "--release";
    if (g->zip) args[n++] = "--zip";
    args[n++] = "--log";
    args[n++] = g->log_path;
    args[n++] = "--progress";
    args[n++] = "--quiet";
    KlyStrBuf env = { 0 };
    for (uint32_t i = 0; i < n; i++) kly_sb_appendf(&env, "%s%s", i ? "\n" : "", args[i]);

    const char *argv[40];
    uint32_t k = 0;
    char self[1024];
    const char *exe = ed->desc.build_child_exe;
    if (exe) {
        argv[k++] = exe;
        for (uint32_t i = 0; i < ed->desc.build_child_arg_count && k < 20; i++) argv[k++] = ed->desc.build_child_args[i];
    } else {
        if (!kly_editor_self_exe(self, sizeof self)) {
            kly_sb_free(&env);
            ed_toast(ed, "Can't start the build: this executable's path is unknown");
            return false;
        }
        exe = self;
        argv[k++] = exe;
        argv[k++] = "--build-game";
        for (uint32_t i = 0; i < n; i++) argv[k++] = args[i];
    }
    argv[k] = NULL;
    g->proc = ed_proc_spawn(exe, argv, "KLY_BUILD_ARGS", kly_sb_cstr(&env));
    kly_sb_free(&env);
    if (!g->proc) {
        g->state = KLY_EDITOR_GAME_BUILD_FAILED;
        snprintf(g->stage, sizeof g->stage, "Failed");
        kly_sb_appendf(&g->log, "error: can't start the build (%s)\n", exe);
        kly_module_parse_diagnostics(kly_sb_cstr(&g->log), &g->diags);
        g->errors = 1;
        return false;
    }
    g->state = KLY_EDITOR_GAME_BUILD_RUNNING;
    snprintf(g->stage, sizeof g->stage, "Starting");
    kly_sb_appendf(&g->log, "Building %s for %s (%s) into %s\n", ed->root,
                   kly_build_target_label((KlyBuildTarget)g->target), kly_build_config_name((KlyBuildConfig)g->config),
                   args[2]);
    return true;
}

KlyEditorGameBuildStatus kly_editor_game_build_status(KlyEditor *ed) {
    EdGameBuild *g = gb(ed);
    ed_gamebuild_update(ed);
    bool ok = g->state == KLY_EDITOR_GAME_BUILD_SUCCEEDED;
    return (KlyEditorGameBuildStatus){ .state = g->state, .progress = g->progress, .stage = g->stage,
                                       .log = kly_sb_cstr(&g->log), .errors = g->errors,
                                       .game_dir = ok ? g->game_dir : "", .executable = ok ? g->exe : "",
                                       .zip = ok ? g->zip_path : "",
                                       .cancelled = g->state == KLY_EDITOR_GAME_BUILD_FAILED && g->cancelled };
}

bool kly_editor_game_build_wait(KlyEditor *ed, uint32_t timeout_ms) {
    EdGameBuild *g = gb(ed);
    if (!g->proc) return true;
    int code = 0;
    if (!ed_proc_wait(g->proc, timeout_ms, &code)) {
        read_log(g);
        return false;
    }
    finish(ed, code);
    return true;
}

void kly_editor_game_build_cancel(KlyEditor *ed) {
    EdGameBuild *g = gb(ed);
    if (!g->proc) return;
    ed_proc_kill(g->proc);
    ed_proc_wait(g->proc, 5000, NULL);
    ed_proc_free(g->proc);
    g->proc = NULL;
    read_log(g);
    kly_sb_append_c(&g->log, "Cancelled.\n");
    g->state = KLY_EDITOR_GAME_BUILD_FAILED;
    g->cancelled = true;
    g->errors = 0;
    snprintf(g->stage, sizeof g->stage, "Cancelled");
}

bool kly_editor_game_build_run(KlyEditor *ed) {
    EdGameBuild *g = gb(ed);
    if (g->state != KLY_EDITOR_GAME_BUILD_SUCCEEDED || g->target != (int64_t)kly_build_target_host() || !kly_fs_exists(g->exe))
        return false;
    if (g->run) {
        ed_proc_free(g->run);
        g->run = NULL;
    }
    const char *argv[2] = { g->exe, NULL };
    g->run = ed_proc_spawn(g->exe, argv, NULL, NULL);
    return g->run != NULL;
}

/* ---- Problems ---- */

uint32_t ed_gamebuild_problem_count(const KlyEditor *ed, uint32_t *errors) {
    const EdGameBuild *g = ed->gamebuild;
    uint32_t n = 0, e = 0;
    if (g)
        kly_vec_foreach(KlyModuleDiagnostic, d, &g->diags) {
            if (d->severity == KLY_DIAG_NOTE) continue;
            n++;
            e += d->severity == KLY_DIAG_ERROR;
        }
    if (errors) *errors = e;
    return n;
}

void ed_gamebuild_problems(KlyEditor *ed, int *row) {
    EdGameBuild *g = ed->gamebuild;
    if (!g || !g->diags.len) return;
    kly_vec_foreach(KlyModuleDiagnostic, d, &g->diags) {
        if (d->severity == KLY_DIAG_NOTE) continue;
        const char *icon = d->severity == KLY_DIAG_ERROR ? KUI_ICON_ERROR : KUI_ICON_WARNING;
        const char *file = ed_files_rel(ed, d->file);
        char label[1200];
        if (d->line) snprintf(label, sizeof label, "%s Build Game: %s:%u: %s##gb%d", icon, file, d->line, d->message, (*row)++);
        else snprintf(label, sizeof label, "%s Build Game: %s%s%s##gb%d", icon, file, file[0] ? ": " : "", d->message, (*row)++);
        if (d->severity == KLY_DIAG_ERROR) igPushStyleColor_Vec4(ImGuiCol_Text, (ImVec4){ 1.0f, 0.5f, 0.45f, 1.0f });
        bool open = igSelectable_Bool(label, false, ImGuiSelectableFlags_AllowDoubleClick, (ImVec2){ 0, 0 });
        if (d->severity == KLY_DIAG_ERROR) igPopStyleColor(1);
        if (open && d->file[0]) kly_editor_open_source_at(ed, d->file, d->line, d->column);
        else if (open) kly_editor_show_panel(ed, "Build Game", true);
        if (igIsItemHovered(0)) igSetTooltip("%s", d->file[0] ? "From the last game build: click to open" : "From the last game build");
    }
}

/* ---- the panel ---- */

static void open_folder(const char *path) {
    KlyStrBuf url = { 0 };
    kly_sb_appendf(&url, "file://%s%s", path[0] == '/' ? "" : "/", path);
    if (!kly_platform_open_url(kly_sb_cstr(&url))) kly_log_warn("editor: can't open %s", path);
    kly_sb_free(&url);
}

void ed_gamebuild_panel(KlyEditor *ed, void *user) {
    KLY_UNUSED(user);
    if (!ed->project) {
        kui_text_dim("Open a project to build its game.");
        return;
    }
    EdGameBuild *g = gb(ed);
    bool running = g->proc != NULL;
    static const char *const targets[] = { "Linux x86_64", "Windows x86_64" };
    static const int64_t target_values[] = { KLY_BUILD_LINUX_X64, KLY_BUILD_WINDOWS_X64 };
    static const char *const configs[] = { "Release", "Debug" };
    static const int64_t config_values[] = { KLY_BUILD_RELEASE, KLY_BUILD_DEBUG };
    if (running) igBeginDisabled(true);
    bool changed = false;
    if (kui_props_begin("gamebuild")) {
        changed |= kui_prop_enum("Target", &g->target, targets, target_values, 2);
        changed |= kui_prop_enum("Configuration", &g->config, configs, config_values, 2);
        kui_prop_text("Output folder", g->output, sizeof g->output);
        changed |= kui_edit_finished();
        changed |= kui_prop_bool("Zip", &g->zip);
        kui_props_end();
    }
    if (kui_button(KUI_ICON_FOLDER_OPEN "  Choose Output Folder...")) ed_dialog_request(ed, ED_DIALOG_BUILD_OUTPUT);
    kui_tooltip("The game goes in a folder of its own in here: <Game>-<version>-<target>");
    if (changed) save_settings(ed);
    if (running) igEndDisabled();

    kui_spacing();
    if (!running) {
        if (kui_button_primary(KUI_ICON_HAMMER "  Build")) kly_editor_build_game(ed);
        kui_tooltip("Saves, then cooks every asset, compiles shaders and game code for the target, "
                    "and copies the player and licences into the output folder");
    } else if (kui_button(KUI_ICON_STOP "  Cancel")) {
        kly_editor_game_build_cancel(ed);
    }
    bool ok = g->state == KLY_EDITOR_GAME_BUILD_SUCCEEDED;
    if (ok) {
        kui_same_line();
        if (kui_button(KUI_ICON_FOLDER "  Open Output Folder")) open_folder(g->game_dir);
        bool host = g->target == (int64_t)kly_build_target_host();
        kui_same_line();
        if (!host) igBeginDisabled(true);
        if (kui_button(KUI_ICON_PLAY "  Run") && !kly_editor_game_build_run(ed)) ed_toast(ed, "Can't start the game");
        if (!host) igEndDisabled();
        if (!host) kui_tooltip("Builds for another system run there");
    }
    if (g->state != KLY_EDITOR_GAME_BUILD_IDLE) {
        char overlay[160];
        snprintf(overlay, sizeof overlay, "%s", g->stage);
        igProgressBar(g->progress, ed_v2(-1, 0), overlay);
        if (g->state == KLY_EDITOR_GAME_BUILD_FAILED && g->cancelled) {
            kui_text_dim("Cancelled");
            ed_kui_anchor("gamebuild.cancelled");
        } else if (g->state == KLY_EDITOR_GAME_BUILD_FAILED) {
            kui_text_error("%u error%s: see Problems", g->errors, g->errors == 1 ? "" : "s");
            ed_kui_anchor("gamebuild.errors");
        }
        else if (ok)
            kui_text_accent("Built %s%s%s", g->game_dir, g->zip_path[0] ? " and " : "", g->zip_path);
    }
    kui_separator();
    igBeginChild_Str("##gamebuild_log", ed_v2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
    if (ed->font_mono) igPushFont(ed->font_mono, 0.0f);
    if (g->log.len) igTextUnformatted(g->log.data, g->log.data + g->log.len);
    else igTextDisabled("The build log appears here.");
    if (ed->font_mono) igPopFont();
    if (g->scroll) {
        igSetScrollHereY(1.0f);
        g->scroll = false;
    }
    igEndChild();
}
