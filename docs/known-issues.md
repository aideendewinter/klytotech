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

**Platforms**
- macOS (MoltenVK) builds but is untested.

## Design concerns found in review (not bugs today)

**Rendering and RHI**
- Texture uploads discard the whole image; uploading one mip or layer would
  leave the others undefined (`KlyBarrier` needs subresource ranges).
- The render-graph executor truncates per-batch waits at 16 and
  `kly_rhi_submit` at 7; `ensure_heaps` doesn't re-check alignment on reuse.
- A failed swapchain rebuild doesn't restore the previous swapchain's state.

