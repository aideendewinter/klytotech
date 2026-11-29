#include "kly_test.h"
#include "kly/log.h"
#include "kly/stream.h"
#include "kly/thread.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

static KlyIVec3 C(int x, int y, int z) { return kly_iv3(x, y, z); }

static KlyZoneKey make_zone(KlyWorld *w, KlyIVec3 c) {
    KlyZoneKey k = 0;
    KLY_CHECK(kly_world_zone_create(w, &c, 1, NULL, &k));
    return k;
}

/* ---- fake loader ----
 * Job-side callbacks only read immutable state and bump atomics; main-thread
 * callbacks log into vectors. */

typedef struct Fake {
    KlyMap empty;             /* zone keys without content */
    size_t blob_size, hlod_size;
    uint64_t delay_seed;      /* != 0: sleep a key-dependent 0-2 ms in jobs */
    _Atomic int reads, generates, hlod_loads, bakes, live_blobs, live_hlods;
    _Atomic int bake_seq;
    int bake_order_level[64];
    KlyVec(KlyZoneKey) read_order;   /* guarded by lock */
    KlyMutex lock;
    KlyVec(KlyZoneKey) inst_log;     /* main thread */
    int instantiated, uninstantiated;
    bool in_tick;                    /* main-thread callbacks must happen inside a tick */
    bool outside_tick_call;
} Fake;

static void fake_init(Fake *f) {
    memset(f, 0, sizeof *f);
    f->blob_size = 100;
    f->hlod_size = 10;
    kly_mutex_init(&f->lock);
}

static void fake_fini(Fake *f) {
    kly_map_free(&f->empty);
    kly_vec_free(&f->read_order);
    kly_vec_free(&f->inst_log);
    kly_mutex_destroy(&f->lock);
}

static void fake_delay(Fake *f, uint64_t id) {
    if (f->delay_seed) kly_thread_sleep_ms((uint32_t)(kly_hash_combine(f->delay_seed, id) % 3));
}

static bool f_has_content(void *u, const KlyZoneRef *z) {
    Fake *f = u;
    return !kly_map_has(&f->empty, z->key);
}
static bool f_read(void *u, const KlyZoneRef *z, KlyZoneBlob *out) {
    Fake *f = u;
    fake_delay(f, z->key);
    out->size = f->blob_size;
    out->data = kly_alloc(8);
    memcpy(out->data, &z->key, 8);
    atomic_fetch_add(&f->reads, 1);
    atomic_fetch_add(&f->live_blobs, 1);
    kly_mutex_lock(&f->lock);
    kly_vec_push(&f->read_order, z->key);
    kly_mutex_unlock(&f->lock);
    return true;
}
static bool f_generate(void *u, const KlyZoneRef *z, KlyZoneBlob *b) {
    Fake *f = u;
    atomic_fetch_add(&f->generates, 1);
    b->size *= 2;
    return true;
}
static bool f_inst(void *u, const KlyZoneRef *z, const KlyZoneBlob *b) {
    Fake *f = u;
    if (!f->in_tick) f->outside_tick_call = true;
    KLY_CHECK(b->data && memcmp(b->data, &z->key, 8) == 0);
    kly_vec_push(&f->inst_log, z->key);
    f->instantiated++;
    return true;
}
static void f_uninst(void *u, const KlyZoneRef *z) {
    Fake *f = u;
    if (!f->in_tick) f->outside_tick_call = true;
    f->uninstantiated++;
}
static void f_free_blob(void *u, const KlyZoneRef *z, KlyZoneBlob *b) {
    Fake *f = u;
    kly_free(b->data);
    atomic_fetch_sub(&f->live_blobs, 1);
}
static bool f_load_hlod(void *u, KlyHlodKey n, void **h, size_t *size) {
    Fake *f = u;
    fake_delay(f, kly_hlod_id(n));
    *h = kly_alloc(4);
    *size = f->hlod_size;
    atomic_fetch_add(&f->hlod_loads, 1);
    atomic_fetch_add(&f->live_hlods, 1);
    return true;
}
static void f_unload_hlod(void *u, KlyHlodKey n, void *h) {
    Fake *f = u;
    kly_free(h);
    atomic_fetch_sub(&f->live_hlods, 1);
}
static bool f_bake(void *u, KlyHlodKey n, uint64_t seed) {
    Fake *f = u;
    int i = atomic_fetch_add(&f->bake_seq, 1);
    if (i < 64) f->bake_order_level[i] = n.level;
    atomic_fetch_add(&f->bakes, 1);
    return true;
}

static KlyStreamLoader fake_loader(Fake *f) {
    return (KlyStreamLoader){ .user = f, .has_content = f_has_content, .read_zone = f_read, .instantiate = f_inst,
                              .uninstantiate = f_uninst, .free_blob = f_free_blob, .load_hlod = f_load_hlod,
                              .unload_hlod = f_unload_hlod };
}

static void tick(KlyStreamer *s, Fake *f, double t) {
    f->in_tick = true;
    kly_stream_tick(s, t);
    f->in_tick = false;
}

/* Tick, let every request finish, tick again (completions apply). */
static void settle(KlyStreamer *s, Fake *f, double t) {
    for (int i = 0; i < 8; ++i) {
        tick(s, f, t);
        kly_stream_wait_idle(s);
    }
    tick(s, f, t);
}

static KlyStreamView view_at(KlyWorld *w, double x, double y, double z) {
    KlyStreamView v = { 0 };
    v.focus = kly_world_pos_from_d(w, kly_dv3(x, y, z));
    v.active = kly_world_zone_ref_at_cell(w, v.focus.cell);
    return v;
}

typedef struct Scene {
    Fake f;
    KlyProject *p;
    KlyWorld *w;
    KlyStreamer *s;
} Scene;

static void scene_start(Scene *sc, KlyStreamDesc desc) {
    desc.project = sc->p;
    if (!desc.loader.read_zone) desc.loader = fake_loader(&sc->f);
    sc->s = kly_stream_create(&desc);
}

static void scene_fini(Scene *sc) {
    sc->f.in_tick = true; /* destroy may release */
    kly_stream_destroy(sc->s);
    KLY_EXPECT_EQ_INT(sc->f.live_blobs, 0);
    KLY_EXPECT_EQ_INT(sc->f.live_hlods, 0);
    KLY_EXPECT(!sc->f.outside_tick_call);
    kly_project_destroy(sc->p);
    fake_fini(&sc->f);
}

/* Builds the project only; the streamer is created by scene_start. */
static void scene_world(Scene *sc) {
    fake_init(&sc->f);
    sc->p = kly_project_create(&(KlyProjectDesc){ .name = "S" });
    sc->w = kly_project_world_create(sc->p, &(KlyWorldDesc){ .key = "Main", .hlod_levels = 3 });
    sc->s = NULL;
}

static KlyTier tier_of(Scene *sc, KlyZoneKey k) { return kly_stream_zone_tier(sc->s, k); }

/* ---- HLOD keys ---- */

KLY_TEST(stream_hlod_keys_negative_and_parents) {
    KLY_EXPECT_EQ_INT(kly_hlod_shift(-1, 1), -1);
    KLY_EXPECT_EQ_INT(kly_hlod_shift(-2, 1), -1);
    KLY_EXPECT_EQ_INT(kly_hlod_shift(-3, 1), -2);
    KLY_EXPECT_EQ_INT(kly_hlod_shift(-4, 2), -1);
    KLY_EXPECT_EQ_INT(kly_hlod_shift(-5, 2), -2);
    KLY_EXPECT_EQ_INT(kly_hlod_shift(7, 3), 0);
    KLY_EXPECT_EQ_INT(kly_hlod_shift(8, 3), 1);
    KLY_EXPECT_EQ_INT(kly_hlod_shift(INT32_MIN, 4), INT32_MIN / 16);
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ 0 });
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    for (int x = -9; x <= 9; ++x)
        for (int l = 0; l < 4; ++l) {
            KlyHlodKey k = kly_hlod_key(w, C(x, -x, 3), (uint32_t)l), up = kly_hlod_parent(k);
            KlyHlodKey direct = kly_hlod_key(w, C(x, -x, 3), (uint32_t)l + 1);
            KLY_EXPECT(kly_iv3_eq(up.block, direct.block) && up.level == l + 1);
            KLY_EXPECT_EQ_U64(kly_hlod_id(up), kly_hlod_id(direct));
            /* The cell lies inside its node's bounds. */
            KlyDVec3 mn, mx, o = kly_world_cell_origin(w, C(x, -x, 3));
            kly_hlod_bounds(k, &mn, &mx);
            KLY_EXPECT(o.x >= mn.x && o.x < mx.x && o.y >= mn.y && o.y < mx.y);
        }
    KlyHlodKey k2 = kly_hlod_key(w, C(-1, 0, 0), 2);
    KlyDVec3 mn, mx;
    kly_hlod_bounds(k2, &mn, &mx);
    KLY_EXPECT_NEAR(mn.x, -512, 0);
    KLY_EXPECT_NEAR(mx.x, 0, 0);
    KLY_EXPECT_NEAR(mx.y, 256, 0);
    /* Screen-space error falls with distance and grows with the error. */
    double near_e = kly_hlod_screen_error(k2, 4.0, kly_dv3(100, 100, 100), 1.0f, 1000);
    double far_e = kly_hlod_screen_error(k2, 4.0, kly_dv3(10000, 100, 100), 1.0f, 1000);
    KLY_EXPECT(near_e > far_e && far_e > 0);
    KLY_EXPECT(kly_hlod_screen_error(k2, 8.0, kly_dv3(10000, 100, 100), 1.0f, 1000) > far_e);
    KLY_EXPECT(isinf(kly_hlod_screen_error(k2, 4.0, kly_dv3(-10, 10, 10), 1.0f, 1000))); /* inside */
    kly_project_destroy(p);
}

/* ---- tiers from the graph ---- */

KLY_TEST(stream_tiers_active_neighbours_lod) {
    Scene sc;
    scene_world(&sc);
    KlyZoneKey grid[5][5];
    for (int x = 0; x < 5; ++x)
        for (int z = 0; z < 5; ++z) grid[x][z] = make_zone(sc.w, C(x, 0, z));
    KlyZoneKey far = make_zone(sc.w, C(40, 0, 0));
    scene_start(&sc, (KlyStreamDesc){ .view_distance_m = 400 });
    KlyStreamView v = view_at(sc.w, 2 * 128 + 64, 10, 2 * 128 + 64);
    kly_stream_set_view(sc.s, 0, &v);
    tick(sc.s, &sc.f, 0);
    KLY_EXPECT_EQ_INT(tier_of(&sc, grid[2][2]), KLY_TIER_ACTIVE);
    KLY_EXPECT_EQ_INT(tier_of(&sc, grid[1][1]), KLY_TIER_FULL);
    KLY_EXPECT_EQ_INT(tier_of(&sc, grid[3][2]), KLY_TIER_FULL);
    KLY_EXPECT_EQ_INT(tier_of(&sc, grid[0][2]), KLY_TIER_LOD);
    KLY_EXPECT_EQ_INT(tier_of(&sc, far), KLY_TIER_UNLOADED);
    /* Nothing is instantiated until completions apply at a later tick. */
    KLY_EXPECT_EQ_INT(sc.f.instantiated, 0);
    KLY_EXPECT(!kly_stream_zone_state(sc.s, grid[2][2]).instantiated);
    KLY_EXPECT_EQ_INT(kly_stream_zone_state(sc.s, grid[0][2]).resident, KLY_TIER_UNLOADED);
    settle(sc.s, &sc.f, 0);
    KLY_EXPECT_EQ_INT(sc.f.instantiated, 9);
    KLY_EXPECT_EQ_INT(sc.f.reads, 9); /* LOD zones never read their zone file */
    KLY_EXPECT(kly_stream_zone_state(sc.s, grid[1][1]).instantiated);
    KLY_EXPECT_EQ_INT(kly_stream_zone_state(sc.s, grid[2][2]).resident, KLY_TIER_ACTIVE);
    KLY_EXPECT_EQ_INT(kly_stream_zone_state(sc.s, grid[0][2]).resident, KLY_TIER_LOD);
    /* The active zone is instantiated first. */
    KLY_EXPECT_EQ_U64(sc.f.inst_log.data[0], grid[2][2]);
    KlyZoneKey keys[32];
    KlyTier tiers[32];
    uint32_t n = kly_stream_desired(sc.s, keys, tiers, 32);
    KLY_EXPECT_EQ_INT(n, 25);
    for (uint32_t i = 1; i < n && i < 32; ++i) KLY_EXPECT(keys[i - 1] < keys[i]);
    /* Moving away unloads (at a tick). */
    KlyStreamView v2 = view_at(sc.w, 40 * 128 + 64, 10, 64);
    kly_stream_set_view(sc.s, 0, &v2);
    settle(sc.s, &sc.f, 1);
    KLY_EXPECT_EQ_INT(sc.f.uninstantiated, 9);
    KLY_EXPECT_EQ_INT(tier_of(&sc, far), KLY_TIER_ACTIVE);
    KLY_EXPECT_EQ_INT(tier_of(&sc, grid[2][2]), KLY_TIER_UNLOADED);
    KLY_EXPECT_EQ_INT(sc.f.live_blobs, 1);
    scene_fini(&sc);
}

KLY_TEST(stream_spec_override_example) {
    /* A -> B None; explicit C -> B Full (B below A, reachable from C). */
    Scene sc;
    scene_world(&sc);
    KlyZoneKey a = make_zone(sc.w, C(0, 0, 0));
    KlyZoneKey b = make_zone(sc.w, C(0, -1, 0));
    KlyZoneKey c = make_zone(sc.w, C(2, 0, 0));
    kly_project_edge_set(sc.p, a, b, KLY_EDGE_NONE);
    kly_project_edge_set(sc.p, c, b, KLY_EDGE_FULL);
    scene_start(&sc, (KlyStreamDesc){ .view_distance_m = 1 });
    KlyStreamView v = view_at(sc.w, 64, 10, 64);
    kly_stream_set_view(sc.s, 0, &v);
    tick(sc.s, &sc.f, 0);
    KLY_EXPECT_EQ_INT(tier_of(&sc, a), KLY_TIER_ACTIVE);
    KLY_EXPECT_EQ_INT(tier_of(&sc, b), KLY_TIER_UNLOADED);
    KLY_EXPECT_EQ_INT(tier_of(&sc, c), KLY_TIER_UNLOADED);
    KlyStreamView vc = view_at(sc.w, 2 * 128 + 64, 10, 64);
    kly_stream_set_view(sc.s, 0, &vc);
    tick(sc.s, &sc.f, 1);
    KLY_EXPECT_EQ_INT(tier_of(&sc, c), KLY_TIER_ACTIVE);
    KLY_EXPECT_EQ_INT(tier_of(&sc, b), KLY_TIER_FULL);
    /* LOD edges keep the target at LOD even when close. */
    kly_project_edge_set(sc.p, c, b, KLY_EDGE_LOD);
    tick(sc.s, &sc.f, 2);
    KLY_EXPECT_EQ_INT(tier_of(&sc, b), KLY_TIER_LOD);
    scene_fini(&sc);
}

KLY_TEST(stream_cross_world_edges_and_portals) {
    Scene sc;
    scene_world(&sc);
    KlyWorld *o = kly_project_world_create(sc.p, &(KlyWorldDesc){ .key = "Outdoors" });
    KlyZoneKey room = make_zone(sc.w, C(0, 0, 0));
    KlyZoneKey lift = make_zone(o, C(30, 0, 30));
    KlyZoneKey vista = make_zone(o, C(-30, 0, 0));
    KlyZoneKey through_portal = make_zone(o, C(0, 5, 0));
    kly_project_edge_set(sc.p, room, lift, KLY_EDGE_FULL);
    kly_project_portal_edge_add(sc.p, room, vista, KLY_EDGE_LOD, true);
    scene_start(&sc, (KlyStreamDesc){ .view_distance_m = 1 });
    KlyStreamView v = view_at(sc.w, 64, 10, 64);
    kly_stream_set_view(sc.s, 0, &v);
    settle(sc.s, &sc.f, 0);
    KLY_EXPECT_EQ_INT(tier_of(&sc, lift), KLY_TIER_FULL);
    KLY_EXPECT(kly_stream_zone_state(sc.s, lift).instantiated);
    KLY_EXPECT_EQ_INT(tier_of(&sc, vista), KLY_TIER_LOD);
    KLY_EXPECT_EQ_INT(tier_of(&sc, through_portal), KLY_TIER_UNLOADED);
    /* The portal module reports a visible portal into these zones. */
    KlyZoneKey near[] = { vista, through_portal };
    kly_stream_set_portal_zones(sc.s, near, 2);
    tick(sc.s, &sc.f, 1);
    KLY_EXPECT_EQ_INT(tier_of(&sc, vista), KLY_TIER_FULL);
    KLY_EXPECT_EQ_INT(tier_of(&sc, through_portal), KLY_TIER_FULL);
    kly_stream_set_portal_zones(sc.s, NULL, 0);
    tick(sc.s, &sc.f, 2);
    KLY_EXPECT_EQ_INT(tier_of(&sc, vista), KLY_TIER_LOD);
    scene_fini(&sc);
}

KLY_TEST(stream_empty_zones_need_no_io) {
    Scene sc;
    scene_world(&sc);
    KlyZoneKey a = make_zone(sc.w, C(0, 0, 0));
    KlyZoneKey b = make_zone(sc.w, C(1, 0, 0));
    kly_map_set(&sc.f.empty, a, 1);
    kly_map_set(&sc.f.empty, b, 1);
    scene_start(&sc, (KlyStreamDesc){ 0 });
    KlyStreamView v = view_at(sc.w, 64, 10, 64);
    kly_stream_set_view(sc.s, 0, &v);
    tick(sc.s, &sc.f, 0);
    KLY_EXPECT_EQ_INT(tier_of(&sc, b), KLY_TIER_FULL);
    KLY_EXPECT_EQ_INT(kly_stream_zone_state(sc.s, b).resident, KLY_TIER_FULL); /* at once */
    KLY_EXPECT_EQ_INT(kly_stream_stats(sc.s).inflight, 0);
    settle(sc.s, &sc.f, 0);
    KLY_EXPECT_EQ_INT(sc.f.reads, 0);
    KLY_EXPECT_EQ_INT(sc.f.hlod_loads, 0);
    scene_fini(&sc);
}

/* ---- hints ---- */

KLY_TEST(stream_hints_deadlines_ready_release) {
    Scene sc;
    scene_world(&sc);
    make_zone(sc.w, C(0, 0, 0));
    KlyZoneKey soon = make_zone(sc.w, C(50, 0, 0));
    KlyZoneKey later = make_zone(sc.w, C(60, 0, 0));
    KlyZoneKey urgent = make_zone(sc.w, C(70, 0, 0));
    KlyZoneKey path_a = make_zone(sc.w, C(80, 0, 0)), path_b = make_zone(sc.w, C(81, 0, 0));
    KlyWorld *o = kly_project_world_create(sc.p, &(KlyWorldDesc){ .key = "Outdoors" });
    KlyZoneKey remote = make_zone(o, C(2, 0, -5));
    scene_start(&sc, (KlyStreamDesc){ .max_inflight = 1, .view_distance_m = 1 });
    KlyStreamView v = view_at(sc.w, 64, 10, 64);
    kly_stream_set_view(sc.s, 0, &v);
    settle(sc.s, &sc.f, 0);
    kly_vec_clear(&sc.f.read_order);
    KlyGlobalPos target = kly_world_pos_from_d(sc.w, kly_dv3(60 * 128 + 64, 32, 64));
    KlyStreamHint h_later = kly_stream_hint_point(sc.s, sc.w, target, (KlyHintDesc){ .radius_m = 10, .tier = KLY_TIER_PREFETCH, .deadline_s = 9 });
    KlyGlobalPos t2 = kly_world_pos_from_d(sc.w, kly_dv3(50 * 128 + 64, 32, 64));
    KlyStreamHint h_soon = kly_stream_hint_point(sc.s, sc.w, t2, (KlyHintDesc){ .radius_m = 10, .tier = KLY_TIER_FULL, .deadline_s = 3 });
    KlyGlobalPos t3 = kly_world_pos_from_d(sc.w, kly_dv3(70 * 128 + 64, 32, 64));
    KlyStreamHint h_urgent = kly_stream_hint_point(sc.s, sc.w, t3, (KlyHintDesc){ .radius_m = 10, .tier = KLY_TIER_PREFETCH, .deadline_s = 3, .priority = KLY_HINT_HIGH });
    KlyStreamHint h_remote = kly_stream_hint_zone(sc.s, "w:Outdoors/x+0002.y+0000.z-0005", (KlyHintDesc){ .tier = KLY_TIER_FULL, .deadline_s = 20 });
    KlyGlobalPos pts[2] = { kly_world_pos_from_d(sc.w, kly_dv3(80 * 128 + 5, 5, 5)), kly_world_pos_from_d(sc.w, kly_dv3(81 * 128 + 5, 5, 5)) };
    float times[2] = { 30, 31 };
    KlyStreamHint h_path = kly_stream_hint_path(sc.s, sc.w, pts, times, 2, (KlyHintDesc){ .tier = KLY_TIER_LOD });
    KLY_EXPECT(!kly_stream_hint_ready(sc.s, h_soon));
    settle(sc.s, &sc.f, 0);
    KLY_EXPECT_EQ_INT(tier_of(&sc, soon), KLY_TIER_FULL);
    KLY_EXPECT_EQ_INT(tier_of(&sc, later), KLY_TIER_PREFETCH);
    KLY_EXPECT_EQ_INT(tier_of(&sc, remote), KLY_TIER_FULL);
    KLY_EXPECT_EQ_INT(tier_of(&sc, path_a), KLY_TIER_LOD);
    KLY_EXPECT_EQ_INT(tier_of(&sc, path_b), KLY_TIER_LOD);
    /* One request at a time: by deadline, priority breaking the tie. */
    KLY_REQUIRE(sc.f.read_order.len == 4);
    KLY_EXPECT_EQ_U64(sc.f.read_order.data[0], urgent);
    KLY_EXPECT_EQ_U64(sc.f.read_order.data[1], soon);
    KLY_EXPECT_EQ_U64(sc.f.read_order.data[2], later);
    KLY_EXPECT_EQ_U64(sc.f.read_order.data[3], remote);
    KLY_EXPECT(kly_stream_hint_ready(sc.s, h_soon));
    KLY_EXPECT(kly_stream_zone_state(sc.s, soon).instantiated);
    KLY_EXPECT(!kly_stream_zone_state(sc.s, later).instantiated);
    KLY_EXPECT(kly_stream_hint_ready(sc.s, h_later));
    KLY_EXPECT(kly_stream_hint_ready(sc.s, h_remote));
    KLY_EXPECT(kly_stream_hint_ready(sc.s, h_path));
    KLY_EXPECT(kly_stream_hint_ready(sc.s, h_urgent));
    KLY_EXPECT(kly_stream_hint_zone(sc.s, "w:Nowhere/x+0000.y+0000.z+0000", (KlyHintDesc){ 0 }) == 0);
    kly_stream_hint_release(sc.s, h_soon);
    kly_stream_hint_release(sc.s, h_later);
    settle(sc.s, &sc.f, 1);
    KLY_EXPECT_EQ_INT(tier_of(&sc, soon), KLY_TIER_UNLOADED);
    KLY_EXPECT(!kly_stream_hint_ready(sc.s, h_soon)); /* released */
    KLY_EXPECT(!kly_stream_zone_state(sc.s, soon).instantiated);
    scene_fini(&sc);
}

/* Saves carry hints with their ids (an unsaved one, a world shift's, stays
 * with its owner); a malformed payload changes nothing. */
KLY_TEST(stream_hints_save_and_load_with_their_ids) {
    Scene sc;
    scene_world(&sc);
    make_zone(sc.w, C(0, 0, 0));
    KlyZoneKey far = make_zone(sc.w, C(50, 0, 0)), other = make_zone(sc.w, C(60, 0, 0));
    scene_start(&sc, (KlyStreamDesc){ .view_distance_m = 1 });
    KlyStreamView v = view_at(sc.w, 64, 10, 64);
    kly_stream_set_view(sc.s, 0, &v);
    KlyStreamHint h = kly_stream_hint_zone_key(sc.s, far, (KlyHintDesc){ .tier = KLY_TIER_FULL, .deadline_s = 5 });
    KlyStreamHint owned = kly_stream_hint_zone_key(sc.s, other, (KlyHintDesc){ .tier = KLY_TIER_PREFETCH });
    kly_stream_hint_set_saved(sc.s, owned, false);
    settle(sc.s, &sc.f, 0);
    KLY_EXPECT(kly_stream_zone_state(sc.s, far).instantiated);
    KlyBinWriter w = { 0 };
    kly_stream_hints_write(sc.s, &w);
    /* the running game moves on: the saved hint goes, another comes */
    kly_stream_hint_release(sc.s, h);
    KlyStreamHint later = kly_stream_hint_zone_key(sc.s, other, (KlyHintDesc){ .tier = KLY_TIER_FULL });
    settle(sc.s, &sc.f, 0);
    KLY_EXPECT(!kly_stream_zone_state(sc.s, far).instantiated);
    /* a truncated payload: refused, nothing changes */
    KlyBinReader bad = kly_bin_reader(w.bytes.data, w.bytes.len - 1);
    KLY_EXPECT(!kly_stream_hints_read(NULL, &bad));
    bad = kly_bin_reader(w.bytes.data, w.bytes.len - 1);
    KLY_EXPECT(!kly_stream_hints_read(sc.s, &bad));
    KLY_EXPECT(kly_stream_hint_ready(sc.s, later));
    KlyBinReader r = kly_bin_reader(w.bytes.data, w.bytes.len);
    KLY_EXPECT(kly_stream_hints_read(NULL, &r));
    r = kly_bin_reader(w.bytes.data, w.bytes.len);
    KLY_REQUIRE(kly_stream_hints_read(sc.s, &r));
    settle(sc.s, &sc.f, 0);
    KLY_EXPECT(kly_stream_zone_state(sc.s, far).instantiated); /* the saved hint, under its id */
    KLY_EXPECT(kly_stream_hint_ready(sc.s, h));
    KLY_EXPECT(!kly_stream_hint_ready(sc.s, later));            /* the running game's: gone */
    KLY_EXPECT(!kly_stream_zone_state(sc.s, other).instantiated);
    KLY_EXPECT(kly_stream_hint_ready(sc.s, owned)); /* left to its owner */
    kly_stream_hint_release(sc.s, owned);
    /* the next id is the one the run that saved would have handed out */
    KlyStreamHint next = kly_stream_hint_zone_key(sc.s, other, (KlyHintDesc){ .tier = KLY_TIER_PREFETCH });
    KLY_EXPECT_EQ_U64(next, later);
    kly_stream_hint_release(sc.s, h);
    settle(sc.s, &sc.f, 1);
    KLY_EXPECT(!kly_stream_zone_state(sc.s, far).instantiated);
    kly_bin_free(&w);
    scene_fini(&sc);
}

KLY_TEST(stream_velocity_prediction) {
    Scene sc;
    scene_world(&sc);
    for (int x = -3; x <= 6; ++x) make_zone(sc.w, C(x, 0, 0));
    scene_start(&sc, (KlyStreamDesc){ .view_distance_m = 1 });
    KlyStreamView v = view_at(sc.w, 64, 10, 64);
    v.velocity = kly_v3(200, 0, 0); /* 2 s ahead = 400 m = 3+ cells */
    kly_stream_set_view(sc.s, 0, &v);
    tick(sc.s, &sc.f, 0);
    KLY_EXPECT_EQ_INT(tier_of(&sc, kly_zone_key("Main", C(1, 0, 0))), KLY_TIER_FULL);
    KLY_EXPECT_EQ_INT(tier_of(&sc, kly_zone_key("Main", C(2, 0, 0))), KLY_TIER_PREFETCH);
    KLY_EXPECT_EQ_INT(tier_of(&sc, kly_zone_key("Main", C(3, 0, 0))), KLY_TIER_PREFETCH);
    KLY_EXPECT_EQ_INT(tier_of(&sc, kly_zone_key("Main", C(4, 0, 0))), KLY_TIER_UNLOADED);
    KLY_EXPECT_EQ_INT(tier_of(&sc, kly_zone_key("Main", C(-2, 0, 0))), KLY_TIER_UNLOADED);
    settle(sc.s, &sc.f, 0);
    KLY_EXPECT(kly_stream_zone_state(sc.s, kly_zone_key("Main", C(3, 0, 0))).blob_resident);
    KLY_EXPECT(!kly_stream_zone_state(sc.s, kly_zone_key("Main", C(3, 0, 0))).instantiated);
    v.velocity = kly_v3(0, 0, 0);
    kly_stream_set_view(sc.s, 0, &v);
    settle(sc.s, &sc.f, 1);
    KLY_EXPECT_EQ_INT(tier_of(&sc, kly_zone_key("Main", C(3, 0, 0))), KLY_TIER_UNLOADED);
    KLY_EXPECT(!kly_stream_zone_state(sc.s, kly_zone_key("Main", C(3, 0, 0))).blob_resident);
    scene_fini(&sc);
}

/* ---- budgets ---- */

KLY_TEST(stream_budget_evicts_furthest_in_graph) {
    Scene sc;
    scene_world(&sc);
    /* A corridor of zones; graph distance from x=0 grows along it. */
    KlyZoneKey line[8];
    for (int x = 0; x < 8; ++x) line[x] = make_zone(sc.w, C(x, 0, 0));
    /* A teleporter makes x=7 one hop away despite its distance. */
    kly_project_edge_set(sc.p, line[0], line[7], KLY_EDGE_LOD);
    scene_start(&sc, (KlyStreamDesc){ .view_distance_m = 1, .budget_prefetch = 300 });
    KlyStreamView v = view_at(sc.w, 64, 10, 64);
    kly_stream_set_view(sc.s, 0, &v);
    KlyStreamHint hints[8];
    for (int x = 3; x < 8; ++x) hints[x] = kly_stream_hint_zone_key(sc.s, line[x], (KlyHintDesc){ .tier = KLY_TIER_PREFETCH });
    settle(sc.s, &sc.f, 0);
    /* Prefetched: 3..7 at 100 bytes each; budget 300 keeps the nearest
     * three by hops: 7 (1, teleporter), 6 (2, next to 7), then 3 and 5 tie
     * at 3 hops and 3 wins on distance. 4 (4 hops) and 5 go. */
    KLY_EXPECT(kly_stream_zone_state(sc.s, line[7]).blob_resident);
    KLY_EXPECT(kly_stream_zone_state(sc.s, line[6]).blob_resident);
    KLY_EXPECT(kly_stream_zone_state(sc.s, line[3]).blob_resident);
    KLY_EXPECT(!kly_stream_zone_state(sc.s, line[4]).blob_resident);
    KLY_EXPECT(!kly_stream_zone_state(sc.s, line[5]).blob_resident);
    KlyStreamStats st = kly_stream_stats(sc.s);
    KLY_EXPECT(st.bytes[KLY_TIER_PREFETCH] <= 300);
    KLY_EXPECT_EQ_INT(st.evictions, 2);
    /* Stable: further ticks don't reload what was evicted. */
    int reads = sc.f.reads;
    settle(sc.s, &sc.f, 1);
    KLY_EXPECT_EQ_INT(sc.f.reads, reads);
    for (int x = 3; x < 8; ++x) kly_stream_hint_release(sc.s, hints[x]);
    scene_fini(&sc);
}

KLY_TEST(stream_budget_full_falls_back_to_lod) {
    Scene sc;
    scene_world(&sc);
    for (int x = -1; x <= 1; ++x)
        for (int z = -1; z <= 1; ++z) make_zone(sc.w, C(x, 0, z));
    scene_start(&sc, (KlyStreamDesc){ .view_distance_m = 1000, .budget_full = 500 });
    KlyStreamView v = view_at(sc.w, 64, 10, 64);
    kly_stream_set_view(sc.s, 0, &v);
    settle(sc.s, &sc.f, 0);
    KlyStreamStats st = kly_stream_stats(sc.s);
    KLY_EXPECT(st.bytes[KLY_TIER_FULL] <= 500);
    KLY_EXPECT(kly_stream_zone_state(sc.s, kly_zone_key("Main", C(0, 0, 0))).instantiated); /* active kept */
    uint32_t full = 0, lod = 0;
    for (int x = -1; x <= 1; ++x)
        for (int z = -1; z <= 1; ++z) {
            KlyTier t = tier_of(&sc, kly_zone_key("Main", C(x, 0, z)));
            full += t >= KLY_TIER_FULL;
            lod += t == KLY_TIER_LOD;
        }
    KLY_EXPECT_EQ_INT(full, 5);
    KLY_EXPECT_EQ_INT(lod, 4);
    /* Same hop count: the nearer face neighbours win over the corners. */
    KLY_EXPECT_EQ_INT(tier_of(&sc, kly_zone_key("Main", C(1, 0, 0))), KLY_TIER_FULL);
    KLY_EXPECT_EQ_INT(tier_of(&sc, kly_zone_key("Main", C(1, 0, 1))), KLY_TIER_LOD);
    scene_fini(&sc);
}

/* ---- paired worlds ---- */

KLY_TEST(stream_paired_worlds_mirror) {
    Scene sc;
    scene_world(&sc);
    KlyWorld *spirit = kly_project_world_create(sc.p, &(KlyWorldDesc){ .key = "Spirit" });
    KlyWorld *echo = kly_project_world_create(sc.p, &(KlyWorldDesc){ .key = "Echo" });
    KlyWorld *dream = kly_project_world_create(sc.p, &(KlyWorldDesc){ .key = "Dream" });
    make_zone(sc.w, C(0, 0, 0));
    make_zone(sc.w, C(1, 0, 0));
    KlyZoneKey s0 = make_zone(spirit, C(0, 0, 0)), s1 = make_zone(spirit, C(1, 0, 0)), s9 = make_zone(spirit, C(9, 0, 0));
    KlyZoneKey e0 = make_zone(echo, C(0, 0, 0));
    KlyZoneKey d0 = make_zone(dream, C(0, 0, 0));
    kly_project_pair_worlds(sc.p, "Main", "Spirit", false);
    kly_project_pair_worlds(sc.p, "Echo", "Dream", true);
    scene_start(&sc, (KlyStreamDesc){ .view_distance_m = 1 });
    KlyStreamView v = view_at(sc.w, 64, 10, 64);
    kly_stream_set_view(sc.s, 0, &v);
    KlyStreamView ve = view_at(echo, 64, 10, 64);
    kly_stream_set_view(sc.s, 1, &ve);
    settle(sc.s, &sc.f, 0);
    KLY_EXPECT_EQ_INT(tier_of(&sc, s0), KLY_TIER_PREFETCH);
    KLY_EXPECT_EQ_INT(tier_of(&sc, s1), KLY_TIER_PREFETCH);
    KLY_EXPECT_EQ_INT(tier_of(&sc, s9), KLY_TIER_UNLOADED);
    KLY_EXPECT(kly_stream_zone_state(sc.s, s0).blob_resident);
    KLY_EXPECT(!kly_stream_zone_state(sc.s, s0).instantiated);
    KLY_EXPECT_EQ_INT(tier_of(&sc, e0), KLY_TIER_ACTIVE);
    KLY_EXPECT_EQ_INT(tier_of(&sc, d0), KLY_TIER_LOD);
    /* A shift: the view moves to the partner world; its zone is ready to
     * instantiate at the next tick (no read needed). */
    int reads = sc.f.reads;
    KlyStreamView vs = view_at(spirit, 64, 10, 64);
    kly_stream_set_view(sc.s, 0, &vs);
    tick(sc.s, &sc.f, 1);
    KLY_EXPECT(kly_stream_zone_state(sc.s, s0).instantiated);
    KLY_EXPECT_EQ_INT(sc.f.reads, reads);
    scene_fini(&sc);
}

/* ---- generate stage ---- */

KLY_TEST(stream_generate_stage) {
    Scene sc;
    scene_world(&sc);
    KlyZoneKey g = make_zone(sc.w, C(0, 0, 0));
    KlyZoneKey ahead = make_zone(sc.w, C(5, 0, 0));
    kly_world_zone_set_generator(sc.w, g, (KlyZoneGenerator){ true, 1, 1 });
    kly_world_zone_set_generator(sc.w, ahead, (KlyZoneGenerator){ true, 2, 1 });
    KlyStreamDesc d = { .view_distance_m = 1 };
    d.loader = fake_loader(&sc.f);
    d.loader.generate = f_generate;
    scene_start(&sc, d);
    KlyStreamView v = view_at(sc.w, 64, 10, 64);
    kly_stream_set_view(sc.s, 0, &v);
    KlyStreamHint h = kly_stream_hint_zone_key(sc.s, ahead, (KlyHintDesc){ .tier = KLY_TIER_PREFETCH });
    tick(sc.s, &sc.f, 0);
    kly_stream_wait_idle(sc.s);
    tick(sc.s, &sc.f, 0); /* read applied; generate scheduled */
    KLY_EXPECT(!kly_stream_zone_state(sc.s, g).instantiated);
    settle(sc.s, &sc.f, 0);
    KLY_EXPECT(kly_stream_zone_state(sc.s, g).instantiated);
    KLY_EXPECT_EQ_INT(sc.f.generates, 1); /* the prefetched zone is not generated */
    KLY_EXPECT_EQ_INT(kly_stream_stats(sc.s).bytes[KLY_TIER_FULL], 200);
    kly_stream_hint_release(sc.s, h);
    scene_fini(&sc);
}

/* ---- determinism ---- */

static uint64_t run_scripted(KlyJobSystem *jobs, uint64_t delay_seed, uint64_t *per_tick, uint32_t ticks) {
    Scene sc;
    scene_world(&sc);
    for (int x = -4; x <= 4; ++x)
        for (int z = -4; z <= 4; ++z)
            if ((x * 7 + z * 3) % 5 != 0) make_zone(sc.w, C(x, 0, z));
    for (int y = -2; y <= 2; ++y) make_zone(sc.w, C(5, y, 0));
    kly_project_edge_set(sc.p, kly_zone_key("Main", C(1, 0, 2)), kly_zone_key("Main", C(5, 2, 0)), KLY_EDGE_FULL);
    sc.f.delay_seed = delay_seed;
    scene_start(&sc, (KlyStreamDesc){ .jobs = jobs, .max_inflight = 6, .view_distance_m = 700, .budget_full = 1200,
                                      .budget_lod = 120 });
    KlyZoneTracker t;
    kly_zone_tracker_init(&t, sc.w);
    KlyStreamHint h = 0;
    for (uint32_t i = 0; i < ticks; ++i) {
        double time = i / 60.0;
        KlyDVec3 p = kly_dv3(-400.0 + i * 37.0, 20.0, 64.0 + (i % 7) * 30.0);
        KlyGlobalPos focus = kly_world_pos_from_d(sc.w, p);
        kly_zone_tracker_update(&t, focus);
        KlyStreamView v = { .active = t.active, .focus = focus, .velocity = kly_v3(37 * 60.0f, 0, 0) };
        kly_stream_set_view(sc.s, 0, &v);
        if (i == 5) h = kly_stream_hint_zone(sc.s, "w:Main/x+0005.y-0002.z+0000", (KlyHintDesc){ .tier = KLY_TIER_FULL, .deadline_s = 1 });
        if (i == 15) kly_stream_hint_release(sc.s, h);
        tick(sc.s, &sc.f, time);
        per_tick[i] = kly_stream_state_hash(sc.s);
        kly_stream_wait_idle(sc.s); /* every completion lands before the next boundary */
    }
    uint64_t total = kly_stream_stats(sc.s).instantiations;
    kly_zone_tracker_fini(&t);
    scene_fini(&sc);
    return total;
}

KLY_TEST(stream_determinism_across_threads_and_completion_order) {
    enum { TICKS = 30 };
    uint64_t ref[TICKS], got[TICKS];
    uint64_t ref_inst = run_scripted(NULL, 0, ref, TICKS);
    KLY_EXPECT(ref_inst > 0);
    const uint32_t workers[] = { 1, 2, 4 };
    for (size_t wi = 0; wi < KLY_ARRAY_COUNT(workers); ++wi) {
        KlyJobSystem *js = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = workers[wi], .name = "stream" });
        for (uint64_t seed = 1; seed <= 2; ++seed) {
            uint64_t inst = run_scripted(js, seed * 0x9e37 + wi, got, TICKS);
            KLY_EXPECT_EQ_U64(inst, ref_inst);
            for (int i = 0; i < TICKS; ++i)
                if (got[i] != ref[i]) {
                    kly_test_fail(__FILE__, __LINE__, "tick %d differs (workers %u, seed %llu)", i, workers[wi],
                                  (unsigned long long)seed);
                    break;
                }
        }
        kly_jobs_destroy(js);
    }
}

/* ---- vertical climb ---- */

static uint32_t max_selected_level(KlyStreamer *s, uint32_t *count) {
    KlyHlodKey keys[256];
    uint32_t n = kly_stream_hlod_selected(s, keys, 256), max = 0;
    for (uint32_t i = 0; i < n && i < 256; ++i) max = KLY_MAX(max, keys[i].level);
    if (count) *count = n;
    return max;
}

KLY_TEST(stream_vertical_climb_through_empty_cells) {
    Scene sc;
    scene_world(&sc);
    for (int x = 0; x < 8; ++x)
        for (int z = 0; z < 8; ++z) make_zone(sc.w, C(x, 0, z));
    scene_start(&sc, (KlyStreamDesc){ .view_distance_m = 100000 });
    KlyZoneTracker t;
    kly_zone_tracker_init(&t, sc.w);
    double cx = 4 * 128.0, cz = 4 * 128.0;
    /* Start two cells up: nothing around the focus has content. */
    kly_zone_tracker_update(&t, kly_world_pos_from_d(sc.w, kly_dv3(cx, 2 * 64.0 + 10, cz)));
    uint32_t first_level = 99, last_level = 0, last_count = 0, changes = 0;
    int reads_seen = 0;
    for (int i = 0; i <= 260; ++i) {
        double y = 2 * 64.0 + 10 + i * 20.0; /* rises ~5 km */
        KlyGlobalPos focus = kly_world_pos_from_d(sc.w, kly_dv3(cx, y, cz));
        changes += kly_zone_tracker_update(&t, focus);
        KlyStreamView v = { .active = t.active, .focus = focus, .velocity = kly_v3(0, 1200, 0) };
        kly_stream_set_view(sc.s, 0, &v);
        tick(sc.s, &sc.f, i / 60.0);
        kly_stream_wait_idle(sc.s);
        KLY_EXPECT(t.active.implicit);
        KLY_EXPECT_EQ_INT(tier_of(&sc, t.active.key), KLY_TIER_ACTIVE);
        reads_seen += sc.f.reads;
        uint32_t lvl = max_selected_level(sc.s, &last_count);
        if (i == 0) first_level = lvl;
        last_level = lvl;
    }
    tick(sc.s, &sc.f, 4);
    max_selected_level(sc.s, &last_count);
    KLY_EXPECT(changes >= 60);           /* the active zone changed every 64 m... */
    KLY_EXPECT_EQ_INT(reads_seen, 0);    /* ...without a single zone-file read */
    KLY_EXPECT_EQ_INT(sc.f.instantiated, 0);
    KLY_EXPECT(first_level < last_level);
    KLY_EXPECT_EQ_INT(last_level, 3);
    KLY_EXPECT(last_count >= 1 && last_count <= 2); /* converged on a handful of coarse blocks */
    /* The ground is drawn from HLODs throughout. */
    KLY_EXPECT_EQ_INT(tier_of(&sc, kly_zone_key("Main", C(3, 0, 3))), KLY_TIER_LOD);
    KLY_EXPECT_EQ_INT(kly_stream_zone_state(sc.s, kly_zone_key("Main", C(3, 0, 3))).resident, KLY_TIER_LOD);
    kly_zone_tracker_fini(&t);
    scene_fini(&sc);
}

KLY_TEST(stream_hlod_sparse_and_refines_around_full) {
    Scene sc;
    scene_world(&sc);
    make_zone(sc.w, C(0, 0, 0));
    make_zone(sc.w, C(1, 0, 0));
    make_zone(sc.w, C(-20, 0, 0));
    scene_start(&sc, (KlyStreamDesc){ .view_distance_m = 100000, .sse_threshold_px = 1e9f });
    KlyStreamView v = view_at(sc.w, 64, 10, 64);
    kly_stream_set_view(sc.s, 0, &v);
    tick(sc.s, &sc.f, 0);
    KlyHlodKey keys[16];
    uint32_t n = kly_stream_hlod_selected(sc.s, keys, 16);
    /* Huge threshold = coarsest wherever allowed; the block holding the
     * Full zones refines down, the empty rest of the world has no nodes. */
    for (uint32_t i = 0; i < n && getenv("KLY_TEST_VERBOSE"); ++i)
        fprintf(stderr, "    node L%d (%d %d %d)\n", keys[i].level, keys[i].block.x, keys[i].block.y, keys[i].block.z);
    KLY_REQUIRE(n == 1);
    KLY_EXPECT_EQ_INT(keys[0].level, 3);
    KLY_EXPECT(kly_iv3_eq(keys[0].block, C(-3, 0, 0)));
    scene_fini(&sc);
}

/* ---- presentation ---- */

static bool has_node(const KlyHlodKey *keys, uint32_t n, KlyHlodKey k) {
    for (uint32_t i = 0; i < n; ++i)
        if (keys[i].world == k.world && keys[i].level == k.level && kly_iv3_eq(keys[i].block, k.block)) return true;
    return false;
}

KLY_TEST(stream_cross_fade_keeps_coarse_until_rendered) {
    Scene sc;
    scene_world(&sc);
    KlyZoneKey a = make_zone(sc.w, C(0, 0, 0));
    KlyZoneKey b = make_zone(sc.w, C(3, 0, 0));
    scene_start(&sc, (KlyStreamDesc){ .view_distance_m = 1000, .presentation = true, .fade_s = 0.25f, .sse_threshold_px = 1e9f });
    KlyStreamView v = view_at(sc.w, 64, 10, 64);
    kly_stream_set_view(sc.s, 0, &v);
    settle(sc.s, &sc.f, 0);
    /* b is LOD, drawn by the coarsest node that holds no Full zone (level 1:
     * cells 2-3); it fades in only after one presented frame. */
    KlyHlodKey bn = kly_hlod_key(sc.w, C(3, 0, 0), 1);
    KlyHlodKey b0 = kly_hlod_key(sc.w, C(3, 0, 0), 0);
    KlyHlodKey sel[8];
    uint32_t n = kly_stream_hlod_selected(sc.s, sel, 8);
    KLY_REQUIRE(n == 1);
    KLY_EXPECT(has_node(sel, n, bn));
    KLY_EXPECT_NEAR(kly_stream_hlod_alpha(sc.s, bn), 0, 0);
    kly_stream_present(sc.s, 0.1f);
    KLY_EXPECT_NEAR(kly_stream_hlod_alpha(sc.s, bn), 0, 0);
    kly_stream_present(sc.s, 0.1f);
    KLY_EXPECT_NEAR(kly_stream_hlod_alpha(sc.s, bn), 0.4, 1e-6);
    /* Move next to b: it becomes Full; its LOD stays until the full version
     * has rendered one frame and faded in. */
    KlyStreamView vb = view_at(sc.w, 2 * 128 + 64, 10, 64);
    kly_stream_set_view(sc.s, 0, &vb);
    settle(sc.s, &sc.f, 1);
    KlyZoneStreamState st = kly_stream_zone_state(sc.s, b);
    KLY_EXPECT(st.instantiated);
    KLY_EXPECT(st.fade.draw_full && st.fade.draw_lod);
    KLY_EXPECT_NEAR(st.fade.full_alpha, 0, 0);
    KLY_EXPECT(kly_stream_hlod_resident(sc.s, bn)); /* retiring, still drawn */
    KLY_EXPECT(!kly_stream_hlod_resident(sc.s, b0)); /* no I/O for a LOD that is going away */
    n = kly_stream_hlod_selected(sc.s, sel, 8);
    KLY_EXPECT(has_node(sel, KLY_MIN(n, 8u), bn));
    kly_stream_present(sc.s, 0.1f); /* first frame with full content */
    KLY_EXPECT_NEAR(kly_stream_zone_state(sc.s, b).fade.full_alpha, 0, 0);
    for (int i = 0; i < 4; ++i) kly_stream_present(sc.s, 0.1f);
    st = kly_stream_zone_state(sc.s, b);
    KLY_EXPECT_NEAR(st.fade.full_alpha, 1, 0);
    KLY_EXPECT(!st.fade.draw_lod);
    tick(sc.s, &sc.f, 2);
    KLY_EXPECT(!kly_stream_hlod_resident(sc.s, bn)); /* released once replacements faded in */
    KLY_EXPECT(!kly_stream_hlod_resident(sc.s, b0));
    (void)a;
    scene_fini(&sc);
}

KLY_TEST(stream_fade_off_without_presentation) {
    Scene sc;
    scene_world(&sc);
    KlyZoneKey a = make_zone(sc.w, C(0, 0, 0));
    scene_start(&sc, (KlyStreamDesc){ 0 });
    KlyStreamView v = view_at(sc.w, 64, 10, 64);
    kly_stream_set_view(sc.s, 0, &v);
    settle(sc.s, &sc.f, 0);
    KlyZoneStreamState st = kly_stream_zone_state(sc.s, a);
    KLY_EXPECT(st.fade.draw_full && !st.fade.draw_lod && st.fade.full_alpha == 1.0f);
    scene_fini(&sc);
}

/* ---- staleness and baking ---- */

KLY_TEST(stream_stale_marks_and_bakes_children_first) {
    Scene sc;
    scene_world(&sc);
    KlyZoneKey a = make_zone(sc.w, C(0, 0, 0));
    KlyZoneKey b = make_zone(sc.w, C(5, 0, 0));
    KlyJobSystem *js = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 2, .name = "stream" });
    KlyStreamDesc d = { .jobs = js, .view_distance_m = 100000, .max_inflight = 8 };
    d.loader = fake_loader(&sc.f);
    scene_start(&sc, d);
    KlyStreamView v = view_at(sc.w, 64, 600, 64);
    kly_stream_set_view(sc.s, 0, &v);
    settle(sc.s, &sc.f, 0);
    kly_stream_zone_changed(sc.s, sc.w, a);
    kly_stream_zone_changed(sc.s, sc.w, b);
    /* level 0 of each, their level-1 and level-2 parents, one shared level 3. */
    KLY_EXPECT_EQ_INT(kly_stream_stale_count(sc.s), 7);
    KLY_EXPECT(kly_stream_hlod_stale(sc.s, kly_hlod_key(sc.w, C(0, 0, 0), 0)));
    KLY_EXPECT(kly_stream_hlod_stale(sc.s, kly_hlod_key(sc.w, C(5, 0, 0), 3)));
    KLY_EXPECT(!kly_stream_hlod_stale(sc.s, kly_hlod_key(sc.w, C(9, 0, 0), 0)));
    KlyHlodKey order[8];
    KLY_REQUIRE(kly_stream_stale_nodes(sc.s, order, 8) == 7);
    for (int i = 1; i < 7; ++i) KLY_EXPECT(order[i - 1].level <= order[i].level);
    kly_stream_destroy(sc.s);
    /* Now with a baker. */
    d.loader.bake_hlod = f_bake;
    scene_start(&sc, d);
    kly_stream_set_view(sc.s, 0, &v);
    settle(sc.s, &sc.f, 0);
    kly_stream_zone_changed(sc.s, sc.w, a);
    kly_stream_zone_changed(sc.s, sc.w, b);
    int loads = sc.f.hlod_loads;
    settle(sc.s, &sc.f, 1);
    KLY_EXPECT_EQ_INT(sc.f.bakes, 7);
    for (int i = 1; i < 7; ++i) KLY_EXPECT(sc.f.bake_order_level[i - 1] <= sc.f.bake_order_level[i]);
    KLY_EXPECT_EQ_INT(kly_stream_stale_count(sc.s), 0);
    KLY_EXPECT(sc.f.hlod_loads > loads); /* resident nodes reloaded after their bake */
    scene_fini(&sc);
    kly_jobs_destroy(js);
}

/* An edit that lands while a node's bake is in flight may not be in that
 * bake: the node must stay stale and bake again. */
KLY_TEST(stream_edit_during_bake_keeps_the_node_stale) {
    Scene sc;
    scene_world(&sc);
    KlyZoneKey a = make_zone(sc.w, C(0, 0, 0));
    KlyStreamDesc d = { .view_distance_m = 100000 };
    d.loader = fake_loader(&sc.f);
    d.loader.bake_hlod = f_bake;
    scene_start(&sc, d);
    KlyStreamView v = view_at(sc.w, 64, 600, 64);
    kly_stream_set_view(sc.s, 0, &v);
    settle(sc.s, &sc.f, 0);
    kly_stream_zone_changed(sc.s, sc.w, a);
    KlyHlodKey l0 = kly_hlod_key(sc.w, C(0, 0, 0), 0);
    tick(sc.s, &sc.f, 1); /* level 0 bakes (no job system: done, not yet applied) */
    KLY_REQUIRE(sc.f.bakes == 1);
    kly_stream_zone_changed(sc.s, sc.w, a); /* edited meanwhile */
    tick(sc.s, &sc.f, 1);                   /* the bake completes */
    KLY_EXPECT(kly_stream_hlod_stale(sc.s, l0));
    settle(sc.s, &sc.f, 2);
    KLY_EXPECT_EQ_INT(kly_stream_stale_count(sc.s), 0);
    KLY_EXPECT_EQ_INT(sc.f.bake_order_level[1], 0); /* level 0 baked again */
    scene_fini(&sc);
}

/* A record made while the focus stood in an empty cell keeps the cell's
 * key when a zone is created there with that anchor: it must not keep
 * believing the zone is empty. */
KLY_TEST(stream_implicit_zone_becoming_real_loads) {
    Scene sc;
    scene_world(&sc);
    scene_start(&sc, (KlyStreamDesc){ 0 });
    KlyStreamView v = view_at(sc.w, 64, 10, 64);
    KLY_REQUIRE(v.active.implicit);
    kly_stream_set_view(sc.s, 0, &v);
    settle(sc.s, &sc.f, 0);
    KlyZoneKey a = make_zone(sc.w, C(0, 0, 0));
    KLY_REQUIRE(a == v.active.key);
    v = view_at(sc.w, 64, 10, 64);
    KLY_REQUIRE(!v.active.implicit);
    kly_stream_set_view(sc.s, 0, &v);
    settle(sc.s, &sc.f, 1);
    KlyZoneStreamState st = kly_stream_zone_state(sc.s, a);
    KLY_EXPECT(st.has_content);
    KLY_EXPECT(st.instantiated);
    KLY_EXPECT_EQ_INT(sc.f.instantiated, 1);
    scene_fini(&sc);
}

/* ---- scale ---- */

KLY_TEST(stream_tick_scales_to_a_thousand_zones) {
    Scene sc;
    scene_world(&sc);
    for (int x = 0; x < 32; ++x)
        for (int z = 0; z < 32; ++z) make_zone(sc.w, C(x, 0, z));
    scene_start(&sc, (KlyStreamDesc){ .view_distance_m = 1500 });
    KlyZoneTracker t;
    kly_zone_tracker_init(&t, sc.w);
    uint64_t t0 = kly_time_ns();
    for (int i = 0; i < 60; ++i) {
        KlyGlobalPos focus = kly_world_pos_from_d(sc.w, kly_dv3(2048 + i * 10.0, 20, 2048));
        kly_zone_tracker_update(&t, focus);
        KlyStreamView v = { .active = t.active, .focus = focus, .velocity = kly_v3(600, 0, 0) };
        kly_stream_set_view(sc.s, 0, &v);
        tick(sc.s, &sc.f, i / 60.0);
    }
    double ms = (double)(kly_time_ns() - t0) / 1e6 / 60.0;
    if (getenv("KLY_TEST_VERBOSE")) fprintf(stderr, "    stream tick over 1024 zones: %.3f ms\n", ms);
    KLY_EXPECT(ms < 50.0); /* generous: debug and sanitizer builds */
    KLY_EXPECT(kly_stream_stats(sc.s).desired_zones > 100);
    kly_zone_tracker_fini(&t);
    scene_fini(&sc);
}
