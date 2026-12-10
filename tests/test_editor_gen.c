/* Zone generators: World Settings' generator node, the editor running a
 * game module's generator in a child process and baking what it made
 * (one undo step, a second bake replacing the first), and the game
 * generating a zone marked generated from a module's registration.
 *
 * The child is this test executable run again with the filter
 * "gen_child_entry" and KLY_GEN_REQUEST set; the module is linked in. */
#define KLY_MODULE_STATIC
#include "test_editor_util.h"
#include "../engine/editor/ed_internal.h"

#include "kly/ecs.h"
#include "kly/editor_undo.h"
#include "kly/kdl.h"
#include "kly/module.h"
#include "kly/runtime.h"
#include "kly/world.h"
#include "kly/zonegen.h"

#include <math.h>
#include <stdlib.h>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

/* ---- the game module: generator "ruins" ---- */

static bool ruins(const KlyZoneGenInput *in, KlyZoneSink *out, void *user) {
    (void)user;
    int64_t pillars = in->params ? kly_kdl_as_int(kly_kdl_get_prop(in->params, "pillars"), 2) : 2;
    for (int64_t n = 0; n < pillars; ++n) {
        KlyZoneSpawn sp = { .id = kly_zone_spawn_id(in->seed, (uint64_t)n), .type = "ruin_pillar",
                            .pos = kly_v3(4.0f + 3.0f * (float)n, 0.0f, 6.0f), .rot = kly_quat_identity() };
        kly_zone_sink_spawn(out, &sp);
    }
    return true;
}

static void gen_load(KlyModuleCtx *ctx) {
    ctx->api->zone_generator_register(ctx, &(KlyZoneGenDesc){ .name = "ruins", .world_key = "Main", .whole_world = true,
                                                              .version = 3, .generate = ruins });
}

static const KlyStaticModule k_mods[] = { { "ruins_mod", gen_load, NULL } };

KLY_TEST(gen_child_entry) {
    const char *req = getenv("KLY_GEN_REQUEST");
    if (!req) return; /* not a child */
    kly_editor_gen_child_static_modules(k_mods, 1);
    int code = kly_editor_gen_child_main(req);
    fflush(stderr);
    _exit(code);
}

static uint32_t pillars_in(KlyEcs *ecs, uint64_t seed, uint32_t up_to) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < up_to; i++) {
        KlyEntity e = kly_entity_by_guid(ecs, kly_zone_spawn_id(seed, i));
        if (e && kly_entity_name(ecs, e) && !strcmp(kly_entity_name(ecs, e), "ruin_pillar")) n++;
    }
    return n;
}

KLY_TEST(editor_gen_bakes_a_zone_and_the_game_generates_it) {
    EdT t;
    KlyEditorDesc d = { 0 };
    edt_init_desc(&t, "gen", 1280, 800, false, &d);
    static char exe[1024];
    static const char *args[1] = { "gen_child_entry" };
    KLY_REQUIRE(kly_editor_self_exe(exe, sizeof exe));
    d.play_child_exe = exe;
    d.gen_child_args = args;
    d.gen_child_arg_count = 1;
    t.ed = kly_editor_create(&d);
    KLY_REQUIRE(t.ed);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Gen", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char root[600];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    KlyWorld *w = kly_editor_world(t.ed);
    KLY_REQUIRE(kly_editor_create_entity(t.ed, "Marker", kly_v3(1, 0, 1))); /* creates the zone */
    KlyZoneKey zone = kly_editor_active_zone(t.ed);
    KLY_REQUIRE(zone);
    /* World Settings: the generator node, one undo step; bad parameters refused */
    KLY_EXPECT(!kly_editor_world_set_generator(t.ed, "Main", "ruins", "pillars", false));
    KLY_REQUIRE(kly_editor_world_set_generator(t.ed, "Main", "ruins", "pillars=3", false));
    const KlyKdlNode *gn = kly_kdl_child(&kly_world_extras(w)->root, "generator");
    KLY_REQUIRE(gn);
    KLY_EXPECT_STR(kly_kdl_as_str(kly_kdl_get_prop(gn, "name"), ""), "ruins");
    KLY_EXPECT_EQ_INT(kly_kdl_as_int(kly_kdl_get_prop(gn, "pillars"), 0), 3);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_kdl_child(&kly_world_extras(w)->root, "generator") == NULL);
    KLY_EXPECT(kly_editor_redo(t.ed));
    /* bake: the child runs the module's generator */
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    uint64_t seed = kly_wfc_zone_seed(kly_world_seed(w), zone);
    KLY_REQUIRE(kly_editor_zone_generate(t.ed, zone));
    KLY_REQUIRE(kly_editor_generate_wait(t.ed, 300000));
    KLY_EXPECT_EQ_INT(pillars_in(ecs, seed, 8), 3);
    KlyEntity p1 = kly_entity_by_guid(ecs, kly_zone_spawn_id(seed, 1));
    KLY_REQUIRE(p1);
    KLY_EXPECT(fabsf(kly_get(ecs, p1, KlyTransform)->pos.x - 7.0f) < 1e-5f);
    KLY_EXPECT_STR(kly_undo_label(kly_editor_undo_stack(t.ed)), "Generate zone");
    /* fewer pillars: a second bake replaces the first */
    KLY_REQUIRE(kly_editor_world_set_generator(t.ed, "Main", "ruins", "pillars=2", false));
    KLY_REQUIRE(kly_editor_zone_generate(t.ed, zone));
    KLY_REQUIRE(kly_editor_generate_wait(t.ed, 300000));
    KLY_EXPECT_EQ_INT(pillars_in(ecs, seed, 8), 2);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(pillars_in(ecs, seed, 8), 3);
    KLY_EXPECT(kly_editor_undo(t.ed)); /* the parameters */
    KLY_EXPECT(kly_editor_undo(t.ed)); /* the first bake */
    KLY_EXPECT_EQ_INT(pillars_in(ecs, seed, 8), 0);
    /* generated in the game instead: the world file says so */
    KLY_REQUIRE(kly_editor_zone_set_generated(t.ed, zone, true));
    KLY_EXPECT(kly_world_zone_generator(w, zone).generated);
    KLY_REQUIRE(kly_editor_save(t.ed));
    kly_editor_close_project(t.ed);
    size_t n;
    KlyStrBuf kw = { 0 };
    kly_path_join(&kw, root, "worlds/Main/Main.kworld");
    char *text = kly_fs_read(kly_sb_cstr(&kw), &n);
    KLY_EXPECT(text && strstr(text, "generator seed="));
    KLY_EXPECT(text && strstr(text, "generator name=\"ruins\" pillars=3"));
    kly_free(text);
    kly_sb_free(&kw);
    edt_fini(&t);

    /* the game: the module registers the generator, streaming runs it */
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = KLY_RUNTIME_NO_THREADS,
                                                          .settings_path = "" });
    KLY_REQUIRE(rt);
    KLY_REQUIRE(kly_module_host_open_static(kly_runtime_modules(rt), "ruins_mod", gen_load, NULL));
    KLY_EXPECT_EQ_INT(kly_module_host_generator_count(kly_runtime_modules(rt)), 1);
    KlyWorld *rw = kly_runtime_world(rt, "Main");
    KLY_REQUIRE(rw);
    KLY_EXPECT(kly_world_zone_generator(rw, zone).generated); /* known before it streams in */
    KLY_REQUIRE(kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Main", .zone = zone, .pos = { 2, 1, 2 }, .no_body = true }));
    KLY_REQUIRE(kly_runtime_settle(rt, 0));
    KLY_EXPECT_EQ_INT(pillars_in(kly_runtime_ecs(rt), seed, 8), 3);
    KLY_EXPECT(kly_entity_by_guid(kly_runtime_ecs(rt), kly_zone_spawn_id(seed, 0)) != 0);
    kly_runtime_destroy(rt);
}

/* A world with several generators: World Settings keeps one node each
 * (names unique, one undo step per edit), the runtime reads the node with
 * the generator's name. When a module that registers generators reloads,
 * the loaded zones holding a bake are baked again in the background. */
KLY_TEST(editor_gen_several_generators_and_rebake_on_reload) {
    EdT t;
    KlyEditorDesc d = { 0 };
    edt_init_desc(&t, "gen2", 1280, 800, false, &d);
    static char exe[1024];
    static const char *args[1] = { "gen_child_entry" };
    KLY_REQUIRE(kly_editor_self_exe(exe, sizeof exe));
    d.play_child_exe = exe;
    d.gen_child_args = args;
    d.gen_child_arg_count = 1;
    t.ed = kly_editor_create(&d);
    KLY_REQUIRE(t.ed);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Gen2", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyWorld *w = kly_editor_world(t.ed);
    KLY_REQUIRE(kly_editor_create_entity(t.ed, "Marker", kly_v3(1, 0, 1)));
    KlyZoneKey zone = kly_editor_active_zone(t.ed);
    KLY_REQUIRE(zone);
    /* two generators, then a third removed again */
    KLY_REQUIRE(kly_editor_world_set_generator(t.ed, "Main", "ruins", "pillars=3", false));
    KLY_REQUIRE(kly_editor_world_set_generator_at(t.ed, "Main", 1, "caves", "depth=4", true));
    KLY_EXPECT_EQ_INT(kly_editor_world_generator_count(t.ed, "Main"), 2);
    KLY_EXPECT(!kly_editor_world_set_generator_at(t.ed, "Main", 1, "ruins", "", false)); /* name taken */
    KLY_REQUIRE(kly_editor_world_set_generator_at(t.ed, "Main", 2, "towers", "", false));
    KLY_REQUIRE(kly_editor_world_set_generator_at(t.ed, "Main", 2, "", "", false));
    KLY_EXPECT_EQ_INT(kly_editor_world_generator_count(t.ed, "Main"), 2);
    KLY_EXPECT(kly_editor_undo(t.ed)); /* towers back */
    KLY_EXPECT_EQ_INT(kly_editor_world_generator_count(t.ed, "Main"), 3);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_editor_world_generator_count(t.ed, "Main"), 2);
    /* setting by name edits that node only */
    KLY_REQUIRE(kly_editor_world_set_generator(t.ed, "Main", "caves", "depth=6", false));
    uint32_t seen = 0;
    kly_kdl_foreach_child(&kly_world_extras(w)->root, n) {
        if (strcmp(n->name, "generator") != 0) continue;
        const char *nm = kly_kdl_as_str(kly_kdl_get_prop(n, "name"), "");
        if (!strcmp(nm, "ruins")) KLY_EXPECT_EQ_INT(kly_kdl_as_int(kly_kdl_get_prop(n, "pillars"), 0), 3);
        if (!strcmp(nm, "caves")) KLY_EXPECT_EQ_INT(kly_kdl_as_int(kly_kdl_get_prop(n, "depth"), 0), 6);
        seen++;
    }
    KLY_EXPECT_EQ_INT(seen, 2);
    /* bake with "ruins" (the module's only generator: its node's parameters) */
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    uint64_t seed = kly_wfc_zone_seed(kly_world_seed(w), zone);
    KLY_REQUIRE(kly_editor_zone_generate(t.ed, zone));
    KLY_REQUIRE(kly_editor_generate_wait(t.ed, 300000));
    KLY_EXPECT_EQ_INT(pillars_in(ecs, seed, 8), 3);
    /* the generator's output changes (here through its parameters, edited
     * outside the editor's undo) and its module reloads: the zone, which
     * holds a bake, is baked again without pressing Generate */
    KLY_REQUIRE(kly_editor_world_set_generator(t.ed, "Main", "ruins", "pillars=5", false));
    ed_gen_modules_reloaded(t.ed);
    KLY_EXPECT_EQ_INT(kly_editor_generate_queued(t.ed), 1);
    edt_frames(&t, 1); /* starts it */
    KLY_EXPECT(kly_editor_generate_busy(t.ed));
    KLY_EXPECT_EQ_INT(kly_editor_generate_queued(t.ed), 0);
    KLY_REQUIRE(kly_editor_generate_wait(t.ed, 300000));
    KLY_EXPECT_EQ_INT(pillars_in(ecs, seed, 8), 5);
    KLY_EXPECT_STR(kly_undo_label(kly_editor_undo_stack(t.ed)), "Generate zone");
    /* a zone without a bake is left alone */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_editor_undo(t.ed)); /* the parameters */
    KLY_EXPECT(kly_editor_undo(t.ed)); /* the first bake */
    KLY_EXPECT_EQ_INT(pillars_in(ecs, seed, 8), 0);
    ed_gen_modules_reloaded(t.ed);
    KLY_EXPECT_EQ_INT(kly_editor_generate_queued(t.ed), 0);
    edt_fini(&t);
}

/* Generate says it saves the project; a bake of more than 4096 objects is
 * replaced whole by the next one (no scan limit); Parameters text that is
 * refused stays in the field with the reason until fixed or reverted. */
KLY_TEST(editor_gen_save_notice_large_bakes_and_refused_parameters) {
    EdT t;
    KlyEditorDesc d = { 0 };
    edt_init_desc(&t, "gen3", 1280, 800, false, &d);
    static char exe[1024];
    static const char *args[1] = { "gen_child_entry" };
    KLY_REQUIRE(kly_editor_self_exe(exe, sizeof exe));
    d.play_child_exe = exe;
    d.gen_child_args = args;
    d.gen_child_arg_count = 1;
    t.ed = kly_editor_create(&d);
    KLY_REQUIRE(t.ed);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Gen3", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyWorld *w = kly_editor_world(t.ed);
    KLY_REQUIRE(kly_editor_create_entity(t.ed, "Marker", kly_v3(1, 0, 1)));
    KlyZoneKey zone = kly_editor_active_zone(t.ed);
    KLY_REQUIRE(zone);
    KLY_REQUIRE(kly_editor_world_set_generator(t.ed, "Main", "ruins", "pillars=4200", false));
    /* unsaved edits: Generate saves them, and the toast says so */
    KLY_EXPECT(ed_unsaved(t.ed, NULL, false) != 0);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    uint64_t seed = kly_wfc_zone_seed(kly_world_seed(w), zone);
    KLY_REQUIRE(kly_editor_zone_generate(t.ed, zone));
    KLY_EXPECT(strstr(t.ed->toast, "Saved the project") != NULL);
    KLY_EXPECT_EQ_INT(ed_unsaved(t.ed, NULL, false), 0);
    KLY_REQUIRE(kly_editor_generate_wait(t.ed, 300000));
    KLY_EXPECT_EQ_INT(pillars_in(ecs, seed, 4300), 4200);
    /* fewer: the objects numbered above 4096 go too */
    KLY_REQUIRE(kly_editor_world_set_generator(t.ed, "Main", "ruins", "pillars=4150", false));
    KLY_REQUIRE(kly_editor_zone_generate(t.ed, zone));
    KLY_REQUIRE(kly_editor_generate_wait(t.ed, 300000));
    KLY_EXPECT_EQ_INT(pillars_in(ecs, seed, 4300), 4150);
    KLY_EXPECT(kly_entity_by_guid(ecs, kly_zone_spawn_id(seed, 4199)) == 0);

    /* World Settings > Generators: refused Parameters keep their text */
    KLY_REQUIRE(kly_editor_show_panel(t.ed, "World Settings", true));
    edt_frames(&t, 4);
    KLY_REQUIRE(edt_scroll_to(&t, "generator.params"));
    KLY_REQUIRE(edt_click(&t, "generator.params", false));
    edt_frames(&t, 2);
    kly_editor_ui_type(t.ed, " oops");
    edt_frames(&t, 8);
    edt_key(&t, KLY_KEY_RETURN, 0);
    edt_frames(&t, 4);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "generator.error", NULL));
    const KlyKdlNode *gn = kly_kdl_child(&kly_world_extras(w)->root, "generator");
    KLY_REQUIRE(gn);
    KLY_EXPECT_EQ_INT(kly_kdl_as_int(kly_kdl_get_prop(gn, "pillars"), 0), 4150); /* unchanged */
    KLY_EXPECT(strstr(ed_gen_params_text(t.ed, 0), "oops") != NULL);                     /* still typed */
    edt_frames(&t, 10);
    KLY_EXPECT(strstr(ed_gen_params_text(t.ed, 0), "oops") != NULL);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "generator.error", NULL));
    /* Revert brings back the world's values */
    KLY_REQUIRE(edt_click(&t, "generator.revert", false));
    edt_frames(&t, 4);
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "generator.error", NULL));
    KLY_EXPECT(strstr(ed_gen_params_text(t.ed, 0), "oops") == NULL);
    edt_fini(&t);
}
