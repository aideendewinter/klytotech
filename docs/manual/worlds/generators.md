---
title: Write a zone generator
summary: Write a seeded C function that fills zones with tiles and entities when they first load, register it with the runtime, and check that every run makes the same zone.
time: 45 minutes
needs: The engine built from source; Make a world of zones; C
---

A **zone generator** is a C function that makes a zone's content when the
zone streams in, instead of reading it from a hand-built `.kzone` file. It
gets the zone's ID, a seed derived from the world's seed and the zone, the
seams it shares with its neighbours and its parameters from the world
file, and writes tiles and entity spawns, which the runtime instantiates
exactly like authored content. Because every input is fixed, the same
zone comes out the same on every run, every platform and every thread
count, so replays and saves keep working.

In this guide you write a generator called `ruins` that lays a floor and
scatters stone pillars over a zone, give it parameters in a new world
`Ruins`, register it from a small host program, and run it.

:::warn
**Generators can't be registered from a hot-reloaded game module yet.**
A game module reaches the engine only through `KlyGameApi` and
`KlyModuleApi`, which have no entry for zone generators, and a module
library links no engine symbols. A generator is registered by a program
that embeds the runtime (a host, like `klyto-player` itself, built against
the engine), or by a module compiled into such a host
(`KlyRuntimeDesc.static_modules`). `klyto-player` and the editor register
none, and the editor can't run or bake a generator. See
[Known issues](reference/known-issues).
:::

## How generation fits in streaming

A zone streams in through these stages (`kly/stream.h`, `kly/runtime.h`):

1. **Read** (I/O job): the zone's `.kzone` file, if it has one.
2. **Generate** (I/O job): only for zones marked as generated. The
   runtime finds the generator registered for each of the zone's cells
   and runs it into a *sink*: a tile grid and a list of spawns.
3. **Instantiate** (main thread, at the next tick): the file's entities,
   then one entity per spawn, the tiles into the world's tile grid with
   their colliders, then saved changes on top.

Like every load, a generated zone requested in one tick is applied in the
next, whatever the generator's speed. A cell no generator covers keeps
its authored content only.

## The generator

A generator is a `KlyZoneGenFn` (`kly/zonegen.h`):

```c
typedef bool (*KlyZoneGenFn)(const KlyZoneGenInput *in, KlyZoneSink *out, void *user);
```

Its input:

| Field | What it is |
| --- | --- |
| `world_key` | The world's key, `"Ruins"`. |
| `world_seed` | The world's `seed=` from its `.kworld`. |
| `zone_key` | The zone's key (the hash of its fully qualified ID). |
| `seed` | `kly_wfc_zone_seed(world_seed, zone_key)`: the seed to use. |
| `cell` | The world cell being generated (the generator runs once per cell of the zone). |
| `tiles` | That cell's box on the tile grid, in global tile coordinates. |
| `seams` | The seam lattice for tile solves, or `NULL` when the world's tileset doesn't fit its cells. |
| `params` | The world file's `generator name="…"` node with the generator's name, or `NULL`. |
| `version` | The registered generator version. |

Its output goes into the sink: tiles with `kly_tile_grid_set(out->tiles,
x, y, z, layer, cell)` or a whole solve, and entities with
`kly_zone_sink_spawn`. A spawn (`KlyZoneSpawn`) has a stable 64-bit `id`
(the entity's GUID), a `type` name, and a zone-local position and
rotation. Return `false` to report a failure.

This is the `ruins` generator:

:::snippet snippets/worlds-generator.c#generator
:::

### What makes it deterministic

- **Everything comes from `in`.** The seed is the zone's, not a clock or
  `kly_rng_entropy`; the parameters are the world file's. The world's
  `seed=` changes every zone at once.
- **One random stream, drawn in a fixed order.** `kly_rng_seed(in->seed,
  1)` gives a `KlyRng`; each draw is its own statement, because C doesn't
  fix the order in which a function's arguments are evaluated, and two
  compilers could otherwise swap x and z.
- **Stable IDs.** `kly_zone_spawn_id(in->seed, n)` gives spawn `n` the same
  GUID every time. Saves record changes to generated entities by GUID
  (a pillar knocked over stays knocked over), and a spawn whose GUID is
  already live (it walked into a neighbouring zone that stayed loaded) is
  not made twice.
- **Thread safety.** The function runs on a streaming job thread, under the
  world's reader lock. It must not change worlds, zones or the ECS, and
  must not keep state between calls in globals. Read `user` only.
- **Tiles across seams.** `kly_wfc_lattice_solve` solves the cell's
  block of tiles with the seams it shares with its neighbours solved
  first, from seeds of the zones on both sides, so two neighbouring zones
  agree on their border whichever is generated first (see
  [Build rooms with the tile tools](worlds/rooms#ktiles) for tilesets).

:::note
**One cell per zone, for now.** The generator runs once per cell of a
zone, with the same `seed`, and spawn positions are zone-local. For a zone
of several cells, mix `in->cell` into the spawn IDs (with
`kly_hash_combine`) so cells don't make the same GUIDs, and offset
positions by the cell's place in the zone, which the input doesn't give
you directly. This guide
uses one-cell zones.
:::

## Give a spawn its components

A spawned entity arrives with its GUID, its name (the spawn's `type`), a
`KlyTransform`, `(InZone, zone)` and `(InWorld, world)`. Everything else
comes from the host's `spawn` hook (`KlyRuntimeHooks.spawn`), which runs
on the main thread as each spawn is instantiated:

:::snippet snippets/worlds-generator.c#spawn
:::

The floor gets a static box body, the pillars the example's
`kit/pillar.gltf` model. Bodies are created after the hook, with the rest
of the zone's physics.

## Register it and run

:::steps
### Make a copy of the example
```sh
zig-out/bin/klyto-example-jac my-jac
```

It prints `wrote my-jac`.

### Add the Ruins world
In `my-jac/project.kproj`, add `world "Ruins"` after the other worlds and
point `start` at it, so a new game begins there:

```kdl
world "Ruins"
start "w:Ruins/x+0000.y+0000.z+0000"
```

(replace the existing `start` line). Then write
`my-jac/worlds/Ruins/Ruins.kworld`:

```kdl
world "Ruins" name="Ruins" seed=7
cell-size 32 16 32
overlap 4.0
hlod-levels 4
generator name="ruins" pillars=12 size=32.0 tiles=#false
zone "x+0000.y+0000.z+0000" name="Ruin East" {
    cell 0 0 0
}
zone "x+0001.y+0000.z+0000" name="Ruin West" {
    cell 1 0 0
}
```

The `generator` node is the generator's parameters: the runtime hands the
node whose `name=` matches the registered generator's name to it as
`in->params`. Every property is yours to define; the world file keeps
nodes it doesn't know as they are. The zones need no `.kzone` files.

### Write the host
Create `apps/ruins/main.c` in the engine checkout, with the generator and
the spawn hook above, and this `main`:

:::snippet snippets/worlds-generator.c#host
:::

The whole file is `docs/manual/snippets/worlds-generator.c`. In order,
`main`:

1. creates the runtime on the project;
2. registers the generator with the runtime's registry,
   `kly_runtime_zone_generators(rt)`, for every cell of `Ruins`
   (`whole_world`); a `region` (a `KlyCellBox` of world cells) limits it
   to part of a world;
3. marks each zone of `Ruins` as generated with
   `kly_world_zone_set_generator`, before anything streams;
4. starts a new game, which spawns the player in the start zone and waits
   for its zones, then runs 60 ticks;
5. looks up each zone's first pillar by the GUID the generator gave it.

### Build it
Add the host to the `apps` list at the top of `build.zig`, after
`klyto-player`:

```zig
const apps = .{
    .{ "klyto-player", .{"apps/player/main.c"} },
    .{ "klyto-example-jac", .{ "apps/example-jac/main.c", "examples/jac/gen_jac.c" } },
    .{ "ruins", .{"apps/ruins/main.c"} },
};
```

and build:

```sh
zig build
```

`zig-out/bin/ruins` is linked with the engine like the player.

### Run it
```sh
zig-out/bin/ruins my-jac
```

It prints one line per zone:

```text
w:Ruins/x+0000.y+0000.z+0000: first pillar at …
w:Ruins/x+0001.y+0000.z+0000: first pillar at …
```

with two positions inside the 32 m cell. `Ruin West` was loaded too: it is
a spatial neighbour of the start zone, so it is Full.

### Run it again
Run the same command again. The positions are identical, to the last
digit: same world seed, same zone keys, same parameters. Change `seed=7`
to `seed=8` in `Ruins.kworld` and run it once more: both zones change.
Change `pillars=12` to `pillars=3`: the first pillars stay where they
were, because the floor and pillars are drawn from the stream in the
same order.
:::

### What just happened

`kly_runtime_new_game` spawned the player at the start zone's centre and
settled streaming. The streamer saw that `Ruin East` and its Full
neighbour `Ruin West` were wanted, found that both were generated zones,
read their (missing) files and ran the `ruins` generator for each cell on
the I/O job queue. At the next tick, the runtime instantiated a
`ruin_floor` and twelve `ruin_pillar` entities per zone, called the spawn
hook for each, and built their bodies. Saving the game now would store
only what changed since generation.

## Tiles from a generator

Set `tiles=#true` in the `generator` node to make the `ruins` generator
solve each cell's block of tiles too. The runtime passes `seams` when the
world's tileset (its `tileset "name"` node, or else the project's first
tileset) fits the world's cells with at least three tiles per cell on each
axis; `Ruins` has no `tileset` node, so it uses `interior`, whose
2 × 4 × 2 m grid gives 16 × 4 × 16 tiles per cell. An unconstrained solve of
a kit meant for rooms gives a maze of walls: a generator normally steers
the solve through `KlyWfcLattice.intent` (a pure function of the tile
coordinate) or writes tiles itself with `kly_tile_grid_set`, finding tile
indices with `kly_tileset_find_tile(in->seams->ts, "floor")`. Write only
inside `in->tiles`: the runtime copies whatever the sink's grid holds into
the world.

## Generators and the rest of the engine

- **Lookup.** `kly_zone_generator_find` picks, for a cell, the registered
  generator with the smallest region containing it; a whole-world one is
  the fallback, and between equal regions the most recent registration
  wins. `kly_zone_generator_unregister` removes one.
- **Versions.** `KlyZoneGenDesc.version` is passed to the generator as
  `in->version`, and a generated zone records its generator's seed and
  version (`kly_world_zone_generator`); a saved generated zone's file
  holds them as `generator seed=… version=…`. Nothing regenerates zones
  when the version changes yet: bump it when the output changes, so the
  data says which version made a zone.
- **Marking zones.** A zone is generated when
  `kly_world_zone_generator(w, zone).generated` is set before streaming
  first looks at it. Set it in code, as the host above does: the
  `generator` node of a `.kzone` is read only when that file is
  instantiated, after the decision to generate was made.
- **Coarse pass.** `KlyZoneGenDesc.coarse` and `kly_zone_sink_coarse`
  describe a cheap occupancy pass for distant LOD. The runtime doesn't
  call it yet.
- **Terrain.** The sink holds tiles and spawns only. A generator can't
  write terrain heights, splat weights or holes; terrain comes from the
  world's `.kterr` files ([Sculpt and paint terrain](worlds/terrain)).
- **The editor.** The editor shows a generated zone's authored file only;
  it can't run a generator or save its output as an ordinary zone for you
  to edit further.

## Troubleshooting

- `stream: generate failed for zone 1234abcd…` (warning): the generator
  returned `false` (here: the tile solve left failed cells). The zone's
  content is dropped and it doesn't load; with several cells, the first
  failing cell stops the rest. The ID is the zone key in hexadecimal.
- `first pillar` lines say `not loaded`: the zone wasn't wanted (not the
  start zone or a Full neighbour of it), or it wasn't marked as generated
  before `kly_runtime_new_game`, or the generator's `world_key` doesn't
  match the world's key.
- `runtime: the project has no zone to start in`: the `start` line names a
  zone that isn't in the world file.
- `world Ruins: tileset "interior" (.ktiles) does not fit its cells: …;
  tiles are not loaded`: the tileset's grid unit doesn't divide the
  world's cell size; `seams` is then `NULL`.
- Pillars move between runs: something in the generator depends on more
  than its input: a global, the clock, `kly_rng_entropy`, an
  unspecified evaluation order, or a container iterated in hash order.
  `tools/lint-determinism.sh` catches wall-clock reads and unseeded
  randomness in the engine's own sources.
- Two cells of one zone have the same pillars, or half of them are
  missing: see the note on zones of several cells above.

## Next

- [Build rooms with the tile tools](worlds/rooms): tilesets and the solver
  a generator can use.
- [Make a world of zones](worlds/zones): zones, cells and streaming.
- [Deterministic replays](gameplay/replays): what determinism buys you.
- [Determinism rules](reference/determinism).
- [C API](reference/api): `kly/zonegen.h`, `kly/wfc.h`, `kly/runtime.h`.
- [Known issues](reference/known-issues).
