---
title: Zone Map and Zone Settings
summary: The active zone, the Zone Map and every control of Zone Settings, including zones of several cells.
---

A world is a grid of cells, and a zone is a room or a stretch of
landscape made of one or more cells; the engine loads and saves it as one
piece (see [Key ideas](start/concepts)). The **Zone Map** shows one
horizontal layer of a world's cells from above; **Zone Settings** edits
the active zone. The task guide is [Make a world of zones](worlds/zones).

:::shot editor-zones
The Zone Map on the Main world with the Entrance Hall active, its neighbours in the Full and LOD colours, and Zone Settings below it showing the Entrance Hall's name, IDs, cells and overlaps
caption: The Zone Map and Zone Settings on the Entrance Hall.
:::

## The active zone

You always edit one zone, the *active zone*. Its name is in the toolbar's
breadcrumb and its cells are outlined in the accent colour on the Zone Map
and in the viewport. Things you create go into it, and entities of other
zones are locked: you can see and select them, but not change them.

Make a zone active by double-clicking its cell on the Zone Map, choosing
it from the breadcrumb, or with **Make this zone active** when you click a
locked entity. Switching zones in the same world keeps the camera where it
is; switching to another world moves it over the new zone. The selection
is cleared when it isn't in the new active zone.

An empty cell can be active too. The breadcrumb then says *Empty cell*,
and the first thing you put there (an entity, a stroke of terrain, a tile)
creates the zone (*Created zone on first edit*). Creating the zone is an
undo step of its own, before the edit that made it: undo the edit, then
undo once more and the cell is empty again.

### What is loaded

Around the active zone the editor loads other zones in *tiers*, like the
game does:

| Tier | Colour on the map | What it means |
| --- | --- | --- |
| **Active** | accent | The zone you edit. |
| **Full** | blue | Zones the active one opens onto in full (its neighbours, by default): loaded with all their entities, locked. |
| **LOD** | grey | Zones further away, up to 6 cells, and zones linked at LOD: only their distant view is drawn. |
| none | dark | Not loaded. |

Zones of other worlds that a portal of this world looks into are loaded
too, read-only. A zone with unsaved changes stays loaded until you save,
whatever its tier, so switching zones never loses work.

## The Zone Map

Open it with **View > Zone Map**. It is open in the default layout, at the
bottom left with **Zone Settings**.

### The toolbar

| Control | What it does |
| --- | --- |
| **Layer Y** | Which horizontal layer of cells the map shows, -16 to 16. Making a zone active switches to its layer. |
| Link button | **Add link**: drag from one zone to another to link them (see below). Highlighted while on. |
| **Full** / **LOD** | The level new links get. Default **Full**. |
| **Links...** | Opens the **Links** panel, which lists every link and portal link of the project to change or remove (see [Portals and Links](editor/portals)). |
| Grid button | **Edit cells**: click a free cell next to the active zone to add it, one of its cells to take it out; Shift+click a neighbouring zone to merge it in. |
| Scissors button | **Split**: click the active zone's cells to mark them, then press **Split off** in Zone Settings. |
| **Active** | Goes back to the active zone's layer and centres the map on it. |

### On the map

| Mouse | What it does |
| --- | --- |
| Double-click a cell | Makes its zone active; an empty cell becomes the active empty cell. |
| Click an edge marker | Cycles what the two zones load of each other: **Full**, **LOD**, **None**. |
| Shift+click an edge marker | Cycles one direction only: from the active zone outwards. |
| Middle drag | Pans. |
| Wheel | Zooms (0.3 to 4 times). |

An *edge marker* is the short line across the border between two zones
next to each other: a solid line for Full, a line with a dot for LOD, a
broken line for None. Edges you changed are drawn thicker in the override
colour (pink). When the two directions differ (after a Shift+click), the
marker splits into two lines, one on each side of the border: the line
inside a zone's cell is what that zone loads of the other. Hover a marker
to see its level, or each direction's level when they differ. Markers are
drawn only between zones on the same layer.

Links you added are pink arrows; portal links are green arrows. A link to
another world or layer is a short arrow labelled with the far zone's full
ID. Under the map, a legend (**Active**, **Full**, **LOD**, **Override**,
**Portal**) and a row for every link leaving the active zone: its level
button (click to switch between **Full** and **LOD**), a remove button and
the zone it goes to. Portal links of the active zone are listed the same
way, with a button to unlink them.

### Add a link

A link makes one zone load another that isn't next to it, even in
another world, like a level-streaming volume in Unreal.

1. Pick **Full** or **LOD**, and turn on **Add link**.
2. Drag from a zone to the zone to link. The link goes one way, from the
   first zone to the second.
3. To link a zone you can't see on the map, release on an empty cell: a
   list of every zone of every world opens, with a **Filter zones** box
   (it matches upper and lower case exactly).
4. Right-click the map, or press **Add link** again, when you're done.

To see every link at once, change a link's level or remove one, press
**Links...** next to the level (below it when the panel is narrow): it opens the **Links** panel.

### Cells

Turn on **Edit cells**, then:

- click a free cell next to the active zone to add it (cells must touch
  face to face);
- click one of the active zone's cells to take it out (it must be empty,
  and the zone must stay in one piece and keep at least one cell);
- Shift+click a neighbouring zone to merge it into the active zone: its
  entities and plants move over, and its file is deleted when you save.

To split cells off into a zone of their own, turn on **Split**, click the
cells to mark them, and press **Split off N cells** in Zone Settings. The
cell the zone's ID names can't be split off. Each of these is one undo
step: *Add zone cell*, *Remove zone cell*, *Merge zones*, *Split zone*.

## Zone Settings

Open it with **View > Zone Settings**. For an empty cell it says *Empty
cell (no zone yet). Edit anything here to create it.* and offers **Create
zone**. For a zone:

| Field | What it does |
| --- | --- |
| **Display name** | The zone's name in the editor and in the game, up to 127 characters. Applied when you press Enter or leave the field; one undo step. |
| **Location ID** | The zone's ID in its world, such as `x+0000.y+0000.z+0000` (the cell it is anchored to). The button copies it. |
| **Full ID** | The ID with the world, such as `w:Main/x+0000.y+0000.z+0000`, as scripts and links use it. Copy button. |
| **Zone key** | The number a zone field in a script holds. Copy button. |
| **Cells** | How many cells the zone has. |
| **Overlap -X** ... **Overlap +Z** | How far, in metres, the zone's contents may reach past each of its six faces, 0 to 64 (no more than half the cell size). Shows the world's overlap until you change it. A face you changed has a reset button beside it that goes back to the world's overlap. |
| **Notes** | Free notes for you and your team, kept in the world file. Applied as you type; one undo step when you leave the field. |
| Merge list, **Merge into this zone** | Merges the chosen neighbouring zone into this one. |
| **Split off N cells** | With **Split** on, splits the marked cells off as a new zone. |
| Generator | The zone's generator, if any (see [Generators](editor/generators)). |
| **Rebake HLOD** | Makes the zone's distant view again. Beside it: *HLOD stale (queued)*, or its size in triangles and its error in metres. |

*Unsaved changes* shows under the panel while the zone has them.

### Undo

Everything in Zone Settings and on the Zone Map can be undone, one step
each: creating a zone (with **Create zone** or by the first edit),
renaming, an overlap (a whole drag is one step, and so is its reset
button), an edit of **Notes**, links, edge levels and cell changes.

### Play mode

**Play** saves the world files (edges, links, names, new zones) and
starts with the zones as they are in the editor, saved or not. Changes to
zones while the game runs reach it the next time you press Play.

## Next

- [Make a world of zones](worlds/zones): the task guide.
- [Portals and Links](editor/portals): portal links and the Links panel.
