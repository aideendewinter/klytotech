---
title: 2. Rooms from a tileset
summary: Draw the house's four rooms with the Build panel's Room tool, give each zone a floor to stand on, and furnish and light the Entrance Hall.
time: 50 minutes
---

In this chapter you draw the house: the Entrance Hall, the Gallery through
its east wall, a narrow passage and the Library at the far end. The
**Room** tool picks walls, corners, windows and doors from the tileset for
you. Then you give each zone a floor, place some furniture, a crate Jac can
push, and warm pendant lamps.

:::shot walkthrough-rooms-hall-top
The Entrance Hall seen from above: plastered walls with windows, a door in the east wall to the Gallery, and the Build panel showing the Room tool
caption: The Entrance Hall drawn with the Room tool.
:::

A **tileset** is a kit of 2 by 2 metre pieces (floors, walls, corners,
windows, doors) with rules for which pieces may sit next to which. You
paint where rooms go; the editor solves the pieces, like a constrained
version of Unity's Rule Tiles in 3D. The world's **Seed** (chapter 1)
decides the choices, so the same seed always gives the same rooms.

## Draw the four rooms

Positions here are in metres from the corner of Main's first zone, which
is what the viewport's grid and the Inspector show. Each tile cell is 2
metres.

1. Open **View > Build**. **Tileset** shows `interior`. Leave the mode on
   **Auto**: every edit is solved straight away.
2. Set **Level** to `y 0` and **Room height** to `1` (one storey).
3. Click the **Room** tool. Over the viewport, the tile cell under the
   mouse is outlined.
4. Make sure the breadcrumb says "Entrance Hall". Look down at the zone,
   press on the cell at 4 m, 4 m and drag to the cell ending at 24 m,
   28 m. Release. That's the Entrance Hall: 20 by 24 metres, walls
   included. You see walls, corners, windows in the outer walls and floor
   everywhere inside.
5. Drag the Gallery from the cell at 22 m, 10 m to the cell ending at
   46 m, 24 m. It overlaps the hall's east wall, so the two rooms share
   that wall, and the Room tool puts a door in it.
6. In the **Zone Map**, double-click the Gallery's cell to make it active.
7. Drag the passage from 44 m, 14 m to 62 m, 20 m, and the Library from
   60 m, 10 m to 80 m, 24 m.

The panel's status shows **Rooms** 4, and **Conflicts** and **Failed
cells** both 0. If a wall comes out with windows you don't like, try the
**Reroll** tool on it; **Pin** keeps a tile you like.

The doors between rooms come with the tileset: each door tile has a
sliding door panel, with its collider and settings already set. Chapter 11
gives it the script that opens it.

## A floor to stand on

The tiles are scenery. To have something Jac and the crate can land on,
each zone gets one big static box under its floor.

1. In the **Zone Map**, double-click the Entrance Hall's cell.
2. Press `Ctrl+N` (**Edit > Create Entity**).
3. In the **Inspector**, set the entity's **pos** to `16`, `-0.3`, `16`.
4. Click **Add Component** and pick `KlyRigidBody`. Leave **motion** on
   **Static**, set **friction** to `0.6` and **gravity_factor** to `1`,
   and tick **allow_sleeping**. (A new rigid body starts with every field
   at zero, so set these two on every body you add.)
5. Click **Add Component** and pick `KlyCollider`. Set **type** to
   **Box** and **half_extents** to `16`, `0.5`, `16`. That's a 32 metre
   square, half a metre thick, with its top at 0.2 m where the floor tiles
   stand.
6. Do the same in the Gallery and the Library. Positions in a zone are
   measured from that zone's own corner, so the numbers are the same.

## The start and the furniture

Make the Entrance Hall active again for the rest of this chapter.

1. Press `Ctrl+N`, type `player_start` into the Inspector's name field and
   set **pos** to `17`, `0.2`, `17`. The game starts the player wherever an
   entity named `player_start` stands, like a spawn point.
2. In the **Assets** panel, open `kit`. Drag `screen.gltf` into the
   viewport three times, and set their **pos** to `18`, `0.2`, `20.6`, then
   `20`, `0.2`, `20.6` and `22`, `0.2`, `20.6`.
3. Drag in the rest and set them the same way:

   | Model | pos | Turn (y) | Scale |
   |---|---|---|---|
   | `bookcase.gltf` | 15.7, 0.2, 26.78 | 180 | 1 |
   | `bench.gltf` | 8.6, 0.2, 26.2 | 180 | 1 |
   | `plinth.gltf` | 6.2, 0.2, 6.2 | 0 | 1 |
   | `painting_hills.gltf` | 17, 2.2, 5.2 | 0 | 1.2 |
   | `painting_sea.gltf` | 17, 2.2, 26.8 | 180 | 1.2 |

   Press `W` for the move gizmo and `E` to rotate if you'd rather place
   them by hand.

## A crate to push

1. Drag `kit/crate.gltf` in and set **pos** to `10`, `0.7`, `10`.
2. **Add Component** `KlyRigidBody`: **motion** **Dynamic**, **friction**
   `0.5`, **linear_damping** and **angular_damping** `0.05`,
   **gravity_factor** `1` (so it falls) and **allow_sleeping** ticked.
3. **Add Component** `KlyCollider`: **type** **Box**, **half_extents**
   `0.5`, `0.5`, `0.5`.
4. **Add Component** `SaveProfile` and set **kind** to `ZoneLocal`, so the
   crate stays where Jac leaves it when the zone is saved.

## Light the rooms

Each lamp is the kit's `lamp.gltf` with a light on it.

1. Drag `kit/lamp.gltf` in, name it `hall_lamp_0` and set **pos** to `9`,
   `2.9`, `10`.
2. **Add Component** `KlyLight`. Leave **type** on **Point**, set
   **intensity** to `10`, **range** to `10` and **color** to `1`, `0.7`,
   `0.42`, a warm bulb.
3. Add the other lamps the same way, all with that colour:

   | Zone | Name | pos | intensity | range |
   |---|---|---|---|---|
   | Entrance Hall | `hall_lamp_1` | 17, 2.9, 9 | 9 | 9 |
   | Entrance Hall | `hall_lamp_2` | 19.5, 2.9, 23.6 | 14 | 10 |
   | Entrance Hall | `gallery_lamp_0` | 27, 2.9, 17 | 9 | 9 |
   | Gallery | `gallery_lamp_1` | 2, 2.9, 17 | 9 | 9 |
   | Gallery | `gallery_lamp_2` | 9, 2.9, 17 | 9 | 9 |
   | Gallery | `passage_lamp` | 21, 2.9, 17 | 8 | 8 |
   | Library | `library_lamp_0` | 2, 2.9, 15 | 10 | 10 |
   | Library | `library_lamp_1` | 10, 2.9, 19 | 10 | 10 |

4. On `hall_lamp_2`, the sitting room's lamp, tick **shadows**. One
   shadowed lamp is enough for the look and keeps the game fast.
5. Press `Ctrl+S`.

## Check your work

Double-click the Entrance Hall in the **Zone Map** and click **Play**. You
start by the screens, in the afternoon light from the windows and the warm
pools under the lamps. Walk east through the door into the Gallery, along
the passage and into the Library. The doors don't open yet; you walk
through them until chapter 11. Press `Esc` to stop.

:::shot hall
The Entrance Hall's sitting room: armchairs, a couch and a low table under warm pendant lamps, a timber screen, and the hall beyond
caption: The example's Entrance Hall, furnished throughout.
:::

## Next

- [3. The Meadow outdoors](walkthrough/outdoors)
- [Build rooms with the tile tools](worlds/rooms), for the other Build tools
