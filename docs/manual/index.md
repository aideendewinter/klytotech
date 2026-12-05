---
title: Documentation
summary: The Klytotech manual: what the engine is, and where to start whether you are new, a C programmer, or an artist or designer.
---

Klytotech is a game engine and editor for 3D worlds made of zones: rooms,
landscapes and whole worlds connected by a graph rather than only by
position, so a doorway can open onto a meadow in another world and a
spirit world can lie over the real one. It streams zones in and out as
the player moves, draws distant ones from baked levels of detail, and
comes with tile-based room building, terrain and foliage, a character
creator, shader graphs, animation and cutscene tools.

Game code is plain C, compiled by the engine and hot-reloaded while the
game runs. The simulation is deterministic: the same content and input
always give the same game, so sessions replay exactly, saves store only
what changed, and generated content needs no storage. The engine, editor
and player build from source with Zig on Linux and Windows.

:::shot meadow
The Meadow in the example project, with the portal back into the house
caption: The example project, `examples/jac`, used throughout this manual.
:::

## Where to start

### New to Klytotech

1. [Install and run the example](start/install): build everything and
   play the example project.
2. [A tour of the editor](start/editor-tour): every panel, briefly.
3. [Worlds, zones and determinism](start/concepts): the ideas the rest
   of the manual relies on.
4. [Make a new project](start/new-project), then follow [the
   walkthrough](walkthrough/index), which builds the example step by
   step.

### A C programmer

1. [Install and run the example](start/install), then skim
   [Worlds, zones and determinism](start/concepts).
2. [Your first game module](gameplay/first-module) and [Components and
   systems](gameplay/components): how game code is written and loaded.
3. [Determinism rules](reference/determinism): what simulation code must
   and must not do.
4. [Hot reload](gameplay/hot-reload), [Deterministic
   replays](gameplay/replays) and [Saves](gameplay/saves).
5. The [API reference](reference/api), [Command line](reference/cli) and
   [Build steps](reference/build) when you need details; [Architecture](contrib/architecture)
   if you want to work on the engine itself.

### An artist or designer

1. [Install and run the example](start/install) and [A tour of the
   editor](start/editor-tour).
2. [Make a world of zones](worlds/zones), then [Build rooms with the tile
   tools](worlds/rooms) or [Sculpt and paint terrain](worlds/terrain).
3. The look of things: [Shader-graph materials](look/shader-graphs),
   [Sky, time of day and grading](look/sky), [The character creator](look/characters),
   [Import from Blender](look/blender) and [Cutscenes and
   cameras](look/cutscenes).
4. [File formats](reference/formats): what the editor writes, and which
   files you edit by hand.

## Good to know

- Some features described in the design are not built yet; the manual
  says so where it matters, and [Known issues](reference/known-issues)
  lists them.
- Every page names the files and commands it uses as they are in the
  repository. If something on a page doesn't match what you see, the page
  is wrong: please report it.
