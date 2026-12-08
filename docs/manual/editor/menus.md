---
title: Menus
summary: Every item in every menu of the editor's menu bar, with its shortcut and what it does.
---

The menu bar runs along the top of the editor window while a project is
open: **File**, **Edit**, **View**, **Play**, **Tools** and **Help**. The
welcome screen has no menu bar.

Every menu item is a named command. The same commands run from their
keyboard shortcut, and editor extensions can add their own (see [Editor
extensions](gameplay/extensions)); an extension's command goes in the
**Tools** menu unless the extension names another menu. Shortcuts don't
fire while you type in a text field or in the Code panel.

:::shot editor-menus
The editor on the example with the File menu open, showing New Project, Open Project, Open Recent, Save and Save All
caption: The **File** menu.
:::

## File

| Item | Shortcut | What it does |
| --- | --- | --- |
| **New Project...** | Ctrl+Shift+N | Closes this project (asking first if anything is unsaved) and shows the New Project form of the [welcome screen](editor/welcome). |
| **Open Project...** | Ctrl+O | Closes this project and shows the welcome screen's **Open Project** form. |
| **Open Recent** | | A submenu of the projects you opened before, each as *name (folder)*. The open project is ticked and can't be chosen. Greyed out when the list is empty. |
| **Save** | Ctrl+S | Saves what the focused panel edits: the script in front in the **Code** panel, else the scene's changes the focused panel made. |
| **Save All** | Ctrl+Shift+S | Saves everything that has changed: zones, worlds, settings, scripts, materials and the other open files. |
| **Import Assets...** | | Opens the import dialog, which copies files from elsewhere into the project's `assets/` folder (see [Assets](editor/assets#import)). |
| **Close Project** | | Closes the project (asking first if anything is unsaved) and goes back to the welcome screen. |
| **Project Settings...** | | Opens the **Project Settings** panel. |
| **Build Game...** | | Opens the **Build Game** panel (see [Package your game](ship/package)). |
| **New World...** | | Opens the new-world form in **Project Settings** (see [Make a world of zones](worlds/zones)). |
| **New Script...** | | Asks for a name and writes a new script under `scripts/` (see [Your first script](gameplay/first-module)). |
| **Quit** | Ctrl+Q | Closes the editor, asking first if anything is unsaved. |
| **Add Starter Content...** | | Lists the starter packs installed with the editor. **Add to Project** copies a pack's files into the project (files it already has are kept) and credits the pack in `CREDITS.md`. |

Separators follow **Save All**, **Import Assets...** and **Close
Project**. Without an open project only **New Project...**, **Open
Project...** and **Quit** are enabled.

## Edit

| Item | Shortcut | What it does |
| --- | --- | --- |
| **Undo** | Ctrl+Z | Takes back the last change (see [Undo and history](editor/undo)). While the **Graph** panel has focus, it undoes the graph's last change instead. |
| **Redo** | Ctrl+Y | Puts back the change you last undid. |
| **Delete** | Del | Deletes what the focused panel has selected: keys in the **Dope Sheet** or **Graph Editor**, the selected point of a spline, or else the selected entity. Entities of other zones are locked and aren't deleted. |
| **Create Entity** | Ctrl+N | Adds an empty entity named *Entity* 10 m in front of the viewport camera, inside the active zone, and selects it. |
| **Focus Selection** | F | Moves the viewport camera to 8 m from the selected entity, keeping the camera's direction. |
| **Add Portal...** | | Opens the Add Portal dialog (see [Portals and Links](editor/portals)). |
| **Link Portal To...** | | Starts the link tool: pick the portal at the other end, and the two are linked both ways. |
| **Link Portal One-Way To...** | | As **Link Portal To...**, but the link only goes from the selected portal to the one you pick. |
| **Create Camera Brain** | | Adds `main_camera`, the main camera with a camera brain, which blends between the game's cameras. |
| **Create Third-Person Camera** | | Adds `player_camera`, which follows the player over the right shoulder. |
| **Create Dolly Camera** | | Adds `dolly_camera`, a cutscene camera that runs along the open spline and looks at the selected entity. |
| **Create Look-At Camera** | | Adds `look_at_camera`, a fixed cutscene camera that looks at the selected entity. |

Each camera is made in front of the viewport camera, in the active zone, as one undo step. The cameras are described in [Cutscenes and cameras](look/cutscenes).

## View

**View** lists every panel, with a tick by the ones that are open. Choose
a panel to open it, or to close it if it is open. Panels added by editor
extensions are listed too, after the built-in ones. The built-in panels,
in menu order:

**Viewport**, **Outliner**, **Inspector**, **Zone Map**, **Zone
Settings**, **Build**, **Build Game**, **Tileset**, **Terrain**,
**Foliage**, **Console**, **Problems**, **Play**, **Extensions**,
**Graph**, **Assets**, **Animation**, **Shape Keys**, **Timeline**,
**Anim Graphs**, **Cameras**, **Splines**, **Rig Setup**, **Dope
Sheet**, **Graph Editor**, **Character**, **Shader Graph**, **Links**,
**Effects**, **Project Settings**, **World Settings**, **Environment**,
**Input Map**, **Material**, **UI Layout**, **UI Preview** and **Code**.

How panels dock and where each one opens is on [The editor
window](editor/layout).

## Play

| Item | Shortcut | What it does |
| --- | --- | --- |
| **Play** | F5 | Saves the changed project and world files, builds your scripts and runs the game from the start zone, with the zones as they are in the editor (see [Play mode](editor/play)). |
| **Stop** | Shift+F5 | Ends the play session. Your scene is as it was before you pressed Play, plus any edits you made while it ran. |
| **Pause / Resume** | F6 | Freezes the game's simulation, or lets it run again. |
| **Step** | F7 | While paused, runs the game for one tick. |
| **Play and Record** | | Plays and records the session's input, for a replay. |
| **Replay Last Recording** | | Plays the last recording again and checks every tick against it (see [Deterministic replays](gameplay/replays)). |
| **Crash Play Session (debug)** | | Ends the game as if it had crashed, to try out how the editor reports a crash. |

## Tools

| Item | Shortcut | What it does |
| --- | --- | --- |
| **Move** | W | The Move gizmo in the viewport. |
| **Rotate** | E | The Rotate gizmo. |
| **Scale** | R | The Scale gizmo. |
| **Toggle Light / Dark** | | Switches between the dark and the light theme. The editor remembers the choice. |
| **Blender Location...** | | Sets where Blender is installed, for importing `.blend` files (see [Import from Blender](look/blender)). |
| **Reset Layout** | | Puts every panel back in its default place and opens all panels except **Graph** and **Code**. |
| **Script API Docs** | | Opens the script API documentation in the **Code** panel. |
| **Insert Keyframes** | I | In pose mode, keys the selected bones at the current frame; otherwise keys the selected channels of the open clip, or all of them. |
| **Play / Pause Animation** | Alt+A | Plays or pauses the clip open in the **Animation** panel. |
| **Pose Mode** | | Turns pose mode on or off: bones of the selected character can be picked and rotated in the viewport. |
| **Auto-Key** | | Turns auto-keying on or off: changing a field or a bone adds a key at the current frame. |
| **New Animation Clip** | | Adds an empty clip to the selected character. |
| **Make Clip Editable** | | Makes an editable copy of the open clip when it is a read-only clip imported with a model. |
| **New Spline** | | Writes a new spline, `assets/anim/spline.kspline`, with two points ahead of the view, and edits it (see the **Splines** panel). |
| **New Timeline** | | Writes a new timeline (a cutscene), `assets/cutscenes/cutscene.ktimeline`, that plays when the game starts. |
| **New Animation Graph** | | Writes a new, empty animation graph under `assets/anim/`, named after the selected entity, and opens it. |

The animation tools are covered in [Animation graphs](look/anim-graphs)
and [Cutscenes and cameras](look/cutscenes).

## Help

| Item | What it does |
| --- | --- |
| **About Klytotech** | The version, the licence, the credits and the notices of the libraries the engine uses. |

## The breadcrumb menus

The toolbar's breadcrumb, *Project › World › Zone*, opens three small
menus of its own:

| Part | Items |
| --- | --- |
| The project | **Save All** (Ctrl+Shift+S), **Close project** |
| The world | Every world of the project (the current one ticked; choose one to switch to it), **New World...**, **World Settings**, **Environment** |
| The zone | Every zone of the current world, as *name (location)*; choose one to make it active |

## Next

- [Keyboard shortcuts](editor/shortcuts): every key in one table.
- [The editor window](editor/layout): panels, docking and the theme.
