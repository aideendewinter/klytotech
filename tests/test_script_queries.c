/* Physics queries from scripts (kly/script.h): every hit along a ray,
 * sphere, box and capsule casts, overlaps, layer masks with the project's
 * layer names, character controllers on request, and the hits' order the
 * same on one worker and three. The Caster script (tests/fixtures/scripts)
 * queries every tick and keeps what it found in its fields. */
#define KLY_MODULE_STATIC
#include "runtime_fixtures.h"

#include "kly/module.h"
#include "kly/physics.h"
#include "kly/script.h"

#include "fixtures/scripts/Caster.c"

static const KlyScriptDef *const test_scripts[] = { &Caster__kly_script };
static void scripts_load(KlyModuleCtx *ctx) { kly_scripts_load(ctx, test_scripts, KLY_ARRAY_COUNT(test_scripts)); }
static void scripts_unload(KlyModuleCtx *ctx) { kly_scripts_unload(ctx); }
static const KlyStaticModule scripts_module = { KLY_SCRIPTS_MODULE, scripts_load, scripts_unload };

#define CASTER_GUID 6000u
#define NEAR_GUID 6001u   /* 3.5 m along the ray */
#define ENEMY_GUID 6003u  /* 9.5 m, on the Enemies layer */
#define PAIR_LO_GUID 6004u /* the pair beside the ray, mirrored: equal distances */
#define PAIR_HI_GUID 6005u

static void box_entity(KlyStrBuf *z, uint32_t guid, float x, float y, float zz, int layer) {
    kly_sb_appendf(z,
                   "entity %u {\n"
                   "    KlyTransform { pos %.1f %.1f %.1f; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
                   "    KlyRigidBody motion=0 layer=%d\n"
                   "    KlyCollider type=1 { half_extents 0.5 0.5 0.5 }\n"
                   "}\n",
                   guid, (double)x, (double)y, (double)zz, layer);
}

/* The line project with a row along +x at z = 100, 3 m up in zone 0: the
 * caster, then a box, an Enemies box, and a pair of boxes either side of
 * the ray (1 m off it). Layer 6 is "Enemies" (project.kproj). */
static void query_project(const char *root) {
    rf_line_project(root);
    size_t n;
    char *proj = rf_read_rel(root, "project.kproj", &n);
    KLY_REQUIRE(proj != NULL);
    KlyStrBuf p = { 0 };
    kly_sb_append_c(&p, proj);
    kly_free(proj);
    kly_sb_append_c(&p, "physics-layers {\n    name 6 \"Enemies\"\n    name 7 \"Pickups\"\n    ignore \"Enemies\" \"Pickups\"\n}\n");
    rf_write(root, "project.kproj", kly_sb_cstr(&p));
    kly_sb_free(&p);
    const char *rel = "worlds/Main/zones/x+0000.y+0000.z+0000.kzone";
    char *text = rf_read_rel(root, rel, &n);
    KLY_REQUIRE(text != NULL);
    KlyStrBuf z = { 0 };
    kly_sb_append_c(&z, text);
    kly_free(text);
    kly_sb_appendf(&z,
                   "entity %u {\n    KlyName name=\"caster\"\n"
                   "    KlyTransform { pos 20.0 3.0 100.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
                   "    Caster\n}\n",
                   CASTER_GUID);
    box_entity(&z, NEAR_GUID, 24, 3, 100, 0);
    box_entity(&z, ENEMY_GUID, 30, 3, 100, 6);
    /* written high GUID first: the order is the GUIDs', not the file's */
    box_entity(&z, PAIR_HI_GUID, 36, 3, 101, 0);
    box_entity(&z, PAIR_LO_GUID, 36, 3, 99, 0);
    rf_write(root, rel, kly_sb_cstr(&z));
    kly_sb_free(&z);
}

static KlyRuntime *query_runtime(const char *root, uint32_t workers) {
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = workers, .settings_path = "",
                                                           .static_modules = &scripts_module, .static_module_count = 1 });
    if (rt) kly_runtime_new_game(rt);
    return rt;
}

static void run_caster(const char *root, uint32_t workers, uint32_t ticks, Caster *out) {
    memset(out, 0, sizeof *out);
    KlyRuntime *rt = query_runtime(root, workers);
    KLY_REQUIRE(rt != NULL);
    kly_runtime_run_ticks(rt, ticks);
    const Caster *got = kly_get(kly_runtime_ecs(rt), rf_by_guid(rt, CASTER_GUID), Caster);
    KLY_EXPECT(got != NULL);
    if (got) *out = *got;
    kly_runtime_destroy(rt);
}

KLY_TEST(script_queries_casts_masks_and_characters) {
    char root[512];
    query_project(rf_dir("script-queries", root, sizeof root));
    Caster c;
    run_caster(root, 2, 5, &c);
    KLY_EXPECT(c.queries >= 4);
    /* the ray: the near box then the enemy (the pair is beside it), with the
     * hit's point, normal and distance */
    KLY_EXPECT_EQ_INT(c.ray_n, 2);
    KLY_EXPECT_EQ_INT(c.ray0, NEAR_GUID);
    KLY_EXPECT_EQ_INT(c.ray1, ENEMY_GUID);
    KLY_EXPECT_NEAR(c.ray0_dist, 3.5, 1e-3);
    KLY_EXPECT_NEAR(c.ray0_px, 23.5, 1e-3);
    KLY_EXPECT_NEAR(c.ray0_nx, -1.0, 1e-3);
    /* the sphere (r 1.5) reaches the pair too: equal distances, by GUID */
    KLY_EXPECT_EQ_INT(c.sphere_n, 4);
    KLY_EXPECT_EQ_INT(c.sphere0, NEAR_GUID);
    KLY_EXPECT_EQ_INT(c.sphere1, ENEMY_GUID);
    KLY_EXPECT_EQ_INT(c.sphere2, PAIR_LO_GUID);
    KLY_EXPECT_EQ_INT(c.sphere3, PAIR_HI_GUID);
    KLY_EXPECT_NEAR(c.sphere0_dist, 2.0, 1e-3); /* 3.5 less the radius */
    /* cap 1: the nearest, and the count of all */
    KLY_EXPECT(c.box_n >= 2);
    KLY_EXPECT_EQ_INT(c.box0, NEAR_GUID);
    KLY_EXPECT(c.capsule_n >= 2);
    KLY_EXPECT_EQ_INT(c.capsule0, NEAR_GUID);
    /* the project's layer names; a mask of only Enemies */
    KLY_EXPECT_EQ_INT(c.enemies, 6);
    KLY_EXPECT_EQ_INT(c.missing_layer, -1);
    KLY_EXPECT_EQ_INT(c.masked_n, 1);
    KLY_EXPECT_EQ_INT(c.masked0, ENEMY_GUID);
    /* the player: its controller with .characters; its kinematic body on the
     * Character layer with the default mask, not when the mask leaves it out */
    KLY_EXPECT(c.char_n >= 1);
    KLY_EXPECT(c.char0 == KLY_RUNTIME_PLAYER_GUID);
    KLY_EXPECT(c.nochar0 != KLY_RUNTIME_PLAYER_GUID);
    KLY_EXPECT(c.default0 == KLY_RUNTIME_PLAYER_GUID);
    KLY_EXPECT_EQ_INT(c.over_char_n, 1);
    /* overlap around the row: the near box and the enemy, by GUID (the
     * caster itself left out; the pair is outside the box) */
    KLY_EXPECT_EQ_INT(c.over_n, 2);
    KLY_EXPECT_EQ_INT(c.over0, NEAR_GUID);
    KLY_EXPECT_EQ_INT(c.over1, ENEMY_GUID);
}

/* project.kproj's physics-layers: names and ignored pairs, read and
 * written back. */
KLY_TEST(script_queries_project_layers_read_and_write) {
    KlyPhysicsLayers l;
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KLY_REQUIRE(kly_kdl_parse(&doc, kly_str("physics-layers {\n    name 6 \"Enemies\"\n    name 7 \"Pickups\"\n"
                                            "    ignore \"Enemies\" \"Pickups\"\n    ignore 6 6\n}\n")));
    KLY_EXPECT(kly_physics_layers_read(&l, doc.root.first_child));
    KLY_EXPECT_STR(l.names[6], "Enemies");
    KLY_EXPECT((l.ignore[6] >> 7) & 1u);
    KLY_EXPECT((l.ignore[7] >> 6) & 1u);
    KLY_EXPECT((l.ignore[6] >> 6) & 1u);
    KLY_EXPECT_EQ_INT(kly_physics_layers_find(&l, "Pickups"), 7);
    /* written back the same */
    KlyKdlDoc out;
    kly_kdl_init(&out);
    KLY_EXPECT(kly_physics_layers_write(&l, &out, &out.root));
    KlyPhysicsLayers back;
    KLY_EXPECT(kly_physics_layers_read(&back, out.root.first_child));
    KLY_EXPECT(memcmp(&back, &l, sizeof l) == 0);
    kly_kdl_free(&out);
    kly_kdl_free(&doc);
    /* the defaults write nothing */
    kly_physics_layers_default(&l);
    kly_kdl_init(&out);
    KLY_EXPECT(!kly_physics_layers_write(&l, &out, &out.root));
    kly_kdl_free(&out);
}

/* The same queries, the same answers in the same order, on one worker and
 * three. */
KLY_TEST(script_queries_order_is_the_same_on_one_and_three_workers) {
    char root[512];
    query_project(rf_dir("script-queries-det", root, sizeof root));
    Caster a, b;
    run_caster(root, 1, 30, &a);
    run_caster(root, 3, 30, &b);
    KLY_EXPECT(a.queries == b.queries && a.queries > 0);
    KLY_EXPECT(memcmp(&a, &b, sizeof a) == 0);
    KLY_EXPECT_EQ_INT(a.sphere2, PAIR_LO_GUID);
    KLY_EXPECT_EQ_INT(b.sphere2, PAIR_LO_GUID);
}
