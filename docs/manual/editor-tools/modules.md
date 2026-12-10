---
title: Problems and game modules
summary: How the editor builds your scripts and game modules, what it reports where, and every control of the Problems panel.
---

The editor builds your game code for you. Every `.c` file in `scripts/`
is compiled into one game module, and each hand-written module the
project lists (its files in `src/<name>/`) into one more. The editor
builds them when the project opens and again whenever you save one of
their files, loads their component types so the Inspector can show them,
and reports what went wrong in the **Problems** panel. It never runs
your code itself: that happens when you press **Play**.

:::shot gameplay-problems
A compile error: the Problems panel listing scripts/Bobber.c with "expected ';'", the Code panel on the file with the line underlined and the header "Build failed: 1 error"
caption: The Problems panel and the Code panel after a failed build.
:::

## Open it

**View > Problems**, or click the build status at the top of the
**Code** panel. It is docked along the bottom. It opens by itself when
your scripts or a game module fail to build, and when a **Build Game**
fails.

## The Problems panel

| Control | What it does |
| --- | --- |
| Status | *Building...*, *No problems: every module and script built.*, or *N error(s), N warning(s)*. |
| **Rebuild** | Builds every module and the scripts again. Greyed out while a build runs. |
| *click a problem to open it at its line* | Shown when there are problems. |
| Build Game rows | Problems from the last **Build Game**, first, as *Build Game: file:line: message*. Click one to open the file, or the **Build Game** panel when it names no file. |
| Problem rows | One per compiler message: an error or warning icon, `file:line: message`. Click a row to open the file at that line, in the Code panel or your own editor. Hover for the module's name. |

Notes from the compiler are listed too, with no icon, but not counted.
With no scripts and no modules, the panel says *No game modules or
scripts in this project.*

## When builds happen

- **When the project opens**, every module is built.
- **When you save** a file in `scripts/` or `src/` from the Code panel,
  at once (the Console says *... saved: rebuilding ...*).
- **When a file changes on disk**, from your own editor or a new file in
  `scripts/`, a moment later (*... changed: rebuilding*).
- **When you press Play**, the game builds them its own way, and the Play
  panel says *Building game module ... (1 of 2)*.

## What a build reports

| Where | What |
| --- | --- |
| Code panel header | *Building...*, *Build failed: N errors*, *Built, N warnings*, *Built: hot reloaded*. |
| Code panel text | Errors underlined red and warnings yellow, with a mark in the gutter. |
| Notification | *Game module scripts did not build (see Problems)*, and the Problems panel opens. |
| Console | *[modules] scripts loaded: N component(s), N system(s) (not run in the editor)*; on failure *... did not build (the loaded version stays):* and the compiler's output. |
| Problems | Every message, clickable. |

When a build fails, the last version that built stays loaded, so the
Inspector keeps showing its components and a running game keeps running
it. If nothing has built yet, components keep the values written in your
zones until it does.

When a component's fields change shape, the editor moves the values
across by field name. *undo history cleared: a component's layout
changed* in the Console means undo can't go back past that rebuild.

## Game modules in Project Settings

**File > Project Settings... > Game modules** lists the project's
hand-written modules:

| Control | What it does |
| --- | --- |
| Module name | One row per module. |
| **Rename** | Turns the name into a field; **Enter** renames. |
| Bin button | Removes the module from the project (its files stay). |
| **module name** field and **Add module** | Adds a new module. A name uses letters, digits and `_`, up to 48. |

A module's C files are in `src/<name>/` (or one file, `src/<name>.c`).
When the new module has none, **Add module** makes the folder and a
starter, `src/<name>/<name>.c`: a module that builds and logs *<name>
loaded* when it loads, with comments on where its components and
systems go. It opens in the Code panel and a notification says
*Module <name>: created src/<name>/<name>.c*. Every `.c` and `.h` file
you add to the folder is part of the module. **Undo** takes the module
off the list but leaves its files. See [Systems and
queries](gameplay/modules).

## Limitations

- There is no **Rebuild** command in a menu; use the Problems panel's.

See [Known issues](reference/known-issues).

## See also

- [Code](editor-tools/code), [Console](editor-tools/console).
- [Build steps](reference/build#scripts-module): how modules are compiled.
