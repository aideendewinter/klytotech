---
title: Debug a script
summary: Find out what a script is doing - log to the Console, read build errors in Problems, pause and step the game a tick at a time, read a crash report, and reproduce a bug with a recording.
time: 20 minutes
needs: Scripts and components (gameplay/components)
---

When a script does something you didn't expect, the editor gives you
four tools: the **Console** for what your script says, the **Problems**
panel for code that doesn't build, **Pause** and **Step** to watch the
game tick by tick, and **Record** and **Replay** to make a bug happen
again exactly. There is no breakpoint debugger in the editor yet; this
page also says what to do instead.

:::shot gameplay-play-running
Play mode running the example: the Play panel in state Running with its profiler graph and the Stop, Pause and Step buttons, and the Console with the play session's lines
caption: The Play panel and the Console while the game runs.
:::

## Log what happens

`kly_print`, `kly_warn` and `kly_error` write a line to the **Console**,
like Unity's `Debug.Log`, `LogWarning` and `LogError`. They take a
`printf` format, and the line starts with your script's name:

:::snippet snippets/gameplay-debug.c#script
:::

In play, the lines come from the game, so the Console shows them as
`[play] [Patrol] guard starts at tick 0`. Warnings are yellow and errors
red.

Two habits keep the Console readable:

- **Log events, not states.** A `kly_print` in `on_update` writes sixty
  lines a second. Log when something changes, or warn once with a
  `bool` field as `Patrol` does with `warned`.
- **Print the tick** (`s->tick`) when order matters. With Step (below) you
  can then stop at exactly that tick.

The Console keeps the last 512 lines and cuts each to about 240
characters; **Clear** empties it. It has no filter or search yet. A
built game writes the same lines to its log.

## Watch values in the Inspector

A field marked `KLY_READ_ONLY` shows in the Inspector but can't be typed
into: good for values a script computes, such as `distance_left` above.

:::note
**The Inspector shows the scene, not the running game.** While you play,
the Inspector edits the scene and sends your changes to the game; it
doesn't show the values the game has computed since. The one live view
is the **Play** panel's **Live: KlyTransform** for the selected entity.
To follow a script's state while it runs, log it.
:::

## Pause and step

| Command | Key | What it does |
| --- | --- | --- |
| **Play > Pause / Resume** | **F6** | Stops the game between two ticks, and starts it again |
| **Play > Step** | **F7** | Runs one tick, then pauses |
| **Play > Stop** | **Shift+F5** | Ends the play session |

The **Play** panel shows the state (*Running*, *Paused*), the tick
number, and a graph of how long each tick takes. Pause, then press **F7**
and watch the Console: each press is one tick of every script.

## When a script doesn't build

Saving a script builds it. If it doesn't build, the Code panel's header
says *Build failed: 1 error*, the line is underlined in red, and the
**Problems** panel lists `scripts/Patrol.c:LINE: message`. Click the
problem to go to the line. The last version that built keeps running, so
the game doesn't stop. See [Your first
script](gameplay/first-module#in-the-editor).

## When the game crashes

Scripts are compiled for debugging in the editor: reading through a
`NULL` pointer, dividing an integer by zero or overflowing a signed
integer stops the game on the spot instead of carrying on with bad
values. The game runs as a separate program, so a crash only ends the
game:

1. A message says *The play session crashed. See the Play panel for the
   stack trace; Restart is there.*
2. The **Play** panel shows *Play session crashed*, the signal, a stack
   trace (on Linux) and the last lines the game logged.
3. **Restart** plays again.

The stack trace names your script's functions, such as
`Patrol_on_update`. The most common cause is using a pointer from
`kly_get`, `kly_get_mut` or `kly_transform_of` without checking it for
`NULL`: an entity may not have the component, or may be gone.

## Make a bug happen again

Because the game is deterministic, a bug you saw once can be replayed as
often as you like:

1. **Play > Play and Record** (or **Record** in the Play panel) and play
   until the bug happens; then **Stop**.
2. Add `kly_print` lines where you suspect the problem.
3. **Replay** plays the same session again with your new logging, tick for
   tick.

Replay also checks every tick against the recording. *Replay verified*
means your change didn't alter the game; a report of where it diverged
means it did, or that a script breaks the [rules](gameplay/replays#rules).

## A native debugger

There are no breakpoints in the editor. If you need to step through C
code line by line, the game modules are built with debug information, so
a debugger such as gdb, lldb or Visual Studio can attach to the play
session's process. That happens outside the editor and isn't covered by
this manual. See [Known issues](reference/known-issues).

## Next

- See the reference: [Console](editor-tools/console), [Code](editor-tools/code) and
  [Play mode](editor/play), every control of the panels used here.
- [Deterministic replays](gameplay/replays): recording in depth.
- [Hot reload](gameplay/hot-reload): fix the bug while the game runs.
