#include "kly_test.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/world.h"

#include <stdio.h>

#define QUIET_BEGIN() kly_log_set_level((KlyLogLevel)(KLY_LOG_ERROR + 1))
#define QUIET_END() kly_log_set_level(KLY_LOG_WARN)

static KlyIVec3 C(int x, int y, int z) { return kly_iv3(x, y, z); }

static KlyZoneKey make_zone(KlyWorld *w, KlyIVec3 c) {
    KlyZoneKey k = 0;
    KLY_CHECK(kly_world_zone_create(w, &c, 1, NULL, &k));
    return k;
}

/* A project exercising every part of the file formats. */
static KlyProject *build_sample(KlyEcs *ecs) {
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ .name = "Sample", .version = "1.2.3", .ecs = ecs });
    KlyWorld *m = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main", .display_name = "Material", .seed = 0xfeedfacecafebeefull });
    KlyWorld *s = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Spirit", .seed = 7 });
    KlyWorld *o = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Outdoors", .cell_size = { 256, 128, 256 }, .overlap_m = 8, .hlod_levels = 6 });
    kly_project_pair_worlds(p, "Main", "Spirit", false);
    kly_project_add_module(p, "game");
    kly_project_add_module(p, "tools");
    KlyIVec3 hall[] = { C(0, 0, 0), C(1, 0, 0), C(1, 0, 1) };
    KlyZoneKey h;
    kly_world_zone_create(m, hall, 3, "Entrance Hall", &h);
    kly_world_zone_set_overlap(m, h, KLY_FACE_POS_Y, 4);
    kly_world_zone_set_overlap(m, h, KLY_FACE_NEG_Z, 0);
    KlyZoneKey below = make_zone(m, C(0, -1, 0));
    KlyZoneKey side = make_zone(m, C(-1, 0, 0));
    KlyZoneKey annex = make_zone(m, C(2, 0, 0));
    kly_world_zone_merge(m, h, annex);
    KlyZoneKey far = make_zone(m, C(3, -1, 0));
    kly_project_edge_set(p, h, below, KLY_EDGE_NONE);
    kly_project_edge_set(p, far, below, KLY_EDGE_FULL);
    kly_project_edge_set_symmetric(p, h, side, KLY_EDGE_LOD);
    KlyZoneKey sz = make_zone(s, C(0, 0, 0));
    KlyZoneKey oz = make_zone(o, C(2, 0, -5));
    kly_project_edge_set(p, h, oz, KLY_EDGE_FULL);
    kly_project_edge_set(p, sz, oz, KLY_EDGE_LOD);
    kly_project_set_start_zone(p, h);
    /* Opaque content other modules own. */
    KlyKdlDoc *x = kly_world_extras(m);
    KlyKdlNode *g = kly_kdl_add(x, NULL, "generator");
    kly_kdl_arg(x, g, kly_kdl_str(x, "caves"));
    kly_kdl_prop(x, g, "density", kly_kdl_float(0.25));
    KlyKdlNode *env = kly_kdl_add(x, NULL, "environment");
    kly_kdl_arg(x, kly_kdl_add(x, env, "fog"), kly_kdl_float(0.01));
    KlyKdlDoc *lx = kly_project_link_extras(p);
    KlyKdlNode *portal = kly_kdl_add(lx, NULL, "portal");
    kly_kdl_prop(lx, portal, "a", kly_kdl_uint(11));
    kly_kdl_prop(lx, portal, "b", kly_kdl_uint(22));
    return p;
}

static void write_all(const KlyProject *p, KlyStrBuf *out) {
    kly_project_write_kproj(p, out);
    kly_sb_append_c(out, "----\n");
    kly_project_write_links(p, out);
    for (uint32_t i = 0; i < kly_project_world_count(p); ++i) {
        kly_sb_append_c(out, "----\n");
        kly_world_write_kworld(kly_project_world_at(p, i), out);
    }
}

KLY_TEST(project_files_roundtrip_through_disk) {
    KlyProject *p = build_sample(NULL);
    KlyStrBuf root = { 0 }, a = { 0 }, b = { 0 }, err = { 0 };
    kly_sb_appendf(&root, "%s/roundtrip", kly_test_tmpdir());
    KLY_REQUIRE(kly_project_save(p, root.data));
    KlyProject *q = kly_project_load(root.data, NULL, &err);
    if (!q) fprintf(stderr, "%s\n", kly_sb_cstr(&err));
    KLY_REQUIRE(q);
    write_all(p, &a);
    write_all(q, &b);
    KLY_EXPECT_STR(kly_sb_cstr(&a), kly_sb_cstr(&b));
    /* Semantics survived, not just bytes. */
    KlyWorld *m = kly_project_world(q, "Main");
    KlyZoneKey h = kly_zone_key("Main", C(0, 0, 0));
    KLY_EXPECT_STR(kly_project_name(q), "Sample");
    KLY_EXPECT_STR(kly_project_version(q), "1.2.3");
    KLY_EXPECT_EQ_INT(kly_project_module_count(q), 2);
    KLY_EXPECT_EQ_U64(kly_project_start_zone(q), h);
    KLY_EXPECT_STR(kly_world_display_name(m), "Material");
    KLY_EXPECT_EQ_U64(kly_world_seed(m), 0xfeedfacecafebeefull);
    KLY_EXPECT_STR(kly_world_zone_display_name(m, h), "Entrance Hall");
    KLY_EXPECT_EQ_U64(kly_world_zone_resolve(m, kly_zone_key("Main", C(2, 0, 0))), h);
    KLY_EXPECT_NEAR(kly_world_zone_overlap(m, h, KLY_FACE_POS_Y), 4, 0);
    KLY_EXPECT_NEAR(kly_world_zone_overlap(m, h, KLY_FACE_NEG_Z), 0, 0);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(q, h, kly_zone_key("Main", C(0, -1, 0))), KLY_EDGE_NONE);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(q, kly_zone_key("Main", C(3, -1, 0)), kly_zone_key("Main", C(0, -1, 0))), KLY_EDGE_FULL);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(q, h, kly_zone_key("Outdoors", C(2, 0, -5))), KLY_EDGE_FULL);
    KLY_EXPECT_EQ_INT(kly_project_edge_level(q, kly_zone_key("Main", C(-1, 0, 0)), h), KLY_EDGE_LOD);
    KlyWorld *o = kly_project_world(q, "Outdoors");
    KLY_EXPECT(kly_iv3_eq(kly_world_cell_size(o), C(256, 128, 256)));
    KLY_EXPECT_EQ_INT(kly_world_hlod_levels(o), 6);
    bool lod = true;
    KLY_EXPECT(kly_project_world_partner(q, kly_project_world(q, "Spirit"), &lod) == m && !lod);
    const KlyKdlNode *gen = kly_kdl_child(&kly_world_extras(m)->root, "generator");
    KLY_EXPECT(gen && kly_kdl_as_float(kly_kdl_get_prop(gen, "density"), 0) == 0.25);
    KLY_EXPECT(kly_kdl_child(&kly_project_link_extras(q)->root, "portal") != NULL);
    kly_sb_free(&root);
    kly_sb_free(&a);
    kly_sb_free(&b);
    kly_sb_free(&err);
    kly_project_destroy(p);
    kly_project_destroy(q);
}

KLY_TEST(project_files_are_deterministic_and_sorted) {
    /* Same content created in a different order gives the same bytes. */
    KlyProject *p1 = kly_project_create(&(KlyProjectDesc){ .name = "D" });
    KlyProject *p2 = kly_project_create(&(KlyProjectDesc){ .name = "D" });
    KlyWorld *w1 = kly_project_world_create(p1, &(KlyWorldDesc){ .key = "Main" });
    KlyWorld *w2 = kly_project_world_create(p2, &(KlyWorldDesc){ .key = "Main" });
    KlyIVec3 order[] = { C(5, 0, 0), C(-3, 1, 0), C(0, 0, 0), C(0, -1, 0) };
    for (int i = 0; i < 4; ++i) make_zone(w1, order[i]);
    for (int i = 3; i >= 0; --i) make_zone(w2, order[i]);
    KlyZoneKey a = kly_zone_key("Main", C(0, 0, 0)), b = kly_zone_key("Main", C(0, -1, 0)), c = kly_zone_key("Main", C(5, 0, 0));
    kly_project_edge_set(p1, a, b, KLY_EDGE_NONE);
    kly_project_edge_set(p1, c, b, KLY_EDGE_LOD);
    kly_project_edge_set(p2, c, b, KLY_EDGE_LOD);
    kly_project_edge_set(p2, a, b, KLY_EDGE_NONE);
    KlyStrBuf s1 = { 0 }, s2 = { 0 };
    kly_world_write_kworld(w1, &s1);
    kly_world_write_kworld(w2, &s2);
    KLY_EXPECT_STR(kly_sb_cstr(&s1), kly_sb_cstr(&s2));
    const char *z1 = strstr(kly_sb_cstr(&s1), "x-0003.y+0001.z+0000");
    const char *z2 = strstr(kly_sb_cstr(&s1), "zone \"x+0000.y-0001.z+0000\"");
    KLY_EXPECT(z1 && z2 && z1 < z2);
    KLY_EXPECT(strstr(kly_sb_cstr(&s1), "edge \"x+0000.y+0000.z+0000\" \"x+0000.y-0001.z+0000\" level=\"none\"") != NULL);
    kly_sb_free(&s1);
    kly_sb_free(&s2);
    kly_project_destroy(p1);
    kly_project_destroy(p2);
}

static void expect_error(KlyProject *p, KlyWorld *w, const char *text, const char *needle) {
    KlyStrBuf err = { 0 };
    QUIET_BEGIN();
    bool ok = w ? kly_world_read_kworld(w, kly_str(text), "Main.kworld", &err)
                : kly_project_read_kproj(p, kly_str(text), "project.kproj", &err);
    QUIET_END();
    KLY_EXPECT(!ok);
    if (!strstr(kly_sb_cstr(&err), needle))
        kly_test_fail(__FILE__, __LINE__, "error \"%s\" lacks \"%s\"", kly_sb_cstr(&err), needle);
    kly_sb_free(&err);
}

KLY_TEST(project_read_errors_have_lines) {
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ .name = "E" });
    expect_error(p, NULL, "project \"E\"\nworld \"bad key\"\n", "project.kproj:2:");
    expect_error(p, NULL, "world \"Main\"\n", "missing project node");
    expect_error(p, NULL, "project \"E\"\nstart \"Main/x+0000\"\n", "project.kproj:2: start");
    expect_error(p, NULL, "project \"E\" {\n", "project.kproj:");
    kly_project_destroy(p);
    /* a world has at most one partner, in files as in the API */
    p = kly_project_create(&(KlyProjectDesc){ .name = "E" });
    expect_error(p, NULL, "project \"E\"\nworld \"A\"\nworld \"B\"\nworld \"C\"\npair \"A\" \"B\"\npair \"C\" \"B\"\n",
                 "project.kproj:6: pair");
    KLY_EXPECT_EQ_INT(kly_project_pair_count(p), 1);
    kly_project_destroy(p);
    const char *bad_worlds[][2] = {
        { "world \"Other\"\n", "Main.kworld:1: world key must be" },
        { "world \"Main\"\ncell-size 100 64 128\n", "Main.kworld:2: cell-size" },
        { "world \"Main\"\nzone \"x+0000.y+0000.z+0000\" {\n cell 0 0 0\n cell 5 5 5\n}\n", "Main.kworld:2: zone x+0000.y+0000.z+0000: cells" },
        { "world \"Main\"\nzone \"x+0000.y+0000.z+0000\" {\n cell 0 0\n}\n", "Main.kworld:3: cell needs" },
        { "world \"Main\"\nzone \"x+0000.y+0000.z+0000\" {\n cell 0 0 0\n}\nzone \"x+0000.y+0000.z+0000\" {\n cell 1 0 0\n}\n", "Main.kworld:5:" },
        { "world \"Main\"\nzone \"bogus\" {\n cell 0 0 0\n}\n", "Main.kworld:2: zone needs a location ID" },
        { "world \"Main\"\nzone \"x+0000.y+0000.z+0000\" {\n cell 0 0 0\n}\nedge \"x+0000.y+0000.z+0000\" \"x+0009.y+0000.z+0000\" level=\"full\"\n", "Main.kworld:5: edge" },
        { "world \"Main\"\nedge \"a\" \"b\" level=\"most\"\n", "Main.kworld:2: edge needs" },
        { "world \"Main\"\noverlap 40\n", "overlap is more than half" },
        { "world \"Main\"\noverlap #nan\n", "Main.kworld:2: overlap" },
        { "world \"Main\"\nzone \"x+0000.y+0000.z+0000\" {\n cell 0 0 0\n overlap -x=\"wide\"\n}\n", "Main.kworld:4: zone x+0000.y+0000.z+0000: overlap -x" },
        { "world \"Main\"\nzone \"x+0000.y+0000.z+0000\" {\n cell 0 0 0\n overlap +y=-3\n}\n", "Main.kworld:4: zone x+0000.y+0000.z+0000: overlap +y" },
        { "world \"Main\"\nzone \"x+0000.y+0000.z+0000\" {\n cell 0 0 0\n overlap +y=#nan\n}\n", "Main.kworld:4: zone x+0000.y+0000.z+0000: overlap +y" },
    };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(bad_worlds); ++i) {
        KlyProject *q = kly_project_create(&(KlyProjectDesc){ .name = "E" });
        KlyWorld *w = kly_project_world_create(q, &(KlyWorldDesc){ .key = "Main" });
        expect_error(q, w, bad_worlds[i][0], bad_worlds[i][1]);
        kly_project_destroy(q);
    }
}

KLY_TEST(project_load_reports_missing_files) {
    KlyStrBuf root = { 0 }, err = { 0 }, path = { 0 };
    kly_sb_appendf(&root, "%s/missing", kly_test_tmpdir());
    KLY_EXPECT(kly_project_load(root.data, NULL, &err) == NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&err), "project.kproj") != NULL);
    kly_sb_clear(&err);
    kly_fs_mkdirs(root.data);
    kly_sb_appendf(&path, "%s/project.kproj", root.data);
    const char *kproj = "project \"M\"\nworld \"Main\"\n";
    kly_fs_write(path.data, kproj, strlen(kproj));
    KLY_EXPECT(kly_project_load(root.data, NULL, &err) == NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&err), "Main.kworld") != NULL);
    kly_sb_free(&root);
    kly_sb_free(&err);
    kly_sb_free(&path);
}

KLY_TEST(project_scaffold_jac_steps_2_and_3) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyStrBuf root = { 0 }, err = { 0 }, path = { 0 };
    kly_sb_appendf(&root, "%s/jac", kly_test_tmpdir());
    KlyProject *p = kly_project_scaffold("Jac's Game", root.data, ecs);
    KLY_REQUIRE(p);
    KlyWorld *m = kly_project_world(p, "Main");
    KLY_REQUIRE(m);
    KlyZoneKey start = kly_project_start_zone(p);
    KLY_EXPECT_EQ_U64(start, kly_zone_key_parse(KLY_STR("w:Main/x+0000.y+0000.z+0000")));
    KlyZoneTracker t;
    kly_zone_tracker_init(&t, m);
    kly_zone_tracker_set(&t, kly_world_zone_ref(m, start)); /* editor: explicit active zone */
    KLY_EXPECT_EQ_U64(t.active.key, start);
    kly_zone_tracker_fini(&t);
    /* Step 3: rename; only the display name changes. */
    kly_world_zone_set_display_name(m, start, "Entrance Hall");
    KLY_EXPECT(kly_project_save(p, root.data));
    kly_project_zone_path(m, kly_world_zone_anchor(m, start), root.data, &path);
    KLY_EXPECT(strstr(path.data, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone") != NULL);
    kly_project_destroy(p);
    kly_ecs_destroy(ecs);
    ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyProject *q = kly_project_load(root.data, ecs, &err);
    KLY_REQUIRE(q);
    KlyWorld *qm = kly_project_world(q, "Main");
    KLY_EXPECT_EQ_U64(kly_project_start_zone(q), start);
    KLY_EXPECT_STR(kly_world_zone_display_name(qm, start), "Entrance Hall");
    KLY_EXPECT_EQ_U64(kly_entity_guid(ecs, kly_world_zone_entity(qm, start)), start);
    KLY_EXPECT_STR(kly_project_name(q), "Jac's Game");
    kly_project_destroy(q);
    kly_ecs_destroy(ecs);
    kly_sb_free(&root);
    kly_sb_free(&err);
    kly_sb_free(&path);
}

/* ---- zone files ---- */

#define HEALTH_FIELDS(F) F(float, current, KLY_NONE) F(float, max, KLY_NONE) F(int32_t, cache, KLY_TRANSIENT)
KLY_COMPONENT(Health, HEALTH_FIELDS)
KLY_COMPONENT_IMPL(Health, HEALTH_FIELDS)

#define TARGET_FIELDS(F) F(uint64_t, who, KLY_ENTITY_REF) F(KlyString, note, KLY_NONE)
KLY_COMPONENT(Target, TARGET_FIELDS)
KLY_COMPONENT_IMPL(Target, TARGET_FIELDS)

KLY_TAG(Enemy)
KLY_TAG_IMPL(Enemy)

static KlyEcs *zone_ecs(void) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    kly_register(ecs, Health);
    kly_register(ecs, Enemy);
    kly_register(ecs, Target);
    return ecs;
}

typedef struct TileSection {
    int writes, reads;
    int64_t value;
} TileSection;

static void tiles_write(void *user, KlyWorld *w, KlyZoneKey z, KlyKdlDoc *doc, KlyKdlNode *node) {
    TileSection *t = user;
    t->writes++;
    kly_kdl_arg(doc, kly_kdl_add(doc, node, "tile"), kly_kdl_int(t->value));
}

static bool tiles_read(void *user, KlyWorld *w, KlyZoneKey z, const KlyKdlNode *node, KlyStrBuf *err) {
    TileSection *t = user;
    t->reads++;
    t->value = kly_kdl_as_int(kly_kdl_get_arg(kly_kdl_child(node, "tile"), 0), -1);
    return true;
}

typedef struct ZoneFixture {
    KlyEcs *ecs;
    KlyProject *p;
    KlyWorld *w;
    KlyZoneKey zone;
    TileSection tiles;
} ZoneFixture;

static void fixture_init(ZoneFixture *f) {
    memset(f, 0, sizeof *f);
    f->ecs = zone_ecs();
    f->p = kly_project_create(&(KlyProjectDesc){ .name = "Z", .ecs = f->ecs });
    f->w = kly_project_world_create(f->p, &(KlyWorldDesc){ .key = "Main", .seed = 99 });
    f->zone = make_zone(f->w, C(0, 0, 0));
    f->tiles.value = 42;
    kly_project_register_zone_section(f->p, &(KlyZoneSectionDesc){ "tiles", tiles_write, tiles_read, &f->tiles });
}

static void fixture_fini(ZoneFixture *f) {
    kly_project_destroy(f->p);
    kly_ecs_destroy(f->ecs);
}

static KlyEntity spawn(ZoneFixture *f, uint64_t guid) {
    KlyEntity e = kly_entity_new(f->ecs);
    if (guid) kly_entity_set_guid(f->ecs, e, guid);
    kly_add_id(f->ecs, e, kly_pair(KLY_ID(InZone), kly_world_zone_entity(f->w, f->zone)));
    return e;
}

KLY_TEST(zone_file_roundtrip_entities_refs_sections) {
    ZoneFixture f;
    fixture_init(&f);
    KlyEntity boss = spawn(&f, 300);
    KlyEntity minion = spawn(&f, 100);
    KlyEntity prop = spawn(&f, 0); /* gets a deterministic GUID on save */
    kly_set(f.ecs, boss, Health, { 50, 100, 7 });
    kly_add(f.ecs, boss, Enemy);
    kly_entity_set_name(f.ecs, boss, "Boss");
    kly_set(f.ecs, minion, Target, { .who = boss, .note = "protect" });
    kly_add_id(f.ecs, minion, kly_pair(KLY_ID(ChildOf), boss));
    kly_set(f.ecs, prop, Health, { 1, 1, 0 });
    kly_world_zone_set_generator(f.w, f.zone, (KlyZoneGenerator){ true, kly_world_zone_seed(f.w, f.zone), 3 });
    /* A zone that does not belong in this file. */
    KlyZoneKey other = make_zone(f.w, C(1, 0, 0));
    KlyEntity stranger = kly_entity_new(f.ecs);
    kly_add_id(f.ecs, stranger, kly_pair(KLY_ID(InZone), kly_world_zone_entity(f.w, other)));

    KlyStrBuf text = { 0 }, again = { 0 }, err = { 0 };
    KLY_REQUIRE(kly_zone_write(f.w, f.zone, &text));
    const char *s = kly_sb_cstr(&text);
    KLY_EXPECT(strstr(s, "zone \"x+0000.y+0000.z+0000\" world=\"Main\"") == s);
    KLY_EXPECT(strstr(s, "entity 100") && strstr(s, "entity 300") && strstr(s, "entity 100") < strstr(s, "entity 300"));
    KLY_EXPECT(strstr(s, "cache") == NULL);            /* transient */
    KLY_EXPECT(strstr(s, "who=300") != NULL);          /* reference stored as GUID */
    KLY_EXPECT(strstr(s, "pair ChildOf 300") != NULL || strstr(s, "pair \"ChildOf\" 300") != NULL);
    KLY_EXPECT(strstr(s, "InZone") == NULL);
    KLY_EXPECT(strstr(s, "section tiles") != NULL || strstr(s, "section \"tiles\"") != NULL);
    KLY_EXPECT(strstr(s, "generator seed=") != NULL);
    KLY_EXPECT_EQ_INT(f.tiles.writes, 1);
    uint64_t prop_guid = kly_entity_guid(f.ecs, prop);
    KLY_EXPECT(prop_guid != 0);

    /* Unload and load back. */
    KLY_EXPECT_EQ_INT(kly_zone_despawn(f.w, f.zone), 3);
    KLY_EXPECT(!kly_entity_alive(f.ecs, boss));
    KLY_EXPECT(kly_entity_alive(f.ecs, stranger));
    f.tiles.value = 0;
    kly_world_zone_set_generator(f.w, f.zone, (KlyZoneGenerator){ 0 });
    KLY_REQUIRE(kly_zone_read(f.w, f.zone, kly_sb_str(&text), "x+0000.y+0000.z+0000.kzone", &err));
    KLY_EXPECT_EQ_INT(f.tiles.value, 42);
    KlyEntity boss2 = kly_entity_by_guid(f.ecs, 300), minion2 = kly_entity_by_guid(f.ecs, 100);
    KLY_REQUIRE(boss2 && minion2);
    KLY_EXPECT_NEAR(kly_get(f.ecs, boss2, Health)->current, 50, 0);
    KLY_EXPECT_EQ_INT(kly_get(f.ecs, boss2, Health)->cache, 0);
    KLY_EXPECT(kly_has(f.ecs, boss2, Enemy));
    KLY_EXPECT_STR(kly_entity_name(f.ecs, boss2), "Boss");
    KLY_EXPECT(kly_get(f.ecs, minion2, Target)->who == boss2);
    KLY_EXPECT_STR(kly_get(f.ecs, minion2, Target)->note, "protect");
    KLY_EXPECT(kly_target(f.ecs, minion2, KLY_ID(ChildOf), 0) == boss2);
    KLY_EXPECT(kly_target(f.ecs, boss2, KLY_ID(InZone), 0) == kly_world_zone_entity(f.w, f.zone));
    KLY_EXPECT(kly_entity_by_guid(f.ecs, prop_guid) != KLY_ENTITY_NULL);
    KlyZoneGenerator g = kly_world_zone_generator(f.w, f.zone);
    KLY_EXPECT(g.generated && g.version == 3 && g.seed == kly_world_zone_seed(f.w, f.zone));
    /* Writing again gives identical bytes. */
    KLY_REQUIRE(kly_zone_write(f.w, f.zone, &again));
    KLY_EXPECT_STR(kly_sb_cstr(&text), kly_sb_cstr(&again));
    /* Loading twice is refused (GUIDs in use) and leaves nothing behind. */
    uint32_t before = kly_entity_count(f.ecs);
    kly_sb_clear(&err);
    KLY_EXPECT(!kly_zone_read(f.w, f.zone, kly_sb_str(&text), "z.kzone", &err));
    KLY_EXPECT(strstr(kly_sb_cstr(&err), "z.kzone:") != NULL);
    KLY_EXPECT_EQ_INT(kly_entity_count(f.ecs), before);
    kly_sb_free(&text);
    kly_sb_free(&again);
    kly_sb_free(&err);
    fixture_fini(&f);
}

/* A type the zone's ECS learns late (a game module loading). */
#define MYSTERY_FIELDS(F) F(int32_t, level, KLY_NONE) F(uint64_t, friend, KLY_ENTITY_REF)
KLY_COMPONENT(Mystery, MYSTERY_FIELDS)
KLY_COMPONENT_IMPL(Mystery, MYSTERY_FIELDS)

KLY_TEST(zone_file_keeps_unknown_sections_and_components) {
    ZoneFixture f;
    fixture_init(&f);
    /* written as kly_zone_write writes: unknown nodes in sorted places */
    const char *src =
        "zone \"x+0000.y+0000.z+0000\" world=\"Main\"\n"
        "entity 5 {\n"
        "    Alpha {\n"
        "        nested 1 2 3\n"
        "    }\n"
        "    Health current=3.0 max=4.0\n"
        "    Mystery level=9 friend=6\n"
        "    pair \"ChildOf\" 77\n"
        "    pair \"Likes\" 6\n"
        "}\n"
        "entity 6 {\n"
        "    Zeta\n"
        "}\n"
        "section \"tiles\" {\n"
        "    tile 42\n"
        "}\n"
        "section \"terrain\" {\n"
        "    height 1 2 3\n"
        "}\n";
    KlyStrBuf err = { 0 }, out = { 0 };
    QUIET_BEGIN();
    bool ok = kly_zone_read(f.w, f.zone, kly_str(src), "a.kzone", &err);
    QUIET_END();
    KLY_REQUIRE(ok);
    KlyEntity e = kly_entity_by_guid(f.ecs, 5);
    KLY_EXPECT(e && kly_get(f.ecs, e, Health)->max == 4.0f);
    KlyId raw = kly_zone_raw_component(f.ecs, false);
    KLY_REQUIRE(raw != 0);
    KLY_EXPECT(kly_has_id(f.ecs, e, raw));
    KlyPathList names = { 0 };
    KLY_EXPECT_EQ_INT(kly_zone_raw_names(f.ecs, e, &names), 4);
    KLY_EXPECT(names.len == 4 && strcmp(names.data[0], "Alpha") == 0 && strcmp(names.data[1], "Mystery") == 0 &&
               strcmp(names.data[2], "pair ChildOf") == 0 && strcmp(names.data[3], "pair Likes") == 0);
    kly_fs_list_free(&names);
    /* written back byte for byte: kept nodes where they were */
    KLY_REQUIRE(kly_zone_write(f.w, f.zone, &out));
    KLY_EXPECT_STR(kly_sb_cstr(&out), src);
    /* the type arrives: the kept node becomes the component (its entity
     * reference resolved), the rest stays kept and the file stays the same */
    kly_register(f.ecs, Mystery);
    KLY_EXPECT_EQ_INT(kly_zone_raw_resolve(f.ecs), 1);
    const Mystery *m = kly_get(f.ecs, e, Mystery);
    KLY_REQUIRE(m != NULL);
    KLY_EXPECT_EQ_INT(m->level, 9);
    KLY_EXPECT(m->friend == kly_entity_by_guid(f.ecs, 6));
    kly_sb_clear(&out);
    KLY_REQUIRE(kly_zone_write(f.w, f.zone, &out));
    KLY_EXPECT_STR(kly_sb_cstr(&out), src);
    /* an entity holding the real exclusive relationship drops the kept one */
    KlyEntity parent = spawn(&f, 3);
    kly_add_id(f.ecs, e, kly_pair(KLY_ID(ChildOf), parent));
    kly_sb_clear(&out);
    QUIET_BEGIN();
    KLY_REQUIRE(kly_zone_write(f.w, f.zone, &out));
    QUIET_END();
    KLY_EXPECT(strstr(kly_sb_cstr(&out), "ChildOf\" 77") == NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&out), "ChildOf\" 3") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&out), "pair \"Likes\" 6") != NULL);
    kly_sb_free(&err);
    kly_sb_free(&out);
    fixture_fini(&f);
}

KLY_TEST(zone_file_rejects_wrong_zone_and_bad_values) {
    ZoneFixture f;
    fixture_init(&f);
    KlyStrBuf err = { 0 };
    QUIET_BEGIN();
    KLY_EXPECT(!kly_zone_read(f.w, f.zone, KLY_STR("zone \"x+0001.y+0000.z+0000\"\n"), "b.kzone", &err));
    KLY_EXPECT(strstr(kly_sb_cstr(&err), "b.kzone:1: file is for zone") != NULL);
    kly_sb_clear(&err);
    KLY_EXPECT(!kly_zone_read(f.w, f.zone, KLY_STR("zone \"x+0000.y+0000.z+0000\"\nentity {\n}\n"), "c.kzone", &err));
    KLY_EXPECT(strstr(kly_sb_cstr(&err), "c.kzone:2: entity needs a GUID") != NULL);
    kly_sb_clear(&err);
    KLY_EXPECT(!kly_zone_read(f.w, f.zone, KLY_STR("zone \"x+0000.y+0000.z+0000\"\nentity 1 {\n"), "d.kzone", &err));
    KLY_EXPECT(strstr(kly_sb_cstr(&err), "d.kzone:") != NULL);
    QUIET_END();
    KLY_EXPECT_EQ_INT(kly_entity_count(f.ecs), 2); /* only the world and zone entities */
    kly_sb_free(&err);
    fixture_fini(&f);
}

typedef struct KeepSection { int reads, discards; } KeepSection;
static bool keep_read(void *user, KlyWorld *w, KlyZoneKey z, const KlyKdlNode *node, KlyStrBuf *err) {
    ((KeepSection *)user)->reads++;
    return true;
}
static void keep_discard(void *user, KlyWorld *w, KlyZoneKey z) { ((KeepSection *)user)->discards++; }
static bool boom_read(void *user, KlyWorld *w, KlyZoneKey z, const KlyKdlNode *node, KlyStrBuf *err) {
    kly_sb_append_c(err, "boom section is bad");
    return false;
}

/* A failed read leaves no generator, unknown-section or entity state, and
 * sections read before the failure are discarded. */
KLY_TEST(zone_file_failed_read_leaves_no_state) {
    ZoneFixture f;
    fixture_init(&f);
    KeepSection keep = { 0 };
    kly_project_register_zone_section(f.p, &(KlyZoneSectionDesc){ .name = "keep", .read = keep_read, .user = &keep,
                                                                  .discard = keep_discard });
    kly_project_register_zone_section(f.p, &(KlyZoneSectionDesc){ .name = "boom", .read = boom_read });
    const char *src =
        "zone \"x+0000.y+0000.z+0000\" world=\"Main\"\n"
        "generator seed=5 version=2\n"
        "section \"keep\" {\n}\n"
        "section \"mystery\" {\n    height 1 2 3\n}\n"
        "section \"boom\" {\n}\n"
        "entity 9 {\n    Health current=1.0 max=2.0\n}\n";
    uint32_t count = kly_entity_count(f.ecs);
    KlyStrBuf err = { 0 }, out = { 0 };
    KLY_EXPECT(!kly_zone_read(f.w, f.zone, kly_str(src), "e.kzone", &err));
    KLY_EXPECT(strstr(kly_sb_cstr(&err), "boom section is bad") != NULL);
    KLY_EXPECT(!kly_world_zone_generator(f.w, f.zone).generated);
    KLY_EXPECT_EQ_INT(keep.reads, 1);
    KLY_EXPECT_EQ_INT(keep.discards, 1);
    KLY_EXPECT_EQ_INT(kly_entity_count(f.ecs), count);
    KLY_EXPECT(!kly_entity_by_guid(f.ecs, 9));
    kly_zone_write(f.w, f.zone, &out);
    KLY_EXPECT(strstr(kly_sb_cstr(&out), "height 1 2 3") == NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&out), "generator") == NULL);
    /* A bad entity fails before any registered section runs. */
    kly_sb_clear(&err);
    KLY_EXPECT(!kly_zone_read(f.w, f.zone,
                              KLY_STR("zone \"x+0000.y+0000.z+0000\"\nsection \"keep\" {\n}\nentity {\n}\n"), "f.kzone",
                              &err));
    KLY_EXPECT_EQ_INT(keep.reads, 1);
    kly_sb_free(&err);
    kly_sb_free(&out);
    fixture_fini(&f);
}

KLY_TEST(zone_file_sections_register_once) {
    ZoneFixture f;
    fixture_init(&f);
    QUIET_BEGIN();
    KLY_EXPECT(!kly_project_register_zone_section(f.p, &(KlyZoneSectionDesc){ "tiles", tiles_write, tiles_read, NULL }));
    QUIET_END();
    fixture_fini(&f);
}

/* ---- fuzzing the readers ----
 * Mutated copies of valid files (fixed seeds, bounded). A reader may refuse
 * any of them but must not crash, leak or accept something it can't write
 * back: whatever it accepts writes, reads again and writes the same bytes. */

#include "fuzz_mutate.h"

#define FUZZ_ROUNDS 1500

static KlyProject *fuzz_worlds(void) {
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ .name = "F" });
    kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main" });
    return p;
}

KLY_TEST(project_fuzz_kworld) {
    KlyProject *src = build_sample(NULL);
    KlyStrBuf good = { 0 }, text = { 0 }, a = { 0 }, b = { 0 };
    kly_world_write_kworld(kly_project_world(src, "Main"), &good);
    FuzzRng r = fuzz_rng(0x6b776f726c64ull);
    uint32_t accepted = 0;
    QUIET_BEGIN();
    for (int i = 0; i < FUZZ_ROUNDS; ++i) {
        fuzz_mutate(&r, good.data, good.len, &text);
        KlyProject *p = fuzz_worlds();
        if (kly_world_read_kworld(kly_project_world(p, "Main"), kly_sb_str(&text), "fuzz", NULL)) {
            accepted++;
            kly_sb_clear(&a);
            kly_sb_clear(&b);
            kly_world_write_kworld(kly_project_world(p, "Main"), &a);
            KlyProject *q = fuzz_worlds();
            bool again = kly_world_read_kworld(kly_project_world(q, "Main"), kly_sb_str(&a), "again", NULL);
            if (again) kly_world_write_kworld(kly_project_world(q, "Main"), &b);
            if (!again || strcmp(kly_sb_cstr(&a), kly_sb_cstr(&b)) != 0)
                kly_test_fail(__FILE__, __LINE__, "round %d: accepted input does not round-trip:\n%s", i, kly_sb_cstr(&text));
            kly_project_destroy(q);
        }
        kly_project_destroy(p);
    }
    QUIET_END();
    KLY_EXPECT(accepted > 0);
    kly_sb_free(&good);
    kly_sb_free(&text);
    kly_sb_free(&a);
    kly_sb_free(&b);
    kly_project_destroy(src);
}

KLY_TEST(project_fuzz_kproj_and_links) {
    KlyProject *src = build_sample(NULL);
    KlyStrBuf kproj = { 0 }, links = { 0 }, text = { 0 }, a = { 0 }, b = { 0 };
    kly_project_write_kproj(src, &kproj);
    kly_project_write_links(src, &links);
    FuzzRng r = fuzz_rng(0x6b70726f6aull);
    QUIET_BEGIN();
    for (int i = 0; i < FUZZ_ROUNDS; ++i) {
        fuzz_mutate(&r, kproj.data, kproj.len, &text);
        KlyProject *p = kly_project_create(&(KlyProjectDesc){ .name = "F" });
        if (kly_project_read_kproj(p, kly_sb_str(&text), "fuzz", NULL)) {
            kly_sb_clear(&a);
            kly_sb_clear(&b);
            kly_project_write_kproj(p, &a);
            KlyProject *q = kly_project_create(&(KlyProjectDesc){ .name = "F" });
            bool again = kly_project_read_kproj(q, kly_sb_str(&a), "again", NULL);
            if (again) kly_project_write_kproj(q, &b);
            if (!again || strcmp(kly_sb_cstr(&a), kly_sb_cstr(&b)) != 0)
                kly_test_fail(__FILE__, __LINE__, "round %d: accepted kproj does not round-trip:\n%s", i, kly_sb_cstr(&text));
            kly_project_destroy(q);
        }
        kly_project_destroy(p);
        /* links.klinks against the full sample */
        fuzz_mutate(&r, links.data, links.len, &text);
        KlyProject *s = build_sample(NULL);
        kly_project_read_links(s, kly_sb_str(&text), "fuzz", NULL);
        kly_sb_clear(&a);
        kly_project_write_links(s, &a);
        kly_project_destroy(s);
    }
    QUIET_END();
    kly_sb_free(&kproj);
    kly_sb_free(&links);
    kly_sb_free(&text);
    kly_sb_free(&a);
    kly_sb_free(&b);
    kly_project_destroy(src);
}

KLY_TEST(project_fuzz_kzone) {
    ZoneFixture f;
    fixture_init(&f);
    KlyEntity boss = spawn(&f, 300);
    KlyEntity minion = spawn(&f, 100);
    kly_set(f.ecs, boss, Health, { 50, 100, 7 });
    kly_add(f.ecs, boss, Enemy);
    kly_set(f.ecs, minion, Target, { .who = boss, .note = "protect" });
    kly_add_id(f.ecs, minion, kly_pair(KLY_ID(ChildOf), boss));
    kly_world_zone_set_generator(f.w, f.zone, (KlyZoneGenerator){ true, 5, 3 });
    KlyStrBuf good = { 0 }, text = { 0 }, err = { 0 };
    KLY_REQUIRE(kly_zone_write(f.w, f.zone, &good));
    kly_zone_despawn(f.w, f.zone);
    uint32_t base = kly_entity_count(f.ecs);
    FuzzRng r = fuzz_rng(0x6b7a6f6e65ull);
    QUIET_BEGIN();
    for (int i = 0; i < FUZZ_ROUNDS; ++i) {
        fuzz_mutate(&r, good.data, good.len, &text);
        kly_sb_clear(&err);
        if (kly_zone_read(f.w, f.zone, kly_sb_str(&text), "fuzz", &err)) kly_zone_despawn(f.w, f.zone);
        if (kly_entity_count(f.ecs) != base) {
            kly_test_fail(__FILE__, __LINE__, "round %d left %u entities behind:\n%s", i,
                          kly_entity_count(f.ecs) - base, kly_sb_cstr(&text));
            break;
        }
    }
    QUIET_END();
    kly_sb_free(&good);
    kly_sb_free(&text);
    kly_sb_free(&err);
    fixture_fini(&f);
}
