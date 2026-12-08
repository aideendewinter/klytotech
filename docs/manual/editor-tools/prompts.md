---
title: Saving, prompts and file dialogs
summary: What Save and Save All write, the questions the editor asks before work could be lost or a file changed on disk is overwritten, and the file dialogs.
---

The editor never loses work without asking, and never overwrites a file
that changed on disk behind its back. This page lists what saving does
and every question the editor can ask.

:::shot tools-prompt-unsaved
The Unsaved changes prompt over the editor: "Save changes to Jac's First Session before closing the project?", the list of unsaved files, and the Save, Discard and Cancel buttons
caption: The Unsaved changes prompt.
:::

## Saving

| Command | Key | What it writes |
| --- | --- | --- |
| **File > Save** | **Ctrl+S** | What the focused panel edits: the Code panel's tab, the open graph, timeline, clip or rig. Anywhere else, the scene: zones, worlds, links, the project and terrain. |
| **File > Save All** | **Ctrl+Shift+S** | Every unsaved change. |

Only files whose content changed are written. The window's title shows
`*` after the project's name while anything is unsaved. Some panels
write their files as you edit, with no Save: **UI Layout**, and the
**Build Game** settings.

After a save the editor says *Saved <project>*, or *Saved ... (other
unsaved changes: Save All)* when other things are still unsaved, or
*Saved, except N files changed on disk (see the prompt)*.

## Unsaved changes

Asked before you quit, close the window, close the project, open or
create another project, close an unsaved Code tab, or switch effects in
the **Effects** panel with unsaved changes:

| Control | What it does |
| --- | --- |
| *Save changes to ... before ...?* | What you are about to do. |
| *Unsaved:* | The list of unsaved things. |
| **Save** | Saves them, then goes on. If something can't be saved, nothing is closed and the prompt says so. |
| **Discard** | Goes on without saving. |
| **Cancel** (or **Escape**) | Goes back to editing. |

## File changed on disk

Asked when a file the editor has open changed on disk (another program
wrote it, or you pulled new files) and the editor has unsaved changes:

| Control | What it does |
| --- | --- |
| **Save Then Reload** | Saves your other unsaved changes, then reloads the file. Offered when the changed file itself has no unsaved edits. |
| **Reload** | Reloads the file from disk, dropping your edits to it. |
| **Keep Mine** | Keeps your version; the next save writes over the file on disk. |
| **Show Both** | Shows the file **On disk** and **In the editor** side by side, then choose. |

A file you haven't edited just reloads, with no question. Reloading a
project file (a zone, a world) reopens the project.

## File dialogs

The editor uses your system's file dialogs:

| Dialog | Opened by |
| --- | --- |
| **Open Project** | **File > Open Project...** (**Ctrl+O**), **Browse...** on the welcome screen. |
| **Choose where to create the project** | **New Project**. |
| **Import Assets** | **File > Import Assets...**: models, images, audio and tilesets, several at once. |
| **Import Heightmap** | The Terrain panel: 16-bit PNG or RAW. |
| **Build Output Folder** | **Build Game > Choose Output Folder...**. |
| **Add a UI font** | **UI Layout > Add font**: TrueType or OpenType. |

Where the system has none, the editor asks for the path instead (*No
system file dialog is available here: type or paste the path.*), with
**OK** and **Cancel**.

## See also

- [Menus and shortcuts](editor-tools/menus).
- [A tour of the editor](start/editor-tour).
