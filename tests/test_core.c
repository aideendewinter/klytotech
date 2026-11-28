#include "kly_test.h"
#include "kly/fs.h"
#include "kly/job.h"
#include "kly/math.h"
#include "kly/mem.h"
#include "kly/rng.h"
#include "kly/thread.h"

/* ---- containers ---- */

KLY_TEST(vec_push_remove_insert) {
    KlyVec(int) v = { 0 };
    for (int i = 0; i < 100; ++i) kly_vec_push(&v, i);
    KLY_EXPECT_EQ_INT(v.len, 100);
    kly_vec_remove_at(&v, 0);
    KLY_EXPECT_EQ_INT(v.data[0], 1);
    kly_vec_insert_at(&v, 0, 42);
    KLY_EXPECT_EQ_INT(v.data[0], 42);
    KLY_EXPECT_EQ_INT(v.data[1], 1);
    kly_vec_swap_remove(&v, 0);
    KLY_EXPECT_EQ_INT(v.data[0], 99);
    int *z = kly_vec_push_zero(&v);
    KLY_EXPECT_EQ_INT(*z, 0);
    kly_vec_resize(&v, 3);
    KLY_EXPECT_EQ_INT(v.len, 3);
    kly_vec_free(&v);
    KLY_EXPECT(v.data == NULL);
}

KLY_TEST(map_basic_and_order) {
    KlyMap m = { 0 };
    for (uint64_t i = 0; i < 1000; ++i) KLY_EXPECT(kly_map_set(&m, i * 7919, i));
    KLY_EXPECT_EQ_INT(m.count, 1000);
    KLY_EXPECT(!kly_map_set(&m, 7919, 5));
    KLY_EXPECT_EQ_U64(kly_map_get_or(&m, 7919, 0), 5);
    for (uint64_t i = 0; i < 1000; i += 2) KLY_EXPECT(kly_map_remove(&m, i * 7919));
    KLY_EXPECT_EQ_INT(m.count, 500);
    for (uint64_t i = 0; i < 1000; ++i) KLY_EXPECT(kly_map_has(&m, i * 7919) == (i % 2 == 1));
    KLY_EXPECT(!kly_map_remove(&m, 12345678));
    /* Iteration order is a pure function of the operation sequence. */
    KlyMap m2 = { 0 };
    for (uint64_t i = 0; i < 1000; ++i) kly_map_set(&m2, i * 7919, i);
    kly_map_set(&m2, 7919, 5);
    for (uint64_t i = 0; i < 1000; i += 2) kly_map_remove(&m2, i * 7919);
    KLY_EXPECT(memcmp(m.keys, m2.keys, m.count * sizeof(uint64_t)) == 0);
    kly_map_free(&m);
    kly_map_free(&m2);
}

KLY_TEST(map_churn_tombstones) {
    KlyMap m = { 0 };
    for (int round = 0; round < 50; ++round) {
        for (uint64_t i = 0; i < 200; ++i) kly_map_set(&m, i + (uint64_t)round * 1000, i);
        for (uint64_t i = 0; i < 200; ++i) kly_map_remove(&m, i + (uint64_t)round * 1000);
    }
    KLY_EXPECT_EQ_INT(m.count, 0);
    KLY_EXPECT(m.index_cap <= 1024);
    kly_map_free(&m);
}

KLY_TEST(arena_and_rewind) {
    KlyArena a;
    kly_arena_init(&a, 256);
    char *s = kly_arena_strdup(&a, KLY_STR("hello"));
    KLY_EXPECT_STR(s, "hello");
    KlyArenaMark mk = kly_arena_mark(&a);
    for (int i = 0; i < 100; ++i) {
        double *d = KLY_ARENA_NEW(&a, double);
        KLY_EXPECT(((uintptr_t)d & 7) == 0);
    }
    void *big = kly_arena_alloc(&a, 4096, 64);
    KLY_EXPECT(((uintptr_t)big & 63) == 0);
    kly_arena_rewind(&a, mk);
    KLY_EXPECT_STR(s, "hello");
    kly_arena_free(&a);
}

KLY_TEST(strbuf_and_intern) {
    KlyStrBuf sb = { 0 };
    kly_sb_appendf(&sb, "%d-%s", 7, "x");
    kly_sb_append_char(&sb, '!');
    KLY_EXPECT_STR(kly_sb_cstr(&sb), "7-x!");
    kly_sb_free(&sb);
    kly_test_allow_leaks(); /* interning is process-lifetime */
    const char *a = kly_intern(KLY_STR("Health"));
    char buf[] = "Health";
    KLY_EXPECT(a == kly_intern_c(buf));
    KLY_EXPECT(a != kly_intern_c("Mana"));
}

KLY_TEST(hash_stability) {
    /* Hashes feed seeds and file names, so they must never change. */
    KLY_EXPECT_EQ_U64(kly_hash_cstr(""), kly_hash_bytes("", 0, 0));
    KLY_EXPECT(kly_hash_cstr("a") != kly_hash_cstr("b"));
    KLY_EXPECT(kly_hash_bytes("abc", 3, 1) != kly_hash_bytes("abc", 3, 2));
    char longbuf[100];
    for (int i = 0; i < 100; ++i) longbuf[i] = (char)i;
    uint64_t h1 = kly_hash_bytes(longbuf, 100, 0);
    longbuf[57] ^= 1;
    KLY_EXPECT(h1 != kly_hash_bytes(longbuf, 100, 0));
}

/* ---- rng ---- */

KLY_TEST(rng_deterministic_streams) {
    KlyRng a = kly_rng_stream_from(1234, "loot.chest");
    KlyRng b = kly_rng_stream_from(1234, "loot.chest");
    KlyRng c = kly_rng_stream_from(1234, "loot.barrel");
    bool all_same = true, differ = false;
    for (int i = 0; i < 100; ++i) {
        uint32_t x = kly_rng_u32(&a), y = kly_rng_u32(&b), z = kly_rng_u32(&c);
        all_same &= x == y;
        differ |= x != z;
    }
    KLY_EXPECT(all_same);
    KLY_EXPECT(differ);
    /* Known-answer test: PCG32 reference output for seed 42, sequence 54. */
    KlyRng r = kly_rng_seed(42, 54);
    KLY_EXPECT_EQ_U64(kly_rng_u32(&r), 0xa15c02b7u);
    KLY_EXPECT_EQ_U64(kly_rng_u32(&r), 0x7b47f409u);
}

KLY_TEST(rng_ranges_and_weights) {
    KlyRng r = kly_rng_seed(7, 1);
    int counts[3] = { 0 };
    const uint32_t w[3] = { 1, 0, 3 };
    for (int i = 0; i < 4000; ++i) {
        uint32_t v = kly_rng_below(&r, 10);
        KLY_EXPECT(v < 10);
        int32_t s = kly_rng_range_i32(&r, -3, 3);
        KLY_EXPECT(s >= -3 && s <= 3);
        float f = kly_rng_f32(&r);
        KLY_EXPECT(f >= 0.0f && f < 1.0f);
        counts[kly_rng_weighted(&r, w, 3)]++;
    }
    KLY_EXPECT_EQ_INT(counts[1], 0);
    KLY_EXPECT(counts[2] > counts[0] * 2);
}

/* ---- math ---- */

KLY_TEST(math_quat_and_matrices) {
    KlyQuat q = kly_quat_axis_angle(kly_v3(0, 1, 0), KLY_PI * 0.5f);
    KlyVec3 v = kly_quat_rotate(q, kly_v3(1, 0, 0));
    KLY_EXPECT(kly_v3_near(v, kly_v3(0, 0, -1), 1e-5f));
    KlyMat4 m = kly_mat4_trs(kly_v3(1, 2, 3), q, kly_v3(2, 2, 2));
    KlyMat4 inv = kly_mat4_inverse(m);
    KLY_EXPECT(kly_mat4_near(kly_mat4_mul(m, inv), kly_mat4_identity(), 1e-5f));
    KlyMat4 rigid = kly_mat4_trs(kly_v3(1, 2, 3), q, kly_v3(1, 1, 1));
    KLY_EXPECT(kly_mat4_near(kly_mat4_inverse_rigid(rigid), kly_mat4_inverse(rigid), 1e-5f));
    KlyVec3 p = kly_mat4_mul_point(m, kly_v3(1, 0, 0));
    KLY_EXPECT(kly_v3_near(p, kly_v3(1, 2, 1), 1e-5f));
    KlyQuat look = kly_quat_look_rotation(kly_v3(1, 0, 0), kly_v3(0, 1, 0));
    KLY_EXPECT(kly_v3_near(kly_quat_rotate(look, kly_v3(0, 0, -1)), kly_v3(1, 0, 0), 1e-5f));
    KlyQuat s = kly_quat_slerp(kly_quat_identity(), q, 0.5f);
    KLY_EXPECT(kly_v3_near(kly_quat_rotate(s, kly_v3(1, 0, 0)),
                           kly_v3(0.70710678f, 0, -0.70710678f), 1e-5f));
}

KLY_TEST(math_frustum) {
    KlyMat4 proj = kly_mat4_perspective(60 * KLY_DEG2RAD, 1.0f, 0.1f, 100.0f);
    KlyMat4 view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3(0, 0, -1), kly_v3(0, 1, 0));
    KlyFrustum f = kly_frustum_from_matrix(kly_mat4_mul(proj, view));
    KlyAabb ahead = { kly_v3(-1, -1, -11), kly_v3(1, 1, -9) };
    KlyAabb behind = { kly_v3(-1, -1, 9), kly_v3(1, 1, 11) };
    KlyAabb far_away = { kly_v3(-1, -1, -300), kly_v3(1, 1, -200) };
    KLY_EXPECT(kly_frustum_test_aabb(&f, ahead));
    KLY_EXPECT(!kly_frustum_test_aabb(&f, behind));
    KLY_EXPECT(!kly_frustum_test_aabb(&f, far_away));
    /* Projected depth stays in [0,1]. */
    KlyVec4 c = kly_mat4_mul_v4(proj, kly_v4(0, 0, -0.1f, 1));
    KLY_EXPECT_NEAR(c.z / c.w, 0.0, 1e-5);
    c = kly_mat4_mul_v4(proj, kly_v4(0, 0, -100, 1));
    KLY_EXPECT_NEAR(c.z / c.w, 1.0, 1e-5);
}

/* ---- fs ---- */

KLY_TEST(fs_roundtrip) {
    KlyStrBuf dir = { 0 }, file = { 0 };
    kly_path_join(&dir, kly_test_tmpdir(), "a/b/c");
    KLY_EXPECT(kly_fs_mkdirs(dir.data));
    KLY_EXPECT(kly_fs_is_dir(dir.data));
    kly_path_join(&file, dir.data, "x.txt");
    KLY_EXPECT(kly_fs_write(file.data, "hello", 5));
    size_t n = 0;
    char *data = kly_fs_read(file.data, &n);
    KLY_EXPECT_EQ_INT(n, 5);
    KLY_EXPECT_STR(data, "hello");
    kly_free(data);
    KlyPathList list = { 0 };
    KLY_EXPECT(kly_fs_list(dir.data, &list));
    KLY_EXPECT_EQ_INT(list.len, 1);
    kly_fs_list_free(&list);
    /* Modification times resolve well below a second on every platform. */
    uint64_t m1 = kly_fs_mtime(file.data);
    KLY_EXPECT(m1 != 0);
    kly_thread_sleep_ms(30);
    KLY_EXPECT(kly_fs_write(file.data, "hello!", 6));
    KLY_EXPECT(kly_fs_mtime(file.data) != m1);
    KLY_EXPECT_EQ_U64(kly_fs_mtime("definitely/not/here"), 0);
    KLY_EXPECT(kly_str_eq_c(kly_path_extension(kly_str("a/b.c/file.kzone")), "kzone"));
    KLY_EXPECT(kly_str_eq_c(kly_path_stem(kly_str("a/b.c/file.kzone")), "file"));
    KLY_EXPECT(kly_str_eq_c(kly_path_dirname(kly_str("a/b.c/file.kzone")), "a/b.c"));
    kly_sb_free(&dir);
    kly_sb_free(&file);
}

#if !defined(_WIN32)
#include <unistd.h>
/* Removing a tree removes links inside it, never what they point to. */
KLY_TEST(fs_remove_tree_does_not_follow_links) {
    KlyStrBuf keep = { 0 }, keep_file = { 0 }, tree = { 0 }, sub = { 0 }, link = { 0 }, link2 = { 0 };
    kly_path_join(&keep, kly_test_tmpdir(), "rt_keep");
    kly_path_join(&keep_file, keep.data, "precious.txt");
    kly_path_join(&tree, kly_test_tmpdir(), "rt_tree");
    kly_path_join(&sub, tree.data, "sub");
    kly_path_join(&link, sub.data, "dir_link");
    kly_path_join(&link2, tree.data, "file_link");
    KLY_REQUIRE(kly_fs_mkdirs(keep.data) && kly_fs_mkdirs(sub.data));
    KLY_REQUIRE(kly_fs_write(keep_file.data, "data", 4));
    KLY_REQUIRE(symlink(keep.data, link.data) == 0);
    KLY_REQUIRE(symlink(keep_file.data, link2.data) == 0);
    KLY_EXPECT(kly_fs_remove_tree(tree.data));
    KLY_EXPECT(!kly_fs_exists(tree.data));
    KLY_EXPECT(kly_fs_exists(keep_file.data));
    KLY_EXPECT(kly_fs_remove_tree(keep.data));
    kly_sb_free(&keep);
    kly_sb_free(&keep_file);
    kly_sb_free(&tree);
    kly_sb_free(&sub);
    kly_sb_free(&link);
    kly_sb_free(&link2);
}
#endif

/* ---- jobs ---- */

static void sum_chunk(void *ctx, uint32_t b, uint32_t e, uint32_t chunk) {
    uint64_t *partials = ctx;
    uint64_t s = 0;
    for (uint32_t i = b; i < e; ++i) s += i;
    partials[chunk] = s;
}

static void bump(void *arg) { atomic_fetch_add((_Atomic int *)arg, 1); }

KLY_TEST(jobs_parallel_for_and_submit) {
    KlyJobSystem *js = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 4 });
    enum { N = 100000, GRAIN = 1000 };
    uint64_t partials[N / GRAIN] = { 0 };
    kly_job_parallel_for(js, N, GRAIN, sum_chunk, partials);
    uint64_t total = 0;
    for (int i = 0; i < N / GRAIN; ++i) total += partials[i]; /* fixed-order reduction */
    KLY_EXPECT_EQ_U64(total, (uint64_t)N * (N - 1) / 2);
    _Atomic int hits = 0;
    KlyJobCounter c = { 0 };
    for (int i = 0; i < 500; ++i) kly_job_submit(js, bump, (void *)&hits, KLY_JOB_LOW, &c);
    kly_job_wait(js, &c);
    KLY_EXPECT_EQ_INT(atomic_load(&hits), 500);
    kly_jobs_destroy(js);
}

/* A wait helps with its own job tree only: with the one worker held up by
 * a job, a wait for another group runs that group's queued jobs on the
 * waiting thread (and the jobs they submit) and never a third group's
 * (queued before them). */
typedef struct HoldJob {
    _Atomic int started, release;
} HoldJob;

static void hold_job(void *arg) {
    HoldJob *h = arg;
    atomic_store(&h->started, 1);
    while (!atomic_load(&h->release)) kly_thread_yield();
}

static _Thread_local bool t_waiter;

typedef struct WhoRan {
    _Atomic int on_waiter, elsewhere;
} WhoRan;

static void who_ran(void *arg) {
    WhoRan *w = arg;
    if (t_waiter) atomic_fetch_add(&w->on_waiter, 1);
    else atomic_fetch_add(&w->elsewhere, 1);
}

typedef struct Parent {
    KlyJobSystem *js;
    WhoRan *who;
} Parent;

/* a job that splits its work (its chunks join its tree) */
static void who_ran_chunk(void *ctx, uint32_t b, uint32_t e, uint32_t chunk) {
    KLY_UNUSED(b), KLY_UNUSED(e), KLY_UNUSED(chunk);
    who_ran(ctx);
}
static void parent_job(void *arg) {
    Parent *p = arg;
    kly_job_parallel_for(p->js, 6, 1, who_ran_chunk, p->who);
}

KLY_TEST(jobs_wait_helps_only_its_own_group) {
    KlyJobSystem *js = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 1 });
    HoldJob h = { 0 };
    KlyJobCounter hc = { 0 }, other = { 0 }, own = { 0 };
    kly_job_submit(js, hold_job, &h, KLY_JOB_HIGH, &hc);
    while (!atomic_load(&h.started)) kly_thread_yield();
    t_waiter = true;
    WhoRan a = { 0, 0 }, b = { 0, 0 };
    for (int i = 0; i < 8; ++i) kly_job_submit(js, who_ran, &a, KLY_JOB_HIGH, &other); /* queued first */
    for (int i = 0; i < 8; ++i) kly_job_submit(js, who_ran, &b, KLY_JOB_LOW, &own);
    Parent par = { js, &b };
    kly_job_submit(js, parent_job, &par, KLY_JOB_LOW, &own);
    kly_job_wait(js, &own);
    KLY_EXPECT_EQ_INT(atomic_load(&b.on_waiter), 8 + 6);
    KLY_EXPECT_EQ_INT(atomic_load(&a.on_waiter) + atomic_load(&a.elsewhere), 0); /* the worker is still held */
    atomic_store(&h.release, 1);
    kly_job_wait(js, &other);
    kly_job_wait(js, &hc);
    t_waiter = false;
    KLY_EXPECT_EQ_INT(atomic_load(&a.on_waiter) + atomic_load(&a.elsewhere), 8);
    kly_jobs_destroy(js);
}
