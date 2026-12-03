---
title: 9. A glowing portal material
summary: Build portal_glow.kgraph in the Shader Graph and Graph panels, a dark stone with an emissive glow that pulses and climbs the frame in bands, make a material from it and put it on both portal frames.
time: 60 minutes
needs: Chapters 1 to 4; slangc for compiling your own graph
---

In this chapter you make the material the example puts on its portal
frames: dark stone that glows a cold blue, the glow pulsing slowly and
bright bands climbing the stones. It is a **shader graph**: a node graph
the engine turns into a Slang shader module, compiles to SPIR-V and plugs
into its standard PBR lighting. A **material** (`.kmat`) then picks the
graph and overrides its exposed parameters; meshes use materials.

You will use three kinds of node beyond the basic ones: **parameters**
(values a material can change), a **subgraph** (a reusable group of nodes,
here the pulse), and a **Custom Slang** node (a few lines of Slang for
what is awkward to wire up: the bands).

:::shot shader-graph
The Shader Graph panel with a material preview sphere and its parameters, next to the Graph panel showing a shader graph's nodes and links with live node previews
caption: The Shader Graph and Graph panels.
:::

## Before you start: compiling

The editor and the runtime compile a shader graph with `slangc`, from
`$KLY_SLANGC` or `PATH`. Each compile also writes the SPIR-V into the
project's `shaders/compiled/`, named by a hash of the generated shader, and
anything that finds its shader there never runs `slangc`; that is why the
pond in chapter 3 drew without it.

A graph you build yourself generates a different shader from the
example's, so it needs `slangc` once. Without it the Shader Graph panel
says "Generated (slangc not found: set KLY_SLANGC to compile)", and the
frames draw with the graph's fallback colours and no glow. If you can't
install `slangc`, copy `examples/jac/assets/materials/portal_glow.kgraph`
(the generated shader is then the example's, which `shaders/compiled/`
already holds) and read along.

## Make the graph

:::steps
### Create it
Open the editor and choose **View > Shader Graph**. Under "Shader graphs"
click **New**. The editor writes `assets/materials/shader_1.kgraph` (the
first free number) with two nodes, a **Color Parameter** named
`base_color` wired into a **PBR Output**, and opens it in the **Graph**
panel.

### Rename it
In the **Assets** panel, select `materials/shader_1.kgraph`, click **Rename
/ Move** and call it `materials/portal_glow.kgraph`. The sidecar moves with
it, so its GUID stays. Then click **Edit** beside the new name in the
Shader Graph panel.

### Set up the stone
Delete the `base_color` parameter node (select it, `Del`). Select the
**PBR Output** node; in the **Inspector** set `base_color` to a dark
violet-grey (0.16, 0.15, 0.2) and `roughness` to 0.8.

### Add the parameters
Right-click the canvas (or press `Space`) and add, from the search:

- a **Color Parameter** named `glow`, value (0.5, 0.9, 3.0): an HDR blue,
  brighter than 1 so it blooms;
- a **Float Parameter** named `pulse_rate`, value 2, max 10;
- a **Time** node (under Input);
- a **Position** node with `space` set to `object`.

The Shader Graph panel's **Parameters** section now lists `glow` and
`pulse_rate`.
:::

## The pulse subgraph

The pulse is `0.4 + 0.6 * (sin(t * rate) + 1) / 2`: a slow swing between
40 and 100 per cent. The example keeps it in a subgraph called `pulse` so
it can be reused. The editor can open and edit subgraphs, but has no
command to make one from nodes, so add it as text.

:::steps
### Save and close
`Ctrl+S` (the open graph is saved), then quit the editor.

### Add the subgraph
Open `assets/materials/portal_glow.kgraph`. Before the last closing brace,
add the subgraph, numbering it above the graph's `next-id` (use the
example's numbers if yours are lower than 2):

```kdl
    subgraph 1 "pulse" {
        node 2 "graph.input" x=0 y=0 {
            props name="t" type="float"
        }
        node 3 "graph.input" x=0 y=100 {
            props name="rate" type="float"
        }
        node 4 "math.multiply" x=200 y=0
        node 5 "math.sin" x=320 y=0
        node 6 "math.remap" x=440 y=0 {
            props {
                in_min -1.0 -1.0 -1.0 -1.0
                out_min 0.4 0.4 0.4 0.4
            }
        }
        node 11 "graph.output" x=600 y=0 {
            props name="value" type="float"
        }
        link 7 from=2 out="value" to=4 in="a"
        link 8 from=3 out="value" to=4 in="b"
        link 9 from=4 out="out" to=5 in="in"
        link 10 from=5 out="out" to=6 in="in"
        link 12 from=6 out="out" to=11 in="value"
    }
```

IDs must be unique across the whole file, subgraphs included, so if your
graph already uses 1 to 12, renumber. Set the `graph` line's `next-id`
above the highest ID.

A subgraph's `graph.input` nodes become the pins of every node that uses
it, and its `graph.output` its outputs. **Remap** maps -1..1 (`in_min`, and
the default `in_max` of 1) to 0.4..1.

### Use it
Add an instance of the subgraph, wired from the time and rate, next to
the other nodes:

```kdl
    node 17 "graph.subgraph" x=200 y=220 {
        props subgraph=1
    }
```

(again with an ID that is free). Reopen the editor and the graph. The
instance shows pins `t` and `rate` and an output `value`; right-click it
and choose **Open subgraph** to edit the inside. Wire **Time**'s `time` to
`t` and the `pulse_rate` parameter's `out` to `rate`.
:::

## The bands

:::steps
### Add a Custom Slang node
Add a **Custom Slang** node (under Custom) and set, in the Inspector:

- `inputs`: `float3 pos, float t`
- `outputs`: `float bands`
- `code`, the three lines below.

```text
// bright bands climbing the frame (object-space height, metres)
float f = frac(pos.y * 1.2 - t * 0.5);
bands = smoothstep(0.0, 0.15, f) * (1.0 - smoothstep(0.4, 0.7, f));
```

The node grows the pins you declared. Wire **Position**'s `position` to
`pos` and **Time**'s `time` to `t`.

### Combine
Add two **Multiply** nodes (under Math). Wire the pulse's `value` and the
Custom node's `bands` into the first; then the `glow` parameter's `out` and
the first Multiply's `out` into the second; and the second's `out` into the
PBR Output's `emissive`.

### Compile
Click **Compile** (or tick **Live** to compile as you edit). Errors are
listed under the button as "node N: message" and badge their nodes; a
Slang error inside the Custom node points at that node. With **Node
previews on this mesh** each node shows its own output on the preview
shape. The preview (Sphere, Plane, Cube or Model) shows the glow pulsing
and the bands climbing.
:::

## The material and the frames

:::steps
### Make the material
With the graph open, click **New material** under "Materials". The editor
writes `assets/materials/portal_glow.kmat` and says "Created
materials/portal_glow.kmat: drag it onto a mesh in the viewport".

### Tune it
A material only stores what it overrides. The example's makes the glow a
little greener and softer; open the file and make it match:

```kdl
material version=1 shader=18181638775040567505 {
    param "glow" 0.6 0.95 2.6 1.0
}
```

Your `shader=` is your graph's GUID; keep it.

### Put it on the frames
The frames carry `KlyPortal`, which an editor save drops, so set the
material in the zone files with the editor closed: in both portal
entities (the Entrance Hall's and the Meadow's), add `material=` with the
material's GUID (from `portal_glow.kmat.kmeta`, or the Assets panel) to the
`KlyStaticMesh` line:

```kdl
    KlyStaticMesh asset=8751538168900059013 mesh=0 material=1711240101113413769
```

`1711240101113413769` is the example's material GUID; use yours. (Dropping
the material on a frame in the viewport does the same, but then check
`git diff` and put the `KlyPortal` line back.)

### Commit
`git add -A && git commit -m "Chapter 9: portal glow"`. Commit
`shaders/compiled/` too: it lets a copy of the project draw the material
without `slangc`.
:::

## Check your work

```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player ~/projects/jac --modules
```

You should now see the portal frame in the hall as dark stone glowing a
cold blue, the glow breathing every few seconds and brighter bands
creeping up the stones; the frame in the Meadow, seen through the portal
and when you get there, glows the same.

:::shot walkthrough-portal-glow
The portal frame in the Entrance Hall up close at runtime: dark stone with a blue emissive glow and a bright band partway up, the Meadow seen through the opening
caption: The finished frame: the glow pulses and the bands climb.
:::

## Troubleshooting

- **"Generated (slangc not found: set KLY_SLANGC to compile)"**: install
  Slang and put `slangc` on `PATH`, or point `KLY_SLANGC` at it, then
  **Compile** again.
- **The frames are plain grey-violet with no glow**: the shader didn't
  compile (see the Shader Graph panel's errors), or the frames'
  `material=` isn't your material's GUID.
- **"node N (subgraph): ..."** errors: a problem inside `pulse`; open the
  subgraph from its instance's context menu.
- **The editor won't open the graph after your edit**: a duplicate ID or a
  KDL syntax error. The Console says which line.

## Next

- [10. The HUD](walkthrough/hud)
- [Shader-graph materials](look/shader-graphs)
