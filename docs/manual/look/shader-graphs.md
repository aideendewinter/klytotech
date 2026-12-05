---
title: Shader-graph materials
summary: Build a material from nodes in the Shader Graph panel, watch it compile live in the viewport, and put it on meshes, tiles, terrain, foliage and characters.
time: 40 minutes
needs: The example project, built; slangc from the build (set up in the first step)
---

A shader graph is a material drawn as nodes: inputs such as UVs, time and
position flow through maths, noise and texture nodes into one output node
that says how the surface is lit. The engine turns the graph into a Slang
module, compiles it with `slangc` to SPIR-V, and the renderer draws every
mesh that uses one of the graph's materials with it.

In this guide you will open the example's glowing portal material
(`materials/portal_glow.kgraph`), change it and watch the portal frames
update while you edit, then build a small material of your own, give it a
`.kmat` material file and drop it onto a mesh. The last sections cover the
file formats, every place a material can go, and how compiled shaders
reach a shipped game.

:::shot shader-graph
The Shader Graph and Graph panels on materials/portal_glow.kgraph, each node showing a small preview of its output
caption: The portal's material in the editor. Each node carries a swatch of its own output.
:::

## Two panels, two files

Shader graphs are edited with two panels working together:

- **Shader Graph** lists the project's shader graphs (every `.kgraph` of
  type `shader` under `assets/`), compiles the open one, shows a material
  preview, its exposed parameters and the materials made from it.
- **Graph** is the general node editor. It shows whichever graph is open
  (shader graphs, animation graphs, or a graph type an extension adds).

And two kinds of file:

| File | What it holds |
| --- | --- |
| `.kgraph` (`graph type="shader"`) | The nodes and links: the shader itself, with default values for its parameters |
| `.kmat` | A material: the GUID of one shader graph plus overrides of its parameters by name |

Meshes never point at a graph directly; they point at a `.kmat`. Many
materials can share one graph (a red and a blue variant of the same
glow), and a graph edit updates all of them.

## Before you start: slangc {#slangc}

The editor generates Slang code from the graph on every edit, but it needs
`slangc` to compile it. `zig build` downloads Slang's prebuilt release
into `zig-pkg/` for its own shaders; the editor looks for `$KLY_SLANGC`
first and then for `slangc` on `PATH`, so point `KLY_SLANGC` at the copy
the build fetched before you start the editor.

```sh
export KLY_SLANGC="$(find "$PWD/zig-pkg" -path '*/bin/slangc' -type f | head -n 1)"
"$KLY_SLANGC" -v      # prints Slang's version
zig-out/bin/klyto-editor --project examples/jac
```

```powershell
$env:KLY_SLANGC = (Get-ChildItem zig-pkg -Recurse -Filter slangc.exe | Select-Object -First 1).FullName
zig-out\bin\klyto-editor.exe --project examples\jac
```

Without it the editor still opens and draws the example's materials (their
compiled SPIR-V is committed with the project, see
[How compiled shaders ship](#how-compiled-shaders-ship)), but edits stop at
code generation and the Shader Graph panel says
`Generated (slangc not found: set KLY_SLANGC to compile)`.

## Change the portal's glow

:::steps
### Open the Shader Graph panel
Choose **View > Shader Graph**. The panel opens docked with the others.
Under the heading **Shader graphs** it lists
`materials/pond_water.kgraph` and `materials/portal_glow.kgraph`, each with
an **Edit** button. Below them it reads
`Open a shader graph to compile and preview it.`

### Open portal_glow.kgraph
Click **Edit** next to `materials/portal_glow.kgraph`. The Graph panel
opens on the graph (its toolbar reads `shader graph` and `valid`), and the
Shader Graph panel grows four sections: the **Compile** button with the
**Live** check box, **Preview**, **Parameters** and **Materials**. After a
moment the status under **Compile** reads
`Compiled in N ms: 2 parameter(s)`.

### Read the graph
Pan with the middle mouse button and zoom with the wheel. From left to
right:
- **Color Parameter** `glow` and **Float Parameter** `pulse_rate`: the
  material's exposed values.
- **Time** feeds a **Subgraph** node (the `pulse` subgraph: a sine of time
  times rate, remapped to 0.4-1) and a **Custom Slang** node that draws
  bright bands climbing the frame from the object-space **Position**.
- Two **Multiply** nodes combine glow colour, pulse and bands, and the
  result goes into the **emissive** input of the **PBR Output**.

Every node shows a small swatch of its output. The Time-driven ones animate.

### Look at the preview
Under **Preview**, a sphere turns slowly with the compiled material on it.
Pick **Cube** or **Plane** to change the shape, or **Model** and choose any
model asset of the project from the list that appears. Tick
**Node previews on this mesh** to draw the nodes' swatches on that shape
instead of flat squares.

### Change the glow colour
Under **Parameters**, the colour swatch `glow` and the slider `pulse_rate`
(0 to 10, from the parameter's range) are the graph's exposed values. Drag
`pulse_rate` to 6. With **Live** ticked (the default) the graph regenerates
at once and recompiles on a background thread; the status shows
`Compiling...` and then the new time. The preview pulses faster.

### See it in the viewport
Look at the portal frame in the Entrance Hall in the Viewport (the
`portal_to_meadow` entity; select it in the Outliner and press **F** to
frame it). It pulses at the new rate too: every mesh whose material uses
this graph is redrawn with the newly compiled shader, without saving.

### Undo the change
With the Graph panel focused, press **Ctrl+Z**. Graph edits, including
parameter edits made in the Shader Graph panel, are steps of the graph's
own undo stack. The rate returns to 2.
:::

**What just happened.** Each frame the panel hashes the open graph's text.
When it changes, the module is regenerated on the main thread (that is
quick and gives the parameter list and any errors at once) and a `slangc`
compile is queued on a background thread. A finished compile is pushed
into the viewport's renderer under the graph's GUID, so the pipelines of
every material of that graph are swapped. Nothing is written to disk until
you save.

:::note
**The game sees saved files.** The viewport shows unsaved graph edits; a
running game (Play, or `klyto-player`) cooks the `.kgraph` on disk. Save
with **File > Save** (Ctrl+S) to write it.
:::

## Build your own material

Next, a material for one of the Entrance Hall's meshes: a base colour that
brightens towards the silhouette (a Fresnel rim), with the rim's colour as
a parameter.

:::steps
### Create the graph
In the Shader Graph panel, click **New**. The editor writes
`assets/materials/shader_1.kgraph` (the first free number) with a **PBR
Output** and a **Color Parameter** named `base_color` wired to its
`base_color` input, and opens it. The status reads
`Compiled in N ms: 1 parameter(s)` once `slangc` has run.

### Add a Fresnel node
Move the mouse to an empty part of the Graph canvas and press **Space** (or
right-click). A search box with the hint **Add node** appears, listing the
nodes by category. Type `fres` and choose **Fresnel** (category Utility).
The node appears where the mouse was.

### Add a parameter for the rim colour
Press **Space** again and choose **Color Parameter**. With the new node
selected, the **Inspector** shows its properties: set `name` to
`rim_color`, `group` to `Rim`, and its `value` to a warm orange.

### Multiply them
Add a **Multiply** node (category Math). Drag from the **Fresnel** node's
output pin to the Multiply's `a` input, and from the `rim_color`
parameter's `out` pin to `b`. Pins are coloured by type; connecting a
float to a colour inserts a conversion for you (a float is splatted to all
channels).

### Wire the emissive input
Drag from the Multiply's `out` pin to the **PBR Output**'s `emissive`
input. The node swatches update, and so does the material preview: an
orange rim around the sphere.

### Tune the Fresnel
Select the Fresnel node and, in the Inspector, raise `power` (the example's
water uses 3). Unconnected inputs take the value of the node property of
the same name, which is what the Inspector edits. A higher power makes a
thinner rim.

### Check the parameters
The Shader Graph panel's **Parameters** section now has two groups:
**Parameters** with `base_color` and **Rim** with `rim_color`. Each edit
here is one undo step and changes the parameter's default in the graph.

### Save
Press **Ctrl+S**. The graph is written to
`assets/materials/shader_1.kgraph` and the asset database rescans, so the
graph is cooked for the game.
:::

## Make a material and assign it

A graph is not used directly: a `.kmat` names it and may override its
parameters.

:::steps
### Create the material file
With your graph open, click **New material** under **Materials** in the
Shader Graph panel. The editor writes `assets/materials/shader_1.kmat`
(named after the graph), lists it under **Materials**, and shows the toast
`Created materials/shader_1.kmat: drag it onto a mesh in the viewport`.

### Find it in the Assets panel
Open **View > Assets**. The new material shows with a thumbnail drawn with
its shader.

### Drag it onto a mesh
Drag the material from the Assets panel and drop it on a mesh in the
Viewport, for example one of the hall's crates. While dragging, the
tooltip reads `Drop on a mesh in the viewport to give it this material`.
The mesh under the cursor gets the material and becomes the selection.

### Check the Inspector
The Inspector shows the entity's **KlyStaticMesh** with its `material`
field set to `materials/shader_1.kmat`. The field is a picker of the
project's `.kmat` files: choose another material there, or clear it to go
back to the model's own materials. Both the drop and the picker are
undoable (**Edit > Undo**).

### Save the zone and play
Press **Ctrl+S** to save the zone, then **Play > Play** (F5). The game
draws the crate with your material.
:::

:::shot look-shader-inspector-material
The Inspector with the portal frame selected, its KlyStaticMesh material field set to materials/portal_glow.kmat
caption: A mesh entity's material is a field of its KlyStaticMesh.
:::

**What just happened.** `KlyStaticMesh.material` is an asset reference to
the `.kmat`. When the zone is cooked, the mesh instance is batched with
the graph's pipeline flags (blend mode, double-sidedness) and the
material's parameter block becomes a buffer the zone owns; the graph's
SPIR-V is registered with the renderer under the graph's GUID. The model's
own glTF materials are ignored for that entity: the `.kmat` draws every
submesh of it.

## The files

### .kgraph

Graphs are KDL text, so they diff and merge like code. This is the
example's portal material (from `examples/jac/assets/materials/portal_glow.kgraph`):

```kdl
graph type="shader" version=1 next-id=31 {
    node 13 "output.pbr" x=900 y=0 {
        props roughness=0.8 {
            base_color 0.16 0.15 0.2 1.0
        }
    }
    node 14 "param.color" x=0 y=0 {
        props name="glow" {
            value 0.5 0.9 3.0 1.0
        }
    }
    node 15 "param.float" x=0 y=300 {
        props name="pulse_rate" value=2.0 max=10.0
    }
    node 16 "input.time" x=0 y=200
    node 17 "graph.subgraph" x=200 y=220 {
        props subgraph=1
    }
    node 20 "custom.slang" x=200 y=400 {
        props inputs="float3 pos, float t" outputs="float bands" code="// bright bands climbing the frame (object-space height, metres)\nfloat f = frac(pos.y * 1.2 - t * 0.5);\nbands = smoothstep(0.0, 0.15, f) * (1.0 - smoothstep(0.4, 0.7, f));"
    }
    node 21 "input.position" x=0 y=420 {
        props space="object"
    }
    node 24 "math.multiply" x=450 y=300
    node 27 "math.multiply" x=650 y=100
    link 18 from=16 out="time" to=17 in="t"
    link 19 from=15 out="out" to=17 in="rate"
    link 22 from=21 out="position" to=20 in="pos"
    link 23 from=16 out="time" to=20 in="t"
    link 25 from=17 out="value" to=24 in="a"
    link 26 from=20 out="bands" to=24 in="b"
    link 28 from=14 out="out" to=27 in="a"
    link 29 from=24 out="out" to=27 in="b"
    link 30 from=27 out="out" to=13 in="emissive"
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
}
```

`node ID "TYPE"` places a node; `props` holds its properties and the
defaults of unconnected inputs (vectors as child nodes with four numbers);
`link` connects an output pin to an input pin by name. A `subgraph` block
is a reusable function whose `graph.input` and `graph.output` nodes become
the pins of a **Subgraph** node that names it (`props subgraph=1`).

### .kmat

```kdl
material version=1 shader=18181638775040567505 {
    param "glow" 0.6 0.95 2.6 1.0
}
```

That is `examples/jac/assets/materials/portal_glow.kmat`: the shader graph's
asset GUID (from `portal_glow.kgraph.kmeta`) and one override. `param`
takes one to four numbers (floats, vectors, colours and bools); a texture
parameter is written `texture "NAME" IMAGE_GUID` (0 = the parameter's
default). Values naming no parameter, or of the wrong kind, are ignored,
and parameters the file doesn't mention take the graph's defaults.

:::note
**Overrides are edited as text for now.** The Shader Graph panel lists a
graph's materials and creates new ones, but has no per-material override
editor: the **Parameters** section edits the graph's defaults, which every
material without an override follows. To make a variant, edit the `.kmat`
in a text editor; the asset database recooks it.
:::

## The node library

Search by title in the **Add node** box. The categories are:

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
| Subgraph | Input, Output, Subgraph |

A few rules worth knowing:

- **Exactly one output node.** **PBR Output** is metallic-roughness
  (base colour, metallic, roughness, normal, emissive, occlusion, alpha,
  alpha cutoff, vertex offset). **Toon Output** is the stylized shading
  the characters' skin uses (wrap, bands and a ramp texture). **Unlit
  Output** takes a colour. Each has a `blend` property (`opaque`,
  `masked`, `transparent`), `double_sided`, and `offset_space` (`object`
  or `world`) for the vertex offset; PBR and Toon also have
  `normal_space` (`tangent` or `world`), and a masked output can dither
  its alpha test under temporal AA (`alpha_dither`).
- **Pin types.** float, vec2, vec3, vec4, color, bool, mat3, mat4,
  texture2D, sampler, and a dynamic "vector" that takes the widest of its
  inputs, so one Multiply serves every width.
- **Parameters** are the material's exposed values: name, group, default
  and slider range (`min`, `max`). Nodes with the same name are one
  parameter, so you can use `glow` in two places. A Texture Parameter names
  a default image or a fallback (white, black, grey or a flat normal) and
  whether it is data (linear).
- **Custom Slang** declares its pins as text (`inputs="float3 pos, float
  t"`, `outputs="float bands"`) and inlines `code`. Slang errors in it are
  reported on the node, with the line inside the node's code.
- **Subgraphs.** The **Subgraph** node instantiates a subgraph the file
  already defines; double-click it (or right-click and choose **Open
  subgraph**) to edit it on its own, with a breadcrumb back to the root.
  There is no command that creates a new subgraph: add a `subgraph ID
  "name" { ... }` block to the `.kgraph` by hand, as the example's `pulse`
  is written.
- **Vertex offsets.** Parts of the vertex offset that read time or the
  camera are drawn only (animated). The rest is compiled into a small CPU
  program at cook time, so terrain physics, foliage placement and HLODs
  follow it too. A static part that needs the GPU (custom Slang, matrices,
  triplanar samples, tangents) gets a cook warning and no CPU program.

### Previews

Node swatches are computed on the CPU for nodes that don't need the GPU
(inputs, constants, parameters, maths, noise, utilities). Texture samples,
custom code, subgraph instances and derivatives are previewed on the GPU:
each gets a small preview module compiled in the background, one at a
time, cached by its hash, so only edits upstream of a node recompile its
swatch. A swatch shows floats as grey and vectors as RGB, clamped to 0-1.

## Where materials can go

| Geometry | How to assign | Where it is stored |
| --- | --- | --- |
| Static meshes | Drag onto the mesh, or the Inspector's `material` picker | `KlyStaticMesh material=GUID` in the `.kzone` |
| Skinned meshes | Inspector, **KlySkinnedMesh** `material` | `KlySkinnedMesh` in the `.kzone` |
| A glTF material | In Blender or the glTF, the material's extras: `"kly_material": "water.kmat"` | resolved when the model is imported |
| Tiles of a tileset | `material="materials/brick.kmat"` on a `tile` in the `.ktiles` | the tileset |
| Terrain layers | `material=GUID` on a `layer` of the world's `terrain` node | the `.kworld` |
| Foliage types | `material=GUID` on a `foliage` type | the `.kworld` |
| Characters | Add **KlyCharacterMaterials** to the character's entity; it has one material per region: `skin`, `eyes`, `mouth`, `teeth`, `tongue`, `hair`, `garments`, `accessories` (0 keeps the stylized default) | the `.kzone` |

The tile, terrain and foliage slots have no picker in the editor yet: edit
the text files with the editor closed (the editor writes the world and
tileset files it has loaded when it saves). A terrain layer or foliage
type takes the `.kmat`'s GUID, which is the `guid=` in its `.kmeta`
sidecar:

```sh
cat examples/jac/assets/materials/pond_water.kmat.kmeta
```

```kdl
// in the Outdoors world's terrain node
layer "mud" detail=0.3 style="dirt" material=16386356422501305671 {
    color 0.33 0.2 0.09 1.0
}
```

The layer's own colour stays as the fallback, drawn until the material's
shader is available. Foliage types drawn with a shader graph move only by
their material's vertex offset (no built-in wind) and have other limits
listed in [Known issues](reference/known-issues).

## How compiled shaders ship

`slangc` runs only in tools: the editor and asset cooks. Its output is
cached in two places, both named by a hash of the generated module, the
engine's material contract and the compiler flags, so a stale entry is
never used:

- `<project>/.klyto/shaders/` is the local cache (not committed).
- `<project>/shaders/compiled/` is the **shipped cache**. Every compile
  writes into it too, and it is read before `slangc` runs. Commit it.

A game, or a fresh checkout without `.klyto/`, cooks every graph from the
shipped cache without running `slangc`. The example commits two entries,
one per graph:

```sh
ls examples/jac/shaders/compiled
# 2ddbd179a57f33d9.spv  547fdea3f515ecb2.spv
```

If a graph's module is in neither cache when a game starts (you edited the
`.kgraph` outside the editor and never compiled it), the game cooks the
graph without SPIR-V, draws its materials with the fallback colour,
metallic and roughness taken from the output node, and compiles it in the
background if it finds `slangc`, swapping the shader in later. Without
`slangc` the fallback stays. So before you ship, open each graph in the
editor once (or play the project from it) and commit `shaders/compiled/`.
See [Package your game](ship/package).

## Troubleshooting

**`Generated (slangc not found: set KLY_SLANGC to compile)`** in the
Shader Graph panel. The editor could not run `slangc`. Set `KLY_SLANGC` as
in [Before you start](#slangc) and restart the editor. A
node badge `cannot run slangc (PATH); set KLY_SLANGC` means the same.

**`Slang errors: the last good shader stays live`.** The module generated
but `slangc` rejected it. The viewport keeps drawing the last shader that
compiled, and the nodes the errors came from carry a red badge; the panel
lists them as `node N: message`. In a Custom Slang node the message names
the line within the node's code.

**`the graph needs exactly one output node (PBR, Toon or Unlit)`.** Delete
the extra output node, or add one if there is none.

**`parameter 'NAME' is used with two types`.** Two parameter nodes share a
name but not a kind (a Float Parameter and a Color Parameter both called
`glow`). Rename one. `parameter has no name` means a parameter node's
`name` is empty.

**`input 'NAME' can't take a TYPE`.** A link that can't be converted (a
texture into a float input, say). Route it through the right node (Sample
Texture 2D for a texture).

**`swizzle mask 'MASK' is not 1-4 of xyzw / rgba`.** Fix the Swizzle
node's `mask` property.

**`No exposed parameters (add Parameter nodes).`** The graph has no
parameter nodes, so materials have nothing to override.

**`Drop materials on a mesh`** (toast). The material was dropped where no
mesh entity was under the cursor.

**`Slang errors in the game's compile`.** A running game (Play) compiled a
graph in the background and `slangc` failed; the editor badges that
graph's nodes when you open it.

**The material draws flat grey (or another plain colour) in the game.**
Its shader is not compiled yet or failed: the renderer draws fallback
factors until it is. Open the graph in the editor to compile it, check the
log for `shader graph: node N: ...` warnings from the cook, and commit
`shaders/compiled/`.

**`terrain: layer N's material ... can't be read`** and similar `terrain:`
warnings. A terrain layer's static vertex offset samples a texture the CPU
can't read (a block-compressed KTX2 image) or the material isn't cooked
yet, so physics ignores that layer's offset.

## Next

- [Walkthrough: a glowing portal material](walkthrough/glow), the same
  material built from scratch in the story's order
- [Sky, time of day and grading](look/sky), which lights your materials
- [Sculpt and paint terrain](worlds/terrain) and
  [Scatter foliage](worlds/foliage), for the layers and types a material can
  draw
- [The character creator](look/characters), for the regions of
  `KlyCharacterMaterials`
- [Editor extensions](gameplay/extensions): the Graph panel edits any graph
  type an extension registers
- [File formats](reference/formats)
