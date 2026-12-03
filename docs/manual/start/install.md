---
title: Install and run the example
summary: Build Klytotech from source on Linux, Windows or WSL, play the example project, and record and verify a deterministic session.
time: 30 to 60 minutes (mostly the first build)
needs: Git, about 6 GB of free disk, a Vulkan 1.3 driver to see anything
platforms: Linux x86_64, Windows x86_64 (macOS and arm64 untested)
---

In this guide you build the engine, the editor and the player from source,
open the example project `examples/jac` in the editor, play it in a
window, and record a session that you then replay and verify tick by tick.
At the end you will have a working `zig-out/bin/` and know the commands
the rest of the manual uses.

Klytotech has no installer: you build it with Zig, which is both the build
system and the C/C++ compiler. `zig build` downloads and compiles
everything else (SDL3, Jolt Physics, Dear ImGui, FreeType, HarfBuzz,
Slang, fonts), so you need no system compiler, CMake, Python or Vulkan
SDK, and no admin rights.

| Host | Status |
| --- | --- |
| Linux x86_64 | Supported, tested in CI |
| Windows x86_64 | Supported, tested in CI |
| macOS | Untested: there is no prebuilt Slang for macOS, so `zig build` stops unless `slangc` from [Slang's releases](https://github.com/shader-slang/slang/releases) is on `PATH` |
| Linux or Windows on arm64 | Untested: needs `slangc` on `PATH` the same way |

## Install Zig

Klytotech needs Zig 0.17.x: exactly that minor version, because Zig's
build API changes between minor versions (`build.zig.zon` asks for at
least 0.17.1).

### Linux

:::steps
### Download and unpack Zig
Any directory works; this guide uses `~/.local/zig`:

```sh
mkdir -p ~/.local/zig && cd ~/.local/zig
curl -LO https://ziglang.org/download/0.17.1/zig-x86_64-linux-0.17.1.tar.xz
tar -xf zig-x86_64-linux-0.17.1.tar.xz
```

You now have `~/.local/zig/zig-x86_64-linux-0.17.1/zig`.

### Put it on PATH
```sh
export PATH="$HOME/.local/zig/zig-x86_64-linux-0.17.1:$PATH"
zig version
```

You should see `0.17.1`. Add the `export` line to `~/.profile` to keep it
for new shells.

### Install the Vulkan loader and a driver
To render, and for the GPU tests, you need the Vulkan loader and a
driver: your GPU vendor's, or Mesa's. On Debian or Ubuntu:

```sh
sudo apt install libvulkan1 mesa-vulkan-drivers
```

Mesa's `lavapipe` renders on the CPU, so it works without a GPU, in
containers and over SSH (slowly). Without any driver everything still
builds and the headless commands still run; only windows and GPU tests
are missing.
:::

### Windows

:::steps
### Download and unpack Zig
In PowerShell (no admin rights needed):

```powershell
mkdir $env:LOCALAPPDATA\zig-0.17.1; cd $env:LOCALAPPDATA\zig-0.17.1
$ProgressPreference = 'SilentlyContinue'  # much faster downloads in Windows PowerShell
Invoke-WebRequest https://ziglang.org/download/0.17.1/zig-x86_64-windows-0.17.1.zip -OutFile zig.zip
tar -xf zig.zip
```

### Put it on PATH
```powershell
$env:Path = "$env:LOCALAPPDATA\zig-0.17.1\zig-x86_64-windows-0.17.1;$env:Path"
zig version
```

You should see `0.17.1`. This lasts for the session; to keep it, add the
folder to your user `Path` (Start menu: *Edit environment variables for
your account*).

### Check the Vulkan runtime
`vulkan-1.dll` comes with current NVIDIA, AMD and Intel graphics
drivers; nothing else is needed. Run all the commands below from
PowerShell or cmd in the checkout. The executables are
`zig-out\bin\klyto-player.exe` and so on; forward slashes work too.
:::

## Build the engine

:::steps
### Clone the repository
```sh
git clone https://github.com/aideendewinter/klytotech
cd klytotech
```

### Run the first build
```sh
zig build
```

The first build downloads the dependencies (about 700 MB unpacked into
`zig-pkg/` in the checkout, 200 MB more in Zig's global cache), compiles
Jolt Physics and the rest, and compiles the engine's shaders with Slang.
Expect several minutes on a fast machine, longer on a small one. Later
builds are incremental.

When it finishes, `zig-out/bin/` holds `klyto-player`, `klyto-editor`,
`klyto-example-jac` and `klyto-charbase`, and `zig-out/extensions/` the
example editor extension.

### Optional: an optimised build
```sh
zig build -Doptimize=ReleaseFast
```

The default is a Debug build: assertions on, slower. For playing and
benchmarking, ReleaseFast is the one to use. Both install into the same
`zig-out/`, the last one built wins.

### Optional: run the tests
```sh
zig build test
```

The first test run takes from several minutes on a fast machine to most
of an hour on four cores. Suites that need a GPU skip their GPU cases
when there is no Vulkan driver. With the build cache (`.zig-cache/`,
about 4 GB after a Debug build and a test run), plan for 5 GB of free
disk.
:::

### WSL: a checkout on a Windows drive {#wsl}

In WSL, with the checkout on a Windows drive (`/mnt/c/...`), Zig's cache
can't live in the checkout: directory renames fail on those mounts. Keep
it on the Linux filesystem with `--cache-dir`:

```sh
zig build --cache-dir ~/.cache/klytotech-zig
zig build test --cache-dir ~/.cache/klytotech-zig
```

The scripts in `tools/` (`tools/test.sh` and the others) do this for you.
A checkout on the Linux filesystem (`~/...`), native Windows and native
Linux need nothing of the kind.

## Get the example's art (optional)

`examples/jac` is the project the whole manual uses: an interior world
built from a tileset (the Entrance Hall, the Gallery and the Library), an
outdoor world (the Meadow), a portal between them, and a world shift to a
Spirit world. Its rooms and the Meadow are dressed with furniture and
props from CC0 art packs that aren't in the repository. One command
fetches them into `examples/jac/assets/thirdparty/` (ignored by git):

```sh
zig build example-assets -Dfetch-art
```

Without them the example runs the same, with its generated architecture,
lamps, paintings, screens, bookcases, terrain and plants only. Without
`-Dfetch-art` the step refuses: `the example's art packs are fetched only
when asked: zig build example-assets -Dfetch-art`. The packs are credited
in `CREDITS.md`.

## Open the example in the editor

:::steps
### Start the editor on the project
```sh
zig-out/bin/klyto-editor --project examples/jac
```

The editor window opens on the Entrance Hall. The first time, the asset
database cooks the example's models and textures in the background; meshes
appear in the viewport as they finish.

### Look around
Hold the right mouse button in the viewport and move the mouse to look;
while holding it, **W A S D** move, **E** and **Q** go up and down, and
**Shift** moves faster. The mouse wheel moves forward and back, the middle
button pans.

:::shot editor
The editor in the Entrance Hall: viewport, outliner, inspector with the greeter selected, Zone Map and the Build panel
caption: The editor on `examples/jac`. The orange box in the viewport is the active zone.
:::

### Close it
Close the window or choose **File > Quit** (**Ctrl+Q**). The editor saves
the dock layout into `examples/jac/.klyto/editor_layout.kdl`.
:::

[A tour of the editor](start/editor-tour) explains every panel.

## Play the example

:::steps
### Play in a window
```sh
zig-out/bin/klyto-player examples/jac
```

A window titled *Klytotech* opens in the Entrance Hall. Without game
code, you'll see the hall and walk with **W A S D**, but the doors, the
greeter and the death zone do nothing yet. Press **Esc** for the options
screen; close the window to quit. The terminal prints the tick count when
the run ends.

### Look at the warnings
The log in the terminal has lines like:

```text
[warn] world_zone_file.c:267: .../x+0000.y+0000.z+0000.kzone:22: skipping unknown component "JacGreeter"
```

`JacGreeter`, `JacDoor` and `JacDeathZone` are components defined by the
example's game code (`examples/jac/src/jac_game/jac_game.c`), which the
player only builds when you ask it to.

### Play with the game code
On Linux:

```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player examples/jac --modules
```

On Windows (PowerShell):

```powershell
$env:KLY_INCLUDE_DIR = "include"; zig-out\bin\klyto-player.exe examples\jac --modules
```

`--modules` compiles `examples/jac/src` with `zig cc` (the `zig` on
`PATH`, or `$ZIG`) into `examples/jac/.klyto/bin/` and loads it.
`KLY_INCLUDE_DIR` tells it where the engine headers are. Now the doors,
the greeter and the death zone work, and the `skipping unknown component`
warnings are gone. The portal into the Meadow is the engine's own and
works either way.

:::shot meadow
The Meadow's portal up close, with the Entrance Hall seen through it
caption: The portal in the Meadow, looking back into the Entrance Hall.
:::

### Run it headless
```sh
zig-out/bin/klyto-player examples/jac --headless --ticks 600
```

No window: it runs 600 ticks (10 seconds of game time at 60 Hz) as fast
as it can and prints `600 ticks`. Add `--bench` to print the time per
tick instead.
:::

## Record and verify a session

The simulation is deterministic: the same content and the same input give
the same state every tick. A recording stores the input; replaying it with
`--verify` recomputes the whole state each tick and compares it with the
recording.

:::steps
### Record
```sh
zig-out/bin/klyto-player examples/jac --headless --ticks 600 --record session.rec
```

It writes two files: `session.rec` (the input actions of every tick) and
`session.rec.khash` (a digest of the simulation state for every tick).

### Replay and verify
```sh
zig-out/bin/klyto-player examples/jac --headless --replay session.rec --verify
```

It prints `replay verified: 600 ticks` and exits with code 0.

### Verify on another number of threads
```sh
zig-out/bin/klyto-player examples/jac --headless --replay session.rec --verify --workers 0
```

`--workers 0` runs everything on one thread. The result is the same:
the engine merges parallel work in a fixed order, never in the order
threads finish.
:::

**What just happened.** Recording stored, per tick, which input actions
were held and a hash of every component of every entity, the physics
state, the agent table and the runtime's own state. Replaying fed the same
actions back and compared hashes tick by tick. Had anything diverged (game
code reading the clock, say), the player would have stopped with exit
code 2 and named the first tick, component and entity that differed.

A replay must start the way its recording did: a new game, or the same
`--load SAVE`. A recording made with `--modules` must be replayed with
`--modules`, since the game code is part of the simulation.

## Troubleshooting

| You see | What to do |
| --- | --- |
| `invalid HTTP response: HttpConnectionClosing`, `unable to create fetch stream` | GitHub dropped a connection. Run the same command again: what was fetched is kept. |
| `no prebuilt Slang for this host and slangc is not on PATH` | You are on macOS or arm64. Put `slangc` from Slang's releases on `PATH`. |
| `klyto-player: no window; use --headless` | No display, or no Vulkan driver for a window. Check the driver (above), or run headless. |
| `rhi: no Vulkan devices` or `rhi: no device supports the Vulkan 1.3 baseline` | Install a Vulkan 1.3 driver (Mesa's lavapipe works without a GPU). |
| `klyto-editor: no swapchain for '...'; running without presenting` | The editor started but can't present to this window system. Check the Vulkan driver. |
| `runtime: no engine include directory for module builds (set KLY_INCLUDE_DIR)` | Set `KLY_INCLUDE_DIR=include` (or `zig-out/include`) when using `--modules`. |
| `runtime: game module 'jac_game' failed to build:` followed by compiler output | Usually a `zig` that isn't 0.17.x on `PATH`. Set `ZIG=/path/to/zig`. |
| `skipping unknown component "JacGreeter"` | Expected without `--modules`. |
| `klyto-player: replay diverged at tick ...` | The replay didn't start like the recording (different `--load`, `--modules` on one run only), or game code broke a [determinism rule](reference/determinism). |
| `runtime: session was recorded at N Hz, the runtime ticks at M Hz` | Record and replay with the same tick rate. |
| Rename errors inside `.zig-cache` on WSL | The checkout is on a Windows drive: use `--cache-dir` ([above](start/install#wsl)). |

If the problem is in the example rather than your setup, check
[Known issues](reference/known-issues): for example, the furniture from
the art packs has no colliders, so Jac walks through the couch.

## Next

- [A tour of the editor](start/editor-tour): every panel and what it is for.
- [Make a new project](start/new-project): start your own game.
- [Worlds, zones and determinism](start/concepts): the ideas the engine is built on.
- [The full walkthrough](walkthrough/index): build the example yourself, step by step.
- [Command line](reference/cli): every flag used above, and the rest.
