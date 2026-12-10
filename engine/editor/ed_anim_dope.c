/* Klytotech editor — the Dope Sheet.
 *
 * Rows: a summary of every key, then one group per bone / object /
 * component / shape keys (collapsible), then its channels. Keys are
 * diamonds coloured by keyframe type (selected ones in the accent colour);
 * on an imported clip, keys stored in the override layer get a ring so
 * they stand apart from the source's. Summary and group rows show the
 * union of their channels' keys; clicking one selects every key at that
 * time below it.
 *
 * Mouse: click a key to select it (Shift adds / toggles), drag selected
 * keys to move them in time (Alt, or the Scale toggle, scales their times
 * around the cursor), drag on empty space for a box selection, Ctrl + drag
 * for a lasso. Keys snap to whole frames when snapping is on. The ruler
 * scrubs the shared time cursor; wheel zooms, middle drag pans.
 * Keys (panel focused): I insert (anim.insert_keys), X / Delete delete, Ctrl+C copy, Ctrl+V
 * paste, Ctrl+Shift+V paste flipped, A select all.
 *
 * UI anchors (tests and automation): dope.key.<path>[<index>]@<frame>,
 * dope.gkey.<group>@<frame>, dope.skey@<frame>, dope.ch.<path>[<index>],
 * dope.group.<group>, dope.keys (the key area), dope.ruler, and the
 * toolbar's dope.* buttons. */
#include "ed_anim.h"
#include "ed_imgui.h"

#include <float.h>
#include <math.h>
#include <stdio.h>

#define ROW_H 20.0f
#define LIST_W 230.0f
#define RULER_H 22.0f
#define KEY_R 6.0f

static const EdTheme *th(const KlyEditor *ed) { return ed->light ? &ed->theme_light : &ed->theme_dark; }
static ImU32 tc(const KlyEditor *ed, EdColor c) { return ed_rgba(th(ed)->colors[c]); }

typedef enum RowKind { ROW_SUMMARY, ROW_GROUP, ROW_CHANNEL } RowKind;

typedef struct Row {
    RowKind kind;
    char label[96];
    char group[96];
    uint64_t group_hash;
    uint32_t channel;      /* ROW_CHANNEL: index into the clip's channels */
    uint32_t first, count; /* ROW_GROUP: channels of the group in chans[] */
} Row;

typedef struct Hit {
    float x, y;
    uint32_t row;
    float time;
} Hit;

typedef KlyVec(Row) RowVec;
typedef KlyVec(uint32_t) IndexVec;
typedef KlyVec(float) TimeVec;

typedef struct DopeFrame {
    RowVec rows;
    IndexVec chans;            /* visible channel indices, grouped */
    KlyVec(Hit) hits;
} DopeFrame;

static bool contains_nocase(const char *hay, const char *needle) {
    size_t n = strlen(needle);
    for (const char *h = hay; *h; h++) {
        size_t i = 0;
        while (i < n && h[i] && (h[i] | 0x20) == (needle[i] | 0x20)) i++;
        if (i == n) return true;
    }
    return n == 0;
}

static bool channel_visible(EdAnim *a, const KlyChannel *ch, const char *group, int kind) {
    EdDopeState *d = &a->dope;
    if (kind == 0 && !d->show_bones) return false;
    if (kind == 1 && !d->show_morphs) return false;
    if (kind == 2 && !d->show_object) return false;
    if (kind == 3 && !d->show_props) return false;
    if (d->filter[0]) {
        char label[96];
        ed_anim_channel_label(ch->path, ch->index, label, sizeof label);
        if (!contains_nocase(ch->path, d->filter) && !contains_nocase(label, d->filter))
            return false;
    }
    if (d->only_selected_bones && kind == 0) {
        EdAnimPreview *p = ed_anim_preview(a);
        if (p && p->skel) {
            int32_t b = kly_skeleton_find(p->skel, group);
            if (b < 0 || !ed_anim_bone_selected(a, (uint32_t)b)) return false;
        }
    }
    return true;
}

static void build_rows(EdAnim *a, const KlyClip *c, DopeFrame *f) {
    kly_vec_clear(&f->rows);
    kly_vec_clear(&f->chans);
    Row sum = { .kind = ROW_SUMMARY };
    snprintf(sum.label, sizeof sum.label, "Summary  %s", c->name ? c->name : "");
    kly_vec_push(&f->rows, sum);
    /* groups in order of first appearance */
    RowVec groups = { 0 };
    IndexVec order = { 0 };
    for (uint32_t i = 0; i < c->channels.len; i++) {
        const KlyChannel *ch = &c->channels.data[i];
        char g[96];
        int kind;
        ed_anim_channel_group(ch->path, g, sizeof g, &kind);
        if (!channel_visible(a, ch, g, kind)) continue;
        uint64_t h = kly_hash_cstr(g);
        uint32_t gi = 0;
        while (gi < groups.len && groups.data[gi].group_hash != h) gi++;
        if (gi == groups.len) {
            Row r = { .kind = ROW_GROUP, .group_hash = h };
            snprintf(r.label, sizeof r.label, "%s", g);
            snprintf(r.group, sizeof r.group, "%s", g);
            kly_vec_push(&groups, r);
        }
        kly_vec_push(&order, (gi << 16) | i);
    }
    for (uint32_t gi = 0; gi < groups.len; gi++) {
        Row r = groups.data[gi];
        r.first = f->chans.len;
        kly_vec_foreach(uint32_t, o, &order) if ((*o >> 16) == gi) kly_vec_push(&f->chans, *o & 0xffffu);
        r.count = f->chans.len - r.first;
        kly_vec_push(&f->rows, r);
        if (kly_map_get(&a->dope.collapsed, r.group_hash, NULL)) continue;
        for (uint32_t k = r.first; k < r.first + r.count; k++) {
            const KlyChannel *ch = &c->channels.data[f->chans.data[k]];
            Row cr = { .kind = ROW_CHANNEL, .group_hash = r.group_hash, .channel = f->chans.data[k] };
            ed_anim_channel_label(ch->path, ch->index, cr.label, sizeof cr.label);
            snprintf(cr.group, sizeof cr.group, "%s", r.group);
            kly_vec_push(&f->rows, cr);
        }
    }
    kly_vec_free(&groups);
    kly_vec_free(&order);
}

/* Channels a row covers (all visible ones for the summary). */
static void row_channels(const DopeFrame *f, const Row *r, IndexVec *out) {
    kly_vec_clear(out);
    if (r->kind == ROW_CHANNEL) {
        kly_vec_push(out, r->channel);
    } else if (r->kind == ROW_GROUP) {
        for (uint32_t k = r->first; k < r->first + r->count; k++) kly_vec_push(out, f->chans.data[k]);
    } else {
        kly_vec_foreach(uint32_t, c, &f->chans) kly_vec_push(out, *c);
    }
}

static void select_row_time(EdAnim *a, const KlyClip *c, const DopeFrame *f, const Row *r, float t, bool add) {
    IndexVec chans = { 0 };
    row_channels(f, r, &chans);
    if (!add) ed_anim_select_clear(a);
    kly_vec_foreach(uint32_t, ci, &chans) {
        const KlyChannel *ch = &c->channels.data[*ci];
        int32_t k = kly_fcurve_find(&ch->curve, t, 1e-4f);
        if (k >= 0) ed_anim_select_key(a, ed_anim_chan_id(ch->path, ch->index), ch->curve.keys[k].time, true, false);
    }
    kly_vec_free(&chans);
}

static bool row_time_selected(EdAnim *a, const KlyClip *c, const DopeFrame *f, const Row *r, float t) {
    IndexVec chans = { 0 };
    row_channels(f, r, &chans);
    bool all = true, any = false;
    kly_vec_foreach(uint32_t, ci, &chans) {
        const KlyChannel *ch = &c->channels.data[*ci];
        int32_t k = kly_fcurve_find(&ch->curve, t, 1e-4f);
        if (k < 0) continue;
        any = true;
        all &= ed_anim_key_selected(a, ed_anim_chan_id(ch->path, ch->index), ch->curve.keys[k].time);
    }
    kly_vec_free(&chans);
    return any && all;
}

static void toolbar(KlyEditor *ed, EdAnim *a) {
    EdDopeState *d = &a->dope;
    igSetNextItemWidth(120);
    igInputTextWithHint("##dopefilter", KUI_ICON_SEARCH " Filter", d->filter, sizeof d->filter, 0, NULL, NULL);
    ed_kui_anchor("dope.filter");
    igSameLine(0, 4);
    if (igButton("Filters", ed_v2(0, 0))) igOpenPopup_Str("dope_filters", 0);
    ed_kui_anchor("dope.filters");
    if (igBeginPopup("dope_filters", 0)) {
        igCheckbox("Only selected bones##dope", &d->only_selected_bones);
        ed_kui_anchor("dope.only_selected");
        igCheckbox("Bones##dope", &d->show_bones);
        ed_kui_anchor("dope.show_bones");
        igCheckbox("Shape keys##dope", &d->show_morphs);
        ed_kui_anchor("dope.show_morphs");
        igCheckbox("Object##dope", &d->show_object);
        ed_kui_anchor("dope.show_object");
        igCheckbox("Properties##dope", &d->show_props);
        ed_kui_anchor("dope.show_props");
        igEndPopup();
    }
    igSameLine(0, 8);
    if (kui_icon_button(KUI_ICON_MAGNET, "Snap to frames", d->snap)) d->snap = !d->snap;
    ed_kui_anchor("dope.snap");
    igSameLine(0, 2);
    if (kui_icon_button(KUI_ICON_SCALE, "Drag scales times around the cursor (Alt)", d->scale_mode)) d->scale_mode = !d->scale_mode;
    ed_kui_anchor("dope.scale_mode");
    igSameLine(0, 12);
    if (igButton(KUI_ICON_PLUS " Insert", ed_v2(0, 0))) kly_editor_run_command(ed, "anim.insert_keys");
    ed_kui_anchor("dope.insert");
    igSameLine(0, 4);
    if (igButton(KUI_ICON_TRASH " Delete", ed_v2(0, 0))) ed_anim_delete_keys(a);
    ed_kui_anchor("dope.delete");
    igSameLine(0, 4);
    if (igButton("Copy##dope", ed_v2(0, 0))) ed_anim_copy_keys(a);
    ed_kui_anchor("dope.copy");
    igSameLine(0, 4);
    if (igButton("Paste##dope", ed_v2(0, 0))) ed_anim_paste_keys(a, false);
    ed_kui_anchor("dope.paste");
    igSameLine(0, 4);
    if (igButton("Paste Flipped##dope", ed_v2(0, 0))) ed_anim_paste_keys(a, true);
    ed_kui_anchor("dope.paste_flipped");
    igSameLine(0, 12);
    igSetNextItemWidth(120);
    if (igBeginCombo("##keytype", "Keyframe type", 0)) {
        for (int t = 0; t < KLY_KEY_TYPE_COUNT; t++) {
            igPushStyleColor_U32(ImGuiCol_Text, ed_rgba(ed_anim_key_type_color((KlyKeyType)t)));
            if (igSelectable_Bool(kly_key_type_name((KlyKeyType)t), false, 0, ed_v2(0, 0))) ed_anim_set_key_type(a, (KlyKeyType)t);
            igPopStyleColor(1);
            char an[64];
            snprintf(an, sizeof an, "dope.key_type.%s", kly_key_type_name((KlyKeyType)t));
            ed_kui_anchor(an);
        }
        igEndCombo();
    }
    ed_kui_anchor("dope.key_type");
}

static void keyboard(KlyEditor *ed, EdAnim *a, const KlyClip *c, const DopeFrame *f) {
    if (!igIsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || igGetIO_Nil()->WantTextInput) return;
    ImGuiIO *io = igGetIO_Nil();
    a->keys_focus_frame = ed->frame_index;
    if (igIsKeyPressed_Bool(ImGuiKey_X, false) && !io->KeyCtrl) ed_anim_delete_keys(a); /* Delete: edit.delete */
    if (io->KeyCtrl && igIsKeyPressed_Bool(ImGuiKey_C, false)) ed_anim_copy_keys(a);
    if (io->KeyCtrl && igIsKeyPressed_Bool(ImGuiKey_V, false)) ed_anim_paste_keys(a, io->KeyShift);
    if (!io->KeyCtrl && !io->KeyAlt && igIsKeyPressed_Bool(ImGuiKey_A, false)) { /* Alt+A plays */
        ed_anim_select_clear(a);
        kly_vec_foreach(uint32_t, ci, &f->chans) {
            if (*ci >= c->channels.len) continue;
            const KlyChannel *ch = &c->channels.data[*ci];
            for (uint32_t k = 0; k < ch->curve.key_count; k++)
                ed_anim_select_key(a, ed_anim_chan_id(ch->path, ch->index), ch->curve.keys[k].time, true, false);
        }
    }
}

static void collect_row_times(const KlyClip *c, const DopeFrame *f, const Row *r, TimeVec *times) {
    kly_vec_clear(times);
    IndexVec chans = { 0 };
    row_channels(f, r, &chans);
    kly_vec_foreach(uint32_t, ci, &chans) {
        const KlyChannel *ch = &c->channels.data[*ci];
        for (uint32_t k = 0; k < ch->curve.key_count; k++) {
            float t = ch->curve.keys[k].time;
            bool dup = false;
            kly_vec_foreach(float, x, times) if (fabsf(*x - t) <= 1e-4f) dup = true;
            if (!dup) kly_vec_push(times, t);
        }
    }
    kly_vec_free(&chans);
}

void ed_anim_dope_panel(KlyEditor *ed, void *user) {
    (void)user;
    EdAnim *a = ed_anim(ed);
    if (!a) return;
    ed_anim_preview(a);
    toolbar(ed, a);
    const KlyClip *c = ed_anim_current_clip(a);
    if (!c) {
        kui_text_dim("Select an animated entity, or create a clip in the Animation panel.");
        return;
    }
    DopeFrame f = { 0 };
    build_rows(a, c, &f);
    EdDopeState *d = &a->dope;
    ImVec2 origin = igGetCursorScreenPos(), avail = igGetContentRegionAvail();
    float kx = origin.x + LIST_W, kw = KLY_MAX(avail.x - LIST_W, 40.0f);
    if (d->tv.px_per_s <= 0) d->tv.px_per_s = 120.0f;
    if (d->fit_pending) {
        d->tv.w = kw;
        ed_anim_time_view_fit(&d->tv, c->start, c->end > c->start ? c->end : c->start + 2.0f);
        d->fit_pending = false;
    }
    ed_anim_ruler(a, &d->tv, kx, origin.y, kw, RULER_H, "dope.ruler");
    ImDrawList *dl = igGetWindowDrawList();
    ImDrawList_AddRectFilled(dl, origin, ed_v2(origin.x + LIST_W, origin.y + RULER_H), tc(ed, ED_COL_PANEL_ALT), 0, 0);
    ImDrawList_AddText_Vec2(dl, ed_v2(origin.x + 6, origin.y + 3), tc(ed, ED_COL_TEXT_DIM), "Channels", NULL);
    igSetCursorScreenPos(ed_v2(origin.x, origin.y + RULER_H));
    float body_h = KLY_MAX(avail.y - RULER_H, 20.0f);
    if (!igBeginChild_Str("dope_rows", ed_v2(avail.x, body_h), 0, ImGuiWindowFlags_NoScrollWithMouse)) {
        igEndChild();
        kly_vec_free(&f.rows);
        kly_vec_free(&f.chans);
        kly_vec_free(&f.hits);
        return;
    }
    dl = igGetWindowDrawList();
    ImVec2 o = igGetCursorScreenPos();
    float total_h = (float)f.rows.len * ROW_H;
    float win_y = igGetWindowPos().y, win_h = igGetWindowSize().y;
    ImGuiIO *io = igGetIO_Nil();
    /* vertical scrolling with the wheel over the channel list */
    ed_anim_time_grid(a, &d->tv, dl, win_y, win_h);
    bool layered = a->clip && kly_anim_library_clip_source(a->lib, a->clip) &&
                   (kly_anim_library_clip_source(a->lib, a->clip)->flags & KLY_CLIP_READ_ONLY);
    TimeVec times = { 0 };
    ImU32 sel_col = tc(ed, ED_COL_ACCENT_HOVER), edge = 0xff000000u, ring = tc(ed, ED_COL_ACCENT);
    for (uint32_t ri = 0; ri < f.rows.len; ri++) {
        const Row *r = &f.rows.data[ri];
        float y = o.y + (float)ri * ROW_H;
        if (y + ROW_H < win_y || y > win_y + win_h) continue;
        ImU32 bg = r->kind == ROW_SUMMARY ? ed_alpha(tc(ed, ED_COL_ACCENT), 0.18f)
                   : r->kind == ROW_GROUP ? tc(ed, ED_COL_PANEL_ALT)
                                          : ((ri & 1) ? ed_alpha(tc(ed, ED_COL_PANEL), 0.6f) : 0);
        if (bg) ImDrawList_AddRectFilled(dl, ed_v2(o.x, y), ed_v2(o.x + avail.x, y + ROW_H), bg, 0, 0);
        /* channel list */
        igSetCursorScreenPos(ed_v2(o.x, y));
        char bid[160];
        snprintf(bid, sizeof bid, "##row%u", ri);
        igInvisibleButton(bid, ed_v2(LIST_W, ROW_H), 0);
        bool clicked = igIsItemClicked(ImGuiMouseButton_Left);
        char an[ED_ANIM_PATH_MAX + 32];
        float indent = r->kind == ROW_CHANNEL ? 26.0f : r->kind == ROW_GROUP ? 14.0f : 6.0f;
        ImU32 txt = tc(ed, r->kind == ROW_CHANNEL ? ED_COL_TEXT_DIM : ED_COL_TEXT);
        if (r->kind == ROW_CHANNEL) {
            const KlyChannel *ch = &c->channels.data[r->channel];
            uint64_t id = ed_anim_chan_id(ch->path, ch->index);
            bool csel = false;
            kly_vec_foreach(uint64_t, s, &a->sel.channels) if (*s == id) csel = true;
            if (csel) txt = tc(ed, ED_COL_ACCENT_HOVER);
            snprintf(an, sizeof an, "dope.ch.%s[%u]", ch->path, ch->index);
            ed_kui_anchor(an);
            if (clicked) {
                if (!io->KeyShift) kly_vec_clear(&a->sel.channels);
                if (!csel) kly_vec_push(&a->sel.channels, id);
                a->sel.active_channel = id;
            }
            ImDrawList_AddRectFilled(dl, ed_v2(o.x + 14, y + 6), ed_v2(o.x + 20, y + 14), ed_rgba(ed_anim_index_color(ch->index)), 2, 0);
        } else if (r->kind == ROW_GROUP) {
            snprintf(an, sizeof an, "dope.group.%s", r->group);
            ed_kui_anchor(an);
            bool col = kly_map_get(&d->collapsed, r->group_hash, NULL);
            if (clicked) {
                if (col) kly_map_remove(&d->collapsed, r->group_hash);
                else kly_map_set(&d->collapsed, r->group_hash, 1);
            }
            ImDrawList_AddText_Vec2(dl, ed_v2(o.x + 2, y + 2), tc(ed, ED_COL_TEXT_DIM), col ? KUI_ICON_CHEVRON : "v", NULL);
        } else {
            ed_kui_anchor("dope.summary");
        }
        ImDrawList_AddText_Vec2(dl, ed_v2(o.x + indent, y + 3), txt, r->label, NULL);
        /* keys */
        ImDrawList_PushClipRect(dl, ed_v2(kx, win_y), ed_v2(kx + kw, win_y + win_h), true);
        float cy = y + ROW_H * 0.5f;
        if (r->kind == ROW_CHANNEL) {
            const KlyChannel *ch = &c->channels.data[r->channel];
            uint64_t id = ed_anim_chan_id(ch->path, ch->index);
            /* hold bars between equal neighbouring keys (Blender) */
            for (uint32_t k = 0; k + 1 < ch->curve.key_count; k++) {
                const KlyKeyframe *k0 = &ch->curve.keys[k], *k1 = &ch->curve.keys[k + 1];
                if (fabsf(k0->value - k1->value) < 1e-6f)
                    ImDrawList_AddRectFilled(dl, ed_v2(ed_tv_x(&d->tv, k0->time), cy - 2), ed_v2(ed_tv_x(&d->tv, k1->time), cy + 2),
                                             ed_alpha(tc(ed, ED_COL_TEXT_DIM), 0.5f), 0, 0);
            }
            for (uint32_t k = 0; k < ch->curve.key_count; k++) {
                const KlyKeyframe *key = &ch->curve.keys[k];
                float x = ed_tv_x(&d->tv, key->time);
                bool sel = ed_anim_key_selected(a, id, key->time);
                float rr = key->type == KLY_KEY_BREAKDOWN || key->type == KLY_KEY_JITTER || key->type == KLY_KEY_GENERATED ? KEY_R - 1.5f
                           : key->type == KLY_KEY_EXTREME                                                                  ? KEY_R + 1.0f
                                                                                                                           : KEY_R;
                ImU32 fill = sel ? sel_col : ed_rgba(ed_anim_key_type_color((KlyKeyType)key->type));
                if (layered && ed_anim_key_is_layer(a, id, key->time)) ImDrawList_AddCircle(dl, ed_v2(x, cy), rr + 3.0f, ring, 12, 1.5f);
                ed_anim_diamond(dl, x, cy, rr, fill, edge);
                snprintf(an, sizeof an, "dope.key.%s[%u]@%d", ch->path, ch->index, ed_anim_frame_of(a, key->time));
                ed_kui_anchor_rect(an, x - rr, cy - rr, rr * 2, rr * 2);
                kly_vec_push(&f.hits, ((Hit){ x, cy, ri, key->time }));
            }
        } else {
            collect_row_times(c, &f, r, &times);
            kly_vec_foreach(float, t, &times) {
                float x = ed_tv_x(&d->tv, *t);
                bool sel = row_time_selected(a, c, &f, r, *t);
                float rr = r->kind == ROW_SUMMARY ? KEY_R - 1.0f : KEY_R;
                ed_anim_diamond(dl, x, cy, rr, sel ? sel_col : tc(ed, ED_COL_TEXT_DIM), edge);
                if (r->kind == ROW_SUMMARY) snprintf(an, sizeof an, "dope.skey@%d", ed_anim_frame_of(a, *t));
                else snprintf(an, sizeof an, "dope.gkey.%s@%d", r->group, ed_anim_frame_of(a, *t));
                ed_kui_anchor_rect(an, x - rr, cy - rr, rr * 2, rr * 2);
                kly_vec_push(&f.hits, ((Hit){ x, cy, ri, *t }));
            }
        }
        ImDrawList_PopClipRect(dl);
    }
    kly_vec_free(&times);
    ed_anim_cursor_line(a, &d->tv, dl, win_y, win_h);
    /* the key area: one item for clicks, drags, box and lasso */
    igSetCursorScreenPos(ed_v2(kx, o.y));
    igInvisibleButton("##dopekeys", ed_v2(kw, KLY_MAX(total_h, win_h - 2)), ImGuiButtonFlags_MouseButtonLeft);
    ed_kui_anchor("dope.keys");
    bool hovered = igIsItemHovered(0);
    ImVec2 m = igGetMousePos();
    EdKeyDragState *dr = &d->drag;
    if (igIsItemActivated()) {
        dr->sx = m.x, dr->sy = m.y;
        dr->grab_t = ed_tv_t(&d->tv, m.x);
        dr->add = io->KeyShift;
        const Hit *best = NULL;
        float bd = KEY_R + 3.0f;
        kly_vec_foreach(Hit, h, &f.hits) {
            float dd = fmaxf(fabsf(h->x - m.x), fabsf(h->y - m.y));
            if (dd <= bd) bd = dd, best = h;
        }
        if (best) {
            const Row *r = &f.rows.data[best->row];
            bool sel = r->kind == ROW_CHANNEL
                           ? ed_anim_key_selected(a, ed_anim_chan_id(c->channels.data[r->channel].path, c->channels.data[r->channel].index), best->time)
                           : row_time_selected(a, c, &f, r, best->time);
            if (r->kind == ROW_CHANNEL) {
                const KlyChannel *ch = &c->channels.data[r->channel];
                if (!sel || dr->add) ed_anim_select_key(a, ed_anim_chan_id(ch->path, ch->index), best->time, dr->add, dr->add && sel);
                a->sel.active_channel = ed_anim_chan_id(ch->path, ch->index);
            } else if (!sel || dr->add) {
                select_row_time(a, c, &f, r, best->time, dr->add);
            }
            dr->mode = (d->scale_mode || io->KeyAlt) ? ED_DRAG_SCALE : ED_DRAG_MOVE;
            dr->grab_t = best->time;
            ed_anim_selected_origins(a, &dr->orig);
        } else {
            dr->mode = io->KeyCtrl ? ED_DRAG_LASSO : ED_DRAG_BOX;
            kly_vec_clear(&dr->lasso);
            kly_vec_push(&dr->lasso, kly_v2(m.x, m.y));
        }
    }
    if (igIsItemActive() && dr->mode != ED_DRAG_NONE) {
        bool moved = fabsf(m.x - dr->sx) > 3.0f || fabsf(m.y - dr->sy) > 3.0f;
        if ((dr->mode == ED_DRAG_MOVE || dr->mode == ED_DRAG_SCALE) && moved) {
            if (!a->g.depth) ed_anim_begin(a, dr->mode == ED_DRAG_MOVE ? "Move keyframes" : "Scale keyframes");
            ed_anim_gesture_restore(a);
            float t = ed_tv_t(&d->tv, m.x);
            if (dr->mode == ED_DRAG_MOVE) {
                float dt = t - dr->grab_t;
                if (d->snap) dt = ed_anim_snap_time(a, dt);
                ed_anim_transform_keys(a, &dr->orig, dt, 0.0f, 1.0f, a->t.time, d->snap);
            } else {
                float piv = a->t.time, den = dr->grab_t - piv;
                float s = fabsf(den) > 1e-5f ? (t - piv) / den : 1.0f;
                ed_anim_transform_keys(a, &dr->orig, 0.0f, 0.0f, s, piv, d->snap);
            }
        } else if (dr->mode == ED_DRAG_BOX && moved) {
            ImDrawList_AddRectFilled(dl, ed_v2(fminf(dr->sx, m.x), fminf(dr->sy, m.y)), ed_v2(fmaxf(dr->sx, m.x), fmaxf(dr->sy, m.y)),
                                     ed_alpha(tc(ed, ED_COL_ACCENT), 0.15f), 0, 0);
            ImDrawList_AddRect(dl, ed_v2(fminf(dr->sx, m.x), fminf(dr->sy, m.y)), ed_v2(fmaxf(dr->sx, m.x), fmaxf(dr->sy, m.y)),
                               tc(ed, ED_COL_ACCENT), 0, 1.0f, 0);
        } else if (dr->mode == ED_DRAG_LASSO) {
            KlyVec2 last = kly_vec_last(&dr->lasso);
            if (fabsf(last.x - m.x) + fabsf(last.y - m.y) > 4.0f) kly_vec_push(&dr->lasso, kly_v2(m.x, m.y));
            for (uint32_t i = 1; i < dr->lasso.len; i++)
                ImDrawList_AddLine(dl, ed_v2(dr->lasso.data[i - 1].x, dr->lasso.data[i - 1].y),
                                   ed_v2(dr->lasso.data[i].x, dr->lasso.data[i].y), tc(ed, ED_COL_ACCENT), 1.5f);
        }
    }
    if (igIsItemDeactivated() && dr->mode != ED_DRAG_NONE) {
        if (dr->mode == ED_DRAG_MOVE || dr->mode == ED_DRAG_SCALE) {
            if (a->g.depth) ed_anim_end(a);
        } else {
            bool box = dr->mode == ED_DRAG_BOX;
            float x0 = fminf(dr->sx, m.x), x1 = fmaxf(dr->sx, m.x), y0 = fminf(dr->sy, m.y), y1 = fmaxf(dr->sy, m.y);
            bool tiny = box && x1 - x0 < 3.0f && y1 - y0 < 3.0f;
            if (!dr->add) ed_anim_select_clear(a);
            if (!tiny) {
                kly_vec_foreach(Hit, h, &f.hits) {
                    bool in = box ? (h->x >= x0 && h->x <= x1 && h->y >= y0 && h->y <= y1)
                                  : ed_anim_point_in_poly(kly_v2(h->x, h->y), dr->lasso.data, dr->lasso.len);
                    if (in) select_row_time(a, c, &f, &f.rows.data[h->row], h->time, true);
                }
            } else {
                /* a click on empty space moves the cursor there (Blender) */
                ed_anim_set_time(a, ed_anim_snap_time(a, ed_tv_t(&d->tv, m.x)));
            }
        }
        dr->mode = ED_DRAG_NONE;
    }
    ed_anim_time_view_input(&d->tv, hovered);
    if (hovered && io->MouseWheel != 0.0f && io->KeyCtrl) igSetScrollY_Float(igGetScrollY() - io->MouseWheel * ROW_H * 2);
    igSetCursorScreenPos(ed_v2(o.x, o.y + total_h));
    igDummy(ed_v2(1, 1));
    /* drags above may have replaced the clip: re-read it (keyboard() skips
     * channel indices of the old layout) */
    c = ed_anim_current_clip(a);
    if (c) keyboard(ed, a, c, &f);
    igEndChild();
    kly_vec_free(&f.rows);
    kly_vec_free(&f.chans);
    kly_vec_free(&f.hits);
}
