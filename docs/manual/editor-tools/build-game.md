---
title: Build Game
summary: Every control of the Build Game panel - target, configuration, output folder and zip - what a build does, what it writes, and where its errors go.
---

**Build Game** turns your project into a folder players run: the player
program named after your game, the cooked data, your compiled scripts
and the licences. Nothing in it needs the editor, a compiler or your
source. The guide is [Package your game](ship/package).

:::shot tools-build-game
The Build Game panel on the example before a build: Target, Configuration, Output folder, Zip, Choose Output Folder..., Build, and the empty log
caption: The Build Game panel.
:::

## Open it

**File > Build Game...**, or **View > Build Game**. It opens on the
right.

## Settings

| Control | What it does | Default |
| --- | --- | --- |
| **Target** | **Linux x86_64** or **Windows x86_64**: the system the game runs on. You can build for either from either. | The system you're on |
| **Configuration** | **Release** (optimised, for players) or **Debug** (your game code with debug information and checks). | Release |
| **Output folder** | Where the game's folder goes. | `builds` in the project |
| **Zip** | Also makes a zip of the game's folder. | Off |
| **Choose Output Folder...** | Picks the output folder in a folder dialog. The game goes in a folder of its own in it: `<Game>-<version>-<target>`. | |

The settings are kept per project, in `.klyto/gamebuild.kdl`, as you
change them; they aren't part of undo. They are greyed out while a
build runs.

## Building

| Control | What it does |
| --- | --- |
| **Build** | Saves everything, then cooks every asset, compiles shaders and game code for the target, and copies the player and licences into the output folder. |
| **Cancel** | Stops the build (while it runs). |
| **Open Output Folder** | After a successful build: opens the game's folder. |
| **Run** | After a successful build: starts the game. Greyed out for another system's build. |
| Progress bar | The stage: *Cooking assets*, *Loading the project*, *Writing the game data*, *Compiling game modules*, *Copying the player and licences*, *Writing the zip*, then *Done*, *Failed* or *Cancelled*. |
| Result | *Built <folder>* (and the zip), or *N errors: see Problems*. |
| Log | Everything the build printed. |

The build runs as a separate program, so the editor stays usable. When
it fails, the **Problems** panel opens with its errors, as *Build Game:
file:line: message*; click one to open the file.

## What it makes

```text
<output>/<Game>-<version>-<target>/
  <Game>(.exe)   the player, named after your game
  data/          the project's cooked data
  modules/       your scripts and game modules, compiled
  licenses/      the engine's licences and your project's CREDITS, LICENSE and NOTICE files
<output>/<Game>-<version>-<target>.zip   with Zip ticked
```

`<Game>` is the project's **Title**, `<version>` its **Version** (both in
**Project Settings**). Building again replaces the folder an earlier
build made. The full list is in [Build steps](reference/build#game-builds).

## Limitations

- After **Cancel**, the panel reads *0 errors: see Problems*.
- Closing the editor during a build stops it, leaving a partial folder.
- The player program and the number of workers can only be chosen with
  `klyto-build` on the command line ([Command line](reference/cli#klyto-build)).

See [Known issues](reference/known-issues).

## See also

- [Package your game](ship/package), [Settings and performance](ship/performance).
