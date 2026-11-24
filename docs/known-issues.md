# Known issues and open work

What v1 does not do yet, and design concerns found in review that were not
fixed. Each item names where it lives. Fixed bugs are in the git history.

## Not implemented yet

**Rendering**
- Mesh LODs cover instanced meshes; merged (single-use) geometry relies on HLODs.
- HLOD atlases don't bake emission; alpha-blended sources keep their own materials.
- The DLSS and XeSS options of `render.aa.upscaler` upscale bilinearly (only
  the built-in FSR-style upscaler is implemented).
- Texture streaming copies mip data from mapped cooked files on the main
  thread (the uploads themselves run on the transfer queue); zone geometry
  uploads still block.
- Custom `.kfx` composites compile with `slangc` from `$KLY_SLANGC` or PATH;
  shipped games need them compiled in advance (`cook_assets`).

**Gameplay and runtime**
- Objects partly through a portal (ghost bodies) are v2; v1 is centre-crossing.
- Shift state is not saved mid-blend.
- Heightfield and compound asset colliders aren't built from meshes.
- The built-in player moves on zone axes; camera-relative input is left to game
  modules.

**Editor**
- Cook errors are reported in the Console, not stored per asset.
- Thumbnails are evicted by age, with no size cap.
- Moving a `.gltf` in the Assets panel doesn't move its `.bin`.

**Text**
- Overlapping contours (variable-font style) have approximate MSDF distances
  near the overlaps; caret placement ignores mixed-direction text.

**Platforms**
- macOS (MoltenVK) builds but is untested; windowed swapchains are untested on
  headless CI machines.
- The animation runtime (skeletons, clips, blend trees, IK) is not designed yet
  (an open question in the design).

## Design concerns found in review (not bugs today)

**Core and ECS**
- `kly_pair(rel, provisional_entity)` keeps only the low 32 bits, so a pair
  targeting an entity created in the same deferred scope resolves to the wrong
  index. Needs resolution in the command buffer or a check.
- Deferred commands apply sorted by entity, so cross-entity effects can differ
  from immediate mode (delete a parent, then add `ChildOf` to it in one scope).
- `kly_entity_new_at` ignores deferral; calling it from an observer or system
  can grow the record table under callers holding a `Record*`.
- Graph compilation (`sub_reaches`) is exponential on subgraphs referenced many
  times; graph ids aren't checked for uniqueness across nodes and subgraphs.
- Nested reflected types with hooks from a module library aren't orphaned on
  unload.

**Saves**
- A registered save chunk whose `read` fails does so after the commit, leaving
  state partly replaced.
- Two live entities with the same GUID in one zone produce a save the reader
  rejects; the agents loader accepts duplicate/unsorted GUIDs.

**World, tiles, streaming**
- Tile grid keys pack coordinates into 21 bits; tile coordinates (cell × tiles
  per cell) can exceed that well inside the world's ±2^20 cell range.
- `tiles_per_cell` casts `cell / grid` to int32 unchecked; a tiny grid unit in a
  `.ktiles` overflows.
- `kly_tile_build_section_read_kdl` isn't atomic on failure (the binary reader
  is). `kly_zone_read` can leave generator/section state from a failed read.
- Level-0 HLOD lookup is by anchor cell (`runtime_loader.c`), which misbakes a
  zone whose anchor cell was removed.
- HLOD bakes and zone reads read the world from job threads while the main
  thread may edit it.
- The world-shift move isn't bit-exact (float round trip of the position).

**UI and editor**
- kgui layout, positioning and hit testing are recursive (very deep trees can
  overflow the stack); style values can't contain spaces ("Noto Sans").
- The editor extension host doesn't tag registered types with their extension,
  an extension panel can replace a built-in one permanently, and an open undo
  group isn't cleared of an unloaded extension's ops.
- `KlyInput` sizes its state at creation, but the runtime hands out a mutable
  input map; adding actions afterwards overflows (documented, not enforced).
