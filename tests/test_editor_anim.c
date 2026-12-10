/* The editor's animation tools, driven headlessly through UI anchors:
 * the dope sheet (insert, move, scale, box select, delete, copy and
 * mirrored paste), the graph editor (handle drags with Blender's handle
 * rules, interpolation, extrapolation, modifiers), pose mode on the jac
 * example's greeter (bone picking, IK drag with auto-key, gizmo rotate),
 * editing its imported wave clip through an override layer that survives a
 * re-import and a reopen, Make editable, the inspector's key-this-field,
 * shape keys and onion skins. Every edit is undone and redone. */
#include "editor/ed_anim.h"
#include "fixtures/asset_fixtures.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/anim_graph.h"
#include "kly/camera.h"
#include "kly/editor_ext.h"
#include "kly/editor_undo.h"
#include "kly/graph.h"
#include "kly/physics.h"
#include "kly/terrain.h"
#include "kly/timeline.h"
#include "kly/world.h"
#include "test_editor_util.h"

#include <math.h>

#define GREETER_GUID 0x4a41430000000500ull

/* ---- helpers ---- */

static bool find(EdT *t, const char *name, KlyEditorRect *r) {
    if (kly_editor_ui_find(t->ed, name, r)) return true;
    fprintf(stderr, "    (no UI anchor '%s')\n", name);
    return false;
}

static void center(KlyEditorRect r, float *x, float *y) {
    *x = r.x + r.w * 0.5f;
    *y = r.y + r.h * 0.5f;
}

/* Clicks an anchor and lets the UI settle (an action taken on the
 * release frame changes the layout below it on the next one). */
static bool click(EdT *t, const char *name) {
    bool ok = edt_click(t, name, false);
    edt_frames(t, 3);
    return ok;
}

/* Opens a combo (by its anchor) and picks an item (by its anchor). */
static bool pick(EdT *t, const char *combo, const char *item) {
    if (!click(t, combo)) return false;
    edt_frames(t, 2); /* past the popup's hidden first frame (auto-fit) */
    return click(t, item);
}

static void key_down(EdT *t, KlyKey k, bool down) {
    KlyEvent e = { .type = down ? KLY_EVENT_KEY_DOWN : KLY_EVENT_KEY_UP };
    e.key.key = k;
    e.key.mods = down && k == KLY_KEY_LCTRL ? KLY_MOD_CTRL : 0;
    kly_editor_feed(t->ed, &e);
}

static int32_t key_index(const KlyClip *c, const char *path, uint32_t index, float time) {
    int32_t ci = c ? kly_clip_find_channel(c, path, index) : -1;
    return ci < 0 ? -1 : kly_fcurve_find(&c->channels.data[ci].curve, time, 1e-3f);
}

static const KlyKeyframe *key_at(const KlyClip *c, const char *path, uint32_t index, float time) {
    int32_t k = key_index(c, path, index, time);
    return k < 0 ? NULL : &c->channels.data[kly_clip_find_channel(c, path, index)].curve.keys[k];
}

static uint32_t key_count(const KlyClip *c, const char *path, uint32_t index) {
    int32_t ci = c ? kly_clip_find_channel(c, path, index) : -1;
    return ci < 0 ? 0 : c->channels.data[ci].curve.key_count;
}

static float px_per_frame(EdT *t, bool graph) {
    EdAnim *a = ed_anim(t->ed);
    return (graph ? a->graph.view.tv.px_per_s : a->dope.tv.px_per_s) / a->t.fps;
}

static void open_panels(EdT *t, const char *a, const char *b) {
    if (a) kly_editor_show_panel(t->ed, a, true);
    edt_frames(t, 4);
    if (b) kly_editor_show_panel(t->ed, b, true);
    edt_frames(t, 4);
}

/* A fresh project with one entity in the origin zone, selected. */
static KlyEntity simple_project(EdT *t, const char *name) {
    KLY_CHECK(kly_editor_new_project(t->ed, name, t->dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEntity e = kly_editor_create_entity(t->ed, "Mover", kly_v3(8, 1, 8));
    kly_editor_select(t->ed, e);
    edt_frames(t, 2);
    return e;
}

/* ---- the jac example ---- */

static void copy_tree(const char *src, const char *dst) {
    kly_fs_mkdirs(dst);
    KlyPathList names = { 0 };
    if (!kly_fs_list(src, &names)) return;
    kly_vec_foreach(char *, n, &names) {
        if (strcmp(*n, ".klyto") == 0) continue;
        KlyStrBuf s = { 0 }, d = { 0 };
        kly_path_join(&s, src, *n);
        kly_path_join(&d, dst, *n);
        if (kly_fs_is_dir(kly_sb_cstr(&s))) {
            copy_tree(kly_sb_cstr(&s), kly_sb_cstr(&d));
        } else {
            size_t size;
            char *data = kly_fs_read(kly_sb_cstr(&s), &size);
            if (data) kly_fs_write(kly_sb_cstr(&d), data, size);
            kly_free(data);
        }
        kly_sb_free(&s);
        kly_sb_free(&d);
    }
    kly_fs_list_free(&names);
}

static void jac_root(EdT *t, char *root, size_t cap) {
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    KlyStr repo = kly_path_dirname(tests);
    char src[512];
    snprintf(src, sizeof src, "%.*s%sexamples/jac", (int)repo.len, repo.ptr, repo.len ? "/" : "");
    snprintf(root, cap, "%s/jac", t->dir);
    copy_tree(src, root);
}

/* Opens the example in the hall, the greeter selected and in view. */
static KlyEntity open_jac(EdT *t, const char *root) {
    KLY_CHECK(kly_editor_open_project(t->ed, root));
    kly_editor_assets_wait(t->ed);
    KLY_CHECK(kly_editor_set_active_zone(t->ed, "Main", kly_iv3(0, 0, 0)));
    edt_frames(t, 2);
    KlyEntity g = kly_entity_by_guid(kly_editor_ecs(t->ed), GREETER_GUID);
    kly_editor_select(t->ed, g);
    t->ed->vp.cam.pos = kly_v3(14.4f, 1.3f, 16.6f);
    t->ed->vp.cam.yaw = 0.0f;
    t->ed->vp.cam.pitch = 0.0f;
    edt_frames(t, 3);
    return g;
}

static uint64_t greeter_model(void) { return kly_hash_cstr("kit/greeter.gltf") | 1u; }

/* ---- tests ---- */

KLY_TEST(editor_anim_dope_sheet_keys_via_ui) {
    EdT t;
    edt_init(&t, "anim_dope", 1600, 1400, true);
    KlyEntity e = simple_project(&t, "Dope");
    open_panels(&t, "Animation", NULL);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    /* New clip from the Animation panel: assigned to a new player */
    KLY_REQUIRE(click(&t, "anim.new_clip"));
    uint64_t clip = kly_editor_anim_current_clip(t.ed);
    KLY_REQUIRE(clip != 0);
    KLY_REQUIRE(kly_get(ecs, e, KlyAnimPlayer) != NULL);
    KLY_EXPECT(kly_get(ecs, e, KlyAnimPlayer)->clip == clip);
    /* key the position from the inspector at frames 0 and 10 */
    open_panels(&t, "Inspector", NULL);
    KLY_REQUIRE(click(&t, "inspector.key.KlyTransform.pos"));
    KLY_EXPECT_EQ_INT(ed_anim_field_state(t.ed, e, "KlyTransform", "pos"), 2);
    kly_editor_anim_set_frame(t.ed, 10);
    kly_get_mut(ecs, e, KlyTransform)->pos.x = 12.0f;
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(ed_anim_field_state(t.ed, e, "KlyTransform", "pos"), 1);
    KLY_REQUIRE(click(&t, "inspector.key.KlyTransform.pos"));
    const KlyClip *c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT_EQ_INT(key_count(c, "loc", 0), 2);
    KLY_EXPECT_NEAR(key_at(c, "loc", 0, 10.0f / 30.0f)->value, 12.0, 1e-5);
    /* the preview moves the entity's drawing, never its ECS transform */
    kly_get_mut(ecs, e, KlyTransform)->pos.x = 8.0f;
    kly_editor_anim_set_frame(t.ed, 5);
    edt_frames(&t, 2);
    KlyTransform pv = *kly_get(ecs, e, KlyTransform);
    KLY_EXPECT(ed_anim_preview_transform(t.ed, e, &pv));
    KLY_EXPECT(pv.pos.x > 8.5f && pv.pos.x < 11.5f);
    KLY_EXPECT_NEAR(kly_get(ecs, e, KlyTransform)->pos.x, 8.0, 0);
    open_panels(&t, "Dope Sheet", NULL); /* shares the bottom dock with the Animation panel */
    KlyEditorRect k10;
    KLY_REQUIRE(find(&t, "dope.key.loc[0]@10", &k10));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "dope.key.loc[0]@0", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "dope.skey@10", NULL));
    edt_shot(&t, "anim_dope_sheet");
    /* select the key at 10 and drag it to 20: snapped to the frame */
    float x, y;
    center(k10, &x, &y);
    edt_drag_xy(&t, x, y, x + 10.3f * px_per_frame(&t, false), y);
    c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT(key_index(c, "loc", 0, 20.0f / 30.0f) >= 0);
    KLY_EXPECT(key_index(c, "loc", 0, 10.0f / 30.0f) < 0);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "dope.key.loc[0]@20", NULL));
    KLY_EXPECT(kly_editor_anim_selected_keys(t.ed, NULL, 0) == 1);
    /* one undo step for the whole drag */
    KLY_REQUIRE(kly_editor_undo(t.ed));
    edt_frames(&t, 2);
    c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT(key_index(c, "loc", 0, 10.0f / 30.0f) >= 0);
    KLY_EXPECT(key_index(c, "loc", 0, 20.0f / 30.0f) < 0);
    KLY_REQUIRE(kly_editor_redo(t.ed));
    edt_frames(&t, 2);
    c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT(key_index(c, "loc", 0, 20.0f / 30.0f) >= 0);
    /* delete the selected key with the toolbar */
    KLY_REQUIRE(click(&t, "dope.key.loc[0]@20"));
    KLY_REQUIRE(click(&t, "dope.delete"));
    c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT_EQ_INT(key_count(c, "loc", 0), 1);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT_EQ_INT(key_count(c, "loc", 0), 2);
    KLY_REQUIRE(kly_editor_redo(t.ed));
    KLY_REQUIRE(kly_editor_undo(t.ed));
    edt_frames(&t, 2);
    /* insert at frame 30 on every channel (nothing selected: all of them) */
    kly_editor_anim_select_none(t.ed);
    kly_vec_clear(&ed_anim(t.ed)->sel.channels);
    kly_editor_anim_set_frame(t.ed, 30);
    edt_frames(&t, 2);
    KLY_REQUIRE(click(&t, "dope.insert"));
    c = kly_editor_anim_clip(t.ed);
    for (uint32_t i = 0; i < 3; i++) KLY_EXPECT(key_index(c, "loc", i, 1.0f) >= 0);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT(key_index(kly_editor_anim_clip(t.ed), "loc", 1, 1.0f) < 0);
    KLY_REQUIRE(kly_editor_redo(t.ed));
    edt_frames(&t, 2);
    /* box select the whole loc[0] row (from empty space before frame 0) */
    KlyEditorRect k0, k30;
    KLY_REQUIRE(find(&t, "dope.key.loc[0]@0", &k0) && find(&t, "dope.key.loc[0]@30", &k30));
    edt_drag_xy(&t, k0.x - 12, k0.y - 3, k30.x + k30.w + 8, k0.y + k0.h + 3);
    KLY_EXPECT_EQ_INT(kly_editor_anim_selected_keys(t.ed, NULL, 0), 3);
    /* scale the selection's times x2 around the cursor at 0 (scale mode) */
    kly_editor_anim_set_frame(t.ed, 0);
    KLY_REQUIRE(click(&t, "dope.scale_mode"));
    KLY_REQUIRE(find(&t, "dope.key.loc[0]@20", &k10));
    center(k10, &x, &y);
    edt_drag_xy(&t, x, y, x + 20.0f * px_per_frame(&t, false), y);
    c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT(key_index(c, "loc", 0, 40.0f / 30.0f) >= 0);
    KLY_EXPECT(key_index(c, "loc", 0, 60.0f / 30.0f) >= 0);
    KLY_EXPECT(key_index(c, "loc", 0, 0.0f) >= 0);
    KLY_EXPECT(key_index(c, "loc", 1, 1.0f) >= 0); /* not selected: unchanged */
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT(key_index(kly_editor_anim_clip(t.ed), "loc", 0, 20.0f / 30.0f) >= 0);
    KLY_REQUIRE(kly_editor_redo(t.ed));
    KLY_REQUIRE(click(&t, "dope.scale_mode"));
    /* keyframe types colour the diamonds */
    kly_editor_anim_select_key(t.ed, "loc", 0, 0.0f, false);
    KLY_EXPECT(kly_editor_anim_set_key_type(t.ed, KLY_KEY_BREAKDOWN));
    KLY_EXPECT_EQ_INT(key_at(kly_editor_anim_clip(t.ed), "loc", 0, 0.0f)->type, KLY_KEY_BREAKDOWN);
    edt_frames(&t, 2);
    edt_shot(&t, "anim_dope_sheet_types");
    /* everything undoes back to no clip and no player */
    for (int i = 0; i < 40 && kly_editor_undo(t.ed); i++) {
    }
    edt_frames(&t, 2);
    KLY_EXPECT(kly_get(ecs, e, KlyAnimPlayer) == NULL);
    KLY_EXPECT(kly_editor_anim_current_clip(t.ed) == 0);
    for (int i = 0; i < 40 && kly_editor_redo(t.ed); i++) {
    }
    edt_frames(&t, 2);
    c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT(c && key_at(c, "loc", 0, 0.0f) && key_at(c, "loc", 0, 0.0f)->type == KLY_KEY_BREAKDOWN);
    /* save writes the clip */
    KLY_EXPECT(kly_editor_save(t.ed));
    char p[700];
    snprintf(p, sizeof p, "%s/assets/anim/clip.kanim", kly_editor_project_root(t.ed));
    KLY_EXPECT(kly_fs_exists(p));
    edt_fini(&t);
}

KLY_TEST(editor_anim_graph_editor_handles_and_modifiers) {
    EdT t;
    edt_init(&t, "anim_graph", 1600, 1400, true);
    simple_project(&t, "Graph");
    KLY_REQUIRE(kly_editor_anim_new_clip(t.ed, "bounce"));
    kly_editor_anim_set_frame(t.ed, 0);
    KLY_REQUIRE(kly_editor_anim_insert_key(t.ed, "loc", 1, 0.0f));
    kly_editor_anim_set_frame(t.ed, 15);
    KLY_REQUIRE(kly_editor_anim_insert_key(t.ed, "loc", 1, 2.0f));
    kly_editor_anim_set_frame(t.ed, 30);
    KLY_REQUIRE(kly_editor_anim_insert_key(t.ed, "loc", 1, 0.0f));
    open_panels(&t, "Graph Editor", NULL);
    KLY_REQUIRE(click(&t, "graph.view_all"));
    float mid = 0.5f;
    /* select the middle key: its handles appear */
    KLY_REQUIRE(click(&t, "graph.key.loc[1]@15"));
    edt_frames(&t, 2);
    KlyEditorRect hr;
    KLY_REQUIRE(find(&t, "graph.hr.loc[1]@15", &hr));
    const KlyKeyframe *k = key_at(kly_editor_anim_clip(t.ed), "loc", 1, mid);
    KLY_REQUIRE(k);
    KLY_EXPECT_EQ_INT(k->right_type, KLY_HANDLE_AUTO_CLAMPED);
    edt_shot(&t, "anim_graph_editor");
    /* auto-clamped: dragging one handle makes both aligned, colinear */
    float x, y;
    center(hr, &x, &y);
    edt_drag_xy(&t, x, y, x + 10, y - 30);
    k = key_at(kly_editor_anim_clip(t.ed), "loc", 1, mid);
    KLY_EXPECT_EQ_INT(k->right_type, KLY_HANDLE_ALIGNED);
    KLY_EXPECT_EQ_INT(k->left_type, KLY_HANDLE_ALIGNED);
    KLY_EXPECT(k->right_value > 2.0f + 1e-3f);
    float rx = k->right_time - k->time, ry = k->right_value - k->value;
    float lx = k->left_time - k->time, ly = k->left_value - k->value;
    KLY_EXPECT_NEAR(rx * ly - ry * lx, 0.0, 1e-4); /* opposite directions on one line */
    KLY_EXPECT(lx < 0 && ly < 0);
    edt_shot(&t, "anim_graph_aligned");
    KLY_REQUIRE(kly_editor_undo(t.ed));
    k = key_at(kly_editor_anim_clip(t.ed), "loc", 1, mid);
    KLY_EXPECT_EQ_INT(k->right_type, KLY_HANDLE_AUTO_CLAMPED);
    KLY_EXPECT_NEAR(k->right_value, 2.0, 1e-4); /* auto-clamped at a peak: flat */
    KLY_REQUIRE(kly_editor_redo(t.ed));
    /* vector: the dragged side becomes free, the other stays vector */
    KLY_REQUIRE(pick(&t, "graph.handle", "graph.handle.vector"));
    k = key_at(kly_editor_anim_clip(t.ed), "loc", 1, mid);
    KLY_EXPECT_EQ_INT(k->left_type, KLY_HANDLE_VECTOR);
    KLY_EXPECT_EQ_INT(k->right_type, KLY_HANDLE_VECTOR);
    float vl_t = k->left_time, vl_v = k->left_value;
    KLY_REQUIRE(find(&t, "graph.hr.loc[1]@15", &hr));
    center(hr, &x, &y);
    edt_drag_xy(&t, x, y, x + 6, y - 25);
    k = key_at(kly_editor_anim_clip(t.ed), "loc", 1, mid);
    KLY_EXPECT_EQ_INT(k->right_type, KLY_HANDLE_FREE);
    KLY_EXPECT_EQ_INT(k->left_type, KLY_HANDLE_VECTOR);
    KLY_EXPECT_NEAR(k->left_time, vl_t, 1e-5);
    KLY_EXPECT_NEAR(k->left_value, vl_v, 1e-5);
    /* free: only the dragged handle moves */
    float fr_t = k->right_time, fr_v = k->right_value;
    KLY_REQUIRE(pick(&t, "graph.handle", "graph.handle.free"));
    k = key_at(kly_editor_anim_clip(t.ed), "loc", 1, mid);
    float fl_t = k->left_time, fl_v = k->left_value;
    KlyEditorRect hl;
    KLY_REQUIRE(find(&t, "graph.hl.loc[1]@15", &hl));
    center(hl, &x, &y);
    edt_drag_xy(&t, x, y, x - 8, y + 20);
    k = key_at(kly_editor_anim_clip(t.ed), "loc", 1, mid);
    KLY_EXPECT_EQ_INT(k->left_type, KLY_HANDLE_FREE);
    KLY_EXPECT(fabsf(k->left_value - fl_v) > 1e-3f || fabsf(k->left_time - fl_t) > 1e-3f);
    KLY_EXPECT_NEAR(k->right_time, fr_t, 1e-5);
    KLY_EXPECT_NEAR(k->right_value, fr_v, 1e-5);
    /* undo all three handle drags and both type changes */
    for (int i = 0; i < 5; i++) KLY_EXPECT(kly_editor_undo(t.ed));
    k = key_at(kly_editor_anim_clip(t.ed), "loc", 1, mid);
    KLY_EXPECT_EQ_INT(k->left_type, KLY_HANDLE_AUTO_CLAMPED);
    KLY_EXPECT_EQ_INT(k->right_type, KLY_HANDLE_AUTO_CLAMPED);
    /* interpolation and easing on the selected key */
    KLY_REQUIRE(pick(&t, "graph.interp", "graph.interp.linear"));
    KLY_EXPECT_EQ_INT(key_at(kly_editor_anim_clip(t.ed), "loc", 1, mid)->interp, KLY_INTERP_LINEAR);
    const KlyClip *c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c->channels.data[kly_clip_find_channel(c, "loc", 1)].curve, 0.75f), 1.0, 1e-4);
    KLY_REQUIRE(pick(&t, "graph.interp", "graph.interp.back"));
    KLY_REQUIRE(pick(&t, "graph.easing", "graph.easing.out"));
    k = key_at(kly_editor_anim_clip(t.ed), "loc", 1, mid);
    KLY_EXPECT_EQ_INT(k->interp, KLY_INTERP_BACK);
    KLY_EXPECT_EQ_INT(k->easing, KLY_EASE_OUT);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(key_at(kly_editor_anim_clip(t.ed), "loc", 1, mid)->easing, KLY_EASE_AUTO);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(key_at(kly_editor_anim_clip(t.ed), "loc", 1, mid)->interp, KLY_INTERP_LINEAR);
    KLY_REQUIRE(kly_editor_redo(t.ed));
    KLY_REQUIRE(kly_editor_redo(t.ed));
    /* drag the key itself in time and value */
    KlyEditorRect kr;
    KLY_REQUIRE(find(&t, "graph.key.loc[1]@15", &kr));
    center(kr, &x, &y);
    edt_drag_xy(&t, x, y, x + 3.0f * px_per_frame(&t, true), y + 20);
    c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT(key_index(c, "loc", 1, 18.0f / 30.0f) >= 0);
    KLY_EXPECT(key_at(c, "loc", 1, 18.0f / 30.0f)->value < 2.0f);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT(key_index(kly_editor_anim_clip(t.ed), "loc", 1, mid) >= 0);
    /* extrapolation and modifiers on the active channel */
    KLY_REQUIRE(pick(&t, "graph.extrapolation", "graph.extrap.cyclic"));
    c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT_EQ_INT(c->channels.data[kly_clip_find_channel(c, "loc", 1)].curve.extrapolation, KLY_EXTRAP_CYCLIC);
    KLY_REQUIRE(click(&t, "graph.tab.modifiers"));
    edt_shot(&t, "debug_mods");
    KLY_REQUIRE(pick(&t, "graph.add_mod", "graph.add_mod.noise"));
    c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT_EQ_INT(c->channels.data[kly_clip_find_channel(c, "loc", 1)].curve.mod_count, 1);
    KLY_EXPECT_EQ_INT(c->channels.data[kly_clip_find_channel(c, "loc", 1)].curve.mods[0].type, KLY_FMOD_NOISE);
    edt_frames(&t, 2);
    edt_shot(&t, "anim_graph_modifier");
    /* a parameter drag in the modifier panel is one undo step */
    KlyEditorRect st;
    KLY_REQUIRE(find(&t, "Strength", &st));
    center(st, &x, &y);
    edt_drag_xy(&t, x, y, x + 40, y);
    c = kly_editor_anim_clip(t.ed);
    float strength = c->channels.data[kly_clip_find_channel(c, "loc", 1)].curve.mods[0].noise.strength;
    KLY_EXPECT(strength > 1.0f + 1e-3f);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT_NEAR(c->channels.data[kly_clip_find_channel(c, "loc", 1)].curve.mods[0].noise.strength, 1.0, 1e-5);
    KLY_REQUIRE(click(&t, "graph.mod.0.remove"));
    c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT_EQ_INT(c->channels.data[kly_clip_find_channel(c, "loc", 1)].curve.mod_count, 0);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_REQUIRE(kly_editor_undo(t.ed));
    c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT_EQ_INT(c->channels.data[kly_clip_find_channel(c, "loc", 1)].curve.extrapolation, KLY_EXTRAP_CONSTANT);
    KLY_EXPECT_EQ_INT(c->channels.data[kly_clip_find_channel(c, "loc", 1)].curve.mod_count, 0);
    /* box select every key */
    kly_editor_anim_select_none(t.ed);
    KlyEditorRect area;
    KLY_REQUIRE(find(&t, "graph.area", &area));
    edt_drag_xy(&t, area.x + 4, area.y + 4, area.x + area.w - 4, area.y + area.h - 4);
    KLY_EXPECT_EQ_INT(kly_editor_anim_selected_keys(t.ed, NULL, 0), 3);
    edt_fini(&t);
}

KLY_TEST(editor_anim_pose_mode_ik_drag_auto_key) {
    EdT t;
    edt_init(&t, "anim_pose", 1600, 1400, true);
    char root[700];
    jac_root(&t, root, sizeof root);
    KlyEntity g = open_jac(&t, root);
    KLY_REQUIRE_OR_GOTO(g, done);
    open_panels(&t, "Animation", NULL);
    KLY_REQUIRE_OR_GOTO(click(&t, "anim.new_clip"), done);
    uint64_t clip = kly_editor_anim_current_clip(t.ed);
    /* the greeter runs an animation graph: the clip is opened for editing, no player is added */
    KLY_REQUIRE_OR_GOTO(clip && kly_get(kly_editor_ecs(t.ed), g, KlyAnimPlayer) == NULL, done);
    KLY_REQUIRE_OR_GOTO(click(&t, "anim.pose_mode"), done);
    KLY_REQUIRE_OR_GOTO(click(&t, "anim.auto_key"), done);
    KLY_EXPECT(kly_editor_anim_pose_mode(t.ed));
    edt_frames(&t, 2);
    /* click the forearm in the viewport */
    KLY_REQUIRE_OR_GOTO(click(&t, "pose.bone.Forearm"), done);
    KLY_REQUIRE_OR_GOTO(kly_editor_anim_active_bone(t.ed) != NULL, done);
    KLY_EXPECT_STR(kly_editor_anim_active_bone(t.ed), "Forearm");
    edt_frames(&t, 2);
    edt_shot(&t, "anim_pose_selected");
    KlyMat4 fore0;
    KLY_REQUIRE_OR_GOTO(kly_editor_anim_bone_model(t.ed, "Forearm", &fore0), done);
    /* drag the IK handle (the forearm's tip) up: shoulder and forearm bend */
    KlyEditorRect h;
    KLY_REQUIRE_OR_GOTO(find(&t, "pose.ik_handle", &h), done);
    float x, y;
    center(h, &x, &y);
    edt_drag_xy(&t, x, y, x - 40, y - 110);
    edt_frames(&t, 2);
    const KlyClip *c = kly_editor_anim_clip(t.ed);
    KLY_REQUIRE_OR_GOTO(c, done);
    KLY_EXPECT_EQ_INT(key_count(c, "bone:Forearm.rot", 3), 1);
    KLY_EXPECT_EQ_INT(key_count(c, "bone:Shoulder.rot", 3), 1);
    KLY_EXPECT_EQ_INT(key_count(c, "bone:Hips.rot", 0), 0); /* chain of two */
    KlyMat4 fore1;
    KLY_REQUIRE_OR_GOTO(kly_editor_anim_bone_model(t.ed, "Forearm", &fore1), done);
    KLY_EXPECT(fore1.m[13] > fore0.m[13] + 0.05f); /* the elbow went up */
    const KlyKeyframe *sk = key_at(c, "bone:Shoulder.rot", 2, 0.0f);
    KLY_EXPECT(sk && fabsf(sk->value) > 0.05f);
    edt_shot(&t, "anim_pose_ik");
    /* one undo step: no keys, rest pose */
    KLY_REQUIRE_OR_GOTO(kly_editor_undo(t.ed), done);
    edt_frames(&t, 2);
    c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT_EQ_INT(key_count(c, "bone:Forearm.rot", 3), 0);
    KLY_REQUIRE_OR_GOTO(kly_editor_anim_bone_model(t.ed, "Forearm", &fore1), done);
    KLY_EXPECT_NEAR(fore1.m[13], fore0.m[13], 1e-4);
    KLY_REQUIRE_OR_GOTO(kly_editor_redo(t.ed), done);
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(key_count(kly_editor_anim_clip(t.ed), "bone:Forearm.rot", 3), 1);
    /* rotate gizmo at frame 10: one rotation key on the forearm */
    kly_editor_anim_set_frame(t.ed, 10);
    KLY_REQUIRE_OR_GOTO(kly_editor_run_command(t.ed, "tools.rotate"), done);
    edt_frames(&t, 2);
    KlyEditorRect gz;
    KLY_REQUIRE_OR_GOTO(find(&t, "pose.gizmo.z", &gz), done);
    center(gz, &x, &y);
    edt_drag_xy(&t, x, y, x + 60, y);
    c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT_EQ_INT(key_count(c, "bone:Forearm.rot", 3), 2);
    KLY_EXPECT_EQ_INT(key_count(c, "bone:Shoulder.rot", 3), 1);
    KLY_EXPECT_EQ_INT(key_count(c, "bone:Forearm.loc", 0), 0); /* only what was transformed */
    KLY_REQUIRE_OR_GOTO(kly_editor_undo(t.ed), done);
    KLY_EXPECT_EQ_INT(key_count(kly_editor_anim_clip(t.ed), "bone:Forearm.rot", 3), 1);
    /* insert keys for the selected bones from the panel */
    KLY_REQUIRE_OR_GOTO(click(&t, "anim.key_loc"), done);
    KLY_EXPECT_EQ_INT(key_count(kly_editor_anim_clip(t.ed), "bone:Forearm.loc", 0), 1);
    KLY_REQUIRE_OR_GOTO(kly_editor_undo(t.ed), done);
    KLY_EXPECT_EQ_INT(key_count(kly_editor_anim_clip(t.ed), "bone:Forearm.loc", 0), 0);
    /* the stick display */
    KLY_REQUIRE_OR_GOTO(click(&t, "Stick"), done);
    edt_frames(&t, 2);
    edt_shot(&t, "anim_pose_sticks");
done:
    edt_fini(&t);
}

/* Replaces the forearm sampler's interpolation in the example's glTF. */
static bool edit_greeter(const char *root) {
    char p[800];
    snprintf(p, sizeof p, "%s/assets/kit/greeter.gltf", root);
    size_t n;
    char *text = kly_fs_read(p, &n);
    if (!text) return false;
    KlyStrBuf out = { 0 };
    const char *at = strstr(text, "\"interpolation\": \"LINEAR\"");
    bool ok = at != NULL;
    if (ok) {
        kly_sb_append(&out, (KlyStr){ text, (size_t)(at - text) });
        kly_sb_append_c(&out, "\"interpolation\": \"STEP\"");
        kly_sb_append_c(&out, at + strlen("\"interpolation\": \"LINEAR\""));
        ok = kly_fs_write(p, out.data, out.len);
    }
    kly_sb_free(&out);
    kly_free(text);
    return ok;
}

KLY_TEST(editor_anim_imported_clip_override_layer) {
    EdT t;
    edt_init(&t, "anim_layer", 1600, 1400, true);
    char root[700];
    jac_root(&t, root, sizeof root);
    KlyEntity g = open_jac(&t, root);
    KLY_REQUIRE(g);
    open_panels(&t, "Animation", "Dope Sheet");
    uint64_t wave = kly_anim_model_clip_id(greeter_model(), 0);
    KLY_REQUIRE(kly_editor_anim_current_clip(t.ed) == wave); /* the player's clip */
    KlyAnimLibrary *lib = kly_editor_anim_library(t.ed);
    KLY_REQUIRE(kly_anim_library_clip_source(lib, wave) != NULL);
    KLY_EXPECT(kly_anim_library_clip_source(lib, wave)->flags & KLY_CLIP_READ_ONLY);
    KLY_EXPECT(kly_editor_anim_layer(t.ed) == NULL);
    KLY_EXPECT(!kly_editor_anim_key_in_layer(t.ed, "bone:Shoulder.rot", 2, 1.0f));
    /* drag the shoulder's peak (1 s = frame 30) to frame 36 */
    KlyEditorRect k;
    KLY_REQUIRE(find(&t, "dope.key.bone:Shoulder.rot[2]@30", &k));
    float x, y;
    center(k, &x, &y);
    edt_drag_xy(&t, x, y, x + 6.0f * px_per_frame(&t, false), y);
    const KlyClip *c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT(key_index(c, "bone:Shoulder.rot", 2, 1.2f) >= 0);
    KLY_EXPECT(key_index(c, "bone:Shoulder.rot", 2, 1.0f) < 0);
    /* the source is untouched; the layer holds the move */
    const KlyClip *src = kly_anim_library_clip_source(lib, wave);
    KLY_EXPECT(key_index(src, "bone:Shoulder.rot", 2, 1.0f) >= 0);
    const KlyClip *layer = kly_editor_anim_layer(t.ed);
    KLY_REQUIRE(layer != NULL);
    KLY_EXPECT(layer->source == wave);
    KLY_EXPECT(kly_editor_anim_key_in_layer(t.ed, "bone:Shoulder.rot", 2, 1.2f));
    KLY_EXPECT(!kly_editor_anim_key_in_layer(t.ed, "bone:Shoulder.rot", 2, 0.0f));
    edt_frames(&t, 2);
    edt_shot(&t, "anim_layer_keys");
    /* undo and redo through the layer */
    KLY_REQUIRE(kly_editor_undo(t.ed));
    c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT(key_index(c, "bone:Shoulder.rot", 2, 1.0f) >= 0);
    KLY_EXPECT(key_index(c, "bone:Shoulder.rot", 2, 1.2f) < 0);
    KLY_REQUIRE(kly_editor_redo(t.ed));
    /* the layer is written beside the project's clips */
    KLY_REQUIRE(kly_editor_save(t.ed));
    EdAnimDoc *doc = ed_anim_doc(ed_anim(t.ed), wave);
    KLY_REQUIRE(doc && doc->layer);
    KLY_EXPECT(kly_fs_exists(doc->path));
    KLY_EXPECT(strstr(doc->path, "assets/anim/overrides/") != NULL);
    /* re-import a changed source: the forearm becomes stepped, the edit stays */
    KLY_REQUIRE(edit_greeter(root));
    KLY_REQUIRE(kly_editor_asset_reimport(t.ed, greeter_model()));
    kly_editor_assets_wait(t.ed);
    edt_frames(&t, 3);
    c = kly_editor_anim_clip(t.ed);
    KLY_REQUIRE(c);
    KLY_EXPECT_EQ_INT(c->channels.data[kly_clip_find_channel(c, "bone:Forearm.rot", 2)].curve.keys[0].interp, KLY_INTERP_CONSTANT);
    KLY_EXPECT(key_index(c, "bone:Shoulder.rot", 2, 1.2f) >= 0);
    KLY_EXPECT(key_index(c, "bone:Shoulder.rot", 2, 1.0f) < 0);
    /* and a reopened project loads the layer from disk */
    kly_editor_close_project(t.ed);
    g = open_jac(&t, root);
    c = kly_editor_anim_clip(t.ed);
    KLY_REQUIRE(c);
    KLY_EXPECT(key_index(c, "bone:Shoulder.rot", 2, 1.2f) >= 0);
    KLY_EXPECT(kly_editor_anim_key_in_layer(t.ed, "bone:Shoulder.rot", 2, 1.2f));
    /* make editable: an independent project clip (the greeter's graph would play it) */
    open_panels(&t, "Animation", NULL);
    KLY_REQUIRE(click(&t, "anim.make_editable"));
    uint64_t baked = kly_editor_anim_current_clip(t.ed);
    KLY_EXPECT(baked != 0 && baked != wave);
    c = kly_editor_anim_clip(t.ed);
    KLY_REQUIRE(c);
    KLY_EXPECT(!(c->flags & KLY_CLIP_READ_ONLY));
    KLY_EXPECT(c->source == 0);
    KLY_EXPECT(key_index(c, "bone:Shoulder.rot", 2, 1.2f) >= 0);
    KLY_EXPECT(kly_editor_anim_layer(t.ed) == NULL);
    KLY_EXPECT(kly_get(kly_editor_ecs(t.ed), g, KlyAnimPlayer) == NULL); /* its graph drives it */
    /* edits now change the baked clip only */
    kly_editor_anim_set_frame(t.ed, 45);
    KLY_EXPECT(kly_editor_anim_insert_key(t.ed, "bone:Shoulder.rot", 2, 0.3f));
    KLY_EXPECT(key_index(kly_anim_library_clip(lib = kly_editor_anim_library(t.ed), wave), "bone:Shoulder.rot", 2, 1.5f) < 0);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_REQUIRE(kly_editor_undo(t.ed));
    edt_frames(&t, 2);
    KLY_EXPECT(kly_anim_library_clip_source(kly_editor_anim_library(t.ed), wave) != NULL);
    KLY_EXPECT(kly_editor_anim_current_clip(t.ed) == wave);
    KLY_EXPECT(kly_anim_library_clip_source(kly_editor_anim_library(t.ed), baked) == NULL);
    KLY_REQUIRE(kly_editor_redo(t.ed));
    edt_frames(&t, 2);
    KLY_EXPECT(kly_get(kly_editor_ecs(t.ed), g, KlyAnimPlayer) == NULL); /* its graph drives it */
    KLY_EXPECT(kly_editor_save(t.ed));
    char p[800];
    snprintf(p, sizeof p, "%s/assets/anim/wave.kanim", root);
    KLY_EXPECT(kly_fs_exists(p));
    edt_fini(&t);
}

/* Clip events in the Animation panel: Add Event at the cursor, then move,
 * rename and delete them (each an undo step), saved with the clip; an
 * imported clip's added events go to its override layer. */
KLY_TEST(editor_anim_clip_events_add_move_rename_delete) {
    EdT t;
    edt_init(&t, "anim_events", 1600, 1400, true);
    simple_project(&t, "Events");
    open_panels(&t, "Animation", NULL);
    KLY_REQUIRE(kly_editor_anim_new_clip(t.ed, "wave"));
    kly_editor_anim_set_time(t.ed, 0.5f);
    edt_frames(&t, 2);
    KLY_REQUIRE(edt_scroll_to(&t, "anim.event.add"));
    KLY_REQUIRE(click(&t, "anim.event.add")); /* named "event" by default */
    edt_frames(&t, 2);
    const KlyClip *c = kly_editor_anim_clip(t.ed);
    KLY_REQUIRE(c && c->events.len == 1);
    KLY_EXPECT_NEAR(c->events.data[0].time, 0.5, 1e-6);
    KLY_EXPECT_STR(c->events.data[0].name, "event");
    KLY_EXPECT(find(&t, "anim.event.0.name", NULL));
    /* a second one, before it: kept sorted */
    KLY_EXPECT_EQ_INT(kly_editor_anim_add_event(t.ed, 0.25f, "step", "left", 1.0f), 0);
    c = kly_editor_anim_clip(t.ed);
    KLY_REQUIRE(c->events.len == 2);
    KLY_EXPECT_STR(c->events.data[0].name, "step");
    KLY_EXPECT_STR(c->events.data[0].payload, "left");
    /* move and rename the first past the second */
    KLY_EXPECT_EQ_INT(kly_editor_anim_set_event(t.ed, 0, 1.0f, "wave_peak", NULL, 0.5f), 1);
    c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT_STR(c->events.data[1].name, "wave_peak");
    KLY_EXPECT(c->events.data[1].payload == NULL);
    KLY_EXPECT_NEAR(c->events.data[1].value, 0.5, 1e-6);
    KLY_EXPECT_STR(c->events.data[0].name, "event");
    /* delete, undo, redo */
    KLY_EXPECT(kly_editor_anim_remove_event(t.ed, 0));
    KLY_EXPECT_EQ_INT(kly_editor_anim_clip(t.ed)->events.len, 1);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_editor_anim_clip(t.ed)->events.len, 2);
    KLY_REQUIRE(kly_editor_undo(t.ed)); /* the move */
    c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT_STR(c->events.data[0].name, "step");
    KLY_EXPECT_NEAR(c->events.data[0].time, 0.25, 1e-6);
    KLY_REQUIRE(kly_editor_redo(t.ed));
    KLY_REQUIRE(kly_editor_redo(t.ed));
    KLY_EXPECT_EQ_INT(kly_editor_anim_clip(t.ed)->events.len, 1);
    KLY_EXPECT(kly_editor_anim_remove_event(t.ed, 5) == false);
    /* saved in the .kanim */
    KLY_REQUIRE(kly_editor_save(t.ed));
    char p[700];
    snprintf(p, sizeof p, "%s/assets/anim/wave.kanim", kly_editor_project_root(t.ed));
    KlyClip back;
    KLY_REQUIRE(kly_clip_load(p, &back));
    KLY_EXPECT(back.events.len == 1 && !strcmp(back.events.data[0].name, "wave_peak"));
    kly_clip_free(&back);
    edt_frames(&t, 2);
    edt_fini(&t);
}

/* Events of a read-only clip edited through its layer: the source's are
 * kept (and refused), added ones are the layer's and can be changed. */
KLY_TEST(editor_anim_clip_events_in_an_override_layer) {
    KlyClip src;
    kly_clip_init(&src, "imported");
    src.guid = 0x1234;
    src.flags = KLY_CLIP_READ_ONLY;
    kly_clip_add_event(&src, 1.0f, "foot", NULL, 0);
    KlyClip layer;
    kly_clip_layer_init(&layer, &src);
    KlyClipEdit *e = kly_clip_edit_layer(&src, &layer);
    kly_clip_edit_add_event(e, 1.0f, "foot", NULL, 0); /* the same as the source's */
    kly_clip_edit_add_event(e, 0.5f, "wave_peak", NULL, 0.5f);
    const KlyClip *r = kly_clip_edit_result(e);
    KLY_REQUIRE(r->events.len == 3);
    KLY_EXPECT(kly_clip_edit_event_own(e, 0));  /* wave_peak */
    KLY_EXPECT(!kly_clip_edit_event_own(e, 1)); /* the source's foot */
    KLY_EXPECT(kly_clip_edit_event_own(e, 2));  /* the layer's foot */
    KLY_EXPECT(!kly_clip_edit_remove_event(e, 1));
    KLY_EXPECT_EQ_INT(kly_clip_edit_set_event(e, 2, 1.5f, "foot2", NULL, 0), 2);
    KLY_EXPECT(kly_clip_edit_remove_event(e, 0));
    r = kly_clip_edit_result(e);
    KLY_REQUIRE(r->events.len == 2);
    KLY_EXPECT_STR(r->events.data[0].name, "foot");
    KLY_EXPECT_STR(r->events.data[1].name, "foot2");
    KLY_EXPECT_EQ_INT(layer.events.len, 1);
    kly_clip_edit_end(e);
    kly_clip_free(&layer);
    kly_clip_free(&src);
}

KLY_TEST(editor_anim_key_any_field_from_the_inspector) {
    EdT t;
    edt_init(&t, "anim_field", 1600, 1400, true);
    KlyEntity e = simple_project(&t, "Fields");
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KLY_REQUIRE(kly_undo_add_component(kly_editor_undo_stack(t.ed), e, kly_component_lookup(ecs, "KlyEditorProxy"), NULL));
    open_panels(&t, "Inspector", "Dope Sheet");
    KLY_EXPECT(kly_editor_anim_current_clip(t.ed) == 0);
    /* keying a field of an entity with no clip makes one */
    KLY_REQUIRE(click(&t, "inspector.key.KlyEditorProxy.color"));
    uint64_t clip = kly_editor_anim_current_clip(t.ed);
    KLY_REQUIRE(clip != 0);
    const KlyClip *c = kly_editor_anim_clip(t.ed);
    for (uint32_t i = 0; i < 3; i++) KLY_EXPECT(key_index(c, "KlyEditorProxy.color", i, 0.0f) >= 0);
    KLY_EXPECT(kly_get(ecs, e, KlyAnimPlayer) && kly_get(ecs, e, KlyAnimPlayer)->clip == clip);
    KLY_EXPECT_EQ_INT(ed_anim_field_state(t.ed, e, "KlyEditorProxy", "color"), 2);
    edt_frames(&t, 2);
    edt_shot(&t, "anim_inspector_key");
    /* a bool keys as a stepped, discrete channel */
    kly_editor_anim_set_frame(t.ed, 12);
    edt_frames(&t, 2);
    KLY_REQUIRE(click(&t, "inspector.key.KlyEditorProxy.hidden"));
    c = kly_editor_anim_clip(t.ed);
    int32_t ci = kly_clip_find_channel(c, "KlyEditorProxy.hidden", 0);
    KLY_REQUIRE(ci >= 0);
    KLY_EXPECT(c->channels.data[ci].curve.flags & KLY_FCURVE_DISCRETE);
    KLY_EXPECT_EQ_INT(c->channels.data[ci].curve.keys[0].interp, KLY_INTERP_CONSTANT);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "dope.key.KlyEditorProxy.hidden[0]@12", NULL));
    /* the anim player's own speed is a reflected field too */
    KLY_REQUIRE(click(&t, "inspector.key.KlyAnimPlayer.speed"));
    KLY_EXPECT(key_index(kly_editor_anim_clip(t.ed), "KlyAnimPlayer.speed", 0, 12.0f / 30.0f) >= 0);
    /* undo: the speed key, the bool, then the clip and its player */
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_clip_find_channel(kly_editor_anim_clip(t.ed), "KlyAnimPlayer.speed", 0) < 0);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_clip_find_channel(kly_editor_anim_clip(t.ed), "KlyEditorProxy.hidden", 0) < 0);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    edt_frames(&t, 2);
    KLY_EXPECT(kly_get(ecs, e, KlyAnimPlayer) == NULL);
    KLY_EXPECT(kly_editor_anim_current_clip(t.ed) == 0);
    KLY_REQUIRE(kly_editor_redo(t.ed));
    edt_frames(&t, 2);
    KLY_EXPECT(key_index(kly_editor_anim_clip(t.ed), "KlyEditorProxy.color", 1, 0.0f) >= 0);
    edt_fini(&t);
}

/* Bone channels on a symmetric rig: copy the left arm's keys, paste them
 * flipped onto the right arm. */
KLY_TEST(editor_anim_mirrored_paste) {
    EdT t;
    edt_init(&t, "anim_mirror", 1600, 1400, true);
    KlyEntity e = simple_project(&t, "Mirror");
    KlyBoneDesc bones[3] = {
        { .name = "Root", .parent = -1, .rest = kly_transform_identity() },
        { .name = "Arm.L", .parent = 0, .rest = kly_transform_identity() },
        { .name = "Arm.R", .parent = 0, .rest = kly_transform_identity() },
    };
    bones[1].rest.pos = kly_v3(0.3f, 1.4f, 0);
    bones[2].rest.pos = kly_v3(-0.3f, 1.4f, 0);
    uint64_t skel = 0x5e1e7011u;
    kly_anim_library_add_skeleton(kly_editor_anim_library(t.ed), skel, kly_skeleton_create(bones, 3));
    KlyAnimRig rig = { skel, 0 };
    KLY_REQUIRE(kly_undo_add_component(kly_editor_undo_stack(t.ed), e, KLY_ID(KlyAnimRig), &rig));
    KLY_REQUIRE(kly_editor_anim_new_clip(t.ed, "arms"));
    KlyQuat q = kly_quat_axis_angle(kly_v3(0, 0, 1), 0.5f);
    const float qv[4] = { q.x, q.y, q.z, q.w };
    for (uint32_t i = 0; i < 4; i++) KLY_REQUIRE(kly_editor_anim_insert_key(t.ed, "bone:Arm.L.rot", i, qv[i]));
    KLY_REQUIRE(kly_editor_anim_insert_key(t.ed, "bone:Arm.L.loc", 0, 0.2f));
    open_panels(&t, "Dope Sheet", NULL);
    /* the group's diamond selects every key of the bone at that time */
    KLY_REQUIRE(click(&t, "dope.gkey.Arm.L@0"));
    KLY_EXPECT_EQ_INT(kly_editor_anim_selected_keys(t.ed, NULL, 0), 5);
    KLY_REQUIRE(click(&t, "dope.copy"));
    kly_editor_anim_set_frame(t.ed, 10);
    edt_frames(&t, 2);
    KLY_REQUIRE(click(&t, "dope.paste_flipped"));
    const KlyClip *c = kly_editor_anim_clip(t.ed);
    float t10 = 10.0f / 30.0f;
    KLY_REQUIRE(key_at(c, "bone:Arm.R.rot", 2, t10));
    KLY_EXPECT_NEAR(key_at(c, "bone:Arm.R.rot", 0, t10)->value, q.x, 1e-6);
    KLY_EXPECT_NEAR(key_at(c, "bone:Arm.R.rot", 1, t10)->value, -q.y, 1e-6);
    KLY_EXPECT_NEAR(key_at(c, "bone:Arm.R.rot", 2, t10)->value, -q.z, 1e-6);
    KLY_EXPECT_NEAR(key_at(c, "bone:Arm.R.rot", 3, t10)->value, q.w, 1e-6);
    KLY_EXPECT_NEAR(key_at(c, "bone:Arm.R.loc", 0, t10)->value, -0.2, 1e-6);
    KLY_EXPECT(key_index(c, "bone:Arm.L.rot", 2, t10) < 0);
    /* plain paste keeps the side */
    kly_editor_anim_set_frame(t.ed, 20);
    edt_frames(&t, 2);
    KLY_REQUIRE(click(&t, "dope.paste"));
    KLY_EXPECT_NEAR(key_at(kly_editor_anim_clip(t.ed), "bone:Arm.L.rot", 2, 20.0f / 30.0f)->value, q.z, 1e-6);
    edt_shot(&t, "anim_mirror_paste");
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_REQUIRE(kly_editor_undo(t.ed));
    c = kly_editor_anim_clip(t.ed);
    KLY_EXPECT(kly_clip_find_channel(c, "bone:Arm.R.rot", 2) < 0);
    KLY_REQUIRE(kly_editor_redo(t.ed));
    KLY_EXPECT(key_at(kly_editor_anim_clip(t.ed), "bone:Arm.R.rot", 2, t10) != NULL);
    /* lasso (Ctrl + drag) around the right arm group's diamond at frame 10 */
    kly_editor_anim_select_none(t.ed);
    edt_frames(&t, 2);
    KlyEditorRect s10;
    KLY_REQUIRE(find(&t, "dope.gkey.Arm.R@10", &s10));
    float cx, cy;
    center(s10, &cx, &cy);
    key_down(&t, KLY_KEY_LCTRL, true);
    KlyEvent mv = { .type = KLY_EVENT_MOUSE_MOTION };
    mv.motion.x = cx - 12, mv.motion.y = cy - 12;
    kly_editor_feed(t.ed, &mv);
    edt_frames(&t, 1);
    KlyEvent dn = { .type = KLY_EVENT_MOUSE_BUTTON_DOWN };
    dn.button.button = KLY_MOUSE_LEFT, dn.button.x = cx - 12, dn.button.y = cy - 12, dn.button.clicks = 1;
    kly_editor_feed(t.ed, &dn);
    edt_frames(&t, 1);
    const float pts[][2] = { { 12, -12 }, { 12, 12 }, { -12, 12 }, { -12, -11 } };
    for (int i = 0; i < 4; i++) {
        mv.motion.x = cx + pts[i][0], mv.motion.y = cy + pts[i][1];
        kly_editor_feed(t.ed, &mv);
        edt_frames(&t, 1);
    }
    dn.type = KLY_EVENT_MOUSE_BUTTON_UP;
    kly_editor_feed(t.ed, &dn);
    edt_frames(&t, 1);
    key_down(&t, KLY_KEY_LCTRL, false);
    edt_frames(&t, 1);
    KLY_EXPECT_EQ_INT(kly_editor_anim_selected_keys(t.ed, NULL, 0), 5); /* Arm.R's pasted keys */
    edt_fini(&t);
}

KLY_TEST(editor_anim_onion_skins_and_shape_keys) {
    EdT t;
    edt_init(&t, "anim_onion", 1600, 1400, true);
    char root[700];
    jac_root(&t, root, sizeof root);
    KlyEntity g = open_jac(&t, root);
    KLY_REQUIRE(g);
    open_panels(&t, "Animation", NULL);
    KlyEditorRect vp;
    KLY_REQUIRE(find(&t, "viewport.image", &vp));
    kly_editor_anim_set_frame(t.ed, 20); /* the wave is symmetric about frame 30 */
    kly_editor_anim_set_pose_mode(t.ed, true);
    edt_frames(&t, 3);
    uint32_t warm0 = edt_count(&t, vp.x, vp.y, vp.w, vp.h, 0x40e070ff, 40);
    uint32_t cool0 = edt_count(&t, vp.x, vp.y, vp.w, vp.h, 0x4090ffff, 40);
    KLY_REQUIRE(click(&t, "anim.onion"));
    kly_editor_anim_set_onion(t.ed, true, 2, 2, 5);
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(ed_anim(t.ed)->onion_drawn, 4);
    uint32_t warm1 = edt_count(&t, vp.x, vp.y, vp.w, vp.h, 0x40e070ff, 40);
    uint32_t cool1 = edt_count(&t, vp.x, vp.y, vp.w, vp.h, 0x4090ffff, 40);
    if (t.px) {
        fprintf(stderr, "    note: onion pixels: before %u -> %u, after %u -> %u\n", warm0, warm1, cool0, cool1);
        KLY_EXPECT(warm1 > warm0 + 20);
        KLY_EXPECT(cool1 > cool0 + 20);
    }
    edt_shot(&t, "anim_onion_skin");
    kly_editor_anim_set_onion(t.ed, false, 2, 2, 5);
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(ed_anim(t.ed)->onion_drawn, 0);
    /* shape keys: the greeter's smile slider and key button (wave: its layer) */
    open_panels(&t, "Shape Keys", NULL);
    kly_editor_anim_set_frame(t.ed, 5); /* the clip's smile is 0 here */
    edt_frames(&t, 2);
    KlyEditorRect sl;
    KLY_REQUIRE(find(&t, "anim.morph.smile", &sl));
    float x0 = sl.x + 2, y0 = sl.y + sl.h * 0.5f;
    edt_drag_xy(&t, x0, y0, sl.x + sl.w * 0.75f, y0);
    float w = kly_editor_anim_morph(t.ed, "smile");
    KLY_EXPECT(w > 0.5f && w < 0.95f);
    KLY_REQUIRE(click(&t, "anim.morph_key.smile"));
    const KlyClip *c = kly_editor_anim_clip(t.ed);
    const KlyKeyframe *k = key_at(c, "morph:smile", 0, 5.0f / 30.0f);
    KLY_REQUIRE(k != NULL);
    KLY_EXPECT_NEAR(k->value, w, 1e-4);
    KLY_EXPECT(kly_editor_anim_key_in_layer(t.ed, "morph:smile", 0, 5.0f / 30.0f));
    open_panels(&t, "Dope Sheet", NULL);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "dope.key.morph:smile[0]@5", NULL));
    edt_shot(&t, "anim_shape_keys");
    /* undo the key, then the slider */
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT(key_index(kly_editor_anim_clip(t.ed), "morph:smile", 0, 5.0f / 30.0f) < 0);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_anim_morph(t.ed, "smile") < 0.5f);
    KLY_REQUIRE(kly_editor_redo(t.ed));
    KLY_REQUIRE(kly_editor_redo(t.ed));
    KLY_EXPECT(key_index(kly_editor_anim_clip(t.ed), "morph:smile", 0, 5.0f / 30.0f) >= 0);
    /* playback advances the shared cursor and loops */
    kly_editor_anim_set_frame(t.ed, 55);
    kly_editor_anim_play(t.ed, true);
    edt_frames(&t, 20);
    KLY_EXPECT(kly_editor_anim_frame(t.ed) < 55); /* wrapped (the clip ends at 2 s) */
    kly_editor_anim_play(t.ed, false);
    edt_fini(&t);
}

/* ---- timelines, animation graphs, cameras (the jac example's intro) ---- */

#define INTRO_DIRECTOR 5350631499571922435ull
#define INTRO_TIMELINE 17318042719113953329ull

static float tl_px_per_frame(EdT *t) { return ed_anim(t->ed)->tl.tv.px_per_s / ed_anim(t->ed)->t.fps; }

static const KlyTimelineClip *tl_clip(EdT *t, uint32_t track, uint32_t clip) {
    const KlyTimeline *tl = kly_editor_timeline(t->ed);
    if (!tl || track >= tl->tracks.len || clip >= tl->tracks.data[track].clips.len) return NULL;
    return &tl->tracks.data[track].clips.data[clip];
}

KLY_TEST(editor_anim_timeline_editor) {
    EdT t;
    edt_init(&t, "anim_timeline", 1600, 1400, true);
    char root[700];
    jac_root(&t, root, sizeof root);
    open_jac(&t, root);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity dir = kly_entity_by_guid(ecs, INTRO_DIRECTOR);
    KLY_REQUIRE(dir && kly_has(ecs, dir, KlyDirector)); /* the editor keeps directors */
    kly_editor_select(t.ed, dir);
    open_panels(&t, "Timeline", NULL);
    const KlyTimeline *tl = kly_editor_timeline(t.ed);
    KLY_REQUIRE(tl && tl->guid == INTRO_TIMELINE);
    KLY_EXPECT_EQ_INT(tl->tracks.len, 4);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "tl.signal.3.0", NULL));
    edt_shot(&t, "anim_timeline");
    /* move the greeter's wave clip 15 frames later */
    KlyEditorRect r;
    float x, y;
    KLY_REQUIRE(find(&t, "tl.clip.2.0", &r));
    center(r, &x, &y);
    edt_drag_xy(&t, x, y, x + 15.0f * tl_px_per_frame(&t), y);
    KLY_REQUIRE(tl_clip(&t, 2, 0));
    KLY_EXPECT_NEAR(tl_clip(&t, 2, 0)->start, 1.0, 1e-4);
    KLY_EXPECT_NEAR(tl_clip(&t, 2, 0)->duration, 3.0, 1e-4);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT_NEAR(tl_clip(&t, 2, 0)->start, 0.5, 1e-4);
    KLY_REQUIRE(kly_editor_redo(t.ed));
    edt_frames(&t, 2);
    /* trim its end by a second */
    KLY_REQUIRE(find(&t, "tl.clip_end.2.0", &r));
    center(r, &x, &y);
    edt_drag_xy(&t, x, y, x - 30.0f * tl_px_per_frame(&t), y);
    KLY_EXPECT_NEAR(tl_clip(&t, 2, 0)->start, 1.0, 1e-4);
    KLY_EXPECT_NEAR(tl_clip(&t, 2, 0)->duration, 2.0, 1e-3);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT_NEAR(tl_clip(&t, 2, 0)->duration, 3.0, 1e-4);
    KLY_REQUIRE(kly_editor_redo(t.ed));
    /* a new signal track with a signal at the cursor, then delete it */
    kly_editor_anim_set_frame(t.ed, 45);
    KLY_REQUIRE(pick(&t, "tl.add_track", "tl.add_track.signal"));
    tl = kly_editor_timeline(t.ed);
    KLY_REQUIRE(tl->tracks.len == 5);
    KLY_REQUIRE(click(&t, "tl.add_signal"));
    tl = kly_editor_timeline(t.ed);
    KLY_REQUIRE(tl->tracks.data[4].signals.len == 1);
    KLY_EXPECT_NEAR(tl->tracks.data[4].signals.data[0].time, 1.5, 1e-4);
    KLY_REQUIRE(click(&t, "tl.track.4"));
    KLY_REQUIRE(click(&t, "tl.delete"));
    KLY_EXPECT_EQ_INT(kly_editor_timeline(t.ed)->tracks.len, 4);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_editor_timeline(t.ed)->tracks.len, 5);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_editor_timeline(t.ed)->tracks.len, 4);
    /* the camera track at the cursor drives the viewport */
    kly_editor_anim_set_frame(t.ed, 60);
    KLY_REQUIRE(click(&t, "tl.preview_cameras"));
    edt_frames(&t, 2);
    KlyVec3 cam = t.ed->vp.cam.pos;
    /* the dolly at 2 s of a 0..4 s property track: halfway along the spline */
    KLY_EXPECT(cam.x < 20.5f && cam.x > 17.0f);
    KLY_EXPECT(cam.z < 21.5f && cam.z > 17.5f);
    edt_shot(&t, "anim_timeline_camera");
    KLY_REQUIRE(click(&t, "tl.preview_cameras"));
    edt_frames(&t, 2);
    KLY_EXPECT_NEAR(t.ed->vp.cam.pos.z, 16.6, 1e-4); /* back to the free camera */
    /* double-clicking the wave opens it on the greeter at the clip's time */
    KLY_REQUIRE(find(&t, "tl.clip.2.0", &r));
    kly_editor_ui_click(t.ed, r.x + r.w * 0.5f, r.y + r.h * 0.5f, true);
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_selected(t.ed) == kly_entity_by_guid(ecs, GREETER_GUID));
    KLY_EXPECT(kly_editor_anim_current_clip(t.ed) == kly_anim_model_clip_id(greeter_model(), 0));
    KLY_EXPECT_NEAR(kly_editor_anim_time(t.ed), 1.0, 1e-3); /* 2 s - start 1 s */
    /* saving writes the timeline */
    KLY_REQUIRE(kly_editor_save(t.ed));
    char p[800];
    snprintf(p, sizeof p, "%s/assets/cutscenes/intro.ktimeline", root);
    KlyTimeline back;
    KLY_REQUIRE(kly_timeline_load(p, &back));
    KLY_EXPECT_NEAR(back.tracks.data[2].clips.data[0].start, 1.0, 1e-4);
    kly_timeline_free(&back);
    edt_fini(&t);
}

/* New Animation Graph on an animated entity: a clip player (what a dropped
 * skinned glTF gets) gives way to an animator that plays the new graph; an
 * animator that had a graph takes the new one; one undo step each. */
KLY_TEST(editor_anim_new_graph_gives_the_selection_an_animator) {
    EdT t;
    edt_init(&t, "anim_new_graph", 1280, 800, false);
    KlyEntity e = simple_project(&t, "NewGraph");
    KLY_REQUIRE(e);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyUndoStack *undo = kly_editor_undo_stack(t.ed);
    KLY_REQUIRE(kly_undo_add_component(undo, e, KLY_ID(KlyAnimPlayer), NULL));
    KLY_REQUIRE(kly_editor_anim_graph_new(t.ed, "walk"));
    KLY_EXPECT(!kly_has(ecs, e, KlyAnimPlayer));
    const KlyAnimator *an = kly_get(ecs, e, KlyAnimator);
    KLY_REQUIRE(an != NULL);
    uint64_t walk = an->graph;
    KLY_EXPECT(walk != 0);
    KLY_EXPECT(an->playing);
    KLY_EXPECT_NEAR(an->speed, 1.0, 0.0);
    KLY_REQUIRE(kly_editor_anim_graph_new(t.ed, "run"));
    an = kly_get(ecs, e, KlyAnimator);
    KLY_EXPECT(an->graph != 0 && an->graph != walk);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_U64(kly_get(ecs, e, KlyAnimator)->graph, walk);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(!kly_has(ecs, e, KlyAnimator));
    KLY_EXPECT(kly_has(ecs, e, KlyAnimPlayer));
    edt_fini(&t);
}

KLY_TEST(editor_anim_graph_editor_and_preview) {
    EdT t;
    edt_init(&t, "anim_agraph", 1600, 1400, true);
    char root[700];
    jac_root(&t, root, sizeof root);
    KlyEntity g = open_jac(&t, root);
    KLY_REQUIRE(g);
    open_panels(&t, "Anim Graphs", NULL);
    KLY_REQUIRE(click(&t, "agraph.edit.anim/greeter.kgraph"));
    KlyGraph *kg = kly_editor_open_graph(t.ed);
    KLY_REQUIRE(kg != NULL);
    KLY_EXPECT_STR(kly_graph_type_name(kly_graph_get_type(kg)), "animation");
    open_panels(&t, "Anim Graphs", NULL);
    KLY_REQUIRE(click(&t, "agraph.compile"));
    /* preview the graph on the greeter: the idle state, live in the Graph panel */
    KLY_REQUIRE(click(&t, "agraph.preview"));
    KLY_REQUIRE(kly_editor_anim_graph_state(t.ed, 0) != NULL);
    KLY_EXPECT_STR(kly_editor_anim_graph_state(t.ed, 0), "idle");
    kly_editor_show_panel(t.ed, "Graph", true);
    edt_frames(&t, 4);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "graph.active.4", NULL));  /* idle */
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "graph.active.5", NULL)); /* wave */
    edt_shot(&t, "anim_graph_live_debug");
    /* near = true: the transition fires while the transport plays */
    KLY_REQUIRE(kly_editor_anim_graph_param(t.ed, "near", 1.0f));
    kly_editor_anim_play(t.ed, true);
    edt_frames(&t, 40);
    kly_editor_anim_play(t.ed, false);
    KLY_EXPECT_STR(kly_editor_anim_graph_state(t.ed, 0), "wave");
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "graph.active.5", NULL));
    KlyMat4 fore;
    KLY_REQUIRE(kly_editor_anim_bone_model(t.ed, "Forearm", &fore));
    edt_shot(&t, "anim_graph_preview_wave");
    /* jump back to idle: the viewport preview follows the graph */
    KLY_REQUIRE(kly_editor_anim_graph_param(t.ed, "near", 0.0f));
    KLY_REQUIRE(kly_editor_anim_graph_play(t.ed, 0, "idle", 0.0f));
    edt_frames(&t, 2);
    KLY_EXPECT_STR(kly_editor_anim_graph_state(t.ed, 0), "idle");
    KlyMat4 fore2;
    KLY_REQUIRE(kly_editor_anim_bone_model(t.ed, "Forearm", &fore2));
    KLY_EXPECT(fabsf(fore2.m[13] - fore.m[13]) > 1e-3f || fabsf(fore2.m[12] - fore.m[12]) > 1e-3f);
    /* the editor's ECS is untouched by the preview */
    KLY_EXPECT(kly_get(kly_editor_ecs(t.ed), g, KlyAnimator)->layers.len == 0);
    edt_fini(&t);
}

KLY_TEST(editor_anim_camera_gizmos_and_look_through) {
    EdT t;
    edt_init(&t, "anim_cams", 1600, 1400, true);
    char root[700];
    jac_root(&t, root, sizeof root);
    open_jac(&t, root);
    t.ed->vp.cam.pos = kly_v3(14.0f, 6.0f, 30.0f);
    t.ed->vp.cam.pitch = -0.35f;
    open_panels(&t, "Cameras", NULL);
    edt_frames(&t, 2);
    KLY_EXPECT(ed_anim(t.ed)->cam.drawn >= 2); /* the player camera and the intro dolly */
    KLY_EXPECT(kly_editor_ui_find(t.ed, "cam.gizmo.intro_camera", NULL));
    edt_shot(&t, "anim_camera_gizmos");
    KlyVec3 free_pos = t.ed->vp.cam.pos;
    KLY_REQUIRE(click(&t, "cam.look.intro_camera"));
    /* the dolly's position 0: the spline's first point */
    KLY_EXPECT_NEAR(t.ed->vp.cam.pos.x, 21.0, 0.05);
    KLY_EXPECT_NEAR(t.ed->vp.cam.pos.z, 22.0, 0.05);
    KLY_EXPECT_NEAR(t.ed->vp.cam.fov_y, 50.0f * KLY_DEG2RAD, 1e-4);
    edt_shot(&t, "anim_camera_look_through");
    KLY_REQUIRE(click(&t, "cam.release"));
    KLY_EXPECT_NEAR(t.ed->vp.cam.pos.z, free_pos.z, 1e-4);
    KLY_EXPECT(!kly_editor_anim_look_through(t.ed, 12345));
    edt_fini(&t);
}

/* ---- rig setups, clip-local timeline keys, deoccluder and group gizmos ---- */

#define DOOR_GUID 5350631499571922192ull /* swing_door: an entity of the hall */
#define DOLLY_SPLINE 669051733437656633ull

static void type_text(EdT *t, const char *s) {
    KlyEvent e = { .type = KLY_EVENT_TEXT_INPUT };
    snprintf(e.text.text, sizeof e.text.text, "%s", s);
    kly_editor_feed(t->ed, &e);
    edt_frames(t, 2);
}

static const KlyRigSetup *greeter_setup(EdT *t) {
    const KlyAnimRig *rc = kly_get(kly_editor_ecs(t->ed), kly_entity_by_guid(kly_editor_ecs(t->ed), GREETER_GUID), KlyAnimRig);
    return rc && rc->setup ? kly_anim_library_setup(kly_editor_anim_library(t->ed), rc->setup) : NULL;
}

static bool set_spline_and_driver(KlyRigSetup *s, void *user) {
    KLY_UNUSED(user);
    if (!s->splines.len || !s->drivers.len) return false;
    s->splines.data[0] = DOLLY_SPLINE;
    KlyDriver *d = &s->drivers.data[0];
    kly_free(d->path);
    d->path = kly_strdup("bone:Shoulder.loc");
    d->index = 1;
    char src[64];
    snprintf(src, sizeof src, "@%llu:KlyTransform.pos", (unsigned long long)DOOR_GUID);
    kly_driver_add_var(d, "src", KLY_DVAR_SINGLE, src, NULL, 1, 0);
    return true;
}

static int32_t bone_index(EdAnim *a, const char *name) {
    EdAnimPreview *p = ed_anim_preview(a);
    return p && p->skel ? kly_skeleton_find(p->skel, name) : -1;
}

/* The Rig Setup panel: a new setup for the greeter, a follow-path
 * constraint in the zone frame and a driver reading another entity, built
 * through the UI with undo; the viewport's preview evaluates them as
 * Anim.tick would (the entity's world matrix, the setup's spline, the
 * driver's entity input); the expression shows its compile error live;
 * saving writes the .kanim. */
KLY_TEST(editor_anim_rig_setup_panel) {
    EdT t;
    edt_init(&t, "anim_rig", 1600, 1400, true);
    char root[700];
    jac_root(&t, root, sizeof root);
    KlyEntity g = open_jac(&t, root);
    KLY_REQUIRE(g);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    EdAnim *a = ed_anim(t.ed);
    open_panels(&t, "Rig Setup", NULL);
    KLY_REQUIRE(click(&t, "rig.new"));
    uint64_t setup = kly_get(ecs, g, KlyAnimRig)->setup;
    KLY_REQUIRE(setup != 0 && greeter_setup(&t));
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_U64(kly_get(ecs, g, KlyAnimRig)->setup, 0);
    KLY_REQUIRE(kly_editor_redo(t.ed));
    KLY_EXPECT_EQ_U64(kly_get(ecs, g, KlyAnimRig)->setup, setup);
    edt_frames(&t, 2);
    /* a follow-path constraint on the forearm, in the zone frame */
    KLY_REQUIRE(pick(&t, "rig.add_con_type", "rig.add_con_type.12"));
    KLY_REQUIRE(click(&t, "rig.add_con"));
    KLY_REQUIRE(greeter_setup(&t)->constraints.len == 1);
    KLY_EXPECT_EQ_INT(greeter_setup(&t)->constraints.data[0].type, KLY_CON_FOLLOW_PATH);
    KLY_REQUIRE(pick(&t, "rig.con.0.owner", "rig.con.0.owner.Forearm"));
    int32_t fore = bone_index(a, "Forearm"), shoulder = bone_index(a, "Shoulder");
    KLY_REQUIRE(fore >= 0 && shoulder >= 0);
    KLY_EXPECT_EQ_INT(greeter_setup(&t)->constraints.data[0].owner, fore);
    KLY_REQUIRE(click(&t, "rig.con.0.zone"));
    KLY_EXPECT(greeter_setup(&t)->constraints.data[0].flags & KLY_CON_PATH_ZONE);
    KLY_REQUIRE(click(&t, "rig.add_spline"));
    /* a driver, then its spline and variable bindings in one step */
    KLY_REQUIRE(click(&t, "rig.add_drv"));
    KLY_REQUIRE(greeter_setup(&t)->drivers.len == 1);
    KLY_REQUIRE(ed_anim_rig_edit(t.ed, "Bind", set_spline_and_driver, NULL));
    edt_frames(&t, 3);
    /* the expression, typed: an incomplete one shows its error, then it compiles */
    KLY_REQUIRE(click(&t, "rig.drv.0.expr"));
    edt_key(&t, KLY_KEY_A, KLY_MOD_CTRL);
    edt_frames(&t, 1);
    type_text(&t, "src *");
    KLY_EXPECT(kly_editor_ui_find(t.ed, "rig.drv.0.error", NULL));
    type_text(&t, " 1 + 0.5");
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "rig.drv.0.error", NULL));
    edt_key(&t, KLY_KEY_RETURN, 0);
    edt_frames(&t, 3);
    KLY_REQUIRE(greeter_setup(&t)->drivers.len == 1);
    KLY_EXPECT_STR(greeter_setup(&t)->drivers.data[0].expression, "src * 1 + 0.5");
    KLY_EXPECT(greeter_setup(&t)->drivers.data[0].valid);
    edt_shot(&t, "anim_rig_setup");
    /* the preview: the forearm on the spline's start (zone frame, through the
     * greeter's world matrix), the shoulder driven by the door's height */
    EdAnimPreview *p = ed_anim_preview(a);
    KLY_REQUIRE(p && p->setup);
    const KlyTransform *gt = kly_get(ecs, g, KlyTransform);
    KlyMat4 fm = p->models[fore];
    KlyVec3 want = kly_mat4_mul_point(kly_mat4_inverse(kly_transform_matrix(*gt)), kly_v3(21.0f, 2.6f, 22.0f));
    KLY_EXPECT(kly_v3_near(kly_v3(fm.m[12], fm.m[13], fm.m[14]), want, 1e-3f));
    KlyEntity door = kly_entity_by_guid(ecs, DOOR_GUID);
    KLY_REQUIRE(door);
    float y0 = kly_get(ecs, door, KlyTransform)->pos.y;
    KLY_EXPECT_NEAR(p->pose.local[shoulder].pos.y, y0 + 0.5f, 1e-4);
    kly_get_mut(ecs, door, KlyTransform)->pos.y = y0 + 1.25f;
    edt_frames(&t, 2);
    p = ed_anim_preview(a);
    KLY_EXPECT_NEAR(p->pose.local[shoulder].pos.y, y0 + 1.75f, 1e-4);
    kly_get_mut(ecs, door, KlyTransform)->pos.y = y0;
    /* undo the expression, the binding, the driver */
    uint32_t steps = 0;
    while (greeter_setup(&t) && greeter_setup(&t)->drivers.len && steps < 8) {
        KLY_REQUIRE(kly_editor_undo(t.ed));
        edt_frames(&t, 1);
        steps++;
    }
    KLY_EXPECT(steps >= 3);
    KLY_EXPECT_EQ_INT(greeter_setup(&t)->constraints.len, 1);
    for (uint32_t i = 0; i < steps; i++) KLY_REQUIRE(kly_editor_redo(t.ed));
    edt_frames(&t, 2);
    KLY_REQUIRE(greeter_setup(&t)->drivers.len == 1);
    KLY_EXPECT_STR(greeter_setup(&t)->drivers.data[0].expression, "src * 1 + 0.5");
    /* saved into a .kanim of its own */
    KLY_REQUIRE(kly_editor_save(t.ed));
    char path[800];
    snprintf(path, sizeof path, "%s/assets/anim/rigs/greeter.kanim", root);
    KLY_REQUIRE(kly_fs_exists(path));
    size_t n = 0;
    char *text = kly_fs_read(path, &n);
    KLY_REQUIRE(text);
    KLY_EXPECT(strstr(text, "follow_path") != NULL);
    KLY_EXPECT(strstr(text, "src * 1 + 0.5") != NULL);
    KLY_EXPECT(strstr(text, "owner=\"Forearm\"") != NULL);
    kly_free(text);
    edt_fini(&t);
}

/* The Rig Setup panel's named pickers: an external target slot picked by
 * name ("(new target)"), its entity picked in the scene (named by GUID),
 * and the preview resolving it from the scene as Anim.tick does (the
 * owner copies the door's location, following it when it moves); a
 * follow-path spline picked from the library by its .kspline name. */
KLY_TEST(editor_anim_rig_named_pickers) {
    EdT t;
    edt_init(&t, "anim_rig_pick", 1600, 1400, true);
    char root[700];
    jac_root(&t, root, sizeof root);
    KlyEntity g = open_jac(&t, root);
    KLY_REQUIRE(g);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    EdAnim *a = ed_anim(t.ed);
    open_panels(&t, "Rig Setup", NULL);
    KLY_REQUIRE(click(&t, "rig.new"));
    KLY_REQUIRE(greeter_setup(&t));
    /* copy location, target: external, a new named slot */
    KLY_REQUIRE(pick(&t, "rig.add_con_type", "rig.add_con_type.1"));
    KLY_REQUIRE(click(&t, "rig.add_con"));
    KLY_REQUIRE(greeter_setup(&t)->constraints.len == 1);
    KLY_REQUIRE(pick(&t, "rig.con.0.target.kind", "rig.con.0.target.kind.2"));
    KLY_REQUIRE(pick(&t, "rig.con.0.target.external", "rig.con.0.target.external.new"));
    KLY_REQUIRE(greeter_setup(&t)->targets.len == 1);
    KLY_EXPECT_EQ_INT(greeter_setup(&t)->constraints.data[0].target.external, 0);
    KlyEntity door = kly_entity_by_guid(ecs, DOOR_GUID);
    KLY_REQUIRE(door);
    KLY_REQUIRE(ed_anim_rig_pick_target(t.ed, 0, door));
    edt_frames(&t, 2);
    char want_name[40];
    snprintf(want_name, sizeof want_name, "@0x%llx", (unsigned long long)DOOR_GUID);
    KLY_EXPECT_STR(greeter_setup(&t)->targets.data[0], want_name);
    KLY_EXPECT_EQ_U64(ed_anim_rig_target_entity(t.ed, 0), door);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "rig.target.0.entity", NULL));
    /* the preview reads the door from the scene */
    EdAnimPreview *p = ed_anim_preview(a);
    KLY_REQUIRE(p && p->setup);
    uint32_t owner = greeter_setup(&t)->constraints.data[0].owner;
    const KlyTransform *gt = kly_get(ecs, g, KlyTransform);
    KlyVec3 dp = kly_get(ecs, door, KlyTransform)->pos;
    KlyVec3 want = kly_mat4_mul_point(kly_mat4_inverse(kly_transform_matrix(*gt)), dp);
    KlyMat4 om = p->models[owner];
    KLY_EXPECT(kly_v3_near(kly_v3(om.m[12], om.m[13], om.m[14]), want, 1e-3f));
    kly_get_mut(ecs, door, KlyTransform)->pos.x = dp.x + 1.5f;
    edt_frames(&t, 2);
    p = ed_anim_preview(a);
    want = kly_mat4_mul_point(kly_mat4_inverse(kly_transform_matrix(*gt)), kly_get(ecs, door, KlyTransform)->pos);
    om = p->models[owner];
    KLY_EXPECT(kly_v3_near(kly_v3(om.m[12], om.m[13], om.m[14]), want, 1e-3f));
    kly_get_mut(ecs, door, KlyTransform)->pos.x = dp.x;
    /* a spline by name */
    uint32_t k = UINT32_MAX;
    for (uint32_t i = 0; i < kly_anim_library_spline_count(a->lib); i++)
        if (kly_anim_library_spline_id_at(a->lib, i) == DOLLY_SPLINE) k = i;
    KLY_REQUIRE(k != UINT32_MAX);
    KLY_EXPECT(kly_anim_library_spline_name(a->lib, DOLLY_SPLINE) != NULL);
    KLY_REQUIRE(click(&t, "rig.add_spline"));
    char item[64];
    snprintf(item, sizeof item, "rig.spline.0.%u", k);
    KLY_REQUIRE(pick(&t, "rig.spline.0", item));
    KLY_REQUIRE(greeter_setup(&t)->splines.len == 1);
    KLY_EXPECT_EQ_U64(greeter_setup(&t)->splines.data[0], DOLLY_SPLINE);
    edt_fini(&t);
}

/* Clip-local property curves are drawn where they play: inside each of the
 * track's clips (from clip_in, at the clip's speed, every loop pass). */
static bool add_local_track(KlyTimeline *tl, void *user) {
    KLY_UNUSED(user);
    uint32_t k = kly_timeline_add_track(tl, KLY_TRACK_PROPERTY, "Local");
    KlyTimelineTrack *tr = &tl->tracks.data[k];
    tr->curves_local = true;
    tr->guid = DOOR_GUID;
    KlyChannel *ch = kly_clip_channel(&tr->curves, "KlyTransform.pos", 1);
    kly_fcurve_insert(&ch->curve, kly_keyframe(0.0f, 0.0f));
    kly_fcurve_insert(&ch->curve, kly_keyframe(0.5f, 1.0f));
    KlyTimelineClip c = { .name = "a", .start = 1.0f, .duration = 1.0f, .loop = true };
    kly_timeline_add_clip(tl, k, &c);
    c.name = "b", c.start = 3.0f, c.duration = 0.5f, c.clip_in = 0.25f, c.loop = false;
    kly_timeline_add_clip(tl, k, &c);
    return true;
}

KLY_TEST(editor_anim_timeline_draws_clip_local_keys_where_they_play) {
    EdT t;
    edt_init(&t, "anim_tl_local", 1600, 1400, true);
    char root[700];
    jac_root(&t, root, sizeof root);
    open_jac(&t, root);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    kly_editor_select(t.ed, kly_entity_by_guid(ecs, INTRO_DIRECTOR));
    open_panels(&t, "Timeline", NULL);
    KLY_REQUIRE(kly_editor_timeline_edit(t.ed, "Add local track", add_local_track, NULL));
    edt_frames(&t, 3);
    const KlyTimeline *tl = kly_editor_timeline(t.ed);
    uint32_t tr = tl->tracks.len - 1;
    float at[8];
    /* clip a loops a 0.5 s curve over 1 s from t = 1: keys at 1, 1.5 and 2; clip b
     * starts 0.25 s in: the key at 0.5 plays at 3.25 */
    uint32_t n = kly_timeline_key_times(&tl->tracks.data[tr], 0.0f, at, 8);
    KLY_REQUIRE(n == 3);
    KLY_EXPECT_NEAR(at[0], 1.0, 1e-5);
    KLY_EXPECT_NEAR(at[1], 1.5, 1e-5);
    KLY_EXPECT_NEAR(at[2], 2.0, 1e-5);
    n = kly_timeline_key_times(&tl->tracks.data[tr], 0.5f, at, 8);
    KLY_REQUIRE(n == 4);
    KLY_EXPECT_NEAR(at[3], 3.25, 1e-5);
    /* drawn there: the diamond anchors sit on the lane at those times */
    EdAnim *a = ed_anim(t.ed);
    KlyEditorRect r;
    uint32_t found = 0;
    for (uint32_t k = 0; k < 16; k++) {
        char an[64];
        snprintf(an, sizeof an, "tl.key.%u.%u", tr, k);
        if (!kly_editor_ui_find(t.ed, an, &r)) break;
        float tt = ed_tv_t(&a->tl.tv, r.x + r.w * 0.5f);
        bool known = fabsf(tt - 1.0f) < 0.02f || fabsf(tt - 1.5f) < 0.02f || fabsf(tt - 2.0f) < 0.02f || fabsf(tt - 3.25f) < 0.02f;
        KLY_EXPECT(known);
        found++;
    }
    KLY_EXPECT_EQ_INT(found, 7); /* key 0 three times in a; key 0.5 three times in a and once in b */
    edt_shot(&t, "anim_timeline_local_keys");
    edt_fini(&t);
}

/* Camera gizmos' occlusion also tests mesh colliders (their model's
 * triangles through a BVH, in the body's frame) and the terrain (its
 * height samples' triangles): a sphere cast through a 2 m cube's mesh
 * collider stops where the sphere touches its face, turned 45 degrees
 * where it touches the edge, and a cast starting inside it passes (back
 * faces don't count); a ray through a terrain ridge stops where the
 * terrain's own raycast does, a sphere earlier, and one above it passes. */
KLY_TEST(editor_anim_camera_occlusion_meshes_and_terrain) {
    EdT t;
    edt_init(&t, "anim_cam_occl", 640, 480, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Occl", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char dir[700];
    snprintf(dir, sizeof dir, "%s/assets", kly_editor_project_root(t.ed));
    GPrim prim = { fx_cube_pos, fx_cube_nrm, fx_cube_uv, 24, fx_cube_idx, 36, 0, NULL, NULL, NULL };
    GMesh mesh = { "Cube", &prim, 1, NULL };
    GMat mat = { "Paint", { 1, 1, 1, 1 }, 0.0f, 0.8f, NULL, NULL, 0 };
    GNode node = { "Root", 0, { 0 }, 0, { 0, 0, 0 }, NULL };
    GModel model = { &mesh, 1, &mat, 1, &node, 1 };
    KLY_REQUIRE(fx_write_gltf(dir, "wall", &model));
    kly_editor_assets_wait(t.ed);
    KlyAssetRef wall_asset = kly_assets_find(kly_editor_assets(t.ed), "wall.gltf");
    KLY_REQUIRE(wall_asset);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    EdAnim *a = ed_anim(t.ed);
    KlyEntity wall = kly_editor_create_entity(t.ed, "wall", kly_v3(64, 20, 64));
    KlyRigidBody rb = kly_rigid_body_default(KLY_MOTION_STATIC);
    kly_set_id(ecs, wall, KLY_ID(KlyRigidBody), &rb);
    kly_set(ecs, wall, KlyCollider, { .type = KLY_SHAPE_MESH, .asset = wall_asset });
    KlyCamDeoccluder d = { .radius = 0.25f };
    KlyVec3 tgt = kly_v3(59, 20, 64), cam = kly_v3(69, 20, 64);
    float f = ed_anim_camera_clearance(t.ed, a, 0, tgt, cam, &d);
    fprintf(stderr, "    mesh collider: clear to %.5f (the face at 0.375)\n", (double)f);
    KLY_EXPECT_NEAR(f, 0.375f, 1e-4f);
    kly_get_mut(ecs, wall, KlyTransform)->rot = kly_quat_axis_angle(kly_v3(0, 1, 0), KLY_PI * 0.25f);
    f = ed_anim_camera_clearance(t.ed, a, 0, tgt, cam, &d);
    float edge = (5.0f - sqrtf(2.0f) - 0.25f) / 10.0f;
    fprintf(stderr, "    turned: clear to %.5f (the edge at %.5f)\n", (double)f, (double)edge);
    KLY_EXPECT_NEAR(f, edge, 1e-4f);
    KLY_EXPECT_NEAR(ed_anim_camera_clearance(t.ed, a, 0, kly_v3(64, 20, 64), cam, &d), 1.0f, 0); /* from inside */
    KLY_EXPECT_NEAR(ed_anim_camera_clearance(t.ed, a, wall, tgt, cam, &d), 1.0f, 0);        /* the target's own */
    /* a sensor or a mask without its layer: no occlusion */
    d.ignore_layers = KLY_LAYER_BIT(KLY_LAYER_STATIC);
    KLY_EXPECT_NEAR(ed_anim_camera_clearance(t.ed, a, 0, tgt, cam, &d), 1.0f, 0);
    d.ignore_layers = 0;
    kly_entity_delete(ecs, wall);
    /* the terrain: a flat tile with a 6 m ridge along z = 64 */
    KlyTerrain *ter = kly_editor_terrain(t.ed);
    KLY_REQUIRE(ter);
    kly_terrain_tile_create(ter, kly_terrain_column(0, 0), 0.0);
    int64_t gx, gz0, gz1, gxx;
    kly_terrain_sample_of(ter, 64, 60, &gx, &gz0);
    kly_terrain_sample_of(ter, 64, 68, &gxx, &gz1);
    for (int64_t gz = gz0; gz <= gz1; gz++)
        for (int64_t x = gx - 20; x <= gx + 20; x++) kly_terrain_set_height(ter, x, gz, 6.0);
    KlyDVec3 org = ed_active_origin(t.ed);
    KlyVec3 lt = kly_v3((float)(50 - org.x), (float)(3 - org.y), (float)(40 - org.z));
    KlyVec3 lp = kly_v3((float)(50 - org.x), (float)(3 - org.y), (float)(88 - org.z));
    KlyTerrainHit hit;
    KlyVec3 ray = kly_v3_norm(kly_v3_sub(lp, lt));
    KLY_REQUIRE(kly_terrain_raycast(ter, kly_dv3(50, 3, 40), ray, 48.0, &hit));
    d.radius = 0;
    f = ed_anim_camera_clearance(t.ed, a, 0, lt, lp, &d);
    fprintf(stderr, "    terrain: ray clear to %.5f (raycast %.5f)\n", (double)f, hit.distance / 48.0);
    KLY_EXPECT_NEAR(f, (float)(hit.distance / 48.0), 2e-4f);
    d.radius = 0.5f;
    float fs = ed_anim_camera_clearance(t.ed, a, 0, lt, lp, &d);
    KLY_EXPECT(fs < f && fs > f - 0.05f); /* the sphere touches the slope first */
    /* above the ridge: clear */
    lt.y = lp.y = (float)(7.5 - org.y);
    KLY_EXPECT_NEAR(ed_anim_camera_clearance(t.ed, a, 0, lt, lp, &d), 1.0f, 0);
    edt_fini(&t);
}

/* Camera gizmos show a deoccluder's cast and its strategy's probes, and a
 * group-framing camera's group bounds. */
KLY_TEST(editor_anim_camera_gizmos_deoccluder_and_group) {
    EdT t;
    edt_init(&t, "anim_cam_deo", 1600, 1400, true);
    char root[700];
    jac_root(&t, root, sizeof root);
    open_jac(&t, root);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    t.ed->vp.cam.pos = kly_v3(14.0f, 6.0f, 30.0f);
    t.ed->vp.cam.pitch = -0.35f;
    open_panels(&t, "Cameras", NULL);
    /* a camera looking at the greeter with a deoccluder going around at the same distance */
    KlyEntity cam = kly_editor_create_entity(t.ed, "deo_cam", kly_v3(14, 2, 20));
    KlyVirtualCamera *vc = kly_ensure(ecs, cam, KlyVirtualCamera);
    vc->look_at = GREETER_GUID;
    KlyCamDeoccluder *d = kly_ensure(ecs, cam, KlyCamDeoccluder);
    d->strategy = KLY_CAM_DEOCCLUDE_PRESERVE_DISTANCE;
    d->attempts = 4;
    d->min_target_distance = 0.5f;
    /* a group camera framing the greeter and the door */
    KlyEntity grp = kly_editor_create_entity(t.ed, "group", kly_v3(12, 1, 12));
    KlyCamTargetGroup *tg = kly_ensure(ecs, grp, KlyCamTargetGroup);
    kly_vec_push(&tg->members, ((KlyCamGroupMember){ GREETER_GUID, 1.0f, 0.5f }));
    kly_vec_push(&tg->members, ((KlyCamGroupMember){ DOOR_GUID, 1.0f, 1.0f }));
    uint64_t group_guid = kly_entity_guid(ecs, grp);
    KlyEntity gcam = kly_editor_create_entity(t.ed, "group_cam", kly_v3(8, 3, 22));
    kly_ensure(ecs, gcam, KlyVirtualCamera)->look_at = group_guid;
    kly_ensure(ecs, gcam, KlyCamGroupFraming);
    edt_frames(&t, 3);
    EdAnim *a = ed_anim(t.ed);
    KLY_EXPECT_EQ_INT(a->cam.deoccluders, 1);
    /* 4 yaw steps each way, plus the rising pitch steps */
    KLY_EXPECT(a->cam.deo_probes >= 8 && a->cam.deo_probes <= 12);
    KLY_EXPECT_EQ_INT(a->cam.group_boxes, 1);
    KLY_EXPECT_EQ_INT(a->cam.deo_blocked, 0);
    /* a wall (a static body) between the camera and its target: occluded,
     * and some probes around it blocked; as a sensor it doesn't count */
    KlyEntity greeter = kly_entity_by_guid(ecs, GREETER_GUID);
    KLY_REQUIRE(greeter);
    KlyVec3 gp = kly_get(ecs, greeter, KlyTransform)->pos;
    KlyVec3 mid = kly_v3_scale(kly_v3_add(kly_v3(gp.x, gp.y + 1.2f, gp.z), kly_v3(14, 2, 20)), 0.5f);
    KlyEntity wall = kly_editor_create_entity(t.ed, "wall", mid);
    KlyRigidBody rb = kly_rigid_body_default(KLY_MOTION_STATIC);
    kly_set_id(ecs, wall, KLY_ID(KlyRigidBody), &rb);
    /* a quarter of the span each way: both ends stay outside, the first probes pass through it */
    float qd = 0.25f * kly_v3_dist(kly_v3(gp.x, gp.y + 1.2f, gp.z), kly_v3(14, 2, 20));
    kly_set(ecs, wall, KlyCollider, { .type = KLY_SHAPE_BOX, .half_extents = { qd, qd, qd } });
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(a->cam.deo_blocked, 1);
    KLY_EXPECT(a->cam.deo_probes_clear < a->cam.deo_probes);
    edt_shot(&t, "anim_camera_deoccluder_blocked");
    kly_get_mut(ecs, wall, KlyRigidBody)->sensor = true;
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(a->cam.deo_blocked, 0);
    kly_get_mut(ecs, wall, KlyRigidBody)->sensor = false;
    kly_get_mut(ecs, wall, KlyTransform)->pos.y += 50.0f;
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(a->cam.deo_blocked, 0);
    edt_shot(&t, "anim_camera_deoccluder_group");
    /* pull forward probes nothing around */
    kly_get_mut(ecs, cam, KlyCamDeoccluder)->strategy = KLY_CAM_DEOCCLUDE_PULL_FORWARD;
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(a->cam.deo_probes, 0);
    edt_fini(&t);
}

/* New Timeline's director plays from the game's start, or with Play on
 * start off waits for a script's kly_play. */
KLY_TEST(editor_anim_timeline_new_play_on_start) {
    EdT t;
    edt_init(&t, "tl_autoplay", 1280, 720, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Autoplay", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    edt_frames(&t, 1);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KLY_REQUIRE(kly_editor_timeline_create(t.ed, "waits", true, false) != 0);
    KlyEntity d = kly_editor_selected(t.ed);
    KLY_REQUIRE(d && kly_has(ecs, d, KlyDirector));
    KLY_EXPECT(!kly_get(ecs, d, KlyDirector)->playing);
    KLY_REQUIRE(kly_editor_timeline_new(t.ed, "plays", true) != 0);
    d = kly_editor_selected(t.ed);
    KLY_REQUIRE(d && kly_has(ecs, d, KlyDirector));
    KLY_EXPECT(kly_get(ecs, d, KlyDirector)->playing);
    edt_fini(&t);
}

/* The Anim Graphs panel lists animation graphs only (no shader graphs),
 * and the Graph panel's canvas titles a named node by its name, its
 * kind after it ("idle" State), and an unnamed one by its kind. */
KLY_TEST(editor_anim_graphs_list_and_node_titles) {
    EdT t;
    edt_init(&t, "anim_graph_titles", 1600, 1000, false);
    char root[700];
    jac_root(&t, root, sizeof root);
    open_jac(&t, root);
    open_panels(&t, "Anim Graphs", NULL);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "agraph.edit.anim/greeter.kgraph", NULL));
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "agraph.edit.materials/pond_water.kgraph", NULL));
    KLY_REQUIRE(kly_editor_anim_graph_open(t.ed, "anim/greeter.kgraph"));
    KlyGraph *g = kly_editor_open_graph(t.ed);
    KLY_REQUIRE(g);
    char title[160];
    const char *type_title = NULL;
    ed_graph_node_title(t.ed, g, 4, title, sizeof title, &type_title); /* node 4: the state "idle" */
    KLY_EXPECT_STR(title, "idle");
    KLY_EXPECT(type_title && strcmp(type_title, "State") == 0);
    ed_graph_node_title(t.ed, g, 6, title, sizeof title, &type_title); /* node 6: a clip, no name */
    KLY_EXPECT(type_title == NULL);
    KLY_EXPECT(strcmp(title, "idle") != 0 && title[0]);
    /* a layer's blend is picked from its names, not typed */
    kly_editor_show_panel(t.ed, "Graph", true);
    edt_frames(&t, 3);
    KlyGraphId layer = 3;
    kly_editor_graph_select(t.ed, &layer, 1);
    t.ed->graph_sel_frame = t.ed->frame_index + 1;
    kly_editor_show_panel(t.ed, "Inspector", true);
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "inspector.graph_node", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "inspector.field.KlyAnimNodeLayer.blend", NULL) ||
               kly_editor_ui_find(t.ed, "inspector.field.KlyAnimNodeLayer.Blend", NULL));
    edt_fini(&t);
}

/* ---- v1 fixes: Timeline Del and Ctrl+S, + Clip on audio and nested
 * tracks, the Dope Sheet's Alt+A, unkeyed pose changes held, .kanim
 * double-click, view.rig_setup ---- */

static const KlyTimeline *tl_load_tracks(const char *path, KlyTimeline *out) { return kly_timeline_load(path, out) ? out : NULL; }

KLY_TEST(editor_anim_timeline_delete_save_and_clips) {
    EdT t;
    edt_init(&t, "anim_timeline_v1", 1600, 1400, false);
    char root[700], p[900];
    jac_root(&t, root, sizeof root);
    open_jac(&t, root);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity dir = kly_entity_by_guid(ecs, INTRO_DIRECTOR);
    KLY_REQUIRE_OR_GOTO(dir, done);
    kly_editor_select(t.ed, dir);
    open_panels(&t, "Timeline", NULL);
    KLY_REQUIRE_OR_GOTO(kly_editor_timeline(t.ed) && kly_editor_timeline(t.ed)->tracks.len == 4, done);
    /* Del with the Timeline focused deletes its selection (the track), not the director */
    KLY_REQUIRE_OR_GOTO(click(&t, "tl.track.3"), done);
    edt_key(&t, KLY_KEY_DELETE, 0);
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(kly_editor_timeline(t.ed)->tracks.len, 3);
    KLY_EXPECT(kly_entity_alive(ecs, dir));
    KLY_REQUIRE_OR_GOTO(kly_editor_undo(t.ed), done);
    KLY_EXPECT_EQ_INT(kly_editor_timeline(t.ed)->tracks.len, 4);
    /* Ctrl+S with the Timeline focused saves the timeline */
    KLY_REQUIRE_OR_GOTO(pick(&t, "tl.add_track", "tl.add_track.signal"), done);
    KLY_EXPECT_EQ_INT(kly_editor_timeline(t.ed)->tracks.len, 5);
    KLY_REQUIRE_OR_GOTO(click(&t, "tl.track.4"), done);
    edt_key(&t, KLY_KEY_S, KLY_MOD_CTRL);
    edt_frames(&t, 3);
    snprintf(p, sizeof p, "%s/assets/cutscenes/intro.ktimeline", root);
    KlyTimeline back;
    KLY_REQUIRE_OR_GOTO(tl_load_tracks(p, &back), done);
    KLY_EXPECT_EQ_INT(back.tracks.len, 5);
    kly_timeline_free(&back);
    /* + Clip on an audio track takes the audio asset selected in Assets */
    snprintf(p, sizeof p, "%s/assets/audio", root);
    kly_fs_mkdirs(p);
    snprintf(p, sizeof p, "%s/assets/audio/ding.wav", root);
    KLY_REQUIRE_OR_GOTO(fx_write_sine_wav(p, 22050, 1, 11025, 440.0f, 0.3f), done);
    kly_editor_assets_wait(t.ed);
    uint64_t ding = kly_assets_find(kly_editor_assets(t.ed), "audio/ding.wav");
    KLY_REQUIRE_OR_GOTO(ding, done);
    kly_editor_asset_select(t.ed, ding);
    KLY_REQUIRE_OR_GOTO(pick(&t, "tl.add_track", "tl.add_track.audio"), done);
    uint32_t audio = kly_editor_timeline(t.ed)->tracks.len - 1;
    kly_editor_anim_set_frame(t.ed, 30);
    KLY_REQUIRE_OR_GOTO(click(&t, "tl.add_clip"), done);
    const KlyTimelineClip *c = tl_clip(&t, audio, 0);
    KLY_REQUIRE_OR_GOTO(c, done);
    KLY_EXPECT_EQ_U64(c->asset, ding);
    KLY_EXPECT_NEAR(c->start, 1.0, 1e-4);
    KLY_EXPECT_NEAR(c->volume, 1.0, 1e-6);
    KLY_REQUIRE_OR_GOTO(kly_editor_undo(t.ed), done);
    KLY_EXPECT(tl_clip(&t, audio, 0) == NULL);
    /* + Clip on a nested track takes a selected .ktimeline (not the open
     * one), as long as that timeline */
    uint64_t intro = kly_assets_find(kly_editor_assets(t.ed), "cutscenes/intro.ktimeline");
    KLY_REQUIRE_OR_GOTO(intro, done);
    float intro_len = kly_editor_timeline(t.ed)->duration;
    KLY_REQUIRE_OR_GOTO(kly_editor_timeline_new(t.ed, "outro", false) != 0, done);
    edt_frames(&t, 3);
    kly_editor_asset_select(t.ed, intro);
    KLY_REQUIRE_OR_GOTO(pick(&t, "tl.add_track", "tl.add_track.nested"), done);
    uint32_t nested = kly_editor_timeline(t.ed)->tracks.len - 1;
    KLY_REQUIRE_OR_GOTO(click(&t, "tl.add_clip"), done);
    c = tl_clip(&t, nested, 0);
    KLY_REQUIRE_OR_GOTO(c, done);
    KLY_EXPECT_EQ_U64(c->asset, intro);
    KLY_EXPECT_NEAR(c->duration, intro_len, 1e-3);
done:
    edt_fini(&t);
}

static bool spl_set_two(KlySplineData *s, void *user) {
    (void)user;
    s->points.data[0].pos = kly_v3(1.0f, 2.0f, 3.0f);
    return true;
}

/* X deletes the picked spline point (Viewport or Splines focused); Ctrl+S
 * with the Splines panel focused saves the spline; the Cameras panel's
 * Ctrl+S saves too. */
KLY_TEST(editor_anim_spline_x_and_ctrl_s) {
    EdT t;
    edt_init(&t, "anim_spline_x", 1600, 1200, false);
    KlyEntity e = simple_project(&t, "SplineX");
    KLY_REQUIRE_OR_GOTO(e, done);
    uint64_t guid = kly_editor_spline_new(t.ed, "path");
    KLY_REQUIRE_OR_GOTO(guid, done);
    open_panels(&t, "Splines", NULL);
    KLY_REQUIRE_OR_GOTO(click(&t, "spl.add"), done);
    KLY_REQUIRE_OR_GOTO(kly_editor_spline(t.ed)->points.len == 3, done);
    KLY_REQUIRE_OR_GOTO(click(&t, "spl.row.1"), done);
    KLY_EXPECT_EQ_INT(kly_editor_spline_selected(t.ed), 1);
    edt_key(&t, KLY_KEY_X, 0);
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(kly_editor_spline(t.ed)->points.len, 2);
    KLY_REQUIRE_OR_GOTO(kly_editor_undo(t.ed), done);
    KLY_EXPECT_EQ_INT(kly_editor_spline(t.ed)->points.len, 3);
    /* Ctrl+S in the Splines panel writes the file */
    KLY_REQUIRE_OR_GOTO(kly_editor_spline_edit(t.ed, "Move", spl_set_two, NULL), done);
    KLY_REQUIRE_OR_GOTO(click(&t, "spl.row.0"), done);
    edt_key(&t, KLY_KEY_S, KLY_MOD_CTRL);
    edt_frames(&t, 3);
    char p[900];
    snprintf(p, sizeof p, "%s/assets/anim/path.kspline", kly_editor_project_root(t.ed));
    KlySplineData back;
    KLY_REQUIRE_OR_GOTO(kly_spline_data_load(p, &back), done);
    KLY_EXPECT_EQ_INT(back.points.len, 3);
    KLY_EXPECT_NEAR(back.points.data[0].pos.y, 2.0, 1e-4);
    kly_spline_data_free(&back);
done:
    edt_fini(&t);
}

/* Alt+A in the Dope Sheet plays the clip and leaves the selection alone
 * (A alone selects every key). */
KLY_TEST(editor_anim_dope_alt_a_plays_without_selecting) {
    EdT t;
    edt_init(&t, "anim_alt_a", 1600, 1400, false);
    KlyEntity e = simple_project(&t, "AltA");
    open_panels(&t, "Animation", NULL);
    KLY_REQUIRE(click(&t, "anim.new_clip"));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    open_panels(&t, "Inspector", NULL);
    KLY_REQUIRE(click(&t, "inspector.key.KlyTransform.pos"));
    kly_editor_anim_set_frame(t.ed, 10);
    kly_get_mut(ecs, e, KlyTransform)->pos.x = 12.0f;
    edt_frames(&t, 2);
    KLY_REQUIRE(click(&t, "inspector.key.KlyTransform.pos"));
    open_panels(&t, "Dope Sheet", NULL);
    KLY_REQUIRE(click(&t, "dope.key.loc[0]@10"));
    KLY_EXPECT_EQ_INT(kly_editor_anim_selected_keys(t.ed, NULL, 0), 1);
    edt_key(&t, KLY_KEY_A, KLY_MOD_ALT);
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_anim_playing(t.ed));
    KLY_EXPECT_EQ_INT(kly_editor_anim_selected_keys(t.ed, NULL, 0), 1);
    edt_key(&t, KLY_KEY_A, KLY_MOD_ALT);
    edt_frames(&t, 2);
    KLY_EXPECT(!kly_editor_anim_playing(t.ed));
    KLY_REQUIRE(click(&t, "dope.key.loc[0]@10"));
    edt_key(&t, KLY_KEY_A, 0);
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_anim_selected_keys(t.ed, NULL, 0) > 1);
    edt_fini(&t);
}

/* Unkeyed pose changes are held while the cursor moves; Key at Cursor keys
 * them as one undo step; Discard drops them; a new clip drops them. */
KLY_TEST(editor_anim_unkeyed_pose_is_held) {
    EdT t;
    edt_init(&t, "anim_unkeyed", 1600, 1400, false);
    char root[700];
    jac_root(&t, root, sizeof root);
    KlyEntity g = open_jac(&t, root);
    KLY_REQUIRE_OR_GOTO(g, done);
    open_panels(&t, "Animation", NULL);
    KLY_REQUIRE_OR_GOTO(click(&t, "anim.new_clip"), done);
    KLY_REQUIRE_OR_GOTO(click(&t, "anim.pose_mode"), done);
    EdAnim *a = ed_anim(t.ed);
    KLY_REQUIRE_OR_GOTO(a, done);
    edt_frames(&t, 2);
    int32_t fore = bone_index(a, "Forearm");
    KLY_REQUIRE_OR_GOTO(fore >= 0, done);
    KlyTransform local = { .pos = kly_v3(0, 0, 0), .rot = kly_quat_axis_angle(kly_v3(1, 0, 0), 0.6f), .scale = kly_v3(1, 1, 1) };
    ed_anim_override_bone(a, (uint32_t)fore, local);
    KLY_EXPECT_EQ_INT(ed_anim_unkeyed_count(a), 1);
    /* moving the cursor keeps the change */
    kly_editor_anim_set_frame(t.ed, 12);
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(ed_anim_unkeyed_count(a), 1);
    KLY_REQUIRE_OR_GOTO(edt_scroll_to_bottom_panel(&t, "anim.unkeyed"), done);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "anim.unkeyed", NULL));
    /* Key at Cursor: keys at frame 12, nothing held */
    KLY_REQUIRE_OR_GOTO(edt_scroll_to_bottom_panel(&t, "anim.unkeyed.key"), done);
    KLY_REQUIRE_OR_GOTO(click(&t, "anim.unkeyed.key"), done);
    KLY_EXPECT_EQ_INT(ed_anim_unkeyed_count(a), 0);
    const KlyClip *c = kly_editor_anim_clip(t.ed);
    KLY_REQUIRE_OR_GOTO(c, done);
    KLY_EXPECT(key_at(c, "bone:Forearm.rot", 0, 12.0f / 30.0f) != NULL);
    KLY_REQUIRE_OR_GOTO(kly_editor_undo(t.ed), done);
    KLY_EXPECT(key_at(kly_editor_anim_clip(t.ed), "bone:Forearm.rot", 0, 12.0f / 30.0f) == NULL);
    /* Discard */
    ed_anim_override_bone(a, (uint32_t)fore, local);
    edt_frames(&t, 2);
    KLY_REQUIRE_OR_GOTO(edt_scroll_to_bottom_panel(&t, "anim.unkeyed.discard"), done);
    KLY_REQUIRE_OR_GOTO(click(&t, "anim.unkeyed.discard"), done);
    KLY_EXPECT_EQ_INT(ed_anim_unkeyed_count(a), 0);
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "anim.unkeyed", NULL));
    /* a clip change drops them */
    ed_anim_override_bone(a, (uint32_t)fore, local);
    KLY_EXPECT_EQ_INT(ed_anim_unkeyed_count(a), 1);
    KLY_REQUIRE_OR_GOTO(edt_scroll_to_bottom_panel(&t, "anim.new_clip"), done);
    KLY_REQUIRE_OR_GOTO(click(&t, "anim.new_clip"), done);
    KLY_EXPECT_EQ_INT(ed_anim_unkeyed_count(a), 0);
done:
    edt_fini(&t);
}

/* Double-clicking a .kanim opens it in the Animation panel and the Dope
 * Sheet; view.rig_setup opens Rig Setup. */
KLY_TEST(editor_anim_kanim_opens_and_rig_setup_command) {
    EdT t;
    edt_init(&t, "anim_kanim_open", 1600, 1200, false);
    char root[700];
    jac_root(&t, root, sizeof root);
    open_jac(&t, root);
    EdAnim *a = ed_anim(t.ed);
    KLY_REQUIRE(a);
    uint64_t id = 0;
    kly_vec_foreach(EdAnimDoc, d, &a->docs) if (d->path && strstr(d->path, "greeter_idle.kanim")) id = d->id;
    KLY_REQUIRE(id);
    KLY_REQUIRE(ed_open_project_file(t.ed, "assets/anim/greeter_idle.kanim"));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_U64(kly_editor_anim_current_clip(t.ed), id);
    KLY_EXPECT(kly_editor_panel_open(t.ed, "Animation"));
    KLY_EXPECT(kly_editor_panel_open(t.ed, "Dope Sheet"));
    kly_editor_show_panel(t.ed, "Rig Setup", false);
    edt_frames(&t, 2);
    KLY_REQUIRE(kly_editor_run_command(t.ed, "view.rig_setup"));
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_panel_open(t.ed, "Rig Setup"));
    edt_fini(&t);
}
