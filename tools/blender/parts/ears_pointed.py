# SPDX-License-Identifier: GPL-3.0-or-later
"""Pointed ears: replaces the left ear (ring ear_l; the bake mirrors it to
the right). At rest the part is the base's own ear: the vertices and quads
past the ring, copied from the guide, so at "point" 0 it is the ear it
replaces, rim, bowl and all, and the seam is the body's own edge. The
parameter "point" draws the upper rim up and back into a point (1: an
elf's), the bowl and the lobe staying where they are. Old .kchar files'
ear_point becomes this part's "point".

No bones and no skin of its own: the ear follows its root as one piece
(an anchor triangle of three loop vertices) with the head's skin, and its
texture is the ear's own."""
from mathutils import Vector

import partlib as P

RING = "ear_l"
REACH = 0.034  # how far the tip moves at "point" 1 (m)


def build(g, out_dir, script="ears_pointed"):
    loop = g.loop(RING)
    far = g.rings[RING]["far"]
    verts = g.far_vertices(RING)   # sorted body vertex numbers: the loop's and the ear's
    at = {v: i for i, v in enumerate(verts)}
    L = [g.v[i] for i in loop]
    c = P.centroid(L)
    n = P.centroid([g.normals()[i] for i in loop]).normalized()   # out of the head
    up = Vector((0.0, 1.0, 0.0))
    U = (up - n * up.dot(n)).normalized()
    back = Vector((0.0, 0.0, -1.0))
    D = (back - n * back.dot(n) - U * back.dot(U)).normalized()

    B = P.Builder()
    row = B.row([g.v[v] for v in verts])
    for f in far:
        B.face([row[at[v]] for v in g.quads[f]])

    # "point": the upper rim drawn up and back, most at the top of the rim
    # and nothing at the root, so the bowl and lobe keep their shape
    seam = set(loop)
    top = max((g.v[v] - c).dot(U) for v in verts)
    out_most = max((g.v[v] - c).dot(n) for v in verts)
    toward = (U * 0.85 + D * 0.5).normalized()
    point = []
    for v in verts:
        if v in seam:
            point.append(Vector((0.0, 0.0, 0.0)))
            continue
        p = g.v[v] - c
        h = p.dot(U) / top
        o = p.dot(n) / out_most
        w = P.smoothstep(0.1, 1.0, h) ** 2.2 * P.smoothstep(0.05, 0.7, o)
        point.append(toward * (REACH * w))

    n3 = len(loop) // 3
    anchor = (loop[0], loop[n3], loop[2 * n3])
    tris = B.triangles()
    pos = B.pos
    B.free()
    P.write_glb(out_dir + "/ears_pointed.glb", pos, tris, targets=[point], target_names=["point"],
                body=g.body_of([RING], pos))
    P.write_kpart(out_dir + "/part.kpart", {
        "script": script, "id": "ears_pointed", "label": "Pointed ears", "kind": "replace", "mirror": True,
        "mesh": "ears_pointed.glb", "anchors": [anchor], "rings": [RING], "params": [("point", 0.0, 1.0, 0.5)],
    })
    return len(pos), len(tris)
