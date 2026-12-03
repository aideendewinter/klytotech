---
title: 6. Jac's character
summary: Make Jac's look in the editor's Character panel, the same character creator players get in a game, and save it as assets/characters/jac.kchar for the game module to put on the player.
time: 30 minutes
needs: Chapters 1 to 4 (with the game module copied in chapter 4)
---

In this chapter you give the player a body. The engine's character
creator builds a skinned, animatable human from a description of a few
hundred values: body shape, face, skin, hair, eyes and clothes. The
description is saved as a `.kchar` file, and the runtime bakes it into a
mesh when a game puts it on an entity. The editor's **Character** panel
is the creator, generated from the same parameter list the in-game creator
reads, so what you see is what players would see.

By the end the player in your project will be Jac: 1.7 m tall, warm brown
skin with freckles, short dark curly hair with a hint of red, brown eyes,
a blue T-shirt, dark trousers and pale shoes.

:::shot characters
Seven characters made with the character creator standing in a row on the Meadow's grass
caption: Characters from the creator. Every one of them is a .kchar description baked at load.
:::

## Make the character in the editor

The Character panel edits the `KlyCharacter` of the selected entity, so
you need an entity to work on. You will use a temporary one and save the
result as a preset.

:::steps
### Create a stand-in entity
Open the editor with the Entrance Hall active. Press `Ctrl+N` and name the
new entity `jac_model` in the Inspector. Move it to (17, 0.2, 14), in
open floor where you can see it.

### Open the Character panel
Choose **View > Character**. With `jac_model` selected the panel says
"The selected entity has no character." Click **Add character**. The
entity gets a `KlyCharacter` with the default values, and a default
figure appears both in the viewport and in the panel's front view.

### Shape the body
The panel has a collapsible section per group, and every slider names
both its ends. Set:

| Group | Slider | Value |
| --- | --- | --- |
| Body | Height | 1.70 |
| Body | Muscle | 0.40 |
| Proportions | Shoulder width | 0.10 |
| Nose | Nose bridge | 0.20 |

### Skin
| Group | Control | Value |
| --- | --- | --- |
| Skin | Skin tone | 0.62 |
| Skin | Undertone | Warm |
| Skin features | Freckles | 0.25 |

### Hair and eyes
| Group | Control | Value |
| --- | --- | --- |
| Hair | Hair style | Curly |
| Hair | Length | 0.35 |
| Hair | Hair darkness | 0.85 |
| Hair | Hair warmth | 0.30 |
| Eyes | Iris colour | 0.36, 0.24, 0.12 (a warm brown) |

### Clothes
Open **Clothing**. Turn on **T-shirt**, **Trousers** and **Shoes** and turn
off any other garment, then set **T-shirt colour** to a mid blue (0.22,
0.45, 0.62), **Trousers colour** to a dark brown (0.25, 0.22, 0.2) and
**Shoes colour** to off-white (0.85, 0.82, 0.75).

Every edit shows in the viewport and the front view in the same frame,
and each slider drag is one undo step.

### Save it as a preset
Type `jac` into the preset name field beside **Save as preset** and click
**Save as preset**. The panel shows "Saved assets/characters/jac.kchar",
and a **jac** button appears after "Presets:".

:::shot walkthrough-character-panel
The editor with an entity selected in the Entrance Hall and the Character panel open on the jac preset: the toolbar with Randomize, the preset name field and Save as preset, the Presets: buttons, the front view of Jac, and the Body group's sliders
caption: The Character panel after loading the jac preset.
:::

### Remove the stand-in
Select `jac_model` and press `Del`. The preset file stays. Save the zone
(`Ctrl+S`) and quit.
:::

Try **Randomize** on a new stand-in before you delete it: it rolls a whole
new character in one undo step, a quick way to find a starting point. A
preset button loads that preset onto the selected character.

## The file

Open `assets/characters/jac.kchar`. It is one `character` node holding
every value, defaults included, so it is long; the parts you set read:

```kdl
kchar version=1
character seed=4866371 shading="soft" nudity=#false ... {
    shape presentation=0.0 height=1.7 age=30.0 frame=0.0 muscle=0.4 fat=0.25 ... shoulder_width=0.1 ... nose_bridge=0.2 ...
    skin tone=0.62 undertone_strength=0.5 freckles=0.25 ... blush=0.2 ... undertone="warm"
    hair length=0.35 volume=0.5 coil=0.6 clump=0.5 shrinkage=0.5 melanin=0.85 redness=0.3 gray=0.0 brows=0.5 style="curly" facial="none" dyed=#false {
        dye 0.55 0.2 0.65
    }
    eyes gaze=0.4 heterochromia=#false {
        iris 0.36 0.24 0.12
        iris_right 0.36 0.22 0.12
    }
    ...
    garments {
        - kind="tshirt" fabric="default" {
            color 0.22 0.45 0.62
        }
        - kind="pants" fabric="default" {
            color 0.25 0.22 0.2
        }
        - kind="shoes" fabric="default" {
            color 0.85 0.82 0.75
        }
    }
}
```

Compare it with `examples/jac/assets/characters/jac.kchar`. The example's
`seed` and a few values you didn't touch (the hair's `coil`, the skin's
`blush`) differ from the defaults; the seed varies the small random
details such as where the freckles fall. To get exactly the example's Jac,
edit those values in your file, or copy the example's file over yours
(keep your `.kmeta`, or copy the example's too).

## How the player gets the look

The game module puts the character on the player the first time it sees
it, by the asset's path:

:::snippet snippets/walkthrough-jac-game.c#controller-system
:::

`g->asset(rt, "characters/jac.kchar")` turns the path under `assets/` into
the asset's GUID (0 if there is no such file), and `KlyCharacterAsset`
tells the runtime to bake that description into a skinned mesh on the
entity. That is why the preset's name matters: the module looks for
`jac.kchar`. [The character creator](look/characters) covers putting
characters on other entities, the in-game creator and the animation set
the bake carries.

Commit: `git add -A && git commit -m "Chapter 6: Jac's character"`.

## Check your work

Run the player with modules:

```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player ~/projects/jac --modules
```

You should now see Jac, not the default stand-in, in front of the camera:
curly dark hair, a blue T-shirt, dark trousers. Walk: Jac turns to face the
way you walk, and keeps the look through the portal and into the Spirit
world. Loading takes a moment longer than before while the character
bakes.

## Troubleshooting

- **"Select an entity to edit its character."**: nothing is selected.
  Click the entity in the Outliner.
- **"Preset names use letters, digits, spaces, - and _"**: the name is
  empty, longer than 60 characters, or uses other characters.
- **"Could not write jac.kchar"**: `assets/characters/` can't be written.
- **The player still looks like the default figure**: the file isn't at
  `assets/characters/jac.kchar` (the name is case-sensitive), or the module
  isn't running (`--modules`).
- **The figure in the viewport is grey and blocky**: the editor has no
  Vulkan device and draws the small software preview instead.

## Next

- [7. A greeter that waves](walkthrough/greeter)
- [The character creator](look/characters)
