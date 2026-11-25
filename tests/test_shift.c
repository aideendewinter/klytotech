/* World shift tests: .kfx parsing and round trips, curve evaluation, the
 * pending -> blending -> done state machine, waiting vs forcing, paired
 * worlds completing in one tick, carried attachments, simulation moving to
 * the destination, cues and the current-system API. */
#include "kly_test.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/shift.h"

#include <stdio.h>
#include <stdlib.h>

#define DT (1.0 / 60.0)

/* ---- effects -------------------------------------------------------------------- */

static const char k_fx[] =
    "kfx version=1\n"
    "composite \"dissolve\"\n"
    "duration 1.5\n"
    "curve \"t\" {\n"
    "    key 1 1\n"
    "    key 0 0 interp=\"smooth\"\n"
    "}\n"
    "curve \"strength\" { key 0 0.02; key 0.5 0.05 interp=\"step\"; key 1 0.1 }\n"
    "post \"Spirit\" desaturate=0.6 distortion=0.1 { tint 0.6 0.7 1.0; }\n"
    "cue \"sfx/end\" at=1\n"
    "cue \"sfx/whoosh\" at=0\n"
    "camera {\n"
    "    shake { key 0 0; key 0.2 1 interp=\"smooth\"; key 1 0; }\n"
    "    fov { key 0 0; key 0.5 -8; key 1 0; }\n"
    "}\n";

KLY_TEST(shift_fx_parse) {
    KlyShiftFx fx;
    KlyStrBuf err = { 0 };
    KLY_REQUIRE(kly_shift_fx_parse(KLY_STR(k_fx), "death.kfx", &fx, &err));
    KLY_EXPECT_STR(fx.composite, "dissolve");
    KLY_EXPECT_EQ_INT(fx.builtin, KLY_FX_DISSOLVE);
    KLY_EXPECT_NEAR(fx.duration_s, 1.5, 0);
    KLY_EXPECT_EQ_INT(fx.curve_count, 4);
    const KlyCurve *t = kly_shift_fx_curve(&fx, "t");
    KLY_REQUIRE(t && t->key_count == 2);
    KLY_EXPECT_NEAR(t->keys[0].time, 0, 0); /* sorted */
    KLY_EXPECT_EQ_INT(t->keys[0].interp, KLY_CURVE_SMOOTH);
    KLY_EXPECT_EQ_INT(fx.post_count, 1);
    KLY_EXPECT_STR(fx.post[0].world, "Spirit");
    KLY_EXPECT_NEAR(fx.post[0].desaturate, 0.6, 1e-6);
    KLY_EXPECT_NEAR(fx.post[0].tint.y, 0.7, 1e-6);
    KLY_EXPECT_EQ_INT(fx.cue_count, 2);
    KLY_EXPECT_STR(fx.cues[0].name, "sfx/whoosh"); /* sorted by time */
    KLY_EXPECT(kly_shift_fx_curve(&fx, "shake") && kly_shift_fx_curve(&fx, "fov"));
    kly_sb_free(&err);
}

KLY_TEST(shift_fx_round_trip) {
    KlyShiftFx a, b;
    KLY_REQUIRE(kly_shift_fx_parse(KLY_STR(k_fx), "a.kfx", &a, NULL));
    KlyStrBuf t1 = { 0 }, t2 = { 0 };
    kly_shift_fx_write(&a, &t1);
    KLY_REQUIRE(kly_shift_fx_parse(kly_sb_str(&t1), "b.kfx", &b, NULL));
    kly_shift_fx_write(&b, &t2);
    KLY_EXPECT_STR(kly_sb_cstr(&t1), kly_sb_cstr(&t2));
    KLY_EXPECT(memcmp(&a, &b, sizeof a) == 0);
    /* Floats are written short. */
    KLY_EXPECT(strstr(kly_sb_cstr(&t1), "desaturate=0.6 ") != NULL);
    /* A custom shader name survives. */
    KlyShiftFx c;
    KLY_REQUIRE(kly_shift_fx_parse(KLY_STR("kfx\ncomposite \"fx/ink_bleed\"\n"), "c.kfx", &c, NULL));
    KLY_EXPECT_EQ_INT(c.builtin, KLY_FX_CUSTOM);
    KlyStrBuf t3 = { 0 };
    kly_shift_fx_write(&c, &t3);
    KLY_EXPECT(strstr(kly_sb_cstr(&t3), "fx/ink_bleed") != NULL);
    /* Through a file. */
    char path[512];
    snprintf(path, sizeof path, "%s/shift.kfx", kly_test_tmpdir());
    FILE *f = fopen(path, "wb");
    KLY_REQUIRE(f);
    fwrite(t1.data, 1, t1.len, f);
    fclose(f);
    KlyShiftFx d;
    KLY_EXPECT(kly_shift_fx_load(path, &d, NULL) && memcmp(&a, &d, sizeof a) == 0);
    kly_sb_free(&t1);
    kly_sb_free(&t2);
    kly_sb_free(&t3);
}

KLY_TEST(shift_fx_errors) {
    static const char *const bad[] = {
        "composite \"dissolve\"\n",                         /* no header */
        "kfx version=2\n",                                  /* version */
        "kfx\ncurve \"t\" { key 1.5 0 }\n",                 /* time out of range */
        "kfx\ncurve \"t\" { key 0 0 interp=\"bouncy\" }\n", /* interp */
        "kfx\ncurve \"t\" { key 0 }\n",                     /* missing value */
        "kfx\ncurve \"t\" { key 0 0 }\ncurve \"t\" { key 1 1 }\n",
        "kfx\ncue \"x\" at=2\n",
        "kfx\nduration -1\n",
        "kfx\nsparkles 3\n",
        "kfx\ncamera { roll { key 0 0 } }\n",
        "kfx {\n",
    };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(bad); ++i) {
        KlyShiftFx fx;
        KlyStrBuf err = { 0 };
        KLY_EXPECT(!kly_shift_fx_parse(kly_str(bad[i]), "bad.kfx", &fx, &err));
        KLY_EXPECT(strncmp(kly_sb_cstr(&err), "bad.kfx:", 8) == 0);
        kly_sb_free(&err);
    }
}

/* A NaN position compares false everywhere: the key search must not walk
 * past the last key (a full curve has no slot after it). */
KLY_TEST(shift_curve_eval_nan_stays_in_bounds) {
    KlyCurve c = { .name = "full", .key_count = KLY_FX_MAX_KEYS };
    for (uint32_t i = 0; i < KLY_FX_MAX_KEYS; ++i)
        c.keys[i] = (KlyCurveKey){ (float)i / (float)(KLY_FX_MAX_KEYS - 1), (float)i + 1.0f, KLY_CURVE_LINEAR };
    KLY_EXPECT_NEAR(kly_curve_eval(&c, NAN), 1.0, 0);
    KlyShiftFx fx;
    kly_shift_fx_builtin(KLY_FX_CROSSFADE, &fx);
    KlyShiftBlend b;
    kly_shift_fx_blend(&fx, NAN, &b);
    KLY_EXPECT(b.t >= 0.0f && b.t <= 1.0f);
}

/* Mutated copies of a valid effect: refused or accepted, never a crash, and
 * whatever is accepted writes and reads back to the same text. */
#include "fuzz_mutate.h"

KLY_TEST(shift_fx_fuzz) {
    FuzzRng r = fuzz_rng(0x6b6678ull);
    KlyStrBuf text = { 0 }, a = { 0 }, b = { 0 };
    for (int i = 0; i < 3000; ++i) {
        fuzz_mutate(&r, k_fx, sizeof k_fx - 1, &text);
        KlyShiftFx fx, again;
        if (!kly_shift_fx_parse(kly_sb_str(&text), "fuzz", &fx, NULL)) continue;
        kly_sb_clear(&a);
        kly_sb_clear(&b);
        kly_shift_fx_write(&fx, &a);
        bool ok = kly_shift_fx_parse(kly_sb_str(&a), "again", &again, NULL);
        if (ok) kly_shift_fx_write(&again, &b);
        if (!ok || strcmp(kly_sb_cstr(&a), kly_sb_cstr(&b)) != 0) {
            kly_test_fail(__FILE__, __LINE__, "round %d: accepted effect does not round-trip:\n%s", i, kly_sb_cstr(&text));
            break;
        }
        KlyShiftBlend bl;
        for (int k = 0; k <= 4; ++k) kly_shift_fx_blend(&fx, (float)k * 0.25f, &bl);
    }
    kly_sb_free(&text);
    kly_sb_free(&a);
    kly_sb_free(&b);
}

KLY_TEST(shift_curve_evaluation) {
    KlyCurve c = { .name = "x", .key_count = 4,
                   .keys = { { 0.0f, 1.0f, KLY_CURVE_LINEAR }, { 0.5f, 3.0f, KLY_CURVE_SMOOTH },
                             { 0.75f, 5.0f, KLY_CURVE_STEP }, { 1.0f, 0.0f, KLY_CURVE_LINEAR } } };
    KLY_EXPECT_NEAR(kly_curve_eval(&c, -1.0f), 1.0, 0);
    KLY_EXPECT_NEAR(kly_curve_eval(&c, 0.25f), 2.0, 1e-6);
    KLY_EXPECT_NEAR(kly_curve_eval(&c, 0.5f), 3.0, 0);
    KLY_EXPECT_NEAR(kly_curve_eval(&c, 0.625f), 4.0, 1e-6); /* smoothstep(0.5) = 0.5 */
    KLY_EXPECT_NEAR(kly_curve_eval(&c, 0.53125f), 3.0 + 2.0 * (0.125 * 0.125 * (3 - 0.25)), 1e-5);
    KLY_EXPECT_NEAR(kly_curve_eval(&c, 0.9f), 5.0, 0); /* step holds */
    KLY_EXPECT_NEAR(kly_curve_eval(&c, 1.0f), 0.0, 0);
    KLY_EXPECT_NEAR(kly_curve_eval(&c, 7.0f), 0.0, 0);
    KlyCurve empty = { .name = "e" };
    KLY_EXPECT_NEAR(kly_curve_eval(&empty, 0.5f), 0.0, 0);
    /* Blend evaluation: t defaults to u, params in file order, camera curves. */
    KlyShiftFx fx;
    KLY_REQUIRE(kly_shift_fx_parse(KLY_STR(k_fx), "a.kfx", &fx, NULL));
    KlyShiftBlend b;
    kly_shift_fx_blend(&fx, 0.5f, &b);
    KLY_EXPECT_NEAR(b.t, 0.5, 1e-6);
    KLY_EXPECT_NEAR(b.params[0], 0.05, 1e-6);
    KLY_EXPECT_NEAR(b.fov_offset_deg, -8.0, 0);
    KLY_EXPECT(b.shake > 0.5f && b.shake < 1.0f);
    kly_shift_fx_blend(&fx, 0.25f, &b);
    KLY_EXPECT_NEAR(b.t, 0.15625, 1e-6); /* smoothstep(0.25) */
    KlyShiftFx plain;
    kly_shift_fx_builtin(KLY_FX_RADIAL_WIPE, &plain);
    kly_shift_fx_blend(&plain, 0.3f, &b);
    KLY_EXPECT_NEAR(b.t, 0.3, 1e-6);
    KLY_EXPECT_EQ_INT(b.composite, KLY_FX_RADIAL_WIPE);
    /* Deterministic: the same inputs give the same bits. */
    KlyShiftBlend b2;
    kly_shift_fx_blend(&plain, 0.3f, &b2);
    KLY_EXPECT(memcmp(&b.t, &b2.t, sizeof b.t) == 0);
}

/* ---- the shift system -------------------------------------------------------------- */

typedef struct Rig {
    KlyEcs *ecs;
    KlyProject *project;
    KlyWorld *main, *spirit, *far;
    KlyZoneKey hall, hall_spirit, far_zone;
    KlyPortalSystem *portals;
    KlyStreamer *streamer;
    KlyShiftSystem *sys;
    KlyPhysicsEcs *phys[2];
    double now;
} Rig;

static KlyPhysicsEcs *rig_physics(void *user, KlyWorld *w) {
    Rig *r = user;
    return w == r->main ? r->phys[0] : (w == r->spirit ? r->phys[1] : NULL);
}

static bool has_content(void *user, const KlyZoneRef *z) {
    KLY_UNUSED(user);
    return !z->implicit;
}
static bool read_zone(void *user, const KlyZoneRef *z, KlyZoneBlob *out) {
    KLY_UNUSED(user), KLY_UNUSED(z);
    out->data = kly_alloc(16);
    out->size = 16;
    return true;
}
static bool instantiate(void *user, const KlyZoneRef *z, const KlyZoneBlob *b) {
    KLY_UNUSED(user), KLY_UNUSED(z), KLY_UNUSED(b);
    return true;
}
static void free_blob(void *user, const KlyZoneRef *z, KlyZoneBlob *b) {
    KLY_UNUSED(user), KLY_UNUSED(z);
    kly_free(b->data);
}

static void rig_init(Rig *r, bool streamer) {
    memset(r, 0, sizeof *r);
    r->ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    r->project = kly_project_create(&(KlyProjectDesc){ .name = "Shift", .ecs = r->ecs });
    r->main = kly_project_world_create(r->project, &(KlyWorldDesc){ .key = "Main" });
    r->spirit = kly_project_world_create(r->project, &(KlyWorldDesc){ .key = "Spirit" });
    r->far = kly_project_world_create(r->project, &(KlyWorldDesc){ .key = "Far", .cell_size = { 32, 32, 32 } });
    KLY_CHECK(kly_project_pair_worlds(r->project, "Main", "Spirit", false));
    KlyIVec3 c0 = { 0, 0, 0 }, c1 = { 5, 0, 5 };
    KLY_CHECK(kly_world_zone_create(r->main, &c0, 1, "Hall", &r->hall));
    KLY_CHECK(kly_world_zone_create(r->spirit, &c0, 1, "Spirit Hall", &r->hall_spirit));
    KLY_CHECK(kly_world_zone_create(r->far, &c1, 1, "Far", &r->far_zone));
    r->portals = kly_portal_system_create(&(KlyPortalSystemDesc){ .project = r->project, .physics = rig_physics, .user = r });
    if (streamer)
        r->streamer = kly_stream_create(&(KlyStreamDesc){
            .project = r->project, .prediction_s = -1,
            .loader = { .has_content = has_content, .read_zone = read_zone, .instantiate = instantiate, .free_blob = free_blob } });
    r->sys = kly_shift_system_create(&(KlyShiftSystemDesc){ .portals = r->portals, .streamer = r->streamer });
}

static void rig_free(Rig *r) {
    kly_shift_system_destroy(r->sys);
    if (r->streamer) kly_stream_destroy(r->streamer);
    kly_portal_system_destroy(r->portals);
    kly_project_destroy(r->project);
    kly_ecs_destroy(r->ecs);
}

/* One tick: streaming, then shifts. */
static void rig_tick(Rig *r) {
    r->now += DT;
    if (r->streamer) kly_stream_tick(r->streamer, r->now);
    kly_shift_update(r->sys, r->now);
}

static KlyEntity spawn(Rig *r, KlyWorld *w, KlyZoneKey z, KlyVec3 pos) {
    KlyEntity e = kly_entity_new(r->ecs);
    KlyTransform t = { pos, kly_quat_axis_angle(kly_v3(0, 1, 0), 0.4f), { 1, 1, 1 } };
    kly_set_id(r->ecs, e, KLY_ID(KlyTransform), &t);
    kly_add_id(r->ecs, e, kly_pair(KLY_ID(InZone), kly_world_zone_entity(w, z)));
    kly_add_id(r->ecs, e, kly_pair(KLY_ID(InWorld), kly_world_entity(w)));
    return e;
}

static KlyEntity zone_of(Rig *r, KlyEntity e) { return kly_target(r->ecs, e, KLY_ID(InZone), 0); }
static KlyEntity world_of(Rig *r, KlyEntity e) { return kly_target(r->ecs, e, KLY_ID(InWorld), 0); }

KLY_TEST(shift_state_machine_and_events) {
    Rig r;
    rig_init(&r, false);
    KlyShiftFx fx;
    KLY_REQUIRE(kly_shift_fx_parse(KLY_STR(k_fx), "death.kfx", &fx, NULL));
    kly_shift_register_effect(r.sys, 0xdea7, &fx);
    KlyEntity p = spawn(&r, r.main, r.hall, kly_v3(10, 1, 20));
    kly_shift_set_current(r.sys);
    KlyShift s = kly_world_shift(p, (KlyShiftDesc){ .to_world = r.spirit, .position = KLY_SHIFT_SAME_POSITION,
                                                   .effect = 0xdea7, .on_ready = KLY_SHIFT_WAIT });
    KLY_REQUIRE(s);
    KLY_EXPECT_EQ_INT(kly_world_shift_state(s), KLY_SHIFT_PENDING);
    KLY_EXPECT(zone_of(&r, p) == kly_world_zone_entity(r.main, r.hall)); /* nothing moves before the update */
    /* A second shift of the same entity is refused. */
    KLY_EXPECT_EQ_INT(kly_world_shift(p, (KlyShiftDesc){ .to_world = r.spirit }), 0);
    rig_tick(&r);
    KLY_EXPECT_EQ_INT(kly_world_shift_state(s), KLY_SHIFT_BLENDING);
    KLY_EXPECT(kly_shift_active(r.sys) == s);
    KLY_EXPECT(kly_shift_render_only(r.sys, r.main));
    KLY_EXPECT(!kly_shift_render_only(r.sys, r.spirit));
    /* Already in Spirit, same place. */
    KLY_EXPECT(zone_of(&r, p) == kly_world_zone_entity(r.spirit, r.hall_spirit));
    KLY_EXPECT(world_of(&r, p) == kly_world_entity(r.spirit));
    KLY_EXPECT(kly_v3_near(kly_get(r.ecs, p, KlyTransform)->pos, kly_v3(10, 1, 20), 0));
    KlyShiftBlend b;
    KLY_REQUIRE(kly_shift_blend(r.sys, s, r.now, &b));
    KLY_EXPECT(b.from == r.main && b.to == r.spirit);
    KLY_EXPECT_NEAR(b.u, 0.0, 0);
    KLY_EXPECT(b.to_post && !b.from_post);
    KLY_EXPECT_EQ_INT(b.composite, KLY_FX_DISSOLVE);
    /* Halfway (duration from the effect: 1.5 s). */
    KLY_REQUIRE(kly_shift_blend(r.sys, s, r.now + 0.75, &b));
    KLY_EXPECT_NEAR(b.u, 0.5, 1e-6);
    KlyShiftEvent ev[8];
    uint32_t n = kly_shift_drain_events(r.sys, ev, 8);
    KLY_REQUIRE(n == 2);
    KLY_EXPECT_EQ_INT(ev[0].type, KLY_SHIFT_EVENT_BLEND_STARTED);
    KLY_EXPECT_EQ_INT(ev[1].type, KLY_SHIFT_EVENT_CUE);
    KLY_EXPECT_STR(ev[1].cue, "sfx/whoosh");
    int ticks = 1;
    while (kly_world_shift_state(s) == KLY_SHIFT_BLENDING && ticks < 200) {
        rig_tick(&r);
        ticks++;
    }
    KLY_EXPECT_EQ_INT(kly_world_shift_state(s), KLY_SHIFT_DONE);
    KLY_EXPECT_EQ_INT(ticks, 91); /* 1.5 s at 60 Hz, counted from the first blend tick */
    n = kly_shift_drain_events(r.sys, ev, 8);
    KLY_REQUIRE(n == 2);
    KLY_EXPECT_STR(ev[0].cue, "sfx/end");
    KLY_EXPECT_EQ_INT(ev[1].type, KLY_SHIFT_EVENT_DONE);
    KLY_EXPECT(!kly_shift_render_only(r.sys, r.main));
    KLY_EXPECT_EQ_INT(kly_world_shift_state(9999), KLY_SHIFT_INVALID);
    /* Instant shift back (no duration anywhere): done in one update. */
    KlyShift back = kly_world_shift(p, (KlyShiftDesc){ .to_world = r.main });
    rig_tick(&r);
    KLY_EXPECT_EQ_INT(kly_world_shift_state(back), KLY_SHIFT_DONE);
    KLY_EXPECT(world_of(&r, p) == kly_world_entity(r.main));
    kly_shift_set_current(NULL);
    rig_free(&r);
}

KLY_TEST(shift_paired_worlds_start_in_one_tick) {
    Rig r;
    rig_init(&r, true);
    KlyEntity p = spawn(&r, r.main, r.hall, kly_v3(10, 1, 20));
    kly_stream_set_view(r.streamer, 0, &(KlyStreamView){ .active = kly_world_zone_ref(r.main, r.hall),
                                                         .focus = { { 0, 0, 0 }, { 10, 1, 20 } } });
    /* Let the partner zone reach Prefetch (mirror of the active zone). */
    for (int i = 0; i < 3; ++i) rig_tick(&r);
    KLY_REQUIRE(kly_stream_zone_state(r.streamer, r.hall_spirit).blob_resident);
    KLY_EXPECT(!kly_stream_zone_state(r.streamer, r.hall_spirit).instantiated);
    KlyShift s = kly_shift_begin(r.sys, p, &(KlyShiftDesc){ .to_world = r.spirit, .duration_s = 0.5f });
    rig_tick(&r);
    KLY_EXPECT_EQ_INT(kly_shift_state(r.sys, s), KLY_SHIFT_BLENDING);
    KLY_EXPECT(kly_stream_zone_state(r.streamer, r.hall_spirit).instantiated);
    rig_free(&r);
}

KLY_TEST(shift_unpaired_waits_or_forces) {
    for (int force = 0; force < 2; ++force) {
        Rig r;
        rig_init(&r, true);
        KlyEntity p = spawn(&r, r.main, r.hall, kly_v3(10, 1, 20));
        /* Same position needs equal cell sizes. */
        KLY_EXPECT_EQ_INT(kly_shift_begin(r.sys, p, &(KlyShiftDesc){ .to_world = r.far }), 0);
        KlyGlobalPos target = { { 5, 0, 5 }, { 4, 2, 4 } };
        KlyShift s = kly_shift_begin(r.sys, p, &(KlyShiftDesc){ .to_world = r.far, .position = kly_shift_target(target),
                                                               .duration_s = 1, .on_ready = force ? KLY_SHIFT_FORCE : KLY_SHIFT_WAIT,
                                                               .flags = KLY_SHIFT_CARRY_ATTACHED });
        KLY_REQUIRE(s);
        KLY_EXPECT_EQ_INT(kly_shift_ready(r.sys, s), force);
        rig_tick(&r);
        if (!force) {
            /* The read is in flight: still pending, and the entity stays put. */
            KLY_EXPECT_EQ_INT(kly_shift_state(r.sys, s), KLY_SHIFT_PENDING);
            KLY_EXPECT(!kly_shift_ready(r.sys, s));
            KLY_EXPECT(zone_of(&r, p) == kly_world_zone_entity(r.main, r.hall));
            int waited = 0;
            while (kly_shift_state(r.sys, s) == KLY_SHIFT_PENDING && waited < 10) {
                rig_tick(&r);
                waited++;
            }
            KLY_EXPECT(waited >= 1 && waited < 10);
        }
        KLY_EXPECT_EQ_INT(kly_shift_state(r.sys, s), KLY_SHIFT_BLENDING);
        KLY_EXPECT(zone_of(&r, p) == kly_world_zone_entity(r.far, r.far_zone));
        KLY_EXPECT(kly_v3_near(kly_get(r.ecs, p, KlyTransform)->pos, kly_v3(4, 2, 4), 1e-5f));
        rig_free(&r);
    }
}

KLY_TEST(shift_cancel_pending) {
    Rig r;
    rig_init(&r, true);
    KlyEntity p = spawn(&r, r.main, r.hall, kly_v3(1, 1, 1));
    KlyShift s = kly_shift_begin(r.sys, p, &(KlyShiftDesc){ .to_world = r.far, .position = kly_shift_target((KlyGlobalPos){ { 5, 0, 5 }, { 1, 1, 1 } }) });
    KLY_EXPECT(kly_shift_cancel(r.sys, s));
    KLY_EXPECT_EQ_INT(kly_shift_state(r.sys, s), KLY_SHIFT_DONE);
    rig_tick(&r);
    rig_tick(&r);
    KLY_EXPECT(zone_of(&r, p) == kly_world_zone_entity(r.main, r.hall));
    rig_free(&r);
}

KLY_TEST(shift_carries_attached_camera_and_items) {
    Rig r;
    rig_init(&r, false);
    KlyEntity p = spawn(&r, r.main, r.hall, kly_v3(10, 1, 20));
    KlyEntity cam = spawn(&r, r.main, r.hall, kly_v3(10, 2.6f, 22));
    KlyEntity sword = spawn(&r, r.main, r.hall, kly_v3(10.4f, 1.2f, 20));
    KlyEntity bystander = spawn(&r, r.main, r.hall, kly_v3(3, 1, 3));
    kly_add_id(r.ecs, cam, kly_pair(KLY_ID(KlyAttachedTo), p));
    kly_add_id(r.ecs, sword, kly_pair(KLY_ID(KlyAttachedTo), p));
    KlyShift s = kly_shift_begin(r.sys, p, &(KlyShiftDesc){ .to_world = r.spirit, .duration_s = 1,
                                                           .flags = KLY_SHIFT_CARRY_ATTACHED });
    rig_tick(&r);
    KLY_EXPECT_EQ_INT(kly_shift_state(r.sys, s), KLY_SHIFT_BLENDING);
    KlyEntity spirit_hall = kly_world_zone_entity(r.spirit, r.hall_spirit);
    KLY_EXPECT(zone_of(&r, cam) == spirit_hall && world_of(&r, cam) == kly_world_entity(r.spirit));
    KLY_EXPECT(zone_of(&r, sword) == spirit_hall);
    KLY_EXPECT(zone_of(&r, bystander) == kly_world_zone_entity(r.main, r.hall));
    KLY_EXPECT(kly_v3_near(kly_get(r.ecs, cam, KlyTransform)->pos, kly_v3(10, 2.6f, 22), 0));
    /* Without the flag only the entity moves. */
    KlyEntity q = spawn(&r, r.main, r.hall, kly_v3(5, 1, 5));
    KlyEntity qcam = spawn(&r, r.main, r.hall, kly_v3(5, 2, 5));
    kly_add_id(r.ecs, qcam, kly_pair(KLY_ID(KlyAttachedTo), q));
    kly_shift_begin(r.sys, q, &(KlyShiftDesc){ .to_world = r.spirit });
    rig_tick(&r);
    KLY_EXPECT(zone_of(&r, q) == spirit_hall);
    KLY_EXPECT(zone_of(&r, qcam) == kly_world_zone_entity(r.main, r.hall));
    rig_free(&r);
}

/* The move is bit-exact: the landing position is the double sum of the
 * local position and the whole-cell offset between the zone anchors, rounded
 * once (and an explicit target lands exactly on its float position). */
KLY_TEST(shift_move_is_bit_exact) {
    Rig r;
    rig_init(&r, false);
    KlyWorld *echo = kly_project_world_create(r.project, &(KlyWorldDesc){ .key = "Echo" });
    KlyIVec3 cells[] = { { -1, 0, 0 }, { 0, 0, 0 } };
    KlyZoneKey ez;
    KLY_REQUIRE(kly_world_zone_create(echo, cells, 2, "Echo Hall", &ez)); /* anchored one cell west */
    enum { N = 64 };
    KlyEntity ents[N];
    KlyVec3 start[N];
    for (int i = 0; i < N; ++i) {
        start[i] = kly_v3(0.1f + 1.937f * (float)i, 1.3f + 0.011f * (float)i, 37.77f + 0.5f * (float)i);
        ents[i] = spawn(&r, r.main, r.hall, start[i]);
        KLY_REQUIRE(kly_shift_begin(r.sys, ents[i], &(KlyShiftDesc){ .to_world = echo, .duration_s = 1 }));
    }
    rig_tick(&r);
    int exact = 0;
    for (int i = 0; i < N; ++i) {
        const KlyTransform *t = kly_get(r.ecs, ents[i], KlyTransform);
        KLY_REQUIRE(t);
        float want = (float)((double)start[i].x + 128.0);
        exact += t->pos.x == want && t->pos.y == start[i].y && t->pos.z == start[i].z;
    }
    KLY_EXPECT_EQ_INT(exact, N);
    KLY_EXPECT(zone_of(&r, ents[0]) == kly_world_zone_entity(echo, ez));
    /* Explicit target: exactly the target's float position in the zone. */
    KlyEntity e = spawn(&r, r.main, r.hall, kly_v3(3.3f, 1, 1));
    KlyGlobalPos target = { { 0, 0, 0 }, { 17.123457f, 0.7f, 99.98765f } };
    KLY_REQUIRE(kly_shift_begin(r.sys, e, &(KlyShiftDesc){ .to_world = echo, .position = { .explicit_target = true,
                                                                                     .target = target } }));
    rig_tick(&r);
    const KlyTransform *t = kly_get(r.ecs, e, KlyTransform);
    KLY_REQUIRE(t);
    KLY_EXPECT(t->pos.x == (float)(128.0 + (double)target.local.x));
    KLY_EXPECT(t->pos.y == target.local.y && t->pos.z == target.local.z);
    rig_free(&r);
}

/* A shift saved mid-blend resumes where it was: same start time and blend,
 * cues already fired stay fired, the handle stays valid. */
static uint32_t drain_types(KlyShiftSystem *sys, uint32_t *cues, uint32_t *done, uint32_t *started) {
    KlyShiftEvent ev[16];
    uint32_t n = kly_shift_drain_events(sys, ev, 16);
    for (uint32_t i = 0; i < n; ++i) {
        if (ev[i].type == KLY_SHIFT_EVENT_CUE) (*cues)++;
        if (ev[i].type == KLY_SHIFT_EVENT_DONE) (*done)++;
        if (ev[i].type == KLY_SHIFT_EVENT_BLEND_STARTED) (*started)++;
    }
    return n;
}

KLY_TEST(shift_saved_mid_blend_resumes) {
    Rig r;
    rig_init(&r, false);
    KlySave *save = kly_save_create(r.ecs);
    KLY_REQUIRE(kly_shift_attach_save(r.sys, save));
    KlyShiftFx fx;
    KLY_REQUIRE(kly_shift_fx_parse(KLY_STR(k_fx), "death.kfx", &fx, NULL));
    kly_shift_register_effect(r.sys, 0xdea7, &fx);
    KlyEntity p = spawn(&r, r.main, r.hall, kly_v3(10, 1, 20));
    kly_entity_set_guid(r.ecs, p, 0x51f7);
    KlyShift s = kly_shift_begin(r.sys, p, &(KlyShiftDesc){ .to_world = r.spirit, .effect = 0xdea7, .duration_s = 1 });
    KLY_REQUIRE(s);
    for (int i = 0; i < 30; ++i) rig_tick(&r);
    KLY_EXPECT_EQ_INT(kly_shift_state(r.sys, s), KLY_SHIFT_BLENDING);
    uint32_t cues = 0, done = 0, started = 0;
    drain_types(r.sys, &cues, &done, &started);
    KLY_EXPECT_EQ_INT(cues, 1); /* the whoosh at 0 */
    KlyShiftBlend at_save;
    KLY_REQUIRE(kly_shift_blend(r.sys, s, r.now, &at_save));
    double t_save = r.now;
    KlyBinWriter w = { 0 };
    kly_save_write_mem(save, &w);
    /* Run it out, then go back to the save. */
    for (int i = 0; i < 40; ++i) rig_tick(&r);
    KLY_EXPECT_EQ_INT(kly_shift_state(r.sys, s), KLY_SHIFT_DONE);
    KlySaveReport rep = { 0 };
    KLY_REQUIRE(kly_save_read_mem(save, w.bytes.data, w.bytes.len, &rep));
    KLY_EXPECT_EQ_INT(rep.warning_count, 0);
    r.now = t_save;
    KLY_EXPECT_EQ_INT(kly_shift_state(r.sys, s), KLY_SHIFT_BLENDING);
    KlyShiftBlend b;
    KLY_REQUIRE(kly_shift_blend(r.sys, s, t_save, &b));
    KLY_EXPECT(memcmp(&b.t, &at_save.t, sizeof b.t) == 0);
    KLY_EXPECT(b.from == r.main && b.to == r.spirit && b.composite == at_save.composite);
    KLY_EXPECT(kly_shift_render_only(r.sys, r.main));
    cues = done = started = 0;
    for (int i = 0; i < 40; ++i) rig_tick(&r);
    drain_types(r.sys, &cues, &done, &started);
    KLY_EXPECT_EQ_INT(cues, 1); /* only the end cue: the whoosh had fired */
    KLY_EXPECT_EQ_INT(done, 1);
    KLY_EXPECT_EQ_INT(started, 0);
    KLY_EXPECT_EQ_INT(kly_shift_state(r.sys, s), KLY_SHIFT_DONE);
    /* Handles keep counting from the saved counter. */
    KlyShift s2 = kly_shift_begin(r.sys, p, &(KlyShiftDesc){ .to_world = r.main });
    KLY_EXPECT(s2 > s);
    /* A file without the chunk clears shifts in flight. */
    KlyBinWriter none = { 0 };
    kly_save_unregister_chunk(save, KLY_SAVE_CHUNK_SHIFTS);
    kly_save_write_mem(save, &none);
    KLY_REQUIRE(kly_shift_attach_save(r.sys, save));
    KLY_REQUIRE(kly_save_read_mem(save, none.bytes.data, none.bytes.len, NULL));
    KLY_EXPECT_EQ_INT(kly_shift_state(r.sys, s2), KLY_SHIFT_DONE);
    /* A corrupt table is rejected without touching the shifts. */
    KlyShift s3 = kly_shift_begin(r.sys, p, &(KlyShiftDesc){ .to_world = r.main });
    KLY_REQUIRE(s3);
    KlyBinWriter bad = { 0 };
    kly_bin_u32(&bad, 1);
    kly_bin_u32(&bad, 2);
    kly_bin_varu(&bad, 1);
    kly_bin_u32(&bad, 7); /* id beyond the counter */
    KlyBinReader br = kly_bin_reader(bad.bytes.data, bad.bytes.len);
    KlyStrBuf warn = { 0 };
    KLY_EXPECT(!kly_shift_read(r.sys, &br, &warn));
    KLY_EXPECT_EQ_INT(kly_shift_state(r.sys, s3), KLY_SHIFT_PENDING);
    kly_sb_free(&warn);
    kly_bin_free(&bad);
    kly_bin_free(&none);
    kly_save_report_free(&rep);
    kly_bin_free(&w);
    kly_save_destroy(save);
    rig_free(&r);
}

KLY_TEST(shift_simulation_continues_only_in_destination) {
    Rig r;
    rig_init(&r, false);
    KlyPhysics *phys = kly_physics_create(NULL);
    KlyPhysicsWorld *pw[2] = { kly_physics_world_create(phys, NULL), kly_physics_world_create(phys, NULL) };
    KlyWorld *ws[2] = { r.main, r.spirit };
    for (int i = 0; i < 2; ++i)
        r.phys[i] = kly_physics_ecs_bind(r.ecs, &(KlyPhysicsEcsDesc){ .world = pw[i], .world_entity = kly_world_entity(ws[i]),
                                                                      .transform = KLY_ID(KlyTransform), .module = 70 + (uint32_t)i });
    KlyEntity p = spawn(&r, r.main, r.hall, kly_v3(10, 20, 20));
    KlyRigidBody rb = kly_rigid_body_default(KLY_MOTION_DYNAMIC);
    rb.allow_sleeping = false;
    kly_set_id(r.ecs, p, KLY_ID(KlyRigidBody), &rb);
    kly_set(r.ecs, p, KlyCollider, { .type = KLY_SHAPE_SPHERE, .radius = 0.3f });
    for (int i = 0; i < 10; ++i) kly_ecs_progress(r.ecs, (float)DT);
    float y0 = kly_get(r.ecs, p, KlyTransform)->pos.y;
    KLY_EXPECT(y0 < 20.0f);
    KlyShift s = kly_shift_begin(r.sys, p, &(KlyShiftDesc){ .to_world = r.spirit, .duration_s = 1 });
    rig_tick(&r);
    KLY_REQUIRE(kly_shift_state(r.sys, s) == KLY_SHIFT_BLENDING);
    /* From the first blend tick the body lives in Spirit's physics, keeping its fall. */
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(pw[0]), 0);
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(pw[1]), 1);
    const KlyPhysicsHandle *h = kly_get(r.ecs, p, KlyPhysicsHandle);
    KLY_REQUIRE(h && h->world == (uint64_t)(uintptr_t)pw[1]);
    KLY_EXPECT(kly_physics_body_linear_velocity(pw[1], h->body).y < -1.0f);
    /* Stepping only Main changes nothing; stepping Spirit keeps it falling. */
    for (int i = 0; i < 5; ++i) kly_physics_world_step(pw[0]);
    KLY_EXPECT_NEAR(kly_physics_body_position(pw[1], h->body).y, y0, 1e-5);
    for (int i = 0; i < 10; ++i) kly_ecs_progress(r.ecs, (float)DT);
    KLY_EXPECT(kly_get(r.ecs, p, KlyTransform)->pos.y < y0 - 0.1f);
    kly_physics_ecs_unbind(r.phys[0]);
    kly_physics_ecs_unbind(r.phys[1]);
    kly_physics_world_destroy(pw[0]);
    kly_physics_world_destroy(pw[1]);
    rig_free(&r);
    kly_physics_destroy(phys);
}

KLY_TEST(shift_unknown_effect_falls_back) {
    Rig r;
    rig_init(&r, false);
    KlyEntity p = spawn(&r, r.main, r.hall, kly_v3(1, 1, 1));
    KlyShift s = kly_shift_begin(r.sys, p, &(KlyShiftDesc){ .to_world = r.spirit, .effect = 0x1234, .duration_s = 2 });
    rig_tick(&r);
    KlyShiftBlend b;
    KLY_REQUIRE(kly_shift_blend(r.sys, s, r.now + 1.0, &b));
    KLY_EXPECT_EQ_INT(b.composite, KLY_FX_CROSSFADE);
    KLY_EXPECT_NEAR(b.t, 0.5, 1e-6);
    rig_free(&r);
}
