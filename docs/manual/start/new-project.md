---
title: Make a new project
summary: Create a project from the editor's welcome screen, find your way around its files, place a model in the start zone, save, and run it in the player.
time: 20 minutes
needs: The engine built (Install and run the example)
---

In this guide you create a project of your own from the editor's welcome
screen, look at the files it made, place a model in the start zone, save,
and play the result in the editor and in `klyto-player`. You'll end with a
small project that runs, ready for the [walkthrough](walkthrough/index)
or your own ideas.

## Create the project

:::steps
### Start the editor without a project
```sh
zig-out/bin/klyto-editor
```

You should see the welcome screen: *Klytotech*, the line *Zones,
portals and worlds. Pick up where you left off, or start something new.*,
your recent projects on the left and **Open Project** and **New Project**
on the right. If a project opens instead, choose **File > Close
Project**.

### Fill in New Project
- **Project name**: the folder name and the project's name, for example
  `Lantern`. It can't contain `/`, `\` or `:`.
- **Location**: the folder the project folder goes in. It starts as the
  editor's config directory (`~/.config/klytotech` on Linux,
  `%APPDATA%\Klytotech` on Windows); a folder of your own, such as
  `~/games`, is a better home. It is created if it doesn't exist.
- **Template**: pick **First Person** for this guide.

| Template | What you get |
| --- | --- |
| Empty | *World Main with one empty zone.* No entities, no game code. |
| First Person | *A floor, a player start with a first-person camera rig, and a few crates.* Plus a starter game module. |
| Third Person | *A floor, a player start with a third-person camera boom, and a few crates.* Plus a starter game module. |

:::shot start-new-project
The welcome screen with New Project filled in: name Lantern, a location, First Person selected
caption: New Project on the welcome screen.
:::

### Press Create Project
The editor creates `<Location>/Lantern/`, opens it and shows the toast
*Created project Lantern (First Person)*. The breadcrumb in the toolbar
reads *Lantern › Main › x+0000.y+0000.z+0000*, and the project is added to
your recent projects.
:::

If the button does nothing but show a red line, it says why:

| Message | Cause |
| --- | --- |
| *Name and location are required* | One of the two fields is empty. |
| *The name can't contain '/'* | Pick a name without `/`, `\` or `:`. |
| *A project already exists at ...* | That folder already has a `project.kproj`. Open it with **Open Project** instead, or pick another name. |
| *Could not create the project at ...* | The location isn't writable. |

## What the project contains

```text
Lantern/
  project.kproj                 project "Lantern", world "Main", module "game", the start zone
  links.klinks                  no links yet
  worlds/Main/Main.kworld       world Main: 128 x 64 x 128 m cells, 16 m overlap, 4 HLOD levels
  worlds/Main/zones/x+0000.y+0000.z+0000.kzone   the template's entities (not with Empty)
  src/game.c                    the starter game module (not with Empty)
  assets/  tilesets/  ui/  shaders/  behaviors/  fx/
  .klyto/                       generated; the editor layout goes here
```

The starter module does nothing yet:

```c
/* Game module (hot-reloaded): register components and systems here. */
#include "kly/module.h"

KLY_MODULE_DECLARE()

KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) { (void)ctx; }
KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) { (void)ctx; }
```

Every file is described in [File formats](reference/formats). Put the
project under version control now if you like; ignore `.klyto/` and
`settings.user`, as the example's `.gitignore` does.

## Look at the start zone

The project has one world, *Main*, and one zone, the start zone at
location `x+0000.y+0000.z+0000`. It is the **active zone**: the one your
edits go into, drawn in the viewport as a box in the accent colour, with
its placement limit (16 m further out) dashed.

:::steps
### Find the template's entities
The Outliner lists them: **Floor**, **Player** with **Camera** under it,
and **Crate 1** to **Crate 3**. Click **Player**: the Inspector shows its
`KlyPlayerStart` (move speed 5, jump height 1.2) and `KlyRigidBody`.
Click **Camera**: a `KlyCameraRig` in first-person mode with a 75 degree
field of view.

### Frame them
With an entity selected, press **F** (or **Edit > Focus Selection**).
The template's entities have no mesh, so the viewport draws them as
proxy boxes: a flat 24 m floor in the middle of the zone, a tall box for
the player and three crates in a row.

### Look at the Zone Map
The Zone Map shows the start cell outlined and empty cells around it.
Double-clicking an empty cell makes it the active zone; it becomes a real
zone (and a file) on the first edit there. See [Worlds, zones and
determinism](start/concepts) for what zones are.
:::

:::shot start-template
The editor on a new First Person project: the floor, player and crates as proxy boxes, Player selected in the Outliner
caption: A new First Person project, with Player selected.
:::

## Place a model

The new project's `assets/` is empty, so borrow a model from the example.

:::steps
### Copy the example's kit into the project
```sh
cp -r examples/jac/assets/kit ~/games/Lantern/assets/kit
```

The folder holds glTF models, their `.kmeta` sidecars and the textures
they use. Copy whole folders: a model needs the textures its `.gltf`
names.

### Wait for the cook
Within a second or two the Assets panel shows a `kit` folder. Open it:
the tiles cook in the background (*N cooking* in the summary line) and get
thumbnails when they are done.

### Drag the crate onto the floor
Drag **crate** from the Assets panel onto the floor in the viewport.

You should see a textured crate standing on the floor, selected, and a
new entity *crate* in the Outliner with a `KlyStaticMesh` in the
Inspector. The zone shows *Unsaved changes* in Zone Settings.

### Move it
Press **W** for the Move gizmo and drag an arrow. Turn on **Grid
snapping** in the viewport's toolbar to move in whole units. If you drag
it past the dashed box, it stops at the placement limit: everything in a
zone has to stay within its core plus the overlap.

### Undo and redo
Press **Ctrl+Z**: the move is undone. **Ctrl+Y** redoes it.
:::

**Ctrl+N** (**Edit > Create Entity**) makes an empty entity 10 m in front
of the camera, and **Add Component** in the Inspector gives it anything
else (a light, a collider, a mesh you pick by asset).

## Save

Press **Ctrl+S** (**File > Save**). You should see the toast *Saved
Lantern*.

Saving writes `project.kproj`, `links.klinks`, the world files, and the
`.kzone` of every changed zone. Open
`worlds/Main/zones/x+0000.y+0000.z+0000.kzone` in a text editor: your
crate is an `entity` with its GUID, `KlyName name="crate"`, its
`KlyTransform` and a `KlyStaticMesh` pointing at the crate's asset GUID.

The editor doesn't save on its own. Closing the window with unsaved
changes doesn't ask either, so save before you quit.

## Play it

### In the editor

Press **F5**. The Play panel goes through *Preparing* (saving, building
`src/game.c` with `zig cc`) and *Starting*, then *Running*: the viewport
shows the game. Move with **W A S D**, jump with **Space** (with the
template as it is you fall: see the warning below for the floor). Press
**Shift+F5** to stop; your scene is untouched, because the game ran in a
separate process (see [Play mode](start/editor-tour#play-mode)).

### In the player

```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player ~/games/Lantern --modules
```

A window opens in the start zone; the crate is there, and **Esc** opens
the options screen. Without `--modules` the starter module isn't built;
it does nothing yet, so the game looks the same.

:::note
**The player spawns its own player.** `KlyPlayerStart`, `KlyCameraRig`
and the proxy boxes are the editor's: the player skips those components
(`skipping unknown component "KlyPlayerStart"`) and draws only entities
with a mesh, so the template's floor and crates are invisible there. A
new game starts the player at the bottom centre of the start zone, or at
the entity named `player_start` if there is one. To choose the spot,
rename **Player** to `player_start` in the Inspector (or place any entity
with that name) and save.
:::

:::warn
**The template's floor has no physics body.** Bodies are made only for
entities with both `KlyRigidBody` and `KlyCollider`, and the template
gives **Floor** a collider of type 0 (a sphere, radius 0) and no rigid
body, so nothing stands on it. Until the template is fixed, select
**Floor**, set its `KlyCollider` **type** to `1` (box) and **half
extents** to `12 0.25 12` (collider sizes are in metres and ignore the
entity's scale), then **Add Component** `KlyRigidBody` with **motion**
`0` (static), and save. In `.kzone` terms, as the example's floors are
written:

```kdl
KlyRigidBody motion=0 friction=0.6 gravity_factor=1.0
KlyCollider type=1 { half_extents 12.0 0.25 12.0; }
```

A model placed from the Assets panel has no collider either: add one the
same way if the player should bump into it.
:::

## Troubleshooting

| You see | What to do |
| --- | --- |
| The Assets panel doesn't show the copied folder | It checks every 30 frames; give it a moment, and make sure you copied into this project's `assets/`. |
| The crate is grey or untextured | Its `textures/` folder wasn't copied, or is still cooking. |
| *The importer rejected this file. The last good cook stays in use.* | The selected asset failed to cook; the Console has the importer's message. |
| *Placement blocked at the ... face of ...'s placement limit* | Move it back inside, or make the neighbouring zone active. |
| *Game module game did not build (see the Console)* | The Console shows the compiler's output for `src/game.c`. |
| `runtime: no engine include directory for module builds (set KLY_INCLUDE_DIR)` | Set `KLY_INCLUDE_DIR` to the checkout's `include` (or `zig-out/include`). |
| You fall through the world in the player | Nothing under the start point has a body: fix the floor as in the warning above, or move `player_start` over something solid. |

There is no editor command to add a second world, link portals or edit a
tileset yet: those are files you edit by hand, covered in
[Worlds](worlds/zones) and [Known issues](reference/known-issues).

## Next

- [Worlds, zones and determinism](start/concepts): what you just made, in concepts.
- [Your first game module](gameplay/first-module): make `src/game.c` do something.
- [Make a world of zones](worlds/zones): add zones and shape the neighbour graph.
- [The full walkthrough](walkthrough/index): build the whole example, step by step.
