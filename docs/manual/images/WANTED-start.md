# Wanted shots: start (Getting started)

Shots the start/ pages need that are not captured yet. Each is framed in
`examples/jac` (apps/screenshots copies it to a temporary directory, so
edits made for a shot never reach the repository) unless it says
otherwise. Editor shots: 1600 × 900 like `editor`, through `editor_open`,
`kly_editor_set_active_zone`, `kly_editor_show_panel`, `kly_editor_select`,
`click(label or anchor)` and `cam()`.

The reference/ pages and the manual home use only existing shots
(`meadow`); there is no WANTED-reference.md.

## start-welcome
- Page: start/editor-tour.
- Shows: the welcome screen as an installed editor shows it: the title
  `Klytotech` with its tagline, `Recent projects` with one card (the
  example, `Jac's First Session` and its path), `Open Project` with an
  empty `Project folder` field, `Browse...` and `Open the Example`, `New
  Project` with empty `Project name`, the default `Location`, the template
  radios `Empty / First Person / Third Person` (Empty selected), the three
  `Starter content` packs ticked (`Klytotech architecture kit`, `KayKit
  Furniture Bits 1.0`, `KayKit Medieval Hexagon Pack 1.0`), the
  description `World Main with one empty zone.`, `Create Project`, and the
  footer `Extensions enabled` with `About Klytotech`.
- Panels: none (welcome screen).
- State: open the example once (so it is in the recent list; with a
  temporary config directory it is the only card), then start a second
  editor on the welcome screen. `KLY_EXAMPLE_DIR` names the example's copy
  and `KLY_PACKS_DIR` a folder of the three packs' `pack.kdl` files (as an
  install's `share/klytotech/packs`), so `Open the Example` and the packs
  show. Anchor `welcome.title` exists for checking the screen is up.

Captured: docs_start.c shot_welcome

## start-new-project
- Page: start/new-project.
- Shows: the welcome screen's New Project form filled in: `Project name`
  `Lantern`, `Location` a short temporary path (for example
  `/tmp/projects`), `First Person` selected, the starter content ticked,
  and the description `A floor, a player start with a first-person camera
  rig, and a few crates.`. Not yet created (no toast).
- Panels: none (welcome screen).
- State: as start-welcome, then type into the two fields and click the
  `First Person` radio. Don't press `Create Project`.

Captured: docs_start.c shot_new_project

## start-template
- Page: start/new-project.
- Shows: the editor right after `Create Project` on a First Person project
  named `Lantern`: the Outliner listing `Floor`, `Player` (with `Camera`
  as its child, expanded), `Crate 1`, `Crate 2`, `Crate 3`, `Spinner`;
  `Player` selected; the Inspector showing `Transform` and `Player Start`
  (Move Speed 5, Jump Height 1.2, Camera, Model, Tint, Spawn Count) by
  their readable names; the viewport showing the template's shapes (the
  grey 24 m floor, the three brown crates in a row, the small Spinner box
  ahead of the start) and the tall player start box with its gizmo inside
  the active zone's accent box. Breadcrumb `Lantern › Main ›
  x+0000.y+0000.z+0000 (x+0000.y+0000.z+0000)`.
- Not the example: call `kly_editor_new_project(ed, "Lantern", <temp dir>,
  KLY_EDITOR_TEMPLATE_FIRST_PERSON)` instead of `editor_open`.
- Panels: default layout (Viewport, Outliner, Inspector, Zone Map, bottom
  dock with Build in front).
- Camera: zone-local, from about (75, 6.5, 77) looking towards (62, 1, 64)
  (from beside the floor's corner, pitch about -17 degrees), so floor,
  player, crates (at x 58, 62, 66, z 70) and the Spinner box (at 64, 1.6,
  58) are all in view.
- Select: the `Player` entity (`kly_editor_select`); wait for the toast to
  fade or capture with it (`Created project Lantern (First Person)`), either
  is fine.

Captured: docs_start.c shot_template

## start-zone-map
- Page: start/editor-tour.
- Shows: the Zone Map on the `Outdoors` world with the `Meadow`
  (x+0000.y+0000.z+0000) active and outlined in the accent colour, the
  eight zones around it coloured by tier, and the legend `Active Full LOD
  Override`; below or beside it, Zone Settings for the Meadow (`Display
  name` Meadow, `Location ID`, `Cells`, the six overlap fields, `Notes`,
  `Rebake HLOD`).
- Panels: Zone Map and Zone Settings both visible (undock Zone Settings or
  give the left column enough height); Viewport secondary.
- World/zone: `kly_editor_set_active_zone(ed, "Outdoors", (0,0,0))`; click
  the `Active` (house icon) button to centre the map.
- Selection: none.

Captured: docs_start.c shot_zone_map

## start-terrain
- Page: start/editor-tour.
- Shows: the Terrain panel in the bottom dock with the `Raise` tool
  selected (anchor `terrain.tool.Raise`), the brush fields (`Size`,
  `Strength`, `Hardness`, `Spacing`, `Falloff` Smooth) and the `Layers`
  list; in the viewport, the brush ring over the Meadow's grass near the
  portal, with the landscape and trees behind.
- Panels: Terrain in front of the bottom dock; Viewport large.
- World/zone: Outdoors, active `x+0000.y+0000.z+0000` (the Meadow).
- Camera: above the Meadow looking down at about 35 degrees, so the ring
  sits on open ground. Move the mouse over the viewport (or set the brush
  hover point) so the ring is drawn; don't press the mouse, nothing is
  sculpted.

Captured: docs_start.c shot_terrain

## start-assets
- Page: start/editor-tour.
- Shows: the Assets panel opened on the `kit` folder (click anchor
  `assets.folder.kit`) with model thumbnails, `crate.gltf` selected (anchor
  `asset.kit/crate.gltf`), and the details below or beside the tiles:
  `GUID`, `Type` model, cook state (anchor `asset.cook_state`), path
  (anchor `asset.path`), and the `Rename / Move`, `Reimport`, `Open`
  buttons; the toolbar's **New Script** button and the summary line
  (anchor `assets.summary`) with *N assets, M cooked*.
- Panels: Assets in front of the bottom dock, the dock tall enough for two
  rows of tiles; Viewport above it.
- World/zone: Main, Entrance Hall (default).
- State: wait until every kit asset is cooked so all thumbnails are drawn.

Captured: docs_start.c shot_assets

## start-character
- Page: start/editor-tour.
- Shows: the Character panel (closed by default:
  `kly_editor_show_panel(ed, "Character", true)`) for an entity with a
  `KlyCharacter`, its sections and sliders, the `Randomize` and `Save as
  preset` buttons and the presets list; the viewport showing the character
  standing in the Entrance Hall.
- Panels: Character docked right (its default place, in front of the
  Inspector); Viewport large.
- World/zone: Main, Entrance Hall.
- State: create an entity in the hall (`edit.create_entity`), click `Add
  character` (anchor `Add character`) in the Character panel, keep it
  selected. Frame it with `edit.focus`, or `cam()` about 3 m in front of it
  at chest height.

Captured: docs_start.c shot_character

## start-animation
- Page: start/editor-tour.
- Shows: the Animation panel with the clip `greeter_idle` selected, the
  transport at frame 15, and the Dope Sheet beside it showing the clip's
  `bone:Shoulder.euler` keys at frames 0, 30 and 60 with the time cursor at
  15; in the viewport, the greeter in its pose.
- Panels: Animation and Dope Sheet both visible in the bottom area (split
  the bottom dock or float the Dope Sheet beside Animation); Viewport.
- World/zone: Main, Entrance Hall.
- Select: the entity named `greeter` (as the `editor` shot does).
- Camera: about 4 m in front of the greeter at (14, 0.2, 14) zone-local,
  eye height 1.6 m, looking at it.

Captured: docs_start.c shot_animation

## start-tiers
- Page: start/concepts.
- Shows: the viewport only, high above the Outdoors world, showing the
  Meadow's accent-coloured core box with its dashed placement limit, the
  Full neighbours faintly tinted, and LOD zones desaturated further out,
  with the terrain and trees. The status bar with `Resident N (1 active, F
  full, L LOD)` visible.
- Panels: Viewport maximised (close or hide the others), status bar
  visible.
- World/zone: Outdoors, active the Meadow (x+0000.y+0000.z+0000).
- Camera: Outdoors cells are 64 x 32 x 64 m, so the Meadow's centre is
  zone-local (32, 0, 32); camera around (32, 110, -90) looking at it,
  pitch about -45 degrees, so the 3 x 3 block of Outdoors zones is in
  view.
- Selection: none.

Captured: docs_start.c shot_tiers

## start-code
- Page: start/editor-tour.
- Shows: a new First Person project `Lantern` with the Code panel in front
  in the centre dock, on `scripts/Spinner.c` (the template's sample
  script, its header comment, fields and both callbacks visible), the
  Code panel's header saying the scripts built, and the Problems panel in
  front in the bottom dock: `No problems: every module and script built.`
- Not the example: `kly_editor_new_project` as start-template, then wait
  for the scripts module to build (`kly_editor_modules_busy`), open the
  file with `kly_editor_open_source`, show Problems and Code.
- Panels: default layout.

Captured: docs_start.c shot_code

## start-settings
- Page: start/editor-tour.
- Shows: the Project Settings panel on the example in a wide right
  column: `Project` (Title `Jac's First Session`, Version, Folder, Start
  zone with `Use active zone` and `Play from here`, Player character, the
  two content toggles), `Game modules`, `Worlds` (Main, Outdoors, Spirit,
  each with `Settings` and `Open`, and `New World...`) and `World pairs`
  (Main and Spirit); the Entrance Hall in the viewport, the Outliner on
  the left.
- Panels: Outliner (left, 280 px), Viewport (centre), Project Settings
  (right, 540 px).
- Camera: the Entrance Hall, as start-assets.

Captured: docs_start.c shot_settings
