---
title: Write a zone generator
summary: Fill zones with content made by code as they stream in, from a seed, the same on every run. An advanced path for engine-level C.
time: 45 minutes
needs: Make a world of zones; C; a build of the engine from source
---

A **zone generator** makes a zone's content when the zone loads, instead
of reading what you placed in the editor: endless ruins, a procedural
dungeon floor, a forest that goes on past the edge of your hand-made map.
It gets the zone's ID, a seed made from the world's seed and the zone,
and parameters you choose, and puts down tiles and objects. Because it
uses nothing else, the same zone comes out the same on every run and
every machine, so saves, replays and multiplayer all agree.

:::warn
**This is the advanced path.** Generators aren't scripts. They run while
zones stream in, outside the game's tick, and can't be written in
`scripts/`, added in the editor, or run by the editor or the standard
player. You write one in C against the engine's own API (`kly/zonegen.h`)
and register it from a program that embeds the engine: your own build of
the player. The editor shows only what you placed by hand in a generated
zone.

For most games there's a simpler way: build zones in the editor and use
the Build panel's **Reroll** for variety ([Build rooms with the tile
tools](worlds/rooms)), or spawn objects from a script's `on_start` with
`kly_spawn` ([Your first script](gameplay/first-module)).
:::

## How it fits in

When a zone that is marked as generated streams in, the engine runs its
generator on a background thread, then places what it made at the start
of the next tick, exactly like content from a zone file. A zone can have
both: hand-placed objects from the editor, plus generated ones.

## The generator

A generator is one function. Its input says which zone and cell to make,
with the seed to use and the world's parameters; its output is a list of
tiles and objects to spawn. This one, `ruins`, lays a floor and scatters
stone pillars:

:::snippet snippets/worlds-generator.c#generator
:::

The rules that keep it repeatable:

- **Use only the input.** The seed comes from `in->seed`, the parameters
  from `in->params`. No clock, no global state, no unseeded randomness.
- **One random stream, drawn in a fixed order.** Draw each random number
  in its own statement: C doesn't fix the order in which a function's
  arguments are worked out, so `f(rand(), rand())` can differ between
  compilers.
- **Stable IDs.** `kly_zone_spawn_id(in->seed, n)` gives object `n` the
  same ID every run. Saves remember changes to generated objects by that
  ID: a pillar knocked over stays knocked over.
- **Change nothing else.** The function runs on a streaming thread: it
  may only read its input and write its output.

## Parameters and registration

The parameters live in the world: a `generator` node in the world file,
for example `generator name="ruins" pillars=12 size=32.0`. The editor
doesn't edit it, so add it by hand with the project closed (see
[File formats](reference/formats)).

The program that embeds the engine registers the generator for a world
(or part of one), marks which zones are generated before anything
streams, and gives spawned objects their components as they appear. The
whole program, including `main`, is `docs/manual/snippets/worlds-generator.c`;
the C API is in `kly/zonegen.h` and `kly/runtime.h`
([C API](reference/api)).

Spawned objects arrive with an ID, a name (the spawn's type) and a
position; the host's spawn hook adds the rest (a model, a collider, your
scripts' components):

:::snippet snippets/worlds-generator.c#spawn
:::

## Tiles from a generator

A generator can fill its cell with tiles from the world's tileset, using
the same solver as the Build panel. Neighbouring zones agree on the tiles
along their shared border whichever loads first, because the border is
solved from both zones' seeds. The world's tileset must fit its cells.

## Limits

- Generators make tiles and objects, not terrain; terrain comes from what
  you sculpt ([Sculpt and paint terrain](worlds/terrain)).
- A generator runs once per cell. For a zone of several cells, mix the
  cell into the spawn IDs so cells don't repeat each other.
- The engine records which generator version made a zone, but doesn't
  regenerate zones when the version changes.

## Troubleshooting

| You see | What to do |
| --- | --- |
| *stream: generate failed for zone ...* in the log | The generator returned `false` (in the example, a tile solve that failed). The zone doesn't load. |
| Nothing is generated | The zone wasn't marked as generated before the game started, or the generator is registered for another world key. |
| Objects move between runs | Something depends on more than the input: a global, the clock, or random numbers drawn in an unfixed order. |

## Next

- [Build rooms with the tile tools](worlds/rooms): tilesets a generator can use.
- [Make a world of zones](worlds/zones): zones, cells and streaming.
- [Deterministic replays](gameplay/replays): what repeatable content buys you.
- [Determinism rules](reference/determinism).
