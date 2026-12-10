# Character base, part and wear files

These are the binary files `klyto-charbase` writes into
`share/klytotech/character` (and games copy into `.klyto/cooked/character`).
They are build outputs: never committed, never edited by hand. The sources
are the MakeHuman assets (CC0, pinned in `build.zig.zon` as `art_makehuman*`)
and the parts under `assets/character/parts/`.

## Common rules

- **Byte order and types:** little-endian. `u8/u16/u32/u64`, `i16`, and IEEE `f32`.
- **Validation:** readers check every count, index and float before using it. A truncated or corrupt file fails cleanly, with one logged error and no partial base.
- **Determinism:** the same sources always give the same bytes. `klyto-charbase` parses numbers without `strtod`: integer mantissa, decimal exponent, then one IEEE division. It sums in a fixed order using `cm_*` math, and never depends on hash-table iteration order.
- **Units and axes:** metres, +Y up, +Z front, +X the character's left. MakeHuman's decimetres are converted on import.
- **Chunked layout:** a file is a header followed by chunks. Each chunk is `u32 tag, u32 size` and then `size` bytes.
  - Unknown tags are skipped, so later chunks can be added without a version bump.
  - A missing required chunk is an error.
  - Chunks appear in the order listed below.
- **Quantised deltas:** shape and expression targets store each delta as `i16 x, y, z` with a per-target power-of-two quantum `q = 2^-k` metres. Decoding is `d = (float)i * q`, one exact multiply. `k` is the largest value that keeps every component in range.
- **Strings and lists in `META`:** a string is a `u8` length and that many bytes (no NUL); a list is a `u8` count and that many strings.
- **Index runs:** vertex index lists are stored as runs, `u32 run_count` then `(u32 start, u32 length)` pairs, ascending and non-overlapping. Deltas follow in index order.

## Core base: `humanoid.kcbase` ("KCB2")

Header: `u32 magic "KCB2"`, `u32 KLY_CHAR_BASE_VERSION`, `u64 source hash`. The source hash covers the pinned package hashes and the importer's tables.

Vertex numbering: the `nv` render-visible body vertices come first, then the `nh` hidden helper vertices (tights, skirt, hair, eyes, teeth, tongue, eyelashes, genital). MakeHuman's `joint-*` cubes are dropped after their means are taken. Faces only reference body vertices. Helpers exist so bindings can follow them through every target.

Chunk tags are four bytes, padded with spaces: `TOPO`, `UV␣␣`, `SKEL`, `SKIN`, `COR␣`, `RING`, `TGTS`, `FILD` (the `FIELD` chunk), `SYSM`, `STEX`, `MHMP` (the `MHMAP` chunk), `BFIT`. `COR`, `RING`, `FIELD`, `SYSM`, `STEX`, `MHMAP` and `BFIT` are optional: without `RING` the limb cuts are off (limbs stay whole). The engine reads only these files.

| Tag | Contents |
| --- | --- |
| `TOPO` | `u32 nv, nh, nf`; `nv + nh` positions (`f32×3`, the default body); `4·nf` quad indices, counter-clockwise from outside; per face `u8 group (G_*), u8 region, u32 flags (FL_*)` (the region: on a limb, the number of its cut rings the face lies beyond; else 0); per body vertex `u32 mirror` (bit-exact match of `(-x, y, z)`; the build fails if any vertex has none). |
| `UV` | `u32 nr` render vertices; per render vertex `u32 body vertex, f32 u, v`; `4·nf` corner render indices; per face `u8 chart`; `u32 chart_count` then per chart `f32 u0, v0, u1, v1`. These are MakeHuman's islands repacked into `u, v < 0.9`, which leaves room for caps and flare strips: each island keeps its shape, all scaled by one factor (mirror pairs stay exact reflections) and placed apart by a skyline packer. Chart ids are the `CH_*` values: `CH_TORSO` is the body island with the arms and legs, `CH_HEAD`, `CH_INNER` the mouth, `CH_HAND_*_TOP` and `CH_FOOT_*_TOP` the whole hand and foot (palms and soles are told by the `FL_PALM`/`FL_SOLE` tags or geometry), then 16 and 17 the left and right eye sockets. The arm, leg and `*_BOT` charts are empty (all zero). `CH_CAPS` is the strip `u ≥ 0.9`, which the limb caps and similar parts sample; in the clothes atlas that strip holds the shoes' own chart (`CHAR_UV_SHOE`). |
| `SKEL` | Per joint (`J_COUNT`, in enum order) `f32×3 head, f32×3 tail`; per landmark (`L_COUNT`) `f32×3`; `f32 eye radius`. Joints are means of MakeHuman joint cubes (`build/mh_joints.inc`). Twist joints sit at fixed fractions along their bones. The body is reposed to the engine's rest (`mh_build.c`): the arms at the 45° A-pose, the elbows and fingers nearly straight, the thighs straight down, the feet level. |
| `SKIN` | Per vertex (body and helpers) `u16 joint[4], f32 weight[4]`, sorted by weight, normalised, exactly mirrored. |
| `COR` | Per vertex (body and helpers) `f32×3`, the rest centre of rotation (`kly_anim_compute_centers` over the body's triangles, weight similarity σ = 0.1), exactly mirrored. Vertices with one influence store their own position (the reader checks). A bake moves each centre with its joints: `c = S·(c0 + Σ w·(J − J0))`. Optional: without it characters skin without centres. |
| `RING` | `u32 ring_count`; per ring a `u8` name length and the name, `u32 n` then `n` body vertex indices (a closed, simple loop along quad edges, in order), and `u32 m` then `m` ascending face indices (the far side: the smaller of the two sides the loop splits the body into). The loop runs so that the far side's faces hold its edges in their own counter-clockwise order; a right ring is its left ring's mirror, vertex by vertex in reverse, and a mid-plane ring is its own. Names: `cut_arm_l_root/mid/dist` and the same for `cut_arm_r`, `cut_leg_l`, `cut_leg_r` (the 12 limb cuts; the loader also makes them the cut loops, the cut bands 1, 2 and 3), `neck`, `shoulder_l/r`, `wrist_l/r`, `waist`, `hip_l/r`, `knee_l/r`, `ankle_l/r`, `head_top`, `ear_l/r`, `sacrum`. Unknown names are skipped. The importer's rings are frozen in `build/mh_rings.inc`. |
| `TGTS` | `u32 target_count`; per target the CharTarget record below. |
| `FIELD` | Head-and-neck signed distance grid: `f32×3 origin, f32 cell, u32 nx, ny, nz`, then `nx·ny·nz` `i16` distances in units of `cell / 256`. |
| `SYSM` | System meshes (optional, after `FIELD`): `u32 mesh_count`; per mesh `u8 id` (`SYS_*`, ascending), `u8 part kind` (`PART_*`), `u8 material` (`MAT_*`), `u8 0`, `u16 joint` (`J_*`); per axis `u32 a, b, f32 d0` (the offset scale); `u32 nv`, per vertex `u32 a, b, c, f32 wa, wb, wc, f32×3 offset` (BIND_MHCLO, base vertices) and `f32 u, v`; `u32 ntri` and `3·ntri` vertex indices. |
| `STEX` | System mesh textures (optional, after `SYSM`): `u32 count`; per texture `u8 id` (`SYS_*`, ascending, a mesh `SYSM` has), `u32 length` and the PNG file's bytes (under 8 MB). The base carries the eyelashes' (their alpha draws the lashes). |
| `MHMP` | The MakeHuman vertex map (optional, after `STEX`; the `MHMAP` chunk): `u32 n`, MakeHuman's `base.obj` vertex count, then per original vertex `i32` its index here (a body or helper vertex, `< nv + nh`), or −1 for a vertex the importer dropped (the `joint-*` cubes). With it a MakeHuman `.mhclo` (whose bindings name original vertices) converts against a cooked base alone, without the MakeHuman packages: the editor compiles a project's own clothes this way (`mh_wear_convert_item`), and the starter wear is converted the same way from the base as read back. |
| `BFIT` | Limb bend correctives' fitted shapes per macro corner (optional, last): `u32 corner_count`, `u32 bend_count` (`CHAR_BEND_COUNT`; a reader with another count ignores the chunk), then per corner `u8 gender, age, muscle, weight` (the corner on each axis: gender 0 female, 1 male; age 0 baby, 1 child, 2 young, 3 old; muscle and weight 0 least, 1 average, 2 most) and per bend `f32 reach, crease, gain, spread` (zeros for bends not fitted: all but the elbows', knees' and forward raises'). The importer fits them (`char_bend_fit_table`): it bakes the body at each corner (both genders; the child, young and old ages; the three muscle and weight levels) and fits each left elbow, knee and forward raise sample on it, the right's the same. A bake starts from the corners' shapes and their blend by its macro weights, keeps the best on its own body and refines it in a pass over the choices; an interactive bake takes the blend alone until its refinement. Without the chunk each bake fits its own from the default shape. The core's hash (which wear and parts files are checked against) covers the bytes before this chunk. |

**CharTarget record:**
- `u8` name length and the name;
- `i16 param` (`SP_*` or −1), `i8 side`, `u8 kind` (`TK_*`), `f32 at`;
- `u8 macro[6]` (for macro kinds; otherwise `0xff` each);
- `f32 deye`, `f32 jaw_rot`, `f32×3 jaw_t`;
- `J_COUNT` joint deltas and `L_COUNT` landmark deltas (`f32×3` each);
- for `TK_CORRECTIVE`: `u8 drv_n` and the drivers;
- `i8 k`, the index runs, and the quantised deltas.

**Target kinds:** `TK_MACRO` (universal macro corners), `TK_SHAPE` (pre-summed slider ends), `TK_EXPRESSION` (face units) and `TK_CORRECTIVE`.

**Face variation targets** (`midface_projection`, `face_breadth`, `feature_width`, `build/face_pca.c`): `TK_SHAPE` ends at ±1, the three largest principal components of head and face shape in the package's folded macro corners (less their mean per gender and age) that no face slider duplicates (weighted cosine with every face slider end at most 0.7). Each sample is low-passed first (100 rounds of uniform Laplacian smoothing of its deltas over the mesh's edges, not across the eyeballs, teeth or tongue) and loses the head's translation and uniform scale; the components come from the Gram matrix weighted by the head's falloff (a smoothstep from 6 cm to 1 cm under the chin), by cyclic Jacobi (40 sweeps). +1 is two standard deviations of the samples along a component, its sign fixed by a geometric reference on the base's landmarks so a package update can't flip it: `midface_projection` +1 moves the subnasale (the skin within 2 cm of the midpoint of the nose tip and the mouth) forward (+Z), `face_breadth` +1 moves the cheek and jaw (the skin outward of 60% of the jaw angle's width, between the chin's and the brow's heights, in front of the ear's centre) out (+X on the left), and `feature_width` +1 moves the nose wing (the skin within 1 cm of the point at 60% of the mouth corner's width, the nose tip's height, halfway between the nose tip's and the mouth corner's depths) out; the import fails if a reference's mean moves less than 0.1 mm; the falloff is applied afterwards, the eyeballs, teeth, tongue and joint cubes follow rigidly (the mean delta within 3 cm), and the result is exactly mirror symmetric. The import fails if a component bends the head's surface more than the nose sliders do (the largest change in adjacent face normals' dot product, against the nose slider ends' lower median). They are skeletal: they reshape the whole head, the head top and the joints in it included.

**Posture** (`posture_apply`, `char_bake.c`) is no target: a slouch turns Spine1, Spine2 and the neck forward about +X at their joints (0.035, 0.045, 0.06 rad at -1) and the head back by three quarters of their sum; vertices follow by their skin weights, joints by their parent's turn and landmarks by their bone's, and targets' deltas turn with the vertex.

**How a bake weights the macro corners** (`char_macro_values`, `char_bake.c`): gender `= 0.5 + 0.5·presentation`; age 1, 11, 25, 90 years map to 0, 0.1875, 0.5, 1 (piecewise linear; below 11 only with the young file loaded and `young_ages` on); muscle 0, 0.3, 1 and body fat 0, 0.25, 1 map to 0, 0.5, 1; the breast's cup is `0.5 + 0.5·chest size` (0: the body's own) and its firmness `0.5 − 0.5·chest shape`. The bake then scales the body uniformly by `height / H_young(gender)`, the head-top height of the young adult of average build at that gender, so `height` is a young adult's stature and age and build change it as MakeHuman's corners do. It also lifts the body so the lowest heel or toe tip stays where the base's is, as MakeHuman grounds a body (a longer leg reaches down, not through the floor). Body fat and muscle are macro axes, which move the skeleton, so they are skeletal parameters (a re-bake), not live shapes; so are face width, face length and jaw width, whose MakeHuman targets scale the whole head (the eyes, the head joint and the head top move). Helper vertices are summed with every target but never rendered.

**Expressions:** the 52 face units of `art_makehuman_faceunits`, one `TK_EXPRESSION` target each, named as the engine's expressions (`jawOpen`, `eyeBlinkLeft` and so on).
- Their deltas cover the helpers they move (eyelashes, eyeballs, lower teeth, tongue), so bindings to those helpers follow.
- They have no joint, landmark or eyeball deltas.
- `jawOpen`, `jawForward`, `jawLeft` and `jawRight` store the jaw's rigid motion in `jaw_rot` and `jaw_t`: a turn about the `J_JAW` hinge's +X axis, then a translation (metres), so a point `p` moves to `hinge + R(p - hinge) + jaw_t`.
- The motion is a least-squares fit to the lower teeth's helper, which moves rigidly with the jaw. The chin's skin slides over the bone, and a fit to it would misplace the teeth by up to a centimetre.
- The bake moves the lower teeth and the tongue with this motion.

**Expression correctives** (`mh_expr_pairs.c`): some face units already push one lip through the other on their own (the rolls, the lower shrug, a full funnel or pucker) or the upper lid through the lower one (a full blink), and sums of two do more. The importer sums each lip and lid shape, and each pair the face combines, as the mesh does, on a lattice of weights. These are the pairs `character_expressions_every_pair` tests: lip shapes with each other and with the cheeks and sneer; one eye's lid shapes with each other and with the brows, cheeks and sneer; `mouthClose` with `jawOpen`, and with each other lip shape over the jaw it closes. A guard then puts each sum right:
- the lips meet halfway where a vertex is past the other lip's seam (seams as continuous edge envelopes);
- `mouthClose` at the jaw's weight brings the lips together where the seam is wider than the other shape alone leaves it;
- the left eye's upper lid stays above the lower one, and no lid vertex comes nearer the eyeball's centre than at rest.

Where the guard moves something (more than 0.1 mm), the difference becomes a `TK_CORRECTIVE` node driven by the shape or the pair:
- hats a half, a quarter or an eighth wide about the lattice point, the finer levels only where the coarser nodes' interpolation leaves work;
- a lip's correction fades over two rings of its lip and the skin, a lid's over the skin;
- right-side nodes are the left's mirrored.

Names are `shape@0.500`, `a~c@ij` and `a^c@ij` (eighths). The bake gives the pair nodes the base's own normal deltas (`pair_small`). About 1100 nodes, about 2 MB of the core file.

**System meshes:** `SYSM` holds MakeHuman's system assets (`art_makehuman_system`): the eyes (`eyes/high-poly`), the teeth (`teeth/teeth_base`), the tongue (`tongue/tongue01`) and the eyelashes (`eyelashes/eyelashes01`). Eyebrows stay painted on the skin. `STEX` keeps the eyelashes' texture (`eyelashes01.png`), so the bake draws them as alpha cards without reading other files.

- **Bindings:** each vertex is a BIND_MHCLO binding read from the asset's `.mhclo`. Its position is `wa·a + wb·b + wc·c + offset`, and each offset component is scaled by the distance along its axis between that axis' two reference vertices, over `d0`. The loader evaluates the bindings on the default body for the rest positions, so they are exact at rest.
- **Splitting:** the eyes split by the eyeball helper they bind to (`SYS_EYE_L`, `SYS_EYE_R`), and the teeth by their helper (`SYS_TEETH_UPPER`, `SYS_TEETH_LOWER`).
- **Vertices:** an asset vertex with several texture vertices becomes several mesh vertices. Quads are split along the shorter diagonal.
- **Eye texture coordinates:** the eyes use the engine's eye map, a disk about the front pole; the left eye takes `u` 0 to 0.5 and the right takes 0.5 to 1.
- **How the bake places them:**
  - The eyes are rigid on `J_EYE_L/R` about the eye joint (the helper eyeball's centre), scaled with the eyeball radius.
  - The teeth and tongue are rigid about the mouth landmark, their arch as wide as the mouth. The upper teeth hang on `J_HEAD` (`PART_RIGID`); the lower teeth (`PART_JAW`) and the tongue (`PART_TONGUE`) hang on `J_JAW`.
  - The eyelashes (`PART_BOUND`, MAT_HAIR_CARDS) follow their bindings and draw as alpha cards (the material `eyelashes`); worn eyelashes replace them.

## Anatomy: `humanoid_anatomy.kcbase` ("KCA2")

Header: `u32 magic "KCA2"`, `u32 version`, `u64 core hash`. The core hash is that of the KCB2 bytes it belongs to, and the reader refuses any other. Then a `TGTS` chunk with the anatomy targets: `TK_ANATOMY_MACRO` (the breast macro corners), `TK_ANATOMY_*`. It is read only when a bake needs them (chest size above 0 with the chest form allowed, or nudity allowed).

## Young ages: `humanoid_young.kcbase` ("KCY2")

Same header as KCA2, then a `TGTS` chunk with the baby-age macro corners. It is read only when `young_ages` is on and a bake's age is under 11.

## Parts: `parts/<id>.kpb` ("KCP2")

Compiled from `assets/character/parts/<id>/part.kpart` (KDL) and its glTF binary by `klyto-charbase --parts` (`engine/character/build/part_compile.c`). The sources are committed; `tools/blender/parts` writes them with Blender from the base's guide (`klyto-charbase --base DIR --emit-part-guide FILE`), and `zig build charbase` never runs Blender.

### The source: `part.kpart` and its glb

The nodes (`part`, `mesh`, `anchor`, `bind`, `follow`, `blend`, `ring`, `conflict`, `param`, `joints`, `bone`, `override`) and the glb's layout are in the manual's reference, `docs/manual/reference/formats.md` (#kpart). In short: the glb holds the mesh `part`, one indexed triangle primitive with `POSITION` (template metres, +Y up, +Z front, the body's left at +X), optionally `TEXCOORD_0`, `JOINTS_0` with `WEIGHTS_0` (indexing the `joints` list; any four weights, normalised), and one morph target per parameter that moves the part, named in the mesh's `extras.targetNames` (its deltas at parameter value 1). With bones or overrides it also holds the mesh `bones`, a points primitive with each bone's head and tail, then each override's, in the `.kpart`'s order. The `part` primitive's `_BODY` (`u32` per vertex: body vertex + 1, 0 none) names the seam's and the followed vertices; an addon may hold the mesh `fit` instead, a points primitive with `POSITION` and `_BODY` (`tools/blender/parts` writes its anchor vertices there).

The compiler first fits the part to the base: the translation and uniform scale that take the `_BODY` vertices (and `fit` points) closest to their body vertices, least squares, applied to the whole part, its bones' points and its targets' deltas. The `_BODY` vertices then sit exactly on their body vertices. If any of them missed by more than 0.5 mm after the fit, the base's shape changed there and the compile fails: regenerate the source. A base moved or scaled as a whole (re-grounded, say) needs no new sources.

The compiler:

- makes a vertex the seam alias of the ring vertex its `_BODY` names (without `_BODY`, that it equals exactly). Every loop vertex of the rings must be matched once (or twice, by a vertex and its copy split at the body's UV seam), and each loop edge must be run by exactly one triangle, the same way as the far face it replaces. Every other edge is shared by two triangles, wound opposite ways, so the part is closed (copies of a vertex, at the same place, count as one). A source whose seam has drifted from a changed base, by less than 0.5 mm, is still aliased, with a warning to regenerate it.
- with `follow #true`, binds a vertex that is a vertex of the removed faces (by `_BODY`, or exactly there) to a removed face at that corner, offset zero, with that body vertex's skin weights: it stays on the body's own surface there on every body and in every pose (the goat legs copy the shin's first edge loops this way, so the knee shows no step).
- binds every other vertex, and the bones' and overrides' ends, to the nearest anchor triangle, else to the nearest body face (not the mouth's or the eye sockets'; with `bind "kept"`, not one the part removes). These are `BIND_TRIANGLE` bindings: the closest point's `u`, `v`, plus the offset in the triangle's frame. An anchor is one large triangle, so the part bound to it moves as one piece and keeps its shape on every body. The parameters' deltas turn into the same frames, and they may not move a seam vertex or a blended one.
- with `blend A B C from=F to=T` (a replace part without anchors), binds by each vertex's distance from the seam over the part's own edges (Dijkstra; in the source's units, before the fit): within `F` to the nearest face the part removes (with `bind "kept"`, the nearest it keeps), beyond `T` to the triangle `A B C`, and between to both, the triangle's weight a smoothstep from `F` to `T`. Near the seam the part follows the body's own surface, so it shows no ledge there on any body; farther out it moves as one piece. The bones' and overrides' ends bind to the triangle. The bake places such a part's face bindings (all but the triangle's) in each face's smooth frame, its normal interpolated from the three vertices' normals and its first edge made perpendicular to that, turning the file's offsets into it on the template; so on another body the fade between the two bindings varies smoothly across the body's faces instead of printing them as lines. The goat legs blend from the shin they replace to the ankle; the tail, past a skirt over the flat sacral skin it replaces that stays on the body, from that skin to the sacrum.
- takes UVs from `TEXCOORD_0`. Without them, a bound vertex takes the body's UV at its nearest face, and a seam vertex the UV of a face the part keeps, so the skin texture runs on across the seam. The skin's texture is split down the mirror plane (the back's midline is a UV seam), so a part across it copies its vertices there, each copy taking the triangles on one side: a copy (a vertex with another at exactly its place) takes the body's UV of the faces on its triangles' side, and its seam distance is its copy's (the tail splits its midline columns this way). Copies have the same bindings and skin; loading the part finds them, and the bake gives them one normal.
- writes the file and reads it back. The same sources and base give the same bytes.

Header: `u32 magic "KCP2"`, `u32 version` (`KLY_CHAR_BASE_VERSION`), `u64 core hash`, then the `u8` id length and the id (`a-z`, `0-9`, `_`, under `KLY_CHAR_PART_ID_MAX` bytes).

The runtime's library (`char_library.c`) reads only the header and `META`; `kly_char_part_write_head` writes both.

| Tag | Contents |
| --- | --- |
| `META` | `u8 kind` (0 replace, 1 addon); `u8 mirror` (0 or 1); `u8 material` (0 skin, else its own); the label (string, cut at 63 bytes); ring names (list, at most 8, each under 24 bytes); conflicting part and wear ids (list, at most 16); parameters: `u8 count` (at most `KLY_CHAR_PART_PARAMS`), then per parameter its name (string, under 32 bytes) and `f32 min, max, default` (finite, `min < max`, default within). Optionally `u8 1` and `f32×3` the own colour's default (sRGB, 0 to 1; the `.kpart`'s `color`). |
| `VERT` | `u32 n`; per vertex `u8 type`: 0 is a seam alias (`u32` body vertex); 1 is a binding; 2 is a blended vertex: two bindings and `f32` the second's weight, in (0, 1), the vertex at their mix. Then `f32 u, v` UVs. |
| `TRIS` | `u32 count`, then `3·count` part vertex indices, counter-clockwise from outside. |
| `SKIN` | Optional. Per vertex `u16 joint[4], f32 weight[4]`. Joint indices at or above `J_COUNT` name the part's bones in `BONE` order. Without it, each vertex takes the skin of the triangle it is bound to. |
| `BONE` | Optional. `u32 n` (at most 16); per bone its name (string, under 24 bytes, not a standard joint's), `i16 parent` (a `J_*` joint, or `J_COUNT` plus an earlier bone), its head and tail as bindings, and `u8 chain` (a verlet chain id, or `0xff`). A chain's bones follow one another, each the next one's parent, at most 8. |
| `JOVR` | Optional. Joint overrides: `u32 n`; per override the `u16 J_*` index and its new head and tail as bindings. |
| `TGTS` | Optional. The parameters' targets: `u8 count`; per target `u8` parameter index, `u32 n`, then `n` times `u32` part vertex (ascending, none a seam alias) and `f32×3` delta at parameter value 1, in the vertex's binding frame. |
| `TOWN` | Optional. `u32 first`, above 0 and below `TRIS`'s count: the triangles from `first` on are drawn in the part's own colour (`part.<id>`), the rest as the part is (the glb's `extras.ownFrom`). |

A binding is `u32 a, b, c` (body vertices), `f32 u, v` (the weights of `b` and `c`; `a` has `1 - u - v`), then `f32×3` offset along the triangle's normal, its first edge (`a` to `b`) and their cross product, in template metres. The triangle may be one the part removes, or any three body vertices (an anchor). Chunks come in the order above; unknown chunks are skipped.

In the bake:

- A replace part removes its rings' far faces. A seam alias is drawn as the body's own vertex, so the seam is the body's edge and watertight. Its normal is that of the triangles drawn round it, the body's and the part's, each weighted by its angle there, so the seam doesn't shade as a crease (and a part whose first rows lie on the faces it removes gives it the body's own normal). A part vertex on the body's own surface (bound to a body triangle at offset zero, not blended: a copy of the skin, or a root's first rows laid over the faces the part removes) takes the body's normal there, interpolated, so those rows shade as the skin they replace.
- The creator's procedural garments, and the underwear cover, are cut round a replace part's rings as worn items are (below), so trousers over goat legs end just past the knee ring along a smooth line. A garment with nothing left isn't drawn (shoes over hooves). A part's conflicts may also name a garment kind as `garment_<id>` (`garment_shoes`): that garment isn't drawn with the part, and the description's sanitizing and adding the part drop it.
- A side where a limb difference cuts the ring or anything past it isn't drawn: the limb stays as chosen, and that side removes no faces, moves no joints and adds no bones.
- Bound vertices follow every macro, slider, expression and live shape their triangle does.
- With live morphs, each parameter with a target is a shape morph named `part.<id>.<parameter>`, its weight the parameter. Otherwise the parameters are baked into the bindings.
- The part's bones come after the hair rig's. Each chain is a strand, which the secondary motion simulates and saves like a hair strand, also when the hair's simulation is off.
- Joint overrides move a standard joint and keep its name, so clips still play. The body's centres of rotation move with the joint, by each vertex's weight on it.
- A mirrored part is built again on the other side: on the mirror vertices and rings, with its joints mirrored and its bones' names ending in `_R` (from `_L`) or `.R`. In the skin's material, a vertex whose UV is the body's at its binding takes there the body's UV at the mirrored binding, so it reads its own side's skin texture (the two sides' UVs are separate islands) and meets the seam's UVs.
- A part with its own material draws in the part's colour, as `part.<id>`; so do a part's `TOWN` triangles (the goat legs' hooves, on legs in the skin). The colour starts at the `.kpart`'s `color` when it gives one.

## Wear: `wear/<id>.kwear` ("KCW1")

Converted from MakeHuman `.mhclo` files listed in `tools/charbase/wear.list`, or from a project's own (below).

Header: `u32 magic "KCW1"`, `u32 version` (`KLY_CHAR_BASE_VERSION`), `u64 core hash`, then the id as a string (under `KLY_CHAR_WEAR_ID_MAX` bytes). `kly_char_wear_write_head` writes the header and `META`.

The chunks follow in the order below. `VERT`, `SCAL` and `TRIS` are required; unknown chunks are skipped. The library (`char_library.c`) reads only the header and `META`, and the bake reads the whole file (`char_wear.c`). Readers check every index (vertices below the core's `nv + nh`, faces below its `nf`) and every float.

| Tag | Contents |
| --- | --- |
| `META` | The label (string), `u8 kind` (0 clothing, 1 hair, 2 eyebrows, 3 eyelashes), `u8 layer` (from `z_depth`), the author and licence lines (strings, cut at 127 bytes), and the texture file names (strings under 64 bytes, empty for none: diffuse, normal, opacity, siblings of the `.kwear` file). |
| `VERT` | `u32 n`; per vertex `u32 a, b, c` (core vertices, body or helpers), `f32 wa, wb, wc`, `f32×3` offset in metres (BIND_MHCLO), and `f32 u, v`. An asset vertex with several texture vertices is stored once per texture vertex, with the same binding; the loader welds those copies for normals. |
| `SCAL` | Per axis `u32 a, b`, `f32 d0` (the reference distance). |
| `TRIS` | `u32 count` then `3·count` indices (MHCLO quads split along the shorter diagonal). |
| `HIDE` | The body faces this item hides, as index runs: every face with a corner in the asset's `delete_verts`. |

**Conversion:** `klyto-charbase --wear-list tools/charbase/wear.list` converts each listed item from the system package.
- **The list:** one item per line, `<id> <kind> <asset>`; `#` starts a comment.
  - `<id>` uses `a-z`, `0-9` and `_`.
  - `<kind>` is `clothing`, `hair`, `eyebrows` or `eyelashes`.
  - `<asset>` is the `.mhclo` path under the package's `assets` folder, without the extension.
- **Geometry:** the bindings and faces are read the same way as the system meshes (`SYSM`); the layer comes from `z_depth`.
- **Textures:** the textures the asset's `.mhmat` names (`diffuseTexture`, `normalmapTexture`, `transparencymapTexture`) are copied beside the item as `<id>_diffuse.png`, `<id>_normal.png` and `<id>_opacity.png`. Ambient occlusion maps are not copied.
- **Credits:** the label, author and licence come from the package's `manifest.json`. `share/klytotech/licenses/makehuman-assets.txt` names the packages the base is built from, then lists the system meshes the base carries (eyes, teeth, tongue, eyelashes) and every converted item, each with its author, licence, source path and the copyright lines of its `.mhclo` header. Game builds ship it with the rest of `share/klytotech/licenses`.
- **Size:** the whole set, textures included, stays within 30 MB (checked by `test_charbase`).

**A project's own items:** the editor compiles part and wear sources in a project's `assets/` folder as it imports them, and a game build (`klyto-build`, the editor's Build Game) compiles those that changed before packaging. Both use `engine/character/build/char_sources.c` against the same base, so the same bytes. `klyto-charbase --base DIR --parts SRC --wear SRC --out DIR` compiles sources into any folder.
- **Sources:** a folder holding `part.kpart` and its glb is a part (the folder's name is its id). A `.mhclo` with its OBJ, `.mhmat` and textures is a wear item; its file name is its id (`a-z`, `0-9`, `_`). It converts through the base's `MHMAP` chunk, so no MakeHuman package is needed.
- **Licences:** a part's `licence "NAME" author="WHO"` node; a wear item's `licence` file beside its `.mhclo`, with `licence:`, `author:`, and optionally `label:` and `kind:` (`clothing`, `hair`, `eyebrows`, `eyelashes`) lines. Its other lines are copied into the licences text. Without `kind:`, a `tag` naming hair, eyebrows or eyelashes, or the item's folder or its parent named `hair`, `eyebrows` or `eyelashes`, gives the kind; else it is clothing. An item without a licence still compiles, with the licence "not given" and a warning.
- **Output:** `.klyto/cooked/character/project/` (`KLY_CHAR_PROJECT_ITEMS_DIR`) holds `parts/<id>.kpb` and `wear/<id>.kwear` with its textures. It also holds `licences.txt` (each item's label, kind, id, author, licence and source, and a `.mhclo`'s copyright lines), `credits.txt` (one line per item) and `sources.kdl` (`KLY_CHAR_PROJECT_STATE_FILE`: the editor's and klyto-build's record of what they compiled, each source's path, fingerprint, id and last error; a game build leaves it out, since it names the developer's source paths).
- **When it compiles:** in the editor, after every asset scan that saw a change, on a cook worker: the Character panel keeps its library meanwhile and the source's details say "Compiling...", and the library swaps on the UI thread when the batch is in. In a game build, after the asset cook; a source that doesn't compile fails the build. A source compiles again when a file in its folder changed, when the base changed (its core hash) or when the compilers' versions (`CHAR_SOURCES_VERSION`, `PART_COMPILE_VERSION`, `MH_WEAR_VERSION`) changed. In the editor, a failed compile keeps the last good output and reports why in the console and the asset's details. A removed source takes its output with it.
- **Who reads it:** the editor's library, the runtime's library (so the in-game creator) and a game build all list this folder before the rest, so a project's item wins over an installed one with the same id. A game build copies the cooked character folder, adds `licences.txt` to the game's `licenses/project/character-items.txt`, and adds the credit lines to its copy of the project's credits under "Character parts and wear".

**In the bake:** a baker given a library (`kly_char_baker_set_library`) reads each worn item's file and textures when first worn.
- **Placement:** the item's vertices are placed by their bindings on the body and its helpers, and follow the shape morphs the same way.
- **Skinning:** each vertex takes the weights of the vertices it is bound to, blended by the binding's weights.
- **The body under it:** the `HIDE` faces are not drawn.
- **Materials:** every item has a material of its own, `wear.<id>`, drawn by layer (inner first, then in the order listed), with its texture multiplied by its tint. Hair, eyebrows and eyelashes are alpha cards (the texture's alpha draws the strands); clothes are alpha-tested only where their texture is see-through.
- **What it replaces:** worn hair replaces the hair style, worn eyebrows the painted brows, and worn eyelashes the system eyelashes.
- **Opacity:** an item's opacity map (its alpha, or its grey value when it has none) multiplies the diffuse map's alpha before the mips are made (`char_png_maps_opacity`); the alpha test or alpha card is chosen from the result as without one.
- **Garments under it:** the creator's procedural garments, and the underwear cover, lose their triangles over the `HIDE` faces, and a garment left with none over the body isn't drawn. What is left of a garment near the item's edge is pushed under the item, to the garment's clearance below it (`attach_push_under`), so a T-shirt's sleeve end under a suit stays under it. The live shapes do the same push.
- **Over a replace part:** the item is cut round the part's ring, along a smooth line just outside it (the ring's loop smoothed, measured across it along the skin at each vertex's place at rest). The triangles across the line are cut, with a vertex where it crosses each edge, and everything past it is gone. Suit trousers over goat legs end at the knee, and a suit has a hole round a tail's root. The skin between the line and the ring is drawn even where the item hides it, so nothing shows through, and the item is lifted off the skin near the edge (3 mm at it, none from 2.5 cm in) so it doesn't sink into that skin.
- **Limits:** at most 16 items. A part that conflicts with an item drops the item.
