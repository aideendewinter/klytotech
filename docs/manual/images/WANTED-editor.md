# Wanted shots: editor (The Workbench)

Shots the editor/ reference pages need. Each is framed in `examples/jac`
(apps/screenshots copies it to a temporary directory, so edits made for a
shot never reach the repository). Editor shots: 1600 × 900, through
`editor_open` with a layout written to `.klyto/editor_layout.kdl`,
`kly_editor_set_active_zone`, `kly_editor_show_panel`, `click(label or
anchor)` and `cam()`. Main shots view the Entrance Hall; Outdoors shots
open on the Meadow (`w:Outdoors/x+0000.y+0000.z+0000`) as the start zone.

## editor-layout
- Page: editor/layout.
- Shows: the whole window in the default layout: menu bar, toolbar with the
  breadcrumb, Outliner, Viewport, Inspector, the bottom tabs, status bar.
- World/zone: Main, Entrance Hall. Selection: `portal_to_meadow`.

Captured: docs_editor.c shot_layout

## editor-menus
- Page: editor/menus. Shows: the File menu open over the default layout.

Captured: docs_editor.c shot_menus

## editor-shortcuts
- Page: editor/shortcuts. Shows: the Tools menu open, its shortcuts on the right.

Captured: docs_editor.c shot_shortcuts

## editor-undo
- Page: editor/undo. Shows: the Edit menu open: Undo Ctrl+Z, Redo Ctrl+Y,
  Undo History....

Captured: docs_editor.c shot_undo

## editor-history
- Page: editor/undo. Shows: Outliner (left), Viewport on the Entrance Hall,
  History (right) after Create Lantern, a move, Rename (Hall
  Lantern) and a second move that was undone: that step greyed, Rename
  highlighted.

Captured: docs_editor.c shot_history

## editor-about
- Page: editor/welcome. Shows: Help > About over the default layout
  (`kly_editor_show_about(ed, true)`).

Captured: docs_editor.c shot_about

## editor-viewport
- Page: editor/viewport.
- Shows: the Viewport alone, with its toolbar, `portal_to_meadow` selected
  and the Move gizmo on it, the grid and the active zone's outline.

Captured: docs_editor.c shot_viewport

## editor-outliner
- Page: editor/outliner.
- Shows: Outliner on the left with the Entrance Hall's tree, `portal_to_meadow`
  selected and highlighted; Viewport; Inspector on the right.

Captured: docs_editor.c shot_outliner

## editor-inspector
- Page: editor/inspector.
- Shows: Outliner, Viewport, and the Inspector on `portal_to_meadow`
  (GUID 5350631499571921664): its Portal component with the linked zone,
  and **Add Component** at the bottom.

Captured: docs_editor.c shot_inspector

## editor-assets
- Page: editor/assets.
- Shows: Assets along the bottom on `assets/kit` (anchor
  `assets.folder.kit`) with thumbnails, the crate (`asset.kit/crate.gltf`)
  selected and its details.

Captured: docs_editor.c shot_assets

## editor-zones
- Page: editor/zones.
- Shows: Zone Map (top left) centred with **Active**, Zone Settings (bottom
  left) for the Entrance Hall, Viewport on the right.

Captured: docs_editor.c shot_zones

## editor-portals
- Page: editor/portals.
- Shows: `portal_to_meadow` selected, its Portal fields in the Inspector
  on the right, and the Links panel along the bottom listing the example's
  portal links and zone links.

Captured: docs_editor.c shot_portals

## editor-terrain
- Page: editor/terrain.
- Shows: Terrain along the bottom with **Raise** selected and its brush
  settings, the brush ring over the Meadow in the viewport.

Captured: docs_editor.c shot_terrain

## editor-foliage
- Page: editor/foliage.
- Shows: Foliage on the right with a plant type selected (anchor
  `foliage.type.1`), the Meadow's grass and plants in the viewport.

Captured: docs_editor.c shot_foliage

## editor-water
- Page: editor/water.
- Shows: Environment on the right scrolled down to **Wind** and **Ocean**,
  the Meadow's pond in the viewport.

Captured: docs_editor.c shot_water

## editor-environment
- Page: editor/environment.
- Shows: Environment on the right at its top (World, the viewport switches,
  Sky), the viewport's sky preview on (anchor `viewport.sky`) looking over
  the Meadow at the sky.

Captured: docs_editor.c shot_environment

## editor-build
- Page: editor/build.
- Shows: Tileset on the right, Build along the bottom with the **Room** tool
  selected, the Main world's rooms from above.

Captured: docs_editor.c shot_build

## editor-effects
- Page: editor/effects.
- Shows: Effects on the right on `fx/shift_death.kfx`, the preview at
  u = 0.5 over the Entrance Hall.

Captured: docs_editor.c shot_effects

## editor-generators
- Page: editor/generators.
- Shows: Zone Settings on the left with **Generated in the game** and
  **Generate**, World Settings on the right scrolled to **Generators** with
  a `pillars` generator (`pillars=12 size=32.0`, added to the copy through
  `kly_editor_world_set_generator`).

Captured: docs_editor.c shot_generators

## Reused
- editor/welcome: `start-welcome`, `start-new-project` (docs_start.c).
- editor/play: `gameplay-play-running` (docs_gameplay.c).

## Still wanted
- editor-play-stopped: the Play panel stopped after a recorded session,
  with **Replay** enabled and *Recorded N ticks: Replay plays them again*.
  Needs a play child (KLY_DOCS_PLAY_CHILD, as in docs_gameplay.c).
- editor-welcome-recent: the welcome screen with several recent projects
  and the right-click menu on one.

## editor-sound-emitter
- Page: gameplay/sounds.
- Shows: Outliner, Viewport and Inspector; a Sound Emitter on `hall_hum`
  in the Entrance Hall (made by the shot, with its own tone
  `sounds/hall_hum.wav`, both removed afterwards), selected: the
  Inspector's Sound Emitter fields, the viewport's 2 m and 6 m spheres.

Captured: docs_editor.c shot_sound_emitter
