---
title: Welcome screen and projects
summary: The welcome screen, making, opening and closing projects, saving, the prompts about unsaved and changed files, and the About and Add Starter Content windows.
---

The welcome screen is what the editor shows when no project is open. From
it you open a recent project, open a folder, open your copy of the
example, or make a new project. The task guide is [Make a new
project](start/new-project).

:::shot start-welcome
The welcome screen: recent projects on the left, Open Project, Open the Example and New Project on the right
caption: The welcome screen.
:::

The welcome screen has no menu bar and no shortcuts.

## Recent projects

The left half lists the projects you opened, most recent first, each as a
card with its name and folder. Click a card to open it. The list keeps the
last 12 projects; there is no way to remove one from the list.

## Open Project

| Control | What it does |
| --- | --- |
| **Project folder** | A project folder (the one with `project.kproj`) to type or paste. |
| **Open Project** | Opens the folder typed above, or, when it is empty, a folder dialog. |
| **Browse...** | A folder dialog. Choosing a `project.kproj` file opens its folder. |
| **Open the Example** | Opens your own copy of *Jac's First Session*, made in your projects folder the first time; the installed example is never changed. Shown when the example is installed. |

## New Project

| Control | Default | What it does |
| --- | --- | --- |
| **Project name** | | The project's folder name. It can't contain `/`, `\` or `:`. |
| **Location** | your projects folder | Where the project folder is made. **Browse...** picks it. The projects folder is `Klytotech Projects` in your Documents folder. |
| Template | **Empty** | **Empty**: world Main with one empty zone. **First Person**: a floor, a player start with a first-person camera rig, and a few crates. **Third Person**: the same with a third-person camera boom. |
| **Starter content** | all ticked | One box per starter pack installed with the editor, copied into the new project (**File > Add Starter Content...** adds more later). |
| **Create Project** | | Makes the project and opens it. |

A new project has `project.kproj`, the world Main with its start zone,
the folders `assets/`, `tilesets/`, `ui/` and `shaders/`, an input map
with move, jump and look, and a `.gitignore` that leaves out the editor's
own files (`.klyto/`). The First Person and Third Person templates add a
`Spinner` script (`scripts/Spinner.c`) as an example. Errors show under
the button: *Name and location are required*, *A project already exists
at ...*.

At the bottom: whether editor extensions are on (*Safe mode: extensions
are disabled* when the editor was started with `--safe-mode`), and
**About Klytotech**.

:::shot start-new-project
The New Project form filled in with the name Lantern and the First Person template
caption: Making a project.
:::

## While a project is open

**File > New Project...** and **File > Close Project** close the project
and go back to the welcome screen. **File > Open Project...** and **File >
Open Recent** open another one. The window title shows the project's name,
with `*` while anything is unsaved.

Closing a project clears the undo history: you can't undo into a project
you closed. The editor saves the layout when the project closes.

## Saving

| Command | Shortcut | What it saves |
| --- | --- | --- |
| **File > Save** | Ctrl+S | In the **Code** panel, the script in front. In an editor of documents (**Graph**, **Shader Graph**, **Anim Graphs**, **Timeline**, **Animation**, **Dope Sheet**, **Graph Editor**, **Rig Setup**, **Shape Keys**, **Character**, **Effects**, **Tileset**), the documents: clips, timelines, graphs, effects, characters, tilesets and scripts. Anywhere else, the scene: zones, worlds, terrain, links and project files. |
| **File > Save All** | Ctrl+Shift+S | Everything. |

Only files that changed are written. The toast says what was saved, for
example *Saved the scene (other unsaved changes: Save All)*.

## Prompts

### Unsaved changes

Quitting, closing, opening another project or making a new one with
unsaved work asks *Save changes to ... before ...?* and lists every
unsaved file. **Save** saves everything and goes on (if something can't
be saved, nothing is closed), **Discard** goes on without saving, and
**Cancel** (or **Esc**) stays.

### File changed on disk

The editor checks the project's files about once a second and when you
come back to its window. A file that changed on disk is reloaded at once
if the editor has no unsaved changes to it (*Reloaded ... (changed on
disk)*). A change to a project or world file reopens the project. When
both changed, the editor asks:

| Button | What it does |
| --- | --- |
| **Save Then Reload** | Shown when the unsaved changes are in other files: saves them, then reloads. |
| **Reload** | Takes the file from disk. The editor's changes to it are lost (and, when the project reopens, unsaved changes elsewhere too). |
| **Keep Mine** | Keeps the editor's version; the next save writes over the file. |
| **Show Both** | Shows the file **On disk** and **In the editor** side by side. |

The editor doesn't write that file until you answer. Checks pause while
the game runs.

### Choose a path

Where the system has no file dialog, the editor asks you to type or paste
the path instead.

## Add Starter Content

**File > Add Starter Content...** lists the starter packs installed with
the editor, each with its description, author, licence and file count.
**Add to Project** copies its files in (files the project already has are
kept) and adds a line to the project's `CREDITS.md`. **Website** opens
the pack's page. This isn't an undo step.

## About Klytotech

**Help > About Klytotech**, or the button on the welcome screen: the
version, the licence (GPL 3 or later with a linking exception: your games,
scripts and modules can use any licence), and the buttons **License**,
**Linking Exception**, **Credits** and **Third-Party Notices**, with the
notices of every library the engine uses in the list on the left.

:::shot editor-about
The About Klytotech window over the editor, showing the version, the licence text and the list of third-party notices
caption: **About Klytotech**.
:::

## Where things are kept

| What | Where |
| --- | --- |
| Recent projects, theme, Blender location, code editor choice | `editor.kdl` in your user config folder (see [Command line](reference/cli#klyto-editor)) |
| The layout and open panels | `.klyto/editor_layout.kdl` in the project |

## Next

- [Make a new project](start/new-project): the task guide.
- [The editor window](editor/layout).
