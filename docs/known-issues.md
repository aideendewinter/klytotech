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

**Platforms**
- macOS (MoltenVK) builds but is untested.
- Window mode, vsync and foliage density settings aren't exercised by CI
  tests; windowed presentation is tested on Linux (Xvfb) but not on Windows.

## Design concerns (not bugs today)

**Core, saves, world**
- ECS cascade deletion of very long `ChildOf` chains is recursive.
- Save chunks registered without a `validate` hook can still fail after the
  commit (logged); global entities sharing a GUID are deduplicated silently.
- Tile-build intent layers keep a 21-bit cell range (the tile grid itself no
  longer aliases).
- World extras and the edge-editing APIs aren't covered by the world reader
  lock (loader jobs don't read them).
- The editor's own tiles/foliage zone sections don't implement the `discard`
  hook used to roll back a failed zone read.
- HLOD atlas bakes on job threads read the scene library's snapshot of cooked
  image paths.

**UI and editor**
- The `.kui` loader and the KDL parser may recurse on deeply nested files
  (built trees are walked iteratively); descendant style selectors are slow on
  very deep trees.
- Stored cook error text includes the absolute source path.
- Portal ghost bodies are physics-only (not rendered).

