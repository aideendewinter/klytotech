---
title: Import from Blender
summary: Put .blend files straight into your project, place their rigged models in a scene and play their actions, or export clips with the Klytotech add-on for Blender.
time: 30 minutes
needs: The example project open in the editor; Blender 3.6 or newer (tested with 4.2 LTS and 4.5 LTS)
---

Klytotech works with Blender files directly. Save a `.blend` into your
project and the editor runs Blender in the background to bring in its
meshes, armatures and actions. Place the model, pick a clip, and it
animates. For clips you keep outside the project, there is also a
Blender add-on that exports actions one by one.

In this guide you'll bring a `.blend` into a project, place its rigged
model in a zone, play one of its actions on it, and then export a clip
with the add-on.

:::shot look-blender-animated-entity
The Inspector with the swing_door entity selected in the Entrance Hall, showing its Anim Rig, Anim Player and Skinned Mesh components
caption: An animated entity: a rig, a skinned mesh and a clip player. The example's swinging door is set up this way.
:::

## Part 1: .blend files in your project

:::steps
### Install Blender
Install Blender 3.6 or newer. The editor finds it on the command path
and in the usual install places (Program Files, Steam, Applications,
Snap, Flatpak, `/opt`).

If yours is somewhere else (a portable download, say), choose **Tools >
Blender Location...**, click **Detect** or **Browse** to its `blender`
executable, and click **Save**. The editor remembers it for every project.

### Bring the .blend in
Choose **File > Import Assets...** and pick your file, for example
`lantern.blend` with a mesh, an armature and an action called `swing`, or
drag the file from your file manager onto the **Assets** panel.
The editor copies it into the project's `assets/` folder. (Saving the
`.blend` from Blender straight into `assets/` works too.)

### Wait for the export
The editor runs Blender in the background; your work isn't interrupted.
Blender takes a few seconds per file. When it's done, the **Console**
shows `blend: exported .../assets/lantern.blend`, and a folder named
`lantern.blend.export` appears in the **Assets** panel:

```text
lantern.blend.export/
    lantern.glb      the meshes, materials, armatures, skins and the actions
    swing.kanim      one animation clip per action
```

Every time you save the `.blend` again, the editor exports it again.
Don't edit the files in the export folder: they are replaced each time.
:::

:::note
**Builds need Blender too, or the export folder.** Playing and **Build
Game** export changed `.blend` files first. A machine without Blender
skips them (with an error in the log), so if someone builds your game
without Blender installed, keep the `.blend.export` folders in your
version control.
:::

## Part 2: place the model and play a clip

:::steps
### Place the model
In the **Assets** panel, open `lantern.blend.export` and drag
`lantern.glb` onto the viewport. A new entity named `lantern` stands on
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
entity and click **New Animation Graph** in the **Anim Graphs** panel. Name the
graph after the model (`anim/lantern.kgraph` for `lantern.glb`) and every
copy you place afterwards gets it automatically.

Drag `lantern.blend` from your file manager straight onto the viewport
and the editor imports it, waits for the export and places the model
where you dropped it.

**Other glTF models work the same way.** Import a `.glb` or `.gltf` with
**File > Import Assets...** and drag it onto the viewport, or drop the
file from your file manager onto the viewport. A rigged glTF
that carries its own animations gets an **Anim Player** looping the
first one (**New Animation Graph** swaps it for an animator); a model
without a skeleton gets a plain **Static Mesh**.

Clips also play in cutscenes, as timeline clips; see
[Cutscenes and cameras](look/cutscenes).

## Part 3: the add-on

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

## What comes across from Blender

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

## Clips for creator characters

Characters made with the [character creator](look/characters) have their
own skeleton (`Hips`, `Spine`, `LeftArm`, `LeftForeArm`, `LeftUpLeg`, ...,
with `Root` at the floor) in an A-pose. A clip from your own armature keys
your bone names and rest pose, so it doesn't play on a character as it
is.

:::warn
**Retargeting has no editor tool yet.** The engine can convert clips
from Blender, Rigify, Mixamo, Unreal and Unity humanoid rigs to the
character skeleton, but only from C code outside scripts. Until then,
animate on a rig with the character's bone names and rest pose, or key
the character directly in the **Animation** panel.
:::

## Troubleshooting

**Console: `blend: ...: Blender (blender) can't be started`.** The
editor can't find Blender. Set its location with **Tools > Blender
Location...** (see Part 1). The error shows
once per file until the file changes.

**Console: `blend: ...: tools/blender/blend_export.py not found`.** The
editor's install is incomplete: its `share/klytotech/blender/` folder is
missing. Reinstall the editor.

**Console: `blend: ...: Blender's export failed`** followed by Blender's
output. Blender hit an error in your file; the last line starting with
`blend_export:` says which. Open the file in Blender and export the
action with the add-on to see the problem there.

**Blender: *No action to export*.** The active object plays no action.
Select the armature, or tick **All Actions**.

**Blender warning: `...: not exported (unsupported data path)`.** The
curve animates something the engine can't (see the table above).

**Blender warning: `bone B: no rest transform, not exported`.** The
action was exported from an object that isn't its armature. Select the
armature and export again.

**The clip plays but the model doesn't move.** The clip's bones don't
match the model's skeleton. A clip and a model fit when they come from
the same armature.

**The model lies on its back.** The clip was exported with **+Z Up**. Use
**+Y Up** for clips that play on glTF models.

## Next

- [Animation graphs](look/anim-graphs): several clips on one model,
  blended by game state.
- [Cutscenes and cameras](look/cutscenes): clips on a timeline.
- [The character creator](look/characters): characters with their own
  skeleton.
- [Reference > File formats](reference/formats#kanim): the `.kanim` clip
  file.
