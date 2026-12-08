---
title: Make a character part in Blender
summary: Model horns, ears, tails or legs for the character creator with a Blender script, save them into your project's assets, and try them on in the Character panel.
time: 1 hour
needs: Blender 3.6 or newer; The character creator
---

The **Parts** list in the [Character panel](look/characters) holds body
parts that go beyond the sliders: pointed ears, horns, a tail, goat legs.
Each one is a small mesh that knows where on the body it sits, so it
fits every character the creator can make, from a child to a tall,
heavy adult. This guide shows how the four parts that ship with the
engine are made, and walks you through a part of your own: a horn in the
middle of the forehead.

:::shot look-blender-part
The Character panel with a character selected, the Parts section expanded: Horns ticked with its length and curl sliders and its colour, Pointed ears, Tail and Goat legs listed with their kinds
caption: Parts in the Character panel. A part with settings shows a slider for each, and a part with its own material a colour.
:::

:::note
**Everything you need comes with the editor.** The Character panel
writes the **guide** (below), **Help > Open Blender Scripts Folder**
opens the part scripts and their library, `partlib.py`, and the editor
compiles a part from its folder in your project's `assets/` like any
other asset.
:::

## How a part fits every body {#how}

A character's body is one mesh, shaped by the sliders. A part can't be
an ordinary model parented to a bone: it would float off a slim body or
sink into a heavy one. Instead the part is *bound* to the body: each of
its vertices is stored relative to the body's surface, and every time a
character is baked the part is rebuilt on that character's body.

To make that possible, parts are made against the **template body**,
the shape every character starts from. The editor writes the template
out as a **guide**, and the part scripts read it:

- the template's vertices and faces (metres, +Y up, the body's front at
  +Z and its left at +X);
- the **rings** (below), each as its loop of vertices and the faces past
  it;
- the joints' rest positions (`Head`, `LeftFoot` and the rest of the
  character skeleton).

Because a part is made from the guide by a script rather than sculpted
by hand, it can be made again in seconds when the base changes.

## Add-on or replace {#kinds}

There are two kinds of part:

| Kind | What it does | Examples |
| --- | --- | --- |
| **Add-on** (`kind="addon"`) | Sits on the body's surface. Nothing of the body is removed. | horns |
| **Replace** (`kind="replace"`) | Removes the body past one or more rings and takes its place, joined to the body along the ring. | pointed ears, a tail, goat legs |

The Character panel shows the kind next to each part: `Add-on`, or
`Replaces ear l`.

### Rings and seams {#rings}

A ring is a loop of edges round the body where a replace part can join
it. The body defines these rings, and a part names the ones it uses:

| Ring | Where |
| --- | --- |
| `neck` | round the neck |
| `shoulder_l`, `shoulder_r` | round the top of the arm |
| `wrist_l`, `wrist_r` | round the wrist |
| `waist` | round the waist |
| `hip_l`, `hip_r` | round the top of the leg |
| `knee_l`, `knee_r` | round the knee |
| `ankle_l`, `ankle_r` | round the ankle |
| `head_top` | round the crown |
| `ear_l`, `ear_r` | round the root of the ear |
| `sacrum` | a small patch on the lower back, above the cleft |

The body past the ring (the *far* side: the ear past `ear_l`, the
lower leg past `knee_l`) is removed, and the part's open edge must lie
exactly on the ring's vertices. That shared edge is the **seam**: the
part and the body meet there with no gap and no visible crease.

The rest of a replace part must be closed: every edge but the seam's is
shared by two faces.

### Mirrored parts

Make a paired part for the body's left side only (rings ending `_l`,
vertices at +X) and set `mirror=#true`: the engine builds the right one
by mirroring it. Pointed ears, horns and goat legs are made this way.

## The example scripts {#examples}

The engine's parts are made by the scripts in the `parts/` folder of
the editor's Blender scripts folder (**Help > Open Blender Scripts
Folder**, `share/klytotech/blender/parts/` in the install):

| Script | Part | What to learn from it |
| --- | --- | --- |
| `ears_pointed.py` | Pointed ears: replace, ring `ear_l`, mirrored | Starts from a copy of the body's own ear (the faces past the ring), so the seam is exact; one setting, `point`, as a morph target; rides on an anchor triangle. |
| `horns.py` | Horns: add-on, mirrored, own colour | An add-on: a tapered tube with a cap, two settings (`length`, `curl`), rigid on the `Head` joint, fitted by anchor vertices. |
| `tail.py` | A tail: replace, ring `sacrum` | Bones of its own (`Tail1` to `Tail8`) that swing as a chain; blends from the body's surface at the seam to a rigid root. |
| `goat_legs.py` | Goat legs: replace, ring `knee_l`, mirrored | Follows the body past the ring, then reshapes the shin; moves the `LeftFoot` and `LeftToeBase` joints; draws the hooves in its own colour; takes off shoes. |
| `partlib.py` | | What all of them share: reading the guide, building the mesh, writing the part's files. |
| `build_parts.py` | | Runs the four scripts above. |

Read the one closest to what you want to make before you start.

## What a part is made of {#files}

A part is a folder named after its id (lower-case letters, digits and
`_`), anywhere under your project's `assets/` folder (for example
`assets/characters/parts/horns/`). It holds two files:

- **`part.kpart`**: a short text file that says what kind of part it
  is, its rings, settings, bones and conflicts.
- **The mesh**, a `.glb`: the part's triangles, its UVs, its bone
  weights and a morph target per setting.

```kdl
kpart 1
part "horns" label="Horns" kind="addon" mirror=#true material=#true
mesh "horns.glb"
anchor 7733 7667 881
param "length" min=0.0 max=1.0 default=0.4
param "curl" min=-1.0 max=1.0 default=0.0
joints "Head"
```

`partlib.py`'s `write_kpart` and `write_glb` write both for you. Every
node is described in [Reference > File formats](reference/formats#kpart).

### Licence {#licence}

Give your part a licence and an author, so a game that uses it credits
you properly:

```kdl
licence "CC0 1.0" author="Your Name"
```

(`license` works too.) A part without one still compiles, with its
licence "not given" and a warning in the console and in the asset's
details. A game build lists every part's licence in
`licenses/project/character-items.txt` and credits it under
**Character parts and wear**.

### Parameters as morph targets {#params}

A part's settings (`param`) show as sliders in the Character panel, at
most four per part. Each one is a morph target (a shape key) of the
part's mesh: the offset of every vertex at the setting's value 1. The
character blends them in like the body's own sliders. Horns have two:
`length` grows the horn from 7 to 22 cm, and `curl` sweeps it back.

Settings may not move the seam's vertices.

### Binding: anchors, follow and blend {#binding}

By default every vertex of a part is bound to the body face nearest to
it, so the part bends with the skin. Three settings in `part.kpart`
change that:

- **`anchor A B C`**: binds the part to one large triangle of three body
  vertices instead. The part then moves as one rigid piece and keeps its
  shape on every body: horns on the skull, an ear on its root.
- **`follow #true`**: vertices placed exactly on body vertices past the
  ring stay on them on every body. Goat legs copy the top of the shin
  this way, so there is no step below the knee.
- **`blend A B C from= to=`**: near the seam the part follows the body's
  surface; between `from` and `to` metres from the seam it changes over
  to moving rigidly with the triangle `A B C`. A tail's root then has no
  ledge on any body, and the rest of it keeps its shape.

### Bones {#bones}

A part's vertices can be weighted to the character skeleton's joints,
listed in `joints` in the order the mesh's joint indices use. Horns are
weighted fully to `Head`.

A part can also bring bones of its own (`bone`, at most 16). A bone's
parent is a skeleton joint or an earlier bone of the part, and bones
with the same `chain` number swing together like a strand of hair,
driven by the character's secondary motion. The tail has eight, `Tail1`
to `Tail8`, from `Hips`. Their heads and tails go in the mesh as a
points mesh named `bones` (`write_glb`'s `points`).

`override JOINT` moves one of the skeleton's own joints instead: goat
legs move `LeftFoot` to the fetlock and `LeftToeBase` to the hoof. The
joints keep their names, so every clip still plays.

### Materials {#materials}

A part is drawn in the character's skin by default, its texture
continuing across the seam. With `material=#true` it is drawn in its
own colour instead, which the Character panel shows as a colour picker
(**Horns colour**); `color R G B` sets its default. A part in the skin
can draw some of its triangles in its own colour: goat legs draw their
hooves that way (`write_glb`'s `own_from`, the first triangle in the
part's colour).

### Conflicts {#conflicts}

`conflict ID` names a part or wear item the part can't be worn with,
or one of the creator's garments as `garment_` and its kind (for
example `garment_shoes`). At most 16. Goat legs conflict with the
shoes. In the Character panel, a part that would take something off is
greyed, with the reason (`Takes off Shoes`); ticking it takes the other
item off.

Garments are also cut round a replace part's ring, so trousers over goat
legs end just below the knee.

### Limits

| | At most |
| --- | --- |
| rings | 8 |
| settings (`param`) | 4 |
| bones | 16 |
| conflicts | 16 |
| anchors | 16 |

## Make a horn for the forehead {#tutorial}

You'll write an add-on part: one horn in the middle of the forehead,
with a `length` setting and its own colour.

:::steps
### Export the guide
Open your project in the editor and open **View > Character**. Under
**Parts**, click **Export Part Guide...** (or choose **Tools > Export
Part Guide...**) and save it where it suggests,
`characters/part_guide.json` in your project. The Console says where it
went.

The guide is the template body, its rings and joints, from the
character base this editor uses. A part fits only the base its guide
came from, so export the guide again after an engine update.

### Find the scripts
Choose **Help > Open Blender Scripts Folder**. Its `parts/` folder
holds `partlib.py` and the engine's own part scripts. Note its path:
the script below needs it.

### Write the script
Save this as `brow_horn.py`, anywhere:

```text
# brow_horn.py: one horn in the middle of the forehead, an add-on part.
import math
import os
import sys

args = sys.argv[sys.argv.index("--") + 1:]
sys.path.insert(0, args[0])             # the Blender scripts folder's parts/, for partlib
from mathutils import Vector
import partlib as P

AROUND, ALONG = 12, 16                  # vertices round the horn, rows along it
LEN = (0.04, 0.12)                      # metres at length 0 and at length 1
RADIUS = 0.012

g = P.Guide(args[1])
out_dir = args[2]
os.makedirs(out_dir, exist_ok=True)


def nearest(p):
    return min(range(len(g.v)), key=lambda i: ((g.v[i] - p).length, i))


# the root: the front-most body vertex on the midline, 85% of the way
# up the head bone
head, top = g.joint("Head")
y = head.y + 0.85 * (top.y - head.y)
mid = [i for i in range(len(g.v)) if abs(g.v[i].x) < 0.003 and abs(g.v[i].y - y) < 0.015]
root_i = max(mid, key=lambda i: (g.v[i].z, -i))
root, n = g.v[root_i], g.normals()[root_i]
up = (n * 0.5 + Vector((0.0, 1.0, 0.0))).normalized()   # out of the brow, leaning up
side = Vector((1.0, 0.0, 0.0))
fwd = side.cross(up).normalized()

# three scalp vertices round the root: the triangle the horn rides on
anchor = [nearest(root + (side * math.cos(a) + fwd * math.sin(a)) * 0.025)
          for a in (0.0, 2.0 * math.pi / 3.0, 4.0 * math.pi / 3.0)]


def positions(length):
    out = []
    start = root - n * 0.006            # sunk a little into the skin
    for i in range(ALONG + 1):
        t = i / ALONG
        c = start + up * (length * t)
        r = RADIUS * (1.0 - t) ** 0.8 + 0.001
        for j in range(AROUND):
            a = 2.0 * math.pi * j / AROUND
            out.append(c + (side * math.cos(a) + fwd * math.sin(a)) * r)
    out.append(start - up * 0.002)      # the base cap's centre
    out.append(start + up * (length + 0.003))   # the tip
    return out


rest = positions(LEN[0])
B = P.Builder()
rows = [B.row(rest[i * AROUND:(i + 1) * AROUND]) for i in range(ALONG + 1)]
for i in range(ALONG):
    B.bridge(rows[i], rows[i + 1])
base_c = B.row(rest[-2:-1])[0]
tip = B.row(rest[-1:])[0]
B.fan_back(rows[0], base_c)
B.fan(rows[-1], tip)
tris = B.triangles()
B.free()

# the "length" setting: how far each vertex moves at length 1
d_len = [b - a for a, b in zip(rest, positions(LEN[1]))]
count = len(rest)
P.write_glb(os.path.join(out_dir, "brow_horn.glb"), rest, tris,
            joints=[(0, 0, 0, 0)] * count, weights=[(1.0, 0.0, 0.0, 0.0)] * count,
            targets=[d_len], target_names=["length"],
            fit=[(i, g.v[i]) for i in anchor])
P.write_kpart(os.path.join(out_dir, "part.kpart"), {
    "script": "brow_horn", "id": "brow_horn", "label": "Brow horn", "kind": "addon",
    "material": True, "color": (0.85, 0.8, 0.7), "mesh": "brow_horn.glb",
    "anchors": [anchor], "params": [("length", 0.0, 1.0, 0.3)], "joints": ["Head"],
    "licence": ("CC0 1.0", "Your Name"),
})
print("brow_horn: %d vertices, %d triangles" % (count, len(tris)))
```

The horn is a tube of rings bridged together, capped at the base and
closed in a point at the tip. Every vertex is weighted to `Head`, the
`fit` vertices tell the compiler where the part sits on the template,
and the anchor triangle makes the horn ride the skull as one piece.
Put your own name in the `licence` line.

### Run it into your project
Blender runs the script without opening a window. From your
project's folder, give it the scripts' `parts/` folder, the guide, and
a folder in `assets/` (here `BLENDER_SCRIPTS` stands for the path of
the folder **Help > Open Blender Scripts Folder** opened):

```sh
blender -b --factory-startup --python-exit-code 1 --python brow_horn.py -- BLENDER_SCRIPTS/parts characters/part_guide.json assets/characters/parts/brow_horn
```

It prints `brow_horn: 206 vertices, 408 triangles`, and writes
`part.kpart` and `brow_horn.glb` into
`assets/characters/parts/brow_horn/`. On Windows, give Blender Windows
paths.

### Watch it compile
A moment later the editor's asset scan sees the new folder and compiles
the part against its character base, in the background. While it
compiles, the asset's details say **Compiling the character part
"brow_horn"...**. Then the Console shows:

```text
editor: assets/characters/parts/brow_horn/part.kpart: compiled the character part "brow_horn"
```

In the **Assets** panel, select `part.kpart`: its details say it
compiled into the Character panel's Parts.

### Try it on
Select a character in the viewport and open **View > Character**.
Under **Parts**, **Brow horn** is listed as `Add-on`. Tick it: the horn
appears on the forehead. Drag **Brow horn length** and change **Brow
horn colour**.

Now try it on different bodies: drag **Height**, **Body fat** and the head's
sliders, or click **Randomize** a few times. The horn should stay on the
forehead and keep its shape on every one.

### Change it
Change the script (make the horn longer: `LEN = (0.06, 0.16)`) and run
it again. The editor compiles the part again, and characters wearing it
re-bake with the new horn. Change the script, not the mesh: the script
is the source.
:::

To look at the mesh in Blender, choose **File > Import > glTF 2.0** and
pick `brow_horn.glb`; its **Shape Keys** show the `length` setting.

:::note
**Keep the part's source with your project.** The folder in `assets/`
is the part: the compiled copy in `.klyto/cooked/` is made again from
it whenever it is needed, after a clean or an engine update. Keep the
script too. If an engine update changes the character base, write the
guide again and run the script again.
:::

## Use it in a game {#game}

Parts in your project's `assets/` are part of the game like any other
asset:

- The in-game creator lists new parts at the next **Play**.
- **Build Game** (and `klyto-build`) compiles any part whose source
  changed, stops with an error naming the source if one doesn't
  compile, and ships them, with their licences in
  `licenses/project/character-items.txt` and their credits under
  **Character parts and wear**.
- Deleting the part's folder removes the part from the Character panel.

## Make a replace part {#replace}

A replace part is made the same way, with two differences:

1. **Start from the ring.** `g.loop("ear_l")` gives the ring's vertex
   indices in order; place your part's first row of vertices on exactly
   those positions (`g.v[i]`, copied, not recomputed), and build away
   from the body. `g.rows_past(ring, n)` gives the next `n` loops of the
   body past the ring, for a part that starts as a copy of the body's own
   surface; `g.far_vertices(ring)` gives every vertex the part removes.
2. **Mark the seam.** Pass `body=g.body_of([ring], positions)` to
   `write_glb` (with `far=True` for a part that uses `follow`). It tags
   each seam vertex with the body vertex it is, so the compiler joins
   them exactly.

`partlib.Builder` builds rows of vertices and joins them in the right
winding: `row` adds a row, `bridge` joins two rows (the second as long as
the first or twice as long), `fan` closes a row to a tip, `fan_back`
caps a row the other way. Rows built from `g.loop` run the same way as
the faces they replace, so the faces point outwards.

`tail.py` is the place to start for a replace part with bones, and
`goat_legs.py` for one that reshapes a limb.

## Troubleshooting {#troubleshooting}

A part that doesn't compile shows an error in the Console, naming its
source, and in the asset's details in the **Assets** panel: **This
character part doesn't compile.** with the reason. If an earlier
version of the part compiled, that one stays in use until you fix it
(and while a change compiles: **The last good compile is in use
meanwhile.**).

**The seam doesn't fit: a vertex misses the body by more than 0.5 mm.**
The part was made from a guide of a different base than the editor's.
Write the guide again from the editor's base and run the script again.

**A ring vertex isn't matched, or a loop edge isn't run by one
triangle.** The part's open edge isn't exactly on the ring. Copy the
ring's vertex positions from the guide rather than computing them, and
pass `body=` to `write_glb`.

**An edge is shared by more than two faces, or faces wind the wrong
way.** The part isn't closed, or a row runs the wrong way. Build rows
from the ring's loop in the order `g.loop` gives.

**A setting moves a seam vertex.** Settings can't move the seam; keep
the morph target's offsets at zero there.

**The part isn't in the Character panel.** Check the Console for an
error naming it. Check that the folder is under the project's
`assets/` and holds `part.kpart` and the glb it names, and that no
other part has the same id.

**The editor says it can't compile without a character base.** The
editor didn't find its character base, the install's
`share/klytotech/character` folder: install the editor again.

**The part shows on the template but floats or sinks on other bodies.**
An add-on without anchors binds each vertex to its nearest face, so
parts that stand far from the skin drift; add an `anchor` triangle
round the root.

## Next

- [The character creator](look/characters): the Character panel.
- [Make clothes for characters](look/blender-clothes): items for the
  **Wear** list.
- [Script Blender for the pipeline](look/blender-scripts): more on
  running Blender from scripts.
- [Reference > File formats](reference/formats#kpart): every node of
  `part.kpart`.
- See the reference: [Assets](editor/assets).
