---
title: Menus and shortcuts
summary: Every command in the editor's menus with its shortcut, the shortcuts of the panels, and the About and Add Starter Content windows.
---

Every action in the editor's menus is a named command, which extensions
can add to and call (see [Editor extensions](gameplay/extensions)). This
page lists them all.

:::shot tools-menus
The editor with the Play menu open: Play F5, Stop Shift+F5, Pause / Resume F6, Step F7, Play and Record, Replay Last Recording and Crash Play Session (debug)
caption: The Play menu.
:::

Shortcuts work anywhere in the editor except while you type: in a text
field, or in the Code panel after clicking its text, keys go there.

## File

| Command | Shortcut | What it does |
| --- | --- | --- |
| **New Project...** | **Ctrl+Shift+N** | Make a project ([Make a new project](start/new-project)). |
| **Open Project...** | **Ctrl+O** | Open a project folder. |
| **Open Recent** | | The projects you opened last. |
| **Save** | **Ctrl+S** | Save what the focused panel edits, or the scene. |
| **Save All** | **Ctrl+Shift+S** | Save everything ([Saving, prompts and file dialogs](editor-tools/prompts)). |
| **Import Assets...** | | Copy models, images, audio and tilesets into the project. |
| **Close Project** | | Back to the welcome screen. |
| **Project Settings...** | | [Project Settings](editor-tools/project-settings). |
| **Build Game...** | | [Build Game](editor-tools/build-game). |
| **New World...** | | Project Settings with the new-world form open. |
| **New Script...** | | A script or a header ([Code](editor-tools/code#the-new-script-dialog)). |
| **Quit** | **Ctrl+Q** | Close the editor (asks about unsaved work). |
| **Add Starter Content...** | | Add an installed content pack (below). |

Without a project, only **New Project**, **Open Project**, **Open
Recent** and **Quit** work.

## Edit

| Command | Shortcut | What it does |
| --- | --- | --- |
| **Undo** | **Ctrl+Z** | Undo the last change. |
| **Redo** | **Ctrl+Y** | Redo it. |
| **Delete** | **Delete** | Delete the selected entity, or the selected animation keys. |
| **Create Entity** | **Ctrl+N** | An empty entity in front of the camera. |
| **Focus Selection** | **F** | Frame the selection in the viewport. |
| **Add Portal...**, **Link Portal To...**, **Link Portal One-Way To...** | | Portals ([Link worlds with a portal](worlds/portals)). |
| **Create Camera Brain**, **Create Third-Person Camera**, **Create Dolly Camera**, **Create Look-At Camera** | | Cameras ([Cameras](editor-tools/cameras)). |

## View

Every panel, ticked when it is open: click one to open or close it.

## Play

| Command | Shortcut |
| --- | --- |
| **Play** | **F5** |
| **Stop** | **Shift+F5** |
| **Pause / Resume** | **F6** |
| **Step** | **F7** |
| **Play and Record** | |
| **Replay Last Recording** | |
| **Crash Play Session (debug)** | |

See [Play](editor-tools/play).

## Tools

| Command | Shortcut | What it does |
| --- | --- | --- |
| **Move**, **Rotate**, **Scale** | **W**, **E**, **R** | The viewport's gizmo (bones too, in pose mode). |
| **Toggle Light / Dark** | | The editor's theme ([Editor preferences and theme](editor-tools/preferences)). |
| **Blender Location...** | | Where Blender is, for importing `.blend` files. |
| **Reset Layout** | | Put every panel back where it started. |
| **Script API Docs** | | The scripting reference, in the Code panel. |
| **Insert Keyframes** | **I** | Key the selected bones or channels at the cursor ([Animation](editor-tools/animation)). |
| **Play / Pause Animation** | **Alt+A** | Play the animation preview. |
| **Pose Mode**, **Auto-Key** | | Turn pose mode and auto-key on or off. |
| **New Animation Clip**, **Make Clip Editable** | | Animation clips. |
| **New Spline**, **New Timeline**, **New Animation Graph** | | New animation assets. |

Commands from editor extensions go here too, unless they name another
menu.

## Help

**About Klytotech** opens the About window: the version, the licence
(the GNU GPL, version 3 or later, with a linking exception: games you
build, and your scripts and modules, can use any licence you choose),
and the buttons **License**, **Linking Exception**, **Credits** and
**Third-Party Notices**, which show those texts. See [The license,
explained](ship/license).

## Add Starter Content

**File > Add Starter Content...** lists the content packs installed with
the editor: each with its title, description, author, licence and number
of files.

| Control | What it does |
| --- | --- |
| **Add to Project** | Copies the pack's files into the project (files it already has are kept) and credits it in `CREDITS.md`. It can't be undone. |
| **Website** | Opens the pack's web page, if it has one. |

New projects can take packs too, under **Starter content** in the New
Project dialog.

## Panel shortcuts

| Where | Keys |
| --- | --- |
| Viewport | Right mouse button and **W A S D**, **E**, **Q** to fly, **Shift** faster; middle drag pans; wheel moves; **F** frames. |
| Code | See [Code](editor-tools/code#keys). |
| Dope Sheet | See [Dope Sheet](editor-tools/dope-sheet). |
| Graph Editor | See [Graph Editor](editor-tools/graph-editor). |
| Splines | See [Splines](editor-tools/splines). |

## See also

- [A tour of the editor](start/editor-tour).
