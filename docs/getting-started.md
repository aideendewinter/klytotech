# Getting started

This page takes you from download to a game you can hand to players, in
six short steps. The [manual](https://klytotech.dev) has a guide for each
step and a full walkthrough that rebuilds the example game.

## 1. Install

Download the installer (Windows), the portable `.zip` (Windows) or the
AppImage (Linux) from the
[releases page](https://github.com/aideendewinter/klytotech/releases) or
[klytotech.dev](https://klytotech.dev/download). On Windows, SmartScreen
says *"Windows protected your PC"* the first time: click **More info**,
check the publisher is *Klytotech*, then **Run anyway**.
[install.md](install.md) has the details, the system requirements and how
to check your download.

You need a graphics card with a Vulkan 1.3 driver. You don't need a
compiler, a Vulkan SDK or administrator rights: the download includes the
compiler that builds your scripts.

## 2. Play the example

On the welcome screen, press **Open the Example**. *Jac's First Session*
opens as your own copy, in your projects folder. It has three worlds: a
house built from a tileset, a meadow outside it, a portal between them,
and a spirit world Jac shifts into after dying.

Press **F5** to play it in the viewport: **W A S D** to walk, **Space** to
jump. **Shift+F5** stops. The game runs as its own program, so stopping it
never changes your scene, and a crash in game code never takes the editor
down.

## 3. Make a project

On the welcome screen (**File > Close Project** gets you there), fill in
**New Project**: a name, a location and a template (**Empty**, **First
Person** or **Third Person**), and tick the starter content you want
copied in. **Create Project** makes it and opens it:

```
MyGame/
  project.kproj          the project: title, version, worlds, start zone
  input.kdl              the input map (Input Map panel)
  worlds/Main/           the world Main and its zones
  assets/                models, textures, materials (Assets panel)
  tilesets/              tilesets for the Build panel
  scripts/               your gameplay scripts (Spinner.c to start with)
```

Your game is made of **worlds**, and each world of **zones**: rooms,
buildings, stretches of landscape, which the engine loads and saves one
by one. You always edit one zone, the **active zone**, shown in the
toolbar's breadcrumb and outlined in the viewport; double-click a cell on
the **Zone Map** to edit another.

## 4. Build a level

- Drag models from the **Assets** panel into the viewport. **W**, **E**
  and **R** move, rotate and scale.
- The **Build** panel paints rooms from a tileset: pick **Paint**,
  **Room** or **Line** and drag on the grid, and the editor picks the
  walls, corners and doors.
- The **Terrain** and **Foliage** panels sculpt and paint landscape and
  scatter plants.
- **Edit > Add Portal...** and **Link Portal To...** join two places with
  a doorway you can see through.

## 5. Write gameplay

Gameplay is written in C as **component scripts**, one file per
component in your project's `scripts/` folder, with Unity-style
callbacks. In the Inspector, **Add Component > New Script...** makes one
and opens it in the **Code** panel; saving it rebuilds it and reloads it,
even while the game runs.

```c
/* scripts/Spinner.c: turns its entity around the vertical axis. */
#include "kly/script.h"

#define SPINNER_FIELDS(F) F(float, degrees_per_second, KLY_RANGE(0, 720))
KLY_SCRIPT(Spinner, SPINNER_FIELDS, on_update)
KLY_DEFAULTS(Spinner, .degrees_per_second = 90)

static void Spinner_on_update(KlyScript *s, Spinner *self, float dt) {
    KlyTransform *t = kly_transform(s);
    float turn = self->degrees_per_second * dt * 0.0174533f; /* degrees to radians */
    t->rot = kly_quat_mul(kly_quat_axis_angle(kly_v3(0, 1, 0), turn), t->rot);
}
```

The fields (`degrees_per_second`) show in the Inspector, are saved with
the level and survive a reload. Keep all of a script's state in its
fields: that's what lets the game replay exactly, save small and
hot-reload without losing anything. [scripting.md](scripting.md) has the
callbacks, the API and a Unity cheat sheet.

## 6. Ship it

**File > Build Game...** opens the Build Game panel: pick **Windows** or
**Linux**, press **Build**, and you get a folder players run without
installing anything. [building.md](building.md) explains what's in it.

## Building Klytotech from source

You only need this to work on the engine itself. You need
[Git](https://git-scm.com/), [Zig 0.17.1](https://ziglang.org/download/)
(exactly 0.17.x: Zig's build API changes between minor versions) and, to
render, a Vulkan 1.3 driver. Zig is the build system and the C/C++
compiler; everything else (SDL3, Jolt, Dear ImGui, FreeType, HarfBuzz,
Slang, fonts) is downloaded and built by `zig build`. No system compiler,
CMake, Python, Vulkan SDK or admin rights are needed.

| Host | Status |
| --- | --- |
| Linux x86_64 | Supported, tested in CI |
| Windows x86_64 | Supported, tested in CI |
| macOS | Untested: there is no prebuilt Slang for macOS in the build, so `zig build` stops unless a `slangc` from [Slang's releases](https://github.com/shader-slang/slang/releases) is on `PATH` |
| Linux or Windows on arm64 | Untested: needs `slangc` on `PATH` the same way |

**Zig on Linux** (any directory works):

```sh
mkdir -p ~/.local/zig && cd ~/.local/zig
curl -LO https://ziglang.org/download/0.17.1/zig-x86_64-linux-0.17.1.tar.xz
tar -xf zig-x86_64-linux-0.17.1.tar.xz
export PATH="$HOME/.local/zig/zig-x86_64-linux-0.17.1:$PATH"  # add to ~/.profile to keep it
zig version                                                   # 0.17.1
```

To render, and for the GPU tests, install the Vulkan loader and a driver
(`sudo apt install libvulkan1 mesa-vulkan-drivers` on Debian or Ubuntu;
Mesa's `lavapipe` renders on the CPU, so it works without a GPU). Without
them everything still builds, and the tests skip their GPU cases.

**Zig on Windows** (PowerShell, no admin rights needed; add the folder to
your user `Path` to keep it):

```powershell
mkdir $env:LOCALAPPDATA\zig-0.17.1; cd $env:LOCALAPPDATA\zig-0.17.1
$ProgressPreference = 'SilentlyContinue'  # much faster downloads in Windows PowerShell
Invoke-WebRequest https://ziglang.org/download/0.17.1/zig-x86_64-windows-0.17.1.zip -OutFile zig.zip
tar -xf zig.zip
$env:Path = "$env:LOCALAPPDATA\zig-0.17.1\zig-x86_64-windows-0.17.1;$env:Path"
zig version
```

The Vulkan runtime (`vulkan-1.dll`) comes with current NVIDIA, AMD and
Intel graphics drivers.

**Build, run and test:**

```sh
git clone https://github.com/aideendewinter/klytotech
cd klytotech
zig build                                          # engine, player and editor (Debug)
zig build -Doptimize=ReleaseFast                   # optimised build
zig build example-assets -Dfetch-art               # the example's CC0 art (optional)
zig-out/bin/klyto-editor --project examples/jac    # open the example
zig build test                                     # every test suite
```

The first build downloads the dependencies (about 700 MB unpacked into
`zig-pkg/` in the checkout, 200 MB more in Zig's global cache); the first
`zig build test` takes from several minutes on a fast machine to most of
an hour on four cores. With the build cache (`.zig-cache/`, about 4 GB
after a Debug build and test run), plan for 5 GB of free disk. If a
download fails (`invalid HTTP response: HttpConnectionClosing`, `unable to
create fetch stream`, ...), run the same command again: what was fetched
is kept. `zig build dist -Ddist` makes the installable folder;
cross-compile with `-Dtarget=x86_64-windows` on Linux.

**WSL with the checkout on a Windows drive** (`/mnt/c/...`): Zig's cache
can't live in the checkout there (directory renames fail on those
mounts). Keep it on the Linux side with `--cache-dir`, which
`tools/test.sh` and the other scripts do for you:

```sh
zig build test --cache-dir ~/.cache/klytotech-zig
```

**Checks before a change** (bash, on Linux and in WSL; `tools/sanitize.sh`
needs GCC or Clang with AddressSanitizer):

```sh
tools/test.sh                # tests
tools/sanitize.sh            # tests under ASan + UBSan, with leak checks
tools/lint-determinism.sh    # no wall-clock reads or unseeded randomness
tools/check-symbols.sh       # after sanitize.sh: duplicate symbols, header list
```

[conventions.md](conventions.md) has the code style,
[architecture.md](architecture.md) how the engine fits together, and
[design.md](design.md) the design.
