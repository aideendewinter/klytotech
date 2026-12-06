# SPDX-License-Identifier: GPL-3.0-or-later
"""Pointed ears: replaces the left ear (ring ear_l; the bake mirrors it to
the right). The ear grows from the ring's loop as a tube that flattens
into a thin rounded plate leaning back from the head; parameter "point"
draws its upper back edge out into a point (0: a rounded ear, 1: an elf's).
Old .kchar files' ear_point becomes this part's "point".

No bones and no skin of its own: every vertex follows the head triangle it
is bound to, the texture the ear's own skin."""
import math

from mathutils import Vector

import partlib as P

RING = "ear_l"
ROWS = 12        # rows of the plate after the root row
LENGTH = 0.030   # how far the plate reaches back from the loop (m)
HEIGHT = 0.031   # its half height
THICK = (0.0045, 0.0026)  # its half thickness at the root and the rim


def shape(g):
    loop = g.loop(RING)
    L = [g.v[i] for i in loop]
    c = P.centroid(L)
    n = P.centroid([g.normals()[i] for i in loop]).normalized()  # out of the head
    up = Vector((0.0, 1.0, 0.0))
    U = (up - n * up.dot(n)).normalized()
    W = U.cross(n).normalized()           # in the loop's plane, to the front
    if W.z < 0:
        W = -W
    back = Vector((0.0, 0.0, -1.0))
    D = back * 0.8 + n * 0.62             # the plate leans back from the head
    D = (D - U * D.dot(U)).normalized()
    Np = D.cross(U).normalized()          # the plate's outer face
    if Np.dot(n) < 0:
        Np = -Np
    ang = P.loop_angles(L, c, W, U)
    root_h = max(abs((p - c).dot(U)) for p in L)
    return loop, L, c, n, U, D, Np, ang, root_h


def build(g, out_dir, script="ears_pointed"):
    loop, L, c, n, U, D, Np, ang, root_h = shape(g)
    B = P.Builder()
    rows = [B.row(L)]
    ang2 = P.doubled(ang)
    mids = []
    for i in range(len(L)):
        mids.append(L[i])
        mids.append(0.5 * (L[i] + L[(i + 1) % len(L)]))

    def centre(s):
        return c + n * 0.0025 * min(1.0, s / 0.004) + D * s + U * 0.004 * (s / LENGTH)

    def half_h(s):
        sm = 0.4 * LENGTH
        if s <= sm:
            return P.lerp(root_h, HEIGHT, P.smoothstep(0.0, sm, s))
        x = (s - sm) / (LENGTH - sm)
        return HEIGHT * math.sqrt(max(0.0, 1.0 - x * x))

    def ring(s, blend):
        h, t = half_h(s), P.lerp(THICK[0], THICK[1], s / LENGTH)
        C = centre(s)
        pts = []
        # a shallow cup: the rim (top, bottom and the far end) turned out
        cup = 0.0045 * P.smoothstep(0.0, LENGTH, s)
        for k, a in enumerate(ang2):
            rim = max(math.sin(a) ** 2, P.smoothstep(0.6 * LENGTH, LENGTH, s))
            e = C + U * (h * math.sin(a)) + Np * (t * math.cos(a) + cup * rim)
            root = mids[k] + n * 0.0025
            pts.append(root.lerp(e, blend))
        return pts

    # the root row, half way to the plate's section, then the plate
    rows.append(B.row(ring(0.0015, 0.45)))
    B.bridge(rows[0], rows[1])
    for k in range(1, ROWS + 1):
        s = 0.003 + (LENGTH * 0.985 - 0.003) * (k - 1) / (ROWS - 1)
        rows.append(B.row(ring(s, 1.0)))
        B.bridge(rows[-2], rows[-1])
    tip = B.row([centre(LENGTH) + D * 0.0008])[0]
    B.fan(rows[-1], tip)

    # "point": the upper back edge drawn up and back into a point
    pos0 = B.pos
    seam = set(rows[0])
    toward = (U * 0.8 + D * 0.6).normalized()
    point = []
    for i, p in enumerate(pos0):
        if i in seam:
            point.append(Vector((0.0, 0.0, 0.0)))
            continue
        y = (p - c).dot(U) / HEIGHT
        s = (p - c).dot(D) / LENGTH
        w = P.smoothstep(-0.1, 1.0, y) ** 1.6 * P.smoothstep(0.15, 1.0, s)
        point.append(toward * (0.034 * w))

    # the ear follows its root as one piece: bound to a triangle of three
    # of the loop's vertices
    n3 = len(loop) // 3
    anchor = (loop[0], loop[n3], loop[2 * n3])

    tris = B.triangles()
    B.free()
    P.write_glb(out_dir + "/ears_pointed.glb", pos0, tris, targets=[point], target_names=["point"])
    P.write_kpart(out_dir + "/part.kpart", {
        "script": script, "id": "ears_pointed", "label": "Pointed ears", "kind": "replace", "mirror": True,
        "mesh": "ears_pointed.glb", "anchors": [anchor], "rings": [RING], "params": [("point", 0.0, 1.0, 0.5)],
    })
    return len(pos0), len(tris)
