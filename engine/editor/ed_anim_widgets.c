/* Klytotech editor — widgets shared by the animation editors: the time
 * view (ruler, frame grid, cursor, scrubbing, zoom and pan), key diamonds,
 * lasso tests, and how channels are named, grouped and coloured. The dope
 * sheet and graph editor use them now; the timeline editor's tracks and
 * any curve widget (blend curves, camera blends) build on the same views so
 * every editor shows the same time cursor the same way. */
#include "ed_anim.h"
#include "ed_imgui.h"

#include <float.h>
#include <math.h>
#include <stdio.h>

static const EdTheme *th(void) { return ed_current && ed_current->light ? &ed_current->theme_light : &ed_current->theme_dark; }
static ImU32 tc(EdColor c) { return ed_current ? ed_rgba(th()->colors[c]) : 0xffffffffu; }

/* ---- channel naming ---- */

static const char *axis4[4] = { "X", "Y", "Z", "W" };

void ed_anim_channel_label(const char *path, uint32_t index, char *out, size_t cap) {
    KlyPathInfo pi;
    if (!kly_anim_path_parse(path, &pi)) {
        snprintf(out, cap, "%s [%u]", path, index);
        return;
    }
    const char *ax = index < 4 ? axis4[index] : "?";
    switch (pi.kind) {
    case KLY_PATH_BONE:
        switch (pi.bone_prop) {
        case KLY_BONE_LOC: snprintf(out, cap, "%s Location", ax); return;
        case KLY_BONE_ROT: snprintf(out, cap, "%s Quaternion", ax); return;
        case KLY_BONE_EULER: snprintf(out, cap, "%s Euler Rotation", ax); return;
        case KLY_BONE_AXIS_ANGLE:
            if (index == 0) snprintf(out, cap, "Angle");
            else snprintf(out, cap, "%s Axis", index <= 3 ? axis4[index - 1] : "?");
            return;
        case KLY_BONE_SCALE: snprintf(out, cap, "%s Scale", ax); return;
        default: break;
        }
        break;
    case KLY_PATH_MORPH: snprintf(out, cap, "%.*s", (int)pi.name.len, pi.name.ptr); return;
    case KLY_PATH_TRANSFORM: {
        static const char *props[3] = { "Location", "Quaternion", "Scale" };
        snprintf(out, cap, "%s %s", ax, props[pi.bone_prop < 3 ? pi.bone_prop : 0]);
        return;
    }
    case KLY_PATH_EULER: snprintf(out, cap, "%s Euler Rotation", ax); return;
    case KLY_PATH_VISIBLE: snprintf(out, cap, "Visible"); return;
    case KLY_PATH_FLIPBOOK: snprintf(out, cap, "Flipbook Frame"); return;
    case KLY_PATH_PROPERTY: {
        const char *dot = memchr(pi.name.ptr, '.', pi.name.len);
        const char *f = dot ? dot + 1 : pi.name.ptr;
        int fl = (int)(pi.name.len - (size_t)(f - pi.name.ptr));
        snprintf(out, cap, "%.*s [%u]", fl, f, index);
        return;
    }
    default: break;
    }
    snprintf(out, cap, "%s [%u]", path, index);
}

void ed_anim_channel_group(const char *path, char *out, size_t cap, int *kind) {
    KlyPathInfo pi;
    int k = 3;
    if (!kly_anim_path_parse(path, &pi)) {
        snprintf(out, cap, "Other");
    } else if (pi.kind == KLY_PATH_BONE) {
        k = 0;
        snprintf(out, cap, "%.*s", (int)pi.name.len, pi.name.ptr);
    } else if (pi.kind == KLY_PATH_MORPH) {
        k = 1;
        snprintf(out, cap, "Shape Keys");
    } else if (pi.kind == KLY_PATH_PROPERTY) {
        const char *dot = memchr(pi.name.ptr, '.', pi.name.len);
        int n = dot ? (int)(dot - pi.name.ptr) : (int)pi.name.len;
        if (pi.entity.len) snprintf(out, cap, "%.*s: %.*s", (int)pi.entity.len, pi.entity.ptr, n, pi.name.ptr);
        else snprintf(out, cap, "%.*s", n, pi.name.ptr);
    } else {
        k = 2;
        if (pi.entity.len) snprintf(out, cap, "%.*s", (int)pi.entity.len, pi.entity.ptr);
        else snprintf(out, cap, "Object");
    }
    if (kind) *kind = k;
}

uint32_t ed_anim_index_color(uint32_t index) {
    static const uint32_t c[4] = { 0xe5534bff, 0x6cc24aff, 0x4a8fe5ff, 0xe5c34aff };
    return c[index & 3];
}

/* Blender's keyframe theme colours (selected keys use the accent). */
uint32_t ed_anim_key_type_color(KlyKeyType t) {
    switch (t) {
    case KLY_KEY_BREAKDOWN: return 0x54bfedff;
    case KLY_KEY_MOVING_HOLD: return 0x5c5656ff;
    case KLY_KEY_EXTREME: return 0xe8b3ccff;
    case KLY_KEY_JITTER: return 0x94e575ff;
    case KLY_KEY_GENERATED: return 0x585858ff;
    default: return 0xe8e8e8ff;
    }
}

/* ---- drawing ---- */

void ed_anim_diamond(ImDrawList *dl, float x, float y, float r, uint32_t fill, uint32_t edge) {
    ImVec2 p[4] = { ed_v2(x, y - r), ed_v2(x + r, y), ed_v2(x, y + r), ed_v2(x - r, y) };
    ImDrawList_AddQuadFilled(dl, p[0], p[1], p[2], p[3], fill);
    ImDrawList_AddQuad(dl, p[0], p[1], p[2], p[3], edge, 1.2f);
}

bool ed_anim_point_in_poly(KlyVec2 p, const KlyVec2 *poly, uint32_t n) {
    bool in = false;
    for (uint32_t i = 0, j = n ? n - 1 : 0; i < n; j = i++) {
        if (((poly[i].y > p.y) != (poly[j].y > p.y)) &&
            (p.x < (poly[j].x - poly[i].x) * (p.y - poly[i].y) / (poly[j].y - poly[i].y + 1e-12f) + poly[i].x))
            in = !in;
    }
    return in;
}

/* A frame step that keeps labels about 60 px apart. */
static int frame_step(const EdTimeView *tv, float fps) {
    static const int steps[] = { 1, 2, 5, 10, 20, 50, 100, 200, 500, 1000, 5000 };
    float px_per_frame = tv->px_per_s / fps;
    for (size_t i = 0; i < KLY_ARRAY_COUNT(steps); i++)
        if (px_per_frame * (float)steps[i] >= 48.0f) return steps[i];
    return 10000;
}

void ed_anim_time_view_fit(EdTimeView *tv, float t0, float t1) {
    if (t1 <= t0) t1 = t0 + 1.0f;
    float w = tv->w > 40 ? tv->w : 400.0f;
    float pad = (t1 - t0) * 0.06f;
    tv->px_per_s = w / (t1 - t0 + 2 * pad);
    tv->t0 = t0 - pad;
}

void ed_anim_time_view_input(EdTimeView *tv, bool hovered) {
    ImGuiIO *io = igGetIO_Nil();
    if (!hovered) return;
    if (io->MouseWheel != 0.0f && !io->KeyCtrl) {
        float mx = io->MousePos.x, t = ed_tv_t(tv, mx);
        tv->px_per_s = KLY_CLAMP(tv->px_per_s * powf(1.15f, io->MouseWheel), 4.0f, 20000.0f);
        tv->t0 = t - (mx - tv->x) / tv->px_per_s;
    }
    if (igIsMouseDragging(ImGuiMouseButton_Middle, 0.0f)) tv->t0 -= io->MouseDelta.x / tv->px_per_s;
}

void ed_anim_time_grid(EdAnim *a, const EdTimeView *tv, ImDrawList *dl, float y, float h) {
    float fps = a->t.fps;
    int step = frame_step(tv, fps);
    int f0 = (int)floorf(tv->t0 * fps / (float)step) * step;
    ImU32 minor = ed_alpha(tc(ED_COL_BORDER), 0.35f);
    for (int f = f0;; f += step) {
        float x = ed_tv_x(tv, (float)f / fps);
        if (x > tv->x + tv->w) break;
        if (x < tv->x) continue;
        ImDrawList_AddLine(dl, ed_v2(x, y), ed_v2(x, y + h), minor, 1.0f);
    }
    /* outside the playback range: dimmed */
    float s, e;
    ed_anim_play_range(a, &s, &e);
    ImU32 dim = ed_alpha(tc(ED_COL_BG), 0.45f);
    float xs = ed_tv_x(tv, s), xe = ed_tv_x(tv, e);
    if (xs > tv->x) ImDrawList_AddRectFilled(dl, ed_v2(tv->x, y), ed_v2(KLY_MIN(xs, tv->x + tv->w), y + h), dim, 0, 0);
    if (xe < tv->x + tv->w) ImDrawList_AddRectFilled(dl, ed_v2(KLY_MAX(xe, tv->x), y), ed_v2(tv->x + tv->w, y + h), dim, 0, 0);
}

void ed_anim_cursor_line(EdAnim *a, const EdTimeView *tv, ImDrawList *dl, float y, float h) {
    float x = ed_tv_x(tv, a->t.time);
    if (x < tv->x || x > tv->x + tv->w) return;
    ImDrawList_AddLine(dl, ed_v2(x, y), ed_v2(x, y + h), tc(ED_COL_ACCENT), 2.0f);
}

void ed_anim_ruler(EdAnim *a, EdTimeView *tv, float x, float y, float w, float h, const char *anchor) {
    tv->x = x;
    tv->w = w;
    ImDrawList *dl = igGetWindowDrawList();
    ImDrawList_AddRectFilled(dl, ed_v2(x, y), ed_v2(x + w, y + h), tc(ED_COL_PANEL_ALT), 0, 0);
    float fps = a->t.fps;
    int step = frame_step(tv, fps);
    int f0 = (int)floorf(tv->t0 * fps / (float)step) * step;
    ImDrawList_PushClipRect(dl, ed_v2(x, y), ed_v2(x + w, y + h), true);
    for (int f = f0;; f += step) {
        float fx = ed_tv_x(tv, (float)f / fps);
        if (fx > x + w) break;
        ImDrawList_AddLine(dl, ed_v2(fx, y + h - 6), ed_v2(fx, y + h), tc(ED_COL_TEXT_DIM), 1.0f);
        char lbl[16];
        snprintf(lbl, sizeof lbl, "%d", f);
        ImDrawList_AddText_Vec2(dl, ed_v2(fx + 3, y + 2), tc(ED_COL_TEXT_DIM), lbl, NULL);
    }
    /* cursor badge with the frame number */
    float cx = ed_tv_x(tv, a->t.time);
    char cur[16];
    snprintf(cur, sizeof cur, "%d", ed_anim_frame_of(a, a->t.time));
    ImVec2 ts = igCalcTextSize(cur, NULL, false, -1);
    ImDrawList_AddRectFilled(dl, ed_v2(cx - ts.x * 0.5f - 4, y + 1), ed_v2(cx + ts.x * 0.5f + 4, y + h - 1), tc(ED_COL_ACCENT), 3, 0);
    ImDrawList_AddText_Vec2(dl, ed_v2(cx - ts.x * 0.5f, y + 2), tc(ED_COL_BG), cur, NULL);
    ImDrawList_PopClipRect(dl);
    /* interaction */
    igSetCursorScreenPos(ed_v2(x, y));
    char id[96];
    snprintf(id, sizeof id, "##ruler_%s", anchor ? anchor : "t");
    igInvisibleButton(id, ed_v2(KLY_MAX(w, 1.0f), KLY_MAX(h, 1.0f)), ImGuiButtonFlags_MouseButtonLeft);
    if (anchor) ed_kui_anchor(anchor);
    if (igIsItemActive()) {
        float t = ed_tv_t(tv, igGetMousePos().x);
        ed_anim_set_time(a, ed_anim_snap_time(a, t));
        tv->scrubbing = true;
    } else {
        tv->scrubbing = false;
    }
    ed_anim_time_view_input(tv, igIsItemHovered(0));
}
