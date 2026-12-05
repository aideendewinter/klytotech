/* Klytotech platform — internals shared by the platform module's files. */
#ifndef KLY_PLATFORM_INTERNAL_H
#define KLY_PLATFORM_INTERNAL_H

#include "kly/mem.h"
#include "kly/platform.h"
#include "kly/serial.h"

/* Gamepads beyond this many connected at once are ignored by input actions. */
#define INPUT_MAX_PADS 8

const char *input_mouse_button_name(int32_t code);
const char *input_pad_button_name(int32_t code);
const char *input_pad_axis_name(int32_t code);

typedef KlyVec(KlyBinding) BindingVec;

typedef struct InputAction {
    const char *name; /* interned */
    KlyActionKind kind;
    bool clamp;
    BindingVec bindings;
} InputAction;

struct KlyInputMap {
    KlyVec(InputAction) actions;
};

typedef struct RecAction {
    const char *name; /* interned */
    KlyActionKind kind;
} RecAction;

struct KlyInputRecording {
    KlyVec(RecAction) actions;
    uint64_t map_hash;
    uint64_t ticks;
    KlyBinWriter body;          /* per-tick delta records */
    KlyBinWriter cache;         /* full serialized form, rebuilt on demand */
    bool cache_valid;
};

/* ---- the display connection (display_link.c) ----
 * LIVE: windows present. LOST: the server went away (X11: Xlib's IO
 * error handlers; Wayland: the wl_display in error); nothing may touch
 * the connection but teardown, and one quit is reported. DOWN: the video
 * subsystem was quit (the dead connection closed), waiting for a server
 * to answer; reconnecting initialises it again on the same driver. */
typedef enum DisplayLinkState { DISPLAY_LINK_LIVE, DISPLAY_LINK_LOST, DISPLAY_LINK_DOWN } DisplayLinkState;

typedef struct DisplayLink {
    DisplayLinkState state;
    bool quit_reported;     /* the quit for this loss was queued */
    char driver[32];        /* "x11", "wayland"...: a reconnect takes the same one */
    uint32_t attempts;      /* reconnects tried since the loss */
    uint32_t reconnects;    /* completed */
} DisplayLink;

typedef struct DisplayLinkOps {
    void (*video_quit)(void *user);                         /* closes the dead connection */
    bool (*server_answers)(void *user, const char *driver); /* NULL: always */
    bool (*video_init)(void *user, const char *driver);
    void *user;
} DisplayLinkOps;

void display_link_init(DisplayLink *l, const char *driver);
/* Pumping: lost_now is what the driver reports. True when a quit is to be
 * queued (once per loss). */
bool display_link_note(DisplayLink *l, bool lost_now);
/* kly_platform_reconnect: LOST -> DOWN (video_quit, once), DOWN -> LIVE
 * when the server answers and video initialises. True when live. A loss
 * not noted by pumping yet (lost_now) is taken without a quit. */
bool display_link_reconnect(DisplayLink *l, bool lost_now, const DisplayLinkOps *ops);

#endif
