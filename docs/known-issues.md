# Known issues and open work

What v1 does not do yet, and design concerns found in review that were not
fixed. Each item names where it lives. Fixed bugs are in the git history.

## Not implemented yet

**Shader graphs** (`include/kly/shader_graph.h`, `engine/shadergraph/`, `ed_shader.c`)
- HLOD atlases and asset thumbnails bake a shader-graph material's
  fallback factors, not its shader (no GPU bake pass yet); the CPU atlas
  bake also ignores vertex colours and the second UV set.
- Node previews evaluate on the CPU (no textures, custom code, subgraph
  instances or derivatives); the material preview has no custom meshes.
- Terrain layer materials are drawn as one additive pass per layer
  (each layer lit on its own, weighted by its splat share), so a layer's
  lighting is blended rather than its surface; terrain ignores vertex
  offsets, foliage takes no materials, and the editor's terrain view draws
  layers with their colours.
- Live `.kmat` refresh rebuilds shaders and parameter blocks of loaded
  zones, skinned meshes and HLODs, but blend mode and double-sidedness
  changes wait for the zone's next cook (draw groups are keyed by them);
  textures a replaced block referenced stay resident until the zone unloads.
- Transcendental functions fold only at points where every implementation
  is exact (exp(0), exp2 of an integer, log2 of a power of two, ...): host
  libm and GPU instructions aren't correctly rounded, so other folded
  values would differ by host and from the unfolded GPU result.
- A graph missing from the shipped cache (`shaders/compiled`) and from
  `.klyto` still compiles with slangc in the cook jobs (a runtime created
  with `cook_assets` waits for them); the example project doesn't carry a
  shipped cache yet.

**Rendering**
- The temporal upscaler accumulates display values (after tonemapping)
  and reprojects portal and world-shift composites with the main view's
  depth and motion; in the test scenes it resolves about as much detail as
  the spatial path, not more.
- Zone geometry uploads are asynchronous only for runtimes that present to
  a window (offscreen frames, the editor and skinned meshes upload
  blocking); the texture loader is a single thread.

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
- Portal ghosts are drawn for skinned meshes (characters) only, not yet
  for static-mesh travellers; a placed copy's motion vectors use this
  frame's placement for both ends, and transparent groups of placed zones
  sort by their unplaced bounds.
