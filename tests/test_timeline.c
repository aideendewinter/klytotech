/* Timelines: deterministic text round trip and a fuzzed reader, editing
 * (add / move / trim), clip weights (eases and cross-fades), directors
 * (play, pause, scrub, skip; none / hold / loop wraps; signals, retroactive
 * signals), animation tracks blended over animators, property tracks,
 * activation, camera tracks overriding brains, audio cues, nested
 * timelines, and save/load mid-timeline. */
#include "kly_test.h"
#include "fuzz_mutate.h"
#include "kly/log.h"
#include "kly/serial.h"
#include "kly/timeline.h"

#include <math.h>
#include <stdio.h>

#define DT (1.0f / 60.0f)
#define CLIP_A 0xa11ull
#define CLIP_B 0xb11ull
#define TL_MAIN 0x7100ull
#define TL_SUB 0x7200ull

#define LAMP_FIELDS(F) F(float, intensity, KLY_NONE)
KLY_COMPONENT(TlLamp, LAMP_FIELDS)
KLY_COMPONENT_IMPL(TlLamp, LAMP_FIELDS)

static void linear(KlyFCurve *c, float t0, float v0, float t1, float v1) {
    kly_fcurve_insert(c, kly_keyframe_interp(t0, v0, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    kly_fcurve_insert(c, kly_keyframe_interp(t1, v1, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
}

static KlySkeleton *two_bones(void) {
    KlyBoneDesc b[2] = { { "root", -1, { { 0, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
                         { "arm", 0, { { 0, 1, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 } };
    return kly_skeleton_create(b, 2);
}

/* A: arm.x 0 -> 1 over 1 s; B: arm.x 4 constant (1 s). */
static void add_clips(KlyAnimLibrary *lib) {
    KlyClip c;
    kly_clip_init(&c, "a");
    c.guid = CLIP_A, c.start = 0, c.end = 1;
    linear(&kly_clip_channel(&c, "bone:arm.loc", 0)->curve, 0, 0, 1, 1);
    kly_anim_library_add_clip(lib, &c);
    kly_clip_free(&c);
    kly_clip_init(&c, "b");
    c.guid = CLIP_B, c.start = 0, c.end = 1;
    linear(&kly_clip_channel(&c, "bone:arm.loc", 0)->curve, 0, 4, 1, 4);
    kly_anim_library_add_clip(lib, &c);
    kly_clip_free(&c);
}

static KlyTimelineClip clip(const char *name, float start, float dur, uint64_t asset) {
    return (KlyTimelineClip){ .name = (char *)name, .start = start, .duration = dur, .asset = asset, .speed = 1 };
}

/* Every track type. */
static void build_timeline(KlyTimeline *t) {
    kly_timeline_init(t, "intro");
    t->guid = TL_MAIN;
    uint32_t an = kly_timeline_add_track(t, KLY_TRACK_ANIMATION, "Hero");
    t->tracks.data[an].role = kly_strdup("hero");
    t->tracks.data[an].weight = 0.5f;
    KlyTimelineClip c = clip("a", 1, 2, CLIP_A);
    c.loop = true, c.ease_in = 0.5f, c.ease_in_curve = KLY_TL_EASE_SMOOTH, c.clip_in = 0.25f;
    kly_timeline_add_clip(t, an, &c);
    c = clip("b", 2.5f, 1.5f, CLIP_B);
    c.ease_in_curve = KLY_TL_EASE_LINEAR;
    kly_timeline_add_clip(t, an, &c); /* overlaps a by 0.5 s: a cross-fade */
    uint32_t ac = kly_timeline_add_track(t, KLY_TRACK_ACTIVATION, "Door");
    t->tracks.data[ac].role = kly_strdup("door");
    t->tracks.data[ac].post = KLY_ACTIVATION_INACTIVE;
    kly_timeline_add_clip(t, ac, &(KlyTimelineClip){ .name = "shown", .start = 0.5f, .duration = 1 });
    uint32_t pr = kly_timeline_add_track(t, KLY_TRACK_PROPERTY, "Lamp");
    t->tracks.data[pr].role = kly_strdup("lamp");
    linear(&kly_clip_channel(&t->tracks.data[pr].curves, "TlLamp.intensity", 0)->curve, 0, 0, 4, 8);
    uint32_t au = kly_timeline_add_track(t, KLY_TRACK_AUDIO, "Music");
    c = clip("theme", 0.5f, 3, 0x50d);
    c.volume = 0.8f;
    kly_timeline_add_clip(t, au, &c);
    uint32_t cam = kly_timeline_add_track(t, KLY_TRACK_CAMERA, "Shots");
    t->tracks.data[cam].role = kly_strdup("brain");
    c = clip("wide", 0, 2, 0);
    c.camera = 0xca1, c.ease_out = 0.5f;
    kly_timeline_add_clip(t, cam, &c);
    c = clip("close", 1.5f, 2, 0);
    c.role = "closeup";
    kly_timeline_add_clip(t, cam, &c);
    uint32_t sg = kly_timeline_add_track(t, KLY_TRACK_SIGNAL, "Story");
    kly_timeline_add_signal(t, sg, 1.0f, "greet", "hello", 1, false);
    kly_timeline_add_signal(t, sg, 3.5f, "door", NULL, 0, true);
    uint32_t ne = kly_timeline_add_track(t, KLY_TRACK_NESTED, "Aside");
    kly_timeline_add_clip(t, ne, &(KlyTimelineClip){ .name = "aside", .start = 2, .duration = 1, .asset = TL_SUB, .speed = 2 });
    kly_timeline_fit_duration(t);
}

static void build_sub(KlyTimeline *t) {
    kly_timeline_init(t, "aside");
    t->guid = TL_SUB;
    uint32_t sg = kly_timeline_add_track(t, KLY_TRACK_SIGNAL, "Sub");
    kly_timeline_add_signal(t, sg, 1.0f, "nested", NULL, 2, false);
    t->duration = 2;
}

KLY_TEST(timeline_text_round_trip_is_deterministic) {
    KlyTimeline t;
    build_timeline(&t);
    KLY_EXPECT_NEAR(t.duration, 4.0, 1e-6);
    KlyStrBuf a = { 0 }, b = { 0 };
    kly_timeline_to_text(&t, &a);
    KlyTimeline r;
    KlyStrBuf err = { 0 };
    KLY_REQUIRE(kly_timeline_from_text(kly_sb_str(&a), &r, &err));
    kly_timeline_to_text(&r, &b);
    KLY_EXPECT(a.len == b.len && memcmp(a.data, b.data, a.len) == 0);
    KLY_EXPECT(kly_timeline_equal(&t, &r));
    KLY_EXPECT_EQ_U64(kly_timeline_hash(&t), kly_timeline_hash(&r));
    KLY_EXPECT(strstr(kly_sb_cstr(&a), "ease-in-curve=\"smooth\"") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&a), "TlLamp.intensity") != NULL);
    KLY_EXPECT_EQ_INT(r.tracks.data[2].curves.channels.len, 1);
    /* bad input fails with a message */
    const char *bad[] = { "ktimeline { track \"x\" type=\"nope\" }", "ktimeline { track \"x\" type=\"audio\" { clip \"c\" duration=0 } }",
                          "ktimeline duration=#nan", "nope", "ktimeline { track \"s\" type=\"animation\" { signal 1.0 \"x\" } }" };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        KlyTimeline x;
        kly_sb_clear(&err);
        KLY_EXPECT(!kly_timeline_from_text(kly_str(bad[i]), &x, &err));
        KLY_EXPECT(err.len > 0);
        kly_timeline_free(&x);
    }
    kly_sb_free(&err);
    kly_sb_free(&a);
    kly_sb_free(&b);
    kly_timeline_free(&r);
    kly_timeline_free(&t);
}

KLY_TEST(timeline_reader_fuzz) {
    KlyTimeline t;
    build_timeline(&t);
    KlyStrBuf text = { 0 }, m = { 0 };
    kly_timeline_to_text(&t, &text);
    kly_timeline_free(&t);
    FuzzRng rng = fuzz_rng(0x71e);
    uint32_t accepted = 0;
    for (int i = 0; i < 1500; i++) {
        fuzz_mutate(&rng, text.data, text.len, &m);
        KlyTimeline r;
        if (kly_timeline_from_text(kly_sb_str(&m), &r, NULL)) {
            accepted++;
            KlyStrBuf w = { 0 };
            kly_timeline_to_text(&r, &w);
            KlyTimeline r2;
            KLY_EXPECT(kly_timeline_from_text(kly_sb_str(&w), &r2, NULL));
            KLY_EXPECT(kly_timeline_equal(&r, &r2));
            for (uint32_t k = 0; k < r.tracks.len; k++)
                for (uint32_t c = 0; c < r.tracks.data[k].clips.len; c++) {
                    float wgt = kly_timeline_clip_weight(&r.tracks.data[k], c, 1.3f);
                    KLY_EXPECT(wgt >= 0 && wgt <= 1);
                }
            kly_timeline_free(&r2);
            kly_sb_free(&w);
        }
        kly_timeline_free(&r);
    }
    KLY_EXPECT(accepted > 0);
    kly_sb_free(&text);
    kly_sb_free(&m);
}

KLY_TEST(timeline_editing_keeps_clips_sorted) {
    KlyTimeline t;
    kly_timeline_init(&t, "edit");
    uint32_t a = kly_timeline_add_track(&t, KLY_TRACK_ANIMATION, "A");
    uint32_t b = kly_timeline_add_track(&t, KLY_TRACK_ANIMATION, "B");
    KLY_EXPECT_EQ_INT(kly_timeline_add_clip(&t, a, &(KlyTimelineClip){ .name = "x", .start = 3, .duration = 1 }), 0);
    KLY_EXPECT_EQ_INT(kly_timeline_add_clip(&t, a, &(KlyTimelineClip){ .name = "y", .start = 1, .duration = 1 }), 0);
    KLY_EXPECT_STR(t.tracks.data[a].clips.data[1].name, "x");
    /* move y after x, then onto track B */
    KLY_EXPECT_EQ_INT(kly_timeline_move_clip(&t, a, 0, 5, a), 1);
    KLY_EXPECT_EQ_INT(kly_timeline_move_clip(&t, a, 1, 0.5f, b), 0);
    KLY_EXPECT_EQ_INT(t.tracks.data[b].clips.len, 1);
    /* trim the start: content stays put (clip_in follows) */
    KlyTimelineClip *x = &t.tracks.data[a].clips.data[0];
    x->speed = 2;
    KLY_EXPECT_EQ_INT(kly_timeline_trim_clip(&t, a, 0, 3.25f, 3.75f), 0);
    x = &t.tracks.data[a].clips.data[0];
    KLY_EXPECT_NEAR(x->clip_in, 0.5, 1e-6);
    KLY_EXPECT_NEAR(x->duration, 0.5, 1e-6);
    KLY_EXPECT_EQ_INT(kly_timeline_trim_clip(&t, a, 0, 3, 2), UINT32_MAX);
    uint32_t s = kly_timeline_add_track(&t, KLY_TRACK_SIGNAL, "S");
    KLY_EXPECT_EQ_INT(kly_timeline_add_signal(&t, s, 2, "two", NULL, 0, false), 0);
    KLY_EXPECT_EQ_INT(kly_timeline_add_signal(&t, s, 1, "one", NULL, 0, false), 0);
    KLY_EXPECT_EQ_INT(kly_timeline_add_signal(&t, a, 1, "bad", NULL, 0, false), UINT32_MAX);
    KLY_EXPECT(kly_timeline_move_track(&t, s, 0));
    KLY_EXPECT_STR(t.tracks.data[0].name, "S");
    KLY_EXPECT(kly_timeline_remove_track(&t, 0));
    kly_timeline_fit_duration(&t);
    KLY_EXPECT_NEAR(t.duration, 3.75, 1e-6);
    kly_timeline_free(&t);
}

KLY_TEST(timeline_clip_weights_ease_and_cross_fade) {
    KlyTimeline t;
    build_timeline(&t);
    const KlyTimelineTrack *tr = &t.tracks.data[0];
    KLY_EXPECT_NEAR(kly_timeline_clip_weight(tr, 0, 0.9f), 0, 0);
    KLY_EXPECT_NEAR(kly_timeline_clip_weight(tr, 0, 1.25f), 0.5, 1e-6); /* smoothstep at half the ease-in */
    KLY_EXPECT_NEAR(kly_timeline_clip_weight(tr, 0, 1.125f), 0.15625, 1e-6);
    KLY_EXPECT_NEAR(kly_timeline_clip_weight(tr, 0, 2.0f), 1, 1e-6);
    for (float x = 2.5f; x < 3.0f; x += 0.05f) {
        float wa = kly_timeline_clip_weight(tr, 0, x), wb = kly_timeline_clip_weight(tr, 1, x);
        KLY_EXPECT_NEAR(wa + wb, 1, 1e-6); /* the overlap is a cross-fade */
        KLY_EXPECT_NEAR(wb, (x - 2.5f) / 0.5f, 1e-5);
    }
    /* camera clips: ease-out 0.5 s at the end */
    const KlyTimelineTrack *cam = &t.tracks.data[4];
    KLY_EXPECT_NEAR(kly_timeline_clip_weight(cam, 0, 1.0f), 1, 1e-6);
    kly_timeline_free(&t);
}

/* ---- directors ---- */

typedef struct World {
    KlyEcs *ecs;
    KlyAnimLibrary *lib;
    KlyAnim *anim;
    KlyCameraSystem *cams;
    KlyTimelineSystem *tl;
    KlyEntity dir, hero, door, lamp, brain;
} World;

static void world_init(World *w) {
    memset(w, 0, sizeof *w);
    w->ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    kly_register(w->ecs, TlLamp);
    w->lib = kly_anim_library_create();
    kly_anim_library_add_skeleton(w->lib, 0x5e1, two_bones());
    add_clips(w->lib);
    w->anim = kly_anim_create(&(KlyAnimDesc){ .ecs = w->ecs, .library = w->lib, .no_system = true });
    w->cams = kly_camera_create(&(KlyCameraDesc){ .ecs = w->ecs, .library = w->lib, .no_system = true });
    w->tl = kly_timeline_create(&(KlyTimelineDesc){ .ecs = w->ecs, .anim = w->anim, .no_system = true });
    KlyTimeline t, sub;
    build_timeline(&t);
    build_sub(&sub);
    kly_timeline_add(w->tl, &t);
    kly_timeline_add(w->tl, &sub);
    kly_timeline_free(&t);
    kly_timeline_free(&sub);
    w->hero = kly_entity_new(w->ecs);
    kly_entity_set_guid(w->ecs, w->hero, 0x4e);
    kly_set(w->ecs, w->hero, KlyTransform, { { 0, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } });
    kly_set(w->ecs, w->hero, KlyAnimRig, { 0x5e1, 0 });
    KlyAnimPlayer *p = kly_ensure(w->ecs, w->hero, KlyAnimPlayer);
    p->clip = CLIP_B, p->playing = false;
    w->door = kly_entity_new(w->ecs);
    kly_entity_set_guid(w->ecs, w->door, 0xd0);
    w->lamp = kly_entity_new(w->ecs);
    kly_entity_set_guid(w->ecs, w->lamp, 0x1a);
    kly_set(w->ecs, w->lamp, TlLamp, { 3 });
    kly_set(w->ecs, w->lamp, KlyTransform, { { 0, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } });
    w->brain = kly_entity_new(w->ecs);
    kly_entity_set_guid(w->ecs, w->brain, 0xb0);
    kly_ensure(w->ecs, w->brain, KlyCameraBrain);
    kly_set(w->ecs, w->brain, KlyTransform, { { 0, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } });
    uint64_t gcams[3] = { 0xca0, 0xca1, 0xca2 };
    float xs[3] = { 0, 10, 20 };
    for (int i = 0; i < 3; i++) {
        KlyEntity c = kly_entity_new(w->ecs);
        kly_entity_set_guid(w->ecs, c, gcams[i]);
        kly_set(w->ecs, c, KlyTransform, { { xs[i], 1, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } });
        KlyVirtualCamera *v = kly_ensure(w->ecs, c, KlyVirtualCamera);
        v->priority = i == 0 ? 10 : 0;
        v->enabled = i == 0;
    }
    w->dir = kly_entity_new(w->ecs);
    kly_entity_set_guid(w->ecs, w->dir, 0xd1);
    KlyDirector *d = kly_ensure(w->ecs, w->dir, KlyDirector);
    d->timeline = TL_MAIN;
    kly_director_bind(w->ecs, w->dir, "hero", 0x4e);
    kly_director_bind(w->ecs, w->dir, "door", 0xd0);
    kly_director_bind(w->ecs, w->dir, "lamp", 0x1a);
    kly_director_bind(w->ecs, w->dir, "brain", 0xb0);
    kly_director_bind(w->ecs, w->dir, "closeup", 0xca2);
}

static void world_free(World *w) {
    kly_timeline_destroy(w->tl);
    kly_camera_destroy(w->cams);
    kly_anim_destroy(w->anim);
    kly_ecs_destroy(w->ecs);
    kly_anim_library_destroy(w->lib);
}

/* One simulation tick in the runtime's order: timeline, animation, cameras. */
static void tick(World *w, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        kly_timeline_tick(w->tl, DT);
        kly_anim_tick(w->anim, DT);
        kly_camera_tick(w->cams, DT);
    }
}

static const KlyDirector *dir(World *w) { return kly_get(w->ecs, w->dir, KlyDirector); }
static float arm_x(World *w) { return kly_anim_pose(w->anim, w->hero)->local[1].pos.x; }

static uint32_t count_events(World *w, const char *name) {
    uint32_t n, c = 0;
    const KlyTimelineEvent *ev = kly_timeline_events(w->tl, &n);
    for (uint32_t i = 0; i < n; i++) c += strcmp(ev[i].name, name) == 0;
    return c;
}

KLY_TEST(timeline_director_tracks_drive_the_scene) {
    World w;
    world_init(&w);
    tick(&w, 1);
    KLY_EXPECT_NEAR(dir(&w)->time, 0, 0); /* not playing yet: evaluated in place */
    KLY_EXPECT_NEAR(arm_x(&w), 4, 1e-5);   /* the hero's own pose (clip b) */
    KLY_REQUIRE(kly_director_play(w.tl, w.dir));
    uint32_t greets = 0, nested = 0, cues = 0;
    bool door_seen = false, lamp_ok = false, cam_ok = false, blend_ok = false;
    for (int i = 1; i <= 230; i++) {
        tick(&w, 1);
        float t = i * DT;
        KLY_EXPECT_NEAR(dir(&w)->time, t, 1e-4);
        greets += count_events(&w, "greet");
        nested += count_events(&w, "nested");
        uint32_t nc;
        const KlyTimelineAudioCue *c = kly_timeline_audio_cues(w.tl, &nc);
        for (uint32_t k = 0; k < nc; k++) {
            cues++;
            if (!c[k].stop) {
                KLY_EXPECT_NEAR(c[k].offset, t - 0.5f, 1e-4);
                KLY_EXPECT_NEAR(c[k].volume, 0.8, 1e-6);
            } else {
                KLY_EXPECT(t >= 3.5f - 1e-4f);
            }
        }
        const KlyVisibility *v = kly_get(w.ecs, w.door, KlyVisibility);
        if (v && v->visible) {
            door_seen = true;
            KLY_EXPECT(t >= 0.5f - 1e-4f && t < 1.5f + 1e-4f);
        }
        /* animation: clip a at half weight over the hero's b (x = 4) */
        if (i == 120) { /* t = 2.0: a fully in, local time 0.25 + 1.0 (looping: 0.25) */
            float a = 0.25f;
            KLY_EXPECT_NEAR(arm_x(&w), 4 + (a - 4) * 0.5f, 2e-3);
            blend_ok = true;
        }
        /* property: the lamp follows its curve 0 -> 8 over 4 s */
        if (i == 60) lamp_ok = fabsf(kly_get(w.ecs, w.lamp, TlLamp)->intensity - 2.0f) < 0.05f;
        /* camera track: the wide shot (x = 10) overrides the brain's own (x = 0) */
        if (i == 30) cam_ok = fabsf(kly_get(w.ecs, w.brain, KlyTransform)->pos.x - 10) < 1e-3f;
    }
    KLY_EXPECT_EQ_INT(greets, 1);
    KLY_EXPECT_EQ_INT(nested, 1); /* the sub-timeline's signal at its 1.0 = 2.5 s here */
    KLY_EXPECT(door_seen && lamp_ok && cam_ok && blend_ok);
    KLY_EXPECT_EQ_INT(cues, 2); /* the music started once, then stopped */
    /* hold (the default wrap): stays on the last frame */
    tick(&w, 30);
    KLY_EXPECT(dir(&w)->finished);
    KLY_EXPECT_NEAR(dir(&w)->time, 4.0, 1e-6);
    /* the shots ended at 3.5 s: the brain is back on its own camera */
    KLY_EXPECT_NEAR(kly_get(w.ecs, w.brain, KlyTransform)->pos.x, 0, 1e-3);
    KLY_EXPECT_NEAR(arm_x(&w), 4.0, 1e-4); /* clip b over b at the last frame */
    world_free(&w);
}

KLY_TEST(timeline_director_wrap_modes_and_controls) {
    World w;
    world_init(&w);
    KlyDirector *d = kly_get_mut(w.ecs, w.dir, KlyDirector);
    d->wrap = KLY_WRAP_LOOP;
    d->speed = 2;
    kly_director_play(w.tl, w.dir);
    uint32_t greets = 0;
    for (int i = 0; i < 300; i++) tick(&w, 1), greets += count_events(&w, "greet"); /* 10 s of timeline: 2.5 loops */
    KLY_EXPECT_EQ_INT(dir(&w)->loops, 2);
    KLY_EXPECT_EQ_INT(greets, 3);
    KLY_EXPECT_NEAR(dir(&w)->time, 2.0, 1e-3);
    /* pause holds, scrub jumps without signals */
    kly_director_pause(w.tl, w.dir);
    tick(&w, 10);
    KLY_EXPECT_NEAR(dir(&w)->time, 2.0, 1e-3);
    KLY_EXPECT(kly_director_scrub(w.tl, w.dir, 0.5f));
    tick(&w, 1);
    KLY_EXPECT_EQ_INT(count_events(&w, "greet"), 0);
    KLY_EXPECT(kly_director_evaluate(w.tl, w.dir));
    kly_anim_tick(w.anim, 0); /* the editor's preview: no time passes */
    KLY_EXPECT_NEAR(dir(&w)->time, 0.5, 1e-6);
    /* none: stops at the end, releases (the activation post hides the door) */
    d = kly_get_mut(w.ecs, w.dir, KlyDirector);
    d->wrap = KLY_WRAP_NONE, d->speed = 1;
    kly_director_play(w.tl, w.dir);
    tick(&w, 60);
    KLY_EXPECT(kly_get(w.ecs, w.door, KlyVisibility)->visible);
    tick(&w, 240);
    KLY_EXPECT(!dir(&w)->playing && dir(&w)->finished && dir(&w)->released);
    KLY_EXPECT(!kly_get(w.ecs, w.door, KlyVisibility)->visible);
    KLY_EXPECT_NEAR(arm_x(&w), 4, 1e-5); /* the overlay is gone */
    /* skip: only retroactive signals fire */
    kly_director_play(w.tl, w.dir);
    tick(&w, 10);
    KLY_EXPECT(kly_director_skip(w.tl, w.dir));
    tick(&w, 1);
    KLY_EXPECT_EQ_INT(count_events(&w, "door"), 1);
    KLY_EXPECT_EQ_INT(count_events(&w, "greet"), 0);
    KLY_EXPECT(dir(&w)->released);
    /* stop rewinds */
    kly_director_play(w.tl, w.dir);
    tick(&w, 5);
    kly_director_stop(w.tl, w.dir);
    KLY_EXPECT(dir(&w)->time == 0 && !dir(&w)->playing);
    world_free(&w);
}

KLY_TEST(timeline_save_load_mid_timeline_continues_identically) {
    World a, b;
    world_init(&a);
    world_init(&b);
    kly_director_play(a.tl, a.dir);
    tick(&a, 100);
    /* the director's state is a reflected component: carry it over */
    KlySerialCtx sa = kly_serial_ctx(kly_ecs_types(a.ecs)), sb = kly_serial_ctx(kly_ecs_types(b.ecs));
    KlyBinWriter wr = { 0 };
    kly_serial_write_bin(&sa, (KlyTypeId)KLY_ID(KlyDirector), kly_get(a.ecs, a.dir, KlyDirector), NULL, &wr);
    KlyBinReader rd = kly_bin_reader(wr.bytes.data, wr.bytes.len);
    KLY_REQUIRE(kly_serial_read_bin(&sb, (KlyTypeId)KLY_ID(KlyDirector), kly_get_mut(b.ecs, b.dir, KlyDirector), &rd));
    for (int i = 0; i < 120; i++) {
        tick(&a, 1);
        tick(&b, 1);
        KLY_EXPECT_NEAR(dir(&a)->time, dir(&b)->time, 0);
        KLY_EXPECT_EQ_U64(kly_pose_hash(kly_anim_pose(a.anim, a.hero), 0), kly_pose_hash(kly_anim_pose(b.anim, b.hero), 0));
        KLY_EXPECT(kly_v3_near(kly_get(a.ecs, a.brain, KlyTransform)->pos, kly_get(b.ecs, b.brain, KlyTransform)->pos, 0));
        KLY_EXPECT_EQ_INT(count_events(&a, "nested"), count_events(&b, "nested"));
    }
    /* the resumed director re-issued the music from where it was */
    kly_bin_free(&wr);
    world_free(&a);
    world_free(&b);
}

#define TL_LOOPS 0x7300ull
#define TL_PULSE 0x7400ull

/* Clip-local property curves, a looping nested timeline's signals, and
 * audio cues re-issued at the new offset after a scrub. */
KLY_TEST(timeline_local_curves_nested_loops_and_scrubbed_audio) {
    World w;
    world_init(&w);
    KlyTimeline pulse, t;
    kly_timeline_init(&pulse, "pulse");
    pulse.guid = TL_PULSE;
    uint32_t sg = kly_timeline_add_track(&pulse, KLY_TRACK_SIGNAL, "Beat");
    kly_timeline_add_signal(&pulse, sg, 0.5f, "beat", NULL, 0, false);
    pulse.duration = 1.0f;
    kly_timeline_add(w.tl, &pulse);
    kly_timeline_init(&t, "loops");
    t.guid = TL_LOOPS;
    uint32_t pr = kly_timeline_add_track(&t, KLY_TRACK_PROPERTY, "Lamp");
    t.tracks.data[pr].role = kly_strdup("lamp");
    t.tracks.data[pr].curves_local = true;
    linear(&kly_clip_channel(&t.tracks.data[pr].curves, "TlLamp.intensity", 0)->curve, 0, 0, 1, 8);
    KlyTimelineClip c = clip("glow", 2, 2, 0);
    c.loop = true;
    kly_timeline_add_clip(&t, pr, &c);
    uint32_t ne = kly_timeline_add_track(&t, KLY_TRACK_NESTED, "Pulse");
    c = clip("pulse", 0, 3, TL_PULSE);
    c.loop = true;
    kly_timeline_add_clip(&t, ne, &c);
    uint32_t au = kly_timeline_add_track(&t, KLY_TRACK_AUDIO, "Music");
    kly_timeline_add_clip(&t, au, &(KlyTimelineClip){ .name = "theme", .start = 0, .duration = 4, .asset = 0x50d, .speed = 1 });
    t.duration = 4.0f;
    /* the local flag survives the text form */
    KlyStrBuf text = { 0 };
    kly_timeline_to_text(&t, &text);
    KlyTimeline back;
    KLY_REQUIRE(kly_timeline_from_text(kly_sb_str(&text), &back, NULL));
    KLY_EXPECT(back.tracks.data[pr].curves_local);
    kly_timeline_free(&back);
    kly_sb_free(&text);
    kly_timeline_add(w.tl, &t);
    kly_get_mut(w.ecs, w.dir, KlyDirector)->timeline = TL_LOOPS;
    KLY_REQUIRE(kly_director_play(w.tl, w.dir));
    uint32_t beats = 0;
    for (int i = 1; i <= 210; i++) { /* 3.5 s */
        tick(&w, 1);
        beats += count_events(&w, "beat");
        if (i == 150) KLY_EXPECT_NEAR(kly_get(w.ecs, w.lamp, TlLamp)->intensity, 4.0f, 1e-3); /* 2.5 s: local 0.5 */
        if (i == 195) KLY_EXPECT_NEAR(kly_get(w.ecs, w.lamp, TlLamp)->intensity, 2.0f, 1e-3); /* 3.25 s: looped to 0.25 */
    }
    KLY_EXPECT_EQ_INT(beats, 3); /* 0.5, 1.5 and 2.5 s: once per pass */
    /* scrub: the playing sound restarts at the new offset */
    KLY_REQUIRE(kly_director_scrub(w.tl, w.dir, 1.0f));
    tick(&w, 1);
    uint32_t nc, starts = 0, stops = 0;
    const KlyTimelineAudioCue *cues = kly_timeline_audio_cues(w.tl, &nc);
    for (uint32_t k = 0; k < nc; k++) {
        if (cues[k].stop) stops++;
        else {
            starts++;
            KLY_EXPECT_NEAR(cues[k].offset, 1.0f + DT, 1e-4);
        }
    }
    KLY_EXPECT_EQ_INT(stops, 1);
    KLY_EXPECT_EQ_INT(starts, 1);
    kly_timeline_free(&t);
    kly_timeline_free(&pulse);
    world_free(&w);
}

/* What activation tracks bind (cooks keep those meshes hideable): fixed
 * GUIDs, roles through nested timelines, the director's own entity. */
KLY_TEST(timeline_activation_targets) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyAnimLibrary *lib = kly_anim_library_create();
    KlyAnim *anim = kly_anim_create(&(KlyAnimDesc){ .ecs = ecs, .library = lib, .no_system = true });
    KlyTimelineSystem *s = kly_timeline_create(&(KlyTimelineDesc){ .ecs = ecs, .anim = anim, .no_system = true });
    const char *texts[2] = {
        "ktimeline version=1 name=\"a\" guid=0xa1 duration=4.0 {\n"
        "    track \"Lamp\" type=\"activation\" guid=0x99 { clip \"on\" start=0.0 duration=1.0 }\n"
        "    track \"Door\" type=\"activation\" role=\"door\" { clip \"on\" start=0.0 duration=1.0 }\n"
        "    track \"Self\" type=\"activation\" { clip \"on\" start=0.0 duration=1.0 }\n"
        "    track \"Hero\" type=\"animation\" role=\"hero\" { clip \"wave\" start=0.0 duration=1.0 asset=0x5 }\n"
        "    track \"Sub\" type=\"nested\" { clip \"aside\" start=1.0 duration=2.0 asset=0xb2 }\n"
        "}\n",
        "ktimeline version=1 name=\"b\" guid=0xb2 duration=2.0 {\n"
        "    track \"Sign\" type=\"activation\" role=\"sign\" { clip \"on\" start=0.0 duration=1.0 }\n"
        "}\n",
    };
    for (int i = 0; i < 2; i++) {
        KlyTimeline t;
        KLY_REQUIRE(kly_timeline_from_text(kly_str(texts[i]), &t, NULL));
        kly_timeline_add(s, &t);
        kly_timeline_free(&t);
    }
    KLY_EXPECT_EQ_INT(kly_timeline_count(s), 2);
    uint64_t g[4];
    KLY_REQUIRE(kly_timeline_activation_guids(s, g, 4) == 1);
    KLY_EXPECT_EQ_U64(g[0], 0x99);
    const char *roles[8];
    uint32_t n = kly_timeline_activation_roles(s, 0xa1, roles, 8);
    KLY_REQUIRE(n == 3);
    KLY_EXPECT(strcmp(roles[0], "door") == 0);
    KLY_EXPECT(roles[1] == NULL); /* the director itself */
    KLY_EXPECT(strcmp(roles[2], "sign") == 0); /* through the nested timeline */
    KLY_EXPECT_EQ_INT(kly_timeline_activation_roles(s, 0xb2, roles, 8), 1);
    KLY_EXPECT_EQ_INT(kly_timeline_activation_roles(s, 0x77, roles, 8), 0);
    kly_timeline_destroy(s);
    kly_anim_destroy(anim);
    kly_ecs_destroy(ecs);
    kly_anim_library_destroy(lib);
}
