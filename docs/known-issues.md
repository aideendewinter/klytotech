# Known issues and open work

What v1 does not do yet, and design concerns found in review that were not
fixed. Each item names where it lives. Fixed bugs are in the git history.

## Not implemented yet

**Character creator** (`engine/character/`, `engine/character/build/`, `engine/charui/`, `runtime_char.c`, `ed_char.c`)
- Anatomy: the MakeHuman assets have no CC0 female genital mesh, so a
  nude body shows no vulva; the penis is a generated part placed from the
  pubis landmark (`parts_genital`, `char_parts.c`). MakeHuman's helper
  genital shape and its penis targets are not used. The chest is
  MakeHuman's breast macro (cup from chest size, firmness from chest
  shape, `humanoid_anatomy.kcbase`); it is never a live shape, so a chest
  slider re-bakes.
- Underwear cover: the bake can draw an underwear layer over bodies
  without anatomy (`KlyCharGates.cover`, `KLY_CHAR_COVER_UNDERWEAR`), but
  neither the runtime nor the editor ever sets it, so bodies are always
  the smooth cover and the Character panel's **Underwear top** toggle
  (`cover_top`) has no visible effect.
- The editor can't preview a character's expressions: the Shape Keys and
  Animation panels read the selected entity's `KlyAnimRig` and
  `KlySkinnedMesh`, which character entities get only in the runtime,
  and the Character panel has no expression control. Scripts have no
  call to set a morph weight either (`kly_anim_set_morph` is engine C
  API), so expressions are played from clips and graphs only.
- The creator a script opens (`kly_open_character_creator`,
  `kly_runtime_char_creator` in `runtime_ui.c`) is opened without a
  preview ECS, presets or a parts and wear library: no 3D preview, no
  presets, the Pose, Expression and View buttons are shown but do
  nothing, and the Parts and Wear lists say none are installed. Only engine code that calls `kly_char_creator_open` itself
  gets the full screen.
- Two ways to point an ear: the **Ear point** slider (MakeHuman's pointed
  ear target, `mh_sliders.inc`) and the **Pointed ears** part. Version 1
  `.kchar` files with an ear point get the part as well and keep the
  slider's value, so both apply.
- Skeletal sliders: body fat and muscle drive MakeHuman's macro corners,
  and face width, face length and jaw width targets that scale the whole
  head; all of them move the skeleton, so they re-bake (as presentation,
  age and height do) rather than move live shape weights.
- Deep bends (`joint_bend_morphs` in `char_bake.c`, `char_correct.c`): the
  elbow's and knee's correctives are made at 45, 90, 112.5 and 135
  degrees, each fitted to the body (arc length, crease depth, strength
  and sideways spread chosen for the sections at the sample and halfway
  from the one before): the importer fits each macro corner's body
  (BFIT), and a bake refines the best of its corners' shapes and their
  blend in one pass over each choice and one over the spread and
  strength together, on the left limbs only (the right take the same;
  an interactive bake takes the blend until its refinement lands); the
  hip's and the arm's raise correctives at 45, 90 and 135 (the arm
  forward at 45 and 90, the arm back and the thigh out at 45), not
  fitted. All are blended by hat weights. Up to 112.5 degrees the
  elbow's and knee's sections stay within 10% of rest either side of the
  joint and within 0.87 to 1.22 across it (the plane bisecting the
  bones) on the test's four bodies
  (`character_bends_and_twists_keep_volume`). Past it the limb's halves
  are in contact: the flesh stops where they meet and spreads sideways
  (up to 2.5 times) instead of passing through, but not all the pressed
  volume comes back. At 124 and 135 degrees the worst measured is the
  calf under the thigh at 135 (0.84 of its rest section on the default
  and the heavy body, 0.89 muscular), the forearm and upper arm of the
  muscular body at 135 (0.80 / 0.89) and the default's (0.86 / 0.89),
  and across the bend 0.80 to 1.43 (the most at 124, halfway between two
  fitted samples); the test allows 0.75 either side and 0.75 to 1.5
  across there. Real flesh compresses too; a contact solve moving the
  volume along the limb would close the rest. Past the last sample the
  corrective holds. The shapes are discrete choices over a flat optimum:
  many give nearly the same sections, so neighbouring corners pick very
  different ones and a blend of them is no fit on its own (measured:
  sections 0.06 from the body's own fit at the median, 0.7 at worst),
  hence the refinement in each bake. A smooth parametrisation (the reach,
  strength and spread continuous, solved by least squares on the
  sections' errors) would vary smoothly with the body; then the corners'
  blend could be used as is and the bake would not fit at all.
- The armpit (`axilla_morph` in `char_bake.c`, `CHAR_BEND_AXILLA`): the
  hollow under a raised arm is one corrective made with the arm raised to
  the side and driven by the arm's elevation, its folds rounded cords at
  the pectoral's and the latissimus' borders, not muscle; the tests ask
  for a hollow at least 3.5 mm deep at 90 degrees and 4 mm overhead
  (`character_raised_arms_keep_the_shoulder`). The clavicle's corrective
  takes out the volume the shoulder rhythm adds to first order only.
- The forward raise's correctives are fitted in the bake's own model of
  the pose (the arm turned about the joint), without the shoulder
  rhythm's clavicle turn or the armpit's corrective that the secondary
  motion adds, so what it scores is near the drawn pose's sections, not
  them (the upper arm's quarter section in the drawn pose at 90 degrees:
  0.97 to 1.05 of rest on the eight test bodies). The anterior armpit
  fold it leaves is a sharp crease in the skin, not a muscle's rounded
  edge; and the body loses up to 0.9% of its volume there.
- A bend corrective's weight is undefined with its bone turned right
  round (its rest direction reversed: the arm through the head), where
  the swing's axis is; the weight jumps there.
- Worn hair draws a pale patch on the crown (`short03`, `long01`) and
  `bob02` draws nearly white at the default tint: the converted items'
  textures, not tinted towards the hair colour.
- Worn hair (`mhclo_part`, `char_wear_skin`): every vertex of a wear item
  takes the skin weights of the three body vertices its MakeHuman
  binding names, so hair bound to the face and neck follows them: a bob's
  ends move with the jaw when the mouth opens. Worn hair has no strand
  rig, so it doesn't swing.
- Stand-ins (`char_proxy.c`) are a capsule per bone on the young adult's
  skeleton at the body's presentation and height (`char_proxy_rest.inc`,
  regenerated with `klyto-charbase --emit-proxy-table`); they don't follow
  build or age.
- A project's own parts and wear (`ed_charsrc.c`) compile on the editor's
  UI thread when their sources change, so a large clothing item holds a
  frame for a moment. A game running in Play keeps the library it started
  with: items compiled while it runs appear in the in-game creator at the
  next Play. `klyto-build` (the command-line game build) ships what the
  editor last compiled into `.klyto/cooked/character/project` and doesn't
  compile sources itself; for CI, run `klyto-charbase --base DIR --parts
  SRC --wear SRC --out DIR` into that folder first.
- Bake timings: the expressions carry about 1100 generated correctives
  (`build/mh_expr_pairs.c`), and skeletal slider re-bakes with long hair
  need workers (`kly_char_baker_set_jobs`) to stay near the frame;
  `character_bake_timings` (ReleaseFast) measures them. With live shape
  morphs a skeletal re-bake also builds the live shapes' targets, their
  strand rig and collider deltas and the garment corrective; interactive
  bakes (`KlyCharBakeOptions.interactive`) leave every morph target's
  deltas, the push-out in creases and the garment corrective to
  `kly_char_baker_refine`, which lands the full bake's bytes in the
  background.
- Expressions and live shapes lag a few frames during a slider drag: an
  interactive bake builds no morph targets. While the output vertex
  layout is unchanged it keeps the last bake's, so a smile or a live
  shape shows its deltas from the body before the drag step (slightly
  off where the slider moved the body under it); after an edit that
  changes the layout (a part, a garment, a limb difference) expressions
  and live shapes show nothing until the refinement lands. Garments in
  creases also miss the garment corrective until then. The refinement
  runs once a frame passes without an edit and takes about as long as a
  full skeletal re-bake, so they catch up a few frames after the slider
  stops. Measured (long hair, T-shirt, pants and shoes, live shapes;
  four workers on a 4-core VM under a load of about 7, roughly 1.5x
  slower than quiet), minimum of nine: skeletal interactive re-bakes
  took 15-17 ms, and 12-13 ms with goat legs and a tail (about 10-12 and
  8-9 ms quiet); their refinements took 37-40 ms.
- Painted faces (`lighting.slang`'s contour and tempera, `char_skin.c`):
  the contour follows the smooth normal's turn from the eye and the depth
  gaps where one form passes in front of another; it draws no line between
  two touching objects at the same depth (there is no object-ID buffer),
  and creases seen face on (the lid crease, the lips' edges, the nose's
  wings) are painted into the skin instead. Its width follows the turn's
  screen derivative, so it widens a little where a broad form turns
  slowly, and it fades out once a pixel covers more than about 12 mm.
- Textures (`char_skin.c`, `char_cloth.c`, `char_paint.c`): the face is a
  small part of the 1024 square skin, so its pores and fine lines read as
  soft relief only up close; the procedural clothes' texture is half the
  skin's size, so fabrics are painted at the scale they read at (ribs at
  hems and cuffs, twill, slubs, grain), not thread by thread. Changing a
  garment's colour repaints the clothes' texture, as a skin edit repaints
  the skin's; painting is most of a first bake.
- Sculpted hair (`char_sculpt.c`, `char_hairfield.c`, `char_hair.c`,
  `char_locks.c`, `char_beard.c`): the mass is an implicit field meshed
  by dual contouring on columns along the scalp's rays (5 mm apart), which
  limits how fine a groove can be. Within a cut most locks are the growth
  field's streamlines, not designed ones. Coils are a texture on the cap
  and the mass's clumps, not modelled helices. When the head bows,
  nothing keeps what hangs below a beard's chin out of the neck (it is
  skinned to the neck and upper chest, with no collision). The hanging
  locks and the mass are vertices that head-moving live targets (face
  width, length, fat, ears) carry, and a hair length drag remakes the
  mass, its locks, the strand rig and the cap. Hanging locs, box braids
  and twists collide with the head, neck, shoulders and upper back
  capsules and with a depth map of the torso (front and back per
  centimetre, the worn clothes' standoff added): a lock past the
  torso's side is the capsules' alone, and none collides with another.
- Shoes (`char_shoe.c`): a shod bake stands on its soles (the body
  lifted by about 1.2 cm), but a clip retargeted onto that skeleton
  (`kly_char_retarget_clip`) places the feet where the source's are,
  scaled by the hips' heights, not knowing the sole: under foot IK the
  soles can sink by most of their depth while it plays. On about one
  random body in a hundred two triangles fold sharply at the back of
  the cuff, where the closed heel meets the opening, and the sole's
  edge under the toe can ripple slightly.

**Content pipeline** (`engine/assets/cook_model.c`, `engine/editor/ed_graph.c`, `engine/editor/ed_char.c`, `tools/blender/`)
- Embedded images: the model importer reads images only as image assets
  beside the model. **File > Import Assets...** (and a file dropped on
  the editor) unpacks a `.glb`, or a `.gltf` with `data:` images, into a
  `.gltf`, a `.bin` and image files, and the `.blend` export writes glTF
  Separate; but a `.glb` saved straight into `assets/` cooks untextured,
  with an `embedded image ... is not read` warning per image.
- The `.blend` export doesn't apply modifiers (applying them in Blender's
  glTF exporter drops shape keys on a mesh with any modifier other than
  an Armature).
- Graph comments and groups: the `.kgraph` format and `kly_graph_*` keep
  them, but the Graph panel can't show or create them; subgraphs are the
  way to group nodes in the editor.
- Retargeting (the Character panel's **Retarget a clip**) takes the clips
  of imported rigged models only, not standalone `.kanim` clips: the clip
  needs its source skeleton, which a `.kanim` doesn't carry.

**Platforms**
- macOS (MoltenVK) builds but is untested. CI runs the macOS test jobs
  without letting them fail the run (`continue-on-error`), so they report
  but don't block. They stop at configure for now: there is no prebuilt
  Slang for macOS in build.zig.zon, and the runner has no slangc on PATH.
- WSLg (WSL2's Weston + Xwayland): a real X11 full-screen switch makes
  Weston's RDP rail shell crash (`/mnt/wslg/stderr.log`: weston "terminated
  with signal 11"), which drops every X client. The platform emulates full
  screen there with a borderless window over the display
  (`KLY_NATIVE_FULLSCREEN=1` asks for the real one); a window destroyed while
  WSLg still has an update pending for it has been seen to crash Weston the
  same way. SDL's Wayland backend on WSLg hangs presenting, so it isn't used.
- Reconnecting after a lost display on X11 needs the static SDL the build
  links (its XCloseDisplay pointer is wrapped): Xlib reads a display's exit
  handler before it calls the process-wide IO error handler, so SDL's
  private second connection can't be guarded through Xlib's API (checked
  against libX11 1.8). On Wayland the platform notices the lost compositor
  (the `wl_display` in error) and reconnects on `WAYLAND_DISPLAY` the same
  way; the steps are tested as a state machine
  (`platform_display_link_state_machine`), and the X11 path end to end on
  Xvfb, but the Wayland path has never run against a real compositor that
  went away and came back (none to test against here): that SDL's video
  quits cleanly on the dead display, that a Vulkan surface made on the new
  connection presents, and what a compositor does with clients of its old
  instance are unverified. Other backends (Windows, macOS) stay lost.
- The Windows windowed CI job (`windowed-windows`: lavapipe through
  jakoch/install-vulkan-sdk-action, in the main and nightly tiers) has not
  had a green run yet: its first runs will show whether the loader and
  lavapipe are where its search looks (it prints what it finds) and
  whether lavapipe presents to the runner's desktop. Locally, Windows test
  executables started through WSL interop run in session 0 (no visible
  desktop), where the NVIDIA driver fails `vkCreateSwapchainKHR` with
  `VK_ERROR_OUT_OF_DEVICE_MEMORY`, so the windowed tests skip there (run
  them from a desktop terminal).
