---
title: 2. Rooms from a tileset
summary: Bring in the interior kit and its tileset, paint the Entrance Hall with the Build panel's Room tool, add the Gallery, the passage and the Library with doors between them, give the rooms a floor to stand on, furnish them and light them with pendant lamps.
time: 60 minutes
needs: Chapter 1
---

In this chapter you build the inside of the Main world: four one-storey
rooms, joined by doors, with furniture and warm lamps. You paint the
Entrance Hall yourself with the **Build** panel's **Room** tool; the solver
picks every wall, corner, window, floor and door tile from the rules in a
tileset. The other three rooms reach across zone borders, which the Build
tools can't do yet, so you take their tiles from the example.

This is steps 4 to 7 of the user story: import the kit, define a tileset,
paint rooms on the 3D grid, save.

:::shot walkthrough-rooms-hall-top
The Entrance Hall in the editor, seen from a high corner under its ceiling: the solved walls with their windows, the floor tiles and the ceiling, the zone's outline around them; the Build panel below with the Room tool selected
caption: The Entrance Hall after one drag of the Room tool.
:::

## Bring in the kit

The rooms are made of an architecture kit: one glTF mesh per tile (walls,
a wall with a window, corners, T and cross pieces, a wall end, a pillar, a
wall with a door hole, a door, a floor that carries its ceiling, a
ceiling) plus a few furnishings. The example's generator models and paints
them (`examples/jac/gen_jac.c`), so you copy them rather than make them. In
your own game this is where you would export your kit from Blender (see
[Import from Blender](look/blender)).

:::steps
### Copy the kit and the tilesets
With the editor closed:

```sh
cd ~/projects/jac
cp -r ../../path/to/klytotech/examples/jac/assets/kit assets/
cp ../../path/to/klytotech/examples/jac/tilesets/*.ktiles tilesets/
```

(Use the path of your engine checkout.) This copies every `.gltf` with its
`.kmeta` sidecar, the `textures/` the kit paints, and two tilesets:
`interior.ktiles`, which the rooms use, and `terrain.ktiles`, which the
Outdoors world names in chapter 3.

### Name the world's tileset and give it a sky
Add these nodes to `worlds/Main/Main.kworld`, after `hlod-levels 4`:

```kdl
tileset "interior"
environment {
    exposure 1.25
    sky time_of_day=16.0 sun_azimuth=20.0 sun_elevation=55.0 turbidity=2.8 sun_intensity=1.0 ambient=0.7 {
        sun_direction 0.35 1.0 0.55
        sun_tint 1.0 1.0 1.0
        zenith 1.0 1.0 1.0
        horizon 1.0 1.0 1.0
        ground 0.22 0.2 0.17
        clouds coverage=0.32 scale=0.75 speed=6.0 direction=30.0
    }
    grade preset="neutral" saturation=1.06 contrast=0.9 temperature=0.12 tint=0.02 lut_strength=1.0 {
        lift 0.012 0.01 0.016
        gamma 1.0 1.0 1.0
        gain 1.0 0.99 0.97
    }
}
```

`tileset` tells the runtime which `.ktiles` the world's tiles come from.
`environment` is the world's lighting: an afternoon sun (16:00, 55 degrees
up), drifting clouds, and the painterly colour grade; the windows of your
rooms let this sun in. [Sky, time of day and grading](look/sky) explains
every field.

### Open the project
```sh
zig-out/bin/klyto-editor --project ~/projects/jac
```

Open the **Assets** panel (**View > Assets**) and go into `kit`: you should
see a tile per mesh with a thumbnail once each has cooked.
:::

### The tileset

Open `tilesets/interior.ktiles`. A tileset sets the size of one tile and
the rules for which tiles may sit next to which:

```kdl
tileset "interior" version=1 {
    grid 2.0 4.0 2.0
    tags "wall" "doorway" "floor" "ceiling" "air" "outside"
    socket "W"
    socket "S"
    ...
    tile "wall" layer="structure" mesh="kit/wall.gltf" weight=10 rotations=2 {
        faces px="W" nx="W" py="v" ny="v" pz="S" nz="S"
        tags "wall"
        connects "px" "nx"
    }
    tile "wall_window" layer="structure" mesh="kit/wall_window.gltf" weight=3 rotations=2 {
        ...
        exterior-only
    }
    ...
    tile "wall_door" layer="structure" mesh="kit/wall_door.gltf" weight=10 rotations=2 {
        faces px="W" nx="W" py="v" ny="v" pz="S" nz="S"
        tags "doorway"
        connects "px" "nx"
    }
    tile "floor" layer="structure" mesh="kit/floor.gltf" weight=10 {
        faces px="F" nx="F" py="v" ny="v" pz="F" nz="F"
        tags "floor"
    }
    ...
    tile "door" layer="opening" mesh="kit/door.gltf" weight=10 rotations=2 {
        faces px="open" nx="open" py="v" ny="v" pz="open" nz="open"
        on "structure" "wall_door" align=#true
    }
}
```

- `grid 2.0 4.0 2.0`: a tile is 2 m wide and deep and 4 m tall (one
  storey). A Main cell of 32 by 16 by 32 m holds 16 by 4 by 16 tiles.
- Each tile names the **socket** on each of its six faces (`px` is +X,
  `nz` is -Z and so on). Two tiles may touch only where their sockets are
  compatible; `rotations=2` lets the solver turn a tile.
- **Tags** say what a tile is for. The Room tool asks for cells tagged
  `wall`, `doorway`, `floor`, `air` or `outside` and the solver finds tiles
  with those tags that fit their neighbours; `weight` makes some likelier
  (three plain walls to one window), and `exterior-only` keeps windows on
  outside walls.
- **Layers** let two tiles share a cell: the `door` lives on the `opening`
  layer and may only sit `on` a `wall_door` of the `structure` layer.

[Build rooms with the tile tools](worlds/rooms) covers the format in full.

## Paint the Entrance Hall

:::steps
### Open the Build panel
Open **View > Build**. The panel's first row shows **Tileset** set to
`interior`, the **Auto** and **Manual** mode buttons, and the tool buttons.
Leave the mode on **Auto**: every edit re-solves what it changed.

### Set one storey
Set **Level** to `y 0` and **Room height** to `1`. Room height counts
tiles, and the kit is made for one-storey rooms: its floor tile carries the
ceiling, so a taller room gets a closed storey under its top (see
[Known issues](reference/known-issues)).

### Pick the Room tool
Hover the tool buttons to read their names (Paint, Erase, Room, Line,
Place, Remove, Eyedrop, Pin, Reroll) and click **Room**. Over the viewport
the tile cell under the mouse is outlined.

### Drag out the hall
Make sure the breadcrumb says "Entrance Hall". Look down at the zone from
above (the zone's 32 m outline is drawn in the viewport). Press the mouse
on the tile cell two tiles in from the zone's -X and -Z corner (the cell
from 4 to 6 m along each axis), and drag to the cell 9 tiles further along
X and 11 further along Z (the cell ending at 24 m along X and 28 m along
Z). Release. The room is 10 by 12 tiles, 20 by 24 m, walls included: tile
cells x 2 to 11 and z 2 to 13, as in the example.

The outline follows the drag; on release the room is solved. You should
see walls round the edge, corners, a few windows in the outer walls, and
floor everywhere inside. The status beside the palette shows **Tiles**
(counting auto, pinned and manual tiles), **Last re-solve** (cells and
milliseconds) and **Conflicts** and **Failed cells**, both 0.

### Try Reroll and Pin
Pick **Reroll** and drag over part of a wall: the solver picks again with a
new seed, so windows move. Pick **Pin** and click a tile you like: pinned
tiles are marked in the overlay and kept by every later solve. Undo (`Ctrl+Z`) takes
back each drag as one step.

### Save and quit
`Ctrl+S`, then `Ctrl+Q`.
:::

### What just happened

The Room tool doesn't place tiles. It records an intent: a room volume
whose outer ring is walls, whose inside is floor (in a one-storey room the
bottom row is also the top, so its cells are tagged `floor`, and the floor
tile brings the ceiling), with a ring of `outside` round it. The solver
(wave function collapse) then fills each cell with a tile whose tags and
sockets fit. The result is stored: the zone file gets a `tiles` section,
and loading a zone never runs the solver again.

```kdl
section "tiles" {
    tiles tileset="interior" version=1 {
        layer "structure" {
            row x=1 y=0 z=1 "outside*12"
            row x=1 y=0 z=2 "outside" "wall_corner" "wall*8" "wall_corner@3" "outside"
            row x=1 y=0 z=3 "outside" "wall@1" "floor*8" "wall_window@1" "outside"
            ...
```

A row starts at a tile cell and lists tiles along +X: `"wall*8"` is eight
walls, `"wall_corner@3"` a corner turned three quarter turns. Your rows
will differ from the example's where the solver chose windows differently:
the editor solves with its own seed. The editor saves the solved tiles,
not the room volumes, so after you reopen the project the Room tool starts
from the tiles alone.

## Add the Gallery, the passage and the Library

The example has four rooms: the Entrance Hall (tile cells x 2 to 11, z 2
to 13), the Gallery through the hall's east wall (x 11 to 22, z 5 to 11),
a passage (x 22 to 30, z 7 to 9) and the Library (x 30 to 39, z 5 to 11).
Rooms that overlap share a wall, and the Room tool puts a door in shared
walls until every room can be reached from the first.

The Build tools only edit the active zone: both corners of a Room drag
must lie in it, or the panel says "Tiles are edited in the active zone
only". The Gallery starts in the Entrance Hall's cell (x 11) and ends in
the Gallery's (x 22), and the Library starts in the Gallery's cell (x 30
and 31) and ends in the Library's, so neither can be dragged out as one
room today, and two rooms in different zones can't share a wall. Until
the tools can span zones, copy the four rooms' tiles from the example:

:::steps
### Copy the tiles sections
With the editor closed, open each of your three Main zone files
(`worlds/Main/zones/x+0000.y+0000.z+0000.kzone`, `x+0001...` and
`x+0002...`) next to the example's file of the same name, and replace your
`section "tiles" { ... }` block with the example's (from `section "tiles"`
to the end of the file). If one of your zones has no file yet, create it
with its first line:

```kdl
zone "x+0001.y+0000.z+0000" world="Main"
```

and paste the section under it. Each zone holds the tiles of its own
cells, so the Gallery's west end and the hall's east wall are in the
Entrance Hall's file.

### Look at the doors
In the Entrance Hall's section, find the `opening` layer:

```kdl
layer "opening" {
    row x=11 y=0 z=8 "door@1"
}
```

That is the door between the hall and the Gallery, on the `wall_door` at
(11, 0, 8); the Gallery's file holds the two doors of the passage. Doors
are tiles on the Opening layer, which gets no collider: you can walk
through a door tile. Chapter 11 puts a collision box in each doorway that
the game module lifts out of the way as Jac comes near.
:::

## A floor to stand on

Each Main zone has a static box under its floor so the player and dynamic
props have something to land on. The editor knows the physics components,
so make it there.

:::steps
### Create the slab in the Entrance Hall
Reopen the project. With the Entrance Hall active, press `Ctrl+N` (**Edit
> Create Entity**). In the **Inspector**, click **Add Component** and pick
`KlyRigidBody`, then again for `KlyCollider`.

### Set its fields
Set the entity's `KlyTransform` position to (16, -0.3, 16). In
`KlyRigidBody` leave `motion` at 0 (static) and set `friction` to 0.6. In
`KlyCollider` set `type` to 1 (box) and `half_extents` to (16, 0.5, 16): a
32 m square, half a metre thick, its top at y = 0.2 where the floor tiles
stand.

### Repeat for the Gallery and Library
Make the same entity in the other two zones (each zone's positions are
local to its own cell, so the numbers are the same).

### Name the start
Create one more entity in the Entrance Hall, type `player_start` into the
Inspector's name field and set its position to (17, 0.2, 17). The runtime
spawns the player where an entity named `player_start` stands.
:::

In the file the slab reads:

```kdl
entity 5350631499571921152 {
    KlyTransform { pos 16.0 -0.30 16.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    KlyRigidBody motion=0 friction=0.6 gravity_factor=1.0 allow_sleeping=#true
    KlyCollider type=1 { half_extents 16.0 0.5 16.0; }
}
```

## Furnish the rooms

Props are static meshes, and the editor places them for you.

:::steps
### Drag props in
In the **Assets** panel, drag `kit/screen.gltf` onto the hall's floor in
the viewport. A new entity named `screen` appears, standing on the point
you dropped it on, selected in the Outliner and the Inspector. (A prop
dropped past the zone's placement limit is pulled back to it, with a toast
"Placed screen at the edge of the placement limit".)

### Move and turn them
Press `W` for the move gizmo and `E` to rotate (**Tools > Move**, **Tools
> Rotate**), or type values into the Inspector's `KlyTransform`. The
example's hall has screens, benches, bookcases against the plain walls, a
plinth, three crates by the west wall and paintings at 2.2 m; its zone
files list every prop with its position.

### Hang the paintings
Drop `kit/painting_hills.gltf` and `kit/painting_sea.gltf` and raise them
to y = 2.2 with their backs on a plain wall (no window there).

### Add the pushable crate
Drop `kit/crate.gltf` at (10, 0.7, 10), add `KlyRigidBody` with `motion` 2
(dynamic), `friction` 0.5, `gravity_factor` 1, `allow_sleeping` on and
`linear_damping` and `angular_damping` 0.05, and a box `KlyCollider`
(`type` 1) with `half_extents` (0.5, 0.5, 0.5). Jac can push it around.

### Save and quit
`Ctrl+S`, check `git diff --stat`, `Ctrl+Q`.
:::

The example's furniture from the art packs (couches, chairs, tables, rugs,
cacti) is in the zone files too; without the packs those entities draw
nothing. They have no colliders in either case (see
[Known issues](reference/known-issues)).

## Light the rooms with pendant lamps

Lamps are entities with a `KlyLight` and the kit's `lamp.gltf`. The editor
doesn't list `KlyLight` under Add Component, and would drop it from the
zone on its next save (see
[What the editor keeps](walkthrough/project#what-the-editor-keeps)), so add
the lamps in the zone file, with the editor closed.

:::steps
### Add the hall's lamps
Append to `worlds/Main/zones/x+0000.y+0000.z+0000.kzone`, before
`section "tiles"`:

```kdl
entity 5350631499571922688 {
    KlyName name="hall_lamp_0"
    KlyTransform { pos 9.0 2.9 10.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    KlyLight type=0 intensity=10.0 range=10.0 shadows=#false { color 1.0 0.7 0.42; }
    KlyStaticMesh asset=7302461922082001717 mesh=0
}
entity 5350631499571922689 {
    KlyName name="hall_lamp_1"
    KlyTransform { pos 17.0 2.9 9.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    KlyLight type=0 intensity=9.0 range=9.0 shadows=#false { color 1.0 0.7 0.42; }
    KlyStaticMesh asset=7302461922082001717 mesh=0
}
entity 5350631499571922690 {
    KlyName name="hall_lamp_2"
    KlyTransform { pos 19.5 2.9 23.6; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    KlyLight type=0 intensity=14.0 range=10.0 shadows=#true { color 1.0 0.7 0.42; }
    KlyStaticMesh asset=7302461922082001717 mesh=0
}
```

The number after `entity` is the entity's GUID: any 64-bit number unique in
the project. `7302461922082001717` is `kit/lamp.gltf`'s GUID from its
`.kmeta`; the Assets panel shows it too, in the details of a selected
asset.

### Light the other rooms
The Entrance Hall's file also has `gallery_lamp_0` (the Gallery's west end
is in this zone); the Gallery's file has `gallery_lamp_1`,
`gallery_lamp_2` and `passage_lamp`, the Library's `library_lamp_0` and
`library_lamp_1`. Copy them from the example's zone files.

### Commit
```sh
git add -A && git commit -m "Chapter 2: rooms"
```
:::

`type=0` is a point light; `color` times `intensity` is the light at one
metre, falling off with the square of the distance and fading out at
`range` metres. Only the sitting room's lamp casts shadows, which keeps the
shadow atlas small. Lights are presentation only: they never change the
simulation. [Lights and shadows](look/lights) has the details.

## Check your work

:::shot hall
The Entrance Hall's sitting room: armchairs, a couch and a low table under warm pendant lamps, a timber screen, and the hall beyond
caption: The example's Entrance Hall, with the art packs installed.
:::

Play the project in a window:

```sh
zig-out/bin/klyto-player ~/projects/jac
```

You should now see the Entrance Hall from the player's start: plastered
walls with skirting and cornices, windows with the afternoon sun coming in,
honey-coloured floorboards, your props, and warm pools of light under the
three lamps. Walk with `W`, `A`, `S`, `D` to the door in the east wall and
through the Gallery, the passage and into the Library. (The door tiles
have no collision yet, so you walk straight through them.) Close the
window to quit.

Compare with `KLY_INCLUDE_DIR=include zig-out/bin/klyto-player examples/jac
--modules` and the picture at the top of the [overview](walkthrough/index).

## Troubleshooting

- **The Build panel's Tileset says `(none)`, or the tiles look like the
  wrong kit**: the editor loads the project's first `.ktiles` (in name
  order) when the project opens. Make sure `tilesets/interior.ktiles`
  exists and reopen the project. A tileset that doesn't parse is reported
  in the Console as `editor: tileset ...: <message>`.
- **"Tiles are edited in the active zone only"**: one corner of your drag
  is outside the active zone.
- **Conflicts or Failed cells above 0** (solver conflicts are drawn in red): the solver found
  no tile for those cells. Reroll the area, or undo and drag again.
- **"world Main: tileset \"interior\" (.ktiles) does not fit its cells"**
  from the player: the tile grid must divide the world's cell size (2, 4
  and 2 m into 32, 16 and 32 m).
- **"world Main: unknown tileset \"interior\""**: the `tileset` node names
  a tileset that isn't in `tilesets/`.
- **The lamps are missing after an editor save**: see
  [What the editor keeps](walkthrough/project#what-the-editor-keeps) and
  take them back from Git.

## Next

- [3. The Meadow outdoors](walkthrough/outdoors)
- [Build rooms with the tile tools](worlds/rooms), every tool and the tileset format
- [Lights and shadows](look/lights)
