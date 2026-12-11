# Engineering conventions

How code in this repository is organised and written. `docs/design.md` is
the specification; this file is about the code.

## Layout

| Path | Contents |
| --- | --- |
| `include/kly/<module>.h` | Public C API. One header per module, documented at the top. |
| `engine/<module>/` | Implementation. `module.zig` lists sources and test suites. |
| `engine/<module>/*_internal.h` | Private structures shared by that module's `.c` files only. |
| `tests/test_<suite>.c` | Test suites, one executable each. |
| `third_party/` | Vendored dependencies we patch or wrap (fetched ones go in `build.zig.zon`). |
| `tools/` | Developer scripts. |

Adding a module: create `engine/<name>/module.zig` (see `engine/ecs/module.zig`)
and add one `@import` line to the `modules` tuple in `build.zig`.

Module dependency order (a module may only include headers of modules to its left):

`core → procgen → celestial → ecs → graph → world → stream / tiles / terrain / water / save / agents / settings → physics → platform / assets / audio → rhi → render → anim → character / portal / shift → camera → timeline → ui → text → module / charui → shadergraph → runtime → editor`

(`procgen` depends on core only: deterministic generators of textures and meshes that terrain and asset cooking use; `celestial` depends on core only too: calendars, suns, moons, stars and tides as functions of time, which render draws and runtime and scripts query; `water` (wind, ocean waves, water volumes, buoyancy math) sits beside terrain and, like it, keeps its drawing in a header of its own (`water_render.h`) the RHI side includes; `graph` depends on core only, so animation can compile its `animation` graph type; `shadergraph` sits after `module`, whose process runner starts slangc.)

## C style

- C17, compiled with `-Wall -Wextra -Wshadow -Werror`. No VLAs, no GNU extensions
  in headers (`typeof`, statement expressions). `_Thread_local` and `_Atomic` are fine.
- Public names: `kly_<module>_<verb>` for functions, `Kly<Name>` for types,
  `KLY_<NAME>` for macros and enum constants. Internal (file-static) names are
  unprefixed; cross-file internals inside a module use `<module>_` (e.g. `ecs_record`).
- Four-space indent, 100–110 columns, `.clang-format` at the root.
- Allocate through `kly_alloc` / `kly_free` (tests check for leaks per test).
  Use `KlyArena` for per-frame or per-load scratch.
- Containers: `KlyVec(T)` (declare a typedef when a vector type crosses
  function boundaries: anonymous struct types are not compatible), `KlyMap`
  (u64 → u64, insertion-ordered).
- Errors: return `bool` / NULL and log with `kly_log_*`; reserve `kly_panic` for
  broken invariants. `KLY_CHECK` stays on in release builds, `KLY_ASSERT` doesn't.
- Comments explain *why*. Every public header starts with a short block on what
  the module is for and its key rules.

## Coordinate conventions

- Right-handed, metres, +Y up, -Z forward, +X right. An entity's forward is
  its -Z axis: `kly_quat_look_rotation` builds rotations whose -Z points
  along forward, and cameras, the player controller and game code turning
  an entity to face its movement all use it.
- glTF assets face +Z and are imported as authored (no rotation is
  applied); place or turn such entities in the scene (a model at identity
  rotation faces +Z of the world).
- Characters from the creator are generated and baked in glTF's frame
  (facing +Z, their left +X), and turned once when they enter the
  animation system: the skeleton's Root joint carries a 180-degree yaw
  (`kly_char_facing`, `include/kly/char_anim.h`) while the inverse binds
  stay those of the +Z bind pose, so the skinned body, clothing, hair,
  accessories and morphs face -Z of their entity. Bones below Root work in
  the character's own frame (+X its left, +Z its front), and
  `kly_char_retarget_clip` maps clips of +Z-facing sources into it.
- A first-person view (a view whose focus entity carries the eye) does not
  draw that entity's skinned body by default, so the camera never looks
  out from inside the head (`runtime_anim.c`, `carries_eye`).
  `kly_runtime_view_set_body` selects, per view, a headless body (the head
  and what rides on it removed) and/or a shadow-only whole body.
- Character skeletons keep identity rest orientations below Root unless a
  character asks for bone-aligned rests (`KlyCharacter.aligned_rest`,
  `KLY_CHAR_REST_BONE_ALIGNED`: +Y along the bone, +Z its front, mirrored
  rolls); the -Z facing through Root is the same in both. Character clips
  (the creator's poses, everything `kly_char_retarget_clip` writes for a
  character skeleton) are keyed in the identity frame and carry
  `KLY_CLIP_IDENTITY_REST`, so they play on either rest and on every body;
  binding converts them where the rig's rests differ.

## Determinism (non-negotiable for simulation code)

- Never read the wall clock (`kly_time_ns`) to make a simulation decision.
- Never iterate anything keyed by pointer value. `KlyMap` iterates in insertion
  order; sort before iterating anything else.
- Parallel work merges results by index, never in completion order.
- Randomness only through `KlyRng` seeded from the world seed and stable IDs
  (`kly_rng_stream_from(seed, name)`). Never `rand()`.
- Seeds and file names derive from `kly_hash_*`, whose output must never change.

## Tests

- Every module ships with a suite. Test pure logic exhaustively; GPU code runs
  headless on lavapipe (`VK_ICD_FILENAMES` / Mesa's llvmpipe) when available
  and skips cleanly otherwise.
- Windowed tests (names containing `windowed`: the RHI swapchain, the
  runtime's window mode / vsync / foliage density) open real windows, so they
  only run when asked for with `KLY_TEST_WINDOWED=1` (or
  `KLY_TEST_REQUIRE_WINDOW=1`, which also turns their skips into failures, as
  CI does); a plain test run never opens windows on a desktop. Locally:
  `tools/xvfb-test.sh` runs them (platform, rhi, terrain_runtime) on a
  private Xvfb with a window manager when one is installed (openbox,
  fluxbox, evilwm, ... or `KLY_TEST_WM_CMD`; it then sets `KLY_TEST_WM` and
  the full-screen size is asserted), or pass a command:
  `tools/xvfb-test.sh zig-out/tests/test_terrain_runtime windowed`. Prefer
  Xvfb over a desktop display (windows pop up there; WSLg's full screen is
  emulated, see known-issues). On
  Windows run the test executables from a desktop session: processes started
  through WSL interop may land in session 0, which has no visible desktop.
- Determinism tests compare `kly_ecs_state_hash` or module-specific hashes across
  thread counts and runs.
- `KLY_TEST_SLOW(name)` marks a case that is expensive by nature (long
  simulations and replays, timing runs, exhaustive sweeps over edits,
  bodies or worker counts). Quick runs skip it; full runs, and every CI
  tier, run it. A slow fixture is not a reason to mark a case slow: make the
  fixture smaller or share it across the suite (the character base comes
  from the build, `tests/char_base.h`).

## Running tests

| Command | What runs |
| --- | --- |
| `tools/test.sh -j2` | every suite, every case (Debug): the full run |
| `tools/test.sh -j2 --quick` | every suite, slow cases skipped |
| `tools/test.sh -j2 --changed [BASE]` | the suites the changes since `BASE` (default `main`; committed, staged, unstaged and untracked files) can reach, every case |
| `tools/test.sh -j2 --changed --quick` | both |
| `tools/test.sh -Dfilter=ecs -Dtest-filter=map` | suites / cases by name |
| `tools/sanitize.sh -j2 [suite]` | every suite under ASan + UBSan (system compiler) |
| `tools/test-windows.sh -j2 [--quick] [--changed]` | the suites cross-compiled for Windows, run through WSL interop |
| `tools/xvfb-test.sh` | the windowed tests on a private Xvfb |

`--changed` follows the includes (`tools/affected-suites.sh`): a suite is
affected when the changed file is in what its test file includes,
transitively, a module's header pulling in all of that module's sources.
Engine sources, test files and test-only helper headers narrow the run;
docs, Markdown and `.github/` change nothing; anything else (public and
engine headers, shaders, build files, `module.zig`, `tests/test_main.c`,
`tests/kly_test.h`, fixtures, `third_party/`, `tools/`, `examples/`,
`apps/`, new or deleted files no module lists) runs every suite. Every run
ends with a table of the suites' times and the slowest cases
(`tools/test-times.sh`; the suites write them when `KLY_TEST_REPORT=<dir>`
is set).

When each is due:

- **While working**: `--changed`, `--quick` or both, or a filter. Neither
  is enough to merge.
- **Before every merge into main**: the full `tools/test.sh -j2` (no
  `--quick`, no `--changed`) and `tools/lint-determinism.sh` pass, and
  `zig build test-bins -Doptimize=ReleaseFast` compiles: tests build in
  Debug, where `KLY_ASSERT` is live, so a variable only an assertion reads
  becomes an unused-variable error only in release builds.
- **Art and look changes** (character, foliage or terrain generators,
  shading, example content, screenshots) may merge on
  `tools/test.sh -j2 --changed main` instead of the full run, plus
  `tools/sanitize.sh -j2` on the suites they touch, the ReleaseFast compile
  and `tools/lint-determinism.sh`; `tools/test-windows.sh` and
  `tools/xvfb-test.sh` only when they also touch platform, file or window
  code. CI runs everything on main and nightly.
- **`tools/sanitize.sh -j2`, then `tools/check-symbols.sh`**, before merging
  when the change touches C or C++ that allocates, frees, owns, resizes or
  indexes memory, parses or writes files or serialized data (loaders,
  cookers, save files, `.kchar`/`.kcbase`, KDL, glTF), runs on several
  threads or jobs, or calls third-party code (Jolt, VMA, HarfBuzz/FreeType,
  SDL, miniaudio); also after adding or renaming engine sources or public
  symbols (check-symbols), and after a dependency bump. Changes only to
  tests' expectations, docs, shaders or build scripts don't need it.
- **`tools/test-windows.sh -j2`**, before merging when the change touches
  `engine/platform`, `engine/core` (fs, thread, job, mem), `engine/module`
  (processes, dynamic libraries), the editor's play mode, anything under
  `#if defined(_WIN32)`, paths, file I/O or process handling, the build
  files or a dependency.
- **`tools/xvfb-test.sh`**, before merging when the change touches the
  swapchain, window or display settings (`engine/platform`, `engine/rhi`'s
  swapchain, the runtime's display settings).

CI runs all of these again (below): pull requests into main and pushes to
main get sanitize and the Windows windowed tests, every push gets Linux
(ReleaseSafe), Windows (ReleaseFast) and the Xvfb windowed tests, the
nightly run adds Debug on both and macOS. Merging straight to main without
a pull request means sanitize first runs after the push, so the local
requirements above are what keeps main green.

## CI tiers

`.github/workflows/ci.yml` (tests) and `checks.yml` (cheap checks):

| Tier | When | Jobs |
| --- | --- | --- |
| checks | every push and pull request, docs-only included; nightly | determinism lint, executable scripts, dependencies unpack (`tools/check-deps.sh`) |
| fast | every push and pull request (not docs-only) | Linux ReleaseSafe and Windows ReleaseFast: every suite, every case; windowed tests on Xvfb |
| main | pushes to main, pull requests into main | fast, plus ASan + UBSan with check-symbols, windowed tests on Windows |
| full | nightly (03:23 UTC), manual runs (`gh workflow run ci.yml`, tier selectable) | main, plus Debug on Linux and Windows, ReleaseFast on Linux; macOS Debug and ReleaseFast (non-blocking) only on a manual run with `-f macos=true` |

A pull request from a branch of this repository runs only what its tier
adds (its branch's push run has the fast tier). A newer push cancels the
older run of the same branch. Each job restores zig's caches from the
newest run of the same job and mode (`actions/cache`, keyed on the OS, the
mode, the Zig version and `build.zig.zon`) and saves them trimmed by
`tools/ci-prune-zig-cache.sh` (third-party libraries, Jolt, shaders and
engine objects kept; test executables and the engine libraries, which every
commit rebuilds, dropped); fetched packages are cached on `build.zig.zon`
alone.

## Build caches

The tools keep their caches under `~/.cache` (`$XDG_CACHE_HOME`) and prune
them themselves (`tools/caches.sh`), so many checkouts (worktrees) don't
fill the disk; what they remove is printed (`caches: ...`).

- `klytotech-sanitize/<key>`: `tools/sanitize.sh`'s objects, one per
  checkout (key = `cksum` of its path; `checkout` names the path,
  `last-used` is touched every run). Each sanitize run first deletes the
  caches whose checkout no longer exists and those unused for
  `KLY_CACHE_MAX_AGE_DAYS` (default 14). Caches from before `checkout` files
  learn their path from their objects' debug info (only when it hashes to
  their key; otherwise age alone decides). `KLY_SANITIZE_OUT` (a directory of
  your own) is never pruned. `tools/check-symbols.sh` reads the checkout's
  objects there.
- `klytotech-zig`: zig's cache, shared by every checkout (`tools/test.sh`,
  `tools/test-windows.sh`, `tools/xvfb-test.sh` through test.sh, and
  sanitize.sh's zig steps). Zig can't lose single entries (a manifest whose
  output is gone fails the build until the manifest goes too), so the cache
  is wiped whole: when its disk has less than `KLY_CACHE_MIN_FREE_GB` free
  (default 40), when it is larger than `KLY_ZIG_CACHE_MAX_GB` (default 150;
  measured with `du` in the background at most every six hours, acted on by
  the next run) or when it wasn't used for `KLY_CACHE_MAX_AGE_DAYS`. Every
  run holds a shared `flock` on `klytotech-zig.lock`, and a wipe happens
  only when no other run holds it (it renames the cache away and deletes it
  in the background, so the run goes on at once with an empty cache). Run
  zig on that cache directory only through the tools: a bare
  `zig build --cache-dir ~/.cache/klytotech-zig` takes no lock.
- 0 turns a limit off; `KLY_CACHE_PRUNE=0` turns pruning off altogether.

## Dependencies

Fetched dependencies are pinned in `build.zig.zon` by URL and hash.

- Every package must unpack for a normal user on Windows, Linux and macOS:
  no symlinks (Windows needs admin rights or Developer Mode to create them;
  CI's Windows runners are admin, so the test jobs would not notice), no
  Windows-reserved names (`CON`, `aux.c`, ...) or characters, no paths that
  differ only by case. `tools/check-deps.sh` downloads every package, lazy
  and transitive ones included, and checks that; it runs in CI. A package
  fetched only on Linux hosts (the Linux Slang release) may hold symlinks
  and is listed in the script.
- To bump one, change its URL, delete its `.hash` line, run
  `zig build --fetch=all` and copy the hash it expects from the error (a stale
  hash would just reuse the old package). Don't take it from a standalone
  `zig fetch URL`: in Zig 0.17.1 that prints the right hash but caches the
  package with its archive's top directory kept, and later builds then
  unpack that copy and fail with a hash mismatch (delete
  `<global cache>/p/<hash>.tar.gz` to recover).
- Then run `tools/check-deps.sh` and the full test run.
- The bundled-toolchain packages (`zig_*`, fetched only with `-Ddist`) hold
  paths that differ only by case, so they must unpack on a case-sensitive
  file system. In a checkout on a Windows drive under WSL (`/mnt/...`), set
  `ZIG_LOCAL_PKG_DIR` to a directory on the Linux file system before
  `zig build dist -Ddist`; otherwise the unpack fails or gives a different
  hash than CI's.

## Commits

Brief, descriptive subject line in the imperative ("Add zone streaming tiers");
optional body explaining why. No trailers.
