---
title: Shader-graph materials
summary: Build a material from nodes in the graph editor, watch it update live, group nodes into subgraphs, make variants in the Material panel and put them on meshes, terrain, foliage and characters.
time: 45 minutes
needs: The example project open in the editor (see Install and run the example)
---

A shader graph is a material drawn as nodes, like Unity's Shader Graph or
Godot's visual shaders. Inputs such as UVs, time and position flow
through maths, noise and texture nodes into one output node that says how
the surface is lit. Every change shows in the viewport as you make it.

In this guide you open the example's glowing portal material, learn the
graph editor, build a rim-light material of your own, tidy part of it
into a subgraph, make a variant in the **Material** panel and put it on a
mesh. Every node is listed in [Reference > Shader graph
nodes](reference/shader-nodes).

:::shot look-shader-graph-editor
The Graph panel showing materials/portal_glow.kgraph with a swatch under each node, beside the Shader Graph panel with its Compile button, preview sphere and Parameters
caption: The portal's material in the graph editor. Each node carries a swatch of its own output, and the Shader Graph panel previews the whole material.
:::

## Graphs and materials

There are two kinds of asset:

- A **shader graph** (`.kgraph`) is the shader itself: the nodes, and the
  default values of the parameters it exposes.
- A **material** (`.kmat`) names one shader graph and can override any of
  its parameters. Meshes, tiles, terrain layers and foliage use
  materials, never graphs directly.

Many materials can share one graph, the way Unity materials share a
shader: a red and a blue variant of the same glow, say. Change the graph
and every material made from it changes too.

Three panels work together. All three are in the **View** menu.

| Panel | What it does |
| --- | --- |
| **Shader Graph** | Lists the project's shader graphs, makes new ones, compiles the open graph, previews it, edits its parameters' defaults and makes materials from it. |
| **Graph** | The node editor. It shows whichever graph is open: shader graphs, [animation graphs](look/anim-graphs), or a graph type an extension adds. |
| **Material** | Edits one material: which graph it uses, and its overrides. |

## Open the portal's graph

:::steps
### Open the Shader Graph panel
Choose **View > Shader Graph**. Under **Shader graphs** it lists
`materials/pond_water.kgraph` and `materials/portal_glow.kgraph`, each
with an **Edit** button.

### Open portal_glow.kgraph
Click **Edit** next to `materials/portal_glow.kgraph`. The **Graph**
panel opens on the graph, and the Shader Graph panel shows **Compile**
with the **Live** check box, then **Preview**, **Parameters** and
**Materials**. After a moment the status under **Compile** reads
`Compiled in N ms: 2 parameter(s)`.

You can also double-click a `.kgraph` in the **Assets** panel.

### Read the graph
From left to right:
- **Color Parameter** `glow` and **Float Parameter** `pulse_rate`: the
  values the material exposes. A node with a name shows the name as its
  title, with its kind dimmed beside it; a subgraph node shows its
  subgraph's name the same way.
- **Time** feeds the subgraph node `pulse` (a slow sine wave between 0.4
  and 1; double-click it to look inside), and a **Custom Slang** node that draws bright bands climbing
  the frame.
- Two **Multiply** nodes combine colour, pulse and bands, and the result
  goes into the **emissive** input of the **PBR Output**.

Under each node is a small swatch of its output. The ones driven by
Time animate.
:::

## Find your way round the Graph panel {#graph-panel}

| To | Do this |
| --- | --- |
| Pan | Drag with the middle mouse button. |
| Zoom | Scroll the wheel (it zooms on the mouse). |
| See the whole graph | The minimap in the bottom-right corner shows every node, with a frame round the part in view. |
| Select a node | Click it. **Shift**-click adds nodes to the selection. Click the empty canvas to select nothing. |
| Move nodes | Drag a node. Every selected node moves with it. |
| Delete | Select nodes or a reroute and press **Delete**. |
| Copy and paste | **Ctrl+C** and **Ctrl+V**. Pasted nodes land a little below and right of the originals, selected. |
| Undo and redo | **Ctrl+Z** and **Ctrl+Y** while the Graph panel has focus, or the undo and redo buttons in its toolbar. The graph has its own undo history, separate from the scene's. |
| Edit a node's settings | Select it: the **Inspector** shows its settings and the values of its unconnected inputs. |

The toolbar at the top says what kind of graph is open (`shader graph`)
and `valid`, or the number of errors in red.

### Add a node

Move the mouse over an empty part of the canvas and press **Space**, or
right-click. A search box with the hint **Add node** opens, listing the
nodes by category. Type part of a name (`fres` finds **Fresnel**) and
click the node: it appears under the mouse, selected.

:::shot look-shader-node-menu
The Add node search open on the Graph canvas, the nodes listed under the Input, Constant and Parameter categories
caption: Space or a right-click opens the node search. Type to filter it.
:::

At the bottom of the list, **Subgraphs of this graph** lists the graph's
own subgraphs (below), so you can place one again.

### Connect nodes

Drag from an output pin (on a node's right) to an input pin (on the
left of another node). Pins and links are coloured by type: blue for a
float, yellow for a three-number vector, orange for a colour, and so on
(the colours are listed in [Reference > Shader graph
nodes](reference/shader-nodes#types)).

- **Different number types connect.** A float into a colour input is
  spread over every channel, a colour into a float input takes its first
  channel. The editor puts the conversion in for you.
- **An input takes one link.** Connecting another replaces it.
- **Some links can't be made.** A message at the bottom of the window
  says why: `Cannot connect: incompatible types` (a texture into a
  number), `would make a cycle` (a link back into the node's own
  inputs).
- **An unconnected input uses a value.** Select the node and set it in
  the Inspector. Some inputs use the surface instead when unconnected:
  a texture node's `uv` reads the mesh's UVs, a Fresnel's `normal` the
  surface's normal.

To remove a link, connect something else to the input, or delete one of
its nodes.

### Tidy long links with reroutes

Double-click a link to put a reroute dot on it. Drag the dot to bend the
link round other nodes. Select it and press **Delete** to remove it
(and the link through it).

## Change the portal's glow

:::steps
### Look at the preview
Under **Preview** in the Shader Graph panel, a sphere turns slowly with
the material on it. Pick **Plane** or **Cube** to change the shape, or
**Model** and choose any model of the project from **Pick a model**.
Tick **Node previews on this mesh** to draw every node's swatch on that
shape instead of on a flat square.

### Change the pulse rate
Under **Parameters**, drag the `pulse_rate` slider to 6. With **Live**
ticked (the default) the shader recompiles in the background: the status
reads `Compiling...`, then the new time, and the preview pulses faster.

### See it in the viewport
Select `portal_to_meadow` in the **Outliner** and press **F** to frame
it. The portal frame pulses at the new rate too: every mesh that uses
this graph updates as you edit, before you save.

### Undo the change
Click the Graph panel's canvas so it has focus, and press **Ctrl+Z**.
Parameter edits in the Shader Graph panel are steps of the graph's own
undo history too. The rate goes back to 2.
:::

## Build your own material

Next, a rim-light material: a base colour that brightens towards the
silhouette (a Fresnel rim), with the rim's colour as a parameter.

:::steps
### Create the graph
In the Shader Graph panel, click **New**. The editor creates
`materials/shader_1.kgraph` (the first free number) with a **PBR Output**
and a **Color Parameter** named `base_color` already wired to its
`base_color`, and opens it.

### Add a Fresnel node
Move the mouse over an empty part of the canvas, press **Space**, type
`fres` and choose **Fresnel**.

### Add a parameter for the rim colour
Press **Space** again and choose **Color Parameter**. With the new node
selected, the Inspector shows its settings: set **Name** to `rim_color`,
**Group** to `Rim`, and **Value** to a warm orange.

### Multiply them
Add a **Multiply** node. Drag from the Fresnel node's `out` pin to the
Multiply's `a` input, and from `rim_color`'s `out` pin to `b`.

### Wire the emissive input
Drag from the Multiply's `out` pin to the PBR Output's `emissive` input.
The preview shows an orange rim round the sphere.

### Tune the rim
Select the Fresnel node and raise **Power** in the Inspector (the
example's water uses 3). A higher power gives a thinner rim.

### Check the parameters
The **Parameters** section now has two groups: **Parameters** with
`base_color`, and **Rim** with `rim_color`. These are the graph's
defaults: every material made from it starts with them.

### Save
With the Graph or Shader Graph panel focused, press **Ctrl+S** (or
**File > Save All**, Ctrl+Shift+S).
:::

## Parameters {#parameters}

A parameter is a value a material can change without touching the
graph: a colour, a speed, a texture. Add one with a node from the
**Parameter** category (**Float**, **Vector**, **Color**, **Boolean**
or **Texture Parameter**) and set, in the Inspector:

- **Name**: what materials call it. Two parameter nodes with the same
  name are one parameter, so you can use `glow` in two places.
- **Group**: the heading it is listed under in the panels. Leave it
  empty for **Parameters**.
- **Value**: the graph's default.
- For a Float Parameter, **Min** and **Max**: the slider's range.
- For a Texture Parameter, **Texture** (an image asset), **Fallback**
  (what it gives with no image: `white`, `black`, `grey` or a flat
  `normal`) and **Linear** (tick it for data such as normal or roughness
  maps).

The Shader Graph panel's **Parameters** section edits the defaults. A
texture parameter shows there as `texture (asset)` or `texture
(default)`: set its image on the node, in the Inspector. Materials
override parameters in the Material panel.

## Group nodes into a subgraph {#subgraphs}

When part of a graph does one job (the portal's `pulse`, say), fold it
into a **subgraph**: a group of nodes that shows as one node and can be
placed again, like a Unity Sub Graph.

:::steps
### Select the nodes
Click the first node, then **Shift**-click the others.

### Collapse them
Right-click one of the selected nodes and choose **Collapse to subgraph
(N nodes)...**, or press **Ctrl+G**. Type a name, such as `rim`, and
click **Collapse**. The nodes are replaced by one subgraph node whose
pins are the links that crossed the selection's edge, and a message
says `Collapsed into subgraph rim: double-click the instance to edit it`.

### Open it
Double-click the subgraph node, or right-click it and choose **Open
subgraph**. The canvas shows the subgraph's nodes on their own, with
their own undo history, and a breadcrumb at the top (`shader graph >
rim`) leads back: click its first part. The pen button beside the name
renames the subgraph.

### Name its pins
Inside, each input and output is an **Input** or **Output** node named
after the pin it came from. Select one and change its **Name** in the
Inspector: the subgraph node's pin takes the new name everywhere it is
placed, and its links stay connected.

### Place it again
Press **Space** on the canvas: the search lists the graph's subgraphs
under **Subgraphs of this graph**. To rename one, right-click its node
and choose **Rename subgraph...**.
:::

Subgraphs belong to the graph they were made in.

:::note
**No comment boxes or frames yet.** The Graph panel can't add notes or
coloured frames round nodes; subgraphs are the way to group them. See
[Known issues](reference/known-issues).
:::

## Previews {#previews}

- **Node swatches.** Each node shows a square of its first output. Most
  are worked out straight away; nodes that need the GPU (texture
  samples, Custom Slang, subgraphs, DDX, DDY and Fwidth) fill in a
  moment later. Swatches of nodes fed by **Time** animate.
- **Material preview.** The Shader Graph panel's **Preview**: the whole
  material on a **Sphere**, **Plane**, **Cube** or one of your
  models (**Model**), turning slowly.
- **The viewport.** Meshes whose materials use the open graph show your
  edits live, unsaved ones included.

## Make a material and put it on a mesh

:::steps
### Create the material
With your graph open, click **New material** under **Materials** in the
Shader Graph panel. The editor creates `materials/shader_1.kmat` and says
`Created materials/shader_1.kmat: drag it onto a mesh in the viewport`.
The material is listed under **Materials**.

### Drag it onto a mesh
Open **View > Assets**. The material shows with a thumbnail drawn with
its shader. Drag it onto a mesh in the viewport, one of the hall's
crates for example. The mesh gets the material and becomes the
selection. Dropped where there's no mesh, it says `Drop materials on a
mesh`.

### Check the Inspector
The crate's **Static Mesh** now has its **Material** field set to
`materials/shader_1.kmat`. The field is a picker of the project's
materials: choose another there, drop one from the Assets panel onto
it, or clear it to go back to the model's own materials. The pencil
button next to it opens the material in the **Material** panel. All of
these can be undone.

### Save and play
Click the viewport and press **Ctrl+S** to save the zone, then **Play**
(F5). The game draws the crate with your material.
:::

:::shot look-shader-inspector-material
The Inspector with the portal frame selected, its Static Mesh's Material field set to materials/portal_glow.kmat
caption: A mesh's material is a field of its Static Mesh.
:::

## Make a variant in the Material panel {#material-panel}

A variant is a second material on the same graph with different values:
a blue rim next to the orange one.

:::steps
### Open the Material panel
Choose **View > Material**. You can also double-click a material in the
Assets panel, or click the pencil next to any material field.

### Create the variant
Click **New material**. In **From**, choose
`material: materials/shader_1.kmat`: starting from a material copies its
graph and its overrides; starting from a `graph:` entry uses the graph's
defaults. Type a **Name**, such as `rim_blue`, and click **Create**. The
editor writes `materials/rim_blue.kmat`.

### Open it
Pick `materials/rim_blue.kmat` in the picker at the top of the panel.

### Override a value
Change `rim_color` to blue. A value the material overrides is marked
with `*`; the reset button beside it goes back to the graph's default.

### Watch it live
Meshes that use the material update while you drag. The material is
saved when you let go, and each change is one undo step.
:::

:::shot look-shader-material-panel
The Material panel on materials/portal_glow.kmat: the material picker, the Shader graph field, Edit graph, the preview sphere and the glow and pulse_rate parameters
caption: The Material panel: one material, its graph and its overrides.
:::

The panel's controls, top to bottom:

| Control | What it does |
| --- | --- |
| **New material** | Opens the new-material popup: **From** (a `graph:` to start from its defaults, or a `material:` to copy its graph and overrides), **Name** (empty takes the source's name) and **Create**. The file goes into `materials/`, with a number added if the name is taken. |
| Material picker | The material the panel edits. |
| **GUID** | The material's asset ID, read-only. |
| **Shader graph** | The graph the material uses. Changing it keeps every override; those the new graph has no parameter for are listed at the bottom under **Not parameters of this graph (kept, unused)**, and count again if you switch back. |
| **Edit graph** | Opens the graph in the Graph and Shader Graph panels. |
| **Sphere**, **Plane**, **Cube** | The preview's shape. Drag the preview onto a mesh in the viewport to give it the material. |
| Parameters | Every parameter of the graph, grouped as in the graph: colour pickers, sliders (in the parameter's range), number fields, check boxes, and image pickers for textures (they take an image dropped from the Assets panel). `*` marks an override; the reset button beside it goes back to the graph's default. |

## Where materials can go

| Geometry | Where you pick the material |
| --- | --- |
| Static meshes | Drop it on the mesh in the viewport, or the **Material** field of **Static Mesh** in the Inspector |
| Skinned meshes | Drop it on the mesh, or the **Material** field of **Skinned Mesh** |
| Characters | Add **Character Materials** to the character: one field per region (**Skin**, **Eyes**, **Mouth**, **Teeth**, **Tongue**, **Hair**, **Garments**, **Accessories**); empty keeps the stylized default |
| Tiles | **Tileset** panel: the selected tile's **Material** |
| Terrain layers | **Terrain** panel: the layer's **Layer material** |
| Foliage types | **Foliage** panel: the type's **Material** |
| A material inside a model | A custom property `kly_material` on the model's material, set to the `.kmat`'s path (see [Models from Blender](look/blender#materials)) |

Every one of these fields is a picker of the project's materials and
takes a material dropped from the Assets panel; most have a pencil
button that opens the material in the Material panel.

A terrain layer keeps its **Layer colour** as a fallback, drawn until
the material's shader is ready. Foliage drawn with a shader graph moves
only by its material's vertex offset (no built-in wind); see [Known
issues](reference/known-issues).

## Errors {#errors}

A node with a problem carries a red badge with the number of errors on
it; hover the badge to read the message. The Graph panel's toolbar
counts the errors, and the Shader Graph panel lists every one as
`node N: message`. A link the editor refuses never gets made, and a
message says why.

When the graph can't be compiled, the viewport keeps the last shader
that worked, so a half-finished edit never breaks the scene. Each
message and its fix is in [Reference > Shader graph
nodes](reference/shader-nodes#errors).

## Hot reload {#hot-reload}

- **In the editor**, with **Live** ticked, every edit recompiles in the
  background and swaps the shader on every mesh that uses the graph.
  Untick **Live** for big graphs and click **Compile** when you want to
  see the result.
- **While the game runs** (**Play**), save the graph or material: the
  running game picks the saved file up within a second and swaps the
  shader too. Unsaved edits stay in the editor.
- **Edited outside the editor** (in a text editor, or by a version
  control update): an open graph without unsaved edits reloads on its
  own. If it has unsaved edits, the editor asks whether to **Reload**
  (dropping your edits) or **Keep Mine**. A material reloads when you
  aren't dragging one of its values.

## Before you ship

**File > Build Game...** compiles every shader graph into the game; a
graph that doesn't compile stops the build, and the **Problems** panel
names it. Nothing is compiled on the player's machine. See [Package
your game](ship/package).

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
shader code that doesn't compile, usually from a Custom Slang node. The
nodes the errors come from carry a red badge.

**`No exposed parameters (add Parameter nodes).`** The graph has no
parameter nodes, so a material has nothing to override.

**`Slang errors in the game's compile`.** A running game compiled a
graph and it failed; open the graph to see the badges.

**A material draws flat grey in the game.** Its shader isn't compiled.
Open the graph in the editor once so it compiles, and check the
**Console** for `shader graph:` warnings.

## Next

- [Reference > Shader graph nodes](reference/shader-nodes): every node,
  its pins and settings.
- [Walkthrough: a glowing portal material](walkthrough/glow): the portal
  material built from scratch.
- [Sky, time of day and grading](look/sky), which lights your materials.
- [Sculpt and paint terrain](worlds/terrain) and
  [Scatter foliage](worlds/foliage), for layers and types that take a
  material.
- [Reference > Formats](reference/formats#kmat): the `.kgraph` and
  `.kmat` files.
