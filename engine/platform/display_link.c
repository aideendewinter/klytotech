/* Klytotech platform — the display connection's state machine (lost,
 * torn down, reconnected), free of SDL so it can be tested on its own.
 * platform_sdl.c drives it for every video driver: X11 (a loss reported by
 * Xlib's IO error handlers) and Wayland (the wl_display in error after a
 * dispatch: the compositor went away). */
#include "platform_internal.h"

#include <stdio.h>
#include <string.h>

void display_link_init(DisplayLink *l, const char *driver) {
    memset(l, 0, sizeof *l);
    snprintf(l->driver, sizeof l->driver, "%s", driver ? driver : "");
}

bool display_link_note(DisplayLink *l, bool lost_now) {
    if (lost_now && l->state == DISPLAY_LINK_LIVE) l->state = DISPLAY_LINK_LOST;
    if (l->state == DISPLAY_LINK_LIVE || l->quit_reported) return false;
    l->quit_reported = true; /* one quit per loss */
    return true;
}

bool display_link_reconnect(DisplayLink *l, bool lost_now, const DisplayLinkOps *ops) {
    if (lost_now && l->state == DISPLAY_LINK_LIVE) {
        l->state = DISPLAY_LINK_LOST;
        l->quit_reported = true; /* the caller knows already: no quit for this loss */
    }
    if (l->state == DISPLAY_LINK_LIVE) return true;
    if (l->state == DISPLAY_LINK_LOST) {
        /* close the dead connection once, whatever comes next */
        if (ops->video_quit) ops->video_quit(ops->user);
        l->state = DISPLAY_LINK_DOWN;
    }
    l->attempts++;
    /* the same driver: no falling back to another backend while the server is away */
    if (ops->server_answers && !ops->server_answers(ops->user, l->driver)) return false;
    if (!ops->video_init || !ops->video_init(ops->user, l->driver)) return false;
    l->state = DISPLAY_LINK_LIVE;
    l->quit_reported = false;
    l->attempts = 0;
    l->reconnects++;
    return true;
}
