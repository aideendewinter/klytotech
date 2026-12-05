# Wanted shots: worlds (Worldsmithing)

Shots the worlds/ pages need that are not captured yet. Each is framed in
`examples/jac` (apps/screenshots copies it to a temporary directory, so
edits made for a shot never reach the repository). Editor shots: 1600 × 900
like `editor`, through `editor_open`, `kly_editor_set_active_zone`,
`kly_editor_show_panel`, `click(label or anchor)` and `cam()`.

## worlds-zones-map
- Page: worlds/zones.
- Shows: the Zone Map panel on the `Main` world with the Entrance Hall
  active: its cell filled and outlined in the accent colour, the Gallery
  (x+0001) coloured Full, the Library (x+0002) coloured LOD, empty cells
  around them, and the legend `Active  Full  LOD  Override  Portal` under
  the map.
- Panels: Zone Map large enough to show about 7 × 5 cells (it may be the
  only panel besides the Viewport; Viewport visible but secondary).
- World/zone: `kly_editor_set_active_zone(ed, "Main", (0,0,0))`; Zone Map
  layer Y 0 (default after the switch); click the `Active` button (house
  icon) to centre it.
- Selection: none. No link mode.

Captured: docs_worlds.c shot_zones_map

## worlds-zones-link
- Page: worlds/zones.
- Shows: the Zone Map on `Main` with the Entrance Hall active and one
  explicit cross-world link from it: an arrow in the override colour from
  the Entrance Hall's cell with the label `w:Outdoors/x+0000.y+0000.z+0000`,
  and under the legend the link row: an `LOD` button, a trash button and
  `w:Outdoors/x+0000.y+0000.z+0000`.
- Panels: Zone Map (as in worlds-zones-map).
- World/zone: Main, active x+0000.y+0000.z+0000.
- State: create the link with the editor internal `ed_set_edge(ed,
  <Entrance Hall key>, <Meadow key>, KLY_EDGE_LOD, false)` (keys from
  `kly_project_zone_find(project, "w:Main/x+0000.y+0000.z+0000")` and
  `"w:Outdoors/x+0000.y+0000.z+0000"`), or through the UI: set the level
  combo to LOD, click anchor `zonemap.add_link`, drag from
  `zonemap.cell.0.0` to an empty cell and pick
  `w:Outdoors/x+0000.y+0000.z+0000` in the picker. Then leave link mode
  (click `zonemap.add_link` again) so the hint text isn't drawn. Don't save.

Captured: docs_worlds.c shot_zones_link

## worlds-rooms-two-rooms
- Page: worlds/rooms.
- Shows: two new rooms built with the Room tool in Main's empty cell
  x+0000.y+0000.z+0002: walls, corners, window walls, floors, the shared
  wall with a wall_door and a door in it; the Build panel open with the
  Room tool button highlighted and its status showing `Tiles … (N auto,
  0 pinned, 0 manual)`, `Last re-solve`, `Seed`, `Conflicts 0`.
- Panels: Viewport, Build (`kly_editor_show_panel(ed, "Build", true)`),
  Zone Map optional.
- World/zone: `kly_editor_set_active_zone(ed, "Main", (0,0,2))` (an
  implicit zone; the first build creates it).
- State: Room height must be 1 (the example kit is one storey per tile
  row): set the Build panel's `Room height` drag field to 1 (there is no
  API for it; type into the field, or set the internal `room_height` of
  the panel's EdBuild). Then
  `kly_editor_build_apply(ed, KLY_BUILD_ROOM, (2,0,34), (9,0,41))` and
  `kly_editor_build_apply(ed, KLY_BUILD_ROOM, (9,0,35), (14,0,40))`
  (tile coordinates; cell z 2 spans tiles z 32..47). Click the tool button
  with tooltip `Room` so it shows as selected.
- Camera: above and to the south-west of the rooms, looking down at about
  45 degrees so both rooms, the shared wall and its door are in view:
  about (-4, 14, 38) local to the active zone (z+0002), looking at
  (16, 0, 12). Ceilings are part of the floor tiles; if they hide the
  rooms, look from a lower angle through the window walls instead.

Captured: docs_worlds.c shot_rooms_two

## worlds-rooms-override
- Page: worlds/rooms.
- Shows: the rooms of worlds-rooms-two-rooms with a `floor` tile placed by
  hand in the first room's north wall: the manual tile outlined in purple
  (the override colour), any conflicting neighbours outlined in the
  override colour, and the Build panel's status reading `Conflicts N (N
  from overrides)` with N ≥ 1 and `Tiles … (… 1 manual)`.
- Panels: Viewport, Build.
- State: from worlds-rooms-two-rooms,
  `kly_editor_build_select_tile(ed, "floor", 0, 0, false)` then
  `kly_editor_build_apply(ed, KLY_BUILD_PLACE, (5,0,34), (5,0,34))` (a
  straight wall cell of the first room's z = 34 wall). If no conflict is
  reported there, try a corner cell, (2,0,34).
- Camera: closer than worlds-rooms-two-rooms, on the first room's north
  wall from inside the room at eye height or slightly above.

Captured: docs_worlds.c shot_rooms_override

## worlds-terrain-before / worlds-terrain-after
- Page: worlds/terrain (a `:::compare` pair).
- Shows: the Meadow seen from the south-west, before and after one Raise
  stroke that makes a hill north of the pond.
- Panels: Viewport (others may stay docked). Nothing selected.
- World/zone: `kly_editor_set_active_zone(ed, "Outdoors", (0,0,0))` (the
  Meadow).
- Camera: a few metres above the ground at the Meadow's south-west,
  looking north-east over the pond towards zone-local (32, 0, 20). The
  same camera for both.
- Before: the example as generated.
- After: `kly_editor_terrain_stroke` with `{ .tool = KLY_TERRAIN_RAISE,
  .falloff = KLY_FALLOFF_SMOOTH, .radius = 12, .strength = 0.3,
  .hardness = 0.3 }` along a small loop of zone-local (x, z) points round
  (32, 18), repeated until the hill reads clearly.

Captured: docs_worlds.c shot_terrain_compare

## worlds-terrain-paint
- Page: worlds/terrain.
- Shows: the Terrain panel with the `dirt` layer selected and the Paint
  tool active, beside the viewport showing a painted dirt path in the
  Meadow; the panel's status line reads `Paint: N samples changed, …`.
- Panels: Viewport, Terrain (`kly_editor_show_panel(ed, "Terrain",
  true)`), wide enough to show the Layers list.
- World/zone: Outdoors, Meadow active.
- State: click anchor `terrain.layer.1` (dirt; this also selects Paint);
  stroke `{ .tool = KLY_TERRAIN_PAINT, .layer = 1, .radius = 2,
  .strength = 0.5, .falloff = KLY_FALLOFF_SMOOTH }` from zone-local
  (32, 40), near the portal, to (32, 20).
- Camera: looking down on the path at about 45 degrees.

Captured: docs_worlds.c shot_terrain_paint

## worlds-terrain-hole
- Page: worlds/terrain.
- Shows: a hole cut in a Meadow hillside, with the Terrain panel's Hole
  tool selected and its mode radios showing Cut.
- Panels: Viewport, Terrain.
- World/zone: Outdoors, Meadow active.
- State: click anchor `terrain.tool.Hole`, keep Cut selected; stroke
  `{ .tool = KLY_TERRAIN_HOLE, .radius = 3, .strength = 1,
  .hardness = 0.8 }` at one point on rising ground, e.g. zone-local
  (12, 12).
- Camera: close, looking into the hole.

Captured: docs_worlds.c shot_terrain_hole

## worlds-foliage-scatter
- Page: worlds/foliage.
- Shows: the Foliage panel after **Scatter foliage**: the Meadow's
  `Foliage types` list with the second type selected and its rules below
  (Shape, Grows on layer, Density, ...), the status line reading
  `Scattered N foliage instances (...)`, beside the viewport showing the
  Meadow's grass, flowers and trees.
- Panels: Viewport, Foliage (the Terrain panel shown for a few frames
  first, so the terrain tiles load, then closed).
- World/zone: Outdoors, Meadow active.
- State: click anchor `foliage.scatter`, then `foliage.type.1`. Don't
  save.
- Camera: low over the grass, looking across the Meadow.

Captured: docs_worlds.c shot_foliage_scatter

## worlds-shifts-spirit-hall
- Page: worlds/shifts.
- Shows: the editor on the `Spirit` world: the Zone Map with Spirit Hall,
  Spirit Gallery and Spirit Library in a row, Spirit Hall active; the
  viewport showing its floor slab and four pillars.
- Panels: Viewport, Zone Map (Zone Settings optional). Nothing selected.
- World/zone: `kly_editor_set_active_zone(ed, "Spirit", (0,0,0))`; Zone
  Map layer Y 0.
- Camera: the default camera a world switch gives (cell 32 × 16 × 32:
  position (16, 20.8, 46.4)), looking at the slab.

Captured: docs_worlds.c shot_spirit_hall

## worlds-new-world
- Page: worlds/zones.
- Shows: the Project Settings panel with its Worlds section (Main,
  Outdoors, Spirit, each with Settings, Open and a trash button) and the
  New World form under it, `World key` and `World name` both `Caves`, the
  other fields at their defaults, and the `Create World` button.
- Panels: Viewport (central), Project Settings docked on the right, about
  600 px wide.
- State: run the command `file.new_world`; click the `World key` and
  `World name` fields and type `Caves` into each. Don't press Create
  World.
- Camera: the Entrance Hall, any pleasant view.

Captured: docs_worlds.c shot_new_world

## worlds-portals-link
- Page: worlds/portals.
- Shows: the Entrance Hall with its portal frame `portal_to_meadow`
  selected (orange outline and gizmo) under its label `<-> portal_to_hall
  (Outdoors / Meadow)`; the Zone Map with the portal edge from the hall
  to the Meadow; the Links panel listing the Hall-Meadow link under
  `Portal links` with its Two-way and Look through buttons.
- Panels: Viewport (central), Zone Map on the right, Links along the
  bottom. (The Inspector is left out: KlyPortal sits below the transform
  and rigid-body sections, off the bottom of a panel this size.)
- State: select the entity with GUID 5350631499571921664
  (`kly_entity_by_guid`, `kly_editor_select`).
- Camera: in front of the frame, a little to the side and above eye
  height, so the face outline and its arrow read clearly.

Captured: docs_worlds.c shot_portals_link

## worlds-shifts-effect
- Page: worlds/shifts.
- Shows: the Effects panel on `fx/shift_death.kfx`: the Effect picker,
  **Preview in viewport** ticked, the Composite `dissolve`, Duration, the
  `t` curve with its keys and the Post entry for the Spirit world; the
  viewport showing the Entrance Hall half dissolved into the empty sky.
- Panels: Viewport (central), Effects on the right, about 600 px wide.
- State: `kly_editor_open_effect(ed, 0, "fx/shift_death.kfx")`,
  `kly_editor_effect_preview(ed, true, 0.5)` (held halfway).
- Camera: the Entrance Hall, the same view as worlds-new-world.

Captured: docs_worlds.c shot_shifts_effect
