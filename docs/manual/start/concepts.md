---
title: Worlds, zones and determinism
summary: The ideas Klytotech is built on: worlds of zones, the neighbour graph, streaming and HLODs, entities and components, game modules, determinism, and saves as deltas.
time: 15 minutes to read
---

This page explains the handful of ideas the rest of the manual builds on.
There is nothing to do here: read it once, then come back when a guide
mentions a word you don't know. Each section links to the guide that
puts the idea to work.

Klytotech is built for games whose places are connected in ways ordinary
3D space isn't: a doorway that opens onto a meadow in another world, a
house bigger inside than out, a spirit world laid over the real one. Its
answer is to split everything into **zones**, link them with a graph
instead of only by position, and keep the whole simulation
**deterministic** so that sessions replay, saves are small and hot
reloading keeps a game running.

## Projects and worlds

A **project** is a folder: `project.kproj`, one folder per world, assets
and game code. A **world** is one continuous 3D space with its own
coordinates. A project has any number of worlds; the example has three:
*Main* (the house), *Outdoors* (the Meadow and its surroundings) and
*Spirit* (the shifted version of the house).

Each world has a **key** (`Main`) that never changes and names its folder
and its zones, a display name you can change, and a **seed** that
generation and randomness start from.

## Cells and zones

Every world is a grid of **cells**, boxes of the same size (powers of
two; 128 x 64 x 128 m unless the world says otherwise, 32 x 16 x 32 m in
the example's house). A **zone** is one or more face-connected cells:
a room, a stretch of landscape, a building. It is the unit of everything:
editing, files, loading, saving.

- A zone's **location ID** names its anchor cell (the lowest X, then Y,
  then Z cell when it was made): `x+0000.y+0000.z+0000`, `x+0003.y-0001.z+0000`.
  The fully qualified form adds the world: `w:Main/x+0000.y+0000.z+0000`.
  The ID never changes, even if cells are added or removed later, so it
  is safe to refer to.
- A zone also has a display name (*Entrance Hall*) and notes.
- Each zone's content is its own file:
  `worlds/Main/zones/x+0000.y+0000.z+0000.kzone`.
- Positions inside a zone are zone-local, in metres from the anchor
  cell's corner, so a zone far from the origin is as precise as one at it.
- A cell nobody edited has no zone, no file and costs nothing. It still
  behaves like a one-cell zone you can stand in or make active; the first
  edit there creates the real zone.

Around a zone's **core** (its cells) is an **overlap** margin (16 m by
default, per face if you like). Things placed in a zone may reach into
the overlap but no further: the core plus the overlap is the zone's
**placement limit**, the dashed box in the editor.

In the editor you always work in one **active zone**: new entities go
into it, and entities of other zones are shown but locked. Double-click a
cell on the Zone Map to change it. See [Make a world of
zones](worlds/zones).

:::shot hall
Inside the example's house: armchairs around a low table, a railing, and the portal frame at the back
caption: Inside the house, the Main world: each room is a zone.
:::

## The neighbour graph

Which zones are "next to" which is a directed graph, not only geometry.
Each edge has a level:

| Level | Meaning |
| --- | --- |
| Full | When the source zone is active, the target is loaded completely: entities, physics, meshes. |
| LOD | The target is only drawn, from its simplified HLOD. |
| None | The target is neither loaded nor drawn from here. |

By default every zone has Full edges to all of its spatial neighbours
(the 26 cells around it). You change that by authoring edges: an edge to
a spatial neighbour overrides the default (a closed room can set its
neighbours to None so nothing outside is loaded), and an edge to any
other zone, even in another world, adds a link that geometry doesn't
have. **Portals** add edges of their own. Edges are directed: the hall
can see the meadow without the meadow seeing the hall.

Only authored edges are saved, in the world's `.kworld` (inside one
world) or `links.klinks` (between worlds). See [Make a world of
zones](worlds/zones) and [Link worlds with a portal](worlds/portals).

## Streaming and HLODs

The **streamer** decides what is in memory, in tiers:

| Tier | What it means |
| --- | --- |
| Active | The zone the player (or the editor) is in. |
| Full | Instantiated: entities, physics, meshes. The active zone's Full neighbours. |
| LOD | Drawn only from baked HLODs. |
| Prefetch | The zone file is in memory, ready to instantiate. |
| Unloaded | Nothing. |

The decision is a pure function of the game state: the active zone, the
neighbour graph, the camera, where the player is heading, portals in
view and hints game code gives. Loading happens on background threads,
and results are applied only between ticks, in a fixed order. So
gameplay never waits for a disk, and a slow disk can't change what
happens in the game.

Far away, zones are drawn from **HLODs** (hierarchical levels of detail):
simplified meshes baked per block of cells, where level L covers 2^L x
2^L x 2^L cells. A distant mountain range is then a handful of coarse
meshes rather than hundreds of zones. The editor bakes HLODs in the
background when zones change (*HLOD bake queue* in the status bar,
**Rebake HLOD** in Zone Settings).

:::shot start-tiers
The Outdoors world from high above the Meadow: the active zone outlined in the accent colour with its dashed placement limit, its eight Full neighbours outlined in blue
caption: Tiers in the editor: the active Meadow and its eight Full neighbours. Outdoors is only three zones by three, so it has no LOD zones; the Main world's Library is one.
:::

## Worlds that shift

Two worlds can be a **pair**: same cell size, laid over each other, so
the player can **shift** from one to the other at the same place, as Jac
shifts between *Main* and *Spirit*. The partner world is kept prefetched
(or drawn at LOD) so the shift is instant, and a `.kfx` effect blends
between the two. See [Author a world shift](worlds/shifts).

## Entities and components

Everything in a zone is an **entity**: an ID with **components**
attached. A component is a plain C struct of data (`KlyTransform` with a
position, rotation and scale; `KlyStaticMesh` with a model; your own
`JacDoor` with an open flag and a speed). The engine knows each
component's fields by name, type, range and unit (they are
**reflected**), and that is what lets the Inspector edit any component,
the zone file store it by field name, saves record changes field by
field, and hot reload move data between versions of a struct.

**Systems** are functions that run every tick over every entity with a
given set of components, in phases (pre-update, update, post-update,
physics sync, pre-render). Entities also have **relations**: `ChildOf`
for the hierarchy, `InZone` for the zone they belong to.

Every authored entity has a 64-bit **GUID** that never changes. Zone
files, references between entities, saves and replays all use it.

See [Components and systems](gameplay/components).

## Game modules

Your game code is a **game module**: C source in your project's `src/`,
compiled by the engine with `zig cc` into a shared library and loaded
into the running game. It registers components and systems through an API
table, never by linking engine symbols, so the engine can rebuild and
swap it while the game runs (**hot reload**): component data stays in
the engine and moves into the new struct layout by field name.

In the editor, Play builds your modules and runs the game in a separate
process, so a crash in game code never takes the editor down. See
[Your first game module](gameplay/first-module) and [Hot
reload](gameplay/hot-reload).

## Determinism

The simulation advances in fixed **ticks** (60 per second), and the same
project, the same seeds and the same input always give the same state,
tick for tick. Nothing in the simulation reads the clock, randomness
comes from seeded generators, and parallel work is merged in a fixed
order whatever the number of threads.

Three features depend on it:

- **Replays.** A recording stores only the input per tick; replaying it
  reproduces the game exactly, and `--verify` proves it tick by tick.
- **Saves as deltas** (below).
- **Generation.** Tiles, foliage and generated zones come out the same
  every time from the same seed, so they need not be stored.

Rendering, audio and frame rate are outside it: a slow machine draws
fewer frames but runs the same ticks. Your game code has to follow the
same rules: see [Determinism rules](reference/determinism) and
[Deterministic replays](gameplay/replays).

## Saves as deltas

Because zones are rebuilt exactly from their files (and generators), a
save doesn't store the world. It stores what changed:

| Save profile | What the save keeps |
| --- | --- |
| None (the default) | Nothing while untouched. An authored entity that game code changes is saved like ZoneLocal. |
| ZoneLocal | Field-level differences from the zone's authored state, entities destroyed, entities spawned at run time. Stored per zone. |
| Global | The entity's full state, kept even while its zone is unloaded: the player, characters who travel, quest items. |

Zones that were never touched cost nothing in a save, and the same state
always gives the same bytes. Loading migrates data by field name, so a
save survives changes to your components. See [Saves](gameplay/saves)
and, for characters who live their lives in unloaded zones, [NPC
agents](gameplay/agents).

## Words used in this manual

| Word | Meaning |
| --- | --- |
| Active zone | The zone you are editing in, or the player is in. |
| Anchor cell | The cell a zone's location ID names. |
| Core | A zone's cells. |
| Overlap, placement limit | The margin around the core; the core plus the margin. |
| Edge | A directed link between two zones, at level Full, LOD or None. |
| Tier | How much of a zone is in memory: Active, Full, LOD, Prefetch, Unloaded. |
| HLOD | A simplified mesh for a block of cells, drawn far away. |
| GUID | The 64-bit ID of an authored entity or asset that never changes. |
| Tick | One fixed step of the simulation, 1/60 s. |
| Game module | Your C code, built and hot-reloaded by the engine. |
| Pair, shift | Two overlaid worlds, and moving between them. |

## Next

- [A tour of the editor](start/editor-tour): where each idea shows up on screen.
- [Make a world of zones](worlds/zones): zones and edges in practice.
- [Your first game module](gameplay/first-module): components and systems in C.
- [Determinism rules](reference/determinism): what your code must and must not do.
