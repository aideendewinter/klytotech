---
title: Make clothes for characters
summary: Model a garment over the MakeHuman base body in Blender, bind it as a MakeHuman clothes file, convert it with klyto-charbase and wear it from the Character panel's Wear list.
time: 1 hour
needs: Blender with the MakeHuman add-on (MPFB); a source checkout of Klytotech (see Reference > Build steps); The character creator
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

:::warn
**Wear is made outside the editor, from a source checkout.** The editor
can't import a clothes file yet. You convert it with `klyto-charbase`,
the tool that builds the character base, from a copy of the MakeHuman
asset package; the editor then has to be restarted to list the item.
This page gives every command. See [Known
issues](reference/known-issues).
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

## Convert it {#convert}

`klyto-charbase` converts the items listed in a wear list, reading them
from the MakeHuman **system** asset package. The engine's own list,
`tools/charbase/wear.list` in the source, is the starter set:

```text
female_sportsuit01  clothing  clothes/female_sportsuit01/female_sportsuit01
male_casualsuit06   clothing  clothes/male_casualsuit06/male_casualsuit06
shoes02             clothing  clothes/shoes02/shoes02
shoes03             clothing  clothes/shoes03/shoes03
short03             hair      hair/short03/short03
bob02               hair      hair/bob02/bob02
long01              hair      hair/long01/long01
ponytail01          hair      hair/ponytail01/ponytail01
```

Each line is `<id> <kind> <asset>`:

- **id**: lower-case letters, digits and `_`. Your item's files are
  named after it.
- **kind**: `clothing`, `hair`, `eyebrows` or `eyelashes`. Worn eyebrows
  replace the painted brows, worn eyelashes the default lashes.
- **asset**: the `.mhclo` path under the package's `assets/` folder,
  without `.mhclo`.

At most 16 items can be installed at once.

:::steps
### Get the MakeHuman packages
The character base is built from three MakeHuman packages; their
download links are in `build.zig.zon` in the source (`art_makehuman`,
`art_makehuman_faceunits` and `art_makehuman_system`). Download and
unpack all three, for example into `mh/`, `faceunits/` and `system/`.

### Add your item to the system package
Copy your item's folder into `system/assets/clothes/`, for example
`system/assets/clothes/work_apron/` with `work_apron.mhclo`, its `.obj`,
its `.mhmat` and its textures.

To credit it properly, add an entry for it to the `assets` list in
`system/manifest.json`, with `id` set to the folder's name:

```text
{ "id": "work_apron", "name": "Work apron", "author": "Your Name", "license": "CC-BY 4.0" }
```

Without one, the item is labelled with the `.mhclo`'s `name` and
credited to MakeHuman under CC0 in the licence file games ship.

### Write a wear list
Copy `tools/charbase/wear.list` to `my-wear.list` and add a line:

```text
work_apron          clothing  clothes/work_apron/work_apron
```

Keep the lines you want of the starter set: the list you convert is the
whole Wear list.

### Convert
From the source checkout, after `zig build`:

```sh
zig-out/bin/klyto-charbase character --mh mh --faceunits faceunits --system system --wear-list my-wear.list --licences licences --parts assets/character/parts
```

This builds the whole character base again into `character/` (it takes
a few minutes), with your item as `character/wear/work_apron.kwear` and
its textures beside it (`work_apron_diffuse.png` and so on), and the
credits in `licences/makehuman-assets.txt`.

### Put it in your project
Copy the item's files, `work_apron.kwear` and its `work_apron_*.png`
textures, into your project's `.klyto/cooked/character/wear/` folder
(create the folder if it isn't there). Then quit
and restart the editor: it reads the Wear list once per session.

### Wear it
Select a character and open **View > Character**. Under **Wear**,
**Work apron** is listed as `Clothing`. Tick it, and set **Work apron
tint**.
:::

:::note
**Keep the item's source.** The project's `.klyto/cooked/` folder is
the editor's working copy and can be cleared. Keep your item's folder
and your wear list, and convert it again after a clean or an engine
update. An item converted for one version of the character base isn't
drawn on another (`Not installed` shows next to it).
:::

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

**Skin shows through the garment.** The delete group doesn't cover that
skin, or the garment sits too close to the body there. Add the vertices
to the delete group, or move the garment out a little, and convert
again.

**A gap of skin shows at the garment's edge.** The delete group reaches
past the garment's edge. Take those vertices out of it.

**`klyto-charbase: wear: ID: cannot read ...`.** A file the `.mhclo` or
`.mhmat` names isn't in the item's folder. Keep the textures beside the
`.mhmat`.

**The item isn't in the Wear list.** Restart the editor. Check that the
`.kwear` is in the project's `.klyto/cooked/character/wear/` folder, and
that you have at most 16 items.

**The item is listed but `Not installed`.** It was converted for
another version of the character base. Convert it again with the
engine's current source.

## Next

- [The character creator](look/characters): dressing characters.
- [Make a character part in Blender](look/blender-parts): horns, tails
  and other parts.
- [Script Blender for the pipeline](look/blender-scripts): running
  Blender without opening it.
