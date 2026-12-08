# Shots wanted by the gameplay section

Captured with `apps/screenshots` on `examples/jac` (editor at its default
layout unless a panel is named, dark theme, 1600 x 900). Every shot below
is reachable through the editor API: open the project, show panels
(`kly_editor_show_panel`), run commands (`kly_editor_run_command`), select
entities, build graphs on the open graph (`kly_editor_open_graph` plus the
`kly_graph_*` calls).

## gameplay-code-panel

- Page: gameplay/first-module (the result, at the top)
- Shows: the bobbing crate selected in the Entrance Hall; the Inspector with
  its `Bobber` component (Height 0.5, Period 2) and the **Edit Script**
  button on its header; the Code panel along the bottom on
  `scripts/Bobber.c` (the snippet's `script` region), its header reading
  *Built: hot reloaded*.
- How: before opening, append the crate (GUID 7310000000000000001,
  `crate.gltf`, KlyDynamic, `Bobber height=0.5 period=2.0`) to the hall's
  zone file and write `scripts/Bobber.c` from the snippet; open, wait for
  the scripts module (`kly_editor_modules_busy`), select the crate,
  `kly_editor_code_open` on the file. Restore the zone file and remove the
  script afterwards (the copy is shared by later shots).
- Panels: Outliner left, Viewport, Inspector right, Code in the bottom dock.

Captured: docs_gameplay.c shot_code_panel

## gameplay-new-script

- Page: gameplay/first-module
- Shows: the Inspector's Add Component popup in New Script mode: *New
  script*, the name `Bobber`, `scripts/Bobber.c` under it, **Create and
  Add** and **Cancel**, over the crate (without Bobber) selected.
- How: as gameplay-code-panel without the script; click `Add Component`,
  then its `New Script...` item (the popup stays open as the name field),
  and set the name `Bobber` (`new_script`). Don't create it.

Captured: docs_gameplay.c shot_new_script

## gameplay-problems

- Page: gameplay/first-module
- Shows: a compile error: the Problems panel listing
  `scripts/Bobber.c:LINE: ...` (expected ';'), the Code panel large on the
  file with the line marked (squiggle, gutter dot) and the header *Build
  failed: 1 error*.
- How: as gameplay-code-panel with the `;` after `base_y = ...pos.y`
  removed from the script; the build fails, the last good version is none
  (the component is kept unread). Open the file at the broken line.
- Panels: Code in the centre, Outliner left, Inspector right, Problems in
  the bottom dock.

Captured: docs_gameplay.c shot_problems

## gameplay-play-running

- Page: gameplay/hot-reload
- Shows: play mode running the example: the Play panel in state `Running`
  with its profiler plot and the Stop / Pause / Step buttons, the toast
  `Hot reload: scripts loaded`, and the Console with the play session's
  lines (the scripts module built and loaded).
- Panels: Play and Console visible; Viewport showing the play image.
- How: open `examples/jac`, run the command `play.start`, wait until
  `kly_editor_play_state` is Running (needs `zig` on PATH and
  `KLY_INCLUDE_DIR` or `<prefix>/include`), capture.
- World / zone: Main, Entrance Hall active.

Captured: docs_gameplay.c shot_play_running

## gameplay-new-script-dialog

- Page: gameplay/components
- Shows: the New Script dialog (File > New Script...) over the editor:
  the radios `Script (.c)` / `Header (.h)` with Header picked, the name
  `score`, `scripts/score.h` under it, **Create** and **Cancel**.
- How: as gameplay-new-script (no script on the crate);
  `kly_editor_new_script_dialog(ed, true)`, then the name in
  `new_source`. Don't create it.
- Panels: Outliner left, Viewport, Inspector right, Code in the bottom
  dock.

Captured: docs_gameplay.c shot_new_script_dialog

## gameplay-replay-verified

- Page: gameplay/replays
- Shows: the Play panel after a replay of the example verified and the
  session stopped: Play, Record and Replay, and under them the status
  *Replay verified: N ticks match the recording*; the viewport on the
  furnished Entrance Hall from near its door; the Console with the
  `[play]` lines.
- How: open `examples/jac` (Entrance Hall active),
  `kly_editor_play_record`, run about 180 ticks, stop, then
  `kly_editor_play_replay`, wait for the replay status
  (`kly_editor_play_replay_status`) to say it verified, stop, and frame
  the hall (eye 16, 2.2, 18 looking at 7, 0.9, 9).
- Panels: as gameplay-play-running.

Captured: docs_gameplay.c shot_replay_verified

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

## gameplay-prefabs-create

- Page: gameplay/prefabs (Make a prefab)
- Shows: two crates stacked in the Entrance Hall, `crate_stack` with
  `lid` as its child, selected; the **Create Prefab** dialog over the
  editor with the path `prefabs/crate_stack.kprefab`, **Create** and
  **Cancel**.
- How: place `kit/crate.gltf` twice (`kly_editor_place_asset`), name and
  parent them, select the bottom one, `ed_prefab_create_dialog`. Don't
  create it.
- Panels: Outliner left, Viewport, Inspector right, Assets in the bottom
  dock.

Captured: docs_gameplay.c shot_prefab_create

## gameplay-prefabs-override

- Page: gameplay/prefabs (Overrides)
- Shows: the crate stack made a prefab and a second instance placed beside
  it, its lid turned; the lid selected, the Inspector's prefab bar (*Prefab
  prefabs/crate_stack.kprefab*, *Part of an instance; 1 override on this
  entity*, Select Root, Open, Apply, Revert All, Unpack), the Transform's
  **Revert** and the rotation's revert arrow; the Assets panel on the
  `prefabs` folder.
- How: as gameplay-prefabs-create, then `kly_editor_create_prefab`,
  `kly_editor_place_prefab`, and the lid's rotation set with
  `kly_undo_set_field`. The prefab folder is removed afterwards.
- Panels: as gameplay-prefabs-create.

Captured: docs_gameplay.c shot_prefab_override
