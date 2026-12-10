/* Klytotech editor — the Timeline editor (.ktimeline, kly/timeline.h).
 *
 * The timeline of the selected director (or any picked from the project)
 * is drawn on the shared time cursor: one row per track (type, binding,
 * mute), clips as bars with their ease-in / ease-out ramps, signals as
 * flags, property tracks' keys as diamonds. Drag a clip to move it (onto
 * another track of the same type too), drag its ends to trim it (the
 * content stays put), drag a signal to retime it; Delete, X or Del (with
 * the panel focused) removes the selection. Add track / Add signal (at the
 * cursor) / Add clip (at the cursor, on every track type but signal: an
 * animation track gets the bound entity's current clip, a camera track the
 * selected virtual camera, an audio or nested track the sound or timeline
 * selected in Assets) are in the toolbar. Double-clicking an animation clip opens that clip on the
 * bound entity in the Dope Sheet / Graph Editor with the cursor at the
 * matching clip time. With "Preview cameras" the viewport looks through the
 * camera track's camera at the cursor (ed_anim_camera.c).
 *
 * New (toolbar) writes assets/cutscenes/<name>.ktimeline with its .kmeta
 * (the file's guid is the asset GUID) and opens it, optionally with a
 * director entity playing it.
 *
 * The inspector column on the right edits what is selected: the timeline
 * (name, duration, fps), a track (name, role or fixed GUID binding, weight,
 * additive, post, clip-local curves; a property track's channels and keys:
 * add a channel from the bound entity's fields, key it at the cursor, edit
 * key times and values), a clip (name, start, duration, clip-in, speed,
 * loop, ease in / out and their curves, the source asset, a camera clip's
 * camera or role, volume) or a signal (name, time, payload, value,
 * retroactive); below, the director's bindings of the timeline's roles,
 * each an entity picker.
 *
 * Every edit is one undo step (whole-timeline snapshots before / after; a
 * drag re-applies its total delta to the snapshot each frame; an inspector
 * edit ends when its widget is released). Edited timelines are written by
 * kly_editor_save.
 *
 * UI anchors: tl.track.<i>, tl.clip.<track>.<clip>, tl.clip_start.<t>.<c>,
 * tl.clip_end.<t>.<c>, tl.signal.<track>.<i>, tl.lanes, tl.ruler,
 * tl.timeline (picker), tl.add_track, tl.add_track.<type>, tl.add_clip,
 * tl.add_signal, tl.delete, tl.preview_cameras, tl.mute.<i>, tl.new,
 * tl.new.name, tl.new.director, tl.new.create; inspector: tl.insp.<field>,
 * tl.chan.<i>, tl.chan.add, tl.chan.add.<path>[<index>], tl.key.add,
 * tl.key.<i>, tl.key.del.<i>, and the pickers inspector.field.tl.<what>.<field>
 * (tl.track.guid, tl.clip.camera, tl.clip.asset, tl.bind.<role>). */
#include "ed_anim.h"
#include "ed_imgui.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/save.h"
#include "kly/world.h"

#include <float.h>
#include <math.h>
#include <stdio.h>

#define HEAD_W 200.0f
#define ROW_H 28.0f
#define RULER_H 22.0f
#define EDGE_PX 6.0f
#define INSP_W 340.0f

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
    a->tl.sel_track = a->tl.sel_clip = a->tl.sel_signal = a->tl.sel_channel = -1;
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

static void inspector(KlyEditor *ed, EdAnim *a);

/* A track's binding: the bound entity's name (#GUID when it has none or
 * isn't loaded), @role, or the director. */
static void label_of(EdAnim *a, const KlyTimelineTrack *tr, char *out, size_t cap) {
    if (tr->guid) {
        KlyEntity e = kly_entity_by_guid(a->ed->ecs, tr->guid);
        const char *name = e ? kly_entity_name(a->ed->ecs, e) : NULL;
        if (name && name[0]) snprintf(out, cap, "%s", name);
        else snprintf(out, cap, "#%llu", (unsigned long long)tr->guid);
    } else if (tr->role) {
        snprintf(out, cap, "@%s", tr->role);
    } else {
        snprintf(out, cap, "director");
    }
}

bool kly_editor_timeline_track_label(KlyEditor *ed, uint32_t track, char *out, size_t cap) {
    EdAnim *a = ed_anim(ed);
    KlyTimeline *t = a ? open_tl(a) : NULL;
    if (!t || track >= t->tracks.len || !cap) return false;
    label_of(a, &t->tracks.data[track], out, cap);
    return true;
}

static void pick_timeline(EdAnim *a) {
    /* the selected director's timeline opens by itself, once per selection
     * (a timeline opened since, from the list or New Timeline, stays open) */
    KlyEcs *ecs = a->ed->ecs;
    KlyEntity e = a->ed->selected;
    const KlyDirector *d = e && kly_entity_alive(ecs, e) ? kly_get(ecs, e, KlyDirector) : NULL;
    uint64_t want = d ? d->timeline : 0;
    bool fresh = e != a->tl.followed || want != a->tl.followed_tl;
    if (fresh && want && want != a->tl.open && ed_anim_timeline_doc(a, want)) {
        a->tl.open = want;
        a->tl.fit_pending = true;
        a->tl.sel_track = a->tl.sel_clip = a->tl.sel_signal = a->tl.sel_channel = -1;
    }
    if (fresh && (!want || a->tl.open == want)) {
        a->tl.followed = e;
        a->tl.followed_tl = want;
    }
    KlyTimeline *t = open_tl(a);
    igSetNextItemWidth(180);
    if (igBeginCombo("##timeline", t ? t->name : "No timeline", 0)) {
        kly_vec_foreach(EdTimelineDoc, doc, &a->tl.docs) {
            if (igSelectable_Bool(doc->tl.name, doc->guid == a->tl.open, 0, ed_v2(0, 0))) {
                a->tl.open = doc->guid;
                a->tl.fit_pending = true;
                a->tl.sel_track = a->tl.sel_clip = a->tl.sel_signal = a->tl.sel_channel = -1;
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

/* Edit > Delete (Del) while the Timeline has focus: its selection, never
 * the selected entity (often the director that opened the timeline).
 * True whenever the Timeline has focus, so Del there never falls through. */
bool ed_anim_timeline_delete_focused(KlyEditor *ed) {
    EdAnim *a = ed_anim(ed);
    if (!a || strcmp(ed->focused_panel, "Timeline") != 0 || !kly_editor_panel_open(ed, "Timeline")) return false;
    delete_selection(a);
    return true;
}

static void new_popup(KlyEditor *ed, EdAnim *a) {
    EdTimelineState *s = &a->tl;
    if (kui_button(KUI_ICON_PLUS " New")) igOpenPopup_Str("##tlnew", 0);
    ed_kui_anchor("tl.new");
    if (!igBeginPopup("##tlnew", 0)) return;
    kui_text("New timeline (assets/cutscenes/<name>.ktimeline)");
    igSetNextItemWidth(220);
    igInputText("##tlnewname", s->new_name, sizeof s->new_name, 0, NULL, NULL);
    ed_kui_anchor("tl.new.name");
    kui_checkbox("With a director entity playing it", &s->new_director);
    ed_kui_anchor("tl.new.director");
    if (!s->new_director) igBeginDisabled(true);
    bool autoplay = !s->new_no_autoplay;
    if (kui_checkbox("Play on start (else a script starts it with kly_play)", &autoplay)) s->new_no_autoplay = !autoplay;
    ed_kui_anchor("tl.new.autoplay");
    if (!s->new_director) igEndDisabled();
    if (kui_button_primary("Create")) {
        kly_editor_timeline_create(ed, s->new_name, s->new_director, !s->new_no_autoplay);
        igCloseCurrentPopup();
    }
    ed_kui_anchor("tl.new.create");
    igEndPopup();
}

uint64_t ed_assets_selected(const KlyEditor *ed);

/* + Clip: a clip at the cursor on track `ti`, filled from what the editor
 * has at hand for its type. */
static void add_clip(KlyEditor *ed, EdAnim *a, KlyTimeline *t, uint32_t ti) {
    EdTimelineState *s = &a->tl;
    const KlyTimelineTrack *st = &t->tracks.data[ti];
    KlyTimelineClip c = { .name = "clip", .start = a->t.time, .duration = 1.0f, .speed = 1.0f, .volume = 1.0f };
    char name[96] = "";
    if (st->type == KLY_TRACK_ANIMATION) {
        const KlyClip *cur = ed_anim_current_clip(a);
        if (cur) c.asset = cur->guid, snprintf(name, sizeof name, "%s", cur->name), c.duration = KLY_MAX(cur->end - cur->start, 0.1f);
    } else if (st->type == KLY_TRACK_CAMERA && ed->selected && kly_has(ed->ecs, ed->selected, KlyVirtualCamera)) {
        c.camera = kly_entity_guid(ed->ecs, ed->selected);
        const char *en = kly_entity_name(ed->ecs, ed->selected);
        snprintf(name, sizeof name, "%s", en && en[0] ? en : "camera");
    } else if (st->type == KLY_TRACK_AUDIO || st->type == KLY_TRACK_NESTED) {
        /* the asset selected in the Assets panel, when it is of the kind */
        uint64_t sel = ed_assets_selected(ed);
        KlyAssetDb *db = kly_editor_assets(ed);
        KlyAssetInfo info;
        if (sel && db && kly_assets_info(db, sel, &info)) {
            KlyStr ext = kly_path_extension(kly_str(info.path));
            KlyStr stem = kly_path_stem(kly_str(info.path));
            if (st->type == KLY_TRACK_AUDIO && info.type == KLY_ASSET_AUDIO) {
                c.asset = sel;
                snprintf(name, sizeof name, "%.*s", (int)stem.len, stem.ptr);
            } else if (st->type == KLY_TRACK_NESTED && kly_str_eq_c(ext, "ktimeline") && sel != s->open) {
                c.asset = sel;
                snprintf(name, sizeof name, "%.*s", (int)stem.len, stem.ptr);
                kly_vec_foreach(EdTimelineDoc, d, &s->docs) if (d->guid == sel && d->tl.duration > 0) c.duration = d->tl.duration;
            }
        }
        if (!c.asset) snprintf(name, sizeof name, "%s", st->type == KLY_TRACK_AUDIO ? "sound" : "nested");
    }
    c.name = name[0] ? name : "clip";
    tl_begin(a, "Add clip");
    uint32_t k = kly_timeline_add_clip(t, ti, &c);
    tl_end(a);
    if (k != UINT32_MAX) s->sel_clip = (int32_t)k, s->sel_signal = -1;
}

static void toolbar(KlyEditor *ed, EdAnim *a) {
    EdTimelineState *s = &a->tl;
    new_popup(ed, a);
    igSameLine(0, 6);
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
    bool clip_ok = st && st->type != KLY_TRACK_SIGNAL;
    if (!clip_ok) igBeginDisabled(true);
    if (kui_button(KUI_ICON_PLUS " Clip") && clip_ok) add_clip(ed, a, t, (uint32_t)s->sel_track);
    if (!clip_ok) igEndDisabled();
    ed_kui_anchor("tl.add_clip");
    kui_tooltip(!st ? "Select a track first"
                : st->type == KLY_TRACK_SIGNAL ? "A signal track holds signals: use Signal"
                                               : "A clip at the cursor on the selected track: the clip open in the Animation "
                                                 "panel, the selected virtual camera, or the audio clip or timeline selected "
                                                 "in Assets (else set its Asset in the inspector)");
    igSameLine(0, 4);
    bool sig_ok = st && st->type == KLY_TRACK_SIGNAL;
    if (!sig_ok) igBeginDisabled(true);
    bool sig = kui_button("Signal");
    if (!sig_ok) igEndDisabled();
    if (sig && sig_ok) {
        tl_begin(a, "Add signal");
        uint32_t k = kly_timeline_add_signal(t, (uint32_t)s->sel_track, a->t.time, "signal", NULL, 0.0f, false);
        tl_end(a);
        if (k != UINT32_MAX) s->sel_signal = (int32_t)k, s->sel_clip = -1;
    }
    ed_kui_anchor("tl.add_signal");
    kui_tooltip(sig_ok ? "A signal at the cursor" : "Select a signal track first");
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

static void ed_anim_timeline_panel_body(KlyEditor *ed, void *user) {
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
    float full_w = avail.x;
    bool side = full_w >= HEAD_W + 300.0f + INSP_W; /* the inspector beside the lanes, else below */
    if (side) avail.x -= INSP_W;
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
        label_of(a, tr, bind, sizeof bind);
        char head[160];
        snprintf(head, sizeof head, "%s  (%s %s)", tr->name, type_names[tr->type % KLY_TRACK_TYPE_COUNT], bind);
        ImDrawList_AddText_Vec2(dl, ed_v2(origin.x + 26, y + 6), tc(ed, tr->muted ? ED_COL_TEXT_DIM : ED_COL_TEXT), head, NULL);
        if (tr->guid && igIsMouseHoveringRect(ed_v2(origin.x + 26, y), ed_v2(origin.x + HEAD_W - 2, y + ROW_H - 1), true) &&
            igIsWindowHovered(0))
            igSetTooltip("Bound to entity GUID %llu", (unsigned long long)tr->guid); /* the name stands in the row */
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
    /* the inspector */
    if (side) {
        igSetCursorScreenPos(ed_v2(origin.x + avail.x + 6, origin.y));
        igBeginChild_Str("##tlinsp", ed_v2(INSP_W - 6, KLY_MAX(avail.y, 120.0f)), ImGuiChildFlags_Borders, 0);
    } else {
        kui_separator();
    }
    inspector(ed, a);
    if (side) igEndChild();
    /* an inspector edit ends when its widget is let go */
    if (s->has_before && s->drag == ED_TL_NONE && !igIsAnyItemActive()) tl_end(a);
}

/* ---- inspector ---- */

static const char *const ease_labels[KLY_TL_EASE_COUNT] = { "Linear", "Smooth", "Ease in", "Ease out" };
static const int64_t ease_values[KLY_TL_EASE_COUNT] = { 0, 1, 2, 3 };
static const char *const post_labels[3] = { "Keep", "Inactive", "Active" };
static const int64_t post_values[3] = { 0, 1, 2 };

static void set_str(char **dst, const char *v) {
    kly_free(*dst);
    *dst = v && v[0] ? kly_strdup(v) : NULL;
}

/* One inspector edit of the open timeline: snapshots first (the gesture
 * ends when the widget is released), returns the live timeline. */
static KlyTimeline *edit(EdAnim *a, const char *label) {
    tl_begin(a, label);
    return open_tl(a);
}

static void anchor(const char *field) {
    char an[96];
    snprintf(an, sizeof an, "tl.insp.%s", field);
    ed_kui_anchor(an);
}

static bool text_row(const char *label, const char *value, char *buf, size_t cap) {
    snprintf(buf, cap, "%s", value ? value : "");
    bool ch = kui_prop_text(label, buf, cap);
    anchor(label);
    return ch;
}

static bool float_row(const char *label, float *v, double speed, double lo, double hi, const char *units) {
    double d = *v;
    bool ch = kui_prop_float(label, &d, speed, lo, hi, units);
    anchor(label);
    if (ch) *v = (float)d;
    return ch;
}

/* Roles the timeline's tracks and camera clips bind. */
static uint32_t roles_of(const KlyTimeline *t, const char **out, uint32_t cap) {
    uint32_t n = 0;
    kly_vec_foreach(const KlyTimelineTrack, tr, &t->tracks) {
        const char *cand[64];
        uint32_t nc = 0;
        if (tr->role) cand[nc++] = tr->role;
        kly_vec_foreach(const KlyTimelineClip, c, &tr->clips) if (c->role && nc < 64) cand[nc++] = c->role;
        for (uint32_t i = 0; i < nc; i++) {
            bool dup = false;
            for (uint32_t k = 0; k < n; k++) dup |= strcmp(out[k], cand[i]) == 0;
            if (!dup && n < cap) out[n++] = cand[i];
        }
    }
    return n;
}

static void timeline_props(EdAnim *a, KlyTimeline *t) {
    kui_heading("Timeline");
    if (!kui_props_begin("tlprops")) return;
    char buf[128];
    if (text_row("name", t->name, buf, sizeof buf)) set_str(&edit(a, "Rename timeline")->name, buf[0] ? buf : "timeline");
    float d = t->duration, fps = t->fps;
    if (float_row("duration", &d, 0.05, 0.0, 36000.0, "s")) edit(a, "Timeline duration")->duration = KLY_MAX(d, 0.0f);
    if (float_row("fps", &fps, 0.5, 1.0, 1000.0, NULL)) edit(a, "Timeline fps")->fps = KLY_CLAMP(fps, 1.0f, 1000.0f);
    kui_prop_id("guid", t->guid);
    kui_props_end();
}

/* The bound entity's keyable fields (property track channels). */
typedef struct FieldList {
    KlyEditor *ed;
    KlyEntity e;
    char paths[64][96];
    uint32_t index[64];
    uint32_t n;
} FieldList;

static void field_visit(KlyId id, void *user) {
    FieldList *l = user;
    KlyEcs *ecs = l->ed->ecs;
    if (kly_id_is_pair(id)) return;
    const KlyTypeDesc *t = kly_component_type(ecs, id);
    if (!t || t->kind != KLY_KIND_STRUCT) return;
    for (uint32_t i = 0; i < t->field_count && l->n < 64; i++) {
        const KlyFieldDesc *f = &t->fields[i];
        if (f->hidden || f->read_only || f->asset_ref || f->entity_ref || f->count > 1) continue;
        uint32_t comps = f->type == KLY_TYPE_F32 || f->type == KLY_TYPE_BOOL ? 1 : f->type == KLY_TYPE_VEC3 ? 3 : 0;
        for (uint32_t k = 0; k < comps && l->n < 64; k++) {
            snprintf(l->paths[l->n], sizeof l->paths[l->n], "%s.%s", t->name, f->name);
            l->index[l->n++] = k;
        }
    }
}

static void property_channels(KlyEditor *ed, EdAnim *a, uint32_t ti) {
    EdTimelineState *s = &a->tl;
    KlyTimeline *t = open_tl(a);
    KlyTimelineTrack *tr = &t->tracks.data[ti];
    kui_heading("Channels");
    KlyEntity bound = track_entity(a, tr);
    char an[200];
    for (uint32_t i = 0; i < tr->curves.channels.len; i++) {
        const KlyChannel *ch = &tr->curves.channels.data[i];
        char lbl[160];
        snprintf(lbl, sizeof lbl, "%s [%u]  (%u keys)", ch->path, ch->index, ch->curve.key_count);
        if (kui_selectable(lbl, s->sel_channel == (int32_t)i)) s->sel_channel = (int32_t)i;
        snprintf(an, sizeof an, "tl.chan.%u", i);
        ed_kui_anchor(an);
    }
    /* add: the bound entity's fields, or a path typed by hand */
    igSetNextItemWidth(-FLT_MIN);
    if (igBeginCombo("##addchan", KUI_ICON_PLUS " Channel from the bound entity", 0)) {
        FieldList *l = kly_alloc(sizeof *l);
        memset(l, 0, sizeof *l);
        l->ed = ed;
        if (bound && kly_entity_alive(ed->ecs, bound)) kly_entity_each_id(ed->ecs, bound, field_visit, l);
        if (!l->n) kui_text_dim(bound ? "No keyable fields" : "Bind the track first (role or GUID)");
        for (uint32_t i = 0; i < l->n; i++) {
            char lbl[128];
            snprintf(lbl, sizeof lbl, "%s [%u]", l->paths[i], l->index[i]);
            if (igSelectable_Bool(lbl, false, 0, ed_v2(0, 0))) {
                t = edit(a, "Add channel");
                tr = &t->tracks.data[ti];
                kly_clip_channel(&tr->curves, l->paths[i], l->index[i]);
                s->sel_channel = kly_clip_find_channel(&tr->curves, l->paths[i], l->index[i]);
            }
            snprintf(an, sizeof an, "tl.chan.add.%s[%u]", l->paths[i], l->index[i]);
            ed_kui_anchor(an);
        }
        kly_free(l);
        igEndCombo();
    }
    ed_kui_anchor("tl.chan.add");
    igSetNextItemWidth(170);
    igInputText("##chanpath", s->chan_path, sizeof s->chan_path, 0, NULL, NULL);
    ed_kui_anchor("tl.chan.path");
    igSameLine(0, 4);
    igSetNextItemWidth(60);
    igInputInt("##chanidx", &s->chan_index, 0, 0, 0);
    igSameLine(0, 4);
    if (kui_button("Add") && s->chan_path[0]) {
        t = edit(a, "Add channel");
        tr = &t->tracks.data[ti];
        uint32_t idx = (uint32_t)KLY_MAX(s->chan_index, 0);
        kly_clip_channel(&tr->curves, s->chan_path, idx);
        s->sel_channel = kly_clip_find_channel(&tr->curves, s->chan_path, idx);
    }
    ed_kui_anchor("tl.chan.add_path");
    t = open_tl(a);
    tr = &t->tracks.data[ti];
    if (s->sel_channel < 0 || (uint32_t)s->sel_channel >= tr->curves.channels.len) return;
    uint32_t ci = (uint32_t)s->sel_channel;
    const KlyChannel *ch = &tr->curves.channels.data[ci];
    char path[128];
    snprintf(path, sizeof path, "%s", ch->path);
    uint32_t index = ch->index;
    /* key at the cursor: the bound entity's current value, else the curve's */
    if (kui_button(KUI_ICON_PLUS " Key at cursor")) {
        float v = ch->curve.key_count ? kly_fcurve_eval(&ch->curve, a->t.time) : 0.0f;
        const char *dot = strchr(path, '.');
        if (bound && dot) {
            char comp[64];
            snprintf(comp, sizeof comp, "%.*s", (int)(dot - path), path);
            float vals[4];
            uint32_t n = ed_anim_read_field(ed, bound, comp, dot + 1, vals, 4, NULL);
            if (index < n && !ch->curve.key_count) v = vals[index];
        }
        t = edit(a, "Insert key");
        tr = &t->tracks.data[ti];
        kly_fcurve_insert(&tr->curves.channels.data[ci].curve, kly_keyframe(a->t.time, v));
    }
    ed_kui_anchor("tl.key.add");
    kui_same_line();
    if (kui_button(KUI_ICON_TRASH " Channel")) {
        t = edit(a, "Remove channel");
        kly_clip_remove_channel(&t->tracks.data[ti].curves, ci);
        s->sel_channel = -1;
        return;
    }
    ed_kui_anchor("tl.chan.remove");
    if (!kui_props_begin("tlkeys")) return;
    t = open_tl(a);
    ch = &t->tracks.data[ti].curves.channels.data[ci];
    for (uint32_t k = 0; k < ch->curve.key_count; k++) {
        char lbl[32];
        snprintf(lbl, sizeof lbl, "key %u", k);
        float tv[2] = { ch->curve.keys[k].time, ch->curve.keys[k].value };
        igPushID_Int((int)k);
        bool changed = kui_prop_vec(lbl, tv, 2, 0.01f, 0, 0, "s, value");
        snprintf(an, sizeof an, "tl.key.%u", k);
        ed_kui_anchor(an);
        igSameLine(0, 4);
        bool del = igSmallButton("x");
        snprintf(an, sizeof an, "tl.key.del.%u", k);
        ed_kui_anchor(an);
        igPopID();
        if (changed) {
            t = edit(a, "Edit key");
            KlyFCurve *c = &t->tracks.data[ti].curves.channels.data[ci].curve;
            kly_fcurve_move(c, k, KLY_MAX(tv[0], 0.0f), tv[1]);
        } else if (del) {
            t = edit(a, "Delete key");
            kly_fcurve_remove(&t->tracks.data[ti].curves.channels.data[ci].curve, k);
            break;
        }
        t = open_tl(a);
        ch = &t->tracks.data[ti].curves.channels.data[ci];
    }
    kui_props_end();
}

static void track_props(KlyEditor *ed, EdAnim *a, uint32_t ti) {
    KlyTimeline *t = open_tl(a);
    KlyTimelineTrack *tr = &t->tracks.data[ti];
    char head[160];
    snprintf(head, sizeof head, "Track: %s (%s)", tr->name ? tr->name : "", type_names[tr->type % KLY_TRACK_TYPE_COUNT]);
    kui_heading(head);
    if (!kui_props_begin("tltrack")) return;
    char buf[128];
    if (text_row("name", tr->name, buf, sizeof buf)) set_str(&edit(a, "Rename track")->tracks.data[ti].name, buf[0] ? buf : "track");
    t = open_tl(a);
    tr = &t->tracks.data[ti];
    if (text_row("role", tr->role, buf, sizeof buf)) {
        t = edit(a, "Track role");
        set_str(&t->tracks.data[ti].role, buf);
        if (buf[0]) t->tracks.data[ti].guid = 0; /* a role replaces a fixed binding */
    }
    t = open_tl(a);
    tr = &t->tracks.data[ti];
    uint64_t g = tr->guid;
    if (ed_ref_guid_field(ed, "tl.track", "guid", &g)) {
        t = edit(a, "Track binding");
        t->tracks.data[ti].guid = g;
        if (g) set_str(&t->tracks.data[ti].role, NULL); /* a fixed binding replaces the role */
    }
    t = open_tl(a);
    tr = &t->tracks.data[ti];
    if (!tr->role && !tr->guid) kui_prop_readonly("binds", "the director's own entity");
    if (tr->type == KLY_TRACK_ANIMATION || tr->type == KLY_TRACK_PROPERTY) {
        float w = tr->weight;
        if (float_row("weight", &w, 0.01, 0.0, 1.0, NULL)) edit(a, "Track weight")->tracks.data[ti].weight = KLY_CLAMP(w, 0.0f, 1.0f);
    }
    t = open_tl(a);
    tr = &t->tracks.data[ti];
    if (tr->type == KLY_TRACK_ANIMATION) {
        bool add = tr->additive;
        if (kui_prop_bool("additive", &add)) edit(a, "Track additive")->tracks.data[ti].additive = add;
        anchor("additive");
    }
    if (tr->type == KLY_TRACK_ACTIVATION) {
        int64_t post = tr->post;
        if (kui_prop_enum("post", &post, post_labels, post_values, 3)) edit(a, "Track post")->tracks.data[ti].post = (uint32_t)post;
        anchor("post");
    }
    if (tr->type == KLY_TRACK_PROPERTY) {
        bool local = tr->curves_local;
        if (kui_prop_bool("clip-local curves", &local)) edit(a, "Clip-local curves")->tracks.data[ti].curves_local = local;
        anchor("local");
    }
    kui_props_end();
    t = open_tl(a);
    if (t->tracks.data[ti].type == KLY_TRACK_PROPERTY) property_channels(ed, a, ti);
}

static void clip_props(KlyEditor *ed, EdAnim *a, uint32_t ti, uint32_t ci) {
    EdTimelineState *s = &a->tl;
    KlyTimeline *t = open_tl(a);
    const KlyTimelineTrack *tr = &t->tracks.data[ti];
    KlyTimelineClip c = tr->clips.data[ci];
    uint32_t type = tr->type;
    kui_heading("Clip");
    if (!kui_props_begin("tlclip")) return;
    char buf[128];
#define CLIP(t_) (&(t_)->tracks.data[ti].clips.data[s->sel_clip])
    if (text_row("name", c.name, buf, sizeof buf)) set_str(&CLIP(edit(a, "Rename clip"))->name, buf[0] ? buf : "clip");
    float v = c.start;
    if (float_row("start", &v, 0.01, 0.0, 36000.0, "s")) {
        t = edit(a, "Move clip");
        uint32_t k = kly_timeline_move_clip(t, ti, (uint32_t)s->sel_clip, KLY_MAX(v, 0.0f), ti);
        if (k != UINT32_MAX) s->sel_clip = (int32_t)k;
    }
    v = c.duration;
    if (float_row("duration", &v, 0.01, 0.0, 36000.0, "s")) {
        t = edit(a, "Trim clip");
        const KlyTimelineClip *cl = CLIP(t);
        uint32_t k = kly_timeline_trim_clip(t, ti, (uint32_t)s->sel_clip, cl->start, cl->start + KLY_MAX(v, 1.0f / a->t.fps));
        if (k != UINT32_MAX) s->sel_clip = (int32_t)k;
    }
    v = c.clip_in;
    if (type != KLY_TRACK_CAMERA && type != KLY_TRACK_ACTIVATION && float_row("clip-in", &v, 0.01, 0.0, 36000.0, "s"))
        CLIP(edit(a, "Clip-in"))->clip_in = KLY_MAX(v, 0.0f);
    v = c.speed != 0 ? c.speed : 1.0f;
    if ((type == KLY_TRACK_ANIMATION || type == KLY_TRACK_AUDIO || type == KLY_TRACK_NESTED || type == KLY_TRACK_PROPERTY) &&
        float_row("speed", &v, 0.01, 0.01, 100.0, "x"))
        CLIP(edit(a, "Clip speed"))->speed = KLY_MAX(v, 0.01f);
    if (type == KLY_TRACK_ANIMATION || type == KLY_TRACK_AUDIO || type == KLY_TRACK_NESTED || type == KLY_TRACK_PROPERTY) {
        bool loop = c.loop;
        if (kui_prop_bool("loop", &loop)) CLIP(edit(a, "Clip loop"))->loop = loop;
        anchor("loop");
    }
    v = c.ease_in;
    if (float_row("ease in", &v, 0.01, 0.0, 36000.0, "s")) CLIP(edit(a, "Clip ease in"))->ease_in = KLY_CLAMP(v, 0.0f, c.duration);
    int64_t e = c.ease_in_curve;
    if (kui_prop_enum("ease in curve", &e, ease_labels, ease_values, KLY_TL_EASE_COUNT))
        CLIP(edit(a, "Clip ease in curve"))->ease_in_curve = (uint32_t)e;
    anchor("ease in curve");
    v = c.ease_out;
    if (float_row("ease out", &v, 0.01, 0.0, 36000.0, "s")) CLIP(edit(a, "Clip ease out"))->ease_out = KLY_CLAMP(v, 0.0f, c.duration);
    e = c.ease_out_curve;
    if (kui_prop_enum("ease out curve", &e, ease_labels, ease_values, KLY_TL_EASE_COUNT))
        CLIP(edit(a, "Clip ease out curve"))->ease_out_curve = (uint32_t)e;
    anchor("ease out curve");
    uint64_t g = c.asset;
    if (type == KLY_TRACK_ANIMATION && ed_ref_asset_field(ed, "tl.clip", "asset", "@clip", &g)) CLIP(edit(a, "Clip asset"))->asset = g;
    if (type == KLY_TRACK_AUDIO && ed_ref_asset_field(ed, "tl.clip", "asset", "audio", &g)) CLIP(edit(a, "Clip asset"))->asset = g;
    if (type == KLY_TRACK_NESTED && ed_ref_asset_field(ed, "tl.clip", "asset", "ktimeline", &g)) CLIP(edit(a, "Clip asset"))->asset = g;
    if (type == KLY_TRACK_CAMERA) {
        g = c.camera;
        if (ed_ref_guid_field(ed, "tl.clip", "camera", &g)) {
            t = edit(a, "Clip camera");
            CLIP(t)->camera = g;
            if (g) set_str(&CLIP(t)->role, NULL);
        }
        t = open_tl(a);
        if (text_row("camera role", CLIP(t)->role, buf, sizeof buf)) {
            t = edit(a, "Clip camera role");
            set_str(&CLIP(t)->role, buf);
            if (buf[0]) CLIP(t)->camera = 0;
        }
    }
    if (type == KLY_TRACK_AUDIO) {
        v = c.volume != 0 ? c.volume : 1.0f;
        if (float_row("volume", &v, 0.01, 0.0, 4.0, NULL)) CLIP(edit(a, "Clip volume"))->volume = KLY_MAX(v, 0.0f);
    }
#undef CLIP
    kui_props_end();
}

static void signal_props(EdAnim *a, uint32_t ti, uint32_t si) {
    EdTimelineState *s = &a->tl;
    KlyTimeline *t = open_tl(a);
    KlyTimelineSignal sg = t->tracks.data[ti].signals.data[si];
    kui_heading("Signal");
    if (!kui_props_begin("tlsignal")) return;
    char buf[160];
#define SIG(t_) (&(t_)->tracks.data[ti].signals.data[s->sel_signal])
    if (text_row("name", sg.name, buf, sizeof buf)) set_str(&SIG(edit(a, "Rename signal"))->name, buf[0] ? buf : "signal");
    float v = sg.time;
    if (float_row("time", &v, 0.01, 0.0, 36000.0, "s")) {
        t = edit(a, "Move signal");
        KlyTimelineSignal cur = *SIG(t);
        char *name = kly_strdup(cur.name), *payload = cur.payload ? kly_strdup(cur.payload) : NULL;
        kly_timeline_remove_signal(t, ti, (uint32_t)s->sel_signal);
        uint32_t k = kly_timeline_add_signal(t, ti, KLY_MAX(v, 0.0f), name, payload, cur.value, cur.retroactive);
        kly_free(name);
        kly_free(payload);
        if (k != UINT32_MAX) s->sel_signal = (int32_t)k;
    }
    t = open_tl(a);
    if (text_row("payload", SIG(t)->payload, buf, sizeof buf)) set_str(&SIG(edit(a, "Signal payload"))->payload, buf);
    t = open_tl(a);
    v = SIG(t)->value;
    if (float_row("value", &v, 0.01, 0, 0, NULL)) SIG(edit(a, "Signal value"))->value = v;
    t = open_tl(a);
    bool r = SIG(t)->retroactive;
    if (kui_prop_bool("retroactive", &r)) SIG(edit(a, "Signal retroactive"))->retroactive = r;
    anchor("retroactive");
#undef SIG
    kui_props_end();
}

static void bindings(KlyEditor *ed, EdAnim *a) {
    KlyTimeline *t = open_tl(a);
    const char *roles[32];
    uint32_t n = roles_of(t, roles, 32);
    kui_separator();
    kui_heading("Director bindings");
    KlyEntity dir = director_of(a);
    if (!dir) {
        kui_text_dim("No director plays this timeline. Select an entity and add a KlyDirector (timeline: this one), "
                     "or create the timeline with New and \"With a director entity\".");
        return;
    }
    const char *dn = kly_entity_name(ed->ecs, dir);
    kui_text_dim("%s%s", dn ? dn : "director", n ? "" : ": no roles (give a track or camera clip a role)");
    if (!n || !kui_props_begin("tlbind")) return;
    for (uint32_t i = 0; i < n; i++) {
        char role[64];
        snprintf(role, sizeof role, "%s", roles[i]);
        uint64_t g = 0;
        const KlyDirector *d = kly_get(ed->ecs, dir, KlyDirector);
        kly_vec_foreach(const KlyTimelineBinding, b, &d->bindings) if (b->role && !strcmp(b->role, role)) g = b->guid;
        if (ed_ref_guid_field(ed, "tl.bind", role, &g)) kly_editor_timeline_bind(ed, role, g);
    }
    kui_props_end();
}

static void inspector(KlyEditor *ed, EdAnim *a) {
    EdTimelineState *s = &a->tl;
    KlyTimeline *t = open_tl(a);
    if (!t) return;
    bool tv = s->sel_track >= 0 && (uint32_t)s->sel_track < t->tracks.len;
    const KlyTimelineTrack *tr = tv ? &t->tracks.data[s->sel_track] : NULL;
    if (tr && s->sel_clip >= 0 && (uint32_t)s->sel_clip < tr->clips.len)
        clip_props(ed, a, (uint32_t)s->sel_track, (uint32_t)s->sel_clip);
    else if (tr && s->sel_signal >= 0 && (uint32_t)s->sel_signal < tr->signals.len)
        signal_props(a, (uint32_t)s->sel_track, (uint32_t)s->sel_signal);
    else if (tr)
        track_props(ed, a, (uint32_t)s->sel_track);
    else
        timeline_props(a, t);
    bindings(ed, a);
}

/* ---- creating ---- */

bool ed_new_asset_path(KlyEditor *ed, const char *dir_rel, const char *name, const char *ext, KlyStrBuf *abs, KlyStrBuf *rel);
bool ed_write_kmeta(const char *abs_path, uint64_t guid);
uint64_t ed_fresh_asset_guid(KlyEditor *ed);

uint64_t kly_editor_timeline_new(KlyEditor *ed, const char *name, bool director) {
    return kly_editor_timeline_create(ed, name, director, true);
}

uint64_t kly_editor_timeline_create(KlyEditor *ed, const char *name, bool director, bool play_on_start) {
    EdAnim *a = ed_anim(ed);
    if (!a || !ed->project) return 0;
    const char *nm = name && name[0] ? name : "cutscene";
    KlyStrBuf abs = { 0 }, rel = { 0 };
    uint64_t guid = 0;
    if (ed_new_asset_path(ed, "cutscenes", nm, "ktimeline", &abs, &rel)) {
        EdTimelineDoc d = { 0 };
        KlyStr stem = kly_path_stem(kly_sb_str(&rel));
        char tn[96];
        snprintf(tn, sizeof tn, "%.*s", KLY_STR_ARG(stem));
        kly_timeline_init(&d.tl, tn);
        d.tl.guid = guid = ed_fresh_asset_guid(ed);
        d.tl.duration = 5.0f;
        d.tl.fps = a->t.fps;
        KlyStr dir = kly_path_dirname(kly_sb_str(&abs));
        char *ds = kly_strndup(dir.ptr, dir.len);
        kly_fs_mkdirs(ds);
        kly_free(ds);
        if (kly_timeline_save(&d.tl, kly_sb_cstr(&abs)) && ed_write_kmeta(kly_sb_cstr(&abs), guid)) {
            d.guid = guid;
            d.path = kly_strdup(kly_sb_cstr(&abs));
            kly_vec_push(&a->tl.docs, d);
            ed_files_synced(ed, d.path);
            kly_editor_assets_poll(ed);
            a->tl.open = guid;
            a->tl.fit_pending = true;
            a->tl.sel_track = a->tl.sel_clip = a->tl.sel_signal = a->tl.sel_channel = -1;
            kly_editor_show_panel(ed, "Timeline", true);
            ed_toast(ed, "Created %s", kly_sb_cstr(&rel));
        } else {
            kly_timeline_free(&d.tl);
            guid = 0;
            ed_toast(ed, "Could not write %s", kly_sb_cstr(&rel));
        }
    }
    kly_sb_free(&abs);
    kly_sb_free(&rel);
    if (guid && director && ed->undo) {
        KlyZoneKey z = ed_zones_materialize_active(ed);
        if (z) {
            KlyEcs *ecs = ed->ecs;
            KlyEntity e = kly_entity_new(ecs);
            kly_entity_set_guid(ecs, e, kly_guid_random()); // determinism: editor authoring GUID
            kly_entity_set_name(ecs, e, open_tl(a)->name);
            KlyDirector *dc = kly_ensure(ecs, e, KlyDirector);
            dc->timeline = guid;
            dc->speed = 1.0f;
            dc->playing = play_on_start;
            dc->wrap = KLY_WRAP_NONE;
            kly_save_set_profile(ecs, e, KLY_SAVE_ZONE_LOCAL);
            kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), kly_world_zone_entity(ed->zones.world, z)));
            kly_undo_record_created(ed->undo, e);
            ed_zones_mark_dirty(ed, z);
            ed->selected = e;
        }
    }
    return guid;
}

bool kly_editor_timeline_bind(KlyEditor *ed, const char *role, uint64_t guid) {
    EdAnim *a = ed_anim(ed);
    KlyEntity dir = a && open_tl(a) && role && role[0] ? director_of(a) : 0;
    if (!dir || !ed->undo) return false;
    KlyEcs *ecs = ed->ecs;
    kly_undo_capture(ed->undo, dir, KLY_ID(KlyDirector));
    KlyDirector *d = kly_get_mut(ecs, dir, KlyDirector);
    int32_t at = -1;
    for (uint32_t i = 0; i < d->bindings.len; i++)
        if (d->bindings.data[i].role && !strcmp(d->bindings.data[i].role, role)) at = (int32_t)i;
    if (guid && at >= 0) {
        d->bindings.data[at].guid = guid;
    } else if (guid) {
        KlyTimelineBinding b = { .role = kly_strdup(role), .guid = guid };
        kly_vec_push(&d->bindings, b);
    } else if (at >= 0) {
        kly_free(d->bindings.data[at].role);
        kly_vec_remove_at(&d->bindings, (uint32_t)at);
    }
    bool ok = kly_undo_commit(ed->undo, dir, KLY_ID(KlyDirector), "Bind role");
    ed_zones_mark_dirty(ed, ed_entity_zone(ed, dir));
    return ok;
}

void kly_editor_timeline_select(KlyEditor *ed, int32_t track, int32_t clip, int32_t signal) {
    EdAnim *a = ed_anim(ed);
    if (!a) return;
    a->tl.sel_track = track;
    a->tl.sel_clip = clip;
    a->tl.sel_signal = signal;
    a->tl.sel_channel = -1;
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

/* The panel's own property rows read like the Inspector's. */
void ed_anim_timeline_panel(KlyEditor *ed, void *user) {
    ed_kui_humanise_labels(true);
    ed_anim_timeline_panel_body(ed, user);
    ed_kui_humanise_labels(false);
}
