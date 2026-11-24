/* Input actions, per-tick sampling, recording and replay. No backend: every
 * test injects KlyEvents directly. */
#include "kly_test.h"
#include "kly/fs.h"
#include "kly/kdl.h"
#include "kly/mem.h"
#include "kly/platform.h"
#include "kly/rng.h"

static const char *k_map_kdl =
    "action \"jump\" kind=\"button\" {\n"
    "    key \"Space\"\n"
    "    gamepad-button \"south\"\n"
    "}\n"
    "action \"move_x\" kind=\"axis\" {\n"
    "    key \"D\"\n"
    "    key \"A\" scale=-1.0\n"
    "    gamepad-axis \"left_x\" deadzone=0.2\n"
    "}\n"
    "action \"look_x\" kind=\"axis\" clamp=#false { mouse-axis \"x\" scale=0.5 }\n"
    "action \"fire\" {\n"
    "    mouse-button \"left\"\n"
    "    gamepad-axis \"right_trigger\" threshold=0.3\n"
    "}\n"
    "action \"p2_jump\" { gamepad-button \"south\" gamepad=1 }\n";

static KlyInputMap *load_map(const char *text) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyInputMap *m = kly_input_map_create();
    bool ok = kly_kdl_parse(&doc, kly_str(text));
    char err[256] = { 0 };
    if (ok) ok = kly_input_map_load_kdl(m, &doc.root, err, sizeof err);
    if (!ok) kly_test_fail(__FILE__, __LINE__, "map load failed: %s %s", doc.error, err);
    kly_kdl_free(&doc);
    return m;
}

static KlyEvent key_ev(KlyKey k, bool down) {
    KlyEvent e = { .type = down ? KLY_EVENT_KEY_DOWN : KLY_EVENT_KEY_UP };
    e.key.key = k;
    return e;
}

static KlyEvent pad_ev(KlyEventType t, uint32_t device, int32_t control, float value) {
    KlyEvent e = { .type = t };
    e.gamepad.device = device;
    e.gamepad.button = control;
    e.gamepad.value = value;
    return e;
}

static void feed(KlyInput *in, KlyEvent e) { kly_input_feed(in, &e); }

KLY_TEST(input_names) {
    KLY_EXPECT_EQ_INT(kly_key_from_name("space"), KLY_KEY_SPACE);
    KLY_EXPECT_EQ_INT(kly_key_from_name("Enter"), KLY_KEY_RETURN);
    KLY_EXPECT_EQ_INT(kly_key_from_name("nope"), KLY_KEY_UNKNOWN);
    KLY_EXPECT_STR(kly_key_name(KLY_KEY_RETURN), "Return");
    KLY_EXPECT_EQ_INT(kly_mouse_button_from_name("Right"), KLY_MOUSE_RIGHT);
    KLY_EXPECT_EQ_INT(kly_gamepad_button_from_name("dpad_left"), KLY_PAD_DPAD_LEFT);
    KLY_EXPECT_EQ_INT(kly_gamepad_axis_from_name("right_trigger"), KLY_PAD_RIGHT_TRIGGER);
    KLY_EXPECT_EQ_INT(kly_gamepad_axis_from_name("bogus"), -1);
}

KLY_TEST(input_map_load_and_errors) {
    KlyInputMap *m = load_map(k_map_kdl);
    KLY_EXPECT_EQ_INT(kly_input_map_action_count(m), 5);
    uint32_t jump = kly_input_map_find(m, "jump");
    KLY_EXPECT_EQ_INT(jump, 0);
    KLY_EXPECT_EQ_INT(kly_input_map_binding_count(m, jump), 2);
    KLY_EXPECT_EQ_INT(kly_input_map_action_kind(m, kly_input_map_find(m, "move_x")), KLY_ACTION_AXIS);
    KLY_EXPECT_EQ_INT(kly_input_map_find(m, "missing"), KLY_ACTION_NONE);
    /* Same name, different kind is refused. */
    KLY_EXPECT_EQ_INT(kly_input_map_add_action(m, "jump", KLY_ACTION_AXIS), KLY_ACTION_NONE);
    KLY_EXPECT_EQ_INT(kly_input_map_add_action(m, "jump", KLY_ACTION_BUTTON), jump);
    kly_input_map_destroy(m);

    const char *bad[] = {
        "action \"x\" { key \"NoSuchKey\" }",
        "action \"x\" { joystick \"a\" }",
        "action \"x\" kind=\"slider\"",
        "action { key \"A\" }",
    };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(bad); ++i) {
        KlyKdlDoc doc;
        kly_kdl_init(&doc);
        KLY_REQUIRE(kly_kdl_parse(&doc, kly_str(bad[i])));
        KlyInputMap *bm = kly_input_map_create();
        char err[128] = { 0 };
        KLY_EXPECT(!kly_input_map_load_kdl(bm, &doc.root, err, sizeof err));
        KLY_EXPECT(strstr(err, "line 1") != NULL);
        kly_input_map_destroy(bm);
        kly_kdl_free(&doc);
    }
}

KLY_TEST(input_map_kdl_round_trip) {
    KlyInputMap *m = load_map(k_map_kdl);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    kly_input_map_write_kdl(m, &doc, &doc.root);
    KlyStrBuf sb = { 0 };
    kly_kdl_write(&doc.root, &sb);
    KlyInputMap *m2 = load_map(kly_sb_cstr(&sb));
    KLY_EXPECT_EQ_U64(kly_input_map_hash(m), kly_input_map_hash(m2));
    kly_sb_free(&sb);
    kly_kdl_free(&doc);
    kly_input_map_destroy(m);
    kly_input_map_destroy(m2);
}

KLY_TEST(input_buttons_edges_and_taps) {
    KlyInputMap *m = load_map(k_map_kdl);
    KlyInput *in = kly_input_create(m);
    uint32_t jump = kly_input_map_find(m, "jump");

    kly_input_tick(in);
    KLY_EXPECT(!kly_input_down(in, jump));

    feed(in, key_ev(KLY_KEY_SPACE, true));
    kly_input_tick(in);
    KLY_EXPECT(kly_input_down(in, jump) && kly_input_pressed(in, jump));
    KLY_EXPECT_NEAR(kly_input_value(in, jump), 1.0, 0);

    KlyEvent rep = key_ev(KLY_KEY_SPACE, true);
    rep.key.repeat = true;
    kly_input_feed(in, &rep);
    kly_input_tick(in);
    KLY_EXPECT(kly_input_down(in, jump) && !kly_input_pressed(in, jump));

    feed(in, key_ev(KLY_KEY_SPACE, false));
    kly_input_tick(in);
    KLY_EXPECT(!kly_input_down(in, jump) && kly_input_released(in, jump));

    /* A tap entirely between two ticks still shows up for one tick. */
    feed(in, key_ev(KLY_KEY_SPACE, true));
    feed(in, key_ev(KLY_KEY_SPACE, false));
    kly_input_tick(in);
    KLY_EXPECT(kly_input_pressed(in, jump));
    kly_input_tick(in);
    KLY_EXPECT(kly_input_released(in, jump) && !kly_input_down(in, jump));

    /* Focus loss releases held keys. */
    feed(in, key_ev(KLY_KEY_SPACE, true));
    kly_input_tick(in);
    KlyEvent fl = { .type = KLY_EVENT_WINDOW_FOCUS_LOST };
    kly_input_feed(in, &fl);
    kly_input_tick(in);
    KLY_EXPECT(!kly_input_down(in, jump));
    KLY_EXPECT_EQ_INT(kly_input_tick_index(in), 8);

    /* Out-of-range action reads as idle. */
    KLY_EXPECT(!kly_input_down(in, 999));
    kly_input_destroy(in);
    kly_input_map_destroy(m);
}

KLY_TEST(input_axes_deadzone_mouse_and_clamp) {
    KlyInputMap *m = load_map(k_map_kdl);
    KlyInput *in = kly_input_create(m);
    uint32_t move = kly_input_map_find(m, "move_x"), look = kly_input_map_find(m, "look_x");

    feed(in, key_ev(KLY_KEY_D, true));
    kly_input_tick(in);
    KLY_EXPECT_NEAR(kly_input_value(in, move), 1.0, 0);
    feed(in, key_ev(KLY_KEY_A, true));
    kly_input_tick(in);
    KLY_EXPECT_NEAR(kly_input_value(in, move), 0.0, 0);
    KLY_EXPECT(!kly_input_down(in, move));
    feed(in, key_ev(KLY_KEY_D, false));
    kly_input_tick(in);
    KLY_EXPECT_NEAR(kly_input_value(in, move), -1.0, 0);
    feed(in, key_ev(KLY_KEY_A, false));

    /* Gamepad stick with deadzone 0.2: 0.1 -> 0, 0.6 -> 0.5, 1.0 -> 1. */
    feed(in, pad_ev(KLY_EVENT_GAMEPAD_ADDED, 77, 0, 0));
    feed(in, pad_ev(KLY_EVENT_GAMEPAD_AXIS, 77, KLY_PAD_LEFT_X, 0.1f));
    kly_input_tick(in);
    KLY_EXPECT_NEAR(kly_input_value(in, move), 0.0, 0);
    feed(in, pad_ev(KLY_EVENT_GAMEPAD_AXIS, 77, KLY_PAD_LEFT_X, 0.6f));
    kly_input_tick(in);
    KLY_EXPECT_NEAR(kly_input_value(in, move), 0.5, 1e-6);
    /* Keyboard plus stick clamps to 1. */
    feed(in, key_ev(KLY_KEY_D, true));
    kly_input_tick(in);
    KLY_EXPECT_NEAR(kly_input_value(in, move), 1.0, 0);
    feed(in, key_ev(KLY_KEY_D, false));
    feed(in, pad_ev(KLY_EVENT_GAMEPAD_AXIS, 77, KLY_PAD_LEFT_X, -1.0f));
    kly_input_tick(in);
    KLY_EXPECT_NEAR(kly_input_value(in, move), -1.0, 1e-6);

    /* Mouse deltas accumulate per tick, unclamped, then reset. */
    KlyEvent mm = { .type = KLY_EVENT_MOUSE_MOTION };
    mm.motion.dx = 10.0f;
    kly_input_feed(in, &mm);
    kly_input_feed(in, &mm);
    kly_input_tick(in);
    KLY_EXPECT_NEAR(kly_input_value(in, look), 10.0, 0);
    kly_input_tick(in);
    KLY_EXPECT_NEAR(kly_input_value(in, look), 0.0, 0);

    kly_input_destroy(in);
    kly_input_map_destroy(m);
}

KLY_TEST(input_trigger_threshold_and_gamepad_slots) {
    KlyInputMap *m = load_map(k_map_kdl);
    KlyInput *in = kly_input_create(m);
    uint32_t fire = kly_input_map_find(m, "fire"), jump = kly_input_map_find(m, "jump");
    uint32_t p2 = kly_input_map_find(m, "p2_jump");

    feed(in, pad_ev(KLY_EVENT_GAMEPAD_ADDED, 5, 0, 0));
    feed(in, pad_ev(KLY_EVENT_GAMEPAD_ADDED, 9, 0, 0));
    KLY_EXPECT_EQ_INT(kly_input_gamepad_slot(in, 5), 0);
    KLY_EXPECT_EQ_INT(kly_input_gamepad_slot(in, 9), 1);

    feed(in, pad_ev(KLY_EVENT_GAMEPAD_AXIS, 5, KLY_PAD_RIGHT_TRIGGER, 0.2f));
    kly_input_tick(in);
    KLY_EXPECT(!kly_input_down(in, fire));
    KLY_EXPECT_NEAR(kly_input_value(in, fire), 0.2, 1e-6); /* analog amount below threshold */
    feed(in, pad_ev(KLY_EVENT_GAMEPAD_AXIS, 5, KLY_PAD_RIGHT_TRIGGER, 0.4f));
    kly_input_tick(in);
    KLY_EXPECT(kly_input_pressed(in, fire));

    /* p2_jump listens to slot 1 only; jump to any pad. */
    feed(in, pad_ev(KLY_EVENT_GAMEPAD_BUTTON_DOWN, 5, KLY_PAD_SOUTH, 1));
    kly_input_tick(in);
    KLY_EXPECT(kly_input_down(in, jump) && !kly_input_down(in, p2));
    feed(in, pad_ev(KLY_EVENT_GAMEPAD_BUTTON_DOWN, 9, KLY_PAD_SOUTH, 1));
    kly_input_tick(in);
    KLY_EXPECT(kly_input_down(in, p2));

    /* Unplugging pad 5 frees slot 0 for the next pad; pad 9 keeps slot 1. */
    feed(in, pad_ev(KLY_EVENT_GAMEPAD_REMOVED, 5, 0, 0));
    feed(in, pad_ev(KLY_EVENT_GAMEPAD_ADDED, 12, 0, 0));
    KLY_EXPECT_EQ_INT(kly_input_gamepad_slot(in, 12), 0);
    KLY_EXPECT_EQ_INT(kly_input_gamepad_slot(in, 9), 1);
    KLY_EXPECT_EQ_INT(kly_input_gamepad_slot(in, 5), UINT32_MAX);
    kly_input_tick(in);
    KLY_EXPECT(!kly_input_down(in, fire)); /* trigger state left with pad 5 */

    kly_input_destroy(in);
    kly_input_map_destroy(m);
}

/* ---- recording and replay ---- */

typedef struct Sim {
    float x, vx, look;
    int32_t jumps, shots;
    uint64_t hash;
} Sim;

/* A toy fixed-tick simulation driven only by actions. */
static void sim_step(Sim *s, const KlyInputMap *m, const KlyInput *in) {
    s->vx = kly_input_value(in, kly_input_map_find(m, "move_x")) * 4.0f;
    s->x += s->vx * (1.0f / 60.0f);
    s->look += kly_input_value(in, kly_input_map_find(m, "look_x"));
    if (kly_input_pressed(in, kly_input_map_find(m, "jump"))) s->jumps++;
    if (kly_input_pressed(in, kly_input_map_find(m, "fire"))) s->shots++;
    uint32_t bits[3];
    memcpy(&bits[0], &s->x, 4);
    memcpy(&bits[1], &s->look, 4);
    bits[2] = (uint32_t)(s->jumps * 1000 + s->shots);
    s->hash = kly_hash_bytes(bits, sizeof bits, s->hash);
}

/* Random device events at "frame rate" (1-3 events between ticks). */
static void random_events(KlyInput *in, KlyRng *r) {
    uint32_t n = kly_rng_below(r, 4);
    for (uint32_t i = 0; i < n; ++i) {
        switch (kly_rng_below(r, 6)) {
        case 0: feed(in, key_ev(KLY_KEY_SPACE, kly_rng_below(r, 2))); break;
        case 1: feed(in, key_ev(kly_rng_below(r, 2) ? KLY_KEY_A : KLY_KEY_D, kly_rng_below(r, 2))); break;
        case 2: {
            KlyEvent mm = { .type = KLY_EVENT_MOUSE_MOTION };
            mm.motion.dx = (float)kly_rng_range_i32(r, -20, 20) * 0.25f;
            kly_input_feed(in, &mm);
            break;
        }
        case 3: {
            KlyEvent mb = { .type = kly_rng_below(r, 2) ? KLY_EVENT_MOUSE_BUTTON_DOWN : KLY_EVENT_MOUSE_BUTTON_UP };
            mb.button.button = KLY_MOUSE_LEFT;
            kly_input_feed(in, &mb);
            break;
        }
        case 4: feed(in, pad_ev(KLY_EVENT_GAMEPAD_AXIS, 3, KLY_PAD_LEFT_X, kly_rng_f32(r) * 2.0f - 1.0f)); break;
        default: feed(in, pad_ev(KLY_EVENT_GAMEPAD_AXIS, 3, KLY_PAD_RIGHT_TRIGGER, kly_rng_f32(r))); break;
        }
    }
}

#define REPLAY_TICKS 600

KLY_TEST(input_record_replay_reproduces_simulation) {
    KlyInputMap *m = load_map(k_map_kdl);
    KlyInput *live = kly_input_create(m);
    KlyInputRecording *rec = kly_input_recording_create();
    kly_input_record(live, rec);
    feed(live, pad_ev(KLY_EVENT_GAMEPAD_ADDED, 3, 0, 0));

    KlyRng r = kly_rng_seed(1234, 1);
    Sim a = { 0 };
    static uint64_t live_hashes[REPLAY_TICKS], input_hashes[REPLAY_TICKS];
    for (int t = 0; t < REPLAY_TICKS; ++t) {
        random_events(live, &r);
        kly_input_tick(live);
        sim_step(&a, m, live);
        live_hashes[t] = a.hash;
        input_hashes[t] = kly_input_state_hash(live);
    }
    kly_input_record(live, NULL);
    KLY_EXPECT_EQ_U64(kly_input_recording_ticks(rec), REPLAY_TICKS);
    KLY_EXPECT(a.jumps > 0 && a.shots > 0);

    /* Replay through a file, into a fresh input with no devices at all. */
    char path[512];
    snprintf(path, sizeof path, "%s/session.kinput", kly_test_tmpdir());
    KLY_REQUIRE(kly_input_recording_save(rec, path));
    KlyInputRecording *loaded = kly_input_recording_load(path);
    KLY_REQUIRE(loaded);
    size_t s1, s2;
    const uint8_t *b1 = kly_input_recording_bytes(rec, &s1);
    const uint8_t *b2 = kly_input_recording_bytes(loaded, &s2);
    KLY_EXPECT(s1 == s2 && memcmp(b1, b2, s1) == 0);

    KlyInput *replay = kly_input_create(m);
    KLY_REQUIRE(kly_input_replay(replay, loaded));
    Sim b = { 0 };
    int first_divergence = -1;
    for (int t = 0; t < REPLAY_TICKS; ++t) {
        /* Device events during replay are ignored. */
        feed(replay, key_ev(KLY_KEY_D, true));
        kly_input_tick(replay);
        sim_step(&b, m, replay);
        if (first_divergence < 0 &&
            (b.hash != live_hashes[t] || kly_input_state_hash(replay) != input_hashes[t]))
            first_divergence = t;
    }
    KLY_EXPECT_EQ_INT(first_divergence, -1);
    KLY_EXPECT(kly_input_replay_finished(replay));
    /* Past the end everything reads idle. */
    kly_input_tick(replay);
    KLY_EXPECT_NEAR(kly_input_value(replay, kly_input_map_find(m, "move_x")), 0.0, 0);

    /* The recording is compact: only changes are stored. */
    KLY_EXPECT(s1 < (size_t)REPLAY_TICKS * 5 * 6);

    kly_input_destroy(replay);
    kly_input_destroy(live);
    kly_input_recording_destroy(loaded);
    kly_input_recording_destroy(rec);
    kly_input_map_destroy(m);
}

KLY_TEST(input_replay_matches_actions_by_name) {
    KlyInputMap *m = load_map("action \"a\" { key \"A\" }\naction \"b\" { key \"B\" }\n");
    KlyInput *live = kly_input_create(m);
    KlyInputRecording *rec = kly_input_recording_create();
    kly_input_record(live, rec);
    feed(live, key_ev(KLY_KEY_B, true));
    kly_input_tick(live);
    feed(live, key_ev(KLY_KEY_A, true));
    kly_input_tick(live);
    kly_input_record(live, NULL);

    /* Reordered map with an extra action: "b" and "a" still line up. */
    KlyInputMap *m2 = load_map("action \"c\" { key \"C\" }\naction \"b\" { key \"B\" }\n"
                               "action \"a\" { key \"A\" }\n");
    KlyInput *rp = kly_input_create(m2);
    KLY_REQUIRE(kly_input_replay(rp, rec));
    kly_input_tick(rp);
    KLY_EXPECT(kly_input_down(rp, kly_input_map_find(m2, "b")));
    KLY_EXPECT(!kly_input_down(rp, kly_input_map_find(m2, "a")));
    kly_input_tick(rp);
    KLY_EXPECT(kly_input_pressed(rp, kly_input_map_find(m2, "a")));
    KLY_EXPECT(!kly_input_down(rp, kly_input_map_find(m2, "c")));

    /* A map sharing no action names can't replay it. */
    KlyInputMap *m3 = load_map("action \"zzz\" { key \"Z\" }\n");
    KlyInput *rp3 = kly_input_create(m3);
    KLY_EXPECT(!kly_input_replay(rp3, rec));

    kly_input_destroy(rp3);
    kly_input_map_destroy(m3);
    kly_input_destroy(rp);
    kly_input_map_destroy(m2);
    kly_input_destroy(live);
    kly_input_recording_destroy(rec);
    kly_input_map_destroy(m);
}

KLY_TEST(input_recording_rejects_corrupt_files) {
    KlyInputMap *m = load_map(k_map_kdl);
    KlyInput *live = kly_input_create(m);
    KlyInputRecording *rec = kly_input_recording_create();
    kly_input_record(live, rec);
    for (int t = 0; t < 20; ++t) {
        feed(live, key_ev(KLY_KEY_SPACE, t & 1));
        kly_input_tick(live);
    }
    size_t size;
    const uint8_t *bytes = kly_input_recording_bytes(rec, &size);
    uint8_t *copy = (uint8_t *)kly_alloc(size);
    memcpy(copy, bytes, size);
    char path[512];
    snprintf(path, sizeof path, "%s/bad.kinput", kly_test_tmpdir());

    KLY_REQUIRE(kly_fs_write(path, copy, size - 3)); /* truncated */
    KLY_EXPECT(kly_input_recording_load(path) == NULL);
    copy[0] = 'X'; /* bad magic */
    KLY_REQUIRE(kly_fs_write(path, copy, size));
    KLY_EXPECT(kly_input_recording_load(path) == NULL);
    KLY_EXPECT(kly_input_recording_load("/nonexistent/x.kinput") == NULL);

    kly_free(copy);
    kly_input_destroy(live);
    kly_input_recording_destroy(rec);
    kly_input_map_destroy(m);
}

/* The runtime hands out its map mutable: actions added after the input was
 * created get state at the next tick (no overflow), and a recording in
 * progress keeps the actions it started with. */
KLY_TEST(input_map_grows_after_create) {
    KlyInputMap *m = load_map(k_map_kdl);
    KlyInput *in = kly_input_create(m);
    KlyInputRecording *rec = kly_input_recording_create();
    kly_input_record(in, rec);
    kly_input_tick(in);
    uint32_t first = kly_input_map_action_count(m);
    uint32_t added[40];
    char name[32];
    for (uint32_t i = 0; i < 40; ++i) {
        snprintf(name, sizeof name, "extra_%u", i);
        added[i] = kly_input_map_add_action(m, name, KLY_ACTION_BUTTON);
        KlyBinding b = { .source = KLY_BIND_KEY, .code = (int32_t)(KLY_KEY_A + (int)(i % 26)), .gamepad = -1 };
        kly_input_map_bind(m, added[i], &b);
    }
    KLY_EXPECT_EQ_INT(kly_input_map_action_count(m), first + 40);
    /* Before the next tick the new actions read as idle. */
    KLY_EXPECT(!kly_input_down(in, added[39]));
    feed(in, key_ev(KLY_KEY_A, true));
    kly_input_tick(in);
    KLY_EXPECT(kly_input_down(in, added[0]) && kly_input_pressed(in, added[0]));
    KLY_EXPECT(kly_input_down(in, added[26]));
    KLY_EXPECT(!kly_input_down(in, added[1]));
    (void)kly_input_state_hash(in);
    feed(in, key_ev(KLY_KEY_A, false));
    kly_input_tick(in);
    KLY_EXPECT(kly_input_released(in, added[0]) && kly_input_released(in, added[26]));
    kly_input_record(in, NULL);
    /* The recording names only the original actions and replays cleanly. */
    KLY_EXPECT_EQ_INT(kly_input_recording_ticks(rec), 3);
    KlyInput *re = kly_input_create(m);
    KLY_EXPECT(kly_input_replay(re, rec));
    for (int t = 0; t < 3; ++t) kly_input_tick(re);
    KLY_EXPECT(kly_input_replay_finished(re));
    kly_input_destroy(re);
    kly_input_recording_destroy(rec);
    kly_input_destroy(in);
    kly_input_map_destroy(m);
}
