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


def action_slots(action):
    """The slots of a layered action (Blender 4.4+), in the action's order;
    an empty list for legacy actions (curves on the action itself)."""
    if not getattr(action, "is_action_layered", False):
        return []
    return list(getattr(action, "slots", ()))


def action_fcurves(action, slot=None):
    """The curves of one slot of a layered action (Blender 4.4+: channel
    bags, one per slot per strip; every layer and strip in order), or the
    action's own curves for a legacy action. With slot None a layered
    action's curves are those of its first slot (what Blender's own
    single-slot API shows)."""
    slots = action_slots(action)
    if slots:
        if slot is None:
            slot = slots[0]
        out = []
        for layer in getattr(action, "layers", ()):
            for strip in layer.strips:
                for bag in getattr(strip, "channelbags", ()):
                    if bag.slot == slot:
                        out += list(bag.fcurves)
        return out
    return list(action.fcurves)


def slot_users(action, slot):
    """Objects playing the action through this slot (any slot when the action
    has at most one: a legacy action), in bpy.data order."""
    out = []
    shared = len(action_slots(action)) > 1
    for obj in bpy.data.objects:
        ad = obj.animation_data
        if ad is None or ad.action != action:
            continue
        if shared and getattr(ad, "action_slot", None) != slot:
            continue
        out.append(obj)
    return out


def action_clips(action):
    """The clips an action exports as: (clip name, slot) pairs. A legacy
    action or one with a single slot is one clip named after the action; an
    action with several slots (one action animating several data-blocks)
    is one clip per slot that holds curves, named "<action>_<slot name>",
    in slot order."""
    slots = action_slots(action)
    if len(slots) <= 1:
        return [(action.name, slots[0] if slots else None)]
    return [(action.name + "_" + s.name_display, s) for s in slots if action_fcurves(action, s)]


def read_action(action, obj, scene, slot=None, name=None):
    """The convert.Action of `action` (its `slot` for a layered action) as
    played on `obj` (an armature gives the bone rests and rotation modes),
    named `name` (default: the action's)."""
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
    clip_name = action.name if name is None else name
    if clip_name != action.name:
        guid = None  # one action, several clips: each its own name's guid
    markers = [(m.frame, m.name) for m in getattr(action, "pose_markers", ())]
    return convert.Action(clip_name, [_fcurve(fc) for fc in action_fcurves(action, slot)], start, end, fps, markers,
                          rests, modes, obj.rotation_mode if obj is not None else "XYZ", guid,
                          bool(getattr(action, "use_cyclic", False)))


def object_clip(obj):
    """(action, slot, clip name) an object plays, or None."""
    ad = obj.animation_data if obj is not None else None
    if ad is None or ad.action is None:
        return None
    action = ad.action
    slot = getattr(ad, "action_slot", None) if action_slots(action) else None
    for name, s in action_clips(action):
        if s == slot or slot is None:
            return action, s, name
    return action, slot, action.name


def safe_name(name):
    return "".join(c if c.isalnum() or c in "-_." else "_" for c in name) or "action"


def export_actions(actions, obj, scene, directory, opts):
    """Writes each action's clips (action_clips: one per action, one per
    slot for an action with several) into directory, one .kanim each
    (named after the clip); returns (paths, warnings)."""
    os.makedirs(directory, exist_ok=True)
    paths, warnings = [], []
    for action in actions:
        for name, slot in action_clips(action):
            # a clip of one slot among several is read on the object using that slot
            users = slot_users(action, slot) if name != action.name else []
            text = convert.export_clip(read_action(action, users[0] if users else obj, scene, slot, name), opts,
                                       warnings)
            path = os.path.join(directory, safe_name(name) + ".kanim")
            with open(path, "w", encoding="utf-8", newline="\n") as f:
                f.write(text)
            paths.append(path)
    return paths, warnings
