---
title: Models from Blender
summary: Model a prop in Blender at the right scale and facing, bring it into your project as a .blend or a glTF, place it, give it materials and make things collide with it.
time: 30 minutes
needs: The example project open in the editor; Blender 3.6 or newer (tested with 4.2 LTS and 4.5 LTS)
---

Klytotech reads glTF models, and it reads Blender files directly: save a
`.blend` into your project and the editor runs Blender in the background
to bring its meshes in. Drag the model onto the viewport and it stands
in your scene.

This guide is about static models: props, furniture, kit pieces. You'll
set a model up in Blender so it arrives the right size and the right way
round, bring it in, place it, give it materials and make it solid.
Rigged and animated models are in [Animated and skinned
models](look/blender-animated).

:::shot look-blender-imported
The crate model placed in the Entrance Hall and selected, the Assets panel open on the kit folder with crate.gltf selected and its details showing Type Model and Cook Cooked
caption: An imported model: its tile and details in the Assets panel, and the entity it made in the scene.
:::

The Blender guides in this section:

- **Models from Blender** (this page): static models.
- [Animated and skinned models](look/blender-animated): rigs, clips, the
  `.kanim` add-on and clips for creator characters.
- [Make a character part in Blender](look/blender-parts): horns, ears,
  tails and legs for the character creator.
- [Make clothes for characters](look/blender-clothes): modelled clothes
  for the creator's **Wear** list.
- [Script Blender for the pipeline](look/blender-scripts): generate parts
  and assets with Blender's Python, without opening Blender.

## Model for the engine {#modelling}

Blender's defaults are close to what the engine wants. Check these before
you bring a model in.

| | In Blender | Why |
| --- | --- | --- |
| **Scale** | 1 Blender unit is 1 metre (the default **Unit Scale** of 1). A door is about 2 m tall, a chair seat 0.45 m off the floor. Apply the object's scale (**Object > Apply > Scale**) so it reads 1, 1, 1. | The engine works in metres; physics, characters and the editor's grid all assume them. An unapplied scale comes across as the mesh's own size times the scale, which is confusing to fix later. |
| **Up** | Z up, as Blender has it. | The export turns Blender's +Z up into the engine's +Y up for you. |
| **Front** | Model the front of the object facing Blender's **+Y** (away from you in **Front** view). | An entity's forward in the engine is its −Z, which is Blender's +Y after the export. A prop that faces somewhere (a chair, a sign, a door) then faces where its entity faces. |
| **Origin** | Put the object's origin where it should turn and stand: the middle of its base for most props, the hinge for a door. | The origin is the entity's position. When you drop a model on the viewport, the editor stands it on the floor by its lowest point, and it turns about its origin. |
| **Transforms** | **Object > Apply > All Transforms** on each object before export. | Rotations and scales left on objects come across as node transforms inside the model, which are easy to forget about. |
| **Modifiers** | Apply them (**Ctrl+A** over each modifier) on a copy you export, or export the glTF yourself with **Apply Modifiers** ticked. | The editor's automatic `.blend` export leaves modifiers out: a Mirror or Bevel you didn't apply isn't in the model. |
| **Normals** | Shade smooth or flat as you want it to look; use **Auto Smooth** or a **Smooth by Angle** modifier (applied) for hard edges. | The engine draws the normals it gets. Meshes without normals get smooth ones. |
| **UVs** | One UV map for textures. A second UV map comes across too (shader graphs read it with a **UV** node's **Set** 1). | Tangents for normal maps are made from the first UV map. |
| **Polygons** | Any; quads and n-gons are triangulated on export. | |

Keep one object per prop: each mesh object becomes a mesh of the model,
and a placed entity draws one of them (the first; its **Static Mesh**'s
**Mesh** field picks another), without the object's own transform. Join
the pieces of a prop (**Object > Join**) into one object.

### Materials {#materials}

The engine reads Blender's **Principled BSDF** through the glTF
exporter, like any glTF importer:

| Principled BSDF | In Klytotech |
| --- | --- |
| **Base Color** (colour or Image Texture) | base colour and its texture |
| **Metallic**, **Roughness** (values or one texture) | metallic and roughness |
| **Normal** (a **Normal Map** node with an Image Texture) | normal map |
| **Emission Color** and **Strength** | glow (strengths above 1 come across) |
| **Alpha**, with the material's blend mode | opaque, alpha-tested or blended |
| **Backface Culling** off (Blender's default) | drawn double-sided: tick **Backface Culling** in the material's settings for single-sided surfaces |
| An **Ambient Occlusion** texture (through a glTF Material Output group) | occlusion |

Image textures come across as image assets beside the model, so you can
open, replace or reuse them like any other image in the project. Pack
them into the `.blend` (**File > External Data > Pack Resources**) or
keep them next to it; either way the export writes them out.

To draw part of a model with one of your project's
[shader-graph materials](look/shader-graphs) instead, give the Blender
material a custom property (**Material Properties > Custom Properties >
New**) named `kly_material` with the material's path under `assets/`,
for example `materials/portal_glow.kmat`. Every mesh drawn with that
Blender material then uses the shader graph.

The engine reads three custom properties:

| Custom property | Where | Value | What it does |
| --- | --- | --- | --- |
| `kly_material` | the material | a `.kmat` path | Draws the material with that shader-graph material. |
| `kly_detail` | the material, or the mesh data (**Object Data Properties > Custom Properties**) | ticked (a boolean) | Drawn, but left out of the model's collision: trims, mouldings, handles. |
| `kly_portal` | the material, or the mesh data | ticked | Marks a flat face as a portal opening (see [Link worlds with a portal](worlds/portals)). Naming the material `KLY_PORTAL` does the same. |

Custom properties on the *object* (rather than its mesh data or
material) are not read.

In your own glTF export, tick **Include > Custom Properties** so these
come across.

## Bring the model in {#import}

There are two ways in. Both end with a model in the project's `assets/`
folder that the editor imports (it calls this *cooking*) and keeps up to
date.

### A .blend file in the project

:::steps
### Install Blender
Install Blender 3.6 or newer. The editor finds it on the command path
and in the usual install places (Program Files, Steam, Applications,
Snap, Flatpak, `/opt`).

If yours is somewhere else (a portable download, say), choose **Tools >
Blender Location...**. Type the path of its `blender` executable (or
`blender.exe`) and click **Save**. **Detect** searches the usual places
again and fills in what it finds. With the path left empty, the dialog
says which Blender the editor found (`Using ...`) and uses that one; a
path that doesn't exist says `No file there`. The editor remembers the
setting for every project.

### Bring the .blend in
Choose **File > Import Assets...** and pick your file, or drag it from
your file manager onto the **Assets** panel. The editor copies it into
the folder the Assets panel shows (`assets/` at first). Saving the
`.blend` from Blender straight into `assets/` works too.

### Wait for the export
The editor runs Blender in the background, a few seconds per file. When
it's done, the **Console** shows `blend: exported .../assets/lamp.blend`,
and a folder named `lamp.blend.export` appears in the Assets panel with
the model inside: `lamp.gltf`, its `lamp.bin` and its textures as image
files.
:::

Every time you save the `.blend` again, the editor exports it again and
the placed copies update. Don't edit the files in the export folder:
they are replaced each time.

:::shot look-blender-location
The Blender Location dialog over the editor: the path field, Detect, Save and Cancel, with the line saying which Blender the editor uses
caption: Tools > Blender Location... tells the editor where Blender is.
:::

:::note
**Builds need Blender too, or the export folder.** Playing and **Build
Game** export changed `.blend` files first. A machine without Blender
skips them (with an error in the log), so if someone builds your game
without Blender installed, keep the `.blend.export` folders in your
version control.
:::

### A glTF export

Use this to choose exactly what is exported, for example with modifiers
applied.

:::steps
### Export from Blender
In Blender choose **File > Export > glTF 2.0 (.glb/.gltf)**. Set
**Format** to **glTF Separate (.gltf + .bin + textures)**, and under
**Include** tick **Custom Properties**; under **Data > Mesh** tick
**Apply Modifiers**. Keep **+Y Up** on (the default). Save it anywhere,
for example `lamp.gltf`.

### Import it
In the editor choose **File > Import Assets...** and pick `lamp.gltf`.
The editor copies it into a folder of its own, `assets/lamp/`, with the
`.bin` file and the textures it names, so they keep working.

Exporting straight into a folder under `assets/` works too.
:::

A `.glb` (glTF Binary, everything in one file) imports the same way.
Its packed textures are unpacked on import: the editor writes the model
into `assets/lamp/` as `lamp.gltf`, `lamp.bin` and the image files.

:::warn
**Use Import Assets for a `.glb`.** A `.glb` copied straight into
`assets/` (by your file manager, or saved there from Blender) isn't
unpacked, and its textures are missing: the **Console** says `embedded
image "NAME" is not read`. Delete it and import it with **File > Import
Assets...**, or export **glTF Separate**. See [Known
issues](reference/known-issues).
:::

## Check the import {#assets-panel}

Open **View > Assets** and find the model. Its tile shows a thumbnail
once it has cooked. Click it to see its details:

| Field | What it says |
| --- | --- |
| **GUID** | The asset's ID. Scenes refer to the model by it, so it survives renames. |
| **Type** | `Model`. |
| **Cook** | `Cooking`, `Cooked`, or `Cook failed` with the importer's message under it. `(with warnings)` and a line such as `1 importer warning(s) in the last cook` mean something was left out; the **Console** says what. |
| **Path** | The file's path under `assets/`. Edit it and click **Rename / Move** to move the file: its GUID, and every reference to it, come with it. |

**Reimport** cooks the file again. You rarely need it: the editor
notices saved files within a second.

## Place it {#place}

Drag the model's tile from the Assets panel onto the viewport. A new
entity named after the model stands where you dropped it, on the floor
or on whatever is under the mouse, and is selected. It has a
**Transform** and a **Static Mesh** naming the model.

Drag a `.blend`, `.gltf` or `.glb` from your file manager straight onto
the viewport, and the editor imports it, waits for it to cook and places
it where you dropped it, in one go.

Move, turn and scale it with the gizmo like any entity, and save the
zone with **File > Save** (Ctrl+S).

## Make it solid {#collision}

A model on its own is only drawn: the player walks through it. To make
it solid, give its entity a body and a shape.

:::steps
### Add a Rigid Body
Select the entity, click **Add Component** in the **Inspector** and add
**Rigid Body**. Leave **Motion** at **Static** for something that never
moves.

### Add a Collider
Click **Add Component** again and add **Collider**. Set **Type** and the
shape:

- **Box**, **Sphere**, **Capsule** or **Cylinder** for simple shapes:
  set **Half Extents**, **Radius** or **Half Height** to fit. The
  viewport draws the box as you change it. These are the cheapest.
- **Mesh** for the model's exact shape: set **Asset** to the model.
  Only for static bodies.
- **ConvexHull** for a moving object (a crate that falls and tumbles):
  set **Asset** to the model. The shape is the model's outer hull, with
  hollows filled in.
- **Compound** for a moving object with hollows: one hull per object
  (mesh node) of the model, so model it as a few convex pieces.
- **Heightfield** for a large static floor-like model: its top surface.

### Play
Press **Play** (F5) and walk into it.
:::

Parts of the model marked `kly_detail` stay out of **Mesh**, **ConvexHull**
and **Compound** shapes, so a fancy trim doesn't snag the player.

For a moving body, set **Motion** to **Dynamic** (pushed around by the
physics) or **Kinematic** (moved by your scripts), and give it a mass.
Tiles placed with the [tile tools](worlds/rooms) get their collision
from the tileset, not from this.

## Troubleshooting {#troubleshooting}

**Console: `blend: ...: Blender (blender) can't be started`.** The
editor can't find Blender. Set its location with **Tools > Blender
Location...** (see above). The error shows once per file until the file
changes.

**Console: `blend: ...: tools/blender/blend_export.py not found`.** The
editor's install is incomplete: its `share/klytotech/blender/` folder is
missing. Reinstall the editor.

**Console: `blend: ...: Blender's export failed`** followed by Blender's
output. Blender hit an error in your file; the last line starting with
`blend_export:` says which. Open the file in Blender and export it with
**File > Export > glTF 2.0** to see the problem there.

**The model is tiny or huge.** Its scale wasn't applied, or the scene's
**Unit Scale** isn't 1. Apply the scale in Blender and save again.

**The model faces the wrong way.** Turn it in Blender so its front
faces +Y, apply the rotation, and save.

**The model is untextured.** It is a `.glb` copied into `assets/`
rather than imported. Import it with **File > Import Assets...** (see
[A glTF export](look/blender#import)). Or the textures aren't connected
to the **Principled BSDF** in Blender (see
[Materials](look/blender#materials)).

**`model ...: texture "..." is not an asset under assets/`.** The glTF
names an image outside `assets/`. Import it with **File > Import
Assets...**, which copies its textures with it.

**`material "..." names "...", which is not an asset under assets/`.**
The `kly_material` property names a path that isn't a `.kmat` in the
project. Paths are relative to `assets/`.

**A modifier's effect is missing.** The `.blend` export doesn't apply
modifiers; apply them, or export the glTF yourself.

**The player walks through the model.** It has no **Rigid Body** and
**Collider** (see [Make it solid](look/blender#collision)).

## Next

- [Animated and skinned models](look/blender-animated): rigs and clips.
- [Shader-graph materials](look/shader-graphs): materials of your own.
- [Build rooms with the tile tools](worlds/rooms): kit pieces as tiles.
- [Reference > File formats](reference/formats#kmeta): the `.kmeta` file
  each asset gets.
- See the reference: [Assets](editor/assets).
