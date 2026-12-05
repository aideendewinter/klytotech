---
title: 3. The Meadow outdoors
summary: Make the Outdoors world, sculpt and paint a meadow in a bowl of hills, set up its plants and scatter them, make a shader-graph water material and fill a pond with a water volume.
time: 1 hour
---

In this chapter you make the second world, **Outdoors**: a flat meadow in
a bowl of rolling hills, with a dirt path, groves of trees and a reedy
pond. You sculpt and paint the ground with brushes, describe the plants
once and let the editor scatter them, then make a water material and
the pond's water.

:::shot nature
The Meadow: grass and flowers on a level meadow, birches and oaks on the slopes, hills fading into haze
caption: The Meadow, sculpted, painted and planted.
:::

## Make the world

1. Choose **File > New World...**.
2. Set **World key** to `Outdoors`, **World seed** to `8` and **World cell
   size** to `64`, `32`, `64`. Set **World overlap** to `16` and the
   tileset to `terrain`. Click **Create World**.
3. Open **View > Environment**. Set the same sky as Main (chapter 1), but
   **Ground** `0.16`, `0.21`, `0.1`, a grassy green, and **Exposure**
   `1.45`.
4. Under **Fog and exposure**, tick **Fog** and set **Fog density** to
   `0.002`, **Fog height falloff** to `0.05` and **Fog distance** to `160`.
   The hills now fade into a soft haze.

## Nine zones

The meadow sits in the middle zone; the hills around it fill the eight
zones around that.

1. In the **Zone Map**, double-click each of the eight cells around the
   first zone and click **Create zone**.
2. Double-click the middle zone and name it `Meadow` in **Zone Settings**.

## Terrain settings and layers

1. In **View > World Settings**, under **Terrain**, set **Terrain
   resolution** to `65`, **Lowest terrain height** to `-32` and **Highest
   terrain height** to `96`. These are fixed once you sculpt, so set them
   first.
2. Open **View > Terrain**. Under **Layers**, the world starts with four:
   grass, dirt, rock and sand. Select **sand** and change it to a meadow:
   **Layer name** `meadow`, **Layer style** **Grass**, **Layer colour**
   `0.36`, `0.47`, `0.15`, **Layer detail** `0.4`.
3. Click **Add layer** and make it `mud`: style **Dirt**, colour `0.33`,
   `0.2`, `0.09`, detail `0.3`.

Layers are like Unity's terrain layers: paint them with the brush, and
plants can be told to grow only on one.

## The plants

Plants are **foliage types**: one description per kind of plant, from
which the editor scatters thousands. Plants you place by hand stay put.

1. Open **View > Foliage**. Untick **Rescatter when a rule changes** for
   now; you'll scatter once the ground is finished.
2. Click **Add type** fifteen times, and give each one these settings
   (**Name**, **Shape**, **Grows on layer**, **Density**, **Steepest
   slope**, **Lowest ground**, **Size**, **Colour**):

   | Name | Shape | Layer | Density | Slope | Lowest | Size | Colour |
   |---|---|---|---|---|---|---|---|
   | tuft | Grass | grass | 0.3 | 30 | -0.1 | 0.55 | 0.27, 0.5, 0.13 |
   | flower | Flower | meadow | 0.2 | 25 | -0.1 | 0.5 | 0.95, 0.78, 0.22 |
   | bush | Bush | grass | 0.002 | 25 | -0.1 | 1.3 | 0.2, 0.4, 0.13 |
   | pine | Pine | grass | 0.0009 | 35 | 5 | 10 | 0.12, 0.27, 0.12 |
   | boulder | Rock | rock | 0.004 | 60 | -0.1 | 1.2 | 0.52, 0.5, 0.47 |
   | oak | Tree (broadleaf) | grass | 0.0007 | 25 | 2 | 8.5 | 0.22, 0.42, 0.12 |
   | meadow grass | Grass | meadow | 0.4 | 25 | -0.1 | 0.45 | 0.36, 0.54, 0.14 |
   | bluebell | Flower | meadow | 0.08 | 25 | -0.1 | 0.4 | 0.45, 0.48, 0.95 |
   | spruce | Spruce | grass | 0.0006 | 30 | 8 | 11 | 0.09, 0.22, 0.13 |
   | kaykit stone | Rock | rock | 0.002 | 60 | -0.1 | 6 | 1, 1, 1 |
   | reed | Grass | mud | 1.4 | 40 | -0.5 | 1.2 | 0.36, 0.43, 0.15 |
   | marsh marigold | Flower | mud | 0.12 | 40 | -0.2 | 0.4 | 0.98, 0.8, 0.12 |
   | birch | Birch | grass | 0.00025 | 25 | 1 | 10 | 0.36, 0.54, 0.16 |
   | hawthorn | Round tree | grass | 0.00025 | 25 | 1 | 5 | 0.25, 0.44, 0.12 |
   | snag | Dead tree | grass | 0.00008 | 30 | 3 | 7 | 0.4, 0.36, 0.3 |

3. A few types need more:
   - Every type that isn't Grass or Flower: tick **In HLODs** (so it shows
     in the distance) and set **Clearance** to `6`.
   - **reed**: **Highest ground** `-0.04` and **Smallest scale** `0.6`, so
     reeds grow only at the waterline. **marsh marigold**: **Highest
     ground** `0.02`.
   - The trees' scales: **pine** and **spruce** `0.5` to `1.2`, **oak**
     `0.55` to `1.25`, **birch** and **hawthorn** `0.6` to `1.2`, **snag**
     `0.7` to `1.1`.
   - **kaykit stone** uses a rock model from the KayKit Medieval pack.
     Add the pack with **File > Add Starter Content**, then pick its rock in
     **Model**. Without the pack, the type draws nothing.

## Sculpt the bowl

The Terrain panel's brushes work like Unity's or Godot's terrain tools:
pick a tool, set **Size** and **Strength**, and drag in the viewport. The
first stroke in a zone creates it.

1. Pick **Noise**, **Size** `20`, **Strength** `1`, **Noise scale** `22`,
   and paint over all nine zones for rolling hills.
2. Pick **Raise**, **Size** `20`, **Strength** `0.6`, and paint a ring
   round the Meadow's edge to make a bowl.
3. Pick **Flatten**, **Target height** `0`, **Size** `13`, and drag down
   the middle of the Meadow, from 32 m, 32 m to 32 m, 60 m. That's where
   the portal and the pond go.
4. Pick **Smooth** and go over the hills once to soften them.
5. Pick **Lower**, **Size** `3`, **Strength** `0.5`, and dab a small
   hollow around 32 m, 52 m: the pond.

## Paint the ground

1. Pick **Paint**, choose the **meadow** layer, **Size** `9`, and paint
   the flat middle of the Meadow.
2. Choose **dirt**, **Size** `1.25`, and paint a path from the middle of
   the Meadow (32 m, 32 m) east into the hills.
3. Choose **mud**, **Size** `3.25`, and paint the pond's banks.
4. Click **Scatter foliage**. Grass fills the meadow, flowers dot it,
   trees climb the hills, and reeds and marigolds ring the pond.
5. In the **Foliage** panel, pick **oak** and the **Plant** tool, and
   click to plant a copse west of the pond and an oak behind the spot
   where the portal will stand (around 39 m, 32 m). Plant a **birch** near
   it. Hand-planted plants survive every rescatter.

:::shot walkthrough-terrain-panel
The Terrain panel with the Paint tool picked and the meadow layer selected, the meadow painted below in the viewport
caption: The Terrain panel: tools, brush settings and layers.
:::

## A water material

Start with a material made from a **shader graph**, like Unity's Shader
Graph or Godot's visual shaders: blue-green that turns lighter towards the
edges you see at a glancing angle, and see-through. It suits a small
water surface you model yourself, such as a trough or a fountain bowl; the
pond itself gets a water volume in the next section.

1. Open **View > Shader Graph** and click **New**. Name it `pond_water`.
   The graph opens with a **PBR Output** node and a colour parameter;
   delete the colour parameter.
2. Select **PBR Output**. In the Inspector set **Roughness** to `0.06`
   (glassy) and **Blend** to `transparent`.
3. Right-click the canvas and add two **Color Parameter** nodes: `deep_color`
   `0.02`, `0.1`, `0.14` and `shallow_color` `0.12`, `0.42`, `0.46`, both
   in the group `Water`.
4. Add a **Fresnel** node (**Power** `3`), a **Lerp** and a **Remap**
   (**Out Min** `0.7`, **Out Max** `0.95`).
5. Wire `deep_color` to the Lerp's **a**, `shallow_color` to **b** and the
   Fresnel to **t**; the Lerp to the output's **base_color**. Wire the
   Fresnel into the Remap and the Remap to **alpha**.
6. Press `Ctrl+S`, then click **New material**. The material
   `materials/pond_water.kmat` appears in the Assets panel.

## The pond's water

A **Water** component fills a box with water up to its top: a still
surface that reflects the sky, shows the bottom through it and foams
where it meets the bank. Jac wades in it and would swim if it were deep
enough. See [Water, waves and wind](worlds/water).

1. Make the Meadow active and create an entity named `pond_water` at
   **Pos** `32`, `-0.95`, `52`.
2. In the Inspector click **Add Component** and pick **Water**. Set
   **Half Extents** `7`, `0.75`, `7`: a 14 by 14 metre box whose top, the
   water's surface, is at `-0.2`, just below the meadow. The ground round
   the hollow hides the rest of the box.
3. Set **Shallow Color** `0.16`, `0.24`, `0.12`, **Deep Color** `0.012`,
   `0.03`, `0.022`, **Clarity** `1.5`, **Shore Foam** `0.12` and
   **Ripples** `0.35`: murky pond water with a thin line of foam.
4. Press `Ctrl+S`.

:::shot pond
The Meadow's pond from its south bank: reeds and stones on a muddy shore, the water reflecting the sky with foam at its edge, the portal frame beyond
caption: The example's pond.
:::

## Check your work

You can't walk to the Meadow yet; the portal comes next. To look around,
make the Meadow active, select the pond, press `F` to focus on it and fly
around the viewport with the right mouse button held and `W` `A` `S` `D`.

## Next

- [4. A portal between worlds](walkthrough/portal)
- [Sculpt and paint terrain](worlds/terrain) and [Scatter foliage](worlds/foliage)
