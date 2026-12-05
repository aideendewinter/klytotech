/* The template mesh: the cage subdivided twice (all quads), fitted to the
 * body field, made exactly mirror-symmetric, with a UV atlas and smooth
 * skin weights. base_fit refits it to any body, which is how every morph
 * target is made: deform by the skeleton change (linear blend skinning
 * with the template's weights), then project each vertex along its normal
 * onto the target body's surface. Analytic regions (eye sockets, the
 * mouth interior) follow their landmarks instead of the field. */
#include "character_internal.h"

#include <math.h>

/* ---- adjacency ---- */

typedef struct Adj {
    uint32_t *start, *list; /* vertex -> neighbours */
} Adj;

static void adj_build(uint32_t nv, uint32_t nf, const uint32_t *quads, Adj *a) {
    uint32_t *cnt = kly_calloc(nv + 1, sizeof(uint32_t));
    for (uint32_t f = 0; f < nf; ++f)
        for (int k = 0; k < 4; ++k) cnt[quads[4 * f + k]] += 2;
    a->start = kly_calloc(nv + 1, sizeof(uint32_t));
    for (uint32_t v = 0; v < nv; ++v) a->start[v + 1] = a->start[v] + cnt[v];
    a->list = kly_alloc(sizeof(uint32_t) * (a->start[nv] ? a->start[nv] : 1));
    memset(cnt, 0, sizeof(uint32_t) * (nv + 1));
    for (uint32_t f = 0; f < nf; ++f)
        for (int k = 0; k < 4; ++k) {
            uint32_t v = quads[4 * f + k];
            uint32_t p = quads[4 * f + (k + 3) % 4], n = quads[4 * f + (k + 1) % 4];
            a->list[a->start[v] + cnt[v]++] = p;
            a->list[a->start[v] + cnt[v]++] = n;
        }
    kly_free(cnt);
}

static void adj_free(Adj *a) {
    kly_free(a->start);
    kly_free(a->list);
}

/* ---- vertex masks ---- */

#define HAND_MASK (GB(G_HAND_L) | GB(G_HAND_R))

static uint32_t part_mask(int part) {
    switch (part) {
    case G_TORSO: return GB(G_TORSO) | GB(G_NECK) | GB(G_ARM_L) | GB(G_ARM_R) | GB(G_LEG_L) | GB(G_LEG_R);
    case G_NECK: return GB(G_NECK) | GB(G_TORSO) | GB(G_HEAD);
    case G_HEAD: return GB(G_HEAD) | GB(G_NECK) | GB(G_NOSE) | GB(G_EAR_L) | GB(G_EAR_R);
    case G_ARM_L: return GB(G_ARM_L) | GB(G_TORSO) | GB(G_HAND_L);
    case G_ARM_R: return GB(G_ARM_R) | GB(G_TORSO) | GB(G_HAND_R);
    case G_HAND_L:
        return GB(G_HAND_L) | GB(G_ARM_L) | GB(G_THUMB_L) | GB(G_INDEX_L) | GB(G_MIDDLE_L) | GB(G_RING_L) | GB(G_PINKY_L);
    case G_HAND_R:
        return GB(G_HAND_R) | GB(G_ARM_R) | GB(G_THUMB_R) | GB(G_INDEX_R) | GB(G_MIDDLE_R) | GB(G_RING_R) | GB(G_PINKY_R);
    case G_LEG_L: return GB(G_LEG_L) | GB(G_TORSO) | GB(G_FOOT_L);
    case G_LEG_R: return GB(G_LEG_R) | GB(G_TORSO) | GB(G_FOOT_R);
    case G_FOOT_L: return GB(G_FOOT_L) | GB(G_LEG_L);
    case G_FOOT_R: return GB(G_FOOT_R) | GB(G_LEG_R);
    default:
        if (part >= G_THUMB_L && part <= G_PINKY_L) return GB(part) | GB(G_HAND_L);
        if (part >= G_THUMB_R && part <= G_PINKY_R) return GB(part) | GB(G_HAND_R);
        return GB(part);
    }
}

int8_t *leg_sides(const CharBase *b) {
    uint32_t *mk = vertex_masks(b);
    int8_t *s = kly_calloc(b->nv, 1);
    for (uint32_t v = 0; v < b->nv; ++v) {
        bool l = (mk[v] & GB(G_LEG_L)) != 0, r = (mk[v] & GB(G_LEG_R)) != 0;
        s[v] = (int8_t)(l && !r ? 1 : r && !l ? -1 : 0);
    }
    kly_free(mk);
    return s;
}

uint32_t *vertex_masks(const CharBase *b) {
    uint32_t *mk = kly_calloc(b->nv, sizeof(uint32_t));
    for (uint32_t f = 0; f < b->nf; ++f) {
        uint32_t m = part_mask(b->ftag[f].part);
        for (int k = 0; k < 4; ++k) mk[b->quads[4 * f + k]] |= m;
    }
    return mk;
}

/* ---- projection onto a body ---- */

#define CAND_MAX 96

typedef struct Cands {
    uint8_t n;
    uint8_t idx[CAND_MAX];
} Cands;

static void cands_for(const CharBody *bd, KlyVec3 p, uint32_t mask, float reach, Cands *c) {
    c->n = 0;
    for (uint32_t i = 0; i < bd->prim_count && c->n < CAND_MAX; ++i) {
        const Prim *pr = &bd->prims[i];
        if (!(mask & GB(pr->group))) continue;
        if (kly_v3_dist(p, pr->bc) - pr->br > reach) continue;
        c->idx[c->n++] = (uint8_t)i;
    }
}

static float cand_sdf(const CharBody *bd, const Cands *c, KlyVec3 p) {
    float d = 1e9f;
    for (uint32_t i = 0; i < c->n; ++i) {
        const Prim *pr = &bd->prims[c->idx[i]];
        float lb = kly_v3_dist(p, pr->bc) - pr->br;
        if (pr->op) {
            if (lb > -d + pr->k + 0.005f) continue;
            float x = char_prim_sdf(pr, p), nd = -d;
            float h = pr->k - fabsf(nd - x);
            if (h <= 0) nd = nd < x ? nd : x;
            else {
                h /= pr->k;
                nd = (nd < x ? nd : x) - h * h * pr->k * 0.25f;
            }
            d = -nd;
            continue;
        }
        if (lb > d + pr->k + 0.005f) continue;
        float x = char_prim_sdf(pr, p);
        float h = pr->k - fabsf(d - x);
        if (h <= 0) d = d < x ? d : x;
        else {
            h /= pr->k;
            d = (d < x ? d : x) - h * h * pr->k * 0.25f;
        }
    }
    return d;
}

/* Moves p along n onto the zero set; false if no root nearby. `local`:
 * the root along the normal only when it is about as near as the field's
 * distance says the surface is, else the nearest surface point (the
 * hands: a vertex deep in the palm, where the thumb's tube leaves the
 * side of the hand and the subdivided root sinks into it, has a normal
 * along the palm, and the root along it is the hand's far side, centimetres
 * away: the fitted root folded through the hand). */
static bool project(const CharBody *bd, const Cands *c, KlyVec3 p, KlyVec3 n, bool local, KlyVec3 *out) {
    if (!c->n) return false;
    float t0 = 0, f0 = cand_sdf(bd, c, p), depth = fabsf(f0);
    if (fabsf(f0) < 1e-6f) {
        *out = p;
        return true;
    }
    float t1 = -f0, f1 = cand_sdf(bd, c, kly_v3_add(p, kly_v3_scale(n, t1)));
    for (int it = 0; it < 12; ++it) {
        if (fabsf(f1) < 2e-6f) break;
        float den = f1 - f0;
        float t2 = fabsf(den) > 1e-12f ? t1 - f1 * (t1 - t0) / den : t1 - f1;
        float step = cm_clamp(t2 - t1, -0.02f, 0.02f);
        t0 = t1;
        f0 = f1;
        t1 = t1 + step;
        f1 = cand_sdf(bd, c, kly_v3_add(p, kly_v3_scale(n, t1)));
    }
    if (fabsf(f1) <= 5e-4f && fabsf(t1) <= 0.06f && (!local || fabsf(t1) <= 2.0f * depth + 0.003f)) {
        *out = kly_v3_add(p, kly_v3_scale(n, t1));
        return true;
    }
    /* no root along the normal: walk to the nearest surface point */
    KlyVec3 q = p;
    for (int it = 0; it < 16; ++it) {
        float f = cand_sdf(bd, c, q);
        if (fabsf(f) < 2e-6f) break;
        const float h = 2e-4f;
        KlyVec3 g = kly_v3(cand_sdf(bd, c, kly_v3(q.x + h, q.y, q.z)) - cand_sdf(bd, c, kly_v3(q.x - h, q.y, q.z)),
                           cand_sdf(bd, c, kly_v3(q.x, q.y + h, q.z)) - cand_sdf(bd, c, kly_v3(q.x, q.y - h, q.z)),
                           cand_sdf(bd, c, kly_v3(q.x, q.y, q.z + h)) - cand_sdf(bd, c, kly_v3(q.x, q.y, q.z - h)));
        float gl = kly_v3_len(g);
        if (gl < 1e-9f) break;
        q = kly_v3_sub(q, kly_v3_scale(g, f / gl));
    }
    if (fabsf(cand_sdf(bd, c, q)) > 5e-4f || kly_v3_dist(q, p) > 0.06f) return false;
    *out = q;
    return true;
}

/* ---- skeleton deformation between bodies ---- */

typedef struct BoneXf {
    KlyVec3 h0, h1, d0;
    KlyQuat r;
    float s;
} BoneXf;

static void bone_xforms(const CharBody *from, const CharBody *to, BoneXf *x) {
    for (int j = 0; j < J_COUNT; ++j) {
        KlyVec3 a0 = kly_v3_sub(from->tail[j], from->joint[j]), a1 = kly_v3_sub(to->tail[j], to->joint[j]);
        float l0 = kly_v3_len(a0), l1 = kly_v3_len(a1);
        x[j].h0 = from->joint[j];
        x[j].h1 = to->joint[j];
        x[j].d0 = l0 > 1e-6f ? kly_v3_scale(a0, 1.0f / l0) : kly_v3(0, 1, 0);
        x[j].r = (l0 > 1e-6f && l1 > 1e-6f) ? cm_quat_between(x[j].d0, kly_v3_scale(a1, 1.0f / l1)) : kly_quat_identity();
        x[j].s = (l0 > 1e-6f && l1 > 1e-6f) ? l1 / l0 : 1.0f;
    }
}

static KlyVec3 bone_apply(const BoneXf *x, KlyVec3 p) {
    KlyVec3 q = kly_v3_sub(p, x->h0);
    float ax = kly_v3_dot(q, x->d0);
    /* stretch along the bone only between its ends */
    float stretch = (x->s - 1.0f) * cm_clamp(ax, 0.0f, 1e9f);
    q = kly_v3_add(q, kly_v3_scale(x->d0, stretch));
    return kly_v3_add(x->h1, kly_quat_rotate(x->r, q));
}

static void deform(const CharBase *b, const BoneXf *x, uint32_t v, KlyVec3 p0, KlyVec3 n0, KlyVec3 *p, KlyVec3 *n) {
    KlyVec3 ps = kly_v3(0, 0, 0), ns = kly_v3(0, 0, 0);
    for (int k = 0; k < 4; ++k) {
        float w = b->sw[v][k];
        if (w <= 0) continue;
        const BoneXf *bx = &x[b->sj[v][k]];
        ps = kly_v3_add(ps, kly_v3_scale(bone_apply(bx, p0), w));
        ns = kly_v3_add(ns, kly_v3_scale(kly_quat_rotate(bx->r, n0), w));
    }
    *p = ps;
    *n = kly_v3_norm(ns);
}

/* Analytic vertices: eye sockets follow the eye, the mouth interior its
 * landmarks. */
static int fixed_region(const CharBase *b, uint32_t v, KlyVec3 p) {
    float dl = kly_v3_dist(p, b->body0.joint[J_EYE_L]), dr = kly_v3_dist(p, b->body0.joint[J_EYE_R]);
    float lim = b->body0.eye_radius * 1.6f;
    if (dl < lim) return 1;
    if (dr < lim) return 2;
    if (kly_v3_dist(p, b->body0.land[L_NOSE_TIP]) < 0.022f) return 4;
    return 3;
}

static KlyVec3 fixed_place(const CharBody *from, const CharBody *to, int region, KlyVec3 p) {
    if (region == 1 || region == 2) {
        int j = region == 1 ? J_EYE_L : J_EYE_R;
        float s = to->eye_radius / from->eye_radius;
        return kly_v3_add(to->joint[j], kly_v3_scale(kly_v3_sub(p, from->joint[j]), s));
    }
    if (region == 4) {
        /* the nostrils follow the nose's tip, scaled with the head */
        float hs = kly_v3_dist(to->land[L_HEAD_TOP], to->land[L_CHIN]) / kly_v3_dist(from->land[L_HEAD_TOP], from->land[L_CHIN]);
        return kly_v3_add(to->land[L_NOSE_TIP], kly_v3_scale(kly_v3_sub(p, from->land[L_NOSE_TIP]), hs));
    }
    KlyVec3 m0 = from->land[L_MOUTH], m1 = to->land[L_MOUTH];
    float w0 = from->land[L_MOUTH_L].x - from->land[L_MOUTH_R].x, w1 = to->land[L_MOUTH_L].x - to->land[L_MOUTH_R].x;
    KlyVec3 q = kly_v3_sub(p, m0);
    q.x *= w0 > 1e-6f ? w1 / w0 : 1.0f;
    /* the head may also have moved or scaled */
    float hs = kly_v3_dist(to->land[L_HEAD_TOP], to->land[L_CHIN]) / kly_v3_dist(from->land[L_HEAD_TOP], from->land[L_CHIN]);
    q.y *= hs;
    q.z *= hs;
    return kly_v3_add(m1, q);
}

/* Which landmark the skin round the eyes and the mouth follows (1 the
 * left eye, 2 the right, 3 the mouth; | 4 a lid's own vertex) and how much
 * (1 on the lids and the lips' red, fading to 0 over the skin round them). */
static void face_follow(const CharBase *b, uint8_t *follow, float *w) {
    const CharBody *bd = &b->body0;
    float er = bd->eye_radius, hw = bd->land[L_MOUTH_L].x - bd->land[L_MOUTH].x;
    KlyVec3 m = bd->land[L_MOUTH];
    uint8_t *head = kly_calloc(b->nv, 1);
    for (uint32_t f = 0; f < b->nf; ++f) {
        const FaceTag *t = &b->ftag[f];
        bool hd = t->part == G_HEAD || t->part == G_NOSE;
        for (int k = 0; k < 4; ++k) {
            uint32_t v = b->quads[4 * f + k];
            if (hd) head[v] = 1;
            if (t->flags & (FL_LID_UPPER | FL_LID_LOWER)) follow[v] |= 4;
        }
    }
    for (uint32_t v = 0; v < b->nv; ++v) {
        if (!head[v]) {
            follow[v] = 0;
            continue;
        }
        KlyVec3 p = b->v0[v];
        float dl = kly_v3_dist(p, bd->joint[J_EYE_L]), dr = kly_v3_dist(p, bd->joint[J_EYE_R]);
        int side = dl < dr ? 1 : 2;
        KlyVec3 e = bd->joint[side == 1 ? J_EYE_L : J_EYE_R];
        float we = p.z > e.z - 0.6f * er ? cm_smoothstep(2.3f, 1.45f, fminf(dl, dr) / er) : 0.0f;
        float dx = p.x / (1.15f * hw), dy = (p.y - m.y) / 0.012f;
        float wm = p.z > m.z - 0.03f ? cm_smoothstep(2.2f, 1.0f, sqrtf(dx * dx + dy * dy)) : 0.0f;
        if (follow[v] & 4) we = 1.0f;
        if (we >= wm && we > 0) follow[v] = (uint8_t)((follow[v] & 4) | side), w[v] = we;
        else if (wm > 0) follow[v] = 3, w[v] = wm;
        else follow[v] = 0;
    }
    kly_free(head);
}

/* A lid vertex out from its eye (region 1 or 2) through p onto the
 * surface of `to`: the lids lie round the eye, the margin a step in from
 * the lid's sphere. */
static KlyVec3 lid_place(const CharBody *to, int region, KlyVec3 p, uint32_t mask) {
    KlyVec3 e = to->joint[region == 1 ? J_EYE_L : J_EYE_R];
    KlyVec3 d = kly_v3_sub(p, e);
    float len = kly_v3_len(d);
    if (len < 1e-6f) return p;
    /* the surface along the ray within a few millimetres of where the lid
     * follows the eye to (a fuller cheek or brow further out along the ray
     * is not the lid's) */
    KlyVec3 u = kly_v3_scale(d, 1.0f / len), o;
    float reach = 0.004f;
    KlyVec3 from = kly_v3_add(e, kly_v3_scale(u, fmaxf(len - reach, 0.0f)));
    if (body_sdf(to, from, mask) < 0 && body_ray(to, from, u, mask, 2.0f * reach, &o)) return o;
    /* swallowed by a fuller cheek or brow: onto its nearest surface (out
     * along the field's gradient, so the lid's rings keep their spacing and
     * roll into the cheek's rather than stacking on it along the eye's
     * rays, which left a bump there), the lid tucked under it */
    float sd = body_sdf(to, p, mask);
    if (sd < 0) {
        KlyVec3 q = p;
        for (int it = 0; it < 4 && sd < -1e-5f; ++it) {
            KlyVec3 g = body_sdf_grad(to, q, mask);
            float gl = kly_v3_len(g);
            if (gl < 1e-6f) break;
            q = kly_v3_sub(q, kly_v3_scale(g, sd / (gl * gl)));
            sd = body_sdf(to, q, mask);
        }
        if (fabsf(sd) < 2e-4f && kly_v3_dist(q, p) < 0.012f && kly_v3_dot(kly_v3_sub(q, p), u) >= 0) return q;
        if (body_ray(to, p, u, mask, 0.012f, &o)) return o;
    }
    return p;
}

static bool bone_same(const CharBody *a, const CharBody *b, int j) {
    return !memcmp(&a->joint[j], &b->joint[j], sizeof(KlyVec3)) && !memcmp(&a->tail[j], &b->tail[j], sizeof(KlyVec3));
}

static void smooth_toes(const CharBase *b, const CharBody *bd, KlyVec3 *P);
static void smooth_lower_lids(const CharBase *b, const CharBody *bd, KlyVec3 *P);
static void smooth_thumbs(const CharBase *b, const CharBody *bd, KlyVec3 *P);

void base_fit_ex(const CharBase *b, const CharBody *to, const KlyVec3 *ref, KlyVec3 *out) {
    BoneXf x[J_COUNT];
    bone_xforms(&b->body0, to, x);
    bool same[J_COUNT];
    for (int j = 0; j < J_COUNT; ++j) same[j] = bone_same(&b->body0, to, j);
    /* primitives that differ between the bodies (both versions' bounds) */
    KlyVec3 cc[2 * BODY_MAX_PRIMS];
    float cr[2 * BODY_MAX_PRIMS];
    uint32_t nch = 0;
    uint32_t n0 = b->body0.prim_count, n1 = to->prim_count, nmax = n0 > n1 ? n0 : n1;
    for (uint32_t i = 0; i < nmax; ++i) {
        bool in0 = i < n0, in1 = i < n1;
        if (in0 && in1 && char_prim_equal(&b->body0.prims[i], &to->prims[i])) continue;
        if (in0) cc[nch] = b->body0.prims[i].bc, cr[nch++] = b->body0.prims[i].br;
        if (in1) cc[nch] = to->prims[i].bc, cr[nch++] = to->prims[i].br;
    }
    bool fixed_same = !memcmp(b->body0.joint, to->joint, sizeof to->joint) &&
                      !memcmp(b->body0.land, to->land, sizeof to->land) && b->body0.eye_radius == to->eye_radius;
    /* the skin round the eyes and the mouth follows them (the lids and
     * the lips wholly, fading out over the skin round them) before it is
     * fitted: the eyes and the mouth move on the face, not with the head's
     * bone, and the margins (the eye's rim, the line where the lips meet)
     * are placed from them */
    uint8_t *follow = kly_calloc(b->nv, 1);
    float *follow_w = kly_calloc(b->nv, sizeof(float));
    face_follow(b, follow, follow_w);
    KlyVec3 *n0v = kly_alloc(sizeof(KlyVec3) * b->nv);
    char_vertex_normals(b->nv, b->v0, b->nf, b->quads, n0v);
    uint32_t *mk = vertex_masks(b);
    /* the toes are smoothed again only where the fit moved the feet (the
     * reference's are smoothed already: smoothing them twice would give
     * every target that leaves the feet alone a delta on the toes) */
    const uint32_t feet = GB(G_FOOT_L) | GB(G_FOOT_R);
    bool lids_fit = !ref;
    bool feet_fit = !ref || memcmp(&b->body0.land[L_TOETIP_L], &to->land[L_TOETIP_L], sizeof(KlyVec3)) != 0 ||
                    memcmp(&b->body0.land[L_TOETIP_R], &to->land[L_TOETIP_R], sizeof(KlyVec3)) != 0;
    /* the thumbs' roots likewise */
    const uint32_t hands = GB(G_HAND_L) | GB(G_HAND_R) | GB(G_THUMB_L) | GB(G_THUMB_R);
    bool hands_fit = !ref || memcmp(&b->body0.joint[J_THUMB1_L], &to->joint[J_THUMB1_L], sizeof(KlyVec3)) != 0 ||
                     memcmp(&b->body0.joint[J_THUMB1_R], &to->joint[J_THUMB1_R], sizeof(KlyVec3)) != 0;
    for (uint32_t v = 0; v < b->nv; ++v) {
        if (b->vfixed[v]) {
            out[v] = (ref && fixed_same) ? ref[v] : fixed_place(&b->body0, to, fixed_region(b, v, b->v0[v]), b->v0[v]);
            continue;
        }
        if (ref) {
            bool affected = follow_w[v] > 0 && !fixed_same;
            for (int k = 0; k < 4 && !affected; ++k)
                if (b->sw[v][k] > 0 && !same[b->sj[v][k]]) affected = true;
            for (uint32_t i = 0; i < nch && !affected; ++i)
                if (kly_v3_dist(b->v0[v], cc[i]) - cr[i] < 0.09f) affected = true;
            if (!affected) {
                out[v] = ref[v];
                continue;
            }
        }
        KlyVec3 p, n;
        feet_fit = feet_fit || (mk[v] & feet) != 0;
        hands_fit = hands_fit || (mk[v] & hands) != 0;
        deform(b, x, v, b->v0[v], n0v[v], &p, &n);
        if (follow_w[v] > 0) p = kly_v3_lerp(p, fixed_place(&b->body0, to, follow[v] & 3, b->v0[v]), follow_w[v]);
        if (follow[v] & 4) {
            lids_fit = true;
            /* a lid: out from the eye onto the surface, as the template's */
            out[v] = lid_place(to, follow[v] & 3, p, mk[v]);
            continue;
        }
        Cands c;
        cands_for(to, p, mk[v], 0.05f, &c);
        KlyVec3 q;
        out[v] = project(to, &c, p, n, (mk[v] & HAND_MASK) != 0, &q) ? q : p;
        /* the legs touch at the mid-plane rather than pass through each other */
        bool l = (mk[v] & GB(G_LEG_L)) != 0, r = (mk[v] & GB(G_LEG_R)) != 0;
        if (l != r) out[v].x = leg_contact_x(out[v].x, l ? 1 : -1, 1.0f);
    }
    kly_free(follow);
    kly_free(follow_w);
    kly_free(mk);
    kly_free(n0v);
    if (feet_fit) smooth_toes(b, to, out);
    if (lids_fit) smooth_lower_lids(b, to, out);
    if (hands_fit) smooth_thumbs(b, to, out);
}

void base_fit(const CharBase *b, const CharBody *to, KlyVec3 *out) { base_fit_ex(b, to, NULL, out); }

/* Taubin smoothing of P near the given centres (full weight inside 30% of
 * the radius, none beyond it). A large convex form grown from the
 * template (the chest form) leaves an apex where the template's grid
 * converges; smoothing removes it, so the clothed form and the garments
 * fitted over it stay round. Fixed (analytic) vertices don't move. */
void char_smooth_near(const CharBase *b, KlyVec3 *P, const KlyVec3 *centers, int nc, float radius, int iters, uint32_t mask,
                      float mu) {
    float *w = kly_calloc(b->nv, sizeof(float));
    uint32_t *mk = mask ? vertex_masks(b) : NULL;
    for (uint32_t v = 0; v < b->nv; ++v) {
        if (b->vfixed[v] || (mk && !(mk[v] & mask))) continue;
        float d = 1e9f;
        for (int c = 0; c < nc; ++c) d = fminf(d, kly_v3_dist(P[v], centers[c]));
        w[v] = cm_smoothstep(radius, radius * 0.3f, d);
    }
    /* neighbours: the other corners of each quad edge */
    uint32_t *start = kly_calloc(b->nv + 1, sizeof(uint32_t));
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int k = 0; k < 4; ++k) start[b->quads[4 * f + k] + 1] += 2;
    for (uint32_t v = 0; v < b->nv; ++v) start[v + 1] += start[v];
    uint32_t *nb = kly_alloc(sizeof(uint32_t) * (start[b->nv] + 1)), *fill = kly_calloc(b->nv, sizeof(uint32_t));
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int k = 0; k < 4; ++k) {
            uint32_t v = b->quads[4 * f + k];
            nb[start[v] + fill[v]++] = b->quads[4 * f + (k + 1) % 4];
            nb[start[v] + fill[v]++] = b->quads[4 * f + (k + 3) % 4];
        }
    KlyVec3 *q = kly_alloc(sizeof(KlyVec3) * b->nv);
    for (int it = 0; it < 2 * iters; ++it) {
        float lam = (it & 1) ? mu : 0.5f;
        memcpy(q, P, sizeof(KlyVec3) * b->nv);
        for (uint32_t v = 0; v < b->nv; ++v) {
            if (w[v] <= 0 || start[v + 1] == start[v]) continue;
            KlyVec3 avg = kly_v3(0, 0, 0);
            for (uint32_t i = start[v]; i < start[v + 1]; ++i) avg = kly_v3_add(avg, q[nb[i]]);
            avg = kly_v3_scale(avg, 1.0f / (float)(start[v + 1] - start[v]));
            P[v] = kly_v3_add(q[v], kly_v3_scale(kly_v3_sub(avg, q[v]), lam * w[v]));
        }
    }
    kly_free(q);
    kly_free(fill);
    kly_free(nb);
    kly_free(start);
    kly_free(w);
    kly_free(mk);
}

/* The toes: where the ball's primitive meets the foot and the toes the
 * field has creases that leave small folds in the fitted surface;
 * smoothing round the toes' roots removes them (a template-wide rule, so
 * every target agrees). */
/* Under the eyes: where the lower lid runs into the cheek, the lid's band
 * (placed out from the eye) and the cheek's rings (projected along their
 * normals) can meet at a small kink, more under a full cheek; smoothing
 * there lets the lid roll softly into the cheek (a template-wide rule,
 * so every target agrees; the fixed margins don't move). */
static void smooth_lower_lids(const CharBase *b, const CharBody *bd, KlyVec3 *P) {
    float r = bd->eye_radius;
    KlyVec3 c[2];
    for (int s = 0; s < 2; ++s) c[s] = kly_v3_add(bd->joint[s ? J_EYE_R : J_EYE_L], kly_v3(0, -1.45f * r, 0.75f * r));
    char_smooth_near(b, P, c, 2, 1.1f * r, 6, GB(G_HEAD), -0.53f);
}

static void smooth_toes(const CharBase *b, const CharBody *bd, KlyVec3 *P) {
    /* the ball of the foot and the toes' roots (the toes themselves keep
     * their forms and the grooves between them) */
    KlyVec3 c[2] = { kly_v3_add(bd->joint[J_TOE_L], kly_v3(0, 0.004f, -0.006f)), kly_v3_add(bd->joint[J_TOE_R], kly_v3(0, 0.004f, -0.006f)) };
    char_smooth_near(b, P, c, 2, 0.028f, 3, GB(G_FOOT_L) | GB(G_FOOT_R), -0.53f);
}

/* The thumbs' roots: the thumb leaves the side of the palm at a slant,
 * and where its tube meets the hand's the fitted surface crumples into
 * small folds on the back of the hand; smoothing around the root irons
 * them out (a template-wide rule, so every target agrees). */
static void smooth_thumbs(const CharBase *b, const CharBody *bd, KlyVec3 *P) {
    KlyVec3 c[4] = { bd->joint[J_THUMB1_L], bd->joint[J_THUMB1_R], bd->joint[J_THUMB2_L], bd->joint[J_THUMB2_R] };
    const uint32_t hands = GB(G_HAND_L) | GB(G_HAND_R) | GB(G_THUMB_L) | GB(G_THUMB_R);
    KlyVec3 *before = kly_alloc(sizeof(KlyVec3) * b->nv);
    memcpy(before, P, sizeof(KlyVec3) * b->nv);
    char_smooth_near(b, P, c, 4, 0.045f, 20, hands, -0.45f);
    /* The smoothing leaves the skin it moved a little off the field (a
     * millimetre or two over the root's curves): each such vertex goes
     * back onto it along the smoothed surface's normal, unless that would
     * turn a face round it by more than about 35 degrees from the smoothed
     * surface (where the field's crease would crumple the skin again: it
     * stays smoothed), in a few passes, each giving back the moves that
     * turned a face. */
    uint32_t *mk = vertex_masks(b);
    KlyVec3 *n = kly_alloc(sizeof(KlyVec3) * b->nv), *to = kly_alloc(sizeof(KlyVec3) * b->nv);
    char_vertex_normals(b->nv, P, b->nf, b->quads, n);
    uint8_t *mv = kly_calloc(b->nv, 1);
    for (uint32_t v = 0; v < b->nv; ++v) {
        to[v] = P[v];
        if (b->vfixed[v] || !(mk[v] & hands) || kly_v3_dist(P[v], before[v]) < 2e-4f) continue;
        Cands cs;
        cands_for(bd, P[v], mk[v], 0.05f, &cs);
        KlyVec3 q;
        if (!project(bd, &cs, P[v], n[v], true, &q) || kly_v3_dist(q, P[v]) > 0.004f) continue;
        to[v] = q, mv[v] = 1;
    }
    for (int pass = 0; pass < 4; ++pass) {
        bool undone = false;
        for (uint32_t f = 0; f < b->nf; ++f) {
            const uint32_t *qd = &b->quads[4 * f];
            bool any = mv[qd[0]] || mv[qd[1]] || mv[qd[2]] || mv[qd[3]];
            if (!any) continue;
            KlyVec3 a = kly_v3_cross(kly_v3_sub(P[qd[2]], P[qd[0]]), kly_v3_sub(P[qd[3]], P[qd[1]]));
            KlyVec3 e[4];
            for (int k = 0; k < 4; ++k) e[k] = mv[qd[k]] ? to[qd[k]] : P[qd[k]];
            KlyVec3 m = kly_v3_cross(kly_v3_sub(e[2], e[0]), kly_v3_sub(e[3], e[1]));
            float la = kly_v3_len(a), lm = kly_v3_len(m);
            if (la > 1e-12f && lm > 1e-12f && kly_v3_dot(a, m) >= 0.82f * la * lm) continue;
            for (int k = 0; k < 4; ++k)
                if (mv[qd[k]]) mv[qd[k]] = 0, undone = true;
        }
        if (!undone) break;
    }
    for (uint32_t v = 0; v < b->nv; ++v)
        if (mv[v]) P[v] = to[v];
    kly_free(mv);
    kly_free(to);
    kly_free(n);
    kly_free(mk);
    kly_free(before);
}

/* ---- symmetry ---- */

static void build_mirror(CharBase *b) {
    /* grid hash of quantised positions */
    KlyMap grid = { 0 };
    const float q = 2000.0f; /* 0.5 mm cells */
#define CELL_(x, y, z) (((uint64_t)(uint32_t)((int32_t)(x) + 0x100000) << 42) ^ ((uint64_t)(uint32_t)((int32_t)(y) + 0x100000) << 21) ^ (uint64_t)(uint32_t)((int32_t)(z) + 0x100000))
    uint32_t *next = kly_alloc(sizeof(uint32_t) * b->nv);
    for (uint32_t v = 0; v < b->nv; ++v) {
        KlyVec3 p = b->v0[v];
        uint64_t key = CELL_(floorf(p.x * q), floorf(p.y * q), floorf(p.z * q));
        uint64_t *head = kly_map_get_ptr(&grid, key);
        next[v] = head ? (uint32_t)*head : UINT32_MAX;
        kly_map_set(&grid, key, v);
    }
    for (uint32_t v = 0; v < b->nv; ++v) {
        KlyVec3 p = b->v0[v], m = kly_v3(-p.x, p.y, p.z);
        uint32_t best = v;
        float bd = 1e-3f;
        int cx = (int)floorf(m.x * q), cy = (int)floorf(m.y * q), cz = (int)floorf(m.z * q);
        for (int dz = -2; dz <= 2; ++dz)
            for (int dy = -2; dy <= 2; ++dy)
                for (int dx = -2; dx <= 2; ++dx) {
                    uint64_t h;
                    if (!kly_map_get(&grid, CELL_(cx + dx, cy + dy, cz + dz), &h)) continue;
                    for (uint32_t u = (uint32_t)h; u != UINT32_MAX; u = next[u]) {
                        float d = kly_v3_dist(b->v0[u], m);
                        if (d < bd || (d == bd && u < best)) {
                            bd = d;
                            best = u;
                        }
                    }
                }
        b->mirror[v] = best;
    }
#undef CELL_
    kly_free(next);
    kly_map_free(&grid);
}

static void symmetrize_positions(CharBase *b, KlyVec3 *p) {
    for (uint32_t v = 0; v < b->nv; ++v) {
        uint32_t m = b->mirror[v];
        if (m == v) p[v].x = 0;
        else if (p[v].x > 0 && b->mirror[m] == v) p[m] = kly_v3(-p[v].x, p[v].y, p[v].z);
    }
}

/* ---- UV atlas ---- */

const ChartRect char_chart_rects[CH_COUNT] = {
    [CH_TORSO] = { 0.005f, 0.005f, 0.495f, 0.395f },     [CH_HEAD] = { 0.505f, 0.005f, 0.995f, 0.295f },
    [CH_INNER] = { 0.405f, 0.905f, 0.495f, 0.995f },     [CH_ARM_L] = { 0.405f, 0.405f, 0.515f, 0.795f },
    [CH_ARM_R] = { 0.525f, 0.405f, 0.635f, 0.795f },     [CH_LEG_L] = { 0.005f, 0.405f, 0.195f, 0.995f },
    [CH_LEG_R] = { 0.205f, 0.405f, 0.395f, 0.995f },     [CH_HAND_L_TOP] = { 0.645f, 0.305f, 0.755f, 0.475f },
    [CH_HAND_L_BOT] = { 0.765f, 0.305f, 0.875f, 0.475f }, [CH_HAND_R_TOP] = { 0.645f, 0.485f, 0.755f, 0.655f },
    [CH_HAND_R_BOT] = { 0.765f, 0.485f, 0.875f, 0.655f }, [CH_FOOT_L_TOP] = { 0.885f, 0.305f, 0.995f, 0.655f },
    [CH_FOOT_L_BOT] = { 0, 0, 0, 0 },                     [CH_FOOT_R_TOP] = { 0.645f, 0.665f, 0.875f, 0.835f },
    [CH_FOOT_R_BOT] = { 0, 0, 0, 0 },                     [CH_CAPS] = { 0.885f, 0.665f, 0.995f, 0.835f },
};

static int face_chart(const CharBase *b, uint32_t f, KlyVec3 n) {
    const FaceTag *t = &b->ftag[f];
    switch (t->part) {
    case G_TORSO:
    case G_NECK: return CH_TORSO;
    case G_HEAD: return (t->flags & (FL_EYE_SOCKET | FL_MOUTH_IN | FL_NOSTRIL)) ? CH_INNER : CH_HEAD;
    case G_ARM_L: return CH_ARM_L;
    case G_ARM_R: return CH_ARM_R;
    case G_LEG_L: return CH_LEG_L;
    case G_LEG_R: return CH_LEG_R;
    case G_FOOT_L: return CH_FOOT_L_TOP; /* box-mapped islands */
    case G_FOOT_R: return CH_FOOT_R_TOP;
    default: break;
    }
    bool left = t->part >= G_HAND_L && t->part <= G_PINKY_L;
    const CharBody *bd = &b->body0;
    int o = left ? 0 : J_SIDE_OFFSET;
    KlyVec3 hax = kly_v3_norm(kly_v3_sub(bd->joint[J_HAND_L + o], bd->joint[J_FOREARM_L + o]));
    KlyVec3 hw = kly_v3_norm(kly_v3_sub(kly_v3(0, 0, 1), kly_v3_scale(hax, hax.z)));
    KlyVec3 pn = kly_v3_norm(kly_v3_cross(hw, hax));
    if (pn.y > 0) pn = kly_v3_neg(pn); /* palms face down in the A-pose */
    bool palm = kly_v3_dot(n, pn) > 0;
    if (left) return palm ? CH_HAND_L_BOT : CH_HAND_L_TOP;
    return palm ? CH_HAND_R_BOT : CH_HAND_R_TOP;
}

typedef struct ChartProj {
    int kind; /* 0 cylinder, 1 sphere, 2 planar, 3 box (islands by normal) */
    KlyVec3 o, a, f, s;
    float radius;
    bool flip;
} ChartProj;

static ChartProj chart_proj(const CharBase *b, int ch) {
    const CharBody *bd = &b->body0;
    ChartProj p = { 0 };
    p.radius = 0.1f;
    switch (ch) {
    case CH_TORSO:
        p.kind = 0, p.o = kly_v3(0, 0, -0.012f), p.a = kly_v3(0, 1, 0), p.f = kly_v3(0, 0, 1), p.radius = 0.14f;
        break;
    case CH_HEAD:
        p.kind = 1, p.o = bd->land[L_HEAD_CENTER], p.a = kly_v3(0, 1, 0), p.f = kly_v3(0, 0, 1), p.radius = 0.09f;
        break;
    case CH_ARM_L:
    case CH_ARM_R: {
        int o = ch == CH_ARM_L ? 0 : J_SIDE_OFFSET;
        p.kind = 0, p.o = bd->joint[J_ARM_L + o];
        p.a = kly_v3_norm(kly_v3_sub(bd->joint[J_HAND_L + o], p.o));
        p.f = kly_v3_norm(kly_v3(ch == CH_ARM_L ? 0.7071f : -0.7071f, 0.7071f, 0));
        p.radius = 0.04f;
        break;
    }
    case CH_LEG_L:
    case CH_LEG_R: {
        int o = ch == CH_LEG_L ? 0 : J_LEG_OFFSET;
        p.kind = 0, p.o = bd->joint[J_UPLEG_L + o];
        p.a = kly_v3_norm(kly_v3_sub(bd->joint[J_FOOT_L + o], p.o));
        p.f = kly_v3(ch == CH_LEG_L ? 1.0f : -1.0f, 0, 0);
        p.radius = 0.065f;
        break;
    }
    case CH_HAND_L_TOP:
    case CH_HAND_L_BOT:
    case CH_HAND_R_TOP:
    case CH_HAND_R_BOT: {
        int o = ch <= CH_HAND_L_BOT ? 0 : J_SIDE_OFFSET;
        p.kind = 2, p.o = bd->joint[J_HAND_L + o];
        p.a = kly_v3_norm(kly_v3_sub(bd->joint[J_MIDDLE1_L + o], p.o));
        p.f = kly_v3_norm(kly_v3_sub(kly_v3(0, 0, 1), kly_v3_scale(p.a, p.a.z)));
        p.flip = (ch == CH_HAND_L_BOT || ch == CH_HAND_R_BOT) != (o != 0);
        break;
    }
    case CH_FOOT_L_TOP:
    case CH_FOOT_L_BOT:
    case CH_FOOT_R_TOP:
    case CH_FOOT_R_BOT: {
        int o = ch <= CH_FOOT_L_BOT ? 0 : J_LEG_OFFSET;
        p.kind = 3, p.o = bd->joint[J_FOOT_L + o], p.a = kly_v3(0, 0, 1), p.f = kly_v3(1, 0, 0);
        break;
    }
    default: p.kind = 2, p.o = kly_v3(0, 0, 0), p.a = kly_v3(0, 1, 0), p.f = kly_v3(1, 0, 0); break;
    }
    p.s = kly_v3_cross(p.a, p.f);
    return p;
}

/* Raw (unscaled) chart coordinates: u along the surface, v along the axis. */
/* Box islands: the dominant axis of the face normal, 0..5 (+x -x +y -y +z -z). */
static int box_island(KlyVec3 n) {
    float ax = fabsf(n.x), ay = fabsf(n.y), az = fabsf(n.z);
    if (ax >= ay && ax >= az) return n.x >= 0 ? 0 : 1;
    if (ay >= az) return n.y >= 0 ? 2 : 3;
    return n.z >= 0 ? 4 : 5;
}

static KlyVec2 box_raw(KlyVec3 d, int island) {
    switch (island) {
    case 0: return kly_v2(-d.z, -d.y);
    case 1: return kly_v2(d.z, -d.y);
    case 2: return kly_v2(d.x, d.z);
    case 3: return kly_v2(d.x, -d.z);
    case 4: return kly_v2(d.x, -d.y);
    default: return kly_v2(-d.x, -d.y);
    }
}

#define HEAD_UV_FRONT 0.4f
#define HEAD_UV_MID 0.3f

static KlyVec2 chart_raw(const ChartProj *p, KlyVec3 x, float *angle) {
    KlyVec3 d = kly_v3_sub(x, p->o);
    if (p->kind == 2) {
        float u = kly_v3_dot(d, p->f), v = kly_v3_dot(d, p->a);
        *angle = 0;
        return kly_v2(p->flip ? -u : u, v);
    }
    float h = kly_v3_dot(d, p->a);
    KlyVec3 r = kly_v3_sub(d, kly_v3_scale(p->a, h));
    float ang = cm_atan2(kly_v3_dot(r, p->s), kly_v3_dot(r, p->f));
    *angle = ang;
    if (p->kind == 1) {
        float len = kly_v3_len(d);
        float pol = cm_acos(len > 1e-6f ? h / len : 1.0f);
        /* the face gets more of the head's chart than the back of the head
         * and the crown (under the hair): the azimuth's texels 1.4 times as
         * dense in front as an even map's, 0.6 times behind, the polar
         * angle's 1.3 times about the eyes, 0.7 times at the crown (both
         * monotonic, the chart's extents unchanged) */
        float ua = ang + HEAD_UV_FRONT * cm_sin(ang), pa = pol - 0.5f * HEAD_UV_MID * cm_sin(2.0f * pol);
        return kly_v2(-ua * p->radius, -pa * p->radius);
    }
    return kly_v2(-ang * p->radius, -h);
}

#define SUB_PER_CHART 8

static void build_uvs(CharBase *b) {
    KlyVec3 *fn = kly_alloc(sizeof(KlyVec3) * b->nf);
    for (uint32_t f = 0; f < b->nf; ++f) {
        const uint32_t *q = &b->quads[4 * f];
        fn[f] = kly_v3_norm(kly_v3_cross(kly_v3_sub(b->v0[q[2]], b->v0[q[0]]), kly_v3_sub(b->v0[q[3]], b->v0[q[1]])));
    }
    b->f_chart = kly_alloc(b->nf);
    uint8_t *fsub = kly_alloc(b->nf); /* sub-chart: chart * 8 + island */
    ChartProj proj[CH_COUNT];
    for (int c = 0; c < CH_COUNT; ++c) proj[c] = chart_proj(b, c);
    /* corner raw coordinates with seam wrapping */
    KlyVec2 *raw = kly_alloc(sizeof(KlyVec2) * 4 * b->nf);
    uint8_t *wrap = kly_calloc(4 * b->nf, 1);
    for (uint32_t f = 0; f < b->nf; ++f) {
        int ch = face_chart(b, f, fn[f]);
        b->f_chart[f] = (uint8_t)ch;
        int island = proj[ch].kind == 3 ? box_island(fn[f]) : 0;
        fsub[f] = (uint8_t)(ch * SUB_PER_CHART + island);
        float ang[4];
        for (int k = 0; k < 4; ++k) {
            KlyVec3 x = b->v0[b->quads[4 * f + k]];
            raw[4 * f + k] = proj[ch].kind == 3 ? box_raw(kly_v3_sub(x, proj[ch].o), island) : chart_raw(&proj[ch], x, &ang[k]);
        }
        if (proj[ch].kind == 0 || proj[ch].kind == 1) {
            float lo = ang[0], hi = ang[0];
            for (int k = 1; k < 4; ++k) lo = fminf(lo, ang[k]), hi = fmaxf(hi, ang[k]);
            if (hi - lo > KLY_PI)
                for (int k = 0; k < 4; ++k)
                    if (ang[k] < 0) {
                        raw[4 * f + k].x -= 2.0f * KLY_PI * proj[ch].radius;
                        wrap[4 * f + k] = 1;
                    }
        }
    }
    /* fit each sub-chart into its rectangle, aspect preserved */
    enum { NS = CH_COUNT * SUB_PER_CHART };
    KlyVec2 lo[NS], hi[NS];
    for (int c = 0; c < NS; ++c) lo[c] = kly_v2(1e9f, 1e9f), hi[c] = kly_v2(-1e9f, -1e9f);
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int k = 0; k < 4; ++k) {
            int c = fsub[f];
            KlyVec2 r = raw[4 * f + k];
            lo[c].x = fminf(lo[c].x, r.x), lo[c].y = fminf(lo[c].y, r.y);
            hi[c].x = fmaxf(hi[c].x, r.x), hi[c].y = fmaxf(hi[c].y, r.y);
        }
    float sc[NS], offu[NS], offv[NS];
    for (int c = 0; c < NS; ++c) {
        int ch = c / SUB_PER_CHART, island = c % SUB_PER_CHART;
        ChartRect r = char_chart_rects[ch];
        if (proj[ch].kind == 3) {
            /* 3 x 2 grid of islands */
            float cw = (r.u1 - r.u0) / 3.0f, chh = (r.v1 - r.v0) / 2.0f, m = 0.004f;
            float u0 = r.u0 + cw * (float)(island % 3), v0 = r.v0 + chh * (float)(island / 3);
            r = (ChartRect){ u0 + m, v0 + m, u0 + cw - m, v0 + chh - m };
        }
        float w = hi[c].x - lo[c].x, h = hi[c].y - lo[c].y;
        if (!(w > 0) || !(h > 0)) {
            sc[c] = 0, offu[c] = r.u0, offv[c] = r.v0;
            continue;
        }
        float s = fminf((r.u1 - r.u0) / w, (r.v1 - r.v0) / h);
        sc[c] = s;
        offu[c] = r.u0 + 0.5f * ((r.u1 - r.u0) - w * s);
        offv[c] = r.v0 + 0.5f * ((r.v1 - r.v0) - h * s);
    }
    /* render vertices: unique (welded vertex, sub-chart, wrapped) */
    KlyMap keys = { 0 };
    KlyVec(uint32_t) rgeo = { 0 };
    KlyVec(KlyVec2) ruv = { 0 };
    b->corner_r = kly_alloc(sizeof(uint32_t) * 4 * b->nf);
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int k = 0; k < 4; ++k) {
            uint32_t v = b->quads[4 * f + k];
            int c = fsub[f];
            uint64_t key = ((uint64_t)v << 9) | ((uint64_t)c << 1) | wrap[4 * f + k];
            uint64_t idx;
            if (!kly_map_get(&keys, key, &idx)) {
                idx = rgeo.len;
                kly_map_set(&keys, key, idx);
                KlyVec2 r = raw[4 * f + k];
                KlyVec2 uv = kly_v2(offu[c] + (r.x - lo[c].x) * sc[c], offv[c] + (r.y - lo[c].y) * sc[c]);
                kly_vec_push(&rgeo, v);
                kly_vec_push(&ruv, kly_v2(cm_saturate(uv.x), cm_saturate(uv.y)));
            }
            b->corner_r[4 * f + k] = (uint32_t)idx;
        }
    b->nr = rgeo.len;
    b->r_geo = rgeo.data;
    b->r_uv = ruv.data;
    kly_map_free(&keys);
    kly_free(raw);
    kly_free(wrap);
    kly_free(fsub);
    kly_free(fn);
}

/* ---- skin weights ---- */

static void allowed_bones(int part, int *out, int *n) {
    int k = 0;
#define A_(j) out[k++] = (j)
    switch (part) {
    case G_TORSO:
        A_(J_HIPS), A_(J_SPINE), A_(J_SPINE1), A_(J_SPINE2), A_(J_NECK), A_(J_SHOULDER_L), A_(J_SHOULDER_R), A_(J_ARM_L),
            A_(J_ARM_R), A_(J_UPLEG_L), A_(J_UPLEG_R);
        break;
    case G_NECK: A_(J_NECK), A_(J_SPINE2), A_(J_HEAD), A_(J_SHOULDER_L), A_(J_SHOULDER_R); break;
    case G_HEAD: A_(J_HEAD), A_(J_NECK); break;
    case G_ARM_L:
    case G_ARM_R: {
        int o = part == G_ARM_L ? 0 : J_SIDE_OFFSET;
        A_(J_SHOULDER_L + o), A_(J_ARM_L + o), A_(J_FOREARM_L + o), A_(J_HAND_L + o), A_(J_SPINE2);
        break;
    }
    case G_HAND_L:
    case G_HAND_R: {
        int o = part == G_HAND_L ? 0 : J_SIDE_OFFSET;
        A_(J_HAND_L + o), A_(J_FOREARM_L + o), A_(J_THUMB1_L + o), A_(J_INDEX1_L + o), A_(J_MIDDLE1_L + o),
            A_(J_RING1_L + o), A_(J_PINKY1_L + o);
        break;
    }
    case G_LEG_L:
    case G_LEG_R: {
        int o = part == G_LEG_L ? 0 : J_LEG_OFFSET;
        A_(J_HIPS), A_(J_UPLEG_L + o), A_(J_LEG_L + o), A_(J_FOOT_L + o);
        break;
    }
    case G_FOOT_L:
    case G_FOOT_R: {
        int o = part == G_FOOT_L ? 0 : J_LEG_OFFSET;
        A_(J_FOOT_L + o), A_(J_TOE_L + o), A_(J_LEG_L + o);
        break;
    }
    default:
        if ((part >= G_THUMB_L && part <= G_PINKY_L) || (part >= G_THUMB_R && part <= G_PINKY_R)) {
            bool left = part <= G_PINKY_L;
            int o = left ? 0 : J_SIDE_OFFSET, f = part - (left ? G_THUMB_L : G_THUMB_R);
            int j1 = J_THUMB1_L + o + 3 * f;
            A_(j1), A_(j1 + 1), A_(j1 + 2), A_(J_HAND_L + o);
        }
        break;
    }
#undef A_
    *n = k;
}

static float seg_dist(KlyVec3 p, KlyVec3 a, KlyVec3 b) {
    KlyVec3 ab = kly_v3_sub(b, a);
    float l2 = kly_v3_len2(ab);
    float t = l2 > 0 ? cm_saturate(kly_v3_dot(kly_v3_sub(p, a), ab) / l2) : 0;
    return kly_v3_dist(p, kly_v3_add(a, kly_v3_scale(ab, t)));
}

/* Lower jaw share of a head vertex. */
static float jaw_weight(const CharBase *b, KlyVec3 p, uint16_t flags_or, uint16_t flags_and) {
    const CharBody *bd = &b->body0;
    if (flags_or & FL_EYE_SOCKET) return 0;
    bool up = (flags_or & FL_LIP_UPPER) != 0, lo = (flags_or & FL_LIP_LOWER) != 0;
    if (up && !lo) return 0;
    if (lo && !up) return 1;
    if (up && lo) return 0.5f;
    if (flags_and & FL_MOUTH_IN) return 0.5f;
    KlyVec3 m = bd->land[L_MOUTH], ear = bd->land[L_EAR_L];
    float zf = cm_smoothstep(m.z - 0.01f, ear.z + 0.01f, p.z);
    float line = cm_lerp(m.y + 0.001f, ear.y - 0.012f, zf);
    float w = cm_smoothstep(line + 0.004f, line - 0.016f, p.y);
    w *= cm_smoothstep(ear.z - 0.03f, ear.z + 0.0f, p.z);
    return w;
}

static void build_weights(CharBase *b) {
    uint32_t nv = b->nv;
    float *W = kly_calloc((size_t)nv * J_COUNT, sizeof(float));
    uint8_t *vpart = kly_alloc(nv);
    uint16_t *for_ = kly_calloc(nv, sizeof(uint16_t)), *fand = kly_alloc(sizeof(uint16_t) * nv);
    for (uint32_t v = 0; v < nv; ++v) fand[v] = 0xffff, vpart[v] = 0xff;
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int k = 0; k < 4; ++k) {
            uint32_t v = b->quads[4 * f + k];
            /* the lowest-numbered part wins at junctions (torso before limbs) */
            if (vpart[v] == 0xff || b->ftag[f].part < vpart[v]) vpart[v] = b->ftag[f].part;
            for_[v] |= b->ftag[f].flags;
            fand[v] &= b->ftag[f].flags;
        }
    const CharBody *bd = &b->body0;
    for (uint32_t v = 0; v < nv; ++v) {
        int bones[16], n;
        allowed_bones(vpart[v], bones, &n);
        float sum = 0;
        for (int i = 0; i < n; ++i) {
            int j = bones[i];
            float d = seg_dist(b->v0[v], bd->joint[j], bd->tail[j]);
            if ((vpart[v] == G_TORSO && (j == J_ARM_L || j == J_ARM_R)) || (vpart[v] >= G_ARM_L && j == J_SPINE2)) d *= 1.6f;
            d = fmaxf(d, 0.004f);
            float w = 1.0f / (d * d * d * d);
            W[(size_t)v * J_COUNT + j] = w;
            sum += w;
        }
        for (int i = 0; i < n; ++i) W[(size_t)v * J_COUNT + bones[i]] /= sum > 0 ? sum : 1;
        if (n == 0) W[(size_t)v * J_COUNT + J_HIPS] = 1;
    }
    /* diffuse across the surface so part borders blend */
    Adj adj;
    adj_build(nv, b->nf, b->quads, &adj);
    float *T = kly_alloc(sizeof(float) * (size_t)nv * J_COUNT);
    for (int it = 0; it < 6; ++it) {
        for (uint32_t v = 0; v < nv; ++v) {
            float *dst = &T[(size_t)v * J_COUNT];
            const float *src = &W[(size_t)v * J_COUNT];
            uint32_t s = adj.start[v], e = adj.start[v + 1];
            for (int j = 0; j < J_COUNT; ++j) {
                float acc = 0;
                for (uint32_t i = s; i < e; ++i) acc += W[(size_t)adj.list[i] * J_COUNT + j];
                dst[j] = b->vfixed[v] ? src[j] : 0.5f * src[j] + 0.5f * acc / (float)(e - s ? e - s : 1);
            }
        }
        float *t = W;
        W = T;
        T = t;
    }
    kly_free(T);
    adj_free(&adj);
    b->sj = kly_calloc(nv, sizeof(*b->sj));
    b->sw = kly_calloc(nv, sizeof(*b->sw));
    for (uint32_t v = 0; v < nv; ++v) {
        float *w = &W[(size_t)v * J_COUNT];
        if (vpart[v] == G_HEAD) {
            float jw = jaw_weight(b, b->v0[v], for_[v], fand[v]);
            float head = w[J_HEAD];
            w[J_HEAD] = head * (1.0f - jw);
            w[J_JAW] += head * jw;
        }
        /* the twist bones take a share of their limb bone's weight by the
         * vertex's place along it: the forearm's whole weight goes to its
         * two twist bones, the wrist's (the hand's twist) growing from the
         * elbow to the wrist and the elbow's (the forearm's own twist
         * against the upper arm undone) the rest, so pronation keyed on
         * either the hand or the forearm spreads along the forearm; the
         * upper arm's and the thigh's grow from the far end to the top
         * (each twist bone turns by its limb's whole twist, so the twist
         * spreads evenly along the limb). The inner thigh takes its share
         * as the rest of the thigh does (the legs' contact cones are
         * fitted to the thigh's skin whichever of the two bones moves it). */
        for (int k = 0; k < 6; ++k) {
            static const int8_t limb[6] = { J_ARM_L, J_FOREARM_L, J_UPLEG_L, J_ARM_R, J_FOREARM_R, J_UPLEG_R };
            static const int8_t twist[6] = { J_ARM_TWIST_L, J_FOREARM_TWIST_L, J_UPLEG_TWIST_L,
                                             J_ARM_TWIST_R, J_FOREARM_TWIST_R, J_UPLEG_TWIST_R };
            int j = limb[k];
            if (w[j] <= 0) continue;
            KlyVec3 a = bd->joint[j], ab = kly_v3_sub(bd->tail[j], a);
            float t = cm_saturate(kly_v3_dot(kly_v3_sub(b->v0[v], a), ab) / fmaxf(kly_v3_len2(ab), 1e-9f));
            if (j == J_FOREARM_L || j == J_FOREARM_R) {
                int elbow = j == J_FOREARM_L ? J_ELBOW_TWIST_L : J_ELBOW_TWIST_R;
                w[twist[k]] += w[j] * t;
                w[elbow] += w[j] * (1.0f - t);
                w[j] = 0;
                continue;
            }
            float share = 1.0f - t;
            w[twist[k]] += w[j] * share;
            w[j] *= 1.0f - share;
        }
        /* top four, normalised */
        int top[4] = { 0, 0, 0, 0 };
        float tw[4] = { -1, -1, -1, -1 };
        for (int j = 0; j < J_COUNT; ++j) {
            float x = w[j];
            for (int k = 0; k < 4; ++k)
                if (x > tw[k]) {
                    for (int m = 3; m > k; --m) tw[m] = tw[m - 1], top[m] = top[m - 1];
                    tw[k] = x, top[k] = j;
                    break;
                }
        }
        float s = 0;
        for (int k = 0; k < 4; ++k) {
            if (tw[k] < 0.01f) tw[k] = 0;
            s += tw[k];
        }
        for (int k = 0; k < 4; ++k) {
            b->sj[v][k] = (uint16_t)(tw[k] > 0 ? top[k] : 0);
            b->sw[v][k] = s > 0 ? tw[k] / s : (k == 0 ? 1.0f : 0.0f);
        }
        if (s <= 0) b->sj[v][0] = J_HIPS;
    }
    /* exact mirror symmetry */
    for (uint32_t v = 0; v < nv; ++v) {
        uint32_t m = b->mirror[v];
        if (m != v && b->v0[v].x > 0 && b->mirror[m] == v)
            for (int k = 0; k < 4; ++k) {
                b->sj[m][k] = (uint16_t)char_joint_mirror(b->sj[v][k]);
                b->sw[m][k] = b->sw[v][k];
            }
    }
    kly_free(W);
    kly_free(vpart);
    kly_free(for_);
    kly_free(fand);
}

/* ---- the template ---- */

/* Tangential relaxation, each step projected back onto the field; only
 * within `radius` of the centres when there are some (nc > 0). */
static void relax_near(CharBase *b, const uint32_t *mk, int iters, const KlyVec3 *centers, int nc, float radius) {
    Adj adj;
    adj_build(b->nv, b->nf, b->quads, &adj);
    KlyVec3 *n = kly_alloc(sizeof(KlyVec3) * b->nv), *np = kly_alloc(sizeof(KlyVec3) * b->nv);
    const CharBody *bd = &b->body0;
    /* the lids and the lips keep their fitted places: thin bands round
     * the eyes and the mouth from their fixed margins (the eye's rim, the
     * line where the lips meet), which the neighbours' average would drag
     * across the eye or crumple into the mouth's corners */
    uint8_t *lidv = kly_calloc(b->nv, 1);
    for (uint32_t f = 0; f < b->nf; ++f)
        if (b->ftag[f].flags & (FL_LID_UPPER | FL_LID_LOWER | FL_VERMILION))
            for (int k = 0; k < 4; ++k) lidv[b->quads[4 * f + k]] = 1;
    for (int it = 0; it < iters; ++it) {
        char_vertex_normals(b->nv, b->v0, b->nf, b->quads, n);
        for (uint32_t v = 0; v < b->nv; ++v) {
            np[v] = b->v0[v];
            if (b->vfixed[v] || lidv[v]) continue;
            if (nc > 0) {
                bool near = false;
                for (int c = 0; c < nc && !near; ++c) near = kly_v3_dist(b->v0[v], centers[c]) < radius;
                if (!near) continue;
            }
            uint32_t s = adj.start[v], e = adj.start[v + 1];
            KlyVec3 avg = kly_v3(0, 0, 0);
            for (uint32_t i = s; i < e; ++i) avg = kly_v3_add(avg, b->v0[adj.list[i]]);
            avg = kly_v3_scale(avg, 1.0f / (float)(e - s));
            KlyVec3 d = kly_v3_sub(avg, b->v0[v]);
            d = kly_v3_sub(d, kly_v3_scale(n[v], kly_v3_dot(d, n[v])));
            KlyVec3 p = kly_v3_add(b->v0[v], kly_v3_scale(d, 0.5f));
            Cands c;
            cands_for(bd, p, mk[v], 0.05f, &c);
            KlyVec3 q;
            np[v] = project(bd, &c, p, n[v], (mk[v] & HAND_MASK) != 0, &q) ? q : p;
        }
        KlyVec3 *t = b->v0;
        b->v0 = np;
        np = t;
        symmetrize_positions(b, b->v0);
    }
    kly_free(lidv);
    kly_free(n);
    kly_free(np);
    adj_free(&adj);
}


void base_build_template(CharBase *b, const KlyCharBaseDesc *desc) {
    b->seed = desc ? desc->seed : 0;
    b->variation = desc ? desc->variation : 0;
    float sp[SP_COUNT];
    body_default_params(sp);
    body_eval(sp, &b->body0);
    memcpy(b->j0, b->body0.joint, sizeof b->j0);
    memcpy(b->jt0, b->body0.tail, sizeof b->jt0);
    memcpy(b->l0, b->body0.land, sizeof b->l0);
    b->eye_r0 = b->body0.eye_radius;

    CageOut cage;
    cage_build(&b->body0, &cage);
    PolyMesh l1, l2;
    poly_subdivide(&cage.mesh, &l1, cage.loops, CUT_COUNT);
    poly_subdivide(&l1, &l2, cage.loops, CUT_COUNT);
    poly_free(&l1);
    b->nv = l2.pos.len;
    b->nf = poly_face_count(&l2);
    b->v0 = kly_alloc(sizeof(KlyVec3) * b->nv);
    memcpy(b->v0, l2.pos.data, sizeof(KlyVec3) * b->nv);
    /* analytic vertices: every face around them is socket, inner lip or
     * mouth interior */
    b->vfixed = kly_alloc(b->nv);
    memset(b->vfixed, 1, b->nv);
    for (uint32_t f = 0; f < b->nf; ++f)
        if (!(l2.ftag.data[f].flags & FL_ANALYTIC))
            for (int k = 0; k < 4; ++k) b->vfixed[l2.fidx.data[4 * f + k]] = 0;
    /* plus what the cage placed analytically (eye rims) */
    for (uint32_t v = 0; v < b->nv; ++v)
        if (l2.vfixed.data[v]) b->vfixed[v] = 1;
    b->quads = kly_alloc(sizeof(uint32_t) * 4 * b->nf);
    memcpy(b->quads, l2.fidx.data, sizeof(uint32_t) * 4 * b->nf);
    b->ftag = kly_alloc(sizeof(FaceTag) * b->nf);
    memcpy(b->ftag, l2.ftag.data, sizeof(FaceTag) * b->nf);
    for (int i = 0; i < CUT_COUNT; ++i) {
        b->loops[i] = cage.loops[i];
        cage.loops[i] = (U32Vec){ 0 };
        b->cut_band[i] = cage.cut_band[i];
    }
    poly_free(&l2);
    cage_free(&cage);

    /* fit: project onto the field, re-place the sockets, relax */
    b->mirror = kly_alloc(sizeof(uint32_t) * b->nv);
    build_mirror(b);
    uint32_t *mk = vertex_masks(b);
    KlyVec3 *n = kly_alloc(sizeof(KlyVec3) * b->nv);
    char_vertex_normals(b->nv, b->v0, b->nf, b->quads, n);
    /* the lids' margins: fixed vertices on a lid face */
    uint8_t *rim = kly_calloc(b->nv, 1);
    for (uint32_t f = 0; f < b->nf; ++f)
        if (b->ftag[f].flags & (FL_LID_UPPER | FL_LID_LOWER))
            for (int k = 0; k < 4; ++k) rim[b->quads[4 * f + k]] |= (b->ftag[f].flags & FL_LID_UPPER) ? 2 : 1;
    for (uint32_t v = 0; v < b->nv; ++v) {
        KlyVec3 p = b->v0[v];
        if (rim[v] && !b->vfixed[v]) {
            /* the lids from their margins to the crease, placed by where
             * they lie between the two curves (the subdivided band's
             * normals turn too fast to be projected along), out from the
             * eye onto the surface: the lid's sphere a step out from the
             * margin (the lid's thickness), the upper lid's crease where
             * it tucks under the orbit's skin, the lower lid going into
             * the cheek */
            int r = kly_v3_dist(p, b->body0.joint[J_EYE_L]) < kly_v3_dist(p, b->body0.joint[J_EYE_R]) ? 1 : 2;
            KlyVec3 e = b->body0.joint[r == 1 ? J_EYE_L : J_EYE_R];
            float er = b->body0.eye_radius, sx = r == 1 ? 1.0f : -1.0f;
            KlyVec3 d = kly_v3_sub(p, e);
            KlyVec3 dl = kly_v3_scale(kly_v3(sx * d.x, d.y, d.z), 1.0f / (er * CHAR_LID_RIM));
            float phi = char_eye_rim_phi(dl);
            KlyVec3 rd = char_eye_rim_dir(phi), fd = char_eye_fold_dir(phi);
            float rr = sqrtf(d.x * d.x + d.y * d.y) / er;
            float r0 = CHAR_LID_RIM * sqrtf(rd.x * rd.x + rd.y * rd.y), r1 = CHAR_LID_FOLD * sqrtf(fd.x * fd.x + fd.y * fd.y);
            /* (past the curves too: no two vertices land on one place) */
            float t = cm_clamp((rr - r0) / fmaxf(r1 - r0, 1e-4f), -0.3f, 1.6f);
            KlyVec3 u = kly_v3_norm(kly_v3_lerp(rd, fd, t));
            /* (a share of the subdivided place's own direction keeps
             * neighbours apart where the curves' corners pinch) */
            u = kly_v3_norm(kly_v3_lerp(kly_v3(sx * u.x, u.y, u.z), kly_v3_scale(d, 1.0f / fmaxf(kly_v3_len(d), 1e-6f)), 0.3f));
            KlyVec3 o;
            body_ray(&b->body0, e, u, mk[v], 0.06f, &o);
            b->v0[v] = o;
            continue;
        }
        if (b->vfixed[v]) {
            int r = fixed_region(b, v, p);
            if (r == 1 || r == 2) {
                KlyVec3 e = b->body0.joint[r == 1 ? J_EYE_L : J_EYE_R];
                KlyVec3 d = kly_v3_sub(p, e);
                float len = kly_v3_len(d), er = b->body0.eye_radius;
                if (rim[v]) {
                    /* on the lid curve, where the subdivided margin lies
                     * along the cage's */
                    float sx = r == 1 ? 1.0f : -1.0f;
                    KlyVec3 rd = char_eye_rim_dir(char_eye_rim_phi(kly_v3_scale(kly_v3(sx * d.x, d.y, d.z), 1.0f / (er * CHAR_LID_RIM))));
                    b->v0[v] = kly_v3_add(e, kly_v3_scale(kly_v3(sx * rd.x, rd.y, rd.z), er * CHAR_LID_RIM));
                } else if (len > 1e-6f) {
                    /* the socket behind the margins, on the sphere behind
                     * the eye's equator (the subdivided cup's floor comes
                     * forward towards the eye's front: folded back in
                     * order, so no two of its vertices meet) */
                    KlyVec3 u = kly_v3_scale(d, 1.0f / len);
                    if (u.z > -0.17f) {
                        float z = -0.17f + 0.12f * (u.z + 0.17f) / 1.17f;
                        float rr = sqrtf(u.x * u.x + u.y * u.y);
                        float s = rr > 1e-6f ? sqrtf(1.0f - z * z) / rr : 0.0f;
                        u = rr > 1e-6f ? kly_v3(u.x * s, u.y * s, z) : kly_v3(0, 0, -1);
                    }
                    b->v0[v] = kly_v3_add(e, kly_v3_scale(u, er * CHAR_LID_RIM));
                }
            }
            continue;
        }
        Cands c;
        cands_for(&b->body0, p, mk[v], 0.06f, &c);
        KlyVec3 q;
        if (project(&b->body0, &c, p, n[v], (mk[v] & HAND_MASK) != 0, &q)) b->v0[v] = q;
    }
    kly_free(rim);
    symmetrize_positions(b, b->v0);
    relax_near(b, mk, 4, NULL, 0, 0);
    /* the thumbs' roots, where the thumb leaves the palm at a slant and
     * the projected grid crumples: relaxed until it lies flat */
    {
        const CharBody *bd = &b->body0;
        KlyVec3 c[4] = { bd->joint[J_THUMB1_L], bd->joint[J_THUMB1_R], bd->joint[J_THUMB2_L], bd->joint[J_THUMB2_R] };
        relax_near(b, mk, 24, c, 4, 0.035f);
        /* the nape, where the neck runs up under the skull's overhang and
         * the head's rings projected onto the corner between them bunch:
         * relaxed until they lie evenly over it */
        KlyVec3 nape = kly_v3_add(bd->joint[J_HEAD], kly_v3(0, 0.012f, -0.045f));
        relax_near(b, mk, 24, &nape, 1, 0.045f);
    }
    smooth_toes(b, &b->body0, b->v0);
    smooth_lower_lids(b, &b->body0, b->v0);
    smooth_thumbs(b, &b->body0, b->v0);
    kly_free(n);
    kly_free(mk);
    build_mirror(b); /* positions moved: refresh the pairing */
    symmetrize_positions(b, b->v0);
    build_uvs(b);
    build_weights(b);
}

/* Surface variation from the seed, applied last so targets are unaffected. */
void base_apply_variation(CharBase *b);
void base_apply_variation(CharBase *b) {
    if (!(b->variation > 0) || !b->seed) return;
    KlyVec3 *n = kly_alloc(sizeof(KlyVec3) * b->nv);
    char_vertex_normals(b->nv, b->v0, b->nf, b->quads, n);
    uint32_t seed = (uint32_t)(b->seed ^ (b->seed >> 32));
    float amp = b->variation * 0.001f;
    for (uint32_t v = 0; v < b->nv; ++v) {
        if (b->vfixed[v]) continue;
        KlyVec3 p = b->v0[v];
        float s = cm_fbm3(kly_v3_scale(kly_v3(fabsf(p.x), p.y, p.z), 9.0f), seed, 3);
        b->v0[v] = kly_v3_add(p, kly_v3_scale(n[v], s * amp));
    }
    symmetrize_positions(b, b->v0);
    kly_free(n);
}
