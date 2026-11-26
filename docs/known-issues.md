# Known issues and open work

What v1 does not do yet, and design concerns found in review that were not
fixed. Each item names where it lives. Fixed bugs are in the git history.

## Not implemented yet

**Shader graphs** (`include/kly/shader_graph.h`, `engine/shadergraph/`, `ed_shader.c`)
- The GPU atlas bake covers level-0 HLODs: parent levels bake from their
  children's atlases (already GPU-baked images only once the child batch
  was uploaded before the parent bake ran, else the fallback factors), and
  the GPU bake rasterizes without the CPU bake's conservative slack (thin
  chart triangles rely on dilation). Graph-material texture parameters
  sample their defaults there unless the material sets them.
- GPU node previews cover nodes of the root graph only (not nodes inside a
  subgraph opened on its own), up to 16 per graph; they render with the
  plane's attributes (position, normal over the unit square), not the
  material preview's mesh.
- Terrain layers blend as metallic-roughness surfaces (toon terms are
  dropped, unlit layers become emission), lit once with `lit_color`, the
  function mesh materials end in; terrains without material layers keep
  their own rough-dielectric lighting. Vertex offsets of layer materials
  move the terrain's vertices (normals stay the terrain's) but not its
  foliage, its physics heightfield or its HLODs. Foliage materials don't
  clip the depth and shadow passes (the plain shapes cast).
- A runtime compiles uncached graphs in the background and swaps their
  shaders in, but the cooked data stays without SPIR-V until the graph's
  source changes, so a later session compiles again (a cache hit, no
  slangc run); a Slang error found there is logged, not badged.
- The example's shipped shader cache is keyed by the material contract's
  sources: a contract change makes it miss (the graphs then compile in the
  background) until `klyto-example-jac examples/jac` regenerates it (the
  example test reports it).

**Rendering**
- The temporal upscaler accumulates display values (after tonemapping)
  and reprojects portal and world-shift composites with the main view's
  depth and motion; in the test scenes it resolves about as much detail as
  the spatial path, not more.
- Asynchronous uploads cover zone geometry, HLODs, moving static meshes
  and skinned meshes; editor thumbnails and material and node previews
  upload blocking (they are drawn in the frame that makes them), and so do
  material tables and parameter blocks.
- Moving static meshes (KlyDynamic or a non-static body) are drawn one zone
  per entity, without instancing across entities.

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
  are drawn on their own and always honour it.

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
  does.
- Leg contact: the "legsPress" flattening is one shape per leg on the
  inner thigh and knee, weighted by the deepest overlap the separation
  resolved, not placed at the actual contact. A foot counts as planted
  when its ankle is within 3% of the body's height of its rest height;
  crossed ankles (feet that must move to clear) still slide.
- Skeletal slider re-bakes with long hair meet the 8 ms goal only with
  workers (`kly_char_baker_set_jobs`; the editor's character bakes have a
  job system of their own, the runtime's background bakes don't use one).
  `character_bake_timings`, ReleaseFast on a busy 4-core VM, mean per
  slider (hip width / shoulder width / leg length), four workers: t-shirt
  and pants 5.3-5.6 / 4.9-5.4 / 5.0-5.4 ms, coat over a long-sleeved top
  5.0-5.1 / 5.3-5.7 / 5.8-6.3 ms, skirt over pants 4.4-4.8 / 4.9-5.2 /
  5.2-5.7 ms; on the calling thread alone 5.6-5.7 / 6.7 / 7.1-7.2,
  6.8-6.9 / 7.5-7.6 / 8.7, 6.8-7.4 / 6.8-7.4 / 7.8-8.4 ms. The push-out
  (about half of a single-threaded re-bake) still redoes every garment
  vertex when the stature changes (leg length moves everything above the
  knees, then the whole body rescales: no region keeps its coordinates
  bit for bit, so results can't be reused without changing what a fresh
  bake computes), and a query that leaves the partial grid near what moved
  builds the full body grid for one or two vertices (about 0.7 ms on one
  thread; with workers it is built meanwhile). The bakes in the editor use
  live shape morphs, which add the live shapes' targets and a second
  push-out of the garments (uncached) to each skeletal re-bake; the
  timings above are without them.
- Hair: spring shells take each cap vertex's nearest short guide (no
  per-curl strands); live shape morphs move strands with their roots, but
  the simulation's colliders and strand joints stay those of the bake (a
  live shape that grows the head or shoulders much lets hair rest inside
  the growth until a re-bake). Hair cards dither their alpha under temporal
  AA (the renderer has no MSAA, so no alpha to coverage); shader-graph
  materials keep the plain alpha test. The editor steps the hair preview
  by a fixed 1/60 s per editor frame.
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
- The editor's Character panel draws through a second scene renderer of
  its own (more GPU memory while the panel is open); the animation
  preview's pose shows on a character only when its skeleton has the
  bake's bone count.

**Platforms**
- macOS (MoltenVK) builds but is untested.
- WSLg (WSL2's Weston + Xwayland): a real X11 full-screen switch makes
  Weston's RDP rail shell crash (`/mnt/wslg/stderr.log`: weston "terminated
  with signal 11"), which drops every X client. The platform emulates full
  screen there with a borderless window over the display
  (`KLY_NATIVE_FULLSCREEN=1` asks for the real one); a window destroyed while
  WSLg still has an update pending for it has been seen to crash Weston the
  same way. SDL's Wayland backend on WSLg hangs presenting, so it isn't used.
- A display server that drops the connection no longer ends the process
  (Xlib's IO error and exit handlers are replaced): `kly_platform_display_lost`
  and a `KLY_EVENT_QUIT` report it, but the windows and SDL's video state are
  abandoned (Xlib can't take more requests), so a new platform in the same
  process starts out lost too, and the runtime doesn't reconnect.
- The Windows windowed CI job (lavapipe through jakoch/install-vulkan-sdk-action)
  has not had a run yet; locally, Windows test executables started through WSL
  interop run in session 0 (no visible desktop), where the NVIDIA driver fails
  `vkCreateSwapchainKHR` with `VK_ERROR_OUT_OF_DEVICE_MEMORY`, so the windowed
  tests skip there (run them from a desktop terminal).

## Design concerns (not bugs today)

**Core, saves, world**
- A rolled-back save load gives saved entities their old handles back, but
  a non-saved entity that took one of those indices during the failed load
  keeps it (the saved one then gets a new handle), and handles the failed
  load handed out can become valid again for other entities (generations
  are restored, not advanced).
- Freed ECS tables: a table recreated after its archetype's old table was
  freed counts as new, so queries visit it after tables created in between;
  iteration order still depends only on operations and ticks (collection
  runs every `KLY_ECS_TABLE_IDLE_TICKS` ticks), but it isn't the order a run
  without collection would have.

**UI and editor**
- A placed copy's previous placement is matched by (zone, world) from the
  last frame: two placed copies of one zone in one world (an object
  straddling two portals) share the first one's.
