---
title: Undo and history
summary: What undo covers, how steps are grouped, what isn't undoable, and what clears the history.
---

**Edit > Undo** (Ctrl+Z) takes back your last change and **Edit > Redo**
(Ctrl+Y) puts it back. The toolbar has the same two buttons. Almost every
change you make in the editor's panels is one step.

:::shot editor-undo
The Edit menu open over the viewport, showing Undo Ctrl+Z, Redo Ctrl+Y, Delete, Create Entity, Focus Selection and the portal and camera commands
caption: Undo and Redo in the **Edit** menu.
:::

## Steps

One action is one step: a whole drag of a field or a gizmo, a terrain
stroke, a Build tool use, a rename when you leave the field. Several
drags are several steps. A change that changes nothing isn't recorded.

Undo covers:

| Area | Steps |
| --- | --- |
| Entities | Create, delete (with children), move, rotate, scale, rename, change parent, add, remove and reset components, every Inspector field, resize handles, picked positions, dropped models. |
| Zones | Creating a zone, renames, overlaps (and their reset), notes, links and edge levels, adding, removing, merging and splitting cells. |
| Terrain and plants | Strokes, heightmap imports, layers, plant types, scatters, planting and erasing. |
| Tiles | Build tool uses, solves, tileset edits, a world's tileset. |
| Worlds and the project | World and project settings, the environment, wind and ocean, generator settings and generated zones, portal links. |
| Content | Materials, effects, the input map, animation keys and clips, timelines and splines. |
| Assets | **Rename / Move** (undo moves the file back), **Delete** (undo brings it back from the trash). |

Graphs (shader and animation graphs) keep a history of their own: while
the **Graph** panel has focus, Ctrl+Z and Ctrl+Y undo and redo in the
graph. Scripts in the **Code** panel also have their own: Ctrl+Z there
undoes typing.

## Not undoable

- The camera, the selection, the active zone, snapping and brush settings.
- File operations: **Import Assets**, **Reimport** (it asks first),
  **Add Starter Content**, new effects, new tilesets.
- Saving.

## History

The history has no length limit and lasts until it is cleared. There is no
history list: the editor doesn't show what the next undo will take back.
Making a new change after undoing drops the steps you could have redone.

These clear the history:

- closing the project (or opening another);
- a zone reloading from disk, because its file changed outside the editor
  (see [Welcome screen and projects](editor/welcome#file-changed-on-disk));
- rebuilding a game module that changes the layout of a component (the
  Console says *undo history cleared: a component's layout changed*);
- unloading an editor extension, which removes its steps and every step
  after the first of them.

Saving and switching zones keep the history.

## Undo while the game runs

Undo and redo work while the game runs. When they change the selected
entity, the running game takes the change too (see [Play
mode](editor/play)).

## Next

- [Menus](editor/menus): the Edit menu.
- [Keyboard shortcuts](editor/shortcuts).
