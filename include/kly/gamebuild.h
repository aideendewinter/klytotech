/* Klytotech — building a game: a project cooked into a folder players run.
 *
 * kly_game_build turns a source project into a cooked build for a target
 * (Linux or Windows, x86_64, from either host): every asset cooked, shader
 * graphs and custom shift composites compiled to SPIR-V ahead of time, the
 * game modules (src/<name>/ and scripts/) compiled for the target with the
 * bundled zig, and the player executable copied in under the game's name:
 *
 *   <output>/<Game>-<version>-<target>/
 *     <Game>[.exe]              klyto-player for the target, renamed
 *     data/                     the cooked project
 *       build.kdl               manifest: game, target, configuration, modules
 *       project.kproj, input.kdl, links.klinks, worlds/, tilesets/, ui/ ...
 *                               and settings.default (the game's default
 *                               settings; never the developer's settings.user)
 *       assets/                 assets without an importer, as they are
 *                               (.kanim, .kspline, .ktimeline, .kfx), each
 *                               with its .kmeta (its GUID); imported assets
 *                               ship only cooked, without their .kmeta
 *       assets.kidx             the asset index (kly_assets_write_index)
 *       cooked/                 cooked files, the character base
 *       shaders/shift/          compiled custom shift composites
 *     modules/<name>.so|.dll    the game modules, prebuilt
 *     licenses/                 the engine's licence folder (GPL, linking
 *                               exception, third-party/ notices: each
 *                               library's licence, FreeType's FTL, msdfgen,
 *                               mingw-w64) and project/: the project's
 *                               top-level CREDITS*, LICENSE* and NOTICE* files
 *   <output>/<Game>-<version>-<target>.zip    (optional) the folder, zipped
 *
 * No source file (.c, .h, .kgraph, .slang) is copied. The player started
 * in that folder (no arguments) finds data/build.kdl next to itself and
 * runs the cooked build (KlyRuntimeDesc.cooked): no compiler, slangc,
 * source tree or cooking at launch, and the same simulation as the source
 * project (the same digests, replays verify across them).
 *
 * Players for each target: kly_game_build_find_player. An installed
 * editor ships prebuilt players for both targets
 * (<prefix>/players/<target>/klyto-player[.exe], `zig build players`);
 * game modules are the only code compiled per game.
 *
 * Configurations: release compiles the modules with -O2; debug with -O0,
 * debug info and UBSan in trap mode. Both use the same (release) player.
 *
 * Everything here runs on the calling thread and uses process-wide engine
 * state (the asset importers, shader-graph caches, a headless runtime): a
 * host with a game of its own (the editor) runs it in a child process
 * (`klyto-build`, or the editor's `--build-game`). */
#ifndef KLY_GAMEBUILD_H
#define KLY_GAMEBUILD_H

#include "base.h"
#include "log.h"
#include "mem.h"

KLY_EXTERN_C_BEGIN

/* Layout of a cooked build (relative to its game folder / data folder). */
#define KLY_GAME_BUILD_DATA_DIR "data"
#define KLY_GAME_BUILD_MODULE_DIR "modules"
#define KLY_GAME_BUILD_LICENSE_DIR "licenses"
#define KLY_GAME_BUILD_MANIFEST "build.kdl"      /* in data/ */
#define KLY_GAME_BUILD_ASSET_INDEX "assets.kidx" /* in data/ */
#define KLY_GAME_BUILD_COOKED_DIR "cooked"       /* in data/ */
#define KLY_GAME_BUILD_VERSION 1                 /* of build.kdl */

typedef enum KlyBuildTarget {
    KLY_BUILD_LINUX_X64,
    KLY_BUILD_WINDOWS_X64,
    KLY_BUILD_TARGET_COUNT,
} KlyBuildTarget;

/* The target this process runs on. */
KlyBuildTarget kly_build_target_host(void);
/* "x86_64-linux", "x86_64-windows" (folder names, build.kdl, --target). */
const char *kly_build_target_name(KlyBuildTarget t);
/* "Linux x86_64", "Windows x86_64". */
const char *kly_build_target_label(KlyBuildTarget t);
/* A name, a label or "linux" / "windows"; false if none matches. */
bool kly_build_target_parse(const char *s, KlyBuildTarget *out);
/* zig's target triple: "x86_64-linux-gnu.2.28" (the glibc floor the
 * players are built for, build.zig), "x86_64-windows-gnu". */
const char *kly_build_target_triple(KlyBuildTarget t);
const char *kly_build_target_exe_ext(KlyBuildTarget t);  /* "" / ".exe" */
const char *kly_build_target_lib_ext(KlyBuildTarget t);  /* ".so" / ".dll" */

typedef enum KlyBuildConfig {
    KLY_BUILD_RELEASE,
    KLY_BUILD_DEBUG,
} KlyBuildConfig;
const char *kly_build_config_name(KlyBuildConfig c); /* "release", "debug" */

typedef void (*KlyGameBuildLogFn)(void *user, KlyLogLevel level, const char *text);
/* fraction in [0, 1]; stage: "Cooking assets", ... */
typedef void (*KlyGameBuildProgressFn)(void *user, float fraction, const char *stage);

typedef struct KlyGameBuildDesc {
    const char *project;        /* source project folder */
    const char *output_dir;     /* the game folder (and zip) go in here; created */
    KlyBuildTarget target;
    KlyBuildConfig config;
    bool zip;
    /* NULL: looked up (kly_game_build_find_player, kly_module_find_zig,
     * kly_module_find_include, kly_game_build_find_licenses). */
    const char *player;
    const char *compiler;
    const char *engine_include;
    const char *licenses_dir;
    uint32_t workers;           /* cooking threads; 0 = cpu count - 1 */
    KlyGameBuildLogFn log;      /* every line of the build log (may be NULL) */
    KlyGameBuildProgressFn progress;
    void *user;
} KlyGameBuildDesc;

typedef struct KlyGameBuildResult {
    bool ok;
    uint32_t errors, warnings;
    KlyStrBuf game_dir;         /* <output>/<Game>-<version>-<target> */
    KlyStrBuf executable;       /* the game's executable in it */
    KlyStrBuf zip_path;         /* "" without a zip */
    KlyStrBuf log;              /* the whole log, compiler output included */
} KlyGameBuildResult;

/* Builds the game. A game folder left by an earlier build of the same
 * name is replaced; any other existing folder of that name is never
 * touched (the build fails). */
bool kly_game_build(const KlyGameBuildDesc *desc, KlyGameBuildResult *out);

/* A step between the asset cook and the game's data, with the cooked
 * asset database: the project's own character parts and wear compile
 * there from their sources (character/build/char_sources.h). The engine
 * library doesn't link the importer, so the tools that do register it:
 * klyto-build and the editor (its --build-game). The step sets *compiled
 * to the sources it compiled and appends a line to err for each source
 * that doesn't compile (or why none could); false fails the build. */
struct KlyAssetDb;
typedef bool (*KlyGameBuildSourcesFn)(void *user, const char *project, struct KlyAssetDb *db, uint32_t *compiled, KlyStrBuf *err);
/* Process-wide (NULL: none, as in a host without the importer). */
void kly_game_build_set_sources_step(KlyGameBuildSourcesFn fn, void *user);
void kly_game_build_result_free(KlyGameBuildResult *r);

/* The game's name for files: the project title with every character
 * outside [A-Za-z0-9 _.-] dropped, spaces collapsed to '-' ("Jac's First
 * Session" -> "Jacs-First-Session"); "Game" when nothing is left. */
void kly_game_build_name(const char *title, KlyStrBuf *out);

/* The player executable for a target:
 *   $KLY_PLAYERS_DIR/<target>/klyto-player[.exe],
 *   else <exe dir>/../players/<target>/klyto-player[.exe] (an install),
 *   else, for the host target, klyto-player[.exe] next to this executable
 *   (a development build: zig-out/bin).
 * Appended to out; false when there is none. */
bool kly_game_build_find_player(KlyBuildTarget t, KlyStrBuf *out);
/* The engine's licence folder: $KLY_LICENSES_DIR, else
 * <exe dir>/../share/klytotech/licenses. */
bool kly_game_build_find_licenses(KlyStrBuf *out);

/* ---- the player's side ---- */

/* A cooked build's data folder next to this executable (<exe dir>/data
 * holding build.kdl); appended to out. */
bool kly_game_build_find_data(KlyStrBuf *out);
/* Whether data_dir is a cooked build's data folder (has build.kdl). */
bool kly_game_build_is_cooked(const char *data_dir);
/* Checks a cooked build before running it: the manifest is one this
 * engine reads and is for this platform, and the asset index, every
 * cooked file it names and every module the manifest lists are there.
 * False with a message for players in why. */
bool kly_game_build_check(const char *data_dir, KlyStrBuf *why);

/* The klyto-build command line (apps/gamebuild/main.c; also the editor's
 * `--build-game`):
 *   klyto-build PROJECT [-o DIR] [--target linux|windows] [--debug]
 *               [--zip] [--player FILE] [--workers N] [--log FILE]
 *               [--progress] [--quiet]
 * With --progress, "@progress <fraction> <stage>" lines go to stdout and
 * the --log file; the log ends with "@result ok <exe>" (and "@zip <path>")
 * or "@result failed <errors>". Returns 0 when the build succeeded. */
int kly_game_build_main(int argc, char **argv);

KLY_EXTERN_C_END

#endif
