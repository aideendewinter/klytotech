/* Sounds and save slots from scripts (kly/sound.h, kly/save_slots.h):
 * the sound events a session makes, the same on 1 and 3 workers and in a
 * replay; looping sounds and Sound Emitters through a save and a load; a
 * script's save, list, delete and load of slots; a load during play; and a
 * replay of a session that saved and loaded, verified with the save files
 * gone.
 *
 * The scripts (tests/fixtures/scripts_io) are compiled in as the scripts
 * module (KLY_MODULE_STATIC). Asset GUIDs are made up: without a mixer
 * nothing opens them, and the events are the same. */
#define KLY_MODULE_STATIC
#include "runtime_fixtures.h"

#include "kly/audio.h"
#include "kly/module.h"
#include "kly/script.h"
#include "kly/settings.h"
#include "kly/sound.h"

#include "fixtures/scripts_io/Jukebox.c"
#include "fixtures/scripts_io/SaveMenu.c"

static const KlyScriptDef *const io_scripts[] = { &Jukebox__kly_script, &SaveMenu__kly_script };
static void io_load(KlyModuleCtx *ctx) { kly_scripts_load(ctx, io_scripts, KLY_ARRAY_COUNT(io_scripts)); }
static void io_unload(KlyModuleCtx *ctx) { kly_scripts_unload(ctx); }
static const KlyStaticModule io_module = { KLY_SCRIPTS_MODULE, io_load, io_unload };

#define JUKEBOX_GUID 6000u
#define LOOP_EMITTER_GUID 6001u
#define SHOT_EMITTER_GUID 6002u
#define MENU_GUID 6003u
#define DING 101u
#define TUNE 102u
#define HUM_ASSET 103u
#define BELL_ASSET 104u

/* The line project with, in zone 0, the jukebox, a looping emitter, a
 * one-shot emitter and the save menu (its ticks from `menu`, the fields
 * after "SaveMenu"). */
static void io_project(const char *root, const char *menu) {
    rf_line_project(root);
    const char *rel = "worlds/Main/zones/x+0000.y+0000.z+0000.kzone";
    size_t n;
    char *text = rf_read_rel(root, rel, &n);
    KLY_REQUIRE(text != NULL);
    KlyStrBuf z = { 0 };
    kly_sb_append_c(&z, text);
    kly_free(text);
    kly_sb_appendf(&z,
                   "entity %u {\n    KlyName name=\"jukebox\"\n"
                   "    KlyTransform { pos 20.0 1.0 20.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
                   "    Jukebox ding=%u tune=%u\n}\n"
                   "entity %u {\n    KlyName name=\"hum\"\n"
                   "    KlyTransform { pos 30.0 1.0 20.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
                   "    KlySoundEmitter sound=%u bus=2 volume=0.8 pitch=1.0 loop=#true autoplay=#true spatial=#true "
                   "min_distance=1.0 max_distance=25.0\n}\n"
                   "entity %u {\n    KlyName name=\"bell\"\n"
                   "    KlyTransform { pos 34.0 1.0 20.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
                   "    KlySoundEmitter sound=%u volume=1.0 autoplay=#true\n}\n"
                   "entity %u {\n    KlyName name=\"menu\"\n    KlyTransform\n    SaveMenu %s\n}\n",
                   JUKEBOX_GUID, DING, TUNE, LOOP_EMITTER_GUID, HUM_ASSET, SHOT_EMITTER_GUID, BELL_ASSET, MENU_GUID,
                   menu ? menu : "");
    rf_write(root, rel, kly_sb_cstr(&z));
    kly_sb_free(&z);
}

static void saves_dir(const char *root, char *out, size_t cap) { snprintf(out, cap, "%s/slots", root); }

static KlyRuntime *io_runtime(const char *root, uint32_t workers, bool new_game) {
    char dir[600];
    saves_dir(root, dir, sizeof dir);
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = workers, .settings_path = "",
                                                           .save_dir = dir, .static_modules = &io_module,
                                                           .static_module_count = 1 });
    if (rt && new_game) kly_runtime_new_game(rt);
    return rt;
}

#define GET(rt, guid, T) ((T *)kly_get_mut(kly_runtime_ecs(rt), rf_by_guid((rt), (guid)), T))

static bool has_event(KlyRuntime *rt, uint32_t type, bool (*match)(const KlySoundEvent *)) {
    uint32_t n;
    const KlySoundEvent *ev = kly_runtime_sound_events(rt, &n);
    for (uint32_t i = 0; i < n; i++)
        if (ev[i].type == type && (!match || match(&ev[i]))) return true;
    return false;
}
static bool is_music(const KlySoundEvent *e) { return e->asset == TUNE && e->loop && e->bus == KLY_SOUND_MUSIC; }
static bool is_loop_emitter(const KlySoundEvent *e) { return e->emitter == LOOP_EMITTER_GUID && e->loop; }
static bool is_shot_emitter(const KlySoundEvent *e) { return e->emitter == SHOT_EMITTER_GUID && !e->loop; }
static bool is_point(const KlySoundEvent *e) { return e->place == KLY_SOUND_AT_POINT && e->world != NULL; }
static bool is_on_jukebox(const KlySoundEvent *e) { return e->place == KLY_SOUND_ON_ENTITY && e->entity == JUKEBOX_GUID; }
static bool is_music_bus(const KlySoundEvent *e) { return e->bus == KLY_SOUND_MUSIC && e->volume == 0.5f; }

/* ---- sound events ---- */

#define SND_TICKS 90

typedef struct SoundRun {
    uint64_t hash[SND_TICKS];
    uint32_t events[SND_TICKS];
    uint64_t digest;
} SoundRun;

static void sound_run(const char *root, uint32_t workers, const char *record, const char *replay, SoundRun *out) {
    KlyRuntime *rt = io_runtime(root, workers, true);
    KLY_REQUIRE(rt != NULL);
    if (record) KLY_CHECK(kly_runtime_record_start(rt, record, KLY_DIGEST_ALL));
    if (replay) KLY_CHECK(kly_runtime_replay_start(rt, replay, true));
    for (int t = 0; t < SND_TICKS; t++) {
        if (!replay) rf_key(rt, KLY_KEY_D, t >= 30 && t < 60);
        kly_runtime_tick(rt);
        kly_runtime_sound_events(rt, &out->events[t]);
        out->hash[t] = kly_runtime_sound_hash(rt);
    }
    KlyStateDigest d = { 0 };
    kly_runtime_digest(rt, KLY_DIGEST_ALL, &d);
    out->digest = d.hash;
    kly_digest_free(&d);
    if (record) KLY_CHECK(kly_runtime_record_stop(rt));
    if (replay) {
        KlyReplayResult res;
        kly_runtime_replay_result(rt, &res);
        if (res.diverged) fprintf(stderr, "    replay diverged at tick %llu: %s\n", (unsigned long long)res.tick, res.component);
        KLY_EXPECT(!res.diverged);
        KLY_EXPECT(res.verified > 0);
        kly_runtime_replay_stop(rt);
    }
    kly_runtime_destroy(rt);
}

KLY_TEST(script_sounds_make_events_with_tick_stable_handles) {
    char root[512];
    io_project(rf_dir("sound-events", root, sizeof root), NULL);
    KlyRuntime *rt = io_runtime(root, 2, true);
    KLY_REQUIRE(rt != NULL);
    bool music = false, loop_emitter = false, shot_emitter = false, point = false, on_entity = false, bus = false;
    for (int t = 0; t < 60; t++) {
        kly_runtime_tick(rt);
        music |= has_event(rt, KLY_SOUND_EVENT_PLAY, is_music);
        loop_emitter |= has_event(rt, KLY_SOUND_EVENT_PLAY, is_loop_emitter);
        shot_emitter |= has_event(rt, KLY_SOUND_EVENT_PLAY, is_shot_emitter);
        point |= has_event(rt, KLY_SOUND_EVENT_PLAY, is_point);
        on_entity |= has_event(rt, KLY_SOUND_EVENT_PLAY, is_on_jukebox);
        bus |= has_event(rt, KLY_SOUND_EVENT_BUS, is_music_bus);
    }
    KLY_EXPECT(music && loop_emitter && shot_emitter && point && on_entity && bus);
    /* handles: (tick + 1) << 20 | n, the music the first sound of tick 5 */
    Jukebox *j = GET(rt, JUKEBOX_GUID, Jukebox);
    KLY_REQUIRE(j != NULL);
    KLY_EXPECT_EQ_INT(j->music, (6ull << 20) | 1);
    KLY_EXPECT(kly_runtime_sound_looping(rt, j->music));
    KLY_EXPECT(kly_runtime_sound_looping(rt, j->hum));
    uint32_t nl;
    const KlySoundEvent *loops = kly_runtime_sound_loops(rt, &nl);
    KLY_REQUIRE(nl == 2);
    KLY_EXPECT_EQ_INT(loops[0].sound, j->music);
    KLY_EXPECT(loops[0].volume == 0.25f); /* turned down at tick 20 */
    KLY_EXPECT(loops[1].pitch == 1.5f);   /* the hum's pitch, tick 25 */
    KLY_EXPECT(kly_runtime_sound_bus_volume(rt, KLY_SOUND_MUSIC) == 0.5f);
    /* emitters: the loop plays, the one-shot played and is back to rest */
    const KlySoundEmitter *hum = GET(rt, LOOP_EMITTER_GUID, KlySoundEmitter), *bell = GET(rt, SHOT_EMITTER_GUID, KlySoundEmitter);
    KLY_REQUIRE(hum && bell);
    KLY_EXPECT(hum->playing && hum->started == 1 && hum->owner == LOOP_EMITTER_GUID);
    KLY_EXPECT(!bell->playing && !bell->started && bell->owner == SHOT_EMITTER_GUID);
    /* a stopped loop is gone; a script stopping an emitter stops it at the tick's end */
    KLY_EXPECT(kly_runtime_sound_stop(rt, j->music));
    KLY_EXPECT(!kly_runtime_sound_looping(rt, j->music));
    KLY_EXPECT(!kly_runtime_sound_stop(rt, 0));
    GET(rt, LOOP_EMITTER_GUID, KlySoundEmitter)->playing = false;
    kly_runtime_tick(rt);
    KLY_EXPECT(has_event(rt, KLY_SOUND_EVENT_STOP, is_loop_emitter));
    KLY_EXPECT_EQ_INT(GET(rt, LOOP_EMITTER_GUID, KlySoundEmitter)->started, 0);
    /* the "#sound" digest cell */
    KlyStateDigest d = { 0 };
    kly_runtime_digest(rt, KLY_DIGEST_RUNTIME, &d);
    bool cell = false;
    kly_vec_foreach(KlyDigestCell, c, &d.cells) cell |= strcmp(c->name, "#sound") == 0;
    KLY_EXPECT(cell);
    kly_digest_free(&d);
    kly_runtime_destroy(rt);
}

KLY_TEST(script_sounds_replay_to_identical_events_on_1_and_3_workers) {
    char root[512], rec[600];
    io_project(rf_dir("sound-det", root, sizeof root), NULL);
    snprintf(rec, sizeof rec, "%s/sounds.krec", root);
    static SoundRun one, three, replayed;
    sound_run(root, 1, rec, NULL, &one);
    sound_run(root, 3, NULL, NULL, &three);
    sound_run(root, 3, NULL, rec, &replayed);
    int first = -1, first_replay = -1;
    uint32_t total = 0;
    for (int t = 0; t < SND_TICKS; t++) {
        total += one.events[t];
        if (first < 0 && (one.hash[t] != three.hash[t] || one.events[t] != three.events[t])) first = t;
        if (first_replay < 0 && (one.hash[t] != replayed.hash[t] || one.events[t] != replayed.events[t])) first_replay = t;
    }
    if (first >= 0) fprintf(stderr, "    1 and 3 workers differ at tick %d\n", first);
    if (first_replay >= 0) fprintf(stderr, "    the replay differs at tick %d\n", first_replay);
    KLY_EXPECT_EQ_INT(first, -1);
    KLY_EXPECT_EQ_INT(first_replay, -1);
    KLY_EXPECT(total > 10);
    KLY_EXPECT(one.digest == three.digest);
}

/* ---- saves ---- */

KLY_TEST(sound_loops_and_emitters_come_back_after_a_load) {
    char root[512];
    io_project(rf_dir("sound-save", root, sizeof root), NULL);
    KlyRuntime *rt = io_runtime(root, 2, true);
    KLY_REQUIRE(rt != NULL);
    kly_runtime_run_ticks(rt, 30);
    KlyBinWriter w = { 0 };
    kly_runtime_save_mem(rt, &w);
    uint32_t nl;
    const KlySoundEvent *l = kly_runtime_sound_loops(rt, &nl);
    KLY_REQUIRE(nl == 2);
    KlySoundEvent saved[2] = { l[0], l[1] };
    uint64_t after[20];
    for (int t = 0; t < 20; t++) {
        kly_runtime_tick(rt);
        after[t] = kly_runtime_sound_hash(rt);
    }
    kly_runtime_destroy(rt);

    rt = io_runtime(root, 2, false);
    KLY_REQUIRE(rt != NULL);
    KlySaveReport rep = { 0 };
    KLY_REQUIRE(kly_runtime_load_mem(rt, w.bytes.data, w.bytes.len, &rep));
    kly_save_report_free(&rep);
    l = kly_runtime_sound_loops(rt, &nl);
    KLY_REQUIRE(nl == 2);
    for (uint32_t i = 0; i < 2; i++) {
        KLY_EXPECT_EQ_INT(l[i].sound, saved[i].sound);
        KLY_EXPECT_EQ_INT(l[i].asset, saved[i].asset);
        KLY_EXPECT_EQ_INT(l[i].start_tick, saved[i].start_tick);
        KLY_EXPECT_EQ_INT(l[i].entity, saved[i].entity);
        KLY_EXPECT(l[i].volume == saved[i].volume && l[i].pitch == saved[i].pitch);
    }
    KLY_EXPECT(kly_runtime_sound_bus_volume(rt, KLY_SOUND_MUSIC) == 1.0f); /* not set yet at tick 30 */
    const KlySoundEmitter *hum = GET(rt, LOOP_EMITTER_GUID, KlySoundEmitter);
    KLY_REQUIRE(hum != NULL);
    KLY_EXPECT(hum->playing && hum->started == 1); /* playing on from where it was: not started again */
    int first = -1;
    for (int t = 0; t < 20; t++) {
        kly_runtime_tick(rt);
        KLY_EXPECT(!has_event(rt, KLY_SOUND_EVENT_PLAY, is_loop_emitter));
        if (first < 0 && kly_runtime_sound_hash(rt) != after[t]) first = t;
    }
    KLY_EXPECT_EQ_INT(first, -1);
    kly_bin_free(&w);
    kly_runtime_destroy(rt);
}

static bool slot_file(const char *root, const char *name) {
    char dir[600], path[700];
    saves_dir(root, dir, sizeof dir);
    snprintf(path, sizeof path, "%s/%s", dir, name);
    return kly_fs_exists(path);
}

KLY_TEST(script_saves_and_loads_a_slot_round_trip) {
    char root[512];
    io_project(rf_dir("slot-roundtrip", root, sizeof root), "save_at=10 load_at=30");
    KlyRuntime *rt = io_runtime(root, 2, true);
    KLY_REQUIRE(rt != NULL);
    /* asked in the 11th tick (s->tick 10), saved at its end ... */
    kly_runtime_run_ticks(rt, 11);
    KLY_EXPECT(slot_file(root, "slot1.ksave") && slot_file(root, "slot1.kslot"));
    KlyStateDigest at_save = { 0 };
    kly_runtime_digest(rt, KLY_DIGEST_ENTITIES, &at_save);
    uint64_t save_tick = kly_runtime_tick_index(rt);
    SaveMenu *m = GET(rt, MENU_GUID, SaveMenu);
    KLY_REQUIRE(m != NULL);
    uint32_t count_at_save = m->count;
    KLY_EXPECT_EQ_INT(m->busy_seen, 1);
    kly_runtime_tick(rt); /* sees the save finish */
    m = GET(rt, MENU_GUID, SaveMenu);
    KLY_EXPECT_EQ_INT(m->finished, 1);
    KLY_EXPECT_EQ_INT(m->last_op, KLY_SAVE_OP_SAVE);
    KLY_EXPECT_EQ_INT(m->failed, 0);
    /* ... and loaded at the end of the 31st tick (s->tick 30): the game is
     * the saved one, its tick counter too */
    kly_runtime_run_ticks(rt, 19);
    KLY_EXPECT_EQ_INT(kly_runtime_tick_index(rt), save_tick);
    m = GET(rt, MENU_GUID, SaveMenu);
    KLY_REQUIRE(m != NULL);
    KLY_EXPECT_EQ_INT(m->count, count_at_save);
    KlyStateDigest loaded = { 0 };
    kly_runtime_digest(rt, KLY_DIGEST_ENTITIES, &loaded);
    KlyDigestCell x, y;
    if (kly_digest_first_diff(&at_save, &loaded, &x, &y)) fprintf(stderr, "    %016llx %s differs\n", (unsigned long long)x.guid, x.name);
    KLY_EXPECT(at_save.hash == loaded.hash);
    KlySaveStatus st;
    kly_runtime_save_status(rt, &st);
    KLY_EXPECT(st.finished && st.ok && st.op == KLY_SAVE_OP_LOAD);
    KLY_EXPECT_STR(st.slot, "slot1");
    /* the loaded game's scripts see the load once, and don't load again */
    kly_runtime_run_ticks(rt, 30);
    m = GET(rt, MENU_GUID, SaveMenu);
    KLY_EXPECT_EQ_INT(m->loads_seen, 1);
    KLY_EXPECT(m->loaded_once);
    KLY_EXPECT_EQ_INT(kly_runtime_tick_index(rt), save_tick + 30);
    /* a load of a slot that isn't there fails, the game untouched */
    KLY_EXPECT(kly_runtime_save_request(rt, KLY_SAVE_OP_LOAD, "nothing", NULL));
    KLY_EXPECT(!kly_runtime_save_request(rt, KLY_SAVE_OP_LOAD, "../escape", NULL));
    uint64_t before = kly_runtime_tick_index(rt);
    kly_runtime_tick(rt);
    kly_runtime_save_status(rt, &st);
    KLY_EXPECT(st.finished && !st.ok && st.error[0]);
    KLY_EXPECT_EQ_INT(kly_runtime_tick_index(rt), before + 1);
    kly_digest_free(&at_save);
    kly_digest_free(&loaded);
    kly_runtime_destroy(rt);
}

KLY_TEST(script_lists_slots_with_their_time_and_text) {
    char root[512];
    io_project(rf_dir("slot-list", root, sizeof root), "save_at=5 autosave_at=8 list_at=12 delete_at=20");
    KlyRuntime *rt = io_runtime(root, 2, true);
    KLY_REQUIRE(rt != NULL);
    kly_runtime_run_ticks(rt, 14);
    SaveMenu *m = GET(rt, MENU_GUID, SaveMenu);
    KLY_REQUIRE(m != NULL);
    KLY_EXPECT_EQ_INT(m->listed, 2);
    KlySaveSlot slots[4];
    KLY_REQUIRE(kly_runtime_save_slots(rt, slots, 4) == 2);
    /* newest first (or by name within a second) */
    bool autosave_first = strcmp(slots[0].name, "autosave") == 0;
    const KlySaveSlot *a = autosave_first ? &slots[0] : &slots[1], *one = autosave_first ? &slots[1] : &slots[0];
    KLY_EXPECT_STR(a->name, "autosave");
    KLY_EXPECT_STR(a->meta, "second");
    KLY_EXPECT_EQ_INT(a->tick, 9);
    KLY_EXPECT_STR(one->name, "slot1");
    KLY_EXPECT_STR(one->meta, "first");
    KLY_EXPECT_EQ_INT(one->tick, 6);
    KLY_EXPECT(one->seconds > 0.09 && one->seconds < 0.11);
    KLY_EXPECT(a->saved_at > 1600000000 && one->saved_at > 1600000000);
    kly_runtime_run_ticks(rt, 10);
    m = GET(rt, MENU_GUID, SaveMenu);
    KLY_EXPECT_EQ_INT(m->listed, 1);
    KLY_EXPECT_EQ_INT(m->listed_tick, 9);
    KLY_EXPECT(!slot_file(root, "slot1.ksave") && !slot_file(root, "slot1.kslot"));
    KLY_EXPECT(slot_file(root, "autosave.ksave"));
    KLY_EXPECT_EQ_INT(m->failed, 0);
    KLY_EXPECT_EQ_INT(m->finished, 3);
    kly_runtime_destroy(rt);
}

/* ---- replays ---- */

KLY_TEST(replay_of_a_session_that_saved_and_loaded_is_verified_without_the_files) {
    char root[512], rec[600], dir[600];
    io_project(rf_dir("slot-replay", root, sizeof root), "save_at=10 load_at=40 list_at=12");
    snprintf(rec, sizeof rec, "%s/session.krec", root);
    saves_dir(root, dir, sizeof dir);
    static uint64_t recorded[80];
    KlyRuntime *rt = io_runtime(root, 1, true);
    KLY_REQUIRE(rt != NULL);
    KLY_REQUIRE(kly_runtime_record_start(rt, rec, KLY_DIGEST_ALL));
    for (int t = 0; t < 80; t++) {
        rf_key(rt, KLY_KEY_D, t >= 20 && t < 50);
        kly_runtime_tick(rt);
        recorded[t] = kly_runtime_tick_index(rt);
    }
    SaveMenu *m = GET(rt, MENU_GUID, SaveMenu);
    KLY_REQUIRE(m != NULL);
    KLY_EXPECT_EQ_INT(m->loads_seen, 1);
    KLY_EXPECT_EQ_INT(recorded[40], 11); /* loaded at the end of tick 41: back to 11 */
    KLY_REQUIRE(kly_runtime_record_stop(rt));
    kly_runtime_destroy(rt);
    /* the replay reads nothing from the folder and writes nothing to it */
    kly_fs_remove_tree(dir);
    rt = io_runtime(root, 3, true);
    KLY_REQUIRE(rt != NULL);
    KLY_REQUIRE(kly_runtime_replay_start(rt, rec, true));
    for (int t = 0; t < 80; t++) {
        kly_runtime_tick(rt);
        KLY_EXPECT_EQ_INT(kly_runtime_tick_index(rt), recorded[t]);
    }
    KlyReplayResult res;
    kly_runtime_replay_result(rt, &res);
    if (res.diverged) fprintf(stderr, "    replay diverged at tick %llu: %s of %016llx\n", (unsigned long long)res.tick,
                              res.component, (unsigned long long)res.guid);
    KLY_EXPECT(!res.diverged);
    KLY_EXPECT_EQ_INT(res.verified, 80);
    m = GET(rt, MENU_GUID, SaveMenu);
    KLY_REQUIRE(m != NULL);
    KLY_EXPECT_EQ_INT(m->loads_seen, 1);
    KLY_EXPECT_EQ_INT(m->listed, 1); /* the recording's list */
    KLY_EXPECT_EQ_INT(m->failed, 0);
    kly_runtime_replay_stop(rt);
    KLY_EXPECT(!kly_fs_exists(dir));
    kly_runtime_destroy(rt);
}

/* The player's master volume (Audio > Master volume) is the mixer's master
 * bus: it starts from the settings, follows a change at once, and is not
 * game state (the sound hash and the digest don't move). */
KLY_TEST(master_volume_setting_drives_the_master_bus_only) {
    char root[512];
    io_project(rf_dir("master-volume", root, sizeof root), NULL);
    rf_write(root, "settings.default", "audio.master_volume 60.0\n");
    char dir[600];
    saves_dir(root, dir, sizeof dir);
    uint64_t hash[2], digest[2];
    for (int run = 0; run < 2; run++) {
        KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 1, .settings_path = "",
                                                               .save_dir = dir, .static_modules = &io_module,
                                                               .static_module_count = 1, .audio = true });
        KLY_REQUIRE(rt != NULL);
        KlyAudio *au = kly_runtime_audio(rt);
        KLY_REQUIRE(au != NULL);
        KlySettings *st = kly_runtime_settings(rt);
        KLY_EXPECT(kly_audio_bus_volume(au, KLY_AUDIO_MASTER) == 0.6f);
        kly_runtime_new_game(rt);
        if (run == 1) {
            KLY_REQUIRE(kly_setting_set_float(st, "audio.master_volume", 25.0));
            KLY_EXPECT(kly_audio_bus_volume(au, KLY_AUDIO_MASTER) == 0.25f);
        }
        kly_runtime_run_ticks(rt, 20);
        hash[run] = kly_runtime_sound_hash(rt);
        KlyStateDigest d = { 0 };
        kly_runtime_digest(rt, KLY_DIGEST_ALL, &d);
        digest[run] = d.hash;
        kly_digest_free(&d);
        /* the game's own buses are untouched */
        KLY_EXPECT(kly_runtime_sound_bus_volume(rt, KLY_SOUND_MUSIC) == 1.0f);
        kly_runtime_destroy(rt);
    }
    KLY_EXPECT_EQ_U64(hash[0], hash[1]);
    KLY_EXPECT_EQ_U64(digest[0], digest[1]);
}
