/* The ECS layer: playback on simulation time, looping and events, root
 * motion, channels written through reflection, presentation interpolation,
 * palettes, ragdoll access, determinism across thread counts, and a
 * sampling benchmark (1000 characters x 60 bones). */
#include "kly_test.h"
#include "kly/anim.h"
#include "kly/anim_graph.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/thread.h"

#include <math.h>
#include <stdio.h>

#define PI 3.14159265358979f

#define LAMP_FIELDS(F)                     \
    F(KlyVec3, color, KLY_COLOR)           \
    F(float, intensity, KLY_NONE)          \
    F(int32_t, mode, KLY_NONE)
KLY_COMPONENT(TestLamp, LAMP_FIELDS)
KLY_COMPONENT_IMPL(TestLamp, LAMP_FIELDS)

static KlySkeleton *chain_skeleton(uint32_t n) {
    KlyBoneDesc b[64];
    char names[64][16];
    for (uint32_t i = 0; i < n; i++) {
        snprintf(names[i], sizeof names[i], "b%u", i);
        b[i] = (KlyBoneDesc){ names[i], (int32_t)i - 1, { { 0, i ? 0.2f : 0.0f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 };
    }
    return kly_skeleton_create(b, n);
}

static void linear(KlyFCurve *c, float t0, float v0, float t1, float v1) {
    kly_fcurve_insert(c, kly_keyframe_interp(t0, v0, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    kly_fcurve_insert(c, kly_keyframe_interp(t1, v1, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
}

/* 1 s clip: root walks +Z 1 m, b1 bends, lamp colour and mode, child
 * entity "Lamp" moves, visibility toggles, events at 0.25 and 0.75. */
static void build_clip(KlyClip *c) {
    kly_clip_init(c, "walk");
    c->guid = 0xc11;
    c->start = 0, c->end = 1;
    linear(&kly_clip_channel(c, "bone:b0.loc", 2)->curve, 0, 0, 1, 1);
    linear(&kly_clip_channel(c, "bone:b1.euler", 0)->curve, 0, 0, 1, PI / 2);
    linear(&kly_clip_channel(c, "TestLamp.color", 1)->curve, 0, 0, 1, 1);
    KlyChannel *mode = kly_clip_channel(c, "TestLamp.mode", 0);
    mode->curve.flags |= KLY_FCURVE_DISCRETE;
    linear(&mode->curve, 0, 0, 1, 4);
    linear(&kly_clip_channel(c, "Lamp:loc", 0)->curve, 0, 0, 1, 2);
    KlyChannel *vis = kly_clip_channel(c, "visible", 0);
    kly_fcurve_insert(&vis->curve, kly_keyframe_interp(0, 1, KLY_INTERP_CONSTANT, KLY_EASE_AUTO));
    kly_fcurve_insert(&vis->curve, kly_keyframe_interp(0.5f, 0, KLY_INTERP_CONSTANT, KLY_EASE_AUTO));
    kly_clip_add_event(c, 0.25f, "step_l", NULL, 1);
    kly_clip_add_event(c, 0.75f, "step_r", "right", 2);
}

typedef struct World {
    KlyEcs *ecs;
    KlyJobSystem *jobs;
    KlyAnimLibrary *lib;
    KlyAnim *anim;
} World;

static void world_init(World *w, uint32_t workers) {
    memset(w, 0, sizeof *w);
    w->jobs = workers ? kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = workers }) : NULL;
    w->ecs = kly_ecs_create(&(KlyEcsDesc){ .jobs = w->jobs });
    kly_register(w->ecs, TestLamp);
    w->lib = kly_anim_library_create();
    kly_anim_library_add_skeleton(w->lib, 0x5e1, chain_skeleton(4));
    KlyClip c;
    build_clip(&c);
    kly_anim_library_add_clip(w->lib, &c);
    kly_clip_free(&c);
    w->anim = kly_anim_create(&(KlyAnimDesc){ .ecs = w->ecs, .jobs = w->jobs, .library = w->lib, .grain = 8 });
}

static void world_free(World *w) {
    kly_anim_destroy(w->anim);
    kly_ecs_destroy(w->ecs);
    kly_anim_library_destroy(w->lib);
    if (w->jobs) kly_jobs_destroy(w->jobs);
}

static KlyEntity spawn(World *w, uint32_t i, bool root_motion) {
    KlyEntity e = kly_entity_new(w->ecs);
    kly_entity_set_guid(w->ecs, e, 0x1000 + i);
    kly_set(w->ecs, e, KlyTransform, { { (float)i, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } });
    kly_set(w->ecs, e, KlyAnimRig, { 0x5e1, 0 });
    KlyAnimPlayer *p = kly_ensure(w->ecs, e, KlyAnimPlayer);
    p->clip = 0xc11;
    p->speed = 1.0f + 0.01f * (float)(i % 7);
    p->time = 0.013f * (float)(i % 11);
    p->root_motion = root_motion ? KLY_ROOT_MOTION_XZ : 0;
    kly_set(w->ecs, e, TestLamp, { { 0.5f, 0.5f, 0.5f }, 3.0f, 0 });
    KlyEntity child = kly_entity_new(w->ecs);
    kly_entity_set_name(w->ecs, child, "Lamp");
    kly_add_id(w->ecs, child, kly_pair(ChildOf__kly_type, e));
    kly_set(w->ecs, child, KlyTransform, { { 0, 1, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } });
    return e;
}

KLY_TEST(anim_ecs_player_channels_events) {
    World w;
    world_init(&w, 0);
    KlyEntity e = kly_entity_new(w.ecs);
    kly_set(w.ecs, e, KlyTransform, { { 0, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } });
    kly_set(w.ecs, e, KlyAnimRig, { 0x5e1, 0 });
    kly_set(w.ecs, e, TestLamp, { { 0.5f, 0.5f, 0.5f }, 3.0f, 0 });
    KlyAnimPlayer *p = kly_ensure(w.ecs, e, KlyAnimPlayer);
    KLY_EXPECT_NEAR(p->speed, 1.0, 0); /* constructor defaults */
    KLY_EXPECT(p->playing && p->loop);
    p->clip = 0xc11;
    p->root_motion = KLY_ROOT_MOTION_XZ;
    KlyEntity child = kly_entity_new(w.ecs);
    kly_entity_set_name(w.ecs, child, "Lamp");
    kly_add_id(w.ecs, child, kly_pair(ChildOf__kly_type, e));
    kly_set(w.ecs, child, KlyTransform, { { 0, 1, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } });

    const float dt = 1.0f / 60.0f;
    uint32_t step_l = 0, step_r = 0;
    for (int i = 0; i < 30; i++) {
        kly_ecs_progress(w.ecs, dt); /* Anim.tick runs in PreUpdate */
        uint32_t n;
        const KlyAnimEvent *ev = kly_anim_events(w.anim, &n);
        for (uint32_t k = 0; k < n; k++) {
            KLY_EXPECT(ev[k].entity == e);
            if (strcmp(ev[k].name, "step_l") == 0) step_l++;
            if (strcmp(ev[k].name, "step_r") == 0) {
                step_r++;
                KLY_EXPECT_STR(ev[k].payload, "right");
            }
        }
    }
    p = kly_get_mut(w.ecs, e, KlyAnimPlayer);
    KLY_EXPECT_NEAR(p->time, 0.5, 1e-5);
    KLY_EXPECT_EQ_INT(step_l, 1);
    KLY_EXPECT_EQ_INT(step_r, 0);
    /* channels written into the ECS */
    const TestLamp *lamp = kly_get(w.ecs, e, TestLamp);
    KLY_EXPECT_NEAR(lamp->color.y, 0.5, 1e-5);
    KLY_EXPECT_NEAR(lamp->color.x, 0.5, 0);   /* unanimated: kept */
    KLY_EXPECT_NEAR(lamp->intensity, 3.0, 0);
    KLY_EXPECT_EQ_INT(lamp->mode, 2);         /* discrete: round(2.0) */
    KLY_EXPECT_NEAR(kly_get(w.ecs, child, KlyTransform)->pos.x, 1.0, 1e-5);
    KLY_EXPECT_NEAR(kly_get(w.ecs, child, KlyTransform)->pos.y, 1.0, 0); /* kept */
    KLY_EXPECT(!kly_get(w.ecs, e, KlyVisibility)->visible);
    /* root motion moved the entity half a metre; the pose stays in place */
    KLY_EXPECT_NEAR(kly_get(w.ecs, e, KlyTransform)->pos.z, 0.5, 1e-5);
    KLY_EXPECT_NEAR(kly_anim_pose(w.anim, e)->local[0].pos.z, 0.0, 1e-6);
    /* bone 1 bent 45 degrees: bone 2's head swings about +X */
    KlyMat4 m;
    KLY_REQUIRE(kly_anim_bone_model(w.anim, e, 2, &m));
    KLY_EXPECT_NEAR(m.m[13], 0.2 + 0.2 * cos(PI / 4), 1e-5);
    KLY_EXPECT_NEAR(m.m[14], 0.2 * sin(PI / 4), 1e-5);

    /* looping: after 40 more ticks (0.5 + 0.667 = 1.167 -> 0.167, 1 loop) */
    for (int i = 0; i < 40; i++) {
        kly_ecs_progress(w.ecs, dt);
        uint32_t n;
        const KlyAnimEvent *ev = kly_anim_events(w.anim, &n);
        for (uint32_t k = 0; k < n; k++) step_r += strcmp(ev[k].name, "step_r") == 0;
    }
    p = kly_get_mut(w.ecs, e, KlyAnimPlayer);
    KLY_EXPECT_EQ_INT(p->loops, 1);
    KLY_EXPECT_NEAR(p->time, 70.0 / 60.0 - 1.0, 1e-4);
    KLY_EXPECT_EQ_INT(step_r, 1);
    /* root motion across the wrap: 1 m per second of playback */
    KLY_EXPECT_NEAR(kly_get(w.ecs, e, KlyTransform)->pos.z, 70.0 / 60.0, 1e-4);

    /* non-looping clamps and finishes */
    p->loop = false;
    for (int i = 0; i < 60; i++) kly_ecs_progress(w.ecs, dt);
    p = kly_get_mut(w.ecs, e, KlyAnimPlayer);
    KLY_EXPECT(p->finished);
    KLY_EXPECT_NEAR(p->time, 1.0, 0);
    world_free(&w);
}

KLY_TEST(anim_ecs_presentation_and_palette) {
    World w;
    world_init(&w, 0);
    KlyEntity e = spawn(&w, 0, false);
    kly_get_mut(w.ecs, e, KlyAnimPlayer)->time = 0.0f;
    /* a rigid-free mesh skinned to b1 and b2 */
    static const KlyVec3 pos[3] = { { 0, 0.2f, 0 }, { 0, 0.4f, 0 }, { 0.1f, 0.4f, 0 } };
    static const uint32_t idx[3] = { 0, 1, 2 };
    static const KlyVertexSkin sk[3] = { { { 0, 0, 0, 0 }, { 1, 0, 0, 0 } }, { { 1, 0, 0, 0 }, { 1, 0, 0, 0 } }, { { 1, 0, 0, 0 }, { 1, 0, 0, 0 } } };
    static const char *jn[2] = { "b1", "b2" };
    KlyAnimMeshDesc md = { 0 };
    md.id = 0x3e5;
    md.geometry = (KlyMeshData){ .positions = pos, .normals = NULL, .uvs = NULL, .tangents = NULL, .vertex_count = 3, .indices = idx, .index_count = 3, .submeshes = NULL, .submesh_count = 0 };
    md.skin = sk;
    md.joints = (KlySkinDesc){ 2, jn, NULL };
    kly_anim_library_add_mesh(w.lib, md.id, kly_anim_mesh_create(&md));
    kly_set(w.ecs, e, KlySkinnedMesh, { 0x3e5, 0, false });
    const float dt = 1.0f / 60.0f;
    for (int i = 0; i < 2; i++) kly_ecs_progress(w.ecs, dt);
    /* present halfway between tick 1 (t = 1/60) and tick 2 (t = 2/60) */
    kly_anim_present(w.anim, 0.5f);
    uint32_t n;
    const KlyMat4 *pm = kly_anim_present_models(w.anim, e, &n);
    KLY_REQUIRE(pm && n == 4);
    float angle = PI / 2 * 1.5f / 60.0f; /* b1 euler x at t = 1.5/60 */
    float rootz = 1.5f / 60.0f; /* b0 walks 1 m/s (no root motion extraction here) */
    KLY_EXPECT_NEAR(pm[2].m[14], rootz + 0.2 * sin(angle), 1e-5);
    /* palette: present model * inverse rest; deforms the third vertex */
    const KlyMat4 *pal = kly_anim_palette_of(w.anim, e, &n);
    KLY_REQUIRE(pal && n == 2);
    KlyVec3 out[3];
    kly_anim_deform(kly_anim_library_mesh(w.lib, 0x3e5), NULL, pal, KLY_SKINNING_LINEAR, &(KlyDeformOut){ out, NULL, NULL });
    KLY_EXPECT(kly_v3_near(out[1], kly_v3(0, 0.2f + 0.2f * cosf(angle), rootz + 0.2f * sinf(angle)), 1e-5f));

    /* ragdoll: driven rigs keep what physics writes */
    kly_anim_set_driven(w.anim, e, true);
    KlyMat4 m = kly_mat4_translate(kly_v3(5, 6, 7));
    KLY_EXPECT(kly_anim_set_bone_model(w.anim, e, 3, m));
    kly_ecs_progress(w.ecs, dt);
    KlyMat4 got;
    KLY_EXPECT(kly_anim_bone_model(w.anim, e, 3, &got));
    KLY_EXPECT(kly_mat4_near(got, m, 1e-5f));
    /* morph override by name */
    KLY_EXPECT(kly_anim_set_morph(w.anim, e, "blink", 0.25f));
    kly_anim_set_driven(w.anim, e, false);
    kly_ecs_progress(w.ecs, dt);
    const KlyRig *rig = kly_anim_rig(w.anim, e);
    int32_t bi = kly_rig_find_morph(rig, "blink");
    KLY_REQUIRE(bi >= 0);
    KLY_EXPECT_NEAR(kly_anim_pose(w.anim, e)->morphs[bi], 0.25, 0);
    world_free(&w);
}

static void run_hashes(uint32_t workers, uint64_t *hashes, uint32_t ticks) {
    World w;
    world_init(&w, workers);
    for (uint32_t i = 0; i < 200; i++) spawn(&w, i, i % 3 == 0);
    for (uint32_t t = 0; t < ticks; t++) {
        kly_ecs_progress(w.ecs, 1.0f / 60.0f);
        hashes[t] = kly_hash_combine(kly_anim_state_hash(w.anim), kly_ecs_state_hash(w.ecs));
    }
    world_free(&w);
}

KLY_TEST(anim_ecs_determinism_across_threads) {
    enum { TICKS = 90 };
    uint64_t h0[TICKS], h1[TICKS], h4[TICKS];
    run_hashes(0, h0, TICKS);
    run_hashes(1, h1, TICKS);
    run_hashes(4, h4, TICKS);
    for (int t = 0; t < TICKS; t++) {
        KLY_EXPECT_EQ_U64(h0[t], h1[t]);
        KLY_EXPECT_EQ_U64(h0[t], h4[t]);
    }
    KLY_EXPECT(h0[0] != h0[1]);
}

/* 1000 characters x 60 bones, every bone with a bezier rotation (4
 * channels) and the root with a location: sampling + model space per tick. */
KLY_TEST(anim_ecs_benchmark_sampling) {
    enum { CHARS = 1000, BONES = 60, TICKS = 20 };
    KlyJobSystem *jobs = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 0 });
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ .jobs = jobs });
    KlyAnimLibrary *lib = kly_anim_library_create();
    kly_anim_library_add_skeleton(lib, 1, chain_skeleton(BONES));
    KlyClip c;
    kly_clip_init(&c, "idle");
    c.guid = 2;
    c.end = 2.0f;
    char path[64];
    for (uint32_t b = 0; b < BONES; b++) {
        snprintf(path, sizeof path, "bone:b%u.rot", b);
        for (uint32_t k = 0; k < 4; k++) {
            KlyChannel *ch = kly_clip_channel(&c, path, k);
            for (int key = 0; key <= 30; key++) {
                float t = (float)key / 15.0f;
                float v = k == 3 ? 1.0f : 0.1f * sinf(t * 3.0f + (float)b + (float)k);
                kly_fcurve_push(&ch->curve, kly_keyframe(t, v));
            }
            kly_fcurve_finish(&ch->curve);
        }
    }
    linear(&kly_clip_channel(&c, "bone:b0.loc", 0)->curve, 0, 0, 2, 1);
    kly_anim_library_add_clip(lib, &c);
    kly_clip_free(&c);
    KlyAnim *anim = kly_anim_create(&(KlyAnimDesc){ .ecs = ecs, .jobs = jobs, .library = lib, .grain = 16, .no_system = true });
    for (uint32_t i = 0; i < CHARS; i++) {
        KlyEntity e = kly_entity_new(ecs);
        kly_set(ecs, e, KlyAnimRig, { 1, 0 });
        KlyAnimPlayer *p = kly_ensure(ecs, e, KlyAnimPlayer);
        p->clip = 2;
        p->time = (float)(i % 100) * 0.019f;
    }
    kly_anim_tick(anim, 1.0f / 60.0f); /* bind */
    /* the fastest of several ticks: the machine may be shared */
    double tick_ms = 1e9, present_ms = 1e9;
    for (int t = 0; t < TICKS; t++) {
        uint64_t t0 = kly_time_ns();
        kly_anim_tick(anim, 1.0f / 60.0f);
        uint64_t t1 = kly_time_ns();
        kly_anim_present(anim, 0.5f);
        uint64_t t2 = kly_time_ns();
        tick_ms = fmin(tick_ms, (double)(t1 - t0) / 1e6);
        present_ms = fmin(present_ms, (double)(t2 - t1) / 1e6);
    }
    printf("anim bench: %d characters x %d bones (%d curves each), %u workers: tick %.3f ms, present %.3f ms\n",
           CHARS, BONES, BONES * 4 + 1, kly_jobs_worker_count(jobs), tick_ms, present_ms);
    fflush(stdout);
    KLY_EXPECT_EQ_INT(kly_anim_rig_count(anim), CHARS);
    kly_anim_destroy(anim);
    kly_ecs_destroy(ecs);
    kly_anim_library_destroy(lib);
    kly_jobs_destroy(jobs);
}

/* ---- rig setups: from .kanim, follow-path splines, entity driver inputs, captures ---- */

#include "kly/fs.h"

KLY_TEST(anim_ecs_rig_setup_from_kanim_resolves_skeleton) {
    char dir[512], path[600];
    snprintf(dir, sizeof dir, "%s/anim_rig_setup", kly_test_tmpdir());
    kly_fs_mkdirs(dir);
    snprintf(path, sizeof path, "%s/arm.kanim", dir);
    const char *text = "rig id=0x5e7 skeleton=0x777 {\n"
                       "    constraint \"limit_location\" owner=\"b1\" use_max=\"y\" { max 0.0 0.1 0.0; }\n"
                       "}\n";
    KLY_REQUIRE(kly_fs_write(path, text, strlen(text)));
    KlyAnimLibrary *lib = kly_anim_library_create();
    KLY_EXPECT_EQ_INT(kly_anim_library_load_dir(lib, dir), 1);
    KLY_EXPECT(kly_anim_library_setup(lib, 0x5e7) == NULL); /* waits for its skeleton */
    kly_anim_library_add_skeleton(lib, 0x777, chain_skeleton(3));
    const KlyRigSetup *st = kly_anim_library_setup(lib, 0x5e7);
    KLY_REQUIRE(st != NULL);
    KLY_EXPECT_EQ_INT(st->constraints.len, 1);
    KLY_EXPECT_EQ_INT(st->constraints.data[0].owner, 1);
    /* a re-imported skeleton (bones in another order) re-resolves the names */
    KlyBoneDesc b[3] = { { "b0", -1, { { 0, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
                         { "extra", 0, { { 0, 0.2f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
                         { "b1", 0, { { 0, 0.2f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 } };
    kly_anim_library_add_skeleton(lib, 0x777, kly_skeleton_create(b, 3));
    st = kly_anim_library_setup(lib, 0x5e7);
    KLY_REQUIRE(st != NULL);
    KLY_EXPECT_EQ_INT(st->constraints.data[0].owner, 2);
    kly_anim_library_destroy(lib);
}

KLY_TEST(anim_ecs_follow_path_constraint_and_entity_drivers) {
    World w;
    world_init(&w, 0);
    /* a zone-frame spline along +Z; b1 follows it halfway */
    KlyVec3 pts[2] = { { 0, 0, 0 }, { 0, 0, 10 } };
    kly_anim_library_add_spline(w.lib, 0x51, kly_spline_create(&(KlySplineDesc){ .type = KLY_SPLINE_POLYLINE, .points = pts,
                                                                                 .point_count = 2 }));
    KlyRigSetup st;
    kly_rig_setup_init(&st);
    kly_vec_push(&st.splines, 0x51ull);
    KlyConstraint fp = kly_constraint(KLY_CON_FOLLOW_PATH, 1);
    fp.path.spline = 0, fp.path.offset = 0.5f;
    fp.flags |= KLY_CON_PATH_ZONE;
    kly_vec_push(&st.constraints, fp);
    /* b2's x from this entity's lamp intensity and another entity's (by GUID) */
    KlyDriver d;
    kly_driver_init(&d, "bone:b2.loc", 0, "mine * 2 + other");
    kly_driver_add_var(&d, "mine", KLY_DVAR_SINGLE, "TestLamp.intensity", NULL, 0, 0);
    kly_driver_add_var(&d, "other", KLY_DVAR_SINGLE, "@0x2000:TestLamp.intensity", NULL, 0, 0);
    KLY_REQUIRE(kly_driver_compile(&d, NULL));
    kly_vec_push(&st.drivers, d);
    /* a limit distance without a length captures it */
    KlyConstraint ld = kly_constraint(KLY_CON_LIMIT_DISTANCE, 3);
    ld.target = (KlyConTarget){ -1, -1, 0, { 0, 5, 0 }, true };
    kly_vec_push(&st.constraints, ld);
    kly_anim_library_add_setup(w.lib, 0x5e7, &st);
    KlyEntity e = spawn(&w, 0, false);
    kly_set(w.ecs, e, KlyTransform, { { 2, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } });
    kly_get_mut(w.ecs, e, KlyAnimRig)->setup = 0x5e7;
    KlyEntity other = kly_entity_new(w.ecs);
    kly_entity_set_guid(w.ecs, other, 0x2000);
    kly_set(w.ecs, other, TestLamp, { { 0, 0, 0 }, 0.5f, 0 });
    kly_anim_tick(w.anim, 1.0f / 60.0f);
    KlyMat4 m;
    KLY_REQUIRE(kly_anim_bone_model(w.anim, e, 1, &m));
    /* the spline's midpoint (0, 0, 5) in the rig's model space (entity at x = 2) */
    KLY_EXPECT(kly_v3_near(kly_v3(m.m[12], m.m[13], m.m[14]), kly_v3(-2, 0, 5), 1e-4f));
    KLY_EXPECT_NEAR(kly_anim_pose(w.anim, e)->local[2].pos.x, 3.0f * 2 + 0.5f, 1e-5);
    const KlyAnimRig *rc = kly_get(w.ecs, e, KlyAnimRig);
    KLY_REQUIRE(rc->captured.len == 2);
    KLY_EXPECT(isnan(rc->captured.data[0]) && !isnan(rc->captured.data[1]));
    float cap = rc->captured.data[1];
    /* the driver follows the other entity's value; the capture stays */
    kly_get_mut(w.ecs, other, TestLamp)->intensity = 1.5f;
    kly_anim_tick(w.anim, 1.0f / 60.0f);
    KLY_EXPECT_NEAR(kly_anim_pose(w.anim, e)->local[2].pos.x, 7.5f, 1e-5);
    KLY_EXPECT_NEAR(kly_get(w.ecs, e, KlyAnimRig)->captured.data[1], cap, 0);
    world_free(&w);
}

/* ---- driver chains across entities settle within one tick ---- */

/* A rig without bones on its own entity whose driver sets its lamp's
 * intensity from another entity's (by GUID): `expr` over `src`. */
static KlyEntity chain_link(World *w, uint64_t guid, uint64_t setup_id, uint64_t src, const char *expr) {
    KlyRigSetup st;
    kly_rig_setup_init(&st);
    KlyDriver d;
    kly_driver_init(&d, "TestLamp.intensity", 0, expr);
    char path[64];
    snprintf(path, sizeof path, "@0x%llx:TestLamp.intensity", (unsigned long long)src);
    kly_driver_add_var(&d, "src", KLY_DVAR_SINGLE, path, NULL, 0, 0);
    KLY_CHECK(kly_driver_compile(&d, NULL));
    kly_vec_push(&st.drivers, d);
    kly_anim_library_add_setup(w->lib, setup_id, &st);
    KlyEntity e = kly_entity_new(w->ecs);
    kly_entity_set_guid(w->ecs, e, guid);
    kly_set(w->ecs, e, KlyAnimRig, { 0, setup_id });
    kly_set(w->ecs, e, TestLamp, { { 0, 0, 0 }, 0.0f, 0 });
    return e;
}

static float lamp(World *w, KlyEntity e) { return kly_get(w->ecs, e, TestLamp)->intensity; }

KLY_TEST(anim_ecs_driver_chain_settles_in_one_tick) {
    World w;
    world_init(&w, 0);
    /* created last link first, so entity order is the reverse of the chain */
    KlyEntity d = chain_link(&w, 0x3004, 0x7004, 0x3003, "src * 10");
    KlyEntity c = chain_link(&w, 0x3003, 0x7003, 0x3002, "src + 3");
    KlyEntity b = chain_link(&w, 0x3002, 0x7002, 0x3001, "src * 2");
    KlyEntity a = chain_link(&w, 0x3001, 0x7001, 0x3000, "src + 1");
    KlyEntity s = kly_entity_new(w.ecs);
    kly_entity_set_guid(w.ecs, s, 0x3000);
    kly_set(w.ecs, s, TestLamp, { { 0, 0, 0 }, 1.0f, 0 });
    kly_anim_tick(w.anim, 1.0f / 60.0f);
    KLY_EXPECT_NEAR(lamp(&w, a), 2.0f, 0);
    KLY_EXPECT_NEAR(lamp(&w, b), 4.0f, 0);
    KLY_EXPECT_NEAR(lamp(&w, c), 7.0f, 0);
    KLY_EXPECT_NEAR(lamp(&w, d), 70.0f, 0);
    KLY_EXPECT_EQ_INT(kly_anim_driver_levels(w.anim), 4);
    uint32_t nc = 9;
    kly_anim_driver_cycles(w.anim, &nc);
    KLY_EXPECT_EQ_INT(nc, 0);
    /* a new source value goes through the whole chain in the next tick */
    kly_get_mut(w.ecs, s, TestLamp)->intensity = 2.0f;
    kly_anim_tick(w.anim, 1.0f / 60.0f);
    KLY_EXPECT_NEAR(lamp(&w, d), 90.0f, 0);
    world_free(&w);
}

KLY_TEST(anim_ecs_driver_cycle_is_broken_deterministically) {
    World w;
    world_init(&w, 0);
    KlyEntity x = chain_link(&w, 0x4001, 0x7101, 0x4002, "src + 1");
    KlyEntity y = chain_link(&w, 0x4002, 0x7102, 0x4001, "src + 1");
    kly_anim_tick(w.anim, 1.0f / 60.0f);
    /* cut at x (first in entity order): x reads y's start-of-tick 0, y reads x's new 1 */
    KLY_EXPECT_NEAR(lamp(&w, x), 1.0f, 0);
    KLY_EXPECT_NEAR(lamp(&w, y), 2.0f, 0);
    uint32_t nc = 0;
    const KlyEntity *cut = kly_anim_driver_cycles(w.anim, &nc);
    KLY_REQUIRE(nc == 1);
    KLY_EXPECT(cut[0] == x);
    kly_anim_tick(w.anim, 1.0f / 60.0f);
    KLY_EXPECT_NEAR(lamp(&w, x), 3.0f, 0);
    KLY_EXPECT_NEAR(lamp(&w, y), 4.0f, 0);
    world_free(&w);
}

/* Many chains, cycles and plain players on 0, 1 and 4 workers (levels
 * wider than the grain sample in parallel): the same hashes and values. */
enum { CHAIN_COUNT = 24, CHAIN_LINKS = 4 };

static void chain_hashes(uint32_t workers, uint64_t *out, float *values, uint32_t ticks) {
    World w;
    world_init(&w, workers);
    KlyEntity ends[CHAIN_COUNT];
    KlyEntity srcs[CHAIN_COUNT];
    for (uint32_t ch = 0; ch < CHAIN_COUNT; ch++) {
        uint64_t base = 0x10000 + ch * 16;
        for (uint32_t l = CHAIN_LINKS; l >= 1; l--) {
            KlyEntity e = chain_link(&w, base + l, 0x20000 + ch * 16 + l, base + l - 1,
                                     l % 2 ? "src * 1.5 + 0.25" : "sin(src) + src");
            if (l == CHAIN_LINKS) ends[ch] = e;
        }
        srcs[ch] = kly_entity_new(w.ecs);
        kly_entity_set_guid(w.ecs, srcs[ch], base);
        kly_set(w.ecs, srcs[ch], TestLamp, { { 0, 0, 0 }, (float)ch * 0.1f, 0 });
        if (ch % 3 == 0) { /* and a two-rig cycle */
            chain_link(&w, base + 10, 0x20000 + ch * 16 + 10, base + 11, "src * 0.5 + 1");
            chain_link(&w, base + 11, 0x20000 + ch * 16 + 11, base + 10, "src * 0.5 - 1");
        }
        spawn(&w, ch, ch % 2 == 0);
    }
    for (uint32_t t = 0; t < ticks; t++) {
        for (uint32_t ch = 0; ch < CHAIN_COUNT; ch++) kly_get_mut(w.ecs, srcs[ch], TestLamp)->intensity += 0.01f * (float)(ch + 1);
        kly_anim_tick(w.anim, 1.0f / 60.0f);
        out[t] = kly_anim_state_hash(w.anim);
    }
    for (uint32_t ch = 0; ch < CHAIN_COUNT; ch++) values[ch] = lamp(&w, ends[ch]);
    world_free(&w);
}

KLY_TEST(anim_ecs_driver_chains_deterministic_across_threads) {
    enum { TICKS = 12 };
    uint64_t h0[TICKS], h1[TICKS], h4[TICKS];
    float v0[CHAIN_COUNT], v1[CHAIN_COUNT], v4[CHAIN_COUNT];
    chain_hashes(0, h0, v0, TICKS);
    chain_hashes(1, h1, v1, TICKS);
    chain_hashes(4, h4, v4, TICKS);
    for (int t = 0; t < TICKS; t++) {
        KLY_EXPECT_EQ_U64(h0[t], h1[t]);
        KLY_EXPECT_EQ_U64(h0[t], h4[t]);
    }
    for (int k = 0; k < CHAIN_COUNT; k++) {
        KLY_EXPECT(v0[k] == v1[k]);
        KLY_EXPECT(v0[k] == v4[k]);
    }
}

/* A rig reading a cycle from outside isn't cut: it still runs after the
 * cycle (z is first in entity order but not in the cycle x <-> y). */
KLY_TEST(anim_ecs_driver_cycle_cut_keeps_outside_dependencies) {
    World w;
    world_init(&w, 0);
    KlyEntity z = chain_link(&w, 0x5003, 0x7203, 0x5001, "src * 10");
    KlyEntity x = chain_link(&w, 0x5001, 0x7201, 0x5002, "src + 1");
    KlyEntity y = chain_link(&w, 0x5002, 0x7202, 0x5001, "src + 1");
    kly_anim_tick(w.anim, 1.0f / 60.0f);
    KLY_EXPECT_NEAR(lamp(&w, x), 1.0f, 0);
    KLY_EXPECT_NEAR(lamp(&w, y), 2.0f, 0);
    KLY_EXPECT_NEAR(lamp(&w, z), 10.0f, 0);
    uint32_t nc = 0;
    const KlyEntity *cut = kly_anim_driver_cycles(w.anim, &nc);
    KLY_REQUIRE(nc == 1);
    KLY_EXPECT(cut[0] == x);
    world_free(&w);
}

/* ---- per-field dependencies, writes in the level's jobs ---- */

/* A bone-less rig on its own entity whose driver writes its lamp's
 * `write` from `read` of another entity (by GUID), plus one. */
static KlyEntity field_link(World *w, uint64_t guid, uint64_t setup_id, uint64_t src, const char *read, const char *write) {
    KlyRigSetup st;
    kly_rig_setup_init(&st);
    KlyDriver d;
    kly_driver_init(&d, write, 0, "src + 1");
    char path[64];
    snprintf(path, sizeof path, "@0x%llx:%s", (unsigned long long)src, read);
    kly_driver_add_var(&d, "src", KLY_DVAR_SINGLE, path, NULL, 0, 0);
    KLY_CHECK(kly_driver_compile(&d, NULL));
    kly_vec_push(&st.drivers, d);
    kly_anim_library_add_setup(w->lib, setup_id, &st);
    KlyEntity e = kly_entity_new(w->ecs);
    kly_entity_set_guid(w->ecs, e, guid);
    kly_set(w->ecs, e, KlyAnimRig, { 0, setup_id });
    kly_set(w->ecs, e, TestLamp, { { 0, 0, 0 }, 0.0f, 7 });
    return e;
}

/* A rig writing one field of a component orders only the readers of that
 * field: a reader of another field of the same component runs in the same
 * level, and two rigs that each write a field the other doesn't read form
 * no cycle. */
KLY_TEST(anim_ecs_driver_dependencies_are_per_field) {
    World w;
    world_init(&w, 0);
    KlyEntity s = kly_entity_new(w.ecs);
    kly_entity_set_guid(w.ecs, s, 0x6000);
    kly_set(w.ecs, s, TestLamp, { { 0, 0, 0 }, 1.0f, 3 });
    KlyEntity a = field_link(&w, 0x6001, 0x7301, 0x6000, "TestLamp.intensity", "TestLamp.intensity");
    KlyEntity b = field_link(&w, 0x6002, 0x7302, 0x6001, "TestLamp.mode", "TestLamp.intensity");
    kly_anim_tick(w.anim, 1.0f / 60.0f);
    KLY_EXPECT_EQ_INT(kly_anim_driver_levels(w.anim), 1); /* b reads a's mode, a writes its intensity */
    KLY_EXPECT_NEAR(lamp(&w, a), 2.0f, 0);
    KLY_EXPECT_NEAR(lamp(&w, b), 8.0f, 0);
    KlyEntity c = field_link(&w, 0x6003, 0x7303, 0x6001, "TestLamp.intensity", "TestLamp.intensity");
    kly_anim_tick(w.anim, 1.0f / 60.0f);
    KLY_EXPECT_EQ_INT(kly_anim_driver_levels(w.anim), 2); /* c reads what a writes */
    KLY_EXPECT_NEAR(lamp(&w, c), 3.0f, 0);
    /* x writes its intensity from y's mode, y its intensity from x's mode:
     * the same components both ways, but no field read is written */
    KlyEntity x = field_link(&w, 0x6011, 0x7311, 0x6012, "TestLamp.mode", "TestLamp.intensity");
    KlyEntity y = field_link(&w, 0x6012, 0x7312, 0x6011, "TestLamp.mode", "TestLamp.intensity");
    kly_anim_tick(w.anim, 1.0f / 60.0f);
    uint32_t nc = 9;
    kly_anim_driver_cycles(w.anim, &nc);
    KLY_EXPECT_EQ_INT(nc, 0);
    KLY_EXPECT_EQ_INT(kly_anim_driver_levels(w.anim), 2);
    KLY_EXPECT_NEAR(lamp(&w, x), 8.0f, 0);
    KLY_EXPECT_NEAR(lamp(&w, y), 8.0f, 0);
    world_free(&w);
}

/* Rigs of one level write the ECS in their jobs; the ones whose writes
 * overlap (a parent's "Lamp:loc" channel and the root motion of the child
 * it names) or that add a component (KlyVisibility on the first tick)
 * write on the main thread in entity order. On 0, 1 and 4 workers: the
 * same transforms, events and hashes as a sequential pass. */
static void level_write_run(uint32_t workers, uint64_t *hashes, KlyTransform *xf, uint32_t ticks) {
    World w;
    world_init(&w, workers);
    enum { N = 20 };
    KlyEntity kids[N];
    for (uint32_t i = 0; i < N; i++) {
        /* made before its parent, so it is the parent's lowest "Lamp" */
        kids[i] = spawn(&w, 100 + i, true);
        KlyEntity parent = spawn(&w, i, i % 3 == 0);
        kly_entity_set_name(w.ecs, kids[i], "Lamp");
        kly_add_id(w.ecs, kids[i], kly_pair(ChildOf__kly_type, parent));
    }
    for (uint32_t t = 0; t < ticks; t++) {
        kly_anim_tick(w.anim, 1.0f / 60.0f);
        uint32_t n = 0;
        const KlyAnimEvent *ev = kly_anim_events(w.anim, &n);
        uint64_t h = kly_anim_state_hash(w.anim);
        for (uint32_t k = 0; k < n; k++) h = (h ^ ev[k].entity ^ (uint64_t)ev[k].value) * 1099511628211ull;
        for (uint32_t i = 0; i < N; i++) {
            const KlyTransform *kt = kly_get(w.ecs, kids[i], KlyTransform);
            h = kly_hash_bytes(kt, sizeof *kt, h);
            const KlyVisibility *v = kly_get(w.ecs, kids[i], KlyVisibility);
            h = h * 31 + (v ? 1 + v->visible : 0);
        }
        hashes[t] = h;
    }
    for (uint32_t i = 0; i < N; i++) xf[i] = *kly_get(w.ecs, kids[i], KlyTransform);
    world_free(&w);
}

KLY_TEST(anim_ecs_level_writes_match_a_sequential_pass) {
    enum { TICKS = 40 };
    uint64_t h0[TICKS], h1[TICKS], h4[TICKS];
    KlyTransform x0[20], x1[20], x4[20];
    level_write_run(0, h0, x0, TICKS);
    level_write_run(1, h1, x1, TICKS);
    level_write_run(4, h4, x4, TICKS);
    for (int t = 0; t < TICKS; t++) {
        KLY_EXPECT_EQ_U64(h0[t], h1[t]);
        KLY_EXPECT_EQ_U64(h0[t], h4[t]);
    }
    KLY_EXPECT(memcmp(x0, x1, sizeof x0) == 0);
    KLY_EXPECT(memcmp(x0, x4, sizeof x0) == 0);
    /* the parent (later in entity order) has the last word on the kid's x:
     * its channel's 0..2, not the kid's spawn position */
    for (int i = 0; i < 20; i++) KLY_EXPECT(x0[i].pos.x >= 0.0f && x0[i].pos.x <= 2.0f);
}

/* ---- transform channels known from the clips ---- */

#define CLIP_TURN 0xc31ull  /* keys "Lamp:rot" only (y and w): the child turns about +Y */
#define CLIP_SCALE 0xc32ull /* keys "Lamp:scale" x only */
#define GRAPH_TURN 0x9a1ull /* an animator whose two states play those two clips */

static void add_turn_clips(World *w) {
    KlyClip c;
    kly_clip_init(&c, "turn");
    c.guid = CLIP_TURN, c.start = 0, c.end = 1;
    linear(&kly_clip_channel(&c, "Lamp:rot", 1)->curve, 0, 0, 1, 0.7071f);
    linear(&kly_clip_channel(&c, "Lamp:rot", 3)->curve, 0, 1, 1, 0.7071f);
    kly_anim_library_add_clip(w->lib, &c);
    kly_clip_free(&c);
    kly_clip_init(&c, "grow");
    c.guid = CLIP_SCALE, c.start = 0, c.end = 1;
    linear(&kly_clip_channel(&c, "Lamp:scale", 0)->curve, 0, 1, 1, 3);
    kly_anim_library_add_clip(w->lib, &c);
    kly_clip_free(&c);
    KlyAnimGraph *g = kly_anim_graph_create("turn");
    uint32_t grow = kly_anim_graph_add_param(g, "grow", KLY_ANIM_PARAM_BOOL, 0);
    uint32_t l = kly_anim_graph_add_layer(g, "Base", KLY_LAYER_OVERRIDE, 1);
    uint32_t m = kly_anim_graph_layer_machine(g, l);
    uint32_t st = kly_anim_graph_add_state(g, m, "turn", kly_anim_graph_add_clip(g, CLIP_TURN, true, 1));
    uint32_t sg = kly_anim_graph_add_state(g, m, "grow", kly_anim_graph_add_clip(g, CLIP_SCALE, true, 1));
    uint32_t t = kly_anim_graph_add_transition(g, l, st, sg, &(KlyAnimTransitionDesc){ .duration = 0.1f, .fixed_duration = true });
    kly_anim_graph_add_condition(g, t, grow, KLY_COND_IF, 0);
    KLY_CHECK(kly_anim_graph_finish(g, NULL));
    kly_anim_library_add_graph(w->lib, GRAPH_TURN, g);
}

/* A bone-less rig whose child "Lamp" (GUID lamp_guid, at y = 1) its clip
 * (or graph) animates; clip 0 = an animator on GRAPH_TURN. */
static KlyEntity turner(World *w, uint64_t guid, uint64_t lamp_guid, uint64_t clip) {
    KlyEntity e = kly_entity_new(w->ecs);
    kly_entity_set_guid(w->ecs, e, guid);
    kly_set(w->ecs, e, KlyTransform, { { 0, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } });
    kly_set(w->ecs, e, KlyAnimRig, { 0, 0 });
    if (clip) {
        KlyAnimPlayer *p = kly_ensure(w->ecs, e, KlyAnimPlayer);
        p->clip = clip;
        p->speed = 1.0f;
        p->loop = true;
        p->playing = true;
    } else {
        kly_ensure(w->ecs, e, KlyAnimator)->graph = GRAPH_TURN;
    }
    KlyEntity child = kly_entity_new(w->ecs);
    kly_entity_set_guid(w->ecs, child, lamp_guid);
    kly_entity_set_name(w->ecs, child, "Lamp");
    kly_add_id(w->ecs, child, kly_pair(ChildOf__kly_type, e));
    kly_set(w->ecs, child, KlyTransform, { { 0, 1, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } });
    return e;
}

/* A rig whose driver writes its lamp's intensity from one transform
 * float of another entity: `src` + 1. */
static KlyEntity xf_reader(World *w, uint64_t guid, uint64_t setup_id, uint64_t src, const char *prop, uint32_t index) {
    KlyRigSetup st;
    kly_rig_setup_init(&st);
    KlyDriver d;
    kly_driver_init(&d, "TestLamp.intensity", 0, "src + 1");
    char path[64];
    snprintf(path, sizeof path, "@0x%llx:%s", (unsigned long long)src, prop);
    kly_driver_add_var(&d, "src", KLY_DVAR_SINGLE, path, NULL, index, 0);
    KLY_CHECK(kly_driver_compile(&d, NULL));
    kly_vec_push(&st.drivers, d);
    kly_anim_library_add_setup(w->lib, setup_id, &st);
    KlyEntity e = kly_entity_new(w->ecs);
    kly_entity_set_guid(w->ecs, e, guid);
    kly_set(w->ecs, e, KlyAnimRig, { 0, setup_id });
    kly_set(w->ecs, e, TestLamp, { { 0, 0, 0 }, 0.0f, 0 });
    return e;
}

/* A transform slot writes the channels its clip keys, known from the
 * clip before sampling: a reader of the position of an entity whose
 * rotation a clip turns runs in the same level (it doesn't wait), a
 * reader of its rotation waits; the same for an animator (the union of
 * its graph's clips: rotation and scale x, not the position), and root
 * motion writes the position and rotation, not the scale. */
KLY_TEST(anim_ecs_transform_slots_write_their_keyed_channels) {
    World w;
    world_init(&w, 0);
    add_turn_clips(&w);
    turner(&w, 0x8000, 0x8001, CLIP_TURN);
    KlyEntity pos_reader = xf_reader(&w, 0x8010, 0x7401, 0x8001, "loc", 1);
    kly_anim_tick(w.anim, 0.5f);
    KLY_EXPECT_EQ_INT(kly_anim_driver_levels(w.anim), 1);
    KLY_EXPECT_NEAR(lamp(&w, pos_reader), 2.0f, 0); /* y = 1, untouched */
    KlyEntity rot_reader = xf_reader(&w, 0x8011, 0x7402, 0x8001, "rot", 1);
    kly_anim_tick(w.anim, 0.25f);
    KLY_EXPECT_EQ_INT(kly_anim_driver_levels(w.anim), 2);
    KlyEntity lamp_e = kly_entity_by_guid(w.ecs, 0x8001);
    KLY_EXPECT_NEAR(lamp(&w, rot_reader), kly_get(w.ecs, lamp_e, KlyTransform)->rot.y + 1.0f, 0); /* this tick's */
    KLY_EXPECT(kly_get(w.ecs, lamp_e, KlyTransform)->rot.y > 0.3f);
    world_free(&w);

    /* an animator: rotation and scale x (both states' clips) */
    world_init(&w, 0);
    add_turn_clips(&w);
    turner(&w, 0x8100, 0x8101, 0);
    xf_reader(&w, 0x8110, 0x7411, 0x8101, "loc", 0);
    xf_reader(&w, 0x8111, 0x7412, 0x8101, "scale", 1);
    kly_anim_tick(w.anim, 1.0f / 60.0f);
    KLY_EXPECT_EQ_INT(kly_anim_driver_levels(w.anim), 1);
    xf_reader(&w, 0x8112, 0x7413, 0x8101, "scale", 0); /* grow's channel: waits though "turn" plays now */
    kly_anim_tick(w.anim, 1.0f / 60.0f);
    KLY_EXPECT_EQ_INT(kly_anim_driver_levels(w.anim), 2);
    world_free(&w);

    /* root motion: position and rotation, not the scale */
    world_init(&w, 0);
    spawn(&w, 0, true); /* GUID 0x1000, root motion XZ */
    xf_reader(&w, 0x8210, 0x7421, 0x1000, "scale", 1);
    kly_anim_tick(w.anim, 1.0f / 60.0f);
    KLY_EXPECT_EQ_INT(kly_anim_driver_levels(w.anim), 1);
    xf_reader(&w, 0x8211, 0x7422, 0x1000, "loc", 2);
    kly_anim_tick(w.anim, 1.0f / 60.0f);
    KLY_EXPECT_EQ_INT(kly_anim_driver_levels(w.anim), 2);
    world_free(&w);
}

/* Turners (players and animators), readers of their entities' unkeyed and
 * keyed channels, root-motion rigs with readers of their scale and
 * position, and overlays adding channels, on 0, 1 and 4 workers: the same
 * hashes, values and transforms every tick. */
enum { TURN_GROUPS = 16 };

static void turn_run(uint32_t workers, uint64_t *hashes, float *values, KlyTransform *xf, uint32_t ticks) {
    World w;
    world_init(&w, workers);
    add_turn_clips(&w);
    KlyEntity readers[TURN_GROUPS * 4], lamps[TURN_GROUPS], turners[TURN_GROUPS];
    for (uint32_t g = 0; g < TURN_GROUPS; g++) {
        uint64_t base = 0x40000 + (uint64_t)g * 16;
        /* readers first: lower in entity order than what they read */
        readers[g * 4 + 0] = xf_reader(&w, base + 2, 0x50000 + g * 16 + 2, base + 1, "loc", 1);
        readers[g * 4 + 1] = xf_reader(&w, base + 3, 0x50000 + g * 16 + 3, base + 1, "rot", 1);
        readers[g * 4 + 2] = xf_reader(&w, base + 4, 0x50000 + g * 16 + 4, 0x1000 + g, g % 2 ? "scale" : "loc", 0);
        readers[g * 4 + 3] = xf_reader(&w, base + 5, 0x50000 + g * 16 + 5, base + 1, "scale", 0);
        turners[g] = turner(&w, base, base + 1, g % 3 == 2 ? 0 : g % 3 == 1 ? CLIP_SCALE : CLIP_TURN);
        lamps[g] = kly_entity_by_guid(w.ecs, base + 1);
        spawn(&w, g, true);
    }
    for (uint32_t t = 0; t < ticks; t++) {
        for (uint32_t g = 0; g < TURN_GROUPS; g++) {
            if (g % 3 == 2) kly_animator_set_bool(w.ecs, turners[g], "grow", (t + g) % 9 > 4);
            if (g % 4 == 0 && t % 5 < 3) { /* an overlay keying the scale of a turning lamp */
                KlyAnimOverlayClip oc = { CLIP_SCALE, 0.1f * (float)t, 1.0f };
                kly_anim_set_overlay(w.anim, turners[g], 0, 0.5f, false, &oc, 1);
            }
        }
        kly_anim_tick(w.anim, 1.0f / 60.0f);
        uint64_t h = kly_anim_state_hash(w.anim);
        for (uint32_t g = 0; g < TURN_GROUPS; g++) {
            h = kly_hash_bytes(kly_get(w.ecs, lamps[g], KlyTransform), sizeof(KlyTransform), h);
            for (uint32_t k = 0; k < 4; k++) h = kly_hash_bytes(&kly_get(w.ecs, readers[g * 4 + k], TestLamp)->intensity, 4, h);
        }
        hashes[t] = h;
    }
    for (uint32_t i = 0; i < TURN_GROUPS * 4; i++) values[i] = lamp(&w, readers[i]);
    for (uint32_t g = 0; g < TURN_GROUPS; g++) xf[g] = *kly_get(w.ecs, lamps[g], KlyTransform);
    world_free(&w);
}

KLY_TEST(anim_ecs_keyed_channel_order_deterministic_across_threads) {
    enum { TICKS = 30 };
    uint64_t h0[TICKS], h1[TICKS], h4[TICKS];
    float v0[TURN_GROUPS * 4], v1[TURN_GROUPS * 4], v4[TURN_GROUPS * 4];
    KlyTransform x0[TURN_GROUPS], x1[TURN_GROUPS], x4[TURN_GROUPS];
    turn_run(0, h0, v0, x0, TICKS);
    turn_run(1, h1, v1, x1, TICKS);
    turn_run(4, h4, v4, x4, TICKS);
    for (int t = 0; t < TICKS; t++) {
        KLY_EXPECT_EQ_U64(h0[t], h1[t]);
        KLY_EXPECT_EQ_U64(h0[t], h4[t]);
    }
    KLY_EXPECT(memcmp(v0, v1, sizeof v0) == 0 && memcmp(v0, v4, sizeof v0) == 0);
    KLY_EXPECT(memcmp(x0, x1, sizeof x0) == 0 && memcmp(x0, x4, sizeof x0) == 0);
    /* the readers of unkeyed channels saw this tick's values: y = 1 */
    for (int g = 0; g < TURN_GROUPS; g++) KLY_EXPECT_NEAR(v0[g * 4], 2.0f, 0);
}

/* A named external target follows its entity: b2 copies the location of
 * target 0, named "@<guid>" of another entity, in the rig's model space
 * (the rig entity sits at x = 2), every tick; kly_rig_setup_inputs (the editor's
 * preview) resolves it the same way; an unnamed target keeps what
 * kly_anim_set_target gave it. */
KLY_TEST(anim_ecs_named_external_targets_follow_entities) {
    World w;
    world_init(&w, 0);
    KlyRigSetup st;
    kly_rig_setup_init(&st);
    KlyConstraint cl = kly_constraint(KLY_CON_COPY_LOCATION, 2);
    cl.target = (KlyConTarget){ -1, 0, 0, { 0, 0, 0 }, true };
    kly_vec_push(&st.constraints, cl);
    KlyConstraint c2 = kly_constraint(KLY_CON_COPY_LOCATION, 3);
    c2.target = (KlyConTarget){ -1, 1, 0, { 0, 0, 0 }, true };
    kly_vec_push(&st.constraints, c2);
    kly_vec_push(&st.targets, kly_strdup("@0x7777"));
    kly_vec_push(&st.targets, kly_strdup(""));
    kly_anim_library_add_setup(w.lib, 0x5e8, &st);
    KlyEntity e = spawn(&w, 0, false);
    kly_set(w.ecs, e, KlyTransform, { { 2, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } });
    kly_get_mut(w.ecs, e, KlyAnimRig)->setup = 0x5e8;
    KlyEntity t = kly_entity_new(w.ecs);
    kly_entity_set_guid(w.ecs, t, 0x7777);
    kly_set(w.ecs, t, KlyTransform, { { 5, 1, -3 }, { 0, 0, 0, 1 }, { 1, 1, 1 } });
    kly_anim_tick(w.anim, 1.0f / 60.0f);
    KlyMat4 m;
    KLY_REQUIRE(kly_anim_bone_model(w.anim, e, 2, &m));
    KLY_EXPECT(kly_v3_near(kly_v3(m.m[12], m.m[13], m.m[14]), kly_v3(3, 1, -3), 1e-4f));
    /* the unnamed one: identity until set */
    KLY_REQUIRE(kly_anim_bone_model(w.anim, e, 3, &m));
    KLY_EXPECT(kly_v3_near(kly_v3(m.m[12], m.m[13], m.m[14]), kly_v3(0, 0, 0), 1e-4f));
    KLY_EXPECT(kly_anim_set_target(w.anim, e, 1, kly_mat4_translate(kly_v3(0, 4, 0))));
    /* the named one wins over a set */
    KLY_EXPECT(kly_anim_set_target(w.anim, e, 0, kly_mat4_translate(kly_v3(9, 9, 9))));
    kly_get_mut(w.ecs, t, KlyTransform)->pos = kly_v3(1, 2, 3);
    kly_anim_tick(w.anim, 1.0f / 60.0f);
    KLY_REQUIRE(kly_anim_bone_model(w.anim, e, 2, &m));
    KLY_EXPECT(kly_v3_near(kly_v3(m.m[12], m.m[13], m.m[14]), kly_v3(-1, 2, 3), 1e-4f));
    KLY_REQUIRE(kly_anim_bone_model(w.anim, e, 3, &m));
    KLY_EXPECT(kly_v3_near(kly_v3(m.m[12], m.m[13], m.m[14]), kly_v3(0, 4, 0), 1e-4f));
    /* the preview's inputs */
    KlyRigSetupInputs io = { 0 };
    kly_rig_setup_inputs(w.ecs, w.lib, e, kly_anim_library_setup(w.lib, 0x5e8), &io);
    KLY_REQUIRE(io.targets.len == 2);
    KLY_EXPECT(kly_v3_near(kly_v3(io.targets.data[0].m[12], io.targets.data[0].m[13], io.targets.data[0].m[14]),
                           kly_v3(-1, 2, 3), 1e-5f));
    KLY_EXPECT(kly_v3_near(kly_v3(io.targets.data[1].m[12], io.targets.data[1].m[13], io.targets.data[1].m[14]),
                           kly_v3(0, 0, 0), 1e-6f));
    KlyRigSetupEnv env = kly_rig_setup_inputs_env(&io);
    KLY_EXPECT_EQ_INT(env.constraints.target_count, 2);
    kly_rig_setup_inputs_free(&io);
    world_free(&w);
}
