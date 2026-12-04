# Klytotech

![The Meadow of the example project: a portal showing the Entrance Hall, a room in another world, among grass, flowers, trees and hills under a painted sky](docs/images/meadow.png)

**An open-world game engine for indie developers.** Klytotech is a 3D engine
in C17 on Vulkan 1.3, built around **zones in a world** rather than scenes:
only the zone you are in and its linked neighbours are loaded in full, and
everything else in view is a baked LOD. That keeps a large, continuous world
within what a small team can build and ship. Portals and world shifts link
parallel worlds, the world keeps living while the player is away, and the
editor runs the same runtime as the game.

Games made with Klytotech can be released under **any license, closed source
and commercial included, with no royalties and no fees**. The engine itself
stays free software.

## Why Klytotech

- **Large worlds on a small team's budget.** Worlds are grids of streamed
  zones with seamless streaming, hierarchical LODs and physics rebased on the
  active zone: only what is near the player is loaded in full, so a world
  can be arbitrarily large.
- **Worlds that connect.** Portals work across zones and across worlds, with
  rendering, traversal, physics and streaming all aware of them; scripts can
  shift the player into a parallel world with an authored blend.
- **A world that goes on without the player.** Saves store only what changed,
  and NPC agents keep their schedules while their zone is unloaded.
- **Exact saves and replays.** Simulation is deterministic: the same content,
  seeds and input give the same result, and recorded sessions replay and
  verify tick by tick.
- **Your game, your license.** See [License at a glance](#license-at-a-glance).

## License at a glance

Klytotech is licensed under the GPL, version 3 or later
(`GPL-3.0-or-later`, [LICENSE](LICENSE)), with a
[game linking exception](LINKING-EXCEPTION).

| | |
| --- | --- |
| **Your game** | Ship it under any license you choose, closed source and commercial included. You don't have to publish its code or content. |
| **Royalties and fees** | None. |
| **Your content** | Art, audio, levels, zone and world files, UI layouts and scripts are yours, whatever tools made them. |
| **The engine** | Stays under the GPL. When you distribute a game, you make the engine's source available, including any changes you made to it. |

The exception covers games, game modules, zone generators and other gameplay
code that use the engine through its public headers (`include/`) and the
game module entry points. Code that copies or adapts engine sources outside
that interface, and tools such as editors or editor extensions distributed on
their own, are covered by the GPL alone. The [exception text](LINKING-EXCEPTION)
is the authority; this table is a summary.

## Features

**Worlds**

- **Worlds of zones**: seamless streaming, hierarchical LODs (HLODs baked in
  the background) and exact physics rebasing.
- **Portals and world shifts** between parallel worlds, rendering, traversal,
  physics and streaming included; blend effects authored per shift.
- **Terrain** split into tiles that stream with their zones, splat layers
  drawn with shader-graph materials (their vertex offsets move the terrain,
  its physics and foliage alike), holes, and scattered foliage.

**Look**

- **A stylized, painterly look out of the box**, set per world: a
  procedural sky (sun, haze, drifting painterly clouds) with a time of
  day, whose light drives the sun, the ambient and the fog; colour
  grading (lift, gamma, gain, saturation, warmth, an optional LUT); point
  and spot lights with shadows; temporal anti-aliasing and auto exposure.
- **Nature that is procedural by default**: textured grass clumps and
  flowers swaying in the wind, bushes, rocks and tree species (oak,
  birch, a small round tree, pine, spruce, a dead tree) in many
  variants from young to mature, crowns shaded as soft painterly masses
  that glow against the sun, and painterly terrain layers (grass strokes,
  soil, faceted rock projected on steep slopes, sand). Any glTF model can
  be scattered as foliage too.
- **Character shading**: painted skin with normal and roughness maps for
  every skin tone, eyes with a cornea and wet highlights, hair strands
  with an anisotropic highlight, procedural fabrics.
- **A procgen module** (`kly/procgen.h`): noise, painterly textures and
  plant and rock meshes, the same bytes on every platform and any number
  of workers.

**Procedural content**

- **3D tilemaps** solved with wave function collapse, Townscaper-style
  Paint, Room and Line tools, manual placement and overrides that are reported
  rather than undone.
- **Seeded zone generators** that write tiles, terrain edits and spawns into
  a zone like authored content.

**Simulation**

- **A living world**: delta saves and offscreen NPC agents on schedules.
- **Deterministic engine systems**, Jolt physics included, with recorded
  replays that report the first divergent tick, entity and component.

**Animation and characters**

- **One animation system** for keyframe clips with Blender-style f-curves,
  animation graphs (state machines and blend trees), timelines and cutscenes,
  and virtual cameras with brains and blends. Clips and actions import from
  Blender.
- **An embeddable character creator** for stylized characters, used in the
  editor and inside games: bodies on a continuous feminine–neutral–masculine
  presentation axis, independent of every other parameter; a wide range of
  skin tones and hair types; ages, builds, limb differences, prostheses and
  accessories; expression blend shapes on every face. Optional anatomy is
  off by default, enabled per project.

**Tools**

- **An editor that runs the game's runtime**, built on Dear ImGui, with
  crash-isolated play mode, an outliner and reflection-driven inspector,
  a Zone Map, Build and Terrain panels, and an extensions interface.
- **A visual shader editor**: shader graphs compiled with Slang, with node
  and material previews and live edits pushed into the running scene;
  materials reach meshes, tiles, terrain layers, foliage and characters.
- **Component scripts in C**: one file per component with Unity-style
  callbacks (`on_start`, `on_update`, `on_trigger_enter`, ...), hot-reloaded
  as you save; state lives in ECS components, so a reload never loses it.

See [docs/design.md](docs/design.md) for the full design and
[docs/getting-started.md](docs/getting-started.md) to build and run it.

## Gallery

All images are rendered by the engine itself (headless, on Mesa's lavapipe)
in the example project, [`examples/jac`](examples/jac), with its art packs
fetched (`zig build example-assets -Dfetch-art`), by
[`apps/screenshots`](apps/screenshots/main.c); `tools/screenshots.sh`
regenerates them.

| | |
| --- | --- |
| ![The Entrance Hall from its sitting room: armchairs round a low table under a warm pendant lamp, a timber screen and the hall beyond](docs/images/hall.png) | ![The Meadow at golden hour, looking into the low sun over the hills, long shadows on the path](docs/images/sky.png) |
| The Entrance Hall: rooms from the Room tool, warm lamps, CC0 furniture | Golden hour: sky, sun and ambient from the time of day |
| ![Grass, flowers, bushes and broadleaf trees on a rise of the Meadow](docs/images/nature.png) | ![The Meadow's pond: reeds and stones round a basin in the terrain](docs/images/pond.png) |
| Procedural grass, flowers, bushes and trees, swaying in the wind | The pond: a basin in the terrain, reeds on its muddy bank, a shader-graph water surface |
| ![A lineup of seven characters from the character creator in the Meadow](docs/images/characters.png) | ![The editor in the Entrance Hall: viewport, outliner, inspector, Zone Map and the tilemap Build panel](docs/images/editor.png) |
| Characters from the creator: presentation, age, build, skin tone, hair, limb differences | The editor: outliner, inspector, Zone Map and the tilemap Build panel |
| ![The shader graph editor with the portal glow graph and its node previews](docs/images/shader-graph.png) | ![The timeline editor with the intro cutscene, the viewport looking through its camera](docs/images/timeline.png) |
| The portal frames' glow as a shader graph, with node previews | The intro cutscene's timeline, previewed through its camera |

## Installing

Download the editor from the
[releases page](https://github.com/aideendewinter/klytotech/releases) or
[klytotech.dev](https://klytotech.dev/download): a per-user installer or a
portable `.zip` for Windows 10 and 11, an AppImage for Linux. It bundles
everything it needs (Zig to compile your scripts and build your game for
Windows and Linux, Slang, the engine headers, players for both systems,
the example project and CC0 starter art), so no compiler, SDK or admin
rights are needed; you need a GPU with a Vulkan 1.3 driver.

The Windows files are signed with Klytotech's own (self-signed)
certificate, so SmartScreen warns the first time: choose **More info >
Run anyway**. [docs/install.md](docs/install.md) explains that, how to
check the download's checksum and signature, and the Linux steps.

Open the editor, choose **Open the Example**, then make your own with
**New Project**. [CHANGELOG.md](CHANGELOG.md) lists what each release
brings.

## Building

To build from source instead: requires Git, [Zig 0.17.1](https://ziglang.org/download/), used as the build
system and C/C++ toolchain, and a Vulkan 1.3 driver to render. Third-party
libraries are fetched by the build; no system compiler, Vulkan SDK or admin
rights are needed. [docs/getting-started.md](docs/getting-started.md) has
step-by-step instructions for Linux and Windows.

```sh
git clone https://github.com/aideendewinter/klytotech && cd klytotech
zig build                          # engine, klyto-player, klyto-editor
zig build test                     # every test suite
zig build test -Dfilter=ecs        # suites whose name contains "ecs"
zig build test -Dtest-filter=map   # test cases whose name contains "map"
zig build bench -Doptimize=ReleaseFast
zig build screenshots              # the README's images, into docs/images
zig build dist -Ddist -Dtarget=x86_64-linux   # the install tree (tools/dist/ packages it)
```

Developer scripts (bash, for Linux and WSL; `zig build` itself needs
none of them):

```sh
tools/test.sh                  # zig build test with the cache in ~/.cache (see below)
tools/sanitize.sh [suite]      # tests under AddressSanitizer + UBSan (Linux, system cc)
tools/check-symbols.sh         # duplicate symbols, public header list
tools/lint-determinism.sh      # no wall-clock reads or unseeded randomness in engine code
tools/check-deps.sh            # dependencies unpack everywhere: no symlinks, reserved names, case clashes
tools/test-windows.sh          # WSL only: cross-compile tests for Windows, run them natively
tools/screenshots.sh           # zig build screenshots, then recompress the PNGs
```

WSL only: with the repository on a Windows drive (`/mnt/c`, `/mnt/b`, ...),
keep Zig's cache on the Linux filesystem, because directory renames fail on
Windows mounts (`tools/test.sh` does this for you):

```sh
zig build test --cache-dir ~/.cache/klytotech-zig
```

The tools also keep that cache (shared by every checkout) and the sanitizer's
per-checkout object caches from filling the disk; see "Build caches" in
`docs/conventions.md`.

Platforms: Windows and Linux (x86_64) first-class; macOS is untested and
needs a `slangc` on `PATH` (see [getting started](docs/getting-started.md)).
Tests run headless on Mesa's lavapipe and skip GPU cases when no device is
present.

## Layout

| Path | Contents |
| --- | --- |
| `include/kly/` | Public C API, one header per module |
| `engine/<module>/` | Module implementation (`module.zig` lists its sources and tests) |
| `apps/` | `klyto-player`, `klyto-editor`, example and screenshot generators |
| `examples/jac/` | Example project following the design's user story; its CC0 art packs are fetched with `zig build example-assets -Dfetch-art` and credited in [CREDITS.md](CREDITS.md) |
| `shaders/` | Engine shaders (Slang) |
| `tests/` | Test suites (`test_<suite>.c`) and the test harness |
| `third_party/` | Build helpers for fetched dependencies |
| `tools/` | Developer scripts |
| `docs/` | [design](docs/design.md), [architecture](docs/architecture.md), [getting started](docs/getting-started.md), [scripting](docs/scripting.md), [building your game](docs/building.md), [conventions](docs/conventions.md), [known issues](docs/known-issues.md); `images/` holds the README's screenshots |

## License

Klytotech is free software: you can redistribute it and/or modify it under the
terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version (`GPL-3.0-or-later`). See [LICENSE](LICENSE).

The [game linking exception](LINKING-EXCEPTION) lets you ship games built
with Klytotech under any license, closed source included. Your game's code
and content stay yours; the engine itself, including any changes you make to
it, stays under the GPL, so its source must be available when you distribute
it.

Third-party content (the example project's art packs, the editor's fonts) is
credited, with its licenses, in [CREDITS.md](CREDITS.md).
