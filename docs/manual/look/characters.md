---
title: The character creator
summary: Make characters in the editor's Character panel, put them in your scenes, give one to the player, and vary your NPCs with a short script.
time: 30 minutes
needs: The example project (examples/jac) open in the editor
---

You don't model Klytotech's characters: you design them with sliders. A
character is a list of settings (height, build, face, skin, hair,
clothes) that the engine turns into a rigged, textured, animatable body.
In this guide you'll make a character in the **Character** panel, place
it in a scene, give it to the player, and write a small script that gives
a crowd of villagers different looks.

:::shot characters
Seven characters made with the creator standing in a row on the grass of the Meadow, with different body shapes, ages, skin tones, hair styles, clothes, a prosthetic leg and glasses
caption: Characters from one base: every body here shares one skeleton, so every animation plays on all of them.
:::

## How bodies are described

Read this once; the panel's controls follow from it.

- **Presentation is a slider, not a category.** **Presentation** runs
  from *Feminine* to *Masculine*. It is the only control with
  gendered-looking end labels, and no other control is set or randomised
  from it.
- **Controls are named for shapes.** "Hip width", "Ribcage width",
  "Chest size": nothing is labelled by sex or gender, and nothing picks
  pronouns or a voice.
- **Anatomy is optional.** Chest form exists only on adult bodies (18 and
  over). Anatomical detail exists only when the project allows it, the
  player opted in, and the character allows it.
- **One skeleton.** Every character has the same bones (`Hips`, `Spine`,
  `LeftArm`, `LeftForeArm`, `LeftUpLeg`, ... with `Root` at the floor),
  so one animation clip plays on every body.

## Make a character

A character you'll reuse (the hero, a shopkeeper, a template for
villagers) lives in its own file, a **character asset**, in your
project's `assets/characters/` folder. It works like a prefab: every
entity that uses it gets its look.

:::steps
### Open the Character panel
Choose **View > Character**. At the top of the panel are the
**Character asset** field, a *new character name* box and the **New
Character** button. (To open a character asset you already have, pick
it in **Character asset**, or double-click it in the **Assets** panel.)

### Create the character
Type a name, for example `hero`, and click **New Character**. The panel
says *New character assets/characters/hero.kchar* and opens it: under
the buttons it reads *Editing assets/characters/hero.kchar*, and below
that are the **Randomize** button, a front view of the character and a
collapsible section per group of controls.

The character starts from the same neutral defaults every time, with a
**Seed** of its own (taken from the name) that places small details
such as freckles and birthmarks.

### Shape the body
Open the **Body** section and drag **Presentation**, **Height**, **Age**,
**Frame width**, **Muscle** and **Body fat**. Each slider shows its two
end labels under it. Height is in metres, age in years. The front view
updates as you drag, and each drag is one undo step (**Edit > Undo**,
Ctrl+Z).

:::shot look-characters-panel
The Character panel beside the viewport: the Character asset and New Character row, the Randomize and Save as preset toolbar, the front view of a default character, and the Body section with its sliders
caption: A default character in the Character panel. The viewport shows the same character where the entity stands.
:::

### Work through the other sections
Open **Proportions**, **Fat distribution**, the face sections (**Face**,
**Eyes**, **Brows**, **Nose**, **Mouth**, **Ears**, **Jaw and chin**,
**Cheeks**), then **Skin**, **Skin features**, **Body hair** and
**Hair**. [Every control](look/characters#the-controls) is listed at the
end of this page.

In **Hair**, pick a **Hair style** (Bald, Buzz cut, Short, Long, Curly,
Coily, Braids, Locs, Ponytail, Bun, Box braids, Cornrows, Twists, Bantu
knots, Afro puffs) and **Facial hair**, then set **Hair darkness**,
**Hair warmth** and **Gray**, or tick **Dyed hair** and pick a **Dye
colour**.

### Parts and wear
Open **Parts** to give the body something a human base doesn't have:
pointed ears, horns, a tail. Tick a part and a slider for each of its
settings appears under it (**Horns length**, say), with a colour for
parts that have their own (**Horns colour**). A part is shaped from the
body, so it fits every build, age and face, and it moves with every
animation.

Open **Wear** for modelled clothes and hair: outfits, shoes and haircuts.
Tick an item and its tint appears under it (**Bob 02 tint**: white keeps
the item's own colours). Worn hair replaces the **Hair style**, and the
skin under worn clothes isn't drawn.

### Limbs and accessories
In **Limbs**, each arm and leg can be *Full* or end at the wrist, elbow or
shoulder (arms) or the ankle, knee or hip (legs). Tick **Left leg
prosthesis** (and so on) to give the limb a prosthesis, and pick its
colour. The skeleton keeps every bone, so animations play the same.

In **Accessories**, pick **Glasses** (None, Round, Rectangular) and
**Hearing aids** (None, Left ear, Right ear, Both ears) and their colours.

### Dress the character
**Clothing** lists the garments as checkboxes: T-shirt, Long sleeves,
Shorts, Trousers, Skirt, Shoes and Coat. Tick one and a colour for it
appears (**Trousers colour**) with its fabric beside it (**Trousers
fabric**: Knit, Weave, Denim, Leather or Linen). Garments fit any body.
Under worn clothes from **Wear**, the parts of a garment the worn item
covers aren't drawn, and the rest stays under the item's edge. Over a part
that replaces the body, such as goat legs, they aren't drawn either:
trousers end at the knee, and shoes come off. Worn clothes do the same: a
suit's trousers end at a goat knee, and it leaves a hole for a tail.

### Try Randomize
Click **Randomize**. Body, face, skin, hair and clothing are redrawn, each
independently; limb differences and the character's content settings are
never changed. It is one undo step, so Ctrl+Z brings the previous look
back.

:::compare look-characters-panel look-characters-randomized
The Character panel and viewport before and after clicking Randomize on a default character
caption: Randomize redraws body, face, skin, hair and clothing independently.
:::

### Save it
Choose **File > Save All** (Ctrl+Shift+S). An unsaved character shows
`*` after its name in the panel. Click **Close** when you're done (it
saves the character too); the panel goes back to editing the selected
entity.
:::

To edit a character asset later, pick it in the **Character asset**
field.

## Put a character in a scene

There are two ways to give an entity a body.

**Use a character asset** (the prefab way). Select the entity, click
**Add Component** in the **Inspector**, add **Character Asset** and pick
the `.kchar` in its **Asset** field (or drag it there from the **Assets**
panel). The viewport draws the character where the entity stands. Every
entity that names the same asset gets the same look, and changing the
asset changes all of them, in the viewport and in the game.

**Give the entity a character of its own** (a one-off). Select the
entity, and the Character panel says *The selected entity has no
character.* Click **Add character**: the entity gets its own settings,
saved with the zone, and the panel edits them directly.

:::steps
### Create an entity
Choose **Edit > Create Entity** (Ctrl+N). A new entity named `Entity`
appears in the **Outliner**, 10 m in front of the camera, and is
selected.

### Add a character
In the Character panel, click **Add character**. The viewport draws a
default character where the entity stands.

### Load a preset
The **Presets:** row lists every character asset in
`assets/characters/` as a button (in the example: `jac`). Click **jac**
and the entity takes Jac's look (one undo step). Change it as you like;
the asset itself isn't touched.

### Keep a look you like
To turn this entity's look into a reusable asset, type a name in the
*preset name* box and click **Save as preset**. The panel says *Saved
assets/characters/NAME.kchar* and the new preset appears in the row.

### Save the zone
Click in the viewport and choose **File > Save** (Ctrl+S), or **File >
Save All**. The character's settings are saved with the entity.
:::

## Give the player a look

The player is created by the engine when the game starts, so you don't
place it in a zone. Pick its look in the project instead:

:::steps
### Open Project Settings
Choose **File > Project Settings...**.

### Pick the player character
In the **Project** section, set **Player character** to a character
asset, for example `characters/hero.kchar`. Save with **File > Save
All**.

### Play
Choose **Play > Play** (F5). The player appears with your character's
look.
:::

While **Play** runs, saving a character asset updates every character
that uses it, unless the game has changed that character since it
loaded it.

:::note
**The example sets its look from a script.** `examples/jac` leaves
**Player character** empty; its `JacController` script gives the player
`characters/jac.kchar` when it starts. Either way works; Project Settings
needs no code.
:::

## Different looks for a crowd

Scripts can give an entity a look too. This one gives each villager one
of three character assets, picked with `kly_random_int`. Script random
numbers are the same in every run, so a villager always gets the same
look, in every run and every replay.

:::snippet snippets/look-characters-villager.c#script
:::

:::steps
### Create the script
Select an entity, click **Add Component** in the Inspector and choose
**New Script...**. Type `Villager` and press Enter. The **Code** panel
opens `scripts/Villager.c`; replace its text with the script above and
save (Ctrl+S). The editor builds it and adds the **Villager** component to
the entity.

### Pick the looks
In the Inspector, set **Look A**, **Look B** and **Look C** to three
character assets (make them with **New Character**, or **Save as
preset** from three randomized characters).

### Add it to every villager
Select each villager and add the **Villager** component (under
*Scripts* in **Add Component**). Leave **Character Asset** off them:
the script skips an entity that already has one.

### Play
Press **Play** (F5). Each villager appears with one of the three looks.
:::

A script can also change a look later: `kly_set_look(s, e, asset)` gives
an entity a character asset's look, and `kly_copy_look(s, dst, src)`
copies another character's. The entity is rebuilt by the next frame.

## Content settings

Anatomical content is off unless a project turns it on. In **File >
Project Settings...**, under **Project**:

- **Allow nudity** allows anatomical detail at all. The game then gets a
  player setting, **Nudity** (in the *Content* category of the game's
  options, off by default). Detail is shown only when the project allows
  it, the player turned the setting on, the character's **May appear
  unclothed** is ticked, and the body is an adult's. Otherwise the body
  is a smooth surface.
- **Allow young ages** lets **Age** go below 18 (down to 6). Anatomy
  controls disappear as soon as the age is under 18, and any anatomy
  settings are cleared.

The editor shows you what a player who opted in would see: with **Allow
nudity** on, the Character panel shows the **Genitals** section and
**May appear unclothed** on adult bodies; with it off, never.

## Expressions, animation and materials

**Expressions.** Every character has the 52 standard ARKit face shapes
(`eyeBlinkLeft`, `jawOpen`, `mouthSmileLeft`, ...) as shape keys. Select
a character and open **View > Shape Keys** to try them; key them in a
clip like any shape key, or blend clips of them in an
[animation graph](look/anim-graphs).

**Animation.** Any clip made for the character skeleton plays on every
character. Clips made for another rig (a Mixamo download, your own
Blender armature) have different bone names and rest poses.

To use such a clip, select the character and open **Retarget a clip** at
the bottom of the **Character** panel. Pick the model's clip, tick
**Fit limb lengths**, **Plant feet** or **Plant hands**, name the new clip
and click **Retarget**. The editor makes a project clip for the
character skeleton (Blender, Rigify, Mixamo, Unreal and Unity humanoid
rigs are recognised); **Edit > Undo** removes it. Clips keyed on the
character skeleton itself need no conversion.

Faces are modelled down to their small forms: each ear has its rim, the
ridge inside it, its bowl and its lobe, and the lids' creases, the lips'
edges and the nose's wings stay crisp in close-ups.

Characters hold their shape as they move. Elbows, knees, shoulders and
hips keep their volume through the whole bend, and a twisted forearm turns
evenly from the elbow to the wrist, whichever bone the clip twists. Long
hair, ponytails, buns, afro puffs and bantu knots swing and bounce on
their own, and a long beard moves with the throat and chest, not the jaw.

Sculpted hair is modelled in locks that can lie over each other and
curl under, and loose ends, hanging locks and a ponytail's tail grow out
of the hair without a seam. Short and long cuts have a few locks of
their own at the front that follow the parting. A full beard is shaped
underneath as well, rising back to the throat.

Far from the camera, sculpted hair switches to simpler versions of
itself. The switch fades over a quarter of a second instead of popping,
and the editor's viewport shows the same versions a game would.

**Materials.** To draw parts of a character with your own
[shader-graph materials](look/shader-graphs), add **Character
Materials** in the Inspector and pick a material for any of its regions:
**Skin**, **Eyes**, **Mouth**, **Teeth**, **Tongue**, **Hair**,
**Garments**, **Accessories**. An empty region keeps the built-in look.

## A creator screen for players

The engine also has a character creator for players, built on the same
controls: tabs, sliders with both end labels, swatches, presets,
**Randomize**, **Undo**, **Redo**, and a turning 3D preview with poses and
expressions. It works with mouse, touch, keyboard and gamepad.

A script opens it for an entity with `kly_open_character_creator(s, e)`.
The game's input goes to the creator until the player presses **Done**
or **Cancel**; on **Done** the entity takes the new look, and
`kly_character_created` is true for one tick. Replays record the result.

## The controls {#the-controls}

Sliders:

| Section | Controls (ends) |
| --- | --- |
| Body | Presentation (Feminine / Masculine), Height (Short / Tall, 1.40-2.10 m), Age (Younger / Older), Frame width, Muscle (Soft / Muscular), Body fat (Lean / Heavy), Posture (Slouched / Upright) |
| Proportions | Shoulder width, Ribcage width, Waist width, Hip width, Torso length, Leg length, Arm length, Neck length, Neck thickness, Head size, Hand size, Foot size |
| Fat distribution | Abdomen, Hips and seat, Thighs, Upper arms, Face fullness |
| Face | Face width, Face length, Mid-face projection (Flat / Forward), Face breadth (Narrow / Broad), Feature width (Fine / Wide) |
| Eyes | Eye size, Eye spacing, Eye height, Eye tilt, Upper eyelid (Smooth / Creased), Resting gaze (Level / Lowered) |
| Brows | Brow height, Brow ridge |
| Nose | Nose width, Nose length, Nose bridge, Nose tip |
| Mouth | Mouth width, Upper lip, Lower lip, Mouth height |
| Ears | Ear size, Ear angle (Flat / Protruding), Ear point (Round / Pointed) |
| Jaw and chin | Jaw width, Chin length, Chin width (Pointed / Square) |
| Cheeks | Cheekbones, Cheeks (Hollow / Full) |
| Chest (adult bodies) | Chest size (Flat / Full), Chest shape (Round / Low) |
| Genitals (adult, nudity allowed) | Size |
| Skin | Skin tone (Light / Deep), Undertone strength |
| Skin features | Freckles, Vitiligo, Birthmarks, Scars, Blush, Stretch marks |
| Body hair | Arms, Legs, Chest, Abdomen, Back, Face (None / Dense) |
| Hair | Length, Volume, Coil definition, Clump size, Shrinkage, Hair darkness, Hair warmth (Ash / Red), Gray, Eyebrows |

The last three Face sliders reshape the whole head together.
**Mid-face projection** brings the nose, lips and chin forward or sets
them back against the forehead and cheeks. **Face breadth** widens the
cheeks and jaw and makes the head shorter from front to back.
**Feature width** widens the nose wings and fills the lips.

Choices, checkboxes and colours:

| Section | Controls |
| --- | --- |
| Skin | Undertone (Cool, Neutral, Warm, Olive) |
| Eyes | Iris colour, Different iris colours, Right iris colour |
| Hair | Hair style, Facial hair, Dyed hair, Dye colour |
| Limbs | Left / Right arm, Left / Right leg, a prosthesis checkbox and colour per limb |
| Accessories | Glasses, Glasses frame, Hearing aids and their colour |
| Clothing | the garments and their colours, Underwear top, May appear unclothed (adult, nudity allowed) |
| Parts | a checkbox per installed part (ears, horns, tails), a slider per setting it has, its colour |
| Wear | a checkbox per installed clothing or hair item, its tint |
| Genitals | Genitals (None, Vulva, Penis), Form (Form 1-3) |
| Rendering | Shading (Soft, Toon), Live shape morphs, Bone-aligned rest |

**Parts** and **Wear** list the parts and wear that come with the engine
(they are cooked into your project with the character base), with what
kind of item each is. An item that can't be worn with something the
character already has is greyed out and says what it would take off.
You can still tick it: it replaces the other item. In the game's creator
screen, parts are on the **Body** tab and wear on the **Clothing** tab.

Skin tone walks through measured skin colours, spaced so equal steps look
equally different; the undertone shifts the hue on top.

The **Rendering** options are technical. **Shading** picks a soft or a
toon look. **Live shape morphs** makes face and body changes cheaper to
apply while the game runs (the player creator turns it on for its
preview). It covers the sliders that only reshape the skin. Sliders that
move the skeleton rebuild the character either way: everything in
**Body**, everything in **Proportions** but **Ribcage width**, **Waist
width** and **Neck thickness**, all of **Face**, **Eye size**, **Eye
spacing**, **Eye height** and **Jaw width**. **Bone-aligned rest** gives
the skeleton Blender-style bone orientations; leave it off unless a tool
you use needs them.

:::note
**Fabric isn't in the panel.** Each garment has a fabric (default, knit,
weave, denim, leather, linen), but the Character panel doesn't show it:
it can only be set in the `.kchar` file
([Reference > File formats](reference/formats#kchar)).
:::

## Troubleshooting

**A grey mannequin stands where the character should be.** The engine is
still loading the character base, which takes a moment the first time a
character is needed. The real character replaces the mannequin when it
is ready. If the mannequin stays, the Console says there is no
character base or that it is unreadable: the editor's install is missing
its `share/klytotech/character` folder, so reinstall the editor.
**Build Game** includes the base in your game.

**New Character says *Character names use letters, digits, spaces, - and
_*.** The name is empty, longer than 60 characters, or has another
character in it. **Save as preset** says the same for preset names.

**New Character says *assets/characters/NAME.kchar already exists*.** Pick
the existing one in **Character asset**, or choose another name.

**An entity with a Character Asset doesn't follow the asset.** It also
has a character of its own (the Character panel shows its controls when
you select it), which wins. Remove its **Character** component in the
Inspector.

**The Genitals section never appears.** **Allow nudity** is off in
Project Settings, or the body is under 18.

**The Console says `character asset ...: kchar: N value(s) corrected`.**
The file had values out of range (edited by hand, or made for a project
that allowed young ages). The corrected values are used; open the asset
in the Character panel and save it to clean it up.

**Sliders feel slow with long hair.** Long hair makes each change more
work. See [Known issues](reference/known-issues) for current timings and
the creator's open work.

## Next

- [Animation graphs](look/anim-graphs): make characters walk, wave and
  react.
- [Import from Blender](look/blender): bring in clips and models.
- [Shader-graph materials](look/shader-graphs): give a character region a
  material of your own.
- [6. Jac's character](walkthrough/character): the walkthrough's version
  of this page.
- [Reference > File formats](reference/formats#kchar): the `.kchar` file.
