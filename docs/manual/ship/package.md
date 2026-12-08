---
title: Package your game
summary: Build your project into a game folder (and a zip) that players download and run, for Windows and Linux, with File > Build Game.
time: 15 minutes
needs: A project that plays in the editor
platforms: Linux, Windows
---

When your game plays in the editor, **Build Game** turns it into a folder
you hand to players: the game's executable, its data, your compiled
scripts and the licence notices. Players unzip it and start the
executable. They need nothing else: no compiler, no editor, no source
files, and nothing is prepared when the game starts.

This is the editor's equivalent of Unity's **Build Settings > Build** or
Godot's **Export**. You can build for Windows and Linux from either
system.

:::shot ship-build-game
The Build Game panel after a successful build of the example: Target Linux x86_64, Configuration Release, the output folder, the Zip box, the Build, Open Output Folder and Run buttons, the progress bar reading Done, and the build log
caption: The Build Game panel after a build.
:::

## Before you build

:::steps
### Name your game
Choose **File > Project Settings...**. Under **Project**, the **Title** is
your game's name and **Version** its version (for example `0.1.0`). The
executable, the folder and the zip are named after them:
`Jacs-First-Session-0.1.0-x86_64-windows`. The title is also the game
window's title.

### Check where the game starts
**Start zone** is where players begin; **Use active zone** sets it to the
zone you have open.

### Add your credits
Put a `CREDITS.md` (and, if your game has one, a `LICENSE` file) at the
top of your project folder, next to `project.kproj`. The build copies
them into the game's `licenses/project/` folder. See
[Credits and attribution](ship/credits).
:::

## Build

:::steps
### Open the Build Game panel
Choose **File > Build Game...**.

### Choose the settings
- **Target**: **Linux x86_64** or **Windows x86_64**.
- **Configuration**: **Release** for players. **Debug** compiles your
  scripts with debug information and extra checks, for tracking down a
  crash; it runs slower.
- **Output folder**: where the game folder goes. The default is the
  `builds` folder in your project, which builds never copy into
  themselves. **Choose Output Folder...** opens a folder dialog.
- **Zip**: also writes a `.zip` of the folder next to it, ready to
  upload.

The panel remembers these per project.

### Press Build
The editor saves your changes, then builds. The progress bar shows each
stage (cooking assets, loading the project, writing the game data,
compiling your scripts, copying the player and licences) and the log
below it shows the details. The build runs separately from the editor:
you can keep working, and **Cancel** stops it.

### Run it
When the bar reads **Done**, **Open Output Folder** shows the result and
**Run** starts the game (for a build of the system you are on). Play it
through once from start to finish.
:::

## What's in the folder

```text
Jacs-First-Session-0.1.0-x86_64-windows/
  Jacs-First-Session.exe    the game: players start this
  data/                     your worlds, zones, assets and UI, prepared for the game
  modules/                  your scripts, compiled
  licenses/                 the engine's licence, third-party notices, your credits
```

Hand players the whole folder, or the zip. The game finds `data/` next
to the executable. Your source files (C scripts, shader graphs, `.blend`
files) are never copied.

A player's graphics settings are saved in their own config folder
(`%APPDATA%\<Game>\` on Windows, `~/.config/<Game>/` on Linux), never in
the game folder, so the game can live in a read-only place such as
`C:\Program Files`. Your own test settings are never copied; to ship
defaults of your own, see [Settings and
performance](ship/performance#ship-your-own-defaults).

## When the build fails

Errors go to the **Problems** panel, which opens by itself, marked
**Build Game**. Click one to open the file it names: a script line, or the
asset that failed.

| Problem | What to do |
| --- | --- |
| A script error (`file:line: error: ...`) | The build compiles your scripts for the target; fix the line and build again |
| `assets/...: the shader graph has no compiled SPIR-V (slangc not found ...)` | The shader compiler that comes with the editor is missing; reinstall the editor ([Install](start/install)) |
| `assets/...:` followed by another message | That asset failed to import; open it, or fix or replace the file |
| `... exists and is not a game build: move it away or choose another output folder` | The output folder already holds a folder of that name that the build didn't make |
| `can't remove the previous build ... (is the game running?)` | Close the game started from the last build, then build again |
| `no player for ...` | The editor's install is missing its game executables; reinstall it ([Install](start/install)) |

A failed build never leaves a game that starts: the game checks its folder
first.

## Test on another machine

Your machine has the editor; players' machines don't. Before you
release, copy the folder (or unzip the zip) on a machine or user account
without the editor, ideally into a path with a space in it, and play
through.

Players need a graphics driver with Vulkan 1.3: Windows 10 or later, or a
desktop Linux from 2019 or later (glibc 2.28). When something is wrong,
the game says so in a message box instead of starting:

| The game says | Why |
| --- | --- |
| this game is built for ..., not for this system | a Windows build started on Linux, or the other way round |
| this game's build didn't finish: build it again | the build was stopped half way |
| this game's data is missing or damaged / incomplete | a file of `data/` was deleted or not copied |
| this game's code is missing | a file of `modules/` was deleted or not copied |

## Building on a server

For automated builds (CI), the same build runs without the editor:
`klyto-build`, which comes with the editor, takes the project folder and
the same settings as options. Its options are in
[Reference > Command line](reference/cli#klyto-build), and the layout of
the game folder in [Reference > Build steps](reference/build#game-builds).

## Next

- [The license, explained](ship/license): what you may do with the game
  you ship.
- [Credits and attribution](ship/credits): what goes in `licenses/`.
- [Settings and performance](ship/performance): the options players get,
  and checking your frame time before you ship.
- See the reference: [Build Game](editor-tools/build-game).
