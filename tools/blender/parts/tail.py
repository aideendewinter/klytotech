# SPDX-License-Identifier: GPL-3.0-or-later
"""Tail: replaces the small patch over the sacrum (ring sacrum). The tube
leaves the ring's narrow loop and swells within a centimetre into a
fleshy root about 4.5 cm across (narrower at the top, where the loop is
pointed), tapers over its first quarter, and runs back
and down in a long S, curling up at the tip. Eight bones, Tail1 to
Tail8, hang from Hips as one verlet chain, so it swings; the skin blends
along them. It follows the sacrum's region as one piece (one anchor
triangle round the ring). No parameters."""
import math

from mathutils import Vector

import partlib as P

BONES = 8
ROWS = 60
LENGTH_PTS = [(0.0, 0.0), (-0.004, -0.03), (-0.05, -0.08), (-0.14, -0.15), (-0.28, -0.26), (-0.41, -0.41),
              (-0.47, -0.58), (-0.43, -0.74), (-0.33, -0.82)]   # (dy, dz) from the ring's centre
# the section's half width and half height by distance along the tail (m),
# after the loop's own: a fleshy root about 4.5 cm across within a
# centimetre, tapering over the first quarter
SECTION = [(0.010, 0.022, 0.039), (0.03, 0.023, 0.034), (0.06, 0.021, 0.026), (0.10, 0.018, 0.019), (0.22, 0.012, 0.012),
           (1.0, 0.007, 0.007)]
ROOT = 0.035   # the loop's slit shape is gone this far out


def section(s, table):
    for i in range(1, len(table)):
        if s <= table[i][0]:
            t = P.smoothstep(table[i - 1][0], table[i][0], s)
            return P.lerp(table[i - 1][1], table[i][1], t), P.lerp(table[i - 1][2], table[i][2], t)
    return table[-1][1], table[-1][2]


def build(g, out_dir, script="tail"):
    ring = "sacrum"
    loop = g.loop(ring)
    L = [g.v[i] for i in loop]
    c = P.centroid(L)
    n = P.centroid([g.normals()[i] for i in loop]).normalized()   # out of the back
    ctrl = [c + Vector((0.0, dy, dz)) for dy, dz in LENGTH_PTS]
    ctrl[1] = c + n * 0.02 + Vector((0.0, -0.022, 0.0))   # (leaving down the back, lifting off)
    dense, total = P.catmull_rom(ctrl, 2001)
    # rows closer together at the root, where its shape changes most
    pick = [int(round(2000 * (k / ROWS) ** 1.5)) for k in range(ROWS + 1)]
    path = [dense[i] for i in pick]
    arc = [total * i / 2000 for i in pick]
    fr = P.frames(path, Vector((1.0, 0.0, 0.0)))
    # the doubled loop in the first frame: its points' angles and offsets
    # (across, up, along)
    t0, n0, b0 = fr[0]
    mids = []
    for i in range(len(L)):
        mids.append(L[i])
        mids.append(0.5 * (L[i] + L[(i + 1) % len(L)]))
    phi = P.loop_angles(mids, c, n0, b0)
    # each column's place round the section: its share of the loop's
    # perimeter (a slit's points bunch by angle at its ends)
    per = [0.0]
    for i in range(1, len(mids)):
        per.append(per[-1] + (mids[i] - mids[i - 1]).length)
    whole = per[-1] + (mids[0] - mids[-1]).length
    sign = 1.0 if phi[-1] > phi[0] else -1.0
    even = [phi[0] + sign * 2.0 * math.pi * p / whole for p in per]
    local = [((p - c).dot(n0), (p - c).dot(b0), (p - c).dot(t0)) for p in mids]
    table = [(0.0, max(abs(x) for x, _, _ in local), max(abs(y) for _, y, _ in local))] + SECTION

    B = P.Builder()
    rows = [B.row(L)]
    for k in range(1, ROWS + 1):
        t, nn, bb = fr[k]
        a, h = section(arc[k], table)
        blend = P.smoothstep(0.0, ROOT, arc[k])
        pts = []
        for j in range(len(phi)):
            th = even[j]
            cs, sn = math.cos(th), math.sin(th)
            # (a teardrop at the root: narrow at the top, where the slit is
            # pointed, so the root rises out of the back without a ledge)
            aa = a * (1.0 - 0.55 * max(0.0, sn) ** 2 * (1.0 - P.smoothstep(0.02, 0.07, arc[k])))
            r = 1.0 / math.sqrt((cs / aa) ** 2 + (sn / h) ** 2)
            e = path[k] + (nn * cs + bb * sn) * r + t * (local[j][2] * (1.0 - blend))
            x, y, z = local[j]
            own = path[k] + nn * x + bb * y + t * z   # (the loop's own shape, carried)
            pts.append(own.lerp(e, blend))
        rows.append(B.row(pts))
        B.bridge(rows[-2], rows[-1])
    tip = B.row([path[-1] + fr[-1][0] * 0.004])[0]
    B.fan(rows[-1], tip)
    # bones: equal lengths along the path from 3 cm out
    s0 = 0.03
    seg = (total - s0) / BONES
    ends = [dense[int(round(2000 * (s0 + seg * i) / total))] for i in range(BONES + 1)]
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
        k = ROWS if v == tip else 1 + (v - len(L)) // (2 * len(L))
        x = (arc[k] - s0) / seg              # in bones
        if x <= 0.0:
            w = P.smoothstep(-s0 / seg, 0.5, x)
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
    P.write_glb(out_dir + "/tail.glb", B.pos, tris, joints=joints, weights=weights, points=points,
                body=g.body_of([ring], B.pos))
    P.write_kpart(out_dir + "/part.kpart", {
        "script": script, "id": "tail", "label": "Tail", "kind": "replace", "mesh": "tail.glb",
        "anchors": [anchor], "rings": [ring], "joints": ["Hips"] + names,
        "bones": [(names[i], "Hips" if i == 0 else names[i - 1], 0) for i in range(BONES)],
    })
    return len(B.pos), len(tris)
