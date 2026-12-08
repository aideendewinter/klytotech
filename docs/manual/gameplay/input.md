---
title: Respond to input
summary: Add actions to the Input Map, bind keys, mouse and gamepad controls to them, and read them from a script to make the player sprint and wave.
time: 20 minutes
needs: Scripts and components (gameplay/components)
---

Your scripts never read keys directly. They read **actions**: named
inputs such as `move_x` or `jump`, defined in the **Input Map** panel and
bound to any number of keys, mouse buttons and gamepad controls. It's the
same idea as Unity's Input Actions or Godot's Input Map. Players get the
same game whatever they hold, and a [replay](gameplay/replays) can play
back exactly what they pressed, because actions are what a recording
stores.

In this guide you add two actions to the example, `sprint` and `wave`,
and a script on Jac that runs while **Left Shift** is held and counts
waves.

:::shot tools-input-map
The Input Map panel on the example: the move_x, move_z, move_y, jump and look_x actions, with move_x open showing its D, A and gamepad left_x bindings
caption: The Input Map panel.
:::

## Actions and bindings

An action is a **button** (down or up) or an **axis** (a value, -1 to 1
unless you untick **Clamp to -1..1**). Each **binding** is one control
that drives it:

| Source | Controls | Use it for |
| --- | --- | --- |
| **Key** | Any key: `W`, `Space`, `LShift`, `Enter`, ... | Buttons, and axes with a **Scale** of 1 or -1 |
| **Mouse button** | `left`, `middle`, `right`, `x1`, `x2` | Buttons |
| **Mouse axis** | `x`, `y` (motion) | Looking around |
| **Mouse wheel** | `x`, `y` | Zoom, scrolling through items |
| **Gamepad button** | `south`, `east`, `west`, `north`, `start`, the shoulders, the d-pad, ... | Buttons |
| **Gamepad axis** | `left_x`, `left_y`, `right_x`, `right_y`, `left_trigger`, `right_trigger` | Movement, and buttons from triggers |

A new project starts with `move_x`, `move_z` and `move_y` (axes: **D** and
**A**, **S** and **W**, **E** and **Q**, and the left stick), `jump`
(**Space** and the gamepad's south button) and `look_x` (the mouse and the
right stick). The built-in player controller uses the three move axes and
`jump`. Every field is listed in [Input Map](editor-tools/input-map).

## Add the actions

:::steps
### Open the Input Map
Open the example, then **View > Input Map**. It opens on the right.

### Add a button action
Type `sprint` in the **action name** field at the bottom and press **Add
button**. The new action appears with a header; click it to open it.

### Bind it
Press **Capture binding**, then press **Left Shift**. The panel says
*Bound key "LShift" to sprint*. Press **Capture binding** again and press
the left shoulder button on a gamepad if you have one.

### Add the second action
Add another button called `wave`, and capture **G** for it.
:::

Every change is one undo step, and **Save** (**Ctrl+S**) writes the map
to the project's `input.kdl`.

## Read them from a script

The three calls are:

| Call | Returns | Unity |
| --- | --- | --- |
| `kly_action(s, "move_x")` | The action's value: -1 to 1 for an axis, 0 or 1 for a button | `Input.GetAxis` |
| `kly_action_down(s, "sprint")` | Whether it is held this tick | `Input.GetButton` |
| `kly_action_pressed(s, "wave")` | Whether it went down this tick (true for one tick) | `Input.GetButtonDown` |

:::steps
### Make the script
Choose **File > New Script...**, keep **Script (.c)**, name it `Sprint`
and press **Create**. A script made this way isn't attached to anything:
`.player = true` below puts it on the player when the game starts.

### Write it
Replace the file with:

:::snippet snippets/gameplay-input.c#script
:::

Press **Ctrl+S**. The Code panel's header says *Built: hot reloaded*.

### Play
Press **F5** and keep the mouse over the game view, which gets your input while it is hovered. Walk with
**W A S D**, hold **Left Shift** to run, and press **G**: the Console
shows `[Sprint] wave 1`.
:::

The game only gets input while the mouse is over the viewport.

## Good to know

- **Names are matched exactly.** `kly_action(s, "Jump")` reads nothing if
  the action is `jump`. An action that doesn't exist reads 0 and false.
- **Pressed is per tick.** A script that checks `kly_action_pressed` in
  `on_update` sees each press once. Don't check it in `on_fixed_update`
  and `on_update` both and expect two.
- **Several bindings add up.** **A** has a **Scale** of -1 on `move_x` and
  **D** has 1, so holding both reads 0. A clamped axis stays within -1 and
  1 however many controls push it.
- **Triggers and sticks as buttons.** On a button action, a gamepad axis,
  mouse axis or wheel counts as down from its **Threshold** (0.5 by
  default).
- **UI input is separate.** Clicks on your game's menus reach scripts as
  UI events (`kly_ui_clicked`), not actions: see [A HUD with
  kgui](look/hud).

## Limitations

- Mouse motion can't be captured; pick **Mouse axis** and its control in
  the binding's drop-downs instead.
- Players can't rebind controls in a built game yet: the bindings are the
  ones in `input.kdl`. See [Known issues](reference/known-issues).

## Troubleshooting

| You see | What to do |
| --- | --- |
| Nothing happens when you press the key | Move the mouse over the game view: input reaches the game only while the mouse is over the viewport. Check the action's name in the script. |
| *That control has no name in input.kdl* | The key you pressed can't be stored; pick another. |
| The axis drifts on a gamepad | Raise the binding's deadzone (**dz**), 0.2 is a good start. |

## Next

- [Physics queries and triggers](gameplay/physics): push what's in front
  of the player.
- See the reference: [Input Map](editor-tools/input-map), every field of the panel.
- [Deterministic replays](gameplay/replays): why scripts read actions only.
