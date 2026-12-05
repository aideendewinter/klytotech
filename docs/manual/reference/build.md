---
title: Build steps
summary: Every zig build step and -D option in build.zig and build_deps.zig, the developer scripts in tools/, and where the build keeps its caches.
---

Zig 0.17.x is the build system and the C/C++ compiler (`build.zig.zon`
says `minimum_zig_version = "0.17.1"`). Everything below is read from
`build.zig`, `build_deps.zig` and the scripts themselves; `zig build
--help` lists the same steps and options.

## Steps

| Command | What it does |
| --- | --- |
| `zig build` | The default (install) step: builds the engine library `libklytotech`, the editor library `libklytotech_editor`, the executables `klyto-player`, `klyto-editor`, `klyto-example-jac` and `klyto-charbase`, and the example editor extension, and installs them into `zig-out/` (below). Also installs the public headers into `zig-out/include/kly`. |
| `zig build test` | Builds and runs every test suite (`tests/test_<suite>.c`, one executable each). The longest suites run as several processes, each with a share of the cases. |
| `zig build test-bins` | Builds the test suites into `zig-out/tests/` without running them. |
| `zig build charbase` | Runs `klyto-charbase` and installs the generated character base into `zig-out/share/klytotech/character`. |
| `zig build example-assets -Dfetch-art` | Fetches the example's CC0 art packs and installs the files it uses into `examples/jac/assets/thirdparty` (ignored by git). Without `-Dfetch-art` the step fails with `the example's art packs are fetched only when asked: zig build example-assets -Dfetch-art`. |
| `zig build screenshots` | Builds `klyto-screenshots` and renders the screenshots offscreen into `docs/images` (or `-Dshots-dir`). |
| `zig build bench` | Builds and runs the benchmarks (`bench/bench_<name>.c`; today `bench_ecs`). Use with `-Doptimize=ReleaseFast`. |
| `zig build third-party` | Installs the SDL3 and media static libraries. |
| `zig build sanitize-prep` | Writes the third-party paths `tools/sanitize.sh` needs. The script runs it for you. |

What `zig build` puts in `zig-out/`:

```text
zig-out/
  bin/          klyto-player, klyto-editor, klyto-example-jac, klyto-charbase
  extensions/   libkly_ext_example.so (kly_ext_example.dll on Windows)
  include/kly/  the public headers, for game modules built outside the build
  lib/          libklytotech.a, libklytotech_editor.a
  tests/        test executables (zig build test-bins)
  share/klytotech/character/   the character base (zig build charbase)
```

The editor loads extensions from `../extensions` next to its executable,
and its play mode finds the engine headers in `../include`, so this tree
works as it is.

## Options

Standard Zig options:

| Option | Default | Meaning |
| --- | --- | --- |
| `-Doptimize=MODE` | `Debug` | Optimisation mode of the engine, editor, apps and tests: `Debug`, `ReleaseSafe`, `ReleaseFast` or `ReleaseSmall`. |
| `-Dtarget=TRIPLE` | the host | Cross-compile, for example `-Dtarget=x86_64-windows-gnu` from Linux (`tools/test-windows.sh` does). |
| `--prefix DIR` | `zig-out` | Where the install step puts everything. |
| `--cache-dir DIR` | `.zig-cache` in the checkout | Zig's local cache. Needed on WSL with the checkout on a Windows drive (see [Install](start/install#wsl)). |

Klytotech's options:

| Option | Default | Meaning |
| --- | --- | --- |
| `-Dwerror=false` | `true` | Treat warnings as errors. |
| `-Dfilter=TEXT` | all | `zig build test`: only suites whose name contains `TEXT`. |
| `-Dtest-filter=TEXT` | all | `zig build test`: only test cases whose name contains `TEXT`. |
| `-Dsuites=a,b,c` | all | `zig build test`: exactly these suites (what `tools/test.sh --changed` passes). |
| `-Djolt-optimize=MODE` | `ReleaseFast` | Optimisation mode for Jolt Physics. Jolt at `-O0` makes even small test scenes slow; it is built with fixed determinism flags whatever the mode. |
| `-Ddeps-optimize=MODE` | `ReleaseFast` | Optimisation mode for SDL3, the media libraries, the Vulkan loader, meshoptimizer and Dear ImGui (the text stack is always optimised). One build of them serves every `-Doptimize`. |
| `-Dshots-dir=DIR` | `docs/images` | `zig build screenshots`: where the images go. |
| `-Dshot=NAME` | all | `zig build screenshots`: only this shot (`meadow`, `nature`, `hall`, `sky`, `pond`, `characters`, `editor`, `shader-graph`, `timeline`). |
| `-Dshot-look="WORLD CELL_X EX EY EZ AX AY AZ"` | off | `zig build screenshots`: render one view instead (see [klyto-screenshots](reference/cli#screenshots)). |
| `-Dfetch-art` | `false` | Allow `zig build example-assets` to fetch the art packs. Without it no build fetches them. |

Compiler flags every engine C file gets: `-std=c17 -Wall -Wextra
-Wshadow -Wno-unused-parameter -Wno-missing-field-initializers
-Wstrict-prototypes -Wvla -ffp-contract=off -fno-fast-math
-fno-strict-aliasing`, plus `-Werror` unless `-Dwerror=false`. The
floating-point flags are part of [determinism](reference/determinism).

## What the first build downloads

Third-party code is fetched by `zig build` into `zig-pkg/` in the checkout
(and Zig's global cache) and built from source: SDL3, Jolt Physics, Dear
ImGui (docking branch, through cimgui), FreeType, HarfBuzz, SheenBidi,
Vulkan headers, volk, VMA, meshoptimizer, cgltf, stb, miniaudio and the
editor fonts. The Slang compiler comes as a prebuilt release for
x86_64 Linux and Windows (`slang_linux_x86_64`, `slang_windows_x86_64`);
on any other host `slangc` must be on `PATH`, or the build stops with
`no prebuilt Slang for this host and slangc is not on PATH`. Engine
shaders (`shaders/*.slang`) are compiled to SPIR-V at build time and
embedded.

Lazy dependencies are fetched only when a step needs them: the art packs
(`art_kaykit_furniture_bits`, `art_kaykit_medieval_hexagon`) only with
`-Dfetch-art`, test fonts only for the suites that use them.

If a download fails (`invalid HTTP response: HttpConnectionClosing`,
`unable to create fetch stream`), run the same command again: what was
already fetched is kept.

## Scripts in tools/ {#scripts}

The scripts are bash; they run on Linux and in WSL. They pick `zig` from
`$ZIG` or `PATH` and stop unless its version matches `build.zig.zon`:

```text
error: zig is version 0.16.0, but this project needs Zig 0.17.1 (or a later 0.17.x); set ZIG=/path/to/zig-0.17.1
```

| Script | What it does |
| --- | --- |
| `tools/test.sh [-jN] [--quick] [--changed [BASE]] [zig build args]` | `zig build test` with the shared cache (below), under a memory cap when `systemd-run` is available, then a table of suite times and the slowest cases. `--quick` skips cases marked `KLY_TEST_SLOW`; `--changed` runs only the suites the changes since `BASE` (default `main`) can reach. |
| `tools/sanitize.sh [-jN] [SUITE]` | Builds and runs the suites under AddressSanitizer and UBSan with the system C and C++ compilers (`$CC`, `$CXX`; default `cc`, `c++`). Default `-j2`. |
| `tools/check-symbols.sh` | After `sanitize.sh`: fails if two engine objects define the same global symbol, or a public header is missing from `tests/test_headers.c`. |
| `tools/lint-determinism.sh` | Fails on wall-clock reads and unseeded randomness in `engine/` (see [Determinism rules](reference/determinism#lint)). |
| `tools/test-windows.sh [-jN] [--quick] [--changed [BASE]]` | WSL only: cross-compiles the suites for Windows and runs them through WSL interop. |
| `tools/xvfb-test.sh [COMMAND...]` | Runs the windowed tests (or `COMMAND`) on a private Xvfb display with a window manager if one is installed. Needs `xvfb-run`. |
| `tools/affected-suites.sh [BASE]`, `tools/affected-suites.sh --files FILE...` | Prints the suites a change can affect, or `ALL`. Used by `--changed`. |
| `tools/test-times.sh DIR [CASES]` | Prints the timing summary from the reports in `DIR` (`KLY_TEST_REPORT`). |
| `tools/screenshots.sh [zig build args]` | `zig build screenshots` without any window, then shrinks the PNGs (Pillow and `optipng` when installed). |
| `tools/check-deps.sh [build.zig.zon]` | Downloads every package and checks that it unpacks on every host (no symlinks, reserved names or case clashes) and that art packs have an accepted licence. Needs `curl`, `git` and `python3`. |
| `tools/gen-jolt-sources.sh [JoltPhysics dir]` | Regenerates `third_party/jolt/jolt_sources.zig` after a Jolt version bump. |
| `tools/ci-prune-zig-cache.sh CACHE_DIR [MAX_MB]` | CI only: trims a zig cache before it is saved. |
| `tools/zig-env.sh`, `tools/caches.sh` | Sourced by the other scripts, not run directly. |
| `tools/blender/` | The Blender add-on that exports `.kanim` clips, and `blend_export.py`, which the engine runs Blender with to import `.blend` files (see [Import from Blender](look/blender)). |

Variables the scripts read:

| Variable | Default | Meaning |
| --- | --- | --- |
| `ZIG` | `zig` | The Zig executable. |
| `KLY_TEST_MEMORY_MAX` | `4G` | Memory cap per test run (`systemd-run --scope -p MemoryMax`); `0` disables it. |
| `KLY_TEST_REPORT` | a temporary directory | Where suites write their logs and timing reports. |
| `KLY_TEST_QUICK` | unset | Set by `--quick`: skip slow cases. |
| `KLY_TEST_WINDOWED`, `KLY_TEST_REQUIRE_WINDOW` | unset | Run the windowed tests (the second also turns their skips into failures). |
| `KLY_TEST_WM_CMD` | first of openbox, fluxbox, evilwm, icewm, xfwm4 | The window manager `xvfb-test.sh` starts. |
| `KLY_SANITIZE_OUT` | `~/.cache/klytotech-sanitize/<key>` | Your own directory for sanitizer objects (never pruned). |
| `KLY_CACHE_PRUNE` | unset | `0` turns all cache pruning off. |
| `KLY_CACHE_MAX_AGE_DAYS` | `14` | Remove caches unused for this long. |
| `KLY_CACHE_MIN_FREE_GB` | `40` | Wipe the shared zig cache when the disk has less free. |
| `KLY_ZIG_CACHE_MAX_GB` | `150` | Wipe the shared zig cache when it grows past this. |
| `KLY_CHECK_DEPS_DIR`, `KLY_CHECK_DEPS_PREFIX` | temporary, `120` | `check-deps.sh`: keep the downloads there; path length assumed for the long-path warning. |

[Conventions](contrib/conventions) says which of these runs is due before
a merge.

## Caches {#caches}

| Cache | Where | Size and lifetime |
| --- | --- | --- |
| Fetched packages | `zig-pkg/` in the checkout, plus Zig's global cache | About 700 MB unpacked in the checkout, 200 MB more globally. Kept. |
| Zig's build cache (plain `zig build`) | `.zig-cache/` in the checkout, or `--cache-dir` | About 4 GB after a Debug build and test run. Plan for 5 GB free. |
| Zig's build cache (the scripts) | `~/.cache/klytotech-zig` (`$XDG_CACHE_HOME`), shared by every checkout | Wiped whole when due (low disk, too large, unused), only while no script holds its lock. |
| Sanitizer objects | `~/.cache/klytotech-sanitize/<key>`, one per checkout | Removed when the checkout is gone or unused for `KLY_CACHE_MAX_AGE_DAYS`. |
| A project's cooked data | `<project>/.klyto/` | Rebuilt on demand; safe to delete. |

What the scripts remove is printed as `caches: ...`. Run zig on
`~/.cache/klytotech-zig` only through the scripts: a bare `zig build
--cache-dir ~/.cache/klytotech-zig` takes no lock, and a wipe could start
under it.

## The manual {#manual}

This documentation is built from `docs/manual/` by two more steps
(the source format is described in `docs/manual/README.md`):

| Step | What it does |
| --- | --- |
| `zig build docs-site` | Builds the HTML site with `tools/docs-site` (plain C, libc only: it doesn't build the engine). Fails on a link to a page or heading that doesn't exist. |
| `zig build docs-snippets` | Compiles every `docs/manual/snippets/*.c` against `include/` with the engine's warnings and `-Werror`, so code in the guides can't drift from the API. |

| Option | Default | Meaning |
| --- | --- | --- |
| `-Ddocs-out=DIR` | `zig-out/docs` | Where the site is written; pages go to `DIR/<version>/`. |
| `-Ddocs-version=NAME` | `main` | The version, a path segment of every URL. |
| `-Ddocs-image-ext=EXT` | `png` | The image extension pages reference (`webp` when the site converts the copied PNGs). |
| `-Ddocs-strict=true` | off | Also fail on a `:::shot` that hasn't been captured yet. |

```sh
zig build docs-site docs-snippets -Ddocs-out=/tmp/site
```

## Next

- [Install and run the example](start/install): the first build, step by step.
- [Command line](reference/cli): the executables the build produces.
- [Determinism rules](reference/determinism): what the lint checks.
