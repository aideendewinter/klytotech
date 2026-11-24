/* Play mode in a separate process. The child is this test executable run
 * again with the filter "play_child_entry" and KLY_PLAY_SHM set: the
 * play_child_entry test then becomes the child's main. */
#include "test_editor_util.h"

#include "kly/ecs.h"
#include "kly/editor_play.h"

#include <stdlib.h>
#if defined(_WIN32)
#include <process.h>
#define test_exit _exit
#else
#include <unistd.h>
#define test_exit _exit
#endif

KLY_TEST(play_child_entry) {
    const char *shm = getenv("KLY_PLAY_SHM");
    if (!shm) return; /* not a child: nothing to do */
    int code = kly_editor_play_child_main(shm);
    fflush(stderr);
    test_exit(code);
}

static void play_editor(EdT *t, const char *name, bool gpu) {
    static char exe[1024];
    static const char *args[] = { "play_child_entry" };
    KlyEditorDesc d = { 0 };
    edt_init_desc(t, name, 1280, 800, gpu, &d);
    KLY_CHECK(kly_editor_self_exe(exe, sizeof exe));
    d.play_child_exe = exe;
    d.play_child_args = args;
    d.play_child_arg_count = 1;
    t->ed = kly_editor_create(&d);
    if (t->rhi) t->px = kly_alloc((size_t)t->w * t->h * 4);
}

static bool is_running(const KlyEditor *ed) { return kly_editor_play_state(ed) == KLY_PLAY_RUNNING && kly_editor_play_ticks(ed) > 3; }
static bool is_paused(const KlyEditor *ed) { return kly_editor_play_state(ed) == KLY_PLAY_PAUSED; }
static bool is_crashed(const KlyEditor *ed) { return kly_editor_play_state(ed) == KLY_PLAY_CRASHED; }
static bool is_stopped(const KlyEditor *ed) { return kly_editor_play_state(ed) == KLY_PLAY_STOPPED; }
static bool has_frames(const KlyEditor *ed) { return kly_editor_play_frames(ed) > 2; }

static KlyEntity named(KlyEcs *ecs, const char *name) {
    for (uint32_t i = 1; i < 4096; i++) {
        KlyEntity e = kly_entity_from_index(ecs, i);
        if (e && kly_entity_name(ecs, e) && strcmp(kly_entity_name(ecs, e), name) == 0) return e;
    }
    return 0;
}

static uint64_t g_guid;
static bool has_value(const KlyEditor *ed) {
    const char *v = kly_editor_play_component_text(ed, g_guid, "KlyTransform");
    return v && strstr(v, "77.") != NULL;
}

KLY_TEST(editor_play_runs_in_a_child_process) {
    EdT t;
    play_editor(&t, "play", true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Player", t.dir, KLY_EDITOR_TEMPLATE_FIRST_PERSON));
    edt_frames(&t, 2);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity player = named(ecs, "Player");
    KLY_REQUIRE(player);
    KlyVec3 before = kly_get(ecs, player, KlyTransform)->pos;
    KLY_REQUIRE(kly_editor_run_command(t.ed, "play.start"));
    KLY_REQUIRE(kly_editor_play_wait(t.ed, is_running, 30000));
    /* Live edit and read back by reflected field. */
    g_guid = kly_entity_guid(ecs, player);
    kly_editor_play_write_fields(t.ed, g_guid, "KlyTransform", "pos 77.0 1.5 64.0");
    for (int i = 0; i < 200 && !has_value(t.ed); i++) {
        kly_editor_play_request_component(t.ed, g_guid, "KlyTransform");
        kly_editor_play_wait(t.ed, has_value, 50);
    }
    KLY_EXPECT(has_value(t.ed));
    /* The editor's own entity never changed. */
    KLY_EXPECT(kly_v3_near(kly_get(ecs, player, KlyTransform)->pos, before, 0));
    if (t.rhi) {
        KLY_EXPECT(kly_editor_play_wait(t.ed, has_frames, 30000));
        edt_frames(&t, 3);
        KlyEditorRect r;
        KLY_EXPECT(kly_editor_ui_find(t.ed, "viewport.play", &r));
        /* The runtime's sky colour shows inside the viewport. */
        KLY_EXPECT(edt_count(&t, r.x, r.y, r.w, r.h, 0x7299ccff, 8) > 500);
        edt_shot(&t, "play_mode");
    }
    kly_editor_play_pause(t.ed, true);
    KLY_EXPECT(kly_editor_play_wait(t.ed, is_paused, 10000));
    uint64_t ticks = kly_editor_play_ticks(t.ed);
    kly_editor_play_step(t.ed);
    for (int i = 0; i < 100 && kly_editor_play_ticks(t.ed) == ticks; i++) kly_editor_play_wait(t.ed, is_stopped, 20);
    KLY_EXPECT_EQ_U64(kly_editor_play_ticks(t.ed), ticks + 1);
    KLY_REQUIRE(kly_editor_run_command(t.ed, "play.stop"));
    KLY_EXPECT(is_stopped(t.ed));
    edt_fini(&t);
}

KLY_TEST(editor_play_child_crash_leaves_the_editor_untouched) {
    EdT t;
    play_editor(&t, "crash", true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Crashy", t.dir, KLY_EDITOR_TEMPLATE_THIRD_PERSON));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    uint32_t entities = kly_entity_count(ecs);
    uint32_t undo_before = kly_editor_undo(t.ed) ? 1 : 0;
    (void)undo_before;
    KLY_REQUIRE(kly_editor_play_start(t.ed));
    KLY_REQUIRE(kly_editor_play_wait(t.ed, is_running, 30000));
    kly_editor_play_debug_crash(t.ed);
    KLY_REQUIRE(kly_editor_play_wait(t.ed, is_crashed, 30000));
    const char *report = kly_editor_play_crash_report(t.ed);
    KLY_EXPECT(strstr(report, "crashed") != NULL);
#if !defined(_WIN32)
    KLY_EXPECT(strstr(report, "signal") != NULL);
#else
    KLY_EXPECT(strstr(report, "exception") != NULL);
#endif
    KLY_EXPECT(strstr(report, "crashing on request") != NULL); /* last log lines */
    /* The editor is fine: same entities, still editable. */
    KLY_EXPECT_EQ_INT(kly_entity_count(ecs), entities);
    KLY_EXPECT(kly_editor_create_entity(t.ed, "After crash", kly_v3(10, 1, 10)) != 0);
    /* The crash prompt; closing it shows the Play panel with the report. */
    edt_frames(&t, 3);
    KLY_EXPECT(strstr(kly_editor_ui_message(t.ed), "crashed") != NULL);
    KLY_REQUIRE(edt_click(&t, "Close", false));
    kly_editor_show_panel(t.ed, "Play", true);
    edt_frames(&t, 4);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "play.crash", NULL));
    if (t.px) edt_shot(&t, "play_crash");
    /* Restart from the Play panel. */
    KLY_REQUIRE(edt_click(&t, "Restart", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_play_wait(t.ed, is_running, 30000));
    kly_editor_play_stop(t.ed);
    edt_fini(&t);
}

/* ---- IPC ring boundaries ---- */

#include "editor/ed_ipc.h"

KLY_TEST(editor_ipc_ring_wraps_and_fills) {
    EdRing *r = kly_calloc(1, sizeof *r);
    uint8_t *msg = kly_alloc(ED_RING_SIZE);
    uint8_t *got = kly_alloc(ED_RING_SIZE);
    EdMsgHeader h;
    /* Counters near the 32-bit wrap, and messages that straddle the end of the buffer. */
    atomic_store(&r->head, UINT32_MAX - 20);
    atomic_store(&r->tail, UINT32_MAX - 20);
    for (uint32_t round = 0; round < 64; round++) {
        uint32_t size = (round * 7919u) % 5000u;
        for (uint32_t i = 0; i < size; i++) msg[i] = (uint8_t)(i + round);
        KLY_REQUIRE(ed_ring_send(r, (uint16_t)round, msg, size));
        KLY_REQUIRE(ed_ring_recv(r, &h, got, ED_RING_SIZE));
        KLY_EXPECT_EQ_INT(h.type, round);
        KLY_REQUIRE(h.size == size);
        KLY_EXPECT(memcmp(got, msg, size) == 0);
    }
    KLY_EXPECT(!ed_ring_recv(r, &h, got, ED_RING_SIZE));
    /* Exactly full, then one byte too many. */
    uint32_t max = ED_RING_SIZE - (uint32_t)sizeof(EdMsgHeader);
    KLY_EXPECT(!ed_ring_send(r, 1, msg, max + 1));
    KLY_EXPECT(!ed_ring_send(r, 1, msg, UINT32_MAX - 2)); /* header + size must not wrap round */
    KLY_REQUIRE(ed_ring_send(r, 1, msg, max));
    KLY_EXPECT(!ed_ring_send(r, 2, NULL, 0));
    /* Too large for the reader's buffer: skipped, the next one arrives. */
    KLY_REQUIRE(ed_ring_recv(r, &h, got, ED_RING_SIZE) && h.size == max);
    KLY_REQUIRE(ed_ring_send(r, 3, msg, 100));
    KLY_REQUIRE(ed_ring_send(r, 4, msg, 10));
    KLY_REQUIRE(ed_ring_recv(r, &h, got, 50));
    KLY_EXPECT_EQ_INT(h.type, 4);
    KLY_EXPECT(!ed_ring_recv(r, &h, got, 50));
    kly_free(got);
    kly_free(msg);
    kly_free(r);
}

/* A crashed child can scribble over the shared block: a header claiming more
 * bytes than the ring holds must not make the editor read garbage forever. */
KLY_TEST(editor_ipc_ring_survives_a_corrupt_header) {
    EdRing *r = kly_calloc(1, sizeof *r);
    uint8_t buf[256];
    EdMsgHeader h;
    KLY_REQUIRE(ed_ring_send(r, 7, "hello", 5));
    EdMsgHeader bad = { 7, 0, 0x7fffff00u };
    memcpy(r->data, &bad, sizeof bad);
    uint32_t received = 0;
    for (int i = 0; i < 1000; i++) received += ed_ring_recv(r, &h, buf, sizeof buf);
    KLY_EXPECT_EQ_INT(received, 0);
    KLY_EXPECT_EQ_INT(atomic_load(&r->head), atomic_load(&r->tail));
    /* Usable again afterwards. */
    KLY_REQUIRE(ed_ring_send(r, 8, "ok", 2));
    KLY_REQUIRE(ed_ring_recv(r, &h, buf, sizeof buf));
    KLY_EXPECT(h.type == 8 && h.size == 2 && memcmp(buf, "ok", 2) == 0);
    /* A tail beyond head (a scribbled counter) is dropped too. */
    atomic_store(&r->tail, atomic_load(&r->head) + 100);
    KLY_EXPECT(!ed_ring_recv(r, &h, buf, sizeof buf));
    KLY_EXPECT(ed_ring_send(r, 9, "x", 1));
    KLY_EXPECT(ed_ring_recv(r, &h, buf, sizeof buf) && h.type == 9);
    kly_free(r);
}
