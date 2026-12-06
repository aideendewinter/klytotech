# SPDX-License-Identifier: GPL-3.0-or-later
"""Goat legs: replace the left leg below the knee (ring knee_l; the bake
mirrors them to the right) with a digitigrade leg: the shin runs down
and back to a raised hock, the long cannon down to the fetlock, then a
short pastern and a hoof standing where the foot stood. The foot and toe
joints move to the hock and the fetlock (joint overrides: same names, so
clips still play); the skin blends from the knee down the leg, foot and
toe joints. Bound to one triangle from the knee's loop to the ankle, the
leg stretches with the body's shin. Can't be worn with shoes."""
import math

from mathutils import Vector

import partlib as P

ROWS = 44
# the path's (height, depth from the knee's centre) and the section's half
# width and depth along it
PROFILE = [
    # y      dz      half width, half depth
    (None, 0.0, None, None),          # the knee loop's centre
    (0.405, 0.006, 0.050, 0.054),
    (0.330, -0.030, 0.043, 0.047),
    (0.250, -0.072, 0.033, 0.038),
    (0.195, -0.090, 0.030, 0.036),    # the hock
    (0.140, -0.075, 0.021, 0.024),
    (0.085, -0.055, 0.020, 0.022),
    (0.055, -0.040, 0.025, 0.028),    # the fetlock
    (0.040, -0.022, 0.022, 0.024),
]
HOOF = [  # (height, forward shift, half width, half depth): horizontal rows to the sole
    (0.034, 0.012, 0.024, 0.030),
    (0.018, 0.020, 0.028, 0.036),
    (0.004, 0.024, 0.030, 0.039),
]


def build(g, out_dir, script="goat_legs"):
    ring = "knee_l"
    loop = g.loop(ring)
    L = [g.v[i] for i in loop]
    c = P.centroid(L)
    splay = (g.joint("LeftFoot")[0].x - g.joint("LeftLeg")[0].x) / (g.joint("LeftLeg")[0].y - g.joint("LeftFoot")[0].y)

    def at(y, dz):
        return Vector((c.x + (c.y - y) * splay, y, c.z + dz))

    ctrl = [c] + [at(y, dz) for y, dz, _, _ in PROFILE[1:]]
    path, total = P.catmull_rom(ctrl, ROWS + 1)
    fr = P.frames(path, Vector((1.0, 0.0, 0.0)))
    # the section's size at each row: by height, between the profile's rows
    ys = [y for y, _, _, _ in PROFILE[1:]]
    PR = []

    def size(y):
        if y >= ys[0]:
            return PR[1][2], PR[1][3]
        for i in range(1, len(ys)):
            if y >= ys[i]:
                t = (ys[i - 1] - y) / (ys[i - 1] - ys[i])
                t = t * t * (3.0 - 2.0 * t)
                return P.lerp(PR[i][2], PR[i + 1][2], t), P.lerp(PR[i][3], PR[i + 1][3], t)
        return PR[-1][2], PR[-1][3]

    t0, n0, b0 = fr[0]
    ang = P.loop_angles(L, c, n0, b0)
    # just below the knee the section is the loop's size
    knee_a = max(abs((p - c).dot(n0)) for p in L)
    knee_b = max(abs((p - c).dot(b0)) for p in L)
    prof = list(PROFILE)
    prof[1] = (prof[1][0], prof[1][1], knee_a, knee_b)
    PR.extend(prof)
    ang2 = P.even_angles(ang, 2 * len(ang))
    mids = []
    for i in range(len(L)):
        mids.append(L[i])
        mids.append(0.5 * (L[i] + L[(i + 1) % len(L)]))

    B = P.Builder()
    rows = [B.row(L)]
    row_y = []
    for k in range(1, ROWS + 1):
        t, nn, bb = fr[k]
        a, b = size(path[k].y)
        blend = P.smoothstep(0.0, 5.0 / ROWS, k / ROWS)
        pts = []
        for j, th in enumerate(ang2):
            e = path[k] + nn * (a * math.cos(th)) + bb * (b * math.sin(th))
            # (the loop's own shape carried down the path, turning round)
            pts.append((mids[j] + (path[k] - path[0])).lerp(e, blend) if blend < 1.0 else e)
        rows.append(B.row(pts))
        B.bridge(rows[-2], rows[-1])
        row_y.append(path[k].y)
    # the hoof: horizontal rows, wide at the sole
    tl, nl, bl = fr[-1]
    side = Vector((nl.x, 0.0, nl.z)).normalized()
    front = Vector((bl.x, 0.0, bl.z)).normalized()
    end = path[-1]
    for y, fwd, a, b in HOOF:
        C = Vector((end.x, y, end.z)) + front * fwd
        rows.append(B.row([C + side * (a * math.cos(th)) + front * (b * math.sin(th)) for th in ang2]))
        B.bridge(rows[-2], rows[-1])
        row_y.append(y)
    sole = Vector((end.x, 0.0, end.z)) + front * HOOF[-1][1]
    tip = B.row([sole])[0]
    B.fan(rows[-1], tip)
    row_y.append(0.0)

    hock = at(PROFILE[4][0], PROFILE[4][1])
    fetlock = at(PROFILE[7][0], PROFILE[7][1])
    toe = sole + front * (HOOF[-1][3] * 0.9) + Vector((0.0, 0.008, 0.0))
    points = [hock, fetlock, fetlock, toe]

    # skin: 0 LeftUpLeg, 1 LeftLeg, 2 LeftFoot, 3 LeftToeBase
    joints, weights = [], []
    for v in range(len(B.pos)):
        if v < len(L):
            joints.append((1, 0, 0, 0))
            weights.append((1.0, 0.0, 0.0, 0.0))  # (a seam alias: the body's skin)
            continue
        k = len(row_y) if v == tip else 1 + (v - len(L)) // len(ang2)
        y = row_y[k - 1]
        w_knee = 0.45 * (1.0 - P.smoothstep(0.0, 4.0, k))         # UpLeg near the knee
        w_foot = P.smoothstep(hock.y + 0.03, hock.y - 0.03, y)    # past the hock
        w_toe = P.smoothstep(fetlock.y + 0.02, fetlock.y - 0.02, y)
        wl = (1.0 - w_foot) * (1.0 - w_knee)
        wf = w_foot * (1.0 - w_toe)
        wt = w_foot * w_toe
        joints.append((0, 1, 2, 3))
        weights.append((w_knee * (1.0 - w_foot), wl, wf, wt))
    # one anchor: the knee loop's front and back, the ankle loop's back
    front_k = max(loop, key=lambda i: (g.v[i].z, i))
    back_k = min(loop, key=lambda i: (g.v[i].z, i))
    ankle = min(g.rings["ankle_l"]["loop"], key=lambda i: (g.v[i].z, i))
    anchor = (front_k, back_k, ankle)

    tris = B.triangles()
    B.free()
    P.write_glb(out_dir + "/goat_legs.glb", B.pos, tris, joints=joints, weights=weights, points=points)
    P.write_kpart(out_dir + "/part.kpart", {
        "script": script, "id": "goat_legs", "label": "Goat legs", "kind": "replace", "mirror": True,
        "mesh": "goat_legs.glb", "anchors": [anchor], "rings": [ring], "conflicts": ["shoes02", "shoes03"],
        "joints": ["LeftUpLeg", "LeftLeg", "LeftFoot", "LeftToeBase"], "overrides": ["LeftFoot", "LeftToeBase"],
    })
    return len(B.pos), len(tris)
