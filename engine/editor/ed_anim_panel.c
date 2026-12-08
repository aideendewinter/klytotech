/* Klytotech editor — the Animation panel and the animation commands.
 *
 * The panel is the hub of the animation tools: the clip picker for the
 * selected entity (its player's clip, its model's imported clips, project
 * clips), New clip / Make editable, the transport (start, previous frame,
 * play / pause, next frame, end, loop, the cursor in frames and seconds,
 * project fps, preview range), pose-mode tools and onion skinning. The
 * Events lists the clip's events (add at the cursor; time, name, payload
 * and value; delete), each change one undo step. The Shape Keys panel
 * lists the entity's morph targets with sliders.
 *
 * Commands: anim.insert_keys (I: the selected bones in pose mode, else the
 * selected — or all — channels of the clip at the cursor), anim.play
 * (Alt+A), anim.pose_mode, anim.auto_key, anim.new_clip,
 * anim.make_editable, view.animation / view.dope_sheet / view.graph_editor. */
#include "ed_anim.h"
#include "ed_imgui.h"
#include "kly/ecs.h"

#include <float.h>
#include <math.h>
#include <stdio.h>

uint64_t ed_anim_make_editable(EdAnim *a);
uint64_t ed_anim_new_clip(EdAnim *a, const char *name);

/* ---- commands ---- */

static bool cmd_insert(KlyEditor *ed, void *u) {
    (void)u;
    EdAnim *a = ed_anim(ed);
    if (!a) return false;
    if (a->pose_mode && a->sel.bones.len) return kly_editor_anim_key_selected_bones(ed, "all");
    const KlyClip *c = ed_anim_current_clip(a);
    if (!c) return false;
    EdAnimIdVec chans = { 0 };
    kly_vec_foreach(uint64_t, s, &a->sel.channels) if (ed_anim_find_channel(c, *s)) kly_vec_push(&chans, *s);
    if (!chans.len)
        kly_vec_foreach(KlyChannel, ch, &c->channels) kly_vec_push(&chans, ed_anim_chan_id(ch->path, ch->index));
    bool ok = ed_anim_insert_on_channels(a, &chans);
    kly_vec_free(&chans);
    return ok;
}
static bool cmd_play(KlyEditor *ed, void *u) {
    (void)u;
    EdAnim *a = ed_anim(ed);
    if (!a) return false;
    a->t.playing = !a->t.playing;
    return true;
}
static bool cmd_pose(KlyEditor *ed, void *u) {
    (void)u;
    EdAnim *a = ed_anim(ed);
    if (!a) return false;
    a->pose_mode = !a->pose_mode;
    return true;
}
static bool cmd_autokey(KlyEditor *ed, void *u) {
    (void)u;
    EdAnim *a = ed_anim(ed);
    if (!a) return false;
    a->auto_key = !a->auto_key;
    return true;
}
static bool cmd_new_clip(KlyEditor *ed, void *u) {
    (void)u;
    EdAnim *a = ed_anim(ed);
    return a && ed_anim_new_clip(a, a->new_name) != 0;
}
static bool cmd_make_editable(KlyEditor *ed, void *u) {
    (void)u;
    EdAnim *a = ed_anim(ed);
    return a && ed_anim_make_editable(a) != 0;
}
static bool cmd_panel(KlyEditor *ed, void *u) {
    EdPanel *p = ed_find_panel(ed, (const char *)u);
    if (!p) return false;
    p->open = !p->open;
    if (p->open) p->focus = 3;
    return true;
}

static void reg(KlyEditor *ed, const char *name, const char *label, const char *menu, const char *shortcut, EdCommandFn fn,
                void *user, int key, uint32_t mods) {
    EdCommand c = { 0 };
    snprintf(c.name, sizeof c.name, "%s", name);
    snprintf(c.label, sizeof c.label, "%s", label);
    snprintf(c.menu, sizeof c.menu, "%s", menu ? menu : "");
    snprintf(c.shortcut, sizeof c.shortcut, "%s", shortcut ? shortcut : "");
    c.fn = fn;
    c.user = user;
    c.key = key;
    c.mods = mods;
    ed_register_command(ed, &c);
}

void ed_anim_commands(KlyEditor *ed);
void ed_anim_camera_commands(KlyEditor *ed);
static bool cmd_new_spline(KlyEditor *ed, void *u) {
    (void)u;
    EdAnim *a = ed_anim(ed);
    return a && kly_editor_spline_new(ed, a->spl.new_name[0] ? a->spl.new_name : "spline") != 0;
}
static bool cmd_new_timeline(KlyEditor *ed, void *u) {
    (void)u;
    EdAnim *a = ed_anim(ed);
    return a && kly_editor_timeline_create(ed, a->tl.new_name[0] ? a->tl.new_name : "cutscene", a->tl.new_director,
                                           !a->tl.new_no_autoplay) != 0;
}
/* X deletes the picked spline point, as Del does, while the viewport or the
 * Splines panel has focus (the Dope Sheet, Graph Editor and Timeline take X
 * for their own selections). */
static bool cmd_spline_delete(KlyEditor *ed, void *u) {
    (void)u;
    if (strcmp(ed->focused_panel, "Viewport") != 0 && strcmp(ed->focused_panel, "Splines") != 0) return false;
    return ed_anim_spline_delete_focused(ed);
}
static bool cmd_new_graph(KlyEditor *ed, void *u) {
    (void)u;
    return kly_editor_anim_graph_new(ed, NULL);
}

void ed_anim_commands(KlyEditor *ed) {
    reg(ed, "anim.insert_keys", KUI_ICON_PLUS "  Insert Keyframes", "Tools", "I", cmd_insert, NULL, ImGuiKey_I, 0);
    reg(ed, "anim.play", KUI_ICON_PLAY "  Play / Pause Animation", "Tools", "Alt+A", cmd_play, NULL, ImGuiKey_A, ImGuiMod_Alt);
    reg(ed, "anim.pose_mode", "Pose Mode", "Tools", NULL, cmd_pose, NULL, 0, 0);
    reg(ed, "anim.auto_key", "Auto-Key", "Tools", NULL, cmd_autokey, NULL, 0, 0);
    reg(ed, "anim.new_clip", "New Animation Clip", "Tools", NULL, cmd_new_clip, NULL, 0, 0);
    reg(ed, "anim.make_editable", "Make Clip Editable", "Tools", NULL, cmd_make_editable, NULL, 0, 0);
    reg(ed, "view.animation", "Animation", NULL, NULL, cmd_panel, (void *)"Animation", 0, 0);
    reg(ed, "view.dope_sheet", "Dope Sheet", NULL, NULL, cmd_panel, (void *)"Dope Sheet", 0, 0);
    reg(ed, "view.graph_editor", "Graph Editor", NULL, NULL, cmd_panel, (void *)"Graph Editor", 0, 0);
    reg(ed, "view.shape_keys", "Shape Keys", NULL, NULL, cmd_panel, (void *)"Shape Keys", 0, 0);
    reg(ed, "view.timeline", "Timeline", NULL, NULL, cmd_panel, (void *)"Timeline", 0, 0);
    reg(ed, "view.anim_graphs", "Anim Graphs", NULL, NULL, cmd_panel, (void *)"Anim Graphs", 0, 0);
    reg(ed, "view.cameras", "Cameras", NULL, NULL, cmd_panel, (void *)"Cameras", 0, 0);
    reg(ed, "view.splines", "Splines", NULL, NULL, cmd_panel, (void *)"Splines", 0, 0);
    reg(ed, "anim.new_spline", "New Spline", "Tools", NULL, cmd_new_spline, NULL, 0, 0);
    reg(ed, "anim.new_timeline", "New Timeline", "Tools", NULL, cmd_new_timeline, NULL, 0, 0);
    reg(ed, "anim.new_graph", "New Animation Graph", "Tools", NULL, cmd_new_graph, NULL, 0, 0);
    reg(ed, "anim.delete_spline_point", "Delete Spline Point", NULL, "X", cmd_spline_delete, NULL, ImGuiKey_X, 0);
    reg(ed, "view.rig_setup", "Rig Setup", NULL, NULL, cmd_panel, (void *)"Rig Setup", 0, 0);
    ed_anim_camera_commands(ed);
}

/* ---- panel ---- */

static const char *kind_name(KlyEditorAnimClipKind k) {
    switch (k) {
    case KLY_EDITOR_CLIP_PLAYER: return "player";
    case KLY_EDITOR_CLIP_IMPORTED: return "imported";
    default: return "project";
    }
}

static void clip_section(KlyEditor *ed, EdAnim *a) {
    KlyEntity e = a->entity;
    const char *en = e ? kly_entity_name(ed->ecs, e) : NULL;
    kui_heading(e ? (en && en[0] ? en : "Entity") : "No entity selected");
    uint32_t n = kly_editor_anim_clip_count(ed);
    const KlyClip *cur = ed_anim_current_clip(a);
    char preview[128];
    snprintf(preview, sizeof preview, "%s", cur ? (cur->name && cur->name[0] ? cur->name : "(unnamed)") : "No clip");
    igAlignTextToFramePadding();
    kui_text_dim("Clip");
    igSameLine(0, 8);
    igSetNextItemWidth(-FLT_MIN);
    if (igBeginCombo("##clip", preview, 0)) {
        for (uint32_t i = 0; i < n; i++) {
            KlyEditorAnimClipInfo info;
            kly_editor_anim_clip_info(ed, i, &info);
            char l[160];
            snprintf(l, sizeof l, "%s%s  (%s%s)##c%u", info.read_only ? KUI_ICON_LOCK " " : "", info.name, kind_name(info.kind),
                     info.has_layer ? ", edited" : "", i);
            if (igSelectable_Bool(l, info.id == a->clip, 0, ed_v2(0, 0))) ed_anim_open(a, info.id);
            char an[160];
            snprintf(an, sizeof an, "anim.clip.%s", info.name);
            ed_kui_anchor(an);
        }
        igEndCombo();
    }
    ed_kui_anchor("anim.clip");
    const KlyClip *src = a->clip ? kly_anim_library_clip_source(a->lib, a->clip) : NULL;
    if (src && (src->flags & KLY_CLIP_READ_ONLY)) {
        kui_text_accent(KUI_ICON_LAYERS " Imported clip: edits go to its override layer");
        const KlyClip *layer = kly_anim_library_clip_layer(a->lib, a->clip);
        uint32_t lk = 0;
        if (layer) kly_vec_foreach(KlyChannel, ch, &layer->channels) lk += ch->curve.key_count + ch->deleted_count;
        kui_text_dim("%u layer edits; ringed keys come from the layer", lk);
        if (kui_button(KUI_ICON_FILE " Make Editable")) ed_anim_make_editable(a);
        ed_kui_anchor("anim.make_editable");
        kui_tooltip("Bake the source and its layer into an independent project clip");
    }
    igSetNextItemWidth(120);
    igInputText("##newname", a->new_name, sizeof a->new_name, 0, NULL, NULL);
    ed_kui_anchor("anim.new_name");
    igSameLine(0, 4);
    if (kui_button(KUI_ICON_PLUS " New Clip")) ed_anim_new_clip(a, a->new_name);
    ed_kui_anchor("anim.new_clip");
}

static void transport(KlyEditor *ed, EdAnim *a) {
    (void)ed;
    float s, e;
    ed_anim_play_range(a, &s, &e);
    float step = 1.0f / a->t.fps;
    if (kui_icon_button("\xef\x81\x88", "Jump to start", false)) ed_anim_set_time(a, s); /* backward-step */
    ed_kui_anchor("anim.start");
    igSameLine(0, 2);
    if (kui_icon_button("\xef\x81\x8a", "Previous frame", false)) ed_anim_set_time(a, ed_anim_snap_time(a, a->t.time - step));
    ed_kui_anchor("anim.prev");
    igSameLine(0, 2);
    if (kui_icon_button(a->t.playing ? KUI_ICON_PAUSE : KUI_ICON_PLAY, a->t.playing ? "Pause (Alt+A)" : "Play (Alt+A)", a->t.playing))
        a->t.playing = !a->t.playing;
    ed_kui_anchor("anim.play");
    igSameLine(0, 2);
    if (kui_icon_button("\xef\x81\x8e", "Next frame", false)) ed_anim_set_time(a, ed_anim_snap_time(a, a->t.time + step));
    ed_kui_anchor("anim.next");
    igSameLine(0, 2);
    if (kui_icon_button(KUI_ICON_STEP, "Jump to end", false)) ed_anim_set_time(a, e);
    ed_kui_anchor("anim.end");
    igSameLine(0, 8);
    igCheckbox("Loop", &a->t.loop);
    ed_kui_anchor("anim.loop");
    if (kui_props_begin("time")) {
        int64_t frame = ed_anim_frame_of(a, a->t.time);
        if (kui_prop_int("Frame", &frame, -100000, 100000, NULL)) ed_anim_set_time(a, (float)frame / a->t.fps);
        ed_kui_anchor("anim.frame");
        kui_prop_readonly("Time", "%.3f s", (double)a->t.time);
        double fps = a->t.fps;
        if (kui_prop_float("Project fps", &fps, 0.1, 1.0, 240.0, NULL)) a->t.fps = (float)KLY_CLAMP(fps, 1.0, 240.0);
        double speed = a->t.speed;
        if (kui_prop_float("Speed", &speed, 0.01, -10.0, 10.0, NULL)) a->t.speed = (float)speed;
        float r[2] = { a->t.range_start * a->t.fps, a->t.range_end * a->t.fps };
        if (kui_prop_vec("Preview range", r, 2, 0.2f, 0, 0, "frames")) {
            a->t.range_start = r[0] / a->t.fps;
            a->t.range_end = r[1] / a->t.fps;
        }
        kui_prop_readonly("Playing", "%.0f - %.0f", (double)(s * a->t.fps), (double)(e * a->t.fps));
        kui_props_end();
    }
}

static void pose_section(KlyEditor *ed, EdAnim *a, EdAnimPreview *p) {
    (void)ed;
    if (kui_icon_button("\xef\x97\x97", "Pose mode: select and pose bones in the viewport", a->pose_mode)) a->pose_mode = !a->pose_mode; /* bone */
    ed_kui_anchor("anim.pose_mode");
    igSameLine(0, 4);
    igPushStyleColor_U32(ImGuiCol_Text, a->auto_key ? ed_rgba(0xe04040ff) : ed_rgba(0x909090ff));
    if (kui_icon_button("\xef\x84\x91", "Auto-key: record edits as keys at the cursor", a->auto_key)) a->auto_key = !a->auto_key; /* circle */
    igPopStyleColor(1);
    ed_kui_anchor("anim.auto_key");
    igSameLine(0, 8);
    if (kui_radio("Octahedral", a->bone_display == ED_BONE_OCTAHEDRAL)) a->bone_display = ED_BONE_OCTAHEDRAL;
    igSameLine(0, 4);
    if (kui_radio("Stick", a->bone_display == ED_BONE_STICK)) a->bone_display = ED_BONE_STICK;
    if (kui_radio("Local", a->space == ED_SPACE_LOCAL)) a->space = ED_SPACE_LOCAL;
    ed_kui_anchor("anim.space.local");
    igSameLine(0, 4);
    if (kui_radio("Parent", a->space == ED_SPACE_PARENT)) a->space = ED_SPACE_PARENT;
    ed_kui_anchor("anim.space.parent");
    igSameLine(0, 4);
    if (kui_radio("World", a->space == ED_SPACE_WORLD)) a->space = ED_SPACE_WORLD;
    ed_kui_anchor("anim.space.world");
    igSameLine(0, 12);
    igCheckbox("IK handle", &a->ik_handle);
    ed_kui_anchor("anim.ik");
    igSameLine(0, 4);
    int chain = (int)a->ik_chain;
    igSetNextItemWidth(70);
    if (igInputInt("##chain", &chain, 1, 1, 0)) a->ik_chain = (uint32_t)KLY_CLAMP(chain, 1, 16);
    ed_kui_anchor("anim.ik_chain");
    kui_tooltip("IK chain length (bones, including the active one)");
    if (!p || !p->skel) {
        kui_text_dim("The selected entity has no skeleton.");
    } else {
        const char *active = a->sel.active_bone >= 0 ? kly_skeleton_bone(p->skel, (uint32_t)a->sel.active_bone)->name : "-";
        kui_text_dim("Bones: %u selected, active %s", a->sel.bones.len, active);
    }
    uint32_t unkeyed = ed_anim_unkeyed_count(a);
    if (unkeyed) {
        /* held pose changes: kept while the cursor moves, until keyed */
        kui_text_accent(KUI_ICON_WARNING " %u unkeyed change%s held at every frame", unkeyed, unkeyed == 1 ? "" : "s");
        ed_kui_anchor("anim.unkeyed");
        kui_tooltip("Pose changes not keyed yet stay on the pose while you move the cursor or play. Key them at the "
                    "cursor, or discard them to see the clip as keyed");
        igSameLine(0, 8);
        if (kui_button("Key at Cursor")) ed_anim_key_unkeyed(a);
        ed_kui_anchor("anim.unkeyed.key");
        igSameLine(0, 4);
        if (kui_button("Discard")) ed_anim_overrides_clear(a);
        ed_kui_anchor("anim.unkeyed.discard");
    }
    if (kui_button("Key Loc")) kly_editor_anim_key_selected_bones(ed, "loc");
    ed_kui_anchor("anim.key_loc");
    igSameLine(0, 4);
    if (kui_button("Key Rot")) kly_editor_anim_key_selected_bones(ed, "rot");
    ed_kui_anchor("anim.key_rot");
    igSameLine(0, 4);
    if (kui_button("Key Scale")) kly_editor_anim_key_selected_bones(ed, "scale");
    ed_kui_anchor("anim.key_scale");
    igSameLine(0, 4);
    if (kui_button("Key All")) kly_editor_anim_key_selected_bones(ed, "all");
    ed_kui_anchor("anim.key_all");
    igSameLine(0, 4);
    if (kui_button("Reset Pose") && p && p->skel) {
        /* selected bones (all without a selection) back to rest; with
         * auto-key the rest pose is recorded */
        ed_anim_begin(a, "Reset pose");
        EdAnimBoneVec bones = { 0 };
        for (uint32_t b = 0; b < p->bone_count; b++)
            if (!a->sel.bones.len || ed_anim_bone_selected(a, b)) kly_vec_push(&bones, b);
        kly_vec_foreach(uint32_t, b, &bones) ed_anim_override_bone(a, *b, kly_skeleton_bone(p->skel, *b)->rest);
        if (a->auto_key) ed_anim_key_bones(a, bones.data, bones.len, 7);
        kly_vec_free(&bones);
        ed_anim_end(a);
    }
    ed_kui_anchor("anim.reset_pose");
    igCheckbox("Onion skin", &a->onion);
    ed_kui_anchor("anim.onion");
    igSameLine(0, 8);
    int ob = (int)a->onion_before, oa = (int)a->onion_after, os = (int)a->onion_step;
    igSetNextItemWidth(60);
    if (igInputInt("before##onion", &ob, 1, 1, 0)) a->onion_before = (uint32_t)KLY_CLAMP(ob, 0, 8);
    igSameLine(0, 4);
    igSetNextItemWidth(60);
    if (igInputInt("after##onion", &oa, 1, 1, 0)) a->onion_after = (uint32_t)KLY_CLAMP(oa, 0, 8);
    igSameLine(0, 4);
    igSetNextItemWidth(60);
    if (igInputInt("step##onion", &os, 1, 1, 0)) a->onion_step = (uint32_t)KLY_CLAMP(os, 1, 120);
}

static void shape_keys(KlyEditor *ed, EdAnim *a, EdAnimPreview *p) {
    (void)ed;
    uint32_t n = p && p->rig ? kly_rig_morph_count(p->rig) : 0;
    if (!n) {
        kui_text_dim("No shape keys.");
        return;
    }
    if (!kui_props_begin("shapekeys")) return;
    for (uint32_t m = 0; m < n; m++) {
        const KlyClip *c = ed_anim_current_clip(a); /* keying replaces it */
        const char *name = kly_rig_morph_name(p->rig, m);
        char path[ED_ANIM_PATH_MAX], an[ED_ANIM_PATH_MAX + 32];
        snprintf(path, sizeof path, "morph:%s", name);
        int32_t ci = c ? kly_clip_find_channel(c, path, 0) : -1;
        bool keyed = ci >= 0 && kly_fcurve_find(&c->channels.data[ci].curve, a->t.time, 1e-4f) >= 0;
        kui_prop_label(name, NULL);
        igPushID_Int((int)m);
        ImU32 kc = keyed ? ed_rgba(0xe8c040ff) : ci >= 0 ? ed_rgba(0x60c060ff) : ed_rgba(0x808080ff);
        igPushStyleColor_U32(ImGuiCol_Text, kc);
        if (igSmallButton("\xef\x82\x84")) ed_anim_key_morph(a, m); /* key */
        igPopStyleColor(1);
        snprintf(an, sizeof an, "anim.morph_key.%s", name);
        ed_kui_anchor(an);
        igSameLine(0, 4);
        float w = p->base.morphs[m];
        igSetNextItemWidth(-FLT_MIN);
        bool ch = igSliderFloat("##w", &w, 0.0f, 1.0f, "%.3f", 0);
        snprintf(an, sizeof an, "anim.morph.%s", name);
        ed_kui_anchor(an);
        if (igIsItemActivated() && !a->g.depth) ed_anim_begin(a, "Shape key");
        if (ch) ed_anim_override_morph(a, m, w);
        if (igIsItemDeactivated() && a->g.depth) {
            if (a->auto_key) ed_anim_key_morph(a, m);
            ed_anim_end(a);
        }
        igPopID();
    }
    kui_props_end();
}

/* The clip's events: add at the cursor, then time, name, payload and value
 * per event (each change one undo step, when the field is left), delete. */
static void events_section(KlyEditor *ed, EdAnim *a) {
    const KlyClip *c = ed_anim_current_clip(a);
    static char new_name[64] = "event";
    kui_text_accent("Events");
    igSetNextItemWidth(140);
    igInputText("##evname", new_name, sizeof new_name, 0, NULL, NULL);
    ed_kui_anchor("anim.event.new_name");
    igSameLine(0, 4);
    igBeginDisabled(!new_name[0] || !a->entity);
    if (kui_button(KUI_ICON_PLUS " Add Event")) {
        if (kly_editor_anim_add_event(ed, -1.0f, new_name, NULL, 0.0f) < 0) ed_toast(ed, "No clip to add the event to");
    }
    igEndDisabled();
    ed_kui_anchor("anim.event.add");
    kui_tooltip("An event at the cursor; scripts and graphs see it when the clip plays past it");
    if (!c || !c->events.len) {
        kui_text_dim("No events in this clip.");
        return;
    }
    static char buf_name[64], buf_payload[128];
    static int32_t buf_for = -1;
    static uint64_t buf_clip;
    if (!igBeginTable("anim_events", 5, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg, ed_v2(0, 0), 0)) return;
    igTableSetupColumn("Time", 0, 0.8f, 0);
    igTableSetupColumn("Name", 0, 1.4f, 0);
    igTableSetupColumn("Payload", 0, 1.2f, 0);
    igTableSetupColumn("Value", 0, 0.8f, 0);
    igTableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 24, 0);
    igTableHeadersRow();
    int32_t remove = -1;
    for (uint32_t i = 0; i < c->events.len; i++) {
        const KlyClipEvent ev = c->events.data[i];
        bool own = ed_anim_event_editable(a, i);
        char an[64];
        igPushID_Int((int)i);
        igTableNextRow(0, 0);
        igBeginDisabled(!own);
        igTableSetColumnIndex(0);
        static float drag_t, drag_v;
        static int32_t drag_t_row = -1, drag_v_row = -1;
        float t = drag_t_row == (int32_t)i ? drag_t : ev.time;
        igSetNextItemWidth(-FLT_MIN);
        igDragFloat("##t", &t, 0.01f, 0.0f, 0.0f, "%.3f s", 0);
        snprintf(an, sizeof an, "anim.event.%u.time", i);
        ed_kui_anchor(an);
        bool done_t = igIsItemDeactivatedAfterEdit();
        if (igIsItemActive()) drag_t = t, drag_t_row = (int32_t)i;
        else if (drag_t_row == (int32_t)i && !done_t) drag_t_row = -1;
        igTableSetColumnIndex(1);
        if (buf_for != (int32_t)i || buf_clip != a->clip) {
            if (!igIsAnyItemActive() || buf_for < 0) {
                snprintf(buf_name, sizeof buf_name, "%s", ev.name ? ev.name : "");
                snprintf(buf_payload, sizeof buf_payload, "%s", ev.payload ? ev.payload : "");
                buf_for = (int32_t)i;
                buf_clip = a->clip;
            }
        }
        char name[64], payload[128];
        snprintf(name, sizeof name, "%s", buf_for == (int32_t)i ? buf_name : (ev.name ? ev.name : ""));
        snprintf(payload, sizeof payload, "%s", buf_for == (int32_t)i ? buf_payload : (ev.payload ? ev.payload : ""));
        igSetNextItemWidth(-FLT_MIN);
        if (igInputText("##n", name, sizeof name, 0, NULL, NULL)) {
            snprintf(buf_name, sizeof buf_name, "%s", name);
            snprintf(buf_payload, sizeof buf_payload, "%s", payload);
            buf_for = (int32_t)i;
        }
        snprintf(an, sizeof an, "anim.event.%u.name", i);
        ed_kui_anchor(an);
        bool done_n = igIsItemDeactivatedAfterEdit();
        igTableSetColumnIndex(2);
        igSetNextItemWidth(-FLT_MIN);
        if (igInputText("##p", payload, sizeof payload, 0, NULL, NULL)) {
            snprintf(buf_name, sizeof buf_name, "%s", name);
            snprintf(buf_payload, sizeof buf_payload, "%s", payload);
            buf_for = (int32_t)i;
        }
        snprintf(an, sizeof an, "anim.event.%u.payload", i);
        ed_kui_anchor(an);
        bool done_p = igIsItemDeactivatedAfterEdit();
        igTableSetColumnIndex(3);
        float v = drag_v_row == (int32_t)i ? drag_v : ev.value;
        igSetNextItemWidth(-FLT_MIN);
        igDragFloat("##v", &v, 0.01f, 0.0f, 0.0f, "%.3f", 0);
        snprintf(an, sizeof an, "anim.event.%u.value", i);
        ed_kui_anchor(an);
        bool done_v = igIsItemDeactivatedAfterEdit();
        if (igIsItemActive()) drag_v = v, drag_v_row = (int32_t)i;
        else if (drag_v_row == (int32_t)i && !done_v) drag_v_row = -1;
        igEndDisabled();
        igTableSetColumnIndex(4);
        igBeginDisabled(!own);
        if (igSmallButton(KUI_ICON_TRASH)) remove = (int32_t)i;
        igEndDisabled();
        snprintf(an, sizeof an, "anim.event.%u.delete", i);
        ed_kui_anchor(an);
        if (!own && igIsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) igSetTooltip("The imported clip's own event (read-only)");
        igPopID();
        if (done_t || done_n || done_p || done_v) {
            float nt = done_t ? KLY_MAX(t, 0.0f) : ev.time, nv = done_v ? v : ev.value;
            drag_t_row = drag_v_row = -1;
            const char *nn = done_n && name[0] ? name : (ev.name ? ev.name : "");
            const char *np = done_p ? payload : ev.payload;
            char keep_name[64], keep_payload[128];
            snprintf(keep_name, sizeof keep_name, "%s", nn);
            snprintf(keep_payload, sizeof keep_payload, "%s", np ? np : "");
            kly_editor_anim_set_event(ed, i, nt, keep_name, keep_payload, nv);
            buf_for = -1;
            break; /* the list changed */
        }
    }
    igEndTable();
    if (remove >= 0) {
        kly_editor_anim_remove_event(ed, (uint32_t)remove);
        buf_for = -1;
    }
}

void ed_anim_panel(KlyEditor *ed, void *user) {
    (void)user;
    EdAnim *a = ed_anim(ed);
    if (!a) return;
    EdAnimPreview *p = ed_anim_preview(a);
    clip_section(ed, a);
    kui_separator();
    transport(ed, a);
    kui_separator();
    pose_section(ed, a, p);
    if (a->status[0]) kui_text_dim("%s", a->status);
    kui_separator();
    events_section(ed, a); /* below the pose tools, which are used more */
}

void ed_anim_shapes_panel(KlyEditor *ed, void *user) {
    (void)user;
    EdAnim *a = ed_anim(ed);
    if (!a) return;
    EdAnimPreview *p = ed_anim_preview(a);
    kui_text_dim("Weights at the cursor; the key icon records one (yellow: keyed here).");
    shape_keys(ed, a, p);
}
