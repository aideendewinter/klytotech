---
title: Play
summary: The Play panel and the Play menu - running the game in the editor, pausing and stepping it, recording and replaying a session, live values and the Watch list, the profiler line, crash reports and attaching a debugger.
---

**Play** runs your game inside the editor, in the viewport, like Unity's
Play mode. The game runs as a separate program: it plays your unsaved
edits, but nothing it does changes your scene, and if your code crashes
only the game stops. The **Play** panel shows what it is doing.

:::shot gameplay-play-running
Play mode running the example: the viewport framed in green, the Play panel in state Running with its profiler graph, the Stop, Pause and Step buttons, the game process id and a Watch list of two fields, and the Console with the session's lines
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
- **Game process N**: the game's process id, to attach a native
  debugger (below).
- **Watch**: fields you pinned, with their values in the game (below).

## Live values and Watch

While the game runs, select an entity and the **Inspector** shows the
game's values of its components and scripts, refreshed four times a
second: where the game has moved it, a script's counters, what a
component holds now. They are read-only while the game runs. The switch
at the top of the Inspector goes back to **Scene**, the scene's values,
which you can edit as before (see below).

To keep an eye on a field without keeping its entity selected,
right-click it in the Inspector's game view and choose **Watch
Component.field**. The **Watch** list in the Play panel shows each pinned
field as *entity  Component.field* and its value in the game. The bin
button removes it. The list stays until you close the editor, so the
same fields show the next time you play. A field whose entity is gone
reads *(no Component)*.

### Changing values while paused

Pause the game (**F6**) and the Inspector's game values can be edited.
Each change goes to the game, not the scene, before the next tick. It is
a **debug edit**: when you are recording, the recording keeps it, and a
**Replay** makes the same change at the same tick, so replays stay exact.
The scene keeps its values. Use **Scene** in the Inspector to change the
scene.

## Attaching a debugger

There are no breakpoints in the editor. The game is a separate process
whose scripts and modules are built with debug information, so a native
debugger can attach to it while it runs. The Play panel shows its id as
**Game process N**:

- Linux: `gdb -p N` (or `lldb -p N`), then `break Patrol_on_update` and
  `continue`. On distributions that restrict attaching, run
  `sudo sysctl kernel.yama.ptrace_scope=0` once, or start gdb with
  `sudo`.
- Windows: Visual Studio's **Debug > Attach to Process...**, the process
  `klyto-editor.exe` with that id, then open the script's `.c` file and
  set a breakpoint.

While the debugger holds the game at a breakpoint, the game is frozen:
the viewport keeps its last frame and the editor stays usable. Detach
(or continue) before pressing **Stop**, or the editor waits a few
seconds before ending the game. Scripts are rebuilt on save, so set the
breakpoint again after a hot reload.

## The viewport while playing

The viewport shows the game, framed in green, with the state and the
tick at the bottom left. The game gets your keyboard, mouse and gamepad
while the mouse is over the viewport. While it starts, the viewport says
what it is waiting for. The game's sounds play through your speakers,
and its save slots go to the project's `.klyto/saves` folder.

## Editing while playing

You can keep editing. With the Inspector on **Scene**, changes to the
selected entity's components (fields, Add Component and Remove) and to
the **Environment** reach the running game at once, without saving, and
stay when you stop. A recording keeps them as debug edits, so a replay
makes them too. **Undo** takes them back in the game too. New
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
