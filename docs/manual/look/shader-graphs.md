---
title: Shader-graph materials
summary: Build a material from nodes, watch it update live in the viewport, make variants of it in the Material panel and put it on meshes, tiles, terrain, foliage and characters.
time: 40 minutes
needs: The example project open in the editor (see Install and run the example)
---

A shader graph is a material drawn as nodes, like Unity's Shader Graph or
Godot's visual shaders: inputs such as UVs, time and position flow through
maths, noise and texture nodes into one output node that says how the
surface is lit. You see every change in the viewport while you edit.

In this guide you change the example's glowing portal material, build a
material of your own, make a variant of it in the **Material** panel and
put it on a mesh. The last sections list every place a material can go and
what to check before you ship.

:::shot shader-graph
The Shader Graph and Graph panels on materials/portal_glow.kgraph, each node showing a small preview of its output
caption: The portal's material in the editor. Each node carries a swatch of its own output.
:::

## Graphs and materials

There are two kinds of asset:

- A **shader graph** (`.kgraph`) is the shader itself: the nodes, and the
  default values of the parameters it exposes.
- A **material** (`.kmat`) names one shader graph and can override any of
  its parameters. Meshes, tiles, terrain layers and foliage use materials,
  never graphs directly.

Many materials can share one graph, the way Unity materials share a
shader: a red and a blue variant of the same glow, say. When you change
the graph, every material made from it changes too.

Three panels work together:

- **Shader Graph** lists the project's shader graphs, compiles the open
  one, previews it and edits its parameters' defaults.
- **Graph** is the node editor. It shows whichever graph is open (shader
  graphs, animation graphs, or a graph type an extension adds).
- **Material** edits one material: its shader graph and its overrides.

## Change the portal's glow

:::steps
### Open the Shader Graph panel
Choose **View > Shader Graph**. Under **Shader graphs** it lists
`materials/pond_water.kgraph` and `materials/portal_glow.kgraph`, each
with an **Edit** button.

### Open portal_glow.kgraph
Click **Edit** next to `materials/portal_glow.kgraph`. The **Graph** panel
opens on the graph, and the Shader Graph panel shows the **Compile**
button with the **Live** check box, then **Preview**, **Parameters** and
**Materials**. After a moment the status under **Compile** reads
`Compiled in N ms: 2 parameter(s)`.

You can also double-click the graph in the **Assets** panel.

### Read the graph
Pan with the middle mouse button and zoom with the wheel. From left to
right:
- **Color Parameter** `glow` and **Float Parameter** `pulse_rate`: the
  values the material exposes.
- **Time** feeds a subgraph node called `pulse` (a slow sine wave between
  0.4 and 1) and a **Custom Slang** node that draws bright bands climbing
  the frame.
- Two **Multiply** nodes combine colour, pulse and bands, and the result
  goes into the **emissive** input of the **PBR Output**.

Every node shows a small swatch of its output; the ones driven by Time
animate.

### Look at the preview
Under **Preview**, a sphere turns slowly with the material on it. Pick
**Plane** or **Cube** to change the shape, or **Model** and choose any
model of the project. Tick **Node previews on this mesh** to draw the
node swatches on that shape instead of flat squares.

### Change the pulse rate
Under **Parameters**, drag the `pulse_rate` slider to 6. With **Live**
ticked (the default) the shader recompiles in the background: the status
reads `Compiling...`, then the new time, and the preview pulses faster.

### See it in the viewport
Select `portal_to_meadow` in the **Outliner** and press **F** to frame
it. The portal frame pulses at the new rate too: every mesh that uses this
graph updates as you edit, before you save.

### Undo the change
With the Graph panel focused, press **Ctrl+Z**. Graph edits, parameter
edits in the Shader Graph panel included, are undo steps of the graph.
The rate goes back to 2.
:::

:::note
**The game uses saved files.** The viewport shows unsaved graph edits,
but **Play** and a built game use the graph as saved. Save with
**File > Save** (Ctrl+S) while the Graph panel is focused.
:::

## Build your own material

Next, a rim-light material: a base colour that brightens towards the
silhouette (a Fresnel rim), with the rim's colour as a parameter.

:::steps
### Create the graph
In the Shader Graph panel, click **New**. The editor creates
`materials/shader_1.kgraph` (the first free number) with a **PBR Output**
and a **Color Parameter** named `base_color` already wired to it, and
opens it.

### Add a Fresnel node
Move the mouse over an empty part of the Graph canvas and press **Space**
(or right-click). A search box with the hint **Add node** lists the nodes
by category. Type `fres` and choose **Fresnel**. The node appears under
the mouse.

### Add a parameter for the rim colour
Press **Space** again and choose **Color Parameter**. With the new node
selected, the **Inspector** shows its properties: set **Name** to
`rim_color`, **Group** to `Rim`, and **Value** to a warm orange.

### Multiply them
Add a **Multiply** node. Drag from the Fresnel node's output pin to the
Multiply's `a` input, and from `rim_color`'s `out` pin to `b`. Pins are
coloured by type; a float connected to a colour input is spread to all
channels for you.

### Wire the emissive input
Drag from the Multiply's `out` pin to the PBR Output's `emissive` input.
The preview shows an orange rim around the sphere.

### Tune the rim
Select the Fresnel node and raise **Power** in the Inspector (the example's
water uses 3). An input with nothing connected takes the value the
Inspector shows for it. A higher power gives a thinner rim.

### Check the parameters
The **Parameters** section now has two groups: **Parameters** with
`base_color`, and **Rim** with `rim_color`. These are the graph's
defaults: every material made from it starts with them.

### Save
Press **Ctrl+S** with the Graph panel focused.
:::

### Tidy a graph into a subgraph

When part of a graph does one job (the portal's `pulse`, say), fold it
into a **subgraph**: a group of nodes that shows as one node and can be
placed again, like a Unity Sub Graph.

:::steps
### Select the nodes
Click the first node, then **Shift**-click the others.

### Collapse them
Right-click one of the selected nodes and choose **Collapse to subgraph
(N nodes)...** (or press **Ctrl+G**). Type a name, such as `rim`, and
click **Collapse**. The nodes are replaced by one subgraph node whose pins
are the links that crossed the selection's edge.

### Open it
Double-click the subgraph node (or right-click it and choose **Open
subgraph**) to edit its nodes on their own. A breadcrumb at the top leads
back to the main graph.

### Reuse or rename it
Press **Space** on the canvas: the search lists the graph's subgraphs
under **Subgraphs of this graph**, so you can place the same subgraph
again. To rename it, right-click a subgraph node and choose **Rename
subgraph...**.

Inside, each input and output is a node named after the pin it came from.
Select one and change its **Name** in the Inspector: the subgraph node's
pin takes the new name everywhere it's placed, and its wires stay
connected.
:::

## Make a material and assign it

:::steps
### Create the material
With your graph open, click **New material** under **Materials** in the
Shader Graph panel. The editor creates `materials/shader_1.kmat` and says
`Created materials/shader_1.kmat: drag it onto a mesh in the viewport`.

### Drag it onto a mesh
Open **View > Assets**. The material shows with a thumbnail drawn with its
shader. Drag it onto a mesh in the Viewport, one of the hall's crates for
example. The mesh gets the material and becomes the selection.

### Check the Inspector
The crate's **Static Mesh** now has its **Material** field set to
`materials/shader_1.kmat`. The field is a picker of the project's
materials: choose another there, drop one from the Assets panel onto it,
or clear it to go back to the model's own materials. The pencil button
next to it opens the material in the **Material** panel. All of these
are undoable.

### Save and play
Press **Ctrl+S** to save the zone, then **Play > Play** (F5). The game
draws the crate with your material.
:::

:::shot look-shader-inspector-material
The Inspector with the portal frame selected, its Static Mesh's Material field set to materials/portal_glow.kmat
caption: A mesh's material is a field of its Static Mesh.
:::

## Make a variant in the Material panel

A variant is a second material on the same graph with different values: a
blue rim next to the orange one.

:::steps
### Open the Material panel
Choose **View > Material**. You can also double-click a material in the
Assets panel, or click the pencil next to any material field.

### Create the variant
Click **New material**. In **From**, choose
`material: materials/shader_1.kmat` (starting from a material copies its
overrides; starting from a `graph:` uses the graph's defaults). Type a
**Name**, such as `rim_blue`, and click **Create**.

### Override a value
Pick `materials/rim_blue.kmat` in the panel's material picker. The panel
shows a preview and every parameter of the graph, grouped as in the
graph. Change `rim_color` to blue. A value the material overrides is
marked with `*`; the reset button next to it goes back to the graph's
default.

### Watch it live
Meshes that use the material update while you drag. The material is
saved when you let go, and each change is one undo step.
:::

**Shader graph** at the top of the panel changes which graph the material
uses; **Edit graph** opens that graph in the Graph panel. Overrides that
the new graph has no parameter for are kept and listed under
**Not parameters of this graph (kept, unused)**.

## Where materials can go

| Geometry | Where you pick the material |
| --- | --- |
| Static meshes | Drop it on the mesh in the viewport, or the **Material** field of **Static Mesh** in the Inspector |
| Skinned meshes | The **Material** field of **Skinned Mesh** |
| Characters | Add **Character Materials** to the character: one field per region (**Skin**, **Eyes**, **Mouth**, **Teeth**, **Tongue**, **Hair**, **Garments**, **Accessories**); empty keeps the stylized default |
| Tiles | **Tileset** panel: the selected tile's **Material** |
| Terrain layers | **Terrain** panel: the layer's **Layer material** |
| Foliage types | **Foliage** panel: the type's **Material** |
| A material inside a glTF | Name the `.kmat` in the glTF material's extras (`"kly_material": "water.kmat"`), set as a custom property in Blender; see [Import from Blender](look/blender) |

Every one of these fields is a picker of the project's materials, takes a
material dropped from the Assets panel, and has a pencil button that
opens the material in the Material panel.

A terrain layer keeps its **Layer colour** as a fallback, drawn until the
material's shader is ready. Foliage drawn with a shader graph moves only
by its material's vertex offset (no built-in wind); see [Known
issues](reference/known-issues).

## The node library

Search by title in the **Add node** box.

| Category | Nodes |
| --- | --- |
| Input | UV, Position, Normal, Tangent, View Direction, Vertex Color, Time, Screen Position, Camera, Is Front Face |
| Constant | Float, Vector 2, Vector 3, Vector 4, Color, Boolean, Pi |
| Parameter | Float, Vector, Color, Boolean and Texture Parameter |
| Math | arithmetic, Lerp, Inverse Lerp, Clamp, Smoothstep, Remap, Dot Product, Cross Product, Normalize, Length, Distance, Reflect, Refract, Swizzle, Split, Combine, DDX, DDY, Fwidth and the scalar functions (sin, pow, exp, ...) |
| Matrix | Matrix 3x3 and 4x4 (rows), Matrix Multiply, Matrix x Vector 3 / 4, Transpose, Rotation (axis, angle), World to View, View to World |
| Texture | Sample Texture 2D, Sample Texture 2D LOD, Sampler State, Triplanar, Normal Unpack, Normal Blend, Parallax Offset |
| Procedural | Value, Gradient and Fractal Noise (2D and 3D), Voronoi, Checkerboard, Gradient Ramp |
| Utility | Fresnel, Rim, Hue / Saturation, Contrast, Blend, Posterize, Dither, Luminance, RGB to HSV, HSV to RGB, Branch, Compare, And, Or, Not |
| Output | PBR Output, Toon Output, Unlit Output |
| Custom | Custom Slang |
| Subgraph | Input, Output, and the graph's own subgraphs |

Worth knowing:

- **One output node per graph.** **PBR Output** is the usual
  metallic-roughness surface (base colour, metallic, roughness, normal,
  emissive, occlusion, alpha, vertex offset). **Toon Output** is the
  stylized shading the characters' skin uses. **Unlit Output** takes just
  a colour. Select the output node to set its `blend` (`opaque`, `masked`,
  `transparent`) and `double_sided` in the Inspector.
- **Parameters** are what a material can override: a name, a group, a
  default and a slider range (`min`, `max`). Parameter nodes with the
  same name are one parameter, so you can use `glow` in two places. A
  Texture Parameter has a default image (or white, black, grey or a flat
  normal).
- **Custom Slang** takes a few lines of shader code for what the nodes
  can't do. Its pins are declared in its `inputs` and `outputs`
  properties (`float3 pos, float t`), and errors in its code point at the
  line inside the node.
- **Vertex offsets** move the surface. On terrain, a part that doesn't
  change over time moves collision and foliage placement too, so the
  player walks on what they see.

## Before you ship

**File > Build Game...** compiles every shader graph into the game; a
graph that doesn't compile stops the build, and the **Problems** panel
names it. Nothing is compiled on the player's machine. See [Package your
game](ship/package).

The editor also keeps compiled shaders in the project's
`shaders/compiled/` folder. Keep that folder in version control: a
teammate who opens the project then sees your materials straight away.

The `.kgraph` and `.kmat` file formats are in [Reference >
Formats](reference/formats#kgraph).

## Troubleshooting

**The Shader Graph panel says `Generated (slangc not found: set KLY_SLANGC to compile)`.**
The editor can't find its shader compiler, which ships with the editor.
Reinstall the editor (see [Install and run the example](start/install)).

**`Slang errors: the last good shader stays live`.** The graph produced
shader code that doesn't compile. The viewport keeps the last shader that
worked, the nodes the errors come from carry a red badge, and the panel
lists them as `node N: message`.

**`the graph needs exactly one output node (PBR, Toon or Unlit)`.**
Delete the extra output node, or add one.

**`parameter 'NAME' is used with two types`.** Two parameter nodes share
a name but not a kind (a Float and a Color Parameter both called `glow`).
Rename one. `parameter has no name` means a parameter's `name` is empty.

**`input 'NAME' can't take a TYPE`.** A link that can't be converted,
such as a texture into a float input. Put a Sample Texture 2D in between.

**`No exposed parameters (add Parameter nodes).`** The graph has no
parameter nodes, so a material has nothing to override.

**`Drop materials on a mesh`.** You dropped a material where there was no
mesh under the cursor.

**`Slang errors in the game's compile`.** A running game compiled a graph
and it failed; open the graph to see the badges.

**A material draws flat grey in the game.** Its shader isn't compiled.
Open the graph in the editor once so it compiles, and check the
**Console** for `shader graph:` warnings.

## Next

- [Walkthrough: a glowing portal material](walkthrough/glow), the portal
  material built from scratch
- [Sky, time of day and grading](look/sky), which lights your materials
- [Sculpt and paint terrain](worlds/terrain) and
  [Scatter foliage](worlds/foliage), for layers and types that take a
  material
- [The character creator](look/characters), for the character regions
- [Reference > Formats](reference/formats#kmat): the `.kgraph` and `.kmat`
  files
