# Known issues and open work

What v1 does not do yet, and design concerns found in review that were not
fixed. Each item names where it lives. Fixed bugs are in the git history.

## Not implemented yet

**Shader graphs** (`include/kly/shader_graph.h`, `engine/shadergraph/`, `ed_shader.c`)
- The GPU atlas bake's slack copies extrapolate attributes linearly past
  the triangle, where the CPU bake clamps them to its edges: a texel in the
  slack ring can differ slightly from the CPU's (it is the same texel set).
  Shader-graph triangles wait for their GPU bake on the main thread each
  tick while shaders compile in the background; a graph whose shader
  can't run keeps the fallback factors (made final, so parents still bake).
- GPU node previews of a subgraph's nodes show the subgraph with its
  inputs at zero, not the values an instance passes (also in a subgraph
  opened on its own in the Graph panel). Node previews on the preview mesh
  are seen from a fixed angle.
- Vertex offsets of terrain layer materials move the drawn terrain's
  vertices (normals stay the terrain's). Physics, foliage placement and
  HLODs follow only the static part, evaluated on the CPU, and only its
  vertical component (a heightfield can't move sideways); the CPU and GPU
  evaluate it with the same operations but round differently (the GPU's
  division and sqrt aren't correctly rounded), and the CPU's normal input
  is flat across tile borders, so the drawn and the colliding surface can
  differ by a little. A static part using a texture, custom code or libm
  functions (sin, pow, the 2D gradient and fractal noises) stays GPU-only:
  the cook warns and the simulation ignores that material's offset.
- A runtime reads the layer materials' offset programs once, at startup,
  from the cooked assets: a hot-reloaded layer material changes what is
  drawn, not physics or HLODs, until the next session, and a runtime
  without `cook_assets` whose layer materials aren't cooked yet runs
  without their offsets (logged). The editor scatters foliage from the
  cooked graphs too (live edits count once the graph is saved), and stored
  foliage keeps its heights until it is scattered again. Brushes, editor
  picking and `kly_terrain_height_at` / `kly_terrain_raycast` use the
  sculpted heights; `kly_terrain_surface_height_at` is the offset surface.
- Foliage materials' own vertex offsets don't apply (vs_foliage); only
  alpha-clipped foliage materials cut the depth and shadow passes
  (dithered or transparent ones cast their plain shapes).
- Terrain toon layers blend their band counts: a pixel shared by a toon and
  a smooth layer is toon only where the weighted bands reach 2.
- Slang errors of the play process's background compiles reach the editor
  as badges; a runtime outside the editor only reports them through
  `kly_runtime_shader_error` (and the log).

**Rendering**
- The temporal upscaler accumulates display values (after tonemapping)
  and reprojects portal and world-shift composites with the main view's
  depth and motion; in the test scenes it resolves about as much detail as
  the spatial path, not more.
- Parameter blocks and standalone material tables (terrain layers,
  foliage) upload with the next zone uploads (async uploads); a block no
  zone or table takes uploads blocking at the next frame. A standalone
  table draws from the frame after its copy finished, so a terrain layer or
  foliage material shows its fallback colour for a frame or two after it
  appears (tests wait with `kly_renderer_wait_resident`).
- A moving static mesh that joins or leaves its group recooks the group's
  zone (all of its instances); groups never split by distance, so a group
  is culled as a whole zone.
- Frames are the same bytes for the same scene and frame inputs, and what
  is resident is one of those inputs: a frame that doesn't wait for
  streamed textures and async uploads (`kly_runtime_wait_resident`, as
  captures and tests do) shows whatever the loaders finished, so a live
  session's frames depend on loader timing. The HLOD cross-fade dither
  turns with the frame index with or without TAA (AO, fog and motion blur
  noise hold still without it), and fades advance per frame drawn, so
  frames during a fade differ from one another by design. Bit-identical
  frames are checked on lavapipe; other drivers' compute and blending
  aren't required to match it.
- Culling packs each draw group's commands in item order with one
  workgroup per group (a 64-wide prefix sum), a second dispatch after the
  culling one; a group of thousands of clusters is packed in steps of 64.

**Animation** (`engine/anim/`, `include/kly/anim*.h`, `engine/editor/ed_anim_*.c`)
- Blender: `.blend` files aren't read; the add-on in `tools/blender`
  exports actions as `.kanim` (bone channels sampled at curved segments,
  see its README). Its conversion is tested with plain Python
  (`tools/test.sh` runs it when python3 is there, not the Windows script);
  the bpy side (reading actions, bones and markers from Blender) has not
  been run against Blender.
- Driver chains: a rig that reads what another rig writes runs one
  dependency level later, so each level is a parallel pass followed by a
  merge on the main thread (a long chain serialises). Dependencies are per
  component of an entity (a rig writing any field of a component orders
  every reader of that component after it), and a cycle reads its
  cut-off partners' values from the start of the tick.
- Editor gaps: the Rig Setup panel edits external targets by slot number
  and follow-path splines by library id (no named pickers), and doesn't
  edit the setup's target names; the pose preview gives external targets
  the identity (what a rig nobody set them on gets); camera gizmos show
  where a deoccluder would probe, not whether the target is occluded (the
  editor runs no physics queries for them).

**Timelines** (`include/kly/timeline.h`, `engine/timeline/`)
- Activation tracks hide batched static meshes through per-instance
  visibility. Zone cooks give a single-use mesh an instance of its own when
  something may hide it: an authored `KlyVisibility`, an activation track's
  fixed GUID, a role a director in the same zone binds to an activation
  track, a director whose timeline targets its own entity. Anything else
  (a director in another zone, a binding made at run time, game code)
  hidden while merged is drawn until its zone's batch has been recooked in
  the background with an instance of its own (a few frames). The first
  hide in a zone moves it to the dynamic-instance path (per-frame host
  copies of its instances), and a hidden mesh still shows in the zone's
  HLODs from afar. Moving static meshes (KlyDynamic or a non-static body)
  are drawn from instanced zones of their own and always honour it.

**Cameras** (`include/kly/camera.h`, `engine/camera/camera.c`)
- The deoccluder's ignore tag is a component name (any registered tag or
  component), checked through the hit body's entity (bodies made for
  entities carry it; bodies without an entity are never ignored).

**Character creator** (`engine/character/`, `engine/charui/`, `runtime_char.c`, `ed_char.c`)
- Identity rests stay the default (the creator's pose clips key them);
  bone-aligned rests are per character (`KlyCharacter.aligned_rest`).
  Clips keyed for one rest play on the other only after
  `kly_char_retarget_clip` (source = the other skeleton).
- Retargeting: hand contacts are detected from the source wrist's speed
  alone (or authored as `contact:<joint>` channels): there is no prop or
  surface geometry, so a slow gesture held for 150 ms can plant a hand that
  isn't touching anything (hand planting is opt-in, `hand_ik`). Limb IK and
  contacts are solved at the samples (the clip's frame rate) and keyed
  linearly, so between samples a planted wrist or toe can drift a little
  in fast motion. The exact folded chain turns the folded bone's parent too,
  whose orientation then departs from the source's. Finger shares come
  from the source's segment angles only where it has two segments of a
  finger (a one-bone finger still uses 1 : 1 : 0.67).
- Live shape morphs: the garment corrective that makes clothing the
  re-bake's (0.05 mm in creases, `character_live_morph_creases_combined`)
  is exact at the weights of the last full bake and is driven by the two
  shapes that move it most; while sliders drag away from those weights it
  fades out (a hat per driver) towards the per-target result, which can be
  more than a centimetre off a re-bake in the crotch (15 mm for full
  thighs; a drag from 1 to 0.7 leaves 12 mm). Weight
  edits don't recompute it (that would change the mesh); the next full bake
  (or refinement) does. An interactive bake's live shapes lack their own
  crease push-out until it is refined; meanwhile they carry the last
  refined bake's of the same output layout (a skeletal or face slider
  keeps it; another outfit, hair style or limb difference doesn't), which
  was measured on the body before the edit: with live shape weights moved
  before the refinement lands, the crotch and armpits end up 16.8 mm from
  a re-bake where a full bake moved alike is 14.2 mm off and the shapes
  without the carry 25.8 mm (`character_interactive_bakes_carry_the_crease_push`).
  A bake of a new layout has nothing to carry: its garments can sink a few
  millimetres into the creases away from the baked weights until it is
  refined (a weight edit drops a running refinement; it starts again).
- Leg contact: the "legsPress" flattening is one shape per leg on the
  inner thigh and knee, weighted by the deepest overlap the separation
  resolved, not placed at the actual contact. A foot counts as planted
  when its ankle is within 3% of the body's height of its rest height;
  crossed ankles (feet that must move to clear) still slide.
- Skeletal slider re-bakes with long hair meet the 8 ms goal only with
  workers (`kly_char_baker_set_jobs`: the editor's bakers have a job
  system of their own, the runtime's use its workers when it has some).
  `character_bake_timings`, ReleaseFast on a 4-core VM shared with other
  builds (load 4-5), mean (best) per slider (hip width / shoulder width /
  leg length), four workers: t-shirt and pants 5.5 (4.4) / 6.0 (5.2) /
  5.8 (5.3) ms, coat over a long-sleeved top 5.6 (5.0) / 6.0 (5.5) / 6.7
  (5.8) ms, skirt over pants 5.2 (4.8) / 5.8 (5.4) / 6.3 (5.5) ms; on the
  calling thread alone 6.1 (5.9) / 7.1 (7.0) / 7.6 (7.5), 7.3 (7.2) / 8.3
  (8.2) / 9.5 (9.2), 7.5 (7.4) / 7.3 (7.2) / 8.4 (8.3) ms. The coat's leg
  length misses it on one thread: its push-out (3.6-3.9 ms, about 40%)
  redoes every garment vertex when the stature changes, and that can't
  be reused exactly. Dividing the stature's scale out (pushing in the
  unscaled space and scaling after) isn't enough: leg length also moves
  the unscaled body above the knees, whose rest is the template plus the
  weighted target deltas summed per vertex, so even where the move is a
  translation the moved region's coordinates change in their low bits;
  and a garment vertex's evaluation (its binding to body triangles plus
  an offset along their normal) and push (nearest-triangle searches
  within a few centimetres) near the knees, crotch or a hem read
  triangles of both regions, so no frame local to one region gives both
  sides the same bits. Reuse would need the binding, the push and the
  body all computed per region in such frames with the translation added
  last, which changes what a fresh bake computes everywhere near a
  region boundary; the push cache keeps exact results only where the
  body's coordinates didn't change. A query that leaves the partial grid
  near what moved builds the full body grid for one or two vertices
  (about 0.7 ms on one thread; with workers it is built meanwhile).
- With live shape morphs (the editor's bakes and the in-game creators')
  a skeletal re-bake also builds the live shapes' targets, their strand
  rig and collider deltas, the garment corrective and, per target, the
  garment push-out in creases; that last part is most of the time (about
  100 of the 125 ms of a full re-bake on one thread). The editor's and,
  with workers, the runtime's bakes are interactive
  (`KlyCharBakeOptions.interactive`): they leave the creases to
  `kly_char_baker_refine`, which runs in the background after a frame (a
  tick) that changes nothing and lands later, byte for byte the full bake.
  The same timings with live shapes (a designed body and face: muscle,
  fat, waist, thighs, nose, jaw, cheeks; the three outfits), four workers:
  interactive 9.4-11.3 ms (best 8.9-10.7; the push-out runs on every
  worker, then the live shapes' rig and corrective jobs while the
  expressions build), its refinement 33-44 ms, a full re-bake 41-67 ms;
  one thread: interactive 21-27 ms, refinement 107-125 ms, full 123-157
  ms. With live shapes interactive bakes still miss the 8 ms goal: the
  push-out (2.0-2.5 ms on four workers), the live shapes' morphs (2.3-3.0
  ms: per target its support, normal deltas and garment deltas against
  the displaced skin) and the serial stages (about 2.5 ms: the body,
  parts, geometry, the result's hashes) are most of it.
- Hair: spring shells take each cap vertex's nearest short guide (no
  per-curl strands). Live shapes move the strand rig's rest, the strands'
  cards and the colliders by deltas each live target measured at full
  weight (summed linearly with the weights, like the morphs): where two
  live shapes push the same strand off the same capsule, or at partial
  weights of a shape whose push-out only starts part way, the hair's rest
  is the sum of the separate pushes, not the re-bake's (within 1 mm in
  `character_hair_follows_live_shapes`). A live shape that changes the
  stature (the head's top) rescales a re-bake's whole body, which neither
  the morphs nor the hair follow. Hair cards dither their alpha under temporal
  AA (the renderer has no MSAA, so no alpha to coverage); shader-graph
  materials keep the plain alpha test.
- Expressions: correctives cover the blink (in-betweens at 0.25, 0.5,
  0.75; between them a lid comes within 1.05 r of the eyeball's centre, its
  rest is 1.07 r), the jaw (0.5), the blink with squint, wide, look up and
  look down, jawOpen with mouthClose and mouthFunnel, and the smile with
  cheekSquint; other pairs sum linearly, and pairs at partial weights
  interpolate bilinearly (product weights). The action-unit masks are
  procedural ellipsoids on the template, not painted.
- The stand-in switch is deterministic for recorded sessions (the switch
  tick is in the digest stream, version 3); streams recorded before that
  replay as before.
- First person: the headless rule judges each bone of the head's subtree
  by its rest segment against the neck joint's height, so hair that
  hangs past the shoulders only once simulated (blown up, then falling)
  still goes with the head where its rest segment is above the neck.

**Platforms**
- macOS (MoltenVK) builds but is untested.
- WSLg (WSL2's Weston + Xwayland): a real X11 full-screen switch makes
  Weston's RDP rail shell crash (`/mnt/wslg/stderr.log`: weston "terminated
  with signal 11"), which drops every X client. The platform emulates full
  screen there with a borderless window over the display
  (`KLY_NATIVE_FULLSCREEN=1` asks for the real one); a window destroyed while
  WSLg still has an update pending for it has been seen to crash Weston the
  same way. SDL's Wayland backend on WSLg hangs presenting, so it isn't used.
- Reconnecting after a lost display is X11 only (and needs a static SDL,
  whose XCloseDisplay pointer is wrapped); other backends stay lost. The
  player pauses (no ticks) while it waits for a display, so a long outage
  is a long pause, then quits after `KLY_RECONNECT_SECONDS`. A new
  window's swapchain must have the first one's format.
- The Windows windowed CI job (lavapipe through jakoch/install-vulkan-sdk-action)
  has not had a run yet; locally, Windows test executables started through WSL
  interop run in session 0 (no visible desktop), where the NVIDIA driver fails
  `vkCreateSwapchainKHR` with `VK_ERROR_OUT_OF_DEVICE_MEMORY`, so the windowed
  tests skip there (run them from a desktop terminal).

## Design concerns (not bugs today)

**Core, saves, world**
- The ECS keeps one archetype sequence entry per archetype ever created
  (so a recreated table goes back to its place): memory grows with the
  number of distinct archetypes a session makes, never shrinks.
- A save rollback can't move a non-saved entity that is a relation target
  off a saved entity's index; that saved entity then gets a new handle (a
  warning is logged). `kly_entity_relocate` doesn't tell modules outside
  the ECS (physics bodies keyed by handle): it is meant for entities nothing
  else has seen.
