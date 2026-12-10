---
title: Make a world of zones
summary: Add a world to your project, create and name its zones on the Zone Map, and choose what loads with what.
time: 25 minutes
needs: The example project open in the editor (Open the Example on the welcome screen)
---

In this guide you add a small cave world to the example project, make two
zones in it on the **Zone Map**, name them, and link the cave to the
Library in the house so the two load together. At the end you know how
the editor decides what is loaded around you, and how to change it.

:::shot worlds-zones-map
The Zone Map with the Entrance Hall active: its cell outlined in the accent colour, the Gallery next to it coloured Full, the Library two cells away coloured LOD, and the legend Active, Full, LOD, Override, Portal below the map
caption: The Zone Map on the example's Main world, with the Entrance Hall active.
:::

## Worlds, cells and zones

A **world** is one continuous space, like a Unity scene or a Godot main
scene. A project can have many: the example has *Main* (the house),
*Outdoors* (the Meadow) and *Spirit* (the house's ghostly twin).

Every world is divided into a grid of equal boxes called **cells**. A
**zone** is one or more cells that belong together: a room, a stretch of
landscape, a building. The engine loads, saves and streams a zone as one
piece, so think of a zone as a chunk of scene that streams in and out on
its own. Everything you place belongs to a zone.

A few things to know before you start:

- A zone has a **display name** ("Gallery") you can change at any time,
  and a **location ID** (`x+0001.y+0000.z+0000`, the cell it started in)
  that never changes. Scripts and links use the ID, so renaming a zone
  never breaks anything.
- A cell nobody has touched has no zone yet. It still behaves like one:
  you can stand in it and edit there, and the first edit creates the zone.
- Zones can be far apart, or in different worlds, and still load
  together. You decide that with **links**, below.

## Add a world

:::steps
### Open the New World form
Choose **File > New World...**. The **Project Settings** panel opens with
a New World form under **Worlds**.

:::shot worlds-new-world
The Project Settings panel: the Worlds section lists Main, Outdoors and Spirit with Settings and Open buttons, and below them the New World form filled in with World key and name Caves, still on the default cell size 128 64 128, overlap 16 m and 4 HLOD levels, above the Create World and Cancel buttons
caption: File > New World... opens this form in Project Settings.
:::

### Fill it in
- **World key**: `Caves`. The key is the world's permanent name: letters,
  digits, `-` and `_`, starting with a letter. It can't be changed later.
- **World name**: `Caves`. The name shown in the editor; change it any
  time in **World Settings**.
- **World seed**: any number. Random generation in this world (tiles,
  foliage) starts from it.
- **World cell size**: `32` `16` `32`. The size of a cell in metres,
  across, up and deep. Each must be a power of two (8, 16, 32, 64, 128,
  ...). Small cells suit interiors; the default 128 × 64 × 128 suits open
  landscape.
- **World overlap**: `4` m. How far things you place may stick out of a
  zone (see [Overlap](worlds/zones#overlap)).
- **World HLOD levels**: leave `4`. How far the engine simplifies distant
  zones.
- **World tileset**: leave *(none)*, or pick a tileset for the Build tools
  ([Build rooms with the tile tools](worlds/rooms)).

### Press Create World
A toast says *New world Caves*, and the world appears in the **Worlds**
list. Creating a world is one undo step.

### Go to the new world
Click **Open** next to *Caves* in the list, or click the world name in the
toolbar breadcrumb (`Jac's First Session › Main › Entrance Hall
(x+0000.y+0000.z+0000)`) and choose **Caves**. The breadcrumb now ends in
`Empty cell (x+0000.y+0000.z+0000)`: the world has no zones yet.
:::

Every world's settings stay editable in **View > World Settings** (or
**World Settings** in the breadcrumb's world menu): its name, seed, cell
size, overlap, HLOD levels, tileset and terrain. A world you no longer
need is deleted with the trash button in Project Settings' **Worlds**
list.

## The active zone

You always edit in one **active zone**. New objects go into it, the Build,
Terrain and Foliage tools edit it, and objects in other zones are shown
but locked. Moving the camera never changes the active zone; only you do.

You can see the active zone in four places:

- **The breadcrumb** in the toolbar: *Project › World › Zone (ID)*. Click
  the world or the zone part to jump to another.
- **The viewport**: a solid box in the accent colour around the zone's
  cells, and a dashed box around the space objects may use.
- **The status bar**: the zone's full ID and how many zones are loaded.
- **The Zone Map** (**View > Zone Map**): the outlined cell.

Clicking a locked object of another zone offers **Make this zone active**.

## Make two zones

:::steps
### Create the first zone
Open **View > Zone Settings**. For an empty cell it says *Empty cell (no
zone yet). Edit anything here to create it.* Press **Create zone**.

You don't need the button: placing an object, painting tiles or sculpting
terrain in an empty cell creates the zone too (*Created zone on first
edit*).

### Name it
Type `Cave Mouth` in **Display name** and press Enter. The breadcrumb
updates at once.

### Move to the next cell
On the Zone Map, double-click the cell to the right of the outlined one.
It becomes the active zone, still empty. Double-clicking only switches;
nothing is created until you edit.

### Create and name the second zone
Press **Create zone** and name it `Long Gallery`. On the Zone Map,
*Cave Mouth* is now coloured as a Full neighbour: zones next to each other
load together by default.

### Save
Press **Ctrl+S** (**File > Save**), or **Ctrl+Shift+S** to save everything.
:::

The Zone Map shows one horizontal layer of cells at a time; pick the layer
with **Layer Y**. Drag with the middle mouse button to pan, scroll to zoom,
and press **Active** to centre the map on the active zone again.

## Zone Settings

**View > Zone Settings** edits the active zone:

| Field | What it does |
| --- | --- |
| **Display name** | The zone's name in the editor. |
| **Location ID**, **Full ID** | The zone's permanent ID, without and with its world. The copy buttons put them on the clipboard. |
| **Zone key** | The number a zone field in a script holds. |
| **Cells** | How many cells the zone covers. |
| **Overlap -X** to **Overlap +Z** | How far objects may stick out of each side, in metres. |
| **Notes** | Free text for your team. |
| **Rebake HLOD** | Rebuilds the zone's simplified distant version now (the editor also does it on its own). |

*Unsaved changes* under the button means the zone has edits that aren't
saved yet. A zone with unsaved edits stays loaded when you move to another
zone, so switching zones never loses work.

### Overlap and the placement limit {#overlap}

Things you place may stick out of their zone by the overlap, so a doorway
or a bridge can straddle the border between two zones. The dashed box in
the viewport is that limit. A move that would go past it stops, the face
it hits turns red, and the tooltip says *Placement blocked at the +X face
of ...'s placement limit*. To place something further out, make the
neighbouring zone active.

This limit is only for editing. In the game, characters, physics objects
and projectiles move freely between zones.

## Choose what loads with what

When a zone is active (in the editor, or because the player stands in it),
other zones load around it. Every pair of zones is joined by a one-way
**edge** with one of three levels:

| Level | The other zone is |
| --- | --- |
| **Full** | loaded completely: objects, physics, scripts |
| **LOD** | only drawn, as its simplified distant version |
| **None** | not loaded, even if it is right next door |

Out of the box, every zone has Full edges to the zones touching it. You
change that in two ways: cut or weaken an edge between neighbours (a
closed room doesn't need the garden outside), or **link** two zones that
aren't neighbours, even in different worlds (a window that looks onto a
valley far away). [Portals](worlds/portals) add links of their own.

:::steps
### Cut an edge between neighbours
Make *Long Gallery* active. On the Zone Map, a short marker crosses the
border between the two zones. Hover it: *Edge Full: click to cycle Full >
LOD > None (Shift: one direction)*. Click once for LOD, again for None:
*Cave Mouth* is no longer coloured as loaded. Changed edges are drawn in
the Override colour, so they are easy to spot.

### Change one direction only
Hold **Shift** and click the marker: only the edge going away from the
active zone changes. The marker splits into two lines, one on each side
of the border: the line inside a zone's cell is what that zone loads of
the other. Click without Shift to set both ways again, and leave it at
Full.

### Link to a zone in another world
Pick **LOD** in the small combo next to the link button, then press the
link button (*Add link*). Drag from *Long Gallery* and release on an empty
spot of the map: **Link to zone** lists every zone in every world. Type
`Library` and choose `w:Main/x+0002.y+0000.z+0000  Library`. A toast
confirms the link. Right-click the map to leave link mode.

### Check the link
The link shows as an arrow from *Long Gallery* labelled with the target's
ID, and it is listed under the map with a **Full**/**LOD** button to change
its level and a trash button to remove it. The **Links** panel (**View >
Links**) lists every link in the project under **Zone links**.

### Save
Press **Ctrl+S**.
:::

:::shot worlds-zones-link
The Zone Map on the Main world with the Entrance Hall active: an arrow from its cell labelled w:Outdoors/x+0000.y+0000.z+0000, and below the legend the link listed with an LOD button and a trash button
caption: A link from the Entrance Hall to the Meadow in another world: an arrow on the map, and a line under it.
:::

Links go one way. The link you made shows the Library while you stand in
*Long Gallery*, but standing in the Library shows nothing of the caves.
For both, make the Library active and link back.

Every edge change is one undo step.

## What loads in the editor and in the game

In the editor, the Zone Map's colours tell you exactly what is loaded:
the active zone, its Full neighbours (visible, locked), LOD zones drawn
simplified, and any zone with unsaved changes.

In the game the same rules apply around the player:

- The active zone is the one the player stands in. It changes only when
  the player is a couple of metres past the border, so standing on a seam
  doesn't make zones flicker.
- The active zone and its Full neighbours are fully loaded; LOD
  neighbours and distant zones are drawn simplified.
- The engine looks ahead along the player's path and loads what is coming
  in the background, so the game never stops to wait for the disk.
- Zones are loaded at fixed moments, the same in every run, so the game
  plays out the same however fast the disk is.

How far ahead the game looks, how far LOD zones reach, how many zones
load at once and how much memory each tier may use are in **Project
Settings > Streaming**.

Where a new game starts is the **Start zone** in **Project Settings**:
pick a zone there, or go to a zone and press **Use active zone**. **Play
from here** starts the game in the active zone, which is the quickest way
to try a world you are building.

## Zones of several cells

A zone can span several cells (a great hall bigger than one cell). On the
**Zone Map**, turn on **Edit cells** (the grid button): click a free cell
next to the active zone to add it, or one of its cells to take it out (it
must be empty and leave the zone in one piece); Shift+click a neighbouring
zone to merge it into the active one. Its entities and foliage move with
it, and its location ID stays an alias, so references to it keep working.

To split a zone, turn on **Split** (the scissors), click the cells to split
off, and press **Split off** in **Zone Settings**. The new zone is named
after its lowest cell; the cell that names the zone's own ID stays.
**Merge into this zone** in Zone Settings merges a neighbour too. Each is
one undo step, and the next save writes the zones and deletes the file of
a zone that went away.

## Troubleshooting

| You see | What to do |
| --- | --- |
| *A world key starts with a letter and uses letters, digits, - and _* | The key has a space or starts with a digit. The **World name** can be anything. |
| *Cell sides must be powers of two from 1 to 65536 m* | Use sizes like 16, 32, 64, 128. |
| *The overlap must be between 0 and half the smallest cell side* | With 32 × 16 × 32 cells, the overlap can be at most 8 m. |
| *"NAME" belongs to zone ... Entities from other zones are locked.* | Press **Make this zone active**, or double-click its cell on the Zone Map. |
| *Placement blocked at the ... face* | Make the neighbouring zone active to place things further out. |
| *The active cell has no zone yet: create it first* | Press **Create zone** in Zone Settings before using it as the start zone. |

See the reference: [Zone Map and Zone Settings](editor/zones) lists every control.

## Next

- [Sculpt and paint terrain](worlds/terrain): ground for an outdoor world.
- [Build rooms with the tile tools](worlds/rooms): walls, floors and doors.
- [Link worlds with a portal](worlds/portals): a doorway between worlds.
- [Author a world shift](worlds/shifts): jump between two overlaid worlds.
- [Worlds, zones and determinism](start/concepts): the ideas behind zones.
