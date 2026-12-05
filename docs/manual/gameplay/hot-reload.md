---
title: Hot reload
summary: Change a game module's code and its component layout while the game runs, read the migration report, recover from a build error, and learn the rules a reloadable module follows.
time: 30 minutes
needs: Your first game module (gameplay/first-module)
---

A game module is rebuilt and reloaded while the game keeps running: you
save the file, the runtime compiles it, and the next frame runs the new
code on the same world, with your components' values carried over. In
this guide you change the `bobber` module from
[Your first game module](gameplay/first-module) while it runs:

- change a field's type, remove a field and add two, and read the
  migration warning;
- give the module per-load state (a query and a counter) and release it
  correctly;
- break the build on purpose and see the old code keep running;
- play the same module from the editor's play mode.

## How a reload works

With `--hot-reload` (or in the editor's play mode), the runtime watches
each module's `.c` files and the `.h` files in `src/NAME/`. At the next
**frame boundary** (between frames, never inside a tick) after a change
has been quiet for 50 ms, it:

1. builds the module again, into a new file `.klyto/bin/NAME.<n+1>.so`.
   The build runs in the main thread, so the window stops for the few
   seconds it takes;
2. opens the new library. If the build or the open fails, it logs the
   error and **the old library keeps running**;
3. calls the old library's `kly_module_unload`;
4. removes every system the module registered;
5. sets `ctx->module_user` to `NULL` and increments `ctx->generation`;
6. calls the new library's `kly_module_load`. Each `KLY_MODULE_REGISTER`
   of a component whose layout changed **migrates** the live values to the
   new layout;
7. **orphans** components the module registered before but not this time:
   their hooks are cleared, their data stays in the ECS;
8. closes the old library.

Component data never leaves the ECS. Everything else the old library had
(its globals, its function pointers, memory it allocated) is gone or about
to be.

## Change the module while it plays

:::steps
### Start the game with hot reload
```sh
KLY_INCLUDE_DIR=$PWD/include zig-out/bin/klyto-player ~/jac-bobber --hot-reload
```

`--hot-reload` implies `--modules`. The crate from the first guide bobs in
the hall, and the log shows:

```text
[info] bobber:0: bobber generation 1 loaded
```

Keep the window open and visible beside your editor.

### Replace the component and the system
In `~/jac-bobber/src/bobber/bobber.c`, replace the head, the component and
the system with this version:

:::snippet snippets/gameplay-bobber-v2.c#head
:::

:::snippet snippets/gameplay-bobber-v2.c#component
:::

:::snippet snippets/gameplay-bobber-v2.c#system
:::

Compared with the first version: `period` is a `double` now, `offset` is
gone, `sway` and `base` are new.

### Add per-load state
Add the state, the census system, and the new `load` and `unload`:

:::snippet snippets/gameplay-bobber-v2.c#state
:::

:::snippet snippets/gameplay-bobber-v2.c#load
:::

:::snippet snippets/gameplay-bobber-v2.c#unload
:::

### Save the file
The window pauses for a moment while the module compiles, then the crate
goes on bobbing from where it was. The log shows the migration, then the
new generation:

```text
[warn] ecs.c:1235: migrating Bobber:
Bobber.offset: removed, value dropped
[info] bobber:0: bobber generation 2 loaded
```

Ten seconds later, and every ten seconds after:

```text
[info] bobber:0: 1 bobber(s) in the resident zones
```
:::

### What just happened

The ECS matched the old and new `Bobber` layouts **field by field, by
name**:

- `height`, `time`, `base_y`, `ready`: same name, same type, copied.
- `period`: `float` to `double`, a safe conversion, converted without a
  word.
- `offset`: no longer in the struct: dropped, with the warning you saw.
- `sway`, `base`: new, so they keep their initial value, zero. The new
  system notices the zero `base` and fills it in; a zero `sway` means no
  sway.

The rules, from `engine/core/reflect.c`:

| Old to new | Result |
| --- | --- |
| Same type | Copied. |
| `bool` to an integer or float | Converted. |
| Integer to float | Converted. |
| Integer to integer | Converted if the value fits, else the default and a warning. |
| `float` to `double` | Converted. |
| Float to integer, `double` to `float` | Not converted: default, warning `... not safely convertible, using default`. |
| Enum to enum | By constant name. |
| Strings, structs, vectors to something else | Default, warning `... not convertible, using default`. |
| Fixed array, other length | Common elements kept, warning `array length a -> b`. |
| Field removed | Dropped, warning `removed, value dropped`. |
| Field renamed | Counts as removed plus new: the value is lost. |

:::warn
**A rename loses data.** If a field matters, add the new field, copy the
value over in one reload, then remove the old one in the next.
:::

The same rules apply when a save made with an older layout is loaded: see
[Saves](gameplay/saves).

## Break the build {#break}

:::steps
### Introduce an error
Delete the semicolon after `b[i].ready = true` in `bob_system` and save.

### Read the log
```text
[error] module_host.c:68: module 'bobber': build failed
```

The crate keeps bobbing: generation 2 is still loaded.

:::note
**The compiler's message isn't printed.** On a failed rebuild the runtime
logs only `build failed`; the compiler output goes into the host's report,
which the player doesn't print. Run the compiler yourself to see it:
`zig cc -std=c17 -fsyntax-only -Iinclude -I ~/jac-bobber/src ~/jac-bobber/src/bobber/bobber.c`.
See [Known issues](reference/known-issues).
:::

### Fix it
Put the semicolon back and save. The log shows
`bobber generation 3 loaded`.
:::

## The rules of a reloadable module {#rules}

1. **State that must survive goes in components.** Globals and `static`
   variables start at zero in each new library.
2. **Look up engine components in every `load`.** The variables of
   `KLY_MODULE_USES` are globals too. The same goes for the ids
   `KLY_MODULE_REGISTER` returns.
3. **Free in `unload` what you made in `load`.** Queries from `query_new`,
   memory from `malloc`. Systems are removed for you. After `unload`, the
   host sets `ctx->module_user` to `NULL`.
4. **Keep no pointers into the library outside it.** A function pointer or
   a pointer to a string literal stored in a component dangles once the old
   library closes. Store names or numbers instead.
5. **Pass `.user` from per-load state.** Observer and system contexts must
   point at memory that lives as long as the registration, like the
   `calloc`'d state above.
6. **Don't rename fields you care about.** See the warning above.
7. **New `.c` files need a restart.** The runtime watches the files that
   existed when the module first built. After adding a file to
   `src/NAME/`, restart the game.

Hot reload is a development tool: the time at which a reload happens
depends on when you save, so a session with a reload in it doesn't replay.
Record replays without reloading (see
[Deterministic replays](gameplay/replays)).

## From the editor's play mode

The editor runs play mode in a child process with hot reload always on.

:::steps
### Open the project and press Play
Open `~/jac-bobber` in the editor and press **Play** in the **Play** panel
(or F5). While modules build, the progress line reads, for example,
`Building game module jac_game (1 of 3), 2 s`, and the **Console** shows
one line per module, with its build time:

```text
[play] preparing: cooking assets and building game modules
[play] built game module jac_game (2.4 s)
[play] built game module bobber (1.1 s)
```

A toast reads `Hot reload: bobber loaded` once the child has loaded it.

:::shot gameplay-play-running
The editor in play mode on the example project: the viewport shows the game's image with the player character, the Play panel shows Running with Stop, Pause and Step buttons over its tick-time plot, and the Console lists the play-mode build lines and "Hot reload: jac_game loaded"
caption: Play mode builds the project's modules, then reports each one as it loads.
:::

### Edit and save
Edit `bobber.c` and save while the game runs. The child rebuilds and
reloads at its next frame boundary; its log lines appear in the Console
with a `[play]` prefix. No toast is shown for reloads, only for the first
load.

### Pause and step
F6 pauses and resumes, F7 runs one tick while paused, Shift+F5 stops. The
child reloads only while running or stepping, not while paused.
:::

:::warn
**Module components are missing in editor play mode for zones the editor
has loaded.** Play mode starts from a snapshot of the editor's loaded
zones, and the editor drops components it has no type for (see
[Your first game module](gameplay/first-module#in-the-editor)). The bobbing
crate in the Entrance Hall plays without its `Bobber` there. Zones the
editor hasn't loaded are read from disk and keep them. Until this is fixed,
use `klyto-player --hot-reload` for module work. See
[Known issues](reference/known-issues).
:::

With hot reload on, the runtime also checks the asset sources every 30
frames and recooks what changed.

## Troubleshooting

**Nothing happens when you save.** The player must run with `--hot-reload`
and with a window: `--headless` runs only ticks and never reaches a frame
boundary, so it never reloads. In the editor, the play session must be
running or stepping. Check that you saved the file the module builds from
(`src/NAME/*.c` or `src/NAME.c`).

**`module 'bobber': build failed`.** See [Break the build](#break): run the
compiler yourself to see the message.

**`[warn] ... migrating Bobber:` with `not safely convertible, using
default`.** A field changed to a type the value can't convert to safely.
The entity now has the default; fix it by hand or in code.

**The crate jumps when the module reloads.** A field the system relies on
came out of the migration as zero (it is new, or was renamed). Guard new
fields, as the system above does with `base`.

**`module '': build failed` at start, followed by `runtime: game module
'bobber' is not running`.** With `--hot-reload`, a module that fails its
*first* build is reported with an empty name, and nothing watches it
afterwards. Fix the error (check with
`zig cc -fsyntax-only` as above) and restart the player.

**A crash in the new generation, at the first tick.** Most often a
`KLY_MODULE_USES` id that `load` didn't look up again, or a `module_user`
pointer kept from before: the host sets it to `NULL` before `load`.

## Next

- [Components and systems](gameplay/components): systems, queries and the
  game API.
- [Deterministic replays](gameplay/replays): record a session and verify it.
- [Saves](gameplay/saves): migration of saved components.
- [Editor extensions](gameplay/extensions): hot-reloadable editor code.
