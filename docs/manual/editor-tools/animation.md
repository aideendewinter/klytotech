---
title: Animation and Shape Keys
summary: Every control of the Animation panel, the Shape Keys panel and the animation commands in the Tools menu.
---

The **Animation** panel is where you pick, play and key the selected
entity's clips. It holds the clip picker, the transport (play, step,
frame, speed), the pose-mode tools, onion skinning and the clip's events.
It does the job of Unity's Animation window toolbar, or Blender's
Timeline header and Action editor together. The **Shape Keys** panel
beside it shows the entity's shape keys (blend shapes) as sliders you can
key. All the animation panels share one time cursor and one selection: a
change in one shows in the others.

:::shot tools-animation
The Animation panel with the greeter selected: the clip list showing greeter_idle, the transport at frame 15, the pose tools with Octahedral and Local picked, and the Events section saying No events in this clip
caption: The Animation panel.
:::

## Open it

- Choose **View > Animation** or **View > Shape Keys**. Both panels are
  open by default, docked at the bottom of the editor.
- Select an entity. The panel follows the selection and picks a clip for
  it: the clip its **Anim Player** plays, else the first clip that came
  with its model.

Double-clicking a `.kanim` file in the **Assets** panel doesn't open it:
the editor says *No editor is registered for ...*. Pick the clip in the
Animation panel's clip list instead.

## Clip

| Control | What it does | Range / default |
| --- | --- | --- |
| Heading | The selected entity's name, *Entity* if it has none, or *No entity selected*. | |
| **Clip** list | The clip you're editing. It lists the clip of the entity's **Anim Player**, then the clips that came with its model, then every clip in the project. Each entry shows its kind in brackets: *player*, *imported* or *project*, plus *edited* when an imported clip has changes of yours. A lock marks a clip you can't change directly. | *No clip* when there is none |
| **Make Editable** | Shown only for an imported clip. Bakes the clip and your changes to it into a new clip of your own and points the entity's **Anim Player** at it. | |
| Name box | The name for the next new clip. | `clip` |
| **New Clip** | Makes a new clip with that name on the selected entity and opens it. It adds an **Anim Rig** and an **Anim Player** if the entity has none (an entity with an **Animator** gets no player). The clip is 60 frames long at the project frame rate, and loops. | |

An imported clip (one that came with a model from Blender or another
program) is read-only, but you can still key it: your keys go to an
**override layer** kept in a file of its own, so re-importing the model
doesn't lose them. While such a clip is open the panel says *Imported
clip: edits go to its override layer* and how many layer edits there
are; in the Dope Sheet, keys from the layer have a ring.

## Transport

| Control | What it does | Range / default |
| --- | --- | --- |
| **Jump to start** | Moves the time cursor to the start of the play range. | |
| **Previous frame** | Steps back one frame. | |
| **Play** / **Pause** | Plays or pauses the clip in the editor. The button is highlighted while playing. | **Alt+A** |
| **Next frame** | Steps forward one frame. | |
| **Jump to end** | Moves the cursor to the end of the play range. | |
| **Loop** | Plays the range over and over; off, playback stops at the end. | on |
| **Frame** | The time cursor, in frames. Drag or type. | -100000 to 100000 |
| **Time** | The cursor in seconds (read-only). | |
| **Project fps** | The project's frame rate, used by every clip and timeline you make from now on. | 1 to 240, default 30 |
| **Speed** | Playback speed in the editor. Negative plays backwards. | -10 to 10, default 1 |
| **Preview range** | First and last frame to play. When the first is not before the last, the clip's own range is used. | |
| **Playing** | The range that actually plays, in frames (read-only). | |

## Pose

These tools work on the selected entity's skeleton in the viewport. Pose
mode itself is described in [Pose mode and onion
skins](editor-tools/pose-mode).

| Control | What it does | Range / default |
| --- | --- | --- |
| **Pose mode** button (bone icon) | Turns pose mode on and off: select and pose bones in the viewport. Highlighted when on. | off |
| **Auto-key** button (circle icon) | Records pose and shape-key edits as keys at the cursor. Red when on. | off |
| **Octahedral**, **Stick** | How bones are drawn. | **Octahedral** |
| **Local**, **Parent**, **World** | The space the bone gizmo moves and rotates in. | |
| **IK handle** | Shows the yellow IK handle at the tip of the active bone. | on |
| Chain length | How many bones the IK handle bends, counting the active one. | 1 to 16, default 2 |
| Bone status | *The selected entity has no skeleton.*, or how many bones are selected and which is active. | |
| **Key Loc**, **Key Rot**, **Key Scale**, **Key All** | Key the location, rotation, scale or all three of the selected bones at the cursor. They need selected bones; with none they do nothing. | |
| **Reset Pose** | Puts the selected bones (all bones if none are selected) back to their rest pose. With auto-key on, it keys them too. | |
| **Onion skin** | Draws ghosts of the pose before and after the cursor. | off |
| **before**, **after** | How many ghosts to draw on each side. | 0 to 8, default 2 |
| **step** | Frames between ghosts. | 1 to 120, default 5 |

When there is no clip yet, the **Key** buttons make one, named after the
entity (`greeter_action` for the greeter).

Below the pose tools, a status line says what the last action did, such
as *Keyed ... at frame 15* or *Copied 3 keyframes*.

## Events

An event is a named marker in a clip. Scripts and animation graphs see it
when the clip plays past it: a footstep sound, a hit frame.

| Control | What it does | Range / default |
| --- | --- | --- |
| Name box | The name for the next event. | `event` |
| **Add Event** | Adds an event with that name at the cursor. Greyed out when the name is empty or nothing is selected. Makes a clip if there is none. | |
| **Time** | When the event fires, in seconds. | |
| **Name** | The event's name. | |
| **Payload** | A text your code can read. | |
| **Value** | A number your code can read. | |
| Trash button | Deletes the event. | |

With no events the section says *No events in this clip.* An imported
clip's own events are shown greyed out: you can't change them.

## Shape Keys

The **Shape Keys** panel lists the selected entity's shape keys (morph
targets, Unity's blend shapes) with their weights at the cursor. With
none it says *No shape keys.*

| Control | What it does | Range / default |
| --- | --- | --- |
| Key button | Keys this shape key at the cursor. Grey: not animated; green: animated in this clip; yellow: keyed at this frame. | |
| Slider | The weight. With auto-key on, releasing the slider records a key. | 0 to 1 |

Without auto-key, a weight you set is only a preview: it is lost the
moment the time cursor moves.

## Keying from the Inspector

Every field that can be animated has a small key button at the end of its
label in the **Inspector**, coloured like the Shape Keys buttons. Click it
to key the field at the cursor (*Insert a keyframe for this field at the
time cursor*), or to update the key that is already there. It makes a
clip if there is none.

## Tools menu

| Command | What it does | Shortcut |
| --- | --- | --- |
| **Insert Keyframes** | In pose mode with bones selected, keys every channel of those bones. Otherwise keys the channels selected in the Dope Sheet, or every channel of the clip when none is selected, at the cursor. It doesn't make a clip. | **I** |
| **Play / Pause Animation** | Same as the **Play** button. | **Alt+A** |
| **Pose Mode** | Same as the **Pose mode** button. | |
| **Auto-Key** | Same as the **Auto-key** button. | |
| **New Animation Clip** | Same as **New Clip**, with the name in the Animation panel's name box. | |
| **Make Clip Editable** | Same as **Make Editable**. Does nothing on a clip that is already yours. | |
| **New Spline** | See [Splines](editor-tools/splines). | |
| **New Timeline** | See [Timeline](editor-tools/timeline). | |
| **New Animation Graph** | See [Anim Graphs](editor-tools/anim-graphs). | |

## Shortcuts

| Key | What it does | When |
| --- | --- | --- |
| **I** | Insert Keyframes | anywhere, while not typing in a field |
| **Alt+A** | Play or pause | anywhere, while not typing in a field |
| **W**, **E**, **R** | Move, rotate or scale gizmo, for bones in pose mode | anywhere, while not typing in a field |
| **Ctrl+S** | Saves clips and the other animation documents | Animation or Shape Keys panel focused |
| **Ctrl+Z**, **Ctrl+Y** | Undo, redo | anywhere |

## Files

- A new clip: `assets/anim/<name>.kanim` (with `_2`, `_3`, ... when the
  name is taken).
- Your changes to an imported clip: `assets/anim/overrides/<clip>-<id>.kanim`.
- **Make Editable**: `assets/anim/<clip>.kanim`.
- Editor settings (project fps, auto-key, bone display):
  `.klyto/anim_editor.kdl` in the project. Playback speed, loop, onion
  skin and IK settings aren't kept between sessions.

Clips are written when you save with an animation panel focused
(**Ctrl+S**) or with **File > Save All**. The format is in [Reference >
File formats](reference/formats#kanim).

## Undo

Each action is one undo step: a new clip, a key, a drag, an event added,
edited or deleted, a pose reset. **New Clip** also undoes the components
it added.

## Limitations

- **Pose and shape-key changes you don't key are lost** when the time
  cursor moves, as in Blender. Turn on auto-key, or key before you move
  the cursor. See [Known issues](reference/known-issues).
- **Insert Keyframes (I) doesn't make a clip**, while **Add Event**, the
  **Key** buttons, the Inspector key buttons and the shape-key buttons
  do. On an entity with no clip, I does nothing. See [Known
  issues](reference/known-issues).
- **New Clip does nothing on an entity in another zone**, and doesn't say
  so. Make that zone active first. See [Known
  issues](reference/known-issues).
- **Project fps stops at 240** in the panel. See [Known
  issues](reference/known-issues).
- **Preview range** doesn't show its unit: both numbers are frames. See
  [Known issues](reference/known-issues).
- **Playback speed, loop, onion skin and IK settings reset** when you
  reopen the project. See [Known issues](reference/known-issues).
- **Double-clicking a clip in Assets doesn't open it**; use the clip
  list. See [Known issues](reference/known-issues).

## See also

- [Dope Sheet](editor-tools/dope-sheet) and [Graph
  Editor](editor-tools/graph-editor): the keys and curves of the clip
  you pick here.
- [Pose mode and onion skins](editor-tools/pose-mode): posing bones in
  the viewport.
- [Import from Blender](look/blender): where imported clips come from.
- [Animation graphs](look/anim-graphs): playing clips from a state
  machine.
- [A tour of the editor](start/editor-tour).
