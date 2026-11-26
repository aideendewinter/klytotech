# SPDX-License-Identifier: GPL-3.0-or-later
"""Reads Blender actions into convert.py's data and writes .kanim files.

Only this module and __init__.py's operator touch bpy; the conversion
itself is in convert.py (importable and tested without Blender)."""

import os

import bpy

from . import convert


def _key(kp):
    return convert.Key(kp.co[0], kp.co[1], kp.interpolation, kp.easing, tuple(kp.handle_left),
                       tuple(kp.handle_right), kp.handle_left_type, kp.handle_right_type,
                       getattr(kp, "back", convert.DEFAULT_BACK), getattr(kp, "amplitude", convert.DEFAULT_AMPLITUDE),
                       getattr(kp, "period", 4.1), getattr(kp, "type", "KEYFRAME"))


MOD_SETTINGS = ("mute", "use_influence", "influence", "use_restricted_range", "frame_start", "frame_end",
                "blend_in", "blend_out",
                # generator
                "mode", "poly_order", "use_additive",
                # noise
                "blend_type", "scale", "strength", "phase", "offset", "depth",
                # cycles
                "mode_before", "mode_after", "cycles_before", "cycles_after",
                # stepped
                "frame_step", "frame_offset", "use_frame_start", "use_frame_end",
                # limits
                "use_min_x", "use_max_x", "use_min_y", "use_max_y", "min_x", "max_x", "min_y", "max_y")


def _modifier(m):
    settings = {}
    for name in MOD_SETTINGS:
        if hasattr(m, name):
            settings[name] = getattr(m, name)
    if m.type == "GENERATOR":
        settings["coefficients"] = list(m.coefficients)
    return convert.Modifier(m.type, **settings)


def _fcurve(fc):
    group = fc.group.name if fc.group else None
    return convert.FCurve(fc.data_path, fc.array_index, [_key(k) for k in fc.keyframe_points], fc.extrapolation,
                          [_modifier(m) for m in fc.modifiers], group, fc.mute, fc.lock,
                          getattr(fc, "auto_smoothing", "CONT_ACCEL"), evaluate=fc.evaluate)


def _rest(bone):
    """A bone's rest relative to its parent (armature space for roots)."""
    m = bone.matrix_local if bone.parent is None else bone.parent.matrix_local.inverted() @ bone.matrix_local
    loc, rot, scale = m.decompose()
    return convert.Transform(tuple(loc), (rot.x, rot.y, rot.z, rot.w), tuple(scale))


def action_fcurves(action):
    # Blender 4.4+ layered actions keep curves in channel bags; older ones on the action
    if hasattr(action, "layers") and len(getattr(action, "layers", ())):
        out = []
        for layer in action.layers:
            for strip in layer.strips:
                for bag in getattr(strip, "channelbags", ()):
                    out += list(bag.fcurves)
        if out:
            return out
    return list(action.fcurves)


def read_action(action, obj, scene):
    """The convert.Action of `action` as played on `obj` (an armature gives
    the bone rests and rotation modes)."""
    fps = scene.render.fps / scene.render.fps_base
    start, end = action.frame_range
    rests, modes = {}, {}
    if obj is not None and obj.type == "ARMATURE":
        for b in obj.data.bones:
            rests[b.name] = _rest(b)
        for pb in obj.pose.bones:
            modes[pb.name] = pb.rotation_mode
    guid = action.get("kly_guid") if hasattr(action, "get") else None
    if isinstance(guid, str):
        guid = int(guid, 0)
    markers = [(m.frame, m.name) for m in getattr(action, "pose_markers", ())]
    return convert.Action(action.name, [_fcurve(fc) for fc in action_fcurves(action)], start, end, fps, markers,
                          rests, modes, obj.rotation_mode if obj is not None else "XYZ", guid,
                          bool(getattr(action, "use_cyclic", False)))


def export_actions(actions, obj, scene, directory, opts):
    """Writes one .kanim per action into directory; returns (paths, warnings)."""
    os.makedirs(directory, exist_ok=True)
    paths, warnings = [], []
    for action in actions:
        text = convert.export_clip(read_action(action, obj, scene), opts, warnings)
        name = "".join(c if c.isalnum() or c in "-_." else "_" for c in action.name) or "action"
        path = os.path.join(directory, name + ".kanim")
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        paths.append(path)
    return paths, warnings
