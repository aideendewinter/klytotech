---
title: Script Blender for the pipeline
summary: Run Blender without opening it to export, convert and generate assets from Python scripts, the way the editor and the part scripts do.
time: 20 minutes
needs: Blender 3.6 or newer; some Python
---

Blender can run without its window: give it a Python script and it
opens, runs the script and quits. The editor already works this way
when it exports a `.blend` in your project, and the character parts
are generated this way too. Your own scripts can batch-export models,
fix up files, or build meshes from data.

This page shows how to run Blender from a script, and gives two
scripts to start from: one that exports a folder of `.blend` files as
textured glTF models, and one that loads the character template body
into Blender to model against.

## Run a script {#run}

```sh
blender -b --factory-startup --python-exit-code 1 --python my_script.py -- ARG1 ARG2
```

| Option | Why |
| --- | --- |
| `-b` (`--background`) | No window. |
| `--factory-startup` | Ignores your Blender preferences and startup file, so the script behaves the same on every machine. Add-ons you installed aren't loaded either. |
| `--python-exit-code 1` | If the script raises an error, Blender exits with code 1 instead of 0, so a calling script notices. |
| `--python FILE` | The script to run. |
| `--` | Everything after it is left for your script: read it from `sys.argv` after the `--`. |

Put a `.blend` file before `--python` to open it first. The editor's
own export runs:

```sh
blender --background --factory-startup FILE.blend --python-exit-code 1 --python blend_export.py -- OUT_DIR
```

`blend_export.py` and the add-on are in the editor's install, under
`share/klytotech/blender/` (**Help > Open Blender Scripts Folder**
opens it): read them for a full example of exporting
models and clips.

On Windows, run `blender.exe` from its install folder (for example
`C:\Program Files\Blender Foundation\Blender 4.2\blender.exe`). Under
WSL, give the Windows Blender Windows paths (`wslpath -w`).

### Tips

- Python code goes through Blender's `bpy` module: the same calls the
  **Python Console** and the **Info** editor show when you click
  things in Blender. Hover a button with **Python Tooltips** on
  (**Edit > Preferences > Interface**) to see its call.
- Print progress with `print`: it goes to the terminal.
- Keep scripts deterministic: the same input should give the same files,
  so version control shows only real changes. Avoid timestamps and
  random numbers without a fixed seed.
- Operators that need a selection or a 3D view (`bpy.ops.object...`)
  may need an object made active first. Data calls (`bpy.data`) and
  `bmesh` work without any.

## Export textured models in a batch {#export}

The editor exports a `.blend` in your project without applying its
modifiers (see [Models from Blender](look/blender#modelling)). This
script exports each `.blend` you give it as a glTF Separate model,
textures included, with modifiers applied and custom properties kept,
so the `.blend` files can stay outside the project. Point its output at a
folder in your project's `assets/` and the editor picks the models up.

```text
# export_gltf.py: exports .blend files as glTF Separate, ready to import.
# blender -b --factory-startup --python-exit-code 1 --python export_gltf.py -- OUT_DIR FILE.blend ...
import os
import sys

import bpy

args = sys.argv[sys.argv.index("--") + 1:]
out_dir, files = args[0], args[1:]
for path in files:
    bpy.ops.wm.open_mainfile(filepath=path)
    name = os.path.splitext(os.path.basename(path))[0]
    folder = os.path.join(out_dir, name)
    os.makedirs(folder, exist_ok=True)
    bpy.ops.export_scene.gltf(
        filepath=os.path.join(folder, name + ".gltf"),
        export_format="GLTF_SEPARATE",   # .gltf, .bin and the images as files
        export_yup=True,                 # Blender's +Z up becomes +Y up
        export_apply=True,               # modifiers applied
        export_extras=True,              # custom properties: kly_material, kly_detail
        export_animations=True,
    )
    print("exported %s -> %s" % (path, folder))
```

Run it on a folder of models:

```sh
blender -b --factory-startup --python-exit-code 1 --python export_gltf.py -- my-game/assets/props models/*.blend
```

Each model lands in a folder of its own (`assets/props/crate/crate.gltf`,
`crate.bin` and its images). Keep the `.blend` files outside `assets/`,
or the editor exports them a second time.

:::note
Applying modifiers drops shape keys on a mesh with any modifier other
than an Armature. For a model with shape keys, apply its other
modifiers in Blender first, or leave `export_apply` off.
:::

## Load the character template into Blender {#template}

Character parts are made against the template body, which the
editor writes out as a JSON guide (**Tools > Export Part Guide...**; see [Make a character part
in Blender](look/blender-parts)). This script turns the guide into a
`.blend`: the body as a mesh with a vertex group for each ring, and an
empty at each joint. Open it to see where the rings and joints are
while you plan a part, or to model a shape and read its vertex
positions back into a part script.

```text
# guide_to_blend.py: the template body from a part guide, as a Blender mesh
# with a vertex group per ring and an empty per joint, to model against.
# blender -b --factory-startup --python-exit-code 1 --python guide_to_blend.py -- guide.json body.blend
import json
import sys

import bpy

args = sys.argv[sys.argv.index("--") + 1:]
with open(args[0], encoding="utf-8") as f:
    g = json.load(f)

v = g["v"]
# the guide is +Y up, +Z front; Blender is +Z up, -Y front
verts = [(v[3 * i], -v[3 * i + 2], v[3 * i + 1]) for i in range(g["nv"])]
q = g["quads"]
faces = [q[i:i + 4] for i in range(0, len(q), 4)]

bpy.ops.wm.read_factory_settings(use_empty=True)
mesh = bpy.data.meshes.new("template")
mesh.from_pydata(verts, [], faces)
body = bpy.data.objects.new("template", mesh)
bpy.context.scene.collection.objects.link(body)

for name, ring in g["rings"].items():
    group = body.vertex_groups.new(name="ring_" + name)
    group.add(ring["loop"], 1.0, "REPLACE")

for name, j in g["joints"].items():
    empty = bpy.data.objects.new(name, None)
    empty.empty_display_size = 0.02
    h = j["head"]
    empty.location = (h[0], -h[2], h[1])
    bpy.context.scene.collection.objects.link(empty)

bpy.ops.wm.save_as_mainfile(filepath=args[1])
print("template: %d vertices, %d rings, %d joints -> %s" % (len(verts), len(g["rings"]), len(g["joints"]), args[1]))
```

In the `.blend`, select the `template` mesh, enter Edit Mode, and pick a
`ring_` group under **Object Data Properties > Vertex Groups** and click
**Select** to see that ring.

The guide's coordinates are the engine's (+Y up), so the script turns
them into Blender's (+Z up) as it builds the mesh. The part scripts in
the Blender scripts folder's `parts/` don't: they build in the guide's coordinates and
write the part's files directly, never through Blender's own exporter.

## The guide's contents {#guide}

**Tools > Export Part Guide...** (or **Export Part Guide...** in the
Character panel's Parts) writes, by default to
`characters/part_guide.json` in the project:

| Key | What it holds |
| --- | --- |
| `hash` | The base's hash: a part made from this guide fits this base. |
| `nv`, `v` | The vertex count, and the positions as a flat list (x, y, z per vertex; metres, +Y up, +Z front, the body's left at +X). |
| `quads` | The faces, four vertex indices each. |
| `mirror` | Per vertex, its mirror image on the other side. |
| `rings` | Per ring name, `loop` (the ring's vertices, in order) and `far` (the faces a replace part removes). The `cut_` rings are the creator's own, for shortened limbs; parts use the others. |
| `joints` | Per joint name, its `head` and `tail` at rest, and `parent`: the parent's place in the list (-1 for `Root`). |

`partlib.py`, in the Blender scripts folder's `parts/`, reads it for you (`partlib.Guide`)
and adds helpers for rings and normals.

## Next

- [Models from Blender](look/blender): what the engine expects of a
  model.
- [Make a character part in Blender](look/blender-parts): the part
  scripts.
- [Reference > Command line](reference/cli): the engine's own tools.
