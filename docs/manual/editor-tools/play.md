---
title: Play
summary: The Play panel and the Play menu - running the game in the editor, pausing and stepping it, recording and replaying a session, the live transform, the profiler line and crash reports.
---

**Play** runs your game inside the editor, in the viewport, like Unity's
Play mode. The game runs as a separate program: it plays your unsaved
edits, but nothing it does changes your scene, and if your code crashes
only the game stops. The **Play** panel shows what it is doing.

:::shot gameplay-play-running
Play mode running the example: the viewport framed in green, the Play panel in state Running with its profiler graph and the Stop, Pause and Step buttons, and the Console with the session's lines
caption: The Play panel while the game runs.
:::

## Open it

**View > Play**. It is docked along the bottom. It also opens by itself
when a play session crashes or can't start.

## The Play menu

| Command | Key | What it does |
| --- | --- | --- |
| **Play** | **F5** | Saves the project and world files, builds your scripts and modules for the game, and starts it in the viewport. |
| **Stop** | **Shift+F5** | Ends the game. The scene is as it was before you pressed Play, plus the edits you made while playing. |
| **Pause / Resume** | **F6** | Stops the game between two ticks; again to go on. |
| **Step** | **F7** | Runs one tick, then pauses. |
| **Play and Record** | | Plays and records the session (see below). |
| **Replay Last Recording** | | Plays the last recording again and checks it. |
| **Crash Play Session (debug)** | | Makes the game crash on purpose, to see that the editor survives it. |

The toolbar's Play and Stop buttons do the same as **F5** and
**Shift+F5**. These keys don't work while a text field or the Code panel
has the keyboard.

## The panel

When the game isn't running:

| Control | What it does |
| --- | --- |
| State | *Stopped*, *Crashed* or *Failed*. |
| **Play** | Starts the game. After a crash it reads **Restart**, after a failed start **Retry**. |
| **Record** | Plays and records the session, its input and a digest of the game's state every tick, to `.klyto/replays/last.krec` in the project. |
| **Replay** | Plays the last recording again with its input, checking every tick against the recorded state. Greyed out until you have recorded. |

While it runs:

| Control | What it does |
| --- | --- |
| State | *Preparing*, *Starting*, *Running* or *Paused*. |
| **Stop** | Ends the game. |
| **Pause** / **Resume** | As **F6**. |
| **Step** | As **F7**. |
| **Crash child** | Debug: makes the play process crash. |

Below them:

- **Progress** while it starts: *Cooking N asset(s)*, *Building game
  module scripts (1 of 1)*, *Starting the game process*, *Starting: <stage>*.
- **Replay status**: *Recording (...)*, *Recorded: Replay plays the session
  again*, *Replay verified*, or where a replay diverged (in red).
- **Profiler**: *tick N, ms/tick, entities, frame ms, frames*, and a
  graph of the last two seconds' tick times.
- **Live: KlyTransform**: the selected entity's transform as the game
  has it now, updated several times a second.

## The viewport while playing

The viewport shows the game, framed in green, with the state and the
tick at the bottom left. The game gets your keyboard, mouse and gamepad
while the mouse is over the viewport. While it starts, the viewport says
what it is waiting for. The game's sounds play through your speakers,
and its save slots go to the project's `.klyto/saves` folder.

## Editing while playing

You can keep editing. Changes to the selected entity's components (in
the Inspector, with the gizmos, or with Add Component and Remove) and to
the **Environment** reach the running game at once, without saving, and
stay when you stop. **Undo** takes them back in the game too. New
entities and other changes take effect the next time you press Play.
Saving a script reloads it in the game ([Hot reload](gameplay/hot-reload)).

## When it goes wrong

**It can't start.** The panel says *Play could not start* and why, and
the button reads **Retry**. Script errors are in **Problems**. A game
module that doesn't build is left out (*playing without it*), with a
notification.

**It crashes.** A message says *The play session crashed. See the Play
panel for the stack trace; Restart is there.* The panel shows *Play
session crashed* and a report: how the game ended (its exit code or the
signal), a stack trace where the system provides one, and the last lines
it logged. The editor and your scene are unaffected. **Restart** plays
again.

## See also

- [Debug a script](gameplay/debugging), [Deterministic replays](gameplay/replays).
- [A tour of the editor](start/editor-tour).
