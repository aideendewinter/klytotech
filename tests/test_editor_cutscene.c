/* Building the jac example's greeter and intro cutscene in the editor,
 * headlessly: a spline made with the Splines panel and the viewport (its
 * file written, a dolly camera following it live), a timeline created with
 * a director and given camera, property, animation and signal tracks
 * through the Timeline panel's inspector and bindings (then played in Play
 * mode), a new animation graph, and a skinned glTF dropped as a rig,
 * skinned mesh and animator.
 *
 * The child process of Play is this test executable run again with the
 * filter "play_child_entry" (as in test_editor_play.c). */
#include "editor/ed_anim.h"
#include "kly/anim.h"
#include "kly/anim_graph.h"
#include "kly/assets.h"
#include "kly/camera.h"
#include "kly/ecs.h"
#include "kly/editor_anim.h"
#include "kly/editor_ext.h"
#include "kly/editor_play.h"
#include "kly/editor_undo.h"
#include "kly/graph.h"
#include "kly/portal.h"
#include "kly/runtime.h"
#include "kly/timeline.h"
#include "test_editor_util.h"

#include <math.h>
#include <stdlib.h>
#if defined(_WIN32)
#define test_exit _exit
#include <process.h>
#else
#include <unistd.h>
#define test_exit _exit
#endif

#define GREETER_GUID 0x4a41430000000500ull
#define MAIN_CAMERA 5350631499571922432ull

KLY_TEST(play_child_entry) {
    const char *shm = getenv("KLY_PLAY_SHM");
    if (!shm) return; /* not a child: nothing to do */
    int code = kly_editor_play_child_main(shm);
    fflush(stderr);
    test_exit(code);
}

/* ---- helpers ---- */

static bool click(EdT *t, const char *name) {
    bool ok = edt_click(t, name, false);
    edt_frames(t, 3);
    return ok;
}

/* Opens a picker / combo (by its anchor) and picks an item (by its anchor). */
static bool pick(EdT *t, const char *combo, const char *item) {
    if (!click(t, combo)) return false;
    edt_frames(t, 2);
    return click(t, item);
}

static void type_text(EdT *t, const char *s) {
    KlyEvent e = { .type = KLY_EVENT_TEXT_INPUT };
    snprintf(e.text.text, sizeof e.text.text, "%s", s);
    kly_editor_feed(t->ed, &e);
    edt_frames(t, 2);
}

/* Opens a reference picker (by its anchor), searches for a name and picks it
 * (long lists scroll). */
static bool pick_ref(EdT *t, const char *field, const char *name) {
    if (!click(t, field)) return false;
    edt_frames(t, 2);
    type_text(t, name);
    char an[160];
    snprintf(an, sizeof an, "pick.%s", name);
    return click(t, an);
}

/* Replaces the text of an input field. */
static bool enter_text(EdT *t, const char *anchor, const char *s) {
    if (!click(t, anchor)) return false;
    edt_key(t, KLY_KEY_A, KLY_MOD_CTRL);
    edt_frames(t, 1);
    type_text(t, s);
    edt_key(t, KLY_KEY_RETURN, 0);
    edt_frames(t, 3);
    return true;
}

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

static void repo_path(const char *rel, char *out, size_t cap) {
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    KlyStr repo = kly_path_dirname(tests);
    snprintf(out, cap, "%.*s%s%s", (int)repo.len, repo.ptr, repo.len ? "/" : "", rel);
}

static void jac_root(EdT *t, char *root, size_t cap) {
    char src[512];
    repo_path("examples/jac", src, sizeof src);
    snprintf(root, cap, "%s/jac", t->dir);
    copy_tree(src, root);
}

/* Opens the example in the hall, the greeter selected, looking north. */
static void open_jac(EdT *t, const char *root) {
    KLY_CHECK(kly_editor_open_project(t->ed, root));
    kly_editor_assets_wait(t->ed);
    KLY_CHECK(kly_editor_set_active_zone(t->ed, "Main", kly_iv3(0, 0, 0)));
    edt_frames(t, 2);
    kly_editor_select(t->ed, kly_entity_by_guid(kly_editor_ecs(t->ed), GREETER_GUID));
    t->ed->vp.cam.pos = kly_v3(14.4f, 1.6f, 22.0f);
    t->ed->vp.cam.yaw = 0.0f;
    t->ed->vp.cam.pitch = -0.1f;
    edt_frames(t, 3);
}

static uint64_t asset_guid(EdT *t, const char *path) { return kly_assets_find(kly_editor_assets(t->ed), path); }

static uint64_t greeter_model(void) { return kly_hash_cstr("kit/greeter.gltf") | 1u; }

static bool file_has(const char *path, const char *text) {
    size_t n = 0;
    char *s = kly_fs_read(path, &n);
    bool yes = s && strstr(s, text);
    kly_free(s);
    return yes;
}

/* ---- splines ---- */

typedef struct SetPoints {
    KlyVec3 p[3];
    uint32_t n;
} SetPoints;

static bool set_points(KlySplineData *s, void *user) {
    const SetPoints *sp = user;
    kly_vec_clear(&s->points);
    for (uint32_t i = 0; i < sp->n; i++) {
        KlySplinePoint p = { .pos = sp->p[i], .in = sp->p[i], .out = sp->p[i], .handle = KLY_SPLINE_HANDLE_AUTO };
        kly_vec_push(&s->points, p);
    }
    return true;
}

static bool move_first(KlySplineData *s, void *user) {
    s->points.data[0].pos = *(const KlyVec3 *)user;
    return true;
}

KLY_TEST(editor_cutscene_spline_and_dolly) {
    EdT t;
    edt_init(&t, "cutscene_spline", 1600, 1200, true);
    char root[700];
    jac_root(&t, root, sizeof root);
    open_jac(&t, root);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    EdAnim *a = ed_anim(t.ed);
    KLY_REQUIRE_OR_GOTO(a, done);
    /* New Spline from the Splines panel, named there */
    kly_editor_show_panel(t.ed, "Splines", true);
    edt_frames(&t, 4);
    KLY_REQUIRE_OR_GOTO(enter_text(&t, "spl.name", "my_dolly"), done);
    KLY_REQUIRE_OR_GOTO(click(&t, "spl.new"), done);
    const KlySplineData *s = kly_editor_spline(t.ed);
    KLY_REQUIRE_OR_GOTO(s && s->guid, done);
    uint64_t guid = s->guid;
    KLY_EXPECT_EQ_INT(s->points.len, 2);
    KLY_EXPECT_EQ_INT(s->type, KLY_SPLINE_CATMULL_ROM);
    char path[900];
    snprintf(path, sizeof path, "%s/assets/anim/my_dolly.kspline", root);
    KLY_EXPECT(kly_fs_exists(path));
    KLY_EXPECT_EQ_U64(asset_guid(&t, "anim/my_dolly.kspline"), guid); /* the .kmeta has the file's GUID */
    KLY_EXPECT(kly_anim_library_spline(kly_editor_anim_library(t.ed), guid) != NULL);
    /* Add point: one more after the selected one */
    KLY_REQUIRE_OR_GOTO(click(&t, "spl.add"), done);
    KLY_EXPECT_EQ_INT(kly_editor_spline(t.ed)->points.len, 3);
    KLY_EXPECT_EQ_INT(kly_editor_spline_selected(t.ed), 2);
    KLY_REQUIRE_OR_GOTO(kly_editor_undo(t.ed), done);
    KLY_EXPECT_EQ_INT(kly_editor_spline(t.ed)->points.len, 2);
    KLY_REQUIRE_OR_GOTO(kly_editor_redo(t.ed), done);
    /* Ctrl+click in the viewport with surface snapping: a point on the floor
     * after the selection */
    KLY_REQUIRE_OR_GOTO(click(&t, "spl.snap"), done);
    KLY_EXPECT(a->spl.snap_surface);
    KlyEditorRect vr;
    KLY_REQUIRE_OR_GOTO(kly_editor_ui_find(t.ed, "viewport.image", &vr), done);
    KlyEvent kd = { .type = KLY_EVENT_KEY_DOWN };
    kd.key.key = KLY_KEY_LCTRL;
    kd.key.mods = KLY_MOD_CTRL;
    kly_editor_feed(t.ed, &kd);
    edt_frames(&t, 1);
    kly_editor_ui_click(t.ed, vr.x + vr.w * 0.3f, vr.y + vr.h * 0.8f, false);
    edt_frames(&t, 3);
    kd.type = KLY_EVENT_KEY_UP;
    kd.key.mods = 0;
    kly_editor_feed(t.ed, &kd);
    edt_frames(&t, 2);
    KLY_REQUIRE_OR_GOTO(click(&t, "spl.snap"), done);
    s = kly_editor_spline(t.ed);
    KLY_EXPECT_EQ_INT(s->points.len, 4);
    int32_t added = kly_editor_spline_selected(t.ed);
    KLY_REQUIRE_OR_GOTO(added >= 0 && (uint32_t)added < s->points.len, done);
    KLY_EXPECT(s->points.data[added].pos.y < 1.0f); /* on the hall's floor */
    /* drag point 1 in the viewport (in the view plane): one undo step */
    KlyVec3 before = kly_editor_spline(t.ed)->points.data[1].pos;
    KlyEditorRect r;
    KLY_REQUIRE_OR_GOTO(kly_editor_ui_find(t.ed, "spl.point.1", &r), done);
    edt_drag_xy(&t, r.x + r.w * 0.5f, r.y + r.h * 0.5f, r.x + r.w * 0.5f + 60.0f, r.y + r.h * 0.5f);
    KlyVec3 after = kly_editor_spline(t.ed)->points.data[1].pos;
    KLY_EXPECT(after.x > before.x + 0.2f);
    KLY_REQUIRE_OR_GOTO(kly_editor_undo(t.ed), done);
    KLY_EXPECT_NEAR(kly_editor_spline(t.ed)->points.data[1].pos.x, before.x, 1e-4);
    KLY_REQUIRE_OR_GOTO(kly_editor_redo(t.ed), done);
    /* the point inspector: bezier with handles, edited as numbers */
    KLY_REQUIRE_OR_GOTO(click(&t, "spl.row.1"), done);
    KLY_EXPECT_EQ_INT(kly_editor_spline_selected(t.ed), 1);
    KLY_REQUIRE_OR_GOTO(pick(&t, "spl.type", "Bezier"), done);
    s = kly_editor_spline(t.ed);
    KLY_EXPECT_EQ_INT(s->type, KLY_SPLINE_BEZIER);
    KLY_EXPECT_EQ_INT(s->points.data[1].handle, KLY_SPLINE_HANDLE_AUTO);
    KLY_EXPECT(kly_v3_len(kly_v3_sub(s->points.data[1].out, s->points.data[1].pos)) > 0.05f);
    edt_shot(&t, "cutscene_spline_edit");
    KLY_REQUIRE_OR_GOTO(kly_editor_undo(t.ed), done); /* back to Catmull-Rom */
    KLY_EXPECT_EQ_INT(kly_editor_spline(t.ed)->type, KLY_SPLINE_CATMULL_ROM);
    /* three known points, then Delete removes the selected one */
    SetPoints sp = { { kly_v3(21.0f, 2.6f, 22.0f), kly_v3(19.0f, 2.2f, 19.5f), kly_v3(16.8f, 1.9f, 17.2f) }, 3 };
    KLY_REQUIRE_OR_GOTO(kly_editor_spline_edit(t.ed, "Set points", set_points, &sp), done);
    KLY_EXPECT_EQ_INT(kly_editor_spline(t.ed)->points.len, 3);
    /* Create Dolly Camera: on this spline, aimed at the greeter */
    KLY_REQUIRE_OR_GOTO(click(&t, "spl.dolly"), done);
    KlyEntity cam = kly_editor_selected(t.ed);
    KLY_REQUIRE_OR_GOTO(cam && kly_has(ecs, cam, KlyCamDolly), done);
    KLY_EXPECT_EQ_U64(kly_get(ecs, cam, KlyCamDolly)->path, guid);
    KLY_EXPECT_EQ_U64(kly_get(ecs, cam, KlyVirtualCamera)->look_at, GREETER_GUID);
    KLY_EXPECT(!kly_get(ecs, cam, KlyVirtualCamera)->enabled);
    KLY_EXPECT(kly_has(ecs, cam, KlyCamHardLookAt));
    KLY_EXPECT_STR(kly_entity_name(ecs, cam), "dolly_camera");
    /* look through it: at the spline's start; moving the point moves it */
    KLY_REQUIRE_OR_GOTO(kly_editor_anim_look_through(t.ed, kly_entity_guid(ecs, cam)), done);
    edt_frames(&t, 2);
    KLY_EXPECT_NEAR(t.ed->vp.cam.pos.x, 21.0, 0.05);
    KLY_EXPECT_NEAR(t.ed->vp.cam.pos.z, 22.0, 0.05);
    KlyVec3 moved = kly_v3(23.0f, 2.6f, 24.0f);
    KLY_REQUIRE_OR_GOTO(kly_editor_spline_edit(t.ed, "Move point", move_first, &moved), done);
    edt_frames(&t, 2);
    KLY_EXPECT_NEAR(t.ed->vp.cam.pos.x, 23.0, 0.05);
    KLY_EXPECT_NEAR(t.ed->vp.cam.pos.z, 24.0, 0.05);
    KLY_REQUIRE_OR_GOTO(kly_editor_undo(t.ed), done);
    edt_frames(&t, 2);
    KLY_EXPECT_NEAR(t.ed->vp.cam.pos.x, 21.0, 0.05);
    KLY_REQUIRE_OR_GOTO(kly_editor_anim_look_through(t.ed, 0), done);
    /* the camera undoes as one step */
    KLY_REQUIRE_OR_GOTO(kly_editor_undo(t.ed), done);
    KLY_EXPECT(!kly_entity_alive(ecs, cam));
    KLY_REQUIRE_OR_GOTO(kly_editor_redo(t.ed), done);
    /* Delete removes the picked point */
    KLY_REQUIRE_OR_GOTO(kly_editor_spline_open(t.ed, guid), done);
    edt_frames(&t, 2);
    KLY_REQUIRE_OR_GOTO(kly_editor_ui_find(t.ed, "spl.point.2", &r), done);
    kly_editor_ui_click(t.ed, r.x + r.w * 0.5f, r.y + r.h * 0.5f, false);
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(kly_editor_spline_selected(t.ed), 2);
    KLY_REQUIRE_OR_GOTO(kly_editor_run_command(t.ed, "edit.delete"), done);
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(kly_editor_spline(t.ed)->points.len, 2);
    KLY_REQUIRE_OR_GOTO(kly_editor_undo(t.ed), done);
    KLY_EXPECT_EQ_INT(kly_editor_spline(t.ed)->points.len, 3);
    /* other splines are drawn, dimmed: the example's intro dolly */
    KLY_EXPECT(a->spl.drawn >= 2);
    t.ed->vp.cam.pos = kly_v3(19.0f, 7.0f, 30.0f);
    t.ed->vp.cam.pitch = -0.45f;
    edt_frames(&t, 3);
    edt_shot(&t, "cutscene_spline_dolly");
    /* save: the file has the three points; it reads back the same */
    KLY_REQUIRE_OR_GOTO(kly_editor_save(t.ed), done);
    KlySplineData back;
    KLY_REQUIRE_OR_GOTO(kly_spline_data_load(path, &back), done);
    KLY_EXPECT(kly_spline_data_equal(&back, kly_editor_spline(t.ed)));
    KLY_EXPECT_EQ_U64(back.guid, guid);
    KLY_EXPECT_EQ_INT(back.points.len, 3);
    kly_spline_data_free(&back);
    KLY_EXPECT(file_has(path, "point 21.0 2.6 22.0") || file_has(path, "point 21 2.6 22"));
done:
    edt_fini(&t);
}

/* ---- timelines ---- */

#define START_WAIT_MS 300000u

static void use_engine_headers(void) {
    char inc[700];
    repo_path("include", inc, sizeof inc);
#if defined(_WIN32)
    _putenv_s("KLY_INCLUDE_DIR", inc);
#else
    setenv("KLY_INCLUDE_DIR", inc, 1);
#endif
}

static void play_editor(EdT *t, const char *name, bool gpu) {
    static char exe[1024];
    static const char *args[1] = { "play_child_entry" };
    KlyEditorDesc d;
    memset(&d, 0, sizeof d);
    edt_init_desc(t, name, 1600, 1800, gpu, &d);
    KLY_CHECK(kly_editor_self_exe(exe, sizeof exe));
    d.play_child_exe = exe;
    d.play_child_args = args;
    d.play_child_arg_count = 1;
    t->ed = kly_editor_create(&d);
    if (t->rhi) t->px = kly_alloc((size_t)t->w * t->h * 4);
}

static bool is_running(const KlyEditor *ed) { return kly_editor_play_state(ed) == KLY_PLAY_RUNNING && kly_editor_play_ticks(ed) > 3; }
static bool running_or_done(const KlyEditor *ed) {
    KlyPlayState s = kly_editor_play_state(ed);
    return is_running(ed) || s == KLY_PLAY_FAILED || s == KLY_PLAY_CRASHED || s == KLY_PLAY_STOPPED;
}

/* A number after `field` in reflected KDL text ("time=1.5" or "time 1.5"). */
static bool text_number(const char *text, const char *field, float *out) {
    size_t n = strlen(field);
    for (const char *p = text ? strstr(text, field) : NULL; p; p = strstr(p + 1, field)) {
        bool start = p == text || p[-1] == ' ' || p[-1] == '{' || p[-1] == ';' || p[-1] == '\n';
        if (!start || (p[n] != '=' && p[n] != ' ')) continue;
        char *end;
        float v = strtof(p + n + 1, &end);
        if (end == p + n + 1) continue;
        *out = v;
        return true;
    }
    return false;
}

static uint64_t g_guid;
static const char *g_comp;
static const char *g_field;
static float g_min;
static bool value_reached(const KlyEditor *ed) {
    float v;
    const char *text = kly_editor_play_component_text(ed, g_guid, g_comp);
    if (text_number(text, g_field, &v) && v > g_min) return true;
    kly_editor_play_request_component((KlyEditor *)ed, g_guid, g_comp);
    return false;
}

static bool wait_value(EdT *t, uint64_t guid, const char *comp, const char *field, float min) {
    g_guid = guid, g_comp = comp, g_field = field, g_min = min;
    kly_editor_play_request_component(t->ed, guid, comp);
    bool ok = kly_editor_play_wait(t->ed, value_reached, 60000);
    if (!ok) fprintf(stderr, "    %s: %s\n", comp, kly_editor_play_component_text(t->ed, guid, comp) ? kly_editor_play_component_text(t->ed, guid, comp) : "(no reply)");
    return ok;
}

static bool set_dolly_keys(KlyTimeline *tl, void *user) {
    uint32_t track = *(const uint32_t *)user;
    KlyClip *c = &tl->tracks.data[track].curves;
    int32_t ch = kly_clip_find_channel(c, "KlyCamDolly.position", 0);
    if (ch < 0) return false;
    kly_fcurve_insert(&c->channels.data[ch].curve, kly_keyframe(2.0f, 1.0f));
    return true;
}

KLY_TEST(editor_cutscene_timeline_inspectors_and_play) {
    use_engine_headers();
    EdT t;
    play_editor(&t, "cutscene_timeline", true);
    char root[700];
    jac_root(&t, root, sizeof root);
    open_jac(&t, root);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    /* a dolly camera on a new spline, aimed at the greeter */
    uint64_t spline = kly_editor_spline_new(t.ed, "greeting_dolly");
    KLY_REQUIRE(spline);
    edt_frames(&t, 4); /* the Splines panel comes to the front */
    SetPoints sp = { { kly_v3(21.0f, 2.6f, 22.0f), kly_v3(19.0f, 2.2f, 19.5f), kly_v3(16.8f, 1.9f, 17.2f) }, 3 };
    KLY_REQUIRE(kly_editor_spline_edit(t.ed, "Set points", set_points, &sp));
    kly_editor_select(t.ed, kly_entity_by_guid(ecs, GREETER_GUID));
    KlyEntity cam = kly_editor_create_camera(t.ed, KLY_EDITOR_CAMERA_DOLLY);
    KLY_REQUIRE(cam);
    uint64_t cam_guid = kly_entity_guid(ecs, cam);
    KLY_EXPECT_EQ_U64(kly_get(ecs, cam, KlyCamDolly)->path, spline);
    /* New Timeline with a director, from the Timeline panel */
    kly_editor_show_panel(t.ed, "Timeline", true);
    edt_frames(&t, 4);
    KLY_REQUIRE(click(&t, "tl.new"));
    edt_frames(&t, 2);
    KLY_REQUIRE(enter_text(&t, "tl.new.name", "greeting"));
    if (!kly_editor_ui_find(t.ed, "tl.new.create", NULL)) KLY_REQUIRE(click(&t, "tl.new"));
    KLY_REQUIRE(click(&t, "tl.new.director"));
    KLY_REQUIRE(click(&t, "tl.new.create"));
    const KlyTimeline *tl = kly_editor_timeline(t.ed);
    KLY_REQUIRE(tl && tl->guid);
    uint64_t tl_guid = tl->guid;
    KLY_EXPECT_STR(tl->name, "greeting");
    KLY_EXPECT_EQ_U64(asset_guid(&t, "cutscenes/greeting.ktimeline"), tl_guid);
    KlyEntity dir = kly_editor_selected(t.ed);
    KLY_REQUIRE(dir && kly_has(ecs, dir, KlyDirector));
    KLY_EXPECT_EQ_U64(kly_get(ecs, dir, KlyDirector)->timeline, tl_guid);
    KLY_EXPECT(kly_get(ecs, dir, KlyDirector)->playing);
    KLY_EXPECT_STR(kly_entity_name(ecs, dir), "greeting");
    uint64_t dir_guid = kly_entity_guid(ecs, dir);
    edt_frames(&t, 3);
    /* the camera track: role "brain", a clip whose camera is the dolly */
    KLY_REQUIRE(pick(&t, "tl.add_track", "tl.add_track.camera"));
    KLY_REQUIRE(enter_text(&t, "tl.insp.role", "brain"));
    tl = kly_editor_timeline(t.ed);
    KLY_REQUIRE(tl->tracks.len == 1);
    KLY_EXPECT_STR(tl->tracks.data[0].role, "brain");
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_editor_timeline(t.ed)->tracks.data[0].role == NULL);
    KLY_REQUIRE(kly_editor_redo(t.ed));
    kly_editor_anim_set_frame(t.ed, 0);
    KLY_REQUIRE(click(&t, "tl.add_clip"));
    tl = kly_editor_timeline(t.ed);
    KLY_REQUIRE(tl->tracks.data[0].clips.len == 1);
    kly_editor_timeline_select(t.ed, 0, 0, -1);
    edt_frames(&t, 3);
    KLY_REQUIRE(pick_ref(&t, "inspector.field.tl.clip.camera", "dolly_camera"));
    tl = kly_editor_timeline(t.ed);
    KLY_EXPECT_EQ_U64(tl->tracks.data[0].clips.data[0].camera, cam_guid);
    KLY_REQUIRE(pick(&t, "tl.insp.ease out curve", "Smooth"));
    KLY_EXPECT_EQ_INT(kly_editor_timeline(t.ed)->tracks.data[0].clips.data[0].ease_out_curve, KLY_TL_EASE_SMOOTH);
    KLY_REQUIRE(enter_text(&t, "tl.insp.name", "close"));
    KLY_EXPECT_STR(kly_editor_timeline(t.ed)->tracks.data[0].clips.data[0].name, "close");
    edt_shot(&t, "cutscene_timeline_clip_inspector");
    /* the property track: bound to the dolly by GUID, its position keyed */
    kly_editor_timeline_select(t.ed, -1, -1, -1);
    edt_frames(&t, 2);
    KLY_REQUIRE(pick(&t, "tl.add_track", "tl.add_track.property"));
    KLY_REQUIRE(pick_ref(&t, "inspector.field.tl.track.guid", "dolly_camera"));
    tl = kly_editor_timeline(t.ed);
    KLY_REQUIRE(tl->tracks.len == 2);
    KLY_EXPECT_EQ_U64(tl->tracks.data[1].guid, cam_guid);
    /* the row names the bound entity, not its GUID */
    char lbl[64];
    KLY_REQUIRE(kly_editor_timeline_track_label(t.ed, 1, lbl, sizeof lbl));
    KLY_EXPECT_STR(lbl, kly_entity_name(ecs, cam));
    KLY_EXPECT(lbl[0] != '#');
    /* the drop-down lists the bound entity's keyable fields; a path can be typed too */
    KLY_REQUIRE(click(&t, "tl.chan.add"));
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "tl.chan.add.KlyCamDolly.position[0]", NULL));
    edt_key(&t, KLY_KEY_ESCAPE, 0);
    edt_frames(&t, 2);
    KLY_REQUIRE(enter_text(&t, "tl.chan.path", "KlyCamDolly.position"));
    KLY_REQUIRE(click(&t, "tl.chan.add_path"));
    KLY_REQUIRE(click(&t, "tl.key.add"));
    tl = kly_editor_timeline(t.ed);
    int32_t ch = kly_clip_find_channel(&tl->tracks.data[1].curves, "KlyCamDolly.position", 0);
    KLY_REQUIRE(ch >= 0);
    KLY_EXPECT_EQ_INT(tl->tracks.data[1].curves.channels.data[ch].curve.key_count, 1);
    uint32_t prop_track = 1;
    KLY_REQUIRE(kly_editor_timeline_edit(t.ed, "Dolly key", set_dolly_keys, &prop_track));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "tl.key.1", NULL));
    edt_shot(&t, "cutscene_timeline_property_track");
    /* the animation track: role "greeter", the model's wave, looping */
    kly_editor_timeline_select(t.ed, -1, -1, -1);
    edt_frames(&t, 2);
    KLY_REQUIRE(pick(&t, "tl.add_track", "tl.add_track.animation"));
    KLY_REQUIRE(enter_text(&t, "tl.insp.role", "greeter"));
    KLY_REQUIRE(click(&t, "tl.add_clip"));
    tl = kly_editor_timeline(t.ed);
    KLY_REQUIRE(tl->tracks.len == 3 && tl->tracks.data[2].clips.len == 1);
    kly_editor_timeline_select(t.ed, 2, 0, -1);
    edt_frames(&t, 3);
    KLY_REQUIRE(pick_ref(&t, "inspector.field.tl.clip.asset", "wave (imported)"));
    KLY_EXPECT_EQ_U64(kly_editor_timeline(t.ed)->tracks.data[2].clips.data[0].asset, kly_anim_model_clip_id(greeter_model(), 0));
    bool loop = kly_editor_timeline(t.ed)->tracks.data[2].clips.data[0].loop;
    KLY_REQUIRE(click(&t, "tl.insp.loop"));
    KLY_EXPECT(kly_editor_timeline(t.ed)->tracks.data[2].clips.data[0].loop == !loop);
    /* the signal track: a named, retroactive signal at 1 s */
    kly_editor_timeline_select(t.ed, -1, -1, -1);
    edt_frames(&t, 2);
    KLY_REQUIRE(pick(&t, "tl.add_track", "tl.add_track.signal"));
    kly_editor_anim_set_frame(t.ed, 30);
    KLY_REQUIRE(click(&t, "tl.add_signal"));
    KLY_REQUIRE(enter_text(&t, "tl.insp.name", "greeting_wave"));
    KLY_REQUIRE(enter_text(&t, "tl.insp.payload", "Hello"));
    KLY_REQUIRE(click(&t, "tl.insp.retroactive"));
    tl = kly_editor_timeline(t.ed);
    KLY_REQUIRE(tl->tracks.len == 4 && tl->tracks.data[3].signals.len == 1);
    const KlyTimelineSignal *sg = &tl->tracks.data[3].signals.data[0];
    KLY_EXPECT_STR(sg->name, "greeting_wave");
    KLY_EXPECT_STR(sg->payload, "Hello");
    KLY_EXPECT(sg->retroactive);
    KLY_EXPECT_NEAR(sg->time, 1.0, 1e-4);
    edt_shot(&t, "cutscene_timeline_signal_inspector");
    /* the director's bindings: the roles, bound with entity pickers */
    KLY_REQUIRE(pick_ref(&t, "inspector.field.tl.bind.brain", "main_camera"));
    KLY_REQUIRE(pick_ref(&t, "inspector.field.tl.bind.greeter", "greeter"));
    const KlyDirector *d = kly_get(ecs, dir, KlyDirector);
    KLY_REQUIRE(d->bindings.len == 2);
    uint64_t brain = 0, greeter = 0;
    kly_vec_foreach(const KlyTimelineBinding, b, &d->bindings) {
        if (!strcmp(b->role, "brain")) brain = b->guid;
        if (!strcmp(b->role, "greeter")) greeter = b->guid;
    }
    KLY_EXPECT_EQ_U64(brain, MAIN_CAMERA);
    KLY_EXPECT_EQ_U64(greeter, GREETER_GUID);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_get(ecs, dir, KlyDirector)->bindings.len, 1);
    KLY_REQUIRE(kly_editor_redo(t.ed));
    KLY_EXPECT_EQ_INT(kly_get(ecs, dir, KlyDirector)->bindings.len, 2);
    kly_editor_timeline_select(t.ed, 0, 0, -1);
    edt_frames(&t, 3);
    edt_shot(&t, "cutscene_timeline_bindings");
    /* save: the timeline file, as the walkthrough writes it by hand */
    KLY_REQUIRE(kly_editor_save(t.ed));
    char p[900];
    snprintf(p, sizeof p, "%s/assets/cutscenes/greeting.ktimeline", root);
    KlyTimeline back;
    KLY_REQUIRE(kly_timeline_load(p, &back));
    KLY_EXPECT_EQ_U64(back.guid, tl_guid);
    KLY_EXPECT_EQ_INT(back.tracks.len, 4);
    if (back.tracks.len == 4) {
        KLY_EXPECT_STR(back.tracks.data[0].role, "brain");
        KLY_EXPECT_EQ_U64(back.tracks.data[0].clips.data[0].camera, cam_guid);
        KLY_EXPECT_EQ_U64(back.tracks.data[1].guid, cam_guid);
        KLY_EXPECT_STR(back.tracks.data[2].role, "greeter");
        KLY_EXPECT(back.tracks.data[3].signals.data[0].retroactive);
    }
    kly_timeline_free(&back);
    /* Play: the director runs the timeline; the dolly travels */
    KLY_REQUIRE(kly_editor_play_start(t.ed));
    bool ok = kly_editor_play_wait(t.ed, running_or_done, START_WAIT_MS) && is_running(t.ed);
    if (!ok)
        fprintf(stderr, "    play did not start: state %s, %s%s\n", kly_play_state_name(kly_editor_play_state(t.ed)),
                kly_editor_play_error(t.ed), kly_editor_play_crash_report(t.ed));
    KLY_REQUIRE(ok);
    KLY_EXPECT(wait_value(&t, dir_guid, "KlyDirector", "time", 0.5f));
    KLY_EXPECT(wait_value(&t, cam_guid, "KlyCamDolly", "position", 0.2f));
    kly_editor_play_stop(t.ed);
    edt_fini(&t);
}

/* ---- cameras through save and reload ---- */

/* The brain and the third-person camera that the camera commands make
 * follow the player through portals (KlyPortalTraveller): a saved and
 * reopened project still has the component on them. */
KLY_TEST(editor_camera_commands_keep_portal_traveller_on_save) {
    EdT t;
    edt_init(&t, "camera_traveller", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Cams", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity brain = kly_editor_create_camera(t.ed, KLY_EDITOR_CAMERA_BRAIN);
    KlyEntity third = kly_editor_create_camera(t.ed, KLY_EDITOR_CAMERA_THIRD_PERSON);
    KLY_REQUIRE(brain && third);
    uint64_t gb = kly_entity_guid(ecs, brain), gt = kly_entity_guid(ecs, third);
    KLY_EXPECT(kly_has(ecs, brain, KlyPortalTraveller));
    KLY_EXPECT(kly_has(ecs, third, KlyPortalTraveller));
    KLY_REQUIRE(kly_editor_save(t.ed));
    char root[600];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    kly_editor_close_project(t.ed);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    ecs = kly_editor_ecs(t.ed);
    brain = kly_entity_by_guid(ecs, gb);
    third = kly_entity_by_guid(ecs, gt);
    KLY_REQUIRE(brain && third);
    KLY_EXPECT(kly_has(ecs, brain, KlyCameraBrain));
    KLY_EXPECT(kly_has(ecs, brain, KlyPortalTraveller));
    KLY_EXPECT(kly_has(ecs, third, KlyCamThirdPerson));
    KLY_EXPECT(kly_has(ecs, third, KlyPortalTraveller));
    edt_fini(&t);
}

/* ---- animation graphs and skinned models ---- */

KLY_TEST(editor_cutscene_new_graph_and_skinned_drop) {
    EdT t;
    edt_init(&t, "cutscene_skinned", 1600, 1200, true);
    char root[700];
    jac_root(&t, root, sizeof root);
    open_jac(&t, root);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    /* dropping the skinned greeter: rig, skinned mesh, animator with the
     * graph named after it */
    KlyEntity e = kly_editor_place_asset(t.ed, greeter_model(), kly_v3(10.0f, 0.2f, 12.0f));
    KLY_REQUIRE(e);
    KLY_EXPECT(!kly_has(ecs, e, KlyStaticMesh));
    KLY_REQUIRE(kly_has(ecs, e, KlyAnimRig) && kly_has(ecs, e, KlySkinnedMesh) && kly_has(ecs, e, KlyAnimator));
    KLY_EXPECT_EQ_U64(kly_get(ecs, e, KlyAnimRig)->skeleton, kly_anim_model_skeleton_id(greeter_model()));
    KLY_EXPECT_EQ_U64(kly_get(ecs, e, KlySkinnedMesh)->mesh, kly_anim_mesh_id(greeter_model(), 0));
    KLY_EXPECT_EQ_U64(kly_get(ecs, e, KlyAnimator)->graph, asset_guid(&t, "anim/greeter.kgraph"));
    KLY_EXPECT(kly_get(ecs, e, KlyAnimator)->playing);
    KLY_EXPECT(!kly_has(ecs, e, KlyAnimPlayer));
    edt_frames(&t, 4);
    edt_shot(&t, "cutscene_skinned_drop");
    uint64_t placed = kly_entity_guid(ecs, e);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT(!kly_entity_alive(ecs, e));
    KLY_REQUIRE(kly_editor_redo(t.ed));
    e = kly_entity_by_guid(ecs, placed);
    KLY_REQUIRE(e && kly_has(ecs, e, KlyAnimator));
    /* New Animation Graph with the dropped figure selected and its animator
     * emptied: the graph is named after it, opened, and assigned */
    uint64_t zero = 0;
    KLY_REQUIRE(kly_undo_set_field(t.ed->undo, e, KLY_ID(KlyAnimator), "graph", &zero));
    kly_editor_select(t.ed, e);
    kly_editor_show_panel(t.ed, "Anim Graphs", true);
    edt_frames(&t, 4);
    KLY_REQUIRE(enter_text(&t, "agraph.name", "waver"));
    KLY_REQUIRE(click(&t, "agraph.new"));
    char p[900];
    snprintf(p, sizeof p, "%s/assets/anim/waver.kgraph", root);
    KLY_EXPECT(file_has(p, "graph type=\"animation\""));
    uint64_t g = asset_guid(&t, "anim/waver.kgraph");
    KLY_REQUIRE(g);
    char meta[920];
    snprintf(meta, sizeof meta, "%s.kmeta", p);
    char gtext[40];
    snprintf(gtext, sizeof gtext, "guid=%llu", (unsigned long long)g);
    KLY_EXPECT(file_has(meta, gtext));
    KLY_EXPECT_EQ_U64(kly_get(ecs, e, KlyAnimator)->graph, g);
    KlyGraph *kg = kly_editor_open_graph(t.ed);
    KLY_REQUIRE(kg);
    KLY_EXPECT_STR(kly_graph_type_name(kly_graph_get_type(kg)), "animation");
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "agraph.edit.anim/waver.kgraph", NULL));
    edt_shot(&t, "cutscene_new_anim_graph");
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_U64(kly_get(ecs, e, KlyAnimator)->graph, 0);
    /* cameras from the Edit menu: a brain and a third-person camera */
    KLY_REQUIRE(kly_editor_run_command(t.ed, "edit.create_third_person_camera"));
    KlyEntity tp = kly_editor_selected(t.ed);
    KLY_REQUIRE(tp && kly_has(ecs, tp, KlyCamThirdPerson));
    KLY_EXPECT_EQ_U64(kly_get(ecs, tp, KlyVirtualCamera)->follow, 8100957003753586689ull);
    KLY_EXPECT_EQ_INT(kly_get(ecs, tp, KlyVirtualCamera)->priority, 10);
    KLY_EXPECT_STR(kly_get(ecs, tp, KlyCamThirdPerson)->input_x, "look_x");
    KLY_EXPECT_STR(kly_entity_name(ecs, tp), "player_camera_2"); /* the example has a player_camera */
    kly_editor_show_panel(t.ed, "Cameras", true);
    edt_frames(&t, 4);
    KLY_REQUIRE(pick(&t, "cam.create", "cam.create.brain"));
    KlyEntity br = kly_editor_selected(t.ed);
    KLY_REQUIRE(br && kly_has(ecs, br, KlyCameraBrain) && kly_has(ecs, br, KlyCamera));
    KLY_EXPECT_NEAR(kly_get(ecs, br, KlyCameraBrain)->default_time, 1.0, 1e-6);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT(!kly_entity_alive(ecs, br));
    edt_fini(&t);
}
