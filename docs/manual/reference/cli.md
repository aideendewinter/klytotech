---
title: Command line
summary: Every flag of klyto-editor, klyto-build, klyto-drive and klyto-player (and the tools of a source checkout), with defaults, exit codes and the environment variables the engine reads.
---

You never need a terminal to make a game: the editor builds, plays and
packages it. The command-line tools are for automation (a CI job that
builds your game every night), headless test runs and replays, and for
working on the engine itself.

An installed editor has `klyto-editor`, `klyto-build` and `klyto-drive` in its `bin/`
folder, and a `klyto-player` for each target under `players/`. A source
checkout builds them all into `zig-out/bin/` (see
[Build steps](reference/build)). On Windows each has the `.exe`
extension.

A flag that takes a value takes the next argument (`--ticks 600`, not
`--ticks=600`). Every tool prints its version with `--version`.

## klyto-editor {#klyto-editor}

The editor.

```text
klyto-editor [PROJECT | --project DIR] [--safe-mode] [--light | --dark] [--theme FILE]
klyto-editor --build-game PROJECT [klyto-build options]
klyto-editor --self-test WORK_DIR
klyto-editor --screenshot OUT.png [--project DIR] [--frames N]
klyto-editor --version
```

| Argument | Default | What it does |
| --- | --- | --- |
| `PROJECT`, `--project DIR` | none: the welcome screen | Open this project at start. `PROJECT` may also be the path of its `project.kproj` (what opening the file from a file manager passes). |
| `--safe-mode` | off | Load no editor extensions. The welcome screen says *Safe mode: extensions are disabled*. |
| `--light`, `--dark` | the theme you chose last (dark at first) | Use the light or the dark theme for this session, whatever theme you chose last. The kept choice doesn't change: the next start without the argument uses it again. **Tools > Toggle Light / Dark** still switches at any time, and a switch made there is kept. |
| `--theme FILE` | the theme saved from **Preferences**, else the built-in one | A theme file ([.kstyle](reference/formats#kstyle) with `theme` nodes) to use for this session instead. It sets colours, rounding, spacing, font sizes and, with `fonts ui="FILE" mono="FILE"`, the fonts (relative to the theme file; the built-in Inter and JetBrains Mono otherwise). A missing or broken file logs why and the built-in theme is used. The saved theme doesn't change. |
| `--build-game PROJECT ...` | | Build a game, exactly as [klyto-build](#klyto-build) does, with the same options. This is what **File > Build Game...** runs in a separate process. |
| `--self-test WORK_DIR` | | Checks an installed editor end to end without a window: finds the bundled toolchain, headers, players and example; opens a copy of the example in `WORK_DIR`, compiles its scripts, plays it, builds it as a game, runs the game and compares its state with the editor's, then makes a new project with a script. Prints a line per step; exits 0 when everything passed. |
| `--screenshot OUT.png` | off | Render the editor offscreen (no window) at 1280 x 800 after `--frames` frames, write a PNG and print frame statistics. Exits 1 without a Vulkan device. |
| `--frames N` | 3 | Frames to run before `--screenshot` captures. |
| `--play-child SHM` | | Internal: the play-mode process the editor starts itself. |

Any other argument prints the usage and exits with code 2.

Where the editor keeps its files:

| What | Where |
| --- | --- |
| Recent projects, theme choice and file, the Code panel's external editor and word wrap, the Console's history, extensions turned off | `editor.kdl` in the config folder: `$XDG_CONFIG_HOME/klytotech` (else `~/.config/klytotech`) on Linux, `%APPDATA%\Klytotech` on Windows |
| New projects and your copy of the example | `Klytotech Projects` in your Documents folder (else your home folder) |
| Extensions | `extensions/` next to the `bin/` folder |
| Extension copies while loaded | `ext-cache` in the config folder |
| A project's layout, build settings and caches | `<project>/.klyto/` (see [Generated files](reference/formats#generated)) |

## klyto-drive {#klyto-drive}

Runs the editor without a window and performs a step file of UI actions
against it (clicks on named controls, typing, keys, menus), for recipes
and automated checks. Its arguments and the step file format are in
[Drive the editor from a step file](reference/drive).

```text
klyto-drive STEPS [--project DIR] [--out DIR] [--size WxH] [--set NAME=VALUE]... [--dry-run] [--verbose]
klyto-drive --anchors [PREFIX] [--project DIR]
```

## klyto-build {#klyto-build}

Builds a game from a project: the same build as **File > Build Game...**
in the editor, for scripts and CI. The result is described in
[Game builds](reference/build#game-builds). Like the editor, it
compiles the project's character part and wear sources in `assets/`
that changed since their last compile; one that doesn't compile fails
the build with an error naming its source.

```text
klyto-build PROJECT [-o DIR] [--target linux|windows] [--debug] [--zip]
            [--player FILE] [--workers N] [--log FILE] [--progress] [--quiet]
```

| Argument | Default | What it does |
| --- | --- | --- |
| `PROJECT` | required | The project folder. |
| `-o DIR`, `--output DIR` | `PROJECT/builds` | Where the game folder (and zip) go. The folder is `DIR/<Game>-<version>-<target>/`. |
| `--target T` | this system | `linux` or `windows` (also `x86_64-linux`, `x86_64-windows`). Either builds from either system. |
| `--debug` | release | Compile the game's scripts and modules without optimisation, with debug info and undefined-behaviour checks. `--release` is the default. Both use the same optimised player. |
| `--zip` | off | Also write `DIR/<Game>-<version>-<target>.zip`. |
| `--player FILE` | found (below) | The `klyto-player` executable to ship for the target. |
| `--workers N` | CPU count - 1 | Threads for cooking assets. |
| `--log FILE` | none | Append every line of the build log to `FILE` as the build goes; it ends with `@result ok <executable>` (and `@zip <path>`) or `@result failed <errors>`. |
| `--progress` | off | Print `@progress <fraction> <stage>` lines (and write them to the log). |
| `--quiet` | off | Print errors only. |

Exit codes: `0` built, `1` the build failed (the errors are printed as
`error: ...` lines and are in the log), `2` bad arguments, such as
`klyto-build: unknown target "mac" (linux or windows)`.

```sh
klyto-build ~/games/MyGame                                # this system, release, into MyGame/builds
klyto-build ~/games/MyGame --target windows --zip -o ~/releases
klyto-build ~/games/MyGame --debug --log build.log
```

What a build looks up:

| What | Where |
| --- | --- |
| The player for the target | `--player`, else `$KLY_PLAYERS_DIR/<target>/klyto-player`, else `players/<target>/` of the install, else (for this system only) `klyto-player` next to `klyto-build` |
| Zig, to compile scripts and modules | `$ZIG`, else the install's `toolchain/zig`, else `zig` on `PATH` |
| The engine headers | `$KLY_INCLUDE_DIR`, else the install's `include/` |
| slangc, for shader graphs and custom shift effects | `$KLY_SLANGC`, else the install's `toolchain/slang`, else `slangc` on `PATH` |
| The engine's licence files | `$KLY_LICENSES_DIR`, else the install's `share/klytotech/licenses` |

## klyto-player {#klyto-player}

Runs a game: a game build, or a project straight from its folder. Players
of your game start it with no arguments (renamed to your game's name, it
finds its `data/` folder next to itself). With arguments it runs headless
tests, records and verifies replays and benchmarks.

```text
klyto-player [PROJECT] [--headless] [--ticks N] [--workers N]
             [--record FILE | --replay FILE [--verify]] [--load SAVE] [--save SAVE]
             [--modules [--hot-reload]] [--no-ui] [--font FILE]... [--tick-while-lost]
             [--bench] [--quiet] [--digest]
```

| Argument | Default | What it does |
| --- | --- | --- |
| `PROJECT` | the game build next to the executable | A project folder, or a game build's `data/` folder. Without one, the player runs `data/` next to itself if there is one. |
| `--headless` | off | No window, renderer, audio or game UI. Runs `--ticks` ticks as fast as it can and exits. |
| `--ticks N` | headless: 600; replay: the whole recording; window: no limit | Stop after N ticks. |
| `--workers N` | the default for the machine | Worker threads. `0` runs everything on one thread. The results are the same on any count. |
| `--record FILE` | off | Record the session: `FILE` holds the input actions per tick, `FILE.khash` the state digest per tick. |
| `--replay FILE` | off | Play a recording back instead of reading the keyboard and gamepads. |
| `--verify` | off | With `--replay`: compare the state every tick and report the first difference (see [Determinism rules](reference/determinism#verify)). |
| `--load SAVE` | new game | Start from a save file. A replay must start the way its recording did. |
| `--save SAVE` | off | Write a save file when the run ends. |
| `--modules` | off | Build the project's `scripts/` and game modules with Zig and load them. Without it, components defined by game code are skipped with a warning. Not for game builds, whose code is prebuilt. |
| `--hot-reload` | off | `--modules`, and rebuild and reload the code when its files change. |
| `--no-ui` | off | No game UI (HUD, options screen) even with a window. |
| `--font FILE` | the project's `ui/fonts` | A font for the game UI. Up to four. |
| `--tick-while-lost` | off | When the display goes away (a remote session drops), keep ticking without a window while it reconnects, instead of pausing. Same as `KLY_RECONNECT_TICK=1`. |
| `--bench` | off | Print `N ticks, X ms per tick` at the end. |
| `--quiet` | off | Log warnings and errors only; don't print the tick count or `replay verified`. |
| `--digest` | off | Print the state digest at the end: `digest TICK HASH`. |

In a window, **Esc** opens and closes the options screen (unless
`--no-ui`); closing the window ends the run. A game build keeps the
player's settings in the user's config folder
(`%APPDATA%\<Game>\settings.user`, `~/.config/<Game>/settings.user`); a
project run keeps them in the project's `settings.user`. Either starts from
the game's `settings.default` when there is one, and writes the player's
settings whenever they change and when it exits, headless runs included
(their settings change only if the game changes them).

**Exit codes and messages.** A normal run ends by printing `N ticks`; a
verified replay prints `replay verified: N ticks`.

| Code | Meaning |
| --- | --- |
| `0` | Success. |
| `1` | An error: bad arguments (`klyto-player: bad argument "X"`, then the usage), the project didn't load, `klyto-player: could not start a new game` (no start zone) or `could not start SAVE`, a file couldn't be read or written, or `klyto-player: no window; use --headless`. |
| `2` | A replay diverged: `klyto-player: replay diverged at tick TICK: COMPONENT of entity GUID (expected HASH, got HASH)`. |
| `3` | A game build that is incomplete or for another system: the player says what is missing (in a message box when it has a window). |

`--record` with `--replay`, and `--verify` without `--replay`, are refused
with a message saying so.

```sh
klyto-player MyGame                                              # play the project in a window
klyto-player MyGame --modules --hot-reload                       # ... with its scripts, reloaded on save
klyto-player MyGame --modules --headless --ticks 600 --bench
klyto-player MyGame --modules --record session.rec
klyto-player MyGame --modules --headless --replay session.rec --verify
klyto-player MyGame --modules --headless --ticks 300 --save slot1.ksave
klyto-player builds/MyGame-0.1.0-x86_64-linux/data --headless --replay session.rec --verify
```

## Tools of a source checkout

These come with a source checkout of the engine (`zig build`), not with
the installed editor.

### klyto-example-jac {#klyto-example-jac}

Writes the example project, *Jac's First Session*, from its generator
(`examples/jac/gen_jac.c`).

```text
klyto-example-jac [DIR]
klyto-example-jac --art DIR DEP=PATH...
```

| Form | What it does |
| --- | --- |
| `klyto-example-jac` | Writes the example into `examples/jac` (relative to the working folder) and prints `wrote examples/jac`. |
| `klyto-example-jac DIR` | Writes it into `DIR`. |
| `klyto-example-jac --art DIR DEP=PATH...` | Installs fetched art packs into `DIR/assets/thirdparty`. `zig build example-assets -Dfetch-art` runs this. |

Exit codes: `0` written, `1` a file couldn't be written or a pack failed
to install, `2` a malformed `DEP=PATH`.

:::warn
**Regenerating overwrites the example.** Changes you made to
`examples/jac` are replaced by what the generator writes. Work in a copy.
:::

### klyto-charbase {#klyto-charbase}

Compiles the character creator's base files from the MakeHuman assets
(CC0 packages pinned in `build.zig.zon`), with the starter wear and the
body parts. `zig build charbase` runs it with the engine's own lists and
installs the result into `zig-out/share/klytotech/character`; the
installed editor ships them. With `--base`, it compiles a project's own
parts and wear against a base already built, as the editor does for
sources in `assets/` (`klyto-build` compiles changed sources itself). See
[Make a character part in
Blender](look/blender-parts) and [Make clothes for
characters](look/blender-clothes).

```text
klyto-charbase OUT_DIR --mh DIR --faceunits DIR --system DIR [--wear-list FILE [--licences DIR]] [--parts DIR] [--emit-proxy-table FILE]
klyto-charbase --base DIR [--parts SRC] [--wear SRC] [--out DIR] [--emit-proxy-table FILE] [--emit-part-guide FILE]
```

| Argument | Default | What it does |
| --- | --- | --- |
| `OUT_DIR` | required | Created if missing. Receives `humanoid.kcbase` (mesh, skeleton, skin and core targets), `humanoid_anatomy.kcbase` (anatomy targets, loaded only when a body needs them) and `humanoid_young.kcbase` (the youngest ages, loaded only when young ages are on), and the `wear/` and `parts/` folders below. |
| `--mh`, `--faceunits`, `--system` | required | The MakeHuman package, its face units and its system assets. |
| `--wear-list FILE` | none | Converts the listed MakeHuman clothes and hair from the `--system` package into `OUT_DIR/wear/` (`<id>.kwear` and its textures). One item per line, `<id> <kind> <asset>`: an id of `a-z`, `0-9` and `_`; a kind of `clothing`, `hair`, `eyebrows` or `eyelashes`; the `.mhclo` path under the package's `assets/` folder without the extension. `#` starts a comment. The engine's list is `tools/charbase/wear.list`. At most 16 items are worn at once. |
| `--licences DIR` | none | With `--wear-list`: writes `DIR/makehuman-assets.txt`, crediting the base's packages, the system meshes and every converted item (label, author and licence from the package's `manifest.json`). |
| `--parts DIR` | none | Building a base: compiles each part folder in `DIR` (`<id>/part.kpart` and its glb) against it, into `OUT_DIR/parts/<id>.kpb`. The engine's parts are `assets/character/parts/`. With `--base`: one part folder, or a folder of them, compiled against that base into `--out`. A part that doesn't fit the base stops the run with a message naming it. |
| `--emit-proxy-table FILE` | none | Also writes the stand-ins' rest table (`engine/character/char_proxy_rest.inc`, committed) from the base. |
| `--base DIR` | none | Reads an existing base from `DIR` instead of building one, for `--parts`, `--wear`, `--emit-proxy-table` or `--emit-part-guide`. Not with `OUT_DIR`, `--mh`, `--faceunits`, `--system`, `--wear-list` or `--licences`. |
| `--wear SRC` | none | With `--base`: searches `SRC` and its folders for `.mhclo` files and compiles each (its file name is the item's id; an optional `licence` file beside it gives `licence:`, `author:`, `label:` and `kind:`) into `--out`. |
| `--out DIR` | none | With `--base` and `--parts` or `--wear` (and needed by them): receives `parts/`, `wear/`, `licences.txt` (each item's label, author, licence and source) and `credits.txt` (a line per item). A project's folder is `.klyto/cooked/character/project/`. |
| `--emit-part-guide FILE` | none | With `--base`: writes the template body, its rings and its joints as JSON, which the part scripts in `tools/blender/parts/` read. The editor writes the same file with **Tools > Export Part Guide...**. |

It prints the vertex, face and target counts, the file sizes and a hash;
the same packages give the same bytes on every platform. Exit codes: `0`
written, `1` failed (a missing package, an unwritable file, a wear item or
part that doesn't convert), `2` usage error, including a combination of
options that doesn't go together, with a message saying why.

### klyto-screenshots {#klyto-screenshots}

Renders the screenshots of the README and of this manual offscreen. It is
built and run by `zig build screenshots` (or `tools/screenshots.sh`) and
not installed.

```text
klyto-screenshots OUT_DIR [--set readme|docs] [--example DIR] [--only NAMES] [--slangc=PATH]
                  [--look "WORLD CELL_X EX EY EZ AX AY AZ"]
```

| Argument | Default | What it does |
| --- | --- | --- |
| `OUT_DIR` | required | Where the PNG files go. |
| `--set S` | `readme` | `docs`: the manual's shots (`apps/screenshots/docs_*.c`, framed as `docs/manual/images/WANTED-*.md` describes). |
| `--example DIR` | `examples/jac` | The project to render, copied to `$TMPDIR/klyto-screenshots` first. |
| `--only NAMES` | all | Shot names separated by commas; `NAME*` matches by prefix. |
| `--slangc=PATH` | `$KLY_SLANGC` or `PATH` | The shader compiler, for shader-graph shots. |
| `--look "..."` | off | Render one view instead: eye `EX EY EZ` looking at `AX AY AZ`, zone-local metres in the zone at cell `(CELL_X, 0, 0)` of `WORLD`. |

## Environment variables {#environment}

Variables the engine and its programs read. You rarely need any of them
with an installed editor, which finds its toolchain next to itself.

| Variable | Read by | Meaning |
| --- | --- | --- |
| `ZIG` | script and module builds | The `zig` that compiles scripts and game modules. Default: the install's `toolchain/zig`, else `zig` on `PATH`. |
| `KLY_INCLUDE_DIR` | script and module builds | The engine's `include/` folder. Default: the install's (or `zig-out/include`). Without one the player logs `runtime: no engine include directory for module builds (set KLY_INCLUDE_DIR)`. |
| `KLY_SLANGC` | shader graphs, custom shift effects, game builds | The Slang compiler. Default: the install's `toolchain/slang`, else `slangc` on `PATH`. Without one the Shader Graph panel says *slangc not found: set KLY_SLANGC to compile*. |
| `KLY_PLAYERS_DIR` | game builds | A folder of players, `<target>/klyto-player[.exe]`. |
| `KLY_LICENSES_DIR` | game builds | The engine licence folder a build ships. |
| `KLY_CHAR_BASE_DIR` | runtime, editor | A folder holding `humanoid.kcbase` (and its anatomy and young files), used when the project has no cooked character base. Without either, the install's `share/klytotech/character`; with none at all, characters stay stand-ins and one error is logged. |
| `KLY_BLENDER` | asset import | The Blender executable that exports `.blend` files when the editor's **Tools > Blender Location...** is empty. Default: found on `PATH` and in the usual install places. |
| `KLY_BLENDER_SCRIPT` | asset import | The export script. Default: the install's `share/klytotech/blender/blend_export.py`, or `tools/blender/blend_export.py` in a checkout. |
| `CC` | module builds with clang | Used when it names clang. Builds use `zig cc`, so this rarely matters. |
| `KLY_HEADLESS` | platform | `1`: never open a window (SDL's offscreen driver). |
| `KLY_NATIVE_FULLSCREEN` | platform | `1`: real full screen on WSLg, where full screen is otherwise a borderless window (see [Known issues](reference/known-issues)). |
| `KLY_RHI_VALIDATION` | Vulkan device | `1` turns the Khronos validation layer on, `0` off. Debug builds ask for it when it is installed. |
| `KLY_RECONNECT_SECONDS` | klyto-player | How long to wait for a lost display. Default 30; `0` quits at once. |
| `KLY_RECONNECT_TICK` | klyto-player | Anything but empty or `0`: `--tick-while-lost`. |
| `XDG_CONFIG_HOME`, `HOME`, `APPDATA` | editor, game builds | Where the config folder is. |
| `TMPDIR` (`TEMP` on Windows) | shader compiles, klyto-screenshots | Scratch folder; default `/tmp`. |
| `KLY_PLAY_SHM` | play-mode process | Internal. |

Vulkan's own variables work as usual: `VK_ICD_FILENAMES` picks a driver,
for example Mesa's lavapipe for rendering on the CPU.

## Next

- [Determinism rules](reference/determinism): recording and verifying replays.
- [Build steps](reference/build): building the engine, and what a game build contains.
- [File formats](reference/formats): the files these tools read and write.
