---
title: Sculpt and paint terrain
summary: Raise hills, level terraces, paint paths and cut holes in a world's ground with the Terrain panel.
time: 25 minutes
needs: The example project open in the editor
---

In this guide you reshape the ground of the example's Meadow: raise a
hill, level a terrace on it, run a ramp up to it, paint a dirt path and
cut a hole. You'll also set up a world's terrain from scratch and give a
ground layer a material of its own.

:::shot sky
The Meadow at golden hour, looking into the sun across the sculpted, painted terrain
caption: The Outdoors world of the example: sculpted hills, painted with grass, meadow, dirt, rock and mud layers.
:::

## How terrain works

Terrain is a height map laid over a whole world, like Unity's Terrain or
Godot's terrain plugins, but split into pieces that stream with the zones
above them. Each piece covers one column of cells (every cell with the
same X and Z), so a 64 × 64 m cell has a 64 × 64 m piece of ground.

The ground is painted with up to eight **layers** (grass, dirt, rock,
sand, ...). Each point of the ground mixes them, and the mix is what you
paint. Every world can have terrain, including interiors; a world simply
has none until you sculpt it.

## Sculpt the Meadow

:::steps
### Go to the Meadow
Click the world name in the toolbar breadcrumb and choose **Outdoors**,
then click the zone part and choose **Meadow**. Or double-click the centre
cell on the **Zone Map**. You see the Meadow, its pond and the portal
frame.

### Open the Terrain panel
Choose **View > Terrain**. At the top is a row of tools; hover one for its
name: **Select (no tool)**, **Raise**, **Lower**, **Smooth**, **Flatten**,
**Ramp**, **Noise**, **Erode**, **Paint** and **Hole**. Below are the
brush settings, the **Layers** list and a status block.

### Pick Raise
Click **Raise** and move the mouse over the viewport. A ring follows the
ground: the outer ring is the brush **Size**, the inner one the part at
full strength (**Hardness**).

### Raise a hill
Set **Size** to `12` m and **Strength** to `0.3`. Hold the left mouse
button and drag in small circles over the open grass west of the path.
The ground rises under the ring. The whole stroke is one undo step:
**Ctrl+Z** takes it back.

### Level a terrace
Click **Flatten**, then Ctrl-click the hilltop: that sets **Target
height** to the height there, without flattening anything. (You can also
type the height into **Target height**.) Now drag across the hilltop: the
stroke pulls the ground under the brush towards **Target height**, and
every stroke uses it until you pick or type another.

### Add a ramp
Click **Ramp**, press at the foot of the hill and drag up to the terrace
before letting go. Ramp lays a straight slope between the two points;
**Size** is half its width.

### Roughen it
**Noise** adds bumps (**Noise scale** sets their size, **Seed** which
bumps). **Erode** slumps steep slopes like weathering (**Iterations**:
how strong). **Smooth** softens everything under the brush.
:::

:::compare worlds-terrain-before worlds-terrain-after
The Meadow seen from the south-west, before and after raising a hill on the open grass in its west half
caption: Raise, Size 12 m and Strength 0.3, dragged in small circles.
:::

### The brush settings

| Setting | What it does |
| --- | --- |
| **Size** | The brush radius, 0.5 to 256 m. |
| **Strength** | How much each dab changes, 0 to 1. |
| **Hardness** | How much of the radius is at full strength. |
| **Spacing** | How often the brush dabs along a stroke (smaller is smoother). |
| **Falloff** | How strength fades towards the rim: **Smooth**, **Linear**, **Sphere** or **Constant**. |

Brushes give the same result on every machine, so a teammate opening your
project sees exactly the ground you made.

## Paint layers

:::steps
### Pick a layer
Under **Layers**, click **dirt**. Picking a layer switches to the
**Paint** tool.

### Paint a path
Set **Size** to `2` m and **Strength** to `0.5`, and drag a path from the
portal towards your hill. The dirt shows through where you paint.

### Soften the edges
Pick **meadow**, set **Strength** to `0.2` and **Hardness** to `0`, and
paint lightly along the edges of the path so it fades into the grass.
:::

:::shot worlds-terrain-paint
The Terrain panel with the dirt layer selected and the Paint tool active, next to the viewport showing a painted dirt path in the Meadow
caption: Picking a layer under Layers switches to the Paint tool.
:::

Plants grow on layers, so painting a path also clears the grass from it
the next time foliage is scattered ([Scatter foliage](worlds/foliage)).

### Edit the layers

Select a layer in the list to edit it below:

| Field | What it does |
| --- | --- |
| **Layer name** | Its name in the list. |
| **Layer colour** | Its base colour. |
| **Layer style** | A built-in painted look: **Plain**, **Grass**, **Dirt**, **Rock** or **Sand**. Rock wraps around steep slopes. |
| **Layer detail** | How much large, natural-looking patchiness it has, 0 to 1. |
| **Layer material** | A material of your own for the layer (below). |

**Add layer** adds one (up to eight), the trash button removes the
selected one, and the arrows change the order. Every change is one undo
step.

### A layer with its own material

For full control over a layer's look, make a shader-graph material
([Shader-graph materials](look/shader-graphs)) and pick it in **Layer
material**. The layer is drawn with it, blended by how much of the layer
you painted; until the material is compiled, the layer shows its colour
and style.

A material's vertex offset can also move the ground, for ripples or
lumps. The parts that don't change over time move the real ground
(characters walk on it, plants stand on it); animated parts are only
drawn. Terrain can only move up and down: sideways movement is ignored,
with a warning in the Console.

## Cut a hole

:::steps
### Pick Hole
Click **Hole**. **Hole mode** shows **Cut**.

### Cut
Set **Size** to `3` m and click once on a hillside. The ground opens, and
nothing collides there any more.

### Fill it back
Choose **Fill** and paint over the hole, or press **Ctrl+Z**.
:::

:::shot worlds-terrain-hole
A hole cut in the Meadow's ground with the Hole tool, showing the empty space below, and the Terrain panel showing Hole mode set to Cut
caption: A hole lets a cave mouth or a cellar stair pass through the ground.
:::

Terrain can't overhang. Cliffs, arches and caves are models placed over
the terrain, with a hole where they go through it.

## Where you can sculpt

You can edit the ground under the **active zone and its Full
neighbours**. Elsewhere the ring turns red and the tooltip says *Column
... is outside the active zone and its Full neighbours*. To work further
away, make another zone active. **Editable columns** in the panel says how
many pieces of ground you can reach.

On ground that doesn't exist yet (a new world, a fresh cell) the first
stroke creates it, starting flat. In an empty cell the panel says *The
first stroke creates the active zone.*

Save with **Ctrl+S**. You don't have to save to try a change: **Play**
uses the ground as it is in the editor.

## Set up a world's terrain

A world's terrain settings are in **View > World Settings**, under
**Terrain**:

| Field | What it does |
| --- | --- |
| **Terrain resolution** | How many height points each piece of ground has along a side. More points mean finer detail and bigger files. With 64 m cells, `65` gives one point per metre. |
| **Lowest terrain height**, **Highest terrain height** | The range the ground can reach, in metres. |
| **Foliage sway**, **Wind direction** | How much plants sway (0 is still). **Wind direction** applies only while the world has no **Environment > Wind**; once it has one, plants sway with that wind. |

Pick resolution and heights before you sculpt: once the world has any
terrain they are fixed (*Resolution and heights are fixed once the world
has terrain tiles.*).

### Import a height map

To start from a height map made in another tool (World Machine, Gaea, a
GIS export), open **Import heightmap** at the bottom of the Terrain panel:
pick the **Heightmap file** (a 16-bit PNG or RAW), set **Height offset**
and **Height range** (the height of black and the difference to white,
in metres) and press **Import into the active zone**. The image is
stretched over the active zone. For a RAW file, give its **RAW width** in
samples. The import is one undo step.

## Terrain in your scripts

Characters and physics objects stand on terrain without any code. When a
script needs the ground height (to put a marker on the ground, or check
what's below), cast a ray down; the ground counts as a hit:

:::snippet snippets/worlds-terrain-height.c#script
:::

Add it to an object with **Add Component**, and the object stays on the
ground however you reshape it. See [Your first script](gameplay/first-module)
for writing and adding scripts.

## Troubleshooting

| You see | What to do |
| --- | --- |
| The brush ring is red | The ground under the mouse isn't editable from the active zone. Double-click its cell on the Zone Map. |
| *Outside the active zone and its Full neighbours: nothing changed* | Same as above. |
| *This world's terrain settings are invalid (see the console)* | The world file's terrain settings were edited by hand and are wrong; the Console says which value. |
| A layer doesn't show its material | The material isn't compiled yet; the layer draws its colour until it is. |
| Plants float or are buried after sculpting | Foliage doesn't follow the ground on its own: press **Scatter foliage**. |

See the reference: [Terrain](editor/terrain) lists every control.

## Next

- [Scatter foliage](worlds/foliage): grass, flowers and trees on the layers you painted.
- [Make a world of zones](worlds/zones): the active zone and its neighbours.
- [Shader-graph materials](look/shader-graphs): materials for terrain layers.
- [3. The Meadow outdoors](walkthrough/outdoors): how the example's Meadow was made.
