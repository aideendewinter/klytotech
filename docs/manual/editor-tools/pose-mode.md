---
title: Pose mode and onion skins
summary: Select and pose a character's bones in the viewport, bend limbs with the IK handle, record poses with auto-key, and see neighbouring poses as onion skins.
---

Pose mode lets you select a rigged character's bones in the viewport and
move, rotate or scale them, then key the pose. It works like Blender's
Pose Mode: the bones are drawn over the model, the move, rotate and scale
gizmo works on the active bone, and an IK handle at the end of a chain
bends the whole limb at once. Onion skins draw ghosts of the poses before
and after the current frame, so you can see the motion while you pose.
The switches for all of this are in the [Animation
panel](editor-tools/animation).

:::shot tools-pose-mode
The viewport in pose mode on the greeter: octahedral bones drawn over the model, the Shoulder bone active with the rotate gizmo, the yellow IK handle at its tip, and green and blue onion-skin ghosts of the arm before and after frame 15
caption: Pose mode with onion skins on.
:::

## Open it

1. Select a character with a skeleton (an **Anim Rig**) in the active
   zone.
2. Turn on pose mode: the **Pose mode** button (bone icon) in the
   Animation panel, or **Tools > Pose Mode**.

The bones appear in the viewport, and the entity's own gizmo is hidden
while pose mode is on. Onion skins are turned on separately, with **Onion
skin** in the Animation panel; they show even outside pose mode.

## Bones in the viewport

- Bones are grey; selected bones use the accent colour, and the active
  bone (the one you selected last) a lighter accent.
- **Octahedral** or **Stick** in the Animation panel sets how they are
  drawn.
- The active bone carries the move, rotate or scale gizmo. **W**, **E**
  and **R** switch between them, as for entities. **Local**, **Parent**
  and **World** in the Animation panel set the gizmo's space.
- With **IK handle** ticked, a yellow ring at the tip of the active bone
  is its IK handle.
- IK constraints of the rig's [setup](editor-tools/rig-setup) show their
  targets as magenta squares.

## Mouse

| Action | What it does |
| --- | --- |
| Click a bone | Selects it and makes it active. **Shift**+click adds it or takes it out. |
| Click empty space | Clears the bone selection (**Shift** keeps it). |
| Drag a move arrow | Moves the selected bones along that axis, snapped to a tenth of the grid step when grid snapping is on. |
| Drag a rotate circle | Rotates the selected bones about that axis as you move the mouse left and right, in steps of the rotation step when rotation snapping is on. |
| Drag a scale tip | Scales the selected bones along that axis. |
| Drag the IK handle | Bends the chain so its tip follows the mouse. The chain length is the number next to **IK handle** in the Animation panel (default 2: the active bone and its parent). |
| Drag a magenta square | Moves that IK constraint's target, for this preview only. |

## Keying a pose

- **Key Loc**, **Key Rot**, **Key Scale** and **Key All** in the
  Animation panel key the selected bones at the cursor.
- **Tools > Insert Keyframes** (**I**) keys every channel of the selected
  bones.
- With **auto-key** on (the circle button in the Animation panel, or
  **Tools > Auto-Key**), letting go of a drag keys what you changed. For
  an IK drag it keys the rotations of the whole chain. The key goes into
  the same undo step as the drag.
- **Reset Pose** puts the selected bones (all of them if none are
  selected) back to rest, and keys them with auto-key on.

If the entity has no clip, the Key buttons make one named after the
entity (`greeter_action`).

A change you don't key is **held**: it stays on the pose while you move
the time cursor (playing, scrubbing, stepping a frame), so you can look
around the clip without losing it. The Animation panel says *N unkeyed
changes held at every frame* while there are any, with two buttons:

| Button | What it does |
| --- | --- |
| **Key at Cursor** | Keys every held change (bones and shape keys) at the cursor, in one undo step. |
| **Discard** | Drops the held changes, so the pose shows the clip as keyed. |

Keying a bone by any other means (the Key buttons, **I**, auto-key) also
takes it off the held list. Held changes are dropped when you open another
clip or select another entity.

## Onion skins

| Control (Animation panel) | What it does | Range / default |
| --- | --- | --- |
| **Onion skin** | Turns the ghosts on. They need a clip. | off |
| **before** | Ghosts before the cursor, in green. | 0 to 8, default 2 |
| **after** | Ghosts after the cursor, in blue. | 0 to 8, default 2 |
| **step** | Frames between ghosts. | 1 to 120, default 5 |

Ghosts further from the cursor are fainter. Ghost bones are always drawn
as sticks. An entity animated without a skeleton gets ghost boxes.

## Shortcuts

| Key | What it does | When |
| --- | --- | --- |
| **W**, **E**, **R** | Move, rotate, scale gizmo | not typing in a field |
| **I** | Insert Keyframes for the selected bones | not typing |
| **Alt+A** | Play or pause | not typing |
| **Shift**+click | Add a bone to the selection | viewport |
| **Ctrl+Z** | Undo the last drag | anywhere |

## Undo and files

Every drag (move, rotate, scale, IK) is one undo step, including the key
auto-key records. Keys go into the open clip, written to its `.kanim`
when you save (see [Animation and Shape
Keys](editor-tools/animation#files)). The bone display style and auto-key
are remembered for the project; the IK handle, chain length and onion
settings aren't.

## Limitations

- **In pose mode you can't click other entities** in the viewport: every
  click goes to the bones. Select other entities in the **Outliner**, or
  turn pose mode off. See [Known issues](reference/known-issues).
- **Pose mode does nothing on an entity in another zone.** Its bones are
  drawn but can't be picked. Make its zone active first. See [Known
  issues](reference/known-issues).
- **Onion skin and IK settings reset** when you reopen the project. See
  [Known issues](reference/known-issues).

## See also

- [Animation and Shape Keys](editor-tools/animation): the pose tools'
  buttons.
- [Rig Setup](editor-tools/rig-setup): IK and other constraints on the
  rig.
- [Dope Sheet](editor-tools/dope-sheet): retime the keys you made.
- [A tour of the editor](start/editor-tour): moving around the viewport.
