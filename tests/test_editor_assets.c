/* The editor's asset database: the Assets panel (thumbnails, search and
 * filter, drag to the viewport, rename / move keeping GUIDs, reimport, cook
 * status), hot reload of recooked meshes and textures in the viewport, and
 * the viewport's tier visuals on real meshes. Assets are generated in code
 * (glTF cubes, PNGs) inside a new project. */
#include "editor/ed_internal.h"
#include "fixtures/asset_fixtures.h"
#include "kly/anim.h"
#include "kly/anim_graph.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/editor_anim.h"
#include "kly/editor_links.h"
#include "kly/editor_modules.h"
#include "kly/editor_ui.h"
#include "kly/module.h"
#include "kly/runtime.h"
#include "kly/world.h"
#include "test_editor_util.h"

/* A 16x16 PNG of one colour (0xRRGGBBAA). */
static void write_png(const char *dir, const char *name, uint32_t rgba) {
    uint8_t px[16 * 16 * 4];
    for (int i = 0; i < 16 * 16; i++) {
        px[i * 4 + 0] = (uint8_t)(rgba >> 24), px[i * 4 + 1] = (uint8_t)(rgba >> 16);
        px[i * 4 + 2] = (uint8_t)(rgba >> 8), px[i * 4 + 3] = 255;
    }
    char path[700];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    KlyStr d = kly_path_dirname(kly_str(path));
    char dd[700];
    snprintf(dd, sizeof dd, "%.*s", KLY_STR_ARG(d));
    kly_fs_mkdirs(dd);
    KLY_CHECK(kly_editor_write_png(path, px, 16, 16));
}

/* A 2 m cube <stem>.gltf: base colour factor `base`, textured with `tex`
 * (a PNG next to it) or not. */
static void write_cube(const char *dir, const char *stem, const float base[4], const char *tex) {
    GPrim prim = { fx_cube_pos, fx_cube_nrm, fx_cube_uv, 24, fx_cube_idx, 36, 0, NULL, NULL, NULL };
    GMesh mesh = { "Cube", &prim, 1, NULL };
    GMat mat = { "Paint", { base[0], base[1], base[2], base[3] }, 0.0f, 0.8f, tex, NULL, 0 };
    GNode node = { "Root", 0, { 0 }, 0, { 0, 0, 0 }, NULL };
    GModel m = { &mesh, 1, &mat, 1, &node, 1 };
    KLY_CHECK(fx_write_gltf(dir, stem, &m));
}

static const char *assets_dir(EdT *t, char *buf, size_t cap) {
    snprintf(buf, cap, "%s/assets", kly_editor_project_root(t->ed));
    return buf;
}

static KlyCookState cook_state(KlyAssetDb *db, KlyAssetRef ref) {
    KlyAssetInfo info;
    return kly_assets_info(db, ref, &info) ? info.cook_state : KLY_COOK_NONE;
}

/* Pixels in a rectangle whose colour is dominated by one channel (0 r, 1 g, 2 b). */
static uint32_t dominant(const EdT *t, KlyEditorRect r, int ch) {
    uint32_t n = 0;
    if (!t->px) return 0;
    for (int y = (int)r.y; y < (int)(r.y + r.h) && y < (int)t->h; y++)
        for (int x = (int)r.x; x < (int)(r.x + r.w) && x < (int)t->w; x++) {
            const uint8_t *p = &t->px[((size_t)y * t->w + (size_t)x) * 4];
            int c = p[ch], o1 = p[(ch + 1) % 3], o2 = p[(ch + 2) % 3];
            if (c > o1 + 50 && c > o2 + 50) n++;
        }
    return n;
}

static bool anchor(EdT *t, const char *name) { return kly_editor_ui_find(t->ed, name, NULL); }

KLY_TEST(editor_assets_panel_browse_place_rename_reimport) {
    EdT t;
    edt_init(&t, "assets_panel", 1280, 800, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Browser", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char dir[700];
    assets_dir(&t, dir, sizeof dir);
    static const float white[4] = { 1, 1, 1, 1 };
    write_png(dir, "tex.png", 0xd04030ff);
    write_cube(dir, "cube", white, "tex.png");
    write_png(dir, "ui/logo.png", 0x3050e0ff);
    char broken[760];
    snprintf(broken, sizeof broken, "%s/broken.gltf", dir);
    KLY_REQUIRE(kly_fs_write(broken, "{ not a gltf", 12));
    kly_editor_assets_wait(t.ed);
    KlyAssetDb *db = kly_editor_assets(t.ed);
    KLY_REQUIRE(db != NULL);
    KlyAssetRef cube = kly_assets_find(db, "cube.gltf"), logo = kly_assets_find(db, "ui/logo.png");
    KlyAssetRef bad = kly_assets_find(db, "broken.gltf");
    KLY_REQUIRE(cube && logo && bad);
    KLY_EXPECT_EQ_INT(cook_state(db, cube), KLY_COOK_READY);
    KLY_EXPECT_EQ_INT(cook_state(db, bad), KLY_COOK_FAILED);

    /* The panel: tiles, a folder, status; thumbnails rendered a few per frame. */
    kly_editor_show_panel(t.ed, "Assets", true);
    for (int i = 0; i < 8; i++) edt_frames(&t, 1); /* thumbnails are made while rendering */
    KLY_EXPECT(anchor(&t, "asset.cube.gltf"));
    KLY_EXPECT(anchor(&t, "asset.tex.png"));
    KLY_EXPECT(anchor(&t, "asset.broken.gltf"));
    KLY_EXPECT(anchor(&t, "assets.folder.ui"));
    KLY_EXPECT(!anchor(&t, "asset.ui/logo.png")); /* inside the folder */
    if (t.rhi) {
        KLY_EXPECT(ed_gpu_thumbnail_count(t.ed->gpu) >= 2); /* the cube and the texture */
        KlyEditorRect tile;
        KLY_REQUIRE(kly_editor_ui_find(t.ed, "asset.tex.png", &tile));
        KLY_EXPECT(dominant(&t, tile, 0) > 200); /* the red texture's thumbnail */
        KLY_REQUIRE(kly_editor_ui_find(t.ed, "asset.cube.gltf", &tile));
        KLY_EXPECT(dominant(&t, tile, 0) > 50); /* the cube, painted with it */
        edt_shot(&t, "assets_panel");
        /* A byte budget: tiles on screen stay, the least recently used of
         * the rest go as soon as the cache is over it. */
        uint32_t made = ed_gpu_thumbnail_count(t.ed->gpu);
        uint64_t one = ed_gpu_thumbnail_bytes(t.ed->gpu) / made;
        ed_gpu_set_thumbnail_budget(t.ed->gpu, one);
        edt_frames(&t, 2);
        KLY_EXPECT_EQ_INT(ed_gpu_thumbnail_count(t.ed->gpu), made); /* all visible */
        kly_editor_show_panel(t.ed, "Assets", false);
        edt_frames(&t, 2);
        KLY_EXPECT_EQ_INT(ed_gpu_thumbnail_count(t.ed->gpu), 1);
        KLY_EXPECT(ed_gpu_thumbnail_bytes(t.ed->gpu) <= one);
        ed_gpu_set_thumbnail_budget(t.ed->gpu, 0);
        kly_editor_show_panel(t.ed, "Assets", true);
        for (int i = 0; i < 8; i++) edt_frames(&t, 1);
        KLY_EXPECT_EQ_INT(ed_gpu_thumbnail_count(t.ed->gpu), made); /* made again on demand */
    }
    /* Folders: double-click to enter, the breadcrumb's root to leave. */
    KLY_REQUIRE(edt_click(&t, "assets.folder.ui", true));
    edt_frames(&t, 5);
    KLY_EXPECT(anchor(&t, "asset.ui/logo.png"));
    KLY_EXPECT(!anchor(&t, "asset.cube.gltf"));
    KLY_REQUIRE(edt_click(&t, "assets.root", false));
    edt_frames(&t, 3);
    KLY_EXPECT(anchor(&t, "asset.cube.gltf"));
    /* Search spans folders. */
    KLY_REQUIRE(edt_click(&t, "assets.search", false));
    edt_frames(&t, 1);
    kly_editor_ui_type(t.ed, "logo");
    edt_frames(&t, 3);
    KLY_EXPECT(anchor(&t, "asset.ui/logo.png"));
    KLY_EXPECT(!anchor(&t, "asset.cube.gltf"));
    for (int i = 0; i < 4; i++) edt_key(&t, KLY_KEY_BACKSPACE, 0);
    edt_frames(&t, 12); /* key events reach ImGui one per frame */
    KLY_EXPECT(anchor(&t, "asset.cube.gltf"));
    /* The failed cook shows in the details; reimport after a fix cooks it. */
    KLY_REQUIRE(edt_click(&t, "asset.broken.gltf", false));
    edt_frames(&t, 2);
    KLY_EXPECT(anchor(&t, "asset.cook_state"));
    KLY_EXPECT(anchor(&t, "asset.cook_error")); /* the importer's reason, stored with the asset */
    KlyAssetInfo bad_info;
    KLY_REQUIRE(kly_assets_info(db, bad, &bad_info) && bad_info.error);
    KLY_EXPECT(strstr(bad_info.error, "broken.gltf") != NULL);
    if (t.px) edt_shot(&t, "assets_failed_cook");
    write_cube(dir, "broken", white, NULL);
    KLY_EXPECT(kly_editor_asset_reimport(t.ed, bad));
    kly_editor_assets_wait(t.ed);
    KLY_EXPECT_EQ_INT(cook_state(db, bad), KLY_COOK_READY);

    /* Drag the cube onto the viewport: an entity with its mesh, one undo step. */
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    uint32_t before = kly_entity_count(ecs);
    edt_frames(&t, 2); /* broken.bin appeared with the fix: the tiles moved */
    KLY_REQUIRE(edt_drag(&t, "asset.cube.gltf", "viewport.image"));
    KlyEntity placed = kly_editor_selected(t.ed);
    KLY_REQUIRE(placed != 0);
    const KlyStaticMesh *sm = kly_get(ecs, placed, KlyStaticMesh);
    KLY_REQUIRE(sm != NULL);
    KLY_EXPECT_EQ_U64(sm->asset, cube);
    KLY_EXPECT(kly_entity_count(ecs) > before);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(!kly_entity_alive(ecs, placed));
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT(kly_entity_alive(ecs, placed));
    /* Placement far outside is clamped to the placement limit. */
    KlyEntity far = kly_editor_place_asset(t.ed, cube, kly_v3(1000, 0, 1000));
    KLY_REQUIRE(far != 0);
    KlyAabb lim = kly_world_zone_bounds(kly_editor_world(t.ed), kly_editor_active_zone(t.ed), KLY_REGION_LIMIT);
    KlyVec3 p = kly_get(ecs, far, KlyTransform)->pos;
    KLY_EXPECT(p.x + 1.0f <= lim.max.x + 1e-3f && p.z + 1.0f <= lim.max.z + 1e-3f);
    edt_frames(&t, 2);

    /* Rename / move with the sidecar: the GUID is kept. */
    KLY_EXPECT(kly_editor_asset_move(t.ed, logo, "textures/logo2.png"));
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "textures/logo2.png"), logo);
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "ui/logo.png"), 0);
    char moved[800];
    snprintf(moved, sizeof moved, "%s/textures/logo2.png.kmeta", dir);
    KLY_EXPECT(kly_fs_exists(moved));
    KLY_EXPECT(!kly_editor_asset_move(t.ed, logo, "../outside.png")); /* stays under assets/ */
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "assets.folder.textures", true));
    edt_frames(&t, 5);
    KLY_EXPECT(anchor(&t, "asset.textures/logo2.png"));
    edt_fini(&t);
}

/* Recooked textures and meshes refresh in the viewport at the editor's poll
 * cadence, without reopening the project. */
KLY_TEST(editor_assets_hot_reload_in_the_viewport) {
    EdT t;
    edt_init(&t, "assets_reload", 1280, 800, true);
    if (!t.rhi) {
        edt_fini(&t);
        return;
    }
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Reload", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char dir[700];
    assets_dir(&t, dir, sizeof dir);
    static const float white[4] = { 1, 1, 1, 1 };
    write_png(dir, "paint.png", 0xe02020ff);
    write_cube(dir, "box", white, "paint.png");
    kly_editor_assets_wait(t.ed);
    KlyAssetDb *db = kly_editor_assets(t.ed);
    KlyAssetRef box = kly_assets_find(db, "box.gltf");
    KLY_REQUIRE(box != 0);
    KlyEntity e = kly_editor_place_asset(t.ed, box, kly_v3(64, 2, 60));
    KLY_REQUIRE(e != 0);
    kly_get_mut(kly_editor_ecs(t.ed), e, KlyTransform)->scale = kly_v3(3, 3, 3);
    kly_editor_select(t.ed, 0);
    t.ed->vp.cam.pos = kly_v3(64, 5, 74);
    t.ed->vp.cam.yaw = 0;
    t.ed->vp.cam.pitch = -0.2f;
    edt_frames(&t, 4);
    KlyEditorRect vp;
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "viewport.image", &vp));
    uint32_t red = dominant(&t, vp, 0);
    fprintf(stderr, "    note: red pixels before the recook: %u\n", red);
    KLY_EXPECT(red > 2000);
    edt_shot(&t, "hot_reload_before");
    /* The texture changes on disk: the editor's poll notices it, the cook
     * runs in the background, the viewport shows the new image. */
    write_png(dir, "paint.png", 0x20c040ff);
    uint32_t green = 0;
    for (int i = 0; i < 600 && green < 2000; i++) {
        edt_frames(&t, 1);
        green = dominant(&t, vp, 1);
        if (green < 2000) kly_thread_sleep_ms(5);
    }
    fprintf(stderr, "    note: green pixels after the texture recook: %u\n", green);
    KLY_EXPECT(green > 2000);
    KLY_EXPECT(dominant(&t, vp, 0) < red / 4);
    edt_shot(&t, "hot_reload_texture");
    /* The model changes (untextured, blue): its zone is recooked from the
     * remapped model. */
    static const float blue[4] = { 0.1f, 0.2f, 1.0f, 1 };
    write_cube(dir, "box", blue, NULL);
    uint32_t b = 0;
    for (int i = 0; i < 600 && b < 2000; i++) {
        edt_frames(&t, 1);
        b = dominant(&t, vp, 2);
        if (b < 2000) kly_thread_sleep_ms(5);
    }
    fprintf(stderr, "    note: blue pixels after the model recook: %u\n", b);
    KLY_EXPECT(b > 2000);
    edt_shot(&t, "hot_reload_model");
    edt_fini(&t);
}

/* Full neighbours' meshes are tinted and LOD zones desaturated on the real
 * render; clicking a locked mesh offers "Make this zone active". */
KLY_TEST(editor_viewport_tiers_on_real_meshes) {
    EdT t;
    edt_init(&t, "assets_tiers", 1280, 800, true);
    if (!t.rhi) {
        edt_fini(&t);
        return;
    }
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Tiers", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char dir[700];
    assets_dir(&t, dir, sizeof dir);
    static const float white[4] = { 0.9f, 0.9f, 0.9f, 1 };
    write_cube(dir, "block", white, NULL);
    kly_editor_assets_wait(t.ed);
    KlyAssetRef block = kly_assets_find(kly_editor_assets(t.ed), "block.gltf");
    KLY_REQUIRE(block != 0);
    KlyWorld *w = kly_editor_world(t.ed);
    KlyZoneKey home = 0, east = 0, west = 0;
    KlyIVec3 ce = kly_iv3(1, 0, 0), cw = kly_iv3(-1, 0, 0);
    KLY_REQUIRE(kly_world_zone_create(w, &ce, 1, "East", &east));
    KLY_REQUIRE(kly_world_zone_create(w, &cw, 1, "West", &west));
    /* a block in the east zone, near the shared face */
    KLY_REQUIRE(kly_editor_set_active_zone(t.ed, "Main", ce));
    KlyEntity east_block = kly_editor_place_asset(t.ed, block, kly_v3(6, 0, 60));
    KLY_REQUIRE(east_block != 0);
    kly_editor_save(t.ed);
    KLY_REQUIRE(kly_editor_set_active_zone(t.ed, "Main", kly_iv3(0, 0, 0)));
    home = kly_editor_active_zone(t.ed);
    KlyEntity home_block = kly_editor_place_asset(t.ed, block, kly_v3(122, 0, 68));
    KLY_REQUIRE(home_block != 0);
    kly_project_edge_set_symmetric(kly_editor_project(t.ed), home, west, KLY_EDGE_LOD);
    KLY_REQUIRE(kly_editor_set_active_zone(t.ed, "Main", kly_iv3(0, 0, 0)));
    KLY_EXPECT_EQ_INT(kly_editor_zone_tier(t.ed, east), KLY_EDITOR_TIER_FULL);
    KLY_EXPECT_EQ_INT(kly_editor_zone_tier(t.ed, west), KLY_EDITOR_TIER_LOD);
    kly_editor_select(t.ed, 0);
    /* looking along +X across the shared face */
    t.ed->vp.cam.pos = kly_v3(112, 4, 64);
    t.ed->vp.cam.yaw = -KLY_PI / 2;
    t.ed->vp.cam.pitch = -0.12f;
    t.ed->vp.show_grid = false;
    edt_frames(&t, 4);
    EdSceneGpuStats st = ed_scene_gpu_stats(ed_gpu_scene(t.ed->gpu));
    KLY_EXPECT(st.meshes >= 2);
    KLY_EXPECT(st.tinted_zones >= 2);
    float hx, hy, ex, ey;
    KLY_REQUIRE(ed_viewport_project(t.ed, kly_v3(122, 1, 68), &hx, &hy));
    KLY_REQUIRE(ed_viewport_project(t.ed, kly_v3(128 + 6, 1, 60), &ex, &ey));
    uint32_t hp = edt_pixel(&t, hx, hy), ep = edt_pixel(&t, ex, ey);
    const EdTheme *th = t.ed->light ? &t.ed->theme_light : &t.ed->theme_dark;
    uint32_t tint = th->colors[ED_COL_TIER_FULL];
    fprintf(stderr, "    note: active block %08x, Full neighbour block %08x, tint %08x\n", hp, ep, tint);
    /* the neighbour's block moved towards the tint colour */
    int dh = 0, de = 0;
    for (int s = 8; s <= 24; s += 8) {
        int tc = (int)((tint >> s) & 0xff);
        dh += abs((int)((hp >> s) & 0xff) - tc);
        de += abs((int)((ep >> s) & 0xff) - tc);
    }
    KLY_EXPECT(de + 12 < dh);
    edt_shot(&t, "tiers_full");
    /* LOD: the west zone's footprint is grey. */
    t.ed->vp.cam.pos = kly_v3(10, 30, 64);
    t.ed->vp.cam.yaw = KLY_PI / 2;
    t.ed->vp.cam.pitch = -0.6f;
    edt_frames(&t, 3);
    float lx, ly;
    KLY_REQUIRE(ed_viewport_project(t.ed, kly_v3(-40, 0.2f, 64), &lx, &ly));
    uint32_t lp = edt_pixel(&t, lx, ly);
    int r = (int)(lp >> 24), g = (int)((lp >> 16) & 0xff), b = (int)((lp >> 8) & 0xff);
    fprintf(stderr, "    note: LOD footprint %08x\n", lp);
    KLY_EXPECT(abs(r - g) < 14 && abs(g - b) < 14);
    edt_shot(&t, "tiers_lod");
    /* Clicking the Full neighbour's mesh: locked, "Make this zone active". */
    t.ed->vp.cam.pos = kly_v3(112, 4, 64);
    t.ed->vp.cam.yaw = -KLY_PI / 2;
    t.ed->vp.cam.pitch = -0.12f;
    edt_frames(&t, 2);
    KLY_REQUIRE(ed_viewport_project(t.ed, kly_v3(128 + 6, 1, 60), &ex, &ey));
    kly_editor_ui_click(t.ed, ex, ey, false);
    edt_frames(&t, 3);
    KLY_EXPECT(strstr(kly_editor_ui_message(t.ed), "belongs to zone") != NULL);
    KLY_REQUIRE(edt_click(&t, "Make this zone active", false));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_U64(kly_editor_active_zone(t.ed), east);
    KLY_EXPECT_EQ_U64(kly_editor_selected(t.ed), east_block);
    edt_fini(&t);
}

/* Moving a .gltf takes the buffer and images it names by relative URI, so
 * the file itself never needs rewriting; when one can't follow (another
 * model uses it), nothing moves. */
KLY_TEST(editor_assets_move_gltf_with_its_files) {
    EdT t;
    edt_init(&t, "assets_move", 640, 480, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Mover", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char dir[700];
    assets_dir(&t, dir, sizeof dir);
    static const float white[4] = { 1, 1, 1, 1 };
    write_png(dir, "models/tex.png", 0x30d040ff);
    write_cube(dir, "models/cube", white, "tex.png");
    kly_editor_assets_wait(t.ed);
    KlyAssetDb *db = kly_editor_assets(t.ed);
    KlyAssetRef cube = kly_assets_find(db, "models/cube.gltf"), bin = kly_assets_find(db, "models/cube.bin");
    KlyAssetRef tex = kly_assets_find(db, "models/tex.png");
    KLY_REQUIRE(cube && bin && tex);
    KLY_EXPECT_EQ_INT(cook_state(db, cube), KLY_COOK_READY);
    char p[800];
    snprintf(p, sizeof p, "%s/models/cube.gltf", dir);
    size_t n0;
    char *before = kly_fs_read(p, &n0);
    KLY_REQUIRE(before);

    KLY_EXPECT(kly_editor_asset_move(t.ed, cube, "props/crate.gltf"));
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "props/crate.gltf"), cube);
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "props/cube.bin"), bin); /* GUIDs kept: sidecars moved too */
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "props/tex.png"), tex);
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "models/cube.bin"), 0);
    snprintf(p, sizeof p, "%s/props/crate.gltf", dir);
    size_t n1;
    char *after = kly_fs_read(p, &n1);
    KLY_REQUIRE(after);
    KLY_EXPECT(n0 == n1 && memcmp(before, after, n0) == 0); /* nothing rewritten */
    kly_free(before);
    kly_free(after);
    kly_editor_assets_wait(t.ed);
    KLY_EXPECT_EQ_INT(cook_state(db, cube), KLY_COOK_READY); /* still finds its buffer */

    /* A second model shares the texture: the first can't take it away. */
    write_cube(dir, "props/other", white, "tex.png");
    kly_editor_assets_wait(t.ed);
    KLY_REQUIRE(kly_assets_find(db, "props/other.gltf"));
    KLY_EXPECT(!kly_editor_asset_move(t.ed, cube, "elsewhere/crate.gltf"));
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "props/crate.gltf"), cube);
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "props/cube.bin"), bin);
    snprintf(p, sizeof p, "%s/elsewhere/cube.bin", dir);
    KLY_EXPECT(!kly_fs_exists(p));
    /* Renaming within the folder carries nothing. */
    KLY_EXPECT(kly_editor_asset_move(t.ed, cube, "props/crate2.gltf"));
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "props/cube.bin"), bin);
    edt_fini(&t);
}

/* <dir>/<stem>.glb from the fixture's <stem>.gltf: its buffer and the PNG
 * it names (`png`) packed into the GLB's binary chunk, the image named by
 * a buffer view (as Blender exports a .glb). */
static bool pack_glb(const char *dir, const char *stem, const char *png) {
    char path[800];
    snprintf(path, sizeof path, "%s/%s.gltf", dir, stem);
    char *json = kly_fs_read(path, NULL);
    snprintf(path, sizeof path, "%s/%s.bin", dir, stem);
    size_t bn = 0, pn = 0;
    char *bin = kly_fs_read(path, &bn);
    snprintf(path, sizeof path, "%s/%s", dir, png);
    char *img = kly_fs_read(path, &pn);
    if (!json || !bin || !img) return false;
    size_t off = (bn + 3) & ~(size_t)3, total = (off + pn + 3) & ~(size_t)3;
    uint32_t views = 0;
    for (const char *q = strstr(json, "\"bufferViews\":["); q && (q = strstr(q + 1, "{\"buffer\":0")); views++) {}
    KlyStrBuf js = { 0 };
    for (const char *q = json; *q;) {
        char from[200];
        snprintf(from, sizeof from, "{\"uri\":\"%s.bin\",\"byteLength\":%u}", stem, (unsigned)bn);
        char img_uri[200];
        snprintf(img_uri, sizeof img_uri, "{\"uri\":\"%s\"}", png);
        if (!strncmp(q, from, strlen(from))) {
            kly_sb_appendf(&js, "{\"byteLength\":%u}", (unsigned)total);
            q += strlen(from);
        } else if (!strncmp(q, "],\"accessors\"", 13)) {
            kly_sb_appendf(&js, ",{\"buffer\":0,\"byteOffset\":%u,\"byteLength\":%u}],\"accessors\"", (unsigned)off,
                           (unsigned)pn);
            q += 13;
        } else if (!strncmp(q, img_uri, strlen(img_uri))) {
            kly_sb_appendf(&js, "{\"name\":\"paint\",\"bufferView\":%u,\"mimeType\":\"image/png\"}", views);
            q += strlen(img_uri);
        } else {
            kly_sb_append_char(&js, *q++);
        }
    }
    while (js.len % 4) kly_sb_append_char(&js, ' ');
    uint32_t jl = (uint32_t)js.len, bl = (uint32_t)total, len = 12 + 8 + jl + 8 + bl;
    uint8_t *glb = kly_alloc(len);
    memset(glb, 0, len);
    uint32_t hdr[5] = { 0x46546C67u, 2, len, jl, 0x4E4F534Au };
    memcpy(glb, hdr, 20);
    memcpy(glb + 20, kly_sb_cstr(&js), jl);
    uint32_t bh[2] = { bl, 0x004E4942u };
    memcpy(glb + 20 + jl, bh, 8);
    memcpy(glb + 28 + jl, bin, bn);
    memcpy(glb + 28 + jl + off, img, pn);
    snprintf(path, sizeof path, "%s/%s.glb", dir, stem);
    bool ok = kly_fs_write(path, glb, len);
    kly_free(glb);
    kly_sb_free(&js);
    kly_free(json);
    kly_free(bin);
    kly_free(img);
    return ok;
}

/* Import Assets unpacks a .glb with an embedded image into its own folder:
 * a .gltf, its .bin and the image as a file, so the image is an asset and
 * the model cooks textured, without the "embedded image" warning. */
KLY_TEST(editor_assets_import_glb_unpacks_images) {
    EdT t;
    edt_init(&t, "assets_glb", 640, 480, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Packed", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char src[700];
    snprintf(src, sizeof src, "%s/outside", t.dir);
    static const float white[4] = { 1, 1, 1, 1 };
    write_png(src, "wood.png", 0x8a5a30ff);
    write_cube(src, "box", white, "wood.png");
    KLY_REQUIRE(pack_glb(src, "box", "wood.png"));
    char glb[800];
    snprintf(glb, sizeof glb, "%s/box.glb", src);
    const char *one[1] = { glb };
    KLY_EXPECT_EQ_INT(kly_editor_import_assets(t.ed, one, 1, NULL), 1);
    char dir[700], p[900];
    assets_dir(&t, dir, sizeof dir);
    snprintf(p, sizeof p, "%s/box/box.gltf", dir);
    KLY_EXPECT(kly_fs_exists(p));
    snprintf(p, sizeof p, "%s/box/box.bin", dir);
    KLY_EXPECT(kly_fs_exists(p));
    snprintf(p, sizeof p, "%s/box/paint.png", dir);
    KLY_EXPECT(kly_fs_exists(p));
    snprintf(p, sizeof p, "%s/box.glb", dir);
    KLY_EXPECT(!kly_fs_exists(p)); /* not copied as it was */
    kly_editor_assets_poll(t.ed);
    kly_editor_assets_wait(t.ed);
    KlyAssetDb *db = kly_editor_assets(t.ed);
    KlyAssetRef model = kly_assets_find(db, "box/box.gltf");
    KLY_REQUIRE(model && kly_assets_find(db, "box/paint.png"));
    KLY_EXPECT_EQ_INT(cook_state(db, model), KLY_COOK_READY);
    KlyAssetInfo info;
    KLY_REQUIRE(kly_assets_info(db, model, &info));
    KLY_EXPECT_EQ_INT(info.warnings, 0);
    edt_fini(&t);
}

/* A .blend is exported in the background: with a stand-in for Blender
 * that takes over a second (it writes the export folder only at its end,
 * as Blender would after its work), editor frames don't wait for it; the
 * export folder's contents come in with a poll after the export finished,
 * whole, and cook. */
KLY_TEST(editor_assets_blend_export_runs_in_the_background) {
#ifdef _WIN32
    fprintf(stderr, "    note: the stand-in Blender is a shell script, skipped on Windows\n");
#else
    EdT t;
    edt_init(&t, "assets_blend", 640, 480, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Blends", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char dir[700], fake[700], script[700], png[700], blend[760];
    assets_dir(&t, dir, sizeof dir);
    snprintf(png, sizeof png, "%s/look_src.png", t.dir);
    write_png(t.dir, "look_src.png", 0x40c060ff);
    snprintf(script, sizeof script, "%s/blend_export.py", t.dir);
    KLY_REQUIRE(kly_fs_write(script, "# stand-in\n", 11));
    snprintf(fake, sizeof fake, "%s/fake-blender", t.dir);
    char src[1200];
    int n = snprintf(src, sizeof src,
                     "#!/bin/sh\n"
                     "for a in \"$@\"; do out=\"$a\"; done\n" /* the last argument: the export folder */
                     "sleep 1.5\n"
                     "mkdir -p \"$out\"\n"
                     "cp '%s' \"$out/look.png\"\n"
                     "printf 'look.png\\nok\\n' > \"$out/.manifest\"\n",
                     png);
    KLY_REQUIRE(kly_fs_write(fake, src, (size_t)n));
    const char *chmod_argv[] = { "chmod", "+x", fake, NULL };
    KlyStrBuf out = { 0 };
    int code = -1;
    KLY_REQUIRE(kly_module_run_process(chmod_argv, &out, &code) && code == 0);
    kly_sb_free(&out);
    setenv("KLY_BLENDER", fake, 1);
    setenv("KLY_BLENDER_SCRIPT", script, 1);
    kly_editor_assets_wait(t.ed); /* the export the database opened with is done */
    uint32_t runs0 = ed_asset_blend_exports(t.ed);
    snprintf(blend, sizeof blend, "%s/thing.blend", dir);
    KLY_REQUIRE(kly_fs_write(blend, "BLENDER-v405", 12));
    KlyAssetDb *db = kly_editor_assets(t.ed);
    KLY_REQUIRE(db);
    uint64_t worst = 0, t0 = kly_time_ns();
    bool seen_running = false, early = false;
    while (kly_time_ns() - t0 < 20000000000ull) {
        uint64_t f0 = kly_time_ns();
        kly_editor_frame(t.ed, 1.0f / 60.0f, t.w, t.h);
        uint64_t ft = kly_time_ns() - f0;
        worst = ft > worst ? ft : worst;
        bool running = ed_asset_blend_exporting(t.ed);
        seen_running |= running;
        bool have = kly_assets_find(db, "thing.blend.export/look.png") != 0;
        if (have && ed_asset_blend_exports(t.ed) == runs0) early = true; /* scanned before the export ended */
        if (have && ed_asset_blend_exports(t.ed) > runs0) break;
        kly_thread_sleep_ms(5);
    }
    fprintf(stderr, "    blend export: slowest frame %.0f ms while exporting\n", (double)worst / 1e6);
    KLY_EXPECT(seen_running);
    KLY_EXPECT(!early);
    KLY_EXPECT(worst < 1000000000ull); /* the stand-in takes 1.5 s: no frame waited for it */
    KlyAssetRef look = kly_assets_find(db, "thing.blend.export/look.png");
    KLY_REQUIRE(look);
    kly_editor_assets_wait(t.ed);
    KLY_EXPECT_EQ_INT(cook_state(db, look), KLY_COOK_READY);
    unsetenv("KLY_BLENDER");
    unsetenv("KLY_BLENDER_SCRIPT");
    edt_fini(&t);
#endif
}

#ifndef _WIN32 /* the tests that use it are skipped on Windows */
/* A stand-in Blender (a shell script): its export copies src into the
 * export folder as name, as Blender writes its .glb. */
static bool fake_blender(const char *dir, const char *src, const char *name, char *fake, size_t cap) {
    snprintf(fake, cap, "%s/fake-blender", dir);
    char text[1600];
    int n = snprintf(text, sizeof text,
                     "#!/bin/sh\n"
                     "for a in \"$@\"; do out=\"$a\"; done\n"
                     "mkdir -p \"$out\"\n"
                     "cp '%s' \"$out/%s\"\n"
                     "printf '%s\\nok\\n' > \"$out/.manifest\"\n",
                     src, name, name);
    if (!kly_fs_write(fake, text, (size_t)n)) return false;
    const char *chmod_argv[] = { "chmod", "+x", fake, NULL };
    KlyStrBuf out = { 0 };
    int code = -1;
    bool ok = kly_module_run_process(chmod_argv, &out, &code) && code == 0;
    kly_sb_free(&out);
    return ok;
}
#endif

/* Blender's location is an editor preference (Tools > Blender Location,
 * kept in editor.kdl): exports run the Blender it names; empty finds one
 * ($KLY_BLENDER, PATH, the usual install folders). */
KLY_TEST(editor_assets_blender_location_preference) {
#ifdef _WIN32
    fprintf(stderr, "    note: the stand-in Blender is a shell script, skipped on Windows\n");
#else
    EdT t;
    edt_init(&t, "assets_blender_pref", 900, 600, false);
    /* detection: $KLY_BLENDER, else blender on PATH */
    char found[1024], bin[700], exe[760];
    snprintf(bin, sizeof bin, "%s/bin", t.dir);
    kly_fs_mkdirs(bin);
    snprintf(exe, sizeof exe, "%s/blender", bin);
    KLY_REQUIRE(kly_fs_write(exe, "#!/bin/sh\n", 10));
    const char *old_path = getenv("PATH");
    char *saved_path = kly_strdup(old_path ? old_path : "");
    char path[2048];
    snprintf(path, sizeof path, "%s:%s", bin, saved_path);
    setenv("PATH", path, 1);
    unsetenv("KLY_BLENDER");
    KLY_EXPECT(kly_module_find_blender(found, sizeof found));
    KLY_EXPECT_STR(found, exe);
    setenv("KLY_BLENDER", "/opt/elsewhere/blender", 1);
    KLY_EXPECT(kly_module_find_blender(found, sizeof found));
    KLY_EXPECT_STR(found, "/opt/elsewhere/blender");
    unsetenv("KLY_BLENDER");
    setenv("PATH", saved_path, 1);
    kly_free(saved_path);
    /* the preference: the menu command opens the dialog */
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Blends", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KLY_EXPECT_STR(kly_editor_blender(t.ed), "");
    KLY_REQUIRE(kly_editor_run_command(t.ed, "tools.blender"));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "prefs.blender.path", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "prefs.blender.detect", NULL));
    KLY_REQUIRE(edt_click(&t, "prefs.blender.cancel", false));
    edt_frames(&t, 4);
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "prefs.blender.path", NULL));
    /* set to a stand-in: the next export runs it */
    char dir[700], src[760], fake[760], blend[760];
    assets_dir(&t, dir, sizeof dir);
    snprintf(src, sizeof src, "%s/look_src.png", t.dir);
    write_png(t.dir, "look_src.png", 0x40c060ff);
    char script[760];
    snprintf(script, sizeof script, "%s/blend_export.py", t.dir);
    KLY_REQUIRE(kly_fs_write(script, "# stand-in\n", 11));
    setenv("KLY_BLENDER_SCRIPT", script, 1);
    KLY_REQUIRE(fake_blender(t.dir, src, "look.png", fake, sizeof fake));
    kly_editor_set_blender(t.ed, fake);
    KLY_EXPECT_STR(kly_editor_blender(t.ed), fake);
    char cfg[760];
    snprintf(cfg, sizeof cfg, "%s/config/editor.kdl", t.dir);
    char *text = kly_fs_read(cfg, NULL);
    KLY_EXPECT(text && strstr(text, "blender") && strstr(text, "fake-blender"));
    kly_free(text);
    snprintf(blend, sizeof blend, "%s/thing.blend", dir);
    KLY_REQUIRE(kly_fs_write(blend, "BLENDER-v405", 12));
    kly_editor_assets_wait(t.ed);
    KLY_EXPECT(kly_assets_find(kly_editor_assets(t.ed), "thing.blend.export/look.png") != 0);
    unsetenv("KLY_BLENDER_SCRIPT");
    edt_fini(&t);
    /* a new editor reads it back */
    edt_init(&t, "assets_blender_pref2", 640, 480, false);
    edt_fini(&t);
#endif
}

/* Files dropped from the OS: imported into the folder the Assets panel
 * shows; a model dropped on the viewport is placed where it landed once
 * it has cooked, playing its first animation (a .blend once exported, its
 * .glb carrying the actions). */
KLY_TEST(editor_assets_os_drop_imports_and_places) {
#ifdef _WIN32
    fprintf(stderr, "    note: the stand-in Blender is a shell script, skipped on Windows\n");
#else
    EdT t;
    edt_init(&t, "assets_drop", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Drops", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    edt_frames(&t, 3);
    KlyAssetDb *db = kly_editor_assets(t.ed);
    KLY_REQUIRE(db);
    /* outside the viewport: imported, nothing placed */
    char png[700];
    snprintf(png, sizeof png, "%s/swatch.png", t.dir);
    write_png(t.dir, "swatch.png", 0xff8000ff);
    KLY_EXPECT(kly_editor_drop_file(t.ed, png, 2.0f, 2.0f));
    KLY_EXPECT(kly_assets_find(db, "swatch.png") != 0);
    KLY_EXPECT_EQ_INT(kly_editor_drops_pending(t.ed), 0);
    KLY_EXPECT(!kly_editor_drop_file(t.ed, "/no/such/file.glb", 2.0f, 2.0f));
    /* the animated greeter on the viewport */
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    KlyStr repo = kly_path_dirname(tests);
    char greeter[700];
    snprintf(greeter, sizeof greeter, "%.*s%sexamples/jac/assets/kit/greeter.gltf", (int)repo.len, repo.ptr, repo.len ? "/" : "");
    KLY_REQUIRE(kly_fs_exists(greeter));
    KlyEditor *ed = t.ed;
    float cx = ed->vp.x + ed->vp.w * 0.5f, cy = ed->vp.y + ed->vp.h * 0.6f;
    KLY_REQUIRE(ed->vp.w > 0);
    KLY_EXPECT(kly_editor_drop_file(ed, greeter, cx, cy));
    KLY_EXPECT_EQ_INT(kly_editor_drops_pending(ed), 1);
    for (int i = 0; i < 600 && kly_editor_drops_pending(ed); i++) {
        kly_editor_frame(ed, 1.0f / 60.0f, t.w, t.h);
        kly_thread_sleep_ms(5);
    }
    KLY_EXPECT_EQ_INT(kly_editor_drops_pending(ed), 0);
    KlyEcs *ecs = kly_editor_ecs(ed);
    KlyEntity placed = kly_editor_selected(ed);
    KLY_REQUIRE(placed);
    KLY_EXPECT_STR(kly_entity_name(ecs, placed), "greeter");
    const KlyAnimPlayer *pl = kly_get(ecs, placed, KlyAnimPlayer);
    if (pl) fprintf(stderr, "    placed clip %llx, model %llx\n", (unsigned long long)pl->clip, (unsigned long long)kly_assets_find(db, "greeter/greeter.gltf"));
    KLY_EXPECT(pl && pl->clip == kly_anim_model_clip_id(kly_assets_find(db, "greeter/greeter.gltf"), 0));
    /* a .blend: imported, exported by (a stand-in) Blender, placed with its animation */
    char src_dir[700], fake[760], script[760], blend[760];
    snprintf(src_dir, sizeof src_dir, "%s/src", t.dir);
    kly_fs_mkdirs(src_dir);
    snprintf(script, sizeof script, "%s/blend_export.py", t.dir);
    KLY_REQUIRE(kly_fs_write(script, "# stand-in\n", 11));
    setenv("KLY_BLENDER_SCRIPT", script, 1);
    KLY_REQUIRE(fake_blender(t.dir, greeter, "hero.gltf", fake, sizeof fake));
    kly_editor_set_blender(ed, fake);
    snprintf(blend, sizeof blend, "%s/hero.blend", src_dir);
    KLY_REQUIRE(kly_fs_write(blend, "BLENDER-v405", 12));
    KLY_EXPECT(kly_editor_drop_file(ed, blend, cx, cy));
    KLY_EXPECT(kly_assets_find(db, "hero.blend") != 0);
    for (int i = 0; i < 2000 && kly_editor_drops_pending(ed); i++) {
        kly_editor_frame(ed, 1.0f / 60.0f, t.w, t.h);
        kly_thread_sleep_ms(5);
    }
    KLY_EXPECT_EQ_INT(kly_editor_drops_pending(ed), 0);
    placed = kly_editor_selected(ed);
    KLY_REQUIRE(placed);
    KLY_EXPECT_STR(kly_entity_name(ecs, placed), "hero");
    pl = kly_get(ecs, placed, KlyAnimPlayer);
    KLY_EXPECT(pl && pl->clip == kly_anim_model_clip_id(kly_assets_find(db, "hero.blend.export/hero.gltf"), 0));
    KLY_EXPECT(!kly_has(ecs, placed, KlyAnimator)); /* not an empty animator */
    unsetenv("KLY_BLENDER_SCRIPT");
    edt_fini(&t);
#endif
}

/* Double-click in the Assets panel opens each kind of project file in its
 * editor and shows that panel: effects, splines, timelines, animation
 * graphs, tilesets, characters, UI layouts and scripts. */
static bool opens_in(EdT *t, const char *rel, const char *panel) {
    kly_editor_show_panel(t->ed, panel, false);
    edt_frames(t, 1);
    bool ok = ed_open_project_file(t->ed, rel);
    edt_frames(t, 1);
    bool shown = kly_editor_panel_open(t->ed, panel);
    if (!ok || !shown) fprintf(stderr, "    %s: %s, %s %s\n", rel, ok ? "opened" : "not opened", panel, shown ? "shown" : "hidden");
    return ok && shown;
}

KLY_TEST(editor_assets_double_click_opens_each_kind_in_its_editor) {
    EdT t;
    edt_init(&t, "assets_open", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Opener", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KLY_REQUIRE(kly_editor_new_effect(t.ed, "glow", NULL));
    KLY_REQUIRE(kly_editor_spline_new(t.ed, "path") != 0);
    KLY_REQUIRE(kly_editor_timeline_new(t.ed, "intro", false) != 0);
    KLY_REQUIRE(kly_editor_anim_graph_new(t.ed, "walker"));
    KLY_REQUIRE(kly_editor_new_tileset(t.ed, "rooms", false));
    KLY_REQUIRE(kly_editor_ui_new_layout(t.ed, "ui/hud.kui"));
    char why[200];
    KLY_REQUIRE(kly_editor_new_script(t.ed, "Door", 0, why, sizeof why));
    kly_editor_assets_wait(t.ed);
    KLY_EXPECT(kly_editor_new_character(t.ed, "hero") != 0);
    kly_editor_assets_wait(t.ed);
    KLY_EXPECT(opens_in(&t, "assets/fx/glow.kfx", "Effects"));
    KLY_EXPECT(opens_in(&t, "assets/anim/path.kspline", "Splines"));
    KLY_EXPECT(opens_in(&t, "assets/cutscenes/intro.ktimeline", "Timeline"));
    KLY_EXPECT(opens_in(&t, "assets/anim/walker.kgraph", "Graph"));
    KLY_EXPECT(opens_in(&t, "tilesets/rooms.ktiles", "Tileset"));
    KLY_EXPECT(opens_in(&t, "assets/characters/hero.kchar", "Character"));
    KLY_EXPECT(opens_in(&t, "ui/hud.kui", "UI Layout"));
    KLY_EXPECT(opens_in(&t, "scripts/Door.c", "Code"));
    KLY_EXPECT(!ed_open_project_file(t.ed, "assets/missing.kfx"));
    /* the panel lists ui/ and tilesets/ files beside the assets; a
     * double-click on one opens it */
    kly_editor_show_panel(t.ed, "UI Layout", false);
    kly_editor_show_panel(t.ed, "Assets", true);
    edt_frames(&t, 70); /* the panel polls the folders about once a second */
    KLY_EXPECT(anchor(&t, "assets.file.tilesets/rooms.ktiles"));
    if (edt_click(&t, "assets.file.ui/hud.kui", true)) {
        edt_frames(&t, 5);
        KLY_EXPECT(kly_editor_panel_open(t.ed, "UI Layout"));
    }
    edt_fini(&t);
}

/* The Other filter lists everything that isn't a model, image or audio:
 * materials, characters, graphs and files of no known type. */
KLY_TEST(editor_assets_other_filter_lists_materials_characters_and_graphs) {
    EdT t;
    edt_init(&t, "assets_other", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Other", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char dir[700], p[800];
    assets_dir(&t, dir, sizeof dir);
    write_png(dir, "tex.png", 0xd04030ff);
    static const char *const others[] = { "stone.kmat", "hero.kchar", "walk.kgraph", "notes.txt" };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(others); i++) {
        snprintf(p, sizeof p, "%s/%s", dir, others[i]);
        KLY_REQUIRE(kly_fs_write(p, "x", 1));
    }
    kly_editor_assets_wait(t.ed);
    kly_editor_show_panel(t.ed, "Assets", true);
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "assets.filter", false));
    edt_frames(&t, 3); /* a combo's popup is placed on its second frame */
    KLY_REQUIRE(edt_click(&t, "Other", false));
    edt_frames(&t, 3);
    char an[300];
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(others); i++) {
        snprintf(an, sizeof an, "asset.%s", others[i]);
        KLY_EXPECT(anchor(&t, an));
    }
    KLY_EXPECT(!anchor(&t, "asset.tex.png"));
    edt_fini(&t);
}

/* Rename / Move is one undo step: undo moves the file and its sidecar back
 * (GUID kept), redo moves it again. Reimport asks first. */
KLY_TEST(editor_assets_move_is_undoable_and_reimport_confirms) {
    EdT t;
    edt_init(&t, "assets_move_undo", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "MoveUndo", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char dir[700], p[800];
    assets_dir(&t, dir, sizeof dir);
    write_png(dir, "logo.png", 0x3050e0ff);
    kly_editor_assets_wait(t.ed);
    KlyAssetDb *db = kly_editor_assets(t.ed);
    KlyAssetRef logo = kly_assets_find(db, "logo.png");
    KLY_REQUIRE(logo != 0);
    KLY_REQUIRE(kly_editor_asset_move(t.ed, logo, "ui/logo2.png"));
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "ui/logo2.png"), logo);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "logo.png"), logo);
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "ui/logo2.png"), 0);
    snprintf(p, sizeof p, "%s/logo.png.kmeta", dir);
    KLY_EXPECT(kly_fs_exists(p));
    KLY_REQUIRE(kly_editor_redo(t.ed));
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "ui/logo2.png"), logo);
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "logo.png"), 0);

    /* Reimport shows a confirmation before it cooks */
    KLY_REQUIRE(kly_editor_undo(t.ed));
    kly_editor_show_panel(t.ed, "Assets", true);
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "asset.logo.png", false));
    edt_frames(&t, 2);
    KLY_EXPECT(!anchor(&t, "asset.reimport_confirm"));
    /* the details are below the tiles: scrolled into the panel first */
    KLY_REQUIRE(edt_scroll_to_bottom_panel(&t, "asset.reimport"));
    KLY_REQUIRE(edt_click(&t, "asset.reimport", false));
    edt_frames(&t, 2);
    KLY_EXPECT(anchor(&t, "asset.reimport_confirm"));
    KLY_REQUIRE(edt_scroll_to_bottom_panel(&t, "asset.reimport_confirm"));
    KLY_REQUIRE(edt_click(&t, "asset.reimport_confirm", false));
    edt_frames(&t, 3); /* the click's own frame still draws the row */
    KLY_EXPECT(!anchor(&t, "asset.reimport_confirm"));
    edt_fini(&t);
}

/* An asset tile's right-click menu: Delete moves the file and its sidecar
 * to .klyto/trash as one undo step; undo brings it back with its GUID. */
KLY_TEST(editor_assets_context_menu_deletes_to_the_trash) {
    EdT t;
    edt_init(&t, "assets_delete", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Delete", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char dir[700], p[900];
    assets_dir(&t, dir, sizeof dir);
    write_png(dir, "crate.png", 0x60a040ff);
    kly_editor_assets_wait(t.ed);
    KlyAssetDb *db = kly_editor_assets(t.ed);
    KlyAssetRef crate = kly_assets_find(db, "crate.png");
    KLY_REQUIRE(crate != 0);
    kly_editor_show_panel(t.ed, "Assets", true);
    edt_frames(&t, 3);
    /* right-click the tile, then Delete */
    KlyEditorRect r;
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "asset.crate.png", &r));
    KlyEvent m = { .type = KLY_EVENT_MOUSE_MOTION };
    m.motion.x = r.x + r.w * 0.5f;
    m.motion.y = r.y + r.h * 0.5f;
    kly_editor_feed(t.ed, &m);
    KlyEvent d = { .type = KLY_EVENT_MOUSE_BUTTON_DOWN };
    d.button.button = KLY_MOUSE_RIGHT;
    d.button.x = m.motion.x;
    d.button.y = m.motion.y;
    d.button.clicks = 1;
    kly_editor_feed(t.ed, &d);
    edt_frames(&t, 1);
    d.type = KLY_EVENT_MOUSE_BUTTON_UP;
    kly_editor_feed(t.ed, &d);
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "asset.menu.delete", false));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "crate.png"), 0);
    snprintf(p, sizeof p, "%s/.klyto/trash/crate.png", kly_editor_project_root(t.ed));
    KLY_EXPECT(kly_fs_exists(p));
    snprintf(p, sizeof p, "%s/.klyto/trash/crate.png.kmeta", kly_editor_project_root(t.ed));
    KLY_EXPECT(kly_fs_exists(p));
    KLY_EXPECT(!anchor(&t, "asset.crate.png"));
    /* undo: back, same GUID; redo: gone again */
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "crate.png"), crate);
    KLY_REQUIRE(kly_editor_redo(t.ed));
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "crate.png"), 0);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    /* a second delete of the same name doesn't overwrite the first in the trash */
    KLY_REQUIRE(kly_editor_asset_delete(t.ed, crate));
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "crate.png"), crate);
    edt_fini(&t);
}

/* Deleting a .gltf takes the .bin and the image it names to the trash with
 * it (one undo step that brings all three back); an image another .gltf in
 * the folder also names stays. */
KLY_TEST(editor_assets_delete_gltf_takes_its_files) {
    EdT t;
    edt_init(&t, "assets_delete_gltf", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "DeleteGltf", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char dir[700], p[900];
    assets_dir(&t, dir, sizeof dir);
    const float red[4] = { 1, 0, 0, 1 };
    write_png(dir, "box_paint.png", 0xc03030ff);
    write_png(dir, "shared.png", 0x30c030ff);
    write_cube(dir, "box", red, "box_paint.png");
    write_cube(dir, "other", red, "shared.png");
    write_cube(dir, "third", red, "shared.png"); /* box names box_paint.png only */
    kly_editor_assets_wait(t.ed);
    KlyAssetDb *db = kly_editor_assets(t.ed);
    KlyAssetRef box = kly_assets_find(db, "box.gltf");
    KlyAssetRef paint = kly_assets_find(db, "box_paint.png");
    KLY_REQUIRE(box && paint);
    KLY_REQUIRE(kly_editor_asset_delete(t.ed, box));
    snprintf(p, sizeof p, "%s/box.bin", dir);
    KLY_EXPECT(!kly_fs_exists(p));
    snprintf(p, sizeof p, "%s/box_paint.png", dir);
    KLY_EXPECT(!kly_fs_exists(p));
    snprintf(p, sizeof p, "%s/.klyto/trash/box.bin", kly_editor_project_root(t.ed));
    KLY_EXPECT(kly_fs_exists(p));
    snprintf(p, sizeof p, "%s/.klyto/trash/box_paint.png", kly_editor_project_root(t.ed));
    KLY_EXPECT(kly_fs_exists(p));
    snprintf(p, sizeof p, "%s/.klyto/trash/box_paint.png.kmeta", kly_editor_project_root(t.ed));
    KLY_EXPECT(kly_fs_exists(p));
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "box_paint.png"), 0);
    /* the others keep theirs */
    snprintf(p, sizeof p, "%s/other.bin", dir);
    KLY_EXPECT(kly_fs_exists(p));
    KLY_EXPECT(kly_assets_find(db, "shared.png") != 0);
    /* undo: all three back, the image with its GUID */
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "box.gltf"), box);
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "box_paint.png"), paint);
    snprintf(p, sizeof p, "%s/box.bin", dir);
    KLY_EXPECT(kly_fs_exists(p));
    KLY_REQUIRE(kly_editor_redo(t.ed));
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "box_paint.png"), 0);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    /* a file another .gltf in the folder names stays */
    KlyAssetRef other = kly_assets_find(db, "other.gltf");
    KLY_REQUIRE(other);
    KLY_REQUIRE(kly_editor_asset_delete(t.ed, other));
    snprintf(p, sizeof p, "%s/other.bin", dir);
    KLY_EXPECT(!kly_fs_exists(p));
    snprintf(p, sizeof p, "%s/shared.png", dir);
    KLY_EXPECT(kly_fs_exists(p));
    edt_fini(&t);
}
