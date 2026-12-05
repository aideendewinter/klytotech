---
title: Make a world of zones
summary: Add a world to a project, create and name its zones on the Zone Map, shape the neighbour graph, and see what the editor and the player load.
time: 30 minutes
needs: The example project (examples/jac), built; a text editor
---

A Klytotech project is made of **worlds**, and every world is a 3D grid of
**cells**. A **zone** owns one or more cells: it has its own file, it is
the unit that streams in and out, and it is where everything you place is
saved. In this guide you add a small world called `Caves` to the example
project, create two zones in it from the editor's Zone Map, cut and add
neighbour edges, link it to the Library in the `Main` world, and then
check what the editor and `klyto-player` keep loaded.

You need nothing beyond the example project. If you have not opened it yet,
start with [Install and run the example](start/install), and read
[Worlds, zones and determinism](start/concepts) for the ideas behind this
page. You will work on a fresh copy of the example, so the checkout stays
clean.

## Cells, zones and IDs

A few rules hold everywhere, and the rest of the guide relies on them:

- A world has an immutable **key** (`Main`, `Outdoors`, `Caves`): letters,
  digits, `_` and `-`, starting with a letter, at most 32 characters. It
  names the world's folder and file, `worlds/<key>/<key>.kworld`.
- Cells have a size per world, in metres, a power of two on each axis
  (X × Y × Z, Y up). The default is 128 × 64 × 128; the example's `Main` and
  `Spirit` worlds use 32 × 16 × 32 and `Outdoors` 64 × 32 × 64.
- A zone's **location ID** names its anchor cell, the lowest X, then Y,
  then Z cell it had when it was created: `x+0001.y+0000.z+0000`. With the
  world it becomes a fully qualified ID, `w:Main/x+0001.y+0000.z+0000`.
  The ID never changes, whatever cells the zone gains or loses later, and
  it names the zone's file: `worlds/Main/zones/x+0001.y+0000.z+0000.kzone`.
- Display names ("Gallery") are only labels. Renaming a zone changes no
  ID, no file name and no reference.
- A cell nobody has edited has no zone and no file. It still works as an
  *implicit* one-cell zone, so you can stand in it, make it active in the
  editor, and climb through empty sky without loading anything.

## Add a world to the project

The editor has no command that creates a world yet: a world is two lines in
`project.kproj` and a short `.kworld` file, which you write by hand.

:::steps
### Make a copy of the example
The example generator writes the whole project into any folder you name:

```sh
zig-out/bin/klyto-example-jac my-jac
```

It prints `wrote my-jac`. The rest of the guide works in `my-jac/`. Don't
have the editor open on it while you edit its files by hand: the editor
writes `project.kproj` and every `.kworld` when it saves, and would
overwrite your edits.

### List the world in project.kproj
Open `my-jac/project.kproj` and add a `world` line after the
others:

```kdl
project "Jac's First Session" version="0.1.0"
world "Main"
world "Outdoors"
world "Spirit"
world "Caves"
pair "Main" "Spirit" mirror="prefetch"
module "jac_game"
start "w:Main/x+0000.y+0000.z+0000"
```

The order of `world` lines is the order worlds are created in; `pair`
lines must come after the worlds they name.

### Write the world file
Create the folder `my-jac/worlds/Caves/` and in it `Caves.kworld`:

```kdl
world "Caves" name="Caves" seed=5
cell-size 32 16 32
overlap 4.0
hlod-levels 4
```

`world` takes the key (it must match the folder and the line in
`project.kproj`), a display name and the world's seed. `cell-size` is in
metres, `overlap` is the default margin around each zone in metres (at
most half the smallest cell side), and `hlod-levels` is the highest level
of baked distant LODs (1 to 16). With no `zone` nodes, the world is empty.

### Open the project
Run the editor on the copy:

```sh
zig-out/bin/klyto-editor --project my-jac
```

The editor opens in the start zone, `Main`'s Entrance Hall. If it can't
read a file, the welcome screen says `Could not open my-jac:`
followed by the file, line and problem (see
[Troubleshooting](worlds/zones#troubleshooting)).
:::

## Find your way: the active zone

Everything in the editor happens in the **active zone**. Objects you
create are saved in it, the Build and Terrain tools edit it, and the
editor loads what the neighbour graph says it needs. The camera never
changes the active zone; only you do. It is shown in four places:

- **The breadcrumb** at the top left of the toolbar:
  `Jac's First Session › Main › Entrance Hall (x+0000.y+0000.z+0000)`.
  Click the world part for a list of worlds, the zone part for a list of
  the world's zones.
- **The viewport**: the active zone's core is drawn as a solid
  accent-coloured box and its placement limit as a dashed box. Full
  neighbours are tinted faintly and LOD zones are desaturated. You can see
  entities of other zones, but they are locked: clicking one opens a
  message with a **Make this zone active** button.
- **The status bar** at the bottom: the fully qualified ID (with
  `(empty)` for an implicit zone), `Resident N (1 active, F full, L LOD)`,
  memory per tier and the `HLOD bake queue`.
- **The Zone Map panel** (**View > Zone Map**).

:::shot worlds-zones-map
The Zone Map panel with the Entrance Hall active: its cell outlined in the accent colour, the Gallery next to it coloured Full, the Library two cells away coloured LOD, and the legend Active, Full, LOD, Override below the map
caption: The Zone Map on the example's `Main` world, Entrance Hall active.
:::

The Zone Map draws one horizontal layer of the world's cells, the layer
chosen with the **Layer Y** slider (−16 to 16). Each cell is coloured by
its zone's tier in the editor: the accent colour for the active zone, then
Full, LOD, or the plain background for zones that aren't resident. The
active zone's outline is drawn thick. Drag with the middle mouse button
to pan, use the wheel to zoom, and press **Active** (the house button) to
centre the map on the active zone and its layer again.

## Create the Caves zones

:::steps
### Switch to the Caves world
Click **Main** in the breadcrumb and choose **Caves** from the list.
The editor makes the cell `x+0000.y+0000.z+0000` of `Caves` active; as
the world has no zones yet, it is an implicit zone. The breadcrumb now
reads `… › Caves › Empty cell (x+0000.y+0000.z+0000)` and the status bar
shows `w:Caves/x+0000.y+0000.z+0000 (empty)`. The camera moves to look
over the new cell.

### Create the first zone
Open **View > Zone Settings**. For an implicit zone it shows the ID and
`Empty cell (no zone yet). Edit anything here to create it.` Press
**Create zone**. A toast says `Created zone on first edit`, and the Zone
Settings panel now shows the zone's fields.

You don't have to use the button: the first edit in an empty cell
(creating an entity with **Edit > Create Entity**, a Build tool, a terrain
stroke) creates the zone the same way.

### Name it
In Zone Settings, type `Cave Mouth` in **Display name** and press Enter.
The breadcrumb follows at once. **Location ID** stays
`x+0000.y+0000.z+0000`, and **Cells** shows `1`. The rename is one undo
step (**Edit > Undo**, Ctrl+Z).

### Make the next cell active
On the Zone Map, double-click the cell to the right of the active one
(X = 1). It becomes the active zone, as an empty cell again. Every
double-click on the map is a switch of the active zone; nothing is
created until you edit.

### Create and name the second zone
Press **Create zone** in Zone Settings and name the zone `Long Gallery`.
On the Zone Map both cells are now coloured: `Long Gallery` as Active and
`Cave Mouth` as Full, because spatial neighbours are Full by default.

### Save
Press Ctrl+S (**File > Save**). A toast says `Saved Jac's First Session`.
:::

### What just happened

Saving wrote the world file and one zone file per zone. `Caves.kworld`
now lists the zones and their cells:

```kdl
world "Caves" name="Caves" seed=5
cell-size 32 16 32
overlap 4.0
hlod-levels 4
zone "x+0000.y+0000.z+0000" name="Cave Mouth" {
    cell 0 0 0
}
zone "x+0001.y+0000.z+0000" name="Long Gallery" {
    cell 1 0 0
}
```

and `worlds/Caves/zones/` holds `x+0000.y+0000.z+0000.kzone` and
`x+0001.y+0000.z+0000.kzone`. A zone file starts with
`zone "<id>" world="<key>"` and lists the zone's entities, sorted by GUID
so that diffs stay small. Files are written in a fixed order, so saving
twice gives the same bytes.

## Zone settings

**View > Zone Settings** edits the active zone:

| Field | What it does |
| --- | --- |
| **Display name** | The label shown in the breadcrumb and lists. Undoable. |
| **Location ID** | The zone's ID (read only). |
| **Cells** | How many cells the zone owns (read only). |
| **Overlap -X** … **Overlap +Z** | The overlap margin on each face, in metres. The world's `overlap` until you change one; a changed face is saved as an override. Undoable. |
| **Notes** | Free text for your team, saved in the world file as a `zone-notes` node. |
| **Rebake HLOD** | Queues the zone's distant LOD to be baked again. The line next to it shows `HLOD stale (queued)` or the last bake's triangle count and error. |

`Unsaved changes` under the button means the zone has edits that aren't
on disk. A zone with unsaved edits stays loaded when you switch the active
zone away, so switching never loses work and never writes files behind
your back.

### Overlap and the placement limit

Each zone has three nested regions:

- the **core**, its cells: ownership, the active zone and streaming use it;
- the **overlap**, a margin around the core (per face, see above) where
  objects may stick out, so a doorway or a bridge can straddle a seam;
- the **placement limit**, core plus overlap.

The editor keeps every object you place or move inside the active zone's
placement limit. A drag that hits it stops, the face it hit turns red,
and the tooltip explains: `Placement blocked at the +X face of
x+0000.y+0000.z+0000's placement limit (core + 4 m overlap). Objects are
saved in the active zone, so they must stay inside it: make the
neighbouring zone active to place this further.` At runtime nothing is
clamped: characters, projectiles and physics bodies move freely between
zones.

Overlaps in the world file look like this (only the faces you changed):

```kdl
zone "x+0000.y+0000.z+0000" name="Cave Mouth" {
    cell 0 0 0
    overlap +x=8.0
}
```

## Zones of several cells

A zone can own any set of face-connected cells: a great hall, a long
corridor, a cavern. The editor doesn't edit a zone's cells yet: there is
no tool to add cells to a zone, remove them or merge two zones. Give a
zone more cells in its world file, with the editor closed:

```kdl
zone "x+0001.y+0000.z+0000" name="Long Gallery" {
    cell 1 0 0
    cell 2 0 0
    cell 3 0 0
}
```

The rules, checked when the file is read:

- every cell belongs to at most one zone, and a zone's cells must be
  face-connected;
- the zone's ID stays the one it was created with, even if you later
  remove the anchor cell (`alias` children keep old IDs valid after a
  merge: `alias "x+0004.y+0000.z+0000"`);
- cell coordinates are limited to ±1,048,575.

In C, `kly_world_zone_add_cells`, `kly_world_zone_remove_cells` and
`kly_world_zone_merge` (in `kly/world.h`) do the same and keep IDs and
aliases right, which is what a tool of your own would call.

:::warn
**Keep cells and content together.** Entity positions in a `.kzone` are
relative to the zone's origin, the minimum corner of its anchor cell.
Moving the anchor by hand (renaming the zone node and the file) moves
everything in it. Leave the first cell in place and add cells around it.
:::

## The neighbour graph

When a zone is active, the **neighbour graph** says which other zones are
loaded with it. Every edge is directed and has a level:

| Level | When the source zone is active, the target is |
| --- | --- |
| Full | loaded: simulated, drawn and collidable |
| LOD | drawn only from its baked LOD, even close up |
| None | ignored, even when it is next door |

Edges come from three places. **Spatial** edges are implicit: every zone
owning a cell next to one of the zone's cells, in all 26 directions, is a
Full neighbour. **Authored** edges change a spatial edge (an override) or
add one to any zone in any world at any distance (an explicit link).
**Portal** edges are added while two linked portals exist (see
[Link worlds with a portal](worlds/portals)). Only authored edges are
saved.

:::steps
### Cut an edge
Make `Long Gallery` active. On the Zone Map, a short line crosses the
border between the two zones: the edge marker. Hover it: the tooltip says
`Edge Full: click to cycle Full > LOD > None (Shift: one direction)`.
Click it once: the line gets a small circle, and both directions are now
LOD. Click again: the line is drawn broken, the edge is None, and
`Cave Mouth` turns to the plain, not-resident colour. Overridden edges are
drawn thicker in the override colour, so they are easy to audit.

### Edit one direction only
Hold Shift and click the marker: only the edge away from the active zone
changes. Click without Shift to set both directions again. Each click is
one undo step (labelled `Edge -> LOD` and so on). Leave the edge at Full.

### Link to a zone in another world
Choose the level of the new link in the small combo next to the link
button (**Full** or **LOD**) and pick **LOD**. Press the link button
(its tooltip reads `Add link: drag from a zone to the zone to link (drop
elsewhere for a list of every zone, in any world)`). The map shows
`Drag from a zone to the zone to link (right-click: done)`. Drag from
`Long Gallery` and release on an empty spot: a picker titled
**Link to zone** opens with every zone of every world. Type `Library` in
the filter and choose `w:Main/x+0002.y+0000.z+0000  Library`. A toast
confirms `Linked to w:Main/x+0002.y+0000.z+0000 (LOD)`. Right-click the
map to leave link mode.

### Check the link
The link appears as an arrow from `Long Gallery` with the target's ID
next to it (targets in another world or on another layer get a short
arrow with the ID). Under the map, the active zone's explicit links are
listed with a **Full**/**LOD** button that toggles the level and a
trash button that removes the link.

### Save
Press Ctrl+S.
:::

:::shot worlds-zones-link
The Zone Map on the Main world with the Entrance Hall active: an arrow from its cell labelled w:Outdoors/x+0000.y+0000.z+0000, and below the legend the link listed with an LOD button and a trash button
caption: An explicit link to a zone in another world, here from the Entrance Hall to the Meadow, drawn as an arrow with the target's ID and listed under the map.
:::

Edges between zones of one world are saved in the world file; edges that
cross worlds go to `links.klinks` in the project folder, with fully
qualified IDs:

```kdl
edge "w:Caves/x+0001.y+0000.z+0000" "w:Main/x+0002.y+0000.z+0000" level="lod"
```

An override inside `Caves.kworld` looks the same with short IDs:

```kdl
edge "x+0001.y+0000.z+0000" "x+0000.y+0000.z+0000" level="none"
```

A classic use: zone B lies under zone A but can only be seen or entered
from zone C, two cells away. Set A → B to None and add an explicit C → B
edge at Full.

## What the editor keeps loaded

When you make a zone active, the editor works out residency from the
graph:

1. the active zone, loaded in full and editable;
2. the targets of its Full edges, loaded in full (their entities are
   visible, locked);
3. the targets of its LOD edges, and every other zone of the world within
   6 cells of the active zone's anchor on each axis, shown as LOD
   footprints, except neighbours you cut off with a None edge;
4. any zone with unsaved edits, whatever its tier, until you save.

The Zone Map colours are exactly this list, for the zones of the world it
shows. Zones of other worlds that a link points at are resident too: with
`Long Gallery` active, the Library counts in the status bar's LOD figure.

## What the player loads

`klyto-player` streams zones with the same graph, around the player
instead of a chosen zone:

- The **active zone** is the zone whose core holds the player. It changes
  only once the player is 2 m past the core's boundary, so standing on a
  seam doesn't flicker. An empty cell is an implicit zone and costs nothing
  to make active.
- The active zone and the targets of its Full edges are instantiated:
  entities, physics bodies, meshes. Their `.kzone` files, cooked batches
  and the terrain of their columns are read on a separate I/O job queue.
- Targets of LOD edges and other zones within the view distance are drawn
  from baked HLODs only (no entities).
- The streamer looks ahead along the player's velocity (2 seconds by
  default) and prefetches zones on that path; zones near visible portals,
  and the partners of zones in a paired world, are prefetched too.
- Loads requested in one tick are applied in the next, never later: the
  main thread waits at the start of the next tick if the I/O isn't done.
  That keeps every run, and every replay, identical whatever the disk
  speed.

The project's `start` line names the zone a new game begins in, and the
player appears at the entity named `player_start` if the zone has one.

Edges are directed. The link you made goes from `Long Gallery` to the
Library: it shows the Library as LOD while `Long Gallery` is active, and
does nothing while the player stands in the Library. To have the Library
pull `Caves` in, make the Library active and add a link the other way.

### Streaming and HLOD settings

| Setting | Where | Default | What it changes |
| --- | --- | --- | --- |
| `cell-size` | `.kworld` | 128 64 128 | Cell size in metres, powers of two |
| `overlap` | `.kworld` | 16 | Default overlap margin, metres |
| `hlod-levels` | `.kworld` | 4 | Highest HLOD level: level *L* covers 2^L cells on each axis |
| `edge` | `.kworld`, `links.klinks` | spatial = Full | What loads with each zone |
| Distant zone detail (`render.hlod.distance`) | player settings | 1 | Multiplies the distance before coarser HLODs take over (0.25 to 4) |
| View distance (`render.view_distance`) | player settings | 2000 m | How far zones are drawn |

The runtime's streamer itself (look-ahead, view distance for the LOD
tier, byte budgets per tier, the 0.25 s cross-fade) uses the defaults in
`KlyStreamDesc` (`kly/stream.h`); a project can't change them yet. Game
code that knows where the player is heading can raise priorities with
streaming hints (`kly_stream_hint_point`, `kly_stream_hint_zone`,
`kly_stream_hint_path`), which never force a synchronous load.

## Try it in the player

```sh
zig-out/bin/klyto-player my-jac --headless --ticks 600
```

The player starts in the Entrance Hall and prints `600 ticks`. Nothing in
`Caves` loads, because nothing pulls it in yet: no edge from a zone the
player reaches, no portal. To make a world reachable, link a portal into
it ([Link worlds with a portal](worlds/portals)) or pair it for world
shifts ([Author a world shift](worlds/shifts)).

When you're done, delete `my-jac/`, or run `klyto-example-jac my-jac`
again to rewrite the files it generated (it leaves `worlds/Caves/` alone).

## Troubleshooting {#troubleshooting}

- `project.kproj:N: world needs a valid key ([A-Za-z][A-Za-z0-9_-]*, at most 32)`: The key has a space or starts with a digit. Keys are identifiers; display names (`name=`) can be anything.
- `.../worlds/Caves/Caves.kworld:0: cannot read file`: A world listed in `project.kproj` must have its file at `worlds/<key>/<key>.kworld`, with the same spelling.
- `world key must be "Caves"`: The `world` node in the file names another key than its folder.
- `cell-size needs three powers of two (metres)`: Each of the three sizes must be a power of two (1, 2, 4 … 1024 …).
- `overlap is more than half the smallest cell side`: With 32 × 16 × 32 cells, the overlap can be at most 8 m.
- `zone x+0001.y+0000.z+0000: cells must be in range, unowned and face-connected`: Two zones claim the same cell, or a zone's cells don't touch face to face.
- `edge "…" -> "…": both zones must exist and differ`: An `edge` names a zone that isn't in the world file (or in another world, for `links.klinks`), or both ends are the same zone.
- `paired worlds Main and Spirit must share a cell size`: Worlds paired for shifts must have the same `cell-size`.
- `Tiles are edited in the active zone only`: A Build tool reached outside the active zone. Make the other zone active (double-click it on the Zone Map) first.
- Your edits to `project.kproj` or a `.kworld` disappeared: the editor rewrites those files when it saves. Close the project before editing them by hand.

## Next

- [Sculpt and paint terrain](worlds/terrain): terrain tiles stream with
  the zones of their column.
- [Build rooms with the tile tools](worlds/rooms): fill a zone with walls,
  floors and doors.
- [Write a zone generator](worlds/generators): zones whose content is
  made by code on first load.
- [Link worlds with a portal](worlds/portals): portal edges in the graph.
- [File formats](reference/formats): every node of `.kproj`, `.kworld`,
  `.kzone` and `.klinks`.
- [Known issues](reference/known-issues).
