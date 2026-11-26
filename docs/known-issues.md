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
- Retargeting: foot planting and limb-length correction cover the legs
  only (hands are not planted or IK-corrected); the folded chain keeps the
  target's bone lengths, so a bent unmapped chain puts the joint below it
  on the source's chord but slightly further out (about 1 cm for a 20
  degree bend of two 10 cm bones); finger curl uses fixed MCP : PIP : DIP
  shares (1 : 1 : 0.67); contacts are judged from the source ankle alone
  (no toe roll).
- Live shape morphs carry the bake's corrections into their targets (the
  legs' mid-plane contact, each clothing binding's frame turn, the push-out
  against the displaced body for clothing in creases or pushed at rest),
  but each target is corrected on its own and targets sum linearly: several
  live shapes growing into the same crease at once can still leave a
  millimetre or two of difference from a re-bake there.
- Leg contact is a pose corrective on round cones (thighs, shins; inner
  radii measured on the bake): feet and toes have none (crossed ankles can
  still overlap foot on foot), a crossed pose is resolved by turning the
  legs apart at the hip or knee (a planted foot of a crossed pose may slide
  a little), and where the cones are thinner than the skin a few
  millimetres of overlap can remain; there are no flattening shapes where
  the legs press together.
- Skeletal slider re-bakes with clothing and long hair are just under the
  8 ms goal (about 6 ms hip width to 7.5 ms leg length at -O2 on a busy
  4-core VM, `character_bake_timings`); the garment push-out (about half
  of it) still runs over every clothing vertex when most of the body
  moves, so heavier outfits (coat, skirt over pants) go over.
- Hair: only long hair, locs, braids and ponytails have strands (short,
  curly and coily styles are shells, a bun is rigid on the scalp); the
  strands collide with the head, neck, shoulders and upper back only (arms
  and hands pass through hair); cards are alpha tested, not alpha to
  coverage; the simulation state isn't saved (hair starts at rest after a
  load, and again whenever the bake changes, as while dragging a slider);
  the editor's viewport and Character panel draw hair in its styled shape
  (no simulation there); live shape morphs move strands only with their
  roots.
- Expressions are linear blend shapes: lids that turn far (a blink) pass
  inside the eyeball's radius at partial weights (about 0.9 r at half a
  blink) and sums of eye shapes can cross (blink with squint); there are
  no combination correctives. The action-unit masks are procedural
  ellipsoids on the template, not painted.
- Without cooked base files the switch from the stand-in to the real
  bake lands whenever the background generation finishes, so a session
  started that way doesn't replay tick for tick until then (cooked
  projects, and runtimes without a job system, are unaffected).
- First person: the headless body drops triangles skinned at least half
  to the head bone or below it (a fixed rule: long hair, on the strand rig
  under Head, goes with it even where it hangs past the shoulders); the per-view body
  setting is presentation and isn't saved.
- The editor viewport draws characters at rest (or in the animation
  preview's pose); the Character panel keeps its software-rendered front
  view.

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
