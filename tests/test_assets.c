/* Asset database: sidecars, GUID stability across moves and copies, change
 * detection, background cooking, incremental and deterministic output. */
#include "kly_test.h"
#include "assets/assets_internal.h"
#include "fixtures/asset_fixtures.h"
#include "kly/assets.h"
#include "kly/fs.h"
#include "kly/job.h"
#include "kly/kdl.h"

#include <stb_image_write.h>

static char g_proj[512];

/* Fresh project directory per call. */
static const char *new_project(const char *name) {
    snprintf(g_proj, sizeof g_proj, "%s/%s", kly_test_tmpdir(), name);
    kly_fs_remove_tree(g_proj);
    char assets[600];
    snprintf(assets, sizeof assets, "%s/assets", g_proj);
    kly_fs_mkdirs(assets);
    return g_proj;
}

static void apath(char *out, size_t cap, const char *proj, const char *rel) {
    snprintf(out, cap, "%s/assets/%s", proj, rel);
}

static void write_bytes(const char *proj, const char *rel, const void *data, size_t n) {
    char p[1024], d[1024];
    apath(p, sizeof p, proj, rel);
    KlyStr dir = kly_path_dirname(kly_str(p));
    snprintf(d, sizeof d, "%.*s", (int)dir.len, dir.ptr);
    kly_fs_mkdirs(d);
    kly_fs_write(p, data, n);
}

static void write_text(const char *proj, const char *rel, const char *text) {
    write_bytes(proj, rel, text, strlen(text));
}

static void write_png(const char *proj, const char *rel, uint32_t w, uint32_t h, uint8_t seed) {
    uint8_t *px = (uint8_t *)kly_alloc(w * h * 4);
    for (uint32_t i = 0; i < w * h * 4; ++i) px[i] = (uint8_t)(i * 7 + seed);
    FxBytes png = { 0 };
    stbi_write_png_to_func(fx_write_cb, &png, (int)w, (int)h, 4, px, (int)w * 4);
    write_bytes(proj, rel, png.data, png.len);
    kly_vec_free(&png);
    kly_free(px);
}

static void write_cube(const char *proj, const char *stem, const char *tex) {
    char dir[600];
    snprintf(dir, sizeof dir, "%s/assets", proj);
    GPrim prim = { fx_cube_pos, fx_cube_nrm, fx_cube_uv, 24, fx_cube_idx, 36, 0, NULL };
    GMesh mesh = { "Cube", &prim, 1, NULL };
    GMat mat = { "Stone", { 0.8f, 0.7f, 0.6f, 1 }, 0.0f, 0.9f, tex, NULL, 0 };
    GNode node = { "Root", 0, { 0 }, 0, { 0, 0, 0 }, NULL };
    GModel m = { &mesh, 1, &mat, 1, &node, 1 };
    KLY_EXPECT(fx_write_gltf(dir, stem, &m));
}

static void move(const char *proj, const char *from_rel, const char *to_rel) {
    char from[1024], to[1024], d[1024];
    apath(from, sizeof from, proj, from_rel);
    apath(to, sizeof to, proj, to_rel);
    KlyStr dir = kly_path_dirname(kly_str(to));
    snprintf(d, sizeof d, "%.*s", (int)dir.len, dir.ptr);
    kly_fs_mkdirs(d);
    KLY_EXPECT(kly_fs_rename(from, to));
}

static bool exists(const char *proj, const char *rel) {
    char p[1024];
    apath(p, sizeof p, proj, rel);
    return kly_fs_exists(p);
}

static uint32_t count_events(KlyAssetDb *db, KlyAssetEventType type) {
    uint32_t n = 0;
    KlyAssetEvent ev;
    while (kly_assets_next_event(db, &ev)) n += ev.type == type;
    return n;
}

static KlyAssetDb *open_db(const char *proj, KlyJobSystem *jobs) {
    return kly_assets_open(&(KlyAssetDbDesc){ .project_dir = proj, .jobs = jobs });
}

KLY_TEST(assets_scan_creates_stable_sidecars) {
    const char *proj = new_project("scan");
    write_text(proj, "notes/readme.txt", "hello");
    write_png(proj, "tex/a.png", 4, 4, 1);
    write_png(proj, "tex/b_normal.png", 4, 4, 2);
    write_text(proj, ".hidden", "skip me");

    KlyAssetDb *db = open_db(proj, NULL);
    KLY_REQUIRE(db);
    KLY_EXPECT_EQ_INT(kly_assets_count(db), 3);
    KLY_EXPECT_EQ_INT(count_events(db, KLY_ASSET_ADDED), 3);
    uint64_t ga = kly_assets_find(db, "tex/a.png"), gb = kly_assets_find(db, "tex/b_normal.png");
    uint64_t gt = kly_assets_find(db, "notes/readme.txt");
    KLY_EXPECT(ga && gb && gt && ga != gb && gb != gt);
    KLY_EXPECT_EQ_U64(kly_asset("tex/a.png"), ga);
    KLY_EXPECT_EQ_U64(kly_assets_by_guid(db, ga), ga);
    KLY_EXPECT_EQ_U64(kly_assets_by_guid(db, 12345), 0);
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "missing.png"), 0);

    KlyAssetInfo info;
    KLY_REQUIRE(kly_assets_info(db, ga, &info));
    KLY_EXPECT_STR(info.path, "tex/a.png");
    KLY_EXPECT_EQ_INT(info.type, KLY_ASSET_IMAGE);
    KLY_REQUIRE(kly_assets_at(db, 0, &info));
    KLY_EXPECT_STR(info.path, "notes/readme.txt"); /* path order */
    KLY_EXPECT_EQ_INT(info.type, KLY_ASSET_UNKNOWN);

    /* Default settings: normal maps are detected and stored linear. */
    const KlyKdlNode *s = kly_assets_settings(db, gb);
    KLY_REQUIRE(s && kly_kdl_child(s, "srgb"));
    KLY_EXPECT(!kly_kdl_as_bool(kly_kdl_get_arg(kly_kdl_child(s, "srgb"), 0), true));
    KLY_EXPECT(kly_kdl_as_bool(kly_kdl_get_arg(kly_kdl_child(kly_assets_settings(db, ga), "srgb"), 0), false));

    /* The sidecar is KDL holding the GUID. */
    char assets_dir[600];
    snprintf(assets_dir, sizeof assets_dir, "%s/assets", proj);
    KLY_EXPECT_EQ_U64(assets_sidecar_guid(assets_dir, "tex/a.png"), ga);

    /* Rescanning an unchanged tree reports nothing; reopening keeps GUIDs. */
    KLY_EXPECT_EQ_INT(kly_assets_scan(db), 0);
    kly_assets_close(db);
    KLY_EXPECT(kly_assets_current() == NULL);
    db = open_db(proj, NULL);
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "tex/a.png"), ga);
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "tex/b_normal.png"), gb);
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "notes/readme.txt"), gt);
    KLY_EXPECT_EQ_INT(count_events(db, KLY_ASSET_ADDED), 3);
    kly_assets_close(db);
}

KLY_TEST(assets_moves_keep_guids) {
    const char *proj = new_project("moves");
    write_png(proj, "a.png", 4, 4, 1);
    write_png(proj, "b.png", 4, 4, 2);
    write_png(proj, "c.png", 4, 4, 3);
    KlyAssetDb *db = open_db(proj, NULL);
    uint64_t ga = kly_assets_find(db, "a.png"), gb = kly_assets_find(db, "b.png"), gc = kly_assets_find(db, "c.png");
    count_events(db, KLY_ASSET_ADDED);

    /* Moved together with its sidecar. */
    move(proj, "a.png", "sub/a2.png");
    move(proj, "a.png.kmeta", "sub/a2.png.kmeta");
    /* Moved without its sidecar (the old sidecar stays behind). */
    move(proj, "b.png", "sub/b2.png");

    KLY_EXPECT_EQ_INT(kly_assets_scan(db), 2);
    KLY_EXPECT_EQ_INT(count_events(db, KLY_ASSET_MOVED), 2);
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "sub/a2.png"), ga);
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "sub/b2.png"), gb);
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "a.png"), 0);
    KLY_EXPECT(!exists(proj, "b.png.kmeta")); /* the sidecar followed the file */
    KLY_EXPECT(exists(proj, "sub/b2.png.kmeta"));
    kly_assets_close(db);

    /* Moved without sidecar while the database was closed: the orphan
     * sidecar is matched by content hash on the next open. */
    move(proj, "c.png", "sub/c2.png");
    db = open_db(proj, NULL);
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "sub/c2.png"), gc);
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "sub/a2.png"), ga);
    KLY_EXPECT(!exists(proj, "c.png.kmeta"));
    KlyAssetEvent ev;
    bool moved = false;
    while (kly_assets_next_event(db, &ev)) moved |= ev.type == KLY_ASSET_MOVED && ev.ref == gc;
    KLY_EXPECT(moved);
    kly_assets_close(db);
}

KLY_TEST(assets_copy_with_sidecar_gets_new_guid) {
    const char *proj = new_project("copy");
    write_png(proj, "orig.png", 4, 4, 1);
    KlyAssetDb *db = open_db(proj, NULL);
    uint64_t g = kly_assets_find(db, "orig.png");
    /* Copy file and sidecar to a path that sorts before the original. */
    char p[1024];
    size_t n;
    apath(p, sizeof p, proj, "orig.png");
    char *png = kly_fs_read(p, &n);
    write_bytes(proj, "a_copy.png", png, n);
    kly_free(png);
    apath(p, sizeof p, proj, "orig.png.kmeta");
    char *meta = kly_fs_read(p, &n);
    write_bytes(proj, "a_copy.png.kmeta", meta, n);
    kly_free(meta);

    kly_assets_scan(db);
    KLY_EXPECT_EQ_U64(kly_assets_find(db, "orig.png"), g);
    uint64_t gc = kly_assets_find(db, "a_copy.png");
    KLY_EXPECT(gc && gc != g);
    char assets_dir[600];
    snprintf(assets_dir, sizeof assets_dir, "%s/assets", proj);
    KLY_EXPECT_EQ_U64(assets_sidecar_guid(assets_dir, "a_copy.png"), gc);
    kly_assets_close(db);
}

KLY_TEST(assets_change_and_remove_events) {
    const char *proj = new_project("changes");
    write_text(proj, "data.txt", "v1");
    write_text(proj, "gone.txt", "bye");
    KlyAssetDb *db = open_db(proj, NULL);
    uint64_t g = kly_assets_find(db, "data.txt"), gg = kly_assets_find(db, "gone.txt");
    count_events(db, KLY_ASSET_ADDED);
    KlyAssetInfo before;
    kly_assets_info(db, g, &before);

    write_text(proj, "data.txt", "version two"); /* new size, so coarse mtimes still differ */
    char p[1024];
    apath(p, sizeof p, proj, "gone.txt");
    kly_fs_remove(p);
    KLY_EXPECT_EQ_INT(kly_assets_scan(db), 2);
    KlyAssetEvent ev;
    KLY_REQUIRE(kly_assets_next_event(db, &ev));
    KLY_EXPECT(ev.type == KLY_ASSET_CHANGED && ev.ref == g);
    KLY_REQUIRE(kly_assets_next_event(db, &ev));
    KLY_EXPECT(ev.type == KLY_ASSET_REMOVED && ev.ref == gg);
    KLY_EXPECT(!kly_assets_next_event(db, &ev));
    KlyAssetInfo after;
    kly_assets_info(db, g, &after);
    KLY_EXPECT(after.content_hash != before.content_hash);
    KLY_EXPECT_EQ_U64(kly_assets_by_guid(db, gg), 0);
    kly_assets_close(db);

    /* A change made while closed is noticed (sidecar hash is stale). */
    write_text(proj, "data.txt", "third version!");
    db = open_db(proj, NULL);
    KlyAssetInfo reopened;
    kly_assets_info(db, g, &reopened);
    KLY_EXPECT(reopened.content_hash != after.content_hash);
    kly_assets_close(db);
}

KLY_TEST(assets_malformed_sidecar_is_replaced) {
    const char *proj = new_project("badmeta");
    write_text(proj, "x.txt", "x");
    write_text(proj, "x.txt.kmeta", "asset guid=\"not a number\" {{{");
    KlyAssetDb *db = open_db(proj, NULL);
    KLY_EXPECT(kly_assets_find(db, "x.txt") != 0);
    char assets_dir[600];
    snprintf(assets_dir, sizeof assets_dir, "%s/assets", proj);
    KLY_EXPECT_EQ_U64(assets_sidecar_guid(assets_dir, "x.txt"), kly_assets_find(db, "x.txt"));
    kly_assets_close(db);
}

/* ---- cooking ---- */

static void make_cook_project(const char *proj) {
    write_png(proj, "tex/stone.png", 8, 8, 5);
    char d[1024], p[1024];
    snprintf(d, sizeof d, "%s/assets/models", proj);
    kly_fs_mkdirs(d);
    write_cube(proj, "models/cube", "../tex/stone.png");
    apath(p, sizeof p, proj, "sfx/beep.wav");
    snprintf(d, sizeof d, "%s/assets/sfx", proj);
    kly_fs_mkdirs(d);
    fx_write_sine_wav(p, 22050, 1, 2205, 440.0f, 0.5f);
}

static char *read_cooked(KlyAssetDb *db, uint64_t ref, size_t *size) {
    KlyStrBuf sb = { 0 };
    kly_assets_cooked_path(db, ref, &sb);
    char *data = kly_fs_read(kly_sb_cstr(&sb), size);
    kly_sb_free(&sb);
    return data;
}

KLY_TEST(assets_background_cook_and_incremental_skip) {
    const char *proj = new_project("cook");
    make_cook_project(proj);
    KlyJobSystem *jobs = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 3, .name = "cook" });
    KlyAssetDb *db = open_db(proj, jobs);
    count_events(db, KLY_ASSET_ADDED);
    KLY_EXPECT_EQ_INT(kly_assets_cook(db), 3);
    KLY_EXPECT_EQ_INT(kly_assets_cook(db), 0); /* already in flight */
    kly_assets_wait(db);
    KLY_EXPECT_EQ_INT(count_events(db, KLY_ASSET_COOKED), 3);
    for (uint32_t i = 0; i < kly_assets_count(db); ++i) {
        KlyAssetInfo info;
        kly_assets_at(db, i, &info);
        if (info.type == KLY_ASSET_UNKNOWN) continue; /* the model's .bin buffer */
        KLY_EXPECT_EQ_INT(info.cook_state, KLY_COOK_READY);
        KlyMappedFile f;
        KLY_EXPECT(kly_assets_map(db, info.ref, &f));
        kly_cooked_unmap(&f);
    }
    KLY_EXPECT_EQ_INT(kly_assets_cook(db), 0);
    kly_assets_close(db);

    /* Reopened: cooked headers carry the key, so nothing recooks. */
    db = open_db(proj, jobs);
    KLY_EXPECT_EQ_INT(kly_assets_cook(db), 0);
    uint64_t img = kly_assets_find(db, "tex/stone.png");
    KlyAssetInfo info;
    kly_assets_info(db, img, &info);
    KLY_EXPECT_EQ_INT(info.cook_state, KLY_COOK_READY);

    /* A settings change recooks just that asset. */
    KLY_EXPECT(kly_assets_set_setting(db, img, "mips", kly_kdl_bool(false)));
    KLY_EXPECT_EQ_INT(kly_assets_cook(db), 1);
    kly_assets_wait(db);
    KlyMappedFile f;
    KLY_REQUIRE(kly_assets_map(db, img, &f));
    KlyImageView iv;
    KLY_EXPECT(kly_cooked_image_view(f.data, f.size, &iv));
    KLY_EXPECT_EQ_INT(iv.info->mip_count, 1);
    kly_cooked_unmap(&f);
    kly_assets_close(db);
    kly_jobs_destroy(jobs);
}

KLY_TEST(assets_cook_output_is_deterministic) {
    /* Same sources and sidecars cooked in two projects, serially and with
     * four workers: every cooked file must match byte for byte. */
    const char *a = new_project("det_a");
    make_cook_project(a);
    KlyAssetDb *db_a = open_db(a, NULL);
    kly_assets_cook(db_a);
    kly_assets_wait(db_a);

    char b[512];
    snprintf(b, sizeof b, "%s/det_b", kly_test_tmpdir());
    kly_fs_remove_tree(b);
    char src[600], dst[600];
    snprintf(src, sizeof src, "%s/assets", a);
    snprintf(dst, sizeof dst, "%s/assets", b);
    kly_fs_mkdirs(b);
    /* Copy the tree, sidecars included (GUIDs come along). */
    for (uint32_t i = 0; i < kly_assets_count(db_a); ++i) {
        KlyAssetInfo info;
        kly_assets_at(db_a, i, &info);
        const char *rels[2] = { info.path, NULL };
        char meta[600];
        snprintf(meta, sizeof meta, "%s.kmeta", info.path);
        rels[1] = meta;
        for (int k = 0; k < 2; ++k) {
            char from[1024];
            size_t n;
            snprintf(from, sizeof from, "%s/%s", src, rels[k]);
            char *data = kly_fs_read(from, &n);
            write_bytes(b, rels[k], data, n);
            kly_free(data);
        }
    }
    /* The model's .bin buffer isn't an asset sidecar pair; copy it too. */
    {
        char from[1024];
        size_t n;
        snprintf(from, sizeof from, "%s/models/cube.bin", src);
        char *data = kly_fs_read(from, &n);
        KLY_REQUIRE(data);
        write_bytes(b, "models/cube.bin", data, n);
        kly_free(data);
    }

    KlyJobSystem *jobs = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 4, .name = "cook" });
    KlyAssetDb *db_b = open_db(b, jobs);
    kly_assets_cook(db_b);
    kly_assets_wait(db_b);

    KLY_EXPECT_EQ_INT(kly_assets_count(db_a), kly_assets_count(db_b));
    uint32_t compared = 0;
    for (uint32_t i = 0; i < kly_assets_count(db_a); ++i) {
        KlyAssetInfo ia, ib;
        kly_assets_at(db_a, i, &ia);
        kly_assets_at(db_b, i, &ib);
        KLY_EXPECT_EQ_U64(ia.ref, ib.ref);
        if (ia.type == KLY_ASSET_UNKNOWN) continue;
        size_t na = 0, nb = 0;
        char *ca = read_cooked(db_a, ia.ref, &na), *cb = read_cooked(db_b, ib.ref, &nb);
        KLY_EXPECT(ca && cb && na == nb && memcmp(ca, cb, na) == 0);
        compared += ca && cb;
        kly_free(ca);
        kly_free(cb);
    }
    KLY_EXPECT_EQ_INT(compared, 3);

    /* Recooking from scratch reproduces the same bytes too. */
    uint64_t model = kly_assets_find(db_a, "models/cube.gltf");
    size_t n1, n2;
    char *first = read_cooked(db_a, model, &n1);
    kly_assets_close(db_a);
    char cooked_dir[600];
    snprintf(cooked_dir, sizeof cooked_dir, "%s/.klyto", a);
    kly_fs_remove_tree(cooked_dir);
    db_a = open_db(a, NULL);
    KLY_EXPECT_EQ_INT(kly_assets_cook(db_a), 3);
    kly_assets_wait(db_a);
    char *second = read_cooked(db_a, model, &n2);
    KLY_EXPECT(first && second && n1 == n2 && memcmp(first, second, n1) == 0);
    kly_free(first);
    kly_free(second);

    kly_assets_close(db_a);
    kly_assets_close(db_b);
    kly_jobs_destroy(jobs);
}

KLY_TEST(assets_hot_reload_poll) {
    const char *proj = new_project("hot");
    write_png(proj, "a.png", 4, 4, 1);
    write_png(proj, "b.png", 4, 4, 2);
    KlyAssetDb *db = open_db(proj, NULL);
    kly_assets_poll(db);
    KlyAssetEvent ev;
    while (kly_assets_next_event(db, &ev)) {}
    KLY_EXPECT_EQ_INT(kly_assets_poll(db), 0);

    /* A reader holding the old cooked file keeps a valid mapping. */
    KlyMappedFile held;
    KLY_REQUIRE(kly_assets_map(db, kly_assets_find(db, "a.png"), &held));
    KlyStrBuf old_path = { 0 };
    kly_assets_cooked_path(db, kly_assets_find(db, "a.png"), &old_path);

    /* Change both (b first on disk): events still come in path order. */
    write_png(proj, "b.png", 8, 8, 3);
    write_png(proj, "a.png", 8, 8, 4);
    write_png(proj, "c.png", 4, 4, 9);
    uint32_t n = kly_assets_poll(db);
    KLY_EXPECT_EQ_INT(n, 6); /* 2 changed + 1 added + 3 cooked */
    uint64_t ga = kly_assets_find(db, "a.png"), gb = kly_assets_find(db, "b.png");
    KlyAssetEventType expect_types[3] = { KLY_ASSET_CHANGED, KLY_ASSET_CHANGED, KLY_ASSET_ADDED };
    uint64_t expect_refs[2] = { ga, gb };
    for (int i = 0; i < 3; ++i) {
        KLY_REQUIRE(kly_assets_next_event(db, &ev));
        KLY_EXPECT_EQ_INT(ev.type, expect_types[i]);
        if (i < 2) KLY_EXPECT_EQ_U64(ev.ref, expect_refs[i]);
    }
    uint32_t cooked = 0;
    uint64_t last = 0;
    while (kly_assets_next_event(db, &ev)) {
        KLY_EXPECT_EQ_INT(ev.type, KLY_ASSET_COOKED);
        KLY_EXPECT(ev.ref > last); /* GUID order */
        last = ev.ref;
        cooked++;
    }
    KLY_EXPECT_EQ_INT(cooked, 3);
    KlyMappedFile f;
    KLY_REQUIRE(kly_assets_map(db, ga, &f));
    KlyImageView iv;
    KLY_EXPECT(kly_cooked_image_view(f.data, f.size, &iv) && iv.info->width == 8);
    kly_cooked_unmap(&f);
    KLY_EXPECT(kly_cooked_image_view(held.data, held.size, &iv) && iv.info->width == 4);
    kly_cooked_unmap(&held);
#if !defined(_WIN32) /* Windows can't delete a file while it is mapped */
    KLY_EXPECT(!kly_fs_exists(kly_sb_cstr(&old_path)));
#endif
    kly_sb_free(&old_path);
    kly_assets_close(db);
}

KLY_TEST(assets_cook_failure_is_reported_once) {
    const char *proj = new_project("fail");
    write_text(proj, "broken.png", "this is not a png");
    KlyAssetDb *db = open_db(proj, NULL);
    count_events(db, KLY_ASSET_ADDED);
    KLY_EXPECT_EQ_INT(kly_assets_cook(db), 1);
    kly_assets_update(db);
    KLY_EXPECT_EQ_INT(count_events(db, KLY_ASSET_COOK_FAILED), 1);
    KlyAssetInfo info;
    kly_assets_info(db, kly_assets_find(db, "broken.png"), &info);
    KLY_EXPECT_EQ_INT(info.cook_state, KLY_COOK_FAILED);
    /* The reason is kept with the asset, not only logged. */
    KLY_REQUIRE(info.error != NULL);
    KLY_EXPECT(strstr(info.error, "broken.png") != NULL);
    /* ... with the path relative to the project, not this machine's absolute one */
    KLY_EXPECT(strstr(info.error, proj) == NULL);
    KLY_EXPECT(strstr(info.error, "assets/broken.png") != NULL);
    KLY_EXPECT_EQ_INT(kly_assets_cook(db), 0); /* same inputs: not retried */
    KlyMappedFile f;
    KLY_EXPECT(!kly_assets_map(db, info.ref, &f));
    /* Fixing the file makes it cook. */
    write_png(proj, "broken.png", 2, 2, 1);
    kly_assets_scan(db);
    KLY_EXPECT_EQ_INT(kly_assets_cook(db), 1);
    kly_assets_update(db);
    kly_assets_info(db, info.ref, &info);
    KLY_EXPECT_EQ_INT(info.cook_state, KLY_COOK_READY);
    KLY_EXPECT(info.error == NULL);
    kly_assets_close(db);
}

/* Foliage models: top-level "variant..." nodes are the variants, "_LODn"
 * endings (on a node or an ancestor) its levels. */
KLY_TEST(assets_foliage_model_variants_and_levels) {
    static const char strings[] = "Variant_A\0trunk\0crown_LOD1\0leaves\0variant_b\0x_lod2\0ground\0";
    /* offsets: Variant_A 0, trunk 10, crown_LOD1 16, leaves 27, variant_b 34, x_lod2 44, ground 51 */
    KlyCookedNode nodes[7] = {
        { .name = 0, .parent = -1, .mesh = -1 },  /* 0 Variant_A */
        { .name = 10, .parent = 0, .mesh = 0 },   /* 1 trunk: variant 0, level 0 */
        { .name = 16, .parent = 0, .mesh = -1 },  /* 2 crown_LOD1 */
        { .name = 27, .parent = 2, .mesh = 1 },   /* 3 leaves: level 1 through its parent */
        { .name = 34, .parent = -1, .mesh = -1 }, /* 4 variant_b */
        { .name = 44, .parent = 4, .mesh = 2 },   /* 5 x_lod2: level 2 */
        { .name = 51, .parent = -1, .mesh = 3 },  /* 6 ground: not a variant */
    };
    KlyModelView v = { .nodes = nodes, .node_count = 7, .strings = strings, .strings_size = sizeof strings };
    int32_t roots[4];
    KLY_REQUIRE(kly_cooked_foliage_variants(&v, roots, 4) == 2);
    KLY_EXPECT_EQ_INT(roots[0], 0);
    KLY_EXPECT_EQ_INT(roots[1], 4);
    KLY_EXPECT_EQ_INT(kly_cooked_foliage_variants(&v, roots, 1), 1);
    KLY_EXPECT_EQ_INT(kly_cooked_node_lod(&v, 1), 0);
    KLY_EXPECT_EQ_INT(kly_cooked_node_lod(&v, 3), 1);
    KLY_EXPECT_EQ_INT(kly_cooked_node_lod(&v, 5), 2);
    KLY_EXPECT_EQ_INT(kly_cooked_node_lod(&v, 6), 0);
    KLY_EXPECT(kly_cooked_node_under(&v, 3, 0) && !kly_cooked_node_under(&v, 3, 4) && !kly_cooked_node_under(&v, 6, 0));
    v.node_count = 2; /* "variant" objects or none: a model without them is one */
    nodes[0].name = 10;
    KLY_EXPECT_EQ_INT(kly_cooked_foliage_variants(&v, roots, 4), 0);
}
