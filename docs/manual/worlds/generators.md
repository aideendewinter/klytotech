---
title: Write a zone generator
summary: Fill zones with content made by code, in the game as they stream in or baked in the editor, from a seed, the same on every run. An advanced path in C.
time: 45 minutes
needs: Make a world of zones; C; a hand-written game module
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
zones stream in, outside the game's tick, so you write one in C against
the engine's own API (`kly/zonegen.h`) in a hand-written game module
(`src/NAME/`, see [Your scripts](reference/build#scripts-module)), which
registers it when it loads. The editor never runs module code itself: to
show you a zone's content it runs the generator in a separate process.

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

The module registers the generator in its `load()`, with its types
(before `KLY_MODULE_TYPES_DONE`, so the editor can list it):

```c
ctx->api->zone_generator_register(ctx, &(KlyZoneGenDesc){
    .name = "ruins", .world_key = "Ruins", .whole_world = true,
    .version = RUINS_VERSION, .generate = ruins_generate });
```

Unloading or reloading the module unregisters it; a zone being generated
on a background thread at that moment finishes first, so reloading is
safe while the game streams. The parameters live in the world: in
**World Settings > Generators**, set **Name** to the generator's name and
**Parameters** to what it reads, as `name=value` pairs
(`pillars=12 size=32.0`). They are saved as one of the world file's
`generator` nodes.

A world can use several generators, each registered for a region of
cells (`.region`, the smallest region containing a cell wins). Type the
next one's name in the empty **Add generator** row; **Remove** deletes
one. Each zone runs the generator registered for its cells, with the
parameters of the entry that has that generator's name.

## Run it

- **In the game.** In **Zone Settings**, tick **Generated in the game**.
  The world file marks the zone, so the game knows before the zone
  streams in, runs the generator on a background thread and places what
  it made at the start of the next tick, next to anything you placed by
  hand.
- **Baked in the editor.** Press **Generate** in Zone Settings. The editor
  saves, runs the generator for that zone in a separate process (building
  your modules first), and puts what it made into the zone as ordinary
  content you can edit: objects as entities, tiles as manual tiles. It is
  one undo step; generating again replaces what the last bake made.
  With **Generate new zones** ticked in World Settings, every zone you
  create in that world is baked at once.
- **Baked again after a code change.** When your module rebuilds and
  reloads, the editor bakes again, one after another in the background,
  every zone loaded in the editor that holds an earlier bake. Each is its
  own undo step.

Spawned objects arrive with an ID, a name (the spawn's type) and a
position; your module's systems give them the rest (a model, a collider).
A program that embeds the engine can do it in a spawn hook instead, as
`docs/manual/snippets/worlds-generator.c` does:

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
- The engine records which generator version made a zone, but the game
  doesn't regenerate zones when the version changes. The editor bakes
  again after a reload only the zones it has loaded; others keep their
  bake until you press Generate there.

## Troubleshooting

| You see | What to do |
| --- | --- |
| *stream: generate failed for zone ...* in the log | The generator returned `false` (in the example, a tile solve that failed). The zone doesn't load. |
| Nothing is generated | **Generated in the game** isn't ticked for the zone, the module didn't load (see the Problems panel), or the generator is registered for another world key. |
| *The generator failed (or none is registered for this world)* | Generate found no generator for the zone's cells, or it returned `false`. Check the name and world key it registers with. |
| Objects move between runs | Something depends on more than the input: a global, the clock, or random numbers drawn in an unfixed order. |

See the reference: [Generators](editor/generators) lists every control.

## Next

- [Build rooms with the tile tools](worlds/rooms): tilesets a generator can use.
- [Make a world of zones](worlds/zones): zones, cells and streaming.
- [Deterministic replays](gameplay/replays): what repeatable content buys you.
- [Determinism rules](reference/determinism).
