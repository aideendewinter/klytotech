---
title: Graph Editor
summary: Every control of the Graph Editor, where you shape the curves between keys, set interpolation and extrapolation, and add curve modifiers.
---

The **Graph Editor** draws each animated value of the open clip as a
curve over time (an f-curve), with its keys as points and the Bezier
handles of the selected keys. Use it to shape the motion between keys:
ease in and out, overshoot, hold, loop the curve past the clip's ends, or
add noise. It is Blender's Graph Editor, or the Curves view of Unity's
Animation window. To retime keys, the [Dope Sheet](editor-tools/dope-sheet)
is quicker.

:::shot tools-graph-editor
The Graph Editor on the greeter's idle clip: the Shoulder bone's Z Euler Rotation curve rising and falling over two seconds, and the sidebar beside it
caption: The Graph Editor.
:::

## Open it

Choose **View > Graph Editor**. It is open by default, docked at the
bottom of the editor. It shows the clip that is open in the
[Animation panel](editor-tools/animation); with nothing to show it says
*Select an animated entity, or create a clip in the Animation panel.*

The Graph Editor shares the selection with the Dope Sheet: keys you
select in one are selected in the other.

## Toolbar

From left to right:

| Control | What it does | Options / default |
| --- | --- | --- |
| **View All** | Frames every visible curve. | **Home** with the mouse over the panel |
| **View Selected** | Frames the selected keys. | |
| **Normalize** | Scales every curve to fit between -1 and 1, to compare shapes of values with different ranges. | off |
| **Snap keys to frames** (magnet) | Keys you drag land on whole frames. | on |
| **Interpolation** | How the curve runs from each selected key to the next: **constant**, **linear**, **bezier**, or an easing shape: **sine**, **quad**, **cubic**, **quart**, **quint**, **expo**, **circ**, **back**, **bounce**, **elastic**. | |
| **Easing** | Which end of an easing shape the easing applies to: **auto**, **in**, **out**, **in-out**. | |
| **Handle type** | The handle type of the selected keys, on both sides: **free**, **aligned**, **vector**, **auto**, **auto-clamped**. | |
| Extrapolation | What the active channel does before its first key and after its last: **constant** (hold), **linear** (keep going), **cyclic** (repeat), **cyclic-offset** (repeat, each cycle starting where the last ended). The list shows the active channel's setting. | |

Handle types work as in Blender:

| Handle | What it does |
| --- | --- |
| **free** | Each handle moves on its own. |
| **aligned** | The two handles stay in a line; each keeps its own length. |
| **vector** | Each handle points at the neighbouring key. |
| **auto** | The editor keeps the curve smooth through the key. |
| **auto-clamped** | Like **auto**, without overshooting the key's value. |

## Channels

The list on the left shows the clip's channels by group (bone, shape
keys, object, component). Each row has:

- a checkbox that shows or hides the curve;
- a colour swatch: click it to pick another colour for the curve;
- the channel's name: click it to make it the active channel. The
  extrapolation list and the **Modifiers** tab work on the active
  channel.

## Curve area

- Keys are squares. Selected keys show their handles, coloured by type:
  free dark, aligned pink, vector green, auto yellow, auto-clamped
  orange. Handles show only where the curve on that side is **bezier**.
- The ruler at the top shows frames; click or drag in it to move the
  time cursor.

| Action | What it does |
| --- | --- |
| Click a key | Selects it. **Shift**+click adds it or takes it out. |
| Drag a selected key | Moves the selected keys in time and value. |
| Drag a handle | Reshapes the curve. Dragging an **auto** or **auto-clamped** handle makes the pair **aligned**; dragging a **vector** handle makes it **free**; an **aligned** handle drags its partner along. |
| Drag on empty space | Box select. |
| Click on empty space | Clears the selection (**Shift** keeps it). The cursor stays where it is. |
| Mouse wheel | Zooms time. |
| **Ctrl**+wheel | Zooms values. |
| Middle-drag | Pans time and value. |

## Sidebar

The column on the right has two tabs.

### Key

| Control | What it does |
| --- | --- |
| **Frame** | The active key's time, in frames. |
| **Value** | The active key's value. |
| **Interpolation**, **Easing**, **Left handle**, **Right handle**, **Type** | The active key's settings (read-only; change them with the toolbar lists or, for **Type**, the Dope Sheet). |

With no active key it says *No active keyframe.* Below, it names the
active channel and its extrapolation.

### Modifiers

Modifiers change a curve without touching its keys, as in Blender. They
apply to the active channel; with none it says *Click a channel or a
key.*

**Add Modifier** adds one of these:

| Modifier | What it does | Fields |
| --- | --- | --- |
| **Generator** | Replaces or adds a polynomial. | **Order**, **Additive**, **Factorised**, coefficients **c0**, **c1**, ... |
| **Noise** | Adds random wobble. | **Blend** (**Replace**, **Add**, **Subtract**, **Multiply**), **Scale**, **Strength**, **Phase**, **Offset**, **Depth** (0 to 8) |
| **Cycles** | Repeats the keyed part before and after itself. | **Before**, **After** (**Off**, **Repeat**, **Repeat with offset**, **Repeat mirrored**), **Before count**, **After count** (0 to 1000; 0 repeats without end) |
| **Stepped** | Holds the value in steps, for a choppy, stop-motion look. | **Step**, **Offset**, **Start limit** (tick it to show **Start**), **End limit** (shows **End**) |
| **Limits** | Clamps the curve. | **Min time**, **Max time**, **Min value**, **Max value**: tick one to turn it on and show its value (**tmin**, **tmax**, **vmin**, **vmax**) |

Every modifier also has **Use influence** (with **Influence**) to blend
it in partly, and **Restrict range** (with **Range start**, **Range
end**, **Blend in** and **Blend out**) to apply it to part of the clip.
The box in front of a modifier's name mutes it; the trash button removes
it. What you see in the
curve area includes modifiers and extrapolation: it is what plays.

## Shortcuts

| Key | What it does | When |
| --- | --- | --- |
| **X** | Deletes the selected keys. | mouse over the curve area |
| **Del** | Deletes the selected keys. | Graph Editor focused, keys selected |
| **Home** | View All. | mouse over the panel |
| **I** | Insert Keyframes. | anywhere, not typing |
| **Alt+A** | Play or pause. | anywhere, not typing |
| **Ctrl+S** | Saves clips and the other documents. | Graph Editor focused |

Copy and paste of keys are in the [Dope Sheet](editor-tools/dope-sheet).

## Files and undo

The Graph Editor edits the open clip, written to its `.kanim` file when
you save (see [Animation and Shape Keys](editor-tools/animation#files)).
Every drag, type change and modifier edit is one undo step (**Ctrl+Z**).
Channel colours and hidden curves are only for this session.

## Limitations

- **The sidebar's Interpolation, Easing and handle rows are read-only**;
  change them with the toolbar lists. See [Known
  issues](reference/known-issues).
- **The Interpolation, Easing and Handle type lists don't show the
  selected key's setting**: they always show their name. See [Known
  issues](reference/known-issues).
- **Channel colours aren't saved.** See [Known
  issues](reference/known-issues).

## See also

- [Dope Sheet](editor-tools/dope-sheet): select and retime keys.
- [Animation and Shape Keys](editor-tools/animation): pick the clip and
  move the time cursor.
- [Import from Blender](look/blender).
