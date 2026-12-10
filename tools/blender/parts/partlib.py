# SPDX-License-Identifier: GPL-3.0-or-later
"""What the part scripts share: the guide klyto-charbase writes
(--emit-part-guide: the template body, its rings and rest joints), the
geometry they build with bmesh, and the writers of the part source format
(docs/character-formats.md, "Parts"): part.kpart (KDL) and the glb it
names.

Coordinates are the base's: metres, +Y up, +Z front, the body's left at +X.
A part's seam vertices are the guide's ring vertices, copied bit for bit
(klyto-charbase aliases a vertex to the ring vertex it equals exactly);
nothing here moves them.
"""
import json
import math
import struct

import bmesh
import bpy
from mathutils import Vector


# ---- the guide ----

class Guide:
    def __init__(self, path):
        with open(path, "r", encoding="utf-8") as f:
            d = json.load(f)
        self.hash = d["hash"]
        v = d["v"]
        self.v = [Vector((v[3 * i], v[3 * i + 1], v[3 * i + 2])) for i in range(d["nv"])]
        q = d["quads"]
        self.quads = [tuple(q[4 * i:4 * i + 4]) for i in range(len(q) // 4)]
        self.mirror = d["mirror"]
        self.rings = d["rings"]
        self.joints = {k: (Vector(j["head"]), Vector(j["tail"])) for k, j in d["joints"].items()}
        self._normals = None

    def joint(self, name):
        return self.joints[name]

    def loop(self, ring):
        """The ring's loop, ordered as its far faces run it: a part's
        triangle on the edge loop[i] -> loop[i + 1] runs it the same way."""
        r = self.rings[ring]
        loop, far = list(r["loop"]), r["far"]
        a, b = loop[0], loop[1]
        for f in far:
            q = self.quads[f]
            for k in range(4):
                if q[k] == a and q[(k + 1) % 4] == b:
                    return loop
                if q[k] == b and q[(k + 1) % 4] == a:
                    return [loop[0]] + loop[:0:-1]
        raise ValueError("ring %s: no far face on its first edge" % ring)

    def rows_past(self, ring, count):
        """The ring's loop and the next count edge loops on its far side,
        straight across the far quads, each ordered like the loop: the
        body's own surface past the seam, which a part continues."""
        far = set(self.rings[ring]["far"])
        by_edge = {}
        for f in far:
            q = self.quads[f]
            for k in range(4):
                by_edge[(q[k], q[(k + 1) % 4])] = q
        rows = [self.loop(ring)]
        for _ in range(count):
            r, nxt = rows[-1], []
            for i in range(len(r)):
                q = by_edge.get((r[i], r[(i + 1) % len(r)]))
                if q is None:
                    raise ValueError("ring %s: no far quad past row %d" % (ring, len(rows) - 1))
                k = q.index(r[i])
                nxt.append(q[(k + 3) % 4])
            if len(set(nxt)) != len(nxt):
                raise ValueError("ring %s: row %d past it isn't a loop" % (ring, len(rows)))
            rows.append(nxt)
        return rows

    def far_vertices(self, ring):
        s = set()
        for f in self.rings[ring]["far"]:
            s.update(self.quads[f])
        return sorted(s)

    def body_of(self, rings, positions, far=False):
        """Per position the body vertex it is (index + 1, as the glb's
        _BODY attribute), or 0: a vertex of the rings' loops (with far, of
        their far faces too: a part that follows them) exactly there (as
        float32). The compiler matches the
        seam and the followed vertices by these, so a base moved or scaled
        as a whole needs no new source."""
        def key(p):
            return struct.pack("<3f", p[0], p[1], p[2])
        at = {}
        for ring in rings:
            for i in list(self.rings[ring]["loop"]) + (self.far_vertices(ring) if far else []):
                at.setdefault(key(self.v[i]), i)
        return [at[key(p)] + 1 if key(p) in at else 0 for p in positions]

    def normals(self):
        """Vertex normals: the quads' (area-weighted) normals summed."""
        if self._normals is None:
            n = [Vector((0.0, 0.0, 0.0)) for _ in self.v]
            for q in self.quads:
                p = [self.v[i] for i in q]
                fn = (p[2] - p[0]).cross(p[3] - p[1])
                for i in q:
                    n[i] += fn
            self._normals = [x.normalized() if x.length > 0 else Vector((0.0, 1.0, 0.0)) for x in n]
        return self._normals


def centroid(points):
    c = Vector((0.0, 0.0, 0.0))
    for p in points:
        c += p
    return c / len(points)


def smoothstep(a, b, x):
    t = min(1.0, max(0.0, (x - a) / (b - a)))
    return t * t * (3.0 - 2.0 * t)


def lerp(a, b, t):
    return a + (b - a) * t


# ---- paths and frames ----

def catmull_rom(points, samples):
    """A centripetal-free (uniform) Catmull-Rom curve through points,
    resampled to `samples` points evenly spaced by arc length."""
    pts = [points[0] + (points[0] - points[1])] + list(points) + [points[-1] + (points[-1] - points[-2])]
    dense = []
    for i in range(1, len(pts) - 2):
        p0, p1, p2, p3 = pts[i - 1], pts[i], pts[i + 1], pts[i + 2]
        for k in range(32):
            t = k / 32.0
            t2, t3 = t * t, t * t * t
            dense.append(0.5 * ((2.0 * p1) + (-p0 + p2) * t + (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t2 + (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * t3))
    dense.append(points[-1].copy())
    acc = [0.0]
    for i in range(1, len(dense)):
        acc.append(acc[-1] + (dense[i] - dense[i - 1]).length)
    total, out, j = acc[-1], [], 0
    for k in range(samples):
        s = total * k / (samples - 1)
        while j < len(dense) - 2 and acc[j + 1] < s:
            j += 1
        seg = acc[j + 1] - acc[j]
        t = 0.0 if seg <= 0 else (s - acc[j]) / seg
        out.append(dense[j].lerp(dense[j + 1], min(1.0, max(0.0, t))))
    return out, total


def frames(path, n0):
    """Parallel-transport frames along path: (tangent, normal, binormal)
    per point, the first normal n0 made perpendicular."""
    out = []
    n = None
    for i in range(len(path)):
        a, b = path[max(0, i - 1)], path[min(len(path) - 1, i + 1)]
        t = (b - a).normalized()
        if n is None:
            n = (n0 - t * n0.dot(t)).normalized()
        else:
            n = (n - t * n.dot(t)).normalized()
        out.append((t, n.copy(), t.cross(n)))
    return out


def loop_angles(points, c, ax, ay):
    """The angle of each loop point about c in the plane (ax, ay),
    unwrapped so it runs on monotonically in the loop's order."""
    out = []
    for p in points:
        d = p - c
        a = math.atan2(d.dot(ay), d.dot(ax))
        if out:
            while a - out[-1] > math.pi:
                a -= 2.0 * math.pi
            while a - out[-1] < -math.pi:
                a += 2.0 * math.pi
        out.append(a)
    return out


def doubled(angles):
    """Each angle and the one halfway to the next (round the loop)."""
    n, out = len(angles), []
    wrap = angles[0] + (2.0 * math.pi if angles[-1] > angles[0] else -2.0 * math.pi)
    for i in range(n):
        nxt = angles[i + 1] if i + 1 < n else wrap
        out.append(angles[i])
        out.append(0.5 * (angles[i] + nxt))
    return out


def even_angles(angles, count):
    """count angles evenly round the circle from the loop's first, turning
    the way the loop does: a round section whose vertices don't bunch
    where a long loop's do."""
    sign = 1.0 if angles[-1] > angles[0] else -1.0
    return [angles[0] + sign * 2.0 * math.pi * j / count for j in range(count)]


# ---- building with bmesh ----

class Builder:
    """The part's mesh in a bmesh: rows of vertices bridged in order (each
    row as long as the one before or twice as long), a row closed by a
    fan. Rows run the way the seam's far faces do, so every face winds
    the same way and the first row's faces replace the far faces'."""

    def __init__(self):
        self.bm = bmesh.new()
        self.pos = []      # per vertex, its position at the parameters' rest
        self.verts = []

    def row(self, points):
        r = []
        for p in points:
            v = self.bm.verts.new(p)
            self.verts.append(v)
            self.pos.append(p.copy())
            r.append(len(self.verts) - 1)
        return r

    def face(self, idx):
        """A face of the given vertices, in order."""
        self.bm.faces.new([self.verts[i] for i in idx])

    def bridge(self, a, b):
        n, f = len(a), self.bm.faces
        V = self.verts
        if len(b) == n:
            for i in range(n):
                j = (i + 1) % n
                f.new((V[a[i]], V[a[j]], V[b[j]], V[b[i]]))
        elif len(b) == 2 * n:
            for i in range(n):
                j = (i + 1) % n
                m, k, l = b[2 * i + 1], b[2 * i], b[(2 * i + 2) % (2 * n)]
                f.new((V[a[i]], V[a[j]], V[m]))
                f.new((V[a[i]], V[m], V[k]))
                f.new((V[a[j]], V[l], V[m]))
        else:
            raise ValueError("rows of %d and %d vertices" % (n, len(b)))

    def fan(self, a, tip):
        n, V = len(a), self.verts
        for i in range(n):
            self.bm.faces.new((V[a[i]], V[a[(i + 1) % n]], V[tip]))

    def fan_back(self, a, centre):
        """A row closed by a fan wound the other way: a cap at a tube's
        start, its rows running away from it."""
        n, V = len(a), self.verts
        for i in range(n):
            self.bm.faces.new((V[a[(i + 1) % n]], V[a[i]], V[centre]))

    def triangles(self):
        """Triangulated (fixed diagonals): the vertex indices per triangle."""
        bmesh.ops.triangulate(self.bm, faces=self.bm.faces[:], quad_method="FIXED", ngon_method="EAR_CLIP")
        self.bm.verts.index_update()
        tris = []
        for face in self.bm.faces:
            tris.append(tuple(v.index for v in face.verts))
        return tris

    def positions(self):
        self.bm.verts.index_update()
        out = [None] * len(self.bm.verts)
        for v in self.bm.verts:
            out[v.index] = Vector(v.co)
        return out

    def free(self):
        self.bm.free()


# ---- the source format ----

def _short(x):
    """The shortest decimal that is float32 x again (glTF's min and max)."""
    for digits in range(6, 10):
        y = float("%.*g" % (digits, x))
        if struct.pack("<f", y) == struct.pack("<f", x):
            return y
    return x


def _pad4(b, fill=b"\0"):
    return b + fill * ((4 - len(b) % 4) % 4)


def write_glb(path, positions, tris, uvs=None, joints=None, weights=None, targets=None, target_names=None, points=None,
              body=None, fit=None, own_from=None):
    """A glTF 2.0 binary with the mesh "part" (triangles: POSITION,
    TEXCOORD_0, JOINTS_0, WEIGHTS_0, _BODY (Guide.body_of), and the morph targets named in
    extras.targetNames), with points, the mesh "bones" (a points
    primitive), and with fit (body vertex indices), the mesh "fit": those
    vertices' guide positions and _BODY, which the compiler fits the part
    by when no part vertex is a body vertex (an addon). With own_from (a
    triangle index), extras.ownFrom: the triangles from there on are drawn
    in the part's own colour. Deterministic: same input, same bytes."""
    blob = bytearray()
    views, accessors = [], []

    def add(data, comp, ctype, count, typ, minmax=None):
        while len(blob) % 4:
            blob.append(0)
        views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(data)})
        blob.extend(data)
        a = {"bufferView": len(views) - 1, "componentType": ctype, "count": count, "type": typ}
        if minmax:
            a["min"], a["max"] = minmax
        accessors.append(a)
        return len(accessors) - 1

    def vec3(ps):
        data = b"".join(struct.pack("<3f", p[0], p[1], p[2]) for p in ps)
        f32 = [struct.unpack("<3f", struct.pack("<3f", p[0], p[1], p[2])) for p in ps]
        mm = ([_short(min(p[k] for p in f32)) for k in range(3)], [_short(max(p[k] for p in f32)) for k in range(3)])
        return add(data, 3, 5126, len(ps), "VEC3", mm)

    attrs = {"POSITION": vec3(positions)}
    if uvs:
        attrs["TEXCOORD_0"] = add(b"".join(struct.pack("<2f", u[0], u[1]) for u in uvs), 2, 5126, len(uvs), "VEC2")
    if joints:
        attrs["JOINTS_0"] = add(b"".join(struct.pack("<4H", *j) for j in joints), 4, 5123, len(joints), "VEC4")
        attrs["WEIGHTS_0"] = add(b"".join(struct.pack("<4f", *w) for w in weights), 4, 5126, len(weights), "VEC4")
    if body:
        attrs["_BODY"] = add(b"".join(struct.pack("<I", k) for k in body), 1, 5125, len(body), "SCALAR")
    idx = add(b"".join(struct.pack("<3I", *t) for t in tris), 1, 5125, 3 * len(tris), "SCALAR")
    prim = {"attributes": attrs, "indices": idx, "mode": 4}
    mesh = {"name": "part", "primitives": [prim]}
    if targets:
        prim["targets"] = [{"POSITION": vec3(t)} for t in targets]
        mesh["extras"] = {"targetNames": list(target_names)}
    if own_from is not None:
        mesh.setdefault("extras", {})["ownFrom"] = int(own_from)
    meshes, nodes = [mesh], [{"mesh": 0, "name": "part"}]
    if points:
        meshes.append({"name": "bones", "primitives": [{"attributes": {"POSITION": vec3(points)}, "mode": 0}]})
        nodes.append({"mesh": len(meshes) - 1, "name": "bones"})
    if fit:
        fa = {"POSITION": vec3([p for _, p in fit]),
              "_BODY": add(b"".join(struct.pack("<I", i + 1) for i, _ in fit), 1, 5125, len(fit), "SCALAR")}
        meshes.append({"name": "fit", "primitives": [{"attributes": fa, "mode": 0}]})
        nodes.append({"mesh": len(meshes) - 1, "name": "fit"})
    doc = {
        "asset": {"version": "2.0", "generator": "Klytotech tools/blender/parts", "copyright": "CC0 1.0"},
        "scene": 0,
        "scenes": [{"nodes": list(range(len(nodes)))}],
        "nodes": nodes,
        "meshes": meshes,
        "accessors": accessors,
        "bufferViews": views,
        "buffers": [{"byteLength": len(blob)}],
    }
    js = _pad4(json.dumps(doc, sort_keys=True, separators=(",", ":")).encode("utf-8"), b" ")
    bin_ = _pad4(bytes(blob))
    out = struct.pack("<4sII", b"glTF", 2, 12 + 8 + len(js) + 8 + len(bin_))
    out += struct.pack("<I4s", len(js), b"JSON") + js + struct.pack("<I4s", len(bin_), b"BIN\0") + bin_
    with open(path, "wb") as f:
        f.write(out)


def _kdl_num(x):
    return repr(float(x))


def write_kpart(path, part):
    """part.kpart from a dict: id, label, kind, mirror, material, mesh,
    bind ("kept": only to the faces the part keeps), anchors (body vertex
    triples: big triangles the part binds to instead of the body's faces,
    so it moves as one piece), follow (vertices copied from the faces the
    part removes stay on them), blend ((a, b, c, from, to): a vertex binds
    to the body's nearest face (one the part removes; with bind "kept",
    one it keeps) within from metres of the seam over the part, to the
    triangle a b c beyond to, to both mixed between), rings, conflicts, params [(name, min, max, default)], joints, bones
    [(name, parent, chain or None)], overrides [joint], color ((r, g, b) sRGB:
    the default colour of the part's own material), licence ((name, author):
    the part's licence and author, for a game's licences and credits; without
    it, the engine's own parts' CC0 note)."""
    L = ["// Generated by tools/blender/parts/%s.py: regenerate rather than edit." % part["script"]]
    if not part.get("licence"):
        L.append("// CC0 1.0: see assets/character/parts/CREDITS.md.")
    L.append("kpart 1")
    flags = ""
    if part.get("mirror"):
        flags += " mirror=#true"
    if part.get("material"):
        flags += " material=#true"
    L.append('part "%s" label="%s" kind="%s"%s' % (part["id"], part["label"], part["kind"], flags))
    L.append('mesh "%s"' % part["mesh"])
    if part.get("bind"):
        L.append('bind "%s"' % part["bind"])
    if part.get("follow"):
        L.append("follow #true")
    if part.get("blend"):
        a, b, c, lo, hi = part["blend"]
        L.append("blend %d %d %d from=%s to=%s" % (a, b, c, _kdl_num(lo), _kdl_num(hi)))
    for a in part.get("anchors", []):
        L.append("anchor %d %d %d" % tuple(a))
    for r in part.get("rings", []):
        L.append('ring "%s"' % r)
    for c in part.get("conflicts", []):
        L.append('conflict "%s"' % c)
    for name, lo, hi, de in part.get("params", []):
        L.append('param "%s" min=%s max=%s default=%s' % (name, _kdl_num(lo), _kdl_num(hi), _kdl_num(de)))
    if part.get("color"):
        L.append("color %s %s %s" % tuple(_kdl_num(c) for c in part["color"]))
    if part.get("licence"):
        L.append('licence "%s" author="%s"' % tuple(part["licence"]))
    if part.get("joints"):
        L.append("joints " + " ".join('"%s"' % j for j in part["joints"]))
    for name, parent, chain in part.get("bones", []):
        L.append('bone "%s" parent="%s"%s' % (name, parent, "" if chain is None else " chain=%d" % chain))
    for j in part.get("overrides", []):
        L.append('override "%s"' % j)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(L) + "\n")


def clear_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)
