---
title: Debug a script
summary: Find out what a script is doing - log to the Console, watch its fields live in the Inspector, read build errors in Problems, pause, step and change values, read a crash report, reproduce a bug with a recording, and attach a native debugger.
time: 20 minutes
needs: Scripts and components (gameplay/components)
---

When a script does something you didn't expect, the editor gives you
five tools: the **Console** for what your script says, the
**Inspector** and the **Watch** list for its values as the game has
them, the **Problems** panel for code that doesn't build, **Pause** and
**Step** to go through the game tick by tick, and **Record** and
**Replay** to make a bug happen again exactly. For breakpoints, attach a
native debugger to the game's process (the end of this page).

:::shot gameplay-play-running
Play mode running the example: the Play panel in state Running with its profiler graph, the Stop, Pause and Step buttons, the game process id and a Watch list of two fields, and the Console with the play session's lines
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

While the game runs, select the entity: the **Inspector** shows its
components and scripts **as the game has them**, refreshed four times a
second. A script's fields show what the script has set them to, such as
`distance_left` above, and the transform shows where the game has moved
it. The values are read-only while the game runs; **Scene** at the top
of the Inspector switches back to the scene's values.

To keep a field in view while you select other things, right-click it
and choose **Watch Patrol.distance_left**. It joins the **Watch** list in
the **Play** panel with its value in the game. The list keeps its fields
for the next play session too.

A field marked `KLY_READ_ONLY` shows in the Inspector but can't be typed
into, in the scene or the game: good for values a script computes.

## Pause and step

| Command | Key | What it does |
| --- | --- | --- |
| **Play > Pause / Resume** | **F6** | Stops the game between two ticks, and starts it again |
| **Play > Step** | **F7** | Runs one tick, then pauses |
| **Play > Stop** | **Shift+F5** | Ends the play session |

The **Play** panel shows the state (*Running*, *Paused*), the tick
number, and a graph of how long each tick takes. Pause, then press **F7**
and watch the Console and the Watch list: each press is one tick of
every script.

### Try a value while paused

While the game is paused, the Inspector's game values can be edited:
set `speed` to 0, press **F7**, and see what the script does. The change
goes to the game only (the scene keeps its value) and is a **debug
edit**: if you are recording, the recording keeps it, and **Replay**
makes it again at the same tick, so the replay still verifies.

## When a script doesn't build

Saving a script builds it. If it doesn't build, the Code panel's header
says *Build failed: 1 error*, the line is underlined in red, and the
**Problems** panel opens with `scripts/Patrol.c:LINE: message`. Click
the problem to go to the line. The count in the Code panel's header is
your scripts' and modules' own errors; a failed **Build Game** reports
in Problems too but isn't counted there. The last version that built keeps running, so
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

There are no breakpoints in the editor, but the game runs as its own
process and your scripts and modules are built with debug information,
so a native debugger can attach to it and stop in your code:

1. Play, and read **Game process N** in the **Play** panel.
2. Attach: `gdb -p N` on Linux (or `lldb -p N`), or Visual Studio's
   **Debug > Attach to Process...** on Windows, choosing the
   `klyto-editor` process with that id.
3. Set a breakpoint on a callback, `break Patrol_on_update` in gdb, and
   continue. When it stops, `bt` shows the stack and `print *self` the
   script's fields.

While stopped at a breakpoint the game is frozen, and the editor goes on
working. Continue or detach before **Stop**. A hot reload loads a new
copy of the script, so set its breakpoints again after saving. Some Linux
systems only let a debugger attach to its own children; see
[Play](editor/play#attaching-a-debugger).

## Next

- See the reference: [Console](editor-tools/console), [Code](editor-tools/code) and
  [Play mode](editor/play), every control of the panels used here.
- [Deterministic replays](gameplay/replays): recording in depth.
- [Hot reload](gameplay/hot-reload): fix the bug while the game runs.
