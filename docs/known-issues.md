# Known issues and open work

What v1 does not do yet, and design concerns found in review that were not
fixed. Each item names where it lives. Fixed bugs are in the git history.

## Not implemented yet

**Rendering**
- The temporal upscaler accumulates display values (after tonemapping)
  and reprojects portal and world-shift composites with the main view's
  depth and motion; in the test scenes it resolves about as much detail as
  the spatial path, not more.
- The animated part of terrain layers' and foliage materials' vertex
  offsets has no motion vectors (the terrain draws no velocity pass):
  under temporal AA and motion blur those vertices move with the camera's
  motion only, so fast waves or wind can smear.

**Saves and physics** (`engine/physics/jolt/jolt_save.cpp`, `engine/runtime/runtime_save.c`)
- Portal ghosts (the kinematic copies of bodies straddling a portal) are
  not made again at a load: the next tick's portal update makes them, with
  fresh ids and no saved contacts, and the slot a saved ghost held is
  freed at the restore's finish. A save taken while something straddles a
  portal can therefore part from the uninterrupted run.
- A load's settle brings back the views' zones but not a world that was
  resident only through a portal (the example's Outdoors behind the
  meadow portal): it becomes resident a tick later, from scratch, so its
  physics (and the residency digest) part from the uninterrupted run even
  though its saved state was in the file. The views' worlds continue
  exactly (`runtime_save_continues_tile_physics_exactly` compares the Main
  world for that reason).
- With several resident physics worlds, a load binds them in the saved
  order, which can differ from the order they became resident in the run
  that saved (their PhysicsSync systems then run in another order; worlds
  don't interact within a step, except through portal transfers).
- Character controllers' contacts keep the other body's user data (an
  entity handle) as saved; the runtime doesn't read it.

**Animation** (`engine/anim/`, `include/kly/anim*.h`, `engine/editor/ed_anim_*.c`)
- Blender: the add-on's bpy side and the headless `.blend` export are
  tested against Blender 4.2 (`tools/blender/tests/test_bpy.py` and
  `module_blend_export_through_blender`, both skipped without
  `KLY_BLENDER`); 4.4's layered actions (channel bags) haven't been run.
  The editor exports a changed `.blend` on its asset poll, on the main
  thread (Blender takes a few seconds; the UI waits).
- Driver chains: transform slots and root motion count as writing the
  whole transform (which of its channels a clip keys is only known after
  sampling), so a reader of a transform channel another rig doesn't key
  still waits for that rig.
- Camera gizmos test occlusion against the scene's primitive colliders
  (spheres and capsules exact, boxes grown by the cast's radius, cylinders
  as capsules); mesh colliders and terrain don't occlude in the editor.

**Character creator** (`engine/character/`, `engine/charui/`, `runtime_char.c`, `ed_char.c`)
- Skeletal slider re-bakes with long hair meet the 8 ms goal only with
  workers (`kly_char_baker_set_jobs`: the editor's bakers have a job
  system of their own, the runtime's use its workers when it has some).
  `character_bake_timings`, ReleaseFast on a 4-core VM shared with other
  builds, mean per slider (hip width / shoulder width / leg length) over
  six edits, two runs: on the calling thread alone t-shirt and pants
  5.0-5.1 / 6.0 / 6.8-6.9 ms, coat over a long-sleeved top 6.0-6.1 /
  6.9-7.1 / 8.3-8.4 ms, skirt over pants 6.3-7.0 / 6.2-6.3 / 7.5-7.6 ms;
  four workers 4.3-4.4 / 4.2-5.9 / 4.2-4.8, 4.6 / 4.7 / 5.1-5.3, 3.9 /
  4.3-4.4 / 4.7-4.8 ms (the same as before the live shapes placed the
  body's parts and the pair correctives gained normals and nodes: the
  pair correctives' template normal deltas take a plan of their own). Hip and shoulder width keep every face shape
  (expressions and correctives) from the bake before; leg length changes
  the stature, which rescales every morph. The coat's leg length misses
  the goal on one thread; its stages (ms): the push-out 4.3 (the full body
  grid 0.7, then 9400 garment and hair vertices: 7000 shells that stay at
  their offset 0.5, 1200 short searches 0.8, 1200 full pushes of about
  three steps 2.3), the expressions and correctives 1.1, the geometry 1.0
  (tangents 0.6), the rest positions 0.5, the parts 0.6, the output hashes
  0.35, the rest under 0.6. The push-out redoes every vertex when the
  stature changes, and that can't be reused exactly: dividing the stature's
  scale out (pushing in the unscaled space and scaling after) isn't
  enough: leg length also moves the unscaled body above the knees, whose
  rest is the template plus the weighted target deltas summed per vertex,
  so even where the move is a translation the moved region's coordinates
  change in their low bits; and a garment vertex's evaluation (its binding
  to body triangles plus an offset along their normal) and push
  (nearest-triangle searches within a few centimetres) near the knees,
  crotch or a hem read triangles of both regions, so no frame local to one
  region gives both sides the same bits. Reuse would need the binding, the
  push and the body all computed per region in such frames with the
  translation added last, which changes what a fresh bake computes
  everywhere near a region boundary. The same goes for the face shapes'
  normal deltas (the head's coordinates move in their low bits too),
  which is why every expression's normals are made again. Searching from
  the binding's own faces first or a finer grid don't speed the push up
  (measured: the searches are a minority of its time).
- With live shape morphs (the editor's bakes and the in-game creators')
  a skeletal re-bake also builds the live shapes' targets, their strand
  rig and collider deltas, the garment and hair corrective and, per
  target, the push-out in creases; that last part is most of the time
  (about 80 of the 100 ms of a full re-bake on one thread). The editor's
  and, with workers, the runtime's bakes are interactive
  (`KlyCharBakeOptions.interactive`): they leave the creases to
  `kly_char_baker_refine`, which runs in the background after a frame (a
  tick) that changes nothing and lands later, byte for byte the full bake.
  The same timings with live shapes (a designed body and face: muscle,
  fat, waist, thighs, nose, jaw, cheeks; the three outfits), four workers:
  interactive 8.5-10.6 ms (best 8.0-9.9), its refinement 24-28 ms, a full
  re-bake 30-37 ms; one thread: interactive 19-25 ms, refinement 83-95
  ms, full 98-112 ms. With live shapes interactive bakes still miss the 8
  ms goal on four workers: the push-out (2.0-2.5 ms), the live shapes'
  morphs and their strand rig and collider deltas (4-5 ms: per target its
  support, normal deltas, garment and hair deltas against the displaced
  skin, the parts placed from its landmarks, the strand rig on its body)
  and the serial stages (about 2.5 ms: the body, parts, geometry, the
  result's hashes) are most of it; a skeletal slider makes every live
  shape again (unlike the expressions, whose inputs are checked and kept),
  though the face's shapes read nothing a hip or shoulder moves. A weight
  edit (a live shape slider) pushes the garments in creases and the hair
  cap out again (`KlyCharBake.crease_rest`): about 2 ms on one thread and
  1.2 on four workers for 1900 garment vertices, 0.9-1 ms for the long
  hair's cap alone, and writing them into the mesh 0.04 ms.
- Expressions: the lips' pairs that shift the mouth sideways (jawLeft and
  jawRight, mouthLeft and mouthRight with a smile; the smile's corners with
  a funnel, pucker or stretch: 12 pairs) still cross between their nodes
  by up to 0.84 mm on a dense grid of weights
  (`character_expressions_pairs_between_nodes`; the lids' pairs never do).
  The crossing comes and goes as the shift carries the seam's vertices
  from one 0.25 mm column of the guard to the next, so no finer lattice of
  nodes settles it (eighths were tried: no better); a guard that compares
  the lips as continuous curves rather than per column would.
- The stand-in switch is deterministic for recorded sessions (the switch
  tick is in the digest stream, version 3); streams recorded before that
  replay as before.

**Platforms**
- macOS (MoltenVK) builds but is untested.
- WSLg (WSL2's Weston + Xwayland): a real X11 full-screen switch makes
  Weston's RDP rail shell crash (`/mnt/wslg/stderr.log`: weston "terminated
  with signal 11"), which drops every X client. The platform emulates full
  screen there with a borderless window over the display
  (`KLY_NATIVE_FULLSCREEN=1` asks for the real one); a window destroyed while
  WSLg still has an update pending for it has been seen to crash Weston the
  same way. SDL's Wayland backend on WSLg hangs presenting, so it isn't used.
- Reconnecting after a lost display is X11 only, and needs the static SDL
  the build links (its XCloseDisplay pointer is wrapped): Xlib reads a
  display's exit handler before it calls the process-wide IO error
  handler, so SDL's private second connection can't be guarded through
  Xlib's API (checked against libX11 1.8). Wayland's reconnect hasn't been
  tried (no compositor to test against here); other backends stay lost.
- The Windows windowed CI job (lavapipe through jakoch/install-vulkan-sdk-action)
  has not had a run yet; locally, Windows test executables started through WSL
  interop run in session 0 (no visible desktop), where the NVIDIA driver fails
  `vkCreateSwapchainKHR` with `VK_ERROR_OUT_OF_DEVICE_MEMORY`, so the windowed
  tests skip there (run them from a desktop terminal).
