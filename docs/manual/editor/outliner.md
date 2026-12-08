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
| The zone's ID | Which zone the tree shows (the active zone). |
| An entity's row | Click to select it. The arrow opens and closes its children. |
| Right-click a row | **Create child**: a new entity named *Child*, 1 m above it, as its child. **Delete**: deletes it with its children. |
| A locked zone's header | One for each loaded neighbouring zone with entities, closed at first. Its rows are greyed, with a lock. |

Entities are listed in the order they were made. Unnamed entities show as
*Entity N*. An empty cell says *Empty cell: the zone is created on the
first edit.*; a zone without entities says *No entities in this zone
yet.*

Clicking a locked entity opens the message about locked entities, with
**Make this zone active**. When the Inspector is waiting for you to pick
an entity, or the portal link tool is waiting for a portal, clicking a
row picks it instead of selecting it; locked entities can be picked.

## What it can't do

The Outliner has no search, no renaming in the list (rename in the
Inspector), no drag and drop to change parents, no multiple selection and
no duplicate. There is no way to change an entity's parent once it is
made. See [Known issues](reference/known-issues).

## Undo, selection and play mode

Creating and deleting are undo steps; **Create child** makes two (the
entity, then its parent link), so it takes two **Undo**s. Deleting an
entity removes its children too and is one step. The Outliner selects the
same entity as the viewport and the Inspector.

The Outliner works while the game runs. Selecting an entity there shows
its components in the Inspector, and changes to them reach the game (see
[Play mode](editor/play)). New and deleted entities reach it the next
time you press Play.

## Next

- [Inspector](editor/inspector): the selected entity's components.
- [Viewport](editor/viewport).
