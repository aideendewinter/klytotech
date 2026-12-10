---
title: Build steps
summary: How your scripts are compiled, what a game build contains (build.kdl, modules, licences), and, for engine contributors, every zig build step and option and the scripts in tools/.
---

This page has two halves. The first is about **your game**: how the
editor compiles your scripts and what **Build Game** produces. The second
is for people who build **the engine** from source.

## Your scripts {#scripts-module}

Every `.c` file in the project's `scripts/` folder is built into one game
module named `scripts`, whether or not `project.kproj` lists it. You
never write registration code: at each build the engine scans the files
for `KLY_SCRIPT(Name, ...)` and `KLY_SCRIPT_DEFINE(Name, ...)` at the
start of a line and writes the glue, `.klyto/gen/scripts_module.c`, that
registers every script it found.

- Files are compiled in name order. `scripts/` is on the include path, so
  a script can include a header next to it (`#include "jac.h"`).
- A script's name is a C identifier, not a C keyword, and doesn't start
  with `Kly` or `kly`.
- Adding, removing or saving a file in `scripts/` rebuilds and reloads
  the module, in the editor and in `klyto-player --hot-reload`.
- Scripts reach the engine only through `kly/script.h`: the module links
  no engine code, so it stays small and reloads safely.

Older projects can also have hand-written modules: `module NAME` in
`project.kproj` builds `src/NAME/*.c` (or `src/NAME.c`) the same way,
without generated glue.

Every module is compiled with the bundled Zig (`zig cc`) as a shared
library into `.klyto/bin/`, with `-std=c17 -ffp-contract=off
-fno-fast-math` (see [Determinism rules](reference/determinism)), the
engine headers and `src/` on the include path. In the editor and with
`klyto-player --modules`, modules are built for debugging (`-O0`, debug
info, undefined-behaviour checks that trap); a game build compiles them
as its configuration says (below).

## Game builds {#game-builds}

**File > Build Game...** (or [klyto-build](reference/cli#klyto-build))
cooks the project into a folder players run. Nothing in it needs a
compiler, the source or cooking at launch:

```text
builds/Jacs-First-Session-0.1.0-x86_64-windows/
  Jacs-First-Session.exe     the player, named after your game
  data/
    build.kdl                what this build is (below)
    project.kproj, input.kdl, links.klinks, worlds/, tilesets/, ui/ ...
    settings.default         your game's default settings, if the project has them
    assets/                  assets without an importer (.kanim, .kspline, .ktimeline, .kfx), as they are
    assets.kidx              the asset index
    cooked/                  cooked assets and the character base
    shaders/shift/           compiled custom shift effects
  modules/
    scripts.dll              your scripts and modules, compiled for the target (.so on Linux)
  licenses/                  the engine's licences and notices, and your own (below)
builds/Jacs-First-Session-0.1.0-x86_64-windows.zip    with Zip ticked (--zip)
```

- **The name** comes from the project's title with every character
  outside letters, digits, space, `_`, `.` and `-` dropped and spaces
  turned into `-` (`Jac's First Session` becomes `Jacs-First-Session`;
  `Game` when nothing is left), then the version from `project.kproj` and
  the target.
- **Targets** are `x86_64-linux` and `x86_64-windows`; either builds from
  either system. Linux builds run on glibc 2.28 or later (Debian 10,
  Ubuntu 18.10, RHEL 8); Windows builds on Windows 10 or later. Both need
  a Vulkan 1.3 driver.
- **Configurations**: *Release* compiles your code with `-O2`; *Debug*
  with `-O0`, debug info and undefined-behaviour checks (trapping). Both
  ship the same optimised player.
- **Never copied**: source and tool files (`.c`, `.h`, `.cpp`, `.kgraph`,
  `.slang`, `.blend`, `.py`, `.zig`, `.md`, `.kmeta`, ...), hidden files and
  folders (`.klyto/`, `.git/`), `settings.user`, and the project's
  `assets/`, `scripts/`, `src/`, `shaders/`, `build/` and `builds/`
  folders, which the build handles itself. The output folder is never
  copied into itself.
- **Rebuilding** replaces a game folder an earlier build made. A folder
  of the same name that isn't a game build is never touched: the build
  fails instead.

Players start the executable. It finds `data/build.kdl` next to itself and
checks the build first: if the manifest is for another system, or a
module or cooked file is missing, it says what is wrong in a message box
instead of starting (and exits with code 3). The game keeps its players'
settings in their config folder (`%APPDATA%\<Game>\settings.user`,
`~/.config/<Game>/settings.user`), never next to the game, starting from
`data/settings.default` and saving whenever they change.

### build.kdl {#build-kdl}

The manifest in `data/`. The build writes it first with
`complete=#false` (marking the folder as a game build) and again when
everything is in:

```kdl
klyto-build version=1 complete=#true
game "Jac's First Session" version="0.1.0" name="Jacs-First-Session"
target "x86_64-windows" config="release"
module "scripts" file="scripts.dll"
```

| Node | Meaning |
| --- | --- |
| `klyto-build version= complete=` | The manifest's version (1) and whether the build finished. A player refuses an incomplete build or a newer version. |
| `game TITLE version= name=` | The project's title and version, and the file name derived from them (also the settings folder's name). |
| `target NAME config=` | `x86_64-linux` or `x86_64-windows`; `release` or `debug`. |
| `module NAME file=` | Each compiled module, a file in the game folder's `modules/`. |

### Licences in a build {#licenses}

`licenses/` gets the engine's licence folder (from the install's
`share/klytotech/licenses`):

```text
licenses/
  LICENSE                     the GNU GPL version 3
  LINKING-EXCEPTION           the exception that lets your game use any licence
  third-party/README.txt      the list below
  third-party/<library>.txt   each licence: SDL, Jolt Physics, volk, Vulkan-Headers,
                              Vulkan Memory Allocator, meshoptimizer, cgltf, stb,
                              miniaudio, FreeType, HarfBuzz, SheenBidi, and
                              Inter, the default UI font (SIL OFL 1.1)
  third-party/freetype-FTL.txt   the FreeType Project License, FreeType's terms here
  third-party/msdfgen.txt     msdfgen's (MIT), ported into the text renderer
  third-party/mingw-w64.txt   the mingw-w64 runtime's, linked into Windows builds
  project/                    your CREDITS*, LICENSE* and NOTICE* files
```

Every file at the root of your project whose name starts with `CREDITS`,
`LICENSE` or `NOTICE` is copied into `licenses/project/`. The first
`CREDITS` file's copy (or a new `CREDITS.md`) gets an *Engine* section with
the credit lines the engine's libraries ask for in a game's documentation
(FreeType's), unless it has them already. What the
licence means for your game is in [The license,
explained](ship/license).

## Building the engine from source

The rest of this page is for engine contributors. Zig 0.17.x is the build
system and the C/C++ compiler (`build.zig.zon`: `minimum_zig_version =
"0.17.1"`). `zig build --help` lists the same steps and options.

### Steps {#steps}

| Command | What it does |
| --- | --- |
| `zig build` | Builds and installs into `zig-out/`: the engine and editor libraries, `klyto-editor`, `klyto-player`, `klyto-build`, `klyto-example-jac`, `klyto-charbase`, the example editor extension, the public headers and the licence folder. |
| `zig build test` | Builds and runs every test suite (`tests/test_<suite>.c`). |
| `zig build test-bins` | Builds the test suites into `zig-out/tests/` without running them. |
| `zig build players` | Builds `klyto-player` for both game targets into `zig-out/players/<target>/` (what Build Game ships). `-Dplayer-optimize` sets their mode (default `ReleaseFast`). |
| `zig build charbase` | Runs `klyto-charbase` and installs the character base into `zig-out/share/klytotech/character`. |
| `zig build example-assets -Dfetch-art` | Fetches the example's CC0 art packs into `examples/jac/assets/thirdparty` (ignored by git). Without `-Dfetch-art` the step fails and says so. |
| `zig build dist -Ddist -Dtarget=x86_64-linux` | Writes the editor's install tree (below) to `zig-out/dist/Klytotech-<version>-<target>/`. `-Ddist` allows it to fetch the bundled Zig, Slang and art packs. Targets: `x86_64-linux`, `x86_64-windows`. |
| `zig build screenshots` | Renders the README's screenshots offscreen into `docs/images`; `-Dshot-set=docs` renders the manual's into `docs/manual/images` (see [klyto-screenshots](reference/cli#klyto-screenshots)). |
| `zig build docs-site` | Builds this manual as HTML (see [The manual](#manual)). |
| `zig build docs-snippets` | Compiles every C snippet of the manual. |
| `zig build bench` | Builds and runs the benchmarks (`bench/bench_<name>.c`). Use with `-Doptimize=ReleaseFast`. |
| `zig build third-party` | Installs the SDL3 and media static libraries. |
| `zig build sanitize-prep` | Writes the third-party paths `tools/sanitize.sh` needs (the script runs it). |

What `zig build` puts in `zig-out/`:

```text
zig-out/
  bin/                          klyto-editor, klyto-player, klyto-build, klyto-example-jac, klyto-charbase
  extensions/                   the example editor extension
  include/kly/                  the public headers (scripts and modules compile against them)
  lib/                          libklytotech.a, libklytotech_editor.a
  share/klytotech/licenses/     the licences a game build ships
  share/klytotech/character/    the character base (zig build charbase)
  players/<target>/             the players (zig build players)
  tests/                        test executables (zig build test-bins)
```

The editor finds everything relative to its executable, so this tree
works as it is: without `zig build players`, Build Game uses the
`klyto-player` next to the editor, for this system only.

The installed editor (`zig build dist`) is laid out the same way, with
the toolchain bundled:

```text
Klytotech-1.0.0-x86_64-linux/
  bin/                      klyto-editor, klyto-build
  extensions/               editor extensions
  include/kly/              the engine headers
  players/<target>/         klyto-player for both targets
  toolchain/zig/            Zig: compiles scripts and modules
  toolchain/slang/          slangc: compiles shader graphs
  examples/jac/             the example project, with its art
  share/klytotech/          packs/ (starter content), licenses/, character/, blender/, icons/
  licenses/                 the licences of everything in the install
  README.md, CHANGELOG.md, CREDITS.md, LICENSE, LINKING-EXCEPTION
```

### Options {#options}

| Option | Default | Meaning |
| --- | --- | --- |
| `-Doptimize=MODE` | `Debug` | `Debug`, `ReleaseSafe`, `ReleaseFast` or `ReleaseSmall`, for the engine, editor, apps and tests. |
| `-Dtarget=TRIPLE` | the host | Cross-compile, for example `-Dtarget=x86_64-windows-gnu`. |
| `--prefix DIR` | `zig-out` | Where the install step puts everything. |
| `--cache-dir DIR` | `.zig-cache` in the checkout | Zig's local cache. Needed on WSL with the checkout on a Windows drive (see [Install](start/install)). |
| `-Dwerror=false` | `true` | Treat warnings as errors. |
| `-Dfilter=TEXT` | all | `zig build test`: suites whose name contains `TEXT`. |
| `-Dtest-filter=TEXT` | all | `zig build test`: test cases whose name contains `TEXT`. |
| `-Dsuites=a,b,c` | all | `zig build test`: exactly these suites. |
| `-Djolt-optimize=MODE` | `ReleaseFast` | Optimisation of Jolt Physics (built with fixed determinism flags whatever the mode). |
| `-Ddeps-optimize=MODE` | `ReleaseFast` | Optimisation of SDL3, the media libraries, the Vulkan loader, meshoptimizer and Dear ImGui. |
| `-Dplayer-optimize=MODE` | `ReleaseFast` | `zig build players`. |
| `-Dfetch-art` | `false` | Allow `zig build example-assets` to fetch the art packs. |
| `-Ddist` | `false` | Allow `zig build dist` to fetch what it bundles. |
| `-Dshot-set=readme|docs` | `readme` | `zig build screenshots`: which set. |
| `-Dshots-dir=DIR` | `docs/images` (`docs/manual/images` for docs) | `zig build screenshots`: where the images go. |
| `-Dshot=NAMES` | all | `zig build screenshots`: only these shots, separated by commas; `NAME*` by prefix. |
| `-Dshot-look="..."` | off | `zig build screenshots`: render one view instead. |

Compiler flags of every engine C file: `-std=c17 -Wall -Wextra -Wshadow
-Wno-unused-parameter -Wno-missing-field-initializers
-Wstrict-prototypes -Wvla -ffp-contract=off -fno-fast-math
-fno-strict-aliasing`, plus `-Werror` unless `-Dwerror=false`.

### What the first build downloads

`zig build` fetches third-party code into `zig-pkg/` in the checkout and
Zig's global cache, and builds it from source: SDL3, Jolt Physics, Dear
ImGui (through cimgui), FreeType, HarfBuzz, SheenBidi, the Vulkan
headers, volk, VMA, meshoptimizer, cgltf, stb, miniaudio and the fonts.
The Slang compiler comes as a prebuilt release for x86_64 Linux and
Windows; on any other host `slangc` must be on `PATH`. Engine shaders are
compiled to SPIR-V at build time and embedded.

Lazy dependencies are fetched only when a step needs them: the art packs
with `-Dfetch-art`, the bundled Zig and Slang with `-Ddist`, test fonts
for the suites that use them. If a download fails, run the same command
again: what was fetched is kept.

### Scripts in tools/ {#tools}

Bash scripts, for Linux and WSL. They use `zig` from `$ZIG` or `PATH` and
stop unless its version matches `build.zig.zon`.

| Script | What it does |
| --- | --- |
| `tools/test.sh [-jN] [--quick] [--changed [BASE]] [zig build args]` | `zig build test` with a shared cache under a memory cap, then a table of suite times. `--quick` skips slow cases; `--changed` runs only the suites changes since `BASE` (default `main`) can reach. |
| `tools/sanitize.sh [-jN] [SUITE]` | The suites under AddressSanitizer and UBSan with the system compilers. |
| `tools/check-symbols.sh` | After `sanitize.sh`: no global symbol defined twice, every public header in `tests/test_headers.c`. |
| `tools/lint-determinism.sh` | Wall-clock reads and unseeded randomness in `engine/` (see [Determinism rules](reference/determinism#lint)). |
| `tools/test-windows.sh [-jN] [--quick] [--changed [BASE]]` | WSL only: the suites cross-compiled for Windows, run through interop. |
| `tools/xvfb-test.sh [COMMAND...]` | The windowed tests (or `COMMAND`) on a private Xvfb display. |
| `tools/affected-suites.sh [BASE]`, `--files FILE...` | The suites a change can affect, or `ALL`. |
| `tools/test-times.sh DIR [CASES]` | The timing summary of the reports in `DIR`. |
| `tools/screenshots.sh [zig build args]` | `zig build screenshots` without a window, then shrinks the PNGs. |
| `tools/encode-hero.sh FRAMES_DIR OUT_DIR [FPS]` | Encodes the homepage video from the hero frames (needs ffmpeg). |
| `tools/check-deps.sh [build.zig.zon]` | Downloads every package and checks it unpacks on every host, and that art packs have an accepted licence. |
| `tools/gen-jolt-sources.sh [JoltPhysics dir]` | Regenerates the Jolt source list after a version bump. |
| `tools/ci-prune-zig-cache.sh CACHE_DIR [MAX_MB]` | CI: trims a zig cache before it is saved. |
| `tools/dist/` | Packaging the install tree: `make-appimage.sh`, `make-installer.sh`, `make-zip.py`, signing, and `smoke-test.sh` (checks an install as a user gets it, running `klyto-editor --self-test`). |
| `tools/blender/` | The Blender add-on that exports `.kanim` clips, `blend_export.py`, which imports `.blend` files (see [Import from Blender](look/blender)), and `parts/`, the character part scripts (see [Make a character part in Blender](look/blender-parts)). An install has them in `share/klytotech/blender/` (**Help > Open Blender Scripts Folder**). |
| `tools/zig-env.sh`, `tools/caches.sh` | Sourced by the others. |

Variables the scripts read:

| Variable | Default | Meaning |
| --- | --- | --- |
| `ZIG` | `zig` | The Zig executable. |
| `ZIG_LOCAL_PKG_DIR` | `zig-pkg/` in the checkout | Zig's own: where packages are unpacked. Point it at a folder on the Linux file system when a checkout on a Windows drive gives package hash mismatches ([Conventions](contrib/conventions)). |
| `KLY_TEST_MEMORY_MAX` | `4G` | Memory cap per test run; `0` disables it. |
| `KLY_TEST_REPORT` | a temporary folder | Where suites write logs and timings. |
| `KLY_TEST_QUICK` | unset | Set by `--quick`. |
| `KLY_TEST_WINDOWED`, `KLY_TEST_REQUIRE_WINDOW` | unset | Run the windowed tests (the second fails instead of skipping). |
| `KLY_TEST_WM_CMD` | openbox, fluxbox, evilwm, icewm or xfwm4 | The window manager `xvfb-test.sh` starts. |
| `KLY_SANITIZE_OUT` | `~/.cache/klytotech-sanitize/<key>` | A folder of your own for sanitizer objects. |
| `KLY_CACHE_PRUNE` | unset | `0` turns cache pruning off. |
| `KLY_CACHE_MAX_AGE_DAYS` | `14` | Remove caches unused this long. |
| `KLY_CACHE_MIN_FREE_GB` | `40` | Wipe the shared zig cache when the disk has less free. |
| `KLY_ZIG_CACHE_MAX_GB` | `150` | Wipe the shared zig cache when it grows past this. |

### Caches {#caches}

| Cache | Where | Size and lifetime |
| --- | --- | --- |
| Fetched packages | `zig-pkg/` in the checkout, plus Zig's global cache | About 1 GB. Kept. |
| Zig's build cache (plain `zig build`) | `.zig-cache/`, or `--cache-dir` | About 4 GB after a Debug build and test run. |
| Zig's build cache (the scripts) | `~/.cache/klytotech-zig`, shared by every checkout | Wiped whole when due (low disk, too large, unused), only while no script holds its lock. |
| Sanitizer objects | `~/.cache/klytotech-sanitize/<key>` | Removed when the checkout is gone or unused. |
| A project's generated files | `<project>/.klyto/` | Rebuilt on demand; safe to delete. |

Run zig on `~/.cache/klytotech-zig` only through the scripts: a bare
`zig build --cache-dir ~/.cache/klytotech-zig` takes no lock, and a wipe
could start under it.

### The manual {#manual}

This documentation is built from `docs/manual/` (the source format is in
`docs/manual/README.md`):

| Step | What it does |
| --- | --- |
| `zig build docs-site` | Builds the HTML site with `tools/docs-site` (libc only: it doesn't build the engine). Fails on a link to a page or heading that doesn't exist. |
| `zig build docs-snippets` | Compiles every `docs/manual/snippets/*.c` against `include/` with the engine's warnings and `-Werror`. |

| Option | Default | Meaning |
| --- | --- | --- |
| `-Ddocs-out=DIR` | `zig-out/docs` | Where the site goes; pages in `DIR/<version>/`. |
| `-Ddocs-version=NAME` | `main` | The version, a path segment of every URL. |
| `-Ddocs-image-ext=EXT` | `png` | The image extension pages reference. |
| `-Ddocs-strict=true` | off | Also fail on a screenshot that hasn't been captured. |

## Next

- [Command line](reference/cli): klyto-build, klyto-player and the editor's flags.
- [File formats](reference/formats): the files a build cooks and copies.
- [The license, explained](ship/license): what the licences in a build mean for your game.
