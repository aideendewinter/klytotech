---
title: Package your game
summary: Lay out a folder that runs your game on a machine without the engine's checkout, by hand, for Linux and Windows.
time: 45 minutes
needs: A project that plays in the editor, the engine built from source, a second machine or a clean user account to test on
platforms: Linux, Windows
---

Klytotech has no packaging command yet. Nothing in the editor or the build
exports a game. You make the folder yourself from what the build produces and
from your project, and this page shows how. At the end you will have one
folder per platform that holds the player executable, your project, the
files the runtime reads when it runs, a launcher script, and the license
files. You copy it to another machine and the game starts with a
double-click.

:::warn
**Packaging is manual for now.** Every step here copies files by hand. The
layout follows what the runtime opens today (`engine/runtime/`), and it may
change once a packaging step exists. Unfinished work is listed in
[Known issues](reference/known-issues).
:::

## How a game runs today

A shipped game is the player, `klyto-player`, pointed at your project folder.
The player is the same program you use during development
(`apps/player/main.c` passes its arguments to `kly_player_main`). It reads the
project's source files directly: `project.kproj`, the `.kworld` and `.kzone`
files, `assets/` and the rest. Before the first tick it cooks any asset whose
cooked copy in `.klyto/cooked/` is missing or stale. You can't ship cooked data
on its own yet, so your source assets go into the package too.

Your gameplay code is the part that needs a decision. The player loads game
modules in one of two ways:

| | Route A: the stock player | Route B: your own launcher |
| --- | --- | --- |
| How the module gets in | `klyto-player --modules` compiles `src/<module>/*.c` with `zig cc` at every start | The module's source is compiled into the executable (`KlyRuntimeDesc.static_modules`) |
| Needs on the player's machine | Zig 0.17.1 and the engine headers, shipped in your folder | Nothing extra |
| Module build | Always Debug (`-O0 -g`, UBSan in trap mode): see `engine/module/module_build.c` | Optimised along with the engine |
| Window title | `Klytotech` (fixed in `engine/runtime/runtime_cli.c`) | Yours |
| Work | Copy files | Add an app to `build.zig` and write a `main.c` (about 80 lines) |

A project without game modules (no `module` line in `project.kproj`) needs
neither: skip the module steps of route A.

:::note
**Prebuilt module libraries.** The stock player can't load a module library
you compiled ahead of time. With `--modules` it builds a new one into
`<project>/.klyto/bin/<name>.<n>.so` (or `.dll`) at every start, and without
`--modules` it loads none. The public API has `kly_runtime_load_module(rt,
name, path)`, which opens a library you name, so a launcher of your own could
ship a prebuilt `.so` or `.dll` instead of the source. No test or app in the
engine does that yet, so this page uses the static route, which
`tests/test_story.c` exercises.
:::

## What the runtime opens

These are all the files the runtime opens for a project, from the paths in
`engine/runtime/`, `engine/world/`, `engine/assets/` and `engine/module/`.
Everything is relative to the project folder unless marked otherwise.

| Path | Read or written | Needed |
| --- | --- | --- |
| `project.kproj`, `links.klinks` | read | Always |
| `worlds/<W>/<W>.kworld`, `worlds/<W>/zones/*.kzone`, `worlds/<W>/terrain/*.kterr` | read | Always |
| `tilesets/*.ktiles` | read | If you use tiles |
| `assets/**` and their `.kmeta` sidecars | read (scanned and cooked) | Always |
| `.klyto/cooked/` | read and written | Created on first run. Ship it so the first start doesn't cook |
| `.klyto/cooked/character/humanoid.kcbase`, `humanoid_anatomy.kcbase` | read (written if generated) | If the project has `.kchar` assets |
| `shaders/compiled/*.spv` | read | If you use shader-graph materials or custom shift composites |
| `.klyto/shaders/` | written | Created on first run |
| `ui/hud.kui`, `ui/*.kstyle`, `ui/fonts/*.ttf` / `*.otf` | read | If the game has a HUD (with a window) |
| `input.kdl` | read | Optional: the default input map is used without it |
| `settings.user` | read | Optional: the player's graphics settings (see [Settings and performance](ship/performance)) |
| `src/<module>/*.c` and `*.h`, or `src/<module>.c` | read, compiled | Route A only |
| `.klyto/bin/<module>.<n>.so` / `.dll` | written | Route A only |
| `assets/**/*.blend` | exported through Blender | Never ship these (see [step 5](#5-copy-the-project)) |
| `$KLY_CHAR_BASE_DIR/humanoid.kcbase` | read | Fallback for the character base |

Two things follow from this table:

- **The game folder must be writable.** The asset database creates
  `.klyto/cooked/` when it opens, shader graphs and modules write into
  `.klyto/`, and route A builds the module there. Don't install into
  `C:\Program Files` or `/opt` unless the user owns the folder.
- **Your source assets ship.** There is no cooked-only layout yet.

Nothing else is read at run time. The built-in shaders are compiled into the
executable (`build_deps.zig`, the `shaders` set). The editor's fonts are
linked into the editor only. SDL3, Jolt, FreeType, HarfBuzz and the other
libraries are linked statically. On Linux, `klyto-player` depends only on
`libc` and `libm`. The Vulkan loader and the display libraries are opened at
run time.

## Build the pieces

:::steps
### Build the player optimised
On your development machine, in the engine checkout:

```sh
zig build -Doptimize=ReleaseFast
```

`zig-out/bin/klyto-player` is the player. The same command also installs the
engine headers into `zig-out/include/kly/`, which route A needs.

### Cross-compile it for Windows
Still on Linux, build the Windows player into a separate prefix so it doesn't
overwrite the Linux one:

```sh
zig build -Doptimize=ReleaseFast -Dtarget=x86_64-windows-gnu -p zig-out/windows
```

You should see `zig-out/windows/bin/klyto-player.exe`. On a Windows machine,
`zig build -Doptimize=ReleaseFast` builds it natively instead. Building for
macOS isn't supported (see [Install and run the example](start/install)).

### Generate the character base
Skip this step if your project has no `.kchar` assets. The character creator
builds every body from a generated base. Generate it once:

```sh
zig build charbase -Doptimize=ReleaseFast
```

This writes `zig-out/share/klytotech/character/humanoid.kcbase` and
`humanoid_anatomy.kcbase`. The generator is deterministic, so the files are
the same on every platform and you can copy them into both packages. If the
runtime finds no base, it logs `runtime: no cooked character base; generating
it in the background` and generates one at startup. That works, but the
player sees placeholders until it is done.

### Compile the shader graphs once
Open the project in the editor and let every material compile. Each time a
graph compiles, its SPIR-V is copied into the project's `shaders/compiled/`
folder (`engine/shadergraph/sg_compile.c`), and a copy of the project that
has those files never needs `slangc`. Custom world-shift composites (`.kfx`
files that name their own `composite`) work the same way through
`kly_runtime_compile_shift_shader`.

The check that matters: `shaders/compiled/` should have a `.spv` file for
every graph. In the example it holds two.
:::

## Lay out the folder

The layout below is a suggestion; nothing in the engine requires these names
except the project's own contents. `game/` is your project folder.

```text
MyGame-linux/
  run.sh                     launcher (you write it)
  klyto-player               the player
  game/                      your project folder
    project.kproj
    links.klinks
    input.kdl
    settings.user            optional: your default graphics preset
    worlds/ tilesets/ assets/ ui/ shaders/compiled/ src/
    .klyto/cooked/           cooked assets and character/*.kcbase
  engine/include/kly/        route A: engine headers for the module build
  zig/                       route A: the Zig 0.17.1 distribution
  licenses/                  LICENSE, LINKING-EXCEPTION, third-party notices
  SOURCE.txt                 where to get the engine's source
```

The Windows folder is the same with `klyto-player.exe` and `run.bat`.

:::steps
### Make the folder and copy the player
```sh
mkdir -p MyGame-linux MyGame-windows
cp zig-out/bin/klyto-player MyGame-linux/
cp zig-out/windows/bin/klyto-player.exe MyGame-windows/
```

### Copy the project {#5-copy-the-project}
Copy your project folder as `game/`, leaving out what only development
needs:

```sh
rsync -a --exclude '.klyto/bin' --exclude '.klyto/editor_layout.kdl' \
      --exclude '*.blend' --exclude 'settings.user' \
      path/to/MyGame/ MyGame-linux/game/
```

- `.klyto/bin/` holds your development builds of the module. Route A makes
  new ones; route B doesn't need them.
- `.klyto/editor_layout.kdl` is the editor's window layout.
- `*.blend` files are exported through Blender whenever they look changed
  (`engine/module/module_blend.c` runs `blender --background ...`). Keep their
  `<file>.blend.export/` folders. Those hold the exported `.glb` and `.kanim`
  files that the asset database imports. Leave the `.blend` sources out so that
  a player's machine never tries to run Blender.
- Leave out your own `settings.user`. If you want a default preset, write
  one on purpose (see [Settings and performance](ship/performance#ship-a-default)).

If you ship route B, you can also leave `src/` out: the code is inside the
executable.

### Put the character base where the runtime looks
```sh
mkdir -p MyGame-linux/game/.klyto/cooked/character
cp zig-out/share/klytotech/character/*.kcbase MyGame-linux/game/.klyto/cooked/character/
```

The runtime reads `<project>/.klyto/cooked/character/humanoid.kcbase` first
(`engine/runtime/runtime_char.c`). Setting the environment variable
`KLY_CHAR_BASE_DIR` to a folder holding the two files works as well.

### Copy the license files
```sh
mkdir -p MyGame-linux/licenses
cp LICENSE LINKING-EXCEPTION MyGame-linux/licenses/
```

Add the third-party notices from [Credits and attribution](ship/credits),
and a `SOURCE.txt` saying where the engine's source is, as
[The license, explained](ship/license) describes.

### Copy the Windows folder
Repeat the last three steps for `MyGame-windows/`, or copy `game/` and
`licenses/` across. The project files are plain text and the cooked data is
written by the engine's own code. Run the Windows player once on the
finished folder (see [Test on a clean machine](#test-on-a-clean-machine)),
so that `.klyto/cooked/` matches the Windows build.
:::

## Route A: ship Zig with the game

Route A uses the stock player. The module is compiled on the player's machine
at every start, so the package carries a compiler.

:::steps
### Copy the engine headers
```sh
mkdir -p MyGame-linux/engine/include
cp -r zig-out/include/kly MyGame-linux/engine/include/
```

The module build passes `-I<this folder>` and `-I<project>/src`
(`engine/runtime/runtime_modules.c`). Your module includes `kly/module.h`
and the other public headers from here.

### Copy Zig
Unpack the Zig 0.17.1 archive for each target into the package as `zig/`.
Use the Linux tarball for the Linux folder and the Windows zip for the
Windows folder (see [Install and run the example](start/install) for the
URLs):

```sh
tar -xf zig-x86_64-linux-0.17.1.tar.xz
mv zig-x86_64-linux-0.17.1 MyGame-linux/zig
```

Unpacked, the Linux distribution is about 400 MB. Zig is MIT-licensed.
Include its `LICENSE` file in `licenses/` (see [Credits and attribution](ship/credits)).

### Write the Linux launcher
`MyGame-linux/run.sh`:

```sh
#!/bin/sh
# Runs the game from this folder, wherever it was unpacked.
cd "$(dirname "$0")" || exit 1
export ZIG="$PWD/zig/zig"
export KLY_INCLUDE_DIR="$PWD/engine/include"
exec ./klyto-player game --modules "$@"
```

```sh
chmod +x MyGame-linux/run.sh MyGame-linux/klyto-player
```

`ZIG` names the compiler and `KLY_INCLUDE_DIR` the headers. These are the
two variables the module build reads. `"$@"` passes on any extra arguments,
such as `--workers 2`.

### Write the Windows launcher
`MyGame-windows\run.bat`:

```text
@echo off
rem Runs the game from this folder, wherever it was unpacked.
cd /d "%~dp0"
set "ZIG=%~dp0zig\zig.exe"
set "KLY_INCLUDE_DIR=%~dp0engine\include"
klyto-player.exe game --modules %*
```

`%~dp0` is the folder the `.bat` file is in, with a trailing backslash.

### What just happened
At start, `klyto-player --modules` reads the `module` lines of
`project.kproj`. For each module it collects `game/src/<name>/*.c` (sorted)
and runs:

```text
zig cc -shared -fPIC -std=c17 -fvisibility=hidden -ffp-contract=off -fno-fast-math
       -O0 -g -fsanitize=undefined -fsanitize-trap=undefined
       -Igame/src -I<KLY_INCLUDE_DIR> game/src/<name>/*.c -o game/.klyto/bin/<name>.<n>.so
```

Then it loads the library before any zone, because zone files use the
module's components. The flags come from `kly_module_build_argv`. The build
is always the Debug one: `build_and_open` sets `.debug = true`, and the
player has no flag to change it. The first start also fills Zig's own cache
in the user's home folder, so it takes longer than later starts.
:::

## Route B: compile the module into a launcher

Route B builds an executable of your own that contains the engine and your
module, the way `tests/test_story.c` runs the example's story without a
compiler. The player's machine needs no Zig. Your engine checkout gets one
more app in `build.zig`.

:::steps
### Add the app to build.zig
In the `apps` list near the top of `build.zig`, add your launcher next to
`klyto-player`:

```zig
const apps = .{
    .{ "klyto-player", .{"apps/player/main.c"} },
    .{ "klyto-example-jac", .{ "apps/example-jac/main.c", "examples/jac/gen_jac.c" } },
    .{ "jac", .{"apps/jac/main.c"} },
};
```

Apps are compiled with the engine's warning flags, including `-Werror`, so
your module must compile cleanly under `-Wall -Wextra -Wshadow
-Wstrict-prototypes -Wvla`.

### Include the module's source
In `apps/jac/main.c`, define `KLY_MODULE_STATIC` and include the module's
source. With the define, `KLY_MODULE_USES` declares nothing and the module
shares the engine's component ids (`include/kly/module.h`):

:::snippet snippets/ship-launcher.c#static-module
:::

The name in the table must match the `module` line in `project.kproj`. The
runtime opens a static module whose name matches and never builds that one
(`open_static` in `runtime_modules.c`). Each module defines its own
`kly_module_load`, so two modules can't be included into one file this way.
For more than one module, rename their entry points.

### Open a window with your title
:::snippet snippets/ship-launcher.c#window
:::

### Create the runtime with the static module
:::snippet snippets/ship-launcher.c#runtime
:::

These are the fields `klyto-player` sets, plus `static_modules`. Leave
`build_modules` off: the runtime then never looks for a compiler.

### Run the frame loop
:::snippet snippets/ship-launcher.c#loop
:::

This is the player's windowed loop, without replays, saves on exit or the
lost-display reconnect (see `engine/runtime/runtime_cli.c` if you want them).

### Build it for both platforms
```sh
zig build -Doptimize=ReleaseFast
zig build -Doptimize=ReleaseFast -Dtarget=x86_64-windows-gnu -p zig-out/windows
```

Copy `zig-out/bin/jac` and `zig-out/windows/bin/jac.exe` into the packages in
place of `klyto-player`. Leave out `zig/`, `engine/include/` and `game/src/`.

### Write the launchers
The launcher takes the project folder as its first argument and defaults to
`game`, so the scripts only set the working folder:

```sh
#!/bin/sh
cd "$(dirname "$0")" || exit 1
exec ./jac game "$@"
```

```text
@echo off
cd /d "%~dp0"
jac.exe game %*
```
:::

The full file is `docs/manual/snippets/ship-launcher.c` in the engine
repository.

:::note
**Changing `build.zig` changes the engine.** When you distribute the game,
publish this change with the engine's source. It is one line, but it is
part of the Corresponding Source (see [The license, explained](ship/license)).
Your `main.c` and your module use only the public headers, so they stay
yours.
:::

## Test on a clean machine {#test-on-a-clean-machine}

Your development machine finds things a player's machine doesn't have: `zig`
on `PATH`, `slangc`, Blender, the engine checkout three folders up (the
Blender export script is looked for in parent folders). Test the package
somewhere that has none of them.

:::steps
### Get a clean machine
Use a virtual machine, a fresh user account, or a friend's computer. It
needs a Vulkan 1.3 driver: on Linux, `libvulkan1` and a driver (Mesa's
`mesa-vulkan-drivers` includes `lavapipe`, which renders on the CPU); on
Windows, `vulkan-1.dll` comes with current GPU drivers. Make sure `zig`,
`slangc` and `blender` are **not** on `PATH`.

### Unpack into a path with a space
Copy the folder to something like `~/Games/My Game/` or `C:\Users\you\My
Games\MyGame\`. A path with a space catches quoting mistakes in the
launcher.

### Start it headless first
From a terminal in the package folder (route A shown; for route B, run your
launcher executable with the same flags):

```sh
ZIG="$PWD/zig/zig" KLY_INCLUDE_DIR="$PWD/engine/include" ./klyto-player game --modules --headless --ticks 600
```

You should see `600 ticks` as the last line. Then check the log above it:

- no `skipping unknown component` lines (the module ran),
- no `runtime: cook failed` (shift composites had their SPIR-V),
- no `runtime: no cooked character base` (the base was found).

### Start it with the launcher
Double-click `run.sh` (or run it from a terminal) or `run.bat`. The game's
window opens and the HUD draws. Press Escape: the generated options screen
opens. Walk to a material made with a shader graph and check it isn't drawn
with the plain built-in shader (the fallback when its SPIR-V is missing).

### Run it a second time
Close the game and start it again. The second start should be quicker:
nothing is cooked and, on route A, Zig's cache is warm. If it is just as
slow, something rewrites `.klyto/cooked/` each time: compare the folder
before and after.

### Copy the cooked folder back
After the first start on each platform, `game/.klyto/cooked/` matches that
build. Copy it back into the package you distribute so players skip the
cook.
:::

## Troubleshooting

**`klyto-player: no window; use --headless`.** SDL couldn't open a window:
no display (an SSH session, a container) or no video driver. Run from a
desktop session.

**`rhi: Vulkan loader not found` or `runtime: no Vulkan device; running
without a renderer`.** The machine has no Vulkan loader or no Vulkan 1.3
device. Install the GPU vendor's driver; on Linux, `libvulkan1` and
`mesa-vulkan-drivers`.

**`runtime: no engine include directory for module builds (set
KLY_INCLUDE_DIR)`** and then **`runtime: game module 'NAME' failed to
build:`** with `file not found` for `kly/module.h`. `KLY_INCLUDE_DIR` isn't
set or doesn't point at the folder that *contains* `kly/`. Check the
launcher's path.

**`compiler not found: ...`** or **`failed to start compiler: ...`** in the
build output. `ZIG` names a file that doesn't exist, or it isn't set and
there is no `zig` on `PATH`. On Windows, `ZIG` must end in `zig.exe`.

**`runtime: game module 'NAME' is not running`** and zones logging
`skipping unknown component "..."`. The player started without `--modules`,
or (route B) the name in your static module table differs from the
`module` line in `project.kproj`.

**`runtime: game module 'NAME' has no sources under src/`.** Route A was
packaged without `game/src/`. Route A needs the module sources.

**`runtime: cook failed: ... uses the custom composite "...", which has no
compiled SPIR-V in shaders/compiled and could not be compiled`.** A shift
effect's composite was never compiled on your machine, so its `.spv` file
isn't in `shaders/compiled/`. Trigger that world shift once in the editor or
the player on your development machine, then copy `shaders/compiled/` again.
The runtime refuses to start in this case.

**Materials look plain.** A shader graph's SPIR-V is missing, so the
material falls back to the built-in shader. `slangc` isn't there to compile
it. Copy `shaders/compiled/` from your project again after opening every
material in the editor.

**`blend: ...` errors at startup.** A `.blend` file made it into `assets/`.
Remove it and keep its `.blend.export/` folder.

**The game can't write its files** (cooking or the module build fails with
permission errors). The folder is read-only for this user. Move it
somewhere the user owns.

## Limitations

- There is no packaging command, no cooked-only data layout and no way to
  strip source assets.
- The stock player shows `Klytotech` as its window title and compiles
  modules in Debug.
- The options screen applies the player's choices but doesn't save them to
  `settings.user` (see [Settings and performance](ship/performance)).
- macOS is untested. See [Known issues](reference/known-issues).

## Next

- [The license, explained](ship/license): what you must publish with the
  package.
- [Credits and attribution](ship/credits): the notices that go into
  `licenses/`.
- [Settings and performance](ship/performance): a default preset and the
  player's options.
- [Your first game module](gameplay/first-module): how modules are written.
- [Command line](reference/cli): every `klyto-player` flag.
