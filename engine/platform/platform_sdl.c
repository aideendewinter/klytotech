/* Klytotech platform — SDL3 backend: init, windows, events, Vulkan hooks,
 * gamepads and the audio device. The only file that includes SDL. */
#include "platform_internal.h"

#include "kly/log.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__) || defined(__FreeBSD__)
#include <dlfcn.h>
#include <stddef.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#define KLY_X11_GUARD 1
#else
#define KLY_X11_GUARD 0
#endif

/* Our enums are laid out like SDL's (USB HID scancodes, SDL gamepad order),
 * so translation is a range-checked cast. Keep them in lockstep. */
_Static_assert((int)KLY_KEY_A == (int)SDL_SCANCODE_A && (int)KLY_KEY_RGUI == (int)SDL_SCANCODE_RGUI &&
                   (int)KLY_KEY_KP_PERIOD == (int)SDL_SCANCODE_KP_PERIOD &&
                   (int)KLY_KEY_F12 == (int)SDL_SCANCODE_F12,
               "KlyKey must match SDL scancodes");
_Static_assert((int)KLY_PAD_MISC1 == (int)SDL_GAMEPAD_BUTTON_MISC1 &&
                   (int)KLY_PAD_DPAD_RIGHT == (int)SDL_GAMEPAD_BUTTON_DPAD_RIGHT &&
                   (int)KLY_PAD_LEFT_SHOULDER == (int)SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,
               "KlyGamepadButton must match SDL");
_Static_assert((int)KLY_PAD_RIGHT_TRIGGER == (int)SDL_GAMEPAD_AXIS_RIGHT_TRIGGER &&
                   (int)KLY_PAD_LEFT_Y == (int)SDL_GAMEPAD_AXIS_LEFTY,
               "KlyGamepadAxis must match SDL");

typedef struct OpenPad {
    SDL_JoystickID id;
    SDL_Gamepad *pad;
} OpenPad;

struct KlyPlatform {
    bool headless;
    bool vulkan_loaded;
    KlyVec(KlyEvent) queue;
    uint32_t head;
    KlyVec(char *) drops;  /* KLY_EVENT_DROP_FILE paths, freed with the drained queue */
    KlyVec(OpenPad) pads;
    DisplayLink link;   /* the display connection: live, lost, or down until a reconnect */
};

static void drops_free(KlyPlatform *p);

struct KlyWindow {
    KlyPlatform *platform;
    SDL_Window *sdl;
    KlyWindowMode mode;
    /* Full screen emulated by a borderless window over the display (WSLg),
     * and the windowed placement to go back to. */
    bool emulated;
    int saved_x, saved_y, saved_w, saved_h;
};

struct KlyAudioDevice {
    SDL_AudioStream *stream;
    KlyAudioDeviceFn fn;
    void *user;
    uint32_t channels;
    float *scratch;
    uint32_t scratch_frames;
    bool own_subsystem; /* opened without a platform: SDL's audio part is ours */
};

static bool g_platform_live;
static void dialogs_deliver(bool drop); /* file dialogs, at the end */

/* ---- a lost X connection ----
 * Xlib's reaction to a dropped connection is to print "XIO: fatal IO
 * error" and exit(1): SDL doesn't replace it, so a display server going
 * away (WSLg's compositor crashing, an X server restart) ended the process.
 * With libX11 1.7+ both the IO error handler and the per-display exit
 * handler can return instead: Xlib marks the display dead, later calls on
 * it fail and Vulkan's WSI reports the surface lost. Xlib then refuses
 * requests that don't fit its (never flushed) 16 KiB buffer, so from then
 * on the platform keeps SDL away from the display while running (no event
 * pumping, no window changes), and lets only teardown through: destroying
 * a window, the platform, or kly_platform_reconnect (SDL's video
 * subsystem quit, which closes the dead display, and initialised again on
 * DISPLAY). It reports kly_platform_display_lost and a KLY_EVENT_QUIT. */
static _Atomic bool g_display_lost;
#define DISPLAY_LOST() atomic_load(&g_display_lost)

#if KLY_X11_GUARD
typedef int (*XIoErrorFn)(void *display);
typedef XIoErrorFn (*XSetIoErrorFn)(XIoErrorFn fn);
typedef void (*XIoExitFn)(void *display, void *user);
typedef void (*XSetIoExitFn)(void *display, XIoExitFn fn, void *user);
static void *g_guarded_display;
static XSetIoErrorFn g_set_io_error;
static XIoErrorFn g_prev_io_error;

/* SDL keeps a second connection (its request display, for wakeups) that
 * nothing here can name, and closing it after a loss would take Xlib's
 * default exit. SDL calls Xlib through function pointers linked into this
 * binary (static SDL), so its XCloseDisplay is wrapped to guard whatever it
 * closes. Weak: without them (a shared SDL) closing after a loss may still
 * exit, and kly_platform_reconnect says so. */
typedef int (*XCloseFn)(void *display);
extern XCloseFn X11_XCloseDisplay __attribute__((weak));
static XCloseFn g_real_close;

/* Xlib's Display up to its output buffer (Xlibint.h's struct _XDisplay,
 * whose layout is ABI: extensions built against it use these fields
 * through Xlib's request macros). */
typedef struct XDisplayHead {
    void *ext_data, *free_funcs;
    int fd, conn_checker, proto_major_version, proto_minor_version;
    char *vendor;
    unsigned long resource_base, resource_mask, resource_id;
    int resource_shift;
    void *resource_alloc;
    int byte_order, bitmap_unit, bitmap_pad, bitmap_bit_order, nformats;
    void *pixmap_format;
    int vnumber, release;
    void *head, *tail;
    int qlen;
    unsigned long last_request_read, request;
    char *last_req, *buffer, *bufptr, *bufmax;
} XDisplayHead;

/* Displays that lost their connection (at most a few: SDL's two). */
static void *g_dead[4];

/* A dead display never sends, so its 16 KiB request buffer only fills:
 * past that Xlib's request macros hand SDL a NULL request and it writes
 * through it. Emptied before every teardown step; nothing in it would
 * ever reach a server. */
static void dead_buffers_empty(void) {
    for (int i = 0; i < 4; i++) {
        XDisplayHead *d = g_dead[i];
        if (!d || !d->buffer || d->bufmax <= d->buffer || d->bufptr < d->buffer || d->bufptr > d->bufmax) continue;
        if (d->last_req >= d->buffer && d->last_req < d->bufmax) d->last_req = d->buffer;
        d->bufptr = d->buffer;
    }
}

static void dead_note(void *display) {
    for (int i = 0; i < 4; i++)
        if (g_dead[i] == display) return;
    for (int i = 0; i < 4; i++)
        if (!g_dead[i]) {
            g_dead[i] = display;
            return;
        }
}

static void display_lost(void) {
    if (!atomic_exchange(&g_display_lost, true))
        kly_log_error("platform: the X server connection was lost; windows can no longer present");
}

static int x11_io_error(void *display) {
    dead_note(display);
    display_lost();
    return 0;
}

static void x11_io_exit(void *display, void *user) {
    (void)user;
    dead_note(display);
    display_lost();
}

static int close_guarded(void *display) {
    void *lib = dlopen("libX11.so.6", RTLD_NOW | RTLD_NOLOAD); /* looked up each time: SDL reloads it */
    void *sym = lib ? dlsym(lib, "XSetIOErrorExitHandler") : NULL;
    if (sym) {
        XSetIoExitFn set_exit;
        memcpy(&set_exit, &sym, sizeof set_exit);
        set_exit(display, x11_io_exit, NULL);
    }
    if (lib) dlclose(lib);
    dead_buffers_empty();
    int r = g_real_close(display);
    for (int i = 0; i < 4; i++)
        if (g_dead[i] == display) g_dead[i] = NULL; /* freed */
    return r;
}

/* After SDL's X11 video started (it loads its Xlib pointers then). */
static bool hook_close(void) {
    if (!&X11_XCloseDisplay || !X11_XCloseDisplay) return false;
    if (X11_XCloseDisplay != close_guarded) {
        g_real_close = X11_XCloseDisplay;
        X11_XCloseDisplay = close_guarded;
    }
    return true;
}

static void guard_x11(SDL_Window *sdl) {
    const char *drv = SDL_GetCurrentVideoDriver();
    if (!drv || strcmp(drv, "x11") != 0) return;
    void *dpy = SDL_GetPointerProperty(SDL_GetWindowProperties(sdl), SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL);
    if (!dpy || dpy == g_guarded_display) return;
    void *lib = dlopen("libX11.so.6", RTLD_NOW | RTLD_NOLOAD); /* SDL loaded it */
    if (!lib) return;
    void *set_exit_sym = dlsym(lib, "XSetIOErrorExitHandler"), *set_error_sym = dlsym(lib, "XSetIOErrorHandler");
    if (set_exit_sym && set_error_sym) {
        XSetIoExitFn set_exit;
        memcpy(&set_exit, &set_exit_sym, sizeof set_exit);
        set_exit(dpy, x11_io_exit, NULL);
        hook_close();
        if (!g_set_io_error) {
            memcpy(&g_set_io_error, &set_error_sym, sizeof g_set_io_error);
            g_prev_io_error = g_set_io_error(x11_io_error);
        }
        g_guarded_display = dpy;
    } else {
        kly_log_warn("platform: libX11 older than 1.7: a lost X connection still exits the process");
    }
    dlclose(lib); /* SDL keeps it loaded until SDL_Quit */
}

static void unguard_x11(void) {
    /* Before SDL_Quit unloads libX11. After a loss ours stays: closing the
     * dead display can raise the error again, and Xlib's would exit. */
    if (g_set_io_error && !atomic_load(&g_display_lost)) g_set_io_error(g_prev_io_error);
    g_set_io_error = NULL;
    g_prev_io_error = NULL;
    g_guarded_display = NULL;
}

/* After SDL's video quit (the dead display closed): a new connection
 * starts out live. */
static void display_reset(void) {
    unguard_x11();
    memset(g_dead, 0, sizeof g_dead); /* closed with SDL's video */
    atomic_store(&g_display_lost, false);
}

/* Whether a local display (DISPLAY = ":N") has a server listening, asked
 * without Xlib: with none, xcb falls back to TCP on localhost, which can
 * take minutes to fail. Other displays are left to Xlib (true). */
static bool x11_display_answers(void) {
    const char *d = getenv("DISPLAY");
    if (!d || d[0] != ':') return true;
    int n = atoi(d + 1);
    char path[64];
    snprintf(path, sizeof path, "/tmp/.X11-unix/X%d", n);
    for (int abstract = 1; abstract >= 0; abstract--) {
        int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return true;
        struct sockaddr_un a;
        memset(&a, 0, sizeof a);
        a.sun_family = AF_UNIX;
        size_t len = strlen(path);
        memcpy(a.sun_path + abstract, path, len); /* abstract: a leading NUL */
        socklen_t al = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + abstract + len);
        bool ok = connect(fd, (struct sockaddr *)&a, al) == 0;
        close(fd);
        if (ok) return true;
    }
    return false;
}

/* WSLg (WSL2's Weston + Xwayland, shown through an RDP client): a window
 * switched to full screen through _NET_WM_STATE takes the compositor down
 * (Weston's RDP rail shell crashes recreating the window), and the X
 * connection with it. Full screen is emulated there by a borderless window
 * covering the display; KLY_NATIVE_FULLSCREEN=1 asks for the real thing. */
static bool fullscreen_emulated(void) {
    const char *drv = SDL_GetCurrentVideoDriver();
    if (!drv || strcmp(drv, "x11") != 0) return false;
    const char *native = getenv("KLY_NATIVE_FULLSCREEN");
    if (native && native[0] && strcmp(native, "0") != 0) return false;
    /* WSLg's Xwayland is display :0 (an Xvfb started under WSL is another) */
    const char *wsl = getenv("WSL_DISTRO_NAME"), *wl = getenv("WAYLAND_DISPLAY"), *x = getenv("DISPLAY");
    bool wslg_x = x && (strcmp(x, ":0") == 0 || strcmp(x, ":0.0") == 0);
    return wslg_x && wsl && wsl[0] && wl && wl[0] && access("/mnt/wslg", F_OK) == 0;
}
/* ---- a lost Wayland connection ----
 * SDL's Wayland backend survives its compositor going away: a dispatch
 * that fails leaves the wl_display in error, SDL logs it and sends a quit
 * (it doesn't reconnect itself). Every later call on that display fails
 * without harm, but the windows' surfaces are gone, so the platform treats
 * it as a lost display like X11's: no pumping or window changes, one
 * KLY_EVENT_QUIT, and kly_platform_reconnect quits SDL's video (which
 * disconnects the dead display) and initialises it again once a
 * compositor answers on WAYLAND_DISPLAY. */
typedef int (*WlGetErrorFn)(void *display);

static bool wayland_failed(void) {
    const char *drv = SDL_GetCurrentVideoDriver();
    if (!drv || strcmp(drv, "wayland") != 0) return false;
    void *dpy = SDL_GetPointerProperty(SDL_GetGlobalProperties(), SDL_PROP_GLOBAL_VIDEO_WAYLAND_WL_DISPLAY_POINTER, NULL);
    if (!dpy) return false;
    void *lib = dlopen("libwayland-client.so.0", RTLD_NOW | RTLD_NOLOAD); /* SDL loaded it */
    void *sym = lib ? dlsym(lib, "wl_display_get_error") : NULL;
    int err = 0;
    if (sym) {
        WlGetErrorFn get_error;
        memcpy(&get_error, &sym, sizeof get_error);
        err = get_error(dpy);
    }
    if (lib) dlclose(lib);
    if (err && !atomic_exchange(&g_display_lost, true))
        kly_log_error("platform: the Wayland compositor connection was lost (error %d); windows can no longer present", err);
    return err != 0;
}

/* Whether a compositor listens on WAYLAND_DISPLAY (a name under
 * XDG_RUNTIME_DIR, or a path), asked without libwayland. */
static bool wayland_display_answers(void) {
    const char *name = getenv("WAYLAND_DISPLAY"), *dir = getenv("XDG_RUNTIME_DIR");
    if (!name || !name[0]) name = "wayland-0";
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    int n = name[0] == '/' ? snprintf(path, sizeof path, "%s", name) : snprintf(path, sizeof path, "%s/%s", dir ? dir : "", name);
    if (n <= 0 || (size_t)n >= sizeof path || (name[0] != '/' && (!dir || !dir[0]))) return true; /* left to libwayland */
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return true;
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    memcpy(a.sun_path, path, (size_t)n);
    bool ok = connect(fd, (struct sockaddr *)&a, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + (size_t)n)) == 0;
    close(fd);
    return ok;
}
#else
static bool wayland_failed(void) { return false; }
static bool wayland_display_answers(void) { return true; }
static void dead_buffers_empty(void) {}
static bool hook_close(void) { return true; }
static bool x11_display_answers(void) { return true; }
static void guard_x11(SDL_Window *sdl) { (void)sdl; }
static void unguard_x11(void) {}
static void display_reset(void) {}
static bool fullscreen_emulated(void) { return false; }
#endif

bool kly_platform_display_lost(const KlyPlatform *p) {
    return atomic_load(&g_display_lost) || p->link.state != DISPLAY_LINK_LIVE;
}

/* ---- platform ---- */

KlyPlatform *kly_platform_create(const KlyPlatformDesc *desc) {
    if (g_platform_live) {
        kly_log_error("platform: already initialised");
        return NULL;
    }
    KlyPlatformDesc d = desc ? *desc : (KlyPlatformDesc){ 0 };
    const char *env = getenv("KLY_HEADLESS");
    if (env && env[0] == '1') d.headless = true;

    if (d.headless) {
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
        SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
        /* No device scanning in CI: virtual/injected gamepads only. */
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
    }
    SDL_SetAppMetadata(d.app_name ? d.app_name : "Klytotech", NULL, NULL);
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_AUDIO)) {
        kly_log_error("platform: SDL_Init failed: %s", SDL_GetError());
        return NULL;
    }
    KlyPlatform *p = KLY_NEW(KlyPlatform);
    p->headless = d.headless;
    display_link_init(&p->link, SDL_GetCurrentVideoDriver());
    g_platform_live = true;
    kly_log_info("platform: SDL %d.%d.%d, video driver %s", SDL_VERSIONNUM_MAJOR(SDL_GetVersion()),
                 SDL_VERSIONNUM_MINOR(SDL_GetVersion()), SDL_VERSIONNUM_MICRO(SDL_GetVersion()),
                 SDL_GetCurrentVideoDriver());
    return p;
}

void kly_platform_destroy(KlyPlatform *p) {
    if (!p) return;
    dialogs_deliver(true); /* answers nobody will pump for */
    kly_vec_foreach(OpenPad, op, &p->pads) SDL_CloseGamepad(op->pad);
    kly_vec_free(&p->pads);
    kly_vec_free(&p->queue);
    drops_free(p);
    if (p->vulkan_loaded) SDL_Vulkan_UnloadLibrary();
    bool lost = DISPLAY_LOST();
    unguard_x11();
    if (lost) dead_buffers_empty();
    SDL_Quit(); /* after a loss too: closing the dead display is safe (see "a lost X connection") */
    if (lost) display_reset();
    kly_free(p);
    g_platform_live = false;
}

/* kly_platform_reconnect's steps (display_link.c drives them). */
static void link_video_quit(void *user) {
    KlyPlatform *p = user;
    if (strcmp(p->link.driver, "x11") == 0 && !hook_close())
        kly_log_warn("platform: SDL's Xlib calls can't be guarded; closing the lost display may exit");
    /* SDL's video quit destroys windows still open (callers destroy
     * theirs first), closes the dead display and unloads its Vulkan
     * loader reference (the RHI links its own, so instances survive). */
    if (p->vulkan_loaded) SDL_Vulkan_UnloadLibrary();
    p->vulkan_loaded = false;
    dead_buffers_empty();
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    display_reset();
}

static bool link_server_answers(void *user, const char *driver) {
    (void)user;
    if (strcmp(driver, "x11") == 0) return x11_display_answers();
    if (strcmp(driver, "wayland") == 0) return wayland_display_answers();
    return true;
}

static bool link_video_init(void *user, const char *driver) {
    (void)user;
    if (driver[0]) SDL_SetHint(SDL_HINT_VIDEO_DRIVER, driver);
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        kly_log_debug("platform: no display to reconnect to yet: %s", SDL_GetError());
        return false;
    }
    return true;
}

bool kly_platform_reconnect(KlyPlatform *p) {
    DisplayLinkOps ops = { link_video_quit, link_server_answers, link_video_init, p };
    bool was_live = p->link.state == DISPLAY_LINK_LIVE && !DISPLAY_LOST();
    if (!display_link_reconnect(&p->link, DISPLAY_LOST(), &ops)) return false;
    if (!was_live) kly_log_info("platform: reconnected, video driver %s", SDL_GetCurrentVideoDriver());
    return true;
}

bool kly_platform_headless(const KlyPlatform *p) { return p->headless; }

const char *kly_platform_video_driver(const KlyPlatform *p) {
    const char *d = SDL_GetCurrentVideoDriver();
    return d ? d : "";
}

/* ---- events ---- */

void kly_platform_push_event(KlyPlatform *p, const KlyEvent *ev) { kly_vec_push(&p->queue, *ev); }

static void drops_free(KlyPlatform *p) {
    kly_vec_foreach(char *, d, &p->drops) kly_free(*d);
    kly_vec_free(&p->drops);
}

const char *kly_platform_dropped_file(const KlyPlatform *p, uint32_t index) {
    return index < p->drops.len ? p->drops.data[index] : NULL;
}

void kly_platform_push_drop(KlyPlatform *p, uint32_t window_id, const char *path, float x, float y) {
    if (!path) return;
    KlyEvent ev = { .type = KLY_EVENT_DROP_FILE, .window_id = window_id };
    ev.drop.x = x;
    ev.drop.y = y;
    ev.drop.index = p->drops.len;
    kly_vec_push(&p->drops, kly_strdup(path));
    kly_platform_push_event(p, &ev);
}

bool kly_platform_poll_event(KlyPlatform *p, KlyEvent *out) {
    if (p->head >= p->queue.len) {
        kly_vec_clear(&p->queue);
        drops_free(p);
        p->head = 0;
        return false;
    }
    *out = p->queue.data[p->head++];
    return true;
}

/* Splits UTF-8 text into chunks that fit KlyEvent.text without cutting a
 * code point. */
static void push_text(KlyPlatform *p, KlyEventType type, uint32_t window, const char *text,
                      int32_t start, int32_t length) {
    size_t len = text ? strlen(text) : 0, pos = 0;
    do {
        size_t n = len - pos;
        if (n > KLY_EVENT_TEXT_CAP - 1) {
            n = KLY_EVENT_TEXT_CAP - 1;
            while (n > 0 && ((unsigned char)text[pos + n] & 0xC0) == 0x80) n--;
        }
        KlyEvent ev = { .type = type, .window_id = window };
        if (n) memcpy(ev.text.text, text + pos, n);
        ev.text.start = start;
        ev.text.length = length;
        kly_platform_push_event(p, &ev);
        pos += n;
    } while (pos < len);
}

static uint32_t translate_mods(SDL_Keymod m) {
    uint32_t r = 0;
    if (m & SDL_KMOD_SHIFT) r |= KLY_MOD_SHIFT;
    if (m & SDL_KMOD_CTRL) r |= KLY_MOD_CTRL;
    if (m & SDL_KMOD_ALT) r |= KLY_MOD_ALT;
    if (m & SDL_KMOD_GUI) r |= KLY_MOD_GUI;
    return r;
}

static float axis_value(Sint16 v) {
    float f = (float)v / 32767.0f;
    return f < -1.0f ? -1.0f : f;
}

static void open_pad(KlyPlatform *p, SDL_JoystickID id) {
    kly_vec_foreach(OpenPad, op, &p->pads) if (op->id == id) return;
    SDL_Gamepad *pad = SDL_OpenGamepad(id);
    if (!pad) {
        kly_log_warn("platform: can't open gamepad %u: %s", (unsigned)id, SDL_GetError());
        return;
    }
    kly_vec_push(&p->pads, (OpenPad){ id, pad });
}

static void close_pad(KlyPlatform *p, SDL_JoystickID id) {
    for (uint32_t i = 0; i < p->pads.len; ++i) {
        if (p->pads.data[i].id != id) continue;
        SDL_CloseGamepad(p->pads.data[i].pad);
        kly_vec_remove_at(&p->pads, i);
        return;
    }
}

static void translate(KlyPlatform *p, const SDL_Event *e) {
    KlyEvent ev = { 0 };
    switch (e->type) {
    case SDL_EVENT_QUIT: ev.type = KLY_EVENT_QUIT; break;
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED: ev.type = KLY_EVENT_WINDOW_CLOSE; break;
    case SDL_EVENT_WINDOW_RESIZED: ev.type = KLY_EVENT_WINDOW_RESIZED; break;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: ev.type = KLY_EVENT_WINDOW_PIXEL_RESIZED; break;
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED: ev.type = KLY_EVENT_WINDOW_SCALE_CHANGED; break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED: ev.type = KLY_EVENT_WINDOW_FOCUS_GAINED; break;
    case SDL_EVENT_WINDOW_FOCUS_LOST: ev.type = KLY_EVENT_WINDOW_FOCUS_LOST; break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        ev.type = e->type == SDL_EVENT_KEY_DOWN ? KLY_EVENT_KEY_DOWN : KLY_EVENT_KEY_UP;
        ev.window_id = e->key.windowID;
        ev.key.key = (int)e->key.scancode < (int)KLY_KEY_COUNT ? (KlyKey)e->key.scancode : KLY_KEY_UNKNOWN;
        ev.key.mods = translate_mods(e->key.mod);
        ev.key.repeat = e->key.repeat;
        break;
    case SDL_EVENT_TEXT_INPUT:
        push_text(p, KLY_EVENT_TEXT_INPUT, e->text.windowID, e->text.text, 0, 0);
        return;
    case SDL_EVENT_TEXT_EDITING:
        push_text(p, KLY_EVENT_TEXT_EDITING, e->edit.windowID, e->edit.text, e->edit.start,
                  e->edit.length);
        return;
    case SDL_EVENT_MOUSE_MOTION:
        ev.type = KLY_EVENT_MOUSE_MOTION;
        ev.window_id = e->motion.windowID;
        ev.motion.x = e->motion.x;
        ev.motion.y = e->motion.y;
        ev.motion.dx = e->motion.xrel;
        ev.motion.dy = e->motion.yrel;
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e->button.button < 1 || e->button.button > KLY_MOUSE_BUTTON_COUNT) return;
        ev.type = e->type == SDL_EVENT_MOUSE_BUTTON_DOWN ? KLY_EVENT_MOUSE_BUTTON_DOWN
                                                          : KLY_EVENT_MOUSE_BUTTON_UP;
        ev.window_id = e->button.windowID;
        /* SDL numbers buttons left, middle, right, x1, x2 from 1. */
        ev.button.button = (KlyMouseButton)(e->button.button - 1);
        ev.button.x = e->button.x;
        ev.button.y = e->button.y;
        ev.button.clicks = e->button.clicks;
        break;
    case SDL_EVENT_DROP_FILE:
        kly_platform_push_drop(p, e->drop.windowID, e->drop.data, e->drop.x, e->drop.y);
        return;
    case SDL_EVENT_MOUSE_WHEEL: {
        float flip = e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;
        ev.type = KLY_EVENT_MOUSE_WHEEL;
        ev.window_id = e->wheel.windowID;
        ev.wheel.x = e->wheel.x * flip;
        ev.wheel.y = e->wheel.y * flip;
        break;
    }
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_MOTION:
        ev.type = e->type == SDL_EVENT_FINGER_DOWN ? KLY_EVENT_TOUCH_DOWN
                  : e->type == SDL_EVENT_FINGER_UP ? KLY_EVENT_TOUCH_UP
                                                   : KLY_EVENT_TOUCH_MOTION;
        ev.window_id = e->tfinger.windowID;
        ev.touch.finger = (uint64_t)e->tfinger.fingerID;
        ev.touch.x = e->tfinger.x;
        ev.touch.y = e->tfinger.y;
        ev.touch.dx = e->tfinger.dx;
        ev.touch.dy = e->tfinger.dy;
        ev.touch.pressure = e->tfinger.pressure;
        break;
    case SDL_EVENT_GAMEPAD_ADDED:
        open_pad(p, e->gdevice.which);
        ev.type = KLY_EVENT_GAMEPAD_ADDED;
        ev.gamepad.device = e->gdevice.which;
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        close_pad(p, e->gdevice.which);
        ev.type = KLY_EVENT_GAMEPAD_REMOVED;
        ev.gamepad.device = e->gdevice.which;
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        if (e->gbutton.button >= KLY_PAD_BUTTON_COUNT) return;
        ev.type = e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ? KLY_EVENT_GAMEPAD_BUTTON_DOWN
                                                            : KLY_EVENT_GAMEPAD_BUTTON_UP;
        ev.gamepad.device = e->gbutton.which;
        ev.gamepad.button = e->gbutton.button;
        ev.gamepad.value = e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ? 1.0f : 0.0f;
        break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        if (e->gaxis.axis >= KLY_PAD_AXIS_COUNT) return;
        ev.type = KLY_EVENT_GAMEPAD_AXIS;
        ev.gamepad.device = e->gaxis.which;
        ev.gamepad.button = e->gaxis.axis;
        ev.gamepad.value = axis_value(e->gaxis.value);
        break;
    default: return;
    }
    if (e->type >= SDL_EVENT_WINDOW_FIRST && e->type <= SDL_EVENT_WINDOW_LAST) {
        ev.window_id = e->window.windowID;
        SDL_Window *w = SDL_GetWindowFromID(e->window.windowID);
        if (ev.type == KLY_EVENT_WINDOW_RESIZED || ev.type == KLY_EVENT_WINDOW_PIXEL_RESIZED) {
            ev.window.w = e->window.data1;
            ev.window.h = e->window.data2;
        }
        ev.window.scale = w ? SDL_GetWindowDisplayScale(w) : 1.0f;
    }
    kly_platform_push_event(p, &ev);
}

void kly_platform_pump(KlyPlatform *p) {
    SDL_Event e;
    while (!DISPLAY_LOST() && p->link.state == DISPLAY_LINK_LIVE && SDL_PollEvent(&e)) {
        /* SDL's own quit for a lost Wayland compositor: ours follows */
        if (e.type == SDL_EVENT_QUIT && wayland_failed()) break;
        translate(p, &e);
    }
    if (p->link.state == DISPLAY_LINK_LIVE && !DISPLAY_LOST()) wayland_failed(); /* a failed dispatch without a quit */
    dialogs_deliver(false); /* answers that came in while pumping too */
    if (display_link_note(&p->link, atomic_load(&g_display_lost))) kly_platform_push_event(p, &(KlyEvent){ .type = KLY_EVENT_QUIT });
}

/* ---- windows ---- */

/* Full screen as a borderless window over the window's display (see
 * fullscreen_emulated); windowed puts the border and placement back. */
static bool apply_emulated(KlyWindow *w, KlyWindowMode mode) {
    bool ok = true;
    if (mode == KLY_WINDOW_WINDOWED) {
        if (w->emulated) {
            ok = SDL_SetWindowBordered(w->sdl, true) && SDL_SetWindowSize(w->sdl, w->saved_w, w->saved_h) &&
                 SDL_SetWindowPosition(w->sdl, w->saved_x, w->saved_y);
            w->emulated = false;
        }
        return ok;
    }
    SDL_Rect r;
    SDL_DisplayID display = SDL_GetDisplayForWindow(w->sdl);
    if (!display || !SDL_GetDisplayBounds(display, &r)) return false;
    if (!w->emulated) {
        SDL_GetWindowPosition(w->sdl, &w->saved_x, &w->saved_y);
        SDL_GetWindowSize(w->sdl, &w->saved_w, &w->saved_h);
    }
    w->emulated = true;
    return SDL_SetWindowBordered(w->sdl, false) && SDL_SetWindowPosition(w->sdl, r.x, r.y) &&
           SDL_SetWindowSize(w->sdl, r.w, r.h);
}

static bool apply_mode(KlyWindow *w, KlyWindowMode mode) {
    bool ok = true;
    if (DISPLAY_LOST()) return false;
    if (fullscreen_emulated()) {
        ok = apply_emulated(w, mode);
    } else if (mode == KLY_WINDOW_WINDOWED) {
        ok = SDL_SetWindowFullscreen(w->sdl, false);
    } else if (mode == KLY_WINDOW_FULLSCREEN_BORDERLESS) {
        ok = SDL_SetWindowFullscreenMode(w->sdl, NULL) && SDL_SetWindowFullscreen(w->sdl, true);
    } else {
        SDL_DisplayMode dm;
        int ww, wh;
        SDL_GetWindowSize(w->sdl, &ww, &wh);
        SDL_DisplayID display = SDL_GetDisplayForWindow(w->sdl);
        if (display && SDL_GetClosestFullscreenDisplayMode(display, ww, wh, 0.0f, true, &dm))
            ok = SDL_SetWindowFullscreenMode(w->sdl, &dm);
        else
            ok = SDL_SetWindowFullscreenMode(w->sdl, NULL); /* fall back to borderless */
        ok = ok && SDL_SetWindowFullscreen(w->sdl, true);
    }
    if (!ok) {
        kly_log_warn("platform: window mode change failed: %s", SDL_GetError());
        return false;
    }
    SDL_SyncWindow(w->sdl);
    w->mode = mode;
    return true;
}

KlyWindow *kly_window_create(KlyPlatform *p, const KlyWindowDesc *desc) {
    if (DISPLAY_LOST() || p->link.state != DISPLAY_LINK_LIVE) {
        kly_log_error("platform: no window while the display is lost (kly_platform_reconnect first)");
        return NULL;
    }
    KlyWindowDesc d = desc ? *desc : (KlyWindowDesc){ 0 };
    if (d.width <= 0) d.width = 1280;
    if (d.height <= 0) d.height = 720;
    SDL_WindowFlags flags = 0;
    if (d.resizable) flags |= SDL_WINDOW_RESIZABLE;
    if (d.high_dpi) flags |= SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (d.vulkan) flags |= SDL_WINDOW_VULKAN;
    if (d.hidden) flags |= SDL_WINDOW_HIDDEN;
    SDL_Window *sdl = SDL_CreateWindow(d.title ? d.title : "Klytotech", d.width, d.height, flags);
    if (!sdl) {
        kly_log_error("platform: SDL_CreateWindow failed: %s", SDL_GetError());
        return NULL;
    }
    KlyWindow *w = KLY_NEW(KlyWindow);
    w->platform = p;
    w->sdl = sdl;
    w->mode = KLY_WINDOW_WINDOWED;
    guard_x11(sdl);
    if (d.mode != KLY_WINDOW_WINDOWED) apply_mode(w, d.mode);
    return w;
}

void kly_window_destroy(KlyWindow *w) {
    if (!w) return;
    if (DISPLAY_LOST()) dead_buffers_empty();
    SDL_DestroyWindow(w->sdl); /* after a loss too: requests Xlib drops (see "a lost X connection") */
    kly_free(w);
}

uint32_t kly_window_id(const KlyWindow *w) { return SDL_GetWindowID(w->sdl); }
void kly_window_set_title(KlyWindow *w, const char *title) {
    if (!DISPLAY_LOST()) SDL_SetWindowTitle(w->sdl, title);
}

bool kly_window_native_handles(const KlyWindow *w, KlyWindowHandles *out) {
    memset(out, 0, sizeof *out);
    out->system = "";
    SDL_PropertiesID p = SDL_GetWindowProperties(w->sdl);
    if (!p) return false;
    void *hwnd = SDL_GetPointerProperty(p, SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
    if (hwnd) {
        *out = (KlyWindowHandles){ "win32", SDL_GetPointerProperty(p, SDL_PROP_WINDOW_WIN32_INSTANCE_POINTER, NULL), hwnd, 0 };
        return true;
    }
    void *wl = SDL_GetPointerProperty(p, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, NULL);
    if (wl) {
        *out = (KlyWindowHandles){ "wayland", wl, SDL_GetPointerProperty(p, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, NULL), 0 };
        return true;
    }
    void *x = SDL_GetPointerProperty(p, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL);
    if (x) {
        *out = (KlyWindowHandles){ "x11", x, NULL, (uint64_t)SDL_GetNumberProperty(p, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0) };
        return true;
    }
    return false;
}

bool kly_window_set_size(KlyWindow *w, int32_t width, int32_t height) {
    if (DISPLAY_LOST()) return false;
    bool ok = SDL_SetWindowSize(w->sdl, width, height);
    SDL_SyncWindow(w->sdl);
    return ok;
}

void kly_window_size(const KlyWindow *w, int32_t *width, int32_t *height) {
    int ww = 0, wh = 0;
    SDL_GetWindowSize(w->sdl, &ww, &wh);
    if (width) *width = ww;
    if (height) *height = wh;
}

void kly_window_pixel_size(const KlyWindow *w, int32_t *width, int32_t *height) {
    int ww = 0, wh = 0;
    SDL_GetWindowSizeInPixels(w->sdl, &ww, &wh);
    if (width) *width = ww;
    if (height) *height = wh;
}

bool kly_window_display_bounds(const KlyWindow *w, int32_t *x, int32_t *y, int32_t *width, int32_t *height) {
    SDL_Rect r = { 0 };
    SDL_DisplayID display = SDL_GetDisplayForWindow(w->sdl);
    bool ok = display && SDL_GetDisplayBounds(display, &r);
    if (x) *x = r.x;
    if (y) *y = r.y;
    if (width) *width = r.w;
    if (height) *height = r.h;
    return ok;
}

float kly_window_display_scale(const KlyWindow *w) {
    float s = SDL_GetWindowDisplayScale(w->sdl);
    return s > 0.0f ? s : 1.0f;
}

bool kly_window_set_mode(KlyWindow *w, KlyWindowMode mode) { return apply_mode(w, mode); }
KlyWindowMode kly_window_mode(const KlyWindow *w) { return w->mode; }
void kly_window_show(KlyWindow *w) {
    if (!DISPLAY_LOST()) SDL_ShowWindow(w->sdl);
}
void kly_window_hide(KlyWindow *w) {
    if (!DISPLAY_LOST()) SDL_HideWindow(w->sdl);
}

bool kly_window_set_relative_mouse(KlyWindow *w, bool enabled) {
    return !DISPLAY_LOST() && SDL_SetWindowRelativeMouseMode(w->sdl, enabled);
}

bool kly_window_start_text_input(KlyWindow *w) { return !DISPLAY_LOST() && SDL_StartTextInput(w->sdl); }
void kly_window_stop_text_input(KlyWindow *w) {
    if (!DISPLAY_LOST()) SDL_StopTextInput(w->sdl);
}

void kly_window_set_text_input_area(KlyWindow *w, int32_t x, int32_t y, int32_t width,
                                    int32_t height, int32_t cursor) {
    SDL_Rect r = { x, y, width, height };
    if (!DISPLAY_LOST()) SDL_SetTextInputArea(w->sdl, &r, cursor);
}

/* ---- Vulkan ---- */

bool kly_platform_vulkan_load(KlyPlatform *p, const char *library_path) {
    if (p->vulkan_loaded) return true;
    if (!SDL_Vulkan_LoadLibrary(library_path)) {
        kly_log_warn("platform: Vulkan loader unavailable: %s", SDL_GetError());
        return false;
    }
    p->vulkan_loaded = true;
    return true;
}

void *kly_platform_vulkan_get_instance_proc_addr(KlyPlatform *p) {
    if (!kly_platform_vulkan_load(p, NULL)) return NULL;
    SDL_FunctionPointer fn = SDL_Vulkan_GetVkGetInstanceProcAddr();
    void *out;
    _Static_assert(sizeof out == sizeof fn, "function pointers must fit in void *");
    memcpy(&out, &fn, sizeof out);
    return out;
}

const char *const *kly_platform_vulkan_instance_extensions(KlyPlatform *p, uint32_t *count) {
    Uint32 n = 0;
    const char *const *ext = NULL;
    if (kly_platform_vulkan_load(p, NULL)) ext = SDL_Vulkan_GetInstanceExtensions(&n);
    if (count) *count = ext ? n : 0;
    return ext;
}

bool kly_window_vulkan_create_surface(KlyWindow *w, void *vk_instance, const void *vk_allocator,
                                      uint64_t *out_surface) {
    VkSurfaceKHR surface;
    if (DISPLAY_LOST() || !SDL_Vulkan_CreateSurface(w->sdl, (VkInstance)vk_instance,
                                  (const struct VkAllocationCallbacks *)vk_allocator, &surface)) {
        kly_log_error("platform: Vulkan surface creation failed: %s", SDL_GetError());
        return false;
    }
    uint64_t handle = 0;
    memcpy(&handle, &surface, sizeof surface);
    *out_surface = handle;
    return true;
}

void kly_window_vulkan_destroy_surface(KlyWindow *w, void *vk_instance, uint64_t surface,
                                       const void *vk_allocator) {
    (void)w;
    VkSurfaceKHR s;
    memcpy(&s, &surface, sizeof s);
    SDL_Vulkan_DestroySurface((VkInstance)vk_instance, s,
                              (const struct VkAllocationCallbacks *)vk_allocator);
}

bool kly_window_native(KlyWindow *w, KlyWindowNative *out) {
    memset(out, 0, sizeof *out);
    SDL_PropertiesID props = SDL_GetWindowProperties(w->sdl);
    if (!props) return false;
#if defined(_WIN32)
    out->system = 1;
    out->display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_INSTANCE_POINTER, NULL);
    out->window = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
    return out->window != NULL;
#elif defined(__APPLE__)
    SDL_MetalView view = SDL_Metal_CreateView(w->sdl);
    out->system = 5;
    out->window = view ? SDL_Metal_GetLayer(view) : NULL;
    return out->window != NULL;
#else
    out->display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, NULL);
    if (out->display) {
        out->system = 4;
        out->window = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, NULL);
        return out->window != NULL;
    }
    out->display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL);
    if (out->display) {
        out->system = 2;
        out->window_id = (uint64_t)SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
        return out->window_id != 0;
    }
    return false;
#endif
}

/* ---- audio device ---- */

static void SDLCALL audio_callback(void *user, SDL_AudioStream *stream, int additional, int total) {
    (void)total;
    KlyAudioDevice *dev = (KlyAudioDevice *)user;
    uint32_t frame_bytes = (uint32_t)sizeof(float) * dev->channels;
    while (additional > 0) {
        uint32_t frames = (uint32_t)additional / frame_bytes;
        if (frames == 0) frames = 1;
        if (frames > dev->scratch_frames) frames = dev->scratch_frames;
        dev->fn(dev->user, dev->scratch, frames, dev->channels);
        SDL_PutAudioStreamData(stream, dev->scratch, (int)(frames * frame_bytes));
        additional -= (int)(frames * frame_bytes);
    }
}

KlyAudioDevice *kly_platform_audio_open(KlyPlatform *p, uint32_t sample_rate, uint32_t channels,
                                        KlyAudioDeviceFn fn, void *user) {
    bool own = false;
    if (!p) {
        const char *env = getenv("KLY_HEADLESS");
        if (env && env[0] == '1') SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            kly_log_warn("platform: no audio: %s", SDL_GetError());
            return NULL;
        }
        own = true;
    }
    KlyAudioDevice *dev = KLY_NEW(KlyAudioDevice);
    dev->own_subsystem = own;
    dev->fn = fn;
    dev->user = user;
    dev->channels = channels ? channels : 2;
    dev->scratch_frames = 1024;
    dev->scratch = (float *)kly_alloc(sizeof(float) * dev->scratch_frames * dev->channels);
    SDL_AudioSpec spec = { SDL_AUDIO_F32, (int)dev->channels, (int)(sample_rate ? sample_rate : 48000) };
    dev->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, audio_callback, dev);
    if (!dev->stream) {
        kly_log_error("platform: can't open audio device: %s", SDL_GetError());
        kly_free(dev->scratch);
        kly_free(dev);
        if (own) SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return NULL;
    }
    SDL_ResumeAudioStreamDevice(dev->stream);
    return dev;
}

void kly_platform_audio_close(KlyAudioDevice *dev) {
    if (!dev) return;
    SDL_DestroyAudioStream(dev->stream); /* stops the callback before returning */
    bool own = dev->own_subsystem;
    kly_free(dev->scratch);
    kly_free(dev);
    if (own) SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

/* ---- gamepads ---- */

uint32_t kly_platform_gamepad_count(const KlyPlatform *p) { return p->pads.len; }

static SDL_Gamepad *find_pad(const KlyPlatform *p, uint32_t device) {
    kly_vec_foreach(const OpenPad, op, &p->pads) if (op->id == device) return op->pad;
    return NULL;
}

const char *kly_platform_gamepad_name(const KlyPlatform *p, uint32_t device) {
    SDL_Gamepad *pad = find_pad(p, device);
    const char *n = pad ? SDL_GetGamepadName(pad) : NULL;
    return n ? n : "";
}

bool kly_platform_gamepad_rumble(KlyPlatform *p, uint32_t device, float low, float high,
                                 uint32_t duration_ms) {
    SDL_Gamepad *pad = find_pad(p, device);
    if (!pad) return false;
    Uint16 lo = (Uint16)(KLY_CLAMP(low, 0.0f, 1.0f) * 65535.0f);
    Uint16 hi = (Uint16)(KLY_CLAMP(high, 0.0f, 1.0f) * 65535.0f);
    return SDL_RumbleGamepad(pad, lo, hi, duration_ms);
}

/* ---- file dialogs ----
 * SDL may answer on another thread (the portal's D-Bus thread, zenity's
 * reader): answers are copied into a queue under a mutex and handed to the
 * caller from kly_platform_pump on the main thread. A request outlives the
 * platform if it must (an answer after kly_platform_destroy is dropped). */

typedef struct DialogJob {
    KlyFileDialogFn fn;
    void *user;
    SDL_DialogFileFilter *filters; /* kept until the answer (SDL's rule) */
    char **filter_strings;
    uint32_t filter_count;
    /* the answer */
    char **paths;
    uint32_t path_count;
    char *error;
    struct DialogJob *next;
} DialogJob;

static SDL_Mutex *g_dialog_lock;
static DialogJob *g_dialog_done;    /* answered, not delivered yet (newest first) */
static _Atomic uint32_t g_dialog_pending;

static char *dup_slashes(const char *s) {
    char *d = kly_strdup(s ? s : "");
    for (char *c = d; *c; c++)
        if (*c == '\\') *c = '/';
    return d;
}

static void dialog_job_free(DialogJob *j) {
    for (uint32_t i = 0; i < j->path_count; i++) kly_free(j->paths[i]);
    kly_free(j->paths);
    for (uint32_t i = 0; i < j->filter_count * 2; i++) kly_free(j->filter_strings[i]);
    kly_free(j->filter_strings);
    kly_free(j->filters);
    kly_free(j->error);
    kly_free(j);
}

static void SDLCALL dialog_answer(void *userdata, const char *const *filelist, int filter) {
    (void)filter;
    DialogJob *j = userdata;
    if (!filelist) {
        const char *e = SDL_GetError();
        j->error = kly_strdup(e && e[0] ? e : "no file dialog is available");
    } else {
        uint32_t n = 0;
        while (filelist[n]) n++;
        j->paths = n ? kly_alloc(sizeof(char *) * n) : NULL;
        for (uint32_t i = 0; i < n; i++) j->paths[i] = dup_slashes(filelist[i]);
        j->path_count = n;
    }
    SDL_LockMutex(g_dialog_lock);
    j->next = g_dialog_done;
    g_dialog_done = j;
    SDL_UnlockMutex(g_dialog_lock);
}

bool kly_platform_file_dialog(KlyPlatform *p, const KlyFileDialogDesc *desc, KlyFileDialogFn fn, void *user) {
    if (!desc || !fn || DISPLAY_LOST() || p->link.state != DISPLAY_LINK_LIVE) return false;
    if (!g_dialog_lock && !(g_dialog_lock = SDL_CreateMutex())) return false;
    DialogJob *j = KLY_NEW(DialogJob);
    j->fn = fn;
    j->user = user;
    if (desc->kind != KLY_FILE_DIALOG_OPEN_FOLDER && desc->filter_count) {
        j->filter_count = desc->filter_count;
        j->filters = kly_alloc(sizeof(SDL_DialogFileFilter) * desc->filter_count);
        j->filter_strings = kly_alloc(sizeof(char *) * desc->filter_count * 2);
        for (uint32_t i = 0; i < desc->filter_count; i++) {
            j->filter_strings[2 * i] = kly_strdup(desc->filters[i].name ? desc->filters[i].name : "");
            j->filter_strings[2 * i + 1] = kly_strdup(desc->filters[i].pattern ? desc->filters[i].pattern : "*");
            j->filters[i] = (SDL_DialogFileFilter){ j->filter_strings[2 * i], j->filter_strings[2 * i + 1] };
        }
    }
    static const SDL_FileDialogType types[] = { SDL_FILEDIALOG_OPENFILE, SDL_FILEDIALOG_SAVEFILE, SDL_FILEDIALOG_OPENFOLDER };
    SDL_PropertiesID props = SDL_CreateProperties();
    if (j->filter_count) {
        SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, j->filters);
        SDL_SetNumberProperty(props, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, j->filter_count);
    }
    if (desc->parent) SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, desc->parent->sdl);
    if (desc->default_location && desc->default_location[0]) {
#if defined(_WIN32)
        char *loc = kly_strdup(desc->default_location);
        for (char *c = loc; *c; c++)
            if (*c == '/') *c = '\\';
        SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_LOCATION_STRING, loc);
        kly_free(loc);
#else
        SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_LOCATION_STRING, desc->default_location);
#endif
    }
    if (desc->title) SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, desc->title);
    SDL_SetBooleanProperty(props, SDL_PROP_FILE_DIALOG_MANY_BOOLEAN, desc->allow_many);
    atomic_fetch_add(&g_dialog_pending, 1);
    SDL_ShowFileDialogWithProperties(types[KLY_CLAMP((int)desc->kind, 0, 2)], dialog_answer, j, props);
    SDL_DestroyProperties(props); /* SDL copied what it keeps */
    (void)p;
    return true;
}

uint32_t kly_platform_file_dialogs_pending(const KlyPlatform *p) {
    (void)p;
    return atomic_load(&g_dialog_pending);
}

/* Hands answered dialogs to their callbacks, oldest first (main thread). */
static void dialogs_deliver(bool drop) {
    if (!g_dialog_lock) return;
    SDL_LockMutex(g_dialog_lock);
    DialogJob *list = g_dialog_done;
    g_dialog_done = NULL;
    SDL_UnlockMutex(g_dialog_lock);
    DialogJob *rev = NULL;
    while (list) {
        DialogJob *n = list->next;
        list->next = rev;
        rev = list;
        list = n;
    }
    while (rev) {
        DialogJob *n = rev->next;
        atomic_fetch_sub(&g_dialog_pending, 1);
        if (!drop) rev->fn(rev->user, (const char *const *)rev->paths, rev->path_count, rev->error);
        dialog_job_free(rev);
        rev = n;
    }
}

/* ---- clipboard ---- */

bool kly_platform_clipboard_set(KlyPlatform *p, const char *utf8) {
    (void)p;
    return !DISPLAY_LOST() && SDL_SetClipboardText(utf8 ? utf8 : "");
}

char *kly_platform_clipboard_get(KlyPlatform *p) {
    (void)p;
    if (DISPLAY_LOST() || !SDL_HasClipboardText()) return NULL;
    char *t = SDL_GetClipboardText();
    char *r = t && t[0] ? kly_strdup(t) : NULL;
    SDL_free(t);
    return r;
}

bool kly_platform_open_url(const char *url) { return url && url[0] && SDL_OpenURL(url); }

bool kly_platform_error_box(const char *title, const char *message) {
    return SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title ? title : "", message ? message : "", NULL);
}

/* ---- user folders ---- */

bool kly_platform_user_folder(KlyUserFolder folder, char *buf, size_t cap) {
    if (!buf || !cap) return false;
    buf[0] = 0;
    if (folder == KLY_USER_FOLDER_CONFIG) {
#if defined(_WIN32)
        const char *base = getenv("APPDATA");
        if (!base || !base[0]) return false;
        snprintf(buf, cap, "%s", base);
#else
        const char *x = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
        if (x && x[0] == '/') snprintf(buf, cap, "%s", x);
        else if (home && home[0]) snprintf(buf, cap, "%s/.config", home);
        else return false;
#endif
    } else {
        const char *f = SDL_GetUserFolder(folder == KLY_USER_FOLDER_DOCUMENTS ? SDL_FOLDER_DOCUMENTS : SDL_FOLDER_HOME);
        if (!f || !f[0]) return false;
        snprintf(buf, cap, "%s", f);
    }
    size_t n = strlen(buf);
    for (size_t i = 0; i < n; i++)
        if (buf[i] == '\\') buf[i] = '/';
    while (n > 1 && buf[n - 1] == '/' && !(n == 3 && buf[1] == ':')) buf[--n] = 0;
    return true;
}
