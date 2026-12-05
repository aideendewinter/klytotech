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
  the outside), and reflections show the sky indoors too. Clouds cast no
  shadows on the ground, and the night sky has no stars or moon.
- Auto exposure meters the sky with the scene (the 40th to 95th
  percentile of the whole image), so a bright sky darkens the ground; the
  example's worlds compensate with their environment's exposure.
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
  These figures predate the bend correctives' growth from 12 morphs to
  36 (three angles a joint, and the arm back, the thigh out, the hip's
  torso side and the clavicle) and the template's from 27,904 triangles
  to the modelled toes' and nostrils' (about a sixth more), which add to
  the expressions and correctives stage and to every per-vertex stage
  roughly in proportion; not measured yet.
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
  so the lid's thickness no longer crosses the lower margin). The lips' seam is a narrow gap at rest (half a
  millimetre: closing it fully would let the lips cross each other in
  some expressions); the teeth and tongue sit behind it, so it reads as
  a fine dark line.
- Shading and textures (`char_skin.c`, `char_cloth.c`, `char_paint.c`):
  the head's chart gives the face about 1.4 times the texels across and
  1.3 times down that it had, but the face is still a small part of the
  1024 square skin, so its pores and fine lines read as soft relief only
  up close; the clothes' texture is half the skin's size (a texel is
  about 4 mm: doubling it would quadruple the clothes' painting, most of
  a first bake), so fabrics are painted at the scale they read at (ribs
  at hems and cuffs, twill, slubs, grain), not thread by thread.
- Hair (`char_sculpt.c`, `char_hairfield.c`, `char_hair.c`, `char_locks.c`,
  `char_beard.c`): the sculpted mass is an implicit field (a base layer
  over the scalp blended with lock strokes, swept sections between an
  ellipse and a squircle) meshed by dual contouring on columns along the
  scalp's rays, so a lock can pass over another and curl under itself.
  What leaves the mass (tips, long hair's hanging locks, curls, a
  ponytail's tail) shares its first rings with the field and its sweep
  starts inside the mass, so the two surfaces meet in a fillet rather
  than a crease; the cards and the strand rig still drive them as
  before. Short and long cuts have designed locks (a short cut's three
  front locks, a long cut's two face-framing ones) shaped by the
  recipe's sliders and mirrored by the parting; the growth field's
  streamlines fill the rest of the scalp around them, so within a cut
  most locks are still the field's. The mesh's vertices sit where the
  field's surface is (not on a fixed grid), so grooves are sharper than
  the 5 mm columns, but the columns still limit how fine a groove can
  be. Live shapes turn the growth direction with the surface
  (`KlyCharMorph.tangents`, on the hair's vertices only). A beard's mass
  is the same field over its own columns round the lower face: under
  the chin its underside is modelled from below, rising back to the
  throat, and the field keeps it 2 mm off the chest at rest. When the
  head bows, nothing keeps what hangs below the chin out of the neck
  (it is skinned to the neck and upper chest, with no collision).
  Coils are a texture on the cap and the mass's clumps: modelled helices
  for coily hair would cost several times the coily mass's triangles
  (Curly-Cue's helices are painted; curly hair's ringlets are modelled).
  Changing the hair's colour repaints the cap's texture as well as the
  skin's (the sculpted hair takes its colour from its material).
- Hands, feet and head (`char_cage.c`, `char_body.c`, `char_template.c`):
  the thumb still grows from the whole side of the hand (adducted along
  it); its web is a sheet in the field and two rings of the cage, so a
  thumb posed away from the palm stretches it over more of them, but far
  out it still thins. The smoothing at the thumb's root puts what it moved
  back on the field wherever that turns no face by more than about 35
  degrees; what stays off is most of the template's vertices more than
  1 mm off it (the fit test allows 1%), and the folds test allows 4 square
  millimetres folded by the root (it allowed 12; these limits are set from
  the change, not yet measured). The ears are modelled in the field (the
  helix's rim, the antihelix and its two crura, the concha's bowl, the
  tragus, the antitragus and the lobe) over a finer patch of the head's
  cage, but as relief on a flap blended into the skull: the helix doesn't
  curl over the scapha and there is no hollow behind the ear. The lid's
  crease and the lip line have a second loop just outside them and each
  nose wing a column of its own by its crease; the rest of the head's cage
  keeps its 16 columns. The nostrils and toes are modelled (each nostril
  an opening into a shallow pocket that follows the nose's tip, each toe a
  tube of its own); the template's budget is now 40,000 triangles (about
  2,200 quads more for the ears, the face's second loops and the thumb's
  web: some 13% more vertices for every per-vertex stage of a bake, not
  measured). Under full cheeks (`cheek_fullness`, `fat_face`) the lower
  lid's lowest vertices are moved out along the field's gradient onto the
  cheek rather than lifted, which keeps the slight bump there smaller.
- Changing a garment's colour repaints the clothes' texture (tens of milliseconds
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
  the elbow's, knee's, hip's and the arm's side raise's correctives are
  made at 45, 90 and 135 degrees (the arm forward at 45 and 90, the arm
  back and the thigh out at 45) and blended by hat weights, so a bend is
  exact at those angles and interpolated linearly between them (sections
  within about 12% of rest at the samples, 14% between them); past the
  last sample it holds (the arm forward's fades out overhead).
  The armpit's folds are cords at the pectoral's and the latissimus'
  edges on the hollow, not simulated muscle. The clavicle's corrective
  takes out the volume the shoulder rhythm adds to first order only
  (the change is measured on the rest pose's rhythm, not per pose).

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
