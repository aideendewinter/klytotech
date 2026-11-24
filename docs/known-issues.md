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
- The animation runtime (skeletons, clips, blend trees, IK) is not designed yet
  (an open question in the design).

## Design concerns found in review (not bugs today)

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
