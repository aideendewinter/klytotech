---
title: Dope Sheet
summary: Every control of the Dope Sheet, where you select, move, scale, copy and delete the keys of a clip.
---

The **Dope Sheet** shows the keys of the clip open in the
[Animation panel](editor-tools/animation) as diamonds on a grid of
frames, one row per animated value, grouped by bone. It is where you
retime an animation: select keys, drag them along, scale them, copy
them to another frame or mirror them to the other side of the body. It
works like Blender's Dope Sheet or the Dopesheet view of Unity's
Animation window. To change the shape of the motion between keys, use
the [Graph Editor](editor-tools/graph-editor).

:::shot tools-dope-sheet
The Dope Sheet on the greeter's idle clip: the summary row, bone groups and their keys, the time cursor at frame 15
caption: The Dope Sheet.
:::

## Open it

- Choose **View > Dope Sheet**. It is open by default, docked at the
  bottom of the editor.
- In the [Timeline](editor-tools/timeline), double-click an animation
  clip: the Dope Sheet opens on that clip and its entity, at the matching
  time.

The Dope Sheet always shows the clip that is open in the Animation
panel. With nothing to show it says *Select an animated entity, or create
a clip in the Animation panel.*

## Toolbar

From left to right:

| Control | What it does | Default |
| --- | --- | --- |
| **Filter** box | Shows only the channels whose name or label contains the text you type (upper or lower case). | empty |
| **Filters** | Opens a list of what to show: **Only selected bones**, **Bones**, **Shape keys**, **Object**, **Properties**. | all on except **Only selected bones** |
| **Snap to frames** (magnet) | Keys you drag land on whole frames. | on |
| **Drag scales times around the cursor (Alt)** (scale icon) | While on, dragging keys scales their times around the cursor instead of moving them. | off |
| **Insert** | Same as **Tools > Insert Keyframes** (**I**). | |
| **Delete** | Deletes the selected keys. | |
| **Copy** | Copies the selected keys. | |
| **Paste** | Pastes the copied keys at the cursor. | |
| **Paste Flipped** | Pastes them mirrored: left and right bones swap, and the pose is mirrored across X. Good for the second half of a walk cycle. | |
| **Keyframe type** | Sets the type of the selected keys: **keyframe**, **breakdown**, **moving-hold**, **extreme**, **jitter** or **generated**. The type only changes how the key is drawn, so you can tell key poses from in-betweens. | |

## Channels

The column on the left, under *Channels*, lists what the clip animates:

- **Summary**, with the clip's name: one diamond for every frame that has
  a key anywhere.
- A group per bone, then **Shape Keys**, **Object** (the entity's own
  movement), one per animated component (the entity's name and the
  component's), and **Other**.
  Click a group to fold or unfold it.
- A row per channel: *X Location*, *W Quaternion*, *Z Euler Rotation*,
  *X Scale*, a shape key's name, *Visible*, *Flipbook Frame*, or a
  component field with its index. Click a row to select the channel;
  **Shift**+click adds one. Selected channels are what **Insert
  Keyframes** keys.

## Keys

- Diamonds are coloured by keyframe type. Breakdown, jitter and generated
  keys are smaller; extreme keys are larger. Selected keys are
  highlighted.
- A bar between two keys of the same value marks a hold.
- On an imported clip, keys you added (they live in its override layer)
  have a ring.
- The ruler at the top shows frames. Click or drag in it to move the time
  cursor (snapped to frames).

## Mouse

| Action | What it does |
| --- | --- |
| Click a key | Selects it. **Shift**+click adds it or takes it out. |
| Click a summary or group diamond | Selects every key at that time in the rows below it. |
| Drag a selected key | Moves the selected keys in time. |
| **Alt**+drag | Scales the selected keys' times around the cursor (also a plain drag with the scale button on). |
| Drag on empty space | Box select. |
| **Ctrl**+drag on empty space | Lasso select. |
| Click on empty space | Moves the cursor there and clears the selection (**Shift** keeps it). |
| Click or drag in the ruler | Moves the time cursor. |
| Mouse wheel | Zooms time. |
| **Ctrl**+wheel | Scrolls the rows up and down. |
| Middle-drag | Pans. |

## Shortcuts

These work while the Dope Sheet is focused and you aren't typing in a
field.

| Key | What it does |
| --- | --- |
| **X** or **Del** | Deletes the selected keys. |
| **Ctrl+C** | Copies the selected keys. |
| **Ctrl+V** | Pastes at the cursor. |
| **Ctrl+Shift+V** | Pastes flipped. |
| **A** | Selects every visible key. |
| **I** | Insert Keyframes (works anywhere). |
| **Alt+A** | Play or pause (works anywhere). |
| **Ctrl+S** | Saves clips and the other documents. |

## Files and undo

The Dope Sheet edits the open clip; it is written to its `.kanim` file
when you save (see [Animation and Shape Keys](editor-tools/animation#files)).
Every move, scale, paste, delete and type change is one undo step
(**Ctrl+Z**).

## Limitations

- **Alt+A in the Dope Sheet also selects every key**, as well as playing
  or pausing, because **A** there ignores Alt. See [Known
  issues](reference/known-issues).
- **The Keyframe type list doesn't show the selected key's type**: it
  always reads *Keyframe type*. See [Known
  issues](reference/known-issues).
- **Del deletes keys only while the Dope Sheet has focus and keys are
  selected.** Otherwise it deletes the selected entity. See [Known
  issues](reference/known-issues).

## See also

- [Graph Editor](editor-tools/graph-editor): the curves between the keys.
- [Animation and Shape Keys](editor-tools/animation): picking the clip and
  the time cursor.
- [Timeline](editor-tools/timeline): open a cutscene's animation clip here.
- [Import from Blender](look/blender).
