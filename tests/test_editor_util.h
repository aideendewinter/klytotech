/* Shared helpers for the editor test suites: a headless GPU, an editor
 * with its config in the test temp dir, frame stepping with offscreen
 * rendering, pixel queries and screenshots.
 *
 * Screenshots go to $KLY_EDITOR_SCREENSHOTS when set (kept), otherwise to
 * the test temp dir (removed after the run). */
#ifndef KLY_TEST_EDITOR_UTIL_H
#define KLY_TEST_EDITOR_UTIL_H

#include "kly_test.h"
#include "kly/editor.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/thread.h"

#include <stdio.h>
#include <stdlib.h>

typedef struct EdT {
    KlyRhi *rhi;
    KlyEditor *ed;
    uint32_t w, h;
    uint8_t *px;          /* last rendered frame (NULL without a GPU) */
    char dir[512];        /* per-test directory */
} EdT;

static KlyRhi *edt_gpu(void) {
    static bool noted;
    KlyRhi *rhi = kly_editor_rhi_create(0, true);
    if (!noted) {
        fprintf(stderr, "    note: %s\n", rhi ? "editor GPU tests on a Vulkan device" : "no Vulkan device, editor rendering skipped");
        noted = true;
    }
    return rhi;
}

static inline void edt_init_desc(EdT *t, const char *name, uint32_t w, uint32_t h, bool gpu, KlyEditorDesc *desc) {
    memset(t, 0, sizeof *t);
    t->w = w;
    t->h = h;
    snprintf(t->dir, sizeof t->dir, "%s/%s", kly_test_tmpdir(), name);
    kly_fs_remove_tree(t->dir);
    kly_fs_mkdirs(t->dir);
    if (gpu) t->rhi = edt_gpu();
    static char cfg[600];
    snprintf(cfg, sizeof cfg, "%s/config", t->dir);
    desc->config_dir = cfg;
    desc->rhi = t->rhi;
    /* Game modules aren't built unless a test asks for them (editor_modules). */
    desc->no_game_modules = true;
    /* New Project's default location stays in the test dir (not ~/Documents). */
    static char projects[600];
    snprintf(projects, sizeof projects, "%s/projects", t->dir);
    desc->projects_dir = projects;
}

static inline void edt_init(EdT *t, const char *name, uint32_t w, uint32_t h, bool gpu) {
    KlyEditorDesc d = { 0 };
    edt_init_desc(t, name, w, h, gpu, &d);
    t->ed = kly_editor_create(&d);
    if (t->rhi) t->px = kly_alloc((size_t)w * h * 4);
}

/* Builds n frames; renders the last one when a GPU exists. */
static inline void edt_frames(EdT *t, int n) {
    for (int i = 0; i < n; i++) kly_editor_frame(t->ed, 1.0f / 60.0f, t->w, t->h);
    if (t->rhi) kly_editor_wait_resident(t->ed); /* the capture shows the scene as built */
    if (t->rhi) KLY_EXPECT(kly_editor_render_offscreen(t->ed, t->px));
}

static inline void edt_shot(EdT *t, const char *name) {
    if (!t->px) return;
    const char *keep = getenv("KLY_EDITOR_SCREENSHOTS");
    char path[700];
    if (keep && keep[0]) {
        kly_fs_mkdirs(keep);
        snprintf(path, sizeof path, "%s/%s.png", keep, name);
    } else {
        snprintf(path, sizeof path, "%s/%s.png", t->dir, name);
    }
    KLY_EXPECT(kly_editor_write_png(path, t->px, t->w, t->h));
}

static inline void edt_fini(EdT *t) {
    kly_editor_destroy(t->ed);
    kly_free(t->px);
    if (t->rhi) {
        uint32_t live = 0, verr = 0;
        kly_editor_rhi_report(t->rhi, &live, &verr);
        KLY_EXPECT_EQ_INT(live, 0);
        KLY_EXPECT_EQ_INT(verr, 0);
        kly_editor_rhi_destroy(t->rhi);
    }
}

/* Pixels within tol (per channel) of rgba (0xRRGGBBAA, alpha ignored) in a
 * rectangle. */
static inline uint32_t edt_count(const EdT *t, float x, float y, float w, float h, uint32_t rgba, int tol) {
    if (!t->px) return 0;
    int r = (int)(rgba >> 24), g = (int)((rgba >> 16) & 0xff), b = (int)((rgba >> 8) & 0xff);
    uint32_t n = 0;
    int x0 = (int)KLY_MAX(x, 0.0f), y0 = (int)KLY_MAX(y, 0.0f);
    int x1 = (int)KLY_MIN(x + w, (float)t->w), y1 = (int)KLY_MIN(y + h, (float)t->h);
    for (int yy = y0; yy < y1; yy++)
        for (int xx = x0; xx < x1; xx++) {
            const uint8_t *p = &t->px[((size_t)yy * t->w + (size_t)xx) * 4];
            if (abs(p[0] - r) <= tol && abs(p[1] - g) <= tol && abs(p[2] - b) <= tol) n++;
        }
    return n;
}

/* Pixels of a day sky in a rectangle: clearly blue (the procedural sky's
 * gradient varies, so no single colour). */
static inline uint32_t edt_count_sky(const EdT *t, float x, float y, float w, float h) {
    if (!t->px) return 0;
    uint32_t n = 0;
    int x0 = (int)KLY_MAX(x, 0.0f), y0 = (int)KLY_MAX(y, 0.0f);
    int x1 = (int)KLY_MIN(x + w, (float)t->w), y1 = (int)KLY_MIN(y + h, (float)t->h);
    for (int yy = y0; yy < y1; yy++)
        for (int xx = x0; xx < x1; xx++) {
            const uint8_t *p = &t->px[((size_t)yy * t->w + (size_t)xx) * 4];
            if (p[2] > 110 && p[2] > p[0] + 35 && p[2] >= p[1]) n++;
        }
    return n;
}

/* Distinct "ink" pixels (differing from the dominant background by more
 * than tol) in a rectangle: a cheap "text was rendered here" check. */
static inline uint32_t edt_ink(const EdT *t, float x, float y, float w, float h, int tol) {
    if (!t->px) return 0;
    int x0 = (int)KLY_MAX(x, 0.0f), y0 = (int)KLY_MAX(y, 0.0f);
    int x1 = (int)KLY_MIN(x + w, (float)t->w), y1 = (int)KLY_MIN(y + h, (float)t->h);
    if (x1 <= x0 || y1 <= y0) return 0;
    const uint8_t *bg = &t->px[((size_t)y0 * t->w + (size_t)x0) * 4];
    uint32_t n = 0;
    for (int yy = y0; yy < y1; yy++)
        for (int xx = x0; xx < x1; xx++) {
            const uint8_t *p = &t->px[((size_t)yy * t->w + (size_t)xx) * 4];
            if (abs(p[0] - bg[0]) + abs(p[1] - bg[1]) + abs(p[2] - bg[2]) > tol) n++;
        }
    return n;
}

/* A left-button drag from (x0, y0) to (x1, y1) over several frames, as a
 * user would (ImGui needs frames between press, motion and release). */
static inline void edt_drag_xy(EdT *t, float x0, float y0, float x1, float y1) {
    KlyEvent e = { .type = KLY_EVENT_MOUSE_MOTION };
    e.motion.x = x0;
    e.motion.y = y0;
    kly_editor_feed(t->ed, &e);
    edt_frames(t, 1);
    KlyEvent d = { .type = KLY_EVENT_MOUSE_BUTTON_DOWN };
    d.button.button = KLY_MOUSE_LEFT;
    d.button.x = x0;
    d.button.y = y0;
    d.button.clicks = 1;
    kly_editor_feed(t->ed, &d);
    edt_frames(t, 1);
    for (int i = 1; i <= 6; i++) {
        e.motion.x = x0 + (x1 - x0) * (float)i / 6;
        e.motion.y = y0 + (y1 - y0) * (float)i / 6;
        kly_editor_feed(t->ed, &e);
        edt_frames(t, 1);
    }
    d.type = KLY_EVENT_MOUSE_BUTTON_UP;
    d.button.x = x1;
    d.button.y = y1;
    kly_editor_feed(t->ed, &d);
    edt_frames(t, 2);
}

/* Drags from the centre of one anchor to the centre of another. */
static inline bool edt_drag(EdT *t, const char *from, const char *to) {
    KlyEditorRect a, b;
    if (!kly_editor_ui_find(t->ed, from, &a) || !kly_editor_ui_find(t->ed, to, &b)) {
        fprintf(stderr, "    (no UI anchor '%s' or '%s')\n", from, to);
        return false;
    }
    edt_drag_xy(t, a.x + a.w * 0.5f, a.y + a.h * 0.5f, b.x + b.w * 0.5f, b.y + b.h * 0.5f);
    return true;
}

/* Pressing and releasing a key (with modifiers). */
static inline void edt_key(EdT *t, KlyKey k, uint32_t mods) {
    KlyEvent e = { .type = KLY_EVENT_KEY_DOWN };
    e.key.key = k;
    e.key.mods = mods;
    kly_editor_feed(t->ed, &e);
    e.type = KLY_EVENT_KEY_UP;
    e.key.mods = 0;
    kly_editor_feed(t->ed, &e);
}

/* Pixel at (x, y) of the last rendered frame as 0xRRGGBBAA (0 without one). */
static inline uint32_t edt_pixel(const EdT *t, float x, float y) {
    if (!t->px || x < 0 || y < 0 || x >= (float)t->w || y >= (float)t->h) return 0;
    const uint8_t *p = &t->px[((size_t)y * t->w + (size_t)x) * 4];
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* Clicks the centre of a named UI anchor (found in the last built frame). */
static inline bool edt_click(EdT *t, const char *label, bool dbl) {
    KlyEditorRect r;
    if (!kly_editor_ui_find(t->ed, label, &r)) {
        fprintf(stderr, "    (no UI anchor '%s')\n", label);
        return false;
    }
    kly_editor_ui_click(t->ed, r.x + r.w * 0.5f, r.y + r.h * 0.5f, dbl);
    return true;
}

/* Scrolls the panel under an anchor with the wheel until the anchor is in
 * the window. */
static inline bool edt_scroll_to(EdT *t, const char *anchor) {
    /* the anchor's panel: its visible region, recorded with anchor names */
    kly_editor_ui_record_names(t->ed, true);
    edt_frames(t, 1);
    KlyEditorRect r, c;
    for (int i = 0; i < 200; i++) {
        if (!kly_editor_ui_find(t->ed, anchor, &r)) return false;
        bool clip = kly_editor_ui_clip(t->ed, anchor, &c) && c.h > 0;
        float top = clip ? c.y : 40.0f, bottom = clip ? c.y + c.h : (float)t->h - 40;
        if (r.y >= top && r.y + r.h <= bottom) return true;
        /* the wheel over that panel, not over whatever lies at the window's edge */
        KlyEvent ev = { .type = KLY_EVENT_MOUSE_MOTION };
        ev.motion.x = clip ? c.x + c.w * 0.5f : r.x + r.w * 0.5f;
        ev.motion.y = clip ? c.y + c.h * 0.5f : (r.y > (float)t->h - 60 ? (float)t->h - 60 : (r.y < 60 ? 60.0f : r.y));
        kly_editor_feed(t->ed, &ev);
        KlyEvent w = { .type = KLY_EVENT_MOUSE_WHEEL };
        w.wheel.y = r.y >= top ? -5.0f : 5.0f;
        kly_editor_feed(t->ed, &w);
        edt_frames(t, 1);
    }
    return false;
}

/* Scrolls a panel docked at the bottom (under the viewport, above the
 * status bar) in small wheel steps until the anchor is inside that panel:
 * edt_scroll_to's whole-window test passes there for rows scrolled above
 * the panel's top. */
static inline bool edt_scroll_to_bottom_panel(EdT *t, const char *anchor) {
    KlyEditorRect r, vp, st;
    for (int i = 0; i < 200; i++) {
        if (!kly_editor_ui_find(t->ed, anchor, &r) || !kly_editor_ui_find(t->ed, "viewport.image", &vp) ||
            !kly_editor_ui_find(t->ed, "status.zone", &st))
            return false;
        float top = vp.y + vp.h + 32, bottom = st.y - 6; /* under the panel's tabs, above the status bar */
        if (r.y >= top && r.y + r.h <= bottom) return true;
        KlyEvent ev = { .type = KLY_EVENT_MOUSE_MOTION };
        ev.motion.x = r.x + r.w * 0.5f;
        ev.motion.y = bottom - 4; /* the panel's lowest row: under a child region at its top (the Assets grid) */
        kly_editor_feed(t->ed, &ev);
        KlyEvent w = { .type = KLY_EVENT_MOUSE_WHEEL };
        w.wheel.y = r.y + r.h > bottom ? -0.25f : 0.25f;
        kly_editor_feed(t->ed, &w);
        edt_frames(t, 1);
    }
    return false;
}

/* The same, the wheel turned in the column of another anchor `over`, at
 * its height kept within the window's lower three quarters: for an anchor
 * scrolled above a panel whose top is below the window's top edge, where
 * edt_scroll_to's mouse (at y 60) is over something else. */
static inline bool edt_scroll_to_over(EdT *t, const char *anchor, const char *over) {
    KlyEditorRect r, o;
    for (int i = 0; i < 80; i++) {
        if (!kly_editor_ui_find(t->ed, anchor, &r) || !kly_editor_ui_find(t->ed, over, &o)) return false;
        if (r.y > 40 && r.y + r.h < (float)t->h - 40) return true;
        KlyEvent ev = { .type = KLY_EVENT_MOUSE_MOTION };
        ev.motion.x = o.x + o.w * 0.5f;
        /* (kept on the window's lower part as the content moves) */
        float y = o.y + o.h * 0.5f, lo = (float)t->h * 0.25f, hi = (float)t->h - 60;
        ev.motion.y = y < lo ? lo : y > hi ? hi : y;
        kly_editor_feed(t->ed, &ev);
        KlyEvent w = { .type = KLY_EVENT_MOUSE_WHEEL };
        w.wheel.y = r.y > 40 ? -5.0f : 5.0f;
        kly_editor_feed(t->ed, &w);
        edt_frames(t, 1);
    }
    return false;
}

#endif
