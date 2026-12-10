# SPDX-License-Identifier: GPL-3.0-or-later
"""Tail: replaces the patch over the sacrum (ring sacrum, about 5 cm
across, on the flat skin just above the cleft, which it leaves alone).
First a skirt over the patch's own surface takes the loop's corners in to
a rounded footprint; from there the root rises out of the back (a cubic
per column, leaving along the skin and meeting the tube along its own
direction) into a fleshy tube about 3.5 cm across, which stands out from
the back, tapers over its first quarter and runs back and down in a long
S, curling up at the tip. Eight bones, Tail1 to Tail8, hang from Hips as
one verlet chain, so it swings; the skin blends along them. Up to HOLD
from the seam the part follows the body's own faces, and by FADE it
comes to move as one piece with the sacrum's region (a blend triangle
round the ring), so it keeps its shape on every body without a ledge at
the seam. No parameters."""
import math

from mathutils import Vector, geometry

import partlib as P

BONES = 8
ROWS = 60
LENGTH_PTS = [(0.0, 0.0), (-0.004, -0.03), (-0.012, -0.08), (-0.08, -0.17), (-0.24, -0.28), (-0.38, -0.43),
              (-0.46, -0.60), (-0.43, -0.76), (-0.33, -0.84)]   # (dy, dz) from the ring's centre
# the section's half width and half height by distance along the tail (m),
# from where the root has rounded out of the back: about 3.2 cm across,
# tapering over the first quarter
SECTION = [(0.035, 0.016, 0.016), (0.06, 0.015, 0.015), (0.10, 0.0145, 0.0145), (0.22, 0.011, 0.011), (1.0, 0.007, 0.007)]
ROOT = 0.035   # the root's rounding from the seam into the tube reaches this far out
LIFT = math.radians(20.0)  # the root's surface at the footprint: this far off the body's
REACH = 0.3  # how far the root's rounding runs in along the body before it rises (of its span)
SHRINK = 0.7   # the root's section past its rounding: the loop's shape, this much smaller
SOFTEN = 12     # ... its corners rounded first
MORPH = 0.03   # ... becoming the section's ellipse by this far along
SKIRT = 3      # rows over the patch's own surface first, from the seam in to ...
FOOT = 0.7     # ... an ellipse this much of the loop's size, where the root rises (no corners)
HOLD = 0.015   # the skirt and the root's foot stay on the body's faces this far out, and
FADE = 0.035    # the root follows the body's faces at the seam, the sacrum's triangle this far out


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
    ctrl[1] = c + n * 0.04 + Vector((0.0, -0.003, 0.0))   # (standing out of the back, then turning down)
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
    # (counted from the loop's top midline vertex, so the columns stay
    # mirror images of each other: no twist at the root)
    jm = 2 * max(range(len(L)), key=lambda i: (abs(L[i].x) < 1e-6, L[i].y))
    even = [phi[jm] + sign * 2.0 * math.pi * (p - per[jm]) / whole for p in per]
    local = [((p - c).dot(n0), (p - c).dot(b0), (p - c).dot(t0)) for p in mids]
    table = [(0.0, max(abs(x) for x, _, _ in local), max(abs(y) for _, y, _ in local))] + SECTION

    # the loop's shape in the frame, its corners rounded (smoothed round
    # the loop, SOFTEN rounds)
    soft = [(x, y) for x, y, _ in local]
    for _ in range(SOFTEN):
        nq = len(soft)
        soft = [(0.5 * soft[i][0] + 0.25 * (soft[i - 1][0] + soft[(i + 1) % nq][0]),
                 0.5 * soft[i][1] + 0.25 * (soft[i - 1][1] + soft[(i + 1) % nq][1])) for i in range(nq)]

    def tube(k, j):
        """Column j's point of the tube's section at row k: the loop's own
        shape, a little smaller, becoming the section's ellipse by MORPH
        along (so the root's flat top and narrow foot round off slowly)."""
        t, nn, bb = fr[k]
        a, h = section(arc[k], table)
        cs, sn = math.cos(even[j]), math.sin(even[j])
        r = 1.0 / math.sqrt((cs / a) ** 2 + (sn / h) ** 2)
        x, y = soft[j]
        own = path[k] + (nn * x + bb * y) * SHRINK
        return own.lerp(path[k] + (nn * cs + bb * sn) * r, P.smoothstep(0.0, MORPH, arc[k]))

    # the root's footprint: an ellipse inside the loop (FOOT of its size,
    # in the loop's plane, each column on its ray from the centre), on the
    # patch's own surface; the SKIRT rows run there from the seam over that
    # surface (so the loop's corners stay flat skin)
    far = [g.quads[f] for f in g.rings[ring]["far"]]
    # (split as the body draws them, along the first corner's diagonal)
    tris = [(g.v[q[0]], g.v[q[1]], g.v[q[2]]) for q in far] + [(g.v[q[0]], g.v[q[2]], g.v[q[3]]) for q in far]

    def on_patch(p):
        for t in tris:
            hit = geometry.intersect_ray_tri(t[0], t[1], t[2], -n, p + n * 0.05, False)
            if hit is not None:
                return hit
        return p
    ex = Vector((1.0, 0.0, 0.0))
    ey = n.cross(ex).normalized()
    hx = max(abs((p - c).dot(ex)) for p in mids)
    hy = max(abs((p - c).dot(ey)) for p in mids)
    foot = []
    for p in mids:
        x, y = (p - c).dot(ex), (p - c).dot(ey)
        r = 1.0 / math.sqrt((x / (FOOT * hx)) ** 2 + (y / (FOOT * hy)) ** 2)
        foot.append(on_patch(c + (ex * x + ey * y) * r))
    skirt = [[on_patch(mids[j].lerp(foot[j], P.smoothstep(0.0, 1.0, (k + 1) / SKIRT))) for j in range(len(mids))]
             for k in range(SKIRT)]

    # beyond ROOT the tube; up to it, per column a cubic from the footprint to
    # the tube's row there. It leaves the footprint turned in over the
    # patch, LIFT off its surface, so the root rounds into the back all
    # round (no crease at its edge), and meets the tube along its own
    # direction.
    m = next(k for k in range(1, ROWS + 1) if arc[k] >= ROOT)
    grid = [[tube(k, j) for j in range(len(mids))] for k in range(1, ROWS + 1)]
    for j in range(len(mids)):
        a0, e0 = foot[j], grid[m - 1][j]
        nj = n
        inward = c - a0
        inward = (inward - nj * inward.dot(nj)).normalized()
        ta = (inward * math.cos(LIFT) + nj * math.sin(LIFT)) * ((e0 - a0).length * REACH)
        te = (grid[m][j] - grid[m - 2][j]) * (arc[m] / (arc[m + 1] - arc[m - 1]))
        for k in range(1, m):
            u = arc[k] / arc[m]
            h00, h10, h01, h11 = 2 * u ** 3 - 3 * u * u + 1, u ** 3 - 2 * u * u + u, -2 * u ** 3 + 3 * u * u, u ** 3 - u * u
            grid[k - 1][j] = a0 * h00 + ta * h10 + e0 * h01 + te * h11
    B = P.Builder()
    rows = [B.row(L)]
    for pts in skirt + grid:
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
        k = ROWS if v == tip else max(1, 1 + (v - len(L)) // (2 * len(L)) - SKIRT)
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
    # the blend triangle: the loop's top vertex and the two lowest, one each side
    top = max(loop, key=lambda i: (g.v[i].y, i))
    left = min([i for i in loop if g.v[i].x > 1e-4], key=lambda i: (g.v[i].y, i))
    right = g.mirror[left]
    anchor = (top, left, right)

    tris = B.triangles()
    B.free()
    # the body's texture is split down the back's midline (its UV seam):
    # the columns through the loop's midline vertices, and the tip, are
    # copied, the copy taking the triangles on the -x side, so the compiler
    # gives each side the body's UVs there (the bake welds the copies)
    pos = list(B.pos)
    mid = set()
    for r in rows:
        for j, i in enumerate(r):
            if abs(L[j * len(L) // len(r)].x) < 1e-6 and (len(r) == len(L) or j % 2 == 0):
                mid.add(i)
    mid.add(tip)
    copy = {}
    out = []
    for t in tris:
        cx = sum(pos[i].x for i in t) / 3.0
        nt = []
        for i in t:
            if i in mid and cx < pos[i].x:
                if i not in copy:
                    copy[i] = len(pos)
                    pos.append(pos[i].copy())
                    joints.append(joints[i])
                    weights.append(weights[i])
                i = copy[i]
            nt.append(i)
        out.append(tuple(nt))
    tris = out
    names = ["Tail%d" % (i + 1) for i in range(BONES)]
    P.write_glb(out_dir + "/tail.glb", pos, tris, joints=joints, weights=weights, points=points,
                body=g.body_of([ring], pos))
    P.write_kpart(out_dir + "/part.kpart", {
        "script": script, "id": "tail", "label": "Tail", "kind": "replace", "mesh": "tail.glb",
        "blend": anchor + (HOLD, FADE), "rings": [ring], "joints": ["Hips"] + names,
        "bones": [(names[i], "Hips" if i == 0 else names[i - 1], 0) for i in range(BONES)],
    })
    return len(pos), len(tris)
