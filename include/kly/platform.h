/* Klytotech — platform layer: windows, events, devices and input actions.
 *
 * Two halves with a hard line between them:
 *
 *  1. Backend (SDL3, hidden behind this header): KlyPlatform owns the
 *     windowing system, gamepads, text input/IME and the audio device. It
 *     turns OS events into plain KlyEvent values. Headless mode uses SDL's
 *     offscreen/dummy drivers, so windows and event pumping work in CI.
 *
 *  2. Input actions (pure logic, no backend): a KlyInputMap names actions
 *     (buttons and axes) and binds them to keys, mouse, and gamepad buttons
 *     and axes. KlyInput consumes KlyEvents at frame rate and is sampled once
 *     per fixed simulation tick. The per-tick action state is all the
 *     simulation ever sees, so a recorded stream of those states replays a
 *     session exactly (the basis of determinism replay tests). Simulation code
 *     must read input only through KlyInput, never through raw events.
 *
 * Nothing here exposes backend types: Vulkan handles cross as opaque
 * integers/pointers, keys use USB HID usage codes, and events are copied
 * into engine-owned structs. All calls are main-thread only unless noted. */
#ifndef KLY_PLATFORM_H
#define KLY_PLATFORM_H

#include "base.h"
#include "kdl.h"

KLY_EXTERN_C_BEGIN

/* ======================================================================
 * Keys, buttons, axes
 * ====================================================================== */

/* Physical key positions as USB HID usage codes (layout independent: KLY_KEY_W
 * is the key where W sits on a US keyboard). */
typedef enum KlyKey {
    KLY_KEY_UNKNOWN = 0,
    KLY_KEY_A = 4, KLY_KEY_B, KLY_KEY_C, KLY_KEY_D, KLY_KEY_E, KLY_KEY_F, KLY_KEY_G,
    KLY_KEY_H, KLY_KEY_I, KLY_KEY_J, KLY_KEY_K, KLY_KEY_L, KLY_KEY_M, KLY_KEY_N,
    KLY_KEY_O, KLY_KEY_P, KLY_KEY_Q, KLY_KEY_R, KLY_KEY_S, KLY_KEY_T, KLY_KEY_U,
    KLY_KEY_V, KLY_KEY_W, KLY_KEY_X, KLY_KEY_Y, KLY_KEY_Z,
    KLY_KEY_1 = 30, KLY_KEY_2, KLY_KEY_3, KLY_KEY_4, KLY_KEY_5,
    KLY_KEY_6, KLY_KEY_7, KLY_KEY_8, KLY_KEY_9, KLY_KEY_0,
    KLY_KEY_RETURN = 40, KLY_KEY_ESCAPE, KLY_KEY_BACKSPACE, KLY_KEY_TAB, KLY_KEY_SPACE,
    KLY_KEY_MINUS, KLY_KEY_EQUALS, KLY_KEY_LEFTBRACKET, KLY_KEY_RIGHTBRACKET,
    KLY_KEY_BACKSLASH, KLY_KEY_NONUSHASH, KLY_KEY_SEMICOLON, KLY_KEY_APOSTROPHE,
    KLY_KEY_GRAVE, KLY_KEY_COMMA, KLY_KEY_PERIOD, KLY_KEY_SLASH, KLY_KEY_CAPSLOCK,
    KLY_KEY_F1 = 58, KLY_KEY_F2, KLY_KEY_F3, KLY_KEY_F4, KLY_KEY_F5, KLY_KEY_F6,
    KLY_KEY_F7, KLY_KEY_F8, KLY_KEY_F9, KLY_KEY_F10, KLY_KEY_F11, KLY_KEY_F12,
    KLY_KEY_PRINTSCREEN = 70, KLY_KEY_SCROLLLOCK, KLY_KEY_PAUSE, KLY_KEY_INSERT,
    KLY_KEY_HOME, KLY_KEY_PAGEUP, KLY_KEY_DELETE, KLY_KEY_END, KLY_KEY_PAGEDOWN,
    KLY_KEY_RIGHT = 79, KLY_KEY_LEFT, KLY_KEY_DOWN, KLY_KEY_UP,
    KLY_KEY_NUMLOCK = 83, KLY_KEY_KP_DIVIDE, KLY_KEY_KP_MULTIPLY, KLY_KEY_KP_MINUS,
    KLY_KEY_KP_PLUS, KLY_KEY_KP_ENTER, KLY_KEY_KP_1, KLY_KEY_KP_2, KLY_KEY_KP_3,
    KLY_KEY_KP_4, KLY_KEY_KP_5, KLY_KEY_KP_6, KLY_KEY_KP_7, KLY_KEY_KP_8, KLY_KEY_KP_9,
    KLY_KEY_KP_0, KLY_KEY_KP_PERIOD,
    KLY_KEY_LCTRL = 224, KLY_KEY_LSHIFT, KLY_KEY_LALT, KLY_KEY_LGUI,
    KLY_KEY_RCTRL, KLY_KEY_RSHIFT, KLY_KEY_RALT, KLY_KEY_RGUI,
    KLY_KEY_COUNT = 512,
} KlyKey;

typedef enum KlyKeyMod {
    KLY_MOD_SHIFT = 1 << 0,
    KLY_MOD_CTRL = 1 << 1,
    KLY_MOD_ALT = 1 << 2,
    KLY_MOD_GUI = 1 << 3,
} KlyKeyMod;

typedef enum KlyMouseButton {
    KLY_MOUSE_LEFT,
    KLY_MOUSE_MIDDLE,
    KLY_MOUSE_RIGHT,
    KLY_MOUSE_X1,
    KLY_MOUSE_X2,
    KLY_MOUSE_BUTTON_COUNT,
} KlyMouseButton;

/* Positional names (south = A on Xbox, Cross on PlayStation). */
typedef enum KlyGamepadButton {
    KLY_PAD_SOUTH,
    KLY_PAD_EAST,
    KLY_PAD_WEST,
    KLY_PAD_NORTH,
    KLY_PAD_BACK,
    KLY_PAD_GUIDE,
    KLY_PAD_START,
    KLY_PAD_LEFT_STICK,
    KLY_PAD_RIGHT_STICK,
    KLY_PAD_LEFT_SHOULDER,
    KLY_PAD_RIGHT_SHOULDER,
    KLY_PAD_DPAD_UP,
    KLY_PAD_DPAD_DOWN,
    KLY_PAD_DPAD_LEFT,
    KLY_PAD_DPAD_RIGHT,
    KLY_PAD_MISC1,
    KLY_PAD_BUTTON_COUNT,
} KlyGamepadButton;

/* Sticks in [-1, 1] (+y is down, as SDL reports it); triggers in [0, 1]. */
typedef enum KlyGamepadAxis {
    KLY_PAD_LEFT_X,
    KLY_PAD_LEFT_Y,
    KLY_PAD_RIGHT_X,
    KLY_PAD_RIGHT_Y,
    KLY_PAD_LEFT_TRIGGER,
    KLY_PAD_RIGHT_TRIGGER,
    KLY_PAD_AXIS_COUNT,
} KlyGamepadAxis;

/* Names used by KDL bindings ("Space", "left", "south", "left_x" ...).
 * Lookups are case-insensitive; return the *_UNKNOWN / -1 value if missing. */
KlyKey kly_key_from_name(const char *name);
const char *kly_key_name(KlyKey key); /* "" for unnamed keys */
int kly_mouse_button_from_name(const char *name);
int kly_gamepad_button_from_name(const char *name);
int kly_gamepad_axis_from_name(const char *name);

/* ======================================================================
 * Events
 * ====================================================================== */

typedef enum KlyEventType {
    KLY_EVENT_NONE,
    KLY_EVENT_QUIT,
    KLY_EVENT_WINDOW_CLOSE,          /* close requested; the window stays open */
    KLY_EVENT_WINDOW_RESIZED,        /* logical size: window.w/h */
    KLY_EVENT_WINDOW_PIXEL_RESIZED,  /* drawable size in pixels: window.w/h */
    KLY_EVENT_WINDOW_SCALE_CHANGED,  /* window.scale */
    KLY_EVENT_WINDOW_FOCUS_GAINED,
    KLY_EVENT_WINDOW_FOCUS_LOST,
    KLY_EVENT_KEY_DOWN,
    KLY_EVENT_KEY_UP,
    KLY_EVENT_TEXT_INPUT,            /* committed UTF-8 text */
    KLY_EVENT_TEXT_EDITING,          /* IME composition in progress */
    KLY_EVENT_MOUSE_MOTION,
    KLY_EVENT_MOUSE_BUTTON_DOWN,
    KLY_EVENT_MOUSE_BUTTON_UP,
    KLY_EVENT_MOUSE_WHEEL,
    KLY_EVENT_TOUCH_DOWN,
    KLY_EVENT_TOUCH_UP,
    KLY_EVENT_TOUCH_MOTION,
    KLY_EVENT_GAMEPAD_ADDED,
    KLY_EVENT_GAMEPAD_REMOVED,
    KLY_EVENT_GAMEPAD_BUTTON_DOWN,
    KLY_EVENT_GAMEPAD_BUTTON_UP,
    KLY_EVENT_GAMEPAD_AXIS,
    KLY_EVENT_DROP_FILE,             /* a file dropped on a window: drop.index for kly_platform_dropped_file */
} KlyEventType;

/* Long text arrives as several events split at UTF-8 boundaries. */
#define KLY_EVENT_TEXT_CAP 32

typedef struct KlyEvent {
    KlyEventType type;
    uint32_t window_id;              /* 0 for device events */
    union {
        struct { int32_t w, h; float scale; } window;
        struct { KlyKey key; uint32_t mods; bool repeat; } key;
        struct { char text[KLY_EVENT_TEXT_CAP]; int32_t start, length; } text;
        struct { float x, y, dx, dy; } motion;      /* window coordinates */
        struct { KlyMouseButton button; float x, y; uint8_t clicks; } button;
        struct { float x, y; } wheel;               /* +y away from the user */
        struct { uint64_t finger; float x, y, dx, dy, pressure; } touch; /* x, y in [0, 1] */
        struct { uint32_t device; int32_t button; float value; } gamepad; /* button or axis */
        struct { float x, y; uint32_t index; } drop; /* window coordinates of the drop */
    };
} KlyEvent;

/* ======================================================================
 * Platform and windows (backend)
 * ====================================================================== */

typedef struct KlyPlatform KlyPlatform;
typedef struct KlyWindow KlyWindow;

typedef struct KlyPlatformDesc {
    const char *app_name;
    /* Offscreen video and dummy audio drivers: windows, events and injected
     * input all work with no display or sound card. Also forced on by the
     * environment variable KLY_HEADLESS=1. */
    bool headless;
} KlyPlatformDesc;

/* Initialises the backend (one platform per process). NULL on failure. */
KlyPlatform *kly_platform_create(const KlyPlatformDesc *desc);
void kly_platform_destroy(KlyPlatform *p);
bool kly_platform_headless(const KlyPlatform *p);
const char *kly_platform_video_driver(const KlyPlatform *p);
/* The display server connection went away (an X server that dropped the
 * connection: Xlib would otherwise exit the process; a Wayland compositor
 * that went away). Windows can no longer
 * present or change mode; the next kly_platform_pump queues one
 * KLY_EVENT_QUIT. Destroying windows and the platform stays safe, and a new
 * platform in the same process starts on a fresh connection. */
bool kly_platform_display_lost(const KlyPlatform *p);
/* Reconnects after a loss without restarting the process: tears SDL's video
 * down (the dead connection closed) and initialises it again, on the same
 * video driver, on the display DISPLAY (X11) or WAYLAND_DISPLAY names now. Destroy every window first (and swapchains and
 * surfaces made from them before that); make new ones once this returns
 * true. False while no display server answers: call again later (the
 * platform stays lost, pumping does nothing). True at once when not lost. */
bool kly_platform_reconnect(KlyPlatform *p);

/* Moves OS events into the platform queue (also opens newly connected
 * gamepads). Call once per frame, then drain with kly_platform_poll_event. */
void kly_platform_pump(KlyPlatform *p);
bool kly_platform_poll_event(KlyPlatform *p, KlyEvent *out);
/* Appends a synthetic event behind any already queued (tests, automation). */
void kly_platform_push_event(KlyPlatform *p, const KlyEvent *ev);
/* The path of a KLY_EVENT_DROP_FILE (its drop.index): valid until the
 * queue has been drained (poll returned false); NULL for a bad index.
 * kly_platform_push_drop queues one (tests, automation). */
const char *kly_platform_dropped_file(const KlyPlatform *p, uint32_t index);
void kly_platform_push_drop(KlyPlatform *p, uint32_t window_id, const char *path, float x, float y);

typedef enum KlyWindowMode {
    KLY_WINDOW_WINDOWED,
    KLY_WINDOW_FULLSCREEN_BORDERLESS, /* desktop resolution */
    KLY_WINDOW_FULLSCREEN_EXCLUSIVE,  /* display mode closest to the window size */
} KlyWindowMode;

typedef struct KlyWindowDesc {
    const char *title;
    int32_t width, height;            /* logical size; 0 = 1280 x 720 */
    KlyWindowMode mode;
    bool resizable;
    bool high_dpi;                    /* pixel-density aware drawable */
    bool vulkan;                      /* will get a Vulkan surface */
    bool hidden;
} KlyWindowDesc;

KlyWindow *kly_window_create(KlyPlatform *p, const KlyWindowDesc *desc);
void kly_window_destroy(KlyWindow *w);
uint32_t kly_window_id(const KlyWindow *w);
void kly_window_set_title(KlyWindow *w, const char *title);
bool kly_window_set_size(KlyWindow *w, int32_t width, int32_t height);
void kly_window_size(const KlyWindow *w, int32_t *width, int32_t *height);
void kly_window_pixel_size(const KlyWindow *w, int32_t *width, int32_t *height);
/* Content scale (pixel density x display scale): 2.0 on a 200% display. */
float kly_window_display_scale(const KlyWindow *w);
/* Full-screen modes on WSLg's X server are a borderless window covering
 * the display (its compositor crashes on real X11 full screen);
 * KLY_NATIVE_FULLSCREEN=1 turns that off. */
bool kly_window_set_mode(KlyWindow *w, KlyWindowMode mode);
/* Bounds of the display the window is on, in logical units. */
bool kly_window_display_bounds(const KlyWindow *w, int32_t *x, int32_t *y, int32_t *width, int32_t *height);
KlyWindowMode kly_window_mode(const KlyWindow *w);
void kly_window_show(KlyWindow *w);
void kly_window_hide(KlyWindow *w);
/* Relative mouse mode: hidden cursor, unbounded motion deltas. */
bool kly_window_set_relative_mouse(KlyWindow *w, bool enabled);
/* Text input and IME. The rect (window coordinates) tells the IME where to
 * draw its candidate list; cursor is the caret offset inside it. */
bool kly_window_start_text_input(KlyWindow *w);
void kly_window_stop_text_input(KlyWindow *w);
void kly_window_set_text_input_area(KlyWindow *w, int32_t x, int32_t y, int32_t width,
                                    int32_t height, int32_t cursor);

/* ---- Vulkan hooks for the RHI ----
 * The header stays free of vulkan.h: VkInstance is passed as a pointer,
 * VkSurfaceKHR (a 64-bit non-dispatchable handle) as uint64_t. */

/* Loads the Vulkan loader (NULL = default library). Idempotent. */
bool kly_platform_vulkan_load(KlyPlatform *p, const char *library_path);
/* vkGetInstanceProcAddr from the loaded library (for volk), or NULL. */
void *kly_platform_vulkan_get_instance_proc_addr(KlyPlatform *p);
/* Instance extensions the windowing system needs (static storage). */
const char *const *kly_platform_vulkan_instance_extensions(KlyPlatform *p, uint32_t *count);
/* vk_allocator is a const VkAllocationCallbacks * or NULL. */
bool kly_window_vulkan_create_surface(KlyWindow *w, void *vk_instance, const void *vk_allocator,
                                      uint64_t *out_surface);
void kly_window_vulkan_destroy_surface(KlyWindow *w, void *vk_instance, uint64_t surface,
                                       const void *vk_allocator);
/* Native handles for an RHI swapchain (KlyNativeWindow, kly/rhi.h).
 * system: "win32" (display = HINSTANCE, window = HWND), "x11" (display =
 * Display *, window_id = Window), "wayland" (display = wl_display *,
 * window = wl_surface *), or "" when the video driver has none (offscreen). */
typedef struct KlyWindowHandles {
    const char *system;
    void *display;
    void *window;
    uint64_t window_id;
} KlyWindowHandles;
bool kly_window_native_handles(const KlyWindow *w, KlyWindowHandles *out);

/* Native handles of a window, for an RHI swapchain (rhi.h KlyNativeWindow):
 * `system` holds a KlyWindowSystem value (1 Win32, 2 Xlib, 3 XCB,
 * 4 Wayland, 5 Metal; 0 = none, e.g. the offscreen driver). */
typedef struct KlyWindowNative {
    uint32_t system;
    void *display;
    void *window;
    uint64_t window_id;
} KlyWindowNative;
bool kly_window_native(KlyWindow *w, KlyWindowNative *out);

/* ---- Audio device ----
 * The mixer (audio module) renders interleaved float frames on request; the
 * platform owns the device and calls this from its audio thread. With p
 * NULL the device stands alone, for a process with no platform of its own
 * (the editor's play-mode child): it starts the backend's audio part only
 * (the dummy driver under KLY_HEADLESS=1) and stops it on close. */
typedef void (*KlyAudioDeviceFn)(void *user, float *out, uint32_t frames, uint32_t channels);
typedef struct KlyAudioDevice KlyAudioDevice;
KlyAudioDevice *kly_platform_audio_open(KlyPlatform *p, uint32_t sample_rate, uint32_t channels,
                                        KlyAudioDeviceFn fn, void *user);
void kly_platform_audio_close(KlyAudioDevice *dev);

/* ---- Gamepads ---- */
uint32_t kly_platform_gamepad_count(const KlyPlatform *p);
const char *kly_platform_gamepad_name(const KlyPlatform *p, uint32_t device);
/* Rumble in [0, 1] for duration_ms. Presentation only. */
bool kly_platform_gamepad_rumble(KlyPlatform *p, uint32_t device, float low, float high,
                                 uint32_t duration_ms);

/* ---- Native file dialogs ----
 * The OS's open-file, save-file and choose-folder dialogs (Windows common
 * dialogs; on Linux the XDG desktop portal, else zenity). Asynchronous: the
 * call returns at once and `fn` runs later on the main thread, from
 * kly_platform_pump, with the chosen paths ('/' separators): count 0 when
 * the user cancelled; error set (and no paths) when no dialog could be
 * shown. Returns false if the request couldn't be made at all (no video,
 * the display is lost); fn is then never called. */
typedef enum KlyFileDialogKind {
    KLY_FILE_DIALOG_OPEN_FILE,
    KLY_FILE_DIALOG_SAVE_FILE,
    KLY_FILE_DIALOG_OPEN_FOLDER,
} KlyFileDialogKind;
/* pattern: extensions separated by ';' ("png;jpg"), or "*" for any file. */
typedef struct KlyFileDialogFilter {
    const char *name;
    const char *pattern;
} KlyFileDialogFilter;
typedef struct KlyFileDialogDesc {
    KlyFileDialogKind kind;
    KlyWindow *parent;               /* modal for this window (may be NULL) */
    const char *title;               /* may be NULL */
    const char *default_location;    /* folder (or file name to save as), may be NULL */
    const KlyFileDialogFilter *filters; /* copied; ignored for folders */
    uint32_t filter_count;
    bool allow_many;
} KlyFileDialogDesc;
typedef void (*KlyFileDialogFn)(void *user, const char *const *paths, uint32_t count, const char *error);
bool kly_platform_file_dialog(KlyPlatform *p, const KlyFileDialogDesc *desc, KlyFileDialogFn fn, void *user);
/* Dialogs whose answer hasn't been delivered yet. */
uint32_t kly_platform_file_dialogs_pending(const KlyPlatform *p);

/* ---- Clipboard (UTF-8 text) ---- */
bool kly_platform_clipboard_set(KlyPlatform *p, const char *utf8);
/* NULL when empty; free with kly_free. */
char *kly_platform_clipboard_get(KlyPlatform *p);

/* Opens a URL (file://, https://...) with the system's handler, without
 * waiting for it. Callable without a platform. */
bool kly_platform_open_url(const char *url);
/* A modal error box with an OK button (a game that can't start says why
 * even without a console). False when none could be shown. Callable
 * without a platform. */
bool kly_platform_error_box(const char *title, const char *message);

/* ---- User folders ----
 * Paths with '/' separators and no trailing separator; false if the OS
 * has none. Callable without a platform. */
typedef enum KlyUserFolder {
    KLY_USER_FOLDER_HOME,
    KLY_USER_FOLDER_DOCUMENTS,
    /* per-user settings: %APPDATA% on Windows, $XDG_CONFIG_HOME or
     * ~/.config elsewhere (the editor's preferences, a game's settings.user) */
    KLY_USER_FOLDER_CONFIG,
} KlyUserFolder;
bool kly_platform_user_folder(KlyUserFolder folder, char *buf, size_t cap);

/* ======================================================================
 * Input actions (no backend)
 * ====================================================================== */

typedef enum KlyActionKind {
    KLY_ACTION_BUTTON,  /* down/pressed/released; value is 0 or the analog amount */
    KLY_ACTION_AXIS,    /* summed contributions, clamped to [-1, 1] unless clamp=#false */
} KlyActionKind;

typedef enum KlyBindingSource {
    KLY_BIND_KEY,
    KLY_BIND_MOUSE_BUTTON,
    KLY_BIND_MOUSE_AXIS,   /* code 0 = x, 1 = y: motion delta accumulated per tick */
    KLY_BIND_MOUSE_WHEEL,  /* code 0 = x, 1 = y: wheel delta accumulated per tick */
    KLY_BIND_GAMEPAD_BUTTON,
    KLY_BIND_GAMEPAD_AXIS,
} KlyBindingSource;

typedef struct KlyBinding {
    KlyBindingSource source;
    int32_t code;       /* KlyKey, KlyMouseButton, axis index, KlyGamepadButton/Axis */
    int32_t gamepad;    /* player slot, -1 = any gamepad */
    float scale;        /* contribution multiplier (0 is treated as 1) */
    float deadzone;     /* gamepad axes: |v| below this reads 0, rescaled above */
    float threshold;    /* button actions from axes: down when value >= threshold
                           (0 = 0.5) */
} KlyBinding;

typedef struct KlyInputMap KlyInputMap;

#define KLY_ACTION_NONE UINT32_MAX

KlyInputMap *kly_input_map_create(void);
void kly_input_map_destroy(KlyInputMap *m);
/* Returns the action index (existing index if the name is taken by an
 * action of the same kind, KLY_ACTION_NONE on a kind clash). */
uint32_t kly_input_map_add_action(KlyInputMap *m, const char *name, KlyActionKind kind);
void kly_input_map_set_clamp(KlyInputMap *m, uint32_t action, bool clamp);
void kly_input_map_bind(KlyInputMap *m, uint32_t action, const KlyBinding *b);
uint32_t kly_input_map_find(const KlyInputMap *m, const char *name);
uint32_t kly_input_map_action_count(const KlyInputMap *m);
const char *kly_input_map_action_name(const KlyInputMap *m, uint32_t action);
KlyActionKind kly_input_map_action_kind(const KlyInputMap *m, uint32_t action);
uint32_t kly_input_map_binding_count(const KlyInputMap *m, uint32_t action);
bool kly_input_map_action_clamp(const KlyInputMap *m, uint32_t action);
/* A binding as stored (scale and threshold normalised by bind). */
KlyBinding kly_input_map_binding(const KlyInputMap *m, uint32_t action, uint32_t i);
/* Editing (an editor's input map; a live KlyInput must not be sampling
 * the map while actions are removed or reordered). */
bool kly_input_map_set_binding(KlyInputMap *m, uint32_t action, uint32_t i, const KlyBinding *b);
bool kly_input_map_remove_binding(KlyInputMap *m, uint32_t action, uint32_t i);
bool kly_input_map_remove_action(KlyInputMap *m, uint32_t action);
/* False when another action has the name (or it is empty). */
bool kly_input_map_rename_action(KlyInputMap *m, uint32_t action, const char *name);
void kly_input_map_set_kind(KlyInputMap *m, uint32_t action, KlyActionKind kind);
bool kly_input_map_move_action(KlyInputMap *m, uint32_t from, uint32_t to);
/* The KDL binding node of a source ("key", "mouse-axis", ...) and the name
 * of a control ("Space", "left", "south", "left_x", "x"); "" if unnamed. */
const char *kly_binding_source_name(KlyBindingSource src);
const char *kly_binding_code_name(KlyBindingSource src, int32_t code);
/* Parses a control name for a source; -1 if unknown. */
int32_t kly_binding_code_from_name(KlyBindingSource src, const char *name);
/* Number of named controls of a source and the i-th one's code (pickers). */
uint32_t kly_binding_code_count(KlyBindingSource src);
int32_t kly_binding_code_at(KlyBindingSource src, uint32_t i);
/* Hash of action names, kinds and bindings (recordings store it). */
uint64_t kly_input_map_hash(const KlyInputMap *m);

/* Loads `action` nodes from a KDL tree (appending to the map):
 *
 *   action "jump" kind="button" {
 *       key "Space"
 *       gamepad-button "south"
 *   }
 *   action "move_x" kind="axis" {
 *       key "D"; key "A" scale=-1.0
 *       gamepad-axis "left_x" deadzone=0.2
 *   }
 *   action "look_x" kind="axis" clamp=#false { mouse-axis "x" scale=0.1 }
 *   action "fire" { mouse-button "left"; gamepad-axis "right_trigger" threshold=0.3 }
 *
 * Binding nodes: key, mouse-button, mouse-axis, mouse-wheel, gamepad-button,
 * gamepad-axis; properties scale, deadzone, threshold, gamepad=<slot>.
 * On error returns false and writes a message (with line) to err. */
bool kly_input_map_load_kdl(KlyInputMap *m, const KlyKdlNode *root, char *err, size_t err_cap);
bool kly_input_map_load_file(KlyInputMap *m, const char *path, char *err, size_t err_cap);
/* Writes the map back as KDL `action` nodes under root (round-trips). */
void kly_input_map_write_kdl(const KlyInputMap *m, KlyKdlDoc *doc, KlyKdlNode *root);

/* State of one action for the current tick. pressed/released are edges
 * against the previous tick. A press and release that both land between
 * two ticks still produce one tick of `down`, so taps are never lost. */
typedef struct KlyActionState {
    float value;
    bool down;
    bool pressed;
    bool released;
} KlyActionState;

typedef struct KlyInput KlyInput;
typedef struct KlyInputRecording KlyInputRecording;

/* The map must outlive the input. Actions may be added to it (or bindings
 * changed) while it is in use: they take effect at the next tick, new
 * actions starting up. A recording in progress keeps the actions it
 * started with. */
KlyInput *kly_input_create(const KlyInputMap *map);
void kly_input_destroy(KlyInput *in);
/* Feeds a raw event (frame rate). Gamepads get player slots in connection
 * order (lowest free slot), so slot assignment replays deterministically. */
void kly_input_feed(KlyInput *in, const KlyEvent *ev);
/* Clears held keys/buttons (call on focus loss so nothing sticks). */
void kly_input_release_all(KlyInput *in);
/* Advances one simulation tick: samples actions from the device state (or
 * from the attached replay), updates edges, records if a recorder is
 * attached, and resets per-tick deltas. */
void kly_input_tick(KlyInput *in);
uint64_t kly_input_tick_index(const KlyInput *in); /* ticks sampled so far */

const KlyActionState *kly_input_action(const KlyInput *in, uint32_t action);
static inline bool kly_input_down(const KlyInput *in, uint32_t a) { return kly_input_action(in, a)->down; }
static inline bool kly_input_pressed(const KlyInput *in, uint32_t a) { return kly_input_action(in, a)->pressed; }
static inline bool kly_input_released(const KlyInput *in, uint32_t a) { return kly_input_action(in, a)->released; }
static inline float kly_input_value(const KlyInput *in, uint32_t a) { return kly_input_action(in, a)->value; }
/* Hash of every action's state this tick (for replay divergence checks). */
uint64_t kly_input_state_hash(const KlyInput *in);
uint32_t kly_input_gamepad_slot(const KlyInput *in, uint32_t device); /* UINT32_MAX if none */

/* ---- Recording and replay ----
 * A recording is the per-tick action-state stream: a header with the input
 * map's action names, kinds and hash, then one delta-coded record per tick
 * (changed actions only). Replaying feeds exactly those states back, so the
 * simulation sees identical input regardless of devices or frame timing. */

KlyInputRecording *kly_input_recording_create(void);
void kly_input_recording_destroy(KlyInputRecording *r);
uint64_t kly_input_recording_ticks(const KlyInputRecording *r);
bool kly_input_recording_save(const KlyInputRecording *r, const char *path);
/* Returns NULL (and logs) if the file is missing or malformed. */
KlyInputRecording *kly_input_recording_load(const char *path);
/* Serialized bytes (valid until the recording changes). */
const uint8_t *kly_input_recording_bytes(const KlyInputRecording *r, size_t *size);

/* Starts appending each tick to rec (NULL stops). Clears rec first. */
void kly_input_record(KlyInput *in, KlyInputRecording *rec);
/* Replays rec from its first tick: kly_input_tick reads states from it and
 * ignores devices. Actions are matched by name, so a map with extra or
 * reordered actions still replays (unmatched actions stay up). Returns
 * false if no action matches. NULL stops replaying. */
bool kly_input_replay(KlyInput *in, const KlyInputRecording *rec);
/* True once every recorded tick has been replayed. */
bool kly_input_replay_finished(const KlyInput *in);

KLY_EXTERN_C_END

#endif
