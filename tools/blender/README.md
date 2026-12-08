# Klytotech .kanim exporter for Blender

A Blender add-on that writes actions as Klytotech animation clips
(`.kanim`, see `include/kly/anim_clip.h`), and the script the engine runs
Blender with to import `.blend` files (`blend_export.py`, below). It is a
separate tool: it never links or loads the engine, and the engine never
parses `.blend` files itself. It is
licensed GPL-3.0-or-later (like the engine), which is compatible with
Blender's GPL; its code is written for this project from Blender's
documented Python API and file behaviour, not copied from Blender.

## Install

Zip the `klytotech_kanim` folder (or symlink it into Blender's
`scripts/addons`), then *Edit > Preferences > Add-ons > Install* and enable
"Klytotech Animation (.kanim)". Blender 3.6 or newer (tested with 4.2 LTS
and 4.5 LTS); 4.4's layered actions are read too (see "Layered actions").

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

### Layered actions

Blender 4.4 made actions layered: an action's curves live in channel bags,
one per *slot*, and one action can animate several data-blocks, each
through its own slot (`animation_data.action_slot`). A clip is one slot's
curves (its channel bags over every layer and strip, in order), never a
mix of slots:

- a legacy action (before 4.4) or one with a single slot is one clip named
  after the action, exactly as before;
- an action with several slots is one clip per slot that has curves, named
  `<action>_<slot name>` (the slot's display name, e.g. `duo_Door`), in
  slot order, read on the object using that slot (its bone rests and
  rotation mode); `kly_guid` names a clip only when the action is one clip,
  the others take the hash of their clip name;
- the operator (one clip) exports the slot the active object plays.

Each clip keeps the action's frame range (Blender plays every slot over
it).

## .blend files in a project

A `.blend` under a project's `assets/` is exported by Blender, headless,
when the runtime cooks assets or the editor opens or polls the project
(`kly_module_export_blends`, `include/kly/module.h`; the editor runs
Blender on a thread of its own and picks the export up with a later poll,
so its UI never waits):

    blender --background --factory-startup FILE.blend --python-exit-code 1 \
            --python tools/blender/blend_export.py -- FILE.blend.export

writes `FILE.blend.export/` beside it: one `.kanim` per clip (this
add-on's conversion, +Y up, played on the object using the action; one
per slot for a layered action with several, see "Layered actions") and
`FILE.glb` (Blender's own glTF exporter: meshes, materials, armatures,
skins and the actions as the model's animations, +Y up, custom properties
as extras, modifiers not applied), which the asset database and the animation
library import like any other source. A `.stamp` there (size, mtime,
content hash, the script's hash) skips files exported before. Blender is
`$KLY_BLENDER`, else `blender` on PATH (3.6 or newer); without it the
file is reported once (until it changes) and nothing of it is imported.
The script is `$KLY_BLENDER_SCRIPT`, else `tools/blender/blend_export.py`
under the project or the working directory (or up to three levels above).

## Character parts

`parts/` writes the character creator's proof parts,
`assets/character/parts/<id>/part.kpart` and `<id>.glb` (the source
format: docs/character-formats.md, "Parts"). The geometry is made
procedurally with bmesh from the base's ring loops and joints, never
sculpted, so after a change to the base's shape they are regenerated
rather than edited (a base only moved or scaled as a whole needs nothing:
each glb names the body vertices it was built on, `_BODY`, and the
compiler fits the part to them):

    klyto-charbase --base share/klytotech/character --emit-part-guide guide.json
    blender -b --factory-startup --python-exit-code 1 \
            --python tools/blender/parts/build_parts.py -- guide.json assets/character/parts [ID ...]

(From WSL, pass Blender's paths through `wslpath -w`.) One script per part
beside `build_parts.py`, the shared code in `partlib.py`:

- `ears_pointed.py`: replaces the left ear's ring, mirrored; at rest it is
  the base's own ear (copied from the guide), and `point` draws the rim up
  into a point (old `.kchar` files' `ear_point` becomes it).
- `horns.py`: an addon on the crown, mirrored, in its own colour; `length`
  and `curl`.
- `tail.py`: replaces the sacrum's ring (flat skin above the cleft); a
  skirt on the body's surface rounds the ring's corners, the root rises
  from there and follows the body's surface (`blend`), then moves with the
  sacrum; bones `Tail1` to `Tail8`, one verlet chain from `Hips`.
- `goat_legs.py`: replaces the legs below the knees, mirrored; starts with
  copies of the shin's first edge loops (`follow`, so the knee shows no
  step), then calf, hock, cannon, fetlock and a cloven hoof, following
  the shin at first and the ankle farther down (`blend`); moves the
  foot and toe joints to the hock and fetlock; can't be worn with shoes.

`zig build charbase` compiles the committed sources and never runs
Blender. The scripts are the project's (GPL-3.0-or-later, like the rest of
this folder); the parts they write are CC0 1.0
(`assets/character/parts/CREDITS.md`).

## Layout and tests

- `klytotech_kanim/convert.py`: the conversion, plain Python (no bpy).
- `klytotech_kanim/blender_export.py`: reads actions, bones and markers
  through bpy into `convert.py`'s data.
- `klytotech_kanim/__init__.py`: the add-on (operator and menu entry; only
  registered when bpy is present).
- `blend_export.py`: the headless export of a `.blend` (above).
- `tests/test_bpy.py`: the bpy side against a real Blender (`$KLY_BLENDER`
  or `blender` on PATH; skipped without): a scene with keyed bones, a shape
  key, an object property, markers and a `kly_guid`, exported through the
  operator and through `blend_export.py`; on 4.4 and later also an action
  with two slots animating two objects (one clip per slot, each with only
  its object's channels; skipped before 4.4). Run against Blender 4.2 LTS
  and 4.5 LTS (the official portable tarballs need no install).
- `tests/test_convert.py`: `python3 -m unittest discover -s tools/blender/tests`
  runs without Blender (`tools/test.sh` runs it when python3 is there). Its sample action's output is the engine fixture
  `tests/fixtures/blender/wave_kanim.h` (`KLY_REGEN_FIXTURE=1` rewrites it),
  which `tests/test_anim_clip.c` (`anim_clip_blender_addon_output`) reads,
  checks against the engine's conventions and round-trips.
