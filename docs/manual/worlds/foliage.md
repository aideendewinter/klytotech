---
title: Scatter foliage
summary: Add grass, flowers, bushes, rocks and trees to a world's terrain with the Foliage panel, scatter them by rule and plant single ones by hand.
time: 20 minutes
needs: The example project open in the editor; Sculpt and paint terrain read first
---

Foliage is set up as **types** with rules: "grass, on the grass layer,
0.3 clumps per square metre, on slopes under 30 degrees". **Scatter
foliage** fills the ground from those rules, and you can plant or erase
single plants by hand. The built-in shapes (grass, flowers, bushes, rocks
and six kinds of tree) need no art at all; a type can also use a model of
your own.

In this guide you add a flower to the example's Meadow, scatter it, plant
a few by hand, and stir up the wind.

:::shot nature
Grass, flowers, broadleaf trees, bushes and a pine scattered over the Meadow's terrain
caption: Built-in foliage shapes in the example's Outdoors world.
:::

## Add a flower

:::steps
### Go to the Meadow
In the toolbar breadcrumb, choose the **Outdoors** world and its
**Meadow** zone.

### Open the Foliage panel
Choose **View > Foliage**. Under **Foliage types** you see the Meadow's
types: grass tufts, flowers, oaks, reeds and more, each with its shape.

### Add a type
Press **Add type**. A new type, *plant N*, is added and selected; its
settings show below the list.

### Make it a foxglove
- **Name**: `foxglove`
- **Shape**: **Flower**
- **Grows on layer**: **meadow**
- **Density**: `0.05` per square metre
- **Steepest slope**: `20` degrees
- **Smallest scale** `0.8`, **Largest scale** `1.3`
- **Size**: `0.9` m
- **Colour**: a purple

### Scatter
Press **Scatter foliage**. The Meadow and its neighbours fill with
foxgloves wherever the meadow layer is painted, and the status line says
how many plants it scattered. Tick **Rescatter when a rule changes** to see
every change to a rule at once.

### Save
Press **Ctrl+S**.
:::

:::shot worlds-foliage-scatter
The Foliage panel with the Meadow's foliage types listed and one selected, its rules below, beside the viewport showing grass, flowers and trees across the Meadow
caption: The Foliage panel: types and their rules on the left of the picture, the scattered Meadow on the right.
:::

Scattering is repeatable: the same ground and rules always give the same
plants. It covers the active zone and its Full neighbours, and plants are
saved with the zone they stand in.

:::note
**Sculpting doesn't move plants.** After you reshape or repaint the
ground, press **Scatter foliage** again. Plants you placed by hand are
kept.
:::

## Plant and erase by hand

Next to the select tool at the top of the panel are two brushes:

- **Plant**: click to place one plant of the selected type. With **Random
  yaw and scale** ticked it gets a turn and size of its own (the same for
  the same spot); untick it to set **Yaw** and **Scale** yourself.
- **Erase**: click or drag to remove plants within **Erase radius**. With
  **Every type** ticked it removes any plant; otherwise only the selected
  type.

Plants you place by hand are kept when you scatter again, and scattered
plants of a type with a **Clearance** keep that far away from them, so a
hand-placed tree gets a clearing round it. The status block counts
**Plants** and **Planted by hand**.

## Foliage type settings

| Setting | What it does |
| --- | --- |
| **Name** | The type's name. Plants are saved under it. |
| **Shape** | The built-in shape: **Grass**, **Bush**, **Tree (broadleaf)**, **Rock**, **Flower**, **Pine**, **Birch**, **Round tree**, **Spruce**, **Dead tree** or **Reed** (tall narrow leaves round stalks with brown seed heads; **Stem colour** colours the heads). |
| **Model** | A model of your own, drawn instead of the shape. |
| **Material** | A shader-graph material for the type. |
| **Grows on layer** | The terrain layer it grows on. The more of that layer is painted, the more plants. |
| **Density** | Plants per square metre where the layer is fully painted. |
| **Lowest slope**, **Steepest slope** | The slopes it grows on, in degrees. |
| **Lowest ground**, **Highest ground** | The heights it grows between, in metres. |
| **Clearance** | How far scattered plants keep from hand-placed ones. |
| **Smallest scale**, **Largest scale** | The range of random sizes. Trees in the smallest fifth of the range grow as young trees. |
| **Size** | Height at scale 1, in metres (for a model: a multiplier on its own size). |
| **Colour** | Leaves, blades or petals. |
| **Own stem colour**, **Stem colour** | Trunks and stems (for rocks, their moss). |
| **In HLODs** | Show the type in the simplified distant zones. Good for trees and rocks, wasteful for grass. |
| **Wind** | How much it sways; 0 uses the shape's default, a negative value keeps it still. |
| **Detail 1 from**, **Detail 2 from**, **Fades out at** | The distances where it switches to simpler versions and where it fades away. 0 uses the shape's defaults. |

The trash button removes the selected type and its plants; the arrows
change the order. Every change is one undo step.

The example's pond plants show the height limits at work: its reeds grow
only on the mud layer, and **Lowest ground** and **Highest ground** keep
them to the shallows.

:::shot pond
The Meadow's pond with reeds, marsh marigolds and stones on its shore, the portal beyond
caption: Reeds and marsh marigolds kept to the pond's shallows by their height limits.
:::

## Wind

How much plants sway is a world setting: **View > World Settings**, under
**Terrain**, **Foliage sway** (0 is still, 1 a breeze). Set it to `3` and
watch the Meadow: gusts roll across the grass and trees. While the world
has no **Wind** in the **Environment** panel, **Wind direction** (in
degrees) sets where plants sway towards; once it has one, plants sway
with that wind, and **Foliage sway** scales how much (see
[Water](editor/water)). Each type's **Wind** setting scales its own sway.

Wind is only drawn: it never moves anything your scripts or physics see.

## Your own models as foliage

Pick a model in a type's **Model** field to scatter it instead of a
built-in shape: a stylised tree from your art pack, a fence post, a
mushroom. It is drawn at its own size times **Size**, sways from its base,
and uses its materials' colours and textures. Import the model first
(**File > Import Assets...**, or see [Import from Blender](look/blender)).

A model can hold several versions of the plant. In your modelling tool,
put each version under its own top-level object named `variant`
something (`variant_a`, `variant_tall`): every plant of the type picks
one, so a grove isn't one tree copied. Without such objects the whole
model is one version.

Distance versions work the Unity way: objects whose names end in `_LOD1`
and `_LOD2` (or sit under one that does) are drawn from **Detail 1 from**
and **Detail 2 from** on. A model without them gets simpler versions made
when it loads. Every material of the model is kept, with its colour
texture, normal map, roughness, metalness and glow.

A type with a **Material** is drawn with that shader-graph material. It
sways in the wind like the built-in shapes (the material's own vertex
offset adds to that) and fades between its distance versions the same
way.

Trees know their neighbours: in a dense wood, crowns grow narrower and
taller and are darker underneath, while a tree standing alone spreads
out. Size tells a tree's age: the larger it is within **Smallest scale**
and **Largest scale**, the wider and darker its crown. In the simplified
distant zones (**In HLODs**), leaves keep their painted texture.

## Players' settings

Players can thin foliage with the **Foliage density** setting in the
game's options ([Settings and performance](ship/performance)). It only
changes what is drawn; the game plays the same.

## Troubleshooting

| You see | What to do |
| --- | --- |
| *No foliage types: add one, then Scatter or plant it.* | The world has no types yet: press **Add type**. |
| *Outside the active zone and its Full neighbours: nothing planted* | Make the zone you want to plant in active. |
| *Can't plant there: there is no terrain* | Plants grow on terrain only. Sculpt some first. |
| A renamed type lost its plants | Plants are saved under the type's name. Scatter again, or rename it back. |
| Plants float or are buried | Press **Scatter foliage** after sculpting. |

See the reference: [Foliage](editor/foliage) lists every control.

## Next

- [Sculpt and paint terrain](worlds/terrain): paint the layers foliage grows on.
- [Make a world of zones](worlds/zones): which zones a scatter covers.
- [3. The Meadow outdoors](walkthrough/outdoors): how the example's Meadow was planted.
- [Settings and performance](ship/performance): the Foliage density setting.
