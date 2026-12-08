# Shots wanted by the editor-tools section

Captured with `apps/screenshots` (`docs_tools.c`) on `examples/jac`: the
editor at its default layout in the Main world (dark theme, 1600 x 900)
unless a shot moves a panel into the viewport's dock ("big") for room.
The pages Play, Extensions and Problems reuse gameplay-play-running,
gameplay-extensions-panel and gameplay-problems (WANTED-gameplay.md);
gameplay/input uses tools-input-map.

## tools-code
- Page: editor-tools/code
- Shows: the Code panel on `scripts/JacDoor.c`, the build status *Built: hot reloaded*.
- How: wait for the scripts module (`kly_editor_modules_wait`), `kly_editor_code_open` on the file at line 1.

Captured: docs_tools.c shot_code

## tools-console
- Page: editor-tools/console
- Shows: the Console after the example opened and its scripts built.
- How: show the Console, wait for the scripts module.

Captured: docs_tools.c shot_console

## tools-input-map
- Pages: editor-tools/input-map, gameplay/input
- Shows: the Input Map with `move_x` open (keys D, A at scale -1, gamepad axis left_x).
- How: show the panel, click `input.move_x`.

Captured: docs_tools.c shot_input_map

## tools-prompt-unsaved
- Page: editor-tools/prompts
- Shows: the Unsaved changes prompt, Save / Discard / Cancel.
- How: `kly_editor_create_entity` in the hall, then `kly_editor_request_close_project`.

Captured: docs_tools.c shot_prompt_unsaved

## tools-preferences
- Page: editor-tools/preferences
- Shows: the light theme, the Code panel on JacDoor.c with Code editor settings open, An external editor picked.
- How: `view.toggle_theme`, open the file, click `code.settings.button`, then `code.settings.external`.

Captured: docs_tools.c shot_preferences

## tools-menus
- Page: editor-tools/menus
- Shows: the Play menu open.
- How: open the menu bar's Play menu. `click(e, "Play")` hits the toolbar's Play button instead (it starts play), so the menu needs its own anchor or a click at the menu bar's position.

Not captured yet (the page has no shot until then): docs_tools.c shot_menus is wrong as written.

## tools-ui-layout
- Page: editor-tools/ui-layout
- Shows: UI Layout on `ui/hud.kui` with the `health` text selected (Binding and Style sections), UI Preview beside the viewport.
- How: `kly_editor_ui_open_file`, `kly_editor_layout_select(kly_editor_layout_by_id("health"))`, show UI Preview.

Captured: docs_tools.c shot_ui_layout

## tools-build-game
- Page: editor-tools/build-game
- Shows: the Build Game panel idle.

Captured: docs_tools.c shot_build_game

## tools-project-settings
- Page: editor-tools/project-settings
- Shows: Project Settings (big): Project, Streaming, Default player settings, Game modules, Worlds, World pairs.

Captured: docs_tools.c shot_project_settings

## tools-animation, tools-dope-sheet, tools-graph-editor
- Pages: editor-tools/animation, dope-sheet, graph-editor
- Shows: the greeter selected, `greeter_idle` open at frame 15; the Animation panel (viewport on the greeter), the Dope Sheet (big), the Graph Editor (big).

Captured: docs_tools.c shot_animation, shot_dope_sheet, shot_graph_editor

## tools-timeline
- Page: editor-tools/timeline
- Shows: the Timeline (big) on the intro director at 1.6 s.

Captured: docs_tools.c shot_timeline

## tools-pose-mode
- Page: editor-tools/pose-mode
- Shows: pose mode on the greeter at frame 15, Shoulder selected, rotate gizmo, onion skins 2 before and after every 5 frames.

Captured: docs_tools.c shot_pose_mode

## tools-rig-setup
- Page: editor-tools/rig-setup
- Shows: Rig Setup on the greeter after **New rig setup** and **Add constraint** (IK on Shoulder).
- How: pose mode, select Shoulder, click `rig.new` then `rig.add_con`.

Captured: docs_tools.c shot_rig_setup

## tools-splines
- Page: editor-tools/splines
- Shows: `anim/intro_dolly.kspline` open with Edit points on, seen over the hall.

Captured: docs_tools.c shot_splines

## tools-cameras
- Page: editor-tools/cameras
- Shows: `intro_camera` selected, camera gizmos on, from behind the player start.

Captured: docs_tools.c shot_cameras

## tools-anim-graphs
- Page: editor-tools/anim-graphs
- Shows: the greeter selected, `anim/greeter.kgraph` opened with Edit and compiled.

Captured: docs_tools.c shot_anim_graphs
