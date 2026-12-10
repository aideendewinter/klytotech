/* Building a game (kly/gamebuild.h): the example (examples/jac) built for
 * this system runs cooked in its own player, with no compiler, slangc or
 * source tree, and replays a session recorded on the source project tick
 * for tick (the same digests); built for the other target, the folder holds
 * that target's executables; the player refuses a damaged build. The
 * build's players and licences come from build.zig (--players=,
 * --licenses=). */
#include "runtime_fixtures.h"
#include "kly/char_build.h"
#include "kly/gamebuild.h"
#include "kly/kdl.h"
#include "kly/module.h"

#include <stdlib.h>

/* ---- helpers ---- */

static void set_env(const char *name, const char *value) {
#if defined(_WIN32)
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

static char *dup_env(const char *name) {
    const char *v = getenv(name);
    return v ? kly_strdup(v) : NULL;
}

/* Hides every toolchain the way a player's machine lacks them: $ZIG,
 * $KLY_SLANGC, $KLY_INCLUDE_DIR unset, and PATH without any folder that
 * holds zig or slangc. restore() puts them back. */
typedef struct HiddenTools {
    char *zig, *slangc, *include, *path;
} HiddenTools;

static HiddenTools hide_tools(void) {
    HiddenTools h = { dup_env("ZIG"), dup_env("KLY_SLANGC"), dup_env("KLY_INCLUDE_DIR"), dup_env("PATH") };
    set_env("ZIG", NULL);
    set_env("KLY_SLANGC", NULL);
    set_env("KLY_INCLUDE_DIR", NULL);
#if defined(_WIN32)
    const char sep = ';';
    const char *names[] = { "zig.exe", "slangc.exe" };
#else
    const char sep = ':';
    const char *names[] = { "zig", "slangc" };
#endif
    KlyStrBuf path = { 0 };
    for (const char *s = h.path ? h.path : ""; *s;) {
        const char *e = strchr(s, sep);
        size_t n = e ? (size_t)(e - s) : strlen(s);
        char dir[1024];
        snprintf(dir, sizeof dir, "%.*s", (int)n, s);
        bool tool = false;
        for (int i = 0; i < 2 && n; i++) {
            char f[1100];
            snprintf(f, sizeof f, "%s/%s", dir, names[i]);
            tool |= kly_fs_exists(f);
        }
        if (n && !tool) {
            if (path.len) kly_sb_append_char(&path, sep);
            kly_sb_append_c(&path, dir);
        }
        s = e ? e + 1 : s + n;
    }
    set_env("PATH", path.len ? kly_sb_cstr(&path) : "/nonexistent");
    kly_sb_free(&path);
    return h;
}

static void restore_tools(HiddenTools *h) {
    set_env("ZIG", h->zig);
    set_env("KLY_SLANGC", h->slangc);
    set_env("KLY_INCLUDE_DIR", h->include);
    set_env("PATH", h->path);
    kly_free(h->zig);
    kly_free(h->slangc);
    kly_free(h->include);
    kly_free(h->path);
}

/* The engine headers of this checkout, for the game modules. */
static void use_engine_headers(void) {
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    KlyStr root = kly_path_dirname(tests);
    char inc[700];
    snprintf(inc, sizeof inc, "%.*s%sinclude", (int)root.len, root.ptr, root.len ? "/" : "");
    set_env("KLY_INCLUDE_DIR", inc);
}

/* zig for the game modules, and the players and licences build.zig passes
 * (tools/sanitize.sh builds no players: the build cases skip there). */
static bool have_zig(void) {
    const char *z = getenv("ZIG"), *p = getenv("KLY_PLAYERS_DIR"), *l = getenv("KLY_LICENSES_DIR");
    return z && *z && kly_fs_exists(z) && p && *p && l && *l;
}

/* Runs the built game with its arguments; output in out. */
static int run_game(const char *exe, const char *const *args, uint32_t n, KlyStrBuf *out) {
    const char *argv[16] = { exe };
    for (uint32_t i = 0; i < n && i < 14; i++) argv[i + 1] = args[i];
    argv[n + 1] = NULL;
    int code = -1;
    KLY_CHECK(kly_module_run_process(argv, out, &code));
    return code;
}

/* Files under dir (relative paths) whose extension is a source's. */
static uint32_t count_sources(const char *dir, const char *rel) {
    static const char *const exts[] = { "c", "h", "kgraph", "slang", "cpp" };
    KlyStrBuf full = { 0 };
    kly_path_join(&full, dir, rel);
    KlyPathList names = { 0 };
    uint32_t n = 0;
    if (kly_fs_list(kly_sb_cstr(&full), &names)) {
        kly_vec_foreach(char *, f, &names) {
            KlyStrBuf p = { 0 }, r = { 0 };
            kly_path_join(&p, kly_sb_cstr(&full), *f);
            if (rel[0]) kly_path_join(&r, rel, *f);
            else kly_sb_append_c(&r, *f);
            if (kly_fs_is_dir(kly_sb_cstr(&p))) {
                n += count_sources(dir, kly_sb_cstr(&r));
            } else {
                for (uint32_t i = 0; i < KLY_ARRAY_COUNT(exts); i++)
                    if (kly_str_eq_c(kly_path_extension(kly_str(*f)), exts[i])) {
                        fprintf(stderr, "    a source file in the build: %s\n", kly_sb_cstr(&r));
                        n++;
                    }
            }
            kly_sb_free(&p);
            kly_sb_free(&r);
        }
    }
    kly_fs_list_free(&names);
    kly_sb_free(&full);
    return n;
}

static bool file_starts(const char *path, const void *magic, size_t n) {
    size_t size = 0;
    char *d = kly_fs_read(path, &size);
    bool ok = d && size >= n && memcmp(d, magic, n) == 0;
    kly_free(d);
    return ok;
}

/* A PE image: "MZ", then "PE\0\0" at e_lfanew, machine x86-64. */
static bool is_pe_x64(const char *path) {
    size_t size = 0;
    uint8_t *d = (uint8_t *)kly_fs_read(path, &size);
    bool ok = false;
    if (d && size > 0x40 && d[0] == 'M' && d[1] == 'Z') {
        uint32_t off = (uint32_t)d[0x3c] | (uint32_t)d[0x3d] << 8 | (uint32_t)d[0x3e] << 16 | (uint32_t)d[0x3f] << 24;
        ok = off + 6 <= size && memcmp(d + off, "PE\0\0", 4) == 0 && d[off + 4] == 0x64 && d[off + 5] == 0x86;
    }
    kly_free(d);
    return ok;
}

/* An ELF64 x86-64 file. */
static bool is_elf_x64(const char *path) {
    size_t size = 0;
    uint8_t *d = (uint8_t *)kly_fs_read(path, &size);
    bool ok = d && size > 20 && memcmp(d, "\x7f" "ELF", 4) == 0 && d[4] == 2 && d[18] == 62;
    kly_free(d);
    return ok;
}

static void build_log_on_failure(const KlyGameBuildResult *r) {
    if (!r->ok) fprintf(stderr, "    build log:\n%s\n", kly_sb_cstr(&r->log));
}

static bool game_file(const KlyGameBuildResult *r, const char *rel) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, kly_sb_cstr(&r->game_dir), rel);
    bool ok = kly_fs_exists(kly_sb_cstr(&p));
    if (!ok) fprintf(stderr, "    missing from the build: %s\n", rel);
    kly_sb_free(&p);
    return ok;
}

static bool game_has(const KlyGameBuildResult *r, const char *rel) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, kly_sb_cstr(&r->game_dir), rel);
    bool ok = kly_fs_exists(kly_sb_cstr(&p));
    kly_sb_free(&p);
    return ok;
}

/* The licences' index lists the mingw-w64 notice. */
static bool readme_names_mingw(const KlyGameBuildResult *r) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, kly_sb_cstr(&r->game_dir), "licenses/third-party/README.txt");
    char *text = kly_fs_read(kly_sb_cstr(&p), NULL);
    bool named = text && strstr(text, "mingw-w64.txt") != NULL;
    kly_free(text);
    kly_sb_free(&p);
    return named;
}

/* ---- tests ---- */

KLY_TEST(gamebuild_names_targets_and_titles) {
    KlyStrBuf s = { 0 };
    kly_game_build_name("Jac's First Session", &s);
    KLY_EXPECT_STR(kly_sb_cstr(&s), "Jacs-First-Session");
    kly_sb_clear(&s);
    kly_game_build_name("  ../..:*?  ", &s);
    KLY_EXPECT_STR(kly_sb_cstr(&s), "Game");
    kly_sb_clear(&s);
    kly_game_build_name(".hidden v1.2.", &s);
    KLY_EXPECT_STR(kly_sb_cstr(&s), "hidden-v1.2");
    kly_sb_free(&s);
    KlyBuildTarget t;
    KLY_EXPECT(kly_build_target_parse("windows", &t) && t == KLY_BUILD_WINDOWS_X64);
    KLY_EXPECT(kly_build_target_parse("x86_64-linux", &t) && t == KLY_BUILD_LINUX_X64);
    KLY_EXPECT(kly_build_target_parse("Windows x86_64", &t) && t == KLY_BUILD_WINDOWS_X64);
    KLY_EXPECT(!kly_build_target_parse("macos", &t));
    KLY_EXPECT_STR(kly_build_target_lib_ext(KLY_BUILD_WINDOWS_X64), ".dll");
    for (uint32_t i = 0; getenv("KLY_PLAYERS_DIR") && i < KLY_BUILD_TARGET_COUNT; i++) {
        KlyStrBuf p = { 0 };
        KLY_EXPECT(kly_game_build_find_player((KlyBuildTarget)i, &p)); /* build.zig's --players= */
        kly_sb_free(&p);
    }
}

#define SESSION_TICKS 300

/* The source project, its modules built with zig (as the editor's Play
 * and `klyto-player --modules` run it): a session with input recorded, and
 * the digest after a run without input. */
static void source_session(const char *root, const char *rec, uint64_t *idle_digest) {
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .assets = true, .cook_assets = true, .build_modules = true });
    KLY_REQUIRE(rt != NULL);
    KLY_REQUIRE(kly_runtime_module(rt, KLY_SCRIPTS_MODULE) != 0);
    KLY_REQUIRE(kly_runtime_new_game(rt));
    KLY_REQUIRE(kly_runtime_record_start(rt, rec, KLY_DIGEST_ALL));
    for (int t = 0; t < SESSION_TICKS; ++t) {
        if (t == 30) rf_key(rt, KLY_KEY_W, true);
        if (t == 120) rf_key(rt, KLY_KEY_D, true);
        if (t == 200) rf_key(rt, KLY_KEY_W, false);
        kly_runtime_tick(rt);
    }
    KLY_EXPECT(kly_runtime_record_stop(rt));
    kly_runtime_destroy(rt);

    rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "", .assets = true,
                                               .cook_assets = true, .build_modules = true });
    KLY_REQUIRE(rt != NULL);
    KLY_REQUIRE(kly_runtime_new_game(rt));
    kly_runtime_run_ticks(rt, 120);
    KlyStateDigest d = { 0 };
    kly_runtime_digest(rt, KLY_DIGEST_PORTABLE, &d);
    *idle_digest = d.hash;
    kly_digest_free(&d);
    kly_runtime_destroy(rt);
}

KLY_TEST_SLOW(gamebuild_example_runs_cooked_without_toolchain_and_replays_the_source) {
    if (!have_zig()) {
        fprintf(stderr, "    skip: no zig (ZIG) or no players (--players=, --licenses=)\n");
        return;
    }
    use_engine_headers();
    char root[512], out[600], rec[700];
    rf_copy_example(rf_dir("gb-jac", root, sizeof root));
    /* the game's default settings ship; the developer's own don't */
    rf_write(root, KLY_SETTINGS_DEFAULT_FILE, "settings preset=\"medium\"\n");
    rf_write(root, "settings.user", "settings preset=\"ultra\"\n");
    snprintf(out, sizeof out, "%s/builds", root); /* inside the project: never copied into the build */
    KlyGameBuildResult r;
    bool ok = kly_game_build(&(KlyGameBuildDesc){ .project = root, .output_dir = out, .target = kly_build_target_host(),
                                                  .config = KLY_BUILD_RELEASE, .zip = true, .workers = 2 },
                             &r);
    build_log_on_failure(&r);
    KLY_REQUIRE(ok);
    KLY_EXPECT_EQ_INT(r.errors, 0);
    /* the layout */
    char exe_rel[64];
    snprintf(exe_rel, sizeof exe_rel, "Jacs-First-Session%s", kly_build_target_exe_ext(kly_build_target_host()));
    KLY_EXPECT(strstr(kly_sb_cstr(&r.executable), exe_rel) != NULL);
    KLY_EXPECT(game_file(&r, exe_rel));
    KLY_EXPECT(game_file(&r, "data/build.kdl"));
    KLY_EXPECT(game_file(&r, "data/assets.kidx"));
    KLY_EXPECT(game_file(&r, "data/project.kproj"));
    KLY_EXPECT(game_file(&r, "data/input.kdl"));
    KLY_EXPECT(game_file(&r, "data/ui/hud.kui"));
    KLY_EXPECT(game_file(&r, "data/assets/cutscenes/intro.ktimeline"));
    KLY_EXPECT(game_file(&r, "data/cooked/character/humanoid.kcbase"));
    char mod_rel[64];
    snprintf(mod_rel, sizeof mod_rel, "modules/scripts%s", kly_build_target_lib_ext(kly_build_target_host()));
    KLY_EXPECT(game_file(&r, mod_rel));
    KLY_EXPECT(game_file(&r, "licenses/LICENSE"));
    KLY_EXPECT(game_file(&r, "licenses/LINKING-EXCEPTION"));
    KLY_EXPECT(game_file(&r, "licenses/third-party/README.txt"));
    KLY_EXPECT(game_file(&r, "licenses/third-party/sdl.txt"));
    KLY_EXPECT(game_file(&r, "licenses/project/CREDITS.md"));
    /* the acknowledgement FreeType's licence asks for, added to the game's
     * copy of the credits (the project's own file stays as it was) */
    uint32_t ncredits = 0;
    const char *const *credit = kly_engine_credit_lines(&ncredits);
    KLY_REQUIRE(ncredits >= 1);
    KlyStrBuf cp = { 0 };
    kly_path_join(&cp, kly_sb_cstr(&r.game_dir), "licenses/project/CREDITS.md");
    char *shipped = kly_fs_read(kly_sb_cstr(&cp), NULL);
    char *own = rf_read_rel(root, "CREDITS.md", NULL);
    KLY_EXPECT(shipped && strstr(shipped, "KayKit") && strstr(shipped, "The FreeType Project"));
    for (uint32_t i = 0; i < ncredits; i++) KLY_EXPECT(shipped && strstr(shipped, credit[i]));
    KLY_EXPECT(own && !strstr(own, "The FreeType Project"));
    kly_free(shipped);
    kly_free(own);
    kly_sb_free(&cp);
    /* notices of what the player includes beyond its dependencies' licence files */
    KLY_EXPECT(game_file(&r, "licenses/third-party/freetype.txt"));
    KLY_EXPECT(game_file(&r, "licenses/third-party/freetype-FTL.txt"));
    KLY_EXPECT(game_file(&r, "licenses/third-party/msdfgen.txt"));
    /* the mingw-w64 runtime is in Windows games only: its notice and index line too */
    bool windows = kly_build_target_host() == KLY_BUILD_WINDOWS_X64;
    KLY_EXPECT(game_has(&r, "licenses/third-party/mingw-w64.txt") == windows);
    KLY_EXPECT(readme_names_mingw(&r) == windows);
    KLY_EXPECT(game_file(&r, "data/" KLY_SETTINGS_DEFAULT_FILE));
    KLY_EXPECT(!game_file(&r, "data/settings.user"));
    KLY_EXPECT_EQ_INT(count_sources(kly_sb_cstr(&r.game_dir), ""), 0);
    KLY_EXPECT(r.zip_path.len && file_starts(kly_sb_cstr(&r.zip_path), "PK\x03\x04", 4));
    KLY_EXPECT(kly_game_build_is_cooked(kly_sb_cstr(&r.game_dir)) == false);
    KlyStrBuf data = { 0 }, why = { 0 };
    kly_path_join(&data, kly_sb_cstr(&r.game_dir), "data");
    KLY_EXPECT(kly_game_build_check(kly_sb_cstr(&data), &why));

    /* the source project: a recorded session, an idle digest */
    snprintf(rec, sizeof rec, "%s/../gb-session.krec", root);
    uint64_t source_digest = 0;
    source_session(root, rec, &source_digest);

    /* the built game, with no toolchain anywhere: replays the session tick
     * for tick and ends an idle run on the same digest */
    HiddenTools h = hide_tools();
    KlyStrBuf o = { 0 };
    const char *replay[] = { "--headless", "--replay", rec, "--verify" };
    int code = run_game(kly_sb_cstr(&r.executable), replay, 4, &o);
    if (code != 0 || !strstr(kly_sb_cstr(&o), "replay verified")) fprintf(stderr, "    replay output:\n%s\n", kly_sb_cstr(&o));
    KLY_EXPECT_EQ_INT(code, 0);
    KLY_EXPECT(strstr(kly_sb_cstr(&o), "replay verified: 300 ticks") != NULL);
    kly_sb_clear(&o);
    const char *idle[] = { "--headless", "--ticks", "120", "--digest", "--quiet" };
    code = run_game(kly_sb_cstr(&r.executable), idle, 5, &o);
    char want[64];
    snprintf(want, sizeof want, "digest 120 %016llx", (unsigned long long)source_digest);
    if (!strstr(kly_sb_cstr(&o), want)) fprintf(stderr, "    want \"%s\", got:\n%s\n", want, kly_sb_cstr(&o));
    KLY_EXPECT_EQ_INT(code, 0);
    KLY_EXPECT(strstr(kly_sb_cstr(&o), want) != NULL);
    /* run from elsewhere with the data folder named: the same */
    kly_sb_clear(&o);
    const char *named[] = { kly_sb_cstr(&data), "--headless", "--ticks", "120", "--digest", "--quiet" };
    code = run_game(kly_sb_cstr(&r.executable), named, 6, &o);
    KLY_EXPECT_EQ_INT(code, 0);
    KLY_EXPECT(strstr(kly_sb_cstr(&o), want) != NULL);

    /* a damaged build: refused with a message, no crash */
    KlyStrBuf mod = { 0 }, moved = { 0 };
    kly_path_join(&mod, kly_sb_cstr(&r.game_dir), mod_rel);
    kly_sb_appendf(&moved, "%s.away", kly_sb_cstr(&mod));
    KLY_REQUIRE(kly_fs_rename(kly_sb_cstr(&mod), kly_sb_cstr(&moved)));
    kly_sb_clear(&why);
    KLY_EXPECT(!kly_game_build_check(kly_sb_cstr(&data), &why));
    KLY_EXPECT(strstr(kly_sb_cstr(&why), "code is missing") != NULL);
    kly_sb_clear(&o);
    const char *headless[] = { "--headless", "--ticks", "1" };
    code = run_game(kly_sb_cstr(&r.executable), headless, 3, &o);
    KLY_EXPECT_EQ_INT(code, KLY_PLAYER_EXIT_BROKEN_BUILD); /* not 2, a replay's divergence */
    KLY_EXPECT(strstr(kly_sb_cstr(&o), "code is missing") != NULL);
    KLY_REQUIRE(kly_fs_rename(kly_sb_cstr(&moved), kly_sb_cstr(&mod)));
    restore_tools(&h);

    /* a second build replaces the first; a folder that isn't a build is
     * never replaced */
    KlyGameBuildResult r2;
    KLY_EXPECT(kly_game_build(&(KlyGameBuildDesc){ .project = root, .output_dir = out, .target = kly_build_target_host(),
                                                   .workers = 2 },
                              &r2));
    build_log_on_failure(&r2);
    KLY_EXPECT(kly_fs_exists(kly_sb_cstr(&r2.executable)));
    KLY_EXPECT(kly_fs_remove_tree(kly_sb_cstr(&r2.game_dir)));
    rf_write(kly_sb_cstr(&r2.game_dir), "mine.txt", "not a build");
    kly_game_build_result_free(&r2);
    KLY_EXPECT(!kly_game_build(&(KlyGameBuildDesc){ .project = root, .output_dir = out, .target = kly_build_target_host(),
                                                    .workers = 2 },
                               &r2));
    KLY_EXPECT(strstr(kly_sb_cstr(&r2.log), "is not a game build") != NULL);
    KlyStrBuf mine = { 0 };
    kly_path_join(&mine, kly_sb_cstr(&r2.game_dir), "mine.txt");
    KLY_EXPECT(kly_fs_exists(kly_sb_cstr(&mine)));
    kly_sb_free(&mine);
    kly_game_build_result_free(&r2);

    kly_sb_free(&o);
    kly_sb_free(&mod);
    kly_sb_free(&moved);
    kly_sb_free(&data);
    kly_sb_free(&why);
    kly_game_build_result_free(&r);
}

/* The project's own character parts compile in the build itself (the
 * step kly/char_build.h registers, as klyto-build and the editor's
 * --build-game do), through the editor's code: a part source added to the
 * example ships compiled with its licence, without the editor or
 * klyto-charbase having run; a build with nothing changed compiles
 * nothing; a source that doesn't compile fails the build, naming it. */
KLY_TEST_SLOW(gamebuild_compiles_the_projects_own_character_parts) {
    if (!have_zig()) {
        fprintf(stderr, "    skip: no zig (ZIG) or no players (--players=, --licenses=)\n");
        return;
    }
    if (!test_char_base_prebuilt()) return;
    use_engine_headers();
    char root[512], out[600], src[600];
    rf_copy_example(rf_dir("gb-own-parts", root, sizeof root));
    {
        KlyStr tests = kly_path_dirname(kly_str(__FILE__));
        KlyStr repo = kly_path_dirname(tests);
        snprintf(src, sizeof src, "%.*s%sassets/character/parts/horns", (int)repo.len, repo.ptr, repo.len ? "/" : "");
    }
    RfNameList files = { 0 };
    rf_list_files(src, "", &files);
    KLY_REQUIRE(files.len >= 2);
    kly_vec_foreach(char *, f, &files) {
        size_t n = 0;
        char *d = rf_read_rel(src, *f, &n);
        KLY_REQUIRE(d);
        char rel[300];
        snprintf(rel, sizeof rel, "assets/characters/parts/horns/%s", *f);
        rf_write_n(root, rel, d, n);
        kly_free(d);
    }
    rf_free_list(&files);
    size_t kn = 0;
    char *kpart = rf_read_rel(root, "assets/characters/parts/horns/part.kpart", &kn);
    KLY_REQUIRE(kpart);
    KlyStrBuf text = { 0 };
    kly_sb_append(&text, (KlyStr){ kpart, kn });
    kly_sb_append_c(&text, "licence \"CC0 1.0\" author=\"Build Test\"\n");
    rf_write(root, "assets/characters/parts/horns/part.kpart", kly_sb_cstr(&text));
    kly_char_build_register_game_build_step();
    snprintf(out, sizeof out, "%s/builds", root);
    const KlyGameBuildDesc desc = { .project = root, .output_dir = out, .target = kly_build_target_host(),
                                    .config = KLY_BUILD_RELEASE, .workers = 2 };
    KlyGameBuildResult r;
    bool ok = kly_game_build(&desc, &r);
    build_log_on_failure(&r);
    KLY_EXPECT(ok);
    KLY_EXPECT(strstr(kly_sb_cstr(&r.log), "1 character part and wear source(s) compiled") != NULL);
    KLY_EXPECT(game_file(&r, "data/cooked/character/project/parts/horns.kpb"));
    /* the compile record stays with the project: it names source paths */
    {
        char rec[800];
        snprintf(rec, sizeof rec, "%s/.klyto/cooked/character/project/" KLY_CHAR_PROJECT_STATE_FILE, root);
        KLY_EXPECT(kly_fs_exists(rec));
    }
    KLY_EXPECT(!game_has(&r, "data/cooked/character/project/" KLY_CHAR_PROJECT_STATE_FILE));
    KLY_EXPECT(game_file(&r, "licenses/project/character-items.txt"));
    KlyStrBuf p = { 0 };
    kly_path_join(&p, kly_sb_cstr(&r.game_dir), "licenses/project/character-items.txt");
    char *lic = kly_fs_read(kly_sb_cstr(&p), NULL);
    KLY_EXPECT(lic && strstr(lic, "Horns (part): horns") && strstr(lic, "Build Test"));
    kly_free(lic);
    /* the same bytes as the project's own compile (what the editor reads) */
    size_t na = 0, nb = 0;
    char *own = rf_read_rel(root, ".klyto/cooked/character/project/parts/horns.kpb", &na);
    kly_sb_clear(&p);
    kly_path_join(&p, kly_sb_cstr(&r.game_dir), "data/cooked/character/project/parts/horns.kpb");
    char *shipped = kly_fs_read(kly_sb_cstr(&p), &nb);
    KLY_EXPECT(own && shipped && na == nb && !memcmp(own, shipped, na));
    kly_free(own);
    kly_free(shipped);
    kly_game_build_result_free(&r);
    /* nothing changed: nothing compiles (and still no record shipped) */
    ok = kly_game_build(&desc, &r);
    KLY_EXPECT(ok);
    KLY_EXPECT(!game_has(&r, "data/cooked/character/project/" KLY_CHAR_PROJECT_STATE_FILE));
    KLY_EXPECT(strstr(kly_sb_cstr(&r.log), "source(s) compiled") == NULL);
    kly_game_build_result_free(&r);
    /* broken: the build fails, naming the source and why */
    kly_sb_append_c(&text, "wings 2\n");
    rf_write(root, "assets/characters/parts/horns/part.kpart", kly_sb_cstr(&text));
    ok = kly_game_build(&desc, &r);
    KLY_EXPECT(!ok && r.errors > 0);
    KLY_EXPECT(strstr(kly_sb_cstr(&r.log), "error: assets/characters/parts/horns/part.kpart:") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&r.log), "unknown node") != NULL);
    kly_game_build_result_free(&r);
    kly_game_build_set_sources_step(NULL, NULL);
    kly_sb_free(&p);
    kly_sb_free(&text);
    kly_free(kpart);
}

KLY_TEST_SLOW(gamebuild_example_cross_builds_for_the_other_target) {
    if (!have_zig()) {
        fprintf(stderr, "    skip: no zig (ZIG) or no players (--players=, --licenses=)\n");
        return;
    }
    use_engine_headers();
    KlyBuildTarget other = kly_build_target_host() == KLY_BUILD_LINUX_X64 ? KLY_BUILD_WINDOWS_X64 : KLY_BUILD_LINUX_X64;
    char root[512], out[600];
    rf_copy_example(rf_dir("gb-jac-cross", root, sizeof root));
    snprintf(out, sizeof out, "%s/../gb-cross-out", root);
    KlyGameBuildResult r;
    bool ok = kly_game_build(&(KlyGameBuildDesc){ .project = root, .output_dir = out, .target = other,
                                                  .config = KLY_BUILD_DEBUG, .workers = 2 },
                             &r);
    build_log_on_failure(&r);
    KLY_REQUIRE(ok);
    char mod_rel[64];
    snprintf(mod_rel, sizeof mod_rel, "modules/scripts%s", kly_build_target_lib_ext(other));
    KLY_EXPECT(game_file(&r, mod_rel));
    KlyStrBuf mod = { 0 }, data = { 0 }, why = { 0 };
    kly_path_join(&mod, kly_sb_cstr(&r.game_dir), mod_rel);
    if (other == KLY_BUILD_WINDOWS_X64) {
        KLY_EXPECT(kly_str_eq_c(kly_path_extension(kly_sb_str(&r.executable)), "exe"));
        KLY_EXPECT(is_pe_x64(kly_sb_cstr(&r.executable)));
        KLY_EXPECT(is_pe_x64(kly_sb_cstr(&mod)));
    } else {
        KLY_EXPECT(is_elf_x64(kly_sb_cstr(&r.executable)));
        KLY_EXPECT(is_elf_x64(kly_sb_cstr(&mod)));
    }
    KLY_EXPECT_EQ_INT(count_sources(kly_sb_cstr(&r.game_dir), ""), 0);
    /* Windows builds link its runtime; Linux builds don't */
    KLY_EXPECT(game_has(&r, "licenses/third-party/mingw-w64.txt") == (other == KLY_BUILD_WINDOWS_X64));
    KLY_EXPECT(readme_names_mingw(&r) == (other == KLY_BUILD_WINDOWS_X64));
    KLY_EXPECT(game_file(&r, "licenses/third-party/msdfgen.txt"));
    /* the manifest names the target; this system's player refuses it */
    kly_path_join(&data, kly_sb_cstr(&r.game_dir), "data");
    KlyKdlDoc d;
    kly_kdl_init(&d);
    KlyStrBuf manifest = { 0 };
    kly_path_join(&manifest, kly_sb_cstr(&data), "build.kdl");
    KLY_REQUIRE(kly_kdl_parse_file(&d, kly_sb_cstr(&manifest)));
    const KlyKdlNode *t = kly_kdl_child(&d.root, "target");
    KLY_EXPECT(t && strcmp(kly_kdl_as_str(kly_kdl_get_arg(t, 0), ""), kly_build_target_name(other)) == 0);
    KLY_EXPECT(t && strcmp(kly_kdl_as_str(kly_kdl_get_prop(t, "config"), ""), "debug") == 0);
    kly_kdl_free(&d);
    KLY_EXPECT(!kly_game_build_check(kly_sb_cstr(&data), &why));
    KLY_EXPECT(strstr(kly_sb_cstr(&why), "not for this system") != NULL);
    kly_sb_free(&manifest);
    kly_sb_free(&mod);
    kly_sb_free(&data);
    kly_sb_free(&why);
    kly_game_build_result_free(&r);
}
