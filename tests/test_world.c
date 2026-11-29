#include "kly_test.h"
#include "kly/log.h"
#include "kly/thread.h"
#include "kly/world.h"

#include <stdio.h>

/* Quiet expected-error logs inside a scope. */
#define QUIET_BEGIN() kly_log_set_level((KlyLogLevel)(KLY_LOG_ERROR + 1))
#define QUIET_END() kly_log_set_level(KLY_LOG_WARN)

static KlyIVec3 C(int x, int y, int z) { return kly_iv3(x, y, z); }

static KlyProject *make_project(KlyEcs *ecs) {
    return kly_project_create(&(KlyProjectDesc){ .name = "Test", .ecs = ecs });
}

static KlyZoneKey make_zone(KlyWorld *w, KlyIVec3 c) {
    KlyZoneKey k = 0;
    KLY_CHECK(kly_world_zone_create(w, &c, 1, NULL, &k));
    return k;
}

/* ---- location IDs ---- */

KLY_TEST(world_id_format) {
    char buf[KLY_ZONE_ID_MAX];
    kly_zone_id_format(C(3, -1, 0), buf, sizeof buf);
    KLY_EXPECT_STR(buf, "x+0003.y-0001.z+0000");
    kly_zone_id_format(C(12345, -99999, 7), buf, sizeof buf);
    KLY_EXPECT_STR(buf, "x+12345.y-99999.z+0007");
    kly_zone_id_format(C(INT32_MIN, INT32_MAX, 0), buf, sizeof buf);
    KLY_EXPECT_STR(buf, "x-2147483648.y+2147483647.z+0000");
    char fq[KLY_ZONE_FQID_MAX];
    kly_zone_fqid_format("Main", C(3, -1, 0), fq, sizeof fq);
    KLY_EXPECT_STR(fq, "w:Main/x+0003.y-0001.z+0000");
}

KLY_TEST(world_id_parse_roundtrip) {
    const KlyIVec3 cases[] = { C(0, 0, 0), C(3, -1, 0), C(-9999, 10000, -10000), C(INT32_MIN, INT32_MAX, 1) };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(cases); ++i) {
        char buf[KLY_ZONE_ID_MAX];
        kly_zone_id_format(cases[i], buf, sizeof buf);
        KlyIVec3 back;
        KLY_EXPECT(kly_zone_id_parse(kly_str(buf), &back));
        KLY_EXPECT(kly_iv3_eq(back, cases[i]));
    }
    KlyStr key;
    KlyIVec3 a;
    KLY_REQUIRE(kly_zone_fqid_parse(KLY_STR("w:Outdoors/x+0002.y+0000.z-0005"), &key, &a));
    KLY_EXPECT(kly_str_eq_c(key, "Outdoors"));
    KLY_EXPECT(kly_iv3_eq(a, C(2, 0, -5)));
}

KLY_TEST(world_id_parse_rejects_malformed) {
    const char *bad[] = {
        "", "x+0003.y-0001", "x+0003.y-0001.z+0000.", "x0003.y-0001.z+0000", "x+003.y-0001.z+0000",
        "x+00003.y-0001.z+0000", "x-0000.y+0000.z+0000", "x+2147483648.y+0000.z+0000",
        "x-2147483649.y+0000.z+0000", "X+0003.y-0001.z+0000", "x+0003,y-0001.z+0000",
        "y+0003.x-0001.z+0000", "x+0003.y-0001.z+0000 ", " x+0003.y-0001.z+0000", "x++003.y-0001.z+0000",
        "x+99999999999999999999.y+0000.z+0000",
    };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(bad); ++i) {
        if (kly_zone_id_parse(kly_str(bad[i]), NULL)) kly_test_fail(__FILE__, __LINE__, "accepted \"%s\"", bad[i]);
    }
    const char *bad_fq[] = { "Main/x+0000.y+0000.z+0000", "w:/x+0000.y+0000.z+0000", "w:Main", "w:Ma in/x+0000.y+0000.z+0000",
                             "w:1Main/x+0000.y+0000.z+0000", "w:Main/x+0000.y+0000.z+000" };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(bad_fq); ++i) {
        if (kly_zone_fqid_parse(kly_str(bad_fq[i]), NULL, NULL))
            kly_test_fail(__FILE__, __LINE__, "accepted \"%s\"", bad_fq[i]);
        KLY_EXPECT_EQ_U64(kly_zone_key_parse(kly_str(bad_fq[i])), 0);
    }
}

KLY_TEST(world_key_rules) {
    KLY_EXPECT(kly_world_key_valid(KLY_STR("Main")));
    KLY_EXPECT(kly_world_key_valid(KLY_STR("spirit_2-b")));
    KLY_EXPECT(!kly_world_key_valid(KLY_STR("")));
    KLY_EXPECT(!kly_world_key_valid(KLY_STR("2nd")));
    KLY_EXPECT(!kly_world_key_valid(KLY_STR("a/b")));
    KLY_EXPECT(!kly_world_key_valid(KLY_STR("a:b")));
    KLY_EXPECT(!kly_world_key_valid(KLY_STR("abcdefghijklmnopqrstuvwxyz0123456")));
}

KLY_TEST(world_zone_key_is_stable) {
    KlyZoneKey k = kly_zone_key("Main", C(0, 0, 0));
    KLY_EXPECT_EQ_U64(k, kly_hash_cstr("w:Main/x+0000.y+0000.z+0000"));
    KLY_EXPECT_EQ_U64(k, kly_zone_key_parse(KLY_STR("w:Main/x+0000.y+0000.z+0000")));
    /* Pinned: zone keys name files, saves and links forever. */
    KLY_EXPECT_EQ_U64(k, 0x4c967300c4454de6ull);
    KLY_EXPECT(kly_zone_key("Main", C(1, 0, 0)) != k);
    KLY_EXPECT(kly_zone_key("Spirit", C(0, 0, 0)) != k);
    KLY_EXPECT_EQ_U64(kly_world_guid("Main"), kly_hash_cstr("w:Main"));
}

/* ---- worlds ---- */

KLY_TEST(world_create_and_validate) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KLY_REQUIRE(w);
    KLY_EXPECT(kly_iv3_eq(kly_world_cell_size(w), C(128, 64, 128)));
    KLY_EXPECT_NEAR(kly_world_overlap(w), 16, 0);
    KLY_EXPECT_EQ_INT(kly_world_hlod_levels(w), 4);
    KLY_EXPECT_STR(kly_world_display_name(w), "Main");
    kly_world_set_display_name(w, "The Main World");
    KLY_EXPECT_STR(kly_world_display_name(w), "The Main World");
    KLY_EXPECT_STR(kly_world_key(w), "Main");
    QUIET_BEGIN();
    KLY_EXPECT(!kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" }));
    KLY_EXPECT(!kly_project_world_create(p, &(KlyWorldDesc){ .key = "Bad/Key" }));
    KLY_EXPECT(!kly_project_world_create(p, &(KlyWorldDesc){ .key = "B", .cell_size = { 100, 64, 128 } }));
    KLY_EXPECT(!kly_project_world_create(p, &(KlyWorldDesc){ .key = "B", .cell_size = { 32, 0, 32 } }));
    KLY_EXPECT(!kly_project_world_create(p, &(KlyWorldDesc){ .key = "B", .cell_size = { 32, 32, 32 }, .overlap_m = 17 }));
    QUIET_END();
    KlyWorld *dense = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Dense", .cell_size = { 32, 32, 32 }, .overlap_m = -1 });
    KLY_REQUIRE(dense);
    KLY_EXPECT_NEAR(kly_world_overlap(dense), 0, 0);
    KLY_EXPECT(kly_project_world(p, "Dense") == dense);
    KLY_EXPECT_EQ_INT(kly_project_world_count(p), 2);
    kly_project_destroy(p);
}

KLY_TEST(world_pairs) {
    KlyProject *p = make_project(NULL);
    KlyWorld *m = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyWorld *s = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Spirit" });
    kly_project_world_create(p, &(KlyWorldDesc){ .key = "Tiny", .cell_size = { 32, 32, 32 } });
    QUIET_BEGIN();
    KLY_EXPECT(!kly_project_pair_worlds(p, "Main", "Tiny", false));
    KLY_EXPECT(!kly_project_pair_worlds(p, "Main", "Main", false));
    KLY_EXPECT(kly_project_pair_worlds(p, "Main", "Spirit", true));
    KLY_EXPECT(!kly_project_pair_worlds(p, "Spirit", "Main", false));
    QUIET_END();
    bool lod = false;
    KLY_EXPECT(kly_project_world_partner(p, s, &lod) == m);
    KLY_EXPECT(lod);
    KLY_EXPECT(kly_project_world_partner(p, kly_project_world(p, "Tiny"), NULL) == NULL);
    kly_project_destroy(p);
}

/* ---- zones and cells ---- */

KLY_TEST(world_zone_create_anchor_and_lookup) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyIVec3 hall[] = { C(2, 0, 0), C(1, 0, 0), C(1, 0, 1), C(1, -1, 1) };
    KlyZoneKey k;
    KLY_REQUIRE(kly_world_zone_create(w, hall, 4, "Great Hall", &k));
    KLY_EXPECT(kly_iv3_eq(kly_world_zone_anchor(w, k), C(1, -1, 1))); /* lowest X, then Y, then Z */
    KLY_EXPECT_EQ_U64(k, kly_zone_key("Main", C(1, -1, 1)));
    char fq[KLY_ZONE_FQID_MAX];
    kly_world_zone_fqid(w, k, fq, sizeof fq);
    KLY_EXPECT_STR(fq, "w:Main/x+0001.y-0001.z+0001");
    for (int i = 0; i < 4; ++i) KLY_EXPECT_EQ_U64(kly_world_zone_at_cell(w, hall[i]), k);
    KLY_EXPECT_EQ_U64(kly_world_zone_at_cell(w, C(0, 0, 0)), 0);
    uint32_t n;
    const KlyIVec3 *cells = kly_world_zone_cells(w, k, &n);
    KLY_REQUIRE(n == 4);
    KLY_EXPECT(kly_iv3_eq(cells[0], C(1, -1, 1)) && kly_iv3_eq(cells[3], C(2, 0, 0)));
    KLY_EXPECT_STR(kly_world_zone_display_name(w, k), "Great Hall");
    /* Renaming touches only the display name. */
    KLY_EXPECT(kly_world_zone_set_display_name(w, k, "Entrance Hall"));
    KLY_EXPECT_STR(kly_world_zone_display_name(w, k), "Entrance Hall");
    KLY_EXPECT_EQ_U64(kly_world_zone_at_cell(w, hall[0]), k);
    KLY_EXPECT_EQ_U64(kly_project_zone_find(p, KLY_STR("w:Main/x+0001.y-0001.z+0001"), NULL), k);
    /* Default display name is the location ID. */
    KlyZoneKey k2 = make_zone(w, C(5, 5, 5));
    KLY_EXPECT_STR(kly_world_zone_display_name(w, k2), "x+0005.y+0005.z+0005");
    kly_project_destroy(p);
}

KLY_TEST(world_zone_create_rejects_bad_cells) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    make_zone(w, C(0, 0, 0));
    QUIET_BEGIN();
    KlyIVec3 taken[] = { C(1, 0, 0), C(0, 0, 0) };
    KLY_EXPECT(!kly_world_zone_create(w, taken, 2, NULL, NULL));
    KLY_EXPECT_EQ_U64(kly_world_zone_at_cell(w, C(1, 0, 0)), 0); /* nothing half-claimed */
    KlyIVec3 diag[] = { C(5, 0, 0), C(6, 1, 0) };                 /* edge-, not face-connected */
    KLY_EXPECT(!kly_world_zone_create(w, diag, 2, NULL, NULL));
    KlyIVec3 dup[] = { C(5, 0, 0), C(5, 0, 0) };
    KLY_EXPECT(!kly_world_zone_create(w, dup, 2, NULL, NULL));
    KlyIVec3 far = C(KLY_CELL_COORD_MAX + 1, 0, 0);
    KLY_EXPECT(!kly_world_zone_create(w, &far, 1, NULL, NULL));
    KLY_EXPECT(!kly_world_zone_create(w, NULL, 0, NULL, NULL));
    QUIET_END();
    KlyIVec3 edge = C(-KLY_CELL_COORD_MAX, KLY_CELL_COORD_MAX, -KLY_CELL_COORD_MAX);
    KlyZoneKey k;
    KLY_EXPECT(kly_world_zone_create(w, &edge, 1, NULL, &k));
    KLY_EXPECT_EQ_U64(kly_world_zone_at_cell(w, edge), k);
    KLY_EXPECT_EQ_INT(kly_world_zone_count(w), 2);
    kly_project_destroy(p);
}

KLY_TEST(world_zone_add_remove_cells_keeps_id) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyZoneKey k = make_zone(w, C(0, 0, 0));
    KlyIVec3 lower[] = { C(-1, 0, 0), C(-2, 0, 0) };
    KLY_EXPECT(kly_world_zone_add_cells(w, k, lower, 2));
    KLY_EXPECT(kly_iv3_eq(kly_world_zone_anchor(w, k), C(0, 0, 0))); /* anchor fixed at creation */
    KLY_EXPECT_EQ_U64(kly_world_zone_at_cell(w, C(-2, 0, 0)), k);
    QUIET_BEGIN();
    KlyIVec3 detached = C(5, 0, 0);
    KLY_EXPECT(!kly_world_zone_add_cells(w, k, &detached, 1));
    KlyIVec3 middle = C(-1, 0, 0);
    KLY_EXPECT(!kly_world_zone_remove_cells(w, k, &middle, 1)); /* would split */
    KlyIVec3 not_mine = C(9, 9, 9);
    KLY_EXPECT(!kly_world_zone_remove_cells(w, k, &not_mine, 1));
    QUIET_END();
    /* Removing the anchor cell keeps the ID, which stays reserved. */
    KlyIVec3 anchor = C(0, 0, 0);
    KLY_EXPECT(kly_world_zone_remove_cells(w, k, &anchor, 1));
    KLY_EXPECT_EQ_U64(kly_world_zone_at_cell(w, anchor), 0);
    KLY_EXPECT(kly_world_zone_exists(w, k));
    KLY_EXPECT(kly_iv3_eq(kly_world_zone_anchor(w, k), C(0, 0, 0)));
    QUIET_BEGIN();
    KLY_EXPECT(!kly_world_zone_create(w, &anchor, 1, NULL, NULL));
    KlyIVec3 rest[] = { C(-1, 0, 0), C(-2, 0, 0) };
    KLY_EXPECT(!kly_world_zone_remove_cells(w, k, rest, 2)); /* empty */
    QUIET_END();
    /* The freed cell can still join another zone that is anchored elsewhere. */
    KlyIVec3 other[] = { C(0, -1, 0), C(0, 0, 0) };
    KlyZoneKey k2;
    KLY_EXPECT(kly_world_zone_create(w, other, 2, NULL, &k2));
    KLY_EXPECT_EQ_U64(kly_world_zone_at_cell(w, anchor), k2);
    KLY_EXPECT(kly_world_zone_destroy(w, k2));
    KLY_EXPECT_EQ_U64(kly_world_zone_at_cell(w, anchor), 0);
    KLY_EXPECT(!kly_world_zone_exists(w, k2));
    kly_project_destroy(p);
}

/* Level-0 HLOD nodes are keyed by anchor: the lookup by anchor finds a zone
 * whose anchor cell went to another zone. */
KLY_TEST(world_zone_at_anchor_survives_anchor_cell_removal) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyIVec3 cells[] = { C(0, 0, 0), C(1, 0, 0) };
    KlyZoneKey k;
    KLY_REQUIRE(kly_world_zone_create(w, cells, 2, NULL, &k));
    KLY_EXPECT_EQ_U64(kly_world_zone_at_anchor(w, C(0, 0, 0)), k);
    KLY_EXPECT_EQ_U64(kly_world_zone_at_anchor(w, C(1, 0, 0)), 0); /* a cell, not an anchor */
    KlyIVec3 anchor = C(0, 0, 0);
    KLY_REQUIRE(kly_world_zone_remove_cells(w, k, &anchor, 1));
    KlyIVec3 other[] = { C(0, -1, 0), C(0, 0, 0) };
    KlyZoneKey k2;
    KLY_REQUIRE(kly_world_zone_create(w, other, 2, NULL, &k2));
    KLY_EXPECT_EQ_U64(kly_world_zone_at_cell(w, anchor), k2);
    KLY_EXPECT_EQ_U64(kly_world_zone_at_anchor(w, anchor), k);
    KLY_EXPECT_EQ_U64(kly_world_zone_at_anchor(w, C(0, -1, 0)), k2);
    /* An absorbed zone's anchor is an alias, not an anchor. */
    KLY_REQUIRE(kly_world_zone_merge(w, k2, k));
    KLY_EXPECT_EQ_U64(kly_world_zone_at_anchor(w, anchor), 0);
    kly_project_destroy(p);
}

/* A job thread holding the reader lock sees no edit until it lets go. */
typedef struct ReaderCtx {
    KlyWorld *w;
    _Atomic int stage; /* 1 = holding, 2 = done */
    uint32_t before, during;
} ReaderCtx;

static void reader_thread(void *arg) {
    ReaderCtx *rc = arg;
    kly_world_read_lock(rc->w);
    kly_world_read_lock(rc->w); /* readers nest */
    rc->before = kly_world_zone_count(rc->w);
    atomic_store(&rc->stage, 1);
    kly_thread_sleep_ms(60);
    rc->during = kly_world_zone_count(rc->w);
    kly_world_read_unlock(rc->w);
    /* Done before the last unlock: the edit can return as soon as the lock
     * is free, so a store after it could still be pending when the test
     * looks. */
    atomic_store(&rc->stage, 2);
    kly_world_read_unlock(rc->w);
}

KLY_TEST(world_reader_lock_excludes_edits) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    make_zone(w, C(0, 0, 0));
    ReaderCtx rc = { .w = w };
    KlyThread t;
    KLY_REQUIRE(kly_thread_start(&t, "reader", reader_thread, &rc, KLY_THREAD_PRIORITY_NORMAL));
    while (atomic_load(&rc.stage) < 1) kly_thread_yield();
    make_zone(w, C(5, 0, 0)); /* waits for the reader */
    KLY_EXPECT_EQ_INT(atomic_load(&rc.stage), 2);
    kly_thread_join(&t);
    KLY_EXPECT_EQ_INT(rc.before, 1);
    KLY_EXPECT_EQ_INT(rc.during, 1);
    KLY_EXPECT_EQ_INT(kly_world_zone_count(w), 2);
    kly_project_destroy(p);
}

/* Edge edits and extras edits wait for readers too. */
typedef struct ExtrasReader {
    KlyWorld *w;
    KlyZoneKey a, b;
    _Atomic int stage;
    uint32_t extras_before, extras_during;
    KlyEdgeLevel edge_before, edge_during;
} ExtrasReader;

static void extras_reader_thread(void *arg) {
    ExtrasReader *rc = arg;
    KlyProject *p = kly_world_project(rc->w);
    kly_world_read_lock(rc->w);
    rc->extras_before = kly_world_extras(rc->w)->root.child_count;
    rc->edge_before = kly_project_edge_level(p, rc->a, rc->b);
    atomic_store(&rc->stage, 1);
    kly_thread_sleep_ms(60);
    rc->extras_during = kly_world_extras(rc->w)->root.child_count;
    rc->edge_during = kly_project_edge_level(p, rc->a, rc->b);
    atomic_store(&rc->stage, 2); /* before the unlock, as above */
    kly_world_read_unlock(rc->w);
}

KLY_TEST(world_reader_lock_covers_edges_and_extras) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyZoneKey a = make_zone(w, C(0, 0, 0)), b = make_zone(w, C(5, 0, 0));
    for (int round = 0; round < 4; ++round) {
        ExtrasReader rc = { .w = w, .a = a, .b = b };
        KlyThread t;
        KLY_REQUIRE(kly_thread_start(&t, "reader", extras_reader_thread, &rc, KLY_THREAD_PRIORITY_NORMAL));
        while (atomic_load(&rc.stage) < 1) kly_thread_yield();
        if (round == 0) {
            KLY_EXPECT(kly_project_edge_set(p, a, b, KLY_EDGE_LOD)); /* waits for the reader */
        } else if (round == 1) {
            KLY_EXPECT(kly_project_edge_clear(p, a, b));
        } else if (round == 2) {
            KLY_EXPECT(kly_project_portal_edge_add(p, a, b, KLY_EDGE_FULL, true));
        } else {
            kly_project_write_lock(p); /* an extras edit */
            KlyKdlDoc *x = kly_world_extras(w);
            kly_kdl_add(x, &x->root, "environment");
            kly_project_write_unlock(p);
        }
        KLY_EXPECT_EQ_INT(atomic_load(&rc.stage), 2);
        kly_thread_join(&t);
        KLY_EXPECT_EQ_INT(rc.extras_before, rc.extras_during);
        KLY_EXPECT_EQ_INT(rc.edge_before, rc.edge_during);
    }
    KLY_EXPECT_EQ_INT(kly_world_extras(w)->root.child_count, 1);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p, a, b), KLY_EDGE_FULL);
    kly_project_destroy(p);
}

typedef struct MergeLog {
    int calls;
    KlyZoneKey survivor, absorbed;
    KlyDVec3 offset;
} MergeLog;

static void on_merge(void *user, KlyWorld *w, KlyZoneKey s, KlyZoneKey a, KlyDVec3 off) {
    MergeLog *m = user;
    m->calls++;
    m->survivor = s;
    m->absorbed = a;
    m->offset = off;
}

KLY_TEST(world_zone_merge_aliases_and_entities) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyProject *p = make_project(ecs);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    MergeLog log = { 0 };
    kly_project_set_merge_hook(p, on_merge, &log);
    KlyZoneKey a = make_zone(w, C(0, 0, 0));
    KlyZoneKey b = make_zone(w, C(1, 0, 0));
    KlyZoneKey c = make_zone(w, C(2, 0, 0));
    KlyZoneKey far = make_zone(w, C(9, 0, 0));
    KlyEntity za = kly_world_zone_entity(w, a), zb = kly_world_zone_entity(w, b);
    KLY_EXPECT_EQ_U64(kly_entity_guid(ecs, za), a);
    KLY_EXPECT(kly_target(ecs, za, KLY_ID(InWorld), 0) == kly_world_entity(w));
    KlyEntity crate = kly_entity_new(ecs);
    kly_add_id(ecs, crate, kly_pair(KLY_ID(InZone), zb));
    QUIET_BEGIN();
    KLY_EXPECT(!kly_world_zone_merge(w, a, far));
    KLY_EXPECT(!kly_world_zone_merge(w, a, a));
    QUIET_END();
    KLY_REQUIRE(kly_world_zone_merge(w, a, b));
    KLY_EXPECT_EQ_INT(log.calls, 1);
    KLY_EXPECT_EQ_U64(log.survivor, a);
    KLY_EXPECT_EQ_U64(log.absorbed, b);
    KLY_EXPECT_NEAR(log.offset.x, 128, 0);  /* b-local + 128 = a-local */
    KLY_EXPECT(kly_target(ecs, crate, KLY_ID(InZone), 0) == za);
    KLY_EXPECT(!kly_entity_alive(ecs, zb));
    KLY_EXPECT_EQ_U64(kly_world_zone_at_cell(w, C(1, 0, 0)), a);
    KLY_EXPECT_EQ_U64(kly_world_zone_resolve(w, b), a);
    KLY_EXPECT(kly_world_zone_exists(w, b));
    KLY_EXPECT_EQ_INT(kly_world_zone_count(w), 3);
    /* Chained merge: c's ID and b's alias both resolve to the survivor. */
    KLY_REQUIRE(kly_world_zone_merge(w, a, c));
    KLY_EXPECT_EQ_U64(kly_world_zone_resolve(w, c), a);
    KLY_EXPECT_EQ_U64(kly_world_zone_resolve(w, b), a);
    uint32_t n;
    const KlyIVec3 *al = kly_world_zone_aliases(w, a, &n);
    KLY_REQUIRE(n == 2);
    KLY_EXPECT(kly_iv3_eq(al[0], C(1, 0, 0)) && kly_iv3_eq(al[1], C(2, 0, 0)));
    /* Aliases stay reserved. */
    KlyIVec3 c1 = C(1, 0, 0);
    QUIET_BEGIN();
    KLY_EXPECT(!kly_world_zone_create(w, &c1, 1, NULL, NULL));
    QUIET_END();
    kly_project_destroy(p);
    kly_ecs_destroy(ecs);
}

KLY_TEST(world_overlap_overrides) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyZoneKey k = make_zone(w, C(0, 0, 0));
    KLY_EXPECT_NEAR(kly_world_zone_overlap(w, k, KLY_FACE_POS_X), 16, 0);
    KLY_EXPECT(kly_world_zone_set_overlap(w, k, KLY_FACE_POS_X, 4));
    KLY_EXPECT_NEAR(kly_world_zone_overlap(w, k, KLY_FACE_POS_X), 4, 0);
    KLY_EXPECT_NEAR(kly_world_zone_overlap(w, k, KLY_FACE_NEG_X), 16, 0);
    QUIET_BEGIN();
    KLY_EXPECT(!kly_world_zone_set_overlap(w, k, KLY_FACE_POS_Y, 40)); /* > half of 64 */
    QUIET_END();
    KLY_EXPECT(kly_world_zone_set_overlap(w, k, KLY_FACE_POS_X, -1));
    KLY_EXPECT_NEAR(kly_world_zone_overlap(w, k, KLY_FACE_POS_X), 16, 0);
    kly_project_destroy(p);
}

KLY_TEST(world_implicit_refs) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyIVec3 cells[] = { C(0, 0, 0), C(1, 0, 0) };
    KlyZoneKey k;
    kly_world_zone_create(w, cells, 2, NULL, &k);
    KlyZoneRef r = kly_world_zone_ref_at_cell(w, C(1, 0, 0));
    KLY_EXPECT(!r.implicit && r.key == k && kly_iv3_eq(r.anchor, C(0, 0, 0)));
    KlyZoneRef sky = kly_world_zone_ref_at_cell(w, C(0, 7, 0));
    KLY_EXPECT(sky.implicit);
    KLY_EXPECT_EQ_U64(sky.key, kly_zone_key("Main", C(0, 7, 0)));
    KLY_EXPECT(kly_world_zone_ref(w, sky.key).world == NULL);
    kly_project_destroy(p);
}

/* ---- neighbour graph ---- */

static const KlyZoneEdge *find_edge(const KlyZoneEdgeVec *v, KlyZoneKey to) {
    kly_vec_foreach(KlyZoneEdge, e, v) if (e->to == to) return e;
    return NULL;
}

KLY_TEST(graph_spatial_26_directions_sorted) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyZoneKey centre = 0;
    for (int x = -1; x <= 1; ++x)
        for (int y = -1; y <= 1; ++y)
            for (int z = -1; z <= 1; ++z) {
                KlyZoneKey k = make_zone(w, C(x, y, z));
                if (!x && !y && !z) centre = k;
            }
    make_zone(w, C(2, 0, 0)); /* two cells away: not a neighbour of the centre */
    KlyZoneEdgeVec edges = { 0 };
    KLY_REQUIRE(kly_project_zone_edges(p, centre, &edges));
    KLY_EXPECT_EQ_INT(edges.len, 26);
    for (uint32_t i = 0; i < edges.len; ++i) {
        KLY_EXPECT_EQ_INT(edges.data[i].level, KLY_EDGE_FULL);
        KLY_EXPECT_EQ_INT(edges.data[i].sources, KLY_EDGE_SPATIAL);
        KLY_EXPECT(edges.data[i].to_world == w);
        if (i) KLY_EXPECT(edges.data[i - 1].to < edges.data[i].to);
    }
    KLY_EXPECT(!find_edge(&edges, kly_zone_key("Main", C(2, 0, 0))));
    kly_vec_free(&edges);
    kly_project_destroy(p);
}

KLY_TEST(graph_spec_example_override_and_explicit) {
    /* B lies below A but is only reachable from C, two cells away: A -> B
     * None, explicit C -> B Full. */
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyZoneKey a = make_zone(w, C(0, 0, 0));
    KlyZoneKey b = make_zone(w, C(0, -1, 0));
    KlyZoneKey c = make_zone(w, C(2, 0, 0));
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p, a, b), KLY_EDGE_FULL);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p, c, b), KLY_EDGE_NONE);
    KLY_EXPECT(kly_project_edge_set(p, a, b, KLY_EDGE_NONE));
    KLY_EXPECT(kly_project_edge_set(p, c, b, KLY_EDGE_FULL));
    KlyZoneEdgeVec edges = { 0 };
    kly_project_zone_edges(p, a, &edges);
    KLY_EXPECT(!find_edge(&edges, b));
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p, b, a), KLY_EDGE_FULL); /* directed */
    kly_project_zone_edges(p, c, &edges);
    const KlyZoneEdge *cb = find_edge(&edges, b);
    KLY_REQUIRE(cb);
    KLY_EXPECT_EQ_INT(cb->level, KLY_EDGE_FULL);
    KLY_EXPECT_EQ_INT(cb->sources, KLY_EDGE_EXPLICIT);
    /* Downgrade instead of removing. */
    KLY_EXPECT(kly_project_edge_set(p, a, b, KLY_EDGE_LOD));
    kly_project_zone_edges(p, a, &edges);
    KLY_EXPECT(find_edge(&edges, b) && find_edge(&edges, b)->level == KLY_EDGE_LOD);
    KLY_EXPECT_EQ_INT(find_edge(&edges, b)->sources, KLY_EDGE_SPATIAL | KLY_EDGE_OVERRIDE);
    /* Setting a spatial edge back to Full drops the override entirely. */
    KLY_EXPECT(kly_project_edge_set(p, a, b, KLY_EDGE_FULL));
    KLY_EXPECT(!kly_project_edge_clear(p, a, b));
    KLY_EXPECT(kly_project_edge_clear(p, c, b));
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p, c, b), KLY_EDGE_NONE);
    QUIET_BEGIN();
    KLY_EXPECT(!kly_project_edge_set(p, a, a, KLY_EDGE_NONE));
    KLY_EXPECT(!kly_project_edge_set(p, a, 12345, KLY_EDGE_FULL));
    QUIET_END();
    kly_vec_free(&edges);
    kly_project_destroy(p);
}

KLY_TEST(graph_symmetric_and_cross_world) {
    KlyProject *p = make_project(NULL);
    KlyWorld *m = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyWorld *o = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Outdoors" });
    KlyZoneKey a = make_zone(m, C(0, 0, 0));
    KlyZoneKey b = make_zone(m, C(1, 0, 0));
    KlyZoneKey t = make_zone(o, C(2, 0, -5));
    KLY_EXPECT(kly_project_edge_set_symmetric(p, a, b, KLY_EDGE_NONE));
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p, a, b), KLY_EDGE_NONE);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p, b, a), KLY_EDGE_NONE);
    /* Teleporter into another world. */
    KLY_EXPECT(kly_project_edge_set(p, a, t, KLY_EDGE_FULL));
    KlyZoneEdgeVec edges = { 0 };
    kly_project_zone_edges(p, a, &edges);
    KLY_REQUIRE(edges.len == 1);
    KLY_EXPECT_EQ_U64(edges.data[0].to, t);
    KLY_EXPECT(edges.data[0].to_world == o);
    KLY_EXPECT(!kly_project_zones_adjacent(p, a, t));
    KLY_EXPECT(kly_project_zones_adjacent(p, a, b));
    kly_vec_free(&edges);
    kly_project_destroy(p);
}

KLY_TEST(graph_portal_edges_refcounted) {
    KlyProject *p = make_project(NULL);
    KlyWorld *m = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyWorld *o = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Outdoors" });
    KlyZoneKey a = make_zone(m, C(0, 0, 0));
    KlyZoneKey b = make_zone(m, C(1, 0, 0));
    KlyZoneKey t = make_zone(o, C(0, 0, 0));
    KLY_EXPECT(kly_project_portal_edge_add(p, a, t, KLY_EDGE_LOD, true));
    KLY_EXPECT(kly_project_portal_edge_add(p, a, t, KLY_EDGE_FULL, false));
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p, a, t), KLY_EDGE_FULL);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p, t, a), KLY_EDGE_LOD);
    KLY_EXPECT(kly_project_portal_edge_remove(p, a, t, KLY_EDGE_FULL, false));
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p, a, t), KLY_EDGE_LOD);
    KLY_EXPECT(!kly_project_portal_edge_remove(p, a, t, KLY_EDGE_FULL, false));
    KLY_EXPECT(kly_project_portal_edge_remove(p, a, t, KLY_EDGE_LOD, true));
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p, a, t), KLY_EDGE_NONE);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p, t, a), KLY_EDGE_NONE);
    /* A portal still works where the spatial edge was switched off. */
    kly_project_edge_set(p, a, b, KLY_EDGE_NONE);
    kly_project_portal_edge_add(p, a, b, KLY_EDGE_LOD, false);
    KlyZoneEdgeVec edges = { 0 };
    kly_project_zone_edges(p, a, &edges);
    const KlyZoneEdge *e = find_edge(&edges, b);
    KLY_REQUIRE(e);
    KLY_EXPECT_EQ_INT(e->level, KLY_EDGE_LOD);
    KLY_EXPECT_EQ_INT(e->sources, KLY_EDGE_SPATIAL | KLY_EDGE_OVERRIDE | KLY_EDGE_PORTAL);
    kly_vec_free(&edges);
    kly_project_destroy(p);
}

/* A portal edge stored before its target was merged away still names the
 * absorbed zone: adding and removing through either key must find it. */
KLY_TEST(graph_portal_edges_survive_target_merge) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyZoneKey x = make_zone(w, C(0, 0, 9));
    KlyZoneKey a = make_zone(w, C(5, 0, 0));
    KlyZoneKey b = make_zone(w, C(6, 0, 0));
    KLY_REQUIRE(kly_project_portal_edge_add(p, x, a, KLY_EDGE_LOD, true));
    KLY_REQUIRE(kly_world_zone_merge(w, b, a));
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p, x, b), KLY_EDGE_LOD);
    /* A second link to the survivor shares the record. */
    KLY_EXPECT(kly_project_portal_edge_add(p, x, b, KLY_EDGE_LOD, false));
    KLY_EXPECT(kly_project_portal_edge_remove(p, x, b, KLY_EDGE_LOD, false));
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p, x, b), KLY_EDGE_LOD);
    /* The original link goes away completely, named by the alias. */
    KLY_EXPECT(kly_project_portal_edge_remove(p, x, a, KLY_EDGE_LOD, true));
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p, x, b), KLY_EDGE_NONE);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p, b, x), KLY_EDGE_NONE);
    kly_project_destroy(p);
}

KLY_TEST(graph_follows_cell_edits_and_merges) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyZoneKey a = make_zone(w, C(0, 0, 0));
    KlyZoneKey b = make_zone(w, C(3, 0, 0));
    KlyZoneKey c = make_zone(w, C(4, 0, 0));
    KlyZoneKey far = make_zone(w, C(0, 0, 9));
    KLY_EXPECT(!kly_project_zones_adjacent(p, a, b));
    KlyIVec3 grow[] = { C(1, 0, 0), C(2, 0, 0) };
    kly_world_zone_add_cells(w, a, grow, 2);   /* adjacency cache must refresh */
    KLY_EXPECT(kly_project_zones_adjacent(p, a, b));
    /* Edges to an absorbed zone resolve to the survivor. */
    kly_project_edge_set(p, far, c, KLY_EDGE_LOD);
    kly_world_zone_merge(w, b, c);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(p, far, b), KLY_EDGE_LOD);
    KlyZoneEdgeVec edges = { 0 };
    kly_project_zone_edges(p, far, &edges);
    KLY_REQUIRE(edges.len == 1);
    KLY_EXPECT_EQ_U64(edges.data[0].to, b);
    kly_vec_free(&edges);
    kly_project_destroy(p);
}

KLY_TEST(graph_implicit_zone_edges) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyZoneKey ground = make_zone(w, C(0, 0, 0));
    KlyZoneEdgeVec edges = { 0 };
    kly_zone_ref_edges(kly_world_zone_ref_at_cell(w, C(1, 1, 1)), &edges);
    KLY_REQUIRE(edges.len == 1);
    KLY_EXPECT_EQ_U64(edges.data[0].to, ground);
    kly_zone_ref_edges(kly_world_zone_ref_at_cell(w, C(0, 5, 0)), &edges);
    KLY_EXPECT_EQ_INT(edges.len, 0);
    kly_vec_free(&edges);
    kly_project_destroy(p);
}

/* ---- coordinates ---- */

KLY_TEST(coords_global_roundtrip_and_normalize) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyGlobalPos g = kly_world_pos_from_d(w, kly_dv3(-1.5, 70.0, 256.25));
    KLY_EXPECT(kly_iv3_eq(g.cell, C(-1, 1, 2)));
    KLY_EXPECT_NEAR(g.local.x, 126.5, 0);
    KLY_EXPECT_NEAR(g.local.y, 6.0, 0);
    KLY_EXPECT_NEAR(g.local.z, 0.25, 0);
    KlyDVec3 d = kly_world_pos_to_d(w, g);
    KLY_EXPECT_NEAR(d.x, -1.5, 0);
    KlyGlobalPos n = kly_world_pos_normalize(w, (KlyGlobalPos){ C(0, 0, 0), kly_v3(-0.5f, 130.0f, 256.0f) });
    KLY_EXPECT(kly_iv3_eq(n.cell, C(-1, 2, 2)));
    KLY_EXPECT_NEAR(n.local.x, 127.5, 0);
    KLY_EXPECT_NEAR(n.local.y, 2.0, 0);
    KLY_EXPECT_NEAR(n.local.z, 0.0, 0);
    /* Tiny negative offsets must not normalise to local == size. */
    KlyGlobalPos t = kly_world_pos_normalize(w, (KlyGlobalPos){ C(0, 0, 0), kly_v3(-1e-9f, 0, 0) });
    KLY_EXPECT(t.local.x < 128.0f && t.local.x >= 0.0f);
    /* Zone-local <-> global. */
    KlyVec3 local = kly_world_global_to_zone(w, C(2, 0, 0), (KlyGlobalPos){ C(3, 1, 0), kly_v3(1, 2, 3) });
    KLY_EXPECT_NEAR(local.x, 129, 0);
    KLY_EXPECT_NEAR(local.y, 66, 0);
    KlyGlobalPos back = kly_world_zone_to_global(w, C(2, 0, 0), local);
    KLY_EXPECT(kly_iv3_eq(back.cell, C(3, 1, 0)) && kly_v3_near(back.local, kly_v3(1, 2, 3), 0));
    kly_project_destroy(p);
}

KLY_TEST(coords_rebase_is_exact) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyIVec3 anchors[] = { C(0, 0, 0), C(1, 0, 0), C(-3, 2, 7), C(40, -5, -40) };
    const float samples[] = { 0.1f, 3.14159f, -77.77f, 1e-3f, 100.0001f, -0.3333f };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(anchors); ++i)
        for (size_t j = 0; j < KLY_ARRAY_COUNT(anchors); ++j) {
            KlyDVec3 off = kly_world_rebase_offset(w, anchors[i], anchors[j]);
            KlyDVec3 inv = kly_world_rebase_offset(w, anchors[j], anchors[i]);
            KLY_EXPECT(off.x == -inv.x && off.y == -inv.y && off.z == -inv.z);
            KLY_EXPECT((double)(float)off.x == off.x && (double)(float)off.y == off.y);
            for (size_t s = 0; s < KLY_ARRAY_COUNT(samples); ++s) {
                /* The offset is a multiple of 128 m, so a float shift that
                 * moves a value toward the new origin is exact: the
                 * result is a multiple of the old ulp and no larger. */
                float v = samples[s];
                float there = v + (float)off.x;
                if (fabsf(there) <= fabsf(v)) {
                    KLY_EXPECT((double)there == (double)v + off.x);
                    KLY_EXPECT(there + (float)inv.x == v); /* and back, bit for bit */
                }
                /* The rebase matches the double-precision global position. */
                KlyGlobalPos g = kly_world_zone_to_global(w, anchors[i], kly_v3(v, v, v));
                KlyVec3 l = kly_world_global_to_zone(w, anchors[j], g);
                KLY_EXPECT_NEAR(l.x, (double)v + off.x, 1e-3);
            }
        }
    /* Exactness on a typical seam: bodies near the new origin keep their bits. */
    KlyDVec3 off = kly_world_rebase_offset(w, C(0, 0, 0), C(1, 0, 0));
    float x = 127.123456f;
    float y = x + (float)off.x;
    KLY_EXPECT((double)y == (double)x - 128.0);
    KLY_EXPECT(y + 128.0f == x);
    kly_project_destroy(p);
}

KLY_TEST(coords_camera_offset) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyVec3 o = kly_world_camera_offset(w, C(1000000, 2, -3), C(1000001, 0, -3));
    KLY_EXPECT_NEAR(o.x, -128, 0);
    KLY_EXPECT_NEAR(o.y, 128, 0);
    KLY_EXPECT_NEAR(o.z, 0, 0);
    kly_project_destroy(p);
}

/* ---- boundaries and placement ---- */

KLY_TEST(bounds_core_and_limit) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyIVec3 cells[] = { C(0, 0, 0), C(1, 0, 0) };
    KlyZoneKey k;
    kly_world_zone_create(w, cells, 2, NULL, &k);
    kly_world_zone_set_overlap(w, k, KLY_FACE_POS_X, 4);
    KlyAabb core = kly_world_zone_bounds(w, k, KLY_REGION_CORE);
    KLY_EXPECT(kly_v3_near(core.min, kly_v3(0, 0, 0), 0) && kly_v3_near(core.max, kly_v3(256, 64, 128), 0));
    KlyAabb lim = kly_world_zone_bounds(w, k, KLY_REGION_LIMIT);
    KLY_EXPECT(kly_v3_near(lim.min, kly_v3(-16, -16, -16), 0) && kly_v3_near(lim.max, kly_v3(260, 80, 144), 0));
    KLY_EXPECT(kly_world_zone_contains(w, k, kly_v3(255, 1, 1), 0));
    KLY_EXPECT(!kly_world_zone_contains(w, k, kly_v3(257, 1, 1), 0));
    KLY_EXPECT(kly_world_zone_contains(w, k, kly_v3(257, 1, 1), 2));
    KLY_EXPECT(!kly_world_zone_contains(w, k, kly_v3(258.5f, 1, 1), 2));
    kly_project_destroy(p);
}

KLY_TEST(placement_test_and_clamp) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    /* L-shape: (0,0,0) (1,0,0) (0,0,1). */
    KlyIVec3 cells[] = { C(0, 0, 0), C(1, 0, 0), C(0, 0, 1) };
    KlyZoneKey k;
    kly_world_zone_create(w, cells, 3, NULL, &k);
    /* A bridge straddling the seam into the overlap is fine. */
    KlyPlacementResult r = kly_world_zone_place(w, k, (KlyAabb){ { 250, 0, 10 }, { 266, 4, 20 } });
    KLY_EXPECT(r.inside);
    KLY_EXPECT_EQ_INT(r.blocked, 0);
    /* Spanning two cells of the zone. */
    r = kly_world_zone_place(w, k, (KlyAabb){ { 100, 0, 10 }, { 160, 4, 20 } });
    KLY_EXPECT(r.inside);
    /* Past +X overlap: pushed back, +X face blocked, size kept. */
    r = kly_world_zone_place(w, k, (KlyAabb){ { 270, 0, 10 }, { 280, 4, 20 } });
    KLY_EXPECT(!r.inside);
    KLY_EXPECT_EQ_INT(r.blocked, KLY_FACE_BIT(KLY_FACE_POS_X));
    KLY_EXPECT_NEAR(r.box.max.x, 272, 0);
    KLY_EXPECT_NEAR(r.box.min.x, 262, 0);
    /* Below the floor overlap. */
    r = kly_world_zone_place(w, k, (KlyAabb){ { 10, -30, 10 }, { 20, -20, 20 } });
    KLY_EXPECT_EQ_INT(r.blocked, KLY_FACE_BIT(KLY_FACE_NEG_Y));
    KLY_EXPECT_NEAR(r.box.min.y, -16, 0);
    /* The missing corner of the L (cell (1,0,1)) is outside. */
    r = kly_world_zone_place(w, k, (KlyAabb){ { 200, 0, 200 }, { 210, 4, 210 } });
    KLY_EXPECT(!r.inside);
    KLY_EXPECT(r.blocked != 0);
    KlyPlacementResult again = kly_world_zone_place(w, k, r.box);
    KLY_EXPECT(again.inside);
    /* Larger than the limit: centred, both faces flagged. */
    r = kly_world_zone_place(w, k, (KlyAabb){ { 0, 0, 0 }, { 10, 200, 10 } });
    KLY_EXPECT(r.blocked & KLY_FACE_BIT(KLY_FACE_NEG_Y));
    KLY_EXPECT(r.blocked & KLY_FACE_BIT(KLY_FACE_POS_Y));
    kly_project_destroy(p);
}

/* ---- active zone ---- */

static KlyGlobalPos at(KlyWorld *w, double x, double y, double z) { return kly_world_pos_from_d(w, kly_dv3(x, y, z)); }

KLY_TEST(tracker_hysteresis_and_events) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyZoneKey a = make_zone(w, C(0, 0, 0));
    KlyZoneKey b = make_zone(w, C(1, 0, 0));
    KlyZoneTracker t;
    kly_zone_tracker_init(&t, w);
    KLY_EXPECT(kly_zone_tracker_update(&t, at(w, 120, 1, 1)));
    KLY_EXPECT_EQ_U64(t.active.key, a);
    KlyZoneEvent ev[4];
    KLY_REQUIRE(kly_zone_tracker_drain(&t, ev, 4) == 1);
    KLY_EXPECT(ev[0].type == KLY_ZONE_ENTERED && ev[0].zone.key == a);
    /* Standing on the seam doesn't flicker. */
    KLY_EXPECT(!kly_zone_tracker_update(&t, at(w, 129.5, 1, 1)));
    KLY_EXPECT(!kly_zone_tracker_update(&t, at(w, 127, 1, 1)));
    KLY_EXPECT(!kly_zone_tracker_update(&t, at(w, 129.99, 1, 1)));
    KLY_EXPECT_EQ_U64(t.active.key, a);
    KLY_EXPECT(kly_zone_tracker_update(&t, at(w, 130.5, 1, 1)));
    KLY_EXPECT_EQ_U64(t.active.key, b);
    KLY_REQUIRE(kly_zone_tracker_drain(&t, ev, 4) == 2);
    KLY_EXPECT(ev[0].type == KLY_ZONE_EXITED && ev[0].zone.key == a);
    KLY_EXPECT(ev[1].type == KLY_ZONE_ENTERED && ev[1].zone.key == b);
    /* Going back needs 2 m past the other side. */
    KLY_EXPECT(!kly_zone_tracker_update(&t, at(w, 126.5, 1, 1)));
    KLY_EXPECT(kly_zone_tracker_update(&t, at(w, 125.5, 1, 1)));
    KLY_EXPECT_EQ_U64(t.active.key, a);
    /* Editor mode: explicit, never inferred from the focus. */
    kly_zone_tracker_set(&t, kly_world_zone_ref(w, b));
    KLY_EXPECT(!kly_zone_tracker_update(&t, at(w, 10, 1, 1)));
    KLY_EXPECT_EQ_U64(t.active.key, b);
    kly_zone_tracker_release(&t);
    KLY_EXPECT(kly_zone_tracker_update(&t, at(w, 10, 1, 1)));
    KLY_EXPECT_EQ_U64(t.active.key, a);
    kly_zone_tracker_fini(&t);
    kly_project_destroy(p);
}

KLY_TEST(tracker_climbs_through_empty_cells) {
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyZoneKey ground = make_zone(w, C(0, 0, 0));
    KlyZoneTracker t;
    kly_zone_tracker_init(&t, w);
    kly_zone_tracker_update(&t, at(w, 64, 10, 64));
    KLY_EXPECT_EQ_U64(t.active.key, ground);
    int changes = 0;
    for (double y = 10; y < 64 * 20; y += 1.0) changes += kly_zone_tracker_update(&t, at(w, 64, y, 64));
    KLY_EXPECT_EQ_INT(changes, 19);
    KLY_EXPECT(t.active.implicit);
    KLY_EXPECT(kly_iv3_eq(t.active.anchor, C(0, 19, 0)));
    KLY_EXPECT_EQ_U64(t.active.key, kly_zone_key("Main", C(0, 19, 0)));
    kly_zone_tracker_fini(&t);
    kly_project_destroy(p);
}

KLY_TEST(membership_updates_in_zone_with_hysteresis) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyProject *p = make_project(ecs);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    KlyZoneKey a = make_zone(w, C(0, 0, 0));
    KlyZoneKey b = make_zone(w, C(1, 0, 0));
    KlyEntity npc = kly_entity_new(ecs);
    KlyVec3 pos = kly_v3(10, 1, 1);
    /* No (InZone) yet: placed from the fallback anchor. */
    KLY_EXPECT_EQ_INT(kly_world_update_membership(w, &npc, &pos, 1, C(0, 0, 0)), 1);
    KLY_EXPECT(kly_target(ecs, npc, KLY_ID(InZone), 0) == kly_world_zone_entity(w, a));
    pos = kly_v3(129, 1, 1);
    KLY_EXPECT_EQ_INT(kly_world_update_membership(w, &npc, &pos, 1, C(0, 0, 0)), 0);
    pos = kly_v3(131, 1, 1);
    KLY_EXPECT_EQ_INT(kly_world_update_membership(w, &npc, &pos, 1, C(0, 0, 0)), 1);
    KLY_EXPECT(kly_target(ecs, npc, KLY_ID(InZone), 0) == kly_world_zone_entity(w, b));
    KLY_EXPECT_NEAR(pos.x, 3, 0); /* rebased to b's origin */
    /* Into empty sky: an implicit zone entity is made on demand. */
    pos = kly_v3(3, 200, 1);
    KLY_EXPECT_EQ_INT(kly_world_update_membership(w, &npc, &pos, 1, C(0, 0, 0)), 1);
    KlyEntity sky = kly_target(ecs, npc, KLY_ID(InZone), 0);
    KLY_EXPECT_EQ_U64(kly_entity_guid(ecs, sky), kly_zone_key("Main", C(1, 3, 0)));
    KlyZoneRef r = kly_world_zone_ref_of_entity(w, sky);
    KLY_EXPECT(r.implicit && kly_iv3_eq(r.anchor, C(1, 3, 0)));
    KLY_EXPECT_NEAR(pos.y, 8, 0);
    /* The implicit zone becoming real keeps the same entity. */
    KlyIVec3 c = C(1, 3, 0);
    KlyZoneKey real;
    kly_world_zone_create(w, &c, 1, NULL, &real);
    KLY_EXPECT(kly_world_zone_entity(w, real) == sky);
    kly_project_destroy(p);
    kly_ecs_destroy(ecs);
}

/* ---- property: zone cell edits against a reference model ----
 * Random creates, cell additions and removals, merges and destroys in a
 * small box (near the origin, and against both ends of the cell range),
 * checked after every step against a plain model of who owns what, which
 * IDs are taken and where aliases lead; every few steps the world also
 * round-trips through its file. */

#define PM_X 6
#define PM_Y 2
#define PM_Z 5
#define PM_CELLS (PM_X * PM_Y * PM_Z)
#define PM_ZONES 64

typedef struct PmZone {
    KlyZoneKey key;
    KlyIVec3 anchor;
    bool alive;
    int forward; /* merged into (when !alive and forward >= 0) */
} PmZone;

typedef struct PmModel {
    KlyIVec3 base;
    int owner[PM_CELLS]; /* zone index or -1 */
    PmZone z[PM_ZONES];
    int count;
} PmModel;

static KlyIVec3 pm_cell(const PmModel *m, int i) {
    return kly_iv3(m->base.x + i % PM_X, m->base.y + (i / PM_X) % PM_Y, m->base.z + i / (PM_X * PM_Y));
}
static int pm_index(const PmModel *m, KlyIVec3 c) {
    int64_t x = (int64_t)c.x - m->base.x, y = (int64_t)c.y - m->base.y, z = (int64_t)c.z - m->base.z;
    if (x < 0 || y < 0 || z < 0 || x >= PM_X || y >= PM_Y || z >= PM_Z) return -1;
    return (int)(x + PM_X * (y + PM_Y * z));
}
static int pm_resolve(const PmModel *m, int z) {
    while (z >= 0 && !m->z[z].alive) z = m->z[z].forward;
    return z;
}
/* A location ID is taken while a live zone has it as key or alias. */
static bool pm_taken(const PmModel *m, KlyZoneKey k) {
    for (int i = 0; i < m->count; ++i)
        if (m->z[i].key == k && pm_resolve(m, i) >= 0) return true;
    return false;
}
static const KlyIVec3 pm_dirs[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };

/* Are the cells marked in `set` face-connected (and non-empty)? */
static bool pm_connected(const PmModel *m, const bool *set) {
    int first = -1, total = 0;
    for (int i = 0; i < PM_CELLS; ++i)
        if (set[i]) {
            total++;
            if (first < 0) first = i;
        }
    if (!total) return false;
    bool seen[PM_CELLS] = { false };
    int stack[PM_CELLS], sp = 0, reached = 0;
    stack[sp++] = first;
    seen[first] = true;
    while (sp) {
        int c = stack[--sp];
        reached++;
        for (int d = 0; d < 6; ++d) {
            int n = pm_index(m, kly_iv3_add(pm_cell(m, c), pm_dirs[d]));
            if (n >= 0 && set[n] && !seen[n]) {
                seen[n] = true;
                stack[sp++] = n;
            }
        }
    }
    return reached == total;
}

static void pm_check(const PmModel *m, KlyWorld *w, int step) {
    uint32_t alive = 0;
    for (int i = 0; i < PM_CELLS; ++i) {
        int o = m->owner[i];
        KlyZoneKey want = o >= 0 ? m->z[o].key : 0;
        if (kly_world_zone_at_cell(w, pm_cell(m, i)) != want) {
            kly_test_fail(__FILE__, __LINE__, "step %d: owner of cell %d differs", step, i);
            return;
        }
    }
    for (int z = 0; z < m->count; ++z) {
        /* A freed location ID may be taken again by a later zone. */
        KlyZoneKey want = 0;
        for (int j = 0; j < m->count && !want; ++j) {
            int to = m->z[j].key == m->z[z].key ? pm_resolve(m, j) : -1;
            if (to >= 0) want = m->z[to].key;
        }
        if (kly_world_zone_resolve(w, m->z[z].key) != want) {
            kly_test_fail(__FILE__, __LINE__, "step %d: zone %d resolves wrongly", step, z);
            return;
        }
        if (!m->z[z].alive) continue;
        alive++;
        uint32_t n = 0, mine = 0;
        kly_world_zone_cells(w, m->z[z].key, &n);
        for (int i = 0; i < PM_CELLS; ++i) mine += m->owner[i] == z;
        if (n != mine || !kly_iv3_eq(kly_world_zone_anchor(w, m->z[z].key), m->z[z].anchor))
            kly_test_fail(__FILE__, __LINE__, "step %d: zone %d has %u cells (model %u) or moved", step, z, n, mine);
    }
    KLY_EXPECT_EQ_INT(kly_world_zone_count(w), alive);
}

static void pm_round_trip(KlyWorld *w, int step) {
    KlyStrBuf a = { 0 }, b = { 0 }, err = { 0 };
    kly_world_write_kworld(w, &a);
    KlyProject *q = make_project(NULL);
    KlyWorld *v = kly_project_world_create(q, &(KlyWorldDesc){ .key = "Main" });
    if (!kly_world_read_kworld(v, kly_sb_str(&a), "pm", &err))
        kly_test_fail(__FILE__, __LINE__, "step %d: written world does not read back: %s", step, kly_sb_cstr(&err));
    kly_world_write_kworld(v, &b);
    if (strcmp(kly_sb_cstr(&a), kly_sb_cstr(&b)) != 0)
        kly_test_fail(__FILE__, __LINE__, "step %d: world file changes on a round trip", step);
    kly_project_destroy(q);
    kly_sb_free(&a);
    kly_sb_free(&b);
    kly_sb_free(&err);
}

static uint64_t pm_rand(uint64_t *s) {
    uint64_t z = (*s += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

static bool pm_less(KlyIVec3 a, KlyIVec3 b) {
    if (a.x != b.x) return a.x < b.x;
    if (a.y != b.y) return a.y < b.y;
    return a.z < b.z;
}

static void pm_step(PmModel *m, KlyWorld *w, uint64_t *s) {
    uint32_t op = (uint32_t)(pm_rand(s) % 5);
    int pick = (int)(pm_rand(s) % PM_CELLS);
    int any = m->count ? (int)(pm_rand(s) % (uint64_t)m->count) : -1;
    if (op == 0) { /* create from a random blob of free cells */
        KlyIVec3 cells[4];
        uint32_t n = 0;
        bool set[PM_CELLS] = { false };
        int c = pick;
        for (int k = 0; k < 4 && c >= 0 && m->owner[c] < 0 && !set[c]; ++k) {
            set[c] = true;
            cells[n++] = pm_cell(m, c);
            c = pm_index(m, kly_iv3_add(pm_cell(m, c), pm_dirs[pm_rand(s) % 6]));
        }
        if (!n || m->count == PM_ZONES) return;
        KlyIVec3 anchor = cells[0];
        for (uint32_t k = 1; k < n; ++k)
            if (pm_less(cells[k], anchor)) anchor = cells[k];
        KlyZoneKey key = kly_zone_key("Main", anchor);
        bool expect = !pm_taken(m, key);
        KlyZoneKey got = 0;
        bool ok = kly_world_zone_create(w, cells, n, NULL, &got);
        KLY_EXPECT_EQ_INT(ok, expect);
        if (!ok) return;
        KLY_EXPECT_EQ_U64(got, key);
        m->z[m->count] = (PmZone){ key, anchor, true, -1 };
        for (uint32_t k = 0; k < n; ++k) m->owner[pm_index(m, cells[k])] = m->count;
        m->count++;
    } else if (op == 1 || op == 2) { /* add or remove one cell */
        if (any < 0 || !m->z[any].alive) return;
        bool set[PM_CELLS];
        for (int i = 0; i < PM_CELLS; ++i) set[i] = m->owner[i] == any;
        KlyIVec3 c = pm_cell(m, pick);
        if (op == 1) {
            if (m->owner[pick] >= 0) return;
            set[pick] = true;
            bool expect = pm_connected(m, set);
            KLY_EXPECT_EQ_INT(kly_world_zone_add_cells(w, m->z[any].key, &c, 1), expect);
            if (expect) m->owner[pick] = any;
        } else {
            if (m->owner[pick] != any) return;
            set[pick] = false;
            bool expect = pm_connected(m, set);
            KLY_EXPECT_EQ_INT(kly_world_zone_remove_cells(w, m->z[any].key, &c, 1), expect);
            if (expect) m->owner[pick] = -1;
        }
    } else if (op == 3) { /* merge the zone at a cell into a random zone */
        int a = m->owner[pick], b = any >= 0 ? pm_resolve(m, any) : -1;
        if (a < 0 || b < 0 || a == b) return;
        bool touch = false;
        for (int i = 0; i < PM_CELLS && !touch; ++i) {
            if (m->owner[i] != a) continue;
            for (int d = 0; d < 6; ++d) {
                int n = pm_index(m, kly_iv3_add(pm_cell(m, i), pm_dirs[d]));
                if (n >= 0 && m->owner[n] == b) touch = true;
            }
        }
        /* name the survivor by the (possibly aliased) key the dice gave */
        KLY_EXPECT_EQ_INT(kly_world_zone_merge(w, m->z[any].key, m->z[a].key), touch);
        if (!touch) return;
        for (int i = 0; i < PM_CELLS; ++i)
            if (m->owner[i] == a) m->owner[i] = b;
        m->z[a].alive = false;
        m->z[a].forward = b;
    } else { /* destroy, now and then */
        int z = m->owner[pick];
        if (z < 0 || pm_rand(s) % 3) return;
        KLY_EXPECT(kly_world_zone_destroy(w, m->z[z].key));
        for (int i = 0; i < PM_CELLS; ++i)
            if (m->owner[i] == z) m->owner[i] = -1;
        m->z[z].alive = false;
        m->z[z].forward = -1;
    }
}

static void pm_run(uint64_t seed, KlyIVec3 base) {
    PmModel m;
    memset(&m, 0, sizeof m);
    m.base = base;
    for (int i = 0; i < PM_CELLS; ++i) m.owner[i] = -1;
    KlyProject *p = make_project(NULL);
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    uint64_t s = seed;
    QUIET_BEGIN();
    for (int step = 0; step < 400; ++step) {
        pm_step(&m, w, &s);
        pm_check(&m, w, step);
        if (step % 25 == 24) pm_round_trip(w, step);
    }
    QUIET_END();
    pm_round_trip(w, -1);
    kly_project_destroy(p);
}

KLY_TEST(world_zone_edits_match_a_reference_model) {
    const KlyIVec3 bases[] = { { -3, -1, -2 },
                               { KLY_CELL_COORD_MAX - PM_X + 1, KLY_CELL_COORD_MAX - PM_Y + 1, KLY_CELL_COORD_MAX - PM_Z + 1 },
                               { -KLY_CELL_COORD_MAX, -KLY_CELL_COORD_MAX, -KLY_CELL_COORD_MAX } };
    for (uint64_t seed = 1; seed <= 24; ++seed) pm_run(seed * 7919, bases[seed % 3]);
}
