---
title: Shader graph nodes
summary: Every node of the shader graph editor's Add node menu, with its inputs, outputs, settings and what it does.
---

This page lists every node you can add to a shader graph, in the order
and under the categories the **Add node** menu shows them (press
**Space** or right-click on the **Graph** canvas). How to build and use
a graph is in [Shader-graph materials](look/shader-graphs).

## How to read this page {#reading}

- **Inputs** are the pins on a node's left, **outputs** the pins on its
  right. An input you leave unconnected uses the value the **Inspector**
  shows for it when the node is selected; the default is listed here.
- **Settings** are the node's other fields in the Inspector. They can't
  be connected.
- Some unconnected inputs take a value from the surface instead of a
  number: *the mesh's UV* (first UV set), *the world position*, *the world
  normal*, *the view direction* (from the surface to the camera) or *the
  tangent-space view direction*. Those are written in italics.
- A few nodes work only on the pixel side of a shader (marked
  **Pixel only**). Their result can't feed the output's `vertex_offset`;
  the graph reports `'NAME' is only available in the fragment stage`.

### Pin types {#types}

Pins are coloured by type, and so are the links that leave them.

| Type | Colour | What it carries |
| --- | --- | --- |
| `float` | light blue | One number. |
| `vec2` | green | Two numbers (a UV, a 2D offset). |
| `vec3` | yellow | Three numbers (a position, a direction, an RGB colour). |
| `vec4` | pink | Four numbers. |
| `color` | orange | An RGBA colour. The same data as `vec4`: the two connect freely. |
| `bool` | red | True or false. |
| `vector` | grey | Any of `float` to `vec4`: the node takes the size of what you connect (the widest of its inputs). Most maths nodes use it. |
| `mat3`, `mat4` | lavender, blue | A 3x3 or 4x4 matrix. |
| `texture2D` | purple | A texture, from a **Texture Parameter**. |
| `sampler` | teal | How a texture is filtered and wrapped, from **Sampler State**. |

Linking a `float`, `vec2`, `vec3`, `vec4`, `color` or `bool` output to an
input of another of these types inserts a conversion for you: a float
fills every channel, a shorter vector is padded (`vec3` to `vec4` with
alpha 1), a longer one is cut, and a bool becomes 0 or 1. Matrices,
textures and samplers only connect to their own type; anything else
shows `Cannot connect: incompatible types`.

## Subgraph {#subgraph}

These three nodes come with every graph type.

| Node | Inputs | Outputs | Settings | What it does |
| --- | --- | --- | --- | --- |
| **Input** | | one pin, named by **Name** | **Name**, **Type** | Inside a subgraph: one of its inputs. The subgraph node shows a pin of this name and type. Outside a subgraph it does nothing. |
| **Output** | one pin, named by **Name** | | **Name**, **Type** | Inside a subgraph: one of its outputs. |
| **Subgraph** | the subgraph's Inputs | the subgraph's Outputs | **Subgraph** | Uses a subgraph of this graph. Place one from **Subgraphs of this graph** at the bottom of the menu (or by collapsing nodes, **Ctrl+G**) rather than from here: a Subgraph node added from the menu names no subgraph and reports `missing subgraph`. |

**Type** is a pin type name from the table above (`float`, `vec3`,
`color` ...). A subgraph's ports need a name and a fixed type: `vector`
isn't one.

## Input {#input}

Values from the mesh, the camera and the clock.

| Node | Inputs | Outputs | Settings | What it does |
| --- | --- | --- | --- | --- |
| **UV** | | `uv` vec2 | **Set** 0 or 1 (default 0) | The mesh's texture coordinates: the first UV set, or the second (a glTF's `TEXCOORD_1`; meshes without one give 0). |
| **Position** | | `position` vec3 | **Space** (default `world`) | The surface's position. `object`: in the mesh's own space; `world`: in the world; `camera`: in the world, relative to the camera's position; `view`: in the camera's space. |
| **Normal** | | `normal` vec3 | **Space** (default `world`) | The surface's normal, in object, world or view space (`camera` gives the world normal). |
| **Tangent** | | `tangent` vec3, `bitangent` vec3 | **Space** (default `world`) | The surface's tangent and bitangent (along the UV's U and V), in world or view space (`object` and `camera` give world). |
| **View Direction** | | `dir` vec3 | **Space** (default `world`) | The direction from the surface to the camera, normalised, in world or view space. |
| **Vertex Color** | | `color` color | | The mesh's vertex colour (a glTF's `COLOR_0`; white without one). |
| **Time** | | `time`, `sin`, `cos`, `frame` float | | Seconds since the game started, its sine and cosine, and the frame number. In the editor it runs all the time, so previews animate. |
| **Screen Position** | | `uv` vec2, `pixel` vec2, `depth` float | | **Pixel only.** Where the pixel is on screen: 0 to 1 across the view, in pixels, and its depth. |
| **Camera** | | `position` vec3, `forward` vec3 | | The camera's position in the world and the direction it looks. |
| **Is Front Face** | | `front` bool | | **Pixel only.** True on the side of a triangle facing the camera. With **double_sided** on the output, use it to give the back a different look. |

## Constant {#constant}

Fixed values, set in the Inspector.

| Node | Outputs | Settings | What it does |
| --- | --- | --- | --- |
| **Float** | `out` float | **Value** (0) | A number. |
| **Vector 2** | `out` vec2 | **Value** (0, 0) | Two numbers. |
| **Vector 3** | `out` vec3 | **Value** (0, 0, 0) | Three numbers. |
| **Vector 4** | `out` vec4 | **Value** (0, 0, 0, 0) | Four numbers. |
| **Color** | `out` color | **Value** (white) | A colour, with a colour picker. |
| **Boolean** | `out` bool | **Value** (off) | True or false. |
| **Pi** | `out` float | | 3.14159... |

## Parameter {#parameter}

The values a material can change. Each one appears in the **Shader
Graph** panel's **Parameters** section (the graph's default) and in the
**Material** panel (a material's override). Two parameter nodes with the
same **Name** are one parameter: use it in as many places as you like.
They must be the same kind, or the graph reports `parameter 'NAME' is
used with two types`.

Every parameter has a **Name** (the name materials use; an empty one
reports `parameter has no name`) and a **Group** (the heading it is
listed under; empty means **Parameters**).

| Node | Outputs | Other settings | What it does |
| --- | --- | --- | --- |
| **Float Parameter** | `out` float | **Value** (0), **Min** (0), **Max** (1) | A number. Min and Max are the slider's range in the panels. Default name `value`. |
| **Vector Parameter** | `out` vec4 | **Value** (0, 0, 0, 0) | Four numbers. Default name `vector`. |
| **Color Parameter** | `out` color | **Value** (white) | A colour. Default name `color`. |
| **Boolean Parameter** | `out` bool | **Value** (off) | A check box. Default name `toggle`. |
| **Texture Parameter** | `out` texture2D | **Texture**, **Fallback** (`white`), **Linear** (off) | An image asset. **Fallback** is what samples give while no image is set: `white`, `black`, `grey` or `normal` (a flat normal map). Tick **Linear** for data (normal, roughness, height maps) rather than colours. Default name `texture`. |

## Math {#math}

The arithmetic nodes take `vector` inputs: connect floats, vectors or
colours, and the output has the size of the widest input. A float
combined with a vector applies to every channel.

| Node | Inputs (default) | Output | What it does |
| --- | --- | --- | --- |
| **Add** | `a` (0), `b` (0) | `out` | a + b |
| **Subtract** | `a` (0), `b` (0) | `out` | a - b |
| **Multiply** | `a` (1), `b` (1) | `out` | a × b, channel by channel. |
| **Divide** | `a` (1), `b` (1) | `out` | a ÷ b |
| **Minimum** | `a` (0), `b` (0) | `out` | The smaller of a and b, per channel. |
| **Maximum** | `a` (0), `b` (0) | `out` | The larger of a and b, per channel. |
| **Power** | `a` (1), `b` (2) | `out` | a to the power b. |
| **Modulo** | `a` (0), `b` (1) | `out` | The remainder of a ÷ b (keeps a's sign). |
| **Step** | `a` (0.5), `b` (0) | `out` | 1 where b ≥ a, else 0: a is the edge. |
| **Arctangent 2** | `a` (0), `b` (1) | `out` | The angle of the point (b, a), in radians (−π to π). |
| **Negate** | `in` (0) | `out` | −in |
| **Absolute** | `in` (0) | `out` | in without its sign. |
| **Sign** | `in` (0) | `out` | −1, 0 or 1. |
| **Floor** | `in` (0) | `out` | Rounds down. |
| **Ceiling** | `in` (0) | `out` | Rounds up. |
| **Round** | `in` (0) | `out` | Rounds to the nearest whole number. |
| **Fraction** | `in` (0) | `out` | The part after the decimal point (in − floor(in)): repeats 0 to 1, for tiling. |
| **Saturate** | `in` (0) | `out` | Clamps to 0 to 1. |
| **One Minus** | `in` (0) | `out` | 1 − in: inverts a mask. |
| **Reciprocal** | `in` (1) | `out` | 1 ÷ in |
| **Square Root** | `in` (1) | `out` | √in |
| **Reciprocal Square Root** | `in` (1) | `out` | 1 ÷ √in |
| **Exponential** | `in` (0) | `out` | e to the power in. |
| **Exponential 2** | `in` (0) | `out` | 2 to the power in. |
| **Logarithm** | `in` (1) | `out` | Natural logarithm. |
| **Logarithm 2** | `in` (1) | `out` | Base-2 logarithm. |
| **Sine**, **Cosine**, **Tangent** | `in` (0) | `out` | Of an angle in radians. |
| **Arcsine**, **Arccosine**, **Arctangent** | `in` (0) | `out` | The angle, in radians. |
| **Lerp** | `a` (0), `b` (1), `t` (0.5) | `out` | Blends from a (t = 0) to b (t = 1). |
| **Inverse Lerp** | `a` (0), `b` (1), `x` (0.5) | `out` | Where x lies between a and b: 0 at a, 1 at b. |
| **Clamp** | `in` (0), `min` (0), `max` (1) | `out` | Keeps in between min and max. |
| **Smoothstep** | `edge0` (0), `edge1` (1), `in` (0.5) | `out` | 0 below edge0, 1 above edge1, a smooth S-curve between: soft masks. |
| **Remap** | `in` (0.5), `in_min` (0), `in_max` (1), `out_min` (0), `out_max` (1) | `out` | Maps in from the range in_min to in_max onto out_min to out_max. |
| **Dot Product** | `a`, `b` (0, 0, 1) | `out` float | a · b: how much two directions agree (1 the same, 0 at right angles, −1 opposite, for unit vectors). |
| **Cross Product** | `a` vec3 (1, 0, 0), `b` vec3 (0, 1, 0) | `out` vec3 | The direction at right angles to both. |
| **Normalize** | `in` (0, 0, 1) | `out` | The same direction, length 1. |
| **Length** | `in` (0) | `out` float | The vector's length. |
| **Distance** | `a` (0), `b` (0) | `out` float | The distance between two points. |
| **Reflect** | `in` vec3 (0, −1, 0), `normal` vec3 (0, 1, 0) | `out` vec3 | A direction bounced off a surface with this normal. |
| **Refract** | `in` vec3 (0, −1, 0), `normal` vec3 (0, 1, 0), `eta` float (0.75) | `out` vec3 | A direction bent through a surface; eta is the ratio of refractive indices. |
| **Swizzle** | `in` vec4 (0) | `out` | Picks and reorders channels by its **Mask** setting (default `xyz`): one to four of `x y z w` or `r g b a`, so `x` gives a float, `zyx` a reversed vec3, `rrr` a grey. Another mask reports `swizzle mask '...' is not 1-4 of xyzw / rgba`. |
| **Split** | `in` vec4 (0) | `x`, `y`, `z`, `w` float, `xy` vec2, `xyz` vec3 | Takes a vector apart. |
| **Combine** | `x`, `y`, `z` (0), `w` (1) float | `xyzw` vec4, `xyz` vec3, `xy` vec2 | Builds a vector from numbers. |
| **DDX**, **DDY** | `in` (0) | `out` | **Pixel only.** How much in changes to the next pixel across or down the screen. |
| **Fwidth** | `in` (0) | `out` | **Pixel only.** \|DDX\| + \|DDY\|: the change over one pixel, for edges that stay sharp at any distance. |

## Matrix {#matrix}

Matrix inputs have no default: connect them, or the graph reports
`input 'NAME' is not connected`.

| Node | Inputs | Output | Settings | What it does |
| --- | --- | --- | --- | --- |
| **Matrix x Vector 4** | `m` mat4, `v` vec4 (0, 0, 0, 1) | `out` vec4 | | m × v |
| **Matrix x Vector 3** | `m` mat3, `v` vec3 (0) | `out` vec3 | | m × v: rotates a direction. |
| **Matrix Multiply** | `a`, `b` mat4 | `out` mat4 | | a × b |
| **Transpose** | `m` mat4 | `out` mat4 | | Rows become columns. |
| **Transpose 3x3** | `m` mat3 | `out` mat3 | | Rows become columns (the inverse of a rotation). |
| **Matrix 4x4 (rows)** | `r0` to `r3` vec4 (identity) | `out` mat4 | | A matrix from four rows. |
| **Matrix 3x3 (rows)** | `r0` to `r2` vec3 (identity) | `out` mat3 | | A matrix from three rows. |
| **Rotation (axis, angle)** | `axis` vec3 (0, 1, 0), `angle` float (0) | `out` mat3 | | A rotation by angle radians about axis. |
| **World to View** | `in` vec3 (*the world position*) | `out` vec3 | **Point** (on) | Into the camera's space: a point (Point on) or a direction (off). |
| **View to World** | `in` vec3 (0, 0, −1) | `out` vec3 | **Point** (off) | From the camera's space into the world: a direction (Point off) or a point. |

## Texture {#texture}

The **texture** input takes a **Texture Parameter**. Left unconnected, a
sample gives the fallback colour (white). The **sampler** input takes a
**Sampler State**; unconnected, textures are filtered linearly and
repeat.

| Node | Inputs (default) | Outputs | Settings | What it does |
| --- | --- | --- | --- | --- |
| **Sample Texture 2D** | `texture`, `uv` (*the mesh's UV*), `sampler` | `rgba` color, `rgb` vec3, `r`, `g`, `b`, `a` float | | Reads the texture at uv. On the vertex side (feeding the vertex offset) it reads the full-size image. |
| **Sample Texture 2D LOD** | `texture`, `uv` (*the mesh's UV*), `sampler`, `lod` float (0) | as above | | Reads one mip level: 0 is full size, each step halves it. Use it for blurry reads, or on the vertex side. |
| **Triplanar** | `texture`, `position` (*the world position*), `normal` (*the world normal*), `sampler`, `tiling` float (1), `sharpness` float (4) | `rgba` color, `rgb` vec3, `r`, `a` float | | Projects the texture from the three axes and blends by the normal: rocks, cliffs and terrain with no UVs and no stretching. tiling repeats per metre; higher sharpness gives harder blends between the sides. |
| **Sampler State** | | `sampler` | **Filter** (`linear`), **Wrap** (`repeat`) | How textures are read: `linear` (smooth) or `point` (pixel art), and `repeat`, `clamp` or `mirror` outside 0 to 1. |
| **Normal Unpack** | `texel` color (0.5, 0.5, 1, 1), `strength` float (1) | `normal` vec3 | | Turns a normal map's colour into a tangent-space normal for the output's `normal`. strength scales the bumps (0 flat). |
| **Normal Blend** | `a`, `b` vec3 (0, 0, 1) | `normal` vec3 | | Layers two tangent-space normals (a detail map over a base map). |
| **Parallax Offset** | `height` float (0.5), `amplitude` float (0.05), `uv` (*the mesh's UV*), `view_ts` (*the tangent-space view direction*) | `uv` vec2 | | **Pixel only.** Shifts uv by a height map so the surface looks deeper. Feed it a height texture's `r`, and its uv into your other samples. |

## Procedural {#procedural}

Noise and patterns made in the shader, with no texture. Outputs are
roughly 0 to 1.

| Node | Inputs (default) | Output | Settings | What it does |
| --- | --- | --- | --- | --- |
| **Value Noise** | `uv` (*the mesh's UV*), `scale` (8) | `out` float | | Blocky noise smoothed between random values on a grid. |
| **Value Noise 3D** | `position` (*the world position*), `scale` (1) | `out` float | | The same in 3D: it sticks to the world, not to the UVs. |
| **Gradient Noise** | `uv` (*the mesh's UV*), `scale` (8) | `out` float | | Smooth, natural noise (Perlin-style). |
| **Gradient Noise 3D** | `position` (*the world position*), `scale` (1) | `out` float | | The same in 3D. |
| **Voronoi** | `uv` (*the mesh's UV*), `scale` (6), `jitter` (1) | `distance`, `cell`, `edge` float | | Cells: distance to the nearest cell centre, a random value per cell (to colour cells differently), and a value that is 0 on the borders between cells (cracks, scales, stones). jitter 0 lines the cells up in a grid. |
| **Fractal Noise** | `uv` (*the mesh's UV*), `scale` (4), `lacunarity` (2), `gain` (0.5) | `out` float | **Octaves** 1 to 8 (4) | Layers of gradient noise, each finer (lacunarity) and fainter (gain): clouds, dirt, terrain. |
| **Fractal Noise 3D** | `position` (*the world position*), `scale` (1), `lacunarity` (2), `gain` (0.5) | `out` float | **Octaves** 1 to 8 (4) | The same in 3D. |
| **Checkerboard** | `uv` (*the mesh's UV*), `frequency` vec2 (8, 8), `color_a` (dark grey), `color_b` (light grey) | `out` color | | A checkerboard, frequency squares across each UV unit. |
| **Gradient Ramp** | `t` float (0.5), `color0` (black), `color1` (grey), `color2` (white), `color3` (white) | `out` color | **Pos0** (0), **Pos1** (0.5), **Pos2** (1), **Pos3** (1), each 0 to 1 | Maps t onto four colour stops at the positions given (keep them in order). |

## Utility {#utility}

| Node | Inputs (default) | Output | Settings | What it does |
| --- | --- | --- | --- | --- |
| **Fresnel** | `normal` (*the world normal*), `view_dir` (*the view direction*), `power` (5) | `out` float | | 0 where the surface faces the camera, rising to 1 at its silhouette. A higher power gives a thinner edge. |
| **Rim** | `normal` (*the world normal*), `view_dir` (*the view direction*), `width` (0.3), `softness` (0.1) | `out` float | | A rim mask with a set width and a soft edge: cartoon rim light. |
| **Hue / Saturation** | `color` (white), `hue` (0), `saturation` (1), `value` (1) | `out` color | | Turns the hue (1 is a full turn round the colour wheel) and scales saturation and brightness. Alpha passes through. |
| **Contrast** | `color` (white), `contrast` (1) | `out` color | | Pushes colours away from mid-grey (above 1) or towards it (below 1). |
| **Blend** | `base` (grey), `blend` (white), `opacity` (1) | `out` color | **Mode** (`mix`) | Layers blend over base like a paint program's layer modes: `mix`, `multiply`, `screen`, `overlay`, `add`, `subtract`, `soft_light`, `lighten`, `darken`, `difference`. opacity fades the layer. |
| **Posterize** | `in` vector (0.5), `steps` (4) | `out` | | Cuts values into steps bands: flat, poster-like shading. |
| **Dither** | | `threshold` float | | **Pixel only.** A 4x4 ordered-dither pattern, 0 to 1 by pixel. Compare it with a value to fade things in a pattern. |
| **Luminance** | `color` (white) | `out` float | | How bright a colour looks, as grey. |
| **RGB to HSV** | `rgb` vec3 (white) | `hsv` vec3 | | Hue, saturation, value, each 0 to 1. |
| **HSV to RGB** | `hsv` vec3 (0, 0, 1) | `rgb` vec3 | | Back to RGB. |
| **Branch** | `condition` bool (off), `true` (1), `false` (0) | `out` | | true where the condition holds, else false. |
| **Compare** | `a` float (0), `b` float (0) | `out` bool | **Op** (`less`) | a against b: `less`, `less_equal`, `greater`, `greater_equal`, `equal` or `not_equal`. |
| **And**, **Or** | `a`, `b` bool (off) | `out` bool | | Both, or either. |
| **Not** | `in` bool (off) | `out` bool | | The opposite. |
| **Reroute** | `in` | `out` | | A dot that passes its input on, to tidy long links. Double-click a link to put one on it. It shows at the end of the menu, under a second **Utility** heading. |

## Output {#output}

The node that says how the surface is lit. A graph needs exactly one,
in the main graph (not in a subgraph). Every output has these settings:

| Setting | Values (default) | What it does |
| --- | --- | --- |
| **Blend** | `opaque` (default), `masked`, `transparent` | `masked` cuts out pixels whose alpha is below `alpha_cutoff` (leaves, fences); `transparent` blends with what is behind (glass, water, glows). |
| **Double Sided** | off | Draws both sides of each triangle. |
| **Offset Space** | `object` (default), `world` | The space `vertex_offset` is in. |
| **Alpha Dither** | off | With `masked`: the cut-off edge is dithered per pixel and frame, and temporal anti-aliasing smooths it into a soft edge (hair, fur, foliage). Without temporal anti-aliasing the edge stays hard. |

**PBR Output** and **Toon Output** also have **Normal Space**: `tangent`
(the default, what a normal map gives) or `world`.

| Node | Inputs (default) | What it is |
| --- | --- | --- |
| **PBR Output** | `base_color` (light grey), `metallic` (0), `roughness` (0.5), `normal` (0, 0, 1), `emissive` (black), `occlusion` (1), `alpha` (1), `alpha_cutoff` (0.5), `vertex_offset` (0, 0, 0) | The usual metallic-roughness surface, lit by the sky, the sun and the scene's lights. `emissive` glows (values above 1 are brighter). |
| **Toon Output** | `base_color` (light grey), `roughness` (0.7), `normal` (0, 0, 1), `emissive` (black), `wrap` (0.3), `bands` (3), `ramp` texture, `alpha` (1), `alpha_cutoff` (0.5), `vertex_offset` (0, 0, 0) | Stylised shading in steps, like the characters' skin: `bands` light levels, `wrap` how far light reaches round the dark side, and an optional `ramp` texture that turns the light level (dark at its left edge, lit at its right) into a colour. Its **Ramp Filter** setting (`linear` or `point`) sets how the ramp is read. |
| **Unlit Output** | `color` (white), `alpha` (1), `alpha_cutoff` (0.5), `vertex_offset` (0, 0, 0) | Just a colour, with no lighting: UI-like glows, skies, holograms. |

`vertex_offset` moves each vertex before the surface is drawn: waves,
wind, a pulsing shape. On terrain, the part of the offset that doesn't
change over time also moves the terrain's collision and foliage, so the
player walks on what they see.

## Custom {#custom}

| Node | Inputs | Outputs | Settings | What it does |
| --- | --- | --- | --- | --- |
| **Custom Slang** | as declared in **Inputs** | as declared in **Outputs** | **Inputs** (`float3 a, float b`), **Outputs** (`float3 out`), **Code** (`out = a * b;`) | A few lines of Slang shader code for what the nodes can't do. Each declaration is a type and a name, separated by commas: `float`, `float2`, `float3`, `float4` (or `vec2` to `vec4`), `color`, `bool`, `float3x3` (`mat3`), `float4x4` (`mat4`), `texture2D` or `sampler`; up to 16 of each. The code assigns every output. The pins change as you edit the declarations. |

Mistakes show on the node: `inputs: unknown type 'X'`, `'X' is not a
valid name`, `'X' is declared twice`, `a custom node without outputs
does nothing`, and Slang's own errors point at the line inside the node's
code.

## Errors on nodes {#errors}

A node with a problem gets a red badge with the number of errors; hover
it to read the first. The **Graph** panel's toolbar counts them, and
the **Shader Graph** panel lists them all as `node N: message`.

| Message | What to do |
| --- | --- |
| `the graph needs an output node (PBR, Toon or Unlit)` | Add one of the three output nodes. |
| `the graph needs exactly one output node (PBR, Toon or Unlit)`, `a second output node (only one is used)` | Delete the extra output node. |
| `output nodes belong to the main graph, not a subgraph` | Move the output node out of the subgraph. |
| `an output node has no outputs to connect` | You dragged from an output node: links start at a node's right-hand pins. |
| `input 'NAME' is not connected` | A matrix input needs a link. |
| `input 'NAME' can't take a TYPE`, `input 'NAME' expects TYPE, got TYPE` | The link carries a type the input can't use (a texture into a float). Put the right node between them (a **Sample Texture 2D**). |
| `parameter 'NAME' is used with two types`, `parameter has no name` | Give the parameter nodes distinct names, or a name. |
| `'NAME' is only available in the fragment stage (it feeds the vertex offset)`, `the tangent-space view direction needs the fragment stage` | A **Pixel only** node feeds `vertex_offset`: take it out of that chain. |
| `node is part of a cycle` | A link loops back into the node it came from. Remove one link. |
| `missing subgraph N`, `subgraph N: port 'NAME' needs a name and a fixed type`, `subgraph N instantiates itself`, `subgraphs nest too deeply` | Fix the subgraph: give its Input and Output nodes names and types, and don't place a subgraph inside itself. |
| `unknown node type 'NAME'` | The file names a node this version doesn't have (hand-edited, or from a newer version). Delete the node. |
| `Slang (generated line N): ...` | The generated shader didn't compile, often from a Custom Slang node. The viewport keeps the last shader that worked. |

## Next

- [Shader-graph materials](look/shader-graphs): build a graph, preview
  it and put it on meshes.
- [Reference > File formats](reference/formats#kgraph): the `.kgraph`
  and `.kmat` files.
