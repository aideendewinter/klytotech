#include "kly_test.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/module.h"

#include <stdlib.h>
#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#endif

/* Mirrors of the fixture's Counter layouts (tests/fixtures/module_counter.c). */
typedef struct CounterV1 { int32_t value; float rate; } CounterV1;
typedef struct CounterV2 { int32_t bonus; double value; } CounterV2;
typedef struct ModStatsV { int32_t loads, unloads; } ModStatsV;

/* ---- helpers ---- */

/* Repository root, from this file's path. */
static const char *repo_root(void) {
    static char root[1024];
    if (root[0]) return root;
    char tmp[1024];
    snprintf(tmp, sizeof tmp, "%s", __FILE__);
    char *slash = strrchr(tmp, '/');
    if (slash) *slash = 0;               /* .../tests */
    slash = strrchr(tmp, '/');
    if (slash) *slash = 0;               /* repo root */
    else snprintf(tmp, sizeof tmp, ".");
#if defined(_WIN32)
    if (!_fullpath(root, tmp, sizeof root)) snprintf(root, sizeof root, "%s", tmp);
#else
    char *abs = realpath(tmp, NULL); /* malloc'd: fixed buffers must be PATH_MAX */
    snprintf(root, sizeof root, "%s", abs ? abs : tmp);
    free(abs);
#endif
    return root;
}

/* zig from $ZIG or PATH; NULL when unavailable (tests then skip). */
static const char *find_zig(void) {
    static char path[1024];
    static int state; /* 0 unknown, 1 found, 2 missing */
    if (state) return state == 1 ? path : NULL;
    state = 2;
    const char *env = getenv("ZIG");
    if (env && *env && kly_fs_exists(env)) {
        snprintf(path, sizeof path, "%s", env);
        state = 1;
        return path;
    }
    const char *p = getenv("PATH");
    while (p && *p) {
        const char *end = strchr(p, ':');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        snprintf(path, sizeof path, "%.*s/zig", (int)n, p);
        if (n && kly_fs_exists(path)) {
            state = 1;
            return path;
        }
        p = end ? end + 1 : NULL;
    }
    return NULL;
}

#define REQUIRE_ZIG()                                                                  \
    do {                                                                               \
        if (!find_zig()) {                                                             \
            fprintf(stderr, "    skip: zig not found (set ZIG)\n");                    \
            return;                                                                    \
        }                                                                              \
    } while (0)

typedef struct Fixture {
    char src[1024], inc[1024], out[1024];
    const char *srcs[1];
    const char *incs[1];
} Fixture;

static KlyBuildDesc fixture_build(Fixture *f, const char *name, const char *const *defines, uint32_t ndef) {
    snprintf(f->src, sizeof f->src, "%s/tests/fixtures/module_counter.c", repo_root());
    snprintf(f->inc, sizeof f->inc, "%s/include", repo_root());
    snprintf(f->out, sizeof f->out, "%s/modules", kly_test_tmpdir());
    f->srcs[0] = f->src;
    f->incs[0] = f->inc;
    return (KlyBuildDesc){
        .compiler = KLY_COMPILER_ZIG_CC,
        .compiler_path = find_zig(),
        .name = name,
        .out_dir = f->out,
        .sources = f->srcs,
        .source_count = 1,
        .include_dirs = f->incs,
        .include_dir_count = 1,
        .defines = defines,
        .define_count = ndef,
        .debug = true,
    };
}

static uint32_t update_system_count(KlyEcs *ecs) {
    uint32_t levels[16];
    return kly_ecs_phase_levels(ecs, KLY_PHASE_UPDATE, levels, 16);
}

static KlyEntity lookup(KlyModuleHost *h, uint32_t id, const char *name) {
    return kly_module_api()->entity_lookup((KlyModuleCtx *)kly_module_host_ctx(h, id), name);
}

/* ---- file watcher (fake clock and fake mtimes: fully deterministic) ---- */

typedef struct FakeFs { const char *names[4]; uint64_t mtimes[4]; } FakeFs;

static uint64_t fake_mtime(const char *path, void *user) {
    FakeFs *fs = user;
    for (int i = 0; i < 4; ++i)
        if (fs->names[i] && strcmp(fs->names[i], path) == 0) return fs->mtimes[i];
    return 0;
}

/* ---- static modules (linked into the host) ---- */

#define TICKS_FIELDS(F) F(int32_t, n, KLY_NONE)
KLY_COMPONENT(StaticTicks, TICKS_FIELDS)
KLY_COMPONENT_IMPL(StaticTicks, TICKS_FIELDS)

static int g_static_unloads;

static void static_tick(KlyIter *it) {
    StaticTicks *t = kly_field(it, StaticTicks, 0);
    for (uint32_t i = 0; i < it->count; ++i) t[i].n++;
}

static void static_load(KlyModuleCtx *ctx) {
    KLY_MODULE_REGISTER(ctx, StaticTicks);
    ctx->api->system_register(ctx, &(KlySystemDesc){
        .name = "static_tick", .phase = KLY_PHASE_UPDATE, .fn = static_tick,
        .query = { .terms = { { KLY_ID(StaticTicks), KLY_ACCESS_WRITE, KLY_OPER_AND } } } });
    KLY_EXPECT(ctx->host_user == &g_static_unloads);
}

static void static_unload(KlyModuleCtx *ctx) {
    KLY_UNUSED(ctx);
    g_static_unloads++;
}

KLY_TEST(module_static_open_runs_and_closes) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyModuleHost *h = kly_module_host_create(&(KlyModuleHostDesc){ .ecs = ecs, .first_module_id = 50,
                                                                     .user = &g_static_unloads });
    g_static_unloads = 0;
    KLY_EXPECT_EQ_INT(kly_module_host_open_static(h, "s", NULL, NULL), 0);
    uint32_t id = kly_module_host_open_static(h, "s", static_load, static_unload);
    KLY_REQUIRE(id == 50);
    KLY_EXPECT_EQ_INT(kly_module_host_system_count(h, id), 1);
    KLY_EXPECT_STR(kly_module_host_library(h, id), "(static)");
    KLY_EXPECT(kly_module_host_last_report(h)->ok);
    KLY_EXPECT_EQ_INT(kly_module_host_open_static(h, "s", static_load, static_unload), 0); /* same name */
    KlyEntity e = kly_entity_new(ecs);
    kly_set(ecs, e, StaticTicks, { 0 });
    kly_ecs_progress(ecs, 1.0f / 60.0f);
    kly_ecs_progress(ecs, 1.0f / 60.0f);
    KLY_EXPECT_EQ_INT(kly_get(ecs, e, StaticTicks)->n, 2);
    KLY_EXPECT(kly_module_host_close(h, id));
    KLY_EXPECT_EQ_INT(g_static_unloads, 1);
    kly_ecs_progress(ecs, 1.0f / 60.0f); /* its system is gone */
    KLY_EXPECT_EQ_INT(kly_get(ecs, e, StaticTicks)->n, 2);
    kly_module_host_destroy(h);
    kly_ecs_destroy(ecs);
}

/* A module type with hooks, nested in other components (a vector of it in
 * the module's own Bag, a plain field in a host component). After close, no
 * path may still reach the module's hooks. */
#define HOOK_ITEM_FIELDS(F) F(int32_t, v, KLY_NONE)
KLY_COMPONENT(HookItem, HOOK_ITEM_FIELDS)
KLY_COMPONENT_IMPL(HookItem, HOOK_ITEM_FIELDS)
#define HOOK_BAG_FIELDS(F) F(KlyVec(HookItem), items, KLY_NONE)
KLY_COMPONENT(HookBag, HOOK_BAG_FIELDS)
KLY_COMPONENT_IMPL(HookBag, HOOK_BAG_FIELDS)
#define HOOK_HOLDER_FIELDS(F) F(HookItem, item, KLY_NONE) F(int32_t, tag, KLY_NONE)
KLY_COMPONENT(HookHolder, HOOK_HOLDER_FIELDS)
KLY_COMPONENT_IMPL(HookHolder, HOOK_HOLDER_FIELDS)

static int g_hook_item_dtors;
static void hook_item_dtor(void *ptr, uint32_t count, const KlyTypeDesc *type) {
    KLY_UNUSED(ptr);
    KLY_UNUSED(type);
    g_hook_item_dtors += (int)count;
}

static void hooked_load(KlyModuleCtx *ctx) {
    static KlyTypeDesc item;
    item = *HookItem__kly_desc();
    item.hooks.dtor = hook_item_dtor;
    HookItem__kly_type = (KlyTypeId)ctx->api->component_register(ctx, &(KlyComponentDesc){ .type = &item });
    KLY_MODULE_REGISTER(ctx, HookBag);
}

KLY_TEST(module_close_orphans_nested_hooked_types) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyModuleHost *h = kly_module_host_create(&(KlyModuleHostDesc){ .ecs = ecs });
    uint32_t id = kly_module_host_open_static(h, "hooked", hooked_load, NULL);
    KLY_REQUIRE(id);
    kly_register(ecs, HookHolder); /* host component nesting the module's type */
    g_hook_item_dtors = 0;
    KlyEntity bag = kly_entity_new(ecs), holder = kly_entity_new(ecs);
    HookBag *b = kly_ensure(ecs, bag, HookBag);
    KLY_REQUIRE(b);
    kly_vec_push(&b->items, (HookItem){ 7 });
    kly_vec_push(&b->items, (HookItem){ 8 });
    kly_set(ecs, holder, HookHolder, { .item = { 3 }, .tag = 9 });
    KLY_EXPECT_EQ_INT(g_hook_item_dtors, 0);
    KLY_EXPECT(kly_module_host_close(h, id));
    /* Data survives, laid out as before. */
    KLY_REQUIRE(kly_get(ecs, bag, HookBag));
    KLY_EXPECT_EQ_INT(kly_get(ecs, bag, HookBag)->items.len, 2);
    KLY_EXPECT_EQ_INT(kly_get(ecs, bag, HookBag)->items.data[1].v, 8);
    KLY_EXPECT_EQ_INT(kly_get(ecs, holder, HookHolder)->item.v, 3);
    KLY_EXPECT_EQ_INT(kly_get(ecs, holder, HookHolder)->tag, 9);
    /* Destroying the values runs no hook of the closed module. */
    kly_entity_delete(ecs, bag);
    kly_entity_delete(ecs, holder);
    KLY_EXPECT_EQ_INT(g_hook_item_dtors, 0);
    const KlyTypeDesc *vec = kly_types_get(kly_ecs_types(ecs), kly_types_find(kly_ecs_types(ecs), "KlyVec(HookItem)"));
    KLY_REQUIRE(vec && vec->elem_desc);
    KLY_EXPECT(vec->elem_desc->hooks.dtor == NULL);
    kly_module_host_destroy(h);
    kly_ecs_destroy(ecs);
}

KLY_TEST(module_watcher_debounce_and_sorted_changes) {
    FakeFs fs = { { "src/zeta.c", "src/alpha.c", "src/mid.h", NULL }, { 10, 10, 10, 0 } };
    KlyFileWatcher w;
    kly_module_watcher_init(&w, 100);
    w.mtime_fn = fake_mtime;
    w.mtime_user = &fs;
    kly_module_watcher_add(&w, "src/zeta.c");
    kly_module_watcher_add(&w, "src/alpha.c");
    kly_module_watcher_add(&w, "src/mid.h");
    kly_module_watcher_add(&w, "src/alpha.c"); /* duplicate ignored */
    KLY_REQUIRE(w.entries.len == 3);
    KLY_EXPECT_STR(w.entries.data[0].path, "src/alpha.c"); /* kept sorted */
    KLY_EXPECT_STR(w.entries.data[2].path, "src/zeta.c");

    KLY_EXPECT(!kly_module_watcher_poll(&w, 0));       /* nothing changed */
    fs.mtimes[0] = 20;                                   /* zeta saved */
    KLY_EXPECT(!kly_module_watcher_poll(&w, 1000));    /* seen, debouncing */
    KLY_EXPECT(!kly_module_watcher_poll(&w, 1050));
    fs.mtimes[1] = 21;                                   /* alpha saved: restarts the window */
    KLY_EXPECT(!kly_module_watcher_poll(&w, 1080));
    KLY_EXPECT(!kly_module_watcher_poll(&w, 1150));
    KLY_EXPECT(kly_module_watcher_poll(&w, 1180));     /* quiet for 100 */
    KLY_REQUIRE(w.changed.len == 2);
    KLY_EXPECT_STR(w.changed.data[0], "src/alpha.c");  /* sorted, not detection order */
    KLY_EXPECT_STR(w.changed.data[1], "src/zeta.c");
    KLY_EXPECT(!kly_module_watcher_poll(&w, 5000));    /* fires once */
    KLY_EXPECT_EQ_INT(w.changed.len, 0);

    /* Disappearing and reappearing files are changes too. */
    fs.mtimes[2] = 0;
    KLY_EXPECT(!kly_module_watcher_poll(&w, 6000));
    KLY_EXPECT(kly_module_watcher_poll(&w, 6100));
    KLY_EXPECT_EQ_INT(w.changed.len, 1);
    KLY_EXPECT_STR(w.changed.data[0], "src/mid.h");
    fs.mtimes[2] = 5; /* back with an older stamp (VCS checkout) */
    KLY_EXPECT(!kly_module_watcher_poll(&w, 7000));
    KLY_EXPECT(kly_module_watcher_poll(&w, 7200));
    kly_module_watcher_free(&w);
}

KLY_TEST(module_watcher_same_inputs_same_decisions) {
    /* Two watchers fed the same stamps and times decide identically. */
    for (int run = 0; run < 2; ++run) {
        FakeFs fs = { { "a", "b", NULL, NULL }, { 1, 1, 0, 0 } };
        KlyFileWatcher w;
        kly_module_watcher_init(&w, 50);
        w.mtime_fn = fake_mtime;
        w.mtime_user = &fs;
        kly_module_watcher_add(&w, "b");
        kly_module_watcher_add(&w, "a");
        uint32_t fired_at = 0;
        for (uint32_t t = 0; t < 400; t += 10) {
            if (t == 30) fs.mtimes[1] = 2;
            if (t == 60) fs.mtimes[0] = 2;
            if (kly_module_watcher_poll(&w, t) && !fired_at) fired_at = t;
        }
        KLY_EXPECT_EQ_INT(fired_at, 110);
        kly_module_watcher_free(&w);
    }
}

KLY_TEST(module_watcher_add_dir_filters_extension) {
    KlyStrBuf dir = { 0 }, p = { 0 };
    kly_path_join(&dir, kly_test_tmpdir(), "watch_dir");
    kly_fs_mkdirs(kly_sb_cstr(&dir));
    const char *names[] = { "b.c", "a.c", "notes.txt" };
    for (int i = 0; i < 3; ++i) {
        kly_sb_clear(&p);
        kly_path_join(&p, kly_sb_cstr(&dir), names[i]);
        kly_fs_write(kly_sb_cstr(&p), "x", 1);
    }
    KlyFileWatcher w;
    kly_module_watcher_init(&w, 0);
    KLY_EXPECT_EQ_INT(kly_module_watcher_add_dir(&w, kly_sb_cstr(&dir), "c"), 2);
    KLY_REQUIRE(w.entries.len == 2);
    KLY_EXPECT(strstr(w.entries.data[0].path, "a.c") != NULL);
    KLY_EXPECT(w.entries.data[0].mtime != 0);
    kly_module_watcher_free(&w);
    kly_sb_free(&dir);
    kly_sb_free(&p);
}

/* ---- build runner ---- */

KLY_TEST(module_build_argv_flags) {
    const char *src[] = { "game.c" };
    const char *inc[] = { "include" };
    const char *def[] = { "GAME=1" };
    KlyBuildDesc d = { .compiler = KLY_COMPILER_ZIG_CC, .compiler_path = "zig", .name = "game", .out_dir = "out",
                       .sources = src, .source_count = 1, .include_dirs = inc, .include_dir_count = 1,
                       .defines = def, .define_count = 1, .debug = true };
    KlyArgv a = { 0 };
    kly_module_build_argv(&d, "out/game.0.so", &a);
    KlyStrBuf line = { 0 };
    for (uint32_t i = 0; a.data[i]; ++i) kly_sb_appendf(&line, "%s ", a.data[i]);
    const char *s = kly_sb_cstr(&line);
    KLY_EXPECT(strncmp(s, "zig cc -shared -fPIC ", 21) == 0);
    KLY_EXPECT(strstr(s, "-fsanitize=undefined -fsanitize-trap=undefined") != NULL);
    KLY_EXPECT(strstr(s, "address") == NULL);
    KLY_EXPECT(strstr(s, "-Iinclude -DGAME=1 game.c -o out/game.0.so ") != NULL);
    KLY_EXPECT(strstr(s, "-ffp-contract=off") != NULL);
    KLY_EXPECT(a.data[a.len - 1] == NULL);
    kly_module_argv_free(&a);
    kly_sb_free(&line);

    d.compiler = KLY_COMPILER_CLANG;
    d.compiler_path = "clang";
    d.asan = true;
    kly_module_build_argv(&d, "o.so", &a);
    KLY_EXPECT_STR(a.data[0], "clang");
    KLY_EXPECT_STR(a.data[1], "-shared");
    bool has_asan = false;
    for (uint32_t i = 0; a.data[i]; ++i) has_asan |= strcmp(a.data[i], "-fsanitize=address,undefined") == 0;
    KLY_EXPECT(has_asan);
    kly_module_argv_free(&a);

    d.debug = false;
    kly_module_build_argv(&d, "o.so", &a);
    bool any_sanitize = false, o2 = false;
    for (uint32_t i = 0; a.data[i]; ++i) {
        any_sanitize |= strstr(a.data[i], "sanitize") != NULL;
        o2 |= strcmp(a.data[i], "-O2") == 0;
    }
    KLY_EXPECT(!any_sanitize && o2);
    kly_module_argv_free(&a);
}

KLY_TEST(module_build_picks_unused_output_name) {
    KlyStrBuf out = { 0 }, p = { 0 };
    kly_path_join(&out, kly_test_tmpdir(), "names");
    kly_fs_mkdirs(kly_sb_cstr(&out));
    /* Builds 0 and 1 exist (still mapped by someone): the next must be 2. */
    for (int i = 0; i < 2; ++i) {
        kly_sb_clear(&p);
        kly_sb_appendf(&p, "%s/game.%d%s", kly_sb_cstr(&out), i, kly_module_lib_extension());
        kly_fs_write(kly_sb_cstr(&p), "x", 1);
    }
    const char *src[] = { "missing.c" };
    KlyBuildDesc d = { .compiler = KLY_COMPILER_CLANG, .compiler_path = "/nonexistent/klycc", .name = "game",
                       .out_dir = kly_sb_cstr(&out), .sources = src, .source_count = 1 };
    uint32_t n = 0;
    KlyBuildResult r;
    KLY_EXPECT(!kly_module_build(&d, &n, &r));
    KLY_EXPECT_EQ_INT(r.build_number, 2);
    KLY_EXPECT_EQ_INT(n, 3);
    KLY_EXPECT(strstr(kly_sb_cstr(&r.output_path), "game.2") != NULL);
    KLY_EXPECT(r.output.len > 0); /* says why */
    kly_module_build_result_free(&r);
    kly_sb_free(&out);
    kly_sb_free(&p);
}

#if !defined(_WIN32)
KLY_TEST(module_run_process_captures_output) {
    const char *argv[] = { "sh", "-c", "echo out-line; echo err-line >&2; exit 3", NULL };
    KlyStrBuf out = { 0 };
    int code = 0;
    KLY_REQUIRE(kly_module_run_process(argv, &out, &code));
    KLY_EXPECT_EQ_INT(code, 3);
    KLY_EXPECT(strstr(kly_sb_cstr(&out), "out-line") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&out), "err-line") != NULL);
    kly_sb_free(&out);
}
#endif

KLY_TEST(module_build_failure_captures_compiler_output) {
    REQUIRE_ZIG();
    Fixture f;
    const char *def[] = { "FIXTURE_BROKEN" };
    KlyBuildDesc d = fixture_build(&f, "broken", def, 1);
    uint32_t n = 0;
    KlyBuildResult r;
    KLY_EXPECT(!kly_module_build(&d, &n, &r));
    KLY_EXPECT(r.exit_code != 0);
    KLY_EXPECT(strstr(kly_sb_cstr(&r.output), "error") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&r.output), "module_counter.c") != NULL);
    KLY_EXPECT(!kly_fs_exists(kly_sb_cstr(&r.output_path)));
    kly_module_build_result_free(&r);
}

/* ---- load, reload, migrate ---- */

KLY_TEST(module_load_reload_migrates_and_drops_old_systems) {
    REQUIRE_ZIG();
    Fixture f;
    uint32_t n = 0;
    KlyBuildDesc d1 = fixture_build(&f, "counter", NULL, 0);
    KlyBuildResult b1;
    KLY_REQUIRE(kly_module_build(&d1, &n, &b1));

    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyModuleHost *host = kly_module_host_create(&(KlyModuleHostDesc){ .ecs = ecs, .first_module_id = 100 });
    uint32_t id = kly_module_host_open(host, "counter", kly_sb_cstr(&b1.output_path));
    KLY_REQUIRE(id == 100);
    const KlyModuleReport *r = kly_module_host_last_report(host);
    KLY_EXPECT(r->ok && r->event == KLY_MODULE_EVENT_LOAD);
    KLY_EXPECT_EQ_INT(r->generation, 1);
    KLY_EXPECT_EQ_INT(r->components_registered, 2);
    KLY_EXPECT_EQ_INT(r->systems_registered, 1);

    /* It registered a component and a system. */
    KlyId counter = kly_component_lookup(ecs, "Counter");
    KLY_REQUIRE(counter != 0);
    KLY_EXPECT_EQ_INT(kly_component_type(ecs, counter)->size, sizeof(CounterV1));
    KLY_EXPECT_EQ_INT(update_system_count(ecs), 1);
    KLY_EXPECT_EQ_INT(kly_module_host_system_count(host, id), 1);
    KlyEntity e = lookup(host, id, "counter");
    KLY_REQUIRE(e != KLY_ENTITY_NULL);
    const CounterV1 *c1 = kly_get_id(ecs, e, counter);
    KLY_EXPECT_EQ_INT(c1->value, 5);
    KLY_EXPECT_NEAR(c1->rate, 0.25, 0); /* the module's observer ran */
    kly_ecs_progress(ecs, 1.0f / 60);
    kly_ecs_progress(ecs, 1.0f / 60);
    KLY_EXPECT_EQ_INT(((const CounterV1 *)kly_get_id(ecs, e, counter))->value, 7);

    /* A cached query held by the host side must survive the migration. */
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { counter, KLY_ACCESS_READ } } });
    KLY_EXPECT_EQ_INT(kly_query_count(ecs, q), 1);

    /* Recompile with a changed layout: rate removed, bonus added, value int -> double. */
    const char *def2[] = { "COUNTER_V2" };
    KlyBuildDesc d2 = fixture_build(&f, "counter", def2, 1);
    KlyBuildResult b2;
    KLY_REQUIRE(kly_module_build(&d2, &n, &b2));
    KLY_EXPECT(strcmp(kly_sb_cstr(&b1.output_path), kly_sb_cstr(&b2.output_path)) != 0);
    KLY_EXPECT(kly_module_host_request_reload(host, id, kly_sb_cstr(&b2.output_path), kly_sb_cstr(&b2.output),
                                              b2.duration_ns));
    KLY_EXPECT(kly_module_host_reload_pending(host, id));
    /* Nothing happens until the frame boundary. */
    kly_ecs_progress(ecs, 1.0f / 60);
    KLY_EXPECT_EQ_INT(((const CounterV1 *)kly_get_id(ecs, e, counter))->value, 8);

    kly_log_set_stderr(false);
    KLY_EXPECT_EQ_INT(kly_module_host_apply_pending(host), 1);
    kly_log_set_stderr(true);
    KLY_EXPECT(!kly_module_host_reload_pending(host, id));
    r = kly_module_host_last_report(host);
    KLY_EXPECT(r->ok && r->event == KLY_MODULE_EVENT_RELOAD);
    KLY_EXPECT_EQ_INT(r->generation, 2);
    KLY_EXPECT_EQ_INT(r->systems_removed, 1);
    KLY_EXPECT_EQ_INT(r->systems_registered, 1);
    KLY_EXPECT_EQ_INT(r->components_migrated, 1);
    KLY_EXPECT_EQ_INT(r->components_orphaned, 1); /* ModStats */
    KLY_EXPECT(strstr(kly_sb_cstr(&r->migration_warnings), "Counter") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&r->migration_warnings), "rate") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&r->log), "counter v1 unloading") != NULL);
    KLY_EXPECT(r->swap_ns > 0);
    KLY_EXPECT_STR(kly_module_host_library(host, id), kly_sb_cstr(&b2.output_path));

    /* Live data migrated by name; same entity, same component id. */
    KLY_EXPECT_EQ_U64(kly_component_lookup(ecs, "Counter"), counter);
    KLY_EXPECT_EQ_INT(kly_component_type(ecs, counter)->size, sizeof(CounterV2));
    const CounterV2 *c2 = kly_get_id(ecs, e, counter);
    KLY_REQUIRE(c2);
    KLY_EXPECT_NEAR(c2->value, 8, 0);
    KLY_EXPECT_EQ_INT(c2->bonus, 0);
    KLY_EXPECT_EQ_INT(kly_query_count(ecs, q), 1);
    kly_query_free(ecs, q);

    /* Old system gone: one tick adds exactly 100 (not 101). */
    KLY_EXPECT_EQ_INT(update_system_count(ecs), 1);
    kly_ecs_progress(ecs, 1.0f / 60);
    KLY_EXPECT_NEAR(((const CounterV2 *)kly_get_id(ecs, e, counter))->value, 108, 0);

    /* Orphaned component data survives, and its old unload() ran once. */
    KlyId stats = kly_component_lookup(ecs, "ModStats");
    const ModStatsV *ms = kly_get_id(ecs, lookup(host, id, "stats"), stats);
    KLY_REQUIRE(ms);
    KLY_EXPECT_EQ_INT(ms->loads, 1);
    KLY_EXPECT_EQ_INT(ms->unloads, 1);

    uint32_t nreports = 0;
    kly_module_host_reports(host, &nreports);
    KLY_EXPECT_EQ_INT(nreports, 2);
    kly_module_host_destroy(host);
    kly_ecs_destroy(ecs);
    kly_module_build_result_free(&b1);
    kly_module_build_result_free(&b2);
}

KLY_TEST(module_failed_reloads_keep_old_version) {
    REQUIRE_ZIG();
    Fixture f;
    uint32_t n = 0;
    KlyBuildResult good, bad_api, no_load;
    KlyBuildDesc d = fixture_build(&f, "keep", NULL, 0);
    KLY_REQUIRE(kly_module_build(&d, &n, &good));
    const char *def_api[] = { "FIXTURE_BAD_API" };
    d = fixture_build(&f, "keep", def_api, 1);
    KLY_REQUIRE(kly_module_build(&d, &n, &bad_api));
    const char *def_noload[] = { "FIXTURE_NO_LOAD" };
    d = fixture_build(&f, "keep", def_noload, 1);
    KLY_REQUIRE(kly_module_build(&d, &n, &no_load));

    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyModuleHost *host = kly_module_host_create(&(KlyModuleHostDesc){ .ecs = ecs });
    kly_log_set_stderr(false);
    KLY_EXPECT_EQ_INT(kly_module_host_open(host, "bad", kly_sb_cstr(&bad_api.output_path)), 0);
    KLY_EXPECT(strstr(kly_sb_cstr(&kly_module_host_last_report(host)->error), "module API") != NULL);
    KLY_EXPECT_EQ_INT(kly_module_host_open(host, "noload", kly_sb_cstr(&no_load.output_path)), 0);
    KLY_EXPECT(strstr(kly_sb_cstr(&kly_module_host_last_report(host)->error), "kly_module_load") != NULL);
    uint32_t id = kly_module_host_open(host, "keep", kly_sb_cstr(&good.output_path));
    KLY_REQUIRE(id == 1);
    KLY_EXPECT_EQ_INT(kly_module_host_open(host, "keep", kly_sb_cstr(&good.output_path)), 0); /* dup name */

    const char *paths[] = { "/nonexistent/lib.so", kly_sb_cstr(&bad_api.output_path),
                            kly_sb_cstr(&no_load.output_path) };
    for (int i = 0; i < 3; ++i) {
        KLY_EXPECT(kly_module_host_request_reload(host, id, paths[i], NULL, 0));
        KLY_EXPECT_EQ_INT(kly_module_host_apply_pending(host), 0);
        const KlyModuleReport *r = kly_module_host_last_report(host);
        KLY_EXPECT(!r->ok && r->event == KLY_MODULE_EVENT_RELOAD);
        KLY_EXPECT(r->error.len > 0);
        KLY_EXPECT_EQ_INT(kly_module_host_ctx(host, id)->generation, 1);
    }
    kly_log_set_stderr(true);
    KLY_EXPECT_EQ_INT(update_system_count(ecs), 1);
    KlyId counter = kly_component_lookup(ecs, "Counter");
    KlyEntity e = lookup(host, id, "counter");
    kly_ecs_progress(ecs, 1.0f / 60);
    KLY_EXPECT_EQ_INT(((const CounterV1 *)kly_get_id(ecs, e, counter))->value, 6);

    /* Closing orphans the module's components: the data stays, and adding
     * one no longer calls the (unmapped) observer. */
    kly_log_set_stderr(false); /* v1's unload logs a warning */
    KLY_EXPECT(kly_module_host_close(host, id));
    kly_log_set_stderr(true);
    KLY_EXPECT(kly_module_host_ctx(host, id) == NULL);
    KLY_EXPECT_EQ_INT(update_system_count(ecs), 0);
    KLY_EXPECT_EQ_INT(kly_module_host_last_report(host)->components_orphaned, 2);
    KLY_EXPECT_EQ_INT(((const CounterV1 *)kly_get_id(ecs, e, counter))->value, 6);
    KlyEntity fresh = kly_entity_new(ecs);
    kly_add_id(ecs, fresh, counter);
    KLY_EXPECT_NEAR(((const CounterV1 *)kly_get_id(ecs, fresh, counter))->rate, 0, 0);
    kly_ecs_progress(ecs, 1.0f / 60);
    KLY_EXPECT_EQ_INT(((const CounterV1 *)kly_get_id(ecs, e, counter))->value, 6);

    kly_module_host_destroy(host);
    kly_ecs_destroy(ecs);
    kly_module_build_result_free(&good);
    kly_module_build_result_free(&bad_api);
    kly_module_build_result_free(&no_load);
}

/* ---- the whole loop: edit → watcher → build → reload ---- */

#if !defined(_WIN32)
static void write_wrapper(const char *path, bool v2, time_t stamp) {
    KlyStrBuf sb = { 0 };
    if (v2) kly_sb_append_c(&sb, "#define COUNTER_V2 1\n");
    kly_sb_appendf(&sb, "#include \"%s/tests/fixtures/module_counter.c\"\n", repo_root());
    kly_fs_write(path, sb.data, sb.len);
    kly_sb_free(&sb);
    /* Force a distinct mtime: two writes can land in the same timestamp tick. */
    struct timespec ts[2] = { { stamp, 0 }, { stamp, 0 } };
    utimensat(AT_FDCWD, path, ts, 0);
}

KLY_TEST(module_hot_reload_driver_end_to_end) {
    REQUIRE_ZIG();
    char src[1024], inc[1024], out[1024];
    snprintf(src, sizeof src, "%s/hot_game.c", kly_test_tmpdir());
    snprintf(inc, sizeof inc, "%s/include", repo_root());
    snprintf(out, sizeof out, "%s/hot_out", kly_test_tmpdir());
    write_wrapper(src, false, 1000000);

    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyModuleHost *host = kly_module_host_create(&(KlyModuleHostDesc){ .ecs = ecs });
    const char *srcs[] = { src };
    const char *incs[] = { inc };
    KlyHotReload *hr = kly_module_hot_reload_create(&(KlyHotReloadDesc){
        .host = host,
        .module_name = "game",
        .build = { .compiler = KLY_COMPILER_ZIG_CC, .compiler_path = find_zig(), .name = "game", .out_dir = out,
                   .sources = srcs, .source_count = 1, .include_dirs = incs, .include_dir_count = 1,
                   .debug = true },
        .debounce_ns = 100,
    });
    uint32_t id = kly_module_hot_reload_start(hr);
    KLY_REQUIRE(id != 0);
    KLY_EXPECT(kly_module_host_last_report(host)->build_ns > 0);
    KlyId counter = kly_component_lookup(ecs, "Counter");
    KlyEntity e = lookup(host, id, "counter");
    kly_ecs_progress(ecs, 1.0f / 60);
    KLY_EXPECT_EQ_INT(((const CounterV1 *)kly_get_id(ecs, e, counter))->value, 6);

    KLY_EXPECT(!kly_module_hot_reload_poll(hr, 0)); /* no edits yet */
    write_wrapper(src, true, 2000000);
    KLY_EXPECT(!kly_module_hot_reload_poll(hr, 1000)); /* debouncing */
    KLY_EXPECT(!kly_module_hot_reload_poll(hr, 1050));
    KLY_EXPECT(kly_module_hot_reload_poll(hr, 1100)); /* built and queued */
    KLY_EXPECT(kly_module_host_reload_pending(host, id));
    kly_log_set_stderr(false);
    KLY_EXPECT_EQ_INT(kly_module_host_apply_pending(host), 1);
    kly_log_set_stderr(true);
    const KlyModuleReport *r = kly_module_host_last_report(host);
    KLY_EXPECT(r->ok && r->generation == 2 && r->components_migrated == 1);
    KLY_EXPECT(r->build_ns > 0);
    kly_ecs_progress(ecs, 1.0f / 60);
    KLY_EXPECT_NEAR(((const CounterV2 *)kly_get_id(ecs, e, counter))->value, 106, 0);

    /* A broken edit reports the compiler output and leaves v2 running. */
    kly_fs_write(src, "int broken = ;\n", 15);
    struct timespec ts[2] = { { 3000000, 0 }, { 3000000, 0 } };
    utimensat(AT_FDCWD, src, ts, 0);
    KLY_EXPECT(!kly_module_hot_reload_poll(hr, 2000));
    kly_log_set_stderr(false);
    KLY_EXPECT(!kly_module_hot_reload_poll(hr, 2200));
    kly_log_set_stderr(true);
    r = kly_module_host_last_report(host);
    KLY_EXPECT(!r->ok && r->event == KLY_MODULE_EVENT_BUILD);
    KLY_EXPECT(strstr(kly_sb_cstr(&r->compiler_output), "error") != NULL);
    KLY_EXPECT(!kly_module_host_reload_pending(host, id));
    kly_ecs_progress(ecs, 1.0f / 60);
    KLY_EXPECT_NEAR(((const CounterV2 *)kly_get_id(ecs, e, counter))->value, 206, 0);

    kly_module_hot_reload_destroy(hr);
    KLY_EXPECT(kly_module_host_ctx(host, id) == NULL);
    kly_module_host_destroy(host);
    kly_ecs_destroy(ecs);
}
#endif

/* ---- .blend files through Blender ---- */

/* Without Blender a .blend isn't imported: the export says how to get one,
 * once per file version (later polls stay quiet), and writes nothing. */
KLY_TEST(module_blend_export_without_blender) {
    char proj[1200], blend[1300], dir[1300];
    snprintf(proj, sizeof proj, "%s/blend_none", kly_test_tmpdir());
    snprintf(dir, sizeof dir, "%s/assets", proj);
    snprintf(blend, sizeof blend, "%s/thing.blend", dir);
    KLY_REQUIRE(kly_fs_mkdirs(dir));
    KLY_REQUIRE(kly_fs_write(blend, "BLENDER-v402", 12));
    char script[1200];
    snprintf(script, sizeof script, "%s/tools/blender/blend_export.py", repo_root());
    KlyBlendExport opt = { .blender = "/nonexistent/kly-no-blender", .script = script };
    char out[1400];
    snprintf(out, sizeof out, "%s.export", blend);
    KlyStrBuf log = { 0 };
    KLY_EXPECT_EQ_INT(kly_module_export_blend(blend, out, &opt, proj, &log), KLY_BLEND_NO_BLENDER);
    KLY_EXPECT(log.len && strstr(kly_sb_cstr(&log), "KLY_BLENDER") != NULL);
    kly_sb_clear(&log);
    KLY_EXPECT_EQ_INT(kly_module_export_blend(blend, out, &opt, proj, &log), KLY_BLEND_NO_BLENDER);
    KLY_EXPECT_EQ_INT(log.len, 0);
    uint32_t failed = 0;
    KLY_EXPECT_EQ_INT(kly_module_export_blends(proj, &opt, &failed), 0);
    KLY_EXPECT_EQ_INT(failed, 1);
    char glb[1500];
    snprintf(glb, sizeof glb, "%s/thing.glb", out);
    KLY_EXPECT(!kly_fs_exists(glb));
    kly_sb_free(&log);
}

/* With Blender ($KLY_BLENDER; skipped otherwise): a .blend made by Blender
 * exports its actions and meshes, and an unchanged file isn't exported
 * again. On Blender 4.4+ (layered actions) one action animating two
 * objects through two slots exports one clip per slot, each with only its
 * object's channels. */
KLY_TEST(module_blend_export_through_blender) {
    const char *b = getenv("KLY_BLENDER");
    if (!b || !b[0] || !kly_fs_exists(b)) {
        fprintf(stderr, "    note: KLY_BLENDER doesn't name a Blender, skipped\n");
        return;
    }
    char proj[1200], dir[1300], blend[1400], py[1300];
    snprintf(proj, sizeof proj, "%s/blend_real", kly_test_tmpdir());
    snprintf(dir, sizeof dir, "%s/assets/props", proj);
    KLY_REQUIRE(kly_fs_mkdirs(dir));
    snprintf(blend, sizeof blend, "%s/crate.blend", dir);
    snprintf(py, sizeof py, "%s/make.py", proj);
    char src[4000], marker[1400];
    snprintf(marker, sizeof marker, "%s/layered", proj);
    remove(marker);
    int n = snprintf(src, sizeof src,
                     "import bpy\n"
                     "bpy.ops.mesh.primitive_cube_add(size=1.0)\n"
                     "o = bpy.context.active_object\n"
                     "o.location = (0, 0, 0); o.keyframe_insert('location', frame=1)\n"
                     "o.location = (0, 0, 2); o.keyframe_insert('location', frame=25)\n"
                     "o.animation_data.action.name = 'bob'\n"
                     "if hasattr(bpy.types, 'ActionSlot'):\n"
                     "    bpy.ops.mesh.primitive_cube_add(size=0.5); l = bpy.context.active_object; l.name = 'Lamp'\n"
                     "    l.location = (0, 0, 0); l.keyframe_insert('location', frame=1)\n"
                     "    l.location = (1, 0, 0); l.keyframe_insert('location', frame=13)\n"
                     "    act = l.animation_data.action; act.name = 'duo'\n"
                     "    bpy.ops.mesh.primitive_cube_add(size=0.5); d = bpy.context.active_object; d.name = 'Door'\n"
                     "    d.animation_data_create(); d.animation_data.action = act\n"
                     "    d.animation_data.action_slot = act.slots.new(id_type='OBJECT', name='Door')\n"
                     "    d.scale = (1, 1, 1); d.keyframe_insert('scale', frame=1)\n"
                     "    d.scale = (2, 2, 2); d.keyframe_insert('scale', frame=7)\n"
                     "    open(r'%s', 'w').write('layered')\n"
                     "bpy.ops.wm.save_as_mainfile(filepath=r'%s')\n",
                     marker, blend);
    KLY_REQUIRE(kly_fs_write(py, src, (size_t)n));
    const char *argv[] = { b, "--background", "--factory-startup", "--python-exit-code", "1", "--python", py, NULL };
    KlyStrBuf output = { 0 };
    int code = -1;
    KLY_REQUIRE(kly_module_run_process(argv, &output, &code) && code == 0);
    kly_sb_free(&output);
    char script[1200];
    snprintf(script, sizeof script, "%s/tools/blender/blend_export.py", repo_root());
    KlyBlendExport opt = { .script = script };
    uint32_t failed = 9;
    KLY_EXPECT_EQ_INT(kly_module_export_blends(proj, &opt, &failed), 1);
    KLY_EXPECT_EQ_INT(failed, 0);
    char p[1600];
    snprintf(p, sizeof p, "%s.export/bob.kanim", blend);
    size_t len = 0;
    char *text = kly_fs_read(p, &len);
    KLY_REQUIRE(text);
    KLY_EXPECT(strstr(text, "name=\"bob\"") != NULL && strstr(text, "channel \"loc\" index=1") != NULL);
    kly_free(text);
    snprintf(p, sizeof p, "%s.export/crate.gltf", blend); /* glTF Separate: .gltf, .bin, images */
    KLY_EXPECT(kly_fs_exists(p));
    if (kly_fs_exists(marker)) { /* layered actions: one clip per slot */
        snprintf(p, sizeof p, "%s.export/duo_Lamp.kanim", blend);
        text = kly_fs_read(p, &len);
        KLY_REQUIRE(text);
        KLY_EXPECT(strstr(text, "name=\"duo_Lamp\"") && strstr(text, "channel \"loc\"") && !strstr(text, "channel \"scale\""));
        kly_free(text);
        snprintf(p, sizeof p, "%s.export/duo_Door.kanim", blend);
        text = kly_fs_read(p, &len);
        KLY_REQUIRE(text);
        KLY_EXPECT(strstr(text, "name=\"duo_Door\"") && strstr(text, "channel \"scale\"") && !strstr(text, "channel \"loc\""));
        kly_free(text);
    } else {
        fprintf(stderr, "    note: Blender before 4.4: no layered actions\n");
    }
    KLY_EXPECT_EQ_INT(kly_module_export_blends(proj, &opt, &failed), 0); /* unchanged: cached */
    KLY_EXPECT_EQ_INT(failed, 0);
}

/* ---- types-only hosts (the editor) ---- */

static int g_types_loads;

static void types_load(KlyModuleCtx *ctx) {
    KLY_MODULE_REGISTER(ctx, StaticTicks);
    g_types_loads++;
    KlySystemId s = ctx->api->system_register(ctx, &(KlySystemDesc){
        .name = "static_tick", .phase = KLY_PHASE_UPDATE, .fn = static_tick, .main_thread = true,
        .query = { .terms = { { KLY_ID(StaticTicks), KLY_ACCESS_WRITE, KLY_OPER_AND } } } });
    if (ctx->flags & KLY_MODULE_TYPES_ONLY) KLY_EXPECT(s == KLY_MODULE_NO_SYSTEM);
    ctx->api->system_set_enabled(ctx->ecs, s, false); /* harmless on the stand-in id */
    KLY_MODULE_TYPES_DONE(ctx);
    g_types_loads += 100; /* only where the game runs */
}

KLY_TEST(module_types_only_host_registers_types_and_lists_systems) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyModuleHost *h = kly_module_host_create(&(KlyModuleHostDesc){ .ecs = ecs, .types_only = true });
    KLY_EXPECT(kly_module_host_types_only(h));
    g_types_loads = 0;
    uint32_t id = kly_module_host_open_static(h, "t", types_load, NULL);
    KLY_REQUIRE(id != 0);
    KLY_EXPECT_EQ_INT(g_types_loads, 1); /* returned after its types */
    KLY_EXPECT(kly_module_host_ctx(h, id)->flags & KLY_MODULE_TYPES_ONLY);
    KLY_EXPECT(kly_component_lookup(ecs, "StaticTicks") != 0);
    const KlyId *ids;
    KLY_EXPECT_EQ_INT(kly_module_host_components(h, id, &ids), 1);
    KLY_EXPECT(ids[0] == kly_component_lookup(ecs, "StaticTicks"));
    KLY_EXPECT_EQ_INT(kly_module_host_system_count(h, id), 1);
    KlyModuleSystemInfo si;
    KLY_REQUIRE(kly_module_host_system_info(h, id, 0, &si));
    KLY_EXPECT_STR(si.name, "static_tick");
    KLY_EXPECT(si.phase == KLY_PHASE_UPDATE && si.main_thread);
    KLY_EXPECT(!kly_module_host_system_info(h, id, 1, &si));
    /* nothing runs */
    KLY_EXPECT_EQ_INT(update_system_count(ecs), 0);
    KlyEntity e = kly_entity_new(ecs);
    kly_set(ecs, e, StaticTicks, { 0 });
    kly_ecs_progress(ecs, 1.0f / 60.0f);
    KLY_EXPECT_EQ_INT(kly_get(ecs, e, StaticTicks)->n, 0);
    kly_module_host_destroy(h);
    /* a game host runs the whole load */
    h = kly_module_host_create(&(KlyModuleHostDesc){ .ecs = ecs });
    g_types_loads = 0;
    id = kly_module_host_open_static(h, "t", types_load, NULL);
    KLY_EXPECT_EQ_INT(g_types_loads, 101);
    KLY_EXPECT_EQ_INT(kly_module_host_ctx(h, id)->flags, 0);
    KLY_REQUIRE(kly_module_host_system_info(h, id, 0, &si));
    KLY_EXPECT_STR(si.name, "static_tick");
    kly_module_host_destroy(h);
    kly_ecs_destroy(ecs);
}

/* ---- compiler diagnostics ---- */

KLY_TEST(module_parse_diagnostics) {
    const char *out =
        "/p/src/game/a.c:12:5: error: use of undeclared identifier 'x'\n"
        "   12 |     x = 1;\n"
        "      |     ^\n"
        "C:\\p\\src\\b.c:3:1: warning: unused variable 'y' [-Wunused-variable]\r\n"
        "/p/src/game/a.h:7: note: declared here\n"
        "ld.lld: error: undefined symbol: missing_fn\n"
        "error: the following command failed with 1 compilation errors:\n"
        "1 error generated.\n";
    KlyModuleDiagnostics d = { 0 };
    KLY_EXPECT_EQ_INT(kly_module_parse_diagnostics(out, &d), 5);
    KLY_REQUIRE(d.len == 5);
    KLY_EXPECT(d.data[0].severity == KLY_DIAG_ERROR);
    KLY_EXPECT_STR(d.data[0].file, "/p/src/game/a.c");
    KLY_EXPECT_EQ_INT(d.data[0].line, 12);
    KLY_EXPECT_EQ_INT(d.data[0].column, 5);
    KLY_EXPECT_STR(d.data[0].message, "use of undeclared identifier 'x'");
    KLY_EXPECT_STR(d.data[1].file, "C:\\p\\src\\b.c");
    KLY_EXPECT(d.data[1].severity == KLY_DIAG_WARNING && d.data[1].line == 3 && d.data[1].column == 1);
    KLY_EXPECT_STR(d.data[1].message, "unused variable 'y' [-Wunused-variable]");
    KLY_EXPECT(d.data[2].severity == KLY_DIAG_NOTE && d.data[2].line == 7 && d.data[2].column == 0);
    KLY_EXPECT_STR(d.data[3].file, "");
    KLY_EXPECT_STR(d.data[3].message, "undefined symbol: missing_fn");
    KLY_EXPECT(d.data[4].severity == KLY_DIAG_ERROR && d.data[4].line == 0);
    kly_module_diagnostics_free(&d);
}

/* ---- toolchain lookup and the project build ---- */

KLY_TEST(module_toolchain_lookup_and_project_build) {
    char buf[1024];
    const char *zig = getenv("ZIG");
    if (zig && *zig) {
        KLY_EXPECT(kly_module_find_zig(buf, sizeof buf));
        KLY_EXPECT_STR(buf, zig);
    }
    char exe[1024];
    KLY_EXPECT(kly_module_self_exe(exe, sizeof exe));
    KLY_EXPECT(kly_fs_exists(exe));
    /* a project: src/<name>/ sources sorted, headers apart, .klyto/bin */
    char proj[1024];
    snprintf(proj, sizeof proj, "%s/modproj", kly_test_tmpdir());
    char p[1200];
    snprintf(p, sizeof p, "%s/src/game", proj);
    KLY_REQUIRE(kly_fs_mkdirs(p));
    const char *files[] = { "b.c", "a.c", "a.h", "notes.txt" };
    for (uint32_t i = 0; i < 4; i++) {
        snprintf(p, sizeof p, "%s/src/game/%s", proj, files[i]);
        KLY_REQUIRE(kly_fs_write(p, "\n", 1));
    }
    KlyProjectModuleBuild b;
    KLY_REQUIRE(kly_module_project_build_init(&b, proj, "game", "/opt/zig", "/opt/include"));
    KLY_EXPECT_EQ_INT(b.desc.source_count, 2);
    KLY_EXPECT(strstr(b.desc.sources[0], "src/game/a.c") && strstr(b.desc.sources[1], "src/game/b.c"));
    KLY_EXPECT_EQ_INT(b.headers.len, 1);
    KLY_EXPECT_STR(b.desc.compiler_path, "/opt/zig");
    KLY_EXPECT_EQ_INT(b.desc.include_dir_count, 2);
    KLY_EXPECT_STR(b.desc.include_dirs[1], "/opt/include");
    KLY_EXPECT(strstr(b.desc.out_dir, "modproj/.klyto/bin") != NULL);
    KLY_EXPECT(b.desc.debug);
    kly_module_project_build_free(&b);
    /* no sources */
    KLY_EXPECT(!kly_module_project_build_init(&b, proj, "other", "/opt/zig", "/opt/include"));
    kly_module_project_build_free(&b);
}
