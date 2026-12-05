---
title: Command line
summary: Every flag of klyto-player, klyto-editor, klyto-example-jac, klyto-charbase and klyto-screenshots, with defaults, exit codes and the environment variables the engine reads.
---

`zig build` installs the executables into `zig-out/bin/` (`.exe` on
Windows). `klyto-screenshots` is the exception: it is built and run by
`zig build screenshots` and not installed (see [Build steps](reference/build)).

Arguments are parsed exactly as written below: a flag that takes a value
takes the next argument (`--ticks 600`, not `--ticks=600`), except
`klyto-screenshots --slangc=PATH`.

## klyto-player {#player}

Runs a project: the game as a player would see it, or headless for tests,
recordings and benchmarks. `apps/player/main.c` only forwards to
`kly_player_main` (`engine/runtime/runtime_cli.c`), so the editor's play
mode and the tests drive the same code.

```text
klyto-player [PROJECT] [--headless] [--ticks N] [--workers N]
             [--record FILE | --replay FILE [--verify]] [--load SAVE] [--save SAVE]
             [--modules [--hot-reload]] [--no-ui] [--font FILE]... [--tick-while-lost]
             [--bench] [--quiet]
```

| Argument | Default | What it does |
| --- | --- | --- |
| `PROJECT` | none | The project directory (the one holding `project.kproj`). The first argument that doesn't start with `-`. Without it the runtime runs an in-memory scaffold, not a project. |
| `--headless` | off | No window, no renderer, no audio, no game UI. Runs `--ticks` ticks as fast as it can and exits. |
| `--ticks N` | headless: 600; replay: to the end of the recording; windowed: no limit | Stop after N simulation ticks. With a window it stops once the tick index reaches N. |
| `--workers N` | the runtime's default | Worker threads for the job system. `0` runs everything on the calling thread. Results are the same on any count. |
| `--record FILE` | off | Record the session: `FILE` holds the input actions per tick, `FILE.khash` the per-tick state digests. Cannot be combined with `--replay`. |
| `--replay FILE` | off | Play a recorded session back instead of reading the keyboard and gamepad. |
| `--verify` | off | With `--replay`: compare the state digest every tick against the recording and report the first divergence. Needs `--replay`. |
| `--load SAVE` | new game | Start from a save file instead of a new game. |
| `--save SAVE` | off | Write a save file when the run ends. |
| `--modules` | off | Build the project's game modules (`module` nodes in `project.kproj`) with `zig cc` and load them. Without it, components defined by game code are skipped with a warning. |
| `--hot-reload` | off | Implies `--modules`; rebuilds and swaps a module when its sources change. |
| `--no-ui` | off | No game UI (HUD, options screen) even with a window. |
| `--font FILE` | the project's `ui/fonts` | A font file for the game UI. Repeat for up to four fonts. |
| `--tick-while-lost` | off | When the display server goes away, keep ticking without a window while reconnecting, instead of pausing. Same as `KLY_RECONNECT_TICK=1`. |
| `--bench` | off | Print `N ticks, X ms per tick` at the end. |
| `--quiet` | off | Log warnings and errors only, and don't print the tick count or `replay verified`. |

A replay must start the way its recording did: a new game, or the same
`--load SAVE`.

In a window, **Esc** opens and closes the options screen (unless
`--no-ui`); closing the window ends the run.

**Output and exit codes.** A normal run ends by printing `N ticks`. A
verified replay prints `replay verified: N ticks`. Exit codes: `0` success,
`1` error (bad arguments, the project failed to load, a file couldn't be
read or written), `2` replay divergence:

```text
klyto-player: replay diverged at tick TICK: COMPONENT of entity GUID (expected HASH, got HASH)
```

Messages from argument parsing:

| Message | Cause |
| --- | --- |
| `klyto-player: bad argument "X"` | An unknown flag, a flag missing its value, or a second `PROJECT`. The usage text follows. |
| `klyto-player: --record and --replay are exclusive` | Both given. |
| `klyto-player: --verify needs --replay` | `--verify` alone. |
| `klyto-player: no window; use --headless` | No display or no Vulkan window could be created. |
| `klyto-player: could not start a new game` | The project has no zone to start in (`runtime: the project has no zone to start in`). |
| `klyto-player: could not start SAVE` | The save named by `--load` didn't load. |
| `klyto-player: the display was lost; reconnecting (up to 30 s, paused)` | The X server went away; see `KLY_RECONNECT_SECONDS`. |

Examples:

```sh
zig-out/bin/klyto-player examples/jac                        # play in a window
zig-out/bin/klyto-player examples/jac --headless --ticks 600 --bench
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player examples/jac --hot-reload
zig-out/bin/klyto-player examples/jac --headless --ticks 600 --record session.rec
zig-out/bin/klyto-player examples/jac --headless --replay session.rec --verify
zig-out/bin/klyto-player examples/jac --headless --ticks 300 --save slot1.ksave
zig-out/bin/klyto-player examples/jac --headless --load slot1.ksave --ticks 300
```

## klyto-editor {#editor}

The editor (`apps/editor/main.c`).

```text
klyto-editor [--project DIR] [--safe-mode] [--light] [--theme FILE]
klyto-editor --screenshot OUT.png [--project DIR] [--frames N]
klyto-editor --play-child SHM
```

| Argument | Default | What it does |
| --- | --- | --- |
| `--project DIR` | none: the welcome screen | Open this project at start. |
| `--safe-mode` | off | Load no extensions. The welcome screen says *Safe mode: extensions are disabled* and the Extensions panel *Safe mode: every extension is disabled.* |
| `--light` | dark | Start with the light theme. **Tools > Toggle Light / Dark** switches at any time; the choice is saved in `editor.kdl`, and once it is saved it takes precedence over `--light` at the next start. |
| `--theme FILE` | the built-in `editor_theme.kstyle` | A theme file to use instead of the built-in one. A missing file logs `editor: theme FILE not found, using the built-in theme`; one that doesn't parse logs `editor: theme: LINE: ...; using the built-in theme`. Either way the editor carries on. |
| `--screenshot OUT.png` | off | Render the editor offscreen (no window) at 1280 x 800 after `--frames` frames, write a PNG and print the frame statistics. Exits 1 if there is no Vulkan device (`klyto-editor: no Vulkan device for offscreen rendering`). |
| `--frames N` | 3 | Frames to build before `--screenshot` captures. |
| `--play-child SHM` | | Internal: the play-mode child process the editor starts itself, attached to the shared memory `SHM`. You never run this by hand. |

Any other argument prints the usage line and exits with code 2.

Where the editor keeps its files:

| What | Where |
| --- | --- |
| Recent projects and the theme choice | `editor.kdl` in the config directory: `$XDG_CONFIG_HOME/klytotech`, else `~/.config/klytotech` on Linux; `%APPDATA%\Klytotech` on Windows |
| Extensions | `<directory of the executable>/../extensions` (`zig-out/extensions/` after a build) |
| Extension copies while loaded | `ext-cache` in the config directory |
| The dock layout of a project | `<project>/.klyto/editor_layout.kdl` |

The **Location** field of New Project starts at the config directory; type
another path there for your projects.

## klyto-example-jac {#example-jac}

Regenerates the example project (`apps/example-jac/main.c`,
`examples/jac/gen_jac.c`).

```text
klyto-example-jac [DIR]
klyto-example-jac --art DIR DEP=PATH...
```

| Form | What it does |
| --- | --- |
| `klyto-example-jac` | Writes the example into `examples/jac` (relative to the working directory) and prints `wrote examples/jac`. |
| `klyto-example-jac DIR` | Writes it into `DIR`. |
| `klyto-example-jac --art DIR DEP=PATH...` | Installs fetched art packs into `DIR/assets/thirdparty`: each `DEP=PATH` names a pack and the directory it was fetched to. This is what `zig build example-assets -Dfetch-art` runs; you don't normally run it yourself. |

Exit codes: `0` written, `1` a file couldn't be written
(`klyto-example-jac: failed to write DIR`) or a pack failed to install,
`2` a malformed `DEP=PATH`.

:::warn
**Regenerating overwrites the example.** Edits you made to
`examples/jac` in the editor are replaced by what `gen_jac.c` writes.
:::

## klyto-charbase {#charbase}

Generates the character creator's base files (`apps/charbase/main.c`).
`zig build charbase` runs it and installs the result into
`zig-out/share/klytotech/character`; the files are never committed.

```text
klyto-charbase <out-dir> [--seed N] [--variation MM]
```

| Argument | Default | What it does |
| --- | --- | --- |
| `<out-dir>` | required | Created if missing. Receives `humanoid.kcbase` (template, skeleton, shape and expression targets) and `humanoid_anatomy.kcbase` (the anatomy targets, loaded by games only when nudity is enabled). |
| `--seed N` | 0 (no variation) | Seed of the template's surface variation. Decimal, or hexadecimal with `0x`. |
| `--variation MM` | 0 (none) | Amplitude of that variation in millimetres. |

It prints the vertex, triangle, joint and target counts and a hash. The
same seed and generator version give the same bytes on every platform.
Exit codes: `0` written, `1` the directory or files couldn't be written,
`2` usage error.

## klyto-screenshots {#screenshots}

Renders the screenshots of the README and this manual offscreen
(`apps/screenshots/main.c`). It is a developer tool built beside the tests;
run it through `zig build screenshots` or `tools/screenshots.sh`.

```text
klyto-screenshots OUT_DIR [--example DIR] [--only NAME] [--slangc=PATH] [--look VIEW]
```

| Argument | Default | What it does |
| --- | --- | --- |
| `OUT_DIR` | required | Where the PNG files go. `zig build screenshots` passes `-Dshots-dir`, default `docs/images`. |
| `--example DIR` | `examples/jac` | The project to render. It is copied to `$TMPDIR/klyto-screenshots` first (without `.klyto/` and `settings.user`), so its caches never land in the repository. |
| `--only NAME` | all | One shot: `meadow`, `nature`, `hall`, `sky`, `pond`, `characters`, `editor`, `shader-graph` or `timeline`. |
| `--slangc=PATH` | `slangc` on `PATH` | The shader compiler, for the shader-graph shots. Sets `KLY_SLANGC`. |
| `--look "WORLD CELL_X EX EY EZ AX AY AZ"` | off | Render one extra view instead of the shots: eye `EX EY EZ` looking at `AX AY AZ` (zone-local metres in the zone at cell `(CELL_X, 0, 0)` of `WORLD`), saved as `NAME.png` with `--only`, else `look.png`. |

Review variables, read only by this tool: `KLY_SHOT_FRAMES=n` (time n more
frames), `KLY_SHOT_BARE=1`, `KLY_SHOT_HAIR`, `KLY_SHOT_SHAPE`,
`KLY_SHOT_POSE`, `KLY_SHOT_VIEWS` and `KLY_SHOT_SUN` (other looks and
cameras for the character lineup; their formats are in the comments of
`apps/screenshots/main.c`).

## Environment variables {#environment}

Variables the engine and its executables read (`getenv` in `engine/` and
`apps/`). The scripts in `tools/` read more; see
[Build steps](reference/build#scripts).

| Variable | Read by | Meaning |
| --- | --- | --- |
| `ZIG` | runtime, editor play mode | The `zig` used to build game modules. Default: `zig` on `PATH`. |
| `KLY_INCLUDE_DIR` | runtime, editor play mode | The engine's `include/` directory, for game module builds. Without it the player logs `runtime: no engine include directory for module builds (set KLY_INCLUDE_DIR)`; the editor falls back to `<prefix>/include` next to its executable (`zig-out/include`). |
| `CC` | module builds with clang | Used when it names clang; else `clang`. The runtime and editor build with `zig cc`, so this rarely matters. |
| `KLY_SLANGC` | runtime, editor, tools | The Slang compiler for shader graphs and custom world-shift composites. Default: `slangc` on `PATH`. Without one the Shader Graph panel shows *Generated (slangc not found: set KLY_SLANGC to compile)*. |
| `KLY_CHAR_BASE_DIR` | runtime, editor | A directory holding `humanoid.kcbase` (and `humanoid_anatomy.kcbase`), used when the project has no cooked character base. Without either the base is generated in the background. |
| `KLY_BLENDER` | asset import | The Blender executable that exports `.blend` files. Default: `blender` on `PATH`. |
| `KLY_BLENDER_SCRIPT` | asset import | The export script. Default: `tools/blender/blend_export.py` under the project or the working directory (or up to three levels above it). |
| `KLY_HEADLESS` | platform | `1` forces SDL's offscreen video driver: no window ever opens. |
| `KLY_NATIVE_FULLSCREEN` | platform | `1` asks for a real X11 full-screen switch on WSLg, where full screen is otherwise emulated with a borderless window (see [Known issues](reference/known-issues)). |
| `KLY_RHI_VALIDATION` | Vulkan device | `1` turns the Khronos validation layer on, `0` off. Debug builds ask for it by default; it is used only if installed (else `rhi: VK_LAYER_KHRONOS_validation requested but not installed`). |
| `KLY_RECONNECT_SECONDS` | klyto-player | How long to wait for a lost display to come back. Default 30; 0 quits at once. |
| `KLY_RECONNECT_TICK` | klyto-player | Anything but empty or `0`: keep ticking while the display is lost (`--tick-while-lost`). |
| `KLY_PLAY_SHM` | play-mode child | The shared memory name when `--play-child` is given none. Internal. |
| `XDG_CONFIG_HOME`, `HOME`, `APPDATA` | klyto-editor | Where the config directory is. |
| `TMPDIR` (`TEMP` on Windows) | klyto-screenshots, shader compiles | Scratch directory; default `/tmp`. |

Vulkan's own variables work as usual: `VK_ICD_FILENAMES` picks a driver
(for example Mesa's lavapipe for CPU rendering), as the test notes in
[Conventions](contrib/conventions) describe.

## Next

- [Install and run the example](start/install): the commands above in order.
- [Deterministic replays](gameplay/replays): recording and verifying sessions.
- [Build steps](reference/build): `zig build` steps, options and the scripts in `tools/`.
- [Hot reload](gameplay/hot-reload): what `--hot-reload` does to your module.
