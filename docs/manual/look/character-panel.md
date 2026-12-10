---
title: The Character panel
summary: Every section and control of the editor's Character panel, with its range and default.
---

The **Character** panel is the editor's character creator. It edits the
character of the selected entity, or a character asset you open in it.
Open it with **View > Character**; it docks beside the **Inspector**. The
guide to using it is [The character creator](look/characters).

:::shot look-characters-panel
The top of the Character panel beside the viewport: the Character asset field, the new character name box and New Character, the Randomize and Save as preset toolbar, the Presets row, the front view of the character, the Seed field and the Body section
caption: The top of the panel, with a character on the selected entity.
:::

Every slider names its two ends under it (*Short* and *Tall*) and shows
its value in the middle. Drag a slider, or Ctrl+click it and type a
value. Colours show red, green and blue from 0 to 255, with a swatch
that opens a colour picker. Each drag, click or typed value is one undo step
(**Edit > Undo**, Ctrl+Z). Every section starts open; click its header to
fold it.

## Character asset and presets

These rows are at the top of the panel while a project is open.

| Control | What it does |
| --- | --- |
| **Character asset** | The `.kchar` asset the panel edits. Pick one (or double-click a `.kchar` in the **Assets** panel) to open it; pick none to go back to the selection. |
| *new character name* and **New Character** | Makes `assets/characters/NAME.kchar` with the default character and opens it. Names use letters, digits, spaces, `-` and `_`, up to 60 characters. |
| **Close** | Shown while an asset is open: saves it if it has changes and goes back to editing the selection. |
| *Editing assets/characters/NAME.kchar* | The open asset, with `*` after it while it has unsaved changes. **File > Save All** (Ctrl+Shift+S) saves it. |

With no asset open, the panel edits the selected entity. If that entity
has no character, the panel says *The selected entity has no character.*
and shows **Add character**, which gives it the default character (one
undo step). With nothing selected it says *Select an entity, or open a
character asset, to edit its character.*

When there is a character to edit:

| Control | What it does |
| --- | --- |
| **Randomize** | Redraws the whole character, each value independently (one undo step). Limb differences and **May appear unclothed** are never changed. |
| *preset name* and **Save as preset** | Writes the character to `assets/characters/NAME.kchar`, overwriting a file of that name. The same naming rules as **New Character**. |
| **Presets:** | A button per `.kchar` file in `assets/characters/`. Clicking one replaces the character with it (one undo step). |
| Front view | The character from the front, 220 by 360 pixels, drawn as the viewport draws it, with its hair moving. |
| **Expression** | None, or one of the 52 face shapes (*Expressions* in [The character creator](look/characters)). Shows that shape on the front view and on the character in the viewport. A preview only: it isn't saved in the `.kchar` and isn't an undo step. |
| **Expression strength** | How strongly the previewed shape shows, 0 to 1; default 1. |
| **Seed** | Where the small random details fall: freckles, birthmarks, scars, vitiligo. 0 and up; default 0 (**New Character** takes one from the name). |

## Body

| Control | Range | Default | Ends |
| --- | --- | --- | --- |
| **Presentation** | -1 to 1 | 0 | Feminine / Masculine |
| **Height** | 1.40 to 2.10 m | 1.72 m | Short / Tall |
| **Age** | 18 to 90 years (6 to 90 with **Allow young ages**) | 30 | Younger / Older |
| **Frame width** | -1 to 1 | 0 | Narrow / Broad |
| **Muscle** | 0 to 1 | 0.30 | Soft / Muscular |
| **Body fat** | 0 to 1 | 0.25 | Lean / Heavy |
| **Posture** | -1 to 1 | 0 | Slouched / Upright |

**Height** is a young adult's height: age and build change it a little, as
they do in life. Moving **Age** under 18 clears the **Chest** and
**Genitals** settings.

## Proportions

Every slider runs from -1 to 1, default 0.

| Control | Ends |
| --- | --- |
| **Shoulder width** | Narrow / Wide |
| **Ribcage width** | Narrow / Wide |
| **Waist width** | Narrow / Wide |
| **Hip width** | Narrow / Wide |
| **Torso length** | Short / Long |
| **Leg length** | Short / Long |
| **Arm length** | Short / Long |
| **Neck length** | Short / Long |
| **Neck thickness** | Slender / Thick |
| **Head size** | Small / Large |
| **Hand size** | Small / Large |
| **Foot size** | Small / Large |

## Fat distribution

Every slider runs from -1 to 1, default 0. They move fat from one place
to another on top of **Body fat**.

| Control | Ends |
| --- | --- |
| **Abdomen** | Flat / Round |
| **Hips and seat** | Flat / Full |
| **Thighs** | Slim / Full |
| **Upper arms** | Slim / Full |
| **Face fullness** | Gaunt / Full |

## Face sections

Every face slider runs from -1 to 1, default 0, unless the table says
otherwise.

| Section | Control | Ends |
| --- | --- | --- |
| Face | **Face width** | Narrow / Wide |
| Face | **Face length** | Short / Long |
| Face | **Mid-face projection** | Flat / Forward |
| Face | **Face breadth** | Narrow / Broad |
| Face | **Feature width** | Fine / Wide |
| Eyes | **Eye size** | Small / Large |
| Eyes | **Eye spacing** | Close / Wide |
| Eyes | **Eye height** | Low / High |
| Eyes | **Eye tilt** | Down / Up |
| Eyes | **Upper eyelid** | Smooth / Creased |
| Eyes | **Resting gaze** (0 to 1, default 0.40) | Level / Lowered |
| Brows | **Brow height** | Low / High |
| Brows | **Brow ridge** | Flat / Prominent |
| Nose | **Nose width** | Narrow / Wide |
| Nose | **Nose length** | Short / Long |
| Nose | **Nose bridge** | Low / High |
| Nose | **Nose tip** | Down / Up |
| Mouth | **Mouth width** | Narrow / Wide |
| Mouth | **Upper lip** | Thin / Full |
| Mouth | **Lower lip** | Thin / Full |
| Mouth | **Mouth height** | Low / High |
| Ears | **Ear size** | Small / Large |
| Ears | **Ear angle** | Flat / Protruding |
| Jaw and chin | **Jaw width** | Narrow / Wide |
| Jaw and chin | **Chin length** | Short / Long |
| Jaw and chin | **Chin width** | Pointed / Square |
| Cheeks | **Cheekbones** | Soft / Prominent |
| Cheeks | **Cheeks** | Hollow / Full |

The **Eyes** section also has:

| Control | Default |
| --- | --- |
| **Different iris colours** (checkbox) | Off |
| **Iris colour** | A warm brown (92, 56, 31) |
| **Right iris colour** | The same brown; used only with **Different iris colours** |

## Chest

Shown only on adult bodies (**Age** 18 and over).

| Control | Range | Default | Ends |
| --- | --- | --- | --- |
| **Chest size** | 0 to 1 | 0 | Flat / Full |
| **Chest shape** | -1 to 1 | 0 | Round / Low |

## Genitals

Shown only when **Allow nudity** is on in **File > Project Settings...**,
the body is adult, and **May appear unclothed** (in **Clothing**) is
ticked.

| Control | Range or options | Default |
| --- | --- | --- |
| **Size** | -1 to 1 (Small / Large) | 0 |
| **Genitals** | None, Vulva, Penis | None |
| **Form** | Form 1, Form 2, Form 3 | Form 1 |

## Skin

| Section | Control | Range or options | Default | Ends |
| --- | --- | --- | --- | --- |
| Skin | **Skin tone** | 0 to 1 | 0.45 | Light / Deep |
| Skin | **Undertone strength** | 0 to 1 | 0.50 | Subtle / Strong |
| Skin | **Undertone** | Cool, Neutral, Warm, Olive | Neutral | |
| Skin features | **Freckles** | 0 to 1 | 0 | None / Many |
| Skin features | **Vitiligo** | 0 to 1 | 0 | None / Extensive |
| Skin features | **Birthmarks** | 0 to 1 | 0 | None / Several |
| Skin features | **Scars** | 0 to 1 | 0 | None / Many |
| Skin features | **Blush** | 0 to 1 | 0.20 | None / Strong |
| Skin features | **Stretch marks** | 0 to 1 | 0 | None / Many |
| Body hair | **Arms**, **Legs**, **Chest**, **Abdomen**, **Back**, **Face** | 0 to 1 each | 0 | None / Dense |

## Hair

| Control | Range or options | Default | Ends |
| --- | --- | --- | --- |
| **Length** | 0 to 1 | 0.50 | Short / Long |
| **Volume** | 0 to 1 | 0.50 | Flat / Full |
| **Coil definition** | 0 to 1 | 0.60 | Picked out / Defined |
| **Clump size** | 0 to 1 | 0.50 | Fine / Chunky |
| **Shrinkage** | 0 to 1 | 0.50 | Stretched / Shrunk |
| **Parting** | -1 to 1 | 0.55 | Right / Left |
| **Fringe** | 0 to 1 | 0.35 | Swept back / Forward |
| **Volume on top** | -1 to 1 | 0.20 | Fuller sides / Fuller top |
| **Length in front** | -1 to 1 | 0 | Shorter / Longer |
| **Hair darkness** | 0 to 1 | 0.60 | Light / Dark |
| **Hair warmth** | 0 to 1 | 0.15 | Ash / Red |
| **Gray** | 0 to 1 | 0 | None / White |
| **Eyebrows** | 0 to 1 | 0.50 | Sparse / Thick |
| **Hair style** | Bald, Buzz cut, Short, Long, Curly, Coily, Braids, Locs, Ponytail, Bun, Box braids, Cornrows, Twists, Bantu knots, Afro puffs | Short | |
| **Facial hair** | None, Stubble, Mustache, Goatee, Short beard, Full beard | None | |
| **Dyed hair** (checkbox) | | Off | |
| **Dye colour** | | A violet (140, 51, 166); used only with **Dyed hair** | |

**Hair darkness**, **Hair warmth** and **Gray** colour the hair, brows,
beard and body hair together. Hair from the **Wear** section replaces
**Hair style**.

## Limbs

| Control | Options | Default |
| --- | --- | --- |
| **Left arm**, **Right arm** | Full, Ends at the wrist, Ends at the elbow, Ends at the shoulder | Full |
| **Left leg**, **Right leg** | Full, Ends at the ankle, Ends at the knee, Ends at the hip | Full |
| **Left arm prosthesis** ... **Right leg prosthesis** (checkboxes) | | Off |
| **Left arm prosthesis** ... **Right leg prosthesis** (colours) | | A light grey (158, 163, 173) |

The checkbox and the colour of a limb share its label: the checkbox
comes first. A prosthesis shows only on a limb that isn't **Full**.

## Accessories

| Control | Options | Default |
| --- | --- | --- |
| **Glasses** | None, Round, Rectangular | None |
| **Hearing aids** | None, Left ear, Right ear, Both ears | None |
| **Glasses frame** (colour) | | A near black (31, 26, 26) |
| **Hearing aids** (colour) | | A light beige (204, 179, 158) |

## Clothing

| Control | Default | What it does |
| --- | --- | --- |
| **May appear unclothed** | Off | Shown only on adult bodies in a project with **Allow nudity** on. Lets this character show anatomical detail when the player has also turned nudity on. |
| **Underwear top** | Off | Adds a top to the underwear drawn over bodies without anatomy. Shown only in a project with **Underwear on bodies** on (**Project Settings**), where bodies wear briefs under their clothes; without nudity allowed for the character. |
| **T-shirt**, **Long sleeves**, **Shorts**, **Trousers**, **Skirt**, **Shoes**, **Coat** | Off | A checkbox per garment. Ticking one adds it in a slate blue (102, 115, 140). |
| **NAME colour** | | Shown for each garment that is on. |
| **NAME fabric** | Default | Default, Knit, Weave, Denim, Leather, Linen. Default is the garment's own: knit for tops, denim for trousers, weave for shorts and the coat, linen for the skirt, leather for shoes. |

Garments are drawn inner to outer: the T-shirt, long sleeves, shorts,
trousers and shoes first, then the skirt and the coat over them.

## Rendering

| Control | Options | Default | What it does |
| --- | --- | --- | --- |
| **Shading** | Soft, Toon | Soft | The skin's lighting: soft, or flat toon bands. |
| **Live shape morphs** | checkbox | Off | Face and body sliders that only reshape the skin become shape keys, so a game that changes them while it runs doesn't rebuild the character. The panel's own previews always work this way. |
| **Bone-aligned rest** | checkbox | Off | Gives the skeleton Blender-style bone orientations, for tools that expect them. Clips play the same either way. |

## Parts {#parts}

:::shot look-character-panel-parts
The Character panel scrolled to the Parts section: Pointed ears, Goat legs, Horns (ticked, with Horns length, Horns curl and Horns colour under it) and Tail, each with its kind beside it, and the Wear section below
caption: Parts and Wear, with Horns on.
:::

A checkbox per body part installed with the engine, in id order, with
what kind of part it is beside it.

| Part | Kind shown | Settings while it's on |
| --- | --- | --- |
| **Pointed ears** | Replaces ear l | **Pointed ears point** (0 to 1, default 0.50) |
| **Goat legs** | Replaces knee l | none; the hooves are drawn in a dark horn colour |
| **Horns** | Add-on | **Horns length** (0 to 1, default 0.40), **Horns curl** (-1 to 1, default 0), **Horns colour** (default 199, 184, 158) |
| **Tail** | Replaces sacrum | none; the tail swings with the body |

*Replaces* means the part takes the place of the body past that point
(the note names the left side; mirrored parts replace both); an *Add-on*
sits on the body's surface. A part that can't be worn with
something the character has is greyed out, and the note beside it says
what ticking it takes off (*Takes off Shoes 02*, say). You can still tick it.
Goat legs take off shoes, both the **Shoes** garment and worn shoes.

A part the character names but this install doesn't have is listed as
*Not installed*; it stays in the file. With no parts installed the section
says *No parts installed*.

## Wear {#wear}

A checkbox per clothing or hair item installed with the engine, with its
kind beside it (*Clothing*, *Hair*, *Eyebrows*, *Eyelashes*), greyed out
with a note when a part on the character would come off. While an item
is on, **NAME tint** multiplies its colours; white (the default) keeps
them. Hair and eyebrows items take the character's hair colour first.

| Item | Kind |
| --- | --- |
| **Bob 02**, **Long 01**, **ponytail 01**, **Short 03** | Hair |
| **Female Sport Suit 01**, **Male Casual Suit 06** | Clothing |
| **Shoes 02**, **Shoes 03** | Clothing |

The list is in id order, so hair and clothing are mixed.

Worn hair replaces **Hair style**. The body under worn clothes isn't
drawn, and garments under them are trimmed to the item's edge.

## Retarget a clip

The last section plays a clip made for another rig on the character.

| Control | Default | What it does |
| --- | --- | --- |
| *Pick a clip...* | | Every clip of every skinned model in the project. |
| **Fit limb lengths** | On | Scales the motion to the character's arm and leg lengths. |
| **Plant feet** | On | Keeps feet that touch the ground in place, rolling heel to toe. |
| **Plant hands** | Off | Keeps hands that touch something in place. |
| *new clip name* | *CLIP_retargeted* | The new clip's name. |
| **Retarget** | | Makes the clip for the character skeleton (one undo step). The panel says how many bones it matched and dropped. |

## Related

- [The character creator](look/characters): the guide.
- [Reference > File formats](reference/formats#kchar): the `.kchar` file.
- [Animation graphs](look/anim-graphs): play clips on characters.
