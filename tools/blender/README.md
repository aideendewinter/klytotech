# Klytotech .kanim exporter for Blender

A Blender add-on that writes actions as Klytotech animation clips
(`.kanim`, see `include/kly/anim_clip.h`). It is a separate tool: it never
links or loads the engine, and the engine never reads `.blend` files. It is
licensed GPL-3.0-or-later (like the engine), which is compatible with
Blender's GPL; its code is written for this project from Blender's
documented Python API and file behaviour, not copied from Blender.

## Install

Zip the `klytotech_kanim` folder (or symlink it into Blender's
`scripts/addons`), then *Edit > Preferences > Add-ons > Install* and enable
"Klytotech Animation (.kanim)". Blender 3.6 or newer; 4.4's layered actions
are read too.

*File > Export > Klytotech Animation (.kanim)* exports the active object's
action, or with *All Actions* every action into the chosen folder (one file
per action, named after it).

Options:

- **Up**: `+Y Up` (default) turns Blender's +Z up into the engine's +Y up,
  `(x, y, z) -> (x, z, -y)`, exactly as Blender's glTF exporter does, so a
  clip fits the skeleton the engine imported from that glTF. `+Z Up` keeps
  Blender's axes.
- **Bone Samples / s**: samples between keys of curved bone segments
  (0 = the scene's frame rate). See "Bones" below.

## What is written

| Blender | .kanim |
| --- | --- |
| frames (scene fps) | seconds from the action's first frame |
| `location`, `rotation_quaternion`, `rotation_euler`, `rotation_axis_angle`, `scale` of the object | `loc`, `rot`, `euler`, `axis_angle`, `scale` |
| `pose.bones["B"].<same>` | `bone:B.loc` / `.rot` / `.euler` / `.axis_angle` / `.scale` (absolute, see below) |
| shape key `key_blocks["K"].value` | `morph:K` |
| custom property `["Component.field"]` | `Component.field` (any reflected field) |
| `hide_render` / `hide_viewport` | `visible` (inverted, stepped) |
| pose markers | `marker`; a marker named `event:<name>` becomes an `event` |
| action property `kly_guid` (string or int) | the clip's `guid` (else a hash of the name) |

Quaternions are written x, y, z, w (Blender stores w, x, y, z). Euler
channels carry their rotation order (`rotation="XZY"`); +Y up changes the
order (Blender's XYZ about +Z up is XZY about +Y up).

Keyframes keep their interpolation (constant, linear, bezier, the Penner
easings with their easing direction, back / amplitude / period), handle
types (free and aligned handles with their positions; auto, auto-clamped
and vector handles are recomputed by the engine with Blender's math), key
types, the curve's extrapolation, auto-handle smoothing, mute and lock.
Modifiers generator (expanded or factorised), noise, cycles, stepped and
limits map one to one with their frame-valued settings turned into
seconds (a generator's polynomial is re-expanded in seconds). The engine's
noise has Blender's structure but its own noise values (see
`docs/design.md`). Envelope and built-in function modifiers are baked into
per-frame linear keys (a warning says so). Unsupported data paths are
skipped with a warning.

### Bones

Blender's pose channels are relative to each bone's rest; the engine's
bone channels are absolute parent-relative transforms (glTF's). Each bone
property group is rewritten as `local = rest * channel` with the math of
`kly_clip_convert_rest` (`engine/anim/anim_pose.c`): location
`rest.pos + rest.rot * (rest.scale * v)`, scale `rest.scale * v`, rotation
`rest.rot * q` (euler and axis-angle through quaternions, kept
continuous). A group is keyed at the union of its curves' key times;
constant segments stay constant, linear location / scale / quaternion
segments stay linear (the conversion is affine there, so they are exact),
and other segments get samples (Bone Samples / s) with auto-clamped
handles. Modifiers on bone curves are evaluated into these keys (Blender's
own evaluation). A bone's rest is its rest matrix relative to its parent's
(armature space for root bones). `kly_clip_convert_rest(clip, skeleton,
false, ...)` turns such a clip back into rest-relative channels.

## Layout and tests

- `klytotech_kanim/convert.py`: the conversion, plain Python (no bpy).
- `klytotech_kanim/blender_export.py`: reads actions, bones and markers
  through bpy into `convert.py`'s data.
- `klytotech_kanim/__init__.py`: the add-on (operator and menu entry; only
  registered when bpy is present).
- `tests/test_convert.py`: `python3 -m unittest discover -s tools/blender/tests`
  runs without Blender (`tools/test.sh` runs it when python3 is there). Its sample action's output is the engine fixture
  `tests/fixtures/blender/wave_kanim.h` (`KLY_REGEN_FIXTURE=1` rewrites it),
  which `tests/test_anim_clip.c` (`anim_clip_blender_addon_output`) reads,
  checks against the engine's conventions and round-trips.
