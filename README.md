# Klytotech

![The Meadow of the example project: a portal showing the Entrance Hall, a room in another world, among grass, flowers, trees and hills under a painted sky](docs/images/meadow.png)

**A free 3D engine and editor for open worlds, made for small teams.**
In Klytotech a game is a set of **worlds**, and a world is a grid of
**zones**: a room, a stretch of landscape, a dungeon level. The engine
streams zones in and out as the player moves and draws distant ones from
baked low-detail versions, so a world can be as large as you have time to
build. Doorways and **portals** can lead anywhere, even into another
world: a house whose front door opens onto a meadow, a spirit world lying
over the real one.

You build it all in the editor: rooms from tilesets, terrain and foliage,
characters, materials, animation, cutscenes and the HUD. Gameplay is
written as **component scripts** in C, much like Unity's MonoBehaviours,
and they reload the moment you save. **Build Game** turns your project
into a folder you can hand to players, for Windows and Linux.

Games made with Klytotech can be released under **any licence, closed
source and commercial included, with no royalties and no fees**. The
engine itself stays free software.

## What you get

- **Big worlds, small team.** Only the zones near the player are loaded
  in full; everything else in view is a cheap stand-in the editor bakes
  for you. Zones stream in without loading screens.
- **Worlds that connect.** Portals show and lead into other zones and
  other worlds, and a **world shift** moves the player into a parallel
  world with a fade or a ripple you design.
- **A world that goes on without the player.** NPCs keep their schedules
  while their zone is unloaded, and saves store only what changed.
- **The same game every run.** The same content and input always play out
  the same way, so you can record a session and replay it exactly, tick
  by tick, to find a bug.
- **A painterly look out of the box.** A procedural sky with a time of
  day, fog, colour grading, lights with shadows; grass, flowers, bushes,
  rocks and trees that are generated, not modelled; a shader-graph editor
  for your own materials.
- **Rooms from tiles.** Paint with a tileset and the editor fills in
  walls, corners and doorways, Townscaper-style.
- **Characters.** A character creator for stylized people (presentation,
  age, build, skin, hair, limb differences, clothing, expressions), in
  the editor and inside your game. Bring your own rigged models and
  animations from Blender as glTF.
- **Animation and cutscenes.** Keyframe clips, animation graphs (state
  machines and blend trees), timelines and cameras on splines.
- **An editor that runs your game.** Press Play and the game runs in its
  own process: a crash in your code stops the session, not the editor.

## Gallery

Every image is rendered by the engine itself, in the example project.

| | |
| --- | --- |
| ![The Entrance Hall from its sitting room: armchairs round a low table under a warm pendant lamp, a timber screen and the hall beyond](docs/images/hall.png) | ![The Meadow at golden hour, looking into the low sun over the hills, long shadows on the path](docs/images/sky.png) |
| The Entrance Hall: rooms built with the tile tools | Golden hour: sky, sun and ambient light from the time of day |
| ![Grass, flowers, bushes and broadleaf trees on a rise of the Meadow](docs/images/nature.png) | ![The Meadow's pond: reeds and stones round a basin in the terrain](docs/images/pond.png) |
| Grass, flowers, bushes and trees, swaying in the wind | A pond sculpted into the terrain, with a shader-graph water surface |
| ![A lineup of seven characters from the character creator in the Meadow](docs/images/characters.png) | ![The editor in the Entrance Hall: viewport, outliner, inspector, Zone Map and the tilemap Build panel](docs/images/editor.png) |
| Characters from the character creator | The editor |
| ![The shader graph editor with the portal glow graph and its node previews](docs/images/shader-graph.png) | ![The timeline editor with the intro cutscene, the viewport looking through its camera](docs/images/timeline.png) |
| The portal's glow, made as a shader graph | The intro cutscene on the Timeline, seen through its camera |

## Download

Get the editor from the
[releases page](https://github.com/aideendewinter/klytotech/releases) or
[klytotech.dev/download](https://klytotech.dev/download):

- **Windows 10 and 11**: an installer (no admin rights needed) or a
  portable `.zip`.
- **Linux**: an AppImage.

That's all you need. The download brings everything to write scripts and
build your game for Windows and Linux (its own C compiler and shader
compiler), the example project and free starter art. Your computer needs
a graphics card with a Vulkan 1.3 driver, which any recent NVIDIA, AMD or
Intel driver has.

The Windows files are signed with Klytotech's own certificate, so the
first time, SmartScreen warns you: choose **More info > Run anyway**. The
[install guide](docs/install.md) explains why, and how to check a
download.

## Your first ten minutes

1. Start the editor and choose **Open the Example**. You get your own
   copy of *Jac's First Session*, a small game with a house, a meadow and
   a spirit world.
2. Press **Play** (F5). Walk around, go through the portal, wade into the
   pond.
3. Stop, click something in the viewport and change it in the
   **Inspector**. Open a script from the **Assets** panel, change a
   number and save: the game picks it up straight away.
4. Make your own with **File > New Project...**: an empty world, or a
   first- or third-person starter with a player you can already move.

A component script is a C file with the fields the Inspector shows and
the callbacks you need:

```c
/* scripts/Door.c: slides open when the player comes near. */
#include "kly/script.h"

#define DOOR_FIELDS(F)                                    \
    F(float, radius, KLY_RANGE(0, 100) KLY_UNITS("m"))    \
    F(float, openness, KLY_READ_ONLY)
KLY_SCRIPT(Door, DOOR_FIELDS, on_update)
KLY_DEFAULTS(Door, .radius = 3)

static void Door_on_update(KlyScript *s, Door *self, float dt) {
    bool near = kly_distance(s, kly_self(s), kly_player(s)) < self->radius;
    self->openness = near ? fminf(self->openness + dt, 1) : fmaxf(self->openness - dt, 0);
}
```

## The manual

The manual is at [klytotech.dev/docs](https://klytotech.dev/docs/) (its
source is [`docs/manual/`](docs/manual/)). Good places to start:

- [Install and run the example](https://klytotech.dev/docs/main/start/install/)
- [A tour of the editor](https://klytotech.dev/docs/main/start/editor-tour/)
- [The walkthrough](https://klytotech.dev/docs/main/walkthrough/), which
  builds the example game step by step
- [Scripting](docs/scripting.md): component scripts, with a table for
  Unity developers
- [Building your game](docs/building.md) for players
- [The licence, explained](https://klytotech.dev/docs/main/ship/license/)

[CHANGELOG.md](CHANGELOG.md) lists what each release brings, and
[known issues](docs/known-issues.md) what is still rough.

## Licence

Klytotech is licensed under the GPL, version 3 or later
([LICENSE](LICENSE)), with a [game linking exception](LINKING-EXCEPTION).
In practice:

| | |
| --- | --- |
| **Your game** | Release it under any licence you like, closed source and commercial included. You don't publish its code or content. |
| **Royalties and fees** | None. |
| **Your content** | Art, audio, levels, worlds, UI and scripts are yours, whatever tools made them. |
| **The engine** | Stays under the GPL. When you ship a game, the engine's source (with any changes you made to it) must be available to your players. |

Build Game puts the licence texts and third-party notices into your
game's folder for you. The [exception text](LINKING-EXCEPTION) is the
authority; [the licence, explained](https://klytotech.dev/docs/main/ship/license/)
goes through the details. Third-party content (the example's art packs,
the editor's fonts) is credited in [CREDITS.md](CREDITS.md).

## Building from source

For working on the engine itself. You need Git,
[Zig 0.17.1](https://ziglang.org/download/) (the build system and C/C++
compiler; every other dependency is fetched by the build) and a Vulkan 1.3
driver. Linux and Windows x86_64 are supported; macOS is untested.

```sh
git clone https://github.com/aideendewinter/klytotech && cd klytotech
zig build              # the engine, klyto-editor, klyto-player and klyto-build, into zig-out/bin
zig build test         # every test suite
zig build docs-site    # the manual, into zig-out/docs
```

[docs/getting-started.md](docs/getting-started.md) has the full steps for
Linux, Windows and WSL, and [Build steps](https://klytotech.dev/docs/main/reference/build/)
lists every `zig build` step. Before sending a change, read the
[architecture](docs/architecture.md), [conventions](docs/conventions.md)
and [design](docs/design.md) documents.

| Path | Contents |
| --- | --- |
| `include/kly/` | The public C API, one header per module |
| `engine/` | The engine's modules, the editor (`engine/editor/`) and Build Game (`engine/gamebuild/`) |
| `apps/` | `klyto-editor`, `klyto-player`, `klyto-build`, the example and screenshot generators |
| `examples/jac/` | The example project |
| `docs/` | The manual (`docs/manual/`) and the contributor documents |
| `shaders/`, `tests/`, `third_party/`, `tools/` | Engine shaders, test suites, dependency build helpers, developer scripts |
