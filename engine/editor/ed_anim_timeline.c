/* Klytotech editor — the Timeline editor (.ktimeline, kly/timeline.h).
 *
 * The timeline of the selected director (or any picked from the project)
 * is drawn on the shared time cursor: one row per track (type, binding,
 * mute), clips as bars with their ease-in / ease-out ramps, signals as
 * flags, property tracks' keys as ticks. Drag a clip to move it (onto
 * another track of the same type too), drag its ends to trim it (the
 * content stays put), drag a signal to retime it; Delete removes the
 * selection. Add track / Add signal (at the cursor) / Add clip (an
 * animation track gets the bound entity's current clip at the cursor) are
 * in the toolbar. Double-clicking an animation clip opens that clip on the
 * bound entity in the Dope Sheet / Graph Editor with the cursor at the
 * matching clip time. With "Preview cameras" the viewport looks through the
 * camera track's camera at the cursor (ed_anim_camera.c).
 *
 * Every edit is one undo step (whole-timeline snapshots before / after; a
 * drag re-applies its total delta to the snapshot each frame). Edited
 * timelines are written by kly_editor_save.
 *
 * UI anchors: tl.track.<i>, tl.clip.<track>.<clip>, tl.clip_start.<t>.<c>,
 * tl.clip_end.<t>.<c>, tl.signal.<track>.<i>, tl.lanes, tl.ruler,
 * tl.timeline (picker), tl.add_track, tl.add_track.<type>, tl.add_clip,
 * tl.add_signal, tl.delete, tl.preview_cameras, tl.mute.<i>. */
#include "ed_anim.h"
#include "ed_imgui.h"
#include "kly/ecs.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/log.h"

#include <float.h>
#include <math.h>
#include <stdio.h>

#define HEAD_W 200.0f
#define ROW_H 28.0f
#define RULER_H 22.0f
#define EDGE_PX 6.0f

static const char *const type_names[KLY_TRACK_TYPE_COUNT] = { "animation", "activation", "property", "audio",
                                                              "camera",    "signal",     "nested" };
static const uint32_t type_colors[KLY_TRACK_TYPE_COUNT] = { 0x4f86d9ff, 0x8a8a8aff, 0x6cc24aff, 0xd9a24fff,
                                                            0xb56cd9ff, 0xd95f4fff, 0x4fc2c2ff };

static const EdTheme *th(const KlyEditor *ed) { return ed->light ? &ed->theme_light : &ed->theme_dark; }
static ImU32 tc(const KlyEditor *ed, EdColor c) { return ed_rgba(th(ed)->colors[c]); }

/* ---- documents ---- */

static void load_dir(EdAnim *a, const char *dir, int depth) {
    KlyPathList names = { 0 };
    if (depth > 16 || !kly_fs_list(dir, &names)) return;
    kly_vec_foreach(char *, nm, &names) {
        KlyStrBuf p = { 0 };
        kly_path_join(&p, dir, *nm);
        size_t len = strlen(*nm);
        if (kly_fs_is_dir(kly_sb_cstr(&p))) {
            load_dir(a, kly_sb_cstr(&p), depth + 1);
        } else if (len > 10 && strcmp(*nm + len - 10, ".ktimeline") == 0) {
            EdTimelineDoc d = { 0 };
            if (kly_timeline_load(kly_sb_cstr(&p), &d.tl) && d.tl.guid) {
                d.guid = d.tl.guid;
                d.path = kly_strdup(kly_sb_cstr(&p));
                kly_vec_push(&a->tl.docs, d);
            } else {
                kly_timeline_free(&d.tl);
            }
        }
        kly_sb_free(&p);
    }
    kly_fs_list_free(&names);
}

void ed_anim_timeline_load(EdAnim *a) {
    a->tl.sel_track = a->tl.sel_clip = a->tl.sel_signal = -1;
    a->tl.snap = true;
    a->tl.tv.px_per_s = 80.0f;
    a->tl.tv.t0 = -0.25f;
    KlyStrBuf dir = { 0 };
    kly_path_join(&dir, a->ed->root, "assets");
    load_dir(a, kly_sb_cstr(&dir), 0);
    kly_sb_free(&dir);
}

void ed_anim_timeline_free(EdAnim *a) {
    kly_vec_foreach(EdTimelineDoc, d, &a->tl.docs) {
        kly_timeline_free(&d->tl);
        kly_free(d->path);
    }
    kly_vec_free(&a->tl.docs);
    if (a->tl.has_before) kly_timeline_free(&a->tl.before);
    a->tl.has_before = false;
}

bool ed_anim_timeline_save(EdAnim *a) {
    bool ok = true;
    kly_vec_foreach(EdTimelineDoc, d, &a->tl.docs) {
        if (!d->dirty) continue;
        if (ed_files_blocked(a->ed, d->path)) { /* changed on disk: waits for the prompt */
            ok = false;
            continue;
        }
        if (kly_timeline_save(&d->tl, d->path)) {
            d->dirty = false;
            ed_files_synced(a->ed, d->path);
        }
        else ok = false;
    }
    return ok;
}

EdTimelineDoc *ed_anim_timeline_doc(EdAnim *a, uint64_t guid) {
    kly_vec_foreach(EdTimelineDoc, d, &a->tl.docs) if (d->guid == guid) return d;
    return NULL;
}

static KlyTimeline *open_tl(EdAnim *a) {
    EdTimelineDoc *d = a->tl.open ? ed_anim_timeline_doc(a, a->tl.open) : NULL;
    return d ? &d->tl : NULL;
}

/* ---- undo ---- */

typedef struct TlCmd {
    EdAnim *a;
    uint64_t guid;
    KlyTimeline tl[2];
} TlCmd;

static void tl_apply(TlCmd *c, int side) {
    EdTimelineDoc *d = ed_anim_timeline_doc(c->a, c->guid);
    if (!d) return;
    kly_timeline_free(&d->tl);
    kly_timeline_copy(&d->tl, &c->tl[side]);
    d->dirty = true;
    c->a->tl.sel_clip = c->a->tl.sel_signal = -1;
}
static void tl_undo(void *p) { tl_apply(p, 0); }
static void tl_redo(void *p) { tl_apply(p, 1); }
static void tl_free(void *p) {
    TlCmd *c = p;
    kly_timeline_free(&c->tl[0]);
    kly_timeline_free(&c->tl[1]);
    kly_free(c);
}

static void tl_begin(EdAnim *a, const char *label) {
    KlyTimeline *t = open_tl(a);
    if (!t || a->tl.has_before) return;
    kly_timeline_copy(&a->tl.before, t);
    a->tl.has_before = true;
    snprintf(a->tl.before_label, sizeof a->tl.before_label, "%s", label);
}

/* Back to the snapshot (drags re-apply their delta to it). */
static void tl_restore(EdAnim *a) {
    KlyTimeline *t = open_tl(a);
    if (!t || !a->tl.has_before) return;
    kly_timeline_free(t);
    kly_timeline_copy(t, &a->tl.before);
}

static void tl_end(EdAnim *a) {
    if (!a->tl.has_before) return;
    a->tl.has_before = false;
    KlyTimeline *t = open_tl(a);
    if (!t || kly_timeline_hash(t) == kly_timeline_hash(&a->tl.before)) {
        kly_timeline_free(&a->tl.before);
        return;
    }
    EdTimelineDoc *d = ed_anim_timeline_doc(a, a->tl.open);
    d->dirty = true;
    TlCmd *c = KLY_NEW(TlCmd);
    c->a = a;
    c->guid = a->tl.open;
    c->tl[0] = a->tl.before; /* moved */
    kly_timeline_copy(&c->tl[1], t);
    if (a->ed->undo)
        kly_undo_push(a->ed->undo, &(KlyUndoCommandDesc){ .label = a->tl.before_label, .redo = tl_redo, .undo = tl_undo,
                                                           .free = tl_free, .data = c });
    else tl_free(c);
}

/* ---- bindings ---- */

static KlyEntity director_of(EdAnim *a) {
    KlyEcs *ecs = a->ed->ecs;
    KlyEntity e = a->ed->selected;
    if (e && kly_entity_alive(ecs, e)) {
        const KlyDirector *d = kly_get(ecs, e, KlyDirector);
        if (d && d->timeline == a->tl.open) return e;
    }
    KlyEntity found = 0;
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyDirector), KLY_ACCESS_READ } } });
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);) {
        const KlyDirector *d = kly_field(&it, KlyDirector, 0);
        for (uint32_t i = 0; i < it.count && !found; i++)
            if (d[i].timeline == a->tl.open) found = it.entities[i];
    }
    kly_query_free(ecs, q);
    return found;
}

static uint64_t role_guid(EdAnim *a, const char *role) {
    KlyEntity dir = director_of(a);
    const KlyDirector *d = dir ? kly_get(a->ed->ecs, dir, KlyDirector) : NULL;
    if (!d || !role) return 0;
    kly_vec_foreach(const KlyTimelineBinding, b, &d->bindings) if (b->role && strcmp(b->role, role) == 0) return b->guid;
    return 0;
}

static KlyEntity track_entity(EdAnim *a, const KlyTimelineTrack *tr) {
    uint64_t g = tr->guid ? tr->guid : role_guid(a, tr->role);
    if (g) return kly_entity_by_guid(a->ed->ecs, g);
    return tr->role ? 0 : director_of(a);
}

uint64_t ed_anim_timeline_camera(EdAnim *a) {
    KlyTimeline *t = open_tl(a);
    if (!t) return 0;
    float best = 0.0f;
    uint64_t cam = 0;
    for (uint32_t i = 0; i < t->tracks.len; i++) {
        const KlyTimelineTrack *tr = &t->tracks.data[i];
        if (tr->type != KLY_TRACK_CAMERA || tr->muted) continue;
        for (uint32_t c = 0; c < tr->clips.len; c++) {
            float w = kly_timeline_clip_weight(tr, c, a->t.time);
            const KlyTimelineClip *cl = &tr->clips.data[c];
            uint64_t g = cl->camera ? cl->camera : role_guid(a, cl->role);
            if (w > best && g) best = w, cam = g;
        }
    }
    return cam;
}

/* ---- panel ---- */

static void label_of(const KlyTimelineTrack *tr, char *out, size_t cap) {
    if (tr->guid) snprintf(out, cap, "#%llu", (unsigned long long)tr->guid);
    else if (tr->role) snprintf(out, cap, "@%s", tr->role);
    else snprintf(out, cap, "director");
}

static void pick_timeline(EdAnim *a) {
    /* the selected director's timeline opens by itself */
    KlyEcs *ecs = a->ed->ecs;
    KlyEntity e = a->ed->selected;
    const KlyDirector *d = e && kly_entity_alive(ecs, e) ? kly_get(ecs, e, KlyDirector) : NULL;
    if (d && d->timeline && d->timeline != a->tl.open && ed_anim_timeline_doc(a, d->timeline)) {
        a->tl.open = d->timeline;
        a->tl.fit_pending = true;
        a->tl.sel_track = a->tl.sel_clip = a->tl.sel_signal = -1;
    }
    KlyTimeline *t = open_tl(a);
    igSetNextItemWidth(180);
    if (igBeginCombo("##timeline", t ? t->name : "No timeline", 0)) {
        kly_vec_foreach(EdTimelineDoc, doc, &a->tl.docs) {
            if (igSelectable_Bool(doc->tl.name, doc->guid == a->tl.open, 0, ed_v2(0, 0))) {
                a->tl.open = doc->guid;
                a->tl.fit_pending = true;
                a->tl.sel_track = a->tl.sel_clip = a->tl.sel_signal = -1;
            }
            char an[160];
            snprintf(an, sizeof an, "tl.timeline.%s", doc->tl.name);
            ed_kui_anchor(an);
        }
        igEndCombo();
    }
    ed_kui_anchor("tl.timeline");
}

static void delete_selection(EdAnim *a) {
    KlyTimeline *t = open_tl(a);
    EdTimelineState *s = &a->tl;
    if (!t || s->sel_track < 0 || (uint32_t)s->sel_track >= t->tracks.len) return;
    tl_begin(a, "Delete from timeline");
    if (s->sel_clip >= 0) kly_timeline_remove_clip(t, (uint32_t)s->sel_track, (uint32_t)s->sel_clip);
    else if (s->sel_signal >= 0) kly_timeline_remove_signal(t, (uint32_t)s->sel_track, (uint32_t)s->sel_signal);
    else kly_timeline_remove_track(t, (uint32_t)s->sel_track);
    tl_end(a);
    s->sel_track = s->sel_clip = s->sel_signal = -1;
}

static void toolbar(KlyEditor *ed, EdAnim *a) {
    EdTimelineState *s = &a->tl;
    pick_timeline(a);
    KlyTimeline *t = open_tl(a);
    if (!t) return;
    igSameLine(0, 8);
    igSetNextItemWidth(110);
    if (igBeginCombo("##addtrack", KUI_ICON_PLUS " Track", 0)) {
        for (int i = 0; i < KLY_TRACK_TYPE_COUNT; i++) {
            if (igSelectable_Bool(type_names[i], false, 0, ed_v2(0, 0))) {
                tl_begin(a, "Add track");
                char nm[48];
                snprintf(nm, sizeof nm, "%c%s %u", type_names[i][0] - 32, type_names[i] + 1, t->tracks.len + 1);
                uint32_t k = kly_timeline_add_track(t, (KlyTrackType)i, nm);
                tl_end(a);
                s->sel_track = (int32_t)k;
                s->sel_clip = s->sel_signal = -1;
            }
            char an[48];
            snprintf(an, sizeof an, "tl.add_track.%s", type_names[i]);
            ed_kui_anchor(an);
        }
        igEndCombo();
    }
    ed_kui_anchor("tl.add_track");
    igSameLine(0, 4);
    const KlyTimelineTrack *st = s->sel_track >= 0 && (uint32_t)s->sel_track < t->tracks.len ? &t->tracks.data[s->sel_track] : NULL;
    if (kui_button(KUI_ICON_PLUS " Clip") && st && (st->type == KLY_TRACK_ANIMATION || st->type == KLY_TRACK_ACTIVATION ||
                                                    st->type == KLY_TRACK_CAMERA)) {
        KlyTimelineClip c = { .name = "clip", .start = a->t.time, .duration = 1.0f, .speed = 1.0f };
        if (st->type == KLY_TRACK_ANIMATION) {
            const KlyClip *cur = ed_anim_current_clip(a);
            if (cur) c.asset = cur->guid, c.name = cur->name, c.duration = KLY_MAX(cur->end - cur->start, 0.1f);
        } else if (st->type == KLY_TRACK_CAMERA && ed->selected && kly_has(ed->ecs, ed->selected, KlyVirtualCamera)) {
            c.camera = kly_entity_guid(ed->ecs, ed->selected);
            c.name = kly_entity_name(ed->ecs, ed->selected) ? (char *)kly_entity_name(ed->ecs, ed->selected) : "camera";
        }
        tl_begin(a, "Add clip");
        uint32_t k = kly_timeline_add_clip(t, (uint32_t)s->sel_track, &c);
        tl_end(a);
        if (k != UINT32_MAX) s->sel_clip = (int32_t)k, s->sel_signal = -1;
    }
    ed_kui_anchor("tl.add_clip");
    igSameLine(0, 4);
    if (kui_button("Signal") && st && st->type == KLY_TRACK_SIGNAL) {
        tl_begin(a, "Add signal");
        uint32_t k = kly_timeline_add_signal(t, (uint32_t)s->sel_track, a->t.time, "signal", NULL, 0.0f, false);
        tl_end(a);
        if (k != UINT32_MAX) s->sel_signal = (int32_t)k, s->sel_clip = -1;
    }
    ed_kui_anchor("tl.add_signal");
    igSameLine(0, 4);
    if (kui_button(KUI_ICON_TRASH " Delete")) delete_selection(a);
    ed_kui_anchor("tl.delete");
    igSameLine(0, 8);
    if (kui_icon_button(KUI_ICON_MAGNET, "Snap to frames", s->snap)) s->snap = !s->snap;
    igSameLine(0, 8);
    igCheckbox("Preview cameras", &s->preview_cameras);
    ed_kui_anchor("tl.preview_cameras");
    igSameLine(0, 8);
    kui_text_dim("%.2f s  %d frames", (double)t->duration, (int)lroundf(t->duration * t->fps));
}

static bool snapf(EdAnim *a, float *t) {
    if (a->tl.snap) *t = ed_anim_snap_time(a, *t);
    return true;
}

/* Opens an animation clip of the timeline on its bound entity, with the
 * cursor at the clip time that matches the timeline cursor. */
static void open_clip(EdAnim *a, const KlyTimelineTrack *tr, const KlyTimelineClip *c) {
    KlyEntity e = track_entity(a, tr);
    if (!e || !c->asset) return;
    kly_editor_select(a->ed, e);
    ed_anim_open(a, c->asset);
    a->entity = e;
    float local = c->clip_in + (a->t.time - c->start) * (c->speed > 0 ? c->speed : 1.0f);
    ed_anim_set_time(a, local);
    kly_editor_show_panel(a->ed, "Dope Sheet", true);
}

void ed_anim_timeline_panel(KlyEditor *ed, void *user) {
    (void)user;
    EdAnim *a = ed_anim(ed);
    if (!a) return;
    EdTimelineState *s = &a->tl;
    toolbar(ed, a);
    KlyTimeline *t = open_tl(a);
    if (!t) {
        kui_text_dim("Select a director, or pick a timeline (assets/**/*.ktimeline).");
        return;
    }
    ImGuiIO *io = igGetIO_Nil();
    ImVec2 origin = igGetCursorScreenPos(), avail = igGetContentRegionAvail();
    float lx = origin.x + HEAD_W, lw = KLY_MAX(avail.x - HEAD_W, 40.0f);
    if (s->fit_pending) {
        s->tv.w = lw;
        ed_anim_time_view_fit(&s->tv, 0.0f, KLY_MAX(t->duration, 1.0f));
        s->fit_pending = false;
    }
    ed_anim_ruler(a, &s->tv, lx, origin.y, lw, RULER_H, "tl.ruler");
    ImDrawList *dl = igGetWindowDrawList();
    float y0 = origin.y + RULER_H, h = KLY_MAX(avail.y - RULER_H, (float)t->tracks.len * ROW_H);
    ImDrawList_PushClipRect(dl, ed_v2(lx, y0), ed_v2(lx + lw, y0 + h), true);
    ImDrawList_AddRectFilled(dl, ed_v2(lx, y0), ed_v2(lx + lw, y0 + h), tc(ed, ED_COL_PANEL), 0, 0);
    ed_anim_time_grid(a, &s->tv, dl, y0, h);
    float xe = ed_tv_x(&s->tv, t->duration);
    ImDrawList_AddLine(dl, ed_v2(xe, y0), ed_v2(xe, y0 + h), tc(ed, ED_COL_WARNING), 1.5f);
    ImDrawList_PopClipRect(dl);
    /* track headers and lanes */
    for (uint32_t i = 0; i < t->tracks.len; i++) {
        KlyTimelineTrack *tr = &t->tracks.data[i];
        float y = y0 + (float)i * ROW_H;
        bool tsel = s->sel_track == (int32_t)i;
        ImDrawList_AddRectFilled(dl, ed_v2(origin.x, y), ed_v2(origin.x + HEAD_W - 2, y + ROW_H - 1),
                                 tsel ? ed_alpha(tc(ed, ED_COL_ACCENT), 0.3f) : tc(ed, ED_COL_PANEL_ALT), 0, 0);
        ImDrawList_AddRectFilled(dl, ed_v2(origin.x, y), ed_v2(origin.x + 4, y + ROW_H - 1), ed_rgba(type_colors[tr->type % KLY_TRACK_TYPE_COUNT]), 0, 0);
        char bind[48];
        label_of(tr, bind, sizeof bind);
        char head[160];
        snprintf(head, sizeof head, "%s  (%s %s)", tr->name, type_names[tr->type % KLY_TRACK_TYPE_COUNT], bind);
        ImDrawList_AddText_Vec2(dl, ed_v2(origin.x + 26, y + 6), tc(ed, tr->muted ? ED_COL_TEXT_DIM : ED_COL_TEXT), head, NULL);
        igSetCursorScreenPos(ed_v2(origin.x + 6, y + 4));
        igPushID_Int((int)i);
        bool muted = tr->muted;
        if (igCheckbox("##mute", &muted)) {
            tl_begin(a, muted ? "Mute track" : "Unmute track");
            tr->muted = muted;
            tl_end(a);
            t = open_tl(a);
            tr = &t->tracks.data[i];
        }
        char an[64];
        snprintf(an, sizeof an, "tl.mute.%u", i);
        ed_kui_anchor(an);
        igPopID();
        snprintf(an, sizeof an, "tl.track.%u", i);
        ed_kui_anchor_rect(an, origin.x + 24, y, HEAD_W - 26, ROW_H);
        ImGuiIO *io2 = io;
        if (igIsMouseClicked_Bool(0, false) && io2->MousePos.x >= origin.x + 24 && io2->MousePos.x < origin.x + HEAD_W &&
            io2->MousePos.y >= y && io2->MousePos.y < y + ROW_H && igIsWindowHovered(0)) {
            s->sel_track = (int32_t)i;
            s->sel_clip = s->sel_signal = -1;
        }
        ImDrawList_PushClipRect(dl, ed_v2(lx, y0), ed_v2(lx + lw, y0 + h), true);
        ImU32 col = ed_rgba(type_colors[tr->type % KLY_TRACK_TYPE_COUNT]);
        for (uint32_t c = 0; c < tr->clips.len; c++) {
            const KlyTimelineClip *cl = &tr->clips.data[c];
            float x0 = ed_tv_x(&s->tv, cl->start), x1 = ed_tv_x(&s->tv, cl->start + cl->duration);
            bool csel = tsel && s->sel_clip == (int32_t)c;
            ImDrawList_AddRectFilled(dl, ed_v2(x0, y + 3), ed_v2(x1, y + ROW_H - 4), tr->muted ? ed_alpha(col, 0.4f) : ed_alpha(col, 0.85f), 4, 0);
            /* ease ramps */
            if (cl->ease_in > 0)
                ImDrawList_AddTriangleFilled(dl, ed_v2(x0, y + ROW_H - 4), ed_v2(ed_tv_x(&s->tv, cl->start + cl->ease_in), y + 3),
                                             ed_v2(x0, y + 3), ed_alpha(0xff000000u, 0.35f));
            if (cl->ease_out > 0)
                ImDrawList_AddTriangleFilled(dl, ed_v2(x1, y + ROW_H - 4), ed_v2(x1, y + 3),
                                             ed_v2(ed_tv_x(&s->tv, cl->start + cl->duration - cl->ease_out), y + 3), ed_alpha(0xff000000u, 0.35f));
            if (csel) ImDrawList_AddRect(dl, ed_v2(x0, y + 3), ed_v2(x1, y + ROW_H - 4), tc(ed, ED_COL_ACCENT_HOVER), 4, 2.0f, 0);
            ImDrawList_AddText_Vec2(dl, ed_v2(x0 + 6, y + 6), 0xffffffffu, cl->name ? cl->name : "", NULL);
            snprintf(an, sizeof an, "tl.clip.%u.%u", i, c);
            ed_kui_anchor_rect(an, x0 + EDGE_PX, y + 3, KLY_MAX(x1 - x0 - 2 * EDGE_PX, 1.0f), ROW_H - 7);
            snprintf(an, sizeof an, "tl.clip_start.%u.%u", i, c);
            ed_kui_anchor_rect(an, x0, y + 3, EDGE_PX * 0.66f, ROW_H - 7);
            snprintf(an, sizeof an, "tl.clip_end.%u.%u", i, c);
            ed_kui_anchor_rect(an, x1 - EDGE_PX * 0.66f, y + 3, EDGE_PX * 0.66f, ROW_H - 7);
        }
        for (uint32_t k = 0; k < tr->signals.len; k++) {
            float x = ed_tv_x(&s->tv, tr->signals.data[k].time);
            bool ssel = tsel && s->sel_signal == (int32_t)k;
            ImDrawList_AddLine(dl, ed_v2(x, y + 3), ed_v2(x, y + ROW_H - 3), col, 2.0f);
            ImDrawList_AddTriangleFilled(dl, ed_v2(x, y + 3), ed_v2(x + 12, y + 8), ed_v2(x, y + 13), ssel ? tc(ed, ED_COL_ACCENT_HOVER) : col);
            ImDrawList_AddText_Vec2(dl, ed_v2(x + 14, y + 6), tc(ed, ED_COL_TEXT), tr->signals.data[k].name, NULL);
            snprintf(an, sizeof an, "tl.signal.%u.%u", i, k);
            ed_kui_anchor_rect(an, x - 3, y + 3, 14, ROW_H - 6);
        }
        if (tr->type == KLY_TRACK_PROPERTY) {
            /* keys where they play: clip-local curves inside every clip (each loop pass) */
            uint32_t drawn = 0;
            kly_vec_foreach(KlyChannel, ch, &tr->curves.channels) for (uint32_t k = 0; k < ch->curve.key_count; k++) {
                float at[64];
                uint32_t nt = kly_timeline_key_times(tr, ch->curve.keys[k].time, at, 64);
                for (uint32_t j = 0; j < nt && j < 64; j++) {
                    float x = ed_tv_x(&s->tv, at[j]);
                    ed_anim_diamond(dl, x, y + ROW_H * 0.5f, 5.0f, col, 0xff000000u);
                    if (drawn < 64) {
                        snprintf(an, sizeof an, "tl.key.%u.%u", i, drawn);
                        ed_kui_anchor_rect(an, x - 5, y + ROW_H * 0.5f - 5, 10, 10);
                    }
                    drawn++;
                }
            }
        }
        ImDrawList_PopClipRect(dl);
    }
    ed_anim_cursor_line(a, &s->tv, dl, y0, h);
    /* lanes: one item for clicks and drags */
    igSetCursorScreenPos(ed_v2(lx, y0));
    igInvisibleButton("##tllanes", ed_v2(lw, KLY_MAX((float)t->tracks.len * ROW_H, 4.0f)), ImGuiButtonFlags_MouseButtonLeft);
    ed_kui_anchor("tl.lanes");
    bool hovered = igIsItemHovered(0);
    ImVec2 m = igGetMousePos();
    float rowf = (m.y - y0) / ROW_H; /* the mouse may be off screen (-FLT_MAX) */
    int32_t row = rowf > -1.0f && rowf < 4096.0f ? (int32_t)floorf(rowf) : -1;
    if (igIsItemActivated() && row >= 0 && (uint32_t)row < t->tracks.len) {
        const KlyTimelineTrack *tr = &t->tracks.data[row];
        s->sel_track = row;
        s->sel_clip = s->sel_signal = -1;
        s->drag = ED_TL_NONE;
        s->grab_t = ed_tv_t(&s->tv, m.x);
        for (uint32_t k = 0; k < tr->signals.len; k++)
            if (fabsf(ed_tv_x(&s->tv, tr->signals.data[k].time) - m.x) < 8.0f) {
                s->sel_signal = (int32_t)k;
                s->drag = ED_TL_SIGNAL;
                s->orig_start = tr->signals.data[k].time;
            }
        for (uint32_t c = 0; c < tr->clips.len && s->drag == ED_TL_NONE; c++) {
            const KlyTimelineClip *cl = &tr->clips.data[c];
            float x0 = ed_tv_x(&s->tv, cl->start), x1 = ed_tv_x(&s->tv, cl->start + cl->duration);
            if (m.x < x0 - 2 || m.x > x1 + 2) continue;
            s->sel_clip = (int32_t)c;
            s->drag = m.x < x0 + EDGE_PX ? ED_TL_TRIM_START : m.x > x1 - EDGE_PX ? ED_TL_TRIM_END : ED_TL_MOVE;
            s->orig_start = cl->start;
            s->orig_end = cl->start + cl->duration;
        }
        s->drag_track = row;
        s->drag_item = s->sel_clip >= 0 ? s->sel_clip : s->sel_signal;
        if (igIsMouseDoubleClicked_Nil(0) && s->sel_clip >= 0 && tr->type == KLY_TRACK_ANIMATION) {
            open_clip(a, tr, &tr->clips.data[s->sel_clip]);
            s->drag = ED_TL_NONE;
        }
    }
    if (igIsItemActive() && s->drag != ED_TL_NONE && fabsf(io->MouseDragMaxDistanceSqr[0]) > 9.0f) {
        static const char *labels[] = { "", "Move clip", "Trim clip", "Trim clip", "Move signal" };
        tl_begin(a, labels[s->drag]);
        tl_restore(a);
        t = open_tl(a);
        float dt = ed_tv_t(&s->tv, m.x) - s->grab_t;
        uint32_t tk = (uint32_t)s->drag_track, it = (uint32_t)s->drag_item;
        if (s->drag == ED_TL_MOVE) {
            float st = s->orig_start + dt;
            snapf(a, &st);
            uint32_t to = row >= 0 && (uint32_t)row < t->tracks.len && t->tracks.data[row].type == t->tracks.data[tk].type ? (uint32_t)row : tk;
            uint32_t k = kly_timeline_move_clip(t, tk, it, KLY_MAX(st, 0.0f), to);
            if (k != UINT32_MAX) s->sel_track = (int32_t)to, s->sel_clip = (int32_t)k;
        } else if (s->drag == ED_TL_TRIM_START || s->drag == ED_TL_TRIM_END) {
            float st = s->orig_start, en = s->orig_end;
            if (s->drag == ED_TL_TRIM_START) st = KLY_MIN(s->orig_start + dt, en - 1.0f / a->t.fps), snapf(a, &st);
            else en = KLY_MAX(s->orig_end + dt, st + 1.0f / a->t.fps), snapf(a, &en);
            uint32_t k = kly_timeline_trim_clip(t, tk, it, st, en);
            if (k != UINT32_MAX) s->sel_clip = (int32_t)k;
        } else if (s->drag == ED_TL_SIGNAL) {
            KlyTimelineSignal sg = t->tracks.data[tk].signals.data[it];
            float nt = s->orig_start + dt;
            snapf(a, &nt);
            char *name = kly_strdup(sg.name), *payload = sg.payload ? kly_strdup(sg.payload) : NULL;
            kly_timeline_remove_signal(t, tk, it);
            uint32_t k = kly_timeline_add_signal(t, tk, KLY_MAX(nt, 0.0f), name, payload, sg.value, sg.retroactive);
            kly_free(name);
            kly_free(payload);
            if (k != UINT32_MAX) s->sel_signal = (int32_t)k;
        }
    }
    if (igIsItemDeactivated()) {
        tl_end(a);
        s->drag = ED_TL_NONE;
    }
    ed_anim_time_view_input(&s->tv, hovered);
    if (igIsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !io->WantTextInput && igIsKeyPressed_Bool(ImGuiKey_X, false))
        delete_selection(a);
    /* the selected clip's properties */
    t = open_tl(a);
    igSetCursorScreenPos(ed_v2(origin.x, y0 + (float)t->tracks.len * ROW_H + 6));
    igDummy(ed_v2(1, 1)); /* an item after moving the cursor (ImGui requires it) */
    if (s->sel_track >= 0 && (uint32_t)s->sel_track < t->tracks.len && s->sel_clip >= 0 &&
        (uint32_t)s->sel_clip < t->tracks.data[s->sel_track].clips.len) {
        const KlyTimelineClip *cl = &t->tracks.data[s->sel_track].clips.data[s->sel_clip];
        kui_text_dim("%s: start %.2f s, duration %.2f s, clip-in %.2f s, ease %.2f / %.2f s%s", cl->name ? cl->name : "clip",
                     (double)cl->start, (double)cl->duration, (double)cl->clip_in, (double)cl->ease_in, (double)cl->ease_out,
                     t->tracks.data[s->sel_track].type == KLY_TRACK_ANIMATION ? "  (double-click: edit the clip)" : "");
    }
}

/* ---- public API ---- */

bool kly_editor_timeline_open(KlyEditor *ed, uint64_t guid) {
    EdAnim *a = ed_anim(ed);
    if (!a || !ed_anim_timeline_doc(a, guid)) return false;
    a->tl.open = guid;
    a->tl.fit_pending = true;
    return true;
}

const KlyTimeline *kly_editor_timeline(const KlyEditor *ed) {
    EdAnim *a = ed_anim(ed);
    return a ? open_tl(a) : NULL;
}

bool kly_editor_timeline_edit(KlyEditor *ed, const char *label, bool (*fn)(KlyTimeline *t, void *user), void *user) {
    EdAnim *a = ed_anim(ed);
    KlyTimeline *t = a ? open_tl(a) : NULL;
    if (!t) return false;
    tl_begin(a, label);
    bool ok = fn(open_tl(a), user);
    tl_end(a);
    return ok;
}
