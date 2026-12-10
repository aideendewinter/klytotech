---
title: Outliner
summary: The Outliner lists the active zone's entities as a tree; this page covers every control in it.
---

The **Outliner** lists the entities of the active zone as a tree of
parents and children, like Unity's Hierarchy or Godot's Scene dock. Below
them it lists the loaded neighbouring zones' entities, locked.

:::shot editor-outliner
The Outliner on the Entrance Hall's entities with portal_to_meadow selected, the Inspector beside it
caption: The **Outliner** on the Entrance Hall.
:::

## Open it

**View > Outliner**. It is open in the default layout, at the top left.

## Controls

| Control | What it does |
| --- | --- |
| **Entity** | **Edit > Create Entity** (Ctrl+N): a new entity named *Entity*, 10 m in front of the viewport camera, in the active zone. |
| **Shape** | A list of the built-in shapes (**Cube**, **Sphere**, **Cylinder**, **Capsule**, **Plane**, **Ramp**): **Edit > Shape**, a grey-box entity with its mesh, collider and static body, 10 m in front of the viewport camera. See [Shapes](editor/shapes). |
| The zone's ID | Which zone the tree shows (the active zone). |
| **Search entities** | Lists only the active zone's entities whose name contains the text (upper and lower case alike), as a flat list without parents. Clear the field to see the tree again. |
| An entity's row | Click to select it. The arrow opens and closes its children. Double-click to rename it. |
| Right-click a row | **Create child**: a new entity named *Child*, 1 m above it, as its child. **Rename** (F2): renames it in the list. **Move to Top Level** (for a child): takes it out of its parent. **Create Prefab...**: saves it and its children as a `.kprefab` asset (the path, filled in as `prefabs/<name>.kprefab`, is asked first) and makes them the prefab's first instance; see [Prefabs](gameplay/prefabs). **Delete**: deletes it with its children. |
| A locked zone's header | One for each loaded neighbouring zone with entities, closed at first. Its rows are greyed, with a lock. |

Entities are listed in the order they were made. Unnamed entities show as
*Entity N*. An empty cell says *Empty cell: the zone is created on the
first edit.*; a zone without entities says *No entities in this zone
yet.*

Clicking a locked entity opens the message about locked entities, with
**Make this zone active**. When the Inspector is waiting for you to pick
an entity, or the portal link tool is waiting for a portal, clicking a
row picks it instead of selecting it; locked entities can be picked.

## Rename

Double-click a row, choose **Rename** in its right-click menu, or select
it and press **F2** while the Outliner has focus. The row becomes a text
field with the name selected: type the new name and press **Enter** (or
click elsewhere). **Esc** cancels. The **Inspector**'s name field renames
too.

## Change an entity's parent

Drag a row onto the middle of another row: the dragged entity becomes
that one's child, with its children coming along, after the children it
already has. Drop it on a row's top or bottom edge instead to put it just
before or after that row, among that row's siblings: this is how you
order children. The order is kept in the zone file and in prefabs, and it
is the order scripts find children in (`kly_children`, `kly_find_child`,
`kly_get_in_children`). Either way it is one undo step. While you drag, **Drop here for the top
level** appears under the tree: drop on it to take the entity out of its
parent (or use **Move to Top Level** in the right-click menu). The entity
stays where it is in the world: its position, rotation and scale are
changed to match its new parent. An entity can't go under itself or one
of its own children (*An entity can't go under itself or its own
children*), and entities can only be moved within the active zone.
Dropping onto an entity of another zone (a locked row) is refused with
*"NAME" is in zone ID: a parent must be in its child's zone (each zone
is saved and streamed on its own)*: a parent in another zone could be
unloaded while its child stays.

## What it can't do

The Outliner has no multiple selection, no duplicate and no reordering of
rows (they stay in the order the entities were made), and can't move an
entity to another zone (above). See [Known issues](reference/known-issues).

## Undo, selection and play mode

Creating, renaming, reparenting and deleting are undo steps; **Create
child** is one (the entity with its parent link), and so is a reparent
(*Reparent* or *Unparent*, with the change of transform). Deleting an
entity removes its children too and is one step. The Outliner selects the
same entity as the viewport and the Inspector; an entity selected in the
viewport scrolls its row into view.

The Outliner works while the game runs. Selecting an entity there shows
its components in the Inspector, and changes to them reach the game (see
[Play mode](editor/play)). New and deleted entities reach it the next
time you press Play.

## Next

- [Inspector](editor/inspector): the selected entity's components.
- [Viewport](editor/viewport).
