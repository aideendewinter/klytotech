---
title: The editor window
summary: The parts of the editor window, how panels dock, where each panel opens, and the theme.
---

With a project open, the editor window has five parts, from top to
bottom: the menu bar, the toolbar, the dock space with the panels, and the
status bar. Without a project it shows the [welcome
screen](editor/welcome) instead.

:::shot editor-layout
The editor on the example's Entrance Hall in its default layout: Outliner and Zone Map on the left, the viewport in the middle, the Inspector on the right, and the Build, Terrain, Assets and Console tabs along the bottom
caption: The default layout.
:::

## The menu bar

**File**, **Edit**, **View**, **Play**, **Tools** and **Help**. Every
item is listed on [Menus](editor/menus).

## The toolbar

| Control | What it does |
| --- | --- |
| The project's name | A menu with **Save All** (Ctrl+Shift+S) and **Close project**. |
| The world's name | A menu of the project's worlds (choose one to switch to it), **New World...**, **World Settings** and **Environment**. |
| The zone, in the accent colour | The active zone's name and location, such as *Entrance Hall (x+0000.y+0000.z+0000)*; *Empty cell* when the active cell has no zone yet. A menu of the world's zones: choose one to make it active. |
| **Undo**, **Redo** | As **Edit > Undo** and **Edit > Redo**. |
| **Move (W)**, **Rotate (E)**, **Scale (R)** | The viewport gizmo. The current one is highlighted. |
| **Grid snapping** (magnet) | Turns grid snapping on and off (see [Viewport](editor/viewport#snapping)). |
| **Play** / **Stop** | Starts the game; while it runs, the same button stops it (see [Play mode](editor/play)). |

The active zone is the one you edit. What that means is on [Zone Map and
Zone Settings](editor/zones).

## The status bar

From left to right:

- the active zone's full location, such as `w:Main/x+0000.y+0000.z+0000`,
  with *(empty)* for an empty cell;
- **Resident**: how many zones the editor has loaded, and how many of them
  are Active, Full and LOD;
- **Memory**: an estimate of the entity data loaded for each of those
  tiers;
- **HLOD bake queue**: how many distant views are waiting to be made (a
  warning icon while it isn't 0);
- the time the editor took for its last frame, in milliseconds.

Short messages (*Saved*, *Copied ...*) appear for a moment in the
bottom-right corner, above the status bar.

## Panels and docking

Every panel is a tab in the dock space. Panels dock as in Unity and
Godot:

- drag a panel's tab to move it; drop it on the middle of another panel to
  join its tabs, or on one of the arrows that appear to split that panel;
- drag it outside the dock space to float it as a window; drag it back to
  dock it again;
- drag the border between two panels to resize them;
- click a tab to bring that panel to the front;
- close a panel with the cross on its tab.

Panels move only by their tab or title bar, so dragging inside a panel
never moves it by accident.

**View** opens any panel and brings it to the front; the x on a panel's
tab closes it. **Tools > Reset Layout** puts every
panel back where the default layout has it, and opens every panel except
**Graph** and **Code**; close the ones you don't want.

### The default layout

| Area | Panels |
| --- | --- |
| Middle | **Viewport**, **Graph**, **Code**, **UI Preview** |
| Left, top | **Outliner** |
| Left, bottom | **Zone Settings**, **Zone Map** |
| Right | **Inspector**, **Character**, **Shader Graph**, **Rig Setup**, **Project Settings**, **Build Game**, **World Settings**, **Foliage**, **Tileset**, **Environment**, **Input Map**, **Material**, **UI Layout**, **Splines** |
| Bottom | **Console**, **Problems**, **Play**, **Extensions**, **Build**, **Terrain**, **Assets**, **Dope Sheet**, **Graph Editor**, **Animation**, **Shape Keys**, **Timeline**, **Anim Graphs**, **Cameras**, and the panels of editor extensions |

The left column takes a fifth of the window, the right column a little
over a quarter of what is left, and the bottom row three tenths of the
middle. **Build** is the tab in front along the bottom.

When a project opens for the first time these panels start closed, and
open from **View**, a menu or a button: **Project Settings**, **World
Settings**, **Environment**, **Foliage**, **Input Map**, **Material**,
**UI Layout**, **UI Preview**, **Graph**, **Character**, **Shader
Graph**, **Links**, **Effects**, **Tileset**, **Code** and **Build
Game**. **Links** has no place in the default layout and opens as a
floating window.

### Each project keeps its layout

The editor saves the layout, and which panels are open, with the project
when you save and when you close it, in `.klyto/editor_layout.kdl` inside
the project folder. Each project reopens the way you left it. To share a
layout with your team, commit that file; to keep layouts personal, leave
`.klyto/` out of version control.

## The theme

The editor has a dark theme (the default) and a light theme. **Tools >
Toggle Light / Dark** switches between them. The choice is remembered for
every project, in `editor.kdl` in your user config folder (see [Command
line](reference/cli#klyto-editor)). Starting the editor with `--light` or
`--dark` uses that theme for the session without changing the remembered
choice.

The accent colour (orange in both themes) marks the active zone and the
main button of each form. Blue marks the zones loaded in full around the
active one and grey their distant views; the X, Y and Z axes are red,
green and blue.

You can replace the theme with a file of your own: start the editor with
`--theme FILE`, giving a `.kstyle` file with a dark and a light `theme`
(the format is in [File formats](reference/formats#kstyle)). This is the
only way to change the editor's colours, font sizes, rounding and spacing:
there is no theme editor or preferences window. A theme sets the sizes of
the fonts, not the fonts themselves: they are always Inter and JetBrains
Mono. A theme file that is missing or has a mistake is reported in the log
only, and the built-in theme is used.

## Next

- [Menus](editor/menus) and [Keyboard shortcuts](editor/shortcuts).
- [A tour of the editor](start/editor-tour): what each panel is for, in a
  few minutes.
