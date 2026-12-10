# SPDX-License-Identifier: GPL-3.0-or-later
"""Headless export of a .blend for the engine's asset pipeline.

    blender --background --factory-startup FILE.blend --python blend_export.py -- OUT_DIR

Writes into OUT_DIR:

- one ``<action>.kanim`` per action (klytotech_kanim's conversion, +Y up),
  read as played on the object that uses it (else the first armature, else
  no object); a layered action (Blender 4.4+) with several slots gives one
  ``<action>_<slot>.kanim`` per slot with curves, each read on the object
  using that slot (blender_export.action_clips);
- ``<file>.gltf`` with ``<file>.bin`` and its images as files beside it:
  the scene's meshes, armatures and skins through Blender's own glTF
  exporter (glTF Separate, +Y up, the engine's model format; the images
  become image assets the model's materials name; custom properties as
  extras, so ``kly_material``, ``kly_detail`` and ``kly_portal`` come
  across; modifiers are not applied), with its actions as the model's
  animations (a placed model plays its first; the .kanim clips are the
  ones to edit and drive from graphs); left out when the scene has
  nothing to export;
- ``.manifest``: the files written, one per line, then ``ok`` (a dot file:
  the asset database skips it);
- ``.written``: the same list, kept between exports: a file the last export
  wrote and this one doesn't (a removed action, a renamed image) is
  deleted with its ``.kmeta``. A ``<file>.glb`` from an older export
  (before glTF Separate) is replaced by the ``.gltf``, which takes over its
  ``.kmeta`` and so its GUID: scenes that placed it keep it.

Exits with status 0 on success, 1 on failure (the reason on stderr). The
engine runs this through kly_module_export_blends (include/kly/module.h)
and caches the result by the .blend's content."""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import bpy  # noqa: E402

from klytotech_kanim import blender_export, convert  # noqa: E402


def _owner(action, slot):
    users = blender_export.slot_users(action, slot)
    if users:
        return users[0]
    for obj in bpy.data.objects:
        if obj.type == "ARMATURE":
            return obj
    return None


def _gltf_files(path):
    """The files a .gltf names (its buffers and images), relative to it."""
    import json
    from urllib.parse import unquote
    with open(path, encoding="utf-8") as f:
        doc = json.load(f)
    names = []
    for item in doc.get("buffers", []) + doc.get("images", []):
        uri = item.get("uri")
        if uri and not uri.startswith("data:"):
            names.append(unquote(uri))
    return names


def _forget(out, written):
    """Deletes what the last export wrote and this one didn't (with its
    .kmeta), and records this export's files in .written."""
    path = os.path.join(out, ".written")
    try:
        with open(path, encoding="utf-8") as f:
            last = [line.strip() for line in f if line.strip()]
    except OSError:
        last = []
    for name in last:
        if name in written or "/" in name or "\\" in name or name.startswith("."):
            continue
        for p in (os.path.join(out, name), os.path.join(out, name + ".kmeta")):
            if os.path.isfile(p):
                os.remove(p)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        for name in written:
            f.write(name + "\n")


def main(argv):
    if not argv:
        print("blend_export: usage: blender -b FILE.blend --python blend_export.py -- OUT_DIR", file=sys.stderr)
        return 1
    out = argv[0]
    os.makedirs(out, exist_ok=True)
    scene = bpy.context.scene
    written, warnings = [], []
    opts = convert.Options("Y", None)
    for action in bpy.data.actions:
        for name, slot in blender_export.action_clips(action):
            clip = blender_export.read_action(action, _owner(action, slot), scene, slot, name)
            text = convert.export_clip(clip, opts, warnings)
            path = os.path.join(out, blender_export.safe_name(name) + ".kanim")
            with open(path, "w", encoding="utf-8", newline="\n") as f:
                f.write(text)
            written.append(os.path.basename(path))
    if any(o.type in ("MESH", "ARMATURE") for o in scene.objects):
        stem = os.path.splitext(os.path.basename(bpy.data.filepath or "scene"))[0] or "scene"
        base = os.path.join(out, blender_export.safe_name(stem))
        bpy.ops.export_scene.gltf(filepath=base + ".gltf", export_format="GLTF_SEPARATE", export_yup=True,
                                  export_animations=True, export_extras=True, use_selection=False)
        # the .gltf, its .bin and its images
        written.append(os.path.basename(base) + ".gltf")
        for name in _gltf_files(base + ".gltf"):
            if name not in written:
                written.append(name)
        # an older export's .glb: the .gltf takes its GUID
        old = base + ".glb"
        if os.path.exists(old):
            if os.path.exists(old + ".kmeta") and not os.path.exists(base + ".gltf.kmeta"):
                os.replace(old + ".kmeta", base + ".gltf.kmeta")
            os.remove(old)
            if os.path.exists(old + ".kmeta"):
                os.remove(old + ".kmeta")
    _forget(out, written)
    for w in warnings:
        print("blend_export: warning: " + w, file=sys.stderr)
    with open(os.path.join(out, ".manifest"), "w", encoding="utf-8", newline="\n") as f:
        for name in written:
            f.write(name + "\n")
        f.write("ok\n")
    return 0


if __name__ == "__main__":
    args = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    try:
        code = main(args)
    except Exception as e:  # reported to the engine, which logs it
        print("blend_export: " + repr(e), file=sys.stderr)
        code = 1
    sys.exit(code)
