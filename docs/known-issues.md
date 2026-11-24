# Known issues and open work

What v1 does not do yet, and design concerns found in review that were not
fixed. Each item names where it lives. Fixed bugs are in the git history.

## Not implemented yet

**Rendering**
- No world fog or camera-focus source in the runtime, so volumetric fog and
  depth of field only show where a view sets `KlyRenderView.fog` / `.focus`.
  The runtime doesn't enable auto exposure (`KLY_VIEW_AUTO_EXPOSURE`).
- Motion blur covers camera motion only (no per-instance previous transforms).
- Transparent surfaces are drawn after fog and are not fogged.
- Terrain doesn't cast into point/spot shadow tiles.
- Texture streaming loads whole mip chains with the zone; uploads block.
- Settings registered but not consumed yet: `display.render_scale`,
  `render.aa.upscaler`, `render.mesh_lod_bias`, `render.hlod.distance`,
  `render.foliage.density`, `render.shift.quality`, vsync, frame cap, window mode.
- HLOD material atlases are not baked (one submesh per source material).
- Custom `.kfx` composite shaders fall back to a crossfade.
- Geometry morphing between paired worlds (planned for v2 in the design).

**Gameplay and runtime**
- Objects partly through a portal (ghost bodies) are v2; v1 is centre-crossing.
- Shift state is not saved mid-blend.
- Heightfield and compound asset colliders aren't built from meshes.
- The built-in player moves on zone axes; camera-relative input is left to game
  modules.

**Animation** (`engine/anim/`, `include/kly/anim*.h`)
- Animation graphs, the timeline, cameras and the editor tools (dope sheet,
  graph editor, pose mode) are not built yet; the API they build on is
  (clip editing and override layers, bindings, pose blending and masks).
- Curve noise uses its own hash-based gradient noise, not Blender's table:
  same structure and range, different values.
- Bone channels are absolute parent-relative transforms (glTF style), not
  Blender's rest-relative pose channels; a Blender importer must convert.
- Constraint spaces are world (rig model) and local (parent-relative) only;
  no pose or custom spaces. Limit distance and stretch-to without a set
  length use the rest pose instead of Blender's first-evaluation capture.
- Follow-path constraints in the ECS layer get no splines (KlyFollowPath
  components do); rig setups aren't loaded from .kanim files by the library
  (kly_rig_setup_read_kdl needs the skeleton).
- Driver variables read pose channels only; entity properties as driver
  inputs are not resolved yet.
- Skinned meshes in the runtime use their model's material factors, not its
  textures; the runtime doesn't re-import animated models on hot reload.
- Motion vectors: skinning keeps previous positions
  (kly_skin_instance_prev_positions) but the velocity pass doesn't read them.
- Shape keys have no vertex-group masks; skinning is four influences.

**Editor**
- Play-mode frames use CPU readback. The RHI can share textures between
  processes (`kly_rhi_texture_create_exportable` / `_import`), but the runtime
  has no "render into this texture" entry point yet.
- Cook errors are reported in the Console, not stored per asset.
- Thumbnails are evicted by age, with no size cap.
- Moving a `.gltf` in the Assets panel doesn't move its `.bin`.

**Text**
- Overlapping contours (variable-font style) have approximate MSDF distances
  near the overlaps; caret placement ignores mixed-direction text.

**Platforms**
- macOS (MoltenVK) builds but is untested; windowed swapchains are untested on
  headless CI machines.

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

**Rendering and RHI**
- Texture uploads discard the whole image; uploading one mip or layer would
  leave the others undefined (`KlyBarrier` needs subresource ranges).
- The render-graph executor truncates per-batch waits at 16 and
  `kly_rhi_submit` at 7; `ensure_heaps` doesn't re-check alignment on reuse.
- A failed swapchain rebuild doesn't restore the previous swapchain's state.

**UI and editor**
- kgui layout, positioning and hit testing are recursive (very deep trees can
  overflow the stack); style values can't contain spaces ("Noto Sans").
- The editor extension host doesn't tag registered types with their extension,
  an extension panel can replace a built-in one permanently, and an open undo
  group isn't cleared of an unloaded extension's ops.
- `KlyInput` sizes its state at creation, but the runtime hands out a mutable
  input map; adding actions afterwards overflows (documented, not enforced).
