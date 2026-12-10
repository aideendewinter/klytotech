# SPDX-License-Identifier: GPL-3.0-or-later
"""Goat legs: replace the left leg below the knee (ring knee_l; the bake
mirrors them to the right) with a digitigrade leg. The first rows past
the seam are the body's own shin (its next edge loops, copied, which stay
on the body: no step at the knee on any body); from there the shin, a
full calf behind it, angles back to a high hock at mid-calf height, a
long slim cannon angles forward from it down to the fetlock, and a short
pastern sets a cloven hoof on its tip, the heel off the ground. The hoof
is drawn in the part's own colour (dark horn; extras.ownFrom), the leg in
the skin. The foot and toe joints move to the fetlock and the hoof (joint
overrides: same names, so clips still play and bend there); the skin
blends from the knee down the leg, foot and toe joints. The leg keeps the
body's length: the hoof's tip stands where the sole is. Below the copied
rows the leg follows the body's shin at first (its nearest faces) and
then, over FADE down the leg, more and more the ankle (a blend triangle
round the ankle's loop), as one piece that keeps its shape on every body:
it carries on from the copied rows without a kink, wherever the body's
shin is fuller or slimmer. Can't be worn with shoes."""
import math

from mathutils import Vector

import partlib as P

COPIED = 3     # the body's own edge loops past the seam
ANKLE_ROW = 12 # the ankle's loop: this many edge loops past the knee's
FADE = 0.12    # from the copied rows to the ankle triangle, over this far down the leg
ROWS = 60
BLEND = 14     # rows from the last copied loop's shape to the leg's section
TILT = 22      # rows over which the sections turn level
# the path's (height, depth from the knee's centre) and the section's half
# width, half depth to the front and to the back (level sections)
PROFILE = [
    (0.370, -0.004, 0.048, 0.044, 0.062),   # (the turn back from the shin, eased)
    (0.350, -0.017, 0.046, 0.037, 0.064),   # the calf at its fullest, high
    (0.325, -0.039, 0.039, 0.031, 0.055),
    (0.295, -0.068, 0.029, 0.025, 0.038),   # the calf thins to the tendon
    (0.272, -0.091, 0.022, 0.021, 0.031),   # the hock: its point at the back
    (0.250, -0.094, 0.019, 0.019, 0.022),
    (0.215, -0.074, 0.0155, 0.017, 0.016),  # the cannon, long and slim
    (0.165, -0.044, 0.0150, 0.0165, 0.0155),
    (0.132, -0.022, 0.0165, 0.018, 0.018),
    (0.112, -0.008, 0.0195, 0.020, 0.025),  # the fetlock
]
# the hoof, in its own frame (pitched forward by PITCH about the toe's
# tip): rows from the coronet down to the sole (height, forward shift,
# half width, half depth front and back, the cleft's depth). The wall
# slopes forward from the coronet, the two toes parted at the front and
# the heels at the back
HOOF = [
    (0.052, 0.000, 0.0215, 0.023, 0.023, 0.00),  # the coronet
    (0.044, 0.007, 0.0245, 0.031, 0.025, 0.14),
    (0.032, 0.015, 0.0275, 0.040, 0.026, 0.28),
    (0.018, 0.022, 0.0300, 0.048, 0.027, 0.40),
    (0.008, 0.025, 0.0310, 0.053, 0.027, 0.47),
    (0.0022, 0.026, 0.0305, 0.053, 0.026, 0.50),  # the wall's rounded lower edge
    (0.0004, 0.026, 0.0275, 0.048, 0.024, 0.50),  # the sole
]
PITCH = math.radians(24)  # the sole's slope: the heel off the ground
TOE_Z = 0.085             # the toe's tip ahead of the knee's centre
HOOF_COLOR = (0.12, 0.10, 0.10)  # dark horn


def section(C, nn, bb, a, bf, bk, phi, cleft=0.0):
    """The section's point at polar angle phi (from nn toward bb): an
    ellipse of half width a along nn and half depth bf to the front (+bb)
    and bk to the back; a cleft notches the front and back."""
    s, c = math.sin(phi), math.cos(phi)
    d = bf if s > 0 else bk
    r = 1.0 / math.sqrt((c / a) ** 2 + (s / d) ** 2)
    if cleft:
        w = math.atan2(s, c)
        r *= 1.0 - cleft * math.exp(-((w - math.pi / 2) / 0.2) ** 2) - 0.45 * cleft * math.exp(-((w + math.pi / 2) / 0.24) ** 2)
    return C + (nn * c + bb * s) * r


def build(g, out_dir, script="goat_legs"):
    ring = "knee_l"
    rows_b = g.rows_past(ring, COPIED)
    loop = rows_b[0]
    c = P.centroid([g.v[i] for i in loop])
    last = [g.v[i] for i in rows_b[-1]]
    c3 = P.centroid(last)
    t3 = (c3 - P.centroid([g.v[i] for i in rows_b[-2]])).normalized()
    splay = (g.joint("LeftFoot")[0].x - g.joint("LeftLeg")[0].x) / (g.joint("LeftLeg")[0].y - g.joint("LeftFoot")[0].y)
    up = Vector((0.0, 1.0, 0.0))

    def at(y, dz):
        # the shin's own line just past the copied rows, turning to the
        # leg's line (straight down to the foot, splayed as the shin is)
        shin = c3 + t3 * ((c3.y - y) / -t3.y)
        leg = Vector((c.x + (c.y - y) * splay, y, c.z))
        return shin.lerp(leg, P.smoothstep(c3.y, c3.y - 0.12, y)) + Vector((0.0, 0.0, dz))

    # the hoof's frame: the toe's tip on the ground ahead of the knee, the
    # hoof pitched forward about it (its rows tilt up toward the heel)
    side = Vector((1.0, 0.0, 0.0))
    front = Vector((0.0, 0.0, 1.0))
    hf = front * math.cos(PITCH) - up * math.sin(PITCH)   # the hoof's front
    hu = up * math.cos(PITCH) + front * math.sin(PITCH)   # and its up
    tip_at = at(0.0, TOE_Z)
    sole_f = HOOF[-1][1] + HOOF[-1][3]
    origin = Vector((tip_at.x, 0.0, tip_at.z)) - hf * sole_f

    def hoof(h, f):
        return origin + hu * h + hf * f

    coronet = hoof(HOOF[0][0], HOOF[0][1])
    fet = at(PROFILE[-1][0], PROFILE[-1][1])
    # the pastern: from the fetlock to just above the coronet
    past = coronet.lerp(fet, 0.35)
    pastern = (past.y, past.z - at(past.y, 0.0).z, HOOF[0][2] * 1.03, HOOF[0][3] * 1.03, HOOF[0][4] * 1.05)

    # the first frame: along the shin past the last copied loop
    t0 = t3
    x_ = Vector((1.0, 0.0, 0.0))
    n0 = (x_ - t0 * x_.dot(t0)).normalized()
    b0 = t0.cross(n0)

    def doubled(r):
        # each edge's midpoint on the loop's curve (four-point rule), not
        # on the chord: no grooves running down the leg from the midpoints
        out, n = [], len(r)
        for i in range(n):
            out.append(r[i])
            out.append((r[i] + r[(i + 1) % n]) * (9.0 / 16.0) - (r[i - 1] + r[(i + 2) % n]) * (1.0 / 16.0))
        return out

    mids = doubled(last)
    # each column's own run down the shin past the last copied loop (its
    # change from the loop before, less the centre's, a metre down), so the
    # rows below carry on with the shin's slope: no crease at the join
    before = doubled([g.v[i] for i in rows_b[-2]])
    c2 = P.centroid([g.v[i] for i in rows_b[-2]])
    step = (c3 - c2).length
    slope = [((m - b) - (c3 - c2)) / step for m, b in zip(mids, before)]
    # the doubled last copied loop in the first frame: its points' angles
    # and their offsets (across, front, along); the section keeps each
    # point's angle, so rows can't fold, then evens them out lower down
    phi = P.loop_angles(mids, c3, n0, b0)
    even = P.even_angles(phi, len(phi))
    local = [((p - c3).dot(n0), (p - c3).dot(b0), (p - c3).dot(t0)) for p in mids]
    a0 = max(abs(x) for x, _, _ in local)
    f0 = max(y for _, y, _ in local)
    k0 = max(-y for _, y, _ in local)
    prof = [(c3.y, 0.0, a0, f0, k0)] + [q for q in PROFILE if q[0] < c3.y - 0.01] + [pastern]

    def size(y, ks=(2, 3, 4)):
        # a cubic through the profile (Catmull-Rom tangents), so the
        # outline has no flat spots or kinks at the profile's heights
        ys = [q[0] for q in prof]
        for i in range(1, len(prof)):
            if y >= ys[i]:
                h = ys[i - 1] - ys[i]
                t = (ys[i - 1] - y) / h
                out = []
                for k in ks:
                    v0, v1 = prof[i - 1][k], prof[i][k]
                    m0 = (prof[i][k] - prof[i - 2][k]) / (ys[i - 2] - ys[i]) * h if i >= 2 else 0.0
                    m1 = (prof[i + 1][k] - prof[i - 1][k]) / (ys[i - 1] - ys[i + 1]) * h if i + 1 < len(prof) else 0.0
                    t2, t3 = t * t, t * t * t
                    out.append((2 * t3 - 3 * t2 + 1) * v0 + (t3 - 2 * t2 + t) * m0 + (-2 * t3 + 3 * t2) * v1 + (t3 - t2) * m1)
                return tuple(out)
        return tuple(prof[-1][k] for k in ks)

    # the path: from the last copied loop's centre along the shin, its
    # depth by the profile, evenly spaced (so it leaves the shin smoothly)
    dense = []
    for i in range(401):
        y = c3.y + (prof[-1][0] - c3.y) * i / 400
        dense.append(at(y, size(y, (1,))[0]))
    path, _ = P.catmull_rom(dense, ROWS + 1)

    B = P.Builder()
    rows = [B.row([g.v[i] for i in r]) for r in rows_b]
    for k in range(COPIED):
        B.bridge(rows[k], rows[k + 1])
    row_y = [g.v[r[0]].y for r in rows_b[1:]]
    ang = phi
    down = Vector((0.0, -1.0, 0.0))
    for k in range(1, ROWS + 1):
        a, bf, bk = size(path[k].y)
        blend = P.smoothstep(0.0, float(BLEND), float(k))
        ev = P.smoothstep(0.45 * ROWS, 0.85 * ROWS, float(k))
        tilt = P.smoothstep(0.0, float(TILT), float(k))
        # the sections turn from the copied loop's plane to level: level
        # sections can't fold where the leg bends back to the hock; down
        # the pastern they pitch as the hoof does
        t = t0.lerp(down, tilt).normalized()
        nn = (x_ - t * x_.dot(t)).normalized()
        bb = t.cross(nn)
        pitch = PITCH * P.smoothstep(fet.y, past.y, path[k].y)
        bb = bb * math.cos(pitch) - up * math.sin(pitch)
        ang = [P.lerp(phi[j], even[j], ev) for j in range(len(phi))]
        pts = []
        for j, th in enumerate(ang):
            x, y, z = local[j]
            # (the copied loop's tilt, straightened over a few centimetres)
            e = section(path[k], nn, bb, a, bf, bk, th) + t * (z * (1.0 - tilt))
            # the copied loop's shape, carried, with its columns' slope
            own = path[k] + nn * x + bb * y + t * z + slope[j] * ((path[k] - path[0]).length * (1.0 - blend))
            pts.append(own.lerp(e, blend))
        rows.append(B.row(pts))
        B.bridge(rows[-2], rows[-1])
        row_y.append(path[k].y)
    # the hoof: rows level in its own frame, cleft at the front and back
    hoof_first = len(B.pos)
    for h, fwd, a, bf, bk, cleft in HOOF:
        rows.append(B.row([section(hoof(h, fwd), side, hf, a, bf, bk, th, cleft) for th in ang]))
        B.bridge(rows[-2], rows[-1])
        row_y.append(hoof(h, fwd).y)
    sole = hoof(0.0, HOOF[-1][1] + 0.2 * (HOOF[-1][3] - HOOF[-1][4]))
    tip = B.row([sole])[0]
    B.fan(rows[-1], tip)
    row_y.append(sole.y)

    # the bones: the foot from the fetlock to the coronet, the toe from
    # there to the toe's tip
    toe = Vector((tip_at.x, 0.0, tip_at.z)) + up * 0.004
    points = [fet, coronet, coronet, toe]

    # skin: 0 LeftUpLeg, 1 LeftLeg, 2 LeftFoot, 3 LeftToeBase
    n_loop = len(loop)
    joints, weights = [], []
    for v in range(len(B.pos)):
        if v < n_loop:
            joints.append((1, 0, 0, 0))
            weights.append((1.0, 0.0, 0.0, 0.0))  # (a seam alias: the body's skin)
            continue
        if v < n_loop * (COPIED + 1):
            k = (v - n_loop) // n_loop + 1
        elif v == tip:
            k = len(row_y)
        else:
            k = COPIED + 1 + (v - n_loop * (COPIED + 1)) // len(ang)
        y = row_y[k - 1]
        w_knee = 0.4 * (1.0 - P.smoothstep(0.0, 5.0, k))
        w_foot = P.smoothstep(fet.y + 0.02, fet.y - 0.012, y)
        w_toe = 1.0 if v >= hoof_first else P.smoothstep(past.y + 0.008, past.y - 0.004, y)
        joints.append((0, 1, 2, 3))
        weights.append((w_knee * (1.0 - w_foot), (1.0 - w_foot) * (1.0 - w_knee), w_foot * (1.0 - w_toe), w_foot * w_toe))

    # the blend: from the end of the copied rows (their distance from the
    # seam down the shin) toward a triangle round the ankle's loop, three
    # of its vertices a third of the way round from each other
    d3 = sum(sum((g.v[a] - g.v[b]).length for a, b in zip(rows_b[k], rows_b[k - 1])) / len(rows_b[k])
             for k in range(1, len(rows_b)))
    ankle = g.rows_past(ring, ANKLE_ROW)[-1]
    d3 = round(d3, 3)   # (to the millimetre)
    blend = (ankle[0], ankle[len(ankle) // 3], ankle[2 * len(ankle) // 3], d3, round(d3 + FADE, 3))

    # the hoof's triangles last: from there on in the part's own colour
    tris = B.triangles()
    leg = [t for t in tris if min(t) < hoof_first]
    horn = [t for t in tris if min(t) >= hoof_first]
    tris = leg + horn
    pos = B.pos
    B.free()
    P.write_glb(out_dir + "/goat_legs.glb", pos, tris, joints=joints, weights=weights, points=points,
                body=g.body_of([ring], pos, far=True), own_from=len(leg))
    P.write_kpart(out_dir + "/part.kpart", {
        "script": script, "id": "goat_legs", "label": "Goat legs", "kind": "replace", "mirror": True,
        "mesh": "goat_legs.glb", "follow": True, "blend": blend, "rings": [ring],
        "conflicts": ["shoes02", "shoes03", "garment_shoes"], "joints": ["LeftUpLeg", "LeftLeg", "LeftFoot", "LeftToeBase"],
        "overrides": ["LeftFoot", "LeftToeBase"], "color": HOOF_COLOR,
    })
    print("goat_legs: a0 f0 k0 %.3f %.3f %.3f" % (a0, f0, k0))
    print("goat_legs: c3 %.3f, hock %.3f, fetlock %.3f, coronet %.3f %.3f, heel %.3f" %
          (c3.y, min(PROFILE, key=lambda q: q[1])[0], fet.y, coronet.y, coronet.z, hoof(HOOF[-1][0], HOOF[-1][1] - HOOF[-1][4]).y))
    return len(pos), len(tris)
