/* The editor viewport through the renderer: the example project's zones
 * draw their real meshes (kit tiles instanced, the crate entity from its
 * cooked model) on the same FULL path as the runtime, proxies only for
 * entities without a mesh, and the selection gets an outline. */
#include "editor/ed_internal.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/runtime.h"
#include "test_editor_util.h"

#include <math.h>

/* Copies a directory tree (the example project) file by file. */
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

static void example_root(char *buf, size_t cap) {
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    KlyStr root = kly_path_dirname(tests);
    snprintf(buf, cap, "%.*s%sexamples/jac", (int)root.len, root.ptr, root.len ? "/" : "");
}

/* Accent-coloured outline pixels inside the viewport image. */
static uint32_t accent_pixels(EdT *t, uint32_t accent) {
    KlyEditorRect r;
    if (!kly_editor_ui_find(t->ed, "viewport.image", &r)) return 0;
    return edt_count(t, r.x, r.y, r.w, r.h, accent, 40);
}

KLY_TEST(render_editor_viewport_draws_real_meshes) {
    EdT t;
    edt_init(&t, "render_editor", 1280, 720, true);
    if (!t.rhi) {
        edt_fini(&t);
        return;
    }
    char src[512], root[700];
    example_root(src, sizeof src);
    snprintf(root, sizeof root, "%s/jac", t.dir);
    copy_tree(src, root);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    kly_editor_assets_wait(t.ed); /* cooking runs in the background */
    KLY_REQUIRE(kly_editor_set_active_zone(t.ed, "Main", kly_iv3(0, 0, 0)));
    /* inside the hall, looking at the crate (at 10, 0.7, 10) */
    t.ed->vp.cam.pos = kly_v3(12, 1.6f, 13);
    t.ed->vp.cam.yaw = 0.588f;
    t.ed->vp.cam.pitch = -0.15f;
    edt_frames(&t, 4);
    EdSceneGpuStats st = ed_scene_gpu_stats(ed_gpu_scene(t.ed->gpu));
    fprintf(stderr, "    note: viewport: %u models, %u mesh instances, %u proxies\n", st.models, st.meshes, st.proxies);
    KLY_EXPECT(st.models > 0);    /* the kit and the crate were cooked */
    KLY_EXPECT(st.meshes > 20);   /* kit tiles and the crate draw as meshes */
    KLY_EXPECT(st.proxies < st.meshes);
    edt_shot(&t, "render_editor_viewport");
    /* selecting the crate outlines it in the accent colour */
    const EdTheme *th = t.ed->light ? &t.ed->theme_light : &t.ed->theme_dark;
    uint32_t accent = th->colors[ED_COL_ACCENT];
    uint32_t before = accent_pixels(&t, accent);
    KlyEntity crate = kly_entity_by_guid(t.ed->ecs, 5352135737868780034ull);
    KLY_REQUIRE(crate != KLY_ENTITY_NULL);
    /* lift it to eye height, against the wall: plainly visible */
    kly_get_mut(t.ed->ecs, crate, KlyTransform)->pos.y = 1.6f;
    kly_editor_select(t.ed, crate);
    edt_frames(&t, 2);
    uint32_t after = accent_pixels(&t, accent);
    fprintf(stderr, "    note: outline pixels %u -> %u\n", before, after);
    KLY_EXPECT(after > before + 20);
    edt_shot(&t, "render_editor_selected");
    edt_fini(&t);
}

/* Mean red minus mean green over the viewport image (0..255). */
static float viewport_redness(EdT *t) {
    KlyEditorRect r;
    if (!kly_editor_ui_find(t->ed, "viewport.image", &r)) return 0;
    double red = 0, green = 0;
    uint32_t n = 0;
    for (float y = r.y + 4; y < r.y + r.h - 4; y += 6)
        for (float x = r.x + 4; x < r.x + r.w - 4; x += 6) {
            uint32_t p = edt_pixel(t, x, y);
            red += (p >> 24) & 0xff;
            green += (p >> 16) & 0xff;
            n++;
        }
    return n ? (float)((red - green) / n) : 0.0f;
}

/* The viewport is lit like the game: the scene's KlyLights (with a toggle),
 * a KlyEnvironment over the world's environment node, and the grade's LUT. */
KLY_TEST(render_editor_viewport_lit_like_the_game) {
    EdT t;
    edt_init(&t, "render_editor_lit", 1280, 720, true);
    if (!t.rhi) {
        edt_fini(&t);
        return;
    }
    char src[512], root[700];
    example_root(src, sizeof src);
    snprintf(root, sizeof root, "%s/jac", t.dir);
    copy_tree(src, root);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    kly_editor_assets_wait(t.ed);
    KLY_REQUIRE(kly_editor_set_active_zone(t.ed, "Main", kly_iv3(0, 0, 0)));
    t.ed->vp.cam.pos = kly_v3(12, 1.6f, 13);
    t.ed->vp.cam.yaw = 0.588f;
    t.ed->vp.cam.pitch = -0.15f;
    edt_frames(&t, 4);
    float base = viewport_redness(&t);
    uint32_t lamps = ed_scene_gpu_stats(ed_gpu_scene(t.ed->gpu)).lights; /* the example's own */
    /* a strong red lamp by the crate reddens the view */
    KlyEntity lamp = kly_editor_create_entity(t.ed, "Lamp", kly_v3(10.5f, 1.5f, 11.0f));
    KLY_REQUIRE(lamp != KLY_ENTITY_NULL);
    kly_set(t.ed->ecs, lamp, KlyLight, { .color = { 1, 0, 0 }, .intensity = 400.0f, .range = 12.0f });
    edt_frames(&t, 4);
    float lit = viewport_redness(&t);
    fprintf(stderr, "    note: redness %.2f -> %.2f with the lamp\n", (double)base, (double)lit);
    KLY_EXPECT_EQ_INT(ed_scene_gpu_stats(ed_gpu_scene(t.ed->gpu)).lights, lamps + 1);
    KLY_EXPECT(lit > base + 3.0f);
    edt_shot(&t, "render_editor_lamp");
    /* the toggle turns the scene's lights off */
    t.ed->vp.show_lights = false;
    edt_frames(&t, 4);
    KLY_EXPECT(ed_scene_gpu_stats(ed_gpu_scene(t.ed->gpu)).lights == 0);
    KLY_EXPECT(viewport_redness(&t) < lit - 3.0f);
    t.ed->vp.show_lights = true;
    kly_entity_delete(t.ed->ecs, lamp);
    /* a KlyEnvironment overrides the world's node: the scene's env */
    KlyEntity env = kly_editor_create_entity(t.ed, "Environment", kly_v3(10, 0, 10));
    KLY_REQUIRE(env != KLY_ENTITY_NULL);
    kly_set(t.ed->ecs, env, KlyEnvironment, { .exposure = 0.25f, .grade_saturation = 2.5f });
    edt_frames(&t, 2);
    KLY_EXPECT(t.ed->scene.env_set);
    KLY_EXPECT(fabsf(t.ed->scene.env.exposure - 0.25f) < 1e-6f);
    KLY_EXPECT(fabsf(t.ed->scene.env.grade.saturation - 2.5f) < 1e-6f);
    /* a LUT that maps everything to red: the grade applies it */
    uint8_t strip[16 * 4 * 4];
    for (uint32_t i = 0; i < 16 * 4; i++) {
        strip[i * 4 + 0] = 255;
        strip[i * 4 + 1] = strip[i * 4 + 2] = 0;
        strip[i * 4 + 3] = 255;
    }
    char png[800];
    snprintf(png, sizeof png, "%s/red_lut.png", t.dir);
    KLY_REQUIRE(kly_editor_write_png(png, strip, 16, 4));
    const char *paths[] = { png };
    KLY_REQUIRE(kly_editor_import_assets(t.ed, paths, 1, "luts") == 1);
    kly_editor_assets_wait(t.ed);
    uint64_t lut = kly_assets_find(kly_editor_assets(t.ed), "luts/red_lut.png");
    KLY_REQUIRE(lut != 0);
    KlyEnvironmentDesc e;
    kly_editor_environment(t.ed, "Main", &e);
    e.grading = true;
    e.grade_lut = lut;
    e.grade.lut_strength = 1.0f;
    KLY_REQUIRE(kly_editor_set_environment(t.ed, "Main", &e));
    kly_entity_delete(t.ed->ecs, env);
    edt_frames(&t, 4);
    KLY_EXPECT(ed_scene_gpu_stats(ed_gpu_scene(t.ed->gpu)).lut);
    float graded = viewport_redness(&t);
    fprintf(stderr, "    note: redness %.2f with the red LUT\n", (double)graded);
    KLY_EXPECT(graded > base + 60.0f);
    edt_fini(&t);
}
