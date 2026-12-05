# Known issues and open work

What v1 does not do yet, and design concerns found in review that were not
fixed. Each item names where it lives. Fixed bugs are in the git history.

## Not implemented yet

**Rendering**
- The temporal upscaler accumulates display values (after tonemapping)
  and reprojects portal and world-shift composites with the main view's
  depth and motion; in the test scenes it resolves about as much detail as
  the spatial path, not more.
- The procedural sky has no light probes: interiors take the sky's ambient
  through their walls (only screen-space AO and the lamps tell a room from
  the outside), and reflections show the sky indoors too. Clouds cast
  shadows only where the world's **Cloud shadows** is set, and without a
  celestial sky (**Suns, moons and stars**) the night sky has no stars or
  moon.
- Auto exposure meters the sky with the scene (the 40th to 95th
  percentile of the whole image), so a bright sky darkens the ground; the
  example's worlds compensate with their environment's exposure.
- The editor previews a world's grade without its LUT (the game's LUT
  images are loaded by the runtime only).
- Foliage (`engine/terrain/terrain_render.c`, `shaders/terrain.slang`):
  types drawn with a shader-graph material move only by their material's
  offset (no built-in wind) and switch levels of detail at the band edges
  without the dithered cross-fade (they shrink away at the far end);
  models (`mesh=`) have one variant, up to four material slots (base
  colour and texture only) and levels simplified at load; HLOD bakes give
  built-in shapes their type's flat colour (no card textures, the last
  level's solid shapes). The painterly textures and the shapes' variants
  are generated when a terrain renderer is created (tens of
  milliseconds, single-threaded). Tree crowns don't respond to their
  neighbours (no crowding or shading by nearby trees); a tree's age
  follows its scale only through the young variants' share.

**Character creator** (`engine/character/`, `engine/charui/`, `runtime_char.c`, `ed_char.c`)
- Skeletal slider re-bakes with long hair meet the 8 ms goal only with
  workers (`kly_char_baker_set_jobs`: the editor's bakers have a job
  system of their own, the runtime's use its workers when it has some).
  `character_bake_timings`, ReleaseFast on a 4-core VM shared with other
  builds (busier than for the earlier figures: the same code measured
  about a fifth slower), best mean per slider (hip width / shoulder width
  / leg length) over six edits in four runs: on the calling thread alone
  t-shirt and pants 6.0 / 6.3 / 8.2 ms, coat over a long-sleeved top 7.6 /
  7.7 / 10.0 ms, skirt over pants 7.7 / 6.5 / 9.1 ms (the code before the
  last changes, in the same runs: 6.4 / 7.5 / 8.5, 7.8 / 8.6 / 10.1, 7.9 /
  7.6 / 9.1 ms; earlier, on a quieter VM, the coat's leg length was 8.3-8.4
  ms); four workers 5.5-7.5 ms, within the runs' noise of before. Hip and
  shoulder width keep every face shape (expressions and correctives) from
  the bake before; leg length changes the stature, which rescales every
  morph. The coat's leg length misses the goal on one thread; its stages
  in these runs (ms, best of 24 edits): the push-out 5.6 (the full body
  grid 0.7, the pushes 3.9, keeping the results 0.2), the expressions and
  correctives 1.4, the geometry 1.1 (tangents 0.7), the rest positions and
  body 0.8, the output hashes 0.26 (0.39 before they took four lanes), the
  rest under 0.3. What bounds it is the push-out, which redoes every vertex
  when the stature changes, and that can't be reused exactly: dividing the
  stature's scale out (pushing in the unscaled space and scaling after)
  isn't enough: leg length also moves the unscaled body above the knees,
  whose rest is the template plus the weighted target deltas summed per
  vertex, so even where the move is a translation the moved region's
  coordinates change in their low bits; and a garment vertex's evaluation
  (its binding to body triangles plus an offset along their normal) and
  push (nearest-triangle searches within a few centimetres) near the
  knees, crotch or a hem read triangles of both regions, so no frame local
  to one region gives both sides the same bits. Reuse would need the
  binding, the push and the body all computed per region in such frames
  with the translation added last, which changes what a fresh bake
  computes everywhere near a region boundary. The same goes for the face
  shapes' normal deltas (the head's coordinates move in their low bits
  too), which is why every expression's normals are made again (the faces
  a shape doesn't move take the body's own normals). Searching from the
  binding's own faces first, a finer grid or the quads' corners copied
  next to their bounding spheres don't speed the push up (measured).
- With live shape morphs (the editor's bakes and the in-game creators')
  a skeletal re-bake also builds the live shapes' targets, their strand
  rig and collider deltas, the garment and hair corrective and, per
  target, the push-out in creases; that last part is most of a full
  re-bake. The editor's and, with workers, the runtime's bakes are
  interactive (`KlyCharBakeOptions.interactive`): they leave the creases to
  `kly_char_baker_refine`, which runs in the background after a frame (a
  tick) that changes nothing and lands later, byte for byte the full bake.
  The face's live shapes (43 of the 63 targets: nose, lips, jaw, cheeks,
  ears, brows...) keep their morphs and rig deltas while nothing they read
  changes (`face_key` in `char_bake.c`): a hip width drag remakes none of
  them, shoulder width moves the neck and the hair colliders (their rig
  deltas and the morphs of those that move the strands are made again),
  leg length rescales them all. The same timings with live shapes (a
  designed body and face: muscle, fat, waist, thighs, nose, jaw, cheeks;
  the three outfits), same runs, before / now: four workers interactive
  10.9-13.3 / 9.0-13.2 ms (hip width 10.9-12.0 / 9.0-10.4), its
  refinement 30-38 / 18-24 ms, a full re-bake 39-49 / 27-32 ms; one
  thread interactive 22-30 / 17-28 ms, refinement 97-112 / 57-70 ms, full
  114-133 / 71-90 ms (the base's face and body targets no longer carry
  stray deltas on the toes, which every one of them made the shoes' crease
  push-out redo). Interactive bakes still miss the 8 ms goal on four
  workers: the push-out (2.3-2.9 ms of serial and parallel work), the
  expressions (1.0-2.4 ms, sharing the workers with the live shapes'
  rigs), the live shapes' morphs (2.3-3 ms) and the serial stages around
  them are most of it, and the leg length's rescale leaves nothing to
  keep. A weight edit (a live shape slider) pushes the garments in creases
  and the hair cap out again (`KlyCharBake.crease_rest`): about 2 ms on
  one thread and 1.2 on four workers for 1900 garment vertices, 0.9-1 ms
  for the long hair's cap alone, and writing them into the mesh 0.04 ms.
- Painted faces (`pbr.slang`'s contour and tempera, `char_body.c`,
  `char_skin.c`): the contour is drawn by the built-in shader's FULL path
  only (the BASIC path and shader-graph materials draw none) from the
  smooth normal's turn from the eye, so it follows silhouettes and the
  folds that face away; creases seen face on (the lid crease, the lips'
  edges, the nose's wings, the mouth's corners) are painted into the skin
  instead, and where one form passes in front of another without turning
  away (a cheek over the far nose wing in three quarter) there is no line.
  Its width follows the turn's screen derivative, so it widens a little
  where a broad form turns slowly, and it fades out once a pixel covers
  more than about 12 mm. The tempera half-tones follow the sun alone
  (local lights shade without the hue's turn) and know no cast shadows.
  The upper lids rest at 9 degrees above the eye's centre, the lower ones
  at 37 below (a closing upper lid now stops where its own vertex
  is as high as the lower lid's top, at its own distance from the eye,
  so the lid's thickness no longer crosses the lower margin). The lips' seam is a narrow gap at rest (about a
  millimetre, the cage's own); the teeth and tongue sit behind it, so it
  reads as a dark line, and open lips show the teeth a little less than
  before. Brows are painted with the hair (not arched by the face's
  stylization).
- Shading and textures (`char_skin.c`, `char_cloth.c`, `char_paint.c`):
  the face gets a small part of the atlas (about 200 by 100 texels of
  the 1024 square skin), so its pores and fine lines are band-limited
  away and read as soft relief only up close; the clothes' texture is
  half the skin's size (a texel is about 4 mm), so fabrics are painted
  at the scale they read at (ribs at hems and cuffs, twill, slubs,
  grain), not thread by thread. Hair (`char_sculpt.c`, `char_hair.c`, `char_locks.c`):
  the sculpted mass is a height field over the scalp (along rays from
  inside the head), so it can't overhang: a lock can't curl under
  another, and what leaves the scalp (tips, long hair's hanging locks,
  curls, a ponytail's tail) is a separate swept lock overlapping it, its
  seam a crease rather than a merge; the mass's vertices are about 5 mm
  apart, so its grooves are soft and its painted strokes (vertex colours)
  broad; its locks are placed by the growth field's streamlines, not
  designed one by one: the cut's recipe (parting, fringe, volume on top,
  length in front) makes a style a particular cut, but within it the
  locks' layout is the field's, not an artist's (a short cut's top still
  reads a little lumpy up close).
  The free locks over the scalp are bound to the head; long hair's hanging
  locks and a ponytail's tail follow the strand rig a few centimetres below
  where they leave the mass; afro puffs and bantu knots are rigid on the
  head (no guides of their own); the growth direction is baked into the
  tangents at rest (live shapes don't turn it). A beard's mass is a
  height field along horizontal rays round the lower face (`char_beard.c`),
  so under the chin it is a single surface hanging over the neck (its
  underside closes over a short band, not modelled from below), what
  hangs below the jaw binds to the jaw (it swings with the jaw open and
  doesn't press against the neck or chest); coils are a texture on the
  cap and the mass's clumps (Curly-Cue's helices painted, not modelled;
  curly hair's ringlets are modelled). The levels of detail switch
  (coarser triangles while the head covers under 5% of the view's
  height, coarser again and the `hair.tips` submesh out under 2%,
  `rt_anim_set_material_lod`, with a 15% margin back), so they pop
  rather than fade; the coarser levels' blocks meet the finer cells at
  the mass's edges with T-junctions (hairline cracks a pixel wide at
  most at that size); the editor's viewport (its own skinned instances)
  always draws full detail. Changing the hair's colour repaints
  the cap's texture as well as the skin's (the sculpted hair takes its
  colour from its material). The thumb is
  adducted along the hand's side (it grows from the whole side), so a
  thumb posed away from the palm stretches the web's few rings; a few
  square millimetres of skin stay folded in the crease on the palm's
  side of the web (`character_thumb_root_has_no_folds` allows 12), and
  the skin's painted value steps where the hand's back and palm charts
  meet on the thumb, which now covers the hand's side from the wrist: on
  mid tones a lighter patch with stepped edges shows on the back of the
  hand by the thumb's root (each chart's coarse value field is its own). The thumb's smoothed root leaves about
  1.5% of the template's fitted vertices more than 1 mm off the field
  (the fit test allows 2.5%). The head's cage
  models the lid crease, the lip line, the philtrum and the cupid's bow,
  but still with 16 columns: the nose's wings and nostrils are the
  field's forms over a few rings (no modelled nostril openings), the ears
  are one ellipsoid's shell, and the lids' crease and the lip line are
  a ring each (soft at a lineup's distance, a little faceted in close
  ups of a half-closed lid). The skull stays as wide as before (the hair's
  head collider is a sphere through the skull's back and top: a
  narrower skull shrank it and let the long hair's strands sink 6.7 mm
  into it under a raised arm, against the 4 mm the test allows), so the
  oval reads from the temples' hollows and the face's narrower planes
  rather than a narrower skull. Under full cheeks (`cheek_fullness`,
  `fat_face`) the lower lid's lowest vertices are lifted onto the cheek
  and smoothed into it, which leaves a slight bump there. Toes are
  painted on the foot's one
  rounded front (grooves, nails); the template's triangle budget (27,904
  of 28,000 used: the head's new rings took 1,696, the fingertips' and
  thumbs' last rings 1,280, the thumbs grown from the hand's whole side
  96) leaves no room for modelled toes. Changing a
  garment's colour repaints the clothes' texture (tens of milliseconds
  on the workers), as a skin edit repaints the skin's. Painting is most
  of a first bake: `character_bake_timings`' full bake (512 square
  textures, one thread, ReleaseFast) went from 58 to 127 ms with the
  normal and ORM maps, the clothes and the hair's strands (the rows run
  on the workers when the baker has some; skeletal re-bakes keep the
  textures and stayed within a few percent, the live shapes'
  refinements within about 10%: the shells' copies at UV seams).
- Hair (`char_sculpt.c`, `char_hair.c`, `char_locks.c`, `char_beard.c`):
  the sculpted hair's vertices cost live shapes' bakes, though less than
  they did. `character_bake_timings`, ReleaseFast, the 4-core VM, with
  live shapes, long hair and a t-shirt and pants, before / after the last
  changes (in the same session; the face pass merged in between): on one
  thread an interactive hip width drag 24.5 / 19.9 ms, shoulder width
  37.0 / 23.3, leg length 39.2 / 25.9, their refinement 90 / 58 ms; on
  four workers 11.9 / 10.7, 14.8 / 11.2, 15.0 / 11.6 and 27 / 19 ms
  (below the lock cards' figures; with no hair, in a busier run than
  these, hip width 16 ms and its refinement 46 on one thread). Hair
  length drags and first bakes are unchanged (long 26.9, short 23.4,
  coily 39.3 ms on one thread). Two things made the difference: a live target that moves
  the hair's colliders but not where a guide comes to rest leaves the
  guide and its hanging locks alone (they were made again, lock by lock,
  for every such target), and the sculpted styles' cap and beard shell
  lie close enough over the skin (0.5 mm) yet keep a smaller gap (0.2
  mm), so they no longer read as sitting in a crease everywhere (each of
  their vertices was pushed out again for every target in the
  refinement). The hanging locks and the mass are still vertices that
  head-moving targets (the face's width, length, fat, ears) carry. A hair
  length drag remakes the mass, its locks, the strand rig and the cap
  (the scalp's rays are kept per base). Triangles per style (cap and the
  scalp's tubes / mass and locks / hanging locks) are printed by
  `character_hair_volume_styles_and_locks`: short 2.5k / 4.9k / 0, long
  2.5k / 4.9k / 6.0k, curly 2.5k / 12.0k / 0 (its ringlets), coily 2.5k /
  9.8k / 0, afro puffs 2.5k / 8.0k / 0, ponytail 2.5k / 4.9k / 1.5k, box
  braids 14.3k (their relief is geometry) / 0 / 0, twists 13.2k, locs
  12.1k, against the body's 25k; facial hair's mass and locks: a
  moustache 0.4k, a goatee 1.4k, a short beard 6.7k, a full beard 8.4k.
  The levels of detail cut the mass and locks to about a third and an
  eighth (short hair: 4.9k / 1.4k / 0.6k) without a vertex more.
- Twist and bends (`char_correct.c`, `joint_bend_morphs` in `char_bake.c`):
  the forearm's twist bone takes the hand's twist about the forearm, so a
  clip that keys pronation on the forearm bone itself (some do) still
  turns the whole forearm against the upper arm at the elbow (dual
  quaternions keep that from collapsing, but it isn't spread). The inner
  thigh takes none of the thigh's twist (the legs' contact cones are
  fitted to it, and a twisted inner thigh would cross the other leg
  where the cones don't). Each bend corrective is made at 90 degrees and
  weighted linearly with the bend (sections within about 8% of rest at
  90 degrees, less exact in between and beyond, clamped at 90); bends
  in other directions (the arm back, the thigh out to the side) have
  none, and the hip's keeps the limb's side of the joint only, not the
  torso's. The shoulder has two (the arm to the side, which also covers
  overhead, and forward) and pushes only the arm's share of the skin; the
  armpit's hollow is a third, made with the arm to the side and driven by
  the elevation alone, so an arm raised forward gets the side raise's
  hollow (turned with the arm's share of the skin), and the folds are the
  hollow's edges rather than modelled muscle. The shoulder rhythm
  (the clavicle rising with the arm) adds some volume: the skin round
  the clavicle stretches up with it (the body's volume 0.7% over rest
  with an arm out to the side, 2.4% overhead).

**Example project** (`examples/jac`)
- The furniture and props from the art packs (`zig build example-assets
  -Dfetch-art`) are drawn only: they have no colliders, so Jac walks
  through the couch. A collider that exists only when a pack is fetched
  would make the game play differently with and without it; colliders
  authored by the generator for every prop (packs or not) would change
  where Jac and the crate can go, and the story's tests with them.
- The kit is made for one-storey rooms: its floor tile carries the
  storey's ceiling, and its walls their skirting and cornice, so a room
  painted taller in the editor gets a closed storey under its top (the
  Room tool tags a one-storey room's cells "floor" only, and the solver
  can't tell a tile which storey it is in).
- The Meadow's pond is a transparent sheet over a basin in the terrain:
  no refraction, depth tint or foam at the shore; its reeds are the
  built-in grass clump drawn tall. The hand-placed groves and stones are
  written with the Meadow's scattered foliage, so rescattering the zone
  in the editor drops them.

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
