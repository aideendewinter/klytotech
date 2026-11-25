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

**Animation** (`engine/anim/`, `include/kly/anim*.h`)
- The editor tools (dope sheet, graph editor, pose mode, timeline and
  animation graph editors, camera gizmos) are not built yet; the APIs they
  build on are (clip editing and override layers, graph.h with the
  `animation` type, kly_timeline_* edits, animator inspection and preview,
  live-debug reports, camera state and screen-space helpers).
- Curve noise uses its own hash-based gradient noise, not Blender's table:
  same structure and range, different values.
- Bone channels are absolute parent-relative transforms (glTF style), not
  Blender's rest-relative pose channels; a Blender importer must convert.
- Constraint spaces are world (rig model) and local (parent-relative) only;
  no pose or custom spaces. Limit distance and stretch-to without a set
  length use the rest pose instead of Blender's first-evaluation capture.
- Follow-path constraints in the ECS layer get no splines (KlyFollowPath
  components do); rig setups aren't loaded from .kanim files by the library
  (kly_rig_setup_read_kdl needs the skeleton).
- Driver variables read pose channels only; entity properties as driver
  inputs are not resolved yet.
- Skinned meshes in the runtime use their model's material factors, not its
  textures; the runtime doesn't re-import animated models on hot reload.
- Shape keys have no vertex-group masks; skinning is four influences.

**Animation graphs** (`include/kly/anim_graph.h`, `engine/anim/anim_animator.c`)
- A frozen (interrupted) transition source that is interrupted again
  collapses to its heavier half instead of keeping a chain of snapshots.
- Additive layers are relative to the rest pose, not the clip's first frame;
  root motion comes from layer 0 only; exit times are only crossed playing
  forwards (negative speeds never reach them).
- A sub-state machine's `exit` goes straight to the enclosing machine's
  default state (Unity evaluates the parent's transitions from the machine).
- Synced layers follow the source layer's normalised times (no per-layer
  timing option); graphs are compiled from .kgraph at load (no cooked form).
- 1000 animators (4 bones, 4 states, parameters changing every tick) take
  about 12 ms per tick inline and 6 ms on 4 workers in debug builds; the
  state machine re-collects blend-tree leaves several times per state.

**Timelines** (`include/kly/timeline.h`, `engine/timeline/`)
- Audio cues start their sounds from the beginning: the mixer has no start
  offset, so resuming mid-clip (after a scrub or a load) restarts the sound.
- Activation tracks set `KlyVisibility`, which only skinned meshes honour
  (static meshes are in their zone's batch).
- Nested timelines play once inside their clip (no looping of the nested
  signal ranges); a property track's curves are keyed in timeline seconds.

**Cameras** (`include/kly/camera.h`, `engine/camera/camera.c`)
- Collision pulls the third-person camera in along its rig only; there is no
  deoccluder for the look-at target, and other bodies use a ray when no
  physics context is given (spheres need KlyCameraDesc.physics).
- Brain blends interpolate position linearly and rotation spherically (no
  blending around the look-at target); state-driven cameras use one blend
  for every state change.
- Portal crossings turn the crossing entity's camera state; cameras merely
  attached to it (KlyAttachedTo) are carried but not notified. A camera
  that can't relate to its target (a world shift) relocates with a cut.
- The framing transposer keeps the camera's rotation; group framing aims at
  the group's weighted centre (with a composer, or straight at it).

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
