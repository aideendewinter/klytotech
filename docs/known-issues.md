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
  inputs at zero, not the values an instance passes; the Graph panel has no
  way to open a subgraph on its own yet (the path is API-level and tested
  through `kly_shader_graph_preview_generate`). Node previews on the
  preview mesh are seen from a fixed angle.
- Vertex offsets of terrain layer materials move the terrain's vertices
  (normals stay the terrain's) but not its foliage, its physics heightfield
  or its HLODs. Foliage materials don't clip the depth and shadow passes
  (the plain shapes cast): their shadow cascades only get view-projection
  matrices, not the renderer's view constants the material contract reads.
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
- Parameter blocks upload with the next zone made (async uploads); one that
  no zone takes uploads blocking at the next standalone material table or
  frame. Standalone material tables (`kly_renderer_material_table`, terrain
  layers and foliage) still upload blocking: their users draw them without
  a residency check.
- A moving static mesh that joins or leaves its group recooks the group's
  zone (all of its instances); groups never split by distance, so a group
  is culled as a whole zone.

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
