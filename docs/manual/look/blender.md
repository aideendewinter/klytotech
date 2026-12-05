---
title: Import from Blender
summary: Export Blender actions as .kanim clips with the klytotech_kanim add-on, or drop .blend files into a project and let the engine run Blender for you.
time: 30 minutes
needs: The example project, built; Blender 3.6 or newer (tested with 4.2 LTS and 4.5 LTS)
---

The engine has its own animation clip format, `.kanim`: plain KDL text with
Blender-style f-curves (a data path, an array index, keyframes with their
interpolation and handles, modifiers). There are two ways to get Blender
animation into it, and both use the same conversion code in
`tools/blender`:

1. **The add-on.** Install `klytotech_kanim` in Blender and choose
   **File > Export > Klytotech Animation (.kanim)**. You decide what is
   exported and where.
2. **`.blend` files in the project.** Put a `.blend` under `assets/`. When
   the editor opens or polls the project, or the player cooks assets, the
   engine runs Blender headless with `tools/blender/blend_export.py` and
   imports the result: one `.kanim` per action and a `.glb` of the
   meshes, armatures and skins.

The engine itself never reads `.blend` files (their layout changes with
every Blender release, and only Blender can evaluate modifiers and
geometry nodes), and the add-on never loads the engine.

In this guide you will export an action with the add-on, look at the
`.kanim` it writes, drop a `.blend` into a project, place its rigged model
in a zone and play the clip on it.

## Part 1: the add-on

:::steps
### Package the add-on
The add-on is the folder `tools/blender/klytotech_kanim` (three Python
files). Zip the folder itself, so the archive contains
`klytotech_kanim/__init__.py`:

```sh
cd tools/blender && zip -r ~/klytotech_kanim.zip klytotech_kanim
```

On Windows, right-click the folder and choose *Send to > Compressed (zipped)
folder*. Alternatively, symlink the folder into Blender's
`scripts/addons` directory and skip the zip.

### Install it in Blender
In Blender choose *Edit > Preferences > Add-ons*, install the zip (the
*Install* button; in Blender 4.2 and later, *Install from Disk* in the
Add-ons tab's drop-down menu), and tick **Klytotech Animation (.kanim)**.

You should see the add-on listed under *Import-Export*, version 1.0.0.

### Select the animated object
Select the armature (or any object) whose action you want, so it is the
active object. The add-on exports the action that object plays; for a
layered action (Blender 4.4 and later) it exports the slot the object uses.

### Export
Choose **File > Export > Klytotech Animation (.kanim)**. The file browser
has three options:

- **Up**: **+Y Up** (the default) turns Blender's +Z up into the engine's
  +Y up, `(x, y, z) -> (x, z, -y)`, exactly as Blender's glTF exporter
  does, so the clip fits a skeleton imported from a glTF of the same rig.
  **+Z Up** keeps Blender's axes.
- **Bone Samples / s**: how densely curved bone segments are sampled (0,
  the default, uses the scene's frame rate). See
  [bones](look/blender#bones).
- **All Actions**: export every action in the file into the chosen folder,
  one file per action, named after it.

Save into your project's `assets/` folder, for example
`assets/anim/wave.kanim`. Blender's status bar says *Wrote 1 clip(s)*;
anything that couldn't be exported is reported as a warning there.

### Let the engine pick it up
`.kanim` files under `assets/` need no cooking: the runtime and the editor
load every one into the animation library when they open the project. A
running editor or a player started with `--hot-reload` picks up a changed
file at its next asset poll.
:::

### What just happened

The add-on read the action's f-curves through Blender's Python API and
rewrote them in the engine's conventions: seconds instead of frames,
quaternions as x, y, z, w instead of Blender's w, x, y, z, +Y up, and bone
channels as absolute parent-relative transforms instead of Blender's
rest-relative pose channels. Keyframe interpolation, easing, handles and
most modifiers are kept as data, not baked, so the engine evaluates the
same curves Blender does.

## The .kanim format

This is `examples/jac/assets/anim/greeter_wave_small.kanim`, the greeter's
small wave:

```kdl
kanim version=1 name="greeter_wave_small" guid=15586576082864695711 fps=30.0 start=0.0 end=2.0 loop=#true {
    channel "bone:Shoulder.euler" index=2 {
        key 0.0 0.0
        key 1.0 0.6000000238418579
        key 2.0 0.0
    }
    channel "bone:Forearm.euler" index=2 {
        key 0.0 0.0
        key 0.5 0.30000001192092896
        key 1.0 -0.20000000298023224
        key 1.5 0.30000001192092896
        key 2.0 0.0
    }
    event 1.0 "wave_peak" value=0.5
}
```

- `guid` identifies the clip everywhere: animation graphs, players and
  timelines refer to clips by it (`props clip=15586576082864695711` in
  `greeter.kgraph`).
- Each `channel` is a data path and an array index; each `key` is a time
  in seconds and a value. Keys default to bezier with auto-clamped
  handles; others carry `interp=`, `easing=` and handle settings.
- `event` fires into gameplay when playback crosses its time; `marker` is
  a named time for editors and timelines.

How Blender's data maps onto it:

| Blender | .kanim |
| --- | --- |
| frames (scene fps) | seconds from the action's first frame |
| `location`, `rotation_quaternion`, `rotation_euler`, `rotation_axis_angle`, `scale` of the object | `loc`, `rot`, `euler`, `axis_angle`, `scale` |
| `pose.bones["B"].<same>` | `bone:B.loc`, `bone:B.rot`, `bone:B.euler`, `bone:B.axis_angle`, `bone:B.scale` |
| shape key `key_blocks["K"].value` | `morph:K` |
| custom property `["Component.field"]` | `Component.field` (any reflected field, for example a light's colour) |
| `hide_render` / `hide_viewport` | `visible` (inverted, stepped) |
| pose markers | `marker`; a marker named `event:<name>` becomes an `event` |
| action property `kly_guid` (string or int) | the clip's `guid` |
| the action's cyclic setting (`use_cyclic`) | `loop=#true` |

Euler channels carry their rotation order (`rotation="XZY"`); +Y up changes
the order (Blender's XYZ about +Z up is XZY about +Y up).

What is kept and what is baked:

- **Kept as data:** interpolation (constant, linear, bezier and the Penner
  easings with their direction, back, amplitude and period), free and
  aligned handles, key types, extrapolation, auto-handle smoothing, mute
  and lock. Auto, auto-clamped and vector handles are recomputed by the
  engine with Blender's math.
- **Modifiers kept one to one:** generator, noise, cycles, stepped and
  limits, with their frame values turned into seconds. The engine's noise
  has Blender's structure but its own deterministic noise values, so
  noise matches in character, not number for number.
- **Baked into per-frame linear keys:** envelope and built-in function
  modifiers (a warning says so).
- **Skipped with a warning:** data paths the engine can't animate
  (`...: not exported (unsupported data path)`).

### Bones {#bones}

Blender's pose channels are relative to each bone's rest; the engine's bone
channels are absolute, relative to the parent bone (glTF's convention). The
add-on rewrites each bone's channels as `local = rest * channel`, the same
math as the engine's `kly_clip_convert_rest`. Constant segments stay
constant, and linear location, scale and quaternion segments stay linear
(the conversion is exact there). Other segments, and bone curves with
modifiers, are sampled at **Bone Samples / s** with auto-clamped handles,
so a curved euler or bezier quaternion segment comes out as more keys than
you set in Blender.

### Clip GUIDs {#clip-guids}

Without a `kly_guid`, a clip's GUID is a hash of its name
(`kanim:<name>`). Renaming the action therefore changes the GUID, and every
graph, player and timeline that used the old one loses the clip. To pin a
GUID, give the action a custom property `kly_guid`, for example from
Blender's Python console:

```text
bpy.data.actions["wave"]["kly_guid"] = "0x51e3a2f4c0de0001"
```

`kly_guid` applies only when an action becomes a single clip; see layered
actions below.

### Layered actions (Blender 4.4 and later)

A layered action can animate several objects, each through its own slot. A
clip is always one slot's curves, never a mix: an action with one slot (or
a legacy action) is one clip named after the action; an action with
several slots becomes one clip per slot that has curves, named
`<action>_<slot name>` (for example `duo_Door`), each read on the object
using that slot. Those clips take the hash of their own names as GUIDs.

## Part 2: .blend files in a project

:::steps
### Make Blender findable
The engine runs `$KLY_BLENDER` if set, else `blender` on `PATH` (3.6 or
newer). A portable Blender works:

```sh
export KLY_BLENDER=$HOME/blender-4.2.0-linux-x64/blender
```

```powershell
$env:KLY_BLENDER = "C:\Tools\blender-4.2.0-windows-x64\blender.exe"
```

The export script is `$KLY_BLENDER_SCRIPT` if set, else
`tools/blender/blend_export.py` found under the project or the working
directory (or up to three levels above it), which covers running from a
checkout.

### Save a .blend under assets/
Save your file into the project, for example
`MyGame/assets/props/lantern.blend`, with its mesh, armature and actions.

### Open the project in the editor
```sh
zig-out/bin/klyto-editor --project MyGame
```

The editor starts the export on a thread of its own, so its UI never
waits; Blender takes a few seconds per file. When it is done the Console
shows `blend: exported .../assets/props/lantern.blend`, and the next asset
poll imports the results. A `.blend` you save again later is exported
again on a later poll.

### Look at what was written
Beside the `.blend` there is now a folder `lantern.blend.export/`:

```text
assets/props/lantern.blend
assets/props/lantern.blend.export/
    lantern.glb          meshes, materials, armatures and skins (+Y up, no animation)
    swing.kanim          one clip per action (or per slot of a layered action)
    .manifest            the files written, then "ok"
    .stamp               size, time, content hash, script hash
```

The `.glb` is made by Blender's own glTF exporter and imported like any
other model; the clips come only as `.kanim` (the `.glb` is exported
without animation). The `.stamp` makes later runs skip files that haven't
changed. Don't edit files in the export folder: they are replaced on the
next export. The folder is output, not source; you can leave it out of
version control as long as everyone who builds the project has Blender.
:::

:::note
**The player does this too.** `klyto-player` cooks stale assets before it
plays, and exports changed `.blend` files first. A machine without Blender
skips them with an error in the log and plays without their content, so
commit the export folders if your game must run where Blender isn't.
:::

## Part 3: play the clip on the model

Placing a model from the **Assets** panel makes a static mesh. An animated
one needs three components instead: `KlyAnimRig` (the skeleton),
`KlySkinnedMesh` (the mesh drawn with the rig's pose) and `KlyAnimPlayer`
(the clip). The example's swinging door in the Entrance Hall
(`swing_door`) is set up this way.

:::steps
### Place the model
Open the **Assets** panel, find `lantern.glb` in
`props/lantern.blend.export`, and drag it onto the viewport. A new entity
named `lantern` appears in the Outliner, standing on the point you dropped
it on, with a `KlyStaticMesh`.

### Add the rig
In the **Inspector**, click **Add Component** and add `KlyAnimRig`. Its
`skeleton` field offers the animation library's skeletons by name; pick the
entry named after the model's asset path followed by *skeleton*
(*... lantern.glb skeleton*).

### Add the skinned mesh
Add `KlySkinnedMesh` and pick *... lantern.glb mesh 0* in its `mesh` field.
Leave `rig` at 0 (this entity's own rig).

### Add the player
Add `KlyAnimPlayer`. Its `clip` field lists the library's clips by name;
pick `swing`. Tick `playing` and `loop`, and leave `speed` at 1.

### Remove the static mesh
Open the menu on the `KlyStaticMesh` component's header and choose
**Remove component**, so the model isn't drawn twice. Save with **File >
Save** (Ctrl+S).

:::shot look-blender-animated-entity
The Inspector with the swing_door entity selected in the Entrance Hall, showing its KlyAnimRig, KlyAnimPlayer and KlySkinnedMesh components
caption: An animated entity: a rig, a skinned mesh and a player. The example's swinging door is set up the same way.
:::

### Press Play
Choose **Play > Play** (F5), or click **Play** in the **Play** panel. The model animates
with your clip. In the zone file the entity now reads like the example's
door:

```kdl
entity 5350631499571922192 {
    KlyName name="swing_door"
    KlyTransform { pos 6.0 0.2 14.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    KlyAnimRig skeleton=16766111567181793343 setup=0
    KlyAnimPlayer clip=5119212201861937713 time=0.0 speed=0.5 playing=#true loop=#true
    KlySkinnedMesh mesh=15899126690680186483 rig=0 dual_quaternion=#false
}
```
:::

For more than one clip, switch from `KlyAnimPlayer` to `KlyAnimator` with
an animation graph; see [Animation graphs](look/anim-graphs). Clips also
play in cutscenes as timeline clips; see
[Cutscenes and cameras](look/cutscenes).

## Clips for creator characters

Characters made with the [character creator](look/characters) have their
own skeleton (`Hips`, `Spine`, `LeftArm`, `LeftForeArm`, `LeftUpLeg`, ...,
with `Root` at the floor) in an A-pose. A clip exported from your own
armature keys your bone names and your rest orientations, so it doesn't
play on a character as is. The engine converts such clips with
`kly_char_retarget_clip` (`kly/char_anim.h`): it maps bone names from
common conventions (Blender and Rigify names like `forearm.L` and
`DEF-thigh.R`, Mixamo, Unreal, Unity humanoid), turns a T-pose clip onto
the A-pose, converts bone-aligned rests, and can correct limb lengths and
plant feet and hands.

:::warn
**Retargeting is a C API call only.** No import option, editor command or
`.kmeta` setting runs it yet: you call it from engine-side code with the
source skeleton and the character's baked skeleton. Clips keyed directly
on a character skeleton (identity rests, the character's joint names)
need no conversion.
:::

## Troubleshooting

**Console: `blend: ...: Blender (blender) can't be started: install
Blender 3.6+ or set KLY_BLENDER; the file's meshes and actions aren't
imported`.** No Blender at `$KLY_BLENDER` or on `PATH`. The error is
reported once per file until the file changes.

**Console: `blend: ...: tools/blender/blend_export.py not found (set
KLY_BLENDER_SCRIPT)`.** The project isn't inside a checkout. Set
`KLY_BLENDER_SCRIPT` to the script's full path.

**Console: `blend: ...: Blender's export failed (exit 1):` followed by
Blender's output.** The script raised an error; its last line starts with
`blend_export:`. Open the file in Blender and export with the add-on to see
the same conversion interactively.

**Blender: *No action to export*.** The active object plays no action.
Select the armature, or use **All Actions**.

**Blender warning: `...: not exported (unsupported data path)`.** The curve
animates something the engine has no channel for. Only transforms, bones,
shape keys, visibility and custom properties named `Component.field` are
exported.

**Blender warning: `bone B: no rest transform, not exported`.** The bone's
curves were read without its armature (an action exported on an object
that isn't the armature). Select the armature and export again.

**Log: `anim: .../wave.kanim: line N: ...`.** The file isn't valid KDL
(edited by hand?). Export it again.

**The clip plays but the model doesn't move.** The clip's bone names don't
match the skeleton's. Both come from the same armature only if you
exported the `.glb` and the `.kanim` from the same `.blend`; check the
channel names (`bone:<name>.rot`) against the bones in Blender.

**The model lies on its back.** One file was exported with **+Z Up** and
the other with +Y up. Use **+Y Up** for clips that play on glTF models.

## Next

- [Animation graphs](look/anim-graphs): state machines and blend trees
  over your clips.
- [Cutscenes and cameras](look/cutscenes): clips on a timeline.
- [The character creator](look/characters): characters with their own
  skeleton.
- [File formats](reference/formats): `.kanim` and the other text formats.
