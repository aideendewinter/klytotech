---
title: The character creator
summary: Design characters in the editor's Character panel, save them as .kchar files, give one to the player, and embed the same creator screen in your game.
time: 40 minutes
needs: The example project, built; for the last part, a game executable of your own that links the engine
---

Klytotech's characters are not meshes you model. A character is a short
list of parameters (`KlyCharacter`, the content of a `.kchar` file) that
the engine bakes into a skinned mesh with a skeleton, expression shapes,
materials and painted textures. The same parameters drive two creators:
the editor's **Character** panel, for designers, and an in-game creator
screen built on kgui, for players.

In this guide you will:

- add a character to an entity in the editor and shape it,
- save it as a preset (`assets/characters/<name>.kchar`),
- read the `.kchar` format,
- give the player that look from game code, the way `examples/jac` gives
  Jac theirs,
- turn on the optional anatomy content for a project,
- embed the creator screen in a game.

:::shot characters
Seven characters made with the creator standing in a row on the grass of the Meadow, with different body shapes, ages, skin tones, hair styles, clothes, a prosthetic leg and glasses
caption: Characters from one base: every body here is the same topology and skeleton with different parameters.
:::

## How bodies are described

Read this once before you start; the creator's controls follow from it.

- **Presentation is one axis, not a category.** `presentation` runs from
  *Feminine* (-1) through 0 to *Masculine* (1) and blends three generated
  bases. It is the only control with gendered-looking end labels. Every
  other parameter (height, frame, muscle, fat, hip width, ...) is
  independent of it and is never defaulted or randomised from it.
- **Parameters are named for geometry.** "Hip width", "Ribcage width",
  "Chest size": nothing is labelled by sex or gender, and nothing infers
  pronouns or a voice.
- **Anatomy is optional and gated.** Chest form exists only on adult bodies
  (age 18 and over). Genitals and anatomical detail exist only when the
  project allows nudity, the player opted in, and the character allows it.
  Below the adult age nothing anatomical is stored, loaded or baked.
- **One base.** Every character shares the generated base: one topology,
  one skeleton (`Hips`, `Spine`, `LeftArm`, `LeftForeArm`, `LeftUpLeg`, ...
  with `Root` at the floor). That is why one clip plays on every body.

## Part 1: a character in the editor

:::steps
### Build the character base (optional, saves time)
The base (template mesh, skeleton and every shape target) is generated
procedurally. Generate the files once at build time:

```sh
zig build charbase
```

You should see `zig-out/share/klytotech/character/humanoid.kcbase` and
`humanoid_anatomy.kcbase` appear. Point the editor at them for this
session:

```sh
export KLY_CHAR_BASE_DIR=zig-out/share/klytotech/character
```

Without this, the editor generates the base itself the first time a
character is drawn (a short pause), and the runtime writes it into the
project's `.klyto/cooked/character/` the first time it cooks assets.

### Open the example project
```sh
zig-out/bin/klyto-editor --project examples/jac
```

The editor opens in the Entrance Hall with the viewport, Outliner,
Inspector and Zone Map.

### Create an entity
Choose **Edit > Create Entity** (Ctrl+N). A new entity named `Entity`
appears in the Outliner, placed 10 m in front of the camera in the active
zone, and is selected.

### Open the Character panel
Choose **View > Character**. The panel is closed by default. With the new
entity selected it says *The selected entity has no character.* and offers
one button, **Add character**.

### Add a character
Click **Add character**. The entity gets a `KlyCharacter` component with
the constant defaults (one undo step). The panel now shows a toolbar
(**Randomize**, a *preset name* field and **Save as preset**), a front
view of the character, and a collapsible section per group of controls.
The viewport draws the same character, lit and textured, where the entity
stands.

:::shot look-characters-panel
The Character panel beside the viewport: the Randomize and Save as preset toolbar, the front preview of a default character, and the Body section with its sliders
caption: A default character in the Character panel. The viewport shows the same bake.
:::

### Shape the body
Open the **Body** section and drag **Presentation**, **Height**, **Age**,
**Frame width**, **Muscle** and **Body fat**. Each slider shows its end
labels under it (for Presentation, *Feminine* and *Masculine*). Height is
shown in metres, age in years.

The preview and the viewport update in the same frame. Each drag is one
undo step (**Edit > Undo**, Ctrl+Z).

### Work through the other sections
Open **Proportions**, **Fat distribution** and the face sections (**Face**,
**Eyes**, **Brows**, **Nose**, **Mouth**, **Ears**, **Jaw and chin**,
**Cheeks**), then **Skin**, **Skin features**, **Body hair** and **Hair**.
The tables in [the parameters](look/characters#the-parameters) list every control.

In **Hair**, pick a **Hair style** (Bald, Buzz cut, Short, Long, Curly,
Coily, Braids, Locs, Ponytail, Bun, Box braids, Cornrows, Twists, Bantu
knots, Afro puffs) and a **Facial hair** option, then set **Hair darkness**,
**Hair warmth** and **Gray**, or turn on **Dyed hair** and pick a **Dye
colour**.

### Set limbs and accessories
In **Limbs**, each of **Left arm**, **Right arm**, **Left leg** and
**Right leg** can be *Full* or end at the wrist / elbow / shoulder (arms)
or the ankle / knee / hip (legs). Turn on **Left leg prosthesis** (and so
on) to replace the missing segments with a prosthesis, and pick its
colour. The skeleton keeps every bone, so animation plays the same.

In **Accessories**, pick **Glasses** (None, Round, Rectangular) and
**Hearing aids** (None, Left ear, Right ear, Both ears) and their colours.

### Dress the character
The **Clothing** section lists the garments as toggles: T-shirt, Long
sleeves, Shorts, Trousers, Skirt, Shoes and Coat. Turn one on and a
*colour* control for it appears (for example **Trousers colour**).
Garments fit any body; layers are drawn inside out (underwear, base,
outer).

### Try Randomize
Click **Randomize**. Every value is drawn from its own random stream: no
value is conditioned on presentation, and limb differences and the
character's nudity permission are never changed. It is one undo step, so
Ctrl+Z brings the previous character back.

:::compare look-characters-panel look-characters-randomized
The Character panel and viewport before and after clicking Randomize on a default character
caption: Randomize redraws body, face, skin, hair and clothing independently.
:::

### Save it as a preset
Type a name in the *preset name* field (letters, digits, spaces, `-` and
`_`, for example `hero`) and click **Save as preset**. The status line
says *Saved assets/characters/hero.kchar*. The file appears in the
project, and every `.kchar` in `assets/characters/` is listed as a button
after *Presets:* in the toolbar. Clicking one loads it into the selected
character (one undo step). Jac's own look, `jac`, is already listed.

### Save the zone
Choose **File > Save** (Ctrl+S). The entity and its `KlyCharacter` are
written into the zone's `.kzone` like any other component. The preset file
was already written when you saved it.
:::

### What just happened

The panel is generated from the same metadata tables as the in-game
creator (`kly_char_param_info`, `kly_char_choice_info`,
`kly_char_toggle_info`, `kly_char_color_info` in `kly/character.h`), so
both always offer the same controls with the same ranges and gates. An
edit changes only the parameters: the bake is redone incrementally (a
slider re-sums the vertices it touched) on a job system of the editor's
own, so the viewport keeps up while you drag.

The zone stores the parameters, never the mesh. The runtime bakes every
entity with a `KlyCharacter` on its worker threads, one tick after it
changes, and gives it a `KlyAnimRig` and `KlySkinnedMesh`, so clips,
animation graphs and GPU skinning treat it like any imported model.

## The parameters {#the-parameters}

Sliders (all continuous, defaults are constants):

| Section | Controls (ends) |
| --- | --- |
| Body | Presentation (Feminine / Masculine), Height (Short / Tall, 1.40-2.10 m), Age (Younger / Older), Frame width, Muscle (Soft / Muscular), Body fat (Lean / Heavy), Posture (Slouched / Upright) |
| Proportions | Shoulder width, Ribcage width, Waist width, Hip width, Torso length, Leg length, Arm length, Neck length, Neck thickness, Head size, Hand size, Foot size |
| Fat distribution | Abdomen, Hips and seat, Thighs, Upper arms, Face fullness |
| Face | Face width, Face length |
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

Choices, toggles and colours:

| Section | Controls |
| --- | --- |
| Skin | Undertone (Cool, Neutral, Warm, Olive) |
| Eyes | Iris colour, Different iris colours, Right iris colour |
| Hair | Hair style, Facial hair, Dyed hair, Dye colour |
| Limbs | Left / Right arm, Left / Right leg, a prosthesis toggle and colour per limb |
| Accessories | Glasses, Glasses frame, Hearing aids and their colour |
| Clothing | the garments, Underwear top, May appear unclothed (adult, nudity allowed) |
| Genitals | Genitals (None, Vulva, Penis), Form (Form 1-3) |
| Rendering | Shading (Soft, Toon), Live shape morphs, Bone-aligned rest |

Skin tone walks a curve through measured skin colours, spaced so equal
steps look equally different, from the lightest to the deepest tones; the
undertone shifts hue on top.

The **Rendering** toggles are technical:

- **Live shape morphs** bakes the shape parameters that can be morph
  targets as live morphs instead of into the rest mesh, so changing them
  only changes morph weights. The in-game creator turns this on for its
  preview so slider drags stay cheap.
- **Bone-aligned rest** gives the skeleton Blender-style bone orientations
  instead of identity rests. Clips made for the character play on both;
  leave it off unless your constraints read bone-local axes.

:::note
**Fabric isn't in either creator.** Each garment has a fabric (`default`,
`knit`, `weave`, `denim`, `leather`, `linen`; `default` is the kind's own),
but neither panel shows it. Set it in the `.kchar` file.
:::

## Part 2: the .kchar file

A `.kchar` is KDL, written deterministically (the same character always
gives the same bytes), so it diffs cleanly. This is
`examples/jac/assets/characters/jac.kchar`, shortened (`...` marks
removed values; the file lists every one):

```kdl
kchar version=1
character seed=4866371 shading="soft" nudity=#false cover_top=#false live_morphs=#false aligned_rest=#false {
    shape presentation=0.0 height=1.7 age=30.0 frame=0.0 muscle=0.4 fat=0.25 ... nose_bridge=0.2 ...
    anatomy chest_size=0.0 chest_shape=0.0 genital_size=0.0 genitals="none" genital_variant=0
    skin tone=0.62 undertone_strength=0.5 freckles=0.25 ... undertone="warm"
    hair length=0.35 volume=0.5 coil=0.6 clump=0.5 shrinkage=0.5 melanin=0.85 redness=0.3 gray=0.0 brows=0.5 style="curly" facial="none" dyed=#false {
        dye 0.55 0.2 0.65
    }
    eyes gaze=0.4 heterochromia=#false {
        iris 0.36 0.24 0.12
        iris_right 0.36 0.22 0.12
    }
    limbs {
        - cut="full" prosthetic=#false {
            color 0.62 0.64 0.68
        }
        ...
    }
    accessories glasses="none" hearing_aids="none" {
        glasses_color 0.12 0.1 0.1
        hearing_aid_color 0.8 0.7 0.62
    }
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

- Property names are the field names in `kly/character.h` (`hip_width`,
  `melanin`, ...); choices are written by id (`style="box_braids"`,
  `cut="middle"`, `kind="coat"`). Colours are sRGB from 0 to 1.
- The four `limbs` entries are, in order, left arm, right arm, left leg,
  right leg. `cut` is `full`, `distal`, `middle` or `root`.
- `seed` places the procedural skin features (freckles, birthmarks, scars).
- Reading is forgiving: unknown entries are skipped with a warning, and
  values are clamped into range and gated (anatomy on a body under 18 is
  dropped). The warnings name the line (`kchar: line 3: ...`) or say
  `kchar: N value(s) corrected`.

`.kchar` files under `assets/` are assets: the asset database cooks them
(type `character`) and gives each a GUID in its `.kmeta` sidecar, so you
can rename or move them without breaking references.

## Part 3: give the player a look

The player in `examples/jac` is spawned by the runtime, not authored in a
zone, so the game module gives it its look on first sight. It attaches
`KlyCharacterAsset`, which names a `.kchar` asset; the runtime fills the
entity's `KlyCharacter` from it and bakes it.

:::steps
### Declare the component your module uses
`KlyCharacterAsset` is an engine component. A module that touches it
declares it at file scope:

:::snippet snippets/look-characters-module.c#uses
:::

and looks it up in `kly_module_load`:

:::snippet snippets/look-characters-module.c#lookup
:::

### Attach the asset to the player
In a system, find the player by its GUID, ask the runtime for the asset's
GUID by its path under `assets/`, and set the component once:

:::snippet snippets/look-characters-module.c#system
:::

This is what `JacController` does in
`examples/jac/src/jac_game/jac_game.c` with `characters/jac.kchar`.

### Run it
```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player examples/jac --modules
```

Jac appears with the look from `jac.kchar`. On the first run without a
cooked base you see a stand-in mannequin with the character's proportions
for a moment, and the log says
`runtime: no cooked character base; generating it in the background`.
The real bake replaces it when the base is ready, and the base is written
to `examples/jac/.klyto/cooked/character/` for the next run.

### Edit the preset while the game runs
Start the player with `--hot-reload` instead of `--modules` (it builds the
modules too, and polls sources and assets at frame boundaries):

```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player examples/jac --hot-reload
```

Now, in the editor, select your character entity, click the **jac**
preset button to load Jac's look into it, change something, type `jac` in
the preset name field and click **Save as preset**. The asset re-cooks
(the runtime polls every 30 frames) and Jac re-bakes, as long as the game hasn't changed the character
since it loaded it (a player's own edits are kept).
:::

You can also attach a look without code: select an entity, click **Add
Component** in the Inspector, add `KlyCharacterAsset` and pick the
`.kchar` in its `asset` field. The editor's viewport draws only entities
with a `KlyCharacter` of their own, so such an entity shows its look in
play mode and in the game, not while editing.

### Saves and determinism

Saves store the parameters, never meshes; after a load the characters bake
again. Bakes land exactly one tick after a change whatever the thread
timing, and the hair's strand simulation is part of the tick, so recorded
sessions replay and `--verify` the same with characters in them.

## Part 4: optional anatomy content

Anatomy content is off unless a project opts in. Add a `content` node to
`project.kproj`:

```kdl
project "My Game" version="0.1.0"
world "Main"
content nudity=#true young-ages=#true
start "w:Main/x+0000.y+0000.z+0000"
```

- `nudity=#true` allows anatomical detail at all. The runtime then
  registers a player setting, **Nudity** (`content.nudity`, category
  *Content*, off by default), which shows in the game's options screen.
  Detail is baked only when the project allows it, the player turned the
  setting on, the character's **May appear unclothed** toggle is on, and
  the body is adult. Otherwise the body is a smooth surface. (The bake can
  dress it in an underwear layer instead, with **Underwear top** adding a
  top, but only when the gates ask for it with `KlyCharGates.cover`; the
  runtime always uses the smooth cover, and `project.kproj` has no setting
  for it yet.)
- `young-ages=#true` lets **Age** go below 18 (down to 6). Anatomy controls
  disappear the moment the age leaves the adult range, and the anatomy is
  cleared.
- The anatomy targets live in the separate `humanoid_anatomy.kcbase`, which
  is loaded only when a character needs it.

The editor acts as a player who opted in: with `nudity=#true` in the
project, the Character panel shows the **Genitals** section and the **May
appear unclothed** toggle on adult bodies; without it, it never does.

## Part 5: expressions and animation

Every bake carries the 52 ARKit-named expression shapes as morph targets
(`eyeBlinkLeft`, `jawOpen`, `mouthSmileLeft`, `mouthSmileRight`, ...;
`kly_char_expression_name` lists them). Key them in a clip as
`morph:<name>` channels (`morph:eyeBlinkLeft`), or blend such clips in an
animation graph; see [Animation graphs](look/anim-graphs).

Clips play on any character because the skeleton and its rest poses are
the same on every body. Clips made for other skeletons (glTF, Mixamo,
Rigify) need converting with `kly_char_retarget_clip` (`kly/char_anim.h`),
which maps bone names, handles T-pose to A-pose and can plant feet. That is
a C call today: there is no import option or editor command for it yet.
See [Import from Blender](look/blender).

To draw parts of a character with your own shader-graph materials, add
`KlyCharacterMaterials` and set a `.kmat` per region (`skin`, `eyes`,
`mouth`, `teeth`, `tongue`, `hair`, `garments`, `accessories`); 0 keeps the
built-in look. See [Shader-graph materials](look/shader-graphs).

## Part 6: the creator in your game

The player-facing creator (`kly/char_creator.h`) is a complete kgui screen:
tabs (**Body**, **Face**, **Skin**, **Hair**, **Clothing**, **Limbs**,
**Anatomy**), sliders with both end labels, choices, swatches, a skin-tone
picker, **Randomize**, **Undo**, **Redo**, presets with **Save preset**,
**Cancel** and **Done**, and a live 3D preview with **Pose** (Rest, Idle,
Wave), **Expression** (Neutral, Smile, Surprise, Blink) and **View**
(Turn left, Turn right, Closer, Farther) buttons. It works with a mouse,
touch, keyboard or gamepad (spatial navigation; left and right adjust a
focused slider), keeps text at 16 px or more, and never shows state by
colour alone.

:::warn
**The stock player can't show it.** The creator is engine code, and game
modules link no engine symbols: their only way into the runtime is the
`KlyGameApi` table, which has no creator call. `klyto-player` is a thin
wrapper over `kly_player_main` with no hook for it. To ship the creator
you need a small executable of your own that links the engine and runs the
runtime (see [Package your game](ship/package)).
:::

:::steps
### Create the runtime with game UI
Your executable creates the runtime with `KlyRuntimeDesc.ui = true` (and
`renderer`, `window`, `assets` as your game needs). The runtime then
drives kgui every frame and exposes the context with `kly_runtime_gui`.

### Route UI events to the creator
The runtime polls kgui itself; it hands every event it doesn't use to one
handler you set:

:::snippet snippets/look-characters-creator.c#events
:::

### Open the screen
Make a preview entity and a camera in the player's zone, point view 0 at
the camera, read the gates from the runtime (the project's `content` flags
and the player's setting), and open the creator over the game UI:

:::snippet snippets/look-characters-creator.c#open
:::

You should see the panel on the left of the screen with the **Body** tab
selected and the character in the preview area on the right. Dragging in
the preview orbits the camera; the wheel zooms.

Preset directory paths are opened as given (relative paths from the
working directory). `preset_dirs` are listed first, each under its label;
`preset_dir` is the writable one, labelled *Saved*.

### Close it on Done or Cancel
After `kly_runtime_frame` each frame, update the creator. When it leaves
the editing state, keep the result on **Done**, then close it:

:::snippet snippets/look-characters-creator.c#frame
:::

`kly_char_creator_close` removes the screen's nodes; the preview entity
keeps its last character until you delete it.
:::

### Restyling the creator

The look is a kgui style sheet over stable ids and classes: `#cc-root`,
`#cc-panel`, `#cc-tabs`, `.cc-tab`, `.cc-page`, `.cc-row`, `.cc-label`,
`.cc-value`, `.cc-ends`, `.cc-option`, `.cc-swatch`, `.cc-tone`,
`.cc-toggle`, `.cc-button`, `.cc-primary` and `#cc-preview`, with
`:checked` on the current choice. Pass your own `.kstyle` text as
`KlyCharCreatorDesc.style`; it is loaded after
`kly_char_creator_default_style()`, so your rules override. `title`
replaces *Create your character*. To add controls of your own, find nodes
with `kly_char_creator_node` (`"cc-done"`, `"cc-p-hip_width"` for a
slider, `"cc-tab-2"` for a tab). See [A HUD with kgui](look/hud) for the
style sheet format.

## Troubleshooting

**The viewport shows a grey mannequin instead of the character.** The base
is still being generated. In the game the log says `runtime: no cooked
character base; generating it in the background`; run `zig build charbase`
and set `KLY_CHAR_BASE_DIR`, or play once so the runtime cooks the base
into `.klyto/cooked/character/`. If generation failed the log says
`runtime: no character base`.

**`character base: invalid core file`.** A `humanoid.kcbase` from another
engine version (the generator version is part of the file). Delete
`.klyto/cooked/character/` and rebuild with `zig build charbase`.

**`runtime: character anatomy file ... unavailable`.** A character needs
chest form or detail and `humanoid_anatomy.kcbase` is missing next to the
core file. Ship both files.

**Save as preset says *Preset names use letters, digits, spaces, - and
_*.** The name is empty, longer than 60 characters or has another
character in it.

**Save as preset says *Could not write NAME.kchar*.** The project's
`assets/characters/` isn't writable.

**`runtime: character asset ...: kchar: N value(s) corrected`.** The file
had values out of range or anatomy on a body under 18; the corrected
values are used. Re-save it from the Character panel to clean it up.

**The Genitals section never appears.** The project has no `content
nudity=#true`, or the body's age is under 18.

**Sliders feel slow with long hair.** Re-bakes after skeletal sliders with
long hair need worker threads to stay interactive; see
[Known issues](reference/known-issues) for current timings and the
creator's other open work (hair, faces, textures).

## Next

- [Animation graphs](look/anim-graphs): drive a character with state
  machines and blend trees.
- [Import from Blender](look/blender): bring clips in from Blender.
- [Shader-graph materials](look/shader-graphs): replace a character
  region's material.
- [A HUD with kgui](look/hud): the UI framework the creator is built on.
- [Package your game](ship/package): ship the character base files with
  your game.
