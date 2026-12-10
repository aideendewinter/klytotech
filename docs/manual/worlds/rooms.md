---
title: Build rooms with the tile tools
summary: Drag out rooms in the Build panel and let the editor place walls, floors and doors; override tiles by hand, pin and reroll; and edit the tileset.
time: 30 minutes
needs: The example project open in the editor; Make a world of zones
---

Buildings and interiors in Klytotech are made of **tiles** on a grid that
runs through the whole world. You say what you want (a room here, a wall
along there) and the editor picks the tiles from a **tileset**: walls
where a room meets the outside, corners where walls turn, a door where
two rooms share a wall. When its choice isn't what you want, you place
tiles yourself, even against the rules, and it works around them.

If you know Unity's Tilemap or Godot's GridMap, this is the same idea in
3D, with the editor choosing which tile fits where (a "wave function
collapse" solver, like the auto-tiling in many level editors).

In this guide you build two connected rooms in an empty cell of the
example's house, override a tile, pin one, reroll a few, and look at the
tileset that drove it all.

:::shot editor
The editor in the Entrance Hall: viewport, outliner, inspector with the greeter selected, the Zone Map and the Build panel
caption: The Build panel (bottom) on the example's Entrance Hall.
:::

## Tiles in a nutshell

- The tileset sets the grid: the example's `interior` tileset uses tiles
  2 m wide, 4 m tall and 2 m deep. A 32 × 16 × 32 m cell holds 16 × 4 × 16
  tiles.
- Each grid cell has four **layers**: **Structure** (walls, floors),
  **Opening** (doors, windows), **Trim** and **Decor**. A door (Opening)
  stands in a wall with a door hole (Structure) in the same cell.
- Every placed tile is *auto* (the editor's choice, which it may change),
  *pinned* (its choice, locked) or *manual* (yours). The editor never
  changes pinned or manual tiles.
- Tiles are saved with the zone. Loading never re-picks them, and an edit
  only re-picks the tiles it made wrong, so your rooms stay as you left
  them.

## Open the Build panel

:::steps
### Go to an empty cell
On the **Zone Map**, with the Entrance Hall active, double-click the cell
two below it (Z = 2). The breadcrumb ends in `Empty cell
(x+0000.y+0000.z+0002)`.

### Open the Build panel
Choose **View > Build**. Along its top: the **Tileset** combo (the
world's tileset, `interior`) with a pen button that opens it in the
**Tileset** panel; **Auto** and **Manual**; the tools (hover for names:
**Select (no tool)**, **Paint**, **Erase**, **Room**, **Line**, **Place**,
**Remove**, **Eyedrop**, **Pin**, **Unpin**, **Reroll**); **Level** (the tile row the
tools work on) and **Room height**. Below: the tile palette on the left,
the solve status on the right.

### Set the room height
Set **Room height** to `1`: in the example's kit one 4 m row of tiles is
a whole storey, floor to ceiling. A taller room (2 or more) gets an open
floor, walls with the skirting on the lowest storey and the cornice on
the top one, and its ceiling at the top.
:::

## Build two rooms

:::steps
### Pick Room
Click **Room**. Over the viewport, the tile cell under the mouse is
outlined on the **Level** plane.

### Drag out the first room
Drag about eight tiles along X and eight along Z, and let go. The room
fills in: walls round the edge, corners, windows in some outer walls, a
floor with its ceiling inside. A toast says *Created zone on first edit*:
the empty cell became a zone.

The box includes the walls, so a room needs at least 3 × 3 tiles. A room
may cross into the next cell: every zone it reaches is created or loaded,
and rooms in different zones share their walls.

### Drag out a second room next to it
Start a smaller box on the first room's wall line. The rooms share that
wall, and a door appears in it, so every room can be reached.

### Read the status
On the right of the panel:
- **Tiles**: how many, and how many are auto, pinned and manual.
- **Rooms**: how many rooms the build holds.
- **Last re-solve**: how many cells the last edit changed, and how long it
  took.
- **Conflicts**: rules broken around the last edit, and how many of them
  your own tiles caused.
- **Failed cells**: cells the editor had to leave empty.

### Undo and redo
Press **Ctrl+Z**: the second room goes, door and all. **Ctrl+Y** brings it
back. Each tool use is one undo step.
:::

:::shot worlds-rooms-two-rooms
The viewport inside the first of two new rooms in Main's cell x+0000.y+0000.z+0002, filled with walls, windows, floor and ceiling, the far wall shared with the second room and holding a door, with the Build panel's Room tool selected and its status showing the tile counts
caption: Two rooms dragged out with the Room tool; the door was added for you.
:::

The Room tool doesn't place tiles itself: it says what each cell should
be (wall, floor, doorway, outside), and the tileset's **tags** say which
tiles may go there. That intent is saved with the zone too, so Reroll and
later rooms keep working after you reopen the project.

## Paint and Line

- **Paint** and **Erase** fill or empty the box you drag, for tilesets
  made for painting shapes (rooftops, rock shells, hedges): each tile says
  which pattern of filled corners it fits. The example's interior kit
  isn't one of those; use Room with it.
- **Line** lays tiles from where you press to where you let go: a wall, a
  fence, a path. Straight, corner and junction pieces are picked to fit.

## Place tiles by hand

:::steps
### Pick a tile
In the palette, under **Structure**, click `wall_window`. The tool
switches to **Place**. Set **Rotation** and **Mirror** on the right.

### Place it over a wall
Click a plain wall tile of the first room. It becomes a window wall with a
purple outline: a manual tile. Neighbours that no longer fit are re-picked
around it.

### Break a rule on purpose
Click `floor` and place it in the middle of a wall. A floor doesn't fit
there, but it stays: your tiles are never undone. What can't fit is
reported under **Conflicts**, and outlined in the viewport.

### Remove and eyedrop
**Remove** clears the tile under the mouse on the current layer, the one
the panel's **Layer** shows (picking a tile in the palette sets it to
that tile's layer).
**Eyedrop** picks a placed tile up: the palette, rotation and mirror
follow it, and a toast names it (*Picked wall_corner (auto)*).
:::

:::shot worlds-rooms-override
The first room with a floor tile placed by hand in its wall, leaving a gap: the manual tile and the neighbouring cells it conflicts with outlined, and the Build panel's status counting the conflicts from overrides
caption: A tile placed against the rules is kept, and the conflict reported.
:::

### Manual mode

Switch to **Manual** (*Manual mode never runs the solver*) to place tiles
exactly with no automatic changes at all. Room, Line and Paint still
record what you want, waiting as **Dirty cells** (outlined in the
viewport). Press **Solve queued changes** to fill them in once (one undo
step, which puts the queue back), or switch back to **Auto**.

## Pin and reroll

:::steps
### Pin a tile you like
Click **Pin**, then a window wall the editor chose. Its outline turns
blue: it is locked, and later changes leave it alone. **Unpin** unlocks
a tile the same way.

### Reroll part of a room
Click **Reroll** and drag a box over part of the first room. Its auto
tiles are picked again with a new seed: windows move, plain walls swap.
Pinned and manual tiles stay. Reroll as often as you like; each is one
undo step.
:::

Picks are repeatable: the world's seed (**World seed** in the status,
set in **World Settings**) and your edits always give the same tiles, on
every machine.

Save with **Ctrl+S**. Press **Play** to walk through your rooms: tiles get
their meshes and collision in the game, and doors and windows are left
open to gameplay.

## The tileset

**View > Tileset** (or the pen next to the Build panel's tileset) edits
the open tileset. Changes apply live to every world using it, one undo
step per change; **Save** writes the file.

- **New** makes a tileset in the project: **Empty**, or a copy of the
  built-in **Interior kit** (walls, corners, windows, doors, floors and
  the Room tool's tags) to start from. **Import...** copies a tileset file
  in.
- The **Tiles** tab lists the tiles. For each: **Name**, **Layer**,
  **Mesh**, **Material**, **Weight** (how often it is picked), **Rotations**
  and **Mirror**; **Faces** (what each side may touch); **Tags and rules**
  (what the tile is for, whether it must stand on the ground, how many
  there may be, which layer it sits on); and **Spawn**, an object the tile
  brings with it (a door's collider and door script, a lamp's light).
- The **Sockets** tab names the labels tile faces carry, and which
  different labels may touch.
- The **Grid and tags** tab sets the tile size and the tags the Room tool
  asks for: `wall`, `doorway`, `floor`, `ceiling`, `air` and `outside`.

Each world picks its tileset in **World Settings** (or the Build panel's
**Tileset** combo). Switching keeps the tiles the new tileset also has,
by name, and keeps the others aside, so switching back brings them back.

The tileset file format and how tiles are chosen are in
[File formats](reference/formats).

## Troubleshooting

| You see | What to do |
| --- | --- |
| *A tool use reaches at most 64 cells of the world* | Drag a smaller box. |
| *Tiles can't be edited in the cell (...)* | That cell can't hold tiles (outside the world's range). |
| **Failed cells** above 0 | The tileset has no tile that fits there. Reroll the area, place a tile by hand, or add a tile that fits to the tileset. |
| The tileset panel refuses a change with a message | The change would make the tileset invalid; the message says why. |

See the reference: [Build and Tileset](editor/build) lists every control.

## Next

- [Make a world of zones](worlds/zones): the zones your rooms are saved in.
- [2. Rooms from a tileset](walkthrough/rooms): how the example's house was built.
- [Link worlds with a portal](worlds/portals): a doorway into another world.
