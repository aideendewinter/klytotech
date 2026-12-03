---
title: Sculpt and paint terrain
summary: Shape a world's heightfield with the Terrain panel's brushes, paint its splat layers, cut holes, and see how terrain tiles are stored and streamed with zones.
time: 30 minutes
needs: The example project (examples/jac), built; the editor open on it
---

In this guide you reshape the ground around the Meadow in the example's
`Outdoors` world: raise a hill, level a terrace, run a ramp up to it, paint a
dirt path, cut a hole, and save. Along the way you will see what each brush
and setting does, where the terrain settings live in the world file, how a
splat layer can be drawn with a shader-graph material, and how terrain tiles
load and unload with the zones above them.

:::shot sky
The Meadow at golden hour, looking into the sun across the sculpted, painted terrain
caption: The `Outdoors` world of `examples/jac`: a heightfield in a bowl of hills, painted with grass, meadow, dirt, rock and mud layers.
:::

## How terrain is organised

Terrain is a heightfield split into **tiles, one per zone column**: the XZ
footprint of a cell column (cell `x`, `z`, every `y`). In `Outdoors` the cell
size is 64 × 32 × 64 m, so each tile covers 64 × 64 m.

- Each tile has `resolution` × `resolution` samples (2^n + 1, from 17 to
  1025). The last row and column of a tile are the first ones of its
  neighbour, and every write goes to every tile holding the sample, so seams
  never crack.
- Heights are 16-bit, spread over the world's `height-min`..`height-max`.
- Each sample has one weight per splat layer (the weights always sum to
  255) and a hole bit.
- Columns without terrain have no tile and no file.
- Tiles are stored one file per column:
  `worlds/<World>/terrain/x+0000.z+0000.kterr` (binary, deterministic bytes,
  written atomically, checked with CRCs when read).
- The settings (resolution, height range, layers, foliage rules, wind) are a
  `terrain` node in the world's `.kworld` file.

The example's nine Outdoors columns:

```text
examples/jac/worlds/Outdoors/terrain/
  x-0001.z-0001.kterr  x+0000.z-0001.kterr  x+0001.z-0001.kterr
  x-0001.z+0000.kterr  x+0000.z+0000.kterr  x+0001.z+0000.kterr
  x-0001.z+0001.kterr  x+0000.z+0001.kterr  x+0001.z+0001.kterr
```

## The terrain settings

Open `examples/jac/worlds/Outdoors/Outdoors.kworld`. The `terrain` node
(foliage rules cut here; see [Scatter foliage](worlds/foliage)):

```kdl
terrain resolution=65 height-min=-32.0 height-max=96.0 {
    layer "grass" detail=0.35 style="grass" {
        color 0.22 0.4 0.11 1.0
    }
    layer "dirt" detail=0.3 style="dirt" {
        color 0.4 0.3 0.18 1.0
    }
    layer "rock" detail=0.5 style="rock" {
        color 0.45 0.44 0.42 1.0
    }
    layer "meadow" detail=0.4 style="grass" {
        color 0.36 0.47 0.15 1.0
    }
    layer "mud" detail=0.3 style="dirt" {
        color 0.33 0.2 0.09 1.0
    }
    foliage "tuft" shape="grass" layer=0 density=0.3 ...
}
```

| Property | Meaning | Default |
| --- | --- | --- |
| `resolution` | Samples per tile side, 2^n + 1 in [17, 1025]. With 64 m cells, 65 gives 1 m spacing | 129 |
| `height-min`, `height-max` | The range the 16-bit heights cover, in metres | -256, 768 |
| `layer "name"` | A splat layer, 1 to 8 of them, in order (index 0 first) | grass, dirt, rock, sand |
| `detail=` | 0..1, strength of the large-patch variation | 0.3 |
| `style=` | `plain`, `grass`, `dirt`, `rock` or `sand`: the procedural painterly texture tinted by the colour (rock is projected on three axes where it is steep) | `plain` |
| `color` | Linear albedo, four numbers (the style's tint) | 0.5 0.5 0.5 1 |
| `material=` | A shader-graph material's asset GUID (below) | none |
| `wind strength= direction=` | A child node: the wind foliage sways in | 1, 0 |

A world without a `terrain` node uses the defaults: resolution 129, heights
-256 to 768 m, layers grass / dirt / rock / sand and no foliage. That means
the Terrain panel works in any world, including the interior `Main`.

:::warn
**Change resolution and height range only before there are tiles.**
Existing `.kterr` files were written with the old values; changing them is
an offline migration, and the runtime refuses to change them on a live
terrain (`kly_terrain_set_settings`).
:::

:::note
**There is no settings editor in the panel.** Layers, foliage rules and
wind are edited in the `.kworld` file. The editor writes its in-memory
settings back into the world file when you save, so edit the file with the
editor closed (or reopen the project after editing).
:::

## Sculpt the Meadow

:::warn
**Work on a copy, and know what Save rewrites.** The editor doesn't load
the project's game modules, so components they define are skipped
(`skipping unknown component`) when a zone loads, and saving writes the
active zone and its Full neighbours back without them. In the example
that is the Meadow's `JacDeathZone`, the pond trigger of the world shift.
This guide therefore works on a scratch copy. See
[Known issues](reference/known-issues).
:::

:::steps
### Open a copy of the example in the editor
```sh
zig-out/bin/klyto-example-jac my-jac
zig-out/bin/klyto-editor --project my-jac
```
The first command writes a fresh copy of the example into `my-jac/` and
prints `wrote my-jac`. The editor opens on the start zone, the Entrance
Hall in world `Main`.

### Switch to the Outdoors world
In the toolbar breadcrumb (`Jac's First Session › Main › Entrance Hall
(x+0000.y+0000.z+0000)`), click the world name and choose **Outdoors**. The
editor makes the world's first zone active. Then click the zone part of the
breadcrumb and choose **Meadow (x+0000.y+0000.z+0000)**, or double-click
the centre cell on the **Zone Map**.

You should see the Meadow, its pond and the portal frame, with the eight
zones around it at the Full tier on the Zone Map.

### Open the Terrain panel
Choose **View > Terrain** if the panel isn't already docked. The panel has
a row of tool buttons, the brush settings, the **Layers** list and a status
block:

- **Resolution**: `65 x 65 per column, 1 m spacing`
- **Editable columns**: `9 (active zone and Full neighbours)`
- **Loaded tiles**: `9`

### Pick the Raise brush
Hover the tool buttons: their tooltips name the tools **Select (no tool)**,
**Raise**, **Lower**, **Smooth**, **Flatten**, **Ramp**, **Noise**, **Erode**,
**Paint** and **Hole**. Click **Raise**.

Move the mouse over the viewport: a ring follows the ground, drawn in the
accent colour. The outer ring is the brush's **Size**; the inner one marks
the fully weighted core (**Hardness**). The editable area is outlined on the
surface.

### Raise a hill
Set **Size** to `12` m and **Strength** to `0.3`, then hold the left mouse
button and drag in small circles over open grass in the west half of the
zone, away from the path and the pond.

The ground rises under the ring. When you release, the status line reads
something like `Raise: 1840 samples changed, 0 blocked, 3.12 ms`. The
whole stroke is one undo step (recorded as `Terrain Raise`) that stores
only the changed samples: **Edit > Undo** (Ctrl+Z) takes it back.

### Level a terrace with Flatten
Click **Flatten**. A **Target height** row appears. In the viewport, press
where the hilltop should be and drag across it: the stroke takes its target
from the height under the cursor where it starts, and pulls everything
under the brush towards it.

### Run a ramp up to it
Click **Ramp**, then press at the foot of the hill and drag to the terrace
edge before releasing. Ramp lays a straight slope from the height at the
start point to the height at the end point; **Size** is half the ramp's
width.

### Roughen and weather it
Click **Noise** and paint over the hill's flanks: seeded value noise is
added. Its **Noise scale** (metres per noise cell; 0 means half the brush
size) and **Seed** rows appear for this tool. Then click **Erode** and
paint over the same area: thermal erosion slumps steep slopes, repeated
**Iterations** times per dab (1 to 64, default 8). **Smooth** blends
heights with their neighbours.
:::

:::compare worlds-terrain-before worlds-terrain-after
The Meadow seen from the south-west, before and after raising a hill on the open grass in its west half
caption: Raise (Size 12 m, Strength 0.3), dragged in small circles in the Meadow.
:::

### What just happened

Each dab reads the samples under the brush, computes new heights and writes
each changed sample to every resident tile that holds it, so a hill drawn
across a column border stays seamless. Dabs are placed along the mouse path
every **Spacing** × radius (0.25 by default). Only columns of the active
zone and its Full neighbours may change; a sample shared with a column
outside that set is refused and counted as *blocked*. Brushes are pure
functions of the terrain data, the brush and its seed, so the same stroke
gives the same bytes on every machine.

## The brush settings

| Row | Tools | Range | What it does |
| --- | --- | --- | --- |
| **Size** | all | 0.5–256 m | Brush radius (Ramp: half its width) |
| **Strength** | all | 0–1 | Effect per dab |
| **Hardness** | all | 0–1 | Fraction of the radius at full weight |
| **Spacing** | all | 0.05–2 | Distance between dabs, as a fraction of the radius |
| **Falloff** | all | Smooth, Linear, Sphere, Constant | How the weight drops from the hard core to the rim (Constant: full strength everywhere inside) |
| **Target height** | Flatten | the world's height range | Height Flatten pulls towards (set by where the stroke starts) |
| **Noise scale**, **Seed** | Noise | 0–256 m, 0 and up | Size of the noise cells and its seed |
| **Iterations** | Erode | 1–64 | Erosion passes per dab |
| **Hole mode**: **Cut** / **Fill** | Hole | | Cut holes, or fill them back |

The defaults are Raise, Smooth falloff, Size 8 m, Strength 0.5, Hardness
0.3, Spacing 0.25.

## Paint the splat layers

:::steps
### Pick a layer
Under **Layers**, each layer is listed with a swatch of its colour. Click
**dirt**. Selecting a layer switches the tool to **Paint**.

### Paint a path
Set **Size** to `2` m and **Strength** to `0.5`, and drag a path from the
portal towards the hill. The dirt layer's weight rises under the brush; the
other layers' weights are scaled down so the sum stays 255.

### Blend the edges
Pick **meadow** and paint lightly (**Strength** `0.2`, **Hardness** `0`)
along the path's edges so it fades into the grass.
:::

:::shot worlds-terrain-paint
The Terrain panel with the dirt layer selected and the Paint tool active, next to the viewport showing a painted dirt path in the Meadow
caption: Selecting a layer in the **Layers** list switches to the Paint tool.
:::

Foliage rules are tied to layers by index (`layer=0` is grass, `layer=3`
meadow in the example), so painting changes where plants are scattered the
next time you click **Scatter foliage** ([Scatter foliage](worlds/foliage)).

## Layers drawn with a shader-graph material

A layer may name a shader-graph material (a `.kmat` asset, see
[Shader-graph materials](look/shader-graphs)) with `material=<GUID>`. In lit
views the layer is then drawn with that material, weighted by its splat
weight; until the material's shader is available, the layer's `color` and
`style` are drawn instead.

The GUID is in the material's `.kmeta` sidecar. For example
`examples/jac/assets/materials/pond_water.kmat.kmeta`:

```text
asset version=1 guid=16386356422501305671 type="material" hash=4352452759921807767
```

A layer using your own material looks like this:

```kdl
layer "cobbles" detail=0.3 style="rock" material=1234567890123456789 {
    color 0.5 0.48 0.45 1.0
}
```

A layer material's **vertex offset** moves the terrain. Its *static* part
(no time or view input) is evaluated on the CPU and becomes the surface
everything uses: the physics heightfield, foliage placement, terrain HLODs,
`kly_terrain_height_at` and brush picking. The animated part is added on the
GPU only. Two rules follow:

- A heightfield moves vertically only. The x and z of the static offset are
  dropped, and the console warns once per layer: `terrain: layer 1's
  material moves the terrain sideways in its static vertex offset; ...`.
  Overhangs belong in meshes placed over the terrain.
- Physics only sees cooked materials. A layer material that was never
  cooked logs `terrain: layer material <GUID> isn't cooked: physics ignores
  its vertex offset`.

In the editor, edits in the Shader Graph panel reach the terrain at once;
brushes always edit the sculpted heights, with the offsets on top.

## Holes

:::steps
### Pick the Hole tool
Click **Hole**. Under **Hole mode**, **Cut** is selected.

### Cut a hole
Set **Size** to `3` m and click once on a hillside. Samples under the brush
are marked as holes; a triangle is dropped when any of its three samples is
a hole, both in the drawn terrain and in the physics heightfield.

### Fill it back
Choose **Fill** and paint over the hole to close it, or use **Edit > Undo**.
:::

:::shot worlds-terrain-hole
A hole cut in the Meadow's ground with the Hole tool, showing the empty space below, and the Terrain panel showing Hole mode set to Cut
caption: Holes let a cave mouth or a cellar stairway pass through the heightfield.
:::

Holes are for openings only: cliffs, arches and cave interiors are meshes
placed over the terrain, since a heightfield can't overhang.

## Save and check the files

:::steps
### Save
Press **Ctrl+S** (or **File > Save**). The toast reads `Saved Jac's First
Session`. Every changed tile is written to its `.kterr` file, and the
terrain settings into `Outdoors.kworld`.

### Look at what changed
```sh
ls -l my-jac/worlds/Outdoors/terrain
```
The `.kterr` files of the columns you edited have a new time, and so do
the zone files whose foliage changed if you scattered.
:::

Tiles are saved only when they changed since the last load or save. When
you press **Play**, unsaved tiles go to the play session in its snapshot,
so you can test a change before saving it.

## Editing limits and new tiles

- You can edit only the columns of the **active zone and its Full
  neighbours**. Over any other column the brush ring turns to the error
  colour and the viewport tooltip says `Column x+0002.z+0000 is outside the
  active zone and its Full neighbours`. A stroke that changes nothing there
  reports `Outside the active zone and its Full neighbours: nothing
  changed`. Make another zone active (double-click it on the Zone Map) to
  edit there.
- An editable column without a tile gets one on its first stroke, flat at
  the brush's height, with its edges copied from resident neighbours. With
  no terrain under the mouse at all, the brush lands on the y = 0 plane, so
  you can start terrain in a fresh world.
- On an empty cell (an implicit zone), the panel says `The first stroke
  creates the active zone.`
- The editor loads the editable columns plus one ring around them, so the
  seams with that ring are known.

## Streaming at runtime

A column's tile is resident while any instantiated zone has a cell in that
column. When the streamer loads a zone, the loader reads the `.kterr` files
of its columns on the I/O jobs, together with the zone file; when the zone
is instantiated the tiles join the world's terrain and get static
heightfield bodies in that world's physics. When the last zone of a column
unloads, the tile and its bodies go. Zones at the LOD tier show the terrain
in their HLODs, not as tiles. See [Make a world of zones](worlds/zones) for
the tiers.

Corrupt files are rejected with the reason, for example `terrain:
worlds/Outdoors/terrain/x+0000.z+0000.kterr: payload checksum mismatch`.

## Reading terrain from code

The terrain API is in `kly/terrain.h`: `kly_terrain_height_at` gives the
surface physics collides with and the renderer draws,
`kly_terrain_normal_at` its normal, `kly_terrain_hole_at` whether a point is
in a hole, and `kly_terrain_raycast` a ray hit. A host program (your own
tool or executable) gets a running world's terrain with
`kly_runtime_terrain(rt, world)`, or loads tiles itself:

:::snippet snippets/worlds-terrain-height.c#height
:::

:::note
**Game modules can't reach the terrain yet.** Hot-reloaded modules call the
engine only through `KlyGameApi` (`kly/runtime.h`), which has no terrain
functions. Characters and physics bodies stand on the terrain without any
code, but gameplay code has no height query of its own; see
[Known issues](reference/known-issues) for what is still missing.
:::

The editor exposes the same tools to scripts and extensions:
`kly_editor_terrain_set_tool`, `kly_editor_terrain_stroke` (a stroke along
points in active-zone coordinates, one undo step, returning the samples
changed), `kly_editor_terrain_scatter` and `kly_editor_terrain_status` (the
panel's last status line), all in `kly/editor.h`.

## The terrain tileset is something else

The Outdoors world also names `tileset "terrain"`
(`examples/jac/tilesets/terrain.ktiles`): a 4 m tile kit with `grass`,
`flowers` and `pond` tiles. That is the world's tile kit for the tile tools
([Build rooms with the tile tools](worlds/rooms)), not the heightfield;
none of the example's Outdoors zones holds tiles from it, and the editor's
**Build** panel currently loads only the project's first tileset in sorted
order (`interior`).

## Troubleshooting

- **The panel says `This world's terrain settings are invalid (see the
  console)`.** The `terrain` node failed validation; the console has the
  reason, for example `world Outdoors: terrain settings: resolution 100 is
  not 2^n + 1 in [17, 1025]`, `height range 10..10 is empty`, `9 splat
  layers (1..8)`, `layer "x" has no style 5` (a misspelt `style=`) or
  `foliage "x" is invalid`.
- **Strokes change nothing.** Check the status line: `blocked` samples are
  outside the editable columns. Make the zone you want to edit active.
- **The brush ring is red.** The column under the mouse isn't editable (see
  above).
- **A painted layer doesn't show its material.** The material's shader
  isn't compiled or cooked yet; the layer draws its colour until it is.
- **Foliage didn't follow the new ground.** Foliage isn't moved by
  sculpting; click **Scatter foliage** ([Scatter foliage](worlds/foliage)).

## Next

- [Scatter foliage](worlds/foliage): grass, flowers and trees on the layers you painted
- [Make a world of zones](worlds/zones): columns, tiers and the active zone
- [Shader-graph materials](look/shader-graphs): materials for terrain layers
- [The Meadow outdoors](walkthrough/outdoors): how the example's terrain was made
- [Known issues](reference/known-issues)
