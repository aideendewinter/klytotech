---
title: Effects
summary: Every control of the Effects panel, which edits the transition a world shift plays, with its curves, per-world post effects, sound cues and the preview.
---

The **Effects** panel edits *effects* (`.kfx` files): the transition a
world shift plays when the player moves between paired worlds, such as a
crossfade, a dissolve, a radial wipe or heat haze, with its timing curves,
each world's tint and post effects, and sounds. The task guide is [Author
a world shift](worlds/shifts).

:::shot editor-effects
The Effects panel on fx/shift_death.kfx: composite, duration, the t curve with its keys, the post entries and cues, and the preview half-way through over the Entrance Hall
caption: The **Effects** panel previewing the example's death shift.
:::

## Open it

**View > Effects**, or double-click a `.kfx` file in **Assets**. It is
closed in a new project and docks on the right. One effect is open at a
time.

## The file row

| Control | What it does |
| --- | --- |
| **Effect** | Picks an effect to open, from every `.kfx` in the project. Asks first when the open one has unsaved changes. |
| Name field | The name for a new effect; default `shift_new`. |
| **New Effect** | Writes `assets/fx/NAME.kfx` (a one-second dissolve) and opens it. Saves the open effect first, without asking. |
| **Save** | Saves the open effect, and any effect whose changes undo kept aside (see Undo and play mode below); enabled when the open effect has changes. **File > Save** saves it too while the panel has focus. |

With nothing open the panel says *Pick an effect or make a new one.*

## Preview

| Control | Default | What it does |
| --- | --- | --- |
| **Preview in viewport** | off | Plays the effect over the viewport: the scene blends into the empty sky, the camera follows the **shake** and **fov** curves, and the post effects show. |
| **Loop** | on | Plays it over and over. Off, a slider scrubs it (u, 0 to 1). |

While previewing, the panel shows the time (u) and the **t** curve's
value, and names each cue as it passes. Cues that name a sound play it.

## Effect

| Field | Range | What it does |
| --- | --- | --- |
| **Composite** | **crossfade**, **dissolve**, **radial-wipe**, **heat-haze**, **custom** | How the two worlds' views are blended. **radial-wipe** spreads out from the player. |
| **Shader** | | With **custom**: the name of a shader in your project. Until you type one, the panel shows *Type the name of a shader in your project.* and the effect is saved as `custom`. Typing a built-in's name (such as `dissolve`) picks that built-in. |
| **Duration** | 0 to 60 s | How long the transition takes (the preview uses 1 s when 0). |

## Curves

Curves run over the transition's time, 0 to 1. **t** drives the
composite (0 is the world you leave, 1 the one you arrive in); **shake**
and **fov** move the camera; others (such as **strength**) go to the
composite in order.

Each curve has a plot and a table of keys: the time (**at**, 0 to 1), the
value, and how it goes to the next key (**linear**, **step** or
**smooth**), with a button to remove the key. **Key** adds one (up to 16)
after the last. The trash button by a curve's name removes the curve.

**t**, **strength**, **shake** and **fov** add the curve when it is
missing (up to 8 curves). A new **t** goes from 0 to 1; the others start
flat at 0.

## Post (per world)

*Applied to a world's view while the blend runs, scaled by the blend.* Up
to 4 entries, each with **World**, **Desaturate** (0 to 1), **Distortion**
(0 to 1), **Tint** (white is none) and **Remove post**. **Post** adds one
for the viewport's world.

## Cues

*Audio played once when the blend passes their time.* Each cue has a name
(a sound asset, such as `sfx/whoosh.ogg`) and a time (0 to 1). A name
that isn't a sound is an event your scripts can listen for. **Cue** adds
one, up to 8.

## Undo and play mode

Each change (a whole drag) is one undo step, *Edit effect*. Undoing a
change to an effect that isn't open opens it first; the open effect's
unsaved changes are kept: it stays in the list of unsaved files, **Save**
writes it, and opening it again brings the changes back. **New Effect**,
**Save** and the preview aren't undo steps.

The preview isn't drawn while the game runs, and changes to effects
aren't sent to a running game.

## Next

- [Author a world shift](worlds/shifts): the task guide.
- [Environment and sky](editor/environment).
