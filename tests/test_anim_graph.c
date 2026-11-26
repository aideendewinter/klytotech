/* Animation graphs and animators: builder, binary form and its fuzzed
 * reader, blend tree weights (1D, 2D simple directional, freeform
 * directional and cartesian, direct), transition timing exactness, exit
 * times, triggers, interruption rules, layers with masks, additive and
 * synced layers, root motion and events through graphs, the `animation`
 * .kgraph type and its compiler, inspection and live-debug reports,
 * save/load mid-transition, determinism across thread counts and a
 * 1000-animator benchmark. */
#include "kly_test.h"
#include "fuzz_mutate.h"
#include "kly/anim_graph.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/serial.h"
#include "kly/thread.h"

#include <math.h>
#include <stdio.h>

#define DT (1.0f / 60.0f)
#define CLIP_IDLE 0x1d1e1ull
#define CLIP_WALK 0x3a1c1ull
#define CLIP_RUN 0x7a2e1ull
#define CLIP_WAVE 0x3a3e1ull
#define SKEL 0x5e1ull
#define GRAPH 0x6a1ull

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

/* idle 1 s: b1 x = 0; walk 1 s: root +Z 1 m, b1 x 0 -> 1, event "step" at
 * 0.5; run 0.5 s: root +Z 1 m, b1 x 0 -> 2; wave 2 s: b2 x 0 -> 1. */
static void add_clips(KlyAnimLibrary *lib) {
    KlyClip c;
    kly_clip_init(&c, "idle");
    c.guid = CLIP_IDLE, c.start = 0, c.end = 1;
    linear(&kly_clip_channel(&c, "bone:b1.loc", 0)->curve, 0, 0, 1, 0);
    kly_anim_library_add_clip(lib, &c);
    kly_clip_free(&c);
    kly_clip_init(&c, "walk");
    c.guid = CLIP_WALK, c.start = 0, c.end = 1;
    linear(&kly_clip_channel(&c, "bone:b0.loc", 2)->curve, 0, 0, 1, 1);
    linear(&kly_clip_channel(&c, "bone:b1.loc", 0)->curve, 0, 0, 1, 1);
    kly_clip_add_event(&c, 0.5f, "step", "l", 1);
    kly_anim_library_add_clip(lib, &c);
    kly_clip_free(&c);
    kly_clip_init(&c, "run");
    c.guid = CLIP_RUN, c.start = 0, c.end = 0.5f;
    linear(&kly_clip_channel(&c, "bone:b0.loc", 2)->curve, 0, 0, 0.5f, 1);
    linear(&kly_clip_channel(&c, "bone:b1.loc", 0)->curve, 0, 0, 0.5f, 2);
    kly_anim_library_add_clip(lib, &c);
    kly_clip_free(&c);
    kly_clip_init(&c, "wave");
    c.guid = CLIP_WAVE, c.start = 0, c.end = 2;
    linear(&kly_clip_channel(&c, "bone:b2.loc", 0)->curve, 0, 0, 2, 1);
    kly_anim_library_add_clip(lib, &c);
    kly_clip_free(&c);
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
    w->lib = kly_anim_library_create();
    kly_anim_library_add_skeleton(w->lib, SKEL, chain_skeleton(4));
    add_clips(w->lib);
    w->anim = kly_anim_create(&(KlyAnimDesc){ .ecs = w->ecs, .jobs = w->jobs, .library = w->lib, .grain = 8 });
}

static void world_free(World *w) {
    kly_anim_destroy(w->anim);
    kly_ecs_destroy(w->ecs);
    kly_anim_library_destroy(w->lib);
    if (w->jobs) kly_jobs_destroy(w->jobs);
}

static KlyEntity spawn(World *w, uint64_t graph, uint32_t i) {
    KlyEntity e = kly_entity_new(w->ecs);
    kly_entity_set_guid(w->ecs, e, 0x1000 + i);
    kly_set(w->ecs, e, KlyTransform, { { (float)i, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } });
    kly_set(w->ecs, e, KlyAnimRig, { SKEL, 0 });
    KlyAnimator *an = kly_ensure(w->ecs, e, KlyAnimator);
    an->graph = graph;
    return e;
}

static void tick(World *w, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) kly_anim_tick(w->anim, DT);
}

static float bone_x(World *w, KlyEntity e, uint32_t bone) { return kly_anim_pose(w->anim, e)->local[bone].pos.x; }

static const KlyAnimLayerState *layer_of(World *w, KlyEntity e, uint32_t layer) {
    const KlyAnimator *a = kly_get(w->ecs, e, KlyAnimator);
    return a && layer < a->layers.len ? &a->layers.data[layer] : NULL;
}

/* ---- builder, binary form ---- */

/* idle <-> walk on "speed" (exit-time free), walk -> run at exit time on
 * "run" trigger, any state -> wave on "wave". */
static KlyAnimGraph *locomotion_graph(void) {
    KlyAnimGraph *g = kly_anim_graph_create("loco");
    uint32_t speed = kly_anim_graph_add_param(g, "speed", KLY_ANIM_PARAM_FLOAT, 0);
    uint32_t run = kly_anim_graph_add_param(g, "run", KLY_ANIM_PARAM_TRIGGER, 0);
    uint32_t wave = kly_anim_graph_add_param(g, "wave", KLY_ANIM_PARAM_BOOL, 0);
    uint32_t l = kly_anim_graph_add_layer(g, "Base", KLY_LAYER_OVERRIDE, 1);
    uint32_t m = kly_anim_graph_layer_machine(g, l);
    uint32_t si = kly_anim_graph_add_state(g, m, "idle", kly_anim_graph_add_clip(g, CLIP_IDLE, true, 1));
    uint32_t sw = kly_anim_graph_add_state(g, m, "walk", kly_anim_graph_add_clip(g, CLIP_WALK, true, 1));
    uint32_t sr = kly_anim_graph_add_state(g, m, "run", kly_anim_graph_add_clip(g, CLIP_RUN, true, 1));
    uint32_t sv = kly_anim_graph_add_state(g, m, "wave", kly_anim_graph_add_clip(g, CLIP_WAVE, false, 1));
    KlyAnimTransitionDesc quick = { .duration = 0.2f, .fixed_duration = true };
    uint32_t t = kly_anim_graph_add_transition(g, l, si, sw, &quick);
    kly_anim_graph_add_condition(g, t, speed, KLY_COND_GREATER, 0.5f);
    t = kly_anim_graph_add_transition(g, l, sw, si, &quick);
    kly_anim_graph_add_condition(g, t, speed, KLY_COND_LESS, 0.5f);
    t = kly_anim_graph_add_transition(g, l, sw, sr, &(KlyAnimTransitionDesc){ .duration = 0.25f, .fixed_duration = true,
                                                                               .has_exit_time = true, .exit_time = 0.51f });
    kly_anim_graph_add_condition(g, t, run, KLY_COND_IF, 0);
    t = kly_anim_graph_add_transition(g, l, KLY_ANIM_ANY_STATE, sv, &(KlyAnimTransitionDesc){ .duration = 0.5f, .fixed_duration = true });
    kly_anim_graph_add_condition(g, t, wave, KLY_COND_IF, 0);
    t = kly_anim_graph_add_transition(g, l, sv, si, &(KlyAnimTransitionDesc){ .duration = 0.1f, .fixed_duration = true,
                                                                               .has_exit_time = true, .exit_time = 1.0f });
    kly_anim_graph_add_condition(g, t, wave, KLY_COND_IF_NOT, 0);
    KLY_CHECK(kly_anim_graph_finish(g, NULL));
    (void)sr;
    return g;
}

KLY_TEST(anim_graph_builder_and_binary_round_trip) {
    KlyAnimGraph *g = locomotion_graph();
    KLY_EXPECT_EQ_INT(g->states.len, 4);
    KLY_EXPECT_EQ_INT(g->transitions.len, 5);
    KLY_EXPECT_EQ_INT(g->clips.len, 4);
    KLY_EXPECT(g->clips.data[0] < g->clips.data[1]); /* sorted */
    KLY_EXPECT_EQ_INT(kly_anim_graph_find_state(g, 0, "walk"), 1);
    KLY_EXPECT_EQ_INT(kly_anim_graph_find_param(g, "wave"), 2);
    KLY_EXPECT_EQ_INT(kly_anim_graph_add_param(g, "wave", KLY_ANIM_PARAM_BOOL, 0), KLY_ANIM_NONE);
    KlyBinWriter w = { 0 };
    kly_anim_graph_write(g, &w);
    KlyStrBuf rerr = { 0 };
    KlyAnimGraph *r = kly_anim_graph_read(w.bytes.data, w.bytes.len, &rerr);
    if (!r) fprintf(stderr, "    read: %s\n", kly_sb_cstr(&rerr));
    kly_sb_free(&rerr);
    KLY_REQUIRE(r != NULL);
    KLY_EXPECT_EQ_U64(kly_anim_graph_hash(r), kly_anim_graph_hash(g));
    KlyBinWriter w2 = { 0 };
    kly_anim_graph_write(r, &w2);
    KLY_EXPECT(w.bytes.len == w2.bytes.len && memcmp(w.bytes.data, w2.bytes.data, w.bytes.len) == 0);
    /* truncations fail cleanly */
    KlyStrBuf err = { 0 };
    for (uint32_t n = 0; n < w.bytes.len; n += 7) KLY_EXPECT(kly_anim_graph_read(w.bytes.data, n, &err) == NULL);
    KLY_EXPECT(err.len > 0);
    kly_sb_free(&err);
    kly_bin_free(&w);
    kly_bin_free(&w2);
    kly_anim_graph_destroy(r);
    kly_anim_graph_destroy(g);
}

KLY_TEST(anim_graph_reader_fuzz) {
    KlyAnimGraph *g = locomotion_graph();
    KlyBinWriter w = { 0 };
    kly_anim_graph_write(g, &w);
    kly_anim_graph_destroy(g);
    FuzzRng rng = fuzz_rng(0x6a1);
    KlyStrBuf m = { 0 };
    uint32_t accepted = 0;
    for (int i = 0; i < 2000; i++) {
        fuzz_mutate(&rng, (const char *)w.bytes.data, w.bytes.len, &m);
        KlyAnimGraph *r = kly_anim_graph_read(m.data, m.len, NULL);
        if (!r) continue;
        accepted++;
        /* anything accepted is a valid graph that evaluates */
        KlyBinWriter w2 = { 0 };
        kly_anim_graph_write(r, &w2);
        KlyAnimGraph *r2 = kly_anim_graph_read(w2.bytes.data, w2.bytes.len, NULL);
        KLY_EXPECT(r2 != NULL);
        if (r2) KLY_EXPECT_EQ_U64(kly_anim_graph_hash(r2), kly_anim_graph_hash(r));
        float params[16] = { 0.3f, 1, 1, 0.7f };
        for (uint32_t mi = 0; mi < r->motions.len; mi++) {
            float out[64];
            if (r->motions.data[mi].child_count <= 64 && r->params.len <= 16) kly_anim_blend_weights(r, mi, params, out);
        }
        kly_anim_graph_destroy(r2);
        kly_bin_free(&w2);
        kly_anim_graph_destroy(r);
    }
    KLY_EXPECT(accepted > 0);
    kly_sb_free(&m);
    kly_bin_free(&w);
}

KLY_TEST(anim_graph_finish_reports_errors) {
    KlyAnimGraph *g = kly_anim_graph_create("bad");
    KlyStrBuf err = { 0 };
    KLY_EXPECT(!kly_anim_graph_finish(g, &err)); /* no layers */
    uint32_t l = kly_anim_graph_add_layer(g, "Base", KLY_LAYER_OVERRIDE, 1);
    kly_sb_clear(&err);
    KLY_EXPECT(!kly_anim_graph_finish(g, &err)); /* no states */
    KLY_EXPECT(strstr(kly_sb_cstr(&err), "no states") != NULL);
    uint32_t b = kly_anim_graph_add_blend(g, KLY_MOTION_BLEND_1D, 7, KLY_ANIM_NONE);
    kly_anim_graph_add_state(g, kly_anim_graph_layer_machine(g, l), "s", b);
    kly_sb_clear(&err);
    KLY_EXPECT(!kly_anim_graph_finish(g, &err)); /* blend without parameter */
    KLY_EXPECT(strstr(kly_sb_cstr(&err), "parameter") != NULL);
    kly_sb_free(&err);
    kly_anim_graph_destroy(g);
}

/* ---- blend tree weights ---- */

static KlyAnimGraph *blend_graph(KlyAnimMotionType type, const KlyVec2 *pos, uint32_t n, uint32_t *motion) {
    KlyAnimGraph *g = kly_anim_graph_create("blend");
    uint32_t px = kly_anim_graph_add_param(g, "x", KLY_ANIM_PARAM_FLOAT, 0);
    uint32_t py = kly_anim_graph_add_param(g, "y", KLY_ANIM_PARAM_FLOAT, 0);
    uint32_t b = kly_anim_graph_add_blend(g, type, px, py);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t c = kly_anim_graph_add_clip(g, CLIP_IDLE, true, 1);
        if (type == KLY_MOTION_BLEND_1D) kly_anim_graph_add_child_1d(g, b, c, pos[i].x);
        else if (type == KLY_MOTION_BLEND_DIRECT) kly_anim_graph_add_child_direct(g, b, c, i & 1 ? py : px);
        else kly_anim_graph_add_child_2d(g, b, c, pos[i]);
    }
    uint32_t l = kly_anim_graph_add_layer(g, "Base", KLY_LAYER_OVERRIDE, 1);
    kly_anim_graph_add_state(g, kly_anim_graph_layer_machine(g, l), "s", b);
    KLY_CHECK(kly_anim_graph_finish(g, NULL));
    *motion = b;
    return g;
}

static float wsum(const float *w, uint32_t n) {
    float s = 0;
    for (uint32_t i = 0; i < n; i++) s += w[i];
    return s;
}

KLY_TEST(anim_graph_blend_1d_weights) {
    /* thresholds added out of order: finish sorts them */
    KlyVec2 th[3] = { { 1, 0 }, { -1, 0 }, { 0, 0 } };
    uint32_t b;
    KlyAnimGraph *g = blend_graph(KLY_MOTION_BLEND_1D, th, 3, &b);
    const KlyAnimBlendChild *c = &g->children.data[g->motions.data[b].first_child];
    KLY_EXPECT(c[0].threshold == -1 && c[1].threshold == 0 && c[2].threshold == 1);
    float w[3], p[2] = { 0.25f, 0 };
    kly_anim_blend_weights(g, b, p, w);
    KLY_EXPECT_NEAR(w[0], 0, 1e-6);
    KLY_EXPECT_NEAR(w[1], 0.75, 1e-6);
    KLY_EXPECT_NEAR(w[2], 0.25, 1e-6);
    p[0] = -3; /* clamped below */
    kly_anim_blend_weights(g, b, p, w);
    KLY_EXPECT(w[0] == 1 && w[1] == 0 && w[2] == 0);
    p[0] = 9;
    kly_anim_blend_weights(g, b, p, w);
    KLY_EXPECT(w[2] == 1);
    p[0] = -0.5f;
    kly_anim_blend_weights(g, b, p, w);
    KLY_EXPECT_NEAR(w[0], 0.5, 1e-6);
    KLY_EXPECT_NEAR(w[1], 0.5, 1e-6);
    p[0] = NAN; /* never NaN weights */
    kly_anim_blend_weights(g, b, p, w);
    KLY_EXPECT_NEAR(wsum(w, 3), 1, 1e-6);
    kly_anim_graph_destroy(g);
}

KLY_TEST(anim_graph_blend_2d_simple_directional_weights) {
    /* centre + four directions */
    KlyVec2 pos[5] = { { 0, 0 }, { 0, 1 }, { 1, 0 }, { 0, -1 }, { -1, 0 } };
    uint32_t b;
    KlyAnimGraph *g = blend_graph(KLY_MOTION_BLEND_2D_SIMPLE, pos, 5, &b);
    float w[5], p[2] = { 0, 0 };
    kly_anim_blend_weights(g, b, p, w);
    KLY_EXPECT(w[0] == 1); /* at the centre */
    p[0] = 0, p[1] = 0.5f; /* halfway forward: centre and forward */
    kly_anim_blend_weights(g, b, p, w);
    KLY_EXPECT_NEAR(w[0], 0.5, 1e-5);
    KLY_EXPECT_NEAR(w[1], 0.5, 1e-5);
    p[0] = 0.5f, p[1] = 0.5f; /* diagonal: forward + right, triangle with the centre */
    kly_anim_blend_weights(g, b, p, w);
    KLY_EXPECT_NEAR(w[1], 0.5, 1e-5);
    KLY_EXPECT_NEAR(w[2], 0.5, 1e-5);
    KLY_EXPECT_NEAR(w[0], 0.0, 1e-5);
    p[0] = 0.25f, p[1] = 0.25f;
    kly_anim_blend_weights(g, b, p, w);
    KLY_EXPECT_NEAR(w[1], 0.25, 1e-5);
    KLY_EXPECT_NEAR(w[2], 0.25, 1e-5);
    KLY_EXPECT_NEAR(w[0], 0.5, 1e-5);
    p[0] = 2, p[1] = 2; /* outside: scaled onto the edge */
    kly_anim_blend_weights(g, b, p, w);
    KLY_EXPECT_NEAR(w[1], 0.5, 1e-5);
    KLY_EXPECT_NEAR(w[2], 0.5, 1e-5);
    KLY_EXPECT_NEAR(wsum(w, 5), 1, 1e-5);
    kly_anim_graph_destroy(g);
    /* without a centre motion, the input is scaled out to its neighbours */
    KlyVec2 dirs[4] = { { 0, 1 }, { 1, 0 }, { 0, -1 }, { -1, 0 } };
    g = blend_graph(KLY_MOTION_BLEND_2D_SIMPLE, dirs, 4, &b);
    p[0] = 0.1f, p[1] = 0.3f;
    kly_anim_blend_weights(g, b, p, w);
    KLY_EXPECT_NEAR(w[0], 0.75, 1e-5);
    KLY_EXPECT_NEAR(w[1], 0.25, 1e-5);
    kly_anim_graph_destroy(g);
}

KLY_TEST(anim_graph_blend_2d_freeform_weights) {
    /* Gradient band interpolation (Johansen): at an example, its weight is 1. */
    KlyVec2 pos[5] = { { 0, 0 }, { 0, 1 }, { 1, 0 }, { 0, 2 }, { -1, 0 } };
    for (int mode = 0; mode < 2; mode++) {
        uint32_t b;
        KlyAnimGraph *g = blend_graph(mode ? KLY_MOTION_BLEND_2D_CARTESIAN : KLY_MOTION_BLEND_2D_DIRECTIONAL, pos, 5, &b);
        float w[5];
        for (uint32_t i = 0; i < 5; i++) {
            float p[2] = { pos[i].x, pos[i].y };
            kly_anim_blend_weights(g, b, p, w);
            for (uint32_t k = 0; k < 5; k++) KLY_EXPECT_NEAR(w[k], k == i ? 1.0 : 0.0, 1e-5);
        }
        /* between forward (0,1) and fast forward (0,2): linear in magnitude */
        float p[2] = { 0, 1.5f };
        kly_anim_blend_weights(g, b, p, w);
        KLY_EXPECT_NEAR(w[1], 0.5, 1e-4);
        KLY_EXPECT_NEAR(w[3], 0.5, 1e-4);
        KLY_EXPECT_NEAR(wsum(w, 5), 1, 1e-5);
        kly_anim_graph_destroy(g);
    }
    /* polar vs cartesian differ off the axes: halfway in angle between
     * forward and right, polar keeps the magnitude-1 motions only */
    uint32_t b;
    KlyAnimGraph *g = blend_graph(KLY_MOTION_BLEND_2D_DIRECTIONAL, pos, 5, &b);
    float w[5], p[2] = { 0.70710678f, 0.70710678f };
    kly_anim_blend_weights(g, b, p, w);
    KLY_EXPECT_NEAR(w[1], 0.5, 1e-3);
    KLY_EXPECT_NEAR(w[2], 0.5, 1e-3);
    KLY_EXPECT_NEAR(w[0], 0.0, 1e-3);
    kly_anim_graph_destroy(g);
    g = blend_graph(KLY_MOTION_BLEND_2D_CARTESIAN, pos, 5, &b);
    kly_anim_blend_weights(g, b, p, w);
    KLY_EXPECT(w[0] > 0.01f); /* the chord passes inside the circle: some centre weight */
    kly_anim_graph_destroy(g);
}

KLY_TEST(anim_graph_blend_direct_weights) {
    KlyVec2 unused[3] = { { 0, 0 }, { 0, 0 }, { 0, 0 } };
    uint32_t b;
    KlyAnimGraph *g = blend_graph(KLY_MOTION_BLEND_DIRECT, unused, 3, &b);
    float w[3], p[2] = { 0.3f, 0.9f };
    kly_anim_blend_weights(g, b, p, w);
    KLY_EXPECT_NEAR(w[0], 0.3, 1e-6); /* x */
    KLY_EXPECT_NEAR(w[1], 0.9, 1e-6); /* y */
    KLY_EXPECT_NEAR(w[2], 0.3, 1e-6); /* x again: unnormalised */
    p[0] = -1;
    kly_anim_blend_weights(g, b, p, w);
    KLY_EXPECT(w[0] == 0);
    kly_anim_graph_destroy(g);
}

/* ---- state machines ---- */

KLY_TEST(anim_graph_transition_timing_is_exact) {
    World w;
    world_init(&w, 0);
    kly_anim_library_add_graph(w.lib, GRAPH, locomotion_graph());
    KlyEntity e = spawn(&w, GRAPH, 0);
    KLY_REQUIRE(kly_animator_init(w.anim, e));
    KLY_EXPECT(kly_animator_set(w.ecs, e, "speed", 1.0f));
    tick(&w, 1); /* idle -> walk fires at the start of the tick */
    const KlyAnimLayerState *ls = layer_of(&w, e, 0);
    KLY_EXPECT_EQ_INT(ls->state, 0);
    KLY_EXPECT_EQ_INT(ls->next_state, 1);
    KLY_EXPECT_NEAR(ls->elapsed, DT, 1e-7);
    KLY_EXPECT_NEAR(ls->duration, 0.2, 1e-7);
    tick(&w, 11); /* 12 ticks = 0.2 s: done */
    ls = layer_of(&w, e, 0);
    KLY_EXPECT_EQ_INT(ls->transition, -1);
    KLY_EXPECT_EQ_INT(ls->state, 1);
    KLY_EXPECT_NEAR(ls->time, 0.2, 1e-5); /* walk is 1 s long, entered at offset 0 */
    /* walk -> run at exit time 0.51 when "run" is set: the crossing is mid-tick */
    kly_animator_trigger(w.ecs, e, "run");
    float before = ls->time;
    uint32_t ticks = 0;
    while (layer_of(&w, e, 0)->transition < 0 && ticks < 120) tick(&w, 1), ticks++;
    ls = layer_of(&w, e, 0);
    float now = ls->time; /* the source keeps playing */
    KLY_EXPECT(before < 0.51f && now >= 0.51f && now - DT < 0.51f);
    KLY_EXPECT_NEAR(ls->elapsed, now - 0.51f, 2e-6); /* the rest of the tick after the crossing */
    KLY_EXPECT_NEAR(ls->next_time, (now - 0.51f) / 0.5f, 4e-6); /* run is 0.5 s long */
    float v;
    KLY_EXPECT(kly_animator_get(w.ecs, e, "run", &v) && v == 0.0f); /* trigger consumed */
    /* pose = lerp(walk, run, elapsed / duration) for b1.x */
    float wt = ls->elapsed / 0.25f;
    float walk_b1 = now, run_b1 = 2.0f * ls->next_time;
    KLY_EXPECT_NEAR(bone_x(&w, e, 1), walk_b1 + (run_b1 - walk_b1) * wt, 1e-4);
    /* completes on the tick elapsed reaches 0.25 */
    float el = ls->elapsed;
    uint32_t more = 0;
    while (layer_of(&w, e, 0)->transition >= 0 && more < 60) tick(&w, 1), more++;
    KLY_EXPECT_EQ_INT(more, (uint32_t)ceilf((0.25f - el) / DT - 1e-4f));
    KLY_EXPECT_EQ_INT(layer_of(&w, e, 0)->state, 2);
    world_free(&w);
}

KLY_TEST(anim_graph_any_state_and_exit_time_back) {
    World w;
    world_init(&w, 0);
    kly_anim_library_add_graph(w.lib, GRAPH, locomotion_graph());
    KlyEntity e = spawn(&w, GRAPH, 0);
    tick(&w, 1); /* initialises */
    KLY_EXPECT(kly_animator_set_bool(w.ecs, e, "wave", true));
    tick(&w, 1);
    const KlyAnimLayerState *ls = layer_of(&w, e, 0);
    KLY_EXPECT_EQ_INT(ls->next_state, 3);
    /* the any-state transition doesn't restart itself while wave stays on */
    tick(&w, 40);
    ls = layer_of(&w, e, 0);
    KLY_EXPECT_EQ_INT(ls->state, 3);
    KLY_EXPECT_EQ_INT(ls->transition, -1);
    kly_animator_set_bool(w.ecs, e, "wave", false);
    /* wave (2 s, not looping) returns to idle at exit time 1.0 */
    uint32_t n = 0;
    while (layer_of(&w, e, 0)->state == 3 && n < 400) tick(&w, 1), n++;
    KLY_EXPECT_EQ_INT(layer_of(&w, e, 0)->state, 0);
    KLY_EXPECT(n > 60 && n < 130);
    world_free(&w);
}

/* A -> B (source interruption, ordered) and interruptions by B's own
 * transitions: frozen sources. */
static KlyAnimGraph *interrupt_graph(KlyAnimInterruption src, bool ordered) {
    KlyAnimGraph *g = kly_anim_graph_create("int");
    uint32_t go = kly_anim_graph_add_param(g, "go", KLY_ANIM_PARAM_INT, 0);
    uint32_t l = kly_anim_graph_add_layer(g, "Base", KLY_LAYER_OVERRIDE, 1);
    uint32_t m = kly_anim_graph_layer_machine(g, l);
    uint32_t a = kly_anim_graph_add_state(g, m, "A", kly_anim_graph_add_clip(g, CLIP_IDLE, true, 1));
    uint32_t b = kly_anim_graph_add_state(g, m, "B", kly_anim_graph_add_clip(g, CLIP_WALK, true, 1));
    uint32_t c = kly_anim_graph_add_state(g, m, "C", kly_anim_graph_add_clip(g, CLIP_RUN, true, 1));
    KlyAnimTransitionDesc d = { .duration = 0.5f, .fixed_duration = true, .interruption = src, .ordered_interruption = ordered };
    /* priority: A->C (go == 2) first, then A->B (go == 1), then A->C (go == 3) */
    uint32_t t = kly_anim_graph_add_transition(g, l, a, c, &d);
    kly_anim_graph_add_condition(g, t, go, KLY_COND_EQUALS, 2);
    t = kly_anim_graph_add_transition(g, l, a, b, &d);
    kly_anim_graph_add_condition(g, t, go, KLY_COND_EQUALS, 1);
    t = kly_anim_graph_add_transition(g, l, a, c, &d);
    kly_anim_graph_add_condition(g, t, go, KLY_COND_EQUALS, 3);
    t = kly_anim_graph_add_transition(g, l, b, c, &d);
    kly_anim_graph_add_condition(g, t, go, KLY_COND_EQUALS, 4);
    KLY_CHECK(kly_anim_graph_finish(g, NULL));
    return g;
}

static uint32_t run_interrupt(KlyAnimInterruption src, bool ordered, int go2) {
    World w;
    world_init(&w, 0);
    kly_anim_library_add_graph(w.lib, GRAPH, interrupt_graph(src, ordered));
    KlyEntity e = spawn(&w, GRAPH, 0);
    kly_animator_init(w.anim, e);
    kly_animator_set(w.ecs, e, "go", 1);
    tick(&w, 6); /* in A -> B */
    kly_animator_set(w.ecs, e, "go", (float)go2);
    tick(&w, 1);
    const KlyAnimLayerState *ls = layer_of(&w, e, 0);
    uint32_t r = ls->transition >= 0 ? ls->next_state : ls->state;
    if (r == 2) { /* interrupted: frozen source */
        KLY_EXPECT(ls->frozen);
        KLY_EXPECT_EQ_INT(ls->frozen_state, 0);
        KLY_EXPECT_EQ_INT(ls->frozen_next, 1);
        KLY_EXPECT_NEAR(ls->frozen_weight, 6 * DT / 0.5f, 1e-5);
        KLY_EXPECT_NEAR(ls->elapsed, DT, 1e-6);
    }
    world_free(&w);
    return r;
}

KLY_TEST(anim_graph_interruption_rules) {
    /* none: nothing interrupts */
    KLY_EXPECT_EQ_INT(run_interrupt(KLY_INTERRUPT_NONE, false, 2), 1);
    KLY_EXPECT_EQ_INT(run_interrupt(KLY_INTERRUPT_NONE, false, 4), 1);
    /* source: A's other transitions interrupt, B's don't */
    KLY_EXPECT_EQ_INT(run_interrupt(KLY_INTERRUPT_SOURCE, false, 2), 2);
    KLY_EXPECT_EQ_INT(run_interrupt(KLY_INTERRUPT_SOURCE, false, 3), 2);
    KLY_EXPECT_EQ_INT(run_interrupt(KLY_INTERRUPT_SOURCE, false, 4), 1);
    /* ordered: only higher-priority source transitions (A->C on go == 2) */
    KLY_EXPECT_EQ_INT(run_interrupt(KLY_INTERRUPT_SOURCE, true, 2), 2);
    KLY_EXPECT_EQ_INT(run_interrupt(KLY_INTERRUPT_SOURCE, true, 3), 1);
    /* destination: B's transitions */
    KLY_EXPECT_EQ_INT(run_interrupt(KLY_INTERRUPT_DESTINATION, false, 4), 2);
    KLY_EXPECT_EQ_INT(run_interrupt(KLY_INTERRUPT_DESTINATION, false, 2), 1);
    KLY_EXPECT_EQ_INT(run_interrupt(KLY_INTERRUPT_SOURCE_THEN_DESTINATION, false, 4), 2);
    KLY_EXPECT_EQ_INT(run_interrupt(KLY_INTERRUPT_DESTINATION_THEN_SOURCE, false, 3), 2);
}

KLY_TEST(anim_graph_sub_state_machines_flatten) {
    KlyAnimGraph *g = kly_anim_graph_create("sub");
    uint32_t go = kly_anim_graph_add_param(g, "go", KLY_ANIM_PARAM_BOOL, 0);
    uint32_t l = kly_anim_graph_add_layer(g, "Base", KLY_LAYER_OVERRIDE, 1);
    uint32_t root = kly_anim_graph_layer_machine(g, l);
    uint32_t idle = kly_anim_graph_add_state(g, root, "idle", kly_anim_graph_add_clip(g, CLIP_IDLE, true, 1));
    uint32_t sub = kly_anim_graph_add_machine(g, root, "Moving");
    uint32_t walk = kly_anim_graph_add_state(g, sub, "walk", kly_anim_graph_add_clip(g, CLIP_WALK, true, 1));
    uint32_t run = kly_anim_graph_add_state(g, sub, "run", kly_anim_graph_add_clip(g, CLIP_RUN, true, 1));
    kly_anim_graph_set_default(g, sub, run);
    KlyAnimTransitionDesc d = { .duration = 0, .fixed_duration = true };
    uint32_t t = kly_anim_graph_add_transition(g, l, idle, KLY_ANIM_FROM_MACHINE | sub, &d);
    kly_anim_graph_add_condition(g, t, go, KLY_COND_IF, 0);
    /* the machine's own transition: any state inside leaves when !go */
    t = kly_anim_graph_add_transition(g, l, KLY_ANIM_FROM_MACHINE | sub, KLY_ANIM_TO_EXIT, &d);
    kly_anim_graph_add_condition(g, t, go, KLY_COND_IF_NOT, 0);
    KLY_REQUIRE(kly_anim_graph_finish(g, NULL));
    KLY_EXPECT_EQ_INT(g->transitions.data[0].to, run); /* the machine's default */
    (void)walk;
    World w;
    world_init(&w, 0);
    kly_anim_library_add_graph(w.lib, GRAPH, g);
    KlyEntity e = spawn(&w, GRAPH, 0);
    kly_animator_init(w.anim, e);
    kly_animator_set_bool(w.ecs, e, "go", true);
    tick(&w, 1);
    KLY_EXPECT_EQ_INT(layer_of(&w, e, 0)->state, run); /* zero duration: done in the tick */
    kly_animator_set_bool(w.ecs, e, "go", false);
    tick(&w, 1);
    KLY_EXPECT_EQ_INT(layer_of(&w, e, 0)->state, idle); /* exit -> the root's default */
    world_free(&w);
}

/* ---- layers ---- */

KLY_TEST(anim_graph_layers_masks_additive_and_sync) {
    KlyAnimGraph *g = kly_anim_graph_create("layers");
    uint32_t base = kly_anim_graph_add_layer(g, "Base", KLY_LAYER_OVERRIDE, 1);
    uint32_t sw = kly_anim_graph_add_state(g, kly_anim_graph_layer_machine(g, base), "walk", kly_anim_graph_add_clip(g, CLIP_WALK, true, 1));
    /* override layer masked to b2 and below: wave */
    uint32_t arms = kly_anim_graph_add_layer(g, "Arms", KLY_LAYER_OVERRIDE, 1);
    kly_anim_graph_add_state(g, kly_anim_graph_layer_machine(g, arms), "wave", kly_anim_graph_add_clip(g, CLIP_WAVE, true, 1));
    kly_anim_graph_set_layer_mask(g, arms, "b2", true);
    /* additive layer: run (relative to rest) at half weight */
    uint32_t add = kly_anim_graph_add_layer(g, "Add", KLY_LAYER_ADDITIVE, 0.5f);
    kly_anim_graph_add_state(g, kly_anim_graph_layer_machine(g, add), "run", kly_anim_graph_add_clip(g, CLIP_RUN, true, 1));
    /* synced layer following Base with idle in place of walk, weight 0 */
    uint32_t syn = kly_anim_graph_add_layer(g, "Sync", KLY_LAYER_OVERRIDE, 0);
    kly_anim_graph_set_layer_sync(g, syn, base);
    kly_anim_graph_sync_motion(g, syn, sw, kly_anim_graph_add_clip(g, CLIP_IDLE, true, 1));
    KLY_REQUIRE(kly_anim_graph_finish(g, NULL));
    World w;
    world_init(&w, 0);
    kly_anim_library_add_graph(w.lib, GRAPH, g);
    KlyEntity e = spawn(&w, GRAPH, 0);
    tick(&w, 15); /* t = 0.25 s */
    float t = 15 * DT;
    /* b1: walk 0.25 + additive run delta (rest x = 0): 0.5 * (2 * t / 0.5 mod) */
    float run_phase = t / 0.5f - floorf(t / 0.5f);
    KLY_EXPECT_NEAR(bone_x(&w, e, 1), t + 0.5f * 2.0f * run_phase, 1e-4);
    /* b2: masked override (wave at 1 s length? wave clip is 2 s: x = t / 2) */
    KLY_EXPECT_NEAR(bone_x(&w, e, 2), t / 2.0f, 1e-4);
    /* b3 (child of b2) is in the mask too and at rest */
    KLY_EXPECT_NEAR(bone_x(&w, e, 3), 0.0f, 1e-6);
    /* the synced layer follows Base's state; full weight replaces walk with idle */
    KlyAnimator *an = kly_get_mut(w.ecs, e, KlyAnimator);
    KLY_EXPECT_EQ_INT(an->layers.data[3].state, sw);
    an->layers.data[3].weight = 1.0f;
    an->layers.data[1].weight = 0.0f;
    an->layers.data[2].weight = 0.0f;
    tick(&w, 1);
    KLY_EXPECT_NEAR(bone_x(&w, e, 1), 0.0f, 1e-5);
    world_free(&w);
}

/* ---- root motion and events ---- */

KLY_TEST(anim_graph_root_motion_and_events) {
    KlyAnimGraph *g = locomotion_graph();
    World w;
    world_init(&w, 0);
    kly_anim_library_add_graph(w.lib, GRAPH, g);
    KlyEntity e = spawn(&w, GRAPH, 0);
    KlyAnimator *an = kly_get_mut(w.ecs, e, KlyAnimator);
    an->root_motion = KLY_ROOT_MOTION_XZ;
    an->root_bone = 0;
    kly_animator_init(w.anim, e);
    kly_animator_set(w.ecs, e, "speed", 1);
    uint32_t steps = 0;
    float weight_sum = 0;
    for (int i = 0; i < 72; i++) { /* 1.2 s */
        tick(&w, 1);
        uint32_t n;
        const KlyAnimEvent *ev = kly_anim_events(w.anim, &n);
        for (uint32_t k = 0; k < n; k++)
            if (strcmp(ev[k].name, "step") == 0) steps++, weight_sum += ev[k].weight;
    }
    /* walk entered at 0, blended in over 0.2 s; after 1.2 s the step at walk
     * time 0.5 fired once, at full weight */
    KLY_EXPECT_EQ_INT(steps, 1);
    KLY_EXPECT_NEAR(weight_sum, 1.0, 1e-5);
    /* root motion: walk moves 1 m/s; during the blend in only its weight */
    const KlyTransform *t = kly_get(w.ecs, e, KlyTransform);
    float expect = 0;
    for (int i = 1; i <= 72; i++) {
        float el = i * DT;
        float wgt = el >= 0.2f - 1e-6f ? 1.0f : el / 0.2f;
        expect += DT * wgt;
    }
    KLY_EXPECT_NEAR(t->pos.z, expect, 2e-3);
    /* the pose keeps the root in place */
    KLY_EXPECT_NEAR(kly_anim_pose(w.anim, e)->local[0].pos.z, 0.0f, 1e-5);
    world_free(&w);
}

/* ---- the animation graph type ---- */

typedef struct GEnv {
    KlyTypeRegistry *types;
    KlyGraphRegistry *reg;
    const KlyGraphType *type;
} GEnv;

static GEnv genv(void) {
    GEnv e;
    e.types = kly_types_create();
    e.reg = kly_graph_registry_create(e.types);
    e.type = kly_anim_graph_type_register(e.reg);
    return e;
}

static void genv_free(GEnv *e) {
    kly_graph_registry_destroy(e->reg);
    kly_types_destroy(e->types);
}

static KlyGraphId add(KlyGraph *g, const char *type, const void *props) {
    KlyGraphId id = kly_graph_add_node(g, type, kly_v2(0, 0));
    if (props) kly_graph_set_props(g, id, props);
    return id;
}

/* The locomotion graph's idle/walk part, plus a 1D tree, as a .kgraph. */
static KlyGraph *kgraph_locomotion(GEnv *e, KlyGraphId *ids) {
    KlyGraph *g = kly_graph_create(e->type);
    ids[0] = add(g, "anim.parameter", &(KlyAnimNodeParameter){ .name = "speed" });
    ids[1] = add(g, "anim.parameter", &(KlyAnimNodeParameter){ .name = "jump", .type = "trigger" });
    ids[2] = add(g, "anim.layer", &(KlyAnimNodeLayer){ .name = "Base", .weight = 1 });
    ids[3] = add(g, "anim.state", &(KlyAnimNodeState){ .name = "idle", .speed = 1 });
    ids[4] = add(g, "anim.state", &(KlyAnimNodeState){ .name = "move", .speed = 1 });
    ids[5] = add(g, "anim.clip", &(KlyAnimNodeClip){ .clip = CLIP_IDLE, .loop = true, .speed = 1 });
    KlyAnimNodeBlend1D b = { .param = "speed" };
    float th[2] = { 0.5f, 2.0f };
    b.thresholds.data = th, b.thresholds.len = b.thresholds.cap = 2;
    ids[6] = add(g, "anim.blend1d", &b);
    ids[7] = add(g, "anim.clip", &(KlyAnimNodeClip){ .clip = CLIP_WALK, .loop = true, .speed = 1 });
    ids[8] = add(g, "anim.clip", &(KlyAnimNodeClip){ .clip = CLIP_RUN, .loop = true, .speed = 1 });
    ids[9] = add(g, "anim.transition", &(KlyAnimNodeTransition){ .duration = 0.2f, .fixed_duration = true,
                                                                   .conditions = "speed > 0.1 && jump", .exit_time = 0.75f });
    ids[10] = add(g, "anim.transition", &(KlyAnimNodeTransition){ .duration = 0.2f, .fixed_duration = true,
                                                                    .conditions = "speed < 0.1", .exit_time = 0.75f,
                                                                    .interruption = "destination" });
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, ids[2], "states", ids[3], "parent", NULL), KLY_GRAPH_CONNECTED);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, ids[2], "states", ids[4], "parent", NULL), KLY_GRAPH_CONNECTED);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, ids[5], "motion", ids[3], "motion", NULL), KLY_GRAPH_CONNECTED);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, ids[6], "motion", ids[4], "motion", NULL), KLY_GRAPH_CONNECTED);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, ids[7], "motion", ids[6], "child0", NULL), KLY_GRAPH_CONNECTED);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, ids[8], "motion", ids[6], "child1", NULL), KLY_GRAPH_CONNECTED);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, ids[3], "exit", ids[9], "from", NULL), KLY_GRAPH_CONNECTED);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, ids[9], "to", ids[4], "enter", NULL), KLY_GRAPH_CONNECTED);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, ids[4], "exit", ids[10], "from", NULL), KLY_GRAPH_CONNECTED);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, ids[10], "to", ids[3], "enter", NULL), KLY_GRAPH_CONNECTED);
    return g;
}

KLY_TEST(anim_graph_kgraph_compiles_to_runtime_data) {
    GEnv e = genv();
    KLY_REQUIRE(e.type != NULL);
    KlyGraphId ids[11];
    KlyGraph *g = kgraph_locomotion(&e, ids);
    KlyGraphDiagList diags = { 0 };
    KLY_EXPECT_EQ_INT(kly_graph_validate(g, &diags), 0);
    kly_vec_clear(&diags);
    KlyAnimGraph *ag = kly_anim_graph_compile(g, &diags);
    for (uint32_t i = 0; i < diags.len; i++) fprintf(stderr, "    diag node %u: %s\n", diags.data[i].node, diags.data[i].msg);
    KLY_REQUIRE(ag != NULL);
    KLY_EXPECT_EQ_INT(ag->params.len, 2);
    KLY_EXPECT_EQ_INT(ag->params.data[1].type, KLY_ANIM_PARAM_TRIGGER);
    KLY_EXPECT_EQ_INT(ag->states.len, 2);
    KLY_EXPECT_EQ_INT(ag->transitions.len, 2);
    KLY_EXPECT_EQ_INT(ag->transitions.data[0].condition_count, 2);
    KLY_EXPECT_EQ_INT(ag->transitions.data[1].interruption, KLY_INTERRUPT_DESTINATION);
    KLY_EXPECT_EQ_INT(ag->states.data[1].node, ids[4]);
    const KlyAnimMotion *m = &ag->motions.data[ag->states.data[1].motion];
    KLY_EXPECT_EQ_INT(m->type, KLY_MOTION_BLEND_1D);
    KLY_EXPECT_EQ_INT(m->child_count, 2);
    /* save -> load -> compile gives the same bytes */
    KlyStrBuf text = { 0 };
    kly_graph_save(g, &text);
    KlyGraph *g2 = kly_graph_load(e.reg, kly_sb_str(&text), NULL);
    KLY_REQUIRE(g2 != NULL);
    KlyAnimGraph *ag2 = kly_anim_graph_compile(g2, NULL);
    KLY_REQUIRE(ag2 != NULL);
    KLY_EXPECT_EQ_U64(kly_anim_graph_hash(ag2), kly_anim_graph_hash(ag));
    /* the library compiles .kgraph files it loads (id: the path under the dir) */
    char dir[512], path[600];
    snprintf(dir, sizeof dir, "%s/animgraph_lib", kly_test_tmpdir());
    kly_fs_mkdirs(dir);
    snprintf(path, sizeof path, "%s/hero.kgraph", dir);
    KLY_REQUIRE(kly_fs_write(path, text.data, text.len));
    KlyAnimLibrary *lib = kly_anim_library_create();
    KLY_EXPECT_EQ_INT(kly_anim_library_load_dir(lib, dir), 1);
    const KlyAnimGraph *lg = kly_anim_library_graph(lib, kly_anim_asset_id("hero.kgraph"));
    KLY_REQUIRE(lg != NULL);
    KLY_EXPECT_STR(lg->name, "hero");
    KLY_EXPECT_EQ_INT(lg->states.len, 2);
    kly_anim_library_destroy(lib);
    kly_anim_graph_destroy(ag2);
    kly_graph_destroy(g2);
    kly_sb_free(&text);
    kly_anim_graph_destroy(ag);
    kly_vec_free(&diags);
    kly_graph_destroy(g);
    genv_free(&e);
}

KLY_TEST(anim_graph_kgraph_reports_node_errors) {
    GEnv e = genv();
    KlyGraph *g = kly_graph_create(e.type);
    KlyGraphId layer = add(g, "anim.layer", &(KlyAnimNodeLayer){ .name = "Base", .weight = 1 });
    KlyGraphId s = add(g, "anim.state", &(KlyAnimNodeState){ .name = "a", .speed = 1 });
    KlyGraphId t = add(g, "anim.transition", &(KlyAnimNodeTransition){ .conditions = "nope > 1", .duration = 0.1f });
    kly_graph_connect(g, layer, "states", s, "parent", NULL);
    kly_graph_connect(g, s, "exit", t, "from", NULL);
    kly_graph_connect(g, t, "to", s, "enter", NULL);
    KlyGraphDiagList d = { 0 };
    KlyAnimGraph *ag = kly_anim_graph_compile(g, &d);
    KLY_EXPECT(ag == NULL);
    KLY_EXPECT(kly_graph_diag_count(&d, 0, t, KLY_GRAPH_ERROR) >= 1); /* unknown parameter */
    /* validation runs first: a state outside any layer (its required pin) */
    KlyGraphId orphan = add(g, "anim.state", &(KlyAnimNodeState){ .name = "b", .speed = 1 });
    kly_vec_clear(&d);
    KLY_EXPECT(kly_anim_graph_compile(g, &d) == NULL);
    KLY_EXPECT(kly_graph_diag_count(&d, 0, orphan, KLY_GRAPH_ERROR) >= 1);
    kly_vec_free(&d);
    kly_graph_destroy(g);
    genv_free(&e);
}

KLY_TEST(anim_graph_inspection_preview_and_live_debug) {
    GEnv ge = genv();
    KlyGraphId ids[11];
    KlyGraph *kg = kgraph_locomotion(&ge, ids);
    KlyAnimGraph *ag = kly_anim_graph_compile(kg, NULL);
    KLY_REQUIRE(ag != NULL);
    World w;
    world_init(&w, 0);
    kly_anim_library_add_graph(w.lib, GRAPH, ag);
    KlyEntity e = spawn(&w, GRAPH, 0);
    tick(&w, 1);
    kly_animator_set(w.ecs, e, "speed", 1.25f);
    kly_animator_trigger(w.ecs, e, "jump");
    tick(&w, 3);
    KlyAnimLayerInfo li[2];
    KLY_REQUIRE(kly_animator_inspect(w.anim, e, li, 2) == 1);
    KLY_EXPECT_STR(li[0].state_name, "idle");
    KLY_EXPECT_STR(li[0].next_state_name, "move");
    KLY_EXPECT_NEAR(li[0].progress, 3 * DT / 0.2f, 1e-5);
    /* the 1D tree at speed 1.25: walk and run half each */
    float mw[16];
    uint32_t nm = kly_animator_motion_weights(w.anim, e, mw, 16);
    KLY_REQUIRE(nm == ag->motions.len);
    const KlyAnimMotion *tree = &ag->motions.data[ag->states.data[1].motion];
    uint32_t walk_m = ag->children.data[tree->first_child].motion;
    KLY_EXPECT_NEAR(mw[walk_m], 0.5f * li[0].progress, 1e-4);
    /* live debug: active state, transition progress, parameter values, weights */
    KlyGraphDebugReport reps[32];
    uint32_t n = kly_animator_debug(w.anim, e, 77, reps, 32);
    KlyGraphDebug *dbg = kly_graph_debug_create();
    for (uint32_t i = 0; i < n; i++) kly_graph_debug_apply(dbg, &reps[i]);
    KLY_EXPECT(kly_graph_debug_active(dbg, ids[3], 0));
    KLY_EXPECT(kly_graph_debug_active(dbg, ids[4], 0));
    KLY_EXPECT(kly_graph_debug_active(dbg, ids[9], 0));
    KLY_EXPECT(!kly_graph_debug_active(dbg, ids[10], 0));
    KlyGraphValue v;
    KLY_EXPECT(kly_graph_debug_pin(dbg, ids[0], "value", &v) && v.kind == KLY_GRAPH_VALUE_FLOAT && v.f[0] == 1.25f);
    KLY_EXPECT(kly_graph_debug_pin(dbg, ids[9], "progress", &v) && v.f[0] > 0.0f);
    KLY_EXPECT(kly_graph_debug_pin(dbg, ids[7], "weight", &v) && v.f[0] > 0.0f);
    kly_graph_debug_destroy(dbg);
    /* preview: jump straight into a state, or cross-fade by script */
    KLY_EXPECT(kly_animator_play(w.anim, e, 0, "move", 0.5f));
    tick(&w, 1);
    kly_animator_inspect(w.anim, e, li, 2);
    KLY_EXPECT_STR(li[0].state_name, "move");
    KLY_EXPECT(li[0].transition < 0);
    KLY_EXPECT(kly_animator_cross_fade(w.anim, e, 0, "idle", 0.5f, 0.0f));
    tick(&w, 6);
    kly_animator_inspect(w.anim, e, li, 2);
    KLY_EXPECT_STR(li[0].next_state_name, "idle");
    KLY_EXPECT_NEAR(li[0].progress, 6 * DT / 0.5f, 1e-5);
    KLY_EXPECT(!kly_animator_play(w.anim, e, 0, "nope", 0));
    world_free(&w);
    kly_graph_destroy(kg);
    genv_free(&ge);
}

/* ---- saves and determinism ---- */

KLY_TEST(anim_graph_save_load_mid_transition_continues_identically) {
    World a, b;
    world_init(&a, 0);
    world_init(&b, 0);
    kly_anim_library_add_graph(a.lib, GRAPH, interrupt_graph(KLY_INTERRUPT_SOURCE, false));
    kly_anim_library_add_graph(b.lib, GRAPH, interrupt_graph(KLY_INTERRUPT_SOURCE, false));
    KlyEntity ea = spawn(&a, GRAPH, 0);
    kly_animator_init(a.anim, ea);
    kly_animator_set(a.ecs, ea, "go", 1);
    tick(&a, 7);
    kly_animator_set(a.ecs, ea, "go", 2); /* interrupt: frozen source, mid-transition */
    tick(&a, 3);
    KLY_EXPECT(layer_of(&a, ea, 0)->frozen);
    /* save the component (reflected binary), load into a fresh world */
    KlySerialCtx sc = kly_serial_ctx(kly_ecs_types(a.ecs));
    KlyBinWriter wr = { 0 };
    kly_serial_write_bin(&sc, (KlyTypeId)KLY_ID(KlyAnimator), kly_get(a.ecs, ea, KlyAnimator), NULL, &wr);
    KlyEntity eb = spawn(&b, GRAPH, 0);
    KlySerialCtx sb = kly_serial_ctx(kly_ecs_types(b.ecs));
    KlyBinReader rd = kly_bin_reader(wr.bytes.data, wr.bytes.len);
    KLY_REQUIRE(kly_serial_read_bin(&sb, (KlyTypeId)KLY_ID(KlyAnimator), kly_get_mut(b.ecs, eb, KlyAnimator), &rd));
    for (int i = 0; i < 40; i++) {
        tick(&a, 1);
        tick(&b, 1);
        const KlyPose *pa = kly_anim_pose(a.anim, ea), *pb = kly_anim_pose(b.anim, eb);
        KLY_REQUIRE(pa && pb);
        KLY_EXPECT_EQ_U64(kly_pose_hash(pa, 0), kly_pose_hash(pb, 0));
        KLY_EXPECT(memcmp(layer_of(&a, ea, 0), layer_of(&b, eb, 0), sizeof(KlyAnimLayerState)) == 0);
    }
    KLY_EXPECT_EQ_INT(layer_of(&a, ea, 0)->state, 2);
    kly_bin_free(&wr);
    world_free(&a);
    world_free(&b);
}

/* ---- chained snapshots, additive references, layer root motion, reverse
 * exit times, Unity-style exits, sync timing, cooked graphs ---- */

#define CLIP_CONST(i) (0xc0de00ull + (uint64_t)(i))

/* Clips holding b1 at x = value (constant over 1 s). */
static void add_const_clip(KlyAnimLibrary *lib, uint32_t i, float value) {
    KlyClip c;
    kly_clip_init(&c, "const");
    c.guid = CLIP_CONST(i), c.start = 0, c.end = 1;
    linear(&kly_clip_channel(&c, "bone:b1.loc", 0)->curve, 0, value, 1, value);
    kly_anim_library_add_clip(lib, &c);
    kly_clip_free(&c);
}

/* States S0..S7 (b1 x = 1..8); Si -> Si+1 when go == i + 1, interrupted by
 * the destination's transitions: every step interrupts the running one. */
static KlyAnimGraph *chain_graph(void) {
    KlyAnimGraph *g = kly_anim_graph_create("chain");
    uint32_t go = kly_anim_graph_add_param(g, "go", KLY_ANIM_PARAM_INT, 0);
    uint32_t l = kly_anim_graph_add_layer(g, "Base", KLY_LAYER_OVERRIDE, 1);
    uint32_t m = kly_anim_graph_layer_machine(g, l);
    uint32_t st[8];
    for (uint32_t i = 0; i < 8; i++) {
        char name[8];
        snprintf(name, sizeof name, "S%u", i);
        st[i] = kly_anim_graph_add_state(g, m, name, kly_anim_graph_add_clip(g, CLIP_CONST(i), true, 1));
    }
    KlyAnimTransitionDesc d = { .duration = 1.0f, .fixed_duration = true, .interruption = KLY_INTERRUPT_DESTINATION };
    for (uint32_t i = 0; i + 1 < 8; i++) {
        uint32_t t = kly_anim_graph_add_transition(g, l, st[i], st[i + 1], &d);
        kly_anim_graph_add_condition(g, t, go, KLY_COND_EQUALS, (float)(i + 1));
    }
    KLY_CHECK(kly_anim_graph_finish(g, NULL));
    return g;
}

KLY_TEST(anim_graph_repeated_interruptions_chain_snapshots) {
    World w;
    world_init(&w, 0);
    for (uint32_t i = 0; i < 8; i++) add_const_clip(w.lib, i, (float)(i + 1));
    kly_anim_library_add_graph(w.lib, GRAPH, chain_graph());
    KlyEntity e = spawn(&w, GRAPH, 0);
    kly_animator_init(w.anim, e);
    /* a model of the chain: base pair (a, b, wb) and links (value, weight) */
    float a = 1, b = 0, wb = 0, lv[KLY_ANIM_MAX_FROZEN_LINKS], lw[KLY_ANIM_MAX_FROZEN_LINKS];
    uint32_t links = 0;
    bool frozen = false;
    for (uint32_t step = 1; step <= 7; step++) {
        kly_animator_set(w.ecs, e, "go", (float)step);
        tick(&w, 6);
        /* this step's transition started 6 ticks ago (the first tick of the step) */
        float wt = 6 * DT;
        float dest = (float)(step + 1);
        if (step >= 2) {
            /* the step interrupted the running transition at its weight 6 dt */
            if (!frozen) {
                frozen = true;
                b = (float)step, wb = 6 * DT;
                /* a stays the value before */
            } else {
                if (links == KLY_ANIM_MAX_FROZEN_LINKS) {
                    if (wb >= 0.5f) a = b;
                    b = lv[0], wb = lw[0];
                    for (uint32_t k = 1; k < links; k++) lv[k - 1] = lv[k], lw[k - 1] = lw[k];
                    links--;
                }
                lv[links] = (float)step, lw[links] = 6 * DT;
                links++;
            }
        }
        float src = frozen ? a + (b - a) * wb : (float)step;
        for (uint32_t k = 0; frozen && k < links; k++) src += (lv[k] - src) * lw[k];
        float expect = src + (dest - src) * wt;
        KLY_EXPECT_NEAR(bone_x(&w, e, 1), expect, 1e-4);
        KlyAnimLayerInfo info;
        KLY_REQUIRE(kly_animator_inspect(w.anim, e, &info, 1) == 1);
        KLY_EXPECT_EQ_INT(info.frozen, frozen);
        KLY_EXPECT_EQ_INT(info.frozen_links, links);
    }
    KLY_EXPECT_EQ_INT(links, KLY_ANIM_MAX_FROZEN_LINKS); /* the chain stayed bounded */
    /* save / load mid-chain continues identically */
    World b2;
    world_init(&b2, 0);
    for (uint32_t i = 0; i < 8; i++) add_const_clip(b2.lib, i, (float)(i + 1));
    kly_anim_library_add_graph(b2.lib, GRAPH, chain_graph());
    KlySerialCtx sc = kly_serial_ctx(kly_ecs_types(w.ecs));
    KlyBinWriter wr = { 0 };
    kly_serial_write_bin(&sc, (KlyTypeId)KLY_ID(KlyAnimator), kly_get(w.ecs, e, KlyAnimator), NULL, &wr);
    KlyEntity eb = spawn(&b2, GRAPH, 0);
    KlySerialCtx sb = kly_serial_ctx(kly_ecs_types(b2.ecs));
    KlyBinReader rd = kly_bin_reader(wr.bytes.data, wr.bytes.len);
    KLY_REQUIRE(kly_serial_read_bin(&sb, (KlyTypeId)KLY_ID(KlyAnimator), kly_get_mut(b2.ecs, eb, KlyAnimator), &rd));
    KLY_EXPECT_EQ_INT(kly_get(b2.ecs, eb, KlyAnimator)->frozen_links.len, KLY_ANIM_MAX_FROZEN_LINKS);
    for (int i = 0; i < 30; i++) {
        tick(&w, 1);
        tick(&b2, 1);
        KLY_EXPECT_EQ_U64(kly_pose_hash(kly_anim_pose(w.anim, e), 0), kly_pose_hash(kly_anim_pose(b2.anim, eb), 0));
    }
    /* the transition completes: the chain is gone */
    tick(&w, 60);
    KLY_EXPECT_EQ_INT(layer_of(&w, e, 0)->frozen, false);
    KLY_EXPECT_EQ_INT(kly_get(w.ecs, e, KlyAnimator)->frozen_links.len, 0);
    KLY_EXPECT_NEAR(bone_x(&w, e, 1), 8.0f, 1e-5);
    kly_bin_free(&wr);
    world_free(&b2);
    world_free(&w);
}

/* b1 x = 0.5 + t over 1 s (its first frame isn't the rest pose) */
#define CLIP_OFFSET 0x0ff5e7ull

KLY_TEST(anim_graph_additive_reference_first_frame) {
    for (int ref = 0; ref < 2; ref++) {
        World w;
        world_init(&w, 0);
        KlyClip c;
        kly_clip_init(&c, "offset");
        c.guid = CLIP_OFFSET, c.start = 0, c.end = 1;
        linear(&kly_clip_channel(&c, "bone:b1.loc", 0)->curve, 0, 0.5f, 1, 1.5f);
        kly_anim_library_add_clip(w.lib, &c);
        kly_clip_free(&c);
        KlyAnimGraph *g = kly_anim_graph_create("add");
        uint32_t base = kly_anim_graph_add_layer(g, "Base", KLY_LAYER_OVERRIDE, 1);
        kly_anim_graph_add_state(g, kly_anim_graph_layer_machine(g, base), "idle", kly_anim_graph_add_clip(g, CLIP_IDLE, true, 1));
        uint32_t add = kly_anim_graph_add_layer(g, "Add", KLY_LAYER_ADDITIVE, 0.5f);
        kly_anim_graph_add_state(g, kly_anim_graph_layer_machine(g, add), "off", kly_anim_graph_add_clip(g, CLIP_OFFSET, true, 1));
        KLY_REQUIRE(kly_anim_graph_set_layer_options(
            g, add, &(KlyAnimLayerOptions){ ref ? KLY_ADDITIVE_FIRST_FRAME : KLY_ADDITIVE_REST, KLY_LAYER_ROOT_AUTO, false }));
        KLY_REQUIRE(kly_anim_graph_finish(g, NULL));
        /* the option survives the binary form */
        KlyAnimGraph *back = kly_anim_graph_clone(g);
        KLY_EXPECT_EQ_INT(back->layers.data[1].additive_ref, ref ? KLY_ADDITIVE_FIRST_FRAME : KLY_ADDITIVE_REST);
        kly_anim_graph_destroy(back);
        kly_anim_library_add_graph(w.lib, GRAPH, g);
        KlyEntity e = spawn(&w, GRAPH, 0);
        tick(&w, 15);
        float t = 15 * DT;
        /* rest reference: 0.5 * (0.5 + t); first frame: 0.5 * t */
        KLY_EXPECT_NEAR(bone_x(&w, e, 1), ref ? 0.5f * t : 0.5f * (0.5f + t), 1e-4);
        world_free(&w);
    }
}

/* Base idle (no root motion) and walk on layer 1 (override or additive) at
 * half weight with root motion on: the root moves by that share. */
static float layer_root_distance(KlyAnimLayerBlend blend, KlyAnimLayerRoot root0, KlyAnimLayerRoot root1, float weight) {
    World w;
    world_init(&w, 0);
    KlyAnimGraph *g = kly_anim_graph_create("roots");
    uint32_t base = kly_anim_graph_add_layer(g, "Base", KLY_LAYER_OVERRIDE, 1);
    kly_anim_graph_add_state(g, kly_anim_graph_layer_machine(g, base), "walk0", kly_anim_graph_add_clip(g, CLIP_WALK, true, 1));
    uint32_t l1 = kly_anim_graph_add_layer(g, "Upper", blend, weight);
    kly_anim_graph_add_state(g, kly_anim_graph_layer_machine(g, l1), "run1", kly_anim_graph_add_clip(g, CLIP_RUN, true, 1));
    kly_anim_graph_set_layer_options(g, base, &(KlyAnimLayerOptions){ KLY_ADDITIVE_REST, root0, false });
    kly_anim_graph_set_layer_options(g, l1, &(KlyAnimLayerOptions){ KLY_ADDITIVE_REST, root1, false });
    KLY_CHECK(kly_anim_graph_finish(g, NULL));
    kly_anim_library_add_graph(w.lib, GRAPH, g);
    KlyEntity e = spawn(&w, GRAPH, 0);
    KlyAnimator *an = kly_get_mut(w.ecs, e, KlyAnimator);
    an->root_motion = KLY_ROOT_MOTION_XZ, an->root_bone = 0;
    tick(&w, 30);
    float z = kly_get(w.ecs, e, KlyTransform)->pos.z;
    world_free(&w);
    return z;
}

KLY_TEST(anim_graph_root_motion_from_any_layer) {
    float t = 30 * DT; /* walk: 1 m/s, run: 2 m/s */
    KLY_EXPECT_NEAR(layer_root_distance(KLY_LAYER_OVERRIDE, KLY_LAYER_ROOT_AUTO, KLY_LAYER_ROOT_AUTO, 0.5f), t, 2e-3);
    /* override layer with root motion: lerp(walk, run, 0.5) */
    KLY_EXPECT_NEAR(layer_root_distance(KLY_LAYER_OVERRIDE, KLY_LAYER_ROOT_AUTO, KLY_LAYER_ROOT_ON, 0.5f), 1.5f * t, 2e-3);
    /* additive: walk + 0.5 run */
    KLY_EXPECT_NEAR(layer_root_distance(KLY_LAYER_ADDITIVE, KLY_LAYER_ROOT_AUTO, KLY_LAYER_ROOT_ON, 0.5f), 2.0f * t, 2e-3);
    /* only the upper layer: half its motion (blended over no motion) */
    KLY_EXPECT_NEAR(layer_root_distance(KLY_LAYER_OVERRIDE, KLY_LAYER_ROOT_OFF, KLY_LAYER_ROOT_ON, 0.5f), t, 2e-3);
    KLY_EXPECT_NEAR(layer_root_distance(KLY_LAYER_OVERRIDE, KLY_LAYER_ROOT_OFF, KLY_LAYER_ROOT_AUTO, 0.5f), 0.0f, 1e-6);
}

/* walk (looping) -> idle at exit time `et`, played backwards from `start`:
 * ticks until the transition starts. */
static int reverse_exit_ticks(float et, float start, float cross) {
    World w;
    world_init(&w, 0);
    KlyAnimGraph *g = kly_anim_graph_create("rev");
    uint32_t l = kly_anim_graph_add_layer(g, "Base", KLY_LAYER_OVERRIDE, 1);
    uint32_t m = kly_anim_graph_layer_machine(g, l);
    uint32_t sw = kly_anim_graph_add_state(g, m, "walk", kly_anim_graph_add_clip(g, CLIP_WALK, true, 1));
    uint32_t si = kly_anim_graph_add_state(g, m, "idle", kly_anim_graph_add_clip(g, CLIP_IDLE, true, 1));
    kly_anim_graph_add_transition(g, l, sw, si, &(KlyAnimTransitionDesc){ .duration = 0.1f, .fixed_duration = true,
                                                                           .has_exit_time = true, .exit_time = et });
    KLY_CHECK(kly_anim_graph_finish(g, NULL));
    kly_anim_library_add_graph(w.lib, GRAPH, g);
    KlyEntity e = spawn(&w, GRAPH, 0);
    kly_animator_init(w.anim, e);
    kly_animator_play(w.anim, e, 0, "walk", start);
    kly_get_mut(w.ecs, e, KlyAnimator)->speed = -1.0f;
    int n = 0;
    while (layer_of(&w, e, 0)->transition < 0 && n < 400) tick(&w, 1), n++;
    /* exact timing: the part of the tick after the crossing already counts */
    KLY_EXPECT_NEAR(layer_of(&w, e, 0)->elapsed, n * DT - cross, 1e-4);
    world_free(&w);
    return n;
}

KLY_TEST(anim_graph_exit_times_crossed_backwards) {
    /* from 0.81 down through 0.5: 0.31 s */
    KLY_EXPECT_EQ_INT(reverse_exit_ticks(0.5f, 0.81f, 0.31f), 19);
    /* exit time < 1 fires every loop: from 1.31 the next crossing down is 0.5 */
    KLY_EXPECT_EQ_INT(reverse_exit_ticks(0.5f, 1.31f, 0.81f), 49);
    /* exit time >= 1 fires once, when the time falls through it */
    KLY_EXPECT_EQ_INT(reverse_exit_ticks(1.5f, 2.01f, 0.51f), 31);
}

KLY_TEST(anim_graph_sub_state_machine_exit_evaluates_machine_transitions) {
    KlyAnimGraph *g = kly_anim_graph_create("exit");
    uint32_t go = kly_anim_graph_add_param(g, "go", KLY_ANIM_PARAM_BOOL, 0);
    uint32_t crouch = kly_anim_graph_add_param(g, "crouch", KLY_ANIM_PARAM_TRIGGER, 0);
    uint32_t l = kly_anim_graph_add_layer(g, "Base", KLY_LAYER_OVERRIDE, 1);
    uint32_t root = kly_anim_graph_layer_machine(g, l);
    uint32_t idle = kly_anim_graph_add_state(g, root, "idle", kly_anim_graph_add_clip(g, CLIP_IDLE, true, 1));
    uint32_t low = kly_anim_graph_add_state(g, root, "crouch", kly_anim_graph_add_clip(g, CLIP_RUN, true, 1));
    uint32_t sub = kly_anim_graph_add_machine(g, root, "Moving");
    uint32_t walk = kly_anim_graph_add_state(g, sub, "walk", kly_anim_graph_add_clip(g, CLIP_WALK, true, 1));
    KLY_REQUIRE(kly_anim_graph_set_machine_exit_only(g, sub, true));
    KlyAnimTransitionDesc d = { .duration = 0, .fixed_duration = true };
    uint32_t t = kly_anim_graph_add_transition(g, l, idle, KLY_ANIM_FROM_MACHINE | sub, &d);
    kly_anim_graph_add_condition(g, t, go, KLY_COND_IF, 0);
    t = kly_anim_graph_add_transition(g, l, walk, KLY_ANIM_TO_EXIT, &d); /* the state's exit */
    kly_anim_graph_add_condition(g, t, go, KLY_COND_IF_NOT, 0);
    t = kly_anim_graph_add_transition(g, l, KLY_ANIM_FROM_MACHINE | sub, low, &d); /* the machine node's transition */
    kly_anim_graph_add_condition(g, t, crouch, KLY_COND_IF, 0);
    KLY_REQUIRE(kly_anim_graph_finish(g, NULL));
    KlyAnimGraph *back = kly_anim_graph_clone(g);
    KLY_EXPECT(back->machines.data[sub].exit_only);
    kly_anim_graph_destroy(back);
    World w;
    world_init(&w, 0);
    kly_anim_library_add_graph(w.lib, GRAPH, g);
    KlyEntity e = spawn(&w, GRAPH, 0);
    kly_animator_init(w.anim, e);
    kly_animator_set_bool(w.ecs, e, "go", true);
    tick(&w, 1);
    KLY_EXPECT_EQ_INT(layer_of(&w, e, 0)->state, walk);
    /* exit-only: the machine's transition doesn't apply from inside */
    kly_animator_trigger(w.ecs, e, "crouch");
    tick(&w, 2);
    KLY_EXPECT_EQ_INT(layer_of(&w, e, 0)->state, walk);
    /* leaving through exit takes it (and consumes the trigger) */
    kly_animator_set_bool(w.ecs, e, "go", false);
    tick(&w, 1);
    KLY_EXPECT_EQ_INT(layer_of(&w, e, 0)->state, low);
    float v = 1;
    KLY_EXPECT(kly_animator_get(w.ecs, e, "crouch", &v) && v == 0.0f);
    /* without it the exit goes to the enclosing machine's default */
    kly_animator_play(w.anim, e, 0, "walk", 0);
    tick(&w, 1);
    KLY_EXPECT_EQ_INT(layer_of(&w, e, 0)->state, idle);
    world_free(&w);
}

/* The default (not exit_only): a machine's transitions also apply from
 * inside it, after the state's own. */
KLY_TEST(anim_graph_machine_transitions_apply_inside_by_default) {
    KlyAnimGraph *g = kly_anim_graph_create("inside");
    uint32_t crouch = kly_anim_graph_add_param(g, "crouch", KLY_ANIM_PARAM_TRIGGER, 0);
    uint32_t l = kly_anim_graph_add_layer(g, "Base", KLY_LAYER_OVERRIDE, 1);
    uint32_t root = kly_anim_graph_layer_machine(g, l);
    uint32_t low = kly_anim_graph_add_state(g, root, "crouch", kly_anim_graph_add_clip(g, CLIP_RUN, true, 1));
    uint32_t sub = kly_anim_graph_add_machine(g, root, "Moving");
    uint32_t walk = kly_anim_graph_add_state(g, sub, "walk", kly_anim_graph_add_clip(g, CLIP_WALK, true, 1));
    KlyAnimTransitionDesc d = { .duration = 0, .fixed_duration = true };
    uint32_t t = kly_anim_graph_add_transition(g, l, KLY_ANIM_FROM_MACHINE | sub, low, &d);
    kly_anim_graph_add_condition(g, t, crouch, KLY_COND_IF, 0);
    KLY_REQUIRE(kly_anim_graph_finish(g, NULL));
    KLY_EXPECT(!g->machines.data[sub].exit_only);
    World w;
    world_init(&w, 0);
    kly_anim_library_add_graph(w.lib, GRAPH, g);
    KlyEntity e = spawn(&w, GRAPH, 0);
    kly_animator_init(w.anim, e);
    kly_animator_play(w.anim, e, 0, "walk", 0);
    tick(&w, 1);
    KLY_EXPECT_EQ_INT(layer_of(&w, e, 0)->state, walk);
    kly_animator_trigger(w.ecs, e, "crouch");
    tick(&w, 1);
    KLY_EXPECT_EQ_INT(layer_of(&w, e, 0)->state, low);
    world_free(&w);
}

KLY_TEST(anim_graph_synced_layer_timing) {
    for (int timing = 0; timing < 2; timing++) {
        KlyAnimGraph *g = kly_anim_graph_create("timing");
        uint32_t base = kly_anim_graph_add_layer(g, "Base", KLY_LAYER_OVERRIDE, 1);
        uint32_t sw = kly_anim_graph_add_state(g, kly_anim_graph_layer_machine(g, base), "walk",
                                               kly_anim_graph_add_clip(g, CLIP_WALK, true, 1));
        uint32_t syn = kly_anim_graph_add_layer(g, "Sync", KLY_LAYER_OVERRIDE, 0.5f);
        kly_anim_graph_set_layer_sync(g, syn, base);
        kly_anim_graph_sync_motion(g, syn, sw, kly_anim_graph_add_clip(g, CLIP_RUN, true, 1));
        kly_anim_graph_set_layer_options(g, syn, &(KlyAnimLayerOptions){ KLY_ADDITIVE_REST, KLY_LAYER_ROOT_AUTO, timing != 0 });
        KLY_REQUIRE(kly_anim_graph_finish(g, NULL));
        World w;
        world_init(&w, 0);
        kly_anim_library_add_graph(w.lib, GRAPH, g);
        KlyEntity e = spawn(&w, GRAPH, 0);
        tick(&w, 30);
        /* walk 1 s, run 0.5 s: without timing the base's 1 s; with it 0.75 s */
        float len = timing ? 0.75f : 1.0f;
        KLY_EXPECT_NEAR(layer_of(&w, e, 0)->time, 30 * DT / len, 1e-4);
        KLY_EXPECT_NEAR(layer_of(&w, e, 1)->time, 30 * DT / len, 1e-4);
        world_free(&w);
    }
}

KLY_TEST(anim_graph_cooks_to_the_binary_form) {
    GEnv e = genv();
    KlyGraphId ids[11];
    KlyGraph *g = kgraph_locomotion(&e, ids);
    KlyStrBuf text = { 0 };
    kly_graph_save(g, &text);
    KlyAnimGraph *direct = kly_anim_graph_compile(g, NULL);
    KLY_REQUIRE(direct != NULL);
    KlyStrBuf payload = { 0 };
    char err[256];
    KLY_REQUIRE(kly_anim_graph_cook(kly_sb_str(&text), &payload, err, sizeof err));
    KLY_EXPECT(kly_anim_graph_is_cooked(payload.data, payload.len));
    KlyAnimGraph *cooked = kly_anim_graph_read(payload.data, payload.len, NULL);
    KLY_REQUIRE(cooked != NULL);
    KLY_EXPECT_EQ_U64(kly_anim_graph_hash(cooked), kly_anim_graph_hash(direct));
    /* a broken graph fails with its first error */
    KlyStrBuf bad = { 0 };
    KLY_EXPECT(!kly_anim_graph_cook(kly_str("graph type=\"animation\" version=1 { node 1 type=\"anim.state\" }"), &bad,
                                    err, sizeof err));
    KLY_EXPECT(err[0] != 0);
    KLY_EXPECT(!kly_anim_graph_is_cooked("graph shader", 12));
    kly_sb_free(&bad);
    kly_anim_graph_destroy(cooked);
    kly_anim_graph_destroy(direct);
    kly_sb_free(&payload);
    kly_sb_free(&text);
    kly_graph_destroy(g);
    genv_free(&e);
}

static uint64_t crowd_hash(uint32_t workers, uint32_t count, uint32_t ticks, double *ms_per_tick) {
    World w;
    world_init(&w, workers);
    KlyAnimGraph *g = locomotion_graph();
    kly_anim_library_add_graph(w.lib, GRAPH, g);
    KlyEntity *es = kly_alloc(sizeof(KlyEntity) * count);
    for (uint32_t i = 0; i < count; i++) {
        es[i] = spawn(&w, GRAPH, i);
        KlyAnimator *an = kly_get_mut(w.ecs, es[i], KlyAnimator);
        an->root_motion = KLY_ROOT_MOTION_XZ, an->root_bone = 0;
        an->speed = 0.8f + 0.001f * (float)(i % 400);
    }
    uint64_t h = 0;
    uint64_t t0 = kly_time_ns();
    for (uint32_t t = 0; t < ticks; t++) {
        /* parameters change on a deterministic schedule per entity */
        for (uint32_t i = 0; i < count; i++) {
            uint32_t k = (t + i * 7) % 90;
            kly_animator_set(w.ecs, es[i], "speed", k < 40 ? 1.0f : 0.0f);
            if (k == 20) kly_animator_trigger(w.ecs, es[i], "run");
            kly_animator_set_bool(w.ecs, es[i], "wave", (t + i) % 150 < 10);
        }
        kly_anim_tick(w.anim, DT);
        h = kly_hash_combine(h, kly_anim_state_hash(w.anim));
    }
    if (ms_per_tick) *ms_per_tick = (double)(kly_time_ns() - t0) / 1e6 / ticks;
    h = kly_hash_combine(h, kly_ecs_state_hash(w.ecs));
    kly_free(es);
    world_free(&w);
    return h;
}

KLY_TEST(anim_graph_deterministic_across_thread_counts) {
    uint64_t h0 = crowd_hash(0, 96, 120, NULL);
    KLY_EXPECT_EQ_U64(crowd_hash(1, 96, 120, NULL), h0);
    KLY_EXPECT_EQ_U64(crowd_hash(4, 96, 120, NULL), h0);
}

KLY_TEST(anim_graph_benchmark_1000_animators) {
    double ms1 = 0, ms4 = 0;
    crowd_hash(0, 1000, 60, &ms1);
    crowd_hash(4, 1000, 60, &ms4);
    fprintf(stderr, "    1000 animators (4 bones, 4 states, transitions + parameters): %.3f ms/tick inline, "
                    "%.3f ms/tick on 4 workers\n", ms1, ms4);
    KLY_EXPECT(ms1 > 0);
}
