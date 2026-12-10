# SPDX-License-Identifier: GPL-3.0-or-later
"""Horns: an addon on the left of the crown (the bake mirrors it to the
right), drawn in the part's own colour. Each horn is a tapered tube
sunk into the scalp, rising up, out and back along a circular arc.
Parameters: "length" (0: a stub of 7 cm, 1: 22 cm) and "curl" (how far
the arc turns back, -1 to 1: 1 sweeps it round like a ram's). Rigid on
the head: weighted to Head, bound to one triangle of scalp vertices."""
import math

from mathutils import Vector

import partlib as P

AROUND = 16
ALONG = 24
LEN = (0.07, 0.22)          # at length 0 and 1
TURN = (0.6, 2.6)           # radians the arc turns at curl 0 and 1
RADIUS = 0.014


def base_frame(g):
    """The horn's root on the scalp (left, front of the crown), the
    scalp's normal there and three scalp vertices round it."""
    want = Vector((0.036, 1.70, 0.075))
    best = min(range(len(g.v)), key=lambda i: ((g.v[i] - want).length, i))
    n = g.normals()[best]
    root = g.v[best]
    t1 = (Vector((0.0, 0.0, 1.0)) - n * n.z).normalized()
    t2 = n.cross(t1)
    anchor = []
    for k in range(3):
        a = 2.0 * math.pi * k / 3.0
        p = root + (t1 * math.cos(a) + t2 * math.sin(a)) * 0.028
        anchor.append(min(range(len(g.v)), key=lambda i: ((g.v[i] - p).length, i)))
    return root, n, anchor


def horn(root, n, length, turn):
    """Ring centres, frames and radii along the horn."""
    up = Vector((0.0, 1.0, 0.0))
    out = Vector((1.0, 0.0, 0.0))
    d0 = (n * 0.55 + up * 0.7 + out * 0.35 + Vector((0.0, 0.0, -0.15))).normalized()
    bend = Vector((0.0, -0.35, -1.0))
    bend = (bend - d0 * bend.dot(d0)).normalized()
    start = root - n * 0.012
    k = turn / length
    pts = []
    for i in range(ALONG + 1):
        s = length * i / ALONG
        a = k * s
        p = start + d0 * (math.sin(a) / k) + bend * ((1.0 - math.cos(a)) / k) + out * (0.18 * s * s / length)
        pts.append(p)
    fr = P.frames(pts, bend)
    radii = [RADIUS * (1.0 - i / ALONG) ** 0.85 + 0.0012 for i in range(ALONG + 1)]
    return pts, fr, radii


def positions(root, n, length, turn):
    pts, fr, radii = horn(root, n, length, turn)
    out = []
    for i in range(ALONG + 1):
        t, nn, bb = fr[i]
        for j in range(AROUND):
            a = 2.0 * math.pi * j / AROUND
            out.append(pts[i] + (nn * math.cos(a) + bb * math.sin(a)) * radii[i])
    out.append(pts[0] - fr[0][0] * 0.002)          # the base cap's centre
    out.append(pts[-1] + fr[-1][0] * 0.003)        # the tip
    return out


def build(g, out_dir, script="horns"):
    root, n, anchor = base_frame(g)
    rest = positions(root, n, LEN[0], TURN[0])
    B = P.Builder()
    rows = [B.row(rest[i * AROUND:(i + 1) * AROUND]) for i in range(ALONG + 1)]
    for i in range(ALONG):
        B.bridge(rows[i], rows[i + 1])
    base_c, tip = B.row(rest[-2:-1])[0], B.row(rest[-1:])[0]
    B.fan_back(rows[0], base_c)
    B.fan(rows[-1], tip)
    # the targets: length at the rest curl; curl at the default length
    long_ = positions(root, n, LEN[1], TURN[0])
    mid = LEN[0] + 0.4 * (LEN[1] - LEN[0])
    curl0, curl1 = positions(root, n, mid, TURN[0]), positions(root, n, mid, TURN[1])
    d_len = [b - a for a, b in zip(rest, long_)]
    d_curl = [b - a for a, b in zip(curl0, curl1)]
    uvs = [((i % AROUND) / AROUND, (i // AROUND) / ALONG) for i in range(len(rest) - 2)] + [(0.0, 0.0), (0.0, 1.0)]
    tris = B.triangles()
    B.free()
    P.write_glb(out_dir + "/horns.glb", rest, tris, uvs=uvs, joints=[(0, 0, 0, 0)] * len(rest),
                weights=[(1.0, 0.0, 0.0, 0.0)] * len(rest), targets=[d_len, d_curl], target_names=["length", "curl"],
                fit=[(i, g.v[i]) for i in anchor])
    P.write_kpart(out_dir + "/part.kpart", {
        "script": script, "id": "horns", "label": "Horns", "kind": "addon", "mirror": True, "material": True,
        "mesh": "horns.glb", "anchors": [anchor], "params": [("length", 0.0, 1.0, 0.4), ("curl", -1.0, 1.0, 0.0)],
        "joints": ["Head"],
    })
    return len(rest), len(tris)
