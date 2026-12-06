#!/usr/bin/env python3
"""Finds the face-tag seeds, the nose and the rings on the MakeHuman base
mesh and writes them as engine/character/build/mh_tags.inc and
engine/character/build/mh_rings.inc (frozen: klyto-charbase reads only the
.inc files, never this script).

    tools/blender/charbase/mh_tags.py <makehuman package> [--preview DIR]

<makehuman package> is the art_makehuman dependency (its makehuman/data
folder or the package root). Plain Python 3, standard library only; it also
runs inside Blender (blender -b --python mh_tags.py -- <package>). With
--preview it writes DIR/mh_tags.obj and .mtl, the rings and tagged regions
in colour, for preview.py to render:

    blender -b --python tools/blender/charbase/preview.py -- DIR DIR/view

Everything is chosen by rules on the mesh's own topology and MakeHuman's
joint cubes and targets, and the vertex numbers are base.obj's (from 0).
The rules (each documented where it is applied below):
  - edge loops: from a vertex through a neighbour, straight on (to the
    opposite edge of the quad fan) at every 4-valent vertex until closed;
  - a closed loop splits the closed, genus-0 body in two; its inside is
    the smaller side (in faces);
  - concentric loops: the closed edge loops that wind once round an axis
    through a point."""
import heapq
import json
import math
import os
import sys

# ---- mesh ----


def read_obj(path):
    verts, faces, groups = [], [], {}
    cur = None
    with open(path) as f:
        for line in f:
            if line.startswith("v "):
                verts.append(tuple(float(x) for x in line.split()[1:4]))
            elif line.startswith("g "):
                cur = line.split()[1]
            elif line.startswith("f "):
                fv = [int(p.split("/")[0]) - 1 for p in line.split()[1:]]
                if cur == "body":
                    faces.append(fv)
                groups.setdefault(cur, set()).update(fv)
    return verts, faces, groups


def sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def add(a, b):
    return (a[0] + b[0], a[1] + b[1], a[2] + b[2])


def scale(a, s):
    return (a[0] * s, a[1] * s, a[2] * s)


def dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def norm(a):
    return math.sqrt(dot(a, a))


def unit(a):
    n = norm(a)
    return (a[0] / n, a[1] / n, a[2] / n)


def mean(pts):
    n = len(pts)
    return (sum(p[0] for p in pts) / n, sum(p[1] for p in pts) / n, sum(p[2] for p in pts) / n)


class Mesh:
    def __init__(self, verts, faces, groups):
        self.v, self.q, self.groups = verts, faces, groups
        self.nf = len(faces)
        self.e2f, self.vn, self.v2f = {}, {}, {}
        for fi, f in enumerate(faces):
            for k in range(4):
                a, b = f[k], f[(k + 1) % 4]
                self.e2f.setdefault((min(a, b), max(a, b)), []).append(fi)
                self.vn.setdefault(a, set()).add(b)
                self.vn.setdefault(b, set()).add(a)
                self.v2f.setdefault(a, []).append(fi)
        assert all(len(fs) == 2 for fs in self.e2f.values()), "the body is not closed"
        body = sorted(self.vn)
        key = {verts[v]: v for v in body}
        self.mirror = {v: key[(-verts[v][0], verts[v][1], verts[v][2])] for v in body}

    def cube(self, name):
        return mean([self.v[i] for i in sorted(self.groups["joint-" + name])])

    def walk(self, a, b, maxn=600):
        """The edge loop from a through b (None if it meets a pole or runs on)."""
        loop, prev, cur = [a], a, b
        while cur != a:
            loop.append(cur)
            if len(loop) > maxn or len(self.vn[cur]) != 4:
                return None
            near = set()
            for fi in self.e2f[(min(prev, cur), max(prev, cur))]:
                near.update(self.q[fi])
            nxt = [n for n in self.vn[cur] if n not in near]
            if len(nxt) != 1:
                return None
            prev, cur = cur, nxt[0]
        return loop

    def flood(self, seed, blocked):
        seen, st = {seed}, [seed]
        while st:
            f = self.q[st.pop()]
            for k in range(4):
                e = (min(f[k], f[(k + 1) % 4]), max(f[k], f[(k + 1) % 4]))
                if e in blocked:
                    continue
                for g in self.e2f[e]:
                    if g not in seen:
                        seen.add(g)
                        st.append(g)
        return seen

    def inside(self, loop):
        """The faces on the loop's smaller side."""
        edges = loop_edges(loop)
        f0, f1 = self.e2f[min(edges)]
        a, b = self.flood(f0, edges), self.flood(f1, edges)
        assert not (a & b), "the loop does not separate the body"
        return a if len(a) < len(b) else b

    def loops_around(self, c, axis, rad):
        """The edge loops through vertices within rad of c that wind once round
        the axis through c, each once, starting at its smallest vertex."""
        axis = unit(axis)
        u = unit(cross(axis, (0, 1, 0) if abs(axis[1]) < 0.9 else (1, 0, 0)))
        w = cross(axis, u)
        found = {}
        for a in sorted(self.vn):
            if norm(sub(self.v[a], c)) >= rad:
                continue
            for b in sorted(self.vn[a]):
                lp = self.walk(a, b)
                if lp is None:
                    continue
                turn = 0.0
                for i in range(len(lp)):
                    p, q = sub(self.v[lp[i - 1]], c), sub(self.v[lp[i]], c)
                    d = math.atan2(dot(q, w), dot(q, u)) - math.atan2(dot(p, w), dot(p, u))
                    turn += (d + math.pi) % (2 * math.pi) - math.pi
                if abs(round(turn / (2 * math.pi))) != 1:
                    continue
                if max(norm(sub(self.v[x], c)) for x in lp) > 1.5 * rad:
                    continue
                key = frozenset(lp)
                if key not in found:
                    found[key] = canonical(lp)
        return sorted(found.values())

    def perimeter(self, lp):
        return sum(norm(sub(self.v[lp[i]], self.v[lp[i - 1]])) for i in range(len(lp)))

    def centroid(self, f):
        return mean([self.v[x] for x in self.q[f]])


def loop_edges(lp):
    return {(min(lp[i - 1], lp[i]), max(lp[i - 1], lp[i])) for i in range(len(lp))}


def canonical(lp):
    """Rotated to start at its smallest vertex, running towards the smaller neighbour."""
    i = lp.index(min(lp))
    lp = lp[i:] + lp[:i]
    return lp if lp[1] < lp[-1] else [lp[0]] + lp[1:][::-1]


def signed(m, lp, c, n):
    return [dot(sub(m.v[x], c), n) for x in lp]


# ---- the rules ----


def limb_loops(m, a, b, rad):
    """The loops round a bone from joint a to joint b (at most 32 vertices,
    so not the foot's or the hand's), ordered along it (by their mean
    height over a's plane)."""
    n = unit(sub(b, a))
    out = []
    for lp in m.loops_around(a, n, rad):
        if len(lp) <= 32 and all(m.v[x][0] > 0 for x in lp):
            out.append((sum(signed(m, lp, a, n)) / len(lp), lp))
    return sorted(out)


def nearest_plane(loops, m, c, n):
    """The loop whose mean height over the plane (c, n) is the smallest."""
    n = unit(n)
    return min(loops, key=lambda t: (abs(sum(signed(m, t[1], c, n)) / len(t[1])), t[1]))[1]


def find(m):
    J = {k: m.cube(k) for k in ("l-shoulder", "l-elbow", "l-hand", "l-upper-leg", "l-knee", "l-ankle", "neck", "head",
                                 "pelvis", "spine-3", "spine-2", "l-eye")}
    rings, notes = {}, {}
    # arms: every pure loop round the upper arm and the forearm. The
    # shoulder is the loop nearest the trunk (MakeHuman's topology turns
    # into the trunk's above it); the root cut the next one down the arm;
    # the elbow (mid cut) the loop nearest the plane through the elbow
    # halfway between the two bones' directions; the wrist (and the distal
    # cut) the loop nearest the wrist's plane square to the forearm.
    upper = limb_loops(m, J["l-shoulder"], J["l-elbow"], 0.9 * norm(sub(J["l-elbow"], J["l-shoulder"])))
    rings["shoulder_l"] = upper[0][1]
    rings["cut_arm_l_root"] = upper[1][1]
    fore = limb_loops(m, J["l-elbow"], J["l-hand"], 1.2 * norm(sub(J["l-hand"], J["l-elbow"])))
    ua, fa = unit(sub(J["l-elbow"], J["l-shoulder"])), unit(sub(J["l-hand"], J["l-elbow"]))
    rings["cut_arm_l_mid"] = nearest_plane(upper + fore, m, J["l-elbow"], add(ua, fa))
    rings["wrist_l"] = nearest_plane(fore, m, J["l-hand"], fa)
    rings["cut_arm_l_dist"] = rings["wrist_l"]
    # legs, the same way: the hip is the loop nearest the trunk (the
    # crease of the groin and under the buttock), the root cut the next;
    # the knee the loop nearest the knee's halfway plane; the ankle (and
    # the distal cut) the lowest loop round the shin (the foot's topology
    # starts below it).
    thigh = limb_loops(m, J["l-upper-leg"], J["l-knee"], 0.9 * norm(sub(J["l-knee"], J["l-upper-leg"])))
    rings["hip_l"] = thigh[0][1]
    rings["cut_leg_l_root"] = thigh[1][1]
    shin = limb_loops(m, J["l-knee"], J["l-ankle"], 1.2 * norm(sub(J["l-ankle"], J["l-knee"])))
    th, sh = unit(sub(J["l-knee"], J["l-upper-leg"])), unit(sub(J["l-ankle"], J["l-knee"]))
    rings["cut_leg_l_mid"] = nearest_plane(thigh + shin, m, J["l-knee"], add(th, sh))
    rings["ankle_l"] = shin[-1][1]
    rings["cut_leg_l_dist"] = rings["ankle_l"]
    # neck: of the loops round the neck (ordered up it), the lowest one
    # before the perimeter jumps by more than a fifth (below it the loops
    # spread over the shoulders)
    nk = unit(sub(J["head"], J["neck"]))
    neck = sorted((sum(signed(m, lp, J["neck"], nk)) / len(lp), lp) for lp in m.loops_around(J["neck"], nk, 1.2))
    per = [m.perimeter(lp) for _, lp in neck]
    i = min(range(len(neck)), key=lambda k: per[k])
    while i > 0 and per[i - 1] < 1.2 * per[i]:
        i -= 1
    rings["neck"] = neck[i][1]
    # the head's lower edge (a face tag loop, not a ring): the topmost of
    # those loops round the neck, under the jaw and round the skull's base
    notes["neck_top"] = max((t for t in neck if len(t[1]) == len(neck[i][1])), key=lambda t: t[0])[1]
    # waist: the shortest loop round the trunk between the pelvis and the
    # spine-2 cube (the natural waist)
    sp = unit(sub(J["spine-2"], J["pelvis"]))
    mid = scale(add(J["pelvis"], J["spine-2"]), 0.5)
    trunk = [lp for lp in m.loops_around(mid, sp, 2.5)
             if all(J["pelvis"][1] < m.v[x][1] < J["spine-2"][1] for x in lp)]
    rings["waist"] = min(trunk, key=lambda lp: (m.perimeter(lp), lp))
    # the hairline (a face tag loop, not a ring: MakeHuman's scalp loops
    # run through the ears): the scalp's outermost loop (the hairline in
    # front, round the ears, the nape), of the loops winding round the
    # vertical through the head cube that keep above the mouth (not the
    # neck's) and above the eyes' centres in front of the ears, the one
    # with the most inside
    hc = J["head"]
    eye_y, mouth_y = J["l-eye"][1], m.v[474][1]
    scalp = [lp for lp in m.loops_around(add(hc, (0, 0.6, 0)), (0, 1, 0), 1.3)
             if all(m.v[x][1] > mouth_y and (m.v[x][1] > eye_y or m.v[x][2] < J["l-eye"][2] - 0.5) for x in lp)]
    notes["hairline"] = max(scalp, key=lambda lp: (len(m.inside(lp)), lp))
    # head top: the cheapest closed edge path round the head near the level
    # plane a quarter of the way from the brow (vertex 237, the L_BROW
    # landmark) to the head's top (881, L_HEAD_TOP), where an edge costs
    # its length, more the farther it is from the plane, and more again
    # the more it climbs (so the path keeps to the loops round the head
    # where there are any): a band above the brow and the ears
    brow, crown = m.v[237], m.v[881]
    y = brow[1] + 0.25 * (crown[1] - brow[1])
    rings["head_top"] = cycle_around(m, (0, y, 0.5 * (brow[2] + m.v[5389][2])), (0, 1, 0), 1.6, 0.3, 2.0, 2.0)
    # ear: the outermost loop round the ear (where it leaves the head), of
    # the loops winding round the sideways axis through the ear's centre
    # (the mean of the vertices the ear-scale target moves by more than
    # half its largest move, as for the L_EAR landmark)
    ear_c = notes["ear_c"] = ear_centre(m)
    ears = m.loops_around(ear_c, (1, 0, 0), 0.5)
    rings["ear_l"] = max(ears, key=lambda lp: (len(m.inside(lp)), lp))
    # sacrum: round the flat skin over the sacrum just above the cleft (a
    # tail grows from there; the cleft keeps all its faces). Down the
    # back's mid-plane (its back-most vertices near the pelvis cube's
    # height), the cleft's top is the lowest vertex no more than 1 mm in
    # front of its row two vertices out (the row's sideways neighbours,
    # stepping out); the patch is the faces between that row and the two
    # above it, two faces either side of the mid-plane (about 5 cm square)
    back = [v for v in sorted(m.vn) if m.v[v][0] == 0 and m.v[v][2] < J["pelvis"][2] and
            abs(m.v[v][1] - J["pelvis"][1]) < 2.0]
    back = [v for v in back if m.v[v][2] <= min(m.v[u][2] for u in back if abs(m.v[u][1] - m.v[v][1]) < 1e-9)]
    back.sort(key=lambda v: (m.v[v][1], v))

    def out(v, k):
        """The row through v, k vertices out to the left (+x), stepping to
        the neighbour farthest that way."""
        for _ in range(k):
            v = max(sorted(m.vn[v]), key=lambda u: (m.v[u][0] - m.v[v][0]) - abs(m.v[u][1] - m.v[v][1]))
        return v
    i = next(i for i, v in enumerate(back) if m.v[v][2] <= m.v[out(v, 2)][2] + 0.01 and m.v[v][1] > J["pelvis"][1])
    rows = back[i:i + 3]
    assert all(b in m.vn[a] for a, b in zip(rows, rows[1:])), "the sacrum's rows are not neighbours"
    keep = set()
    for v in rows:
        for k in range(3):
            keep.update((out(v, k), m.mirror[out(v, k)]))
    patch = sorted(f for f in range(m.nf) if all(x in keep for x in m.q[f]))
    rings["sacrum"] = boundary(m, patch)
    return rings, J, notes


def cycle_around(m, c, n, rad, band, mu, kappa, starts=16):
    """The cheapest closed edge path winding once round the axis n through
    c, among the vertices within rad of c and band of its plane: an edge
    costs its length times 1 + mu * (its ends' mean distance from the
    plane in centimetres), plus kappa times its rise along n. Dijkstra on
    the vertices doubled by the parity of crossings of the half-plane
    opposite the start, from starts start vertices spread round the axis
    (each the nearest the plane in its sector); the cheapest simple one."""
    n = unit(n)
    u = unit(cross(n, (0, 1, 0) if abs(n[1]) < 0.9 else (1, 0, 0)))
    w = cross(n, u)
    region = [v for v in sorted(m.vn) if abs(dot(sub(m.v[v], c), n)) < band and norm(sub(m.v[v], c)) < rad]
    rs = set(region)
    th = {v: math.atan2(dot(sub(m.v[v], c), w), dot(sub(m.v[v], c), u)) for v in region}
    d = {v: abs(dot(sub(m.v[v], c), n)) for v in region}
    picks = []
    for k in range(starts):
        a = -math.pi + 2 * math.pi * k / starts
        sec = [v for v in region if abs((th[v] - a + math.pi) % (2 * math.pi) - math.pi) < math.pi / starts]
        if sec:
            picks.append(min(sec, key=lambda v: (d[v], v)))
    best = None
    for s0 in picks:
        cut = th[s0] + math.pi

        def side(v):
            return ((th[v] - cut + math.pi) % (2 * math.pi) - math.pi) < 0

        def crosses(a, b):
            ra = (th[a] - cut + math.pi) % (2 * math.pi) - math.pi
            rb = (th[b] - cut + math.pi) % (2 * math.pi) - math.pi
            return (ra < 0) != (rb < 0) and abs(ra - rb) < math.pi
        dist, prev, pq = {(s0, 0): 0.0}, {}, [(0.0, s0, 0)]
        while pq:
            dd, v, k = heapq.heappop(pq)
            if (v, k) == (s0, 1):
                break
            if dd > dist.get((v, k), 1e30):
                continue
            for x in sorted(m.vn[v]):
                if x not in rs:
                    continue
                e = sub(m.v[x], m.v[v])
                wgt = norm(e) * (1 + mu * (d[v] + d[x]) / 2 / 0.1) + kappa * abs(dot(e, n))
                kk = k ^ 1 if crosses(v, x) else k
                if dd + wgt < dist.get((x, kk), 1e30):
                    dist[(x, kk)] = dd + wgt
                    prev[(x, kk)] = (v, k)
                    heapq.heappush(pq, (dd + wgt, x, kk))
        if (s0, 1) not in dist:
            continue
        path, st = [], (s0, 1)
        while st != (s0, 0):
            path.append(st[0])
            st = prev[st]
        if len(set(path)) == len(path) and (best is None or dist[(s0, 1)] < best[0]):
            best = (dist[(s0, 1)], path[::-1])
    return canonical(best[1])


def ear_centre(m):
    d = read_target(os.path.join(DATA, "targets/ears/l-ear-scale-incr.target"))
    top = max(norm(x) for x in d.values())
    pts = [m.v[i] for i in sorted(d) if norm(d[i]) > 0.5 * top]
    return mean(pts)


def read_target(path):
    out = {}
    with open(path) as f:
        for line in f:
            if line.startswith("#") or not line.strip():
                continue
            p = line.split()
            out[int(p[0])] = (float(p[1]), float(p[2]), float(p[3]))
    return out


def boundary(m, faces):
    """The boundary of a face set as one closed loop (it must be a disc)."""
    fs = set(faces)
    nxt = {}
    for f in faces:
        q = m.q[f]
        for k in range(4):
            a, b = q[k], q[(k + 1) % 4]
            if not all(g in fs for g in m.e2f[(min(a, b), max(a, b))]):
                assert a not in nxt, "the patch's boundary is not simple"
                nxt[a] = b
    start = min(nxt)
    lp, v = [start], nxt[start]
    while v != start:
        lp.append(v)
        v = nxt[v]
    assert len(lp) == len(nxt), "the patch's boundary is not one loop"
    return canonical(lp)


def face_seeds(m, J, notes):
    """The loops the face tags are made from (mh_face.c): each as its first
    two vertices and its length."""
    seeds = {"NECK_TOP": notes["neck_top"], "HAIRLINE": notes["hairline"]}
    # the eye: the 28-vertex loops round the left eyeball, outermost first:
    # the lid crease (the first whose top is a valley of the upper lid's
    # profile: nearer the eye's front than the loops either side), the
    # lid margin (the loop before the first that dips into the eyeball's
    # sphere), then the lid's inner edge against the eyeball (that one).
    ec = J["l-eye"]
    er = sum(norm(sub(m.v[v], ec)) for v in m.groups["helper-l-eye"]) / len(m.groups["helper-l-eye"])
    eye = [lp for lp in m.loops_around(ec, (0, 0, 1), 3 * er) if len(lp) == 28]
    eye = chain(m, eye, outer=lambda lp: len(m.inside(lp)))
    front = [lp for lp in eye if all(m.v[x][2] > ec[2] for x in lp)]
    top = [max(m.v[x][2] for x in lp if m.v[x][1] == max(m.v[y][1] for y in lp)) for lp in front]
    crease = next(i for i in range(1, len(front) - 1) if top[i] < top[i - 1] and top[i] < top[i + 1])
    margin = min(i for i, lp in enumerate(eye) if min(norm(sub(m.v[x], ec)) for x in lp) < er) - 1
    seeds["EYE_CREASE"], seeds["EYE_MARGIN"], seeds["EYE_INNER"] = eye[crease], eye[margin], eye[margin + 1]
    # the mouth: the 38-vertex loops round the lips (the mid-plane mouth
    # point from the landmark vertices 474 and 493), outermost first: the
    # first is the skin just outside the lips; the lip line (vermilion
    # border) is the loop where the upper lip's mid-plane profile steps
    # forward the most (the white roll); the lips meet at the innermost
    # outer loop (the one inside which the surface turns back into the
    # mouth); inside, the inner lips end at the fourth loop in (beyond it
    # the surface turns back along the gums).
    mc = scale(add(m.v[474], m.v[493]), 0.5)
    mw = max(abs(m.v[x][0]) for x in m.vn if abs(m.v[x][1] - mc[1]) < 0.3 and m.v[x][2] > mc[2] - 0.3)
    mouth = [lp for lp in m.loops_around(mc, (0, 0, 1), 2.2 * mw) if len(lp) == 38]
    mouth = chain(m, mouth, outer=lambda lp: len(m.inside(lp)))
    outer = [lp for lp in mouth if max(m.v[x][2] for x in lp) > mc[2] - 0.02]
    inner = [lp for lp in mouth if lp not in outer]

    def lip_z(lp):  # the upper lip's mid-plane point: (y, z)
        p = max((m.v[x] for x in lp if m.v[x][0] == 0), key=lambda p: p[1])
        return p[2]
    step = max(range(1, len(outer)), key=lambda i: (lip_z(outer[i]) - lip_z(outer[i - 1]), -i))
    seeds["LIP_SKIN"], seeds["LIP_BORDER"], seeds["LIP_MEET"] = outer[0], outer[step], outer[-1]
    seeds["LIP_INNER_END"] = inner[3]
    # a nostril: the closed loops through the left half of the nose (the
    # nose's faces, below) whose inside lies within the nose, outermost
    # first: the rim on the nose's underside, then the opening's edge (the
    # second), inside which the nostril is tagged
    nose = set(nose_faces(m))
    found = {}
    for a in sorted(set(x for f in nose for x in m.q[f] if m.v[x][0] > 0)):
        for b in sorted(m.vn[a]):
            lp = m.walk(a, b, 40)
            if lp and frozenset(lp) not in found and all(m.v[x][0] > 0 for x in lp) and m.inside(lp) <= nose:
                found[frozenset(lp)] = canonical(lp)
    nos = chain(m, list(found.values()), outer=lambda lp: len(m.inside(lp)))
    seeds["NOSTRIL"] = nos[1]
    return seeds, er


def chain(m, loops, outer):
    """The loops sorted outermost first."""
    return sorted(loops, key=lambda lp: (-outer(lp), lp))


def nose_faces(m):
    """The nose: the faces all of whose corners MakeHuman's nose-forward
    target moves by at least half its largest move."""
    d = read_target(os.path.join(DATA, "targets/nose/nose-trans-forward.target"))
    top = max(norm(x) for x in d.values())
    moved = {i for i in d if norm(d[i]) >= 0.5 * top}
    return [f for f in range(m.nf) if all(x in moved for x in m.q[f])]


# ---- output ----


def runs(xs):
    xs = sorted(xs)
    out, i = [], 0
    while i < len(xs):
        j = i
        while j + 1 < len(xs) and xs[j + 1] == xs[j] + 1:
            j += 1
        out.append((xs[i], j - i + 1))
        i = j + 1
    return out


def wrap(nums, indent="    ", width=112):
    lines, cur = [], indent
    for k, s in enumerate(nums):
        s = s + ("," if k + 1 < len(nums) else "")
        if len(cur) + len(s) + 1 > width:
            lines.append(cur.rstrip())
            cur = indent
        cur += s + " "
    lines.append(cur.rstrip())
    return "\n".join(lines)


RING_ORDER = ["cut_arm_l_root", "cut_arm_l_mid", "cut_arm_l_dist", "cut_leg_l_root", "cut_leg_l_mid",
              "cut_leg_l_dist", "neck", "shoulder_l", "wrist_l", "waist", "hip_l", "knee_l", "ankle_l", "head_top",
              "ear_l", "sacrum"]


def orient(m, lp, inside):
    """The loop running so that its inside's faces hold its edges in their
    own (counter-clockwise from outside) order."""
    a, b = lp[0], lp[1]
    for f in m.e2f[(min(a, b), max(a, b))]:
        q = m.q[f]
        if f in inside:
            k = q.index(a)
            return lp if q[(k + 1) % 4] == b else [lp[0]] + lp[1:][::-1]
    raise AssertionError


def write_rings(m, rings, out):
    rings = dict(rings)
    rings["knee_l"] = rings["cut_leg_l_mid"]
    with open(out, "w") as f:
        f.write(RINGS_HEAD)
        for name in RING_ORDER:
            lp = rings[name]
            lp = orient(m, lp, m.inside(lp))
            f.write("MHR(\"%s\",\n%s)\n" % (name, wrap([str(x) for x in lp])))


def write_tags(m, seeds, nose, out):
    with open(out, "w") as f:
        f.write(TAGS_HEAD)
        for k in ("EYE_CREASE", "EYE_MARGIN", "EYE_INNER", "LIP_SKIN", "LIP_BORDER", "LIP_MEET", "LIP_INNER_END",
                  "NOSTRIL", "NECK_TOP", "HAIRLINE"):
            lp = seeds[k]
            f.write("MHL(ML_%s, %d, %d, %d)\n" % (k, lp[0], lp[1], len(lp)))
        f.write("\n/* the nose (MHN): its faces as runs (first, count) */\n")
        f.write("MHN(%s)\n" % wrap(["%d, %d" % r for r in runs(nose)]).strip())


RINGS_HEAD = """/* The rings on the MakeHuman base (mh_rings.c): closed edge loops of base.obj
 * vertices, in order, each running so that the faces of its far side (its
 * smaller side) hold its edges in their own counter-clockwise order. Only
 * the left side and the mid-plane are listed: the right side's ring is the
 * left one's mirror. Generated by tools/blender/charbase/mh_tags.py (which
 * documents the rule each was found by); never edited by hand.
 *
 * The limbs: the shoulder and the hip are the loops nearest the trunk (the
 * topology turns into the trunk's beyond them), the root cuts the next ones
 * along the limb; the elbow and knee (the mid cuts) the loops nearest the
 * joints' halfway planes; the wrist the loop nearest the wrist's plane;
 * the ankle the lowest loop round the shin. The wrist and ankle are also
 * the distal cuts, the knee the leg's mid cut. The neck is its base (the
 * lowest loop round the neck before they spread over the shoulders), the
 * waist the trunk's shortest loop, head_top a band round the head above the
 * brow and the ears (the cheapest edge path near the level plane a quarter
 * of the way from the brow to the crown), the ear its outermost loop
 * (where it leaves the head), the sacrum the boundary of the faces over
 * the flat skin just above the cleft. */
"""

TAGS_HEAD = """/* Face tag seeds on the MakeHuman base (mh_face.c), in base.obj's vertex
 * numbering. Generated by tools/blender/charbase/mh_tags.py (which
 * documents the rule each was found by); never edited by hand.
 *
 * MHL(name, a, b, n): an edge loop: from vertex a through its neighbour b,
 * straight on at every vertex (to the edge across the four faces) until it
 * closes after n vertices. The eye's and the nostril's are the left ones
 * (the right ones are their mirrors); the mouth's lie across the mid-plane.
 *  - EYE_CREASE: the upper lid's crease (the lids run from it to the inner
 *    edge); EYE_MARGIN: the lid margin's outer edge; EYE_INNER: the lids'
 *    inner edge against the eyeball (the socket is inside it).
 *  - LIP_SKIN: the skin just outside the lips (the lip flags start here);
 *    LIP_BORDER: the lip line (the vermilion is inside it); LIP_MEET: where
 *    the lips meet (the mouth's inside is inside it); LIP_INNER_END: where
 *    the inner lips end in the mouth.
 *  - NOSTRIL: the opening's edge (the nostril is inside it).
 *  - NECK_TOP: the head's lower edge (under the jaw, round the skull's
 *    base): beyond the neck ring, the head is inside it, the neck outside.
 *  - HAIRLINE: the scalp's outermost loop (the hairline in front, round
 *    the ears, the nape): the head's faces inside it are the scalp. */
"""


def main():
    global DATA
    args = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else sys.argv[1:]
    pkg = args[0]
    DATA = os.path.join(pkg, "makehuman", "data") if os.path.isdir(os.path.join(pkg, "makehuman", "data")) else pkg
    m = Mesh(*read_obj(os.path.join(DATA, "3dobjs", "base.obj")))
    rings, J, notes = find(m)
    seeds, er = face_seeds(m, J, notes)
    nose = nose_faces(m)
    here = os.path.dirname(os.path.abspath(__file__))
    build = os.path.join(here, "..", "..", "..", "engine", "character", "build")
    write_rings(m, rings, os.path.join(build, "mh_rings.inc"))
    write_tags(m, seeds, nose, os.path.join(build, "mh_tags.inc"))
    for k in RING_ORDER:
        lp = rings.get(k)
        if lp:
            print("%-16s %3d vertices, inside %5d faces, from %d" % (k, len(lp), len(m.inside(lp)), lp[0]))
    for k, lp in seeds.items():
        print("%-16s %3d vertices, inside %5d faces, from %d" % (k, len(lp), len(m.inside(lp)), lp[0]))
    print("nose %d faces" % len(nose))
    if "--preview" in args:
        write_preview(m, rings, seeds, nose, J, args[args.index("--preview") + 1])


COLOURS = [(0.8, 0.8, 0.8), (0.9, 0.2, 0.2), (0.2, 0.7, 0.2), (0.2, 0.3, 0.9), (0.9, 0.8, 0.1), (0.8, 0.2, 0.8),
           (0.1, 0.8, 0.8), (0.95, 0.5, 0.1), (0.5, 0.3, 0.1), (0.6, 0.9, 0.6), (0.6, 0.6, 1.0), (1, 0.6, 0.7)]


def write_preview(m, rings, seeds, nose, J, out):
    """The rings (the faces along each, a colour per ring) and the tag
    loops' insides (outer to inner, later loops over earlier ones) as an
    OBJ with a material per colour, and views of it."""
    os.makedirs(out, exist_ok=True)
    label = [0] * m.nf
    for f in nose:
        label[f] = 11
    for k, name in enumerate(("LIP_SKIN", "LIP_BORDER", "LIP_MEET", "LIP_INNER_END", "EYE_CREASE", "EYE_MARGIN",
                              "EYE_INNER", "NOSTRIL")):
        for f in m.inside(seeds[name]):
            label[f] = 1 + k % 10
    for k, name in enumerate(sorted(rings)):
        e = loop_edges(rings[name])
        for f in range(m.nf):
            q = m.q[f]
            if any((min(q[i], q[(i + 1) % 4]), max(q[i], q[(i + 1) % 4])) in e for i in range(4)):
                label[f] = 1 + k % 10
    with open(os.path.join(out, "mh_tags.mtl"), "w") as f:
        for k, c in enumerate(COLOURS):
            f.write("newmtl c%d\nKd %f %f %f\n" % (k, c[0], c[1], c[2]))
    with open(os.path.join(out, "mh_tags.obj"), "w") as f:
        f.write("mtllib mh_tags.mtl\n")
        vs = sorted(m.vn)
        index = {v: i + 1 for i, v in enumerate(vs)}
        for v in vs:
            f.write("v %f %f %f\n" % m.v[v])
        for k in range(len(COLOURS)):
            f.write("usemtl c%d\n" % k)
            for fi in range(m.nf):
                if label[fi] == k:
                    f.write("f %s\n" % " ".join(str(index[x]) for x in m.q[fi]))
    head, eye = m.cube("head"), J["l-eye"]
    views = [{"t": [0, 9, 0], "d": [0, 0, 1], "s": 19}, {"t": [0, 9, 0], "d": [0, 0, -1], "s": 19},
             {"t": list(head), "d": [0.5, 0.1, 1], "s": 3.5}, {"t": list(eye), "d": [0.3, 0.1, 1], "s": 0.8}]
    with open(os.path.join(out, "mh_tags.json"), "w") as f:
        json.dump(views, f)


DATA = None
if __name__ == "__main__":
    main()
