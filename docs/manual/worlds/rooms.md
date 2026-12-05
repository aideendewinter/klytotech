---
title: Build rooms with the tile tools
summary: Drag out rooms with the Build panel and let the solver place walls, floors and doors; override tiles by hand, pin and reroll; and learn the .ktiles format the solver reads.
time: 40 minutes
needs: The example project (examples/jac), built; the Zone Map from Make a world of zones
---

Buildings, walls and interiors in Klytotech are made of **tiles** on a 3D
grid that runs through the whole world. You describe what you want, a
room here, a wall along there, and a **wave function collapse** (WFC)
solver picks the tiles from a **tileset**: walls where rooms meet the
outside, corners where walls turn, a door wherever two rooms share a wall.
When the solver's choice isn't what you want, you place tiles yourself,
even against the rules, and the solver works around them.

In this guide you build two connected rooms in an empty cell of the
example's `Main` world, look at what the solver chose, override a tile,
pin one, reroll a region, and then read the tileset that drove it all,
`tilesets/interior.ktiles`. The last sections cover the solver and the
files.

:::shot editor
The editor in the Entrance Hall: viewport, outliner, inspector with the greeter selected, the Zone Map and the Build panel
caption: The Build panel (bottom) on the example's Entrance Hall.
:::

## The grid and the tileset

- The **grid unit** is set by the tileset: `interior.ktiles` uses
  2 × 4 × 2 m (X × Y × Z). It must divide the world's cell size on every
  axis; the `Main` world's 32 × 16 × 32 m cells hold 16 × 4 × 16 tiles.
- Tile coordinates are global: the grid is continuous across zones, and
  each tile is saved in the zone that owns the cell it sits in.
- Every cell has four **layers**, solved in order: Structure, Opening,
  Trim and Decor. Tiles on different layers share a cell, which is how a
  door (Opening) stands in a wall with a door hole (Structure).
- Every placed tile has an **authoring state**: *auto* (the solver's
  choice, which it may change), *pinned* (the solver's choice, locked) or
  *manual* (yours, possibly against the rules). The solver never changes
  pinned or manual tiles.
- Solves are **stored, not recomputed**. A zone file keeps the final tiles
  with their states, loading a zone never runs the solver, and an edit
  re-solves only the tiles it made incompatible.

## Open the Build panel

:::steps
### Open the example on a copy
Generate a scratch copy of the example and open it:

```sh
zig-out/bin/klyto-example-jac my-jac
zig-out/bin/klyto-editor --project my-jac
```

The editor opens in the Entrance Hall.

### Make an empty cell active
Open **View > Zone Map**. The Entrance Hall's cell is outlined. Double-click
the cell two below it on the map (Z = 2). The breadcrumb reads
`… › Main › Empty cell (x+0000.y+0000.z+0002)`. You build here, away from
the example's rooms: no existing zone is a neighbour of this cell, so none
of them is loaded in full while you work (see the warning below).

### Open the Build panel
Choose **View > Build**. Along its top: the **Tileset** combo, showing
`interior`; the **Auto** and **Manual** mode switch; a row of tool buttons
(hover one for its name: **Select (no tool)**, **Paint**, **Erase**,
**Room**, **Line**, **Place**, **Remove**, **Eyedrop**, **Pin**,
**Reroll**); the **Level** field (the tile row the tools work on, `y 0`);
and **Room height**. Below, on the left, the tile palette grouped by
layer; on the right, the tile settings and the solve status.

### Set the room height to one tile
Set **Room height** to `1`. The example's kit is made for one-storey
rooms: its floor tile carries the ceiling and its walls carry the
skirting and cornice, so one 4 m tile row is a whole storey.
:::

:::note
**The Build panel uses one tileset per project.** It loads the first
`.ktiles` file of `tilesets/` in name order (`interior.ktiles` in the
example), or a small built-in interior kit if the project has none, and the
**Tileset** combo has no other choice yet. The runtime uses the tileset the
world names (`tileset "interior"` in `Main.kworld`). See
[Known issues](reference/known-issues).
:::

## Build two rooms

:::steps
### Pick the Room tool
Press the **Room** button. Move the mouse over the viewport: the tile
cell under the cursor, on the plane of **Level**, is outlined in the
accent colour.

### Drag out the first room
Press the left mouse button in the new cell, drag about eight tiles along
X and eight along Z, and release. While you drag, the box is outlined
cell by cell. On release, the solver fills it: walls round the edge,
corners where they turn, windows in some outer walls, floors (with their
ceilings) inside, and a ring of empty "outside" tiles round it all. A
toast says `Created zone on first edit`: the empty cell became the zone
`x+0000.y+0000.z+0002`.

The box you drag includes the walls, so a room needs at least 3 × 1 × 3
tiles. Both corners of the drag must lie in the active zone, or the
editor refuses with `Tiles are edited in the active zone only`.

### Drag out a second room that overlaps it
Drag a second, smaller box that shares one wall with the first: start it
on the first room's wall line. The rooms share that wall, and the solver
turns one wall tile in it into a wall with a door hole, with a door in it
on the Opening layer, so every room can be reached from the first one.

### Read the solve status
The status area on the right of the panel shows:
- **Tiles**: how many tiles the active zone's grid holds, with how many
  are auto, pinned and manual;
- **Dirty cells**: changes queued for the next solve (0 in Auto mode);
- **Last re-solve**: how many cells the last edit re-solved and how long
  it took;
- **Seed**: the seed of the last solve;
- **Conflicts**: rule violations around the last edit, with how many were
  caused by your overrides;
- **Failed cells**: cells the solver had to leave empty.

### Undo and redo
Press Ctrl+Z: the second room disappears, with its door, and the wall it
shared is a plain wall again. Ctrl+Y brings it back. Each tool use is one
undo step, labelled `Build: Room` and so on.
:::

:::shot worlds-rooms-two-rooms
The viewport inside the first of two new rooms in Main's cell x+0000.y+0000.z+0002, solved into walls, windows, floor and ceiling, the far wall shared with the second room and holding a door, with the Build panel's Room tool selected and its solve status showing the tile counts
caption: Two rooms dragged out with the Room tool; the solver added the door.
:::

### What just happened

The Room tool doesn't place tiles: it records **intent**. The room's outer
ring of cells is marked as wall, the bottom row as floor (the kit's floor
tile includes its ceiling), the ring outside as "outside", and doorways
are chosen in shared walls until every room is reachable. The tileset's
**tags** (`wall`, `doorway`, `floor`, `ceiling`, `air`, `outside`)
connect the two: a cell marked "wall" may only hold tiles tagged `wall`.
Then the solver runs on the cells whose intent changed, choosing among
the allowed tiles by their weights and their **sockets**, the labels on
each face that say what may touch what. Nothing outside those cells
changes.

## The other intent tools

**Paint** and **Erase** fill or empty the cells of the box you drag, on
the dual grid: each tile cell has eight paint corners, and the tiles'
`corners` rules pick the shell piece (a corner, an edge, a roof) for
each pattern of filled corners. A tileset without `corners` rules, like
`interior.ktiles`, gives painted cells no shape to follow: the solver then
fills them with anything their sockets allow. Paint is meant for
tilesets made for it; the example's interior is built with Room.

**Line** lays a line of tiles from where you press to where you release,
at **Level**: a wall, a fence, a path. It uses each tile's `connects`
mask (which of the eight horizontal neighbours a line piece joins) to
pick straight, corner and junction pieces, and diagonal and curved pieces
when the tileset has them; otherwise the line becomes a four-connected
staircase.

## Place tiles by hand

:::steps
### Pick a tile from the palette
In the palette on the left, under **Structure**, click `wall_window`. The
tool switches to **Place** (picking a tile does that when no tool or
Remove was active). On the right, set **Rotation** (`0`, `90`, `180`,
`270`) and **Mirror** for the variant you want.

### Place it over a solved wall
Click a plain wall tile of the first room. It becomes a window wall, drawn
with a purple outline: a *manual* tile. In Auto mode the solver then
checks the tile's neighbours: auto tiles that now break a rule are
re-solved, with everything else fixed. **Last re-solve** shows how many
cells that touched, often none.

### Override against the rules
Click `floor` in the palette and place it in the middle of a wall. A floor
has the wrong sockets for a wall line. The tile stays: a manual tile is
never undone by the solver. Neighbours that can't be made to fit keep
their tiles, and the broken rule is reported: **Conflicts** counts it
`from overrides`, and the cells are outlined in the override colour.
Conflicts the solver caused itself are outlined in red, and failed cells
too.

### Remove and eyedrop
**Remove** clears the tile under the cursor on the current layer (the
layer of the last tile you picked), whatever its state. **Eyedrop**
reads a tile: the palette selection, rotation and mirror follow it, and a
toast names it and its state, for example `Picked wall_corner (auto)`.
:::

:::shot worlds-rooms-override
The first room with a floor tile placed by hand in its wall, leaving a gap: the manual tile and the neighbouring cells it conflicts with outlined in the override colour, purple, and the Build panel's status showing Conflicts 4 (4 from overrides)
caption: A manual override that breaks the rules is kept and reported.
:::

### Manual mode

Switch the mode to **Manual** (tooltip: `Manual mode never runs the
solver`). Every tool still works, but nothing is solved: placements stay
exactly as you put them, and intent edits (Room, Line, Paint) wait in
**Dirty cells**, outlined in the warning colour in the viewport. Press
**Solve queued changes** to solve them once and stay in Manual mode, or
switch back to **Auto**, where the next edit solves them.

:::warn
**Solve queued changes isn't an undo step.** The tiles it solves are not
recorded on the undo stack; undoing afterwards only undoes the edits
before it. Switch back to Auto and make an edit if you want the solve
undoable.
:::

## Pin and reroll

:::steps
### Pin a tile you like
Press **Pin** and click a solved window wall. Its outline turns blue: the
tile is *pinned*, and later solves treat it as fixed. The editor has no
Unpin tool yet; undo the pin, or use `kly_tile_unpin` from code
(`kly/tilebuild.h`).

### Reroll a region
Press **Reroll** and drag a box over part of the first room. The auto
tiles of every cell in the box that has intent are solved again with a
new seed: windows move, plain walls swap. Pinned and manual tiles stay.
**Seed** shows the new seed. Each Reroll is one undo step, and the same
seed always gives the same tiles.
:::

### Save

Press Ctrl+S. The zone's tiles are written into a `tiles` section of its
file, `worlds/Main/zones/x+0000.y+0000.z+0002.kzone`:

```kdl
section "tiles" {
    tiles tileset="interior" version=1 {
        layer "structure" {
            row x=1 y=0 z=33 "outside*10"
            row x=1 y=0 z=34 "outside" "wall_corner" "wall*6" "wall_corner@3" "outside"
            row x=1 y=0 z=35 "outside" "wall@1" "floor*6" "wall_window@1+" "outside"
        }
        layer "opening" {
            row x=9 y=0 z=37 "door@1"
        }
    }
}
```

A row runs along +X from its `x`, `y`, `z`. Each entry is a tile name with
suffixes: `@r` a rotation of r quarter turns, `m` mirrored, `!` pinned,
`+` manual, `*n` repeated n times, and `-` an empty cell. Tiles are stored
by name, so reordering a tileset never breaks a zone. Your rows will
differ: this excerpt only shows the shape. The example's own Entrance Hall
(`worlds/Main/zones/x+0000.y+0000.z+0000.kzone`) has the same kind of
section.

:::warn
**Saving rewrites every zone loaded in full.** The editor doesn't load the
project's game modules, so zone components they define (the example's
`JacGreeter`, `JacDoor` and `JacDeathZone`) are skipped with
`skipping unknown component` when a zone loads, and Ctrl+S writes the
active zone and its Full neighbours back without them. Build away from
zones that hold such components (as this guide does), or work on a copy.
See [Known issues](reference/known-issues).
:::

:::warn
**The editor saves tiles, not intent.** The engine can store the intent
behind a solve with the tiles (painted voxels, rooms, lines, the seed and
queued work: `kly_tile_build_section_write_kdl` in `kly/tilebuild.h`), so
that later edits build on it exactly as before. The Build panel doesn't
use it yet: after you reopen a project, the tiles are all there, but
Reroll and the Room tool no longer know the rooms you dragged (Reroll
only re-solves cells with intent). See
[Known issues](reference/known-issues).
:::

## In the game

The runtime reads the same `tiles` sections, never re-solves them, and
builds what it needs from the stored tiles:

- each tile's mesh, placed on its cell's floor, centred in X and Z, turned
  and mirrored like the tile, and drawn instanced with the zone;
- static colliders from the tiles' meshes, one triangle-mesh body per 8 × 8
  columns of a zone. Opening-layer tiles (doors, windows) get none: they
  are gameplay's to open. Mesh parts marked `"kly_detail": true` in their
  glTF extras (skirting, casings, beams) are drawn but left out of
  collision.

Play the copy to walk through your rooms. In the editor press Play, or:

```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player my-jac --modules
```

## The tileset file {#ktiles}

Tilesets are text files in the project's `tilesets/` folder. This is the
start of the example's `interior.ktiles`:

```kdl
tileset "interior" version=1 {
    grid 2.0 4.0 2.0
    tags "wall" "doorway" "floor" "ceiling" "air" "outside"
    socket "W"
    socket "S"
    socket "F"
    socket "A"
    socket "C"
    socket "O"
    socket "open" any=#true
    socket "v" vertical=#true
    compat "S" "F"
    compat "S" "A"
    compat "S" "C"
    compat "S" "O"
    tile "wall" layer="structure" mesh="kit/wall.gltf" weight=10 rotations=2 {
        faces px="W" nx="W" py="v" ny="v" pz="S" nz="S"
        tags "wall"
        connects "px" "nx"
    }
    tile "wall_window" layer="structure" mesh="kit/wall_window.gltf" weight=3 rotations=2 {
        faces px="W" nx="W" py="v" ny="v" pz="S" nz="S"
        tags "wall"
        connects "px" "nx"
        exterior-only
    }
```

and its last tiles, the empty markers and the door:

```kdl
    tile "air" layer="structure" weight=10 {
        faces px="A" nx="A" py="v" ny="v" pz="A" nz="A"
        tags "air"
        empty
    }
    tile "door" layer="opening" mesh="kit/door.gltf" weight=10 rotations=2 {
        faces px="open" nx="open" py="v" ny="v" pz="open" nz="open"
        on "structure" "wall_door" align=#true
    }
}
```

Read it like this. A straight wall runs along X: its ends (`px`, `nx`)
carry the wall socket `W`, its sides (`pz`, `nz`) the side socket `S`,
which `compat` lets touch floors (`F`), air, ceilings and the outside. A
window wall is the same piece with a lower weight (3 against 10), so the
solver picks it less often, and only on the outside (`exterior-only`). The
door's sockets are `open`, which matches anything, and `on` lets it stand
only in a cell whose Structure tile is a `wall_door` turned the same way.

### Nodes and properties

| Node | Meaning |
| --- | --- |
| `tileset "name" version=N` | The tileset; worlds and zone sections refer to it by name. |
| `grid X Y Z` | Grid unit in metres. Must divide the world's cell size on every axis, at most 1024 tiles per cell. |
| `tags "a" "b" …` | Names of the tags tiles may carry (at most 32). The Room tool uses `wall`, `doorway`, `floor`, `ceiling`, `air` and `outside`. |
| `socket "name"` | A face label. Properties: `vertical=#true` for top and bottom faces; `symmetry=` `"symmetric"` or `"asymmetric"` (side sockets), `"all"`, `"rot2"`, `"mirror"`, `"axis"` or `"none"` (vertical sockets); `self=#false` if it doesn't match itself; `any=#true` to match every socket on its axis. |
| `compat "a" "b"` | Two different sockets that may touch. |
| `tile "name"` | A tile. Properties: `layer=` (`"structure"`, `"opening"`, `"trim"`, `"decor"`), `mesh=` (a model under `assets/`, none for an empty tile), `material=` (a `.kmat` drawn on the whole mesh), `weight=` (per variant; 0 = never chosen unless forced), `rotations=` (1, 2 or 4 quarter turns about Y), `mirror=#true` (add mirrored variants). |

Inside a `tile`:

| Child | Meaning |
| --- | --- |
| `faces` | Sockets per face: `px nx py ny pz nz`, or `sides=` for all four side faces and `top=` / `bottom=`. An asymmetric side profile `edge` matches its mirror image `edge'`; a vertical socket may name an orientation, `"beam@1"`. |
| `tags "a" …` | The tile's tags, which intent filters on. |
| `corners "1111/0000"` | Corner rule for Paint: the bottom four corners, then the top four; or `"any"`. |
| `connects "px" "nx" …` | Line neighbours this piece joins: `px`, `pxnz`, `nz`, `nxnz`, `nx`, `nxpz`, `pz`, `pxpz`. |
| `grounded` | Needs a tile (or the ground) below it. |
| `exterior-only` | Only in cells the intent marks as exterior. |
| `empty` | Air: never supports a grounded tile. |
| `height min=0 max=3` | Allowed rows, relative to the build's ground row. |
| `max-count N` | At most N per solve region. |
| `needs "tile" … faces="horizontal"` | Must touch one of these tiles through one of these faces (`"all"`, `"horizontal"`, `"vertical"`, or face names). |
| `on "layer" "tile" … align=#true` | Only in a cell whose tile on that lower layer is one of these (with the same rotation when `align`). |
| `not-on "layer" "tile" …` | Never on these. |

Each layer holds at most 256 variants (a tile with `rotations=4
mirror=#true` makes eight). Unknown nodes and properties are errors, with
their line.

### Kit meshes

A tile's mesh is placed on its cell's floor, centred in X and Z. A wall
standing in the middle of its 2 m cell leaves a metre to each side, so the
example's floor and ceiling tiles reach past their own cell, under and over
the walls next to them, and map their UVs from cell-local positions, so
overlapping neighbours draw the same texels. Model your kit the same way.

## The solver

The solver behind every tool lives in `kly/wfc.h`, and the tools in
`kly/tilebuild.h`, so a game or a tool of your own uses the same code as
the editor:

- **Deterministic.** The same tileset, seed and inputs give the same tiles
  on every platform and thread count: choices use integer weights and the
  engine's own random generator, never floats or timing.
- **Lowest entropy first.** It collapses the cell with the fewest
  candidates, propagates the constraint to its neighbours, and repeats.
  Domains are bitsets of up to 256 variants per layer.
- **Contradictions.** Bounded backtracking (256 steps by default), then
  local restarts over a growing radius (six by default); a cell that still
  has no tile is left empty and reported as failed.
- **Incremental.** An edit re-solves the cells whose intent changed, then
  checks their dependents (the six face neighbours on the same layer and
  the higher layers of the same cell). Only auto tiles that now break a
  rule are re-solved, together, with everything else fixed. When that hits
  a contradiction the region grows a ring of auto cells at a time (up to
  four rings), and tiles a re-solve changes are checked the same way (up to
  eight rounds). Neighbours that still can't be satisfied keep their old
  tiles and are reported as conflicts.

Zone generators (see [Write a zone generator](worlds/generators)) use the
same solver at runtime; the seams between zones are solved first, from
seeds of the zones on both sides, so a zone's tiles don't depend on which
neighbour was generated first.

### Check a tileset

`kly_tileset_bench` (`kly/wfc.h`) solves random volumes with many seeds
and reports the contradiction rate, tiles that were never placed and
sockets with no partner; `kly_tileset_unmatched_sockets` does the last
without solving. `kly_tileset_learn` infers sockets for one layer from a
hand-built sample. The editor has no tileset editor or test bench panel
yet: these are C functions you call from a tool or a test.

## Troubleshooting

- `Tiles are edited in the active zone only`: the cell you clicked, or a
  corner of the box you dragged, is in another zone. Make that zone active
  first, or keep the drag inside the active zone.
- `editor: tileset tilesets/interior.ktiles: …` in the console, and the
  palette shows tiles you didn't write: the tileset didn't parse, so the
  Build panel fell back to the built-in interior kit. The message says
  what is wrong, for example `tile "wall": unknown property 'colour'`.
- `world Main: tileset "interior" (.ktiles) does not fit its cells: grid unit 3 does not divide cell size 32 on x; tiles are not loaded`
  (from the runtime): the grid unit must divide the world's cell size.
- `world Main: unknown tileset "interiors"` (from the runtime): the
  world's `tileset` node names a tileset that isn't in `tilesets/`.
- `world Main: zone tiles use tileset "interior", not the world's`: a zone
  was built with another tileset than the one its world names.
- Rooms come out with a closed storey under the top: **Room height** is
  more than 1 with a one-storey kit. Set it to `1`.
- Paint fills cells with odd pieces: the tileset has no `corners` rules.
  Use Room or Line, or add corner rules to the tileset.
- **Failed cells** is not 0: the solver found no tile for some cells, often
  because a manual tile or the cells around the box leave no compatible
  choice. They are outlined in red; Reroll the region, or place tiles there
  by hand.

## Next

- [Write a zone generator](worlds/generators): fill zones with the same
  solver at runtime.
- [Make a world of zones](worlds/zones): zones, the active zone and the
  Zone Map.
- [2. Rooms from a tileset](walkthrough/rooms): the walkthrough's version
  of this, step by step in the example.
- [Import from Blender](look/blender): models for a kit, with
  `kly_detail` and portal faces.
- [File formats](reference/formats).
- [Known issues](reference/known-issues).
