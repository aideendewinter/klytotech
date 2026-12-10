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
| **Mouse axis** | `x`, `y` (motion; **Capture binding** takes it when you move the mouse) | Looking around |
| **Mouse wheel** | `x`, `y` | Zoom, scrolling through items |
| **Gamepad button** | `south`, `east`, `west`, `north`, `start`, the shoulders, the d-pad, ... | Buttons |
| **Gamepad axis** | `left_x`, `left_y`, `right_x`, `right_y`, `left_trigger`, `right_trigger` | Movement, and buttons from triggers |

A new project starts with `move_x`, `move_z` and `move_y` (axes: **D** and
**A**, **S** and **W**, **E** and **Q**, and the left stick), `jump`
(**Space** and the gamepad's south button), `look_x` and `look_y` (the
mouse and the right stick, across and up and down). The built-in player
controller uses the three move axes and `jump`; the player's camera turns
with `look_x`, and a first-person camera looks up and down with `look_y`. Every field is listed in [Input Map](editor-tools/input-map).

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

## Let players rebind

An options screen can let players choose their own controls, as
Unity's `PerformInteractiveRebinding` does:

| Call | What it does |
| --- | --- |
| `kly_input_listen(s, "jump", 0, sources)` | The next key, mouse button, wheel, gamepad button, stick or mouse motion the player uses becomes `jump`'s binding 0. **Escape** cancels. `sources` limits what counts (`KLY_LISTEN_KEYS`, `KLY_LISTEN_MOUSE_MOTION`, ...; 0 for all) |
| `kly_input_rebound(s, &action, &bound)` | True in the tick a listen ended; `bound` is false when it was cancelled |
| `kly_input_rebind(s, "jump", 0, &binding)` | Sets binding 0 from code; `NULL` removes it. A slot one past the last adds a binding |
| `kly_input_reset(s, "jump")` | The project's bindings again (`NULL`: every action) |
| `kly_input_binding`, `kly_input_binding_count`, `kly_input_binding_label` | What an action is bound to, and a name for it to show (`Space`, `Mouse Left`, `-Mouse Y`) |

:::snippet snippets/gameplay-input.c#rebind
:::

A listen keeps the slot's settings (scale, threshold, the gamepad it
reads), as **Capture binding** does in the editor. Moving the mouse about
40 pixels one way binds that mouse axis, with a negative scale for left
or up. The key that a listen takes doesn't also reach the game, so it
doesn't jump as it is bound.

### Where the bindings go

Bindings are the player's, like their settings. Changes are written to
`input.user` beside the player's `settings.user` (in Play, the project's
`.klyto` folder) when the settings are saved, holding only the actions
that differ from `input.kdl`. When no action differs the file is
removed. The next start reads it over `input.kdl`. Bindings aren't part
of a saved game, so loading a save keeps the player's controls.

### What a replay records

A recording keeps the actions' values each tick, not the keys, so a
replay doesn't depend on the bindings. It also keeps:

- the bindings in effect when recording started, put back before the
  first replayed tick, so `kly_input_binding` reads the same in the
  replay;
- each listen's answer, as a game UI event at the tick it came in.
  Rebinds from code, and resets, are script calls, which the replay makes
  again.

A replay never writes `input.user`. See [Deterministic
replays](gameplay/replays).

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
