---
title: 9. A glowing portal material
summary: Build a shader graph for the portal frames, dark stone with a cold glow that pulses and climbs the frame in bands, make a material from it and put it on both frames.
time: 45 minutes
---

In this chapter you make the material for the portal frames: dark stone
that glows a cold blue, the glow pulsing slowly, with bright bands
climbing the stones. You build it as a **shader graph**, like the pond's
water in chapter 3, then make a **material** from it. A material picks a
graph and sets its exposed parameters, like a Unity material on a Shader
Graph shader.

:::shot shader-graph
The Shader Graph panel with a material preview sphere and its parameters, next to the Graph panel showing a shader graph's nodes and links with live node previews
caption: The Shader Graph and Graph panels.
:::

You'll meet two new kinds of node: a **subgraph**, a reusable group of
nodes (here, the pulse), and a **Custom Slang** node, a few lines of shader
code for what's awkward to wire up (here, the bands).

## Start the graph

1. Open **View > Shader Graph**, click **New** and name it `portal_glow`.
   Delete the starting colour parameter.
2. Select the **PBR Output** node. Set **roughness** to `0.8` and **base
   color** to `0.16`, `0.15`, `0.2`: a dark, matt stone.
3. Add a **Color Parameter** named `glow` with the value `0.5`, `0.9`,
   `3`. Values above 1 make it glow brighter than white.
4. Add a **Float Parameter** named `pulse_rate`, value `2`, **max** `10`.
5. Add a **Time** node and a **Position** node with **space** `object`.

## The pulse

1. Add a **Multiply**, a **Sin** and a **Remap**. On the Remap set **in
   min** to `-1` and **out min** to `0.4`.
2. Wire **Time** and `pulse_rate` into the Multiply, the Multiply into the
   Sin, and the Sin into the Remap. The result swings smoothly between 0.4
   and 1.
3. Select the three nodes (drag a box round them), right-click and pick
   **Collapse to subgraph**. Name it `pulse`. The three become one node
   you can double-click to open, and reuse in other graphs.
4. Double-click `pulse`. Inside, its inputs are named after the pins they
   came from. Select each input node and rename it in the Inspector: the
   one fed by **Time** to `t`, the other to `rate`.
5. Go back up to the main graph. The pulse node's pins now read **t** and
   **rate**: wire **Time** into **t** and `pulse_rate` into **rate** again.

## The bands

1. Add a **Custom Slang** node. Set its **inputs** to `float3 pos, float t`
   and its **outputs** to `float bands`.
2. Type its code:

   ```c
   // bright bands climbing the frame (object-space height, metres)
   float f = frac(pos.y * 1.2 - t * 0.5);
   bands = smoothstep(0.0, 0.15, f) * (1.0 - smoothstep(0.4, 0.7, f));
   ```

3. Wire the **Position** node's **position** into **pos** and **Time** into
   **t**.

## Put it together

1. Add two **Multiply** nodes. Wire the pulse and the bands into the
   first; wire `glow` and the first Multiply into the second.
2. Wire the second Multiply into the output's **emissive**.
3. Press `Ctrl+S`. The graph compiles, and the preview sphere glows and
   pulses.

## The material

1. Click **New material**. `materials/portal_glow.kmat` appears in the
   Assets panel and opens in **View > Material**.
2. Set its **glow** to `0.6`, `0.95`, `2.6`, a little softer than the
   graph's own value.
3. Make the Entrance Hall active and drag `portal_glow.kmat` onto the
   portal frame. Do the same with the Meadow's frame.
4. Press `Ctrl+S`.

:::shot walkthrough-portal-glow
The portal frame in the Entrance Hall glowing a cold blue, bright bands climbing its stones, the Meadow seen through the opening
caption: The frame with portal_glow: the glow pulses and the bands climb.
:::

## Check your work

Click **Play** and walk to the hall's portal: the stones glow and pulse,
and bands of light climb the frame. Press `Esc`.

## Next

- [10. The HUD](walkthrough/hud)
- [Shader graphs](look/shader-graphs)
