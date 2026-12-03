# Shots wanted by the gameplay section

Captured with `apps/screenshots` on `examples/jac` (editor at its default
layout unless a panel is named, dark theme, 1280 x 800). Every shot below
is reachable through the editor API: open the project, show panels
(`kly_editor_show_panel`), run commands (`kly_editor_run_command`), select
entities, build graphs on the open graph (`kly_editor_open_graph` plus the
`kly_graph_*` calls).

## gameplay-console-unknown

- Page: gameplay/first-module
- Shows: the Console panel right after opening `examples/jac`, listing the
  warnings `skipping unknown component "JacGreeter"` and `... "JacDoor"` the
  editor logs because it doesn't load game modules.
- Panels: Console open and tall enough for the warnings (scrolled to them);
  Viewport, Outliner and Inspector at their default places.
- World / zone: Main, active zone `x+0000.y+0000.z+0000` (Entrance Hall).
- Selection: the entity named `greeter` (GUID 5350631499571922176), so the
  Inspector shows its components without `JacGreeter`.
- Camera: the editor's default camera for the zone.

Captured: docs_gameplay.c shot_console_unknown

## gameplay-play-running

- Page: gameplay/hot-reload
- Shows: play mode running the example: the Play panel in state `Running`
  with its profiler plot and the Stop / Pause / Step buttons, the toast
  `Hot reload: jac_game loaded`, and the Console lines `[play] built game
  module jac_game (...)` and `[play] [info] ... jac_game generation 1 loaded`
  (whatever form the forwarded log line takes).
- Panels: Play and Console visible; Viewport showing the play image.
- How: open `examples/jac`, run the command `play.start`, wait until
  `kly_editor_play_state` is Running (needs `zig` on PATH and
  `KLY_INCLUDE_DIR` or `<prefix>/include`), capture.
- World / zone: Main, Entrance Hall active.

Captured: docs_gameplay.c shot_play_running

## gameplay-extensions-panel

- Page: gameplay/extensions
- Shows: the Extensions panel with the example extension loaded from
  `<prefix>/extensions`: the line `libkly_ext_example (generation 1)` (on
  Windows `kly_ext_example`), its path under it, and the "Asset types" list
  with the Quest swatch (`.kquest`).
- Panels: Extensions, docked where the default layout puts it, made large
  enough to show the asset types.
- World / zone: Main, Entrance Hall active. No selection.

Captured: docs_gameplay.c shot_extensions_panel

## gameplay-quest-browser

- Page: gameplay/extensions
- Shows: the example extension's "Quest Browser" panel: heading "Quests",
  "Example extension, generation 1", the "New quest graph" button, the
  counter line and the "Bump counter (undoable)" button.
- How: run the command `quest.bump` once before capturing so the counter
  reads 1, and show the Edit menu's undo entry if the capture can open menus
  (optional).
- Panels: Quest Browser visible (it opens on load), docked beside the
  Inspector or floating near it.

Captured: docs_gameplay.c shot_quest_browser

## gameplay-quest-graph and gameplay-quest-graph-error

- Page: gameplay/extensions (a `:::compare` pair)
- Shows: the Graph panel on a new quest graph. In `gameplay-quest-graph-error`
  the graph has Objective, Reward and End nodes only, linked: the toolbar
  shows its error count (expected `2 error(s)`: the rule "a quest needs a
  Start node" and the Objective's unlinked required `prev` pin). In
  `gameplay-quest-graph` a Start node is added in front and linked: Start
  `next` -> Objective `prev`, Objective `next` -> Reward `prev`, Reward
  `next` -> End `prev`; the toolbar reads `valid`.
- How: run the command `quest.new` (Tools > New Quest Graph), then add the
  nodes on `kly_editor_open_graph(ed)` with the graph API at the same
  positions in both captures (left to right, 220 px apart); select the
  Objective node in both.
- Panels: Graph panel large (it opens and takes focus when the graph is
  created).

Captured: docs_gameplay.c quest_graph
