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
  builds, mean (best) per slider (hip width / shoulder width / leg length)
  over six runs: on the calling thread alone t-shirt and pants 5.5 (4.9) /
  6.6 (6.1) / 7.7 (7.1) ms, coat over a long-sleeved top 6.8 (6.2) / 7.7
  (7.2) / 9.5 (8.5) ms, skirt over pants 6.9 (6.5) / 6.8 (6.4) / 8.2 (7.8)
  ms; four workers 5.0 (3.6) / 4.8 (4.0) / 5.1 (4.3), 5.4 (4.1) / 5.1
  (4.7) / 5.7 (4.8), 4.5 (3.9) / 4.7 (4.2) / 5.7 (4.5) ms. Hip and shoulder
  width keep every face shape (expressions and correctives) from the bake
  before; leg length changes the stature, which rescales every morph. The
  coat's leg length misses the goal on one thread: its push-out (3.6-3.9
  ms, about 40%) redoes every garment vertex when the stature changes, and
  that can't be reused exactly. Dividing the stature's scale out (pushing
  in the unscaled space and scaling after) isn't enough: leg length also
  moves the unscaled body above the knees, whose rest is the template plus
  the weighted target deltas summed per vertex, so even where the move is
  a translation the moved region's coordinates change in their low bits;
  and a garment vertex's evaluation (its binding to body triangles plus an
  offset along their normal) and push (nearest-triangle searches within a
  few centimetres) near the knees, crotch or a hem read triangles of both
  regions, so no frame local to one region gives both sides the same bits.
  Reuse would need the binding, the push and the body all computed per
  region in such frames with the translation added last, which changes
  what a fresh bake computes everywhere near a region boundary; the push
  cache keeps exact results only where the body's coordinates didn't
  change. The same goes for the face shapes' normal deltas under leg
  length (the head's coordinates move in their low bits too). A query that
  leaves the partial grid near what moved builds the full body grid for
  one or two vertices (about 0.7 ms on one thread; with workers it is
  built meanwhile).
- With live shape morphs (the editor's bakes and the in-game creators')
  a skeletal re-bake also builds the live shapes' targets, their strand
  rig and collider deltas, the garment corrective and, per target, the
  garment push-out in creases; that last part is most of the time (about
  100 of the 120 ms of a full re-bake on one thread). The editor's and,
  with workers, the runtime's bakes are interactive
  (`KlyCharBakeOptions.interactive`): they leave the creases to
  `kly_char_baker_refine`, which runs in the background after a frame (a
  tick) that changes nothing and lands later, byte for byte the full bake.
  The same timings with live shapes (a designed body and face: muscle,
  fat, waist, thighs, nose, jaw, cheeks; the three outfits), four workers:
  interactive 9.5-12 ms (best 8.2-10.1), its refinement 31-36 ms, a full
  re-bake 36-44 ms; one thread: interactive 20-27 ms, refinement 100-120
  ms, full 116-138 ms. With live shapes interactive bakes still miss the 8
  ms goal: the push-out (2.0-2.5 ms on four workers), the live shapes'
  morphs (2.3-3.0 ms: per target its support, normal deltas and garment
  deltas against the displaced skin) and the serial stages (about 2.5 ms:
  the body, parts, geometry, the result's hashes) are most of it. A weight
  edit (a live shape slider) now pushes the garments in creases out again
  (`KlyCharBake.crease_rest`): about 2 ms on one thread and 1.3-2 on four
  workers for 1900 garment vertices (the body at the new weights and its
  normals are most of it), and writing them into the mesh 0.04 ms.
- Live shapes don't move the mouth's rigid parts (teeth, tongue: placed
  from the face's landmarks at the bake) or the hair cap the way a re-bake
  does: a full face length leaves the teeth 4.3 mm from a re-bake's, a
  fuller body and face the hair cap 3.2 mm (`character_live_shapes_keep_the_stature`;
  the skin and garments stay within 0.6 mm, the strand rig and colliders
  within 0.01).
- Expressions: pair correctives are found by testing every pair of lip
  shapes, of one eye's lid shapes, of a lid shape with the brows, cheeks
  and sneer, and of a lip shape with the cheeks and sneer (571 pairs at
  full, half, uneven and quarter weights; `character_expressions_every_pair`:
  23 pairs cross summed alone, 9 of them across regions (the blink with the
  brows, cheek squints and sneers), none with the correctives; lids stay
  1.03 eyeball radii from its centre); between the half, quarter and full
  nodes a pair's correction interpolates, and the pair correctives carry
  no normal deltas (positions only). ARKit's mouthClose is only guarded
  with jawOpen, up to jawOpen's weight. The action-unit masks are
  procedural (the ellipsoid's falloff where the skin between is smooth, a
  geodesic one where it goes round a gap or fold), not painted: painted
  masks are art content, and the base is generated with no external art
  (design.md, "Content"); artists' bases with the same topology can bring
  their own shapes.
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
