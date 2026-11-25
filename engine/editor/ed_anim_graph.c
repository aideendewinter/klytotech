/* Klytotech editor — the Graph Editor.
 *
 * Every visible channel of the current clip is drawn as its f-curve
 * (evaluated with modifiers and extrapolation, so what you see is what
 * plays), in its own colour (by array index like Blender, or one picked
 * per channel). Keys are points; selected keys show their handles, coloured
 * by handle type (free, aligned, vector, auto, auto-clamped).
 *
 * Mouse: click a key (Shift adds / toggles) and drag to move keys in time
 * and value (time snaps to frames when snapping is on); drag a handle to
 * reshape — dragging an auto or auto-clamped handle makes the pair aligned,
 * a vector handle becomes free, an aligned handle drags its partner along,
 * a free one moves alone (the core's kly_fcurve_set_handle rules); drag on
 * empty space to box select. Wheel zooms time (Ctrl: value), middle drag
 * pans. View All / View Selected frame the curves; Normalize maps every
 * curve to [-1, 1] for comparing shapes.
 *
 * The sidebar edits the active key (time, value, interpolation, easing,
 * handle types, keyframe type), the active channel (extrapolation, colour,
 * visibility) and its modifier stack (generator, noise, cycles, stepped,
 * limits; add, remove, mute, every parameter).
 *
 * UI anchors: graph.key.<path>[<index>]@<frame>, graph.hl.* / graph.hr.*
 * (left / right handle of a key), graph.vis.<path>[<index>], graph.area,
 * graph.view_all, graph.view_selected, graph.normalize, graph.interp.<name>,
 * graph.easing.<name>, graph.handle.<name>, graph.extrap.<name>,
 * graph.add_mod.<name>, graph.mod.<i>.remove. */
#include "ed_anim.h"
#include "ed_imgui.h"

#include <float.h>
#include <math.h>
#include <stdio.h>

#define LIST_W 200.0f
#define SIDE_W 250.0f
#define RULER_H 22.0f
#define PT_R 4.5f

static const EdTheme *th(const KlyEditor *ed) { return ed->light ? &ed->theme_light : &ed->theme_dark; }
static ImU32 tc(const KlyEditor *ed, EdColor c) { return ed_rgba(th(ed)->colors[c]); }

static EdGraphChannelPref *pref(EdAnim *a, uint64_t chan, bool create) {
    kly_vec_foreach(EdGraphChannelPref, p, &a->graph.prefs) if (p->chan == chan) return p;
    if (!create) return NULL;
    kly_vec_push(&a->graph.prefs, ((EdGraphChannelPref){ chan, false, 0 }));
    return &kly_vec_last(&a->graph.prefs);
}

static bool chan_visible(EdAnim *a, uint64_t chan) {
    EdGraphChannelPref *p = pref(a, chan, false);
    return !p || !p->hidden;
}

static uint32_t chan_color(EdAnim *a, const KlyChannel *ch) {
    EdGraphChannelPref *p = pref(a, ed_anim_chan_id(ch->path, ch->index), false);
    return p && p->color ? p->color : ed_anim_index_color(ch->index);
}

static ImU32 handle_color(KlyHandleType h) {
    switch (h) {
    case KLY_HANDLE_FREE: return ed_rgba(0x202020ff);
    case KLY_HANDLE_ALIGNED: return ed_rgba(0xe055c8ff);
    case KLY_HANDLE_VECTOR: return ed_rgba(0x55d055ff);
    case KLY_HANDLE_AUTO: return ed_rgba(0xe8d040ff);
    default: return ed_rgba(0xe06040ff);
    }
}

/* Normalization of a curve to [-1, 1] (identity when off). */
typedef struct Norm {
    float mid, half;
} Norm;

static Norm curve_norm(const EdAnim *a, const KlyFCurve *c) {
    Norm n = { 0.0f, 1.0f };
    if (!a->graph.normalize || !c->key_count) return n;
    float lo = FLT_MAX, hi = -FLT_MAX;
    for (uint32_t i = 0; i < c->key_count; i++) {
        lo = fminf(lo, c->keys[i].value), hi = fmaxf(hi, c->keys[i].value);
    }
    n.mid = (lo + hi) * 0.5f;
    n.half = hi - lo > 1e-6f ? (hi - lo) * 0.5f : 1.0f;
    return n;
}
static float nv(Norm n, float v) { return (v - n.mid) / n.half; }
static float dn(Norm n, float v) { return v * n.half + n.mid; }

static void fit(EdAnim *a, const KlyClip *c, bool selected) {
    EdCurveView *v = &a->graph.view;
    float t0 = FLT_MAX, t1 = -FLT_MAX, v0 = FLT_MAX, v1 = -FLT_MAX;
    for (uint32_t i = 0; i < c->channels.len; i++) {
        const KlyChannel *ch = &c->channels.data[i];
        uint64_t id = ed_anim_chan_id(ch->path, ch->index);
        if (!chan_visible(a, id)) continue;
        Norm n = curve_norm(a, &ch->curve);
        for (uint32_t k = 0; k < ch->curve.key_count; k++) {
            const KlyKeyframe *key = &ch->curve.keys[k];
            if (selected && !ed_anim_key_selected(a, id, key->time)) continue;
            t0 = fminf(t0, key->time), t1 = fmaxf(t1, key->time);
            v0 = fminf(v0, nv(n, key->value)), v1 = fmaxf(v1, nv(n, key->value));
            if (key->interp == KLY_INTERP_BEZIER) {
                v0 = fminf(v0, fminf(nv(n, key->left_value), nv(n, key->right_value)));
                v1 = fmaxf(v1, fmaxf(nv(n, key->left_value), nv(n, key->right_value)));
            }
        }
    }
    if (t0 > t1) {
        t0 = c->start, t1 = c->end > c->start ? c->end : c->start + 1.0f;
        v0 = -1.0f, v1 = 1.0f;
    }
    if (t1 - t0 < 1.0f / a->t.fps) t0 -= 0.5f, t1 += 0.5f;
    if (v1 - v0 < 1e-3f) v0 -= 0.5f, v1 += 0.5f;
    ed_anim_time_view_fit(&v->tv, t0, t1);
    float pad = (v1 - v0) * 0.12f;
    float h = v->h > 40 ? v->h : 200.0f;
    v->px_per_v = h / (v1 - v0 + 2 * pad);
    v->v0 = v0 - pad;
}

/* ---- sidebar ---- */

static const char *const mod_names[KLY_FMOD_COUNT] = { "Generator", "Noise", "Cycles", "Stepped", "Limits" };

static bool drag_f(const char *label, float *v, float speed) {
    kui_prop_label(label, NULL);
    char id[64];
    snprintf(id, sizeof id, "##%s", label);
    bool ch = igDragFloat(id, v, speed, 0, 0, "%.3f", 0);
    ed_kui_anchor(label);
    return ch;
}

static bool check_flag(const char *label, uint32_t *flags, uint32_t bit) {
    bool b = (*flags & bit) != 0;
    kui_prop_label(label, NULL);
    char id[64];
    snprintf(id, sizeof id, "##%s", label);
    if (!igCheckbox(id, &b)) return false;
    *flags = b ? (*flags | bit) : (*flags & ~bit);
    return true;
}

static bool combo_u32(const char *label, uint32_t *v, const char *const *names, uint32_t n) {
    kui_prop_label(label, NULL);
    char id[64];
    snprintf(id, sizeof id, "##%s", label);
    bool ch = false;
    if (igBeginCombo(id, *v < n ? names[*v] : "?", 0)) {
        for (uint32_t i = 0; i < n; i++)
            if (igSelectable_Bool(names[i], *v == i, 0, ed_v2(0, 0))) *v = i, ch = true;
        igEndCombo();
    }
    return ch;
}

/* Widgets for one modifier; true when a value changed. */
static bool mod_fields(KlyFCurveMod *m, uint32_t i) {
    bool ch = false;
    igPushID_Int((int)i);
    if (kui_props_begin("mod")) {
        static const char *const cyc[4] = { "Off", "Repeat", "Repeat with offset", "Repeat mirrored" };
        static const char *const blends[4] = { "Replace", "Add", "Subtract", "Multiply" };
        switch (m->type) {
        case KLY_FMOD_GENERATOR: {
            int64_t order = m->generator.order;
            if (kui_prop_int("Order", &order, 1, (m->flags & KLY_FMOD_FACTORISED) ? KLY_FMOD_MAX_COEFFS / 2 : KLY_FMOD_MAX_COEFFS - 1, NULL))
                m->generator.order = (uint32_t)order, ch = true;
            ch |= check_flag("Additive", &m->flags, KLY_FMOD_ADDITIVE);
            ch |= check_flag("Factorised", &m->flags, KLY_FMOD_FACTORISED);
            uint32_t cnt = (m->flags & KLY_FMOD_FACTORISED) ? 2 * m->generator.order : m->generator.order + 1;
            for (uint32_t k = 0; k < cnt && k < KLY_FMOD_MAX_COEFFS; k++) {
                char l[32];
                snprintf(l, sizeof l, "c%u", k);
                ch |= drag_f(l, &m->generator.coeffs[k], 0.01f);
            }
            break;
        }
        case KLY_FMOD_NOISE:
            ch |= combo_u32("Blend", &m->noise.blend, blends, 4);
            ch |= drag_f("Scale", &m->noise.scale, 0.01f);
            ch |= drag_f("Strength", &m->noise.strength, 0.01f);
            ch |= drag_f("Phase", &m->noise.phase, 0.01f);
            ch |= drag_f("Offset", &m->noise.offset, 0.01f);
            {
                int64_t depth = m->noise.depth;
                if (kui_prop_int("Depth", &depth, 0, 8, NULL)) m->noise.depth = (uint32_t)depth, ch = true;
            }
            break;
        case KLY_FMOD_CYCLES:
            ch |= combo_u32("Before", &m->cycles.before, cyc, 4);
            ch |= combo_u32("After", &m->cycles.after, cyc, 4);
            {
                int64_t b = m->cycles.before_count, a = m->cycles.after_count;
                if (kui_prop_int("Before count", &b, 0, 1000, NULL)) m->cycles.before_count = (uint32_t)b, ch = true;
                if (kui_prop_int("After count", &a, 0, 1000, NULL)) m->cycles.after_count = (uint32_t)a, ch = true;
            }
            break;
        case KLY_FMOD_STEPPED:
            ch |= drag_f("Step", &m->stepped.step, 0.01f);
            ch |= drag_f("Offset##st", &m->stepped.offset, 0.01f);
            ch |= check_flag("Start limit", &m->flags, KLY_FMOD_STEP_NO_BEFORE);
            if (m->flags & KLY_FMOD_STEP_NO_BEFORE) ch |= drag_f("Start", &m->stepped.start, 0.01f);
            ch |= check_flag("End limit", &m->flags, KLY_FMOD_STEP_NO_AFTER);
            if (m->flags & KLY_FMOD_STEP_NO_AFTER) ch |= drag_f("End", &m->stepped.end, 0.01f);
            break;
        case KLY_FMOD_LIMITS:
            ch |= check_flag("Min time", &m->flags, KLY_FMOD_LIMIT_TMIN);
            if (m->flags & KLY_FMOD_LIMIT_TMIN) ch |= drag_f("tmin", &m->limits.tmin, 0.01f);
            ch |= check_flag("Max time", &m->flags, KLY_FMOD_LIMIT_TMAX);
            if (m->flags & KLY_FMOD_LIMIT_TMAX) ch |= drag_f("tmax", &m->limits.tmax, 0.01f);
            ch |= check_flag("Min value", &m->flags, KLY_FMOD_LIMIT_VMIN);
            if (m->flags & KLY_FMOD_LIMIT_VMIN) ch |= drag_f("vmin", &m->limits.vmin, 0.01f);
            ch |= check_flag("Max value", &m->flags, KLY_FMOD_LIMIT_VMAX);
            if (m->flags & KLY_FMOD_LIMIT_VMAX) ch |= drag_f("vmax", &m->limits.vmax, 0.01f);
            break;
        default: break;
        }
        ch |= check_flag("Use influence", &m->flags, KLY_FMOD_USE_INFLUENCE);
        if (m->flags & KLY_FMOD_USE_INFLUENCE) ch |= drag_f("Influence", &m->influence, 0.01f);
        ch |= check_flag("Restrict range", &m->flags, KLY_FMOD_RANGE);
        if (m->flags & KLY_FMOD_RANGE) {
            ch |= drag_f("Range start", &m->range_start, 0.01f);
            ch |= drag_f("Range end", &m->range_end, 0.01f);
            ch |= drag_f("Blend in", &m->blend_in, 0.01f);
            ch |= drag_f("Blend out", &m->blend_out, 0.01f);
        }
        kui_props_end();
    }
    igPopID();
    return ch;
}

static void sidebar(KlyEditor *ed, EdAnim *a, const KlyClip *c) {
    const KlyChannel *ch = ed_anim_find_channel(c, a->sel.active_channel);
    /* active key: the last selected key on the active channel */
    const KlyKeyframe *key = NULL;
    if (ch)
        for (uint32_t i = a->sel.keys.len; i-- > 0;)
            if (a->sel.keys.data[i].chan == a->sel.active_channel) {
                int32_t k = kly_fcurve_find(&ch->curve, a->sel.keys.data[i].time, 1e-4f);
                if (k >= 0) key = &ch->curve.keys[k];
                break;
            }
    /* two pages, like Blender's sidebar tabs */
    if (igSelectable_Bool("Key##sidetab", !a->graph.modifiers_page, 0, ed_v2(60, 0))) a->graph.modifiers_page = false;
    ed_kui_anchor("graph.tab.key");
    igSameLine(0, 12);
    if (igSelectable_Bool("Modifiers##sidetab", a->graph.modifiers_page, 0, ed_v2(90, 0))) a->graph.modifiers_page = true;
    ed_kui_anchor("graph.tab.modifiers");
    kui_separator();
    if (a->graph.modifiers_page) goto modifiers;
    kui_heading("Active Keyframe");
    if (key && kui_props_begin("akey")) {
        float t = key->time * a->t.fps, v = key->value;
        float t_in = t, v_in = v;
        kui_prop_label("Frame", NULL);
        bool ct = igDragFloat("##kframe", &t, 0.1f, 0, 0, "%.2f", 0);
        ed_kui_anchor("graph.key_frame");
        bool act = igIsItemActivated(), done = igIsItemDeactivated();
        kui_prop_label("Value", NULL);
        bool cv = igDragFloat("##kvalue", &v, 0.01f, 0, 0, "%.4f", 0);
        ed_kui_anchor("graph.key_value");
        act |= igIsItemActivated(), done |= igIsItemDeactivated();
        if (act && !a->g.depth) ed_anim_begin(a, "Edit keyframe");
        if ((ct || cv) && (t != t_in || v != v_in)) {
            EdKeyOrigVec o = { 0 };
            kly_vec_push(&o, ((EdKeyOrig){ a->sel.active_channel, key->time, key->value }));
            /* only the active key moves */
            EdAnimKeySelVec keep = { 0 };
            kly_vec_foreach(EdAnimKeySel, s, &a->sel.keys) kly_vec_push(&keep, *s);
            ed_anim_transform_keys(a, &o, t / a->t.fps - key->time, v - key->value, 1.0f, 0.0f, false);
            kly_vec_free(&o);
            kly_vec_free(&keep);
        }
        if (done && a->g.depth) ed_anim_end(a);
        kui_props_end();
        /* re-read: the edit may have replaced the key */
        ch = ed_anim_find_channel(ed_anim_current_clip(a), a->sel.active_channel);
        key = NULL;
        if (ch)
            for (uint32_t i = a->sel.keys.len; i-- > 0;)
                if (a->sel.keys.data[i].chan == a->sel.active_channel) {
                    int32_t k = kly_fcurve_find(&ch->curve, a->sel.keys.data[i].time, 1e-4f);
                    if (k >= 0) key = &ch->curve.keys[k];
                    break;
                }
    }
    if (key) {
        if (kui_props_begin("akey2")) {
            kui_prop_readonly("Interpolation", "%s", kly_interp_name((KlyInterp)key->interp));
            kui_prop_readonly("Easing", "%s", kly_easing_name((KlyEasing)key->easing));
            kui_prop_readonly("Left handle", "%s", kly_handle_name((KlyHandleType)key->left_type));
            kui_prop_readonly("Right handle", "%s", kly_handle_name((KlyHandleType)key->right_type));
            kui_prop_readonly("Type", "%s", kly_key_type_name((KlyKeyType)key->type));
            kui_props_end();
        }
    } else {
        kui_text_dim("No active keyframe.");
    }
    if (ch) {
        char label[96];
        ed_anim_channel_label(ch->path, ch->index, label, sizeof label);
        kui_separator();
        kui_text("%s", ch->path);
        kui_text_dim("%s, %s extrapolation", label, kly_extrapolation_name((KlyExtrapolation)ch->curve.extrapolation));
    }
    return;
modifiers:
    if (!ch) {
        kui_text_dim("Click a channel or a key.");
        return;
    }
    uint64_t id = ed_anim_chan_id(ch->path, ch->index);
    kui_text_dim("%s [%u]", ch->path, ch->index);
    igSetNextItemWidth(-FLT_MIN);
    if (igBeginCombo("##addmod", KUI_ICON_PLUS " Add Modifier", 0)) {
        for (int t = 0; t < KLY_FMOD_COUNT; t++) {
            if (igSelectable_Bool(mod_names[t], false, 0, ed_v2(0, 0))) {
                KlyFCurveMod mods[16];
                uint32_t n = KLY_MIN(ch->curve.mod_count, 15u);
                if (n) memcpy(mods, ch->curve.mods, sizeof(KlyFCurveMod) * n);
                mods[n++] = kly_fcurve_mod((KlyFCurveModType)t);
                ed_anim_set_mods(a, id, mods, n);
            }
            char an[64];
            snprintf(an, sizeof an, "graph.add_mod.%s", kly_fcurve_mod_name((KlyFCurveModType)t));
            ed_kui_anchor(an);
        }
        igEndCombo();
    }
    ed_kui_anchor("graph.add_mod");
    ch = ed_anim_find_channel(ed_anim_current_clip(a), id);
    if (!ch) return;
    KlyFCurveMod mods[16];
    uint32_t n = KLY_MIN(ch->curve.mod_count, 16u);
    if (n) memcpy(mods, ch->curve.mods, sizeof(KlyFCurveMod) * n);
    bool changed = false, any_active = false;
    int remove = -1;
    for (uint32_t i = 0; i < n; i++) {
        igPushID_Int((int)i + 100);
        bool muted = (mods[i].flags & KLY_FMOD_MUTED) != 0;
        if (igCheckbox("##mute", &muted)) {
            mods[i].flags = muted ? (mods[i].flags | KLY_FMOD_MUTED) : (mods[i].flags & ~(uint32_t)KLY_FMOD_MUTED);
            changed = true;
        }
        igSameLine(0, 4);
        kui_text("%s", mod_names[mods[i].type < KLY_FMOD_COUNT ? mods[i].type : 0]);
        igSameLine(0, 8);
        char rid[48];
        snprintf(rid, sizeof rid, KUI_ICON_TRASH "##rm%u", i);
        if (igSmallButton(rid)) remove = (int)i;
        char an[48];
        snprintf(an, sizeof an, "graph.mod.%u.remove", i);
        ed_kui_anchor(an);
        changed |= mod_fields(&mods[i], i);
        any_active |= igIsAnyItemActive();
        igPopID();
    }
    if (remove >= 0) {
        memmove(&mods[remove], &mods[remove + 1], sizeof(KlyFCurveMod) * (n - (uint32_t)remove - 1));
        ed_anim_set_mods(a, id, mods, n - 1);
    } else if (changed) {
        if (!a->g.depth) ed_anim_begin(a, "Edit modifier");
        ed_anim_set_mods(a, id, mods, n);
    }
    if (a->g.depth && !igIsAnyItemActive() && strcmp(a->g.label, "Edit modifier") == 0) ed_anim_end(a);
    (void)any_active;
    (void)ed;
}

/* ---- toolbar ---- */

static void toolbar(KlyEditor *ed, EdAnim *a, const KlyClip *c) {
    (void)ed;
    if (igButton("View All", ed_v2(0, 0)) || (igIsWindowHovered(ImGuiHoveredFlags_ChildWindows) && igIsKeyPressed_Bool(ImGuiKey_Home, false)))
        a->graph.fit_pending = true, a->graph.fit_selected = false;
    ed_kui_anchor("graph.view_all");
    igSameLine(0, 4);
    if (igButton("View Selected", ed_v2(0, 0))) a->graph.fit_pending = true, a->graph.fit_selected = true;
    ed_kui_anchor("graph.view_selected");
    igSameLine(0, 8);
    if (igCheckbox("Normalize", &a->graph.normalize)) a->graph.fit_pending = true;
    ed_kui_anchor("graph.normalize");
    igSameLine(0, 8);
    if (kui_icon_button(KUI_ICON_MAGNET, "Snap keys to frames", a->graph.snap)) a->graph.snap = !a->graph.snap;
    igSameLine(0, 12);
    igSetNextItemWidth(130);
    if (igBeginCombo("##interp", "Interpolation", ImGuiComboFlags_HeightLargest)) {
        for (int i = 0; i < KLY_INTERP_COUNT; i++) {
            if (igSelectable_Bool(kly_interp_name((KlyInterp)i), false, 0, ed_v2(0, 0))) ed_anim_set_interp(a, i, -1);
            char an[64];
            snprintf(an, sizeof an, "graph.interp.%s", kly_interp_name((KlyInterp)i));
            ed_kui_anchor(an);
        }
        igEndCombo();
    }
    ed_kui_anchor("graph.interp");
    igSameLine(0, 4);
    igSetNextItemWidth(100);
    if (igBeginCombo("##easing", "Easing", 0)) {
        for (int i = 0; i < KLY_EASE_COUNT; i++) {
            if (igSelectable_Bool(kly_easing_name((KlyEasing)i), false, 0, ed_v2(0, 0))) ed_anim_set_interp(a, -1, i);
            char an[64];
            snprintf(an, sizeof an, "graph.easing.%s", kly_easing_name((KlyEasing)i));
            ed_kui_anchor(an);
        }
        igEndCombo();
    }
    ed_kui_anchor("graph.easing");
    igSameLine(0, 4);
    igSetNextItemWidth(110);
    if (igBeginCombo("##handles", "Handle type", 0)) {
        for (int i = 0; i < KLY_HANDLE_COUNT; i++) {
            igPushStyleColor_U32(ImGuiCol_Text, handle_color((KlyHandleType)i) | 0xff000000u);
            if (igSelectable_Bool(kly_handle_name((KlyHandleType)i), false, 0, ed_v2(0, 0))) ed_anim_set_handle_type(a, -1, (KlyHandleType)i);
            igPopStyleColor(1);
            char an[64];
            snprintf(an, sizeof an, "graph.handle.%s", kly_handle_name((KlyHandleType)i));
            ed_kui_anchor(an);
        }
        igEndCombo();
    }
    ed_kui_anchor("graph.handle");
    /* extrapolation of the active channel (Blender: Channel > Extrapolation Mode) */
    /* (re-read: the buttons above may have replaced the clip) */
    (void)c;
    const KlyChannel *ach = ed_anim_find_channel(ed_anim_current_clip(a), a->sel.active_channel);
    int cur = ach ? ach->curve.extrapolation : -1;
    igSameLine(0, 4);
    igSetNextItemWidth(130);
    char ex[64];
    snprintf(ex, sizeof ex, "%s", cur >= 0 ? kly_extrapolation_name((KlyExtrapolation)cur) : "Extrapolation");
    if (igBeginCombo("##extrap", ex, 0)) {
        for (int x = 0; x < KLY_EXTRAP_COUNT; x++) {
            if (igSelectable_Bool(kly_extrapolation_name((KlyExtrapolation)x), x == cur, 0, ed_v2(0, 0)))
                ed_anim_set_extrapolation(a, a->sel.active_channel, (KlyExtrapolation)x);
            char an[64];
            snprintf(an, sizeof an, "graph.extrap.%s", kly_extrapolation_name((KlyExtrapolation)x));
            ed_kui_anchor(an);
        }
        igEndCombo();
    }
    ed_kui_anchor("graph.extrapolation");
}

/* ---- the curve area ---- */

typedef struct GHit {
    float x, y;
    uint64_t chan;
    float time;
    int side;              /* -1 key, 0 left handle, 1 right handle */
} GHit;

static bool shows_left(const KlyFCurve *c, uint32_t k) { return k > 0 && c->keys[k - 1].interp == KLY_INTERP_BEZIER; }
static bool shows_right(const KlyFCurve *c, uint32_t k) { return k + 1 < c->key_count && c->keys[k].interp == KLY_INTERP_BEZIER; }

void ed_anim_graph_panel(KlyEditor *ed, void *user) {
    (void)user;
    EdAnim *a = ed_anim(ed);
    if (!a) return;
    ed_anim_preview(a);
    toolbar(ed, a, ed_anim_current_clip(a));
    const KlyClip *c = ed_anim_current_clip(a); /* after the toolbar: its edits replace the clip */
    if (!c) {
        kui_text_dim("Select an animated entity, or create a clip in the Animation panel.");
        return;
    }
    EdGraphEdState *g = &a->graph;
    EdCurveView *v = &g->view;
    ImGuiIO *io = igGetIO_Nil();
    ImVec2 origin = igGetCursorScreenPos(), avail = igGetContentRegionAvail();
    float ax = origin.x + LIST_W, aw = KLY_MAX(avail.x - LIST_W - SIDE_W, 60.0f);
    float ay = origin.y + RULER_H, ah = KLY_MAX(avail.y - RULER_H, 40.0f);
    v->y = ay;
    v->h = ah;
    v->tv.x = ax;
    v->tv.w = aw;
    if (g->fit_pending) {
        fit(a, c, g->fit_selected);
        g->fit_pending = false;
    }
    ed_anim_ruler(a, &v->tv, ax, origin.y, aw, RULER_H, "graph.ruler");
    ImDrawList *dl = igGetWindowDrawList();
    /* channel list */
    igSetCursorScreenPos(ed_v2(origin.x, ay));
    if (igBeginChild_Str("graph_channels", ed_v2(LIST_W - 4, ah), 0, 0)) {
        char last_group[96] = "";
        for (uint32_t i = 0; i < c->channels.len; i++) {
            const KlyChannel *ch = &c->channels.data[i];
            uint64_t id = ed_anim_chan_id(ch->path, ch->index);
            char grp[96], label[96];
            ed_anim_channel_group(ch->path, grp, sizeof grp, NULL);
            if (strcmp(grp, last_group) != 0) {
                kui_text_dim("%s", grp);
                snprintf(last_group, sizeof last_group, "%s", grp);
            }
            ed_anim_channel_label(ch->path, ch->index, label, sizeof label);
            igPushID_Int((int)i);
            bool vis = chan_visible(a, id);
            if (igCheckbox("##vis", &vis)) pref(a, id, true)->hidden = !vis;
            char an[ED_ANIM_PATH_MAX + 32];
            snprintf(an, sizeof an, "graph.vis.%s[%u]", ch->path, ch->index);
            ed_kui_anchor(an);
            igSameLine(0, 4);
            ImVec4 col = ed_rgba_v4(chan_color(a, ch));
            float rgb[3] = { col.x, col.y, col.z };
            if (igColorEdit3("##col", rgb, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel))
                pref(a, id, true)->color = ed_v4_rgba(ed_v4(rgb[0], rgb[1], rgb[2], 1.0f));
            igSameLine(0, 4);
            if (igSelectable_Bool(label, a->sel.active_channel == id, 0, ed_v2(0, 0))) a->sel.active_channel = id;
            snprintf(an, sizeof an, "graph.ch.%s[%u]", ch->path, ch->index);
            ed_kui_anchor(an);
            igPopID();
        }
    }
    igEndChild();
    /* curves */
    ImDrawList_PushClipRect(dl, ed_v2(ax, ay), ed_v2(ax + aw, ay + ah), true);
    ImDrawList_AddRectFilled(dl, ed_v2(ax, ay), ed_v2(ax + aw, ay + ah), tc(ed, ED_COL_VIEWPORT_BG), 0, 0);
    ed_anim_time_grid(a, &v->tv, dl, ay, ah);
    /* value grid */
    {
        float span = ah / v->px_per_v, step = powf(10.0f, floorf(log10f(span / 4.0f)));
        if (span / step > 10) step *= 2;
        for (float val = ceilf(v->v0 / step) * step; val <= v->v0 + span; val += step) {
            float y = ed_cv_y(v, val);
            ImDrawList_AddLine(dl, ed_v2(ax, y), ed_v2(ax + aw, y), ed_alpha(tc(ed, ED_COL_BORDER), fabsf(val) < step * 0.01f ? 0.9f : 0.3f), 1.0f);
            char lbl[24];
            snprintf(lbl, sizeof lbl, "%.3g", (double)val);
            ImDrawList_AddText_Vec2(dl, ed_v2(ax + 3, y - 14), tc(ed, ED_COL_TEXT_DIM), lbl, NULL);
        }
    }
    KlyVec(GHit) hits = { 0 };
    for (uint32_t i = 0; i < c->channels.len; i++) {
        const KlyChannel *ch = &c->channels.data[i];
        uint64_t id = ed_anim_chan_id(ch->path, ch->index);
        if (!chan_visible(a, id) || !ch->curve.key_count) continue;
        Norm n = curve_norm(a, &ch->curve);
        ImU32 col = ed_rgba(chan_color(a, ch));
        bool active = id == a->sel.active_channel;
        ImVec2 prev = { 0, 0 };
        for (float x = ax; x <= ax + aw + 2.0f; x += 2.0f) {
            float t = ed_tv_t(&v->tv, x);
            ImVec2 p = ed_v2(x, ed_cv_y(v, nv(n, kly_fcurve_eval(&ch->curve, t))));
            if (x > ax) ImDrawList_AddLine(dl, prev, p, active ? col : ed_alpha(col, 0.75f), active ? 2.0f : 1.4f);
            prev = p;
        }
        for (uint32_t k = 0; k < ch->curve.key_count; k++) {
            const KlyKeyframe *key = &ch->curve.keys[k];
            float kx = ed_tv_x(&v->tv, key->time), ky = ed_cv_y(v, nv(n, key->value));
            bool sel = ed_anim_key_selected(a, id, key->time);
            int frame = ed_anim_frame_of(a, key->time);
            char an[ED_ANIM_PATH_MAX + 32];
            if (sel) {
                for (int side = 0; side < 2; side++) {
                    if (side == 0 ? !shows_left(&ch->curve, k) : !shows_right(&ch->curve, k)) continue;
                    float ht = side == 0 ? key->left_time : key->right_time, hv = side == 0 ? key->left_value : key->right_value;
                    KlyHandleType hty = (KlyHandleType)(side == 0 ? key->left_type : key->right_type);
                    float hx = ed_tv_x(&v->tv, ht), hy = ed_cv_y(v, nv(n, hv));
                    ImDrawList_AddLine(dl, ed_v2(kx, ky), ed_v2(hx, hy), handle_color(hty), 1.5f);
                    ImDrawList_AddCircleFilled(dl, ed_v2(hx, hy), PT_R, handle_color(hty), 12);
                    ImDrawList_AddCircle(dl, ed_v2(hx, hy), PT_R, 0xffffffffu, 12, 1.0f);
                    snprintf(an, sizeof an, "graph.h%c.%s[%u]@%d", side == 0 ? 'l' : 'r', ch->path, ch->index, frame);
                    ed_kui_anchor_rect(an, hx - PT_R, hy - PT_R, PT_R * 2, PT_R * 2);
                    kly_vec_push(&hits, ((GHit){ hx, hy, id, key->time, side }));
                }
            }
            ImDrawList_AddRectFilled(dl, ed_v2(kx - PT_R, ky - PT_R), ed_v2(kx + PT_R, ky + PT_R),
                                     sel ? tc(ed, ED_COL_ACCENT_HOVER) : 0xff101010u, 1.0f, 0);
            ImDrawList_AddRect(dl, ed_v2(kx - PT_R, ky - PT_R), ed_v2(kx + PT_R, ky + PT_R), sel ? 0xffffffffu : col, 1.0f, 1.2f, 0);
            snprintf(an, sizeof an, "graph.key.%s[%u]@%d", ch->path, ch->index, frame);
            ed_kui_anchor_rect(an, kx - PT_R, ky - PT_R, PT_R * 2, PT_R * 2);
            kly_vec_push(&hits, ((GHit){ kx, ky, id, key->time, -1 }));
        }
    }
    ed_anim_cursor_line(a, &v->tv, dl, ay, ah);
    /* interaction */
    igSetCursorScreenPos(ed_v2(ax, ay));
    igInvisibleButton("##grapharea", ed_v2(aw, ah), ImGuiButtonFlags_MouseButtonLeft);
    ed_kui_anchor("graph.area");
    bool hovered = igIsItemHovered(0);
    ImVec2 m = igGetMousePos();
    EdKeyDragState *dr = &g->drag;
    if (igIsItemActivated()) {
        dr->sx = m.x, dr->sy = m.y;
        dr->add = io->KeyShift;
        const GHit *best = NULL;
        float bd = PT_R + 3.0f;
        /* handles first (they sit on top of keys) */
        for (int pass = 0; pass < 2 && !best; pass++)
            kly_vec_foreach(GHit, h, &hits) {
                if ((pass == 0) != (h->side >= 0)) continue;
                float d = fmaxf(fabsf(h->x - m.x), fabsf(h->y - m.y));
                if (d <= bd) bd = d, best = h;
            }
        if (best && best->side >= 0) {
            dr->mode = ED_DRAG_HANDLE;
            dr->handle_chan = best->chan;
            dr->handle_key = best->time;
            dr->handle_side = best->side;
            a->sel.active_channel = best->chan;
        } else if (best) {
            bool sel = ed_anim_key_selected(a, best->chan, best->time);
            if (!sel || dr->add) ed_anim_select_key(a, best->chan, best->time, dr->add, dr->add && sel);
            a->sel.active_channel = best->chan;
            dr->mode = ED_DRAG_MOVE;
            dr->grab_t = ed_tv_t(&v->tv, m.x);
            dr->grab_v = ed_cv_v(v, m.y);
            ed_anim_selected_origins(a, &dr->orig);
        } else {
            dr->mode = ED_DRAG_BOX;
        }
    }
    if (igIsItemActive() && dr->mode != ED_DRAG_NONE) {
        bool moved = fabsf(m.x - dr->sx) > 3.0f || fabsf(m.y - dr->sy) > 3.0f;
        if (dr->mode == ED_DRAG_MOVE && moved) {
            if (!a->g.depth) ed_anim_begin(a, "Move keyframes");
            ed_anim_gesture_restore(a);
            float dt = ed_tv_t(&v->tv, m.x) - dr->grab_t, dvn = ed_cv_v(v, m.y) - dr->grab_v;
            if (g->snap) dt = ed_anim_snap_time(a, dt);
            /* per channel: a normalized view scales the value delta */
            EdKeyOrigVec part = { 0 };
            const KlyClip *now = ed_anim_current_clip(a);
            for (uint32_t i = 0; i < dr->orig.len; i++) {
                uint64_t chan = dr->orig.data[i].chan;
                bool first = true;
                for (uint32_t j = 0; j < i; j++) first &= dr->orig.data[j].chan != chan;
                if (!first) continue;
                kly_vec_clear(&part);
                kly_vec_foreach(EdKeyOrig, o, &dr->orig) if (o->chan == chan) kly_vec_push(&part, *o);
                const KlyChannel *ch = ed_anim_find_channel(now, chan);
                Norm n = ch ? curve_norm(a, &ch->curve) : (Norm){ 0, 1 };
                ed_anim_transform_keys(a, &part, dt, dvn * n.half, 1.0f, 0.0f, g->snap);
                now = ed_anim_current_clip(a);
            }
            kly_vec_free(&part);
        } else if (dr->mode == ED_DRAG_HANDLE && moved) {
            if (!a->g.depth) ed_anim_begin(a, "Move handle");
            ed_anim_gesture_restore(a);
            const KlyChannel *ch = ed_anim_find_channel(ed_anim_current_clip(a), dr->handle_chan);
            int32_t k = ch ? kly_fcurve_find(&ch->curve, dr->handle_key, 1e-4f) : -1;
            if (k >= 0) {
                Norm n = curve_norm(a, &ch->curve);
                KlyHandleType ht = (KlyHandleType)(dr->handle_side == 0 ? ch->curve.keys[k].left_type : ch->curve.keys[k].right_type);
                float t = ed_tv_t(&v->tv, m.x), val = dn(n, ed_cv_v(v, m.y));
                char *path = kly_strdup(ch->path);
                uint32_t index = ch->index;
                KlyClipEdit *e = ed_anim_edit_open(a);
                if (e) kly_clip_edit_set_handle(e, path, index, dr->handle_key, dr->handle_side, ht, t, val);
                ed_anim_edit_close(a, e);
                kly_free(path);
            }
        } else if (dr->mode == ED_DRAG_BOX && moved) {
            ImDrawList_AddRectFilled(dl, ed_v2(fminf(dr->sx, m.x), fminf(dr->sy, m.y)), ed_v2(fmaxf(dr->sx, m.x), fmaxf(dr->sy, m.y)),
                                     ed_alpha(tc(ed, ED_COL_ACCENT), 0.15f), 0, 0);
            ImDrawList_AddRect(dl, ed_v2(fminf(dr->sx, m.x), fminf(dr->sy, m.y)), ed_v2(fmaxf(dr->sx, m.x), fmaxf(dr->sy, m.y)),
                               tc(ed, ED_COL_ACCENT), 0, 1.0f, 0);
        }
    }
    if (igIsItemDeactivated() && dr->mode != ED_DRAG_NONE) {
        if (dr->mode == ED_DRAG_MOVE || dr->mode == ED_DRAG_HANDLE) {
            if (a->g.depth) ed_anim_end(a);
        } else if (dr->mode == ED_DRAG_BOX) {
            float x0 = fminf(dr->sx, m.x), x1 = fmaxf(dr->sx, m.x), y0 = fminf(dr->sy, m.y), y1 = fmaxf(dr->sy, m.y);
            if (!dr->add) ed_anim_select_clear(a);
            if (x1 - x0 >= 3.0f || y1 - y0 >= 3.0f) {
                kly_vec_foreach(GHit, h, &hits) if (h->side < 0 && h->x >= x0 && h->x <= x1 && h->y >= y0 && h->y <= y1) {
                    ed_anim_select_key(a, h->chan, h->time, true, false);
                    a->sel.active_channel = h->chan;
                }
            }
        }
        dr->mode = ED_DRAG_NONE;
    }
    if (hovered) {
        if (io->MouseWheel != 0.0f && io->KeyCtrl) {
            float val = ed_cv_v(v, m.y);
            v->px_per_v = KLY_CLAMP(v->px_per_v * powf(1.15f, io->MouseWheel), 1e-3f, 1e6f);
            v->v0 = val - (v->y + v->h - m.y) / v->px_per_v;
        } else {
            ed_anim_time_view_input(&v->tv, true);
        }
        if (igIsMouseDragging(ImGuiMouseButton_Middle, 0.0f)) v->v0 += io->MouseDelta.y / v->px_per_v;
        if (igIsKeyPressed_Bool(ImGuiKey_X, false)) ed_anim_delete_keys(a); /* Delete: edit.delete */
    }
    if (igIsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) a->keys_focus_frame = ed->frame_index;
    ImDrawList_PopClipRect(dl);
    /* sidebar */
    igSetCursorScreenPos(ed_v2(ax + aw + 4, origin.y));
    if (igBeginChild_Str("graph_side", ed_v2(SIDE_W - 4, avail.y), 0, 0)) sidebar(ed, a, ed_anim_current_clip(a));
    igEndChild();
    kly_vec_free(&hits);
}
