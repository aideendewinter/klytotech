# SPDX-License-Identifier: GPL-3.0-or-later
"""Blender actions -> Klytotech .kanim clips: the conversion, without bpy.

Everything here is plain Python over plain data, so it can be imported and
tested without Blender. blender_export.py reads a Blender action into the
data classes below and calls export_clip(); the tests build them by hand.

Engine conventions (include/kly/anim_clip.h, anim_pose.h, anim_curve.h):
  * times are seconds: frame f becomes (f - origin) / fps;
  * bone channels are absolute parent-relative transforms, not Blender's
    rest-relative pose channels: a bone property group (location,
    rotation, scale of one bone) is rewritten as local = rest * channel,
    the math of kly_clip_convert_rest (convert_rest_values below),
    sampled at the union of its curves' key times plus, for curved
    segments, `samples_per_second` samples in between;
  * quaternions are stored x, y, z, w (Blender: w, x, y, z);
  * +Y is up: with axis_up="Y" (the default, matching Blender's glTF
    exporter, whose skeletons the engine imports) every transform is
    turned from Blender's +Z up by (x, y, z) -> (x, z, -y);
  * interpolation, easing, handle types, key types, extrapolation, the
    auto-handle smoothing and the generator / noise / cycles / stepped /
    limits modifiers map one to one, with frame-valued parameters turned
    into seconds; other modifiers (envelope, built-in function) are baked
    into per-frame keys.
"""

import math
import struct

# ---- data ----------------------------------------------------------------------


class Key:
    """One Blender keyframe (frames and values as Blender stores them)."""

    def __init__(self, frame, value, interpolation="BEZIER", easing="AUTO",
                 handle_left=None, handle_right=None, handle_left_type="AUTO_CLAMPED",
                 handle_right_type="AUTO_CLAMPED", back=1.70158, amplitude=0.8, period=4.1,
                 key_type="KEYFRAME"):
        self.frame = float(frame)
        self.value = float(value)
        self.interpolation = interpolation
        self.easing = easing
        self.handle_left = tuple(handle_left) if handle_left is not None else (self.frame, self.value)
        self.handle_right = tuple(handle_right) if handle_right is not None else (self.frame, self.value)
        self.handle_left_type = handle_left_type
        self.handle_right_type = handle_right_type
        self.back = back
        self.amplitude = amplitude
        self.period = period  # frames in Blender
        self.key_type = key_type


class Modifier:
    """One F-Curve modifier: `type` (Blender's) and its settings by Blender name."""

    def __init__(self, type, **settings):
        self.type = type
        self.settings = settings

    def get(self, name, default=None):
        return self.settings.get(name, default)


class FCurve:
    """One Blender F-Curve: data path, array index, keys, extrapolation,
    modifiers. `evaluate(frame)` is Blender's (blender_export.py passes
    fcurve.evaluate); without one, evaluate_keys() stands in."""

    def __init__(self, data_path, index, keys, extrapolation="CONSTANT", modifiers=(), group=None,
                 mute=False, lock=False, auto_smoothing="CONT_ACCEL", evaluate=None):
        self.data_path = data_path
        self.index = index
        self.keys = sorted(keys, key=lambda k: k.frame)
        self.extrapolation = extrapolation
        self.modifiers = list(modifiers)
        self.group = group
        self.mute = mute
        self.lock = lock
        self.auto_smoothing = auto_smoothing
        self._evaluate = evaluate

    def evaluate(self, frame):
        if self._evaluate is not None:
            return self._evaluate(frame)
        return evaluate_keys(self.keys, frame, self.extrapolation)


class Transform:
    """loc (x, y, z), rot quaternion (x, y, z, w: the engine's order), scale."""

    def __init__(self, loc=(0.0, 0.0, 0.0), rot=(0.0, 0.0, 0.0, 1.0), scale=(1.0, 1.0, 1.0)):
        self.loc = tuple(float(v) for v in loc)
        self.rot = tuple(float(v) for v in rot)
        self.scale = tuple(float(v) for v in scale)


class Action:
    """What the exporter needs of an action: its curves, frame range,
    markers, the rest transforms of the armature's bones (parent-relative,
    in Blender's frame) and the rotation modes of bones and the object."""

    def __init__(self, name, fcurves, frame_start, frame_end, fps=24.0, markers=(), rests=None,
                 bone_modes=None, object_mode="XYZ", guid=None, loop=False):
        self.name = name
        self.fcurves = list(fcurves)
        self.frame_start = float(frame_start)
        self.frame_end = float(frame_end)
        self.fps = float(fps)
        self.markers = list(markers)  # (frame, name)
        self.rests = dict(rests or {})  # bone name -> Transform
        self.bone_modes = dict(bone_modes or {})
        self.object_mode = object_mode
        self.guid = guid
        self.loop = loop


# ---- enum maps --------------------------------------------------------------------

INTERPOLATION = {n: n.lower() for n in ("CONSTANT", "LINEAR", "BEZIER", "SINE", "QUAD", "CUBIC", "QUART",
                                        "QUINT", "EXPO", "CIRC", "BACK", "BOUNCE", "ELASTIC")}
EASING = {"AUTO": "auto", "EASE_IN": "in", "EASE_OUT": "out", "EASE_IN_OUT": "in-out"}
HANDLE = {"FREE": "free", "ALIGNED": "aligned", "VECTOR": "vector", "AUTO": "auto", "AUTO_CLAMPED": "auto-clamped"}
KEY_TYPE = {"KEYFRAME": "keyframe", "BREAKDOWN": "breakdown", "MOVING_HOLD": "moving-hold", "EXTREME": "extreme",
            "JITTER": "jitter", "GENERATED": "generated"}
EXTRAPOLATION = {"CONSTANT": "constant", "LINEAR": "linear"}
CYCLES = {"NONE": "off", "REPEAT": "repeat", "REPEAT_OFFSET": "repeat-offset", "MIRROR": "mirror"}
NOISE_BLEND = {"REPLACE": "replace", "ADD": "add", "SUBTRACT": "subtract", "MULTIPLY": "multiply"}
SUPPORTED_MODIFIERS = ("GENERATOR", "NOISE", "CYCLES", "STEPPED", "LIMITS")
EULER_MODES = ("XYZ", "XZY", "YXZ", "YZX", "ZXY", "ZYX")

# Blender's defaults the engine leaves out of the file.
DEFAULT_BACK = 1.70158
DEFAULT_AMPLITUDE = 0.8


def float32(v):
    return struct.unpack("<f", struct.pack("<f", float(v)))[0]


def fmt(v):
    """A float as the shortest decimal that reads back as the same float32."""
    v = float32(v)
    if v != v or v in (float("inf"), float("-inf")):
        raise ValueError("non-finite value in a clip")
    if abs(v) < 1e-12:  # zero, and rounding noise of the conversions
        return "0.0"
    for p in range(6, 10):
        s = "%.*g" % (p, v)
        if float32(float(s)) == v:
            break
    if "e" in s or "E" in s:
        s = ("%.12f" % v).rstrip("0")
    if "." not in s:
        s += ".0"
    if s.endswith("."):
        s += "0"
    return s


def kdl_str(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n") + '"'


def fnv1a64(text):
    h = 0xcbf29ce484222325
    for b in text.encode("utf-8"):
        h ^= b
        h = (h * 0x100000001b3) & 0xffffffffffffffff
    return h or 1


# ---- quaternion / euler math (Blender's conventions) -------------------------------


def q_mul(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (aw * bx + ax * bw + ay * bz - az * by,
            aw * by - ax * bz + ay * bw + az * bx,
            aw * bz + ax * by - ay * bx + az * bw,
            aw * bw - ax * bx - ay * by - az * bz)


def q_conj(q):
    return (-q[0], -q[1], -q[2], q[3])


def q_norm(q):
    n = math.sqrt(sum(c * c for c in q))
    return tuple(c / n for c in q) if n > 0 else (0.0, 0.0, 0.0, 1.0)


def q_rotate(q, v):
    r = q_mul(q_mul(q, (v[0], v[1], v[2], 0.0)), q_conj(q))
    return (r[0], r[1], r[2])


def q_axis_angle(axis, angle):
    s = math.sin(angle * 0.5)
    return (axis[0] * s, axis[1] * s, axis[2] * s, math.cos(angle * 0.5))


AXES = {"X": (1.0, 0.0, 0.0), "Y": (0.0, 1.0, 0.0), "Z": (0.0, 0.0, 1.0)}


def euler_to_quat(e, mode):
    """Blender's euler: mode "XYZ" applies X first, then Y, then Z."""
    q = (0.0, 0.0, 0.0, 1.0)
    for axis in mode:
        q = q_mul(q_axis_angle(AXES[axis], e["XYZ".index(axis)]), q)
    return q


def quat_to_matrix(q):
    x, y, z, w = q_norm(q)
    return ((1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)),
            (2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)),
            (2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)))


def quat_to_euler(q, mode):
    """The euler angles (x, y, z) of `mode` giving q (asin branch of the
    middle axis in [-pi/2, pi/2])."""
    m = quat_to_matrix(q)
    i, j, k = ("XYZ".index(mode[0]), "XYZ".index(mode[1]), "XYZ".index(mode[2]))
    # parity: XYZ, YZX, ZXY are even (k follows i, j cyclically)
    sign = 1.0 if (j - i) % 3 == 1 else -1.0
    # R = R_k R_j R_i: column i of R and row k give the angles
    sj = -sign * m[k][i]
    sj = max(-1.0, min(1.0, sj))
    aj = math.asin(sj)
    if abs(sj) < 0.9999999:
        ai = math.atan2(sign * m[k][j], m[k][k])
        ak = math.atan2(sign * m[j][i], m[i][i])
    else:  # gimbal lock: fold the first angle into the last
        ai = 0.0
        ak = math.atan2(-sign * m[i][j], m[j][j])
    out = [0.0, 0.0, 0.0]
    out[i], out[j], out[k] = ai, aj, ak
    return tuple(out)


def quat_to_axis_angle(q, prev=None):
    q = q_norm(q)
    w = max(-1.0, min(1.0, q[3]))
    sw = math.sqrt(max(0.0, 1.0 - w * w))
    angle = 2.0 * math.acos(w)
    if sw > 1e-6:
        out = [angle, q[0] / sw, q[1] / sw, q[2] / sw]
    elif prev is not None:
        out = [angle, prev[1], prev[2], prev[3]]
    else:
        out = [angle, 0.0, 1.0, 0.0]
    if prev is not None and out[1] * prev[1] + out[2] * prev[2] + out[3] * prev[3] < 0.0:
        out = [2.0 * math.pi - out[0], -out[1], -out[2], -out[3]]
    return tuple(out)


def axis_angle_to_quat(v):
    ax = (v[1], v[2], v[3])
    n = math.sqrt(sum(c * c for c in ax))
    if n <= 1e-6:
        return (0.0, 0.0, 0.0, 1.0)
    return q_axis_angle(tuple(c / n for c in ax), v[0])


def unwrap(values, prev):
    out = list(values)
    if prev is not None:
        for c in range(3):
            while out[c] - prev[c] > math.pi:
                out[c] -= 2.0 * math.pi
            while out[c] - prev[c] < -math.pi:
                out[c] += 2.0 * math.pi
    return tuple(out)


# ---- +Z up -> +Y up ------------------------------------------------------------------
# (x, y, z) -> (x, z, -y): a rotation, so transforms are conjugated by it.
# As signed permutations of components: new[i] = SIGN[i] * old[SRC[i]].

VEC_SRC, VEC_SIGN = (0, 2, 1), (1.0, 1.0, -1.0)
SCALE_SRC, SCALE_SIGN = (0, 2, 1), (1.0, 1.0, 1.0)
EULER_AXIS = {"X": "X", "Y": "Z", "Z": "Y"}  # where an old axis goes


def swz_vec(v):
    return tuple(VEC_SIGN[i] * v[VEC_SRC[i]] for i in range(3))


def swz_scale(v):
    return tuple(v[SCALE_SRC[i]] for i in range(3))


def swz_quat(q):
    x, y, z = swz_vec(q[:3])
    return (x, y, z, q[3])


def swz_euler_mode(mode):
    return "".join(EULER_AXIS[a] for a in mode)


def swz_euler(e):
    """Angles of the mapped mode: rotation about old Y becomes one about -Z."""
    return swz_vec(e)


def swz_transform(t):
    return Transform(swz_vec(t.loc), swz_quat(t.rot), swz_scale(t.scale))


# ---- evaluating keys without Blender (tests, baking fallbacks) ------------------------


def _bezier_value(p0, p1, p2, p3, x):
    """Value of a cubic bezier (time-monotone after Blender's correction) at time x."""
    lo, hi = 0.0, 1.0
    for _ in range(60):
        u = (lo + hi) * 0.5
        bx = ((1 - u) ** 3) * p0[0] + 3 * ((1 - u) ** 2) * u * p1[0] + 3 * (1 - u) * u * u * p2[0] + u ** 3 * p3[0]
        if bx < x:
            lo = u
        else:
            hi = u
    u = (lo + hi) * 0.5
    return ((1 - u) ** 3) * p0[1] + 3 * ((1 - u) ** 2) * u * p1[1] + 3 * (1 - u) * u * u * p2[1] + u ** 3 * p3[1]


def evaluate_keys(keys, frame, extrapolation="CONSTANT"):
    """Constant, linear and bezier segments (handles clamped into the
    segment), constant or linear extrapolation. Stands in for Blender's
    evaluation where bpy is not available; other interpolations evaluate
    as linear."""
    if not keys:
        return 0.0
    if frame <= keys[0].frame or len(keys) == 1:
        k = keys[0]
        if frame < k.frame and extrapolation == "LINEAR" and len(keys) > 1:
            n = keys[1]
            return k.value + (frame - k.frame) * (n.value - k.value) / (n.frame - k.frame)
        return k.value
    if frame >= keys[-1].frame:
        k = keys[-1]
        if extrapolation == "LINEAR" and len(keys) > 1:
            p = keys[-2]
            return k.value + (frame - k.frame) * (k.value - p.value) / (k.frame - p.frame)
        return k.value
    for a, b in zip(keys, keys[1:]):
        if a.frame <= frame <= b.frame:
            if a.interpolation == "CONSTANT":
                return a.value if frame < b.frame else b.value
            if a.interpolation == "BEZIER":
                span = b.frame - a.frame
                h1 = (min(max(a.handle_right[0], a.frame), a.frame + span), a.handle_right[1])
                h2 = (max(min(b.handle_left[0], b.frame), b.frame - span), b.handle_left[1])
                return _bezier_value((a.frame, a.value), h1, h2, (b.frame, b.value), frame)
            u = (frame - a.frame) / (b.frame - a.frame)
            return a.value + (b.value - a.value) * u
    return keys[-1].value


# ---- data paths ------------------------------------------------------------------------


def parse_path(data_path):
    """(kind, name, prop) of a Blender data path:
    ("bone", "Arm", "location") for pose.bones["Arm"].location,
    ("object", None, "location"), ("shape", "Smile", "value"),
    ("custom", "TestLamp.intensity", None), or None if unsupported."""
    if data_path.startswith('pose.bones["'):
        end = data_path.find('"]', 12)
        if end < 0:
            return None
        name = data_path[12:end].replace('\\"', '"')
        prop = data_path[end + 2:]
        if prop.startswith("."):
            prop = prop[1:]
            if prop in ("location", "rotation_quaternion", "rotation_euler", "rotation_axis_angle", "scale"):
                return ("bone", name, prop)
        return None
    if data_path in ("location", "rotation_quaternion", "rotation_euler", "rotation_axis_angle", "scale"):
        return ("object", None, data_path)
    if data_path.startswith('key_blocks["') and data_path.endswith('"].value'):
        return ("shape", data_path[12:-8].replace('\\"', '"'), "value")
    if data_path in ("hide_render", "hide_viewport"):
        return ("visible", None, data_path)
    if data_path.startswith('["') and data_path.endswith('"]'):
        name = data_path[2:-2].replace('\\"', '"')
        if "." in name:
            return ("custom", name, None)
    return None


BONE_PROP = {"location": "loc", "rotation_quaternion": "rot", "rotation_euler": "euler",
             "rotation_axis_angle": "axis_angle", "scale": "scale"}
COMPONENTS = {"location": 3, "rotation_quaternion": 4, "rotation_euler": 3, "rotation_axis_angle": 4, "scale": 3}


def quat_index(blender_index):
    """Blender w, x, y, z -> the engine's x, y, z, w."""
    return (3, 0, 1, 2)[blender_index]


# ---- channels ---------------------------------------------------------------------------


class Channel:
    """An engine channel: path, index and keys in seconds (dicts), ready to write."""

    def __init__(self, path, index, group=None, rotation=None):
        self.path = path
        self.index = index
        self.group = group
        self.rotation = rotation
        self.extrapolation = "constant"
        self.smoothing = None
        self.muted = False
        self.locked = False
        self.discrete = False
        self.keys = []  # dicts: t, v, interp, easing, left, right, lt, lv, rt, rv, back, amplitude, period, type
        self.mods = []  # (name, [(prop, text)], coeffs or None)


def _key_dict(t, v, interp="bezier", easing="auto", left="auto-clamped", right="auto-clamped",
              handles=None, back=DEFAULT_BACK, amplitude=DEFAULT_AMPLITUDE, period=None, key_type="keyframe"):
    return {"t": t, "v": v, "interp": interp, "easing": easing, "left": left, "right": right, "handles": handles,
            "back": back, "amplitude": amplitude, "period": period, "type": key_type}


class Options:
    def __init__(self, axis_up="Y", samples_per_second=None, origin=None):
        self.axis_up = axis_up
        self.samples_per_second = samples_per_second  # None: the action's fps (one sample per frame)
        self.origin = origin                          # None: the action's first frame


def map_key(k, to_t, sign=1.0):
    """A Blender key as engine key settings (time in seconds, value times sign)."""
    handles = None
    if k.handle_left_type in ("FREE", "ALIGNED") or k.handle_right_type in ("FREE", "ALIGNED"):
        handles = (to_t(k.handle_left[0]), sign * k.handle_left[1], to_t(k.handle_right[0]), sign * k.handle_right[1])
    return _key_dict(to_t(k.frame), sign * k.value, INTERPOLATION.get(k.interpolation, "bezier"),
                     EASING.get(k.easing, "auto"), HANDLE.get(k.handle_left_type, "auto-clamped"),
                     HANDLE.get(k.handle_right_type, "auto-clamped"), handles, k.back, k.amplitude,
                     k.period, KEY_TYPE.get(k.key_type, "keyframe"))


def map_modifier(m, fps, origin, sign=1.0, warnings=None):
    """(name, props, coeffs) of an engine modifier, or None (baked)."""
    if m.type not in SUPPORTED_MODIFIERS:
        return None

    def sec(frames):
        return frames / fps

    props = []
    if m.get("mute", False):
        props.append(("muted", "#true"))
    if m.get("use_influence", False):
        props.append(("influence", fmt(m.get("influence", 1.0))))
    if m.get("use_restricted_range", False):
        props += [("range_start", fmt(sec(m.get("frame_start", 0.0) - origin))),
                  ("range_end", fmt(sec(m.get("frame_end", 0.0) - origin))),
                  ("blend_in", fmt(sec(m.get("blend_in", 0.0)))), ("blend_out", fmt(sec(m.get("blend_out", 0.0))))]
    coeffs = None
    if m.type == "GENERATOR":
        order = int(m.get("poly_order", 1))
        factorised = m.get("mode", "POLYNOMIAL") == "POLYNOMIAL_FACTORISED"
        c = list(m.get("coefficients", [0.0, 1.0]))
        # Blender's polynomial is in frames: p(frame), frame = origin + t * fps
        if factorised:
            # (a * frame + b) = (a * fps) * t + (a * origin + b)
            out = []
            for i in range(order):
                a, b = (c[2 * i] if 2 * i < len(c) else 0.0), (c[2 * i + 1] if 2 * i + 1 < len(c) else 0.0)
                out += [a * fps, a * origin + b]
            if sign < 0 and out:
                out[0], out[1] = -out[0], -out[1]
            coeffs = out
        else:
            c = (c + [0.0] * (order + 1))[:order + 1]
            # substitute frame = origin + fps * t and expand
            out = [0.0] * (order + 1)
            for i, ci in enumerate(c):
                for j in range(i + 1):
                    out[j] += ci * math.comb(i, j) * (origin ** (i - j)) * (fps ** j)
            coeffs = [sign * v for v in out]
        if m.get("use_additive", False):
            props.append(("additive", "#true"))
        if factorised:
            props.append(("factorised", "#true"))
        props.insert(0, ("order", str(order)))
        return ("generator", props, coeffs)
    if m.type == "NOISE":
        props += [("blend", kdl_str(NOISE_BLEND.get(m.get("blend_type", "REPLACE"), "replace"))),
                  ("scale", fmt(sec(m.get("scale", 1.0)))),
                  # a negated curve negates the noise too, except a multiplied one (v * n * s)
                  ("strength", fmt((1.0 if m.get("blend_type") == "MULTIPLY" else sign) * m.get("strength", 1.0))),
                  ("phase", fmt(m.get("phase", 1.0))), ("offset", fmt(sec(m.get("offset", 0.0) - origin))),
                  ("depth", str(int(m.get("depth", 0))))]
        return ("noise", props, None)
    if m.type == "CYCLES":
        props += [("before", kdl_str(CYCLES.get(m.get("mode_before", "REPEAT"), "repeat"))),
                  ("after", kdl_str(CYCLES.get(m.get("mode_after", "REPEAT"), "repeat")))]
        if int(m.get("cycles_before", 0)):
            props.append(("before_count", str(int(m.get("cycles_before", 0)))))
        if int(m.get("cycles_after", 0)):
            props.append(("after_count", str(int(m.get("cycles_after", 0)))))
        return ("cycles", props, None)
    if m.type == "STEPPED":
        props += [("step", fmt(sec(m.get("frame_step", 2.0)))),
                  ("offset", fmt(sec(m.get("frame_offset", 0.0) - origin)))]
        if m.get("use_frame_start", False):
            props.append(("start", fmt(sec(m.get("frame_start", 0.0) - origin))))
        if m.get("use_frame_end", False):
            props.append(("end", fmt(sec(m.get("frame_end", 0.0) - origin))))
        return ("stepped", props, None)
    # LIMITS: x limits are frames, y limits values
    lo, hi = ("min_y", "max_y") if sign > 0 else ("max_y", "min_y")
    if m.get("use_min_x", False):
        props.append(("tmin", fmt(sec(m.get("min_x", 0.0) - origin))))
    if m.get("use_max_x", False):
        props.append(("tmax", fmt(sec(m.get("max_x", 0.0) - origin))))
    if m.get("use_" + lo, False):
        props.append(("vmin", fmt(sign * m.get(lo, 0.0))))
    if m.get("use_" + hi, False):
        props.append(("vmax", fmt(sign * m.get(hi, 0.0))))
    return ("limits", props, None)


def curve_channel(fc, path, index, opts, fps, origin, sign=1.0, group=None, rotation=None, warnings=None):
    """A Blender curve copied key for key (values times sign)."""
    def to_t(f):
        return (f - origin) / fps

    ch = Channel(path, index, group, rotation)
    ch.extrapolation = EXTRAPOLATION.get(fc.extrapolation, "constant")
    if fc.auto_smoothing == "NONE":
        ch.smoothing = "none"
    ch.muted, ch.locked = bool(fc.mute), bool(fc.lock)
    baked = [m for m in fc.modifiers if m.type not in SUPPORTED_MODIFIERS]
    if baked:
        # unsupported modifiers: per-frame linear keys of the evaluated curve
        if warnings is not None:
            warnings.append("%s[%d]: %s modifiers baked into keys" % (fc.data_path, fc.index,
                                                                       ", ".join(m.type for m in baked)))
        first = math.floor(min([k.frame for k in fc.keys] + [origin]))
        last = math.ceil(max([k.frame for k in fc.keys] + [origin]))
        for f in range(int(first), int(last) + 1):
            ch.keys.append(_key_dict(to_t(f), sign * fc.evaluate(f), "linear"))
        return ch
    for k in fc.keys:
        d = map_key(k, to_t, sign)
        if d["period"] is not None:
            d["period"] = d["period"] / fps  # Blender's elastic period is in frames
        ch.keys.append(d)
    for m in fc.modifiers:
        mm = map_modifier(m, fps, origin, sign, warnings)
        if mm:
            ch.mods.append(mm)
    return ch


# ---- bone groups: rest-relative -> absolute parent-relative (kly_clip_convert_rest) ------


def convert_rest_values(rest, prop, mode, values, prev):
    """local = rest * channel for one sample of a group: the math of
    convert_values (to_local) in engine/anim/anim_pose.c. rest: Transform
    (rot x, y, z, w); values in Blender's component order converted to the
    engine's (quaternions x, y, z, w); returns the engine's values."""
    if prop == "location":
        v = (rest.scale[0] * values[0], rest.scale[1] * values[1], rest.scale[2] * values[2])
        r = q_rotate(rest.rot, v)
        return (rest.loc[0] + r[0], rest.loc[1] + r[1], rest.loc[2] + r[2])
    if prop == "scale":
        return tuple(rest.scale[c] * values[c] for c in range(3))
    if prop == "rotation_quaternion":
        return q_mul(rest.rot, tuple(values))  # raw components: linear keys stay exact
    if prop == "rotation_euler":
        q = q_mul(rest.rot, euler_to_quat(values, mode))
        return unwrap(quat_to_euler(q_norm(q), mode), prev)
    q = q_norm(q_mul(rest.rot, axis_angle_to_quat(values)))
    return quat_to_axis_angle(q, prev)


IDENTITY = {"location": (0.0, 0.0, 0.0), "scale": (1.0, 1.0, 1.0), "rotation_quaternion": (0.0, 0.0, 0.0, 1.0),
            "rotation_euler": (0.0, 0.0, 0.0), "rotation_axis_angle": (0.0, 0.0, 1.0, 0.0)}


def _segment_interp(fc, frame):
    """Interpolation of the segment holding `frame` (the key at or before it)."""
    k = fc.keys[0]
    for key in fc.keys:
        if key.frame <= frame + 1e-6:
            k = key
    return k.interpolation


def bone_group_channels(bone, prop, curves, rest, mode, opts, fps, origin):
    """Engine channels of one bone property group (curves: component ->
    FCurve in Blender's index order)."""
    comps = COMPONENTS[prop]
    frames = sorted({k.frame for fc in curves.values() for k in fc.keys})
    times = []
    for f in frames:
        if not times or f - times[-1] > 1e-6:
            times.append(f)
    sps = opts.samples_per_second if opts.samples_per_second is not None else fps
    samples = list(times)
    if sps and sps > 0 and len(times) > 1:
        step = fps / sps  # frames between samples
        for a, e in zip(times, times[1:]):
            # only curved segments need samples: constant / linear groups stay exact
            # constant groups, and linear ones of the affine conversions
            # (location, scale, quaternion), stay exact without samples
            ips = {_segment_interp(fc, a) for fc in curves.values()}
            if ips <= {"CONSTANT"} or (ips <= {"LINEAR"} and prop in ("location", "scale", "rotation_quaternion")):
                continue
            n = int(min(math.ceil((e - a) / step - 1e-9), 100000))
            samples += [a + (e - a) * j / n for j in range(1, n)]
        samples.sort()
    quat = prop == "rotation_quaternion"
    axis_angle = prop == "rotation_axis_angle"
    out_mode = mode
    values = []
    prev = None
    for f in samples:
        raw = [curves[c].evaluate(f) if c in curves else IDENTITY[prop][quat_index(c) if quat else c]
               for c in range(comps)]
        if quat:  # Blender w, x, y, z -> x, y, z, w
            raw = [raw[1], raw[2], raw[3], raw[0]]
        v = convert_rest_values(rest, prop, mode, raw, prev)
        prev = v
        values.append(v)
    # +Y up: the whole local transform is conjugated, so values swizzle
    if opts.axis_up == "Y":
        sw = []
        for v in values:
            if prop == "location":
                sw.append(swz_vec(v))
            elif prop == "scale":
                sw.append(swz_scale(v))
            elif quat:
                sw.append(swz_quat(v))
            elif axis_angle:
                sw.append((v[0],) + swz_vec(v[1:]))
            else:
                sw.append(swz_euler(v))
        values = sw
        if prop == "rotation_euler":
            out_mode = swz_euler_mode(mode)
    path = "bone:%s.%s" % (bone, BONE_PROP[prop])
    rotation = out_mode if prop == "rotation_euler" else ("axis-angle" if axis_angle else None)
    extrap = EXTRAPOLATION.get(next(iter(curves.values())).extrapolation, "constant")
    out = []
    for c in range(comps):
        ch = Channel(path, c, bone, rotation)
        ch.extrapolation = extrap
        for f, v in zip(samples, values):
            ips = {_segment_interp(fc, f) for fc in curves.values()}
            interp = "constant" if ips == {"CONSTANT"} else "linear" if ips == {"LINEAR"} else "bezier"
            ch.keys.append(_key_dict((f - origin) / fps, v[c], interp))
        out.append(ch)
    return out


# ---- the clip ------------------------------------------------------------------------------


def export_clip(action, opts=None, warnings=None):
    """The engine channels, markers and events of an action; returns the .kanim text."""
    opts = opts or Options()
    fps = action.fps
    origin = action.frame_start if opts.origin is None else opts.origin
    channels = []
    bone_groups = {}  # (bone, prop) -> {index: fcurve}
    for fc in action.fcurves:
        p = parse_path(fc.data_path)
        if p is None:
            if warnings is not None:
                warnings.append("%s[%d]: not exported (unsupported data path)" % (fc.data_path, fc.index))
            continue
        kind, name, prop = p
        if not fc.keys:
            continue
        if kind == "bone":
            bone_groups.setdefault((name, prop), {})[fc.index] = fc
            continue
        if kind == "object":
            channels.append(object_channel(fc, prop, action, opts, fps, origin, warnings))
        elif kind == "shape":
            channels.append(curve_channel(fc, "morph:" + name, 0, opts, fps, origin, warnings=warnings))
        elif kind == "visible":
            ch = curve_channel(fc, "visible", 0, opts, fps, origin, warnings=warnings)
            for k in ch.keys:  # hidden 1 -> visible 0, stepped
                k["v"] = 0.0 if k["v"] > 0.5 else 1.0
                k["interp"] = "constant"
                k["handles"] = None
            channels.append(ch)
        else:
            channels.append(curve_channel(fc, name, fc.index, opts, fps, origin, warnings=warnings))
    for (bone, prop), curves in sorted(bone_groups.items()):
        rest = action.rests.get(bone)
        if rest is None:
            if warnings is not None:
                warnings.append("bone %s: no rest transform, not exported" % bone)
            continue
        mode = action.bone_modes.get(bone, "XYZ")
        if mode not in EULER_MODES:
            mode = "XYZ"
        channels += bone_group_channels(bone, prop, curves, rest, mode, opts, fps, origin)
    channels.sort(key=lambda c: (c.path, c.index))
    return write_kanim(action, channels, fps, origin)


def object_channel(fc, prop, action, opts, fps, origin, warnings):
    """Object transforms: absolute already; +Y up is a signed permutation of
    components (and an euler order change), so curves copy exactly."""
    index = fc.index
    sign = 1.0
    rotation = None
    path = {"location": "loc", "rotation_quaternion": "rot", "rotation_euler": "euler",
            "rotation_axis_angle": "axis_angle", "scale": "scale"}[prop]
    mode = action.object_mode if action.object_mode in EULER_MODES else "XYZ"
    if prop == "rotation_quaternion":
        index = quat_index(index)
    if opts.axis_up == "Y":
        if prop in ("location", "rotation_euler") or (prop == "rotation_quaternion" and index < 3) or \
                (prop == "rotation_axis_angle" and index > 0):
            comp = index if prop != "rotation_axis_angle" else index - 1
            dst = VEC_SRC.index(comp)
            sign = VEC_SIGN[dst]
            index = dst if prop != "rotation_axis_angle" else dst + 1
        elif prop == "scale":
            index = SCALE_SRC.index(index)
    if prop == "rotation_euler":
        rotation = swz_euler_mode(mode) if opts.axis_up == "Y" else mode
    elif prop == "rotation_axis_angle":
        rotation = "axis-angle"
    return curve_channel(fc, path, index, opts, fps, origin, sign, fc.group, rotation, warnings)


def write_kanim(action, channels, fps, origin):
    guid = action.guid if action.guid is not None else fnv1a64("kanim:" + action.name)
    start = 0.0
    end = (action.frame_end - origin) / fps
    lines = ["kanim version=1 name=%s guid=0x%x fps=%s start=%s end=%s%s {" % (
        kdl_str(action.name), guid, fmt(fps), fmt(start), fmt(end), " loop=#true" if action.loop else "")]
    for ch in channels:
        head = "    channel %s index=%d" % (kdl_str(ch.path), ch.index)
        if ch.group:
            head += " group=%s" % kdl_str(ch.group)
        if ch.rotation:
            head += " rotation=%s" % kdl_str(ch.rotation)
        if ch.extrapolation != "constant":
            head += " extrapolation=%s" % kdl_str(ch.extrapolation)
        if ch.smoothing:
            head += " smoothing=%s" % kdl_str(ch.smoothing)
        if ch.muted:
            head += " muted=#true"
        if ch.locked:
            head += " locked=#true"
        lines.append(head + " {")
        single = len(ch.keys) == 1
        for k in ch.keys:
            s = "        key %s %s" % (fmt(k["t"]), fmt(k["v"]))
            if k["interp"] != "bezier":
                s += " interp=%s" % kdl_str(k["interp"])
            if k["easing"] != "auto":
                s += " easing=%s" % kdl_str(k["easing"])
            if k["left"] != "auto-clamped":
                s += " left=%s" % kdl_str(k["left"])
            if k["right"] != "auto-clamped":
                s += " right=%s" % kdl_str(k["right"])
            h = k["handles"]
            if h is None and single:
                h = (k["t"], k["v"], k["t"], k["v"])
            if h is not None:
                s += " lt=%s lv=%s rt=%s rv=%s" % tuple(fmt(x) for x in h)
            if abs(k["back"] - DEFAULT_BACK) > 1e-6:
                s += " back=%s" % fmt(k["back"])
            if abs(k["amplitude"] - DEFAULT_AMPLITUDE) > 1e-6:
                s += " amplitude=%s" % fmt(k["amplitude"])
            if k["period"] is not None and abs(k["period"] - 4.1 / 24.0) > 1e-6:
                s += " period=%s" % fmt(k["period"])
            if k["type"] != "keyframe":
                s += " type=%s" % kdl_str(k["type"])
            lines.append(s)
        for name, props, coeffs in ch.mods:
            s = "        mod %s" % kdl_str(name)
            for p, v in props:
                s += " %s=%s" % (p, v)
            if coeffs is not None:
                lines.append(s + " {")
                lines.append("            coeffs " + " ".join(fmt(c) for c in coeffs))
                lines.append("        }")
            else:
                lines.append(s)
        lines.append("    }")
    for frame, name in sorted(action.markers):
        t = fmt((frame - origin) / fps)
        if name.startswith("event:"):
            lines.append("    event %s %s" % (t, kdl_str(name[6:])))
        else:
            lines.append("    marker %s %s" % (t, kdl_str(name)))
    lines.append("}")
    return "\n".join(lines) + "\n"
