---
title: 3. The Meadow outdoors
summary: Add a second world, Outdoors, with a three-by-three grid of 64 m zones, then sculpt and paint its terrain into a level meadow in a bowl of hills with a dirt path and a pond, scatter foliage, and plant groves by hand.
time: 75 minutes
needs: Chapters 1 and 2
---

In this chapter you make the second world of the user story (step 8): an
outdoor world with its own zone grid, and terrain whose tiles line up with
the zones. You will end with the Meadow, a level clearing in a bowl of
rolling hills, crossed by a dirt path, with a reedy pond on its south side,
grass and flowers everywhere, and groves of oaks, birches, pines and
hawthorns framing the views.

:::shot nature
Grass and flowers of the meadow up close, a grove of broadleaf trees, bushes and a pine on the rise behind
caption: The Meadow's foliage: scattered grass and flowers, trees planted by hand.
:::

The editor has no command to create a world yet, so the world itself and
its terrain settings are text. Everything you shape and paint is done in
the editor's **Terrain** panel.

## Create the Outdoors world

:::steps
### List the world in the project
With the editor closed, add a line to `project.kproj` after `world "Main"`:

```kdl
world "Outdoors"
```

Every world listed here must have a world file at
`worlds/<key>/<key>.kworld`; the project won't open without it.

### Write the world file
Create `worlds/Outdoors/Outdoors.kworld`:

```kdl
world "Outdoors" name="Outdoors" seed=8
cell-size 64 32 64
overlap 16.0
hlod-levels 4
tileset "terrain"
environment {
    exposure 1.45
    fog density=0.002 height_falloff=0.05 base_height=0.0 anisotropy=0.6 distance=160.0
    sky time_of_day=16.0 sun_azimuth=20.0 sun_elevation=55.0 turbidity=2.8 sun_intensity=1.0 ambient=0.7 {
        sun_direction 0.35 1.0 0.55
        sun_tint 1.0 1.0 1.0
        zenith 1.0 1.0 1.0
        horizon 1.0 1.0 1.0
        ground 0.16 0.21 0.1
        clouds coverage=0.32 scale=0.75 speed=6.0 direction=30.0
    }
    grade preset="neutral" saturation=1.06 contrast=0.9 temperature=0.12 tint=0.02 lut_strength=1.0 {
        lift 0.012 0.01 0.016
        gamma 1.0 1.0 1.0
        gain 1.0 0.99 0.97
    }
}
```

The cells are bigger than Main's (64 by 32 by 64 m): outdoors you see
further, and a zone holds more ground. The environment is the hall's
afternoon with a light haze (`fog`) and a higher exposure, because the
bright sky would otherwise meter the scene down.

### Add the terrain settings
Below the environment, add the `terrain` node. It sets the heightfield's
resolution (65 samples per 64 m column: one sample a metre), its height
range, the splat **layers** you paint with and the **foliage** types that
grow on them:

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
    foliage "tuft" shape="grass" layer=0 density=0.3 min-slope=0.0 max-slope=30.0 min-height=-32.0 max-height=96.0 min-scale=0.75 max-scale=1.3 size=0.55 hlod=#false {
        color 0.27 0.5 0.13 1.0
    }
    foliage "flower" shape="flower" layer=3 density=0.2 min-slope=0.0 max-slope=25.0 min-height=-32.0 max-height=96.0 min-scale=0.75 max-scale=1.3 size=0.5 hlod=#false {
        color 0.95 0.78 0.22 1.0
    }
    foliage "oak" shape="tree" layer=0 density=0.0007 min-slope=0.0 max-slope=25.0 min-height=2.0 max-height=96.0 min-scale=0.55 max-scale=1.25 size=8.5 hlod=#true {
        color 0.22 0.42 0.12 1.0
    }
    foliage "reed" shape="grass" layer=4 density=1.4 min-slope=0.0 max-slope=40.0 min-height=-0.5 max-height=-0.04 min-scale=0.6 max-scale=1.3 size=1.2 hlod=#false {
        color 0.36 0.43 0.15 1.0
    }
}
```

That is four of the example's sixteen foliage types. Copy the whole
`terrain` node from `examples/jac/worlds/Outdoors/Outdoors.kworld` to get
them all, in the same order: tuft, flower, bush, pine, boulder, oak,
meadow grass, bluebell, spruce, kaykit stone, reed, marsh marigold, birch,
hawthorn and snag. (The order matters to the zone files: a foliage type's
place in the list is its index.) `kaykit stone` draws a model from the art
packs (`mesh=`); without them it draws nothing.

### Commit
`git add -A && git commit -m "Outdoors world"`
:::

A foliage type is a scatter rule: `density` instances per square metre
where `layer` is fully painted, only between `min-slope` and `max-slope`
degrees and `min-height` and `max-height` metres, at a random scale between
`min-scale` and `max-scale` of `size` metres. `shape` picks a built-in
procedural plant (`grass`, `flower`, `bush`, `tree`, `pine`, `birch`,
`round-tree`, `spruce`, `dead-tree`, `rock`). The reeds only grow on the
`mud` layer between half a metre and 4 cm below the water line, that is,
in the pond's shallows. [Scatter foliage](worlds/foliage) has every key.

## Make the nine zones

:::steps
### Switch to the Outdoors world
Open the project in the editor. Click the world in the breadcrumb (`Main`)
and pick **Outdoors** from the list. The Zone Map now shows the Outdoors
grid, with no zones, and the active cell (0, 0) is an empty cell.

### Create the Meadow
In **Zone Settings**, click **Create zone**, then type `Meadow` as its
**Display name**.

### Create its eight neighbours
Double-click each of the eight cells around the Meadow on the Zone Map
(x and z from -1 to 1) and click **Create zone**. The example leaves them
unnamed; their location IDs (`x-0001.y+0000.z-0001` and so on) are their
names.

### Go back to the Meadow
Double-click the centre cell. Save.
:::

## Sculpt the ground

The terrain is a heightfield split into tiles, one per zone column (the
footprint of a cell column), stored in `worlds/Outdoors/terrain/` as
`x+0000.z+0000.kterr` and so on. A brush stroke creates the tiles it needs.
The terrain you make won't match the example's sample for sample (the
example's was shaped in code, `outdoor_shape` in `gen_jac.c`), and it
doesn't need to; the steps give the example's brush settings so you can get
close. Positions below are metres in the Meadow zone, whose centre is (32,
32); the portal will stand at (32, 40) and the pond at (32, 52).

:::shot walkthrough-terrain-panel
The editor on the Outdoors world with the Meadow active: the Terrain panel with the Paint tool and the five layers listed, the brush ring over the meadow in the viewport
caption: The Terrain panel: tools, brush settings, the layer palette and the status.
:::

:::steps
### Open the Terrain panel
Choose **View > Terrain**. The panel has a row of tool buttons (Raise,
Lower, Smooth, Flatten, Ramp, Noise, Erode, Paint, Hole; hover them for the
names), the brush settings (**Size**, **Strength**, **Hardness**,
**Spacing**, **Falloff**), the five **Layers** from your terrain node, and
a status: **Resolution** "65 x 65 per column, 1 m spacing" and **Editable
columns** "(active zone and Full neighbours)".

### Raise the hills
Pick **Noise**. Set **Size** 40 m, **Strength** 1, **Hardness** 0.3,
**Noise scale** 22 m and **Seed** 8. Dab around the outer zones, well away
from the Meadow's centre: seeded value noise raises rolling hills. The
brush ring is drawn in the accent colour where you can edit and in the
error colour over columns you can't; a stroke there leaves them alone and
the panel says "Outside the active zone and its Full neighbours: nothing
changed".

### Make the bowl
Pick **Raise** with a large **Size** (40 m or more) and a low **Strength**,
and lift the ground in a ring 25 to 90 m from the Meadow's centre, so the
Meadow sits in a shallow bowl about 16 m deep.

### Level the meadow
Pick **Flatten** (**Size** 26 m, **Strength** 0.8, **Hardness** 0.5). Start
the stroke on the Meadow's centre where the ground is at 0 m, and stroke
outwards: Flatten pulls the ground towards the height where the stroke
started. Then flatten a 20 m wide strip from (32, 28) to (32, 64), where
the portal and the pond go, to 0 m too.

### Soften everything
Pick **Smooth** (**Size** 30 m, **Strength** 0.6, **Falloff** Linear) and
pass over the hills.

### Dig the pond
Pick **Lower** with **Size** 6 m and stroke round (32, 52) until the hollow
is about a metre deep in the middle, then add a few smaller hollows round
its edge (the example's lobes are at (29, 54), (35, 50), (34, 56) and (30,
50)) for an irregular shore. The water will sit at y = -0.2.
:::

## Paint the layers

:::steps
### Paint the meadow
Click **meadow** in the layer list; the tool switches to **Paint**. With
**Size** 18 m, **Strength** 0.85 and **Hardness** 0.4, paint the centre of
the Meadow. Every sample's layer weights always add up to 255, so painting
one layer takes weight from the others.

### Paint the path
Click **dirt**, set **Size** 2.5 m, **Strength** 0.9, **Hardness** 0.5, and
paint a path from the centre (32, 32) east and north-east, out through the
neighbouring zones, and another leg north. (The example's goes through
(56, 40), (84, 46) and (112, 60) one way, and (26, 10), (18, -20) the
other.)

### Paint the pond's banks
Click **mud** and paint round the pond (**Size** 6.5 m centred on (32,
52.5)), then paint **meadow** back over the bank that faces the portal,
where Jac will walk in.

### Paint rock on the steep slopes
Click **rock** and paint the steepest hillsides. (The example puts rock
wherever the ground is steeper than about 28 degrees.)

### Save
`Ctrl+S`. The tiles are written to `worlds/Outdoors/terrain/`.
:::

## Scatter foliage

:::steps
### Scatter
Click **Scatter foliage** at the bottom of the Terrain panel. It scatters
the active zone and its Full neighbours as one undo step. The status
reads "Scattered N foliage instances", and grass, flowers, bushes, pines,
oaks and boulders appear where their layers, slopes and heights allow.
Scattering is seeded by the world's seed, the column and the rule, so the
same terrain gives the same plants every time.

### Check the pond
Look at the pond: reeds and marsh marigolds grow in its muddy shallows
only, because of their height limits. Trees and bushes stand back from the
water for the same reason (oaks need ground 2 m above the water).

### Save and quit
`Ctrl+S`, `Ctrl+Q`. Each zone's file now has a `foliage` section.
:::

### What just happened

Scattering is per zone: the instances that stand in a zone's cells are
stored in that zone's file, quantised (centimetres, tenths of a degree,
percent of size) so they round-trip exactly:

```kdl
section "foliage" {
    foliage version=1 {
        type "tuft" {
            i 14 179 138 2516 101
            i 242 156 69 2525 102
            ...
```

Each `i` line is one plant: x, y, z (zone-local, in centimetres), yaw
(tenths of a degree) and scale (percent).

## Plant the groves by hand

The example frames the Meadow's views with groves planted where they look
best: a copse west of the pond, an oak and birches behind the portal, a
grove on the rise to the north-east, a tall oak beside the evening sun, and
stones on the pond's shore. The Terrain panel has no tool for placing a
single plant, so plant them in the zone file.

:::steps
### Add trees to the Meadow's foliage
With the editor closed, open
`worlds/Outdoors/zones/x+0000.y+0000.z+0000.kzone`, find
`type "oak" {` in the foliage section and add lines to it. These are the
example's copse oaks west of the pond and the oak behind the portal:

```kdl
type "oak" {
    i 2150 -18 5500 229 105
    i 1750 0 5000 1203 95
    i 1950 -11 6100 688 60
    i 3900 0 3250 745 100
    ...
}
```

The second number is the height of the ground there, in centimetres: put
the tree's foot on your terrain (a tree floating or sunk by a few
centimetres won't show). The example's full planting list is
`meadow_plants` in `examples/jac/gen_jac.c`, in metres and radians.

### Thin the scatter around them
Scattered trees and bushes within 6 m of a planted tree look crowded. The
example removes them; delete any `i` lines of trees, bushes and rocks that
stand that close to your plantings.

### Keep them
Don't click **Scatter foliage** again while the Meadow or one of its
neighbours is active: the button rescatters every zone the panel can edit
(the active zone and its Full neighbours) and replaces their foliage,
hand-planted trees included. There is no way to mark an instance as kept.
If it happens, undo (`Ctrl+Z`) or take the lines back from Git.
:::

To get exactly the example's ground and plants instead, copy
`examples/jac/worlds/Outdoors/terrain/` and the nine Outdoors zone files
into your project (with the editor closed).

## Add the pond's water

:::steps
### Bring in the water material
Copy the pond's shader graph and material, with their sidecars, and the
example's compiled shaders:

```sh
mkdir -p assets/materials
cp .../examples/jac/assets/materials/pond_water.* assets/materials/
cp -r .../examples/jac/shaders/compiled shaders/
```

`shaders/compiled/` holds the SPIR-V of the example's shader graphs, so
the runtime draws them without `slangc`. Chapter 9 builds the other
material, the portal glow, in the Shader Graph panel.

### Place the water sheet
Open the editor on the Meadow. Drag `kit/pond.gltf` from the Assets panel
onto the pond. In the Inspector rename it `pond_water` and set its
`KlyTransform` to position (32, -0.18, 52) and scale (3.5, 0.1, 3.5): the
kit's 4 m pond tile flattened into a 14 by 14 m sheet whose top is at
y = -0.2. The ground round the basin hides its edges.

### Give it the water material
Drag `materials/pond_water.kmat` from the Assets panel onto the sheet in
the viewport. The material lands in the entity's `KlyStaticMesh`
(`material=`), and the sheet turns into transparent water with moving
ripples.

### Save, check, commit
`Ctrl+S`, `git diff --stat`, `Ctrl+Q`, then commit.
:::

:::shot pond
The Meadow's pond from its south bank: reeds and stones on a muddy shore, shader-graph water, the portal frame beyond
caption: The pond: mud painted round a hollow, reeds scattered in the shallows, a scaled water sheet.
:::

## Check your work

Play the Outdoors world. The project starts in the Entrance Hall, so for
now point `start` in `project.kproj` at the Meadow:

```kdl
start "w:Outdoors/x+0000.y+0000.z+0000"
```

and run `zig-out/bin/klyto-player ~/projects/jac`. You should now see the
Meadow at ground level in the afternoon light, a haze on the hills, grass
and flowers round you, a dirt path leading off, and the pond with reeds in
its shallows to the south. Walk to the edge of the Meadow zone and on into
the next: the neighbouring zones stream in around you with their terrain
and foliage, and there is no seam in the ground between tiles.

Put `start` back to `"w:Main/x+0000.y+0000.z+0000"` when you are done.

Compare with the example: `zig-out/bin/klyto-editor --project
examples/jac`, switch to Outdoors in the breadcrumb, and look round the
Meadow.

## Troubleshooting

- **"Could not open ...: .../Outdoors.kworld:0: cannot read file"**:
  the world is listed in `project.kproj` but its file is missing or
  misnamed.
- **"This world's terrain settings are invalid (see the console)"** in the
  Terrain panel: a `terrain` node value is out of range; the Console says
  which.
- **"foliage: unknown type \"...\" (line N) skipped"**: a zone's foliage
  section names a type that isn't in the world's `terrain` node. Type names
  must match exactly.
- **The brush ring is red and nothing changes**: you are outside the
  active zone and its Full neighbours. Make the zone you are painting
  active (double-click it on the Zone Map).
- **The water is a flat blue box**: the material isn't on the mesh, or its
  shader can't be drawn. The runtime logs which; see
  [Shader-graph materials](look/shader-graphs).

## Next

- [4. A portal between worlds](walkthrough/portal)
- [Sculpt and paint terrain](worlds/terrain)
- [Scatter foliage](worlds/foliage)
