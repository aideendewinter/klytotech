---
title: A tour of the editor
summary: What every panel of the editor is for, where to find it, and the handful of controls you'll use all the time.
time: 15 minutes
needs: The editor installed and the example open (Install and run the example)
---

This page walks through the editor with the example project open. Keep it
open beside the editor and try things as you read. If you've used Unity or
Godot, most of it will feel familiar: a 3D viewport, a scene tree, an
inspector, an asset browser and a console. What's new is the **Zone Map**
and the panels around it, because a Klytotech game is made of [zones and
worlds](start/concepts). Every panel has a page of its own in the [Editor
reference](editor/layout), with every control.

## The window

From top to bottom: the menu bar, the toolbar, the panels, and the status
bar.

- **The menu bar**: **File**, **Edit**, **View**, **Play**, **Tools** and
  **Help** ([Menus](editor/menus)).
- **The toolbar**: the breadcrumb *Project › World › Zone*, which always
  names the zone you're editing (click a part to switch world or zone),
  then Undo, Redo, the Move, Rotate and Scale gizmos, grid snapping, and
  Play.
- **The status bar**: the active zone, how many zones are loaded, and the
  frame time.

Every panel is in the **View** menu. Panels dock like in Unity: drag a tab
to move it, drop it on another panel to make tabs, or drag it out to float
it. **Tools > Reset Layout** puts everything back. Each project remembers
its layout. See [The editor window](editor/layout).

The handful of keys you'll use all the time:

| Keys | What they do |
| --- | --- |
| Right mouse + W A S D, E Q | Fly the viewport camera. |
| F | Frame the selection. |
| W, E, R | Move, Rotate, Scale. |
| Ctrl+Z, Ctrl+Y | Undo, redo. |
| Ctrl+S, Ctrl+Shift+S | Save, Save All. |
| F5, Shift+F5 | Play, Stop. |

The rest are on [Keyboard shortcuts](editor/shortcuts).

## The welcome screen

With no project open the editor shows the welcome screen: your recent
projects, **Open Project**, **Open the Example** and **New Project**.
**File > Close Project** brings you back here. See [Welcome screen and
projects](editor/welcome).

:::shot start-welcome
The welcome screen: recent projects on the left, Open Project, Open the Example and New Project on the right
caption: The welcome screen.
:::

## Building your scene

| Panel | What it's for |
| --- | --- |
| **Viewport** | The 3D view, like Unity's Scene view. Click to select, drag the gizmo, drop models from **Assets**. See [Viewport](editor/viewport). |
| **Outliner** | The active zone's entities as a tree, like Unity's Hierarchy. See [Outliner](editor/outliner). |
| **Inspector** | The selected entity's components and fields; **Add Component** adds the engine's components and your scripts. See [Inspector](editor/inspector). |
| **Assets** | Your project's files with thumbnails; double-click to open one in its editor. See [Assets](editor/assets). |

The zone you're editing is outlined in the accent colour. What you place
belongs to it and stays inside its dashed outline; other zones' objects
are visible but locked (click one and the editor offers **Make this zone
active**).

:::shot start-assets
The Assets panel on assets/kit with the crate model selected and its details below
caption: The Assets panel.
:::

## Zones and worlds

The **Zone Map** shows the active world from above: double-click a cell to
edit that zone, click the border between two zones to choose what one
loads of the other. **Zone Settings** names the active zone and sets its
size and overlap. See [Zone Map and Zone Settings](editor/zones).

:::shot start-zone-map
The Zone Map on the Outdoors world with the Meadow active, and Zone Settings below it
caption: The Outdoors world on the Zone Map: nine zones, the Meadow active.
:::

**Project Settings** (**File > Project Settings...**) holds the game's
title, start zone, player character and worlds; **World Settings** holds
one world's grid, tileset, terrain and generators.

:::shot start-settings
The Project Settings panel on the example: title, version, start zone, player character, three worlds and the Main and Spirit pair
caption: Project Settings on the example.
:::

## Level-building tools

| Panel | What it's for |
| --- | --- |
| **Build** and **Tileset** | Rooms painted from a kit of tiles. See [Build and Tileset](editor/build). |
| **Terrain** | Sculpt and paint the ground. See [Terrain](editor/terrain). |
| **Foliage** | Plants scattered by rules or placed by hand. See [Foliage](editor/foliage). |
| **Environment** | Sky, sun, moons, fog, colour grade, wind and ocean. See [Environment and sky](editor/environment) and [Water](editor/water). |
| **Links** | Every portal link and zone link. See [Portals and Links](editor/portals). |
| **Effects** | The transition a world shift plays. See [Effects](editor/effects). |

:::shot start-terrain
The Terrain panel with the Raise tool selected and the brush ring over the Meadow
caption: The Terrain panel on the Outdoors world.
:::

## Look, animation and code

| Panel | What it's for |
| --- | --- |
| **Material**, **Shader Graph** and **Graph** | Materials and shader graphs, with live previews. See [Shader-graph materials](look/shader-graphs). |
| **Character** | The character creator. See [The character creator](look/characters). |
| **Animation**, **Dope Sheet**, **Graph Editor**, **Shape Keys** | Clips, keys and curves. |
| **Anim Graphs** | State machines and blend trees. See [Animation graphs](look/anim-graphs). |
| **Timeline**, **Cameras**, **Splines** | Cutscenes and cameras. See [Cutscenes and cameras](look/cutscenes). |
| **UI Layout** and **UI Preview** | Menus and HUD. See [A HUD with kgui](look/hud). |
| **Code** and **Problems** | Your scripts, and their errors. See [Your first script](gameplay/first-module). |
| **Input Map** | Your game's actions and the keys bound to them. |
| **Console** | Messages from the editor and your game. |

:::shot start-character
The Character panel open on a new entity with a character, beside the viewport showing it
caption: The Character panel and its preview.
:::

:::shot start-animation
The Animation and Dope Sheet panels with the greeter selected, its idle clip shown at frame 15
caption: The greeter's idle clip in the Animation panel and the Dope Sheet. See [Animation](editor-tools/animation).
:::

:::shot start-code
The Code panel on scripts/Spinner.c in a new project, with the Problems panel below saying every script built
caption: A script in the Code panel, and the Problems panel.
:::

## Playing

**Play** (F5) runs your game in the viewport; **Stop** is Shift+F5. The
game runs as a separate program, so stopping it never changes your scene
and a crash in your code only ends the game. While it runs you can keep
editing: changes to the selected entity and to the environment reach it at
once. See [Play mode](editor/play).

**Undo** covers almost everything, and a whole drag is one step. See
[Undo and history](editor/undo).

## Troubleshooting

| You see | What to do |
| --- | --- |
| *"NAME" belongs to zone ... Entities from other zones are locked.* | Press **Make this zone active**, or double-click its cell on the Zone Map. |
| *Placement blocked at the ... face of ...* | Things you place must stay inside the active zone's dashed outline. Make the neighbouring zone active to build further. |
| The viewport is empty after opening a project | The art is still being prepared: the Assets panel counts what's left, and things appear as they finish. |
| *Play could not start* | The Play panel says why. Script errors are in the **Problems** panel. |
| A panel is gone | Open it from **View**, or use **Tools > Reset Layout**. |

More rough edges are in [Known issues](reference/known-issues).

## Next

- [Make a new project](start/new-project): use these panels on a game of your own.
- [Key ideas](start/concepts): zones, worlds and replays.
- [The editor window](editor/layout): the start of the Editor reference.
- See the reference: [The editor window](editor/layout), [Menus](editor/menus).
