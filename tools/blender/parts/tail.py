# SPDX-License-Identifier: GPL-3.0-or-later
"""Tail: replaces the small patch over the sacrum (ring sacrum). The tube
leaves the ring's loop, rounds its section within a few rows, and runs
back and down in a long S, curling up at the tip. Eight bones, Tail1 to
Tail8, hang from Hips as one verlet chain, so it swings; the skin blends
along them. It follows the sacrum's region as one piece (one anchor
triangle round the ring). No parameters."""
import math

from mathutils import Vector

import partlib as P

BONES = 8
ROWS = 56
LENGTH_PTS = [(0.0, 0.0), (-0.025, -0.035), (-0.10, -0.12), (-0.25, -0.24), (-0.40, -0.40),
              (-0.47, -0.58), (-0.43, -0.74), (-0.33, -0.82)]   # (dy, dz) from the ring's centre
RADIUS = (0.032, 0.008)


def build(g, out_dir, script="tail"):
    ring = "sacrum"
    loop = g.loop(ring)
    L = [g.v[i] for i in loop]
    c = P.centroid(L)
    n = P.centroid([g.normals()[i] for i in loop]).normalized()   # out of the back
    ctrl = [c + Vector((0.0, dy, dz)) for dy, dz in LENGTH_PTS]
    ctrl[1] = c + n * 0.035 + Vector((0.0, -0.02, 0.0))
    path, total = P.catmull_rom(ctrl, ROWS + 1)
    fr = P.frames(path, Vector((1.0, 0.0, 0.0)))
    # the loop's angles about its centre, in the first frame (x across, up)
    t0, n0, b0 = fr[0]
    ang = P.loop_angles(L, c, n0, b0)
    ang2 = P.even_angles(ang, 2 * len(ang))
    mids = []
    for i in range(len(L)):
        mids.append(L[i])
        mids.append(0.5 * (L[i] + L[(i + 1) % len(L)]))

    B = P.Builder()
    rows = [B.row(L)]
    arc = []
    for k in range(1, ROWS + 1):
        u = k / ROWS
        t, nn, bb = fr[k]
        r = P.lerp(RADIUS[0], RADIUS[1], u ** 1.25)
        blend = P.smoothstep(0.0, 4.0 / ROWS, u)
        pts = []
        for j, a in enumerate(ang2):
            e = path[k] + (nn * math.cos(a) + bb * math.sin(a)) * r
            # (the loop's own shape carried along the path, turning round)
            pts.append((mids[j] + (path[k] - path[0])).lerp(e, blend) if blend < 1.0 else e)
        rows.append(B.row(pts))
        B.bridge(rows[-2], rows[-1])
        arc.append(u)
    tip = B.row([path[-1] + fr[-1][0] * 0.004])[0]
    B.fan(rows[-1], tip)

    # bones: equal lengths along the path from its third row
    first = 3
    seg = (ROWS - first) / BONES
    ends = [path[first + int(round(seg * i))] for i in range(BONES + 1)]
    points = []
    for i in range(BONES):
        points += [ends[i], ends[i + 1]]
    # the skin: by the row's place along the bones, blended over a joint;
    # the root rows with Hips
    joints, weights = [], []
    for v in range(len(B.pos)):
        if v < len(L):
            joints.append((0, 0, 0, 0))
            weights.append((1.0, 0.0, 0.0, 0.0))  # (a seam alias: the body's skin)
            continue
        k = ROWS if v == tip else 1 + (v - len(L)) // len(ang2)
        x = (k - first) / seg              # in bones
        if x <= 0.0:
            w = P.smoothstep(-first / seg, 0.5, x)
            joints.append((0, 1, 0, 0))
            weights.append((1.0 - w, w, 0.0, 0.0))
            continue
        i = min(BONES - 1, int(x))
        f = x - i
        if f < 0.5 and i > 0:
            w = 0.5 + f                    # blend with the bone before
            joints.append((1 + i, i, 0, 0))
            weights.append((w, 1.0 - w, 0.0, 0.0))
        elif f >= 0.5 and i < BONES - 1:
            w = 1.5 - f
            joints.append((1 + i, 2 + i, 0, 0))
            weights.append((w, 1.0 - w, 0.0, 0.0))
        else:
            joints.append((1 + i, 0, 0, 0))
            weights.append((1.0, 0.0, 0.0, 0.0))
    # one anchor: the loop's top vertex and the two lowest, one each side
    top = max(loop, key=lambda i: (g.v[i].y, i))
    left = min([i for i in loop if g.v[i].x > 1e-4], key=lambda i: (g.v[i].y, i))
    right = g.mirror[left]
    anchor = (top, left, right)

    tris = B.triangles()
    B.free()
    names = ["Tail%d" % (i + 1) for i in range(BONES)]
    P.write_glb(out_dir + "/tail.glb", B.pos, tris, joints=joints, weights=weights, points=points)
    P.write_kpart(out_dir + "/part.kpart", {
        "script": script, "id": "tail", "label": "Tail", "kind": "replace", "mesh": "tail.glb",
        "anchors": [anchor], "rings": [ring], "joints": ["Hips"] + names,
        "bones": [(names[i], "Hips" if i == 0 else names[i - 1], 0) for i in range(BONES)],
    })
    return len(B.pos), len(tris)
