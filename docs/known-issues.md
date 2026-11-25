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
- Shape keys have no vertex-group masks; skinning is four influences.

**Character creator** (`engine/character/`, `engine/charui/`, `runtime_char.c`, `ed_char.c`)
- The skeleton keeps identity rest orientations (a decision, see
  `include/kly/char_anim.h`): clips authored for bone-aligned rests are
  converted by `kly_char_retarget_clip`, but constraints that use a bone's
  local axes (twist limits, track axes) see model axes on characters.
- Retargeting covers names, rest-direction alignment and hip translation
  scaled by hip height; no IK foot planting, limb-length correction or
  finger curl mapping, and an unmapped source bone's own motion is lost.
- Characters face +Z (glTF) while cameras and the player controller use -Z
  as forward. A first-person view doesn't draw the body that carries its
  eye; a third-person game turning the entity to face movement sees the
  character's back until it turns the character (or its rig) 180 degrees.
- Live shape morphs keep garments outside their own skin point at full
  weight (a local push-out baked into the morph); creases between body
  parts (armpit, crotch) are only fully resolved by a re-bake.
- The legs touch at the body's mid-plane (a smooth clamp in the fit and
  the bake); in poses that cross the legs nothing stops them overlapping.
- Expression and live-shape normal deltas are computed once on the
  template, so shading of expressions on very different faces is
  approximate.
- Slider re-bake (non-live parameters, e.g. jaw width with clothing and
  hair) is about 10 ms at -O2 on a loaded 4-core VM, over the 8 ms goal;
  live shape parameters only change weights (well under 1 ms). Debug builds
  are ~10x slower. The first bake of a body is ~80 ms (-O2).
- Without cooked base files the base is generated on first use (~0.4 s at
  -O2, ~6 s in debug), blocking the tick that first needs it.
- The in-game creator's preview zoom has no mouse-wheel binding (kgui
  sends wheel input only to scroll views): buttons and
  `kly_char_creator_orbit`. Presets are the .kchar files of one directory.
- The editor viewport still draws entities with characters as boxes; the
  Character panel shows a software-rendered front view.
- Hair is shells and tube strands (no cards with alpha, no simulation);
  long hair is bound to the nearest body triangle, not to a strand rig.
- Expression shapes are procedural approximations of the ARKit set.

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

