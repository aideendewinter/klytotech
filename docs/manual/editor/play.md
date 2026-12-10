---
title: Play mode
summary: Play, pause, step and stop the game inside the editor, record and replay it, and what changes reach a running game.
---

**Play** runs your game inside the editor's viewport, like Unity's Play
mode. The game runs as a separate program, so a crash in your code only
ends the game, never the editor, and stopping it never changes your
scene.

:::shot gameplay-play-running
The viewport showing the running game inside a green frame, the Play panel beside it with Running, the profiler line and the Watch list
caption: The example running in the viewport, and the **Play** panel.
:::

## Start and stop

| Command | Shortcut | Where | What it does |
| --- | --- | --- | --- |
| **Play** | F5 | **Play** menu, toolbar, Play panel | Starts the game from the project's start zone. |
| **Stop** | Shift+F5 | **Play** menu, toolbar, Play panel | Ends the game; while it is still starting, cancels the start. |
| **Pause / Resume** | F6 | **Play** menu, Play panel | Freezes the simulation (the game still draws), or lets it run. |
| **Step** | F7 | **Play** menu, Play panel | While paused, runs exactly one tick. |
| **Play from here** | | **Project Settings** | Starts the game in the active zone instead of the start zone. |

The game ticks 60 times a second; one **Step** is one tick (1/60 s).

### What Play does

1. Saves the project and world files that changed (new zones, links,
   names, terrain settings), your animation clips and the tilesets you
   changed.
2. Takes the zones as they are in the editor, saved or not, with unsaved
   terrain. Your scene doesn't have to be saved to play it.
3. Cooks assets that need it and builds your scripts and game modules
   (*Preparing*). A module that doesn't build is left out, with a message:
   the game plays without it.
4. Starts the game (*Starting*), then shows it (*Running*).

Building may take up to 180 seconds and starting up to 90 before the
editor gives up with *Play could not start* and the reason.

## The game in the viewport

While the game runs, the viewport shows the game inside a green frame,
with its state and tick count in the bottom-left corner. The game gets
the keyboard and mouse while the mouse is over the viewport. The editor's
shortcuts (F5 to F7, Ctrl+Z, ...) still work there. There is no separate
game window; the picture follows the viewport's size, up to 1920 × 1200.

You hear the game too: its **Sound Emitters** and the sounds your scripts
play ([Play sounds from scripts](gameplay/sounds)). Slots your scripts
save go to the project's `.klyto/saves` folder ([Saves](gameplay/saves)),
so they are there the next time you play.

## The Play panel

Open it with **View > Play**; it is open in the default layout, along the
bottom. It opens by itself when the game fails to start or crashes.

| Control or line | What it shows or does |
| --- | --- |
| State | **Stopped**, **Preparing**, **Starting**, **Running**, **Paused**, **Crashed** or **Failed**. |
| **Play** (**Retry** after a failure, **Restart** after a crash) | Starts the game. |
| **Record** | *Play and record the session (its input and a digest of the game's state every tick) to .klyto/replays/last.krec*. The recording that was there is kept as `.klyto/replays/N.krec` first (see **Record and replay** below). |
| **Replay** | *Play the last recording again with its input, checking every tick against the recorded state*: the latest, `last.krec`. Greyed out until there is one. |
| **Stop**, **Pause** / **Resume**, **Step** | While the game runs. |
| **Crash child** | *Debug: makes the play process crash, to check that the editor survives it*. |
| Progress | What Play is doing: *Building game module ...*, *Cooking N assets*, *Starting: loading the zones*, ... |
| Replay status | While recording, *Recording (saved when the session stops)*; after **Stop**, what the game reports: *Recorded N ticks: Replay plays them again*, or *The recording could not be saved* in red. After a replay, *Replay verified: N ticks match the recording*, or *Replay diverged at tick N: ...* with the component and entity that first differ (see [Deterministic replays](gameplay/replays)). |
| Profiler | The tick, the time per tick in milliseconds, the number of entities, the frame time, and a graph of the last 30 seconds of tick times. |
| **Game process N** | The game's process id, to attach a debugger ([below](#attaching-a-debugger)). |
| **Watch** | Fields pinned from the Inspector's game view, with their values in the game ([below](#live-values-and-watch)). |

### When it goes wrong

*Play could not start* lists the reason (a module that took too long to
build, assets still cooking, the game process not starting). A crash
shows *Play session crashed*, the stack trace and the last log lines, and
a message with **Restart**. The game's log lines appear in the
**Console**, starting with `[play]`.

## Edit while the game runs

You can keep editing while the game runs. These changes reach it at once:

- the **selected entity**'s components: fields you change in the
  Inspector set to **Scene**, components you add or remove, and undo and
  redo of those;
- each world's **Environment**, **Wind** and **Ocean**;
- your scripts, rebuilt when you save them (see [Hot
  reload](gameplay/hot-reload)).

While the game runs, the Inspector starts on **Game**: it shows the
game's values of the selected entity, read-only, and editable while the
game is paused. Those edits change only the game (see [Live values and
Watch](#live-values-and-watch)). Switch it to **Scene** to
edit the scene.

A recording keeps every edit that reaches the game, so **Replay** makes
it again at the same tick.

Everything else (new and deleted entities, other entities, terrain,
plants, tiles, zones, links, materials, settings, the input map) reaches
the game the next time you press Play. Your edits are ordinary edits: they
stay in the editor when you stop, and **Undo** takes them back. What the
game does to its own copy (an entity it moves, a door it opens) never
comes back to the editor.

While the game runs, the viewport shows the game, so its editing tools
(selecting, the gizmos, the Build and brush tools) and overlays are
unavailable until you press **Stop**: its bottom-right corner says
*Editing tools are unavailable while the game runs: Stop to edit*. Edit
the selected entity in the **Inspector** instead. The effect preview is
hidden, the editor stops checking for
files changed on disk, and a world can't be deleted.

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

## Record and replay

**Record** (or **Play > Play and Record**) plays and records everything
you do; **Stop** saves it, and the Play panel shows what the game
reports (*Recorded N ticks: Replay plays them again*). **Replay** (or
**Play > Replay Last Recording**) plays the latest recording again and
checks that the game reaches the same state on every tick. At the end it
pauses on the last frame.

The latest recording is `.klyto/replays/last.krec` (with its digests in
`last.krec.khash`), the file `klyto-player --replay` takes too. Each
**Record** first moves the one before to `.klyto/replays/N.krec`, N one
past the highest number there, and keeps the newest ten of those; to
replay an older one, copy it over `last.krec`. If a new recording can't
be saved, **Replay** is greyed out until you record again.

A recording keeps what the game read from `.klyto/saves` (the slots it
listed and the saves it loaded), so a session that saved and loaded
replays the same even after you delete those slots; a replay never
writes or deletes a slot.

## Next

- [Deterministic replays](gameplay/replays).
- [Hot reload](gameplay/hot-reload).
- [Package your game](ship/package): the game outside the editor.
