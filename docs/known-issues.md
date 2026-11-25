# Known issues and open work

What v1 does not do yet, and design concerns found in review that were not
fixed. Each item names where it lives. Fixed bugs are in the git history.

## Not implemented yet

**Shader graphs** (`include/kly/shader_graph.h`, `engine/shadergraph/`, `ed_shader.c`)
- Meshes have one UV set and no vertex colours: the UV node's second set
  reads the first, and Vertex Color is white.
- Materials apply per mesh entity (`KlyStaticMesh.material`, every
  submesh); glTF materials can't name a .kmat, tiles and terrain use the
  built-in shaders, and skinned meshes and characters don't take material
  overrides yet.
- Exact constant folding stops at transcendental functions (left to
  slangc), and partially constant expressions (a remap with constant
  ranges) are emitted unsimplified.
- Vertex offsets are evaluated at the current time for both ends of a
  motion vector, so animated offsets (waves) leave no motion blur or TAA
  reprojection of their own.
- HLOD atlases and thumbnails bake a shader-graph material's fallback
  factors, not its shader.
- Node previews evaluate on the CPU (no textures, custom code, subgraph
  instances or derivatives); the material preview has no custom meshes.
- The runtime swaps recooked graphs' shaders but keeps loaded zones'
  parameter blocks: .kmat edits reach zones loaded afterwards (the editor
  applies them live).
- Graph cooks run slangc in the database's jobs; a project copied without
  .klyto recompiles every graph once (about a second each).

**Rendering**
- Mesh LODs cover instanced meshes; merged (single-use) geometry relies on HLODs.
- HLOD atlases don't bake emission; alpha-blended sources keep their own materials.
- The DLSS and XeSS options of `render.aa.upscaler` upscale bilinearly (only
  the built-in FSR-style upscaler is implemented).
- Texture streaming copies mip data from mapped cooked files on the main
  thread (the uploads themselves run on the transfer queue); zone geometry
  uploads still block.
- Custom `.kfx` composites compile with `slangc` from `$KLY_SLANGC` or PATH;
  shipped games need them compiled in advance (`cook_assets`).

**Animation** (`engine/anim/`, `include/kly/anim*.h`, `engine/editor/ed_anim_*.c`)
- There is no Blender importer: `kly_clip_convert_rest` converts
  rest-relative pose channels, but nothing reads .blend files or Blender's
  quaternion order (w, x, y, z) for an exporter yet.
- glTF JOINTS_1 / WEIGHTS_1 aren't cooked, so imported models still skin
  with four influences (`KlyAnimMeshDesc.skin2` takes eight from code).
- Driver variables that read entities see their values at the start of
  Anim.tick, so a chain of drivers across entities settles one tick per
  link.
- Editor gaps: rig setups (constraints, drivers, follow-path splines) are
  authored as text only (no panel); the editor's pose preview evaluates
  constraints without the world matrix, splines, captures or entity driver
  inputs the runtime gives them; the Timeline editor draws a clip-local
  property track's keys at timeline times; camera gizmos don't show
  deoccluders or group-framing bounds.

**Animation graphs** (`include/kly/anim_graph.h`, `engine/anim/anim_animator.c`)
- A machine's transitions apply to the states inside it unless it is
  `exit_only` (Unity takes a sub-state machine node's transitions only on
  exit); the exit uses the exit transition's own timing.

**Timelines** (`include/kly/timeline.h`, `engine/timeline/`)
- Activation tracks set `KlyVisibility`, which only skinned meshes honour:
  static meshes are in their zone's batch (merged or instanced) and the
  renderer has no per-instance visibility yet.
- The mixer delays every voice by one output frame (miniaudio's sound node),
  offset starts included.

**Cameras** (`include/kly/camera.h`, `engine/camera/camera.c`)
- The deoccluder tries yaw (and, preserving distance, rising pitch) steps
  around the target and pulls forward otherwise; it has no
  minimum-occlusion time, ignore-tag or "avoid obstacles behind the
  target" options (Cinemachine's).
- Blend hints pivot on the cameras' look-at targets: cameras without one
  blend linearly.

**Character creator** (`engine/character/`, `engine/charui/`, `runtime_char.c`, `ed_char.c`)
- The skeleton keeps identity rest orientations (a decision, see
  `include/kly/char_anim.h`): clips authored for bone-aligned rests are
  converted by `kly_char_retarget_clip`, but constraints that use a bone's
  local axes (twist limits, track axes) see the character's axes (+X its
  left, +Z its front: model axes turned by the Root's facing).
- Retargeting covers names, rest-direction alignment and hip translation
  scaled by hip height; no IK foot planting, limb-length correction or
  finger curl mapping, and an unmapped source bone's own motion is lost.
- A first-person view doesn't draw the body that carries its eye (by
  design, see "Coordinate conventions" in `docs/conventions.md`): no
  headless body or shadow-only pass for the own body yet.
- Live shape morphs keep garments outside their own skin point at full
  weight (a local push-out baked into the morph); creases between body
  parts (armpit, crotch) are only fully resolved by a re-bake.
- The legs touch at the body's mid-plane (a smooth clamp in the fit and
  the bake); in poses that cross the legs nothing stops them overlapping.
- Expression and live-shape normal deltas are computed once on the
  template, so shading of expressions on very different faces is
  approximate.
- Slider re-bake of non-live parameters (jaw width, hip width with
  clothing and long hair) takes 10-19 ms at -O2 on a busy 4-core VM, over
  the 8 ms goal: skeletal parameters move the whole body, so the garment
  push-out runs everywhere. Live shape parameters only change weights
  (under 0.1 ms), which is what the creator's preview uses while dragging.
  Debug builds are ~10x slower. A first bake is 80-210 ms (-O2).
- Without cooked base files the base is generated on first use (~0.4 s at
  -O2, ~6 s in debug), blocking the tick that first needs it.
- The in-game creator's preview zoom has no mouse-wheel binding (kgui
  sends wheel input only to scroll views): buttons and
  `kly_char_creator_orbit`. Presets are the .kchar files of one directory.
- The editor viewport still draws entities with characters as boxes; the
  Character panel shows a software-rendered front view.
- Hair is shells and tube strands (no cards with alpha, no simulation);
  long hair is bound to the nearest body triangle, not to a strand rig.
- Expression shapes are procedural approximations of the ARKit set.

**Platforms**
- macOS (MoltenVK) builds but is untested.
- The Windows windowed CI job (lavapipe through jakoch/install-vulkan-sdk-action)
  has not had a run yet; locally, Windows test executables started through WSL
  interop run in session 0 (no visible desktop), where the NVIDIA driver fails
  `vkCreateSwapchainKHR` with `VK_ERROR_OUT_OF_DEVICE_MEMORY`, so the windowed
  tests skip there (run them from a desktop terminal).
- Under Xvfb without a window manager, full-screen modes don't resize the
  window: CI checks the mode switch, continued presentation and the swapchain
  following the window, not a full-screen size.

## Design concerns (not bugs today)

**Core, saves, world**
- A save load that fails in a registered chunk's `read` is rolled back by
  loading a snapshot of the state before it: the saved state is restored, but
  entities the load touched may come back as new entities with the same GUIDs.
- Cooks and HLOD bakes read models and cooked images from an immutable
  snapshot, but shader-graph material files (`.kmat` overrides) still come from
  the scene library's live tables.
- ECS tables are never freed: a long `ChildOf` chain leaves one (small) empty
  table per link behind after it is deleted.

**UI and editor**
- Portal ghost bodies are physics-only (not rendered): drawing the far-side
  copy needs per-draw transforms with rotation and a clip plane in every mesh
  pass, which the renderer's zones (offset-only placement) don't have yet.
