# Shots wanted by the walkthrough section

Every shot is framed in `examples/jac` (art packs installed with
`zig build example-assets -Dfetch-art`), dark theme, 1280 x 800, editor at
its default layout unless a panel is named. Editor shots go through the
editor API (`kly_editor_open_project`, `kly_editor_show_panel`,
`kly_editor_set_active_zone`, selection, `kly_editor_run_command`), as in
`apps/screenshots`. Runtime shots marked "with modules" need a runtime
created with `.build_modules = true` and `.engine_include` set (as the
editor's play child does), so that the example's scripts load: they add
`JacVitals` (the HUD's values) and Jac's character to the player, and
make the view follow the camera brain. Positions are zone-local metres.

The existing shots the walkthrough reuses: `hall`, `meadow`, `pond`,
`characters` (index, rooms, outdoors, portal, character), `nature`
(outdoors), `shader-graph` (glow) and `timeline` (cutscene).

## walkthrough-new-project

- Page: walkthrough/project
- Shows: the Welcome screen's New Project form: Project name `jac`, the
  **Empty** template picked, and "Klytotech architecture kit" ticked under
  Starter content.
- Panels: the Welcome screen (no project open).
- Setup: a fresh config directory (no recent projects); `KLY_PACKS_DIR`
  pointing at a pack made from the example's kit and tilesets, as an
  installed editor ships it.
- Captured: docs_walkthrough.c shot_new_project

## walkthrough-zone-settings

- Page: walkthrough/project
- Shows: the Zone Settings panel for the Entrance Hall: Display name
  "Entrance Hall", Location ID `x+0000.y+0000.z+0000`, Cells (one), the six
  Overlap fields and Notes; the toolbar breadcrumb "Jac's First Session >
  Main > Entrance Hall (x+0000.y+0000.z+0000)" visible above.
- Panels: Zone Settings open and in front; Viewport, Outliner, Inspector at
  their default places.
- World / zone: Main, active zone `x+0000.y+0000.z+0000`.
- Selection: none.
- Camera: the editor's default camera for the zone.
- UI state: no unsaved changes.
- Captured: docs_walkthrough.c shot_zone_settings

## walkthrough-rooms-hall-top

- Page: walkthrough/rooms
- Shows: the Entrance Hall's solved tiles from above: the outer walls,
  corners, windows on the outside walls, the floor tiles, and the door tile
  in the east wall at tile cell (11, 0, 8); the zone's 32 m outline.
- Panels: Build panel open, tool **Room**, Level `y 0`, Room height 1,
  Tileset `interior`, mode Auto; Conflicts and Failed cells 0.
- World / zone: Main, active zone `x+0000.y+0000.z+0000`.
- Selection: none.
- Camera: viewport looking straight down (or steeply, about 70 degrees)
  over the zone centre (16, 0, 16) from about 45 m up, so the whole room
  (x 4 to 24 m, z 4 to 28 m) fits.
- UI state: no drag in progress; the cell under the mouse may be outlined.
- Captured: docs_walkthrough.c shot_rooms_hall_top (from a high corner inside: the ceiling tiles hide the room from above; furnishings deleted, unsaved, so only the tiles show)

## walkthrough-terrain-panel

- Page: walkthrough/outdoors
- Shows: the Terrain panel with its tool row (Paint active), brush settings,
  the five layers (grass, dirt, rock, meadow, mud) with `meadow` selected,
  and the status lines Resolution "65 x 65 per column, 1 m spacing" and
  Editable columns; the brush ring over the meadow in the viewport.
- Panels: Terrain open and docked beside the viewport.
- World / zone: Outdoors, active zone `x+0000.y+0000.z+0000` (Meadow).
- Selection: none.
- Camera: about 10 m up at (32, 10, 70) looking north towards the portal
  frame at (32, 0, 40) and the pond at (32, 0, 52).
- UI state: brush Size 18 m, mouse over (32, 0, 30) so the ring is drawn
  in the accent colour.
- Captured: docs_walkthrough.c shot_terrain_panel (Terrain docked in the tall right dock; brush Size at its default 8 m)

## walkthrough-spirit-hall

- Page: walkthrough/spirit
- Shows: a runtime view of the Spirit Hall: the floor slab and the four
  pillars at (8, 24) x (8, 24) under the Spirit world's (default) sky.
- World / zone: Spirit, zone `x+0000.y+0000.z+0000`.
- Camera: runtime view from (17, 1.7, 26) looking north-west towards the
  pillars at (8, 0.2, 8), so all four pillars are in frame.
- UI state: no HUD (`--no-ui` equivalent), no modules needed.
- Captured: docs_walkthrough.c shot_spirit_hall (from the south edge so all four pillars show)

## walkthrough-character-panel

- Page: walkthrough/character
- Shows: the Character panel with Jac's look: the front view of Jac (curly
  dark hair, blue T-shirt, dark trousers, pale shoes) and the Body group
  open (Height 1.70, Muscle 0.40); the viewport showing the same figure.
- Panels: Character open and in front.
- World / zone: Main, active zone `x+0000.y+0000.z+0000`.
- Setup: a temporary entity at (17, 0.2, 14) given a character with "Add
  character", then the `jac` preset applied (the asset's own document has
  no preview figure); nothing saved.
- Camera: viewport framing the figure from 3 m in front at chest height.
- Captured: docs_walkthrough.c shot_character_panel

## walkthrough-anim-graph

- Page: walkthrough/greeter
- Shows: the Graph panel on `anim/greeter.kgraph`: parameters `near` and
  `distance`, the Base layer, the `idle` and `wave` states, the two
  transitions, the three clip nodes and the Blend Tree 1D, with the live
  debug glow on the active state; the Anim Graphs panel with "Drive the
  preview with the graph" ticked and the parameter sliders (`near` ticked,
  `distance` about 3) so the wave state is active.
- Panels: Graph and Anim Graphs open side by side; Viewport visible.
- World / zone: Main, active zone `x+0000.y+0000.z+0000`.
- Selection: the entity `greeter` (GUID 5350631499571922176).
- Camera: viewport framing the greeter at (14, 0.2, 14) from about 4 m.
- UI state: graph opened with the Anim Graphs panel's Edit button; preview
  advanced a second or so (transport playing) so the arm is raised.
- Recapture after UI changes: named nodes show their name as the title with their kind dimmed beside it.
- Captured: docs_walkthrough.c shot_anim_graph (Anim Graphs in the right dock; the Graph tab covers the viewport)

## walkthrough-cameras-panel

- Page: walkthrough/cutscene
- Shows: the Cameras panel listing `player_camera` ("prio 10  fov 60") and
  `intro_camera` ("... disabled") with their Look through buttons; in the
  viewport the camera gizmos, the intro camera's frustum and the dolly
  spline from (21, 2.6, 22) to (16.8, 1.9, 17.2).
- Panels: Cameras open, "Show camera gizmos" ticked.
- World / zone: Main, active zone `x+0000.y+0000.z+0000`.
- Selection: `intro_camera` (GUID 5350631499571922434).
- Camera: viewport from about (26, 6, 26) looking at (18, 1, 18).
- Captured: docs_walkthrough.c shot_cameras_panel (viewport under the ceiling)

## walkthrough-portal-glow

- Page: walkthrough/glow
- Shows: a runtime view of the Entrance Hall's portal frame close up: the
  dark stone with the blue emissive glow and a bright band partway up, the
  Meadow visible through the opening.
- World / zone: Main, zone `x+0000.y+0000.z+0000`; the frame is at
  (10, 0.2, 20), facing +Z.
- Camera: runtime view from (10, 1.6, 24.5) looking at (10, 1.4, 20).
- UI state: no HUD; the simulation advanced a couple of seconds so the
  glow and bands are mid-pulse; shader cache from `shaders/compiled`.
- Captured: docs_walkthrough.c shot_portal_glow

## walkthrough-hud

- Page: walkthrough/hud
- Shows: the player's view in the Entrance Hall with the HUD in the
  top-left corner: "Health 100", "Deaths 1", and the credits line.
- World / zone: Main, zone `x+0000.y+0000.z+0000`.
- Runtime: with modules and the UI on. To get "Deaths 1", either play the
  death (walk the player into the pond's `death_by_the_pond` box) and let
  the shift finish, or set `JacVitals.deaths` to 1 on the player entity
  before the capture; "Health 100" either way.
- Camera: the main camera (camera brain) behind Jac after the intro has
  finished (advance past 5 s).
- Captured: docs_walkthrough.c shot_hud (deaths set to 1 on JacVitals)

## walkthrough-code-panel

- Page: walkthrough/gameplay
- Shows: the Code panel with `scripts/JacDoor.c` open: its field list,
  `KLY_SCRIPT`, `KLY_DEFAULTS`, the `on_start` and `on_update` callbacks,
  and an empty Problems list.
- Panels: Code open and in front.
- World / zone: Main, active zone `x+0000.y+0000.z+0000`.
- Captured: docs_walkthrough.c shot_code_panel

## walkthrough-jac-hall

- Page: walkthrough/gameplay
- Shows: the finished session: Jac (the `jac.kchar` look) from behind over
  the right shoulder in the Entrance Hall, facing the doorway to the
  Gallery in the east wall, with the HUD in the top-left corner.
- World / zone: Main, zone `x+0000.y+0000.z+0000`.
- Runtime: with modules and the UI on; advance past the intro (5 s); place
  the player at about (19, 0.2, 17) facing +X.
- Camera: the main camera (camera brain, player camera's third-person
  shot).
- Captured: docs_walkthrough.c shot_jac_hall
