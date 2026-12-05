---
title: Scatter foliage
summary: Define foliage types on a world's terrain layers, scatter grass, flowers, bushes, rocks and trees (or your own glTF models) over the ground, and tune their density, distances and wind.
time: 25 minutes
needs: The example project (examples/jac), built; Sculpt and paint terrain read first
---

Foliage in Klytotech is a set of **scatter rules** on a world's terrain:
"grass clumps where the grass layer is painted, 0.3 per square metre, on
slopes under 30 degrees". The editor scatters instances from those rules
into the zones they stand in, and the runtime draws them instanced, with
levels of detail and wind. The built-in shapes (grass, flowers, bushes,
rocks and six tree species) are generated procedurally, so a project needs
no plant art at all; a type can also draw a glTF model instead.

In this guide you add a new flower type to the example's `Outdoors` world,
give the world a stronger wind, scatter, and look at what was stored. Then
you go through every property a foliage type has.

:::shot nature
Grass, flowers, broadleaf trees, bushes and a pine scattered over the Meadow's terrain
caption: Built-in foliage shapes in the `Outdoors` world of `examples/jac`.
:::

## Where foliage lives

- **Rules** are `foliage` nodes inside the world's `terrain` node, in its
  `.kworld` file (up to 16 per world).
- **Instances** are stored per zone, in a `foliage` section of each zone
  file, as positions, rotations and scales. Loading a zone never
  rescatters: what was scattered and saved is what you get.
- Scattering is deterministic: it is seeded by the world seed, the column
  and the type's name, and reads only the terrain data. Scattering the same
  terrain twice gives the same instances.

A rule from `examples/jac/worlds/Outdoors/Outdoors.kworld`:

```kdl
foliage "oak" shape="tree" layer=0 density=0.0007 min-slope=0.0 max-slope=25.0 min-height=2.0 max-height=96.0 min-scale=0.55 max-scale=1.25 size=8.5 hlod=#true {
    color 0.22 0.42 0.12 1.0
}
```

And what a zone file stores for it (from
`worlds/Outdoors/zones/x+0000.y+0000.z+0000.kzone`):

```kdl
section "foliage" {
    foliage version=1 {
        type "tuft" {
            i 14 179 138 2516 101
            i 242 156 69 2525 102
            ...
```

Each `i` row is one instance: zone-local x, y, z in centimetres, yaw in
tenths of a degree, and scale in percent. Instances are grouped under their
type's **name**, so renaming a type orphans its instances (see
Troubleshooting).

## Add a flower and scatter it

:::warn
**Rescattering replaces hand-placed foliage.** Every zone of the example's
Outdoors world is a Full neighbour of every other, so a scatter always
rescatters the Meadow too, and drops the groves, stones and pond plantings
that the example's generator placed by hand. Saving also writes the
Meadow back without its `JacDeathZone`: the editor doesn't load game
modules, so it skips the components they define. Work on a scratch copy,
as below. See [Known issues](reference/known-issues).
:::

:::steps
### Make a copy of the example
```sh
zig-out/bin/klyto-example-jac my-jac
```
It prints `wrote my-jac`. Keep the editor closed while you edit the copy's
files: the editor writes its own copy of the terrain settings back into the
world file when it saves.

### Add a foliage type
Open `my-jac/worlds/Outdoors/Outdoors.kworld`. Inside the `terrain`
node, after the last `foliage` node (`snag`), add:

```kdl
    foliage "foxglove" shape="flower" layer=3 density=0.05 min-slope=0.0 max-slope=20.0 min-height=0.0 max-height=96.0 min-scale=0.8 max-scale=1.4 size=0.9 hlod=#false {
        color 0.78 0.35 0.72 1.0
        stem-color 0.2 0.38 0.12 1.0
    }
```

`layer=3` is the fourth splat layer, `meadow`: foxgloves grow only where
that layer is painted, in proportion to its weight.

### Give the world a stronger wind
Still inside the `terrain` node, add:

```kdl
    wind strength=1.6 direction=45.0
```

The example has no `wind` node because it uses the default (strength 1, a
breeze, blowing towards +X).

### Open the Meadow
```sh
zig-out/bin/klyto-editor --project my-jac
```
Switch to the Outdoors world with the toolbar breadcrumb and make the
**Meadow (x+0000.y+0000.z+0000)** active. Open **View > Terrain**.

If the panel shows `This world's terrain settings are invalid (see the
console)`, the console line `world Outdoors: terrain settings: ...` says
what is wrong (Troubleshooting below).

### Scatter
At the bottom of the Terrain panel, click **Scatter foliage**. The button
appears only in worlds that have at least one foliage type.

The status line reads `Scattered N foliage instances`, and foxgloves appear
over the meadow-painted ground, among the other plants. Every editable zone
(the active zone and its Full neighbours) is rescattered as one undo step
named `Scatter foliage`; **Edit > Undo** puts the old instances back.

### Watch the wind
Press **Play** (F5), walk through the Entrance Hall portal into the Meadow, and look: the grass, flowers and
crowns sway harder than before, with gusts rolling across the ground
diagonally between +X and +Z. Stop play (Shift+F5) when you have seen it.

### Save
Press **Ctrl+S**. The rescattered zones are marked changed by the scatter,
so their `.kzone` files are written with a new `foliage` section, now with
a `type "foxglove"` group.
:::

:::shot worlds-foliage-scatter
The Terrain panel after clicking Scatter foliage, its status line reading "Scattered N foliage instances", beside the viewport showing the Meadow's rescattered grass and flowers
caption: **Scatter foliage** rescatters the active zone and its Full neighbours.
:::

### What just happened

For each column with a terrain tile, each type lays a jittered grid with
one candidate per `1 / density` square metres. A candidate is kept with a
probability equal to the type's layer weight at that point (full weight:
every candidate), and only if it stands on terrain (not in a hole), its
height is within `min-height`..`max-height` and the ground's slope within
`min-slope`..`max-slope`. Its yaw is random and its scale lies between
`min-scale` and `max-scale` (for trees, skewed towards the large end, so
most are mature). Instances go to the zone owning the cell they stand in;
where no zone owns that cell (ground below a column's lowest zone), the
column's nearest zone takes them.

Positions use the terrain surface physics uses, including the static
vertex offsets of layers drawn with shader-graph materials
([Sculpt and paint terrain](worlds/terrain)).

:::note
**Sculpting doesn't move foliage.** After reshaping or repainting the
ground, click **Scatter foliage** again. Plants are not rescattered when
you load a zone.
:::

## Foliage type properties

| Property | Meaning | Default |
| --- | --- | --- |
| `"name"` (argument) | Identifies the type; instances are stored under it | `""` |
| `shape=` | Built-in shape (below) | `grass` |
| `layer=` | Index of the splat layer it grows on (0 = first `layer` node) | 0 |
| `density=` | Instances per square metre at full layer weight, 0 to 100 | 0.1 |
| `min-slope=`, `max-slope=` | Slope range in degrees from level | 0, 90 |
| `min-height=`, `max-height=` | Ground height range in metres (world Y) | unlimited |
| `min-scale=`, `max-scale=` | Random scale range; `min-scale` must be above 0 | 1, 1 |
| `size=` | Height in metres at scale 1 (for a model: a multiplier on its own size) | 1 |
| `hlod=` | Include in the zones' HLOD bakes (`#true` / `#false`) | `#false` |
| `color` child | Linear colour of leaves, blades or petals, four numbers | 0.3 0.5 0.2 1 |
| `stem-color` child | Colour of stems, trunks and branches (rocks: their moss) | the shape's own |
| `wind=` | How much it sways: 0 = the shape's default (1, rocks 0), negative = not at all | 0 |
| `lod1=`, `lod2=` | Distance in metres where levels of detail 1 and 2 take over | the shape's |
| `distance=` | Distance beyond which the type fades out | the shape's |
| `mesh=` | A glTF model's asset GUID, drawn instead of the shape | none |
| `material=` | A shader-graph material's asset GUID (`.kmat`) | none |

`hlod=#true` suits anything seen from far away (trees, bushes, rocks);
grass and flowers are usually left out, as in the example.

## The built-in shapes

| `shape=` | What it makes | Variants | Levels of detail |
| --- | --- | --- | --- |
| `grass` | A clump of curved blade cards | 3 | 2 |
| `flower` | Stems and leaves with flower heads; `color` is the petals' | 3 | 2 |
| `bush` | A dome of leafy puffs | 3 | 3 |
| `rock` | A rounded, noise-displaced boulder, mossy on top; no wind | 3 | 3 |
| `tree` | An oak-like broadleaf: curved trunk, limbs, a round crown of leafy clumps | 8 | 3 |
| `birch` | Tall and slender, pale bark, an airy crown | 8 | 3 |
| `round-tree` | A small bushy tree with a rounded crown | 8 | 3 |
| `pine` | An open conifer: irregular whorls of needle pads | 8 | 3 |
| `spruce` | A dense conical conifer of overlapping skirts | 8 | 3 |
| `dead-tree` | Bare trunk and forked limbs | 8 | 3 |

Each instance draws one variant, picked from a hash of its position. Trees
have six mature variants and two young ones (slimmer, with smaller crowns);
an instance whose scale lies in the lowest fifth of its type's range draws
a young one. The renderer and HLOD bakes pick the same variant.

The shapes and their painterly textures (blade, flower, leaf and needle
sprays, bark, birch bark, stone) come from `engine/procgen`
(`kly/procgen.h`): pure, seeded generators that make them when a terrain
renderer is created. They are presentation only and never part of the
simulation.

:::shot pond
The Meadow's pond with reeds, marsh marigolds and stones on its shore, the portal beyond
caption: The example's `reed` type is the built-in `grass` shape at `size=1.2`, growing only on the `mud` layer between -0.5 and -0.04 m.
:::

The example's pond plants show how the height limits work: `reed` and
`marsh marigold` grow on layer 4 (`mud`), and their `min-height` /
`max-height` keep them to the shallows.

## Levels of detail and distance

Foliage is drawn instanced per zone, type, variant and level of detail.
Instances are culled in 16 m runs; each level draws the instances in its
distance band, and neighbouring levels cross-fade with a dither over the
last 15% before each switch (the far end over its last 20%).

Without `lod1`, `lod2` or `distance`, a type uses its shape's defaults,
scaled by the square root of its `size` over the shape's default size
(clamped to 0.5–3 times):

| Shape | Default size (m) | Level 1 at (m) | Level 2 at (m) | Fades out by (m) |
| --- | --- | --- | --- | --- |
| `grass` | 0.7 | 14 | none | 45 |
| `flower` | 0.45 | 12 | none | 40 |
| `bush` | 1.4 | 22 | 60 | 220 |
| `rock` | 1.2 | 25 | 80 | 300 |
| `tree`, `pine` | 8 / 9 | 40 | 120 | 600 |
| `birch`, `spruce` | 10 / 11 | 40 | 120 | 600 |
| `round-tree` | 5 | 32 | 100 | 450 |
| `dead-tree` | 7 | 40 | 120 | 500 |

Every type is also cut off at the view's foliage distance, 400 m by
default. Beyond the foliage, zones at the LOD tier show the types with
`hlod=#true` in their baked HLODs: built-in shapes as their last level of
detail, models as the model itself.

## The density setting

Players can thin foliage out with the **Foliage density** setting
(`render.foliage.density`, category Detail): 0 to 1, default 0.75, presets
0.25, 0.5, 0.75 and 1. It skips a fraction of the instances (1 minus the
setting), spread evenly and the same ones every frame. It is presentation
only: the stored instances, and the simulation, don't change. See
[Settings and performance](ship/performance).

## Wind

The world's `wind` node (inside `terrain`) sets the wind every type sways
in:

| Property | Meaning | Default |
| --- | --- | --- |
| `strength=` | 0 = still, 1 = a breeze, up to 100 | 1 |
| `direction=` | Where it blows towards, in degrees from +X towards +Z | 0 |

Gusts roll across the ground along the direction; each plant sways from its
root and its tips flutter. A type's `wind=` scales its own sway (`-1`: rigid).
Wind is computed from presentation time only, in every render pass (so
shadows and depth agree), with motion vectors for TAA; it never moves
anything the simulation or physics sees.

## A glTF model as foliage

A type with `mesh=<GUID>` draws a model asset instead of its built-in
shape: every mesh of the model placed by its nodes, at the model's own size
times `size` (so `size=1.0` is as authored) and the instance's scale, with
its materials' base colours and textures, cut out where a material is
masked. It sways from its feet (y = 0) up.

:::steps
### Import the model
Put the `.glb` or `.gltf` under the project's `assets/` folder; the editor
imports it and writes a `.kmeta` sidecar next to it (see
[Import from Blender](look/blender)).

### Copy its GUID
The first line of the sidecar holds it, for example
`examples/jac/assets/kit/bench.gltf.kmeta` starts with
`asset version=1 guid=...`.

### Name it in a foliage type
The example's `kaykit stone` type draws a rock model from the art packs:

```kdl
foliage "kaykit stone" shape="rock" layer=2 density=0.002 min-slope=0.0 max-slope=60.0 min-height=-32.0 max-height=96.0 min-scale=0.75 max-scale=1.3 size=6.0 hlod=#true mesh=15045886345244223577 {
    color 1.0 1.0 1.0 1.0
}
```

### Scatter and check
Click **Scatter foliage**. A type whose model isn't loaded draws nothing,
so the example's `kaykit stone` shows only after
`zig build example-assets -Dfetch-art` has fetched the packs.
:::

Model foliage is rougher than the built-in shapes: one variant, up to four
material slots (base colour and texture only), and levels of detail
simplified from the model when it loads ([Known issues](reference/known-issues)).

## Foliage drawn with a shader-graph material

`material=<GUID>` draws a type with a `.kmat` material in lit views (the
type's colour is the fallback until the material's shader is available).
Such a type moves only by its material's vertex offset: it gets no built-in
wind, and it switches levels of detail at the band edges without the
dithered cross-fade.

## Troubleshooting

- **The Terrain panel shows `This world's terrain settings are invalid`.**
  The console has `world Outdoors: terrain settings: foliage "foxglove" is
  invalid` when a type's `layer` is past the last layer, `density` is
  negative or above 100, `min-scale` is 0 or above `max-scale`, `size` is
  0, or `shape=` isn't one of the names above (it is matched exactly).
  `more than 16 foliage types` means the world has too many.
- **There is no Scatter foliage button.** The world has no `foliage` types.
- **A type you renamed lost its plants.** Zone files store instances under
  the type's name; on load the console warns `foliage: unknown type "old
  name" (line N) skipped`. Rescatter, or rename it back.
- **Foliage in a project that had none isn't saved.** The editor registers
  the zones' `foliage` section when it opens a project that has foliage
  types. After adding the first type to a project, reopen it in the editor
  before scattering.
- **Plants float or are buried after sculpting.** Click **Scatter
  foliage** again.
- **The hand-placed Meadow trees are gone.** Restore the zone files from
  git or rerun `zig-out/bin/klyto-example-jac` (see the warning above).

## Next

- [Sculpt and paint terrain](worlds/terrain): paint the layers foliage grows on
- [Make a world of zones](worlds/zones): which zones a scatter touches
- [The Meadow outdoors](walkthrough/outdoors): how the example's foliage was planted
- [Settings and performance](ship/performance): the Foliage density setting
- [Known issues](reference/known-issues)
