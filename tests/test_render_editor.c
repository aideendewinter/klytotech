/* The editor viewport through the renderer: the example project's zones
 * draw their real meshes (kit tiles instanced, the crate entity from its
 * cooked model) on the same FULL path as the runtime, proxies only for
 * entities without a mesh, and the selection gets an outline. */
#include "editor/ed_internal.h"
#include "kly/ecs.h"
#include "test_editor_util.h"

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
