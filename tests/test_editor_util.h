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

#endif
