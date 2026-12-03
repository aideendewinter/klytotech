---
title: Author a world shift
summary: Pair two worlds, write a .kfx blend effect and shift the player between worlds from game code, at the same place or to a chosen target.
time: 30 minutes
needs: The example project (examples/jac), built; Your first game module
---

A **world shift** moves an entity, usually the player, from one world to
another, with an authored blend between the two views: the material and
spectral realms of Soul Reaver, a dream, a memory. It needs no portal.
Between **paired worlds**, which share their cells, the player stays at
the same place and the shift can start the tick it is asked for.

The example has one: when Jac walks into the Meadow's pond, Jac dies and
is shifted to the Entrance Hall of the `Spirit` world with a dissolve.

In this guide you will:

1. run the example's death shift and read how it is made;
2. look at the `Main`–`Spirit` pair in `project.kproj`;
3. write your own `.kfx` effect;
4. add a game module that shifts the player between `Main` and `Spirit`
   at the same place when a key is pressed.

## The pieces

| Piece | Where | Purpose |
| --- | --- | --- |
| A world pair | `project.kproj` (`pair`) | same cells in both worlds; the partner's zones are kept ready |
| A shift effect | a `.kfx` asset under `assets/` | the composite, its curves, and the default duration |
| A shift request | game code, `KlyGameApi.world_shift` | who shifts, where to, with which effect |

## Run the example's shift

:::steps
### Start the player with the game module
```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player examples/jac --modules
```

The death zone is a `JacDeathZone` component from `jac_game`; without
`--modules` the Meadow's zone file logs `skipping unknown component` for
it and nothing happens at the pond.

### Go to the Meadow and walk into the pond
Walk through the portal in the Entrance Hall (see
[Link worlds with a portal](worlds/portals)), then on towards the pond
beyond the Meadow's portal. As Jac enters the pond, the log says
`Jac died (1); shifting to Spirit` and the picture dissolves, over
1.5 seconds, into the Spirit Hall.

:::shot pond
The pond in the Meadow: reeds, stones, shader-graph water, and the portal beyond
caption: The pond is the death zone `death_by_the_pond`, a 6 x 4 x 6 m box centred on it.
:::

### Wake in the Spirit world
Jac stands in the Spirit world's zone `x+0000.y+0000.z+0000` ("Spirit
Hall") at (17, 0.2, 17): a floor slab and four pillars, the same cells
the Entrance Hall covers in `Main`. When the shift reports done, Jac is
alive again.
:::

:::shot worlds-shifts-spirit-hall
The editor on the Spirit world: the Zone Map shows Spirit Hall, Spirit Gallery and Spirit Library in a row with Spirit Hall active, and the viewport shows its four pillars (the floor slab is a collider without a mesh, which the editor marks with a small proxy box)
caption: The Spirit world's zones cover the same cells as `Main`'s Entrance Hall, Gallery and Library.
:::

### What just happened

The trigger is an entity in the Meadow's zone file
(`examples/jac/worlds/Outdoors/zones/x+0000.y+0000.z+0000.kzone`):

```kdl
entity 5350631499571921666 {
    KlyName name="death_by_the_pond"
    KlyTransform { pos 32.0 0.0 52.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    JacDeathZone respawn_zone=11302940439461674434 effect=5784384168098028541 duration=1.5 {
        half_extents 3.0 2.0 3.0
        respawn_pos 17.0 0.2 17.0
    }
}
```

`respawn_zone` is the zone key of `w:Spirit/x+0000.y+0000.z+0000` and
`effect` the GUID of `assets/fx/shift_death.kfx` (from its `.kmeta`). `jac_game`'s `death_system` checks each tick
whether the player is inside a death zone's box, and if so turns the
zone-local `respawn_pos` into a global position in the respawn zone's
world and asks for a shift:

```c
KlyWorld *to;
KlyGlobalPos at;
if (!j->g->zone_point(rt, z[i].respawn_zone, z[i].respawn_pos, &to, &at)) continue;
...
v->shift = j->g->world_shift(rt, player, &(KlyShiftDesc){
    .to_world = to, .position = kly_shift_target(at), .effect = z[i].effect,
    .duration_s = z[i].duration, .on_ready = KLY_SHIFT_WAIT, .flags = KLY_SHIFT_CARRY_ATTACHED });
```

and later, while Jac is dead, waits for it:

```c
if (!v->shift || j->g->shift_state(rt, v->shift) == KLY_SHIFT_DONE) {
    v->dead = false;
    ...
}
```

`Outdoors` (64 m cells) and `Spirit` (32 m cells) are not paired, so this
shift names an explicit target with `kly_shift_target`. A shift that keeps
the position needs both worlds to have the same cell size.

A shift goes through three states (`KlyShiftState`):

1. **`KLY_SHIFT_PENDING`**: waiting for the destination. With
   `KLY_SHIFT_WAIT` the shift system hints the destination zone at Full to
   the streamer and waits until it is resident; `KLY_SHIFT_FORCE` goes
   ahead at the next update whatever is loaded.
2. **`KLY_SHIFT_BLENDING`**: from the first blend tick, gameplay runs in
   the destination world. The entity, its physics body and, with
   `KLY_SHIFT_CARRY_ATTACHED`, everything attached to it with
   `(KlyAttachedTo, e)` (cameras, held items, followers) have already
   moved; rotation is unchanged. The source world is only drawn.
3. **`KLY_SHIFT_DONE`**: the blend is over. A handle stays valid forever:
   a finished or cancelled shift reports Done.

Blends advance on simulation time, in the tick (`kly_shift_update` runs
after streaming), so a recorded session replays the same shift on the
same ticks. One entity has at most one shift in flight, and saves keep
shifts in flight: a game saved mid-blend resumes where it was.

## Paired worlds

The pair is one line of `examples/jac/project.kproj`:

```kdl
project "Jac's First Session" version="0.1.0"
world "Main"
world "Outdoors"
world "Spirit"
pair "Main" "Spirit" mirror="prefetch"
module "jac_game"
start "w:Main/x+0000.y+0000.z+0000"
```

- Both worlds must be listed before the `pair` line, and each world can
  have one partner.
- They must have the same `cell-size` in their `.kworld` files
  (`Main.kworld` and `Spirit.kworld` both say `cell-size 32 16 32`).
  Cells are aligned on the same origin in every world, so zone
  `x+0001.y+0000.z+0000` covers the same space in both.
- `mirror` sets the tier the partner's zone is kept at while a zone is
  Full: `"prefetch"` (the zone file read into memory, not instantiated)
  or `"lod"` (its baked LOD shown). Either way a shift into the partner
  finds its zone at hand and can start blending in the tick it was asked
  for.

To pair two worlds of your own, add the second world as in
[Make a world of zones](worlds/zones), give it the same `cell-size`, and add
a `pair` line, with the editor closed (it rewrites `project.kproj` when it
saves). There is no editor command for pairs, and no overlay that ghosts
the paired world over the viewport yet; edit the partner world by
switching to it in the breadcrumb.

## The effect file

`examples/jac/assets/fx/shift_death.kfx`, in full:

```kdl
kfx version=1
composite "dissolve"
duration 1.5
curve "t" {
    key 0 0 interp="smooth"
    key 1 1
}
post "Spirit" desaturate=0.6 distortion=0.1 {
    tint 0.6 0.7 1.0
}
cue "sfx/shift_whoosh" at=0.0
```

Every node the parser (`engine/shift/shift_fx.c`) understands:

| Node | Meaning |
| --- | --- |
| `kfx version=1` | header |
| `composite "NAME"` | `crossfade`, `dissolve`, `radial-wipe` (from the player outwards), `heat-haze`, or the name of a custom Slang composite |
| `duration SECONDS` | used when the shift request gives none (`duration_s = 0`) |
| `curve "NAME" { key TIME VALUE interp="..." ... }` | a curve over the blend; `TIME` is 0..1 of the duration; `interp` is `linear` (default), `step` or `smooth` and applies to the segment starting at that key |
| `curve "t"` | drives the composite's blend position (default: 0 to 1, linear) |
| other `curve` names | extra composite parameters, in file order (up to 4) |
| `post "WORLD" desaturate= distortion= { tint R G B }` | a post-process on that world's view during the blend |
| `cue "NAME" at=TIME` | an audio cue fired once when the blend passes `TIME` |
| `camera { shake { key ... } fov { key ... } }` | a camera shake amount and a field-of-view offset in degrees |

Limits: 8 curves of up to 16 keys, 4 `post` nodes, 8 cues, names up to 47
characters. An effect that can't be loaded logs
`shift: effect ... not found; using crossfade` and the shift goes on with
the built-in crossfade; `effect = 0` asks for the crossfade directly.

:::warn
**Only the composite and its curves are drawn so far.** The runtime
evaluates `post`, `cue` and `camera` (they reach `KlyShiftBlend` and the
shift events), but nothing applies them yet: the Spirit tint, the
whoosh and any shake or FOV curve have no effect in the player. See
[Known issues](reference/known-issues).
:::

The player setting `render.shift.quality` (`full` or `simplified`) draws
every shift as a crossfade when set to simplified.

### Geometry that morphs during a shift

A mesh can morph into a partner mesh while a shift blends: give it the
glTF extras `"kly_morph_pair": "<other mesh name>"`. The partner must be
in the same file and match it exactly (same submeshes, vertex counts and
index order); otherwise the importer warns
`meshes "..." and "..." are not a morph pair (submeshes, vertex counts or vertex order differ)`
and drops the pair. During the blend the source world's meshes move
towards their pair and the destination's come from theirs, by the
composite's `t`.

### A custom composite

A `composite` name that isn't built in names a Slang shader, `NAME.slang`,
found next to the `.kfx`, in the project's `shaders/`, `assets/` or
`assets/shaders/`. It imports the module `kly_shift` and defines

```text
[shader("fragment")] float4 fs_composite(float4 pos : SV_Position) : SV_Target
```

using the module's `shift_t()`, `shift_params()`, `shift_center()`,
`shift_uv(pos)`, `from_color(px)`, `to_color(px)`, `sample_from(uv)`,
`sample_to(uv)`, `from_depth(px)` and `to_depth(px)`. The runtime compiles
it with `slangc` (`$KLY_SLANGC`, else on `PATH`) when the effect first
loads, and keeps the SPIR-V in `.klyto/shaders/` and in the project's
`shaders/compiled/` (commit that, so players never need `slangc`). A
composite that fails to compile draws as a crossfade. See
[Shader-graph materials](look/shader-graphs) for Slang in Klytotech.

## Shift between Main and Spirit with a key

:::steps
### Make a copy of the example
```sh
zig-out/bin/klyto-example-jac my-jac
```
It prints `wrote my-jac`. You change the copy, so the checkout stays clean.

### Write an effect
Create `my-jac/assets/fx/shift_spirit.kfx`:

```kdl
kfx version=1
composite "radial-wipe"
duration 0.8
curve "t" {
    key 0 0 interp="smooth"
    key 1 1
}
```

Open the project in the editor once (`zig-out/bin/klyto-editor --project
my-jac`), so the asset database gives the new file its `.kmeta`
sidecar with a GUID, then close it.

### Bind a key
Add an action to `my-jac/input.kdl`:

```kdl
action "spirit" kind="button" {
    key "T"
}
```

### Write the module
Save this as `my-jac/src/spirit.c`. Its system finds the player,
waits for any shift in flight, and on the `spirit` action shifts between
`Main` and `Spirit` at the same position:

:::snippet snippets/worlds-shifts.c#system
:::

The shift handle lives in a component on the player, so a hot reload
keeps it:

:::snippet snippets/worlds-shifts.c#component
:::

and the module's entry points:

:::snippet snippets/worlds-shifts.c#load
:::

Put the three parts together with the includes and
`KLY_MODULE_DECLARE()` at the top, as in the full file
`docs/manual/snippets/worlds-shifts.c`. To use your new effect, change
`"fx/shift_death.kfx"` to `"fx/shift_spirit.kfx"`.

### List the module
Add `module "spirit"` under `module "jac_game"` in
`my-jac/project.kproj` (editor closed). The runtime builds
`src/<name>/*.c` or `src/<name>.c` for every listed module.

### Run and press T
```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player my-jac --modules
```

After the intro, press **T** in the Entrance Hall. The log says
`shifting Main -> Spirit`, the Spirit Hall wipes in from Jac outwards,
and Jac stands at the same spot on the Spirit floor. Press **T** again to
go back. Because the worlds are paired, each shift starts blending at
once.
:::

### What just happened

`KlyGameApi` (in `ctx->host_user`, see [Your first game module](gameplay/first-module))
is how a module reaches the runtime: `world(rt, key)` finds a world,
`world_key(w)` names one, `entity_world_pos` says where an entity is,
`asset(rt, path)` turns a path under `assets/` into a GUID (0 without the
asset database), and `world_shift` / `shift_state` request and follow a
shift. `KLY_SHIFT_SAME_POSITION` keeps the global position; for an
unpaired world, use `zone_point` and `kly_shift_target` as `jac_game` does.

The shift request is all of `KlyShiftDesc`:

| Field | Meaning |
| --- | --- |
| `to_world` | destination world |
| `position` | `KLY_SHIFT_SAME_POSITION`, or `kly_shift_target(global_pos)` in the destination |
| `effect` | `.kfx` asset GUID; 0 = built-in crossfade |
| `duration_s` | seconds; 0 = the effect's `duration`; neither = instant |
| `on_ready` | `KLY_SHIFT_WAIT` or `KLY_SHIFT_FORCE` |
| `flags` | `KLY_SHIFT_CARRY_ATTACHED` |

## Troubleshooting

**`shift: Outdoors -> Spirit keeps the position only between worlds with the same cell size; give a target`.**
`KLY_SHIFT_SAME_POSITION` between worlds with different cell sizes. Use
`kly_shift_target` with a position in the destination world.

**`shift: entity ... is already shifting`.** One shift per entity at a
time; wait for `KLY_SHIFT_DONE` as the snippet does. `world_shift`
returns 0 in this case.

**`shift: entity ... needs a transform, (InZone, z) and a destination world`.**
`to_world` was NULL (a misspelt world key passed to `world`) or the entity
isn't in a zone.

**`shift: effect ... not found; using crossfade`.** The effect GUID names
no asset, or the `.kfx` failed to parse; a parse error is logged before
it as `runtime: shift effect fx/....kfx: <file>:<line>: <message>`, for
example `unknown interp "ease" (linear, step, smooth)` or
`key time must be within 0..1 and the value finite`.

**`project.kproj:0: paired worlds Main and Spirit must share a cell size`.**
The project doesn't load. Give both `.kworld` files the same `cell-size`.

**`pair "Main" "Ghost": worlds must be listed before and differ`.**
Move the `pair` line below both `world` lines.

**The shift stays Pending.** With `KLY_SHIFT_WAIT`, the destination zone
is still loading, or the target lies in a cell with no zone in the
destination world. Check the target, or use `KLY_SHIFT_FORCE`.

:::warn
**Save the Meadow's zone with care in the editor.** The editor doesn't
load game modules, so it reads the example's zone files without their
game components (`JacDeathZone`, `JacDoor`, `JacGreeter`: the log says
`skipping unknown component`). Saving a zone the editor has loaded
writes it from the editor's copy, without them. Keep the example's zone
files under version control and check the diff after saving.
:::

## Next

- [Link worlds with a portal](worlds/portals): move between worlds through a doorway instead
- [5. Death and the Spirit world](walkthrough/spirit): the walkthrough's version of this shift
- [Make a world of zones](worlds/zones): worlds, cell sizes and the neighbour graph
- [Hot reload](gameplay/hot-reload): change the module while the game runs
- [Deterministic replays](gameplay/replays): shifts replay tick for tick
- [Known issues](reference/known-issues)
