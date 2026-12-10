/* Characters in the runtime: bakes requested at the end of a tick land at
 * the start of the next (whatever the thread count), the entity gets a rig
 * and a skinned mesh from the library, live shape weights skip the mesh,
 * gates from the project and the player's setting, save games keep the
 * parameters, and .kchar assets (cooked, hot reloaded) with the base files
 * cooked into the project.
 *
 * The base is generated once per process and copied into each project's
 * cooked folder, as a game reads a shipped base. */
#include "kly_test.h"
#include "runtime_fixtures.h"
#include "char_base.h"
#include "char_parts_stub.h"
#include "character_gallery.h"
#include "kly/anim.h"
#include "kly/char_anim.h"
#include "kly/character.h"
#include "kly/save.h"
#include "kly/thread.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static char g_base_dir[512];

static void shared_base(void) {
    if (!g_base_dir[0]) snprintf(g_base_dir, sizeof g_base_dir, "%s", test_char_base_dir());
}

/* The shared base as the project's cooked base files (what a shipped game reads). */
static void install_base(const char *root) {
    shared_base();
    for (int i = 0; i < 3; ++i) {
        char src[700], dst[900];
        snprintf(src, sizeof src, "%s/%s", g_base_dir, kly_char_base_file_names[i]);
        snprintf(dst, sizeof dst, "%s/.klyto/cooked/character", root);
        kly_fs_mkdirs(dst);
        snprintf(dst, sizeof dst, "%s/.klyto/cooked/character/%s", root, kly_char_base_file_names[i]);
        size_t n = 0;
        char *d = kly_fs_read(src, &n);
        KLY_CHECK(d && kly_fs_write(dst, d, n));
        kly_free(d);
    }
}

/* The shared base as $KLY_CHAR_BASE_DIR (none cooked in the project). */
static void base_from_env(void) {
    shared_base();
#ifdef _WIN32
    _putenv_s("KLY_CHAR_BASE_DIR", g_base_dir);
#else
    setenv("KLY_CHAR_BASE_DIR", g_base_dir, 1);
#endif
}

static void base_env_clear(void) {
#ifdef _WIN32
    _putenv_s("KLY_CHAR_BASE_DIR", "");
#else
    unsetenv("KLY_CHAR_BASE_DIR");
#endif
}

/* A runtime with its character base already loaded (else it loads on a
 * job and the first bakes are stand-ins: runtime_char_base_loads_in_the_
 * background tests that). */
static KlyRuntime *runtime_at(const char *root, uint32_t workers, bool assets) {
    if (!assets) install_base(root); /* with assets the runtime cooks its own (tested below) */
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = workers, .settings_path = "",
                                                          .assets = assets, .cook_assets = assets, .agents_synchronous = true });
    if (rt) KLY_CHECK(kly_runtime_char_base(rt) != NULL);
    return rt;
}

static KlyEntity start(KlyRuntime *rt) {
    KlyEntity p = kly_runtime_new_game(rt);
    KLY_CHECK(p != 0);
    return p;
}

static void set_character(KlyRuntime *rt, KlyEntity e, const KlyCharacter *c) {
    KlyCharacter *dst = kly_ensure(kly_runtime_ecs(rt), e, KlyCharacter);
    kly_char_copy(dst, c);
}

KLY_TEST(runtime_char_bakes_land_one_tick_later) {
    char root[512];
    rf_line_project(rf_dir("char_bake", root, sizeof root));
    uint64_t hashes[2] = { 0, 0 };
    uint32_t workers[2] = { KLY_RUNTIME_NO_THREADS, 3 };
    for (int run = 0; run < 2; ++run) {
        KlyRuntime *rt = runtime_at(root, workers[run], false);
        KLY_REQUIRE(rt != NULL);
        KlyEcs *ecs = kly_runtime_ecs(rt);
        KlyEntity p = start(rt);
        KlyCharacter c;
        gallery_character(1, &c);
        set_character(rt, p, &c);
        KLY_EXPECT(kly_get(ecs, p, KlySkinnedMesh) == NULL);
        kly_runtime_tick(rt); /* requested at its end */
        KLY_EXPECT(kly_get(ecs, p, KlySkinnedMesh) == NULL);
        kly_runtime_tick(rt); /* applied at its start */
        const KlySkinnedMesh *sm = kly_get(ecs, p, KlySkinnedMesh);
        const KlyAnimRig *rig = kly_get(ecs, p, KlyAnimRig);
        KLY_REQUIRE(sm && rig);
        KlyAnimLibrary *lib = kly_runtime_anim_library(rt);
        const KlyAnimMesh *mesh = kly_anim_library_mesh(lib, sm->mesh);
        const KlySkeleton *skel = kly_anim_library_skeleton(lib, rig->skeleton);
        KLY_REQUIRE(mesh && skel);
        KLY_EXPECT(kly_anim_mesh_find_morph(mesh, "jawOpen") >= 0);
        /* the same bake a baker gives directly */
        const KlyCharBake *rb = kly_runtime_char_bake(rt, p);
        KLY_REQUIRE(rb != NULL);
        KLY_EXPECT_EQ_INT(kly_skeleton_bone_count(skel), rb->joint_count); /* with the long hair's strand rig */
        KlyCharBaker *bk = kly_char_baker_create(kly_runtime_char_base(rt));
        KlyCharBakeOptions o = { .texture_size = 64, .no_textures = true };
        KLY_EXPECT(kly_runtime_char_gates(rt, &o.gates));
        kly_char_baker_update(bk, &c, &o);
        KLY_EXPECT(kly_char_bake_hash(kly_char_baker_result(bk)) == kly_char_bake_hash(rb));
        kly_char_baker_destroy(bk);
        /* a slider edit in tick N shows in tick N+1 */
        uint32_t bakes = kly_runtime_char_stats(rt).bakes;
        uint64_t mesh_hash = kly_anim_mesh_hash(mesh);
        kly_get_mut(ecs, p, KlyCharacter)->shape.jaw_width = 0.6f;
        kly_runtime_tick(rt);
        KLY_EXPECT_EQ_INT(kly_runtime_char_stats(rt).bakes, bakes);
        kly_runtime_tick(rt);
        KLY_EXPECT_EQ_INT(kly_runtime_char_stats(rt).bakes, bakes + 1);
        /* the same topology: the library's mesh re-baked in place */
        KLY_EXPECT(kly_anim_library_mesh(lib, sm->mesh) == mesh);
        KLY_EXPECT(kly_anim_mesh_hash(mesh) != mesh_hash);
        KLY_EXPECT(kly_runtime_char_stats(rt).in_place >= 1);
        for (int i = 0; i < 5; ++i) kly_runtime_tick(rt);
        KlyStateDigest d = { 0 };
        kly_runtime_digest(rt, KLY_DIGEST_PORTABLE | KLY_DIGEST_PHYSICS, &d);
        hashes[run] = kly_hash_combine(d.hash, kly_anim_state_hash(kly_runtime_anim(rt)));
        kly_digest_free(&d);
        kly_char_fini(&c);
        kly_runtime_destroy(rt);
    }
    KLY_EXPECT(hashes[0] == hashes[1]);
}

/* Secondary motion in simulation ticks: long hair trails a moving
 * character and settles, the same bits whatever the thread count. */
KLY_TEST(runtime_char_hair_follows_in_ticks) {
    char root[512];
    rf_line_project(rf_dir("char_hair", root, sizeof root));
    uint64_t hashes[2] = { 0, 0 };
    float lag[2] = { 0, 0 };
    uint32_t workers[2] = { KLY_RUNTIME_NO_THREADS, 3 };
    for (int run = 0; run < 2; ++run) {
        KlyRuntime *rt = runtime_at(root, workers[run], false);
        KLY_REQUIRE(rt != NULL);
        KlyEcs *ecs = kly_runtime_ecs(rt);
        KlyEntity p = start(rt);
        KlyCharacter c;
        kly_char_init(&c);
        c.hair.style = KLY_CHAR_HAIR_LONG;
        c.hair.length = 1.0f;
        set_character(rt, p, &c);
        kly_runtime_run_ticks(rt, 3);
        const KlyCharBake *b = kly_runtime_char_bake(rt, p);
        KLY_REQUIRE(b != NULL && b->strand_count > 0);
        const KlyAnimRig *rig = kly_get(ecs, p, KlyAnimRig);
        const KlySkeleton *skel = kly_anim_library_skeleton(kly_runtime_anim_library(rt), rig->skeleton);
        KLY_REQUIRE(skel != NULL);
        uint32_t head = (uint32_t)kly_skeleton_find(skel, "Head");
        uint32_t tip = b->strands[b->strand_count / 2].first_joint + b->strands[b->strand_count / 2].joint_count - 1;
        KlyMat4 rel = kly_mat4_mul(kly_skeleton_bone(skel, head)->rest_model_inverse, kly_skeleton_bone(skel, tip)->rest_model);
        /* run sideways (the character's local -X is the world's... any
         * direction: the hair trails it) */
        for (int t = 0; t < 20; ++t) {
            KlyTransform *tr = kly_get_mut(ecs, p, KlyTransform);
            KLY_REQUIRE(tr != NULL);
            tr->pos.x += 0.03f;
            kly_runtime_tick(rt);
        }
        KlyMat4 hm, tm;
        KLY_REQUIRE(kly_anim_bone_model(kly_runtime_anim(rt), p, head, &hm) && kly_anim_bone_model(kly_runtime_anim(rt), p, tip, &tm));
        KlyMat4 rigid = kly_mat4_mul(hm, rel);
        lag[run] = kly_v3_dist(kly_v3(tm.m[12], tm.m[13], tm.m[14]), kly_v3(rigid.m[12], rigid.m[13], rigid.m[14]));
        kly_runtime_run_ticks(rt, 30);
        KlyStateDigest d = { 0 };
        kly_runtime_digest(rt, KLY_DIGEST_PORTABLE | KLY_DIGEST_PHYSICS, &d);
        hashes[run] = kly_hash_combine(d.hash, kly_anim_state_hash(kly_runtime_anim(rt)));
        kly_digest_free(&d);
        kly_char_fini(&c);
        kly_runtime_destroy(rt);
    }
    fprintf(stderr, "    note: hair tip %.1f mm off its styled place while running\n", lag[0] * 1e3);
    KLY_EXPECT(lag[0] > 0.01f);
    KLY_EXPECT(lag[0] == lag[1]);
    KLY_EXPECT(hashes[0] == hashes[1]);
}

KLY_TEST(runtime_char_live_weights_keep_the_mesh) {
    char root[512];
    rf_line_project(rf_dir("char_live", root, sizeof root));
    KlyRuntime *rt = runtime_at(root, 2, false);
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity p = start(rt);
    KlyCharacter c;
    gallery_character(3, &c);
    c.live_morphs = true;
    set_character(rt, p, &c);
    kly_runtime_run_ticks(rt, 3);
    const KlySkinnedMesh *sm = kly_get(ecs, p, KlySkinnedMesh);
    KLY_REQUIRE(sm != NULL);
    const KlyAnimMesh *mesh = kly_anim_library_mesh(kly_runtime_anim_library(rt), sm->mesh);
    KLY_REQUIRE(kly_anim_mesh_find_morph(mesh, "fat_thighs+") >= 0);
    kly_get_mut(ecs, p, KlyCharacter)->shape.fat_thighs = 0.9f;
    kly_runtime_run_ticks(rt, 2);
    /* the same mesh, the weight on the rig */
    KLY_EXPECT(kly_anim_library_mesh(kly_runtime_anim_library(rt), sm->mesh) == mesh);
    const KlyRig *rig = kly_anim_rig(kly_runtime_anim(rt), p);
    KLY_REQUIRE(rig != NULL);
    int32_t m = kly_rig_find_morph(rig, "fat_thighs+");
    KLY_REQUIRE(m >= 0);
    float want = 0.9f; /* (fat_thighs: default 0, the end at 1) */
    KLY_EXPECT_NEAR(kly_anim_pose(kly_runtime_anim(rt), p)->morphs[m], want, 0.02);
    kly_char_fini(&c);
    kly_runtime_destroy(rt);
}

/* A recipe with parts and wear (the stub library cooked into the project,
 * as the editor reads it): the game's bake has the horn, its live length
 * and the tinted cap, and is the bake a baker gives with the library the
 * editor opens on the same recipe, also after a .kchar round trip; a new
 * length moves the weight alone. Without workers the game's bakes are
 * full ones; with two they are interactive, and once the refinement has
 * landed the game's bake is the full one's bytes. */
static void parts_and_wear_case(uint32_t workers, const char *name) {
    char root[512];
    rf_line_project(rf_dir(name, root, sizeof root));
    KlyRuntime *rt = runtime_at(root, workers, false);
    KLY_REQUIRE(rt != NULL);
    char dir[700];
    snprintf(dir, sizeof dir, "%s/.klyto/cooked/character", root);
    KLY_REQUIRE(test_parts_stub_write(kly_runtime_char_base(rt), dir));
    const char *dirs[1] = { dir };
    KlyCharLibrary *lib = kly_char_library_open(dirs, 1, 0); /* as the editor opens it */
    KLY_REQUIRE(lib && kly_char_library_find_part(lib, "test_horn") && kly_char_library_find_wear(lib, "test_cap"));
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity p = start(rt);
    KlyCharacter c;
    gallery_character(1, &c);
    c.live_morphs = true;
    KLY_REQUIRE(kly_char_add_part(&c, lib, "test_horn") && kly_char_add_wear(&c, lib, "test_cap"));
    c.parts.data[0].params[0] = 0.8f;
    c.parts.data[0].color = kly_v3(0.55f, 0.45f, 0.35f);
    c.wear.data[0].tint = kly_v3(0.2f, 0.4f, 0.6f);
    set_character(rt, p, &c);
    kly_runtime_run_ticks(rt, 3);
    if (workers != KLY_RUNTIME_NO_THREADS) {
        /* a skeletal slider edit (an interactive bake), then its
         * refinement lands */
        c.shape.hip_width = 0.2f;
        kly_get_mut(ecs, p, KlyCharacter)->shape.hip_width = 0.2f;
        kly_runtime_run_ticks(rt, 2);
        for (int k = 0; k < 2000 && kly_runtime_char_stats(rt).refining; ++k) {
            kly_thread_sleep_ms(2);
            kly_runtime_tick(rt);
        }
        KLY_EXPECT_EQ_INT(kly_runtime_char_stats(rt).refining, 0);
        KLY_EXPECT(kly_runtime_char_stats(rt).refined > 0);
    } else {
        KLY_EXPECT_EQ_INT(kly_runtime_char_stats(rt).refined, 0);
    }
    const KlyCharBake *rb = kly_runtime_char_bake(rt, p);
    KLY_REQUIRE(rb != NULL);
    KLY_EXPECT(kly_char_bake_find_material(rb, "part.test_horn") >= 0);
    KLY_EXPECT(kly_char_bake_find_material(rb, "wear.test_cap") >= 0);
    KLY_EXPECT(kly_char_bake_find_morph(rb, "part.test_horn.length") >= 0);
    uint64_t game = kly_char_bake_hash(rb);
    KlyCharBakeOptions o = { .texture_size = 64, .no_textures = true };
    KLY_EXPECT(kly_runtime_char_gates(rt, &o.gates));
    KlyCharBaker *bk = kly_char_baker_create(kly_runtime_char_base(rt));
    kly_char_baker_set_library(bk, lib);
    kly_char_baker_update(bk, &c, &o);
    KLY_EXPECT_EQ_U64(kly_char_bake_hash(kly_char_baker_result(bk)), game);
    /* the recipe saved and read again */
    char path[800];
    snprintf(path, sizeof path, "%s/recipe.kchar", root);
    KLY_REQUIRE(kly_char_save(&c, path));
    KlyCharacter back;
    kly_char_init(&back);
    KLY_REQUIRE(kly_char_load(&back, path, &o.gates, NULL));
    KLY_EXPECT(kly_char_equal(&back, &c));
    KlyCharBaker *bk2 = kly_char_baker_create(kly_runtime_char_base(rt));
    kly_char_baker_set_library(bk2, lib);
    kly_char_baker_update(bk2, &back, &o);
    KLY_EXPECT_EQ_U64(kly_char_bake_hash(kly_char_baker_result(bk2)), game);
    kly_char_baker_destroy(bk2);
    kly_char_baker_destroy(bk);
    kly_char_fini(&back);
    /* a new length: the same mesh, the weight on the rig */
    const KlySkinnedMesh *sm = kly_get(ecs, p, KlySkinnedMesh);
    KLY_REQUIRE(sm != NULL);
    const KlyAnimMesh *mesh = kly_anim_library_mesh(kly_runtime_anim_library(rt), sm->mesh);
    uint64_t mesh_hash = kly_anim_mesh_hash(mesh);
    kly_get_mut(ecs, p, KlyCharacter)->parts.data[0].params[0] = 0.5f;
    kly_runtime_run_ticks(rt, 2);
    KLY_EXPECT(kly_anim_library_mesh(kly_runtime_anim_library(rt), sm->mesh) == mesh);
    KLY_EXPECT_EQ_U64(kly_anim_mesh_hash(mesh), mesh_hash);
    const KlyRig *rig = kly_anim_rig(kly_runtime_anim(rt), p);
    KLY_REQUIRE(rig != NULL);
    int32_t m = kly_rig_find_morph(rig, "part.test_horn.length");
    KLY_REQUIRE(m >= 0);
    KLY_EXPECT_NEAR(kly_anim_pose(kly_runtime_anim(rt), p)->morphs[m], 0.5f, 0.02);
    kly_char_fini(&c);
    kly_runtime_destroy(rt);
    kly_char_library_close(lib);
}

KLY_TEST(runtime_char_parts_and_wear_bake_as_in_the_editor) {
    parts_and_wear_case(KLY_RUNTIME_NO_THREADS, "char_parts");
    parts_and_wear_case(2, "char_parts_threads");
}

/* Live shape sliders (weights only, no re-bake of the mesh) move the
 * hair's styled shape and the colliders it rests on, in ticks: the hair of
 * a fuller body settles elsewhere than without the sliders, and the
 * simulation is the same bits on 0, 1 and 4 workers. */
KLY_TEST(runtime_char_hair_follows_live_shapes_on_any_worker_count) {
    char root[512];
    rf_line_project(rf_dir("char_hair_live", root, sizeof root));
    uint64_t hashes[4] = { 0 };
    KlyVec3 *joints[4] = { NULL };
    uint32_t first = 0, count = 0;
    uint32_t workers[4] = { KLY_RUNTIME_NO_THREADS, 1, 4, 1 };
    for (int run = 0; run < 4; ++run) {
        bool sliders = run < 3;
        KlyRuntime *rt = runtime_at(root, workers[run], false);
        KLY_REQUIRE(rt != NULL);
        KlyEcs *ecs = kly_runtime_ecs(rt);
        KlyEntity p = start(rt);
        KlyCharacter c;
        kly_char_init(&c);
        c.hair.style = KLY_CHAR_HAIR_LONG;
        c.hair.length = 1.0f;
        c.live_morphs = true;
        set_character(rt, p, &c);
        kly_runtime_run_ticks(rt, 3);
        const KlyCharBake *b = kly_runtime_char_bake(rt, p);
        KLY_REQUIRE(b != NULL && b->strand_count > 0);
        first = b->strands[0].first_joint;
        count = b->joint_count - first; /* every strand joint */
        const KlyAnimMesh *mesh = kly_anim_library_mesh(kly_runtime_anim_library(rt), kly_get(ecs, p, KlySkinnedMesh)->mesh);
        for (int t = 0; t < 90; ++t) {
            KlyCharacter *ch = kly_get_mut(ecs, p, KlyCharacter);
            if (sliders && t == 10) ch->shape.fat = 1.0f, ch->shape.neck_width = 1.0f;
            if (sliders && t == 30) ch->shape.muscle = 1.0f, ch->shape.chest_width = 0.8f;
            if (sliders && t == 50) ch->shape.fat_arms = 1.0f, ch->shape.fat = 0.7f;
            kly_get_mut(ecs, p, KlyTransform)->pos.x += t < 40 ? 0.02f : 0.0f;
            kly_runtime_tick(rt);
        }
        kly_runtime_run_ticks(rt, 60);
        /* weights only: the mesh the sliders started with */
        KLY_EXPECT(kly_anim_library_mesh(kly_runtime_anim_library(rt), kly_get(ecs, p, KlySkinnedMesh)->mesh) == mesh);
        joints[run] = kly_alloc(sizeof(KlyVec3) * count);
        for (uint32_t j = 0; j < count; ++j) {
            KlyMat4 m;
            KLY_REQUIRE(kly_anim_bone_model(kly_runtime_anim(rt), p, first + j, &m));
            joints[run][j] = kly_v3(m.m[12], m.m[13], m.m[14]);
        }
        KlyStateDigest d = { 0 };
        kly_runtime_digest(rt, KLY_DIGEST_PORTABLE | KLY_DIGEST_PHYSICS, &d);
        hashes[run] = kly_hash_combine(d.hash, kly_anim_state_hash(kly_runtime_anim(rt)));
        kly_digest_free(&d);
        kly_char_fini(&c);
        kly_runtime_destroy(rt);
    }
    float moved = 0;
    for (uint32_t j = 0; j < count; ++j) moved = fmaxf(moved, kly_v3_dist(joints[0][j], joints[3][j]));
    fprintf(stderr, "    note: live sliders moved the settled hair up to %.1f mm\n", moved * 1e3);
    KLY_EXPECT(moved > 0.002f);
    KLY_EXPECT_EQ_U64(hashes[0], hashes[1]);
    KLY_EXPECT_EQ_U64(hashes[0], hashes[2]);
    KLY_EXPECT(memcmp(joints[0], joints[1], sizeof(KlyVec3) * count) == 0 && memcmp(joints[0], joints[2], sizeof(KlyVec3) * count) == 0);
    for (int i = 0; i < 4; ++i) kly_free(joints[i]);
}

/* An in-game creator's edits through the ECS with live shape morphs (long
 * hair, a t-shirt and pants, a designed body): with workers the bakes are
 * interactive and refine in the background, landing whenever they finish;
 * without, they are full bakes. The simulation never sees the difference:
 * every tick's digest and animation state are the same on 0, 1 and 4
 * workers, with a run that lets the refinements land early (it waits for
 * them between ticks) and a replay of the recorded session. At the end the
 * refined bake is byte for byte the full one. */
#define CREATOR_TICKS 70
static void creator_edits(KlyRuntime *rt, KlyEntity p, int t) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyCharacter *ch = kly_get_mut(ecs, p, KlyCharacter);
    KlyCharGates g;
    kly_runtime_char_gates(rt, &g);
    /* a skeletal slider dragged over three ticks, a live shape, another
     * skeletal slider (the stature), a live shape again */
    if (t >= 4 && t < 7) kly_char_set(ch, (uint32_t)kly_char_param_find("hip_width"), 0.1f * (float)(t - 3), &g);
    if (t == 20) ch->shape.fat_thighs = 0.8f;
    if (t == 30) kly_char_set(ch, (uint32_t)kly_char_param_find("leg_length"), 0.25f, &g);
    if (t == 31) ch->shape.fat_abdomen = 0.6f;
    kly_get_mut(ecs, p, KlyTransform)->pos.x += t < 40 ? 0.02f : 0.0f;
}

static void creator_character(KlyCharacter *c) {
    kly_char_init(c);
    c->hair.style = KLY_CHAR_HAIR_LONG;
    c->hair.length = 1.0f;
    c->live_morphs = true;
    c->shape.muscle = 0.5f, c->shape.fat = 0.4f, c->shape.fat_thighs = 0.3f, c->shape.nose_width = 0.4f;
    kly_char_add_garment(c, KLY_CHAR_GARMENT_TSHIRT, kly_v3(0.25f, 0.45f, 0.7f));
    kly_char_add_garment(c, KLY_CHAR_GARMENT_PANTS, kly_v3(0.2f, 0.2f, 0.25f));
}

static uint64_t tick_hash(KlyRuntime *rt) {
    KlyStateDigest d = { 0 };
    kly_runtime_digest(rt, KLY_DIGEST_PORTABLE | KLY_DIGEST_PHYSICS, &d);
    uint64_t h = kly_hash_combine(d.hash, kly_anim_state_hash(kly_runtime_anim(rt)));
    kly_digest_free(&d);
    return h;
}

KLY_TEST(runtime_char_interactive_bakes_refine_without_touching_the_simulation) {
    char root[512], path[700];
    rf_line_project(rf_dir("char_creator_refine", root, sizeof root));
    snprintf(path, sizeof path, "%s/creator.krec", root);
    uint32_t workers[5] = { 4, KLY_RUNTIME_NO_THREADS, 1, 4, 1 };
    static const char *const names[5] = { "4 workers (recorded)", "no threads", "1 worker", "4 workers, refinements waited for",
                                          "1 worker, replayed" };
    uint64_t want[CREATOR_TICKS] = { 0 };
    uint64_t bake_hash = 0;
    for (int run = 0; run < 5; ++run) {
        KlyRuntime *rt = runtime_at(root, workers[run], false);
        KLY_REQUIRE(rt != NULL);
        KlyEntity p = start(rt);
        KlyCharacter c;
        creator_character(&c);
        set_character(rt, p, &c);
        if (run == 0) KLY_REQUIRE(kly_runtime_record_start(rt, path, KLY_DIGEST_ALL));
        if (run == 4) KLY_REQUIRE(kly_runtime_replay_start(rt, path, true));
        uint32_t diff = 0, refining_ticks = 0;
        for (int t = 0; t < CREATOR_TICKS; ++t) {
            creator_edits(rt, p, t);
            kly_runtime_tick(rt);
            uint64_t h = tick_hash(rt);
            if (run == 0) want[t] = h;
            else diff += h != want[t];
            refining_ticks += kly_runtime_char_stats(rt).refining != 0;
            /* let a refinement finish (it lands at the next tick start) */
            if (run == 3)
                for (int k = 0; k < 400 && kly_runtime_char_stats(rt).refining; ++k) {
                    kly_thread_sleep_ms(2);
                    if (kly_runtime_char_stats(rt).refined && k > 4) break;
                }
        }
        KlyRuntimeCharStats st = kly_runtime_char_stats(rt);
        if (run == 0) KLY_REQUIRE(kly_runtime_record_stop(rt));
        if (run == 4) {
            KlyReplayResult res;
            kly_runtime_replay_result(rt, &res);
            KLY_EXPECT(!res.diverged);
            KLY_EXPECT(res.verified > 0);
        }
        fprintf(stderr,
                "    note: creator %s: %u bakes (%u in place, %u weight edits re-pushing creases), %u refinements landed, %u ticks with one "
                "pending, %u of %d ticks differ\n",
                names[run], st.bakes, st.in_place, st.creases, st.refined, refining_ticks, diff, CREATOR_TICKS);
        KLY_EXPECT_EQ_INT(diff, 0);
        if (workers[run] == KLY_RUNTIME_NO_THREADS) KLY_EXPECT_EQ_INT(st.refined, 0); /* full bakes */
        else KLY_EXPECT(refining_ticks > 0);
        /* the refinement lands: the full bake's bytes */
        for (int k = 0; k < 2000 && kly_runtime_char_stats(rt).refining; ++k) {
            kly_thread_sleep_ms(2);
            kly_runtime_tick(rt);
        }
        KLY_EXPECT_EQ_INT(kly_runtime_char_stats(rt).refining, 0);
        if (workers[run] != KLY_RUNTIME_NO_THREADS) KLY_EXPECT(kly_runtime_char_stats(rt).refined > 0);
        const KlyCharBake *rb = kly_runtime_char_bake(rt, p);
        KLY_REQUIRE(rb != NULL);
        /* (full bakes: the last edit moved only live shape weights, which
         * keep the garment corrective of the bake before; a refinement
         * makes it again) */
        if (workers[run] != KLY_RUNTIME_NO_THREADS && !bake_hash) {
            KlyCharBaker *bk = kly_char_baker_create(kly_runtime_char_base(rt));
            KlyCharBakeOptions o = { .texture_size = 64, .no_textures = true };
            kly_runtime_char_gates(rt, &o.gates);
            kly_char_baker_update(bk, kly_get(kly_runtime_ecs(rt), p, KlyCharacter), &o);
            bake_hash = kly_char_bake_hash(kly_char_baker_result(bk));
            kly_char_baker_destroy(bk);
        }
        if (workers[run] != KLY_RUNTIME_NO_THREADS) KLY_EXPECT_EQ_U64(kly_char_bake_hash(rb), bake_hash);
        /* and the library's mesh is that bake's (re-baked in place) */
        const KlySkinnedMesh *sm = kly_get(kly_runtime_ecs(rt), p, KlySkinnedMesh);
        KLY_REQUIRE(sm != NULL);
        const KlyAnimMesh *mesh = kly_anim_library_mesh(kly_runtime_anim_library(rt), sm->mesh);
        /* (as the runtime makes it: with the hair's levels of detail) */
        KlyAnimMesh *fresh = kly_char_bake_anim_mesh_lod(rb, "character", kly_anim_mesh_key(mesh), KLY_CHAR_REST_IDENTITY);
        /* (with the garments in creases of the last weight edit when no
         * refinement came after it: full bakes) */
        if (rb->crease_count) KLY_EXPECT(kly_char_bake_apply_creases(rb, fresh));
        if (workers[run] == KLY_RUNTIME_NO_THREADS) KLY_EXPECT(rb->crease_count > 0 && st.creases > 0);
        KLY_EXPECT_EQ_U64(kly_anim_mesh_hash(mesh), kly_anim_mesh_hash(fresh));
        kly_anim_mesh_destroy(fresh);
        kly_char_fini(&c);
        kly_runtime_destroy(rt);
    }
}

KLY_TEST(runtime_char_gates_and_saves) {
    char root[512];
    rf_line_project(rf_dir("char_gates", root, sizeof root));
    for (int allow = 0; allow < 2; ++allow) {
        /* the project's content flags */
        KlyProject *proj = kly_project_create(&(KlyProjectDesc){ .name = "Line" });
        KlyStrBuf text = { 0 };
        char path[700];
        snprintf(path, sizeof path, "%s/project.kproj", root);
        size_t n;
        char *src = kly_fs_read(path, &n);
        KLY_REQUIRE(src && kly_project_read_kproj(proj, (KlyStr){ src, n }, "project.kproj", NULL));
        kly_free(src);
        kly_project_set_content(proj, (KlyProjectContent){ .nudity = allow != 0 });
        kly_project_write_kproj(proj, &text);
        kly_fs_write(path, text.data, text.len);
        kly_sb_free(&text);
        kly_project_destroy(proj);

        KlyRuntime *rt = runtime_at(root, 2, false);
        KLY_REQUIRE(rt != NULL);
        KlyEcs *ecs = kly_runtime_ecs(rt);
        KlyEntity p = start(rt);
        KlyCharacter c;
        gallery_character(1, &c);
        c.nudity = true;
        c.anatomy.genitals = KLY_CHAR_GENITALS_VULVA;
        set_character(rt, p, &c);
        /* the player's setting exists only where the project allows nudity */
        KlySettings *st = kly_runtime_settings(rt);
        KLY_EXPECT((kly_settings_find(st, "content.nudity") >= 0) == (allow != 0));
        kly_runtime_run_ticks(rt, 2);
        const KlyCharBake *b = kly_runtime_char_bake(rt, p);
        KLY_REQUIRE(b != NULL);
        KLY_EXPECT(!b->anatomy); /* the player hasn't opted in */
        if (allow) {
            KLY_EXPECT(kly_setting_set_bool(st, "content.nudity", true));
            kly_settings_apply_pending(st, KLY_APPLY_NEXT_FRAME);
            kly_settings_apply_pending(st, KLY_APPLY_IMMEDIATE);
            kly_runtime_run_ticks(rt, 2);
            b = kly_runtime_char_bake(rt, p);
            KLY_REQUIRE(b != NULL);
            KLY_EXPECT(b->anatomy);
        }
        /* saves keep the parameters, not meshes; a load re-bakes */
        char save[700];
        snprintf(save, sizeof save, "%s/game.ksav", root);
        kly_runtime_view_set_body(rt, 0, KLY_VIEW_BODY_HEADLESS | KLY_VIEW_BODY_SHADOW);
        KLY_REQUIRE(kly_runtime_save(rt, save));
        kly_get_mut(ecs, p, KlyCharacter)->shape.height = 2.0f;
        kly_runtime_view_set_body(rt, 0, 0);
        kly_runtime_run_ticks(rt, 2);
        KLY_REQUIRE(kly_runtime_load(rt, save, NULL));
        /* the view's first-person body setting is part of the save */
        KLY_EXPECT_EQ_INT(kly_runtime_view_body(rt, 0), KLY_VIEW_BODY_HEADLESS | KLY_VIEW_BODY_SHADOW);
        KlyEntity q = kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_GUID);
        KLY_REQUIRE(q != 0 && kly_get(ecs, q, KlyCharacter));
        KLY_EXPECT_NEAR(kly_get(ecs, q, KlyCharacter)->shape.height, c.shape.height, 1e-6);
        KLY_EXPECT_EQ_INT(kly_get(ecs, q, KlyCharacter)->garments.len, c.garments.len);
        kly_runtime_run_ticks(rt, 2);
        b = kly_runtime_char_bake(rt, q);
        KLY_REQUIRE(b != NULL);
        KLY_EXPECT_NEAR(b->bounds.max.y, c.shape.height, 0.06);
        kly_char_fini(&c);
        kly_runtime_destroy(rt);
    }
}

KLY_TEST(runtime_char_assets_cook_and_hot_reload) {
    char root[512];
    rf_line_project(rf_dir("char_assets", root, sizeof root));
    base_from_env(); /* what the runtime cooks into the project */
    KlyCharacter c;
    gallery_character(2, &c);
    KlyStrBuf sb = { 0 };
    kly_char_write_kdl(&c, &sb);
    rf_write_n(root, "assets/characters/elder.kchar", sb.data, sb.len);
    kly_sb_free(&sb);
    KlyRuntime *rt = runtime_at(root, 2, true);
    KLY_REQUIRE(rt != NULL);
    KlyAssetDb *db = kly_runtime_assets(rt);
    KLY_REQUIRE(db != NULL);
    uint64_t guid = kly_assets_find(db, "characters/elder.kchar");
    KlyAssetInfo info;
    KLY_REQUIRE(guid && kly_assets_info(db, guid, &info));
    KLY_EXPECT_STR(kly_asset_type_name(info.type), "character");
    KLY_EXPECT_EQ_INT(info.cook_state, KLY_COOK_READY);
    /* the base files are cooked next to the project's other cooked data */
    char p[700];
    snprintf(p, sizeof p, "%s/.klyto/cooked/character/humanoid.kcbase", root);
    KLY_EXPECT(kly_fs_exists(p));
    snprintf(p, sizeof p, "%s/.klyto/cooked/character/humanoid_anatomy.kcbase", root);
    KLY_EXPECT(kly_fs_exists(p));
    snprintf(p, sizeof p, "%s/.klyto/cooked/character/humanoid_young.kcbase", root);
    KLY_EXPECT(kly_fs_exists(p));
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity e = start(rt);
    kly_set(ecs, e, KlyCharacterAsset, { guid, 0 });
    kly_runtime_run_ticks(rt, 2);
    const KlyCharacter *got = kly_get(ecs, e, KlyCharacter);
    KLY_REQUIRE(got != NULL);
    KLY_EXPECT(kly_char_equal(got, &c));
    KLY_EXPECT(kly_get(ecs, e, KlySkinnedMesh) != NULL);
    /* edit the file: the hot-reload poll re-cooks it and the character follows */
    c.hair.style = KLY_CHAR_HAIR_BUN;
    sb = (KlyStrBuf){ 0 };
    kly_char_write_kdl(&c, &sb);
    rf_write_n(root, "assets/characters/elder.kchar", sb.data, sb.len);
    kly_sb_free(&sb);
    kly_assets_reimport(db, guid);
    for (int i = 0; i < 20 && kly_get(ecs, e, KlyCharacter)->hair.style != KLY_CHAR_HAIR_BUN; ++i) {
        kly_runtime_poll_assets(rt);
        kly_assets_wait(db);
        kly_runtime_poll_assets(rt);
        kly_runtime_tick(rt);
    }
    KLY_EXPECT_EQ_INT(kly_get(ecs, e, KlyCharacter)->hair.style, KLY_CHAR_HAIR_BUN);
    /* a character edited in game keeps its edits through a re-cook */
    kly_get_mut(ecs, e, KlyCharacter)->skin.tone = 0.9f;
    c.hair.style = KLY_CHAR_HAIR_SHORT;
    sb = (KlyStrBuf){ 0 };
    kly_char_write_kdl(&c, &sb);
    rf_write_n(root, "assets/characters/elder.kchar", sb.data, sb.len);
    kly_sb_free(&sb);
    kly_assets_reimport(db, guid);
    for (int i = 0; i < 5; ++i) {
        kly_runtime_poll_assets(rt);
        kly_assets_wait(db);
        kly_runtime_poll_assets(rt);
        kly_runtime_tick(rt);
    }
    KLY_EXPECT_EQ_INT(kly_get(ecs, e, KlyCharacter)->hair.style, KLY_CHAR_HAIR_BUN);
    KLY_EXPECT_NEAR(kly_get(ecs, e, KlyCharacter)->skin.tone, 0.9, 1e-6);
    kly_char_fini(&c);
    kly_runtime_destroy(rt);
    base_env_clear();
}


/* The base files (here from $KLY_CHAR_BASE_DIR, none cooked) load on a
 * job: the ticks that need them don't wait, the character shows a
 * stand-in on the same skeleton meanwhile, and the real bake replaces it
 * once the base is in. */
KLY_TEST(runtime_char_base_loads_in_the_background) {
    char root[512];
    rf_line_project(rf_dir("char_async_base", root, sizeof root));
    base_from_env();
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 3, .settings_path = "",
                                                          .agents_synchronous = true });
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity p = start(rt);
    KlyCharacter c;
    gallery_character(1, &c);
    set_character(rt, p, &c);
    uint64_t t0 = kly_time_ns();
    kly_runtime_tick(rt); /* asks for the base: the load starts, a stand-in is made */
    kly_runtime_tick(rt); /* the stand-in is applied */
    double ms = (double)(kly_time_ns() - t0) / 1e6; // determinism: test timing only
    KlyRuntimeCharStats st = kly_runtime_char_stats(rt);
    fprintf(stderr, "    note: two ticks while the base loads: %.1f ms\n", ms);
    KLY_EXPECT(!st.base_loaded);
    KLY_EXPECT_EQ_INT(st.stand_ins, 1);
    KLY_EXPECT_EQ_INT(st.bakes, 0);
    const KlySkinnedMesh *sm = kly_get(ecs, p, KlySkinnedMesh);
    const KlyAnimRig *rig = kly_get(ecs, p, KlyAnimRig);
    KLY_REQUIRE(sm && rig);
    KlyAnimLibrary *lib = kly_runtime_anim_library(rt);
    const KlySkeleton *skel = kly_anim_library_skeleton(lib, rig->skeleton);
    KLY_REQUIRE(skel && kly_anim_library_mesh(lib, sm->mesh));
    KLY_EXPECT_EQ_INT(kly_skeleton_bone_count(skel), kly_char_joint_count());
    /* the stand-in has the character's stature */
    const KlyCharBake *sb = kly_runtime_char_bake(rt, p);
    KLY_REQUIRE(sb != NULL);
    KLY_EXPECT_NEAR(sb->bounds.max.y, c.shape.height, 0.08);
    /* the base arrives without any tick waiting for it */
    double worst = 0;
    for (int i = 0; i < 6000 && kly_runtime_char_stats(rt).bakes == 0; ++i) {
        uint64_t a = kly_time_ns(); // determinism: test timing only
        kly_runtime_tick(rt);
        double d = (double)(kly_time_ns() - a) / 1e6; // determinism: test timing only
        if (kly_runtime_char_stats(rt).base_loading) worst = d > worst ? d : worst;
        kly_thread_sleep_ms(10);
    }
    st = kly_runtime_char_stats(rt);
    fprintf(stderr, "    note: longest tick while loading %.1f ms\n", worst);
    KLY_EXPECT(st.base_loaded && st.bakes == 1 && st.stand_ins == 0);
    KLY_EXPECT(kly_anim_mesh_find_morph(kly_anim_library_mesh(lib, kly_get(ecs, p, KlySkinnedMesh)->mesh), "jawOpen") >= 0);
    base_env_clear();
    kly_char_fini(&c);
    kly_runtime_destroy(rt);
}
/* Without cooked base files the stand-ins switch to real bakes when the
 * background load finishes; a recorded session notes that tick, and
 * replays switch at exactly that tick (one with another load's timing,
 * one without threads), so the animation state matches tick for tick. */
static uint32_t record_switch(const char *root, const char *path, uint64_t *hashes, uint32_t cap, uint32_t *switch_tick) {
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 3, .settings_path = "",
                                                          .agents_synchronous = true });
    KLY_CHECK(rt != NULL);
    KlyEntity p = start(rt);
    KlyCharacter c;
    gallery_character(1, &c);
    set_character(rt, p, &c);
    KLY_CHECK(kly_runtime_record_start(rt, path, KLY_DIGEST_ALL));
    uint32_t n = 0, after = 0;
    *switch_tick = 0;
    while (n < cap && after < 12) {
        kly_runtime_tick(rt);
        hashes[n++] = kly_anim_state_hash(kly_runtime_anim(rt));
        if (kly_runtime_char_stats(rt).bakes) {
            if (!after) *switch_tick = n;
            after++;
        } else {
            kly_thread_sleep_ms(5);
        }
    }
    KLY_CHECK(kly_runtime_record_stop(rt));
    kly_char_fini(&c);
    kly_runtime_destroy(rt);
    return n;
}

KLY_TEST_SLOW(runtime_char_stand_in_switch_replays) {
    char root[512], path[700];
    rf_line_project(rf_dir("char_switch_replay", root, sizeof root));
    base_from_env();
    snprintf(path, sizeof path, "%s/session.krec", root);
    /* ticks recorded at most while the base loads (5 ms apart) */
    enum { CAP = 16000 };
    uint64_t *want = kly_alloc(sizeof(uint64_t) * CAP), *got = kly_alloc(sizeof(uint64_t) * CAP);
    uint32_t switch_tick = 0, n = record_switch(root, path, want, CAP, &switch_tick);
    KLY_REQUIRE(switch_tick > 1 && n > switch_tick);
    uint32_t workers[2] = { 2, KLY_RUNTIME_NO_THREADS };
    for (int run = 0; run < 2; ++run) {
        KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = workers[run], .settings_path = "",
                                                              .agents_synchronous = true });
        KLY_REQUIRE(rt != NULL);
        KlyEntity p = start(rt);
        KlyCharacter c;
        gallery_character(1, &c);
        set_character(rt, p, &c);
        KLY_REQUIRE(kly_runtime_replay_start(rt, path, true));
        uint32_t m = 0, sw = 0, diff = 0;
        while (!kly_runtime_replay_finished(rt) && m < n) {
            kly_runtime_tick(rt);
            got[m] = kly_anim_state_hash(kly_runtime_anim(rt));
            diff += got[m] != want[m];
            m++;
            if (!sw && kly_runtime_char_stats(rt).bakes) sw = m;
        }
        KlyReplayResult res;
        kly_runtime_replay_result(rt, &res);
        fprintf(stderr, "    note: %s replay: stand-ins until tick %u (recorded %u), %u of %u ticks differ\n",
                run ? "unthreaded" : "threaded", sw, switch_tick, diff, m);
        KLY_EXPECT_EQ_INT(sw, switch_tick);
        KLY_EXPECT_EQ_INT(diff, 0);
        KLY_EXPECT(!res.diverged);
        kly_char_fini(&c);
        kly_runtime_destroy(rt);
    }
    kly_free(want);
    kly_free(got);
    base_env_clear();
}

/* ---- on the GPU (lavapipe; skipped without a Vulkan device) ----
 * KLY_TEST_SHOTS=<dir> keeps the frames as PNG. */

#include "kly/char_creator.h"
#include "kly/kgui.h"

#include <stb_image_write.h>

extern const unsigned char kly_test_font_latin[], kly_test_font_latin_end[];

static void png_cb(void *ctx, void *data, int size) { fwrite(data, 1, (size_t)size, (FILE *)ctx); }

static void shot(const char *name, const uint8_t *px, uint32_t w, uint32_t h) {
    const char *dir = getenv("KLY_TEST_SHOTS");
    if (!dir || !dir[0]) return;
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.png", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    stbi_write_png_to_func(png_cb, f, (int)w, (int)h, 4, px, (int)w * 4);
    fclose(f);
}

/* A character entity standing in the player's zone. */
static KlyEntity place(KlyRuntime *rt, KlyEntity player, KlyVec3 pos, float yaw, const KlyCharacter *c) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity e = kly_entity_new(ecs);
    kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), kly_target(ecs, player, KLY_ID(InZone), 0)));
    kly_set(ecs, e, KlyTransform, { pos, kly_quat_axis_angle(kly_v3(0, 1, 0), yaw), { 1, 1, 1 } });
    if (c) set_character(rt, e, c);
    return e;
}

static KlyEntity camera(KlyRuntime *rt, KlyEntity player, const char *name, KlyVec3 pos, KlyQuat rot) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity e = place(rt, player, pos, 0, NULL);
    kly_get_mut(ecs, e, KlyTransform)->rot = rot;
    kly_entity_set_name(ecs, e, name);
    kly_set(ecs, e, KlyCamera, { 50.0f, 0.05f, 500.0f });
    kly_runtime_view_follow_camera(rt, 0, name);
    return e;
}

static uint32_t differing(const uint8_t *px, uint32_t w, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, const uint8_t *ref) {
    uint32_t n = 0;
    for (uint32_t y = y0; y < y1; ++y)
        for (uint32_t x = x0; x < x1; ++x) {
            const uint8_t *p = &px[((size_t)y * w + x) * 4];
            n += abs(p[0] - ref[0]) + abs(p[1] - ref[1]) + abs(p[2] - ref[2]) > 60;
        }
    return n;
}

/* Five characters (presentation, age, tone, build, limb differences and
 * prostheses, accessories) animated mid-clip: the pose clips the creator
 * previews with, on the runtime's GPU skinning path. */
KLY_TEST(runtime_char_lineup_animated_on_the_gpu) {
    char root[512];
    rf_line_project(rf_dir("char_lineup", root, sizeof root));
    install_base(root);
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 3, .settings_path = "", .renderer = true });
    KLY_REQUIRE(rt != NULL);
    KLY_CHECK(kly_runtime_char_base(rt) != NULL); /* (loaded now, not in the background) */
    if (!kly_runtime_renderer(rt)) {
        fprintf(stderr, "    note: no Vulkan device, GPU test skipped\n");
        kly_runtime_destroy(rt);
        return;
    }
    KlyEntity p = start(rt);
    KlyVec3 o = kly_get(kly_runtime_ecs(rt), p, KlyTransform)->pos;
    KlyAnimLibrary *lib = kly_runtime_anim_library(rt);
    for (int k = 0; k < KLY_CHAR_POSE_COUNT; ++k) {
        KlyClip clip;
        kly_char_pose_clip((KlyCharPose)k, &clip);
        kly_anim_library_add_clip(lib, &clip);
        kly_clip_free(&clip);
    }
    KlyEntity ents[GALLERY_COUNT];
    for (int i = 0; i < GALLERY_COUNT; ++i) {
        KlyCharacter c;
        gallery_character(i, &c);
        ents[i] = place(rt, p, kly_v3(o.x + ((float)i - 2.0f) * 0.85f, o.y, o.z - 4.0f), 0, &c);
        KlyAnimPlayer *pl = kly_ensure(kly_runtime_ecs(rt), ents[i], KlyAnimPlayer);
        pl->clip = kly_char_pose_clip_id(i % 2 ? KLY_CHAR_POSE_WAVE : KLY_CHAR_POSE_IDLE);
        pl->speed = 1, pl->playing = true, pl->loop = true, pl->root_bone = -1;
        pl->time = 0.1f * (float)i;
        kly_char_fini(&c);
    }
    camera(rt, p, "lineup_cam", kly_v3(o.x, o.y + 1.0f, o.z + 0.8f), kly_quat_axis_angle(kly_v3(1, 0, 0), -0.04f));
    kly_runtime_run_ticks(rt, 36); /* bakes land at tick 2; 0.6 s into the clips */
    enum { W = 960, H = 540 };
    uint8_t *px = kly_alloc(W * H * 4);
    for (int f = 0; f < 4; ++f) { /* streamed textures become resident */
        kly_runtime_tick(rt);
        kly_runtime_wait_resident(rt); /* captures show what is loaded */
        KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px));
    }
    KLY_EXPECT_EQ_INT(kly_runtime_char_stats(rt).characters, GALLERY_COUNT);
    for (int i = 0; i < GALLERY_COUNT; ++i) KLY_EXPECT(kly_runtime_char_bake(rt, ents[i]) != NULL);
    /* mid-clip: the wavers' left hands are above their shoulders */
    uint32_t nb;
    const KlyMat4 *m = kly_anim_bone_models(kly_runtime_anim(rt), ents[1], &nb);
    KLY_REQUIRE(m && nb >= kly_char_joint_count()); /* and the long hair's strand rig */
    KLY_EXPECT(m[kly_char_joint_find("LeftHand")].m[13] > m[kly_char_joint_find("LeftArm")].m[13]);
    shot("character_lineup_animated", px, W, H);
    uint8_t corner[4] = { px[0], px[1], px[2], 255 };
    uint32_t fg = differing(px, W, 0, H / 8, W, H * 7 / 8, corner);
    fprintf(stderr, "    note: lineup %ux%u, %.1f%% of the frame differs from the sky\n", W, H, 100.0 * fg / (W * H));
    KLY_EXPECT(fg > W * H / 30);
    kly_free(px);
    kly_runtime_destroy(rt);
}

static void creator_events(void *user, const KlyGuiEvent *ev) { kly_char_creator_event((KlyCharCreator *)user, ev); }

/* The in-game creator embedded in the runtime's game UI: the panel over
 * the world, the preview character baked and posed by the runtime, the
 * camera aimed by the creator. */
KLY_TEST(runtime_char_creator_ui_on_the_gpu) {
    char root[512];
    rf_line_project(rf_dir("char_creator_ui", root, sizeof root));
    install_base(root);
    KlyRuntimeFont font = { kly_test_font_latin, (size_t)(kly_test_font_latin_end - kly_test_font_latin), "SourceSans3" };
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 3, .settings_path = "", .ui = true,
                                                           .fonts = &font, .font_count = 1, .renderer = true });
    KLY_REQUIRE(rt != NULL);
    KLY_CHECK(kly_runtime_char_base(rt) != NULL); /* (loaded now, not in the background) */
    if (!kly_runtime_renderer(rt)) {
        fprintf(stderr, "    note: no Vulkan device, GPU test skipped\n");
        kly_runtime_destroy(rt);
        return;
    }
    KlyEntity p = start(rt);
    KlyVec3 o = kly_get(kly_runtime_ecs(rt), p, KlyTransform)->pos;
    KlyCharacter c;
    gallery_character(3, &c);
    KlyEntity man = place(rt, p, kly_v3(o.x, o.y, o.z - 3.0f), 0, NULL);
    KlyEntity cam = camera(rt, p, "creator_cam", kly_v3(o.x, o.y + 1.2f, o.z), kly_quat_identity());
    KlyCharGates g;
    kly_runtime_char_gates(rt, &g);
    KlyCharCreator *cc = kly_char_creator_open(&(KlyCharCreatorDesc){
        .gui = kly_runtime_gui(rt), .initial = &c, .gates = g, .preview_ecs = kly_runtime_ecs(rt), .preview_entity = man,
        .camera_entity = cam, .anim = kly_runtime_anim(rt), .fov_y_deg = 50.0f });
    KLY_REQUIRE(cc != NULL);
    kly_runtime_ui_set_event_handler(rt, creator_events, cc);
    enum { W = 1280, H = 720 };
    uint8_t *px = kly_alloc(W * H * 4);
    for (int f = 0; f < 30; ++f) {
        kly_runtime_tick(rt);
        kly_runtime_ui_update(rt, 1.0f / 60, W, H);
        kly_char_creator_update(cc, 1.0f / 60);
    }
    KLY_EXPECT(kly_runtime_char_bake(rt, man) != NULL);
    /* a few frames: streamed textures become resident */
    for (int f = 0; f < 4; ++f) {
        kly_runtime_wait_resident(rt); /* captures show what is loaded */
        KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px));
    }
    shot("character_creator_ui", px, W, H);
    /* the panel is dark on the left; the character shows in the preview area */
    const uint8_t *panel = &px[((size_t)(H / 2) * W + 20) * 4];
    KLY_EXPECT(panel[0] < 90 && panel[1] < 90 && panel[2] < 100);
    KlyGuiRect pr = kly_gui_rect(kly_runtime_gui(rt), kly_char_creator_node(cc, "cc-preview"));
    const uint8_t *s0 = &px[((size_t)(pr.y + 4) * W + (size_t)(pr.x + 4)) * 4];
    uint8_t sky[4] = { s0[0], s0[1], s0[2], 255 };
    uint32_t fig = differing(px, W, (uint32_t)pr.x, (uint32_t)pr.y, (uint32_t)(pr.x + pr.w), (uint32_t)(pr.y + pr.h), sky);
    fprintf(stderr, "    note: creator %ux%u, %u preview pixels show the character\n", W, H, fig);
    KLY_EXPECT(fig > (uint32_t)(pr.w * pr.h / 40));
    /* the face tab with a smile, closer */
    kly_char_creator_select_tab(cc, 1);
    kly_char_creator_set_expression(cc, KLY_CHAR_EXPR_SMILE);
    kly_char_creator_set_pose(cc, KLY_CHAR_POSE_REST);
    kly_char_creator_orbit(cc, 0.35f, 0.0f, -0.7f);
    for (int f = 0; f < 10; ++f) {
        kly_runtime_tick(rt);
        kly_runtime_ui_update(rt, 1.0f / 60, W, H);
        kly_char_creator_update(cc, 1.0f / 60);
    }
    kly_runtime_wait_resident(rt); /* captures show what is loaded */
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px));
    shot("character_creator_ui_face", px, W, H);
    kly_runtime_ui_set_event_handler(rt, NULL, NULL);
    kly_char_creator_close(cc);
    kly_char_fini(&c);
    kly_free(px);
    kly_runtime_destroy(rt);
}

/* The hair's level of detail: a character far away is drawn without its
 * small locks (tips and lifted ends; the mass still reads as hair), close
 * by with them; they come back only once nearer again than where they went
 * (no flicker). */
KLY_TEST(runtime_char_hair_levels_of_detail) {
    char root[512];
    rf_line_project(rf_dir("char_hair_lod", root, sizeof root));
    install_base(root);
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 3, .settings_path = "", .renderer = true });
    KLY_REQUIRE(rt != NULL);
    KLY_CHECK(kly_runtime_char_base(rt) != NULL); /* (loaded now, not in the background) */
    if (!kly_runtime_renderer(rt)) {
        fprintf(stderr, "    note: no Vulkan device, GPU test skipped\n");
        kly_runtime_destroy(rt);
        return;
    }
    KlyEntity p = start(rt);
    KlyVec3 o = kly_get(kly_runtime_ecs(rt), p, KlyTransform)->pos;
    KlyCharacter c;
    gallery_character(0, &c);
    c.hair.style = KLY_CHAR_HAIR_SHORT;
    KlyEntity e = place(rt, p, kly_v3(o.x, o.y, o.z - 3.0f), 0, &c);
    kly_char_fini(&c);
    KlyEntity cam = camera(rt, p, "lod_cam", kly_v3(o.x, o.y + 1.5f, o.z), kly_quat_identity());
    kly_runtime_run_ticks(rt, 3);
    const KlyCharBake *b = kly_runtime_char_bake(rt, e);
    KLY_REQUIRE(b != NULL);
    KLY_EXPECT(kly_char_bake_find_material(b, "hair.locks") >= 0 && kly_char_bake_find_material(b, "hair.tips") >= 0);
    /* coarser triangles of the mass and locks at levels 1 and 2 */
    uint32_t lod_tris[3] = { 0, 0, 0 };
    int32_t locks = kly_char_bake_find_material(b, "hair.locks");
    for (uint32_t s = 0; s < b->submesh_count; ++s)
        if ((int32_t)b->submeshes[s].material == locks) lod_tris[0] += b->submeshes[s].index_count / 3;
    for (uint32_t i = 0; i < b->lod_submesh_count; ++i)
        if ((int32_t)b->lod_submeshes[i].submesh.material == locks) lod_tris[b->lod_submeshes[i].level] += b->lod_submeshes[i].submesh.index_count / 3;
    fprintf(stderr, "    note: short hair's mass and locks: %u / %u / %u triangles at levels 0 / 1 / 2\n", lod_tris[0], lod_tris[1], lod_tris[2]);
    KLY_EXPECT(lod_tris[1] > 0 && lod_tris[1] < lod_tris[0] * 6 / 10 && lod_tris[2] > 0 && lod_tris[2] < lod_tris[1]);
    enum { W = 160, H = 90 };
    uint8_t *px = kly_alloc(W * H * 4);
    /* the camera 3, 40, 13, 8 and then 4 m away (a 50 degree view: the head
     * covers 5% of it about 5.4 m away and 2% about 13.4 m away, coming
     * back below 4.7 and 11.7 m) */
    static const float dist[5] = { 3.0f, 40.0f, 13.0f, 8.0f, 4.0f };
    static const uint32_t far[5] = { 0, 1, 1, 1, 0 }, farthest[5] = { 0, 1, 1, 0, 0 };
    for (int k = 0; k < 5; ++k) {
        kly_get_mut(kly_runtime_ecs(rt), cam, KlyTransform)->pos = kly_v3(o.x, o.y + 1.5f, o.z - 3.0f + dist[k]);
        kly_runtime_tick(rt);
        kly_runtime_wait_resident(rt);
        KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px));
        KlyRuntimeRenderStats st = kly_runtime_render_stats(rt);
        KLY_EXPECT_EQ_INT(st.skinned, 1);
        KLY_EXPECT_EQ_INT(st.skinned_far, far[k]);
        KLY_EXPECT_EQ_INT(st.skinned_farthest, farthest[k]);
    }
    kly_free(px);
    kly_runtime_destroy(rt);
}

/* A first-person view's own body: hidden by default, its shadow only,
 * headless (fewer triangles, the head and what rides on it gone), or both. */
KLY_TEST(runtime_char_first_person_body_on_the_gpu) {
    char root[512];
    rf_line_project(rf_dir("char_fp", root, sizeof root));
    install_base(root);
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 3, .settings_path = "", .renderer = true });
    KLY_REQUIRE(rt != NULL);
    KLY_CHECK(kly_runtime_char_base(rt) != NULL); /* (loaded now, not in the background) */
    if (!kly_runtime_renderer(rt)) {
        fprintf(stderr, "    note: no Vulkan device, GPU test skipped\n");
        kly_runtime_destroy(rt);
        return;
    }
    KlyEntity p = start(rt); /* view 0 follows the player: the eye is in it */
    KlyCharacter c;
    gallery_character(0, &c);
    c.accessories.glasses = KLY_CHAR_GLASSES_ROUND;
    set_character(rt, p, &c);
    kly_runtime_run_ticks(rt, 3);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    const KlySkinnedMesh *sm = kly_get(ecs, p, KlySkinnedMesh);
    KLY_REQUIRE(sm != NULL);
    uint32_t full = kly_anim_mesh_geometry(kly_anim_library_mesh(kly_runtime_anim_library(rt), sm->mesh)).index_count / 3;
    enum { W = 320, H = 180 };
    uint8_t *px = kly_alloc(W * H * 4);
    static const uint32_t modes[4] = { 0, KLY_VIEW_BODY_SHADOW, KLY_VIEW_BODY_HEADLESS, KLY_VIEW_BODY_HEADLESS | KLY_VIEW_BODY_SHADOW };
    KlyRuntimeRenderStats st[4];
    for (int m = 0; m < 4; ++m) {
        kly_runtime_view_set_body(rt, 0, modes[m]);
        KLY_EXPECT_EQ_INT(kly_runtime_view_body(rt, 0), modes[m]);
        kly_runtime_tick(rt);
        kly_runtime_wait_resident(rt); /* captures show what is loaded */
        KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px));
        st[m] = kly_runtime_render_stats(rt);
    }
    KLY_EXPECT(st[0].skinned == 0 && st[0].own_shadow == 0 && st[0].own_headless == 0);
    KLY_EXPECT(st[1].skinned == 1 && st[1].own_shadow == 1 && st[1].own_headless == 0);
    KLY_EXPECT(st[2].skinned == 1 && st[2].own_shadow == 0 && st[2].own_headless == 1);
    KLY_EXPECT(st[3].skinned == 1 && st[3].own_shadow == 1 && st[3].own_headless == 1);
    fprintf(stderr, "    note: own body %u triangles, headless %u\n", full, st[2].own_headless_triangles);
    KLY_EXPECT(st[2].own_headless_triangles < full * 9 / 10 && st[2].own_headless_triangles > full / 2);
    /* long hair: the strand segments hanging past the shoulders stay in the
     * headless body (by segment, not by their root under the head) */
    KlyCharacter c2;
    kly_char_init(&c2);
    kly_char_copy(&c2, &c);
    /* against the same body bald (a coily style's locks spring on guides
     * that may hang behind the neck too) */
    c2.hair.style = KLY_CHAR_HAIR_BALD;
    set_character(rt, p, &c2);
    kly_runtime_run_ticks(rt, 3);
    kly_runtime_wait_resident(rt);
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px));
    st[3] = kly_runtime_render_stats(rt);
    c2.hair.style = KLY_CHAR_HAIR_LONG;
    c2.hair.length = 1.0f;
    set_character(rt, p, &c2);
    kly_runtime_run_ticks(rt, 3);
    kly_runtime_wait_resident(rt);
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px));
    KlyRuntimeRenderStats sl = kly_runtime_render_stats(rt);
    const KlyCharBake *lb = kly_runtime_char_bake(rt, p);
    KLY_REQUIRE(lb != NULL);
    int32_t hair = kly_char_bake_find_material(lb, "hair.hanging");
    float neck_y = lb->joints_desc[kly_char_joint_find("Neck")].position.y;
    uint32_t low_hair = 0, hair_tris = 0;
    for (uint32_t k = 0; k < lb->submesh_count; ++k) {
        if ((int32_t)lb->submeshes[k].material != hair) continue;
        for (uint32_t i = lb->submeshes[k].first_index; i + 2 < lb->submeshes[k].first_index + lb->submeshes[k].index_count; i += 3) {
            hair_tris++;
            bool low = true;
            for (int q = 0; q < 3; ++q) low = low && lb->positions[lb->indices[i + q]].y < neck_y - 0.08f;
            low_hair += low;
        }
    }
    fprintf(stderr, "    note: long hair: %u hair triangles, %u well below the neck; headless body %u -> %u triangles\n", hair_tris,
            low_hair, st[3].own_headless_triangles, sl.own_headless_triangles);
    KLY_EXPECT(hair >= 0 && low_hair > 100);
    KLY_EXPECT(sl.own_headless_triangles >= st[3].own_headless_triangles + low_hair);
    /* the hanging bones are judged by the simulated pose every frame: hair
     * hanging up over the head (the body upside down: it falls towards the
     * model's +Y and stays there while the body is turned) hides, falling
     * back past the shoulders it shows again */
    KLY_EXPECT(sl.own_headless_hanging > 0 && sl.own_headless_hanging_shown > 0);
    KLY_EXPECT(sl.own_headless_hanging_shown < sl.own_headless_hanging);
    KlyTransform keep = *kly_get(ecs, p, KlyTransform);
    KlyTransform flip = keep;
    flip.rot = kly_quat_mul(kly_quat_axis_angle(kly_v3(1, 0, 0), 3.14159265f), keep.rot);
    *kly_get_mut(ecs, p, KlyTransform) = flip;
    kly_runtime_run_ticks(rt, 90);
    *kly_get_mut(ecs, p, KlyTransform) = keep;
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px));
    KlyRuntimeRenderStats up = kly_runtime_render_stats(rt);
    kly_runtime_run_ticks(rt, 180);
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px));
    KlyRuntimeRenderStats down = kly_runtime_render_stats(rt);
    fprintf(stderr, "    note: hanging bones %u: shown at rest %u, blown up %u, fallen again %u\n", sl.own_headless_hanging,
            sl.own_headless_hanging_shown, up.own_headless_hanging_shown, down.own_headless_hanging_shown);
    KLY_EXPECT(up.own_headless_hanging_shown < sl.own_headless_hanging_shown);
    KLY_EXPECT(down.own_headless_hanging_shown > up.own_headless_hanging_shown);
    kly_char_fini(&c2);
    /* the setting survives clearing the view */
    kly_runtime_view_clear(rt, 0);
    KLY_EXPECT_EQ_INT(kly_runtime_view_body(rt, 0), modes[3]);
    kly_free(px);
    kly_char_fini(&c);
    kly_runtime_destroy(rt);
}

/* An expression set from game code (kly_runtime_char_set_expression,
 * kly_set_expression in scripts): the named shape at its weight on the
 * entity's mesh until set again, NaN hands it back; unknown names and
 * entities without a character refused. The creator's preview events
 * (KLY_GAME_UI_CHARACTER_PREVIEW) play a pose and an expression on the
 * entity and give its own back at the end. The same bits whatever the
 * thread count. */
static float morph_now(KlyRuntime *rt, KlyEntity e, const char *name) {
    KlyAnim *anim = kly_runtime_anim(rt);
    kly_anim_present(anim, 1.0f);
    const KlySkinnedMesh *sm = kly_get(kly_runtime_ecs(rt), e, KlySkinnedMesh);
    const KlyAnimMesh *mesh = sm ? kly_anim_library_mesh(kly_runtime_anim_library(rt), sm->mesh) : NULL;
    int32_t m = mesh ? kly_anim_mesh_find_morph(mesh, name) : -1;
    uint32_t n = 0;
    const float *w = kly_anim_morphs_of(anim, e, &n);
    return m >= 0 && w && (uint32_t)m < n ? w[m] : NAN;
}

KLY_TEST(runtime_char_expressions_from_game_code) {
    char root[512];
    rf_line_project(rf_dir("char_expr", root, sizeof root));
    uint64_t hashes[2] = { 0, 0 };
    uint32_t workers[2] = { KLY_RUNTIME_NO_THREADS, 3 };
    for (int run = 0; run < 2; ++run) {
        KlyRuntime *rt = runtime_at(root, workers[run], false);
        KLY_REQUIRE(rt != NULL);
        KlyEcs *ecs = kly_runtime_ecs(rt);
        KlyEntity p = start(rt);
        KlyCharacter c;
        gallery_character(1, &c);
        set_character(rt, p, &c);
        kly_runtime_run_ticks(rt, 2);
        KLY_REQUIRE(kly_get(ecs, p, KlySkinnedMesh) != NULL);
        const KlyGameApi *g = kly_runtime_game_api(rt);
        KLY_EXPECT(!g->char_set_expression(rt, p, "noSuchShape", 1.0f));
        KlyEntity bare = kly_entity_new(ecs);
        KLY_EXPECT(!g->char_set_expression(rt, bare, "jawOpen", 1.0f));
        KLY_EXPECT(g->char_set_expression(rt, p, "jawOpen", 0.7f));
        kly_runtime_tick(rt);
        KLY_EXPECT_NEAR(morph_now(rt, p, "jawOpen"), 0.7f, 1e-5);
        KLY_EXPECT(g->char_set_expression(rt, p, "jawOpen", 3.0f)); /* clamped */
        kly_runtime_tick(rt);
        KLY_EXPECT_NEAR(morph_now(rt, p, "jawOpen"), 1.0f, 1e-5);
        KLY_EXPECT(g->char_set_expression(rt, p, "jawOpen", NAN));
        kly_runtime_tick(rt);
        KLY_EXPECT(morph_now(rt, p, "jawOpen") < 0.05f);
        /* the creator's preview: the smile (expression 1) at the wave (pose 2) */
        char id[24];
        snprintf(id, sizeof id, "%016llx", (unsigned long long)kly_entity_guid(ecs, p));
        KlyStrBuf text = { 0 };
        KlyCharacter look;
        kly_char_init(&look);
        kly_char_copy(&look, &c);
        look.shape.height = 1.5f;
        kly_char_write_kdl(&look, &text);
        bool had_player = kly_get(ecs, p, KlyAnimPlayer) != NULL;
        kly_runtime_ui_push_event(rt, KLY_GAME_UI_CHARACTER_PREVIEW, id, "character.preview", (float)(KLY_CHAR_EXPR_SMILE * 8 + KLY_CHAR_POSE_WAVE),
                                  kly_sb_cstr(&text));
        kly_runtime_run_ticks(rt, 3);
        KLY_EXPECT_NEAR(kly_get(ecs, p, KlyCharacter)->shape.height, 1.5f, 1e-5);
        const KlyAnimPlayer *ap = kly_get(ecs, p, KlyAnimPlayer);
        KLY_REQUIRE(ap != NULL);
        KLY_EXPECT(ap->clip == kly_char_pose_clip_id(KLY_CHAR_POSE_WAVE) && ap->playing);
        KLY_EXPECT(morph_now(rt, p, "mouthSmileLeft") > 0.3f);
        /* the end: its own animation and expressions back (the look stays: Done) */
        kly_runtime_ui_push_event(rt, KLY_GAME_UI_CHARACTER_PREVIEW, id, "character.preview.end", -1.0f, "");
        kly_runtime_run_ticks(rt, 2);
        KLY_EXPECT((kly_get(ecs, p, KlyAnimPlayer) != NULL) == had_player);
        KLY_EXPECT(morph_now(rt, p, "mouthSmileLeft") < 0.05f);
        KLY_EXPECT_NEAR(kly_get(ecs, p, KlyCharacter)->shape.height, 1.5f, 1e-5);
        kly_sb_free(&text);
        kly_char_fini(&look);
        KlyStateDigest d = { 0 };
        kly_runtime_digest(rt, KLY_DIGEST_PORTABLE | KLY_DIGEST_PHYSICS, &d);
        hashes[run] = kly_hash_combine(d.hash, kly_anim_state_hash(kly_runtime_anim(rt)));
        kly_digest_free(&d);
        kly_char_fini(&c);
        kly_runtime_destroy(rt);
    }
    KLY_EXPECT(hashes[0] == hashes[1]);
}

/* The project's underwear option: bodies without anatomy wear the
 * underwear (briefs, and the top where the character asks for it) under
 * their clothes in the runtime as in the editor. */
KLY_TEST(runtime_char_project_underwear) {
    char root[512];
    rf_line_project(rf_dir("char_underwear", root, sizeof root));
    for (int on = 0; on < 2; ++on) {
        KlyProject *proj = kly_project_create(&(KlyProjectDesc){ .name = "Line" });
        KlyStrBuf text = { 0 };
        char path[700];
        snprintf(path, sizeof path, "%s/project.kproj", root);
        size_t n;
        char *src = kly_fs_read(path, &n);
        KLY_REQUIRE(src && kly_project_read_kproj(proj, (KlyStr){ src, n }, "project.kproj", NULL));
        kly_free(src);
        kly_project_set_content(proj, (KlyProjectContent){ .underwear = on != 0 });
        kly_project_write_kproj(proj, &text);
        kly_fs_write(path, text.data, text.len);
        kly_sb_free(&text);
        kly_project_destroy(proj);
        KlyRuntime *rt = runtime_at(root, 2, false);
        KLY_REQUIRE(rt != NULL);
        KlyCharGates gt;
        KLY_EXPECT(kly_runtime_char_gates(rt, &gt));
        KLY_EXPECT_EQ_INT(gt.cover, on ? KLY_CHAR_COVER_UNDERWEAR : KLY_CHAR_COVER_SMOOTH);
        KlyEntity p = start(rt);
        KlyCharacter c;
        kly_char_init(&c);
        c.cover_top = true;
        set_character(rt, p, &c);
        kly_runtime_run_ticks(rt, 2);
        const KlyCharBake *b = kly_runtime_char_bake(rt, p);
        KLY_REQUIRE(b != NULL);
        KLY_EXPECT((kly_char_bake_find_material(b, "garment.briefs") >= 0) == (on != 0));
        KLY_EXPECT((kly_char_bake_find_material(b, "garment.top") >= 0) == (on != 0));
        kly_char_fini(&c);
        kly_runtime_destroy(rt);
    }
}
