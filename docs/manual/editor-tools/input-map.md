---
title: Input Map
summary: Every control of the Input Map panel - actions, their bindings to keys, mouse and gamepad, capture, scale, deadzone, threshold and gamepad slot - and the input.kdl file it writes.
---

The **Input Map** panel edits your game's **actions** and what drives
them, like Unity's Input Actions or Godot's Input Map. Scripts read
actions by name (`kly_action`, `kly_action_down`, `kly_action_pressed`),
never keys, so you can rebind a control here without changing code. The
map is the project's `input.kdl`. The guide is [Respond to
input](gameplay/input).

:::shot tools-input-map
The Input Map panel on the example: five actions, move_x open with its key D, key A at scale -1 and gamepad axis left_x with a 0.20 deadzone
caption: The Input Map panel.
:::

## Open it

**View > Input Map**. It opens on the right.

## A project without a map

If the project has no `input.kdl`, the panel says *The project has no
input.kdl: the game uses the runtime's built-in map.* and offers
**Create the default map**, which writes these actions:

| Action | Kind | Bindings |
| --- | --- | --- |
| `move_x` | axis | **D**; **A** (scale -1); gamepad left stick X (deadzone 0.2) |
| `move_z` | axis | **S**; **W** (scale -1); gamepad left stick Y (deadzone 0.2) |
| `move_y` | axis | **E**; **Q** (scale -1) |
| `jump` | button | **Space**; gamepad south button |
| `look_x` | axis, unclamped | mouse X (scale 0.1); gamepad right stick X (deadzone 0.2) |
| `look_y` | axis, unclamped | mouse Y (scale -0.1: forward looks up); gamepad right stick Y (scale -1, deadzone 0.2) |

New projects get this map. The built-in player controller reads
`move_x`, `move_y`, `move_z` and `jump`.

## Actions

Each action is a header showing its name and kind, *(axis)* or
*(button)*, with *unclamped* for an axis that isn't clamped. Click the
header to open it.

| Control | What it does |
| --- | --- |
| **Rename** | Turns the name into a field; **Enter** renames. Names must be unique and not empty. Scripts that read the old name read nothing until you change them. |
| **Axis** | Ticked: an axis, whose value is the sum of its bindings. Unticked: a button, down or up. |
| **Clamp to -1..1** | Axes only. Keeps the value between -1 and 1 however many controls push it. Untick for mouse look, where bigger movements should give bigger values. |
| Bindings | One row each (below). |
| **Capture binding** | Then press a key, mouse button, wheel or gamepad control, or move the mouse: it becomes a new binding. The panel says *Press a key, mouse button, wheel or gamepad control, or move the mouse (Escape cancels)*. |
| **Add binding** | Adds a binding to **Space**, to change in its row. |

Right-click an action's header for its menu:

| Item | What it does |
| --- | --- |
| **Remove action** | Removes the action and its bindings. |
| **Reset to defaults** | Gives the action the default map's bindings, kind and clamp (above) if it is one of `move_x`, `move_z`, `move_y`, `jump`, `look_x` and `look_y`; any other action is left with no bindings. |

Each is one undo step.

At the bottom: type a name in the **action name** field, then **Add
button** or **Add axis**.

## Bindings

| Control | What it does | Range, default |
| --- | --- | --- |
| Source | **Key**, **Mouse button**, **Mouse axis**, **Mouse wheel**, **Gamepad button** or **Gamepad axis**. | |
| Control | Which key, button or axis. | |
| **Capture** | Press a control (or move the mouse) to replace this one, keeping the other settings. | |
| Scale (*x 1.00*) | What the control adds to the action; -1 flips it. | -100 to 100, 1 |
| Deadzone (*dz*) | Gamepad axes only. Stick values below it read 0. | 0 to 0.99, 0 (0.2 when captured) |
| Threshold (*at*) | On a button action driven by an axis or the wheel: the button is down from this value. | 0.01 to 1, 0.5 |
| Gamepad slot | Gamepad controls only: which gamepad, or -1 for any. | -1 to 7, -1 |
| Bin button | Removes the binding. | |

Hover a field for its description.

**Capturing mouse motion.** Move the mouse about 100 pixels in one
direction: the larger of the two directions wins, giving **Mouse axis**
`x` or `y` with a scale of 0.1, or -0.1 when you moved left or up. When
the binding replaced was already a mouse axis, its scale's size is kept.
Small movements while you reach for a key don't capture.

Controls by source:

| Source | Controls |
| --- | --- |
| Key | Every key by name: letters, digits, `Space`, `Enter`, `Esc`, `LShift`, `LCtrl`, `LAlt`, arrows, function keys, ... |
| Mouse button | `left`, `middle`, `right`, `x1`, `x2` |
| Mouse axis, Mouse wheel | `x`, `y` |
| Gamepad button | `south`, `east`, `west`, `north`, `back`, `guide`, `start`, `left_stick`, `right_stick`, `left_shoulder`, `right_shoulder`, `dpad_up`, `dpad_down`, `dpad_left`, `dpad_right`, `misc1` |
| Gamepad axis | `left_x`, `left_y`, `right_x`, `right_y`, `left_trigger`, `right_trigger` |

## Saving and undo

Each change is one undo step (a drag is one step when you let go).
**Save** writes `input.kdl`; the file format is in [File
formats](reference/formats#input). Nodes in the file the panel doesn't
know are kept.

## See also

- [Respond to input](gameplay/input), and its [rebinding](gameplay/input#let-players-rebind) section for letting players change controls in the game.
