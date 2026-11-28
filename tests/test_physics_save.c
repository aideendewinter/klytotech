/* Physics saves: a world saved while its bodies are awake and touching
 * (a settling stack, a crate sliding down a slope, a character walking up
 * it, a hinged pendulum) and restored into another world continues with
 * bit-identical state, on any thread count; bodies made after the save get
 * the ids they would have had. */
#include "kly_test.h"
#include "kly/job.h"
#include "kly/mem.h"
#include "kly/physics.h"

#include <stdlib.h>

enum {
    KEY_GROUND = 1,
    KEY_SLOPE,
    KEY_CRATE,
    KEY_LINK_A,
    KEY_LINK_B,
    KEY_STACK, /* KEY_STACK + i */
    STACK = 6,
    KEY_CHAR = 100,
    KEY_HINGE = 200,
    KEY_PIVOT,
    KEY_ROPE,
};

typedef struct Scene {
    KlyBodyId ground, slope, stack[STACK], crate, link_a, link_b;
    KlyCharacter *ch;
} Scene;

static KlyQuat slope_rot(void) { return kly_quat_axis_angle(kly_v3(0, 0, 1), 0.3f); }

static KlyBodyId add(KlyPhysicsWorld *w, KlyShape *s, KlyMotionType m, KlyVec3 pos, KlyQuat rot, uint64_t key) {
    KlyBodyDesc d = kly_physics_body_desc(s, m);
    d.position = pos;
    d.rotation = rot;
    d.user_data = key * 10;
    d.key = key;
    if (key == KEY_CRATE) {
        d.friction = 0.05f;
        d.linear_velocity = kly_v3(-1.0f, -0.3f, 0);
    }
    return kly_physics_body_create(w, &d);
}

/* Builds the scene; `reversed` makes everything in the opposite order (a
 * restore must not depend on it). Junk bodies made and destroyed first
 * leave holes in the id allocator (only in the original: a restore
 * reproduces the allocator from the save). */
static void build(KlyPhysics *p, KlyPhysicsWorld *w, bool reversed, bool junk, Scene *sc) {
    if (junk) {
        KlyShape *j = kly_physics_shape_sphere(p, 0.1f);
        KlyBodyId ids[7];
        for (int i = 0; i < 7; ++i) ids[i] = add(w, j, KLY_MOTION_STATIC, kly_v3(50.0f + (float)i, 50, 0), kly_quat_identity(), 0);
        int order[] = { 1, 5, 3, 0, 6, 2, 4 }; /* a free list out of index order */
        for (int i = 0; i < 7; ++i) kly_physics_body_destroy(w, ids[order[i]]);
        kly_physics_shape_release(j);
    }
    KlyShape *ground = kly_physics_shape_box(p, kly_v3(30, 1, 30));
    KlyShape *slope = kly_physics_shape_box(p, kly_v3(6, 0.25f, 3));
    KlyShape *box = kly_physics_shape_box(p, kly_v3(0.5f, 0.5f, 0.5f));
    KlyShape *link = kly_physics_shape_box(p, kly_v3(0.2f, 0.6f, 0.2f));
    KlyShape *cap = kly_physics_shape_capsule(p, 0.5f, 0.3f);
    for (int step = 0; step < 6; ++step) {
        int s = reversed ? 5 - step : step;
        switch (s) {
        case 0: sc->ground = add(w, ground, KLY_MOTION_STATIC, kly_v3(0, -1, 0), kly_quat_identity(), KEY_GROUND); break;
        case 1: sc->slope = add(w, slope, KLY_MOTION_STATIC, kly_v3(10, 1.6f, 0), slope_rot(), KEY_SLOPE); break;
        case 2:
            for (int k = 0; k < STACK; ++k) {
                int i = reversed ? STACK - 1 - k : k;
                /* slightly off-centre, exactly representable: the stack settles and leans */
                sc->stack[i] = add(w, box, KLY_MOTION_DYNAMIC, kly_v3(-4.0f + (float)(i % 2) * 0.125f, 0.5f + (float)i * 1.0625f, 0),
                                   kly_quat_identity(), KEY_STACK + (uint64_t)i);
            }
            break;
        case 3: sc->crate = add(w, box, KLY_MOTION_DYNAMIC, kly_v3(12.625f, 3.25f, 0), slope_rot(), KEY_CRATE); break;
        case 4:
            sc->link_a = add(w, link, KLY_MOTION_DYNAMIC, kly_v3(-10, 6.4f, 4), kly_quat_identity(), KEY_LINK_A);
            sc->link_b = add(w, link, KLY_MOTION_DYNAMIC, kly_v3(-10, 5.2f, 4), kly_quat_identity(), KEY_LINK_B);
            kly_physics_body_set_angular_velocity(w, sc->link_a, kly_v3(0, 0, 2));
            break;
        case 5:
            sc->ch = kly_physics_character_create(w, &(KlyCharacterDesc){ .shape = cap, .position = kly_v3(7, 2.2f, 1.5f),
                                                                         .user_data = 9, .key = KEY_CHAR });
            kly_physics_character_move(sc->ch, kly_v3(2, 0, 0));
            break;
        }
    }
    /* A pendulum: a pivot on the world, a hinge between the links, and a
     * rope from the lower link to the ground. */
    KlyJointDesc cons[3] = {
        { .type = KLY_JOINT_POINT, .body_a = sc->link_a, .point_a = kly_v3(-10, 7.0f, 4), .key = KEY_PIVOT },
        { .type = KLY_JOINT_HINGE, .body_a = sc->link_a, .body_b = sc->link_b, .point_a = kly_v3(-10, 5.8f, 4),
          .axis = kly_v3(0, 0, 1), .key = KEY_HINGE },
        { .type = KLY_JOINT_DISTANCE, .body_a = sc->link_b, .point_a = kly_v3(-10, 4.6f, 4),
          .point_b = kly_v3(-12, 0, 4), .min_distance = 0, .max_distance = 4.8f, .key = KEY_ROPE },
    };
    for (int k = 0; k < 3; ++k) KLY_EXPECT(kly_physics_joint_create(w, &cons[reversed ? 2 - k : k]) != KLY_JOINT_NONE);
    kly_physics_shape_release(ground);
    kly_physics_shape_release(slope);
    kly_physics_shape_release(box);
    kly_physics_shape_release(link);
    kly_physics_shape_release(cap);
}

static uint64_t f32_bits(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

static uint64_t events_hash(const KlyPhysicsWorld *w) {
    uint32_t n;
    const KlyContactEvent *ev = kly_physics_world_contacts(w, &n);
    uint64_t h = n;
    for (uint32_t i = 0; i < n; ++i) {
        const KlyContactEvent *e = &ev[i];
        uint64_t v[] = { (uint64_t)e->type, e->body_a, e->body_b, e->user_a, e->user_b, e->sub_a, e->sub_b,
                         f32_bits(e->point.x), f32_bits(e->point.y), f32_bits(e->normal.y), f32_bits(e->penetration) };
        for (size_t k = 0; k < KLY_ARRAY_COUNT(v); ++k) h = kly_hash_combine(h, v[k]);
    }
    return h;
}

/* What happens after the save, the same in every run: a ball dropped onto
 * the stack (a new body: its id must match), a stack box removed, the
 * character turned around. */
enum { AFTER = 150 };
static void after_save_step(KlyPhysics *p, KlyPhysicsWorld *w, Scene *sc, int i, uint64_t *trace) {
    if (i == 20) {
        KlyShape *ball = kly_physics_shape_sphere(p, 0.3f);
        KlyBodyDesc d = kly_physics_body_desc(ball, KLY_MOTION_DYNAMIC);
        d.position = kly_v3(-4, 9, 0);
        d.user_data = 5;
        KlyBodyId id = kly_physics_body_create(w, &d);
        kly_physics_shape_release(ball);
        trace[AFTER] = kly_hash_combine(trace[AFTER], id);
    }
    if (i == 40) kly_physics_body_destroy(w, sc->stack[STACK - 1]);
    if (i == 60) kly_physics_character_move(sc->ch, kly_v3(-1.5f, 0, 0.5f));
    kly_physics_world_step(w);
    trace[i] = kly_hash_combine(kly_physics_world_state_hash(w), events_hash(w));
}

typedef struct Run {
    KlyJobSystem *js;
    KlyPhysics *p;
} Run;

static Run run_open(uint32_t workers) {
    Run r = { workers ? kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = workers }) : NULL, NULL };
    r.p = kly_physics_create(&(KlyPhysicsDesc){ .jobs = r.js });
    return r;
}

static void run_close(Run *r) {
    kly_physics_destroy(r->p);
    if (r->js) kly_jobs_destroy(r->js);
}

/* The original: built, stepped until mid-motion, saved, then stepped on. */
static void *original(uint32_t workers, size_t *size, uint64_t *trace) {
    Run r = run_open(workers);
    KlyPhysicsWorld *w = kly_physics_world_create(r.p, NULL);
    Scene sc;
    build(r.p, w, false, true, &sc);
    for (int i = 0; i < 40; ++i) kly_physics_world_step(w);
    /* awake and in contact when it saves */
    KLY_EXPECT(kly_physics_body_active(w, sc.crate) && kly_physics_body_active(w, sc.link_a));
    KLY_EXPECT_EQ_INT(kly_physics_character_ground(sc.ch), KLY_GROUND_ON_GROUND);
    KLY_EXPECT(kly_physics_character_ground_body(sc.ch) != KLY_BODY_NONE);
    void *blob = kly_physics_world_save(w, size);
    /* the same state saves to the same bytes */
    size_t again_size;
    void *again = kly_physics_world_save(w, &again_size);
    KLY_EXPECT(again_size == *size && memcmp(again, blob, *size) == 0);
    kly_free(again);
    memset(trace, 0, sizeof(uint64_t) * (AFTER + 1));
    for (int i = 0; i < AFTER; ++i) after_save_step(r.p, w, &sc, i, trace);
    kly_physics_world_destroy(w);
    run_close(&r);
    return blob;
}

/* Contacts whose user data isn't their other side's as it is now (the
 * ground's included); *count is the number of contacts. */
static int stale_contacts(const KlyPhysicsWorld *w, const KlyCharacter *ch, uint32_t *count) {
    KlyCharacterContact c[32];
    uint32_t n = kly_physics_character_contacts(ch, c, 32);
    int bad = 0;
    for (uint32_t i = 0; i < n && i < 32; ++i)
        if (c[i].body && c[i].user_data != kly_physics_body_user_data(w, c[i].body)) bad++;
    KlyBodyId g = kly_physics_character_ground_body(ch);
    if (g && kly_physics_character_ground_user_data(ch) != kly_physics_body_user_data(w, g)) bad++;
    *count = n;
    return bad;
}

static int compare(const uint64_t *expect, const uint64_t *got, const char *what) {
    int bad = 0;
    for (int i = 0; i <= AFTER; ++i)
        if (expect[i] != got[i] && bad++ == 0) fprintf(stderr, "    %s: step %d after the save differs\n", what, i);
    return bad;
}

/* Restores blob into w (made empty by the caller), steps it on, compares. */
static void restored(KlyPhysics *p, KlyPhysicsWorld *w, const void *blob, size_t size, const uint64_t *expect,
                     const char *what) {
    KLY_REQUIRE(kly_physics_world_restore_begin(w, blob, size));
    KLY_EXPECT(kly_physics_world_restoring(w));
    KLY_EXPECT(kly_physics_world_restore_expects(w, KEY_CRATE));
    KLY_EXPECT(kly_physics_world_restore_expects_character(w, KEY_CHAR));
    KLY_EXPECT(!kly_physics_world_restore_expects(w, 12345));
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(w), 0);
    Scene sc;
    build(p, w, true, false, &sc);
    KLY_EXPECT(!kly_physics_world_restore_expects(w, KEY_CRATE));
    KlyPhysicsRestoreStats st = kly_physics_world_restore_finish(w);
    KLY_EXPECT_EQ_INT(st.bodies, 2 + STACK + 3);
    KLY_EXPECT_EQ_INT(st.characters, 1);
    KLY_EXPECT_EQ_INT(st.joints, 3);
    KLY_EXPECT_EQ_INT(st.missing_bodies + st.missing_characters + st.missing_joints + st.changed, 0);
    KLY_EXPECT(!kly_physics_world_restoring(w));
    /* The character's contacts name what they touch (Jolt's saved state
     * leaves their user data out), and follow a change of it. */
    uint32_t contacts;
    KLY_EXPECT_EQ_INT(stale_contacts(w, sc.ch, &contacts), 0);
    KLY_EXPECT(contacts > 0);
    KlyBodyId g = kly_physics_character_ground_body(sc.ch);
    KLY_REQUIRE(g != KLY_BODY_NONE);
    uint64_t gu = kly_physics_body_user_data(w, g);
    KLY_EXPECT(gu != 0 && kly_physics_character_ground_user_data(sc.ch) == gu);
    kly_physics_body_set_user_data(w, g, 4242);
    KLY_EXPECT_EQ_INT(stale_contacts(w, sc.ch, &contacts), 0);
    KLY_EXPECT_EQ_U64(kly_physics_character_ground_user_data(sc.ch), 4242);
    kly_physics_body_set_user_data(w, g, gu);
    /* the restored world saves to the bytes it was restored from */
    size_t n;
    void *again = kly_physics_world_save(w, &n);
    KLY_EXPECT(n == size && memcmp(again, blob, size) == 0);
    kly_free(again);
    uint64_t got[AFTER + 1] = { 0 };
    for (int i = 0; i < AFTER; ++i) after_save_step(p, w, &sc, i, got);
    KLY_EXPECT_EQ_INT(compare(expect, got, what), 0);
}

KLY_TEST(physics_save_restores_awake_contacts_exactly) {
    uint32_t counts[] = { 0, 1, 4 };
    uint64_t expect[AFTER + 1], base[AFTER + 1];
    size_t base_size = 0;
    void *base_blob = NULL;
    for (size_t c = 0; c < KLY_ARRAY_COUNT(counts); ++c) {
        size_t size;
        void *blob = original(counts[c], &size, expect);
        if (!base_blob) {
            base_blob = blob, base_size = size;
            memcpy(base, expect, sizeof base);
        } else {
            /* the thread count changes nothing, saves included */
            KLY_EXPECT(size == base_size && memcmp(blob, base_blob, size) == 0);
            KLY_EXPECT_EQ_INT(compare(base, expect, "original"), 0);
            kly_free(blob);
        }
        /* into a fresh world */
        Run r = run_open(counts[c]);
        KlyPhysicsWorld *w = kly_physics_world_create(r.p, NULL);
        restored(r.p, w, base_blob, base_size, base, "fresh world");
        kly_physics_world_destroy(w);
        /* over a world that ran something else (emptied first) */
        w = kly_physics_world_create(r.p, NULL);
        Scene other;
        build(r.p, w, false, false, &other);
        for (int i = 0; i < 25; ++i) kly_physics_world_step(w);
        KlyBodyId ids[STACK + 5] = { other.ground, other.slope, other.crate, other.link_a, other.link_b };
        memcpy(ids + 5, other.stack, sizeof other.stack);
        kly_physics_character_destroy(other.ch);
        kly_physics_body_destroy_batch(w, ids, STACK + 5);
        KLY_EXPECT_EQ_INT(kly_physics_world_body_count(w), 0);
        KLY_EXPECT_EQ_INT(kly_physics_world_joint_count(w), 0); /* went with their bodies */
        restored(r.p, w, base_blob, base_size, base, "reused world");
        kly_physics_world_destroy(w);
        run_close(&r);
    }
    kly_free(base_blob);
}

/* A saved body nobody makes again frees its slot at the finish; a body made
 * with another shape keeps what it was made with; the rest restore. */
KLY_TEST(physics_save_restore_tolerates_missing_and_changed_bodies) {
    Run r = run_open(0);
    KlyPhysicsWorld *w = kly_physics_world_create(r.p, NULL);
    Scene sc;
    build(r.p, w, false, false, &sc);
    for (int i = 0; i < 30; ++i) kly_physics_world_step(w);
    size_t size;
    void *blob = kly_physics_world_save(w, &size);
    KlyVec3 crate_pos = kly_physics_body_position(w, sc.crate);
    kly_physics_world_destroy(w);

    w = kly_physics_world_create(r.p, NULL);
    KLY_REQUIRE(kly_physics_world_restore_begin(w, blob, size));
    KlyShape *box = kly_physics_shape_box(r.p, kly_v3(0.5f, 0.5f, 0.5f));
    KlyShape *ball = kly_physics_shape_sphere(r.p, 0.5f);
    KlyBodyId crate = add(w, box, KLY_MOTION_DYNAMIC, kly_v3(0, 10, 0), kly_quat_identity(), KEY_CRATE);
    KlyBodyId changed = add(w, ball, KLY_MOTION_DYNAMIC, kly_v3(3, 10, 0), kly_quat_identity(), KEY_STACK);
    KLY_EXPECT_EQ_U64(crate, sc.crate);
    KLY_EXPECT_EQ_U64(changed, sc.stack[0]);
    /* not expected: a fresh id, no saved state */
    KlyBodyId fresh = add(w, box, KLY_MOTION_DYNAMIC, kly_v3(6, 10, 0), kly_quat_identity(), 999);
    KLY_EXPECT(fresh != KLY_BODY_NONE);
    KlyPhysicsRestoreStats st = kly_physics_world_restore_finish(w);
    KLY_EXPECT_EQ_INT(st.bodies, 1);
    KLY_EXPECT_EQ_INT(st.changed, 1);
    KLY_EXPECT_EQ_INT(st.missing_bodies, 2 + STACK + 3 - 2);
    KLY_EXPECT_EQ_INT(st.missing_characters, 1);
    KLY_EXPECT_EQ_INT(st.missing_joints, 3);
    KlyVec3 cp = kly_physics_body_position(w, crate);
    KLY_EXPECT(memcmp(&cp, &crate_pos, sizeof cp) == 0);
    KLY_EXPECT_NEAR(kly_physics_body_position(w, changed).y, 10.0, 1e-6);
    KLY_EXPECT_EQ_INT(kly_physics_world_body_count(w), 3);
    for (int i = 0; i < 10; ++i) kly_physics_world_step(w);
    kly_physics_shape_release(box);
    kly_physics_shape_release(ball);
    kly_physics_world_destroy(w);

    /* corrupt or truncated states are refused, leaving the world usable */
    w = kly_physics_world_create(r.p, NULL);
    KLY_EXPECT(kly_physics_world_save_valid(blob, size));
    KLY_EXPECT(!kly_physics_world_save_valid(blob, size - 1));
    KLY_EXPECT(!kly_physics_world_restore_begin(w, blob, size / 2));
    unsigned char *bad = kly_alloc(size);
    memcpy(bad, blob, size);
    bad[4] = 99; /* version */
    KLY_EXPECT(!kly_physics_world_save_valid(bad, size));
    kly_free(bad);
    KLY_EXPECT(!kly_physics_world_restoring(w));
    add(w, ball, KLY_MOTION_DYNAMIC, kly_v3(0, 1, 0), kly_quat_identity(), 0);
    /* a world with bodies can't start a restore */
    KLY_EXPECT(!kly_physics_world_restore_begin(w, blob, size));
    kly_physics_world_step(w);
    kly_physics_world_destroy(w);
    kly_free(blob);
    run_close(&r);
}

/* A restore nobody finishes is finished by the next step. */
KLY_TEST(physics_save_step_finishes_a_pending_restore) {
    Run r = run_open(0);
    KlyPhysicsWorld *w = kly_physics_world_create(r.p, NULL);
    Scene sc;
    build(r.p, w, false, false, &sc);
    for (int i = 0; i < 20; ++i) kly_physics_world_step(w);
    size_t size;
    void *blob = kly_physics_world_save(w, &size);
    kly_physics_world_step(w);
    uint64_t expect = kly_physics_world_state_hash(w);
    kly_physics_world_destroy(w);
    w = kly_physics_world_create(r.p, NULL);
    KLY_REQUIRE(kly_physics_world_restore_begin(w, blob, size));
    /* saving while it waits gives back the state it waits with */
    size_t n;
    void *pending = kly_physics_world_save(w, &n);
    KLY_EXPECT(n == size && memcmp(pending, blob, size) == 0);
    kly_free(pending);
    build(r.p, w, false, false, &sc);
    kly_physics_world_step(w);
    KLY_EXPECT(!kly_physics_world_restoring(w));
    KLY_EXPECT_EQ_U64(kly_physics_world_state_hash(w), expect);
    kly_physics_world_destroy(w);
    kly_free(blob);
    run_close(&r);
}

/* Two characters side by side: after a restore each one's contact with the
 * other names it (its user data and controller), and follows a new user
 * data (kly_entity_relocate re-points a character at another entity). */
KLY_TEST(physics_save_refreshes_character_contacts_with_characters) {
    Run r = run_open(0);
    KlyPhysicsWorld *w = kly_physics_world_create(r.p, NULL);
    KlyShape *ground = kly_physics_shape_box(r.p, kly_v3(30, 1, 30));
    KlyShape *cap = kly_physics_shape_capsule(r.p, 0.5f, 0.3f);
    KlyBodyDesc gd = kly_physics_body_desc(ground, KLY_MOTION_STATIC);
    gd.position = kly_v3(0, -1, 0);
    gd.user_data = 10;
    gd.key = KEY_GROUND;
    kly_physics_body_create(w, &gd);
    KlyCharacter *a = kly_physics_character_create(w, &(KlyCharacterDesc){ .shape = cap, .position = kly_v3(0, 0.9f, 0),
                                                                           .user_data = 7, .key = KEY_CHAR });
    KlyCharacter *b = kly_physics_character_create(w, &(KlyCharacterDesc){ .shape = cap, .position = kly_v3(0.7f, 0.9f, 0),
                                                                           .user_data = 8, .key = KEY_CHAR + 1 });
    kly_physics_character_move(a, kly_v3(1, 0, 0));
    kly_physics_character_move(b, kly_v3(-1, 0, 0));
    for (int i = 0; i < 20; ++i) kly_physics_world_step(w);
    size_t size;
    void *blob = kly_physics_world_save(w, &size);
    kly_physics_world_destroy(w);

    w = kly_physics_world_create(r.p, NULL);
    KLY_REQUIRE(kly_physics_world_restore_begin(w, blob, size));
    kly_physics_body_create(w, &gd);
    a = kly_physics_character_create(w, &(KlyCharacterDesc){ .shape = cap, .user_data = 70, .key = KEY_CHAR });
    b = kly_physics_character_create(w, &(KlyCharacterDesc){ .shape = cap, .user_data = 80, .key = KEY_CHAR + 1 });
    KlyPhysicsRestoreStats st = kly_physics_world_restore_finish(w);
    KLY_EXPECT_EQ_INT(st.characters, 2);
    KlyCharacterContact c[16];
    uint32_t n = kly_physics_character_contacts(a, c, 16), with_b = 0, with_ground = 0;
    for (uint32_t i = 0; i < n && i < 16; ++i) {
        if (c[i].character) {
            with_b++;
            KLY_EXPECT(c[i].has_character);
            KLY_EXPECT_EQ_U64(c[i].user_data, 80);
        } else if (c[i].body) {
            with_ground++;
            KLY_EXPECT_EQ_U64(c[i].user_data, 10);
        }
    }
    KLY_EXPECT(with_b > 0 && with_ground > 0);
    KLY_EXPECT_EQ_U64(kly_physics_character_ground_user_data(a), 10);
    kly_physics_character_set_user_data(b, 81);
    n = kly_physics_character_contacts(a, c, 16);
    for (uint32_t i = 0; i < n && i < 16; ++i)
        if (c[i].character) KLY_EXPECT_EQ_U64(c[i].user_data, 81);
    kly_physics_world_destroy(w);
    kly_physics_shape_release(ground);
    kly_physics_shape_release(cap);
    kly_free(blob);
    run_close(&r);
}
