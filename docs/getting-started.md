# Getting started

## 1. Build

You need [Git](https://git-scm.com/), [Zig 0.17.1](https://ziglang.org/download/)
(exactly 0.17.x: Zig's build API changes between minor versions) and, to
render, a Vulkan 1.3 driver. Zig is the build system and the C/C++ compiler;
everything else (SDL3, Jolt, ImGui, FreeType, HarfBuzz, Slang, fonts, ...) is
downloaded and built by `zig build`, so no system compiler, CMake, Python or
Vulkan SDK is needed. Admin rights aren't needed either, on any platform.

| Host | Status |
| --- | --- |
| Linux x86_64 | Supported, tested in CI |
| Windows x86_64 | Supported, tested in CI |
| macOS | Untested: there is no prebuilt Slang for macOS in the build, so `zig build` stops unless a `slangc` from [Slang's releases](https://github.com/shader-slang/slang/releases) is on `PATH`, and nothing has been run there yet (MoltenVK is the intended Vulkan driver) |
| Linux or Windows on arm64 | Untested: needs `slangc` on `PATH` the same way |

### Linux

Install Zig from the official tarball (any directory works; this uses
`~/.local/zig`) and put it on `PATH`:

```sh
mkdir -p ~/.local/zig && cd ~/.local/zig
curl -LO https://ziglang.org/download/0.17.1/zig-x86_64-linux-0.17.1.tar.xz
tar -xf zig-x86_64-linux-0.17.1.tar.xz
export PATH="$HOME/.local/zig/zig-x86_64-linux-0.17.1:$PATH"  # add to ~/.profile to keep it
zig version                                                   # 0.17.1
```

For rendering and for the GPU tests you need the Vulkan loader and a driver:
your GPU vendor's, or Mesa's (`lavapipe` renders on the CPU, so it works
without a GPU, in containers and over SSH). On Debian or Ubuntu:

```sh
sudo apt install libvulkan1 mesa-vulkan-drivers
```

Without them everything still builds, and the tests skip their GPU cases.

### Windows

In PowerShell (no admin rights needed), download Zig, unpack it and put it
on `PATH` for this session. To keep it there, add the folder to your user
`Path` (Start menu: *Edit environment variables for your account*).

```powershell
mkdir $env:LOCALAPPDATA\zig-0.17.1; cd $env:LOCALAPPDATA\zig-0.17.1
$ProgressPreference = 'SilentlyContinue'  # much faster downloads in Windows PowerShell
Invoke-WebRequest https://ziglang.org/download/0.17.1/zig-x86_64-windows-0.17.1.zip -OutFile zig.zip
tar -xf zig.zip
$env:Path = "$env:LOCALAPPDATA\zig-0.17.1\zig-x86_64-windows-0.17.1;$env:Path"
zig version
```

The Vulkan runtime (`vulkan-1.dll`) comes with current NVIDIA, AMD and Intel
graphics drivers; nothing else is needed. Run the commands below from
PowerShell or cmd in the checkout (`zig-out\bin\klyto-player.exe` and so on;
forward slashes work too).

### Build and test

```sh
git clone https://github.com/aideendewinter/klytotech
cd klytotech
zig build                         # Debug build of the engine, player and editor
zig build -Doptimize=ReleaseFast  # optimised build
zig build test                    # run every test suite
```

The first build downloads the dependencies (about 700 MB unpacked into
`zig-pkg/` in the checkout, 200 MB more in Zig's global cache) and compiles
Jolt Physics and the rest; the first `zig build test` takes from several
minutes on a fast machine to most of an hour on four cores. Later builds are
incremental. With the build cache (`.zig-cache/`, about 4 GB after a Debug
build and test run), plan for 5 GB of free disk. Executables land in
`zig-out/bin/`.

If a download fails (`invalid HTTP response: HttpConnectionClosing`,
`unable to create fetch stream`, ...: GitHub sometimes drops a connection),
run the same command again: what was already fetched is kept.

Cross-compiling: `zig build -Dtarget=x86_64-windows-gnu` on Linux builds
for Windows (`tools/test-windows.sh` uses it).

### WSL only: a checkout on a Windows drive

In WSL with the checkout on a Windows drive (`/mnt/c/...`), Zig's cache can't
live in the checkout (directory renames fail on those mounts). Keep it on the
Linux filesystem with `--cache-dir`, which `tools/test.sh` and the other
scripts do for you:

```sh
zig build test --cache-dir ~/.cache/klytotech-zig
```

A checkout on the Linux filesystem (`~/...`), and native Windows and Linux,
need nothing of the kind.

## 2. Run the example project

`examples/jac` follows the user story in the design document: an interior
world built from a tileset, an outdoor world, a portal between them and a
world shift to a spirit world. It is plain text (KDL), regenerated with
`zig-out/bin/klyto-example-jac`.

Its rooms and the Meadow are dressed with furniture and props from CC0 art
packs ([CREDITS.md](../CREDITS.md)), which aren't in the repository. One
command fetches them into `examples/jac/assets/thirdparty/` (ignored by git);
without them the example runs the same, with its generated architecture,
lamps, paintings, screens, bookcases, terrain and plants only:

```sh
zig build example-assets -Dfetch-art
```

```sh
zig-out/bin/klyto-editor --project examples/jac   # open it in the editor
zig-out/bin/klyto-player examples/jac             # play it in a window
zig-out/bin/klyto-player examples/jac --headless --ticks 600
```

The player runs the project's game code (doors, the greeter, the death
zone) only with `--modules`, which compiles `examples/jac/src` with `zig cc`
(`$ZIG`, else a bundled `toolchain/zig` next to the install, else the `zig`
on `PATH`) against the engine headers named by `KLY_INCLUDE_DIR` (else the
`include` directory next to the install). Without it the zones warn that
those components are kept as written, and play without them. The editor
builds and loads the modules itself, for their component types:

```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player examples/jac --modules
```

```powershell
$env:KLY_INCLUDE_DIR = "include"; zig-out\bin\klyto-player.exe examples\jac --modules
```

### Recording and verifying a session

Simulation is deterministic, so a recorded session replays exactly:

```sh
zig-out/bin/klyto-player examples/jac --headless --ticks 600 --record session.rec
zig-out/bin/klyto-player examples/jac --headless --replay session.rec --verify
```

`--verify` compares a hash of the whole simulation every tick and, on a
mismatch, reports the first divergent tick, component type and entity.
A replay must start the way its recording did (a new game, or the same
`--load SAVE`).

## 3. Create a project

In the editor's welcome screen choose **New Project**, pick a name, location
and template. The project starts with world `Main` and its first zone,
`x+0000.y+0000.z+0000`, as the active zone:

```
MyGame/
  project.kproj          worlds, world pairs, game modules
  worlds/Main/Main.kworld
  worlds/Main/zones/x+0000.y+0000.z+0000.kzone
  assets/                source assets with .kmeta sidecars
  tilesets/              .ktiles
  scripts/               component scripts (Spinner.c in the templates)
  src/                   game module C sources (optional)
```

The active zone is always shown in the toolbar breadcrumb, outlined in the
viewport and on the Zone Map. Objects you place belong to it and are clamped
to its placement limit; double-click another cell on the Zone Map to switch.

## 4. Build with tiles

Open the **Build** panel, pick a tileset and paint:

- **Paint / Erase / Room / Line** describe intent; the solver picks tiles.
- **Manual** mode places exact tiles (any tile, rotation, mirror and layer)
  without running the solver; **Place** overrides any tile, even against the
  rules, and the conflict is reported instead of undone.
- **Pin** locks a solved tile, **Reroll** re-solves a region with a new seed.

Solved tiles are stored with the zone. Loading never re-solves, and an edit
only re-solves the neighbours it actually invalidates.

## 5. Write gameplay code

Gameplay is C, written as **component scripts**: one file per component in
the project's `scripts/` folder, with Unity-style callbacks. In the
Inspector, **Add Component > New Script...** creates one from a template and
adds it to the selected entity; saving the file rebuilds and hot-reloads it.

```c
/* scripts/Spinner.c */
#include "kly/script.h"

#define SPINNER_FIELDS(F) F(float, degrees_per_second, KLY_RANGE(0, 720))
KLY_SCRIPT(Spinner, SPINNER_FIELDS, on_update)
KLY_DEFAULTS(Spinner, .degrees_per_second = 90)

static void Spinner_on_update(KlyScript *s, Spinner *self, float dt) {
    KlyTransform *t = kly_transform(s);
    t->rot = kly_quat_mul(kly_quat_axis_angle(kly_v3(0, 1, 0), self->degrees_per_second * dt * 0.0174533f), t->rot);
}
```

All persistent state lives in component fields, so a reload never loses it;
changed layouts are migrated field by field by name. Callbacks run on the
main thread in a fixed order, so the game stays deterministic; randomness
comes from named streams (`kly_rng_stream("loot.chest")`).
[scripting.md](scripting.md) has the callbacks, their order, the API and a
Unity cheat sheet. Underneath, `scripts/` is one game module (`kly/module.h`);
hand-written modules in `src/` (listed in `project.kproj`) are still there
for systems of your own.

## 6. Check your work

The scripts in `tools/` are bash and run on Linux and in WSL (on Windows
without WSL, `zig build test` is the test run). `tools/sanitize.sh` builds
with the system C and C++ compilers (`cc`, `c++`: GCC or Clang with
AddressSanitizer, e.g. Debian's `build-essential`).

```sh
tools/test.sh                # tests
tools/sanitize.sh            # tests under ASan + UBSan, with leak checks
tools/lint-determinism.sh    # no wall-clock reads or unseeded randomness
tools/check-symbols.sh       # after sanitize.sh: duplicate symbols, header list
```

See [conventions.md](conventions.md) for code style and
[architecture.md](architecture.md) for how the modules fit together, and
[scripting.md](scripting.md) to write gameplay as component scripts, and
[building.md](building.md) to build the game for players.
