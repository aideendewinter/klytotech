---
title: The character creator
summary: Design characters in the editor's Character panel (body, face, skin, hair, clothes, parts and wear), put them in your scenes, give one to the player, and let players make their own.
time: 40 minutes
needs: The example project (examples/jac) open in the editor
---

You don't model Klytotech's characters: you design them with sliders. A
character is a list of settings (height, build, face, skin, hair,
clothes) that the engine turns into a rigged, textured body that every
animation plays on. In this guide you make a character in the
**Character** panel, place it in a scene, give it to the player, vary a
crowd with a short script, and open the creator for players in your game.

:::shot characters
Seven characters made with the creator standing in a row on the grass of the Meadow, with different body shapes, ages, skin tones, hair styles, clothes, a prosthetic leg and glasses
caption: Characters from one base: every body here shares one skeleton, so every animation plays on all of them.
:::

Every control, with its range and default, is listed in
[The Character panel](look/character-panel). This page shows how to use
them.

## How bodies are described

Read this once; the panel's controls follow from it.

- **One base body.** Every character is the same body, reshaped. It is
  built from the MakeHuman base mesh, with modelled hands, feet, ears and
  a full face, and it has one skeleton (`Hips`, `Spine`, `LeftArm`,
  `LeftForeArm`, `LeftUpLeg`, ... with `Root` at the floor). So one
  animation clip plays on every body.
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
- **Parts and wear fit every body.** Parts (pointed ears, horns, a tail,
  goat legs) and wear (modelled clothes and haircuts) are fitted to the
  base, so they follow every slider, expression and animation.

## Make a character

A character you'll reuse (the hero, a shopkeeper, a template for
villagers) lives in its own file, a **character asset**, in your
project's `assets/characters/` folder. It works like a prefab: every
entity that uses it gets its look.

:::steps
### Open the Character panel
Choose **View > Character**. It docks beside the **Inspector**. At the
top are the **Character asset** field, a *new character name* box and the
**New Character** button. (To open a character asset you already have,
pick it in **Character asset**, or double-click it in the **Assets**
panel.)

### Create the character
Type a name, for example `hero`, and click **New Character**. The panel
says *New character assets/characters/hero.kchar* and opens it: under the
buttons it reads *Editing assets/characters/hero.kchar*. Below that are
the **Randomize** button, a front view of the character, the **Seed**
and a section per group of controls.

The character starts from the same neutral defaults every time. Its
**Seed**, taken from the name, places small details such as freckles and
birthmarks; change it to move them.
:::

:::shot look-characters-panel
The Character panel beside the viewport: the Character asset and New Character row, the Randomize and Save as preset toolbar, the front view of a default character, and the Body section with its sliders
caption: A default character in the Character panel. The viewport shows the same character where the entity stands.
:::

Each of the next sections is one part of the panel. Every edit shows in
the front view and the viewport at once, and each drag is one undo step
(**Edit > Undo**, Ctrl+Z).

## Shape the body

The **Body** section holds the big controls, the ones that change the
whole figure:

- **Presentation** blends the body between its feminine and masculine
  shapes.
- **Age** runs from 18 to 90 years, and the body changes with it as
  people do.
- **Muscle** and **Body fat** set the build. Together with presentation
  and age they reshape everything at once, from the face to the feet.
- **Height** is in metres, from 1.40 to 2.10. It is the height of a young
  adult with this build; age and build change it a little.
- **Frame width** widens the whole frame, and **Posture** stands the body
  up straight or lets it slouch.

Then fine-tune in **Proportions** (shoulders, ribcage, waist, hips, the
lengths of torso, legs, arms and neck, the size of head, hands and feet)
and **Fat distribution** (where the body carries its fat: abdomen, hips
and seat, thighs, upper arms, face).

:::note
**Some sliders rebuild the character.** The **Body** sliders, most of
**Proportions** and the head's overall shape (**Face width**, **Face
length**, the three variation sliders, **Eye size**, **Eye spacing**,
**Eye height**, **Jaw width**) move the skeleton, so the character is
rebuilt as you drag. Expressions and fine face detail catch up a few
frames after you let go.
:::

## Shape the face

The face sections each cover one feature: **Face**, **Eyes**, **Brows**,
**Nose**, **Mouth**, **Ears**, **Jaw and chin** and **Cheeks**. Every
slider is named for the shape it changes, with both ends under it
(*Narrow* and *Wide*, *Low* and *High*).

The last three sliders in **Face** reshape the whole head together, to
give characters faces of their own quickly:

- **Mid-face projection** brings the nose, lips and chin forward, or sets
  them back against the forehead and cheeks.
- **Face breadth** widens the cheeks and jaw and makes the head shorter
  from front to back.
- **Feature width** widens the nose's wings and fills the lips.

In **Eyes**, **Resting gaze** sets how far the eyes look down when
nothing turns them, from *Level* to a calm *Lowered*. Pick the eye colour
with **Iris colour**; tick **Different iris colours** to give the right
eye its own (**Right iris colour**).

:::shot look-character-panel-face
The Character panel scrolled to the face sections: Face with its five sliders, Eyes with Resting gaze and the iris colours, Brows and Nose
caption: The face sections. Every slider names both its ends.
:::

## Skin

In **Skin**, **Skin tone** walks through measured human skin colours
from *Light* to *Deep*, spaced so equal steps look equally different.
**Undertone** (Cool, Neutral, Warm, Olive) shifts the hue on top, and
**Undertone strength** sets how much.

**Skin features** adds freckles, vitiligo, birthmarks, scars, blush and
stretch marks; the **Seed** decides where they fall. **Body hair** sets
the density on the arms, legs, chest, abdomen, back and face, for any
body.

## Hair, beards and brows

The **Hair** section builds the hair from a style and sliders:

:::steps
### Pick a style
Choose a **Hair style**: Bald, Buzz cut, Short, Long, Curly, Coily,
Braids, Locs, Ponytail, Bun, Box braids, Cornrows, Twists, Bantu knots or
Afro puffs.

### Shape it
**Length**, **Volume**, **Fringe**, **Parting**, **Volume on top** and
**Length in front** shape the cut. **Coil definition**, **Clump size**
and **Shrinkage** shape curls and coils.

### Colour it
**Hair darkness**, **Hair warmth** (*Ash* to *Red*) and **Gray** give a
natural colour; it colours the brows, beard and body hair too. For any
other colour, tick **Dyed hair** and pick a **Dye colour**.

### Add a beard and set the brows
Choose **Facial hair**: None, Stubble, Mustache, Goatee, Short beard or
Full beard. **Eyebrows** sets how thick the brows are, from *Sparse* to
*Thick*.
:::

Long hair, ponytails, buns, afro puffs and bantu knots swing as the
character moves, in the editor's viewport as in the game. Far from the
camera the hair switches to simpler versions of itself, fading over a
quarter of a second.

:::shot look-character-panel-hair
The Character panel scrolled to the Hair section: the sliders from Length to Eyebrows, Hair style, Facial hair, Dyed hair and Dye colour
caption: The Hair section.
:::

You can also give a character a modelled haircut from **Wear** (below).
It replaces the hair style.

## Clothes and shoes

The **Clothing** section lists the built-in garments as checkboxes:
**T-shirt**, **Long sleeves**, **Shorts**, **Trousers**, **Skirt**,
**Shoes** and **Coat**.

:::steps
### Put a garment on
Tick **Trousers**. Two rows appear under it: **Trousers colour** and
**Trousers fabric**.

### Colour it
Click the **Trousers colour** swatch and pick a colour.

### Pick a fabric
**Trousers fabric** is Default, Knit, Weave, Denim, Leather or Linen.
Default is the garment's own: denim for trousers, knit for tops, a plain
weave for shorts and the coat, linen for the skirt, leather for shoes.
:::

Garments fit any body and layer from the inside out: tops, trousers and
shoes first, the skirt and the coat over them.

:::shot look-character-panel-clothing
The Character panel scrolled to the Clothing section with T-shirt, Trousers and Shoes ticked, each with its colour and fabric rows
caption: Garments, each with its colour and fabric.
:::

## Parts

The **Parts** section gives a body something the human base doesn't
have. Each part fits every build, age and face, and moves with every
animation.

| Part | What it does | Settings |
| --- | --- | --- |
| **Pointed ears** | Replaces both ears with long pointed ones. | **Pointed ears point**: how long the point is. |
| **Goat legs** | Replaces the legs from the knees down with goat legs and hooves. | none |
| **Horns** | Adds two horns to the head. | **Horns length**, **Horns curl**, **Horns colour**. |
| **Tail** | Adds a tail at the base of the spine that swings as the character moves. | none |

Tick a part to put it on; its settings appear under it. Beside each part
the panel says what it is: *Add-on* (it sits on the body) or *Replaces*
and where (it takes the body's place from there).

:::shot look-characters-parts
Four characters in the Meadow, each with one part: pointed ears, horns, goat legs with hooves and a tail
caption: The four parts that come with the engine, each on a different body.
:::

Some parts can't be worn with something else: goat legs and shoes don't
go together, for example. Such a part is greyed out, and the note beside
it says what it would take off (*Takes off ...*). You can still tick it:
it replaces the other item. Clothes over a part that replaces the body
are cut round it, so trousers over goat legs end at the knee.

**Pointed ears** has a **point** setting of its own for how far the
ear comes to a point. Characters saved before it came in with an ear
point value get the part with that point when they are opened.

## Wear

The **Wear** section lists modelled clothes and haircuts that come with
the engine: two outfits, two pairs of shoes and four haircuts. Tick an
item to put it on. Its tint appears under it (**NAME tint**): white keeps
the item's own colours, any other colour tints it.

- Worn hair replaces the **Hair style** and takes the character's hair
  colour (**Hair darkness**, **Hair warmth**, grey and dye), whatever
  colour the item was painted in; its tint then works on that colour.
- The body under worn clothes isn't drawn, and garments from
  **Clothing** under them are trimmed to the item's edge.
- An item that would take off a part is greyed out, with a note.

:::shot look-characters-wear
Characters in the Meadow wearing modelled clothes and haircuts from the Wear section
caption: Wear: modelled outfits and haircuts, fitted to each body.
:::

## Limbs and accessories

In **Limbs**, each arm and leg can be *Full* or end at the wrist, elbow
or shoulder (arms), or the ankle, knee or hip (legs). Tick **Left leg
prosthesis** (and so on) to give that limb a prosthesis, and pick its
colour in the row of the same name below. The skeleton keeps every bone,
so animations play the same.

In **Accessories**, pick **Glasses** (None, Round, Rectangular) and
**Hearing aids** (None, Left ear, Right ear, Both ears), and their
colours.

## Try Randomize

Click **Randomize**. Body, face, skin, hair and clothing are redrawn,
each independently; limb differences and **May appear unclothed** are
never changed. It is one undo step, so Ctrl+Z brings the previous look
back.

:::compare look-characters-panel look-characters-randomized
The Character panel and viewport before and after clicking Randomize on a default character
caption: Randomize redraws body, face, skin, hair and clothing independently.
:::

## Save it

Choose **File > Save All** (Ctrl+Shift+S). An unsaved character shows `*`
after its name in the panel. Click **Close** when you're done (it saves
the character too); the panel goes back to editing the selected entity.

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
that uses it, unless the game has changed that character since it loaded
it.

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
*Scripts* in **Add Component**). Leave **Character Asset** off them: the
script skips an entity that already has one.

### Play
Press **Play** (F5). Each villager appears with one of the three looks.
:::

A script can also change a look later: `kly_set_look(s, e, asset)` gives
an entity a character asset's look, and `kly_copy_look(s, dst, src)`
copies another character's. The entity is rebuilt by the next frame.

## Expressions

Every character has the 52 standard face shapes used for facial capture
and lip sync, with the names Apple's ARKit gives them: `eyeBlinkLeft`,
`jawOpen`, `mouthSmileLeft`, `browInnerUp` and so on. The jaw opens on
its hinge with the teeth and tongue, and lips and lids are kept from
passing through each other when shapes are combined.

:::shot look-characters-expressions
Four close-ups of Jac's face side by side: neutral, smiling, surprised with raised brows and open jaw, and blinking
caption: Neutral, smile, surprise and blink, made from the standard face shapes.
:::

Expressions play from animation clips, like bones: a clip that animates
a shape key by one of these names plays it on any character. Make the
clips in Blender (shape keys with these names) or with a facial capture
app, import them, and play them with an **Anim Player** or blend them in
an [animation graph](look/anim-graphs). The player creator's preview
shows four of them (below).

To see one in the editor, pick it in the Character panel's
**Expression** list, under the front view, and set **Expression
strength**. The front view and the character in the viewport both show
it. It is only a preview: it isn't saved with the character.

A script sets an expression on a character entity with
`kly_set_expression(s, e, "mouthSmileLeft", 0.8f)`, between 0 and 1;
`NAN` as the weight hands the shape back to its clips. The weight stays
until it is changed, and replays record it like any other script call.

## Animation

Any clip made for the character skeleton plays on every character.
Clips made for another rig (a Mixamo download, your own Blender armature)
have different bone names and rest poses.

To use such a clip, select the character and open **Retarget a clip** at
the bottom of the **Character** panel. Pick the model's clip, tick **Fit
limb lengths**, **Plant feet** or **Plant hands**, name the new clip and
click **Retarget**. The editor makes a project clip for the character
skeleton (Blender, Rigify, Mixamo, Unreal and Unity humanoid rigs are
recognised); **Edit > Undo** removes it.

Characters hold their shape as they move. Elbows, knees, shoulders and
hips keep their volume through the bend, a twisted forearm turns evenly
from the elbow to the wrist, and a raised arm lifts the shoulder with it.

## Materials

To draw parts of a character with your own
[shader-graph materials](look/shader-graphs), add **Character
Materials** in the Inspector and pick a material for any of its regions:
**Skin**, **Eyes**, **Mouth**, **Teeth**, **Tongue**, **Hair**,
**Garments**, **Accessories**. An empty region keeps the built-in look.
In the panel's **Rendering** section, **Shading** switches the built-in
skin between *Soft* and *Toon*.

## Content settings

Anatomical content is off unless a project turns it on. In **File >
Project Settings...**, under **Project**:

- **Allow nudity** allows anatomical detail at all. The game then gets a
  player setting, **Nudity** (in the *Content* category of the game's
  options, off by default). Detail is shown only when the project allows
  it, the player turned the setting on, the character's **May appear
  unclothed** (in **Clothing**) is ticked, and the body is an adult's.
  Otherwise the body is a smooth surface.
- **Allow young ages** lets **Age** go below 18 (down to 6). Anatomy
  controls disappear as soon as the age is under 18, and any anatomy
  settings are cleared.
- **Underwear on bodies** draws plain briefs on every body that doesn't
  show anatomical detail, instead of a smooth surface; a character's
  **Underwear top** (in **Clothing**) adds a top. Clothes go over them.

The editor shows you what a player who opted in would see: with **Allow
nudity** on, **May appear unclothed** appears on adult bodies, and once
it is ticked, the **Genitals** section; with **Allow nudity** off, never.

## A creator screen for players

The engine also has a character creator for players, built from the same
controls. A script opens it over the game for an entity with
`kly_open_character_creator(s, e)`. The game's input goes to the creator
until the player presses **Done** or **Cancel**; on **Done** the entity
takes the new look, and `kly_character_created(s, &done)` is true for
one tick. Replays record the result.

:::shot look-characters-game-creator
The player's character creator open over the game in the Entrance Hall: the Create your character title, the tabs from Body to Anatomy, the Body page's sliders with their end labels, and the Randomize, Undo, Redo, Cancel and Done buttons
caption: The player's creator, opened from a script.
:::

The screen has:

- **Tabs**: **Body** (body, proportions, fat distribution, then the
  parts), **Face**, **Skin** (skin, skin features, body hair, shading),
  **Hair**, **Clothing** (garments, accessories, then the wear),
  **Limbs** and **Anatomy** (shown only when the body may have it).
  Colours are swatches; skin tone is a row of swatches along the tone
  scale.
- **Randomize**, **Undo**, **Redo**, **Cancel** and **Done**.
- **Presets**: the project's `assets/characters/*.kchar`, the same
  files as the Character panel's presets. Players can apply them but
  not save over them.
- The **Parts** list on the **Body** tab and the **Wear** list on the
  **Clothing** tab, as in the Character panel, once the character base
  has loaded.
- A preview: the game's view turns to the character being edited, which
  shows the look as it changes. The player turns it by dragging and
  zooms with the wheel, or with **Turn left**, **Turn right**,
  **Closer** and **Farther**; a **Pose** (Rest, Idle, Wave) and an
  **Expression** (Neutral, Smile, Surprise, Blink) play on it. On
  **Cancel** the character gets its own look back; either way its own
  animation returns when the creator closes.

It works with mouse, touch, keyboard and gamepad: every control can be
focused, left and right change a focused slider, and back cancels.
Selected choices get an outline and a text mark, never colour alone. The
rig options (**Live shape morphs**, **Bone-aligned rest**) aren't shown
to players.


## Troubleshooting

**A grey mannequin stands where the character should be.** The engine is
still loading the character base, which takes a moment the first time a
character is needed. The real character replaces the mannequin when it
is ready. If the mannequin stays, the Console says there is no character
base or that it is unreadable: the editor's install is missing its
`share/klytotech/character` folder, so reinstall the editor. **Build
Game** includes the base in your game.

**Parts or Wear says *No parts installed* or *No wear installed*.** The
same folder is missing or incomplete; reinstall the editor.

**A part or item says *Not installed*.** The character names a part or
item this install doesn't have (made with another version, or edited by
hand). It stays in the file and is left off the body.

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
Project Settings, the body is under 18, or **May appear unclothed** isn't
ticked.

**The Console says `character asset ...: kchar: N value(s) corrected`.**
The file had values out of range (edited by hand, or made for a project
that allowed young ages). The corrected values are used; open the asset
in the Character panel and save it to clean it up.

## Next

- [The Character panel](look/character-panel): every control, its range
  and default.
- [Animation graphs](look/anim-graphs): make characters walk, wave and
  react.
- [Import from Blender](look/blender): bring in clips and models.
- [Shader-graph materials](look/shader-graphs): give a character region a
  material of your own.
- [6. Jac's character](walkthrough/character): the walkthrough's version
  of this page.
- [Reference > File formats](reference/formats#kchar): the `.kchar` file.
