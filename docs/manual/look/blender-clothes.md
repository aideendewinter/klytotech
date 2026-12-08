---
title: Make clothes for characters
summary: Model a garment over the MakeHuman base body in Blender, bind it as a MakeHuman clothes file, put it in your project's assets and wear it from the Character panel's Wear list.
time: 1 hour
needs: Blender with the MakeHuman add-on (MPFB); The character creator
---

The Character panel dresses characters in two ways. **Clothing** has
the creator's own garments (T-shirt, trousers, skirt, coat and so on),
made by the engine to fit any body, each with a colour and a fabric.
**Wear** has modelled items: suits, shoes, haircuts, each with its own
mesh and textures. This guide is about making a Wear item of your own.

Wear items are MakeHuman clothes: a mesh modelled over MakeHuman's base
body and *bound* to it, so it follows every shape the creator can make.
The character base is built from MakeHuman's body, so its clothes files
(`.mhclo`) work on Klytotech's characters.

:::shot look-blender-wear
The Character panel's Wear section with Female sportsuit 01 and Shoes 02 ticked, each with its tint, on a character in the viewport
caption: Modelled clothes and hair under Wear. Each item takes a tint.
:::

## Wear or garments? {#which}

| Use the creator's **Clothing** garments when | Make a **Wear** item when |
| --- | --- |
| a plain garment does: a T-shirt, trousers, a skirt, a coat | you want a particular cut, seams, pockets, a hood |
| you want any colour and fabric, set per character | the look comes from a painted texture |
| players will dress characters in a creator screen | the item is a fixed part of a character's design |
| you want nothing to make | you are ready to model in Blender |

They work together: a garment under a Wear item is hidden where the
item covers it, and its edge is tucked under the item's.

## How a bound garment works {#binding}

Every vertex of a clothes mesh is stored not as a position but as a
**binding**: three vertices of the base body, a weight for each, and an
offset from the point they give. When a character is baked, the
garment is rebuilt from its bindings on that character's body, so it
follows height, weight, age and proportions, and it moves with the
skeleton exactly as the skin under it does. An item needs no rig or
weights of its own.

A `.mhclo` file holds:

| Line | Meaning |
| --- | --- |
| `obj_file` | The mesh (an `.obj`): its faces and UVs. |
| `verts 0`, then one line per vertex | The vertex's binding: three body vertices, three weights and an offset. |
| `x_scale`, `y_scale`, `z_scale` | Two body vertices and their distance on each axis: the offsets grow and shrink with the body there. |
| `delete_verts` | The body vertices the item hides (below). |
| `z_depth` | The layer: higher draws over lower (underwear low, coats high). |
| `material` | The `.mhmat` file with its textures. |
| `name` | The label in the Wear list, unless the package's manifest gives one. |

You don't write these by hand: MakeHuman's own tools compute them from a
garment you model.

## Model the garment {#model}

:::steps
### Install MakeHuman's add-on for Blender
Install MPFB, MakeHuman's add-on for Blender, from its website, and
follow its instructions to enable it.

### Create the base human
Create a new human with MPFB, keeping its default shape. Model your
garment over this body: it is MakeHuman's base mesh, the one the
character base is built from.

### Model the garment
Model the garment as its own mesh over the body, a few millimetres off
the skin. Keep it in quads with even spacing, so it bends cleanly where
the body bends, and UV-unwrap it for its textures. Model the whole
garment, both sides: clothes aren't mirrored.

### Mark the skin it hides
Make a vertex group on the **body** with the vertices the garment
covers completely. The engine doesn't draw the body's faces there, so
skin can't poke through when the character moves. Leave out the skin
near the garment's edges, where it shows.

### Write the clothes file
Use MPFB's clothes tool (MakeClothes) to bind the garment to the body
and write it out, choosing your vertex group as the delete group and
setting the z-depth. It writes the `.mhclo`, the `.obj` and a `.mhmat`
material into a folder named after the item.
:::

### Materials and tints {#materials}

The engine reads three textures from the `.mhmat`:

| `.mhmat` line | Used as |
| --- | --- |
| `diffuseTexture` | the colour (its alpha cuts the garment out where it is transparent) |
| `normalmapTexture` | the normal map |
| `transparencymapTexture` | the opacity: multiplies the colour's alpha |

Other settings, an ambient-occlusion map and the `.mhw` bone weights
are not used.

In the Character panel each worn item has a **tint** that multiplies its
texture. Paint the texture in its real colours to use it as it is
(white keeps them), or paint it light grey to colour it by tint.

Hair is a Wear item too, of kind `hair`: cards with strands painted in
the texture's alpha. Worn hair replaces the creator's **Hair style**.

## Put it in your project {#project}

The editor compiles a clothes file in your project's `assets/` folder
like any other asset, against its character base, and lists it under
**Wear**.

:::steps
### Name the item
The `.mhclo`'s file name is the item's id: lower-case letters, digits
and `_` (`work_apron.mhclo`). Rename it if it needs to be; the `.obj`
and `.mhmat` it names keep their own names.

### Add a licence file
Beside the `.mhclo`, save a text file named `licence`, so a game that
uses the item credits you properly:

```text
licence: CC-BY 4.0
author: Your Name
label: Work apron
kind: clothing
```

`label` is its name in the Wear list (without it, the `.mhclo`'s
`name`). `kind` is `clothing`, `hair`, `eyebrows` or `eyelashes`.
Without it, the kind comes from the `.mhclo`'s tags, else from a folder
named `hair`, `eyebrows` or `eyelashes` round the item, else it is
`clothing`. Worn hair replaces the creator's **Hair style**, eyebrows
the painted brows, eyelashes the default lashes. Any other line is
copied into the game's licence file as it is.

An item without a licence file still compiles, with its licence "not
given" and a warning in the console and in the asset's details.

### Copy the folder into your project
Copy the item's folder, with the `.mhclo`, its `.obj`, its `.mhmat`,
its textures and the `licence` file, anywhere under your project's
`assets/` folder, for example `assets/characters/wear/work_apron/`.

A moment later the editor's asset scan sees it and compiles it, in
the background. While it compiles, the asset's details say **Compiling
the character wear "work_apron"...**. Then the Console shows:

```text
editor: assets/characters/wear/work_apron/work_apron.mhclo: compiled the character wear "work_apron"
```

In the **Assets** panel, select `work_apron.mhclo`: its details say it
compiled into the Character panel's Wear.

### Wear it
Select a character and open **View > Character**. Under **Wear**,
**Work apron** is listed as `Clothing`. Tick it, and set **Work apron
tint**.
:::

To change the item, edit it in Blender and write the clothes file
again over the copy in `assets/`: the editor compiles it again, and
characters wearing it re-bake. Deleting the folder removes the item.

:::note
**Keep the item's source with your project.** The folder in `assets/`
is the item: the compiled copy in `.klyto/cooked/` is made again from
it whenever it is needed, after a clean or an engine update.
:::

### Use it in a game {#game}

- The in-game creator lists new items at the next **Play**.
- **Build Game** (and `klyto-build`) compiles any item whose source
  changed, stops with an error naming the source if one doesn't
  compile, and ships them, with their licences in
  `licenses/project/character-items.txt` and their credits under
  **Character parts and wear**.

## Test it {#test}

- **Bodies.** Drag **Height**, **Frame width**, **Muscle** and **Body
  fat** to their ends, and click **Randomize** a few times. The garment
  should follow without the skin showing through.
- **Motion.** Play a clip on the character (the **Animation** panel, or
  **Play**) and watch elbows, knees and the waist, where cloth folds.
- **Layers.** Wear it with the creator's garments and other items. A
  garment under it disappears where your item hides skin; if a garment
  shows through, the item's `z_depth` or delete group needs changing.
- **Parts.** A part that replaces the body cuts worn items round its
  ring: trousers end at a goat leg's knee, and a suit leaves a hole for
  a tail. A part that conflicts with an item takes it off.

## Troubleshooting

An item that doesn't compile shows an error in the Console, naming its
`.mhclo`, and in the asset's details in the **Assets** panel: **This
character wear doesn't compile.** with the reason. If an earlier
version of the item compiled, that one stays in use until you fix it
(and while a change compiles: **The last good compile is in use
meanwhile.**).

**Skin shows through the garment.** The delete group doesn't cover that
skin, or the garment sits too close to the body there. Add the vertices
to the delete group, or move the garment out a little, and write the
clothes file again.

**A gap of skin shows at the garment's edge.** The delete group reaches
past the garment's edge. Take those vertices out of it.

**`the file's name is the item's id`.** The `.mhclo`'s name has
capitals, spaces or other characters. Rename it with lower-case
letters, digits and `_` only.

**`cannot read ...`.** A file the `.mhclo` or `.mhmat` names isn't in
the item's folder. Keep the `.obj` and the textures beside the
`.mhclo` and `.mhmat`.

**The item isn't in the Wear list.** Check the Console for an error
naming it, and that no other item in the project has the same file
name.

**The editor says it can't compile without a character base.** The
editor didn't find its character base: install the engine with its
`share/klytotech/character` folder.

## Next

- [The character creator](look/characters): dressing characters.
- [Make a character part in Blender](look/blender-parts): horns, tails
  and other parts.
- [Script Blender for the pipeline](look/blender-scripts): running
  Blender without opening it.
- See the reference: [Assets](editor/assets).
