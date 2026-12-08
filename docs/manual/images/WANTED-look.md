# Wanted shots: look (Bronze and Gold)

Shots the look/ pages need that are not captured yet. Each is framed in `examples/jac`.

## look-shader-inspector-material
- Shows: the Inspector with the Entrance Hall's portal frame selected; its Static Mesh component (KlyStaticMesh) expanded, the **Material** field reading materials/portal_glow.kmat.
- Panels: Viewport, Outliner, Inspector (default layout).
- Selection: entity `portal_to_meadow` (world Main, zone x+0000.y+0000.z+0000, GUID 5350631499571921664).
- Camera: framed on the portal (Edit > Focus Selection / F), so the glowing frame is visible in the viewport.
- UI state: no play session; Shader Graph panel closed.
- Recapture after UI changes: the material field now has its pencil (edit) button beside the picker.
- Captured: docs_look.c shot_shader_inspector

## look-sky-preview-off
- Shows: the Meadow in the editor viewport with the sky preview off (theme background behind terrain and trees).
- Panels: Viewport (others may be in the default layout).
- World/zone: Outdoors, active zone x+0000.y+0000.z+0000; camera standing near the pond (~32, 2, 40) looking towards +Z/the horizon so plenty of sky is in frame.
- UI state: viewport toolbar sky toggle (anchor `viewport.sky`) off. Nothing selected.
- Recapture after UI changes: the viewport now draws the world's fog and full grade (LUT included), like the game.
- Captured: docs_look.c shot_sky_preview

## look-sky-preview-on
- Same camera, world, zone and layout as look-sky-preview-off, with the viewport sky toggle (anchor `viewport.sky`) clicked on, so the procedural sky and clouds show behind the scene. Pair for `:::compare`.
- Captured: docs_look.c shot_sky_preview

## look-sky-celestial-earth
- Page: look/sky
- Shows: the Meadow at night under Earth's sky (Greenwich, 2024-03-17 21:00 UTC): the first-quarter Moon high in the south-west, stars around it, the trees dark below; the Environment panel open on its **Suns, moons and stars** section.
- World/zone: Outdoors, active zone x+0000.y+0000.z+0000; camera at (30, 2, 44) looking up towards (20, 16, 54).
- State: the world's environment with the Earth preset at that date (set through kly_editor_set_environment); viewport sky shown.
- Captured: docs_look.c shot_sky_celestial

## look-sky-celestial-plane
- Same editor session as look-sky-celestial-earth, after clicking the **Lattice plane, three moons** preset: the preview 0.3 of a day after the start (evening), the camera towards the sunset (10, 7, 46): low suns of the lattice, the moons above.
- Captured: docs_look.c shot_sky_celestial

## look-lights-selected
- Page: look/lights
- Shows: the Entrance Hall in the editor with the sitting-room pendant lamp selected: its warm star marker and its 10 m range drawn as three dashed circles in the viewport; the Inspector showing Transform, Light (Type **Point**, Intensity 14, Range 10, Shadows ticked, Color 1.0 0.7 0.42) and Static Mesh, by their readable names.
- Panels: Viewport, Outliner, Inspector.
- Selection: entity `hall_lamp_2` (world Main, zone x+0000.y+0000.z+0000, pos 19.5 2.9 23.6, GUID 5350631499571922690).
- Camera: inside the hall at about eye height, a few metres back from the lamp, looking at it so the circles and the furniture under it are in view.
- UI state: no play session. The viewport is lit by the scene's lamps (Environment panel: **Light the viewport with the scene's lights**, on by default), so the sitting room shows the lamp's warm light and shadows.
- Recapture after UI changes: the viewport now lights the scene with its KlyLights.
- Captured: docs_look.c shot_lights_selected

## look-characters-panel

- Shows: the Character panel with a freshly added default character: the "Character asset | new character name | + New Character" row and the **Seed** field at the top, the toolbar (Randomize, preset name field, Save as preset, "Presets:" with the `jac` button), the front preview of the character, and the Body section open with its sliders; the viewport beside it showing the same character standing in the room.
- Panels: Viewport, Outliner, Inspector, Character (open it with `kly_editor_show_panel(ed, "Character", true)`; it is closed by default).
- World/zone/camera: examples/jac, world Main, zone `x+0000.y+0000.z+0000` (Entrance Hall), the editor camera's default view of the sitting room.
- State: run the command `edit.create_entity` (Edit > Create Entity) so a new entity named `Entity` is created 10 m in front of the camera and selected; then click the widget labelled `Add character` in the Character panel. Wait for the character base (loaded from the install or `KLY_CHAR_BASE_DIR`) and the bake so the preview and viewport show the real character, not the stand-in. Expand the `Body` section header if it isn't open.
- Captured: docs_look.c shot_characters

## look-characters-randomized

- Shows: the same view as `look-characters-panel` after one click on `Randomize` (the after half of a :::compare with look-characters-panel).
- Panels: as look-characters-panel.
- World/zone/camera: identical framing and panel layout to look-characters-panel, so the compare slider lines up.
- State: from the look-characters-panel state, click the widget labelled `Randomize` once and wait for the re-bake (and its refinement) before capturing.
- Captured: docs_look.c shot_characters

## look-character-panel-face, look-character-panel-hair, look-character-panel-clothing, look-character-panel-parts

- Pages: look/characters (face, hair, clothing), look/character-panel (parts).
- Shows: the Character panel on Jac, scrolled with the mouse wheel so a section is at the top: `-face` the Face section (its five sliders) with Eyes, Brows and Nose below; `-hair` the Hair section (Length to Eyebrows, Hair style, Facial hair, Dyed hair, Dye colour); `-clothing` the Clothing section with T-shirt, Trousers and Shoes ticked and their colour and fabric rows; `-parts` the Parts section with Horns ticked (Horns length, Horns curl, Horns colour) and the Wear list below.
- Panels: default layout, Character open (`kly_editor_show_panel`).
- World/zone/camera: Main, zone `x+0000.y+0000.z+0000`; an entity created at (17, 0.2, 14), the viewport framing it from 3 m in front at chest height, as walkthrough-character-panel.
- State: **Add character**, then the `jac` preset; for `-parts` the `horns` part added (`kly_char_add_part`). Scrolled until the row `Face width`, `Length`, `T-shirt` or `Parts` is just under the panel's top (`panel_section`).
- Captured: docs_look.c panel_section

## look-characters-parts

- Page: look/characters.
- Shows: four copies of Jac in the Meadow, each with one part: Pointed ears, Horns, Goat legs (hooves, trousers ending at the knee, no shoes) and a Tail (the last turned to show it from the side). Full bodies, standing (the lineup's stand clip).
- World/zone/camera: Outdoors, zone `x+0000.y+0000.z+0000`; people at x 30.6 to 33.45, z 30, facing +z; camera at (32, 1.3, 34.4) looking at (32, 0.95, 30), 38 degree field of view. 1280 x 720.
- Captured: docs_look.c shot_parts

## look-characters-wear

- Page: look/characters.
- Shows: three copies of Jac in the Meadow in worn items: the casual suit with short hair and shoes, the sports suit with the bob and shoes, and Jac's own clothes with long hair.
- World/zone/camera: as look-characters-parts, three people at x 31.1, 32, 32.9; camera at (32, 1.3, 33.9).
- Captured: docs_look.c shot_wear

## look-characters-expressions

- Page: look/characters.
- Shows: four copies of Jac in the rest pose, faces close up: neutral, smile, surprise, blink, with the morph weights the player creator's preview uses for its Expression buttons (`kly_anim_set_morph`).
- World/zone/camera: Outdoors, people 0.6 m apart from x 31.1, z 30; camera at (32, 1.52, 31.55) looking at (32, 1.5, 30), 36 degrees. 1280 x 480.
- Captured: docs_look.c shot_expressions

## look-characters-game-creator

- Page: look/characters.
- Shows: the player's character creator over the game, opened as `kly_open_character_creator` opens it (`kly_runtime_char_creator` on the player), on its Body tab, with Jac in the Entrance Hall behind it.
- World/zone: the game started in the Entrance Hall (`wt_game`), 6 s past the intro, Jac placed at (19, 0.2, 17) facing +x.
- Captured: docs_look.c shot_game_creator

## look-blender-animated-entity

- Shows: the Inspector with the `swing_door` entity selected, its Transform, Anim Rig (Skeleton picker), Anim Player (Clip, Speed 0.5, Playing, Loop) and Skinned Mesh components visible by their readable names; the viewport showing the swinging door in the Entrance Hall.
- Panels: Viewport, Outliner, Inspector.
- World/zone/camera: examples/jac, world Main, zone `x+0000.y+0000.z+0000`; select the entity named `swing_door` (zone position 6.0 0.2 14.0) and focus the camera on it (`edit.focus`, F) so the door is in view.
- State: no play session; Inspector scrolled so the three animation components are on screen.
- Captured: docs_look.c shot_blender_animated

## look-anim-graphs-greeter

- Page: look/anim-graphs
- Shows: the Graph panel with `anim/greeter.kgraph` open, its live debug showing the `wave` state, the idle -> wave transition and the 1D blend tree highlighted; the Anim Graphs panel beside it with the preview on, its name box (`agraph.name`) and **New Animation Graph** button (`agraph.new`) at the top.
- Panels open: Viewport, Graph, Anim Graphs, Animation (transport), Inspector.
- Selection: entity `greeter` (Main world, zone x+0000.y+0000.z+0000, the Entrance Hall).
- Camera: viewport framing the greeter (zone-local about (14, 1, 14)) from the front, 3-4 m away.
- UI state: in Anim Graphs click `agraph.edit.anim/greeter.kgraph`, then `agraph.compile`, tick `agraph.preview`; set parameters with kly_editor_anim_graph_param(ed, "near", 1) and ("distance", 4); start the Animation transport (anim.play command) and advance about 1 s so the transition has finished and the greeter is mid-wave.
- Recapture after UI changes: named nodes now show their name as the title with their kind dimmed beside it (`idle` State, `near` Parameter); the Anim Graphs list holds animation graphs only.
- Captured: docs_look.c shot_anim_graphs_greeter

## look-cutscenes-cameras

- Page: look/cutscenes
- Shows: camera gizmos in the viewport: the intro camera's frustum on its dolly track (the curve from (21, 2.6, 22) to (16.8, 1.9, 17.2)) with a line to the greeter, and the player camera's frustum; the Cameras panel listing `player_camera` and `intro_camera` with their Look through buttons.
- Panels open: Viewport, Cameras, Outliner.
- Selection: `intro_camera` (Main world, zone x+0000.y+0000.z+0000).
- Camera: free viewport camera above and behind the dolly track, e.g. eye at zone-local (24, 5, 25) looking at (16, 1, 16).
- UI state: `cam.gizmos` (Show camera gizmos) ticked; no Look through active; Timeline's Preview cameras off.
- Captured: docs_look.c shot_cutscenes_cameras (from under the ceiling)

## look-cutscenes-timeline-inspector

- Page: look/cutscenes
- Shows: the Timeline panel on the intro timeline with the camera clip `dolly` on the "Shots" track selected; the inspector column on the right with the clip's fields (name, start, duration, ease in / ease in curve, ease out 1.5 / ease out curve Smooth, camera intro_camera) and, below, **Director bindings** (brain -> main_camera, greeter -> greeter); tracks and ruler on the left.
- Panels: the default layout, 1600 x 900, with the Timeline docked where the Viewport is (a tab beside it) so the inspector column has room.
- Selection: the director `intro` (world Main, zone x+0000.y+0000.z+0000, GUID 0x4a41430000000603), so the panel opens its timeline.
- UI state: `kly_editor_anim_set_time(ed, 1.6f)`; `kly_editor_timeline_select(ed, 0, 0, -1)` (track 0 "Shots", clip 0); Preview cameras off. The guide's own "greeting" timeline isn't in the example, so the intro stands in.
- Captured: docs_look.c shot_timeline_inspector

## look-cutscenes-timeline-new

- Page: look/cutscenes
- Shows: the Timeline panel's **+ New** popup open: the name field reading `greeting`, **With a director entity playing it** ticked, **Play on start (else a script starts it with kly_play)** unticked, and the **Create** button.
- Panels: as look-cutscenes-timeline-inspector (Timeline docked where the Viewport is).
- Selection: the director `intro`, so the panel shows the intro behind the popup.
- UI state: the panel's new-timeline fields set (name `greeting`, director on, Play on start off), then a click on `tl.new`.
- Captured: docs_look.c shot_timeline_new

## look-hud-example

- Page: look/hud
- Shows: the game (runtime, not the editor) in the Entrance Hall after the intro has finished, with the example's HUD in the top-left: `Health 100`, `Deaths 0` and the credits line.
- Needs: a runtime capture with the game UI on (KlyRuntimeDesc.ui = true) and the game modules built (build_modules, KLY_INCLUDE_DIR) so `player.JacVitals` resolves; run past the 5 s intro (about 360 ticks). The editor's Play mode has no game UI, so this can't come from the editor.
- Camera: view 0 following `main_camera` (the player camera behind Jac).
- Captured: docs_look.c shot_hud

## look-hud-before

- Page: look/hud (compare, before)
- Same capture as look-hud-example (may be the same image).
- Captured: docs_look.c shot_hud

## look-hud-after

- Page: look/hud (compare, after)
- Shows: the same view and tick as look-hud-before, with the HUD the guide's steps make: `ui/hud.kui` with `Tired` and `You died` warnings (bound with bind-prop `visible`) after `#deaths`, then a `meter` row (`Stamina` label, a slider bound to `player.Stamina.value` with bind-prop `value`, width 160) before `#credits`; `ui/hud.kstyle` with the four rules of the guide's table; the script `scripts/Stamina.c` from docs/manual/snippets/look-hud-stamina.c. The bar part-empty after Jac walks for 1.5 s.
- Needs: as look-hud-example (game UI on, scripts built), on the example's copy (put back after).
- Captured: docs_look.c shot_hud_after

## look-blender-location

- Page: look/blender
- Shows: the **Blender Location** dialog over the editor: the line ".blend files in assets/ are exported through Blender. Leave the path empty to find it.", the path field (its hint the Blender found, or "not found: type its path"), **Detect**, the `Using ...` or `Blender not found` line, **Save** and **Cancel**.
- Panels: default layout behind the dialog; examples/jac, world Main, zone x+0000.y+0000.z+0000.
- State: run the command `tools.blender` (Tools > Blender Location...).
- Captured: docs_look.c shot_blender_location

## look-blender-imported

- Page: look/blender
- Shows: the kit's crate model placed on the floor of the Entrance Hall's sitting room and selected (its gizmo and the Inspector's Transform and Static Mesh); the Assets panel open on the `kit` folder with `crate.gltf` selected, its details (GUID, Type Model, Cook Cooked, Path, Rename / Move, Reimport, Open) showing.
- Panels: Viewport, Outliner, Inspector, Assets.
- State: `kly_editor_place_asset` with `kit/crate.gltf` at zone position (17, 0.2, 14); double-click the folder tile `assets.folder.kit`, click `asset.kit/crate.gltf`. Camera from (17, 1.8, 11) towards (17, 0.6, 14).
- Captured: docs_look.c shot_blender_imported

## look-blender-part

- Page: look/blender-parts
- Shows: the Character panel scrolled to its **Parts** section on a new default character: **Horns** ticked with the **Horns length** and **Horns curl** sliders and **Horns colour**, and **Pointed ears**, **Tail** and **Goat legs** listed with their kinds (`Add-on`, `Replaces ear l`, ...); the character in the viewport wearing the horns.
- Panels: Viewport, Outliner, Inspector, Character.
- State: as look-characters-panel (an entity at (17, 0.2, 14), **Add character**), then `kly_char_add_part(..., "horns")`; the Character panel scrolled until the Parts header is near its top. Needs the character base (the install's or `KLY_CHAR_BASE_DIR`).
- Captured: docs_look.c shot_blender_part

## look-blender-wear

- Page: look/blender-clothes
- Shows: the Character panel scrolled to its **Wear** section: **Female sportsuit 01** and **Shoes 02** ticked, each with its tint, the hair items listed as `Hair`; the character in the viewport dressed in them.
- Panels and state: as look-blender-part, with `kly_char_add_wear` for `female_sportsuit01` and `shoes02` instead of the part, scrolled to Wear.
- Captured: docs_look.c shot_blender_wear

## look-shader-graph-editor

- Page: look/shader-graphs
- Shows: the Graph panel on `materials/portal_glow.kgraph` (the `glow` and `pulse_rate` parameters, Time, the `pulse` subgraph, the Custom Slang bands, the Multiply nodes and the PBR Output) with a swatch under each node and the minimap; the Shader Graph panel beside it with **Compile**, **Live**, the status, the preview sphere and Parameters.
- Panels: Graph (the Viewport hidden: they share a dock), Shader Graph, Outliner, Inspector.
- State: `kly_editor_shader_graph_open`, compiled when `KLY_SLANGC` is set, node previews waited for.
- Recapture once previews render offscreen: the Shader Graph panel's preview sphere and the GPU node swatches (Time, the subgraph, Custom Slang) are still empty in the capture.
- Captured: docs_look.c shot_shader_graph_editor

## look-shader-node-menu

- Page: look/shader-graphs
- Shows: as look-shader-graph-editor, with the **Add node** search open on empty canvas (a right click left of the minimap): the search box and the first categories (Input, Constant, Parameter) with their nodes.
- Captured: docs_look.c shot_shader_node_menu

## look-shader-material-panel

- Page: look/shader-graphs
- Shows: the Material panel on `materials/portal_glow.kmat`: **New material**, the material picker, GUID, **Shader graph** (portal_glow.kgraph), **Edit graph**, the Sphere / Plane / Cube radios and the preview, and the `glow` and `pulse_rate` parameters; the viewport behind framing the portal with the frame selected.
- Panels: Viewport, Outliner, Inspector, Material.
- State: `kly_editor_material_open` on the material's GUID; portal_to_meadow selected; camera as look-shader-inspector-material.
- Recapture once previews render offscreen: the preview still reads "Rendering preview..." in the capture.
- Captured: docs_look.c shot_shader_material_panel
