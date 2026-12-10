---
title: Build and Tileset
summary: Every tool and field of the Build panel, which paints rooms from tiles, and of the Tileset panel, which edits the tiles and their rules.
---

The **Build** panel lays out rooms from a *tileset*: a kit of modular
pieces (walls, corners, doors, floors) with rules for which piece may sit
next to which. You paint where the rooms go and the editor picks the
pieces, like a rule-based tilemap in 3D. The **Tileset** panel edits a
tileset: its tiles, their faces and the rules. The task guide is [Build
rooms with the tile tools](worlds/rooms).

:::shot editor-build
The Build panel along the bottom with the Room tool active and the tile palette and status on the right, the Tileset panel on the right showing the wall tile, the Entrance Hall in the viewport
caption: **Build** and **Tileset** on the example's interior kit.
:::

## The Build panel

Open it with **View > Build**. It is open in the default layout, in front
along the bottom. Without an open world it says *Open a project and a
world to build with tiles.*

### The top row

| Control | What it does |
| --- | --- |
| **Tileset** | The tileset the active world builds with. Lists every tileset in the project's `tilesets/` folder. *(first)* after the name means the world names no tileset and the project's first one is used; *(built in)* means the editor's built-in interior kit is used. Changing it is one undo step and is the same setting as **World Settings > Tileset**. |
| Pen | **Edit this tileset (Tileset panel)**: opens the world's tileset in the **Tileset** panel. Greyed out for the built-in kit, which has no file to edit: **Tileset > New** with **Interior kit** makes an editable copy in `tilesets/`. |
| **Auto** | Every tool use re-solves the cells it changed at once. The default. |
| **Manual** | Tool uses only queue the cells they change (**Dirty cells**); nothing is solved until you press **Solve queued changes**. |

When you switch a world to another tileset, tiles carry over by name.
Tiles the new tileset doesn't have are *kept aside* and come back when
you switch back or undo.

### Tools

Hover a tool for its name. The current tool is highlighted.

| Tool | Use in the viewport | What it does |
| --- | --- | --- |
| **Select (no tool)** | | No build tool: the viewport selects and moves entities as usual. The default. |
| **Paint** | Drag a box | Marks the cells as inside (solid), and the solver fills them with tiles. |
| **Erase** | Drag a box | Clears painted cells. |
| **Room** | Drag a box | Adds a room: floor, walls, corners and ceiling, at least **Room height** tiles tall. Where two rooms share a wall, the solver puts a doorway in it. |
| **Line** | Drag from one end to the other | Lays a line of pieces (a wall, a fence) between the two points on the current **Level**. |
| **Place** | Click | Places the tile picked in the palette, with the **Rotation** and **Mirror** below, as a manual tile the solver leaves alone. |
| **Remove** | Click | Removes the tile in the cell. |
| **Eyedrop** | Click | Picks the tile in the cell: the palette, **Rotation** and **Mirror** take its values. |
| **Pin** | Click | Locks the solved tile in the cell so later solves keep it. |
| **Unpin** | Click | Hands a pinned or placed tile back to the solver. |
| **Reroll** | Drag a box | Solves the box again with a new seed, for another variation. |

Tools work with the left mouse button only; the camera still moves with
the right and middle buttons. There are no keyboard shortcuts for the
tools or the rotation (R is the Scale gizmo), and no modifier keys. A drag
that you release outside the viewport isn't applied.

**Place**, **Remove**, **Eyedrop**, **Pin** and **Unpin** work on one
layer of the cell, the one **Layer** shows (Structure, Opening, Trim or
Decor; see below).

One tool use can reach at most 64 world cells (*A tool use reaches at most
64 cells of the world*). Every zone it reaches is loaded, and an empty
cell becomes a zone.

### Level, Room height and Layer

| Field | Range | Default | What it does |
| --- | --- | --- | --- |
| **Level** | -64 to 64 | 0 | The tile row every tool works on; the hovered cell is on this level. |
| **Room height** | 1 to 8 | 3 | How many tiles tall the **Room** tool makes a room. |
| **Layer** | Structure, Opening, Trim, Decor | Structure | The layer **Place**, **Remove**, **Eyedrop**, **Pin** and **Unpin** work on. Picking a tile in the palette sets it to that tile's layer; picking a layer here picks its first tile when the picked tile is on another layer. |

### The palette

The left half lists the tileset's tiles by name, under **Structure**,
**Opening**, **Trim** and **Decor**. Clicking a tile picks it; with
**Select** or **Remove** active, it also switches to **Place**.

### Placement and status

| Row | What it shows or sets |
| --- | --- |
| **Rotation** | 0, 90, 180 or 270 degrees, for **Place**. |
| **Mirror** | Mirrors the placed tile. |
| **Tiles** | How many tiles the world has: solved (*auto*), pinned and manual. |
| **Rooms** | How many rooms. |
| **Dirty cells** | Cells waiting for a solve (Manual mode). |
| **Last re-solve** | How many cells the last solve covered, and how long it took. |
| **World seed** | The seed solves use, set in **World Settings**. |
| **Last solve seed** | The seed of the last solve. |
| **Conflicts** | Cells where no tile fits all its neighbours, and how many of those your manual tiles caused. |
| **Failed cells** | Cells the solver couldn't fill. |
| **Kept aside** | Tiles the current tileset lacks (shown only when there are some). |

**Solve queued changes** appears in Manual mode when cells are waiting.
It solves them as one undo step.

### In the viewport

While the panel is open or a tool is active, the viewport outlines pinned
tiles in blue, manual tiles in the override colour, dirty cells in the
warning colour, conflicts and failed cells in red, and the hovered cell
or the dragged box in the accent colour. The **Line** tool's preview is
the box between its ends, not the line itself. The colliders of tiles
that bring an entity are outlined in green.

### Undo, selection and play mode

Each tool use that changes something is one undo step, named after the
tool (*Build: Room*, *Build: Paint*, ...), and includes the solve it
caused. **Eyedrop**, and changing the tool, tile, layer, rotation, level
or mode, are not undo steps. The Build tools don't change the selection; while a
tool is active, clicking in the viewport builds instead of selecting.

While the game runs, the viewport shows the game, so the tools do nothing
there (the viewport says *Editing tools are unavailable while the game
runs: Stop to edit*). Play uses the tiles as they are in the editor, saved or not; tile
edits made while the game runs reach it the next time you press Play.

## The Tileset panel

Open it with **View > Tileset**, the Build panel's pen, or by
double-clicking a `.ktiles` file in **Assets**. It is closed in a new
project and docks on the right. With nothing open it opens the active
world's tileset.

### The file row

| Control | What it does |
| --- | --- |
| Tileset list | Every tileset of the project, as *name (path)*. Pick one to edit it. |
| **New** | A small form: **Name** (default `interior`), **Empty** or **Interior kit** (the built-in kit, the default), and **Create**, which writes `tilesets/NAME.ktiles` and opens it. |
| **Import...** | Copies `.ktiles` files into `tilesets/` (**File > Import Assets...** takes them too). |
| **Save** | Saves the tilesets with unsaved changes (enabled when the open one has some). |

The open tileset's path follows, with `*` when it is unsaved. A tileset's
name can't be changed, because worlds and zones refer to it by name, and
a tileset can't be deleted from the editor: delete its file.

The panel has three tabs: **Tiles**, **Sockets** and **Grid and tags**.

### Tiles

The list shows each tile as its layer's letter (S, O, T, D) and name.
Under it:

| Button | What it does |
| --- | --- |
| **Add a tile** | A new tile named `tile`, on the selected tile's layer, weight 10. |
| **Duplicate the tile** | A copy named `NAME_2`. |
| **Move up**, **Move down** | Reorders the list. |
| **Remove the tile (placed ones are kept aside)** | Removes it. The last tile can't be removed. |

The selected tile's fields:

| Field | Range | What it does |
| --- | --- | --- |
| **Name** | | The tile's name, which placed tiles refer to. |
| **Layer** | Structure, Opening, Trim, Decor | Tiles of different layers can share a cell: a door (Opening) in a wall (Structure), a skirting board (Trim), a painting (Decor). |
| **Mesh** | | The model drawn for the tile. Empty for air. |
| **Material** | | A material for the mesh. |
| **Weight** | 0 to 100000 | How often the solver picks it among the tiles that fit. |
| **Rotations** | 1, 2, 4 | How many quarter-turn rotations the solver may use. |
| **Mirror** | | Whether the solver may mirror it. |

**Spawn** gives a tile an entity that each placed copy brings (a door's
collider, a lamp's light). **Add Spawn** starts one; then **Entity name**,
**Offset** (-1000 to 1000 m), its components with their fields as in the
Inspector, **Add Component** and **Remove Spawn**. Right-click a
component's header for **Remove component**, or **Reset to defaults**,
which sets every field of the component back to its default; each is one
undo step.

**Faces** sets the socket on each of the six faces (+X, -X, +Y (top),
-Y (bottom), +Z, -Z). Two tiles may sit side by side when the sockets on
the faces that touch match. Side faces with an asymmetric socket have a
**mirrored** box; top and bottom sockets that aren't fully symmetric have
an orientation, 0 to 7 (*quarter turns, +4 mirrored*). Every face needs a
socket, so the eraser beside a face, *Clear the face: back to the first
socket of its kind, as a new tile has*, sets it back to the first side
socket (or the first vertical one, for the top and bottom) of the
tileset, with no orientation; it shows when the face holds anything else
and is one undo step.

**Tags and rules**:

| Field | What it does |
| --- | --- |
| **Tags** | What the tile is for. The Room tool asks for `wall`, `doorway`, `floor`, `ceiling`, `air` and `outside`. |
| **Grounded** | Only where there is ground below. |
| **Exterior only** | Only outside rooms. |
| **Empty (air)** | The tile is empty space. |
| **Corners**, **Corner mask** | **None**, **Mask** or **Any**: which of the eight corners (b0 to b3 below, t0 to t3 above) must be inside. |
| **Line piece**, **Connects** | A piece of a **Line**, and the eight directions it connects in. |
| **Height band**, **Height min**, **Height max** | Only on levels between the two (-1024 to 1024). |
| **Max count** | At most this many in a world (0: no limit). |
| **Needs**, **Needs faces** | Other tiles of the same layer that must be next to it, and on which faces. |
| **On layer**, **On tiles**, **Not on tiles**, **Aligned** | For trim and decor: the layer and tiles it must (or must not) sit on, and whether it turns with them. |

### Sockets

A table of the tileset's sockets: **Socket** (its name), **Vertical**
(for top and bottom faces), **Symmetry** (**symmetric** or **asymmetric**
for side sockets; **all**, **rot2**, **mirror**, **axis** or **none** for
vertical ones), **Self** (matches itself) and **Any** (matches every
socket), and a remove button (*Remove the socket (not while a tile uses
it)*). **Add socket** adds one. Below, **Compatible pairs** lists
different sockets that may touch; pick two and press **Add pair**.

### Grid and tags

**Grid** is the size of one tile in metres (X, Y, Z; 0.01 to 1024). A
warning shows when it doesn't divide the active world's cells. **Tags**
lists the tag names, each with a remove button; **Add tag** adds one, up
to 32.

### Undo and saving

The panel edits a copy of the tileset; each finished change (a click, a
whole drag) becomes one undo step, *Edit tileset*. Worlds that use the
tileset update at once, and in Auto mode their tiles are solved again in
the same step. Saving rewrites the `.ktiles` file, so comments you wrote
in it by hand are not kept. **Play** saves the tilesets with unsaved
changes first, as it saves the project files.

## Next

- [Build rooms with the tile tools](worlds/rooms): the task guide.
- [Generators](editor/generators): zones that fill themselves with tiles.
- [File formats](reference/formats): the `.ktiles` format.
