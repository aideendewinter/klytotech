---
title: Animated and skinned models
summary: Rig and animate a model in Blender, bring its actions in as clips, export clips with the Klytotech add-on, and turn clips from other rigs into clips for creator characters.
time: 30 minutes
needs: The example project open in the editor; Blender 3.6 or newer; Models from Blender
---

An animated model is a mesh bound to an armature, with actions that move
the armature's bones. Klytotech brings in all three from a `.blend` file:
the mesh is skinned to a skeleton, and each action becomes a clip. Place
the model, pick a clip, and it animates.

This guide follows on from [Models from Blender](look/blender), which
covers scale, facing and bringing files in. Here you'll set up the rig,
bring a model with actions in, play a clip on it, export clips with the
add-on, and retarget a clip from another rig onto a creator character.

:::shot look-blender-animated-entity
The Inspector with the swing_door entity selected in the Entrance Hall, showing its Anim Rig, Anim Player and Skinned Mesh components
caption: An animated entity: a rig, a skinned mesh and a clip player. The example's swinging door is set up this way.
:::

## Set up the rig {#rig}

- **One armature per model,** with the mesh parented to it through an
  **Armature** modifier (**Ctrl+P > With Automatic Weights** does both).
- **Four bone influences per vertex, at most eight.** Blender's glTF
  export keeps the four strongest weights of each vertex (the engine
  takes up to eight, from a glTF exported with **Include All Bone
  Influences**). **Weights > Limit Total** (limit 4) in Weight Paint
  mode shows what will come across.
- **Apply the scale** of the armature and the mesh before you skin, so
  both are 1, 1, 1 (see [Model for the engine](look/blender#modelling)).
- **The root bone stays at the origin** for a model that moves through
  the world under game control. Animate the root only for motion that
  is part of the clip (a door's swing).
- **Deform bones only.** Untick **Deform** on helper and control bones
  (Rigify's `MCH-` and `ORG-` bones, IK targets) so they don't take
  weights. They still come across as bones.
- **Shape keys** come across as morph targets that clips can drive (the
  **Shape Keys** panel shows them). Keep the Armature modifier the
  mesh's only modifier, or apply the others first: the `.blend` export
  applies no modifiers.

## Bring the model and its actions in {#import}

Save or import the `.blend` into the project as in [Models from
Blender](look/blender#import). The export folder then holds one clip
per action as well as the model:

```text
lantern.blend.export/
    lantern.gltf     the meshes, materials, armature, skin and the actions
    lantern.bin      their data
    swing.kanim      one animation clip per action
```

A glTF you export yourself works too: tick **Animation** in Blender's
glTF exporter, and each action becomes one of the model's clips.

## Place the model and play a clip {#place}

:::steps
### Place the model
In the **Assets** panel, open `lantern.blend.export` and drag
`lantern.gltf` onto the viewport. A new entity named `lantern` stands on
the point you dropped it on, and is selected.

Because the model has a skeleton, the editor gives the entity an **Anim
Rig** (the skeleton), a **Skinned Mesh** (the mesh, bent by the
skeleton) and an **Animator** (which plays an animation graph). The
animator gets the project's graph named after the model if there is one
(`anim/lantern.kgraph`), or the project's only animation graph; otherwise
a message says it needs a graph.

### Swap the animator for a clip player
For a model that plays one clip, a clip player is simpler than a graph.
In the **Inspector**, right-click the **Animator** header and choose
**Remove component**. Then click **Add Component** and add **Anim
Player**.

### Pick the clip
In **Anim Player**, set **Clip** to `swing` (the list shows every clip
in the project by name). Tick **Playing** and **Loop**, and leave
**Speed** at 1.

### Watch it
Open **View > Animation** and press its play button (or **Alt+A**): the
model swings in the viewport. Press **Play** (F5) to see it in the game.
Save the zone with **File > Save** (Ctrl+S).
:::

For a model with several clips (idle, walk, wave), keep the **Animator**
and give it an [animation graph](look/anim-graphs) instead: select the
entity and click **New Animation Graph** in the **Anim Graphs** panel.
Name the graph after the model (`anim/lantern.kgraph` for `lantern.gltf`)
and every copy you place afterwards gets it automatically.

A rigged glTF that carries its own animations and has no graph gets an
**Anim Player** looping its first clip instead of an Animator.

Clips also play in cutscenes, as timeline clips; see [Cutscenes and
cameras](look/cutscenes).

## Export clips with the add-on {#addon}

The add-on exports actions as `.kanim` clips from inside Blender. Use it
when the `.blend` stays outside the project, or when you want to choose
exactly which actions to export.

:::steps
### Find the add-on
It comes with the editor, in the install folder under
`share/klytotech/blender/klytotech_kanim`.

### Zip it
Zip the `klytotech_kanim` folder itself, so the archive contains
`klytotech_kanim/__init__.py`. (On Windows: right-click the folder,
*Send to > Compressed (zipped) folder*.)

### Install it in Blender
In Blender choose *Edit > Preferences > Add-ons*, install the zip (in
Blender 4.2 and later: *Install from Disk* in the drop-down menu at the
top right of the Add-ons tab), and tick **Klytotech Animation (.kanim)**.

### Select the animated object
Select the armature (or other object) whose action you want, so it is the
active object.

### Export
Choose **File > Export > Klytotech Animation (.kanim)**. The options:

- **Up**: **+Y Up** (the default) matches the engine and Blender's own
  glTF exporter, so the clip fits a model exported from the same rig.
  **+Z Up** keeps Blender's axes.
- **Bone Samples / s**: how finely curved bone motion is sampled (0, the
  default, uses the scene's frame rate). Raise it if fast curved motion
  looks too smooth.
- **All Actions**: export every action in the file into the chosen
  folder, one file per action, named after it.

Save into your project's `assets/` folder (for example
`assets/anim/wave.kanim`). Blender's status bar says *Wrote 1 clip(s)*.
The editor picks the new clip up within a few seconds.
:::

## What comes across from Blender {#clips}

| In Blender | In Klytotech |
| --- | --- |
| object and bone location, rotation (any mode) and scale | keyed the same; bone keys are converted to the engine's conventions |
| shape key values | shape key channels (the **Shape Keys** panel shows them) |
| a custom property named `Component.field`, for example `["KlyLight.intensity"]` | that component field, animated |
| hide in render / viewport | visibility |
| pose markers | markers; a marker named `event:<name>` becomes an event your scripts can react to |
| the action's **Cyclic Animation** setting | the clip loops |
| frames | seconds, from the action's first frame |

- **Kept as you made them:** interpolation (constant, linear, bezier and
  the easing modes), handle types, extrapolation, and the generator,
  noise, cycles, stepped and limits modifiers. The engine evaluates the
  same curves Blender does. Noise has the same character as Blender's but
  not the same exact values.
- **Baked into keys:** envelope and built-in function modifiers (a
  warning says so), and curved bone motion (sampled at **Bone Samples /
  s**).
- **Skipped, with a warning:** anything else, such as material or
  modifier settings.

The clip file itself is described in
[Reference > File formats](reference/formats#kanim).

### Clip names and renaming {#clip-guids}

Graphs, players and timelines remember a clip by an ID made from its
action's name. Renaming the action therefore gives the clip a new ID, and
whatever used the old one loses it. To keep a clip's ID through renames,
give the action a custom property `kly_guid` with any number or string,
for example from Blender's Python console:

```text
bpy.data.actions["wave"]["kly_guid"] = "0x51e3a2f4c0de0001"
```

### Layered actions (Blender 4.4 and later)

A layered action can animate several objects, each through a slot. An
action with one slot becomes one clip named after the action. An action
with several slots becomes one clip per slot, named `<action>_<slot>`
(for example `duo_Door`); `kly_guid` doesn't apply to those.

## Clips for creator characters {#retarget}

Characters made with the [character creator](look/characters) have their
own skeleton in an A-pose: `Root` at the floor, then `Hips`, `Spine`,
`Spine1`, `Spine2`, `Neck`, `Head`, `LeftShoulder`, `LeftArm`,
`LeftForeArm`, `LeftHand`, `LeftUpLeg`, `LeftLeg`, `LeftFoot`,
`LeftToeBase`, the fingers, `Jaw`, `LeftEye` and the same on the right.
A clip from your own armature keys your bone names and rest pose, so it
doesn't play on a character as it is. *Retargeting* makes a new clip
for the character from it.

:::steps
### Bring the clip in on its model
Retargeting reads a clip of a rigged model: import the `.blend`, glTF
or `.glb` (from Mixamo, say) with its animations, as above. The clip
must come with its model; a `.kanim` on its own can't be retargeted.

### Select a character
Select a character in the viewport and open **View > Character**.

### Pick the clip
Expand **Retarget a clip** and choose the clip from **Pick a clip...**:
it lists the clips of every rigged model in the project.

### Choose the options
- **Fit limb lengths** (on): scales the motion to the character's
  proportions, so a tall source doesn't stretch a short character.
- **Plant feet** (on): keeps feet that stand still in the source on the
  ground, so they don't slide.
- **Plant hands** (off): the same for hands, for clips that hold on to
  something.

### Retarget
The name field suggests `<clip>_retargeted`; change it if you like and
click **Retarget**. A message says how many bones were matched and how
many were dropped, for example `Retargeted wave_retargeted: 52 bones
mapped, 3 dropped`. The new clip opens in the **Animation** panel.

### Save it
Press **File > Save All** (Ctrl+Shift+S). The clip is written to
`assets/anim/wave_retargeted.kanim`, and any character can play it.
:::

Bones are matched by name. These rigs are recognised: Blender and
Rigify, Mixamo, Unreal, Unity and VRM humanoids, 3ds Max Biped, and the
character's own names. Bones with other names are dropped; rename them
in Blender to one of these schemes first. The source should stand in a
rest pose near an A-pose or T-pose.

## Troubleshooting

**Blender: *No action to export*.** The active object plays no action.
Select the armature, or tick **All Actions**.

**Blender warning: `...: not exported (unsupported data path)`.** The
curve animates something the engine can't (see the table above).

**Blender warning: `bone B: no rest transform, not exported`.** The
action was exported from an object that isn't its armature. Select the
armature and export again.

**The clip plays but the model doesn't move.** The clip's bones don't
match the model's skeleton. A clip and a model fit when they come from
the same armature; for a creator character, retarget it.

**The model lies on its back.** The clip was exported with **+Z Up**. Use
**+Y Up** for clips that play on glTF models.

**Parts of the mesh lag or stretch.** Those vertices have more than four
bone weights, and the export kept the four strongest. Limit the weights
in Blender.

**Retargeting drops most bones.** The source's bone names aren't one of
the recognised schemes. Rename them in Blender.

**Console: `blend: ...` errors.** See [Models from
Blender](look/blender#troubleshooting).

## Next

- [Animation graphs](look/anim-graphs): several clips on one model,
  blended by game state.
- [Cutscenes and cameras](look/cutscenes): clips on a timeline.
- [The character creator](look/characters): characters with their own
  skeleton.
- [Make a character part in Blender](look/blender-parts): tails and
  other parts with bones of their own.
- See the reference: [Assets](editor/assets), [Animation and Shape Keys](editor-tools/animation).
