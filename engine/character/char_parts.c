/* Bake-time parts built from the posed body: eyeballs, teeth and tongue,
 * glasses, hearing aids, prostheses and the anatomy part. Each is a small
 * closed mesh rigidly skinned to one joint; teeth and tongue also follow
 * the jaw expressions. Shapes are simple and stylized: spheres, tubes and
 * rounded boxes, sized from the body's landmarks and its scale. */
#include "character_internal.h"

#include <math.h>

void part_free(CharPart *p) {
    kly_vec_free(&p->smooth);
    kly_vec_free(&p->p);
    kly_vec_free(&p->n);
    kly_vec_free(&p->uv);
    kly_vec_free(&p->skin);
    kly_vec_free(&p->tri);
    kly_vec_free(&p->bind);
    kly_vec_free(&p->bind2);
    kly_vec_free(&p->blend);
    kly_vec_free(&p->pushed);
    kly_vec_free(&p->weld);
    kly_vec_free(&p->col);
    kly_vec_free(&p->dir);
    kly_vec_free(&p->tri_lod[0]);
    kly_vec_free(&p->tri_lod[1]);
    kly_vec_free(&p->alias);
}

void part_clear(CharPart *p) {
    kly_vec_clear(&p->p);
    kly_vec_clear(&p->n);
    kly_vec_clear(&p->uv);
    kly_vec_clear(&p->skin);
    kly_vec_clear(&p->tri);
    kly_vec_clear(&p->bind);
    kly_vec_clear(&p->bind2);
    kly_vec_clear(&p->blend);
    kly_vec_clear(&p->pushed);
    kly_vec_clear(&p->weld);
    kly_vec_clear(&p->col);
    kly_vec_clear(&p->dir);
    kly_vec_clear(&p->tri_lod[0]);
    kly_vec_clear(&p->tri_lod[1]);
    kly_vec_clear(&p->alias);
}

uint32_t part_vertex(CharPart *p, KlyVec3 pos, KlyVec2 uv, int bone) {
    kly_vec_push(&p->p, pos);
    kly_vec_push(&p->n, kly_v3(0, 1, 0));
    kly_vec_push(&p->uv, uv);
    CharSkinW s = { { (uint16_t)bone, 0, 0, 0 }, { 1, 0, 0, 0 } };
    kly_vec_push(&p->skin, s);
    return p->p.len - 1;
}

void part_tri(CharPart *p, uint32_t a, uint32_t b, uint32_t c) {
    kly_vec_push(&p->tri, a);
    kly_vec_push(&p->tri, b);
    kly_vec_push(&p->tri, c);
}

void part_normals(CharPart *p) {
    for (uint32_t i = 0; i < p->n.len; ++i) p->n.data[i] = kly_v3(0, 0, 0);
    for (uint32_t i = 0; i + 2 < p->tri.len; i += 3) {
        uint32_t a = p->tri.data[i], b = p->tri.data[i + 1], c = p->tri.data[i + 2];
        KlyVec3 fn = kly_v3_cross(kly_v3_sub(p->p.data[b], p->p.data[a]), kly_v3_sub(p->p.data[c], p->p.data[a]));
        p->n.data[a] = kly_v3_add(p->n.data[a], fn);
        p->n.data[b] = kly_v3_add(p->n.data[b], fn);
        p->n.data[c] = kly_v3_add(p->n.data[c], fn);
    }
    /* copies split at UV seams share one normal (their first copy's) */
    if (p->weld.len == p->n.len) {
        for (uint32_t i = 0; i < p->n.len; ++i)
            if (p->weld.data[i] != i) p->n.data[p->weld.data[i]] = kly_v3_add(p->n.data[p->weld.data[i]], p->n.data[i]);
        for (uint32_t i = 0; i < p->n.len; ++i)
            if (p->weld.data[i] != i) p->n.data[i] = p->n.data[p->weld.data[i]];
    }
    for (uint32_t i = 0; i < p->n.len; ++i) {
        KlyVec3 n = kly_v3_norm(p->n.data[i]);
        p->n.data[i] = kly_v3_len2(n) > 0 ? n : kly_v3(0, 1, 0);
    }
}

void part_sphere(CharPart *p, KlyVec3 c, KlyVec3 ax, KlyVec3 ay, KlyVec3 az, KlyVec3 r, int rings, int segs, int bone,
                 KlyVec2 uv0, KlyVec2 uv1) {
    uint32_t first = p->p.len;
    /* pole on +az; uv: disk map (front pole at the centre) */
    KlyVec2 mid = kly_v2(0.5f * (uv0.x + uv1.x), 0.5f * (uv0.y + uv1.y));
    KlyVec2 half = kly_v2(0.5f * (uv1.x - uv0.x), 0.5f * (uv1.y - uv0.y));
    part_vertex(p, kly_v3_add(c, kly_v3_scale(az, r.z)), mid, bone);
    for (int i = 1; i < rings; ++i) {
        float th = KLY_PI * (float)i / (float)rings;
        float st = cm_sin(th), ct = cm_cos(th);
        for (int j = 0; j < segs; ++j) {
            float ph = 2.0f * KLY_PI * (float)j / (float)segs, cp = cm_cos(ph), sp = cm_sin(ph);
            KlyVec3 d = kly_v3_add(kly_v3_add(kly_v3_scale(ax, st * cp * r.x), kly_v3_scale(ay, st * sp * r.y)),
                                   kly_v3_scale(az, ct * r.z));
            float rr = th / KLY_PI;
            part_vertex(p, kly_v3_add(c, d), kly_v2(mid.x + half.x * rr * cp, mid.y + half.y * rr * sp), bone);
        }
    }
    part_vertex(p, kly_v3_sub(c, kly_v3_scale(az, r.z)), kly_v2(mid.x + half.x, mid.y), bone);
    uint32_t last = p->p.len - 1;
    for (int j = 0; j < segs; ++j) part_tri(p, first, first + 1 + (uint32_t)j, first + 1 + (uint32_t)((j + 1) % segs));
    for (int i = 0; i < rings - 2; ++i)
        for (int j = 0; j < segs; ++j) {
            uint32_t a = first + 1 + (uint32_t)(i * segs + j), b = first + 1 + (uint32_t)(i * segs + (j + 1) % segs);
            uint32_t c2 = a + (uint32_t)segs, d = b + (uint32_t)segs;
            part_tri(p, a, c2, d);
            part_tri(p, a, d, b);
        }
    uint32_t lr = first + 1 + (uint32_t)((rings - 2) * segs);
    for (int j = 0; j < segs; ++j) part_tri(p, last, lr + (uint32_t)((j + 1) % segs), lr + (uint32_t)j);
}

/* Tube along a polyline; the cross-section is an ellipse, `flatten` times
 * thinner across `flat_axis` (projected off the tangent). */
static void tube_impl(CharPart *p, const KlyVec3 *pts, const float *radius, uint32_t n, int sides, float flatten,
                      KlyVec3 flat_axis, bool caps, bool closed, bool mirror, int bone, KlyVec2 uv0, KlyVec2 uv1) {
    if (n < 2) return;
    uint32_t first = p->p.len;
    KlyVec3 prev_u = kly_v3(0, 0, 0);
    for (uint32_t i = 0; i < n; ++i) {
        KlyVec3 t;
        if (closed) t = kly_v3_sub(pts[(i + 1) % n], pts[(i + n - 1) % n]);
        else t = kly_v3_sub(pts[i + 1 < n ? i + 1 : i], pts[i ? i - 1 : 0]);
        t = kly_v3_norm(t);
        KlyVec3 u = kly_v3_sub(flat_axis, kly_v3_scale(t, kly_v3_dot(flat_axis, t)));
        if (kly_v3_len2(u) < 1e-10f) u = i ? prev_u : cm_perp(t);
        u = kly_v3_norm(u);
        if (i && kly_v3_dot(u, prev_u) < 0) u = kly_v3_neg(u);
        prev_u = u;
        KlyVec3 v = kly_v3_cross(t, u);
        for (int s = 0; s < sides; ++s) {
            float a = 2.0f * KLY_PI * (float)s / (float)sides;
            KlyVec3 off = kly_v3_add(kly_v3_scale(u, cm_cos(a) * radius[i]), kly_v3_scale(v, cm_sin(a) * radius[i] * flatten));
            float us = (float)s / (float)sides;
            if (mirror) us = 1.0f - fabsf(2.0f * us - 1.0f); /* round and back: no seam where the ring closes */
            KlyVec2 uv = kly_v2(uv0.x + (uv1.x - uv0.x) * us, uv0.y + (uv1.y - uv0.y) * (float)i / (float)(n - 1));
            part_vertex(p, kly_v3_add(pts[i], off), uv, bone);
        }
    }
    uint32_t segs = closed ? n : n - 1;
    for (uint32_t i = 0; i < segs; ++i)
        for (int s = 0; s < sides; ++s) {
            uint32_t a = first + i * (uint32_t)sides + (uint32_t)s, b = first + i * (uint32_t)sides + (uint32_t)((s + 1) % sides);
            uint32_t i1 = (i + 1) % n;
            uint32_t c = first + i1 * (uint32_t)sides + (uint32_t)s, d = first + i1 * (uint32_t)sides + (uint32_t)((s + 1) % sides);
            part_tri(p, a, b, d);
            part_tri(p, a, d, c);
        }
    if (caps && !closed) {
        KlyVec3 t0 = kly_v3_norm(kly_v3_sub(pts[1], pts[0])), t1 = kly_v3_norm(kly_v3_sub(pts[n - 1], pts[n - 2]));
        uint32_t c0 = part_vertex(p, kly_v3_sub(pts[0], kly_v3_scale(t0, radius[0] * 0.5f)), uv0, bone);
        uint32_t c1 = part_vertex(p, kly_v3_add(pts[n - 1], kly_v3_scale(t1, radius[n - 1] * 0.5f)), uv1, bone);
        uint32_t last = first + (n - 1) * (uint32_t)sides;
        for (int s = 0; s < sides; ++s) {
            part_tri(p, c0, first + (uint32_t)((s + 1) % sides), first + (uint32_t)s);
            part_tri(p, c1, last + (uint32_t)s, last + (uint32_t)((s + 1) % sides));
        }
    }
}

void part_tube(CharPart *p, const KlyVec3 *pts, const float *radius, uint32_t n, int sides, float flatten,
               KlyVec3 flat_axis, bool caps, int bone, KlyVec2 uv0, KlyVec2 uv1) {
    tube_impl(p, pts, radius, n, sides, flatten, flat_axis, caps, false, false, bone, uv0, uv1);
}

void part_tube_mirrored(CharPart *p, const KlyVec3 *pts, const float *radius, uint32_t n, int sides, float flatten,
                        KlyVec3 flat_axis, bool caps, int bone, KlyVec2 uv0, KlyVec2 uv1) {
    tube_impl(p, pts, radius, n, sides, flatten, flat_axis, caps, false, true, bone, uv0, uv1);
}

static CharPart *new_part(CharPartVec *out, int material, int kind) {
    CharPart *p = kly_vec_push_zero(out);
    p->material = (uint8_t)material;
    p->kind = (uint8_t)kind;
    return p;
}

static void segment(CharPart *p, KlyVec3 a, KlyVec3 b, float ra, float rb, int bone) {
    KlyVec3 pts[2] = { a, b };
    float r[2] = { ra, rb };
    part_tube(p, pts, r, 2, 10, 1.0f, cm_perp(kly_v3_norm(kly_v3_sub(b, a))), true, bone, kly_v2(0, 0), kly_v2(1, 1));
}

static void blob(CharPart *p, KlyVec3 c, KlyVec3 ax, KlyVec3 ay, KlyVec3 az, KlyVec3 r, int bone) {
    part_sphere(p, c, ax, ay, az, r, 8, 12, bone, kly_v2(0, 0), kly_v2(1, 1));
}

/* ---- eyes, teeth, tongue ---- */

/* A KCB2 system mesh (CharBase.sys) placed rigidly on bone: its rest
 * positions about o0, scaled by k per axis, turned into the frame ax, ay,
 * az and moved to o. */
static void sys_rigid(CharPart *p, const CharSysMesh *m, KlyVec3 o0, KlyVec3 o, KlyVec3 ax, KlyVec3 ay, KlyVec3 az, KlyVec3 k,
                      int bone) {
    uint32_t first = p->p.len;
    for (uint32_t i = 0; i < m->nv; ++i) {
        KlyVec3 l = kly_v3_sub(m->rest[i], o0);
        KlyVec3 q = kly_v3_add(kly_v3_add(kly_v3_scale(ax, l.x * k.x), kly_v3_scale(ay, l.y * k.y)), kly_v3_scale(az, l.z * k.z));
        part_vertex(p, kly_v3_add(o, q), m->uv[i], bone);
    }
    for (uint32_t t = 0; t < 3 * m->ntri; t += 3) part_tri(p, first + m->tri[t], first + m->tri[t + 1], first + m->tri[t + 2]);
}

static bool has_sys(const CharBase *b, int id) { return b && b->sys && b->sys[id].nv && b->sys[id].rest; }

void parts_eyes(const CharPose *ps, float gaze, CharPartVec *out) {
    CharPart *p = new_part(out, MAT_EYES, PART_RIGID);
    /* the resting gaze: the eyeball turned down about its joint (the
     * texture's iris is on its +z pole), a calm lowered look */
    float ga = gaze * CHAR_GAZE_DOWN;
    KlyVec3 ay = kly_v3(0, cm_cos(ga), cm_sin(ga)), az = kly_v3(0, -cm_sin(ga), cm_cos(ga));
    const CharBase *b = ps->base;
    if (has_sys(b, SYS_EYE_L) && has_sys(b, SYS_EYE_R) && b->eye_r0 > 0) {
        /* the MakeHuman eyes, about their joints (the helper eyeballs'
         * centres), scaled with the eyeball's radius */
        float k = ps->eye_radius / b->eye_r0;
        for (int s = 0; s < 2; ++s) {
            int j = s ? J_EYE_R : J_EYE_L;
            sys_rigid(p, &b->sys[SYS_EYE_L + s], b->j0[j], ps->joint[j], kly_v3(1, 0, 0), ay, az, kly_v3(k, k, k), j);
        }
        part_normals(p);
        return;
    }
    for (int s = 0; s < 2; ++s) {
        int j = s ? J_EYE_R : J_EYE_L;
        float r = ps->eye_radius;
        /* centred on its joint, as the lids turn about it (the joint sits
         * back in the socket), a little over the eye's radius so the lids'
         * margins (a few hundredths of it further out, the room their turns
         * need) sit on it without a gap; fine enough that the iris's
         * outline is round */
        float re = r * CHAR_EYEBALL_SCALE;
        part_sphere(p, ps->joint[j], kly_v3(1, 0, 0), ay, az, kly_v3(re, re, re), 16, 24, j,
                    kly_v2(s ? 0.5f : 0.0f, 0), kly_v2(s ? 1.0f : 0.5f, 1));
    }
    part_normals(p);
}

void parts_mouth(const CharPose *ps, CharPartVec *out) {
    float S = ps->scale;
    KlyVec3 m = ps->land[L_MOUTH];
    float hw = 0.5f * (ps->land[L_MOUTH_L].x - ps->land[L_MOUTH_R].x);
    const CharBase *b = ps->base;
    if (has_sys(b, SYS_TEETH_UPPER) && has_sys(b, SYS_TEETH_LOWER) && has_sys(b, SYS_TONGUE)) {
        /* the MakeHuman teeth and tongue about the mouth, their arch as
         * wide as the mouth (the upper teeth on the head, the lower and the
         * tongue on the jaw) */
        float hw0 = 0.5f * (b->l0[L_MOUTH_L].x - b->l0[L_MOUTH_R].x);
        KlyVec3 k = kly_v3(hw0 > 0 ? hw / hw0 : S, S, S);
        static const int ids[3] = { SYS_TEETH_UPPER, SYS_TEETH_LOWER, SYS_TONGUE };
        for (int i = 0; i < 3; ++i) {
            const CharSysMesh *sm = &b->sys[ids[i]];
            CharPart *p = new_part(out, sm->material, sm->part_kind);
            sys_rigid(p, sm, b->l0[L_MOUTH], m, kly_v3(1, 0, 0), kly_v3(0, 1, 0), kly_v3(0, 0, 1), k, sm->joint);
            part_normals(p);
        }
        return;
    }
    for (int lower = 0; lower < 2; ++lower) {
        CharPart *p = new_part(out, MAT_TEETH, lower ? PART_JAW : PART_RIGID);
        KlyVec3 pts[9];
        float rad[9];
        for (int i = 0; i < 9; ++i) {
            float a = (-1.15f + 2.3f * (float)i / 8.0f);
            float rx = 0.95f * hw, rz = 0.020f * S;
            /* their edges a little above and below the lips' seam, so a
             * closed mouth shows a dark line between the lips, not teeth */
            pts[i] = kly_v3(m.x + cm_sin(a) * rx, m.y + (lower ? -0.0066f : 0.0062f) * S,
                            m.z - 0.0085f * S + (cm_cos(a) - 1.0f) * rz);
            rad[i] = 0.0040f * S * (0.75f + 0.25f * cm_cos(a));
        }
        part_tube(p, pts, rad, 9, 6, 0.45f, kly_v3(0, 1, 0), true, lower ? J_JAW : J_HEAD, kly_v2(0, 0), kly_v2(1, 1));
        part_normals(p);
    }
    CharPart *t = new_part(out, MAT_TONGUE, PART_TONGUE);
    blob(t, kly_v3_add(m, kly_v3(0, -0.0090f * S, -0.026f * S)), kly_v3(1, 0, 0), kly_v3(0, 1, 0), kly_v3(0, 0, 1),
         kly_v3(0.015f * S, 0.0055f * S, 0.021f * S), J_JAW);
    part_normals(t);
}

/* ---- accessories ---- */

void parts_glasses(const CharPose *ps, int style, CharPartVec *out) {
    float S = ps->scale;
    /* both parts first: the second push may move the vector (a pointer
     * to the first taken before it would write into the old storage) */
    uint32_t first = out->len;
    new_part(out, MAT_GLASSES_FRAME, PART_RIGID);
    new_part(out, MAT_GLASSES_LENS, PART_RIGID);
    CharPart *fr = &out->data[first], *ln = &out->data[first + 1];
    float zf = fmaxf(ps->land[L_NOSE_BRIDGE].z, ps->joint[J_EYE_L].z + ps->eye_radius) + 0.009f * S;
    enum { N = 28 };
    KlyVec3 inner[2], outer[2];
    for (int s = 0; s < 2; ++s) {
        KlyVec3 e = ps->joint[s ? J_EYE_R : J_EYE_L];
        KlyVec3 c = kly_v3(e.x, e.y - 0.001f * S, zf);
        KlyVec3 loop[N];
        float rad[N + 1];
        for (int i = 0; i < N; ++i) {
            float a = 2.0f * KLY_PI * (float)i / (float)N, ca = cm_cos(a), sa = cm_sin(a);
            float rx = 0.0215f * S, ry = 0.0195f * S;
            if (style == KLY_CHAR_GLASSES_RECT) {
                /* superellipse */
                float px = cm_pow(fabsf(ca), 0.4f), py = cm_pow(fabsf(sa), 0.4f);
                ca = ca < 0 ? -px : px;
                sa = sa < 0 ? -py : py;
                rx = 0.026f * S, ry = 0.0175f * S;
            }
            loop[i] = kly_v3(c.x + ca * rx, c.y + sa * ry, c.z - 0.004f * S * ca * ca);
            rad[i] = 0.0015f * S;
        }
        rad[N] = rad[0];
        tube_impl(fr, loop, rad, N, 6, 1.0f, kly_v3(0, 0, 1), false, true, false, J_HEAD, kly_v2(0, 0), kly_v2(1, 1));
        /* lens: a fan inside the frame */
        uint32_t ci = part_vertex(ln, kly_v3(c.x, c.y, c.z + 0.001f * S), kly_v2(0.5f, 0.5f), J_HEAD);
        for (int i = 0; i < N; ++i) part_vertex(ln, loop[i], kly_v2(0.5f, 0.5f), J_HEAD);
        for (int i = 0; i < N; ++i) part_tri(ln, ci, ci + 1 + (uint32_t)i, ci + 1 + (uint32_t)((i + 1) % N));
        bool left = s == 0;
        /* inner = towards the nose, outer = towards the ear */
        int i_in = left ? N / 2 : 0, i_out = left ? 0 : N / 2;
        inner[s] = loop[i_in];
        outer[s] = loop[i_out];
    }
    /* bridge */
    {
        KlyVec3 mid = kly_v3(0.0f, 0.5f * (inner[0].y + inner[1].y) + 0.006f * S, zf + 0.002f * S);
        KlyVec3 pts[3] = { inner[0], mid, inner[1] };
        float r[3] = { 0.0015f * S, 0.0015f * S, 0.0015f * S };
        part_tube(fr, pts, r, 3, 6, 1.0f, kly_v3(0, 0, 1), true, J_HEAD, kly_v2(0, 0), kly_v2(1, 1));
    }
    /* temples, back over the ears */
    for (int s = 0; s < 2; ++s) {
        float side = s ? -1.0f : 1.0f;
        KlyVec3 ear = ps->land[s ? L_EAR_R : L_EAR_L];
        KlyVec3 o = outer[s];
        KlyVec3 pts[5] = {
            o,
            kly_v3(o.x + side * 0.006f * S, o.y + 0.001f * S, o.z - 0.012f * S),
            kly_v3(ear.x + side * 0.004f * S, 0.5f * (o.y + ear.y) + 0.008f * S, 0.5f * (o.z + ear.z)),
            kly_v3(ear.x + side * 0.001f * S, ear.y + 0.014f * S, ear.z - 0.002f * S),
            kly_v3(ear.x - side * 0.004f * S, ear.y - 0.004f * S, ear.z - 0.016f * S),
        };
        float r[5] = { 0.0014f * S, 0.0014f * S, 0.0013f * S, 0.0013f * S, 0.0012f * S };
        part_tube(fr, pts, r, 5, 6, 1.0f, kly_v3(0, 1, 0), true, J_HEAD, kly_v2(0, 0), kly_v2(1, 1));
    }
    part_normals(fr);
    part_normals(ln);
}

void parts_hearing_aids(const CharPose *ps, int which, CharPartVec *out) {
    float S = ps->scale;
    CharPart *p = new_part(out, MAT_HEARING, PART_RIGID);
    for (int s = 0; s < 2; ++s) {
        bool want = which == KLY_CHAR_HEARING_BOTH || (s == 0 && which == KLY_CHAR_HEARING_LEFT) ||
                    (s == 1 && which == KLY_CHAR_HEARING_RIGHT);
        if (!want) continue;
        float side = s ? -1.0f : 1.0f;
        KlyVec3 ear = ps->land[s ? L_EAR_R : L_EAR_L];
        /* behind-the-ear body */
        KlyVec3 body[4] = {
            kly_v3_add(ear, kly_v3(side * 0.002f * S, 0.016f * S, -0.014f * S)),
            kly_v3_add(ear, kly_v3(side * 0.003f * S, 0.006f * S, -0.019f * S)),
            kly_v3_add(ear, kly_v3(side * 0.003f * S, -0.006f * S, -0.019f * S)),
            kly_v3_add(ear, kly_v3(side * 0.002f * S, -0.014f * S, -0.015f * S)),
        };
        float r[4] = { 0.0035f * S, 0.0045f * S, 0.0045f * S, 0.0035f * S };
        part_tube(p, body, r, 4, 8, 0.7f, kly_v3(0, 0, 1), true, J_HEAD, kly_v2(0, 0), kly_v2(1, 1));
        /* tube over the ear into the canal */
        KlyVec3 wire[4] = {
            body[0],
            kly_v3_add(ear, kly_v3(side * 0.004f * S, 0.022f * S, -0.004f * S)),
            kly_v3_add(ear, kly_v3(side * 0.002f * S, 0.012f * S, 0.008f * S)),
            kly_v3_add(ear, kly_v3(-side * 0.004f * S, 0.001f * S, 0.006f * S)),
        };
        float wr[4] = { 0.0009f * S, 0.0009f * S, 0.0009f * S, 0.0016f * S };
        part_tube(p, wire, wr, 4, 6, 1.0f, kly_v3(0, 1, 0), true, J_HEAD, kly_v2(0, 0), kly_v2(1, 1));
    }
    part_normals(p);
}

/* ---- prostheses ---- */

static void prosthetic_hand(CharPart *p, const CharPose *ps, int o, float S) {
    KlyVec3 w = ps->joint[J_HAND_L + o], m = ps->joint[J_MIDDLE1_L + o];
    KlyVec3 ax = kly_v3_norm(kly_v3_sub(m, w));
    KlyVec3 wd = kly_v3_norm(kly_v3_sub(kly_v3(0, 0, 1), kly_v3_scale(ax, ax.z)));
    KlyVec3 th = kly_v3_cross(ax, wd);
    blob(p, kly_v3_add(w, kly_v3_scale(ax, 0.055f * S)), wd, th, ax, kly_v3(0.040f * S, 0.014f * S, 0.058f * S), J_HAND_L + o);
    segment(p, ps->joint[J_THUMB1_L + o], ps->joint[J_THUMB3_L + o], 0.010f * S, 0.009f * S, J_THUMB1_L + o);
    segment(p, kly_v3_sub(w, kly_v3_scale(ax, 0.03f * S)), kly_v3_add(w, kly_v3_scale(ax, 0.012f * S)), 0.027f * S,
            0.025f * S, J_FOREARM_L + o);
}

static void prosthetic_foot(CharPart *p, const CharPose *ps, int o, float S, bool left) {
    KlyVec3 a = ps->joint[J_FOOT_L + o];
    KlyVec3 heel = ps->land[left ? L_HEEL_L : L_HEEL_R], tip = ps->land[left ? L_TOETIP_L : L_TOETIP_R];
    KlyVec3 c = kly_v3(0.5f * (heel.x + tip.x), 0.030f * S, 0.5f * (heel.z + tip.z));
    float len = 0.5f * kly_v3_dist(heel, tip);
    blob(p, c, kly_v3(1, 0, 0), kly_v3(0, 1, 0), kly_v3(0, 0, 1), kly_v3(0.040f * S, 0.030f * S, len), J_FOOT_L + o);
    segment(p, kly_v3_add(a, kly_v3(0, 0.09f * S, 0)), kly_v3_add(a, kly_v3(0, -0.01f * S, 0)), 0.035f * S, 0.03f * S,
            J_LEG_L + o);
}

void parts_prosthesis(const CharPose *ps, int limb, int cut, CharPartVec *out) {
    float S = ps->scale;
    CharPart *p = new_part(out, MAT_PROSTHETIC + limb, PART_RIGID);
    bool left = limb == KLY_CHAR_ARM_LEFT || limb == KLY_CHAR_LEG_LEFT;
    if (limb <= KLY_CHAR_ARM_RIGHT) {
        int o = left ? 0 : J_SIDE_OFFSET;
        KlyVec3 sh = ps->joint[J_ARM_L + o], el = ps->joint[J_FOREARM_L + o], wr = ps->joint[J_HAND_L + o];
        KlyVec3 ua = kly_v3_norm(kly_v3_sub(el, sh));
        if (cut == KLY_CHAR_LIMB_ROOT) {
            blob(p, sh, kly_v3(1, 0, 0), kly_v3(0, 1, 0), kly_v3(0, 0, 1), kly_v3(0.05f * S, 0.05f * S, 0.05f * S),
                 J_SHOULDER_L + o);
            segment(p, sh, el, 0.016f * S, 0.014f * S, J_ARM_L + o);
        } else if (cut == KLY_CHAR_LIMB_MIDDLE) {
            segment(p, kly_v3_sub(el, kly_v3_scale(ua, 0.06f * S)), kly_v3_add(el, kly_v3_scale(ua, 0.012f * S)), 0.045f * S,
                    0.040f * S, J_ARM_L + o);
        }
        if (cut == KLY_CHAR_LIMB_ROOT || cut == KLY_CHAR_LIMB_MIDDLE) {
            blob(p, el, kly_v3(1, 0, 0), kly_v3(0, 1, 0), kly_v3(0, 0, 1), kly_v3(0.02f * S, 0.02f * S, 0.02f * S),
                 J_FOREARM_L + o);
            segment(p, el, wr, 0.013f * S, 0.012f * S, J_FOREARM_L + o);
        }
        prosthetic_hand(p, ps, o, S);
    } else {
        int o = left ? 0 : J_LEG_OFFSET;
        KlyVec3 hip = ps->joint[J_UPLEG_L + o], kn = ps->joint[J_LEG_L + o], an = ps->joint[J_FOOT_L + o];
        KlyVec3 th = kly_v3_norm(kly_v3_sub(kn, hip));
        if (cut == KLY_CHAR_LIMB_ROOT) {
            blob(p, hip, kly_v3(1, 0, 0), kly_v3(0, 1, 0), kly_v3(0, 0, 1), kly_v3(0.075f * S, 0.06f * S, 0.075f * S),
                 J_HIPS);
            segment(p, hip, kn, 0.02f * S, 0.017f * S, J_UPLEG_L + o);
        } else if (cut == KLY_CHAR_LIMB_MIDDLE) {
            segment(p, kly_v3_sub(kn, kly_v3_scale(th, 0.09f * S)), kly_v3_add(kn, kly_v3_scale(th, 0.015f * S)), 0.062f * S,
                    0.055f * S, J_UPLEG_L + o);
        }
        if (cut == KLY_CHAR_LIMB_ROOT || cut == KLY_CHAR_LIMB_MIDDLE) {
            blob(p, kn, kly_v3(1, 0, 0), kly_v3(0, 1, 0), kly_v3(0, 0, 1), kly_v3(0.03f * S, 0.03f * S, 0.03f * S), J_LEG_L + o);
            segment(p, kn, an, 0.016f * S, 0.015f * S, J_LEG_L + o);
        }
        prosthetic_foot(p, ps, o, S, left);
    }
    part_normals(p);
}

/* ---- anatomy part (only reached when nudity is allowed) ---- */

void parts_genital(const CharPose *ps, int variant, float size, CharPartVec *out) {
    float S = ps->scale;
    const ChartRect *cr = &char_chart_rects[CH_CAPS];
    KlyVec2 uv = kly_v2(0.5f * (cr->u0 + cr->u1), 0.5f * (cr->v0 + cr->v1));
    CharPart *p = new_part(out, MAT_SKIN, PART_RIGID);
    static const float lens[3] = { 0.070f, 0.060f, 0.080f }, rads[3] = { 0.0140f, 0.0160f, 0.0130f };
    int vi = variant < 0 ? 0 : variant > 2 ? 2 : variant;
    float k = 1.0f + 0.25f * cm_clamp(size, -1.0f, 1.0f);
    KlyVec3 base = ps->land[L_PUBIS];
    KlyVec3 d = kly_v3_norm(kly_v3(0, -0.85f, 0.5f));
    KlyVec3 pts[4];
    float r[4];
    for (int i = 0; i < 4; ++i) {
        float t = (float)i / 3.0f;
        pts[i] = kly_v3_add(base, kly_v3_scale(d, (-0.012f + t * lens[vi] * k) * S));
        r[i] = rads[vi] * k * S * (1.0f - 0.12f * t);
    }
    part_tube(p, pts, r, 4, 12, 1.0f, kly_v3(1, 0, 0), true, J_HIPS, uv, uv);
    blob(p, kly_v3_add(base, kly_v3(0, -0.030f * S * k, -0.006f * S)), kly_v3(1, 0, 0), kly_v3(0, 1, 0), kly_v3(0, 0, 1),
         kly_v3(0.024f * S * k, 0.022f * S * k, 0.018f * S * k), J_HIPS);
    for (uint32_t i = 0; i < p->uv.len; ++i) p->uv.data[i] = uv;
    part_normals(p);
}
