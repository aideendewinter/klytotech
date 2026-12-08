/* klyto-editor: the Klytotech editor executable.
 *
 *   klyto-editor --version
 *   klyto-editor [--project DIR] [--safe-mode] [--light | --dark] [--theme FILE]
 *   klyto-editor --screenshot OUT.png [--project DIR] [--frames N]
 *                     renders offscreen (no window) and writes a PNG
 *   klyto-editor --play-child SHM   the play-mode child (started by the editor)
 *   klyto-editor --generate-child REQUEST   runs a zone generator for the editor
 *   klyto-editor --build-game PROJECT [klyto-build options]
 *                     builds a game (kly/gamebuild.h; the Build Game panel
 *                     runs this in a child process)
 *
 * The windowed path: SDL3 window (platform layer), Vulkan swapchain through
 * the RHI, events fed to the editor, one frame built and presented per
 * loop. Preferences and recent projects live in the user config dir;
 * extensions are loaded from <exe dir>/../extensions. */
#include "kly/audio.h"
#include "kly/char_build.h"
#include "kly/editor.h"
#include "kly/fs.h"
#include "kly/gamebuild.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/platform.h"
#include "kly/thread.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../common/win_console.h"

int self_test(const char *work); /* self_test.c: --self-test */

typedef struct Args {
    const char *project, *theme, *screenshot, *play_child, *self_test;
    bool safe_mode, light, dark;
    int frames;
} Args;

/* Preferences, recent projects, layouts, extension copies: %APPDATA%/Klytotech
 * or $XDG_CONFIG_HOME/klytotech (~/.config/klytotech), never next to the
 * executable (an install may be read-only). */
static void config_dir(char *buf, size_t cap) {
    char base[900];
    if (!kly_platform_user_folder(KLY_USER_FOLDER_CONFIG, base, sizeof base)) snprintf(base, sizeof base, ".");
#if defined(_WIN32)
    snprintf(buf, cap, "%s/Klytotech", base);
#else
    snprintf(buf, cap, "%s/klytotech", base);
#endif
}

static int screenshot(const Args *a, KlyEditorDesc *desc) {
    KlyRhi *rhi = kly_editor_rhi_create(0, false);
    if (!rhi) {
        fprintf(stderr, "klyto-editor: no Vulkan device for offscreen rendering\n");
        return 1;
    }
    desc->rhi = rhi;
    KlyEditor *ed = kly_editor_create(desc);
    if (a->project && !kly_editor_open_project(ed, a->project)) fprintf(stderr, "klyto-editor: cannot open %s\n", a->project);
    const uint32_t w = 1280, h = 800;
    uint8_t *px = kly_alloc((size_t)w * h * 4);
    for (int i = 0; i < (a->frames > 0 ? a->frames : 3); i++) kly_editor_frame(ed, 1.0f / 60.0f, w, h);
    bool ok = kly_editor_render_offscreen(ed, px) && kly_editor_write_png(a->screenshot, px, w, h);
    KlyEditorFrameStats st = kly_editor_frame_stats(ed);
    printf("frame: build %.3f ms, render %.3f ms, scene %.3f ms, %u vertices, %u draws, %u resident zones\n",
           st.build_ms, st.render_ms, st.scene_ms, st.vertices, st.draw_cmds, st.resident_zones);
    kly_free(px);
    kly_editor_destroy(ed);
    kly_editor_rhi_destroy(rhi);
    return ok ? 0 : 1;
}

/* ---- the host: the OS's file dialogs and clipboard for the editor ---- */

typedef struct Host {
    KlyPlatform *plat;
    KlyWindow *win;
    KlyEditor *ed;
} Host;

typedef struct DialogWait {
    KlyEditor *ed;
    uint32_t id;
} DialogWait;

static void dialog_done(void *user, const char *const *paths, uint32_t count, const char *error) {
    DialogWait *w = user;
    kly_editor_dialog_result(w->ed, w->id, paths, count, error);
    kly_free(w);
}

static bool host_dialog(void *user, KlyEditor *ed, const KlyEditorDialogRequest *req) {
    Host *h = user;
    KlyFileDialogFilter filters[16];
    uint32_t nf = req->filter_count < 16 ? req->filter_count : 16;
    for (uint32_t i = 0; i < nf; i++) filters[i] = (KlyFileDialogFilter){ req->filters[i].name, req->filters[i].pattern };
    static const KlyFileDialogKind kinds[] = { KLY_FILE_DIALOG_OPEN_FOLDER, KLY_FILE_DIALOG_OPEN_FILE, KLY_FILE_DIALOG_SAVE_FILE };
    DialogWait *w = KLY_NEW(DialogWait);
    w->ed = ed;
    w->id = req->id;
    KlyFileDialogDesc d = { .kind = kinds[req->kind], .parent = h->win, .title = req->title,
                            .default_location = req->default_location, .filters = filters, .filter_count = nf,
                            .allow_many = req->allow_many };
    if (!kly_platform_file_dialog(h->plat, &d, dialog_done, w)) {
        kly_free(w);
        return false;
    }
    return true;
}

static void host_set_clipboard(void *user, const char *text) { kly_platform_clipboard_set(((Host *)user)->plat, text); }
static char *host_get_clipboard(void *user) { return kly_platform_clipboard_get(((Host *)user)->plat); }

static int windowed(const Args *a, KlyEditorDesc *desc) {
    KlyPlatform *plat = kly_platform_create(&(KlyPlatformDesc){ .app_name = "Klytotech Editor" });
    if (!plat) return 1;
    kly_platform_vulkan_load(plat, NULL);
    KlyWindow *win = kly_window_create(plat, &(KlyWindowDesc){ .title = "Klytotech", .width = 1600, .height = 960,
                                                               .resizable = true, .high_dpi = true, .vulkan = true });
    if (!win) {
        kly_platform_destroy(plat);
        return 1;
    }
    KlyWindowHandles hw;
    kly_window_native_handles(win, &hw);
    KlyRhi *rhi = kly_editor_rhi_create(kly_editor_window_system(hw.system), false);
    int32_t pw, ph;
    kly_window_pixel_size(win, &pw, &ph);
    KlySwapchain *sc = rhi ? kly_editor_swapchain_create(rhi, hw.system, hw.display, hw.window, hw.window_id, (uint32_t)pw, (uint32_t)ph) : NULL;
    if (!sc) fprintf(stderr, "klyto-editor: no swapchain for '%s'; running without presenting\n", hw.system);
    desc->rhi = rhi;
    desc->ui_scale = kly_window_display_scale(win);
    Host host = { plat, win, NULL };
    KlyEditorHost eh = { .user = &host, .show_dialog = host_dialog, .set_clipboard = host_set_clipboard,
                         .get_clipboard = host_get_clipboard };
    desc->host = &eh;
    /* previews' sounds (the Effects panel's cues); none without a device */
    KlyAudio *audio = kly_audio_create(&(KlyAudioDesc){ 0 });
    KlyAudioDevice *audio_dev = audio ? kly_platform_audio_open(plat, kly_audio_sample_rate(audio), kly_audio_channels(audio),
                                                                kly_audio_device_callback, audio)
                                      : NULL;
    if (!audio_dev && audio) {
        kly_audio_destroy(audio);
        audio = NULL;
    }
    desc->audio = audio;
    KlyEditor *ed = kly_editor_create(desc);
    host.ed = ed;
    char title[256] = "";
    if (a->project) kly_editor_open_project(ed, a->project);
    uint64_t last = kly_time_ns(); // determinism: frame timing (presentation only)
    bool running = true, resize = false, text_input = false;
    while (running) {
        kly_platform_pump(plat);
        KlyEvent ev;
        while (kly_platform_poll_event(plat, &ev)) {
            if (ev.type == KLY_EVENT_WINDOW_PIXEL_RESIZED) resize = true;
            if (ev.type == KLY_EVENT_DROP_FILE) { /* files dragged in from the OS: imported */
                const char *path = kly_platform_dropped_file(plat, ev.drop.index);
                if (path) kly_editor_drop_file(ed, path, ev.drop.x, ev.drop.y);
                continue;
            }
            kly_editor_feed(ed, &ev);
        }
        uint64_t now = kly_time_ns(); // determinism: frame timing (presentation only)
        float dt = (float)((double)(now - last) / 1e9);
        last = now;
        kly_window_pixel_size(win, &pw, &ph);
        if (pw <= 0 || ph <= 0) {
            kly_thread_sleep_ms(16);
            continue;
        }
        if (resize && sc) {
            kly_editor_swapchain_resize(rhi, sc, (uint32_t)pw, (uint32_t)ph);
            resize = false;
        }
        running = kly_editor_frame(ed, dt, (uint32_t)pw, (uint32_t)ph);
        if (audio) kly_audio_update(audio);
        bool want_text = kly_editor_wants_text_input(ed); /* SDL sends text only while asked to */
        if (want_text != text_input) {
            if (want_text) kly_window_start_text_input(win);
            else kly_window_stop_text_input(win);
            text_input = want_text;
        }
        if (strcmp(title, kly_editor_window_title(ed)) != 0) { /* "Name* - Klytotech" while unsaved */
            snprintf(title, sizeof title, "%s", kly_editor_window_title(ed));
            kly_window_set_title(win, title);
        }
        if (sc && !kly_editor_present(ed, sc)) resize = true;
        if (!sc) kly_thread_sleep_ms(16);
    }
    /* Dialogs still open are answered nowhere: the platform drops their
     * answers (it is no longer pumped for this editor). */
    kly_editor_destroy(ed);
    if (audio_dev) kly_platform_audio_close(audio_dev);
    if (audio) kly_audio_destroy(audio);
    if (sc) kly_editor_swapchain_destroy(rhi, sc);
    if (rhi) kly_editor_rhi_destroy(rhi);
    kly_window_destroy(win);
    kly_platform_destroy(plat);
    return 0;
}

int main(int argc, char **argv) {
    kly_app_attach_console();
    Args a = { 0 };
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--version") == 0) {
            printf("klyto-editor %s\n", kly_version());
            return 0;
        }
        /* the rest are klyto-build's arguments (argv[i] stands in for its name) */
        if (strcmp(argv[i], "--build-game") == 0) {
            kly_char_build_register_game_build_step(); /* the project's own character parts and wear */
            return kly_game_build_main(argc - i, argv + i);
        }
        if (strcmp(argv[i], "--play-child") == 0 && i + 1 < argc) a.play_child = argv[++i];
        else if (strcmp(argv[i], "--generate-child") == 0 && i + 1 < argc) return kly_editor_gen_child_main(argv[++i]);
        else if (strcmp(argv[i], "--project") == 0 && i + 1 < argc) a.project = argv[++i];
        else if (strcmp(argv[i], "--theme") == 0 && i + 1 < argc) a.theme = argv[++i];
        else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) a.screenshot = argv[++i];
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) a.frames = atoi(argv[++i]);
        else if (strcmp(argv[i], "--safe-mode") == 0) a.safe_mode = true;
        else if (strcmp(argv[i], "--light") == 0 || strcmp(argv[i], "--dark") == 0) {
            a.light = argv[i][2] == 'l'; /* the last one given wins */
            a.dark = !a.light;
        }
        else if (strcmp(argv[i], "--self-test") == 0 && i + 1 < argc) a.self_test = argv[++i];
        else if (argv[i][0] != '-' && !a.project) a.project = argv[i]; /* a folder or its project.kproj (file association) */
        else {
            fprintf(stderr, "usage: klyto-editor [PROJECT | --project DIR] [--safe-mode] [--light | --dark] [--theme FILE]\n"
                            "       klyto-editor --screenshot OUT.png [--project DIR] [--frames N]\n"
                            "       klyto-editor --self-test WORK_DIR\n"
                            "       klyto-editor --version\n");
            return 2;
        }
    }
    char project_dir[1024];
    if (a.project) {
        KlyStr p = kly_str(a.project);
        if (kly_str_eq_c(kly_path_extension(p), "kproj")) { /* opened from a .kproj file */
            KlyStr dir = kly_path_dirname(p);
            snprintf(project_dir, sizeof project_dir, "%.*s", KLY_STR_ARG(dir));
            a.project = project_dir[0] ? project_dir : ".";
        }
    }
    if (a.play_child) return kly_editor_play_child_main(a.play_child);
    if (a.self_test) return self_test(a.self_test);
    char cfg[1024], exe[1024], ext[1100];
    config_dir(cfg, sizeof cfg);
    const char *dirs[1];
    uint32_t ndirs = 0;
    if (kly_editor_self_exe(exe, sizeof exe)) {
        KlyStr d = kly_path_dirname(kly_str(exe));
        snprintf(ext, sizeof ext, "%.*s/../extensions", KLY_STR_ARG(d));
        dirs[ndirs++] = ext;
    }
    KlyEditorDesc desc = { .config_dir = cfg, .safe_mode = a.safe_mode, .theme_path = a.theme, .light_theme = a.light,
                           .dark_theme = a.dark,
                           .extension_dirs = dirs, .extension_dir_count = ndirs };
    return a.screenshot ? screenshot(&a, &desc) : windowed(&a, &desc);
}
