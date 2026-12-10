/* Hair cards and the strand rig, and the body's collision capsules.
 *
 * Long styles are guide strands plus the geometry that follows them. A
 * guide is a chain of HAIR_PTS points grown down from a root on the scalp
 * (on the template, kept outside the body); every HAIR_STEP points it gets
 * a bone, parented to Head, so the bake's skeleton carries a strand rig
 * the runtime simulates (kly/char_anim.h, kly/anim_chain.h). Strips follow
 * a blend of two neighbouring guides with their own offset: alpha-tested
 * cards (a ribbon with the procedural strand texture) for loose long hair
 * and ponytails, tubes for braids and locs, whose solid shape reads better
 * than cards. Strip vertices are skinned to their guides' bones, never to
 * the body; on a body the guides start at their roots (bound to the scalp
 * like any attachment) and are pushed out of the body's capsules at rest.
 * Short, curly and coily styles are shells (char_attach.c) on short
 * guides: the cap's outer layer is skinned to them by its depth, so it
 * springs as the guides lag (a spring shell); a bun is a knot on a guide
 * of its own, swinging about its root. Those guides are stiffer.
 *
 * Colliders: capsules (round cones) measured from the baked body around
 * the head, neck, shoulders and upper back (hair), and the thighs and
 * shins on their inner side (leg contact, char_correct.c). */
#include "character_internal.h"
#include "kly/anim_chain.h"
#include "kly/job.h"

#include <math.h>

void hair_rig_free(HairRig *r) {
    kly_vec_free(&r->guides);
    kly_vec_free(&r->strips);
    kly_vec_free(&r->locks);
    memset(r, 0, sizeof *r);
}

/* ---- the hair volume ----
 *
 * A style is described as a volume over the scalp, after the hair meshes
 * of Bhokare, Montalvo, Diaz and Yuksel ("Real-Time Hair Rendering with
 * Hair Meshes", SIGGRAPH 2024): there an artist sculpts a coarse volume
 * on the scalp and the strands are grown inside it. Here the volume is
 * procedural (a hairline, a growth direction field over the scalp, a lift
 * and a lock size per style) and what is grown from it is stylized: the
 * scalp's under-layer (the cap shell, painted with strands along the same
 * field, its edge feathered by a density map), lock cards in layers over
 * it, the hairline's fringe and, for long styles, the guide strands' cards
 * hanging below. */

float char_hairline(const CharRest *bd, KlyVec3 p) {
    KlyVec3 hc = bd->land[L_HEAD_CENTER];
    float a = cm_atan2(p.x - hc.x, p.z - hc.z), ca = cm_cos(a);
    float front = bd->land[L_BROW].y + 0.024f, side = bd->land[L_EAR_L].y + 0.030f, back = bd->land[L_JAW_L].y - 0.004f;
    float y = ca > 0 ? cm_lerp(side, front, ca * ca) : cm_lerp(side, back, sqrtf(-ca));
    /* the temples recede a little either side of the forehead */
    float t = (fabsf(a) - 0.72f) / 0.22f;
    return y + 0.007f * cm_exp(-t * t);
}

float hair_vol_hairline(const HairVol *v, KlyVec3 p) {
    KlyVec3 hc = v->hc;
    float a = cm_atan2(p.x - hc.x, p.z - hc.z);
    /* an irregular wander along the hairline (a few millimetres) */
    float w = cm_noise3(kly_v3(cm_cos(a) * 3.0f, cm_sin(a) * 3.0f, 0.5f), v->seed ^ 0x41u) * 0.0035f +
              cm_noise3(kly_v3(cm_cos(a) * 11.0f, cm_sin(a) * 11.0f, 1.5f), v->seed ^ 0x42u) * 0.0015f;
    return char_hairline(v->bd, p) + w;
}

void hair_vol_init(HairVol *v, const CharRest *bd, const CharField *fd, const KlyCharHair *h) {
    memset(v, 0, sizeof *v);
    v->bd = bd, v->fd = fd;
    v->style = h->style;
    v->length = cm_saturate(h->length), v->volume = cm_saturate(h->volume);
    v->seed = 0x4a1du;
    KlyVec3 hc = v->hc = bd->land[L_HEAD_CENTER];
    v->crown = kly_v3_add(hc, kly_v3(0.0f, 0.065f, -0.045f));
    v->part = cm_clamp(h->part, -1.0f, 1.0f), v->fringe = cm_saturate(h->fringe);
    v->top = cm_clamp(h->top, -1.0f, 1.0f), v->front = cm_clamp(h->front, -1.0f, 1.0f);
    /* the parting: to one side or in the middle (its side and how far
     * from the middle the recipe's); braids part in the middle */
    v->part_x = hc.x + (h->style == KLY_CHAR_HAIR_BRAIDS ? 0.008f : 0.034f) * v->part;
    v->feather = 0.009f;
    v->curl = h->style == KLY_CHAR_HAIR_CURLY || h->style == KLY_CHAR_HAIR_COILY || h->style == KLY_CHAR_HAIR_PUFFS;
    v->coil = cm_saturate(h->coil), v->clump = cm_saturate(h->clump), v->shrinkage = cm_saturate(h->shrinkage);
    v->sleek = h->style == KLY_CHAR_HAIR_PONYTAIL || h->style == KLY_CHAR_HAIR_BUN || h->style == KLY_CHAR_HAIR_BRAIDS ||
               h->style == KLY_CHAR_HAIR_BOX_BRAIDS || h->style == KLY_CHAR_HAIR_CORNROWS || h->style == KLY_CHAR_HAIR_BANTU_KNOTS ||
               h->style == KLY_CHAR_HAIR_PUFFS || h->style == KLY_CHAR_HAIR_TWISTS || h->style == KLY_CHAR_HAIR_LOCS;
    switch (h->style) {
    case KLY_CHAR_HAIR_SHORT: v->lift = 0.006f + 0.014f * v->volume; break;
    case KLY_CHAR_HAIR_CURLY: v->lift = 0.012f + 0.028f * v->volume; break;
    case KLY_CHAR_HAIR_COILY: v->lift = 0.030f + 0.050f * v->volume; break;
    case KLY_CHAR_HAIR_LONG: v->lift = 0.007f + 0.012f * v->volume; break;
    default: v->lift = 0.004f + 0.004f * v->volume; break; /* sleek: pulled back, locs' roots */
    }
    KlyVec3 root;
    if (h->style == KLY_CHAR_HAIR_PONYTAIL &&
        field_ray(fd, kly_v3(hc.x, hc.y + 0.02f, hc.z), kly_v3_norm(kly_v3(0, 0.25f, -1)), GB(G_HEAD), 0.2f, &root))
        v->tie[v->ties++] = root;
    if (h->style == KLY_CHAR_HAIR_BUN && field_ray(fd, kly_v3(hc.x, hc.y + 0.04f, hc.z), kly_v3_norm(kly_v3(0, 0.5f, -1)), GB(G_HEAD), 0.2f, &root))
        v->tie[v->ties++] = root;
    if (h->style == KLY_CHAR_HAIR_BRAIDS)
        for (int s = 0; s < 2; ++s)
            v->tie[v->ties++] = kly_v3_add(bd->land[s ? L_EAR_R : L_EAR_L], kly_v3((s ? 0.006f : -0.006f), -0.004f, -0.034f));
    if (h->style == KLY_CHAR_HAIR_PUFFS) {
        /* two puffs high on either side of the crown */
        v->tie_r = (0.045f + 0.035f * v->volume) * (0.7f + 0.6f * v->length * (1.0f - 0.5f * v->shrinkage));
        for (int s = 0; s < 2; ++s)
            if (field_ray(fd, hc, kly_v3_norm(kly_v3(s ? 0.62f : -0.62f, 0.85f, -0.25f)), GB(G_HEAD), 0.2f, &root)) v->tie[v->ties++] = root;
    }
    if (h->style == KLY_CHAR_HAIR_BANTU_KNOTS) {
        /* knots on parted sections: a row over the top, two rows around */
        static const float dirs[][3] = { { -0.28f, 1.0f, 0.35f }, { 0.28f, 1.0f, 0.35f }, { -0.30f, 1.0f, -0.45f }, { 0.30f, 1.0f, -0.45f },
                                         { -0.85f, 0.75f, 0.05f }, { 0.85f, 0.75f, 0.05f }, { -0.65f, 0.55f, -0.75f },
                                         { 0.65f, 0.55f, -0.75f }, { 0.0f, 0.35f, -1.0f }, { 0.0f, 1.0f, -0.05f } };
        v->tie_r = 0.016f + 0.010f * v->volume;
        for (size_t k = 0; k < KLY_ARRAY_COUNT(dirs); ++k)
            if (field_ray(fd, hc, kly_v3_norm(kly_v3(dirs[k][0], dirs[k][1], dirs[k][2])), GB(G_HEAD), 0.2f, &root))
                v->tie[v->ties++] = root;
    }
}

KlyVec3 hair_vol_growth(const HairVol *v, KlyVec3 p, KlyVec3 n) {
    KlyVec3 hc = v->hc, d;
    if (v->ties) {
        /* pulled to the nearest tie */
        KlyVec3 t = v->tie[0];
        for (int k = 1; k < v->ties; ++k)
            if (kly_v3_dist(p, v->tie[k]) < kly_v3_dist(p, t)) t = v->tie[k];
        d = kly_v3_sub(t, p);
    } else if (v->style == KLY_CHAR_HAIR_CORNROWS) {
        /* straight back from the forehead along the rows, down the back */
        d = kly_v3(0, -0.15f - 0.8f * cm_smoothstep(v->hc.z, v->hc.z - 0.07f, p.z), -1.0f);
    } else if (v->curl) {
        d = kly_v3_add(kly_v3_norm(kly_v3_sub(p, v->crown)), kly_v3(0, -0.3f, 0));
    } else {
        /* away from the parting on top, away from the crown behind, down
         * the sides and the back */
        float top = cm_smoothstep(hc.y + 0.01f, hc.y + 0.07f, p.y);
        float sx = p.x - v->part_x;
        float side = sx / (fabsf(sx) + 0.006f);
        KlyVec3 radial = kly_v3_norm(kly_v3_sub(p, v->crown));
        d = kly_v3_add(kly_v3_scale(kly_v3(side, 0, 0), 1.3f * top), kly_v3_scale(radial, 1.0f - 0.4f * top));
        d = kly_v3_add(d, kly_v3(0, -(v->style == KLY_CHAR_HAIR_SHORT ? 0.35f : 0.9f) * (1.0f - top), 0));
        /* the front on top sweeps back from the forehead */
        float front = cm_smoothstep(hc.z + 0.03f, hc.z + 0.08f, p.z) * top;
        /* (forward over the forehead with a fringe, back without) */
        float fw = v->style == KLY_CHAR_HAIR_SHORT ? cm_lerp(-0.2f, 0.8f, v->fringe) : cm_lerp(-0.6f, 0.5f, v->fringe);
        d = kly_v3_add(d, kly_v3(0, 0, fw * front));
    }
    d = kly_v3_sub(d, kly_v3_scale(n, kly_v3_dot(d, n)));
    return kly_v3_len2(d) > 1e-12f ? kly_v3_norm(d) : cm_perp(n);
}

float hair_vol_cap(const HairVol *v, KlyVec3 p) {
    float top = cm_saturate((p.y - (v->hc.y - 0.06f)) / 0.15f);
    /* the sculpted styles' volume is their mass (char_sculpt.c): the cap
     * is only the scalp's under-layer, showing at the parting */
    switch (v->style) {
    case KLY_CHAR_HAIR_SHORT: case KLY_CHAR_HAIR_LONG: case KLY_CHAR_HAIR_CURLY: case KLY_CHAR_HAIR_COILY:
    case KLY_CHAR_HAIR_PONYTAIL: case KLY_CHAR_HAIR_BUN: case KLY_CHAR_HAIR_BRAIDS: case KLY_CHAR_HAIR_PUFFS:
        return 0.0f;
    default: break;
    }
    switch (v->style) {
    case KLY_CHAR_HAIR_SHORT: return (0.005f + 0.014f * v->volume) * (0.55f + 0.45f * top);
    case KLY_CHAR_HAIR_CURLY: {
        float bump = 0.5f + 0.5f * cm_fbm3(kly_v3_scale(p, 60.0f), v->seed, 3);
        return (0.012f + 0.028f * v->volume) * (0.6f + 0.4f * top) * (0.75f + 0.5f * bump) * (1.15f - 0.3f * v->shrinkage);
    }
    case KLY_CHAR_HAIR_COILY: {
        /* the volume of coily hair: its length shrunk into its coils */
        uint32_t ch;
        float cell = cm_cells3(kly_v3_scale(p, cm_lerp(70.0f, 40.0f, v->clump)), v->seed, &ch);
        float size = 0.7f + 0.6f * v->length * (1.0f - 0.5f * v->shrinkage);
        return (0.030f + 0.050f * v->volume) * size * (0.70f + 0.30f * top) * (1.0f - 0.12f * v->coil * cm_saturate(cell));
    }
    default:
        if (v->sleek) return (0.0015f + 0.002f * v->volume) * (0.6f + 0.4f * top);
        return (0.003f + 0.006f * v->volume) * (0.6f + 0.4f * top); /* the under-layer of long hair */
    }
}

float hair_vol_density(const HairVol *v, KlyVec3 p, KlyVec3 dir) {
    float e = p.y - hair_vol_hairline(v, p);
    /* strands along the growth direction break the edge up */
    KlyVec3 across = kly_v3_norm(kly_v3_cross(kly_v3_norm(kly_v3_sub(p, v->hc)), dir));
    /* (broad: the cap's texels on the forehead are millimetres, and finer
     * noise aliased into flecks past the hairline) */
    float s = cm_noise3(kly_v3(kly_v3_dot(p, across) * 150.0f, kly_v3_dot(p, dir) * 20.0f, 2.5f), v->seed ^ 0x43u);
    float x = (e + v->feather * 0.45f) / v->feather + 0.3f * s;
    return cm_smoothstep(0.0f, 1.0f, x);
}

/* ---- template-time generation ---- */

static KlyVec3 head_out(const CharRest *bd, KlyVec3 p) {
    KlyVec3 hc = bd->land[L_HEAD_CENTER];
    return kly_v3_norm(kly_v3_sub(p, kly_v3(hc.x, hc.y - 0.02f, hc.z - 0.01f)));
}

/* A strand grown down from a root, kept outside the body (template). */
static bool grow_strand(const CharField *fd, KlyVec3 root, KlyVec3 dir, float len, float clear, KlyVec3 *pts) {
    uint32_t mask = GB(G_HEAD) | GB(G_NECK) | GB(G_TORSO) | GB(G_ARM_L) | GB(G_ARM_R) | GB(G_EAR_L) | GB(G_EAR_R);
    float step = len / (float)(HAIR_PTS - 1);
    KlyVec3 p = root;
    pts[0] = p;
    for (uint32_t n = 1; n < HAIR_PTS; ++n) {
        dir = kly_v3_norm(kly_v3_add(dir, kly_v3(0, -0.55f, 0)));
        KlyVec3 q = kly_v3_add(p, kly_v3_scale(dir, step));
        float top_z = 0.0f;
        for (int it = 0; it < 4; ++it) {
            KlyVec3 g;
            float d = field_sdf_grad(fd, q, mask, &g);
            if (d >= clear) break;
            q = kly_v3_add(q, kly_v3_scale(g, clear - d));
            if (!it && g.y > 0.6f) top_z = g.z >= 0 ? 1.0f : -1.0f;
        }
        /* keep the step length (the rig's bones are rigid) */
        KlyVec3 dq = kly_v3_sub(q, p);
        /* (on top of something, a shoulder, it slides off to the front or
         * the back, the side it leans to, not out along it) */
        if (top_z != 0.0f && p.y < q.y + 0.5f * step) {
            dq.x *= 0.5f;
            dq.z += top_z * 0.4f * step;
        }
        float l = kly_v3_len(dq);
        if (l < 1e-6f) return false;
        q = kly_v3_add(p, kly_v3_scale(dq, step / l));
        dir = kly_v3_scale(dq, 1.0f / l);
        if (q.y < 0.05f) return false;
        pts[n] = p = q;
    }
    /* the bends where it met the body (a shoulder, the back) rounded: the
     * line relaxed, kept clear and its steps' lengths kept, a few times */
    for (int it = 0; it < 6; ++it) {
        KlyVec3 sm[HAIR_PTS];
        memcpy(sm, pts, sizeof sm);
        for (uint32_t n = 2; n + 1 < HAIR_PTS; ++n)
            sm[n] = kly_v3_lerp(pts[n], kly_v3_scale(kly_v3_add(pts[n - 1], pts[n + 1]), 0.5f), 0.5f);
        for (uint32_t n = 1; n < HAIR_PTS; ++n) {
            KlyVec3 g;
            float d = field_sdf_grad(fd, sm[n], mask, &g);
            if (d < clear) sm[n] = kly_v3_add(sm[n], kly_v3_scale(g, clear - d));
            KlyVec3 dq = kly_v3_sub(sm[n], pts[n - 1]);
            float l = kly_v3_len(dq);
            if (l < 1e-6f) return false;
            pts[n] = kly_v3_add(pts[n - 1], kly_v3_scale(dq, step / l));
        }
    }
    return true;
}

/* The root's binding: the nearest head triangle (CharBind kind 1). */
/* The guides' and the locks' roots (their first points) bound to the
 * head, all in one search (each binds as it would alone). */
static void bind_roots(const CharBase *b, HairRig *r) {
    uint32_t n = r->guides.len + r->locks.len;
    if (!n) return;
    CharAttach a = { 0 };
    kly_vec_resize(&a.p, n);
    kly_vec_resize(&a.uv, n);
    kly_vec_resize(&a.bind, n);
    for (uint32_t i = 0; i < n; ++i) {
        a.p.data[i] = i < r->guides.len ? r->guides.data[i].p[0] : r->locks.data[i - r->guides.len].shape.P[0];
        a.uv.data[i] = kly_v2(0, 0);
        memset(&a.bind.data[i], 0, sizeof(CharBind));
        a.bind.data[i].kind = 1;
    }
    attach_bind(b, &a, GB(G_HEAD));
    for (uint32_t i = 0; i < n; ++i) {
        if (i < r->guides.len) r->guides.data[i].root = a.bind.data[i];
        else r->locks.data[i - r->guides.len].root = a.bind.data[i];
    }
    attach_free(&a);
}

/* (its root bound at the end: bind_roots) */
static uint32_t add_guide(const CharBase *b, HairRig *r, const KlyVec3 *pts) {
    KLY_UNUSED(b);
    HairGuide g;
    memset(&g, 0, sizeof g);
    memcpy(g.p, pts, sizeof g.p);
    kly_vec_push(&r->guides, g);
    return r->guides.len - 1;
}

/* A strip following guides g0 and g1 (share wg of g1): offsets from the
 * blended guide. */
static void add_strip(HairRig *r, int kind, uint32_t g0, uint32_t g1, float wg, const KlyVec3 *pts, const float *width) {
    HairStrip s;
    memset(&s, 0, sizeof s);
    s.kind = (uint8_t)kind;
    s.g0 = (uint8_t)g0, s.g1 = (uint8_t)g1;
    s.wg = wg;
    const HairGuide *a = &r->guides.data[g0], *c = &r->guides.data[g1];
    for (int i = 0; i < HAIR_PTS; ++i) {
        KlyVec3 gp = kly_v3_lerp(a->p[i], c->p[i], wg);
        s.off[i] = kly_v3_sub(pts[i], gp);
        s.width[i] = width[i];
    }
    s.sides = 6;
    s.flatten = 1.0f;
    s.flat = kly_v3(1, 0, 0);
    s.u0 = 0, s.u1 = 1;
    s.rings = HAIR_PTS;
    s.relief = HAIR_RELIEF_LOC;
    s.period = 0.02f;
    kly_vec_push(&r->strips, s);
}

/* Guides and strips of a hair style; false when the style has none. */
/* The nearest place (in points, 0 .. HAIR_PTS - 1) on guide polyline G to p. */
static float guide_param(const KlyVec3 *G, KlyVec3 p) {
    float best = 1e9f, at = 0;
    for (int i = 0; i + 1 < HAIR_PTS; ++i) {
        KlyVec3 ab = kly_v3_sub(G[i + 1], G[i]);
        float l2 = kly_v3_len2(ab), t = l2 > 0 ? cm_saturate(kly_v3_dot(kly_v3_sub(p, G[i]), ab) / l2) : 0;
        float d = kly_v3_len2(kly_v3_sub(p, kly_v3_add(G[i], kly_v3_scale(ab, t))));
        if (d < best) best = d, at = (float)i + t;
    }
    return at;
}

static KlyVec3 guide_at(const KlyVec3 *G, float s) {
    int i = (int)s;
    if (i >= HAIR_PTS - 1) return G[HAIR_PTS - 1];
    return kly_v3_lerp(G[i], G[i + 1], s - (float)i);
}

/* Long hair's hanging locks (the sculpted hair's) on the guides around
 * their bearing (ga: the guides' angles, gi: their indices). */
static void add_locks(const CharBase *b, HairRig *r, const HairSculpt *sc, const float *ga, const uint32_t *gi, uint32_t ng) {
    KlyVec3 hc = b->rest0.land[L_HEAD_CENTER];
    for (uint32_t k = 0; sc && k < sc->hanging.len; ++k) {
        HairLock lk;
        memset(&lk, 0, sizeof lk);
        lk.shape = sc->hanging.data[k];
        lk.shape.senses = sculpt_lock_senses(&lk.shape); /* (kept on every body) */
        const SculptLock *L = &lk.shape;
        /* where it leaves the scalp: its first ring below the fall line */
        int exit = 0;
        while (exit + 1 < L->n && L->P[exit].y > sc->fall_y) exit++;
        KlyVec3 e = L->P[exit];
        float a = cm_atan2(e.x - hc.x, -(e.z - hc.z));
        uint32_t j = 0;
        while (j + 2 < ng && ga[j + 1] < a) j++;
        lk.g0 = (uint8_t)gi[j], lk.g1 = (uint8_t)gi[j + 1];
        lk.wg = cm_saturate((a - ga[j]) / (ga[j + 1] - ga[j]));
        KlyVec3 G[HAIR_PTS];
        for (int i = 0; i < HAIR_PTS; ++i) G[i] = kly_v3_lerp(r->guides.data[lk.g0].p[i], r->guides.data[lk.g1].p[i], lk.wg);
        float along = 0;
        for (int i = 0; i < L->n; ++i) {
            if (i > exit) along += kly_v3_dist(L->P[i], L->P[i - 1]);
            lk.gs[i] = guide_param(G, L->P[i]);
            lk.off[i] = kly_v3_sub(L->P[i], guide_at(G, lk.gs[i]));
            /* on the head where it leaves the scalp, on the guides a few
             * centimetres below */
            lk.r[i] = i <= exit ? 0.0f : cm_smoothstep(0.0f, 0.02f, along);
        }
        kly_vec_push(&r->locks, lk); /* (its root: bind_roots) */
    }
}

float hair_tail_radius(const KlyCharHair *h) { return 0.016f + 0.010f * cm_saturate(h->volume); }

bool hair_ponytail_guide(const CharRest *bd, const CharField *fd, const KlyCharHair *h, KlyVec3 *pts) {
    KlyVec3 hc = bd->land[L_HEAD_CENTER], root;
    float L = 0.12f + 0.42f * cm_saturate(h->length);
    if (!field_ray(fd, kly_v3(hc.x, hc.y + 0.02f, hc.z), kly_v3_norm(kly_v3(0, 0.25f, -1)), GB(G_HEAD), 0.2f, &root)) return false;
    root = kly_v3_add(root, kly_v3(0, 0, -0.012f));
    return grow_strand(fd, root, kly_v3(0, 0.2f, -1), 0.6f * L + 0.06f, 0.012f, pts);
}

/* A ponytail's tail: sculpted locks bundled round its guide (radius R0
 * at its fullest), swelling below the tie and tapering to tips at uneven
 * lengths, turning a little round each other. Their first rings, at the
 * tie, join the mass's field (char_sculpt.c), so the tail grows out of
 * the hair pulled into it. */
void hair_tail_shapes(const KlyVec3 *G, float R0, SculptLock *out, float (*gs_out)[SCULPT_PTS]) {
    KlyVec3 T[HAIR_PTS], X[HAIR_PTS];
    for (int i = 0; i < HAIR_PTS; ++i) {
        KlyVec3 t = kly_v3_sub(G[i + 1 < HAIR_PTS ? i + 1 : i], G[i ? i - 1 : 0]);
        T[i] = kly_v3_norm(t);
        /* a frame carried along the guide */
        KlyVec3 x = i ? X[i - 1] : cm_perp(T[0]);
        x = kly_v3_sub(x, kly_v3_scale(T[i], kly_v3_dot(x, T[i])));
        X[i] = kly_v3_len2(x) > 1e-12f ? kly_v3_norm(x) : cm_perp(T[i]);
    }
    for (int k = 0; k < HAIR_TAIL_LOCKS; ++k) {
        SculptLock *L = &out[k];
        memset(L, 0, sizeof *L);
        uint32_t seed = cm_hash_u32((uint32_t)k * 0x9e3779b9u + 0x7a11u);
        float lenf = 0.78f + 0.22f * cm_hash_f(cm_hash_u32(seed + 1u));
        L->n = 16;
        for (int i = 0; i < L->n; ++i) {
            float t = (float)i / (float)(L->n - 1), gs = t * lenf * (float)(HAIR_PTS - 1);
            int gi = KLY_MIN((int)gs, HAIR_PTS - 1);
            KlyVec3 c = guide_at(G, gs), tt = T[gi], x = X[gi], y = kly_v3_cross(tt, x);
            float R = R0 * (0.5f + 0.5f * cm_smoothstep(0.0f, 0.2f, t)) * (1.0f - 0.4f * cm_smoothstep(0.45f, 1.0f, t));
            float a = 6.2831853f * (float)k / (float)HAIR_TAIL_LOCKS + 0.9f * t;
            KlyVec3 dir = kly_v3_add(kly_v3_scale(x, cm_cos(a)), kly_v3_scale(y, cm_sin(a)));
            /* the locks splay a little towards their tips */
            L->P[i] = kly_v3_add(c, kly_v3_scale(dir, 0.55f * R * (1.0f + 0.7f * cm_smoothstep(0.55f, 1.0f, t))));
            /* the tail's calm S (the locks together), their tips curling */
            L->P[i] = kly_v3_add(L->P[i], kly_v3_scale(x, 0.010f * cm_sin(4.5f * t) * cm_smoothstep(0.0f, 0.3f, t)));
            L->P[i] = kly_v3_add(L->P[i], kly_v3_scale(dir, 0.006f * cm_sin(6.0f * cm_smoothstep(0.75f, 1.0f, t))));
            L->U[i] = dir;
            float prof = 1.0f - cm_smoothstep(0.62f, 1.0f, t) * 0.93f;
            L->hw[i] = 0.70f * R * prof + 0.0003f;
            L->ht[i] = 0.42f * R * prof + 0.0004f;
            L->ao[i] = cm_lerp(0.55f, 1.0f, cm_smoothstep(0.0f, 0.15f, t));
            gs_out[k][i] = gs;
        }
        L->flat = 0.7f;
        L->value = (cm_hash_f(cm_hash_u32(seed + 2u)) - 0.5f) * 0.4f;
        L->shift = (cm_hash_f(cm_hash_u32(seed + 3u)) - 0.5f) * 1.4f;
        L->seed = seed;
        L->join = 2;
    }
}

/* A ponytail's tail on guide g (hair_tail_shapes): on the head at the tie
 * (its rings in the mass), on the guide from a little below it. */
static void add_tail(const CharBase *b, HairRig *r, uint32_t g, float R0) {
    KLY_UNUSED(b);
    const HairGuide *gd = &r->guides.data[g];
    SculptLock shapes[HAIR_TAIL_LOCKS];
    float gs[HAIR_TAIL_LOCKS][SCULPT_PTS];
    hair_tail_shapes(gd->p, R0, shapes, gs);
    for (int k = 0; k < HAIR_TAIL_LOCKS; ++k) {
        HairLock lk;
        memset(&lk, 0, sizeof lk);
        lk.shape = shapes[k];
        lk.shape.senses = sculpt_lock_senses(&lk.shape); /* (kept on every body) */
        const SculptLock *L = &lk.shape;
        for (int i = 0; i < L->n; ++i) {
            lk.gs[i] = gs[k][i];
            lk.off[i] = kly_v3_sub(L->P[i], guide_at(gd->p, gs[k][i]));
            lk.r[i] = cm_smoothstep((float)L->join, (float)L->join + 1.5f, (float)i);
        }
        lk.g0 = lk.g1 = (uint8_t)g;
        /* (its root, bind_roots, where its first ring is: the rings on
         * the head keep their places from it) */
        kly_vec_push(&r->locks, lk);
    }
}

/* Locs, box braids and twists of radius r in layer l (0 the lowest row's,
 * which lies on the head): how far out their roots sit from the scalp
 * (on the cap, the layers below them), and how far off the head they
 * fall (over the layers below). */
#define LOCK_LIFT_(r, l) (0.0025f + 1.05f * (r) + 0.9f * (r) * (float)(l))
#define LOCK_CLEAR_(r, l) (0.0025f + 1.05f * (r) + 1.8f * (r) * (float)(l))

bool hair_rig_build(const CharBase *b, const KlyCharHair *h, const HairSculpt *sc, HairRig *out) {
    memset(out, 0, sizeof *out);
    out->bun = -1;
    const CharRest *bd = &b->rest0;
    const CharField *fd = b->field0;
    KlyVec3 hc = bd->land[L_HEAD_CENTER];
    float length = cm_saturate(h->length), volume = cm_saturate(h->volume);
    float L = 0.12f + 0.42f * length;
    KlyVec3 pts[HAIR_PTS];
    float width[HAIR_PTS];
    out->radius = 0.006f;
    switch (h->style) {
    case KLY_CHAR_HAIR_LONG:
    case KLY_CHAR_HAIR_LOCS:
    case KLY_CHAR_HAIR_BOX_BRAIDS:
    case KLY_CHAR_HAIR_TWISTS: {
        /* locs, box braids and twists: tubes (each its own radius and count) */
        bool locs = h->style != KLY_CHAR_HAIR_LONG;
        float clump = 0.8f + 0.4f * cm_saturate(h->clump);
        float tube_r = (h->style == KLY_CHAR_HAIR_BOX_BRAIDS ? 0.0052f : h->style == KLY_CHAR_HAIR_TWISTS ? 0.0064f : 0.0068f) * clump;
        if (h->style == KLY_CHAR_HAIR_TWISTS) L *= 0.75f;
        /* guides on a band around the back and sides of the head */
        enum { NG = 7 };
        float ga[NG];
        uint32_t gi[NG];
        uint32_t ng = 0;
        for (int g = 0; g < NG; ++g) {
            float a = (-0.62f + 1.24f * (float)g / (float)(NG - 1)) * KLY_PI;
            KlyVec3 dir = kly_v3(cm_sin(a), 0, -cm_cos(a)), root;
            if (!field_ray(fd, kly_v3(hc.x, hc.y + 0.0f, hc.z - 0.01f), dir, GB(G_HEAD), 0.2f, &root)) continue;
            if (locs) {
                /* (down the head from the top row's roots, over the locks) */
                /* (down the head among the locks: the middle layer's) */
                root = kly_v3_add(root, kly_v3_scale(dir, LOCK_LIFT_(tube_r, 1)));
                if (!grow_strand(fd, root, kly_v3_add(kly_v3_scale(dir, 0.35f), kly_v3(0, -1, 0)), L, LOCK_CLEAR_(tube_r, 1) + 0.006f * volume,
                                 pts))
                    continue;
            } else {
                root = kly_v3_add(root, kly_v3_scale(dir, 0.004f + 0.006f * volume));
                if (!grow_strand(fd, root, kly_v3_add(dir, kly_v3(0, 0.3f, 0)), L, 0.010f + 0.012f * volume, pts)) continue;
            }
            ga[ng] = a;
            gi[ng++] = add_guide(b, out, pts);
        }
        if (ng < 2) break;
        if (!locs) {
            /* long hair: the sculpted hair's hanging locks on them */
            add_locks(b, out, sc, ga, gi, ng);
            out->radius = 0.004f + 0.004f * volume;
            break;
        }
        /* strips: three rows of roots across the same band; locks start
         * down the head, each row's lying over the row below (its roots
         * and its fall that much further out: the hair's layers), and
         * neighbours in a row pair up into loose clumps towards their
         * tips */
        int rows = 3, cols = !locs ? 17 : h->style == KLY_CHAR_HAIR_BOX_BRAIDS ? 18 : 14;
        if (locs) cols = (int)((float)cols / clump + 0.5f);
        enum { COLS_MAX = 32 };
        if (cols > COLS_MAX) cols = COLS_MAX;
        for (int r = 0; r < rows; ++r) {
            KlyVec3 row[COLS_MAX][HAIR_PTS];
            float row_a[COLS_MAX];
            int row_c[COLS_MAX], nrow = 0;
            for (int c = 0; c < cols; ++c) {
                float a = (-0.62f + 1.24f * (float)c / (float)(cols - 1)) * KLY_PI + (r & 1 ? 0.04f : 0.0f);
                float y = hc.y + 0.035f - 0.035f * (float)r;
                KlyVec3 dir = kly_v3(cm_sin(a), 0, -cm_cos(a)), root;
                if (!field_ray(fd, kly_v3(hc.x, y, hc.z - 0.01f), dir, GB(G_HEAD), 0.2f, &root)) continue;
                if (locs) {
                    root = kly_v3_add(root, kly_v3_scale(dir, LOCK_LIFT_(tube_r, 2 - r)));
                    if (!grow_strand(fd, root, kly_v3_add(kly_v3_scale(dir, 0.35f), kly_v3(0, -1, 0)), L,
                                     LOCK_CLEAR_(tube_r, 2 - r) + 0.006f * volume, pts))
                        continue;
                } else {
                    root = kly_v3_add(root, kly_v3_scale(dir, 0.004f + 0.006f * volume + 0.003f * (float)(2 - r)));
                    float len = L * (0.85f + 0.15f * (float)((c * 7 + r * 3) % 5) / 4.0f);
                    if (!grow_strand(fd, root, kly_v3_add(dir, kly_v3(0, 0.3f, 0)), len,
                                     0.008f + 0.012f * volume + 0.004f * (float)(2 - r), pts))
                        continue;
                }
                memcpy(row[nrow], pts, sizeof pts);
                row_a[nrow] = a, row_c[nrow++] = c;
            }
            for (int q = 0; q < nrow; ++q) {
                float a = row_a[q];
                if (locs) {
                    /* the clump: with its neighbour (pairs along the row,
                     * every other row shifted by one), drawn towards their
                     * middle from below the root, never closer than the
                     * locks' width */
                    int o = ((row_c[q] + r) & 1) ? q - 1 : q + 1;
                    if (o >= 0 && o < nrow && (row_c[o] - row_c[q] == 1 || row_c[q] - row_c[o] == 1)) {
                        for (int i = 1; i < HAIR_PTS; ++i) {
                            float t = (float)i / (float)(HAIR_PTS - 1);
                            KlyVec3 d = kly_v3_sub(row[o][i], row[q][i]);
                            float dl = kly_v3_len(d), pull = 0.5f * cm_smoothstep(0.1f, 0.7f, t) * (0.3f + 0.4f * cm_saturate(h->clump));
                            float most = 0.5f * (dl - 2.1f * tube_r);
                            pts[i] = row[q][i];
                            if (most <= 0 || dl < 1e-6f) continue;
                            pts[i] = kly_v3_add(row[q][i], kly_v3_scale(d, fminf(pull * dl, most) / dl));
                        }
                        pts[0] = row[q][0];
                    } else
                        memcpy(pts, row[q], sizeof pts);
                } else
                    memcpy(pts, row[q], sizeof pts);
                /* the two guides around this angle */
                uint32_t k = 0;
                while (k + 2 < ng && ga[k + 1] < a) k++;
                float wg = cm_saturate((a - ga[k]) / (ga[k + 1] - ga[k]));
                for (int i = 0; i < HAIR_PTS; ++i) {
                    float t = (float)i / (float)(HAIR_PTS - 1);
                    width[i] = locs ? tube_r * (1.0f - 0.15f * t) : (0.023f + 0.010f * volume) * (1.0f - 0.40f * t * t);
                }
                add_strip(out, locs ? HAIR_TUBE : HAIR_CARD, gi[k], gi[k + 1], wg, pts, width);
                HairStrip *s = &kly_vec_last(&out->strips);
                if (locs) {
                    s->sides = 6;
                    s->flatten = 1.0f;
                    s->relief = h->style == KLY_CHAR_HAIR_BOX_BRAIDS ? HAIR_RELIEF_BRAID
                                : h->style == KLY_CHAR_HAIR_TWISTS  ? HAIR_RELIEF_TWIST
                                                                     : HAIR_RELIEF_LOC;
                    s->rings = h->style == KLY_CHAR_HAIR_LOCS ? 16 : 18;
                    s->period = h->style == KLY_CHAR_HAIR_TWISTS ? 0.024f : 0.020f;
                }
            }
        }
        /* (the locks kept their width off what they fall past) */
        out->radius = locs ? tube_r + 0.0015f : 0.004f + 0.004f * volume;
        break;
    }
    case KLY_CHAR_HAIR_PONYTAIL: {
        if (!hair_ponytail_guide(bd, fd, h, pts)) break;
        uint32_t g = add_guide(b, out, pts);
        /* the tail: sculpted locks bundled round the guide */
        add_tail(b, out, g, hair_tail_radius(h));
        out->radius = 0.012f;
        break;
    }
    case KLY_CHAR_HAIR_BRAIDS: {
        for (int side = 0; side < 2; ++side) {
            KlyVec3 ear = bd->land[side ? L_EAR_R : L_EAR_L];
            KlyVec3 root = kly_v3_add(ear, kly_v3((side ? 0.006f : -0.006f), -0.004f, -0.034f));
            KlyVec3 dir = kly_v3((side ? -0.2f : 0.2f), 0.0f, -0.6f);
            if (!grow_strand(fd, root, dir, 0.7f * L + 0.05f, 0.014f, pts)) continue;
            uint32_t g = add_guide(b, out, pts);
            /* a plait tapering to its tie (its lobes: the relief) */
            for (int i = 0; i < HAIR_PTS; ++i) {
                float t = (float)i / (float)(HAIR_PTS - 1);
                width[i] = (0.012f + 0.004f * volume) * (1.0f - 0.35f * t) * (1.0f - 0.45f * cm_smoothstep(0.86f, 1.0f, t));
            }
            add_strip(out, HAIR_TUBE, g, g, 0, pts, width);
            HairStrip *s = &kly_vec_last(&out->strips);
            s->sides = 8;
            s->flatten = 0.9f;
            s->relief = HAIR_RELIEF_BRAID;
            s->rings = 40;
            s->period = 2.2f * width[0];
        }
        out->radius = 0.012f;
        break;
    }
    case KLY_CHAR_HAIR_SHORT:
    case KLY_CHAR_HAIR_CURLY:
    case KLY_CHAR_HAIR_COILY: {
        /* short guides straight out of the scalp, on the crown and around
         * the back and sides (not over the face) */
        float depth = h->style == KLY_CHAR_HAIR_SHORT ? 0.005f + 0.014f * volume
                      : h->style == KLY_CHAR_HAIR_CURLY ? 0.012f + 0.028f * volume : 0.030f + 0.050f * volume;
        static const float dirs[][2] = { { 0.0f, 1.45f }, { -0.55f, 0.85f }, { 0.55f, 0.85f }, { 1.0f, 0.75f }, { -1.0f, 0.4f },
                                         { 1.0f, 0.4f }, { -0.5f, 0.25f }, { 0.5f, 0.25f }, { 0.0f, 0.95f } };
        for (size_t k = 0; k < KLY_ARRAY_COUNT(dirs); ++k) {
            float a = dirs[k][0] * KLY_PI, e = dirs[k][1];
            KlyVec3 dir = kly_v3_norm(kly_v3(cm_sin(a) * cm_cos(e), cm_sin(e), -cm_cos(a) * cm_cos(e))), root;
            if (!field_ray(fd, kly_v3(hc.x, hc.y, hc.z - 0.01f), dir, GB(G_HEAD), 0.2f, &root)) continue;
            float len = fmaxf(1.4f * depth, 0.03f);
            for (int i = 0; i < HAIR_PTS; ++i) pts[i] = kly_v3_add(root, kly_v3_scale(dir, len * (float)i / (float)(HAIR_PTS - 1)));
            add_guide(b, out, pts);
        }
        out->shell = out->guides.len > 0;
        out->shell_depth = depth;
        out->bun = -1;
        out->radius = 0.004f;
        out->stiffness = 0.35f;
        break;
    }
    case KLY_CHAR_HAIR_BUN: {
        KlyVec3 o = kly_v3(hc.x, hc.y + 0.04f, hc.z), dir = kly_v3_norm(kly_v3(0, 0.5f, -1)), root;
        if (!field_ray(fd, o, dir, GB(G_HEAD), 0.2f, &root)) break;
        /* the knot attach_hair puts there, on one guide through it */
        float r = 0.030f + 0.014f * volume;
        out->knot_c[0] = kly_v3_add(root, kly_v3_scale(dir, r * 0.7f));
        out->knot_root[0] = root, out->knot_n[0] = dir;
        out->knot_r = r;
        for (int i = 0; i < HAIR_PTS; ++i) pts[i] = kly_v3_add(root, kly_v3_scale(dir, 2.0f * r * (float)i / (float)(HAIR_PTS - 1)));
        out->bun = out->knot_g[0] = (int32_t)add_guide(b, out, pts);
        out->knots = 1;
        out->shell = false;
        out->radius = 0.004f;
        out->stiffness = 0.5f;
        break;
    }
    case KLY_CHAR_HAIR_PUFFS:
    case KLY_CHAR_HAIR_BANTU_KNOTS: {
        /* afro puffs and bantu knots: each on a short guide of its own out
         * of its tie (the hair volume's), so they bounce and lag with the
         * head instead of riding it rigidly; their bases stay on the scalp */
        HairVol v;
        hair_vol_init(&v, bd, fd, h);
        bool puffs = h->style == KLY_CHAR_HAIR_PUFFS;
        out->knot_r = puffs ? v.tie_r : 1.2f * v.tie_r;
        for (int k = 0; k < v.ties && k < 12; ++k) {
            KlyVec3 n = field_grad(fd, v.tie[k], GB(G_HEAD));
            float r = v.tie_r;
            for (int i = 0; i < HAIR_PTS; ++i) pts[i] = kly_v3_add(v.tie[k], kly_v3_scale(n, (puffs ? 1.6f : 1.2f) * r * (float)i / (float)(HAIR_PTS - 1)));
            int32_t g = (int32_t)add_guide(b, out, pts);
            out->knot_g[out->knots] = g;
            out->knot_c[out->knots] = kly_v3_add(v.tie[k], kly_v3_scale(n, (puffs ? 0.72f : 0.55f) * r));
            out->knot_root[out->knots] = v.tie[k], out->knot_n[out->knots] = n;
            out->knots++;
        }
        out->bun = out->knots ? out->knot_g[0] : -1;
        out->knot_fade = true;
        out->shell = false;
        out->radius = 0.004f;
        out->stiffness = puffs ? 0.3f : 0.55f;
        break;
    }
    default: break;
    }
    KLY_UNUSED(head_out);
    bind_roots(b, out);
    return out->guides.len > 0 && (out->strips.len > 0 || out->locks.len > 0 || out->shell || out->bun >= 0);
}

void hair_shell_skin(const HairRig *rig, const KlyVec3 *tp, const CharBind *bind, uint32_t first_joint, CharPart *part) {
    if (!rig->shell && rig->knots <= 0) return;
    for (uint32_t i = 0; i < part->p.len; ++i) {
        KlyVec3 q = tp[i];
        /* up to three guide bones and their shares of w */
        int32_t gb[3] = { -1, -1, -1 };
        float gw[3] = { 0, 0, 0 }, w = 0;
        int ng = 0;
        if (rig->knots > 0) {
            /* a knot: the nearest one's, on its guide's first bone (a puff's
             * or a bantu knot's base, by the scalp, stays on the head) */
            int best = -1;
            float bd2 = 1e9f;
            for (int k = 0; k < rig->knots; ++k) {
                float d = kly_v3_dist(q, rig->knot_c[k]);
                if (d < bd2) bd2 = d, best = k;
            }
            if (best < 0 || bd2 > 1.35f * rig->knot_r) continue;
            gb[0] = rig->knot_g[best] * HAIR_BONES, gw[0] = 1.0f, ng = 1, w = 1.0f;
            if (rig->knot_fade) {
                float up = kly_v3_dot(kly_v3_sub(q, rig->knot_root[best]), rig->knot_n[best]);
                w = cm_smoothstep(0.05f * rig->knot_r, 0.45f * rig->knot_r, up);
            }
        } else {
            /* the nearest point of each guide; the four nearest guides */
            float bd[4] = { 1e9f, 1e9f, 1e9f, 1e9f };
            int32_t bg[4] = { -1, -1, -1, -1 }, bp[4] = { 0, 0, 0, 0 };
            for (uint32_t k = 0; k < rig->guides.len; ++k) {
                float best = 1e9f;
                int pt = 0;
                for (int j = 0; j < HAIR_PTS; ++j) {
                    float d = kly_v3_len2(kly_v3_sub(q, rig->guides.data[k].p[j]));
                    if (d < best) best = d, pt = j;
                }
                for (int s = 0; s < 4; ++s)
                    if (best < bd[s]) {
                        for (int t = 3; t > s; --t) bd[t] = bd[t - 1], bg[t] = bg[t - 1], bp[t] = bp[t - 1];
                        bd[s] = best, bg[s] = (int32_t)k, bp[s] = pt;
                        break;
                    }
            }
            if (bg[0] < 0) continue;
            float h = bind ? bind[i].off.x : 0.0f; /* over the scalp (vertex or triangle frame) */
            /* far from every guide (the face's edge): stays on the head */
            w = 0.85f * cm_saturate(h / fmaxf(rig->shell_depth, 1e-3f)) * cm_smoothstep(0.09f, 0.05f, sqrtf(bd[0]));
            /* little by a guide's root: a guide turning there (sagging in the
             * simulation) would swing what lies beside its root down into
             * the scalp */
            w *= 0.15f + 0.85f * cm_smoothstep(0.0f, 2.5f, (float)bp[0]);
            /* the three nearest guides blended: 1/d less 1/d of the fourth
             * (a guide's share fades to 0 as it stops being among the three
             * nearest, so neighbouring vertices bound to different guides
             * move alike: no seams between the guides' patches) */
            float cut = bg[3] >= 0 ? 1.0f / fmaxf(sqrtf(bd[3]), 1e-4f) : 0.0f, sum = 0;
            for (int s = 0; s < 3; ++s) {
                if (bg[s] < 0) continue;
                float x = 1.0f / fmaxf(sqrtf(bd[s]), 1e-4f) - cut;
                if (x <= 0) continue;
                gb[ng] = bg[s] * HAIR_BONES + KLY_MIN(bp[s] / HAIR_STEP, HAIR_BONES - 1);
                gw[ng] = x, sum += x, ng++;
            }
            if (!(sum > 0)) continue;
            for (int s = 0; s < ng; ++s) gw[s] /= sum;
        }
        if (!ng || w <= 0) continue;
        /* the guide bones take w; the vertex's own joints keep 1 - w on
         * the strongest slots that are left */
        CharSkinW *sk = &part->skin.data[i];
        int order[4] = { 0, 1, 2, 3 };
        for (int a = 1; a < 4; ++a)
            for (int c = a; c > 0 && sk->w[order[c]] > sk->w[order[c - 1]]; --c) {
                int t = order[c];
                order[c] = order[c - 1], order[c - 1] = t;
            }
        CharSkinW o = { { 0 }, { 0 } };
        int keep = 4 - ng;
        float rest = 0;
        for (int a = 0; a < keep; ++a) rest += sk->w[order[a]];
        int at = 0;
        for (int a = 0; a < keep; ++a) {
            o.j[at] = sk->j[order[a]];
            o.w[at] = rest > 0 ? sk->w[order[a]] / rest * (1.0f - w) : (a == 0 ? 1.0f - w : 0.0f);
            at++;
        }
        for (int s = 0; s < ng; ++s, ++at) o.j[at] = (uint16_t)(first_joint + (uint32_t)gb[s]), o.w[at] = w * gw[s];
        *sk = o;
    }
}

/* A beard's mass below the jaw (template positions `tp`): what hangs
 * under the chin moves from the jaw and head onto the neck (and, a long
 * beard's lowest part, onto the upper chest), so it rests on the throat
 * and chest as the head turns and the jaw opens instead of swinging with
 * the jaw. */
void beard_hang_skin(const CharRest *bd, const KlyVec3 *tp, CharPart *part) {
    KlyVec3 chin = bd->land[L_CHIN];
    float neck_y = bd->joint[J_NECK].y;
    for (uint32_t i = 0; i < part->p.len && i < part->skin.len; ++i) {
        KlyVec3 q = tp[i];
        float hang = cm_smoothstep(chin.y + 0.004f, chin.y - 0.026f, q.y);
        if (hang <= 0) continue;
        float chest = cm_smoothstep(neck_y, neck_y - 0.05f, q.y);
        CharSkinW *sk = &part->skin.data[i];
        float moved = 0;
        for (int k = 0; k < 4; ++k)
            if (sk->j[k] == J_JAW || sk->j[k] == J_HEAD) {
                float d = sk->w[k] * hang;
                sk->w[k] -= d, moved += d;
            }
        if (!(moved > 0)) continue;
        uint16_t to[2] = { J_NECK, J_SPINE2 };
        float share[2] = { moved * (1.0f - chest), moved * chest };
        for (int t = 0; t < 2; ++t) {
            if (!(share[t] > 0)) continue;
            int slot = -1;
            for (int k = 0; k < 4; ++k)
                if (sk->j[k] == to[t]) slot = k;
            if (slot < 0) {
                /* the weakest slot (its weight onto the strongest) */
                int lo = 0, hi = 0;
                for (int k = 1; k < 4; ++k) {
                    if (sk->w[k] < sk->w[lo]) lo = k;
                    if (sk->w[k] > sk->w[hi]) hi = k;
                }
                if (lo == hi) hi = (lo + 1) % 4;
                sk->w[hi] += sk->w[lo];
                sk->j[lo] = to[t], sk->w[lo] = 0, slot = lo;
            }
            sk->w[slot] += share[t];
        }
    }
}

/* ---- the body's colliders ---- */

static float seg_t(KlyVec3 p, KlyVec3 a, KlyVec3 b) {
    KlyVec3 ab = kly_v3_sub(b, a);
    float l2 = kly_v3_len2(ab);
    return l2 > 0 ? cm_saturate(kly_v3_dot(kly_v3_sub(p, a), ab) / l2) : 0;
}

typedef struct Measure {
    double sum[2];
    uint32_t n[2];
    float max[2];
} Measure;

/* Mean (and largest) distance of selected body vertices to segment ab,
 * near each end (t < 0.5 and t >= 0.5). */
static void measure_add(Measure *m, KlyVec3 p, KlyVec3 a, KlyVec3 b) {
    float t = seg_t(p, a, b);
    float d = kly_v3_dist(p, kly_v3_lerp(a, b, t));
    int k = t < 0.5f ? 0 : 1;
    m->sum[k] += d;
    m->n[k]++;
    m->max[k] = fmaxf(m->max[k], d);
}

static float measure_max(const Measure *m, int k, float fallback) {
    if (m->n[k]) return m->max[k];
    if (m->n[1 - k]) return m->max[1 - k];
    return fallback;
}

static float measure_get(const Measure *m, int k, float fallback) {
    if (m->n[k]) return (float)(m->sum[k] / m->n[k]);
    if (m->n[1 - k]) return (float)(m->sum[1 - k] / m->n[1 - k]);
    return fallback;
}

/* A vertex's weight on a joint and the twist bones under it (they turn
 * with it but for the limb's twist). */
static float weight_of(const CharBase *b, uint32_t v, int joint) {
    float w = 0;
    for (int k = 0; k < 4; ++k) {
        int j = b->sj[v][k];
        if (j == joint || (J_IS_TWIST(j) && char_joint_parent[j] == joint)) w += b->sw[v][k];
    }
    return w;
}

/* Each group's vertices, ascending: the same vertices in the same order
 * as a pass over all vertices selecting the group, so sums don't change. */
#define FOR_PART_(g_, v_) for (uint32_t i_ = bp->start[g_], v_; i_ < bp->start[(g_) + 1] && ((v_ = bp->list[i_]), 1); ++i_)

uint32_t body_colliders(const CharBase *b, const CharPose *ps, const BodyParts *bp, uint32_t parts, const KlyCharCollider *base,
                        KlyCharCollider *out, uint32_t cap) {
    const KlyVec3 *J = ps->joint, *Lm = ps->land;
    float S = ps->scale;
    uint32_t n = 0;
    /* with a base, a collider none of whose parts are in `parts` is the base's */
#define KEEP_(mask_) (base && !(parts & (mask_)))
#define ADD_(kind_, joint_, a_, b_, ra_, rb_)                                                                    \
    do {                                                                                                          \
        if (n < cap) out[n++] = (KlyCharCollider){ (kind_), (joint_), (a_), (b_), (ra_), (rb_) };                 \
    } while (0)
#define COPY_()                                                                                                   \
    do {                                                                                                          \
        if (n < cap) out[n] = base[n], n++;                                                                       \
    } while (0)
    /* head: the skull (above the ears, behind the brow) as two capsules
     * of its half width, one front to back reaching its back, one up from
     * the centre reaching its top, so the hair rests on a narrow skull's
     * sides as on its back and crown (a sphere through them all would
     * stand off the sides or sink into the back) */
    if (KEEP_(GB(G_HEAD))) {
        COPY_();
        COPY_();
    } else {
        KlyVec3 hc = Lm[L_HEAD_CENTER];
        double sum = 0, sx = 0, sy = 0, sz = 0;
        uint32_t cnt = 0, nx = 0, ny = 0, nz = 0;
        FOR_PART_(G_HEAD, v) {
            if (ps->p[v].y < Lm[L_EAR_L].y || ps->p[v].z > Lm[L_BROW].z - 0.03f * S) continue;
            KlyVec3 d = kly_v3_sub(ps->p[v], hc);
            float l = kly_v3_len(d);
            sum += l;
            cnt++;
            /* the skull's extents: its sides, top and back (by the
             * vertices facing mostly that way from the centre) */
            if (fabsf(d.x) > 0.85f * l) sx += fabsf(d.x), nx++;
            if (d.y > 0.85f * l) sy += d.y, ny++;
            if (-d.z > 0.85f * l) sz += -d.z, nz++;
        }
        float r = cnt ? (float)(sum / cnt) : 0.09f * S;
        float rx = nx ? (float)(sx / nx) : r, ry = ny ? (float)(sy / ny) : r, rz = nz ? (float)(sz / nz) : r;
        ADD_(KLY_CHAR_COLLIDER_HAIR, J_HEAD, kly_v3_add(hc, kly_v3(0, 0, -cm_pos(rz - rx))), hc, rx, rx);
        ADD_(KLY_CHAR_COLLIDER_HAIR, J_HEAD, hc, kly_v3_add(hc, kly_v3(0, cm_pos(ry - rx), 0)), rx, rx);
    }
    /* neck */
    if (KEEP_(GB(G_NECK))) COPY_();
    else {
        Measure m = { { 0 } };
        FOR_PART_(G_NECK, v) measure_add(&m, ps->p[v], J[J_NECK], J[J_HEAD]);
        ADD_(KLY_CHAR_COLLIDER_HAIR, J_NECK, J[J_NECK], J[J_HEAD], measure_get(&m, 0, 0.05f * S), measure_get(&m, 1, 0.05f * S));
    }
    /* shoulders: from the base of the neck out to each shoulder joint, by
     * the skin above them */
    for (int s = 0; s < 2; ++s) {
        if (KEEP_(GB(G_TORSO))) {
            COPY_();
            continue;
        }
        int arm = s ? J_ARM_R : J_ARM_L;
        KlyVec3 a = kly_v3(0, J[arm].y, J[arm].z), c = J[arm];
        Measure m = { { 0 } };
        FOR_PART_(G_TORSO, v) {
            KlyVec3 p = ps->p[v];
            if (p.y < c.y || (s ? p.x > 0 : p.x < 0) || fabsf(p.x) > fabsf(c.x)) continue;
            measure_add(&m, p, a, c);
        }
        ADD_(KLY_CHAR_COLLIDER_HAIR, J_SPINE2, a, c, measure_get(&m, 0, 0.06f * S), measure_get(&m, 1, 0.05f * S));
    }
    /* upper back: the spine from Spine1 to the neck, by the skin behind it */
    if (KEEP_(GB(G_TORSO))) COPY_();
    else {
        KlyVec3 a = J[J_SPINE1], c = J[J_NECK];
        Measure m = { { 0 } };
        FOR_PART_(G_TORSO, v) {
            KlyVec3 p = ps->p[v];
            if (p.z > a.z || fabsf(p.x) > 0.06f * S || p.y < a.y || p.y > c.y) continue;
            measure_add(&m, p, a, c);
        }
        ADD_(KLY_CHAR_COLLIDER_HAIR, J_SPINE1, a, c, measure_get(&m, 0, 0.10f * S), measure_get(&m, 1, 0.08f * S));
    }
    /* arms: upper arm, forearm and hand (to the middle knuckle), by the
     * mean skin distance (hair slides off them) */
    for (int s = 0; s < 2; ++s) {
        int o = s ? J_SIDE_OFFSET : 0, arm_part = s ? G_ARM_R : G_ARM_L, hand_part = s ? G_HAND_R : G_HAND_L;
        int segs[3][2] = { { J_ARM_L + o, J_FOREARM_L + o }, { J_FOREARM_L + o, J_HAND_L + o }, { J_HAND_L + o, J_MIDDLE1_L + o } };
        for (int g = 0; g < 3; ++g) {
            int part = g < 2 ? arm_part : hand_part;
            if (KEEP_(GB(part))) {
                COPY_();
                continue;
            }
            KlyVec3 a = J[segs[g][0]], c = J[segs[g][1]];
            Measure m = { { 0 } };
            FOR_PART_(part, v)
                if (weight_of(b, v, segs[g][0]) >= 0.5f) measure_add(&m, ps->p[v], a, c);
            ADD_(KLY_CHAR_COLLIDER_ARM, segs[g][0], a, c, measure_get(&m, 0, 0.04f * S), measure_get(&m, 1, 0.035f * S));
        }
    }
    /* legs: thighs and shins fitted to the skin of their inner side (the
     * farthest inner vertex), so the cones hold the skin and the two legs
     * just touch at rest */
    float r_leg[2][2][2] = { { { 0 } } }; /* side, segment (thigh, shin), end */
    for (int s = 0; s < 2; ++s) {
        int o = s ? J_LEG_OFFSET : 0, part = s ? G_LEG_R : G_LEG_L;
        int segs[2][2] = { { J_UPLEG_L + o, J_LEG_L + o }, { J_LEG_L + o, J_FOOT_L + o } };
        if (KEEP_(GB(part))) continue;
        for (int g = 0; g < 2; ++g) {
            KlyVec3 a = J[segs[g][0]], c = J[segs[g][1]];
            Measure m = { { 0 } };
            FOR_PART_(part, v) {
                if (weight_of(b, v, segs[g][0]) < 0.5f) continue;
                KlyVec3 p = ps->p[v];
                float t = seg_t(p, a, c);
                KlyVec3 q = kly_v3_lerp(a, c, t);
                if ((s ? -1.0f : 1.0f) * (p.x - q.x) > -0.3f * kly_v3_dist(p, q)) continue; /* the inner third */
                measure_add(&m, p, a, c);
            }
            r_leg[s][g][0] = measure_max(&m, 0, 0.06f * S);
            r_leg[s][g][1] = measure_max(&m, 1, 0.05f * S);
        }
    }
    /* at rest the legs touch: no end may reach past the mid-plane */
    for (int s = 0; s < 2; ++s) {
        int o = s ? J_LEG_OFFSET : 0;
        if (KEEP_(GB(s ? G_LEG_R : G_LEG_L))) {
            COPY_();
            COPY_();
            continue;
        }
        int ends[3] = { J_UPLEG_L + o, J_LEG_L + o, J_FOOT_L + o };
        for (int g = 0; g < 2; ++g)
            for (int e = 0; e < 2; ++e) {
                float half = fabsf(J[ends[g + e]].x);
                if (r_leg[s][g][e] > half) r_leg[s][g][e] = half;
            }
        ADD_(KLY_CHAR_COLLIDER_LEG, J_UPLEG_L + o, J[ends[0]], J[ends[1]], r_leg[s][0][0], r_leg[s][0][1]);
        ADD_(KLY_CHAR_COLLIDER_LEG, J_LEG_L + o, J[ends[1]], J[ends[2]], r_leg[s][1][0], r_leg[s][1][1]);
    }
    /* feet: the foot from the ankle to the toe joint and the toes past it
     * (as long as a third of the foot), by the mean skin distance (crossed
     * ankles, foot on foot) */
    for (int s = 0; s < 2; ++s) {
        int o = s ? J_LEG_OFFSET : 0, part = s ? G_FOOT_R : G_FOOT_L;
        if (KEEP_(GB(part))) {
            COPY_();
            COPY_();
            continue;
        }
        KlyVec3 ankle = J[J_FOOT_L + o], toe = J[J_TOE_L + o];
        KlyVec3 tip = kly_v3_add(toe, kly_v3_scale(kly_v3_sub(toe, ankle), 0.33f));
        tip.y = toe.y;
        KlyVec3 ends[3] = { ankle, toe, tip };
        for (int g = 0; g < 2; ++g) {
            Measure m = { { 0 } };
            FOR_PART_(part, v)
                if (weight_of(b, v, g ? J_TOE_L + o : J_FOOT_L + o) >= 0.5f) measure_add(&m, ps->p[v], ends[g], ends[g + 1]);
            ADD_(KLY_CHAR_COLLIDER_LEG, g ? J_TOE_L + o : J_FOOT_L + o, ends[g], ends[g + 1], measure_get(&m, 0, 0.035f * S),
                 measure_get(&m, 1, 0.03f * S));
        }
    }
#undef COPY_
#undef ADD_
#undef KEEP_
    return n;
}
#undef FOR_PART_

void body_parts_build(const CharBase *b, const uint8_t *vpart, BodyParts *bp) {
    memset(bp->start, 0, sizeof bp->start);
    for (uint32_t v = 0; v < b->nv; ++v)
        if (vpart[v] < G_COUNT) bp->start[vpart[v] + 1]++;
    for (int g = 0; g < G_COUNT; ++g) bp->start[g + 1] += bp->start[g];
    bp->list = kly_alloc(sizeof(uint32_t) * (bp->start[G_COUNT] + 1));
    uint32_t fill[G_COUNT];
    memcpy(fill, bp->start, sizeof fill);
    for (uint32_t v = 0; v < b->nv; ++v)
        if (vpart[v] < G_COUNT) bp->list[fill[vpart[v]]++] = v;
}

/* ---- bake-time evaluation ---- */

static KlyVec3 bind_point(const CharPose *ps, const CharBind *bd) {
    KlyVec3 pa = ps->p[bd->a], pb = ps->p[bd->b], pc = ps->p[bd->c];
    KlyVec3 q = kly_v3_add(kly_v3_add(kly_v3_scale(pa, 1.0f - bd->u - bd->v), kly_v3_scale(pb, bd->u)), kly_v3_scale(pc, bd->v));
    KlyVec3 n = kly_v3_norm(kly_v3_cross(kly_v3_sub(pb, pa), kly_v3_sub(pc, pa)));
    KlyVec3 t1 = kly_v3_norm(kly_v3_sub(pb, pa)), t2 = kly_v3_cross(n, t1);
    KlyVec3 o = kly_v3_add(kly_v3_add(kly_v3_scale(n, bd->off.x), kly_v3_scale(t1, bd->off.y)), kly_v3_scale(t2, bd->off.z));
    return kly_v3_add(q, kly_v3_scale(o, ps->scale));
}

static void to_chain_colliders(const KlyCharCollider *c, uint32_t n, KlyChainCollider *out, uint32_t *count) {
    uint32_t k = 0;
    for (uint32_t i = 0; i < n; ++i)
        if (c[i].kind == KLY_CHAR_COLLIDER_HAIR) out[k++] = (KlyChainCollider){ c[i].a, c[i].b, c[i].ra, c[i].rb };
    *count = k;
}

typedef struct JointW {
    uint16_t j;
    float w;
} JointW;

/* Skin of a strip point: two guides, two bones each (up to 4 weights). */
static CharSkinW strip_skin(const HairStrip *s, uint32_t first_joint, float i) {
    float f = i / (float)HAIR_STEP;
    int k = (int)f;
    if (k > HAIR_BONES - 1) k = HAIR_BONES - 1;
    float t = f - (float)k;
    if (k + 1 >= HAIR_BONES) t = 0; /* the tail end: the last bone alone */
    CharSkinW w;
    memset(&w, 0, sizeof w);
    JointW in[4] = {
        { (uint16_t)(first_joint + s->g0 * HAIR_BONES + (uint32_t)k), (1.0f - s->wg) * (1.0f - t) },
        { (uint16_t)(first_joint + s->g0 * HAIR_BONES + (uint32_t)KLY_MIN(k + 1, HAIR_BONES - 1)), (1.0f - s->wg) * t },
        { (uint16_t)(first_joint + s->g1 * HAIR_BONES + (uint32_t)k), s->wg * (1.0f - t) },
        { (uint16_t)(first_joint + s->g1 * HAIR_BONES + (uint32_t)KLY_MIN(k + 1, HAIR_BONES - 1)), s->wg * t },
    };
    /* merge equal joints, then keep the order by weight (ties: joint) */
    int m = 0;
    JointW u[4];
    for (int a = 0; a < 4; ++a) {
        if (in[a].w <= 0) continue;
        int at = -1;
        for (int q = 0; q < m; ++q)
            if (u[q].j == in[a].j) at = q;
        if (at < 0) u[m] = in[a], m++;
        else u[at].w += in[a].w;
    }
    for (int a = 0; a < m; ++a)
        for (int q = a + 1; q < m; ++q)
            if (u[q].w > u[a].w || (u[q].w == u[a].w && u[q].j < u[a].j)) {
                JointW x = u[a];
                u[a] = u[q], u[q] = x;
            }
    float total = 0;
    for (int a = 0; a < m; ++a) total += u[a].w;
    for (int a = 0; a < m; ++a) w.j[a] = u[a].j, w.w[a] = u[a].w / total;
    if (!m) w.j[0] = (uint16_t)first_joint, w.w[0] = 1;
    return w;
}

/* One guide on the posed body: its points (gp, HAIR_PTS) and joints. */
static void guide_eval(const HairRig *rig, uint32_t g, const CharPose *ps, const KlyChainCollider *cc, uint32_t ncc,
                       const KlyChainParams *prm, uint32_t first_joint, KlyVec3 *gp, HairJoint *joints) {
    float S = ps->scale;
    const HairGuide *hg = &rig->guides.data[g];
    KlyVec3 root = bind_point(ps, &hg->root), tgt[HAIR_PTS], prev[HAIR_PTS];
    float len[HAIR_PTS - 1];
    for (int i = 0; i < HAIR_PTS; ++i) tgt[i] = kly_v3_add(root, kly_v3_scale(kly_v3_sub(hg->p[i], hg->p[0]), S));
    for (int i = 0; i + 1 < HAIR_PTS; ++i) len[i] = kly_v3_dist(tgt[i], tgt[i + 1]);
    kly_chain_reset(&gp[g * HAIR_PTS], prev, len, HAIR_PTS, tgt, prm, cc, ncc);
    for (int k = 0; k < HAIR_BONES; ++k) {
        HairJoint *j = &joints[g * HAIR_BONES + (uint32_t)k];
        j->pos = gp[g * HAIR_PTS + (uint32_t)(k * HAIR_STEP)];
        j->tail = kly_v3_sub(gp[g * HAIR_PTS + (uint32_t)KLY_MIN((k + 1) * HAIR_STEP, HAIR_PTS - 1)], j->pos);
        j->parent = k ? (int32_t)(first_joint + g * HAIR_BONES + (uint32_t)k - 1) : J_HEAD;
    }
}

/* The torso's front and back on this body (the skin's largest and
 * smallest z over a centimetre grid across it, below the neck): what the
 * hanging hair falls in front of, behind and beside, with the clothes
 * over it. */
#define TD_NX 56
#define TD_NY 72
typedef struct TorsoDepth {
    float x0, y0, cell;
    float front[TD_NY][TD_NX], back[TD_NY][TD_NX];
    bool ok;
} TorsoDepth;

static void torso_depth(const CharBase *b, const KlyVec3 *p, const CharPose *ps, TorsoDepth *td) {
    float S = ps->scale;
    td->cell = 0.01f * S;
    td->x0 = ps->joint[J_HIPS].x - 0.5f * (float)TD_NX * td->cell;
    td->y0 = ps->joint[J_NECK].y - (float)TD_NY * td->cell;
    for (int y = 0; y < TD_NY; ++y)
        for (int x = 0; x < TD_NX; ++x) td->front[y][x] = -1e9f, td->back[y][x] = 1e9f;
    for (uint32_t f = 0; f < b->nf; ++f) {
        if (b->ftag[f].part != G_TORSO) continue;
        for (int k = 0; k < 4; ++k) {
            KlyVec3 q = p[b->quads[4 * f + k]];
            int x = (int)((q.x - td->x0) / td->cell), y = (int)((q.y - td->y0) / td->cell);
            if (x < 0 || y < 0 || x >= TD_NX || y >= TD_NY) continue;
            td->front[y][x] = fmaxf(td->front[y][x], q.z), td->back[y][x] = fminf(td->back[y][x], q.z);
        }
    }
    /* (a cell between the skin's vertices takes its neighbours') */
    float (*fo)[TD_NX] = kly_alloc(sizeof(float) * TD_NX * TD_NY), (*bo)[TD_NX] = kly_alloc(sizeof(float) * TD_NX * TD_NY);
    for (int y = 0; y < TD_NY; ++y)
        for (int x = 0; x < TD_NX; ++x) {
            float fv = td->front[y][x], bv = td->back[y][x];
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    int yy = y + dy, xx = x + dx;
                    if (yy < 0 || xx < 0 || yy >= TD_NY || xx >= TD_NX) continue;
                    fv = fmaxf(fv, td->front[yy][xx]), bv = fminf(bv, td->back[yy][xx]);
                }
            fo[y][x] = fv, bo[y][x] = bv;
        }
    memcpy(td->front, fo, sizeof td->front);
    memcpy(td->back, bo, sizeof td->back);
    kly_free(fo);
    kly_free(bo);
    td->ok = true;
}

/* q moved out of the torso to `clear` off it: to its front or its back,
 * whichever is nearer, where the torso spans q's column and both beside
 * it (its sides are the colliders'). */
static KlyVec3 torso_push(const TorsoDepth *td, KlyVec3 q, float clear) {
    if (!td || !td->ok) return q;
    int x = (int)cm_clamp((q.x - td->x0) / td->cell, -1.0f, (float)TD_NX), y = (int)cm_clamp((q.y - td->y0) / td->cell, -1.0f, (float)TD_NY);
    if (x < 1 || y < 0 || x + 1 >= TD_NX || y >= TD_NY) return q;
    for (int dx = -1; dx <= 1; ++dx)
        if (td->front[y][x + dx] < td->back[y][x + dx]) return q;
    float fz = td->front[y][x], bz = td->back[y][x];
    float to_front = fz + clear - q.z, to_back = q.z - (bz - clear);
    if (to_front <= 0 || to_back <= 0) return q;
    if (to_front <= to_back) q.z += to_front;
    else q.z -= to_back;
    return q;
}

/* q kept outside the colliders and the torso (hard). */
static KlyVec3 strip_clear(KlyVec3 q, const KlyChainCollider *cc, uint32_t ncc, float radius, const TorsoDepth *td, float cloth) {
    for (uint32_t k = 0; k < ncc; ++k) {
        KlyVec3 nrm;
        float d = kly_chain_collider_distance(&cc[k], q, &nrm) - radius;
        if (d < 0) q = kly_v3_sub(q, kly_v3_scale(nrm, d));
    }
    return torso_push(td, q, radius + cloth);
}

/* One strip's vertices appended to p (its guides' points gp). Each point
 * is kept clear of the colliders and of the torso with the clothes over
 * it, softly: a point's push reaches its neighbours (fading over three
 * points), so a lock meeting a shoulder bends round it instead of
 * kinking, then each point is held clear. */
static void strip_eval(const HairRig *rig, const HairStrip *s, const KlyVec3 *gp, const CharPose *ps, const KlyChainCollider *cc,
                       uint32_t ncc, float radius, uint32_t first_joint, const TorsoDepth *td, CharPart *p) {
    float S = ps->scale, cloth = rig->cloth;
    KlyVec3 P[HAIR_PTS], P0[HAIR_PTS], D[HAIR_PTS];
    for (int i = 0; i < HAIR_PTS; ++i) {
        KlyVec3 a = gp[s->g0 * HAIR_PTS + (uint32_t)i], c = gp[s->g1 * HAIR_PTS + (uint32_t)i];
        P0[i] = kly_v3_add(kly_v3_lerp(a, c, s->wg), kly_v3_scale(s->off[i], S));
        D[i] = i ? kly_v3_sub(strip_clear(P0[i], cc, ncc, radius, td, cloth), P0[i]) : kly_v3(0, 0, 0);
    }
    static const float reach[4] = { 1.0f, 0.8f, 0.5f, 0.2f };
    P[0] = P0[0];
    for (int i = 1; i < HAIR_PTS; ++i) {
        KlyVec3 best = D[i];
        for (int j = KLY_MAX(1, i - 3); j <= KLY_MIN(HAIR_PTS - 1, i + 3); ++j) {
            KlyVec3 cand = kly_v3_scale(D[j], reach[j > i ? j - i : i - j]);
            if (kly_v3_len2(cand) > kly_v3_len2(best)) best = cand;
        }
        P[i] = strip_clear(kly_v3_add(P0[i], best), cc, ncc, radius, td, cloth);
    }
    const CharBind *root = &rig->guides.data[s->wg < 0.5f ? s->g0 : s->g1].root;
    uint32_t first = p->p.len;
    KlyVec3 hc = ps->land[L_HEAD_CENTER];
    if (s->kind == HAIR_CARD) {
        KlyVec3 prev_side = kly_v3(0, 0, 0);
        for (int i = 0; i < HAIR_PTS; ++i) {
            KlyVec3 t = kly_v3_norm(kly_v3_sub(P[i + 1 < HAIR_PTS ? i + 1 : i], P[i ? i - 1 : 0]));
            KlyVec3 o = kly_v3_sub(P[i], kly_v3(hc.x, hc.y - 0.02f * S, hc.z - 0.01f * S));
            o = kly_v3_sub(o, kly_v3_scale(t, kly_v3_dot(o, t)));
            if (kly_v3_len2(o) < 1e-12f) o = cm_perp(t);
            o = kly_v3_norm(o);
            KlyVec3 side = kly_v3_norm(kly_v3_cross(t, o));
            if (s->twist != 0) {
                float cs = cm_cos(s->twist), sn = cm_sin(s->twist);
                KlyVec3 o2 = kly_v3_add(kly_v3_scale(o, cs), kly_v3_scale(side, -sn));
                side = kly_v3_add(kly_v3_scale(side, cs), kly_v3_scale(o, sn));
                o = o2;
            }
            if (i && kly_v3_dot(side, prev_side) < 0) side = kly_v3_neg(side);
            prev_side = side;
            float v = (float)i / (float)(HAIR_PTS - 1), w = s->width[i] * S;
            CharSkinW sk = strip_skin(s, first_joint, (float)i);
            /* shading normals: the hair's volume (out from a line down
             * through the head, so hair hanging below it faces out, not
             * down), the card's own facing and a roll across it (each card
             * shades as a rounded lock, not a flat plane) */
            KlyVec3 axis = kly_v3(hc.x, cm_clamp(P[i].y, hc.y - 0.40f * S, hc.y - 0.02f * S), hc.z - 0.01f * S);
            KlyVec3 vol = kly_v3_sub(P[i], axis);
            vol = kly_v3_sub(vol, kly_v3_scale(t, kly_v3_dot(vol, t)));
            vol = kly_v3_len2(vol) > 1e-12f ? kly_v3_norm(vol) : o;
            KlyVec3 facing = kly_v3_dot(o, vol) < 0 ? kly_v3_neg(o) : o;
            KlyVec3 nb = kly_v3_add(kly_v3_scale(vol, 0.6f), kly_v3_scale(facing, 0.4f));
            for (int e = 0; e < 2; ++e) {
                uint32_t id = part_vertex(p, kly_v3_add(P[i], kly_v3_scale(side, e ? w : -w)), kly_v2(e ? s->u1 : s->u0, v), 0);
                p->skin.data[id] = sk;
                p->n.data[id] = kly_v3_norm(kly_v3_add(nb, kly_v3_scale(side, e ? 0.45f : -0.45f)));
                kly_vec_push(&p->bind, *root);
            }
        }
        for (int i = 0; i + 1 < HAIR_PTS; ++i) {
            uint32_t a = first + (uint32_t)(2 * i), b = a + 1, c = a + 2, d = a + 3;
            part_tri(p, a, c, d);
            part_tri(p, a, d, b);
        }
    } else {
        /* resampled finer (Catmull-Rom through the points) for its relief */
        enum { RMAX = 64 };
        uint32_t nr = KLY_MIN((uint32_t)s->rings, (uint32_t)RMAX);
        KlyVec3 Q[RMAX];
        float rad[RMAX], at[RMAX];
        for (uint32_t j = 0; j < nr; ++j) {
            float f = (float)j * (float)(HAIR_PTS - 1) / (float)(nr - 1);
            int k = KLY_MIN((int)f, HAIR_PTS - 2);
            float u = f - (float)k, u2 = u * u, u3 = u2 * u;
            KlyVec3 p0 = P[k ? k - 1 : 0], p1 = P[k], p2 = P[k + 1], p3 = P[k + 2 < HAIR_PTS ? k + 2 : HAIR_PTS - 1];
            float w0 = -0.5f * u3 + u2 - 0.5f * u, w1 = 1.5f * u3 - 2.5f * u2 + 1.0f, w2 = -1.5f * u3 + 2.0f * u2 + 0.5f * u, w3 = 0.5f * u3 - 0.5f * u2;
            Q[j] = kly_v3_add(kly_v3_add(kly_v3_scale(p0, w0), kly_v3_scale(p1, w1)), kly_v3_add(kly_v3_scale(p2, w2), kly_v3_scale(p3, w3)));
            rad[j] = cm_lerp(s->width[k], s->width[k + 1], u) * S;
            at[j] = f;
        }
        part_tube_mirrored(p, Q, rad, nr, s->sides, s->flatten, s->flat, true, 0, kly_v2(CHAR_UV_STRANDS[0], CHAR_UV_STRANDS[1]),
                           kly_v2(CHAR_UV_STRANDS[2], CHAR_UV_STRANDS[3]));
        hair_tube_relief(p, first, Q, nr, s->sides, s->relief, s->period * S, (uint32_t)kly_hash_bytes(&s->off[0], sizeof(KlyVec3), s->g0),
                         true);
        /* skin: ring j at its place along the points; the caps to the ends */
        uint32_t ring = (uint32_t)s->sides;
        for (uint32_t k = first; k < p->p.len; ++k) {
            uint32_t rel = k - first;
            float i = rel < nr * ring ? at[rel / ring] : (rel == nr * ring ? 0.0f : (float)(HAIR_PTS - 1));
            p->skin.data[k] = strip_skin(s, first_joint, i);
            kly_vec_push(&p->bind, *root);
        }
    }
}

/* Skin of a hanging lock's ring: the head for 1 - r, its guides' bones
 * at its place along them for r (the four largest kept). */
static CharSkinW lock_skin(const HairLock *lk, uint32_t first_joint, int ring) {
    float r = lk->r[ring], f = lk->gs[ring] / (float)HAIR_STEP;
    int k = (int)f;
    if (k > HAIR_BONES - 1) k = HAIR_BONES - 1;
    float t = f - (float)k;
    if (k + 1 >= HAIR_BONES) t = 0;
    uint32_t k1 = (uint32_t)KLY_MIN(k + 1, HAIR_BONES - 1);
    JointW in[5] = {
        { (uint16_t)J_HEAD, 1.0f - r },
        { (uint16_t)(first_joint + lk->g0 * HAIR_BONES + (uint32_t)k), r * (1.0f - lk->wg) * (1.0f - t) },
        { (uint16_t)(first_joint + lk->g0 * HAIR_BONES + k1), r * (1.0f - lk->wg) * t },
        { (uint16_t)(first_joint + lk->g1 * HAIR_BONES + (uint32_t)k), r * lk->wg * (1.0f - t) },
        { (uint16_t)(first_joint + lk->g1 * HAIR_BONES + k1), r * lk->wg * t },
    };
    JointW u[5];
    int m = 0;
    for (int a = 0; a < 5; ++a) {
        if (in[a].w <= 0) continue;
        int at = -1;
        for (int q = 0; q < m; ++q)
            if (u[q].j == in[a].j) at = q;
        if (at < 0) u[m++] = in[a];
        else u[at].w += in[a].w;
    }
    for (int a = 0; a < m; ++a)
        for (int q = a + 1; q < m; ++q)
            if (u[q].w > u[a].w || (u[q].w == u[a].w && u[q].j < u[a].j)) {
                JointW x = u[a];
                u[a] = u[q], u[q] = x;
            }
    if (m > 4) m = 4;
    float total = 0;
    for (int a = 0; a < m; ++a) total += u[a].w;
    CharSkinW w;
    memset(&w, 0, sizeof w);
    for (int a = 0; a < m; ++a) w.j[a] = u[a].j, w.w[a] = u[a].w / total;
    if (!m) w.j[0] = (uint16_t)J_HEAD, w.w[0] = 1;
    return w;
}

/* A hanging lock's shape on the body (its guides' points gp). */
static void lock_shape(const HairLock *lk, const KlyVec3 *gp, const CharPose *ps, SculptLock *out) {
    float S = ps->scale;
    SculptLock L = lk->shape;
    KlyVec3 root = bind_point(ps, &lk->root);
    for (int i = 0; i < L.n; ++i) {
        KlyVec3 ph = kly_v3_add(root, kly_v3_scale(kly_v3_sub(lk->shape.P[i], lk->shape.P[0]), S));
        KlyVec3 q = ph;
        if (lk->r[i] > 0) {
            KlyVec3 G[2];
            for (int g = 0; g < 2; ++g) {
                const KlyVec3 *pts = &gp[(g ? lk->g1 : lk->g0) * HAIR_PTS];
                G[g] = guide_at(pts, lk->gs[i]);
            }
            KlyVec3 pg = kly_v3_add(kly_v3_lerp(G[0], G[1], lk->wg), kly_v3_scale(lk->off[i], S));
            /* (not pushed out of the colliders itself: its guides are, and
             * it keeps its place by them, so live shapes' sums of deltas
             * stay what a re-bake gives) */
            q = kly_v3_lerp(ph, pg, lk->r[i]);
        }
        L.P[i] = q;
        L.hw[i] *= S, L.ht[i] *= S;
    }
    *out = L;
}

/* One hanging lock's vertices appended to p (its guides' points gp). */
static void lock_eval(const HairLock *lk, const KlyVec3 *gp, const CharPose *ps, uint32_t first_joint, CharPart *p) {
    SculptLock L;
    lock_shape(lk, gp, ps, &L);
    uint32_t first = p->p.len;
    sculpt_lock_mesh(p, &L);
    const CharBind *rb = &lk->root;
    int r0 = sculpt_lock_first(&L), nr = L.n - r0;
    for (uint32_t v = first; v < p->p.len; ++v) {
        uint32_t rel = v - first;
        int ring = rel < (uint32_t)(nr * SCULPT_SIDES) ? r0 + (int)(rel / SCULPT_SIDES) : rel == (uint32_t)(nr * SCULPT_SIDES) ? r0 : L.n - 1;
        p->skin.data[v] = lock_skin(lk, first_joint, ring);
        kly_vec_push(&p->bind, *rb);
    }
}

void hair_rig_eval(const HairRig *rig, const CharPose *ps, const KlyCharCollider *cols, uint32_t ncols, uint32_t first_joint,
                   HairJoint *joints, CharPartVec *parts, KlyVec3 *gp_out) {
    float S = ps->scale;
    KlyChainCollider cc[16];
    uint32_t ncc = 0;
    to_chain_colliders(cols, ncols < 16 ? ncols : 16, cc, &ncc);
    KlyChainParams prm = { .radius = rig->radius * S, .iterations = 6 };
    uint32_t ng = rig->guides.len;
    KlyVec3 *gp = gp_out ? gp_out : kly_alloc(sizeof(KlyVec3) * HAIR_PTS * (ng ? ng : 1));
    /* guides: from the root on this body, the template shape scaled, at
     * rest outside the colliders */
    for (uint32_t g = 0; g < ng; ++g) guide_eval(rig, g, ps, cc, ncc, &prm, first_joint, gp, joints);
    TorsoDepth *td = NULL;
    if (rig->strips.len) {
        td = kly_alloc(sizeof *td);
        torso_depth(ps->base, ps->p, ps, td);
    }
    /* strips */
    CharPart *cards = NULL, *tubes = NULL;
    for (uint32_t si = 0; si < rig->strips.len; ++si) {
        const HairStrip *s = &rig->strips.data[si];
        CharPart **pp = s->kind == HAIR_CARD ? &cards : &tubes;
        if (!*pp) {
            *pp = kly_vec_push_zero(parts);
            (*pp)->material = s->kind == HAIR_CARD ? MAT_HAIR_CARDS : MAT_HAIR;
            (*pp)->kind = PART_STRAND;
        }
        strip_eval(rig, s, gp, ps, cc, ncc, prm.radius, first_joint, td, *pp);
    }
    kly_free(td);
    /* tubes get smooth normals; cards keep theirs (the hair volume's, rolled across each card) */
    if (tubes) part_normals(tubes);
    /* the sculpted hanging locks */
    if (rig->locks.len) {
        CharPart *lp = kly_vec_push_zero(parts);
        lp->material = MAT_HAIR_CARDS;
        lp->kind = PART_STRAND;
        for (uint32_t k = 0; k < rig->locks.len; ++k) lock_eval(&rig->locks.data[k], gp, ps, first_joint, lp);
        part_normals(lp);
    }
    if (!gp_out) kly_free(gp);
}

void hair_rig_delta(const HairRig *rig, const CharPose *ps, const KlyCharCollider *cols, uint32_t ncols, uint32_t first_joint,
                    const KlyVec3 *base_p, bool all, const KlyVec3 *base_gp, const CharPart *base_parts, uint32_t nparts,
                    HairJoint *joints, KlyVec3 *gp, CharPart *scratch, KlyVec3 *dv, uint32_t nv) {
    float S = ps->scale;
    KlyChainCollider cc[16];
    uint32_t ncc = 0;
    to_chain_colliders(cols, ncols < 16 ? ncols : 16, cc, &ncc);
    KlyChainParams prm = { .radius = rig->radius * S, .iterations = 6 };
    uint32_t ng = rig->guides.len;
    KLY_CHECK(ng <= 64);
    memcpy(gp, base_gp, sizeof(KlyVec3) * HAIR_PTS * ng);
    /* the guides whose roots moved (bit g) */
    uint64_t moved = 0;
    for (uint32_t g = 0; g < ng && g < 64; ++g) {
        const CharBind *r = &rig->guides.data[g].root;
        bool m = all || memcmp(&ps->p[r->a], &base_p[r->a], sizeof(KlyVec3)) || memcmp(&ps->p[r->b], &base_p[r->b], sizeof(KlyVec3)) ||
                 memcmp(&ps->p[r->c], &base_p[r->c], sizeof(KlyVec3));
        if (!m) continue;
        guide_eval(rig, g, ps, cc, ncc, &prm, first_joint, gp, joints);
        /* (what it rests on moved, but not where it lies: unchanged) */
        if (!memcmp(&gp[g * HAIR_PTS], &base_gp[g * HAIR_PTS], sizeof(KlyVec3) * HAIR_PTS)) continue;
        moved |= 1ull << g;
    }
    for (uint32_t i = 0; i < nv; ++i) dv[i] = kly_v3(0, 0, 0);
    /* the strand parts: a part per strip kind, in the order the kinds
     * first appear, then the hanging locks' */
    int first_kind = rig->strips.len ? rig->strips.data[0].kind : HAIR_CARD;
    uint32_t kinds = 0;
    for (uint32_t si = 0; si < rig->strips.len && kinds < 2; ++si) kinds = rig->strips.data[si].kind == first_kind ? KLY_MAX(kinds, 1u) : 2;
    uint32_t part_off[4] = { 0, 0, 0, 0 };
    for (uint32_t k = 1; k < 4; ++k) part_off[k] = part_off[k - 1] + (k - 1 < nparts ? base_parts[k - 1].p.len : 0);
    if (rig->locks.len && kinds < nparts) {
        const CharPart *was = &base_parts[kinds];
        uint32_t li = 0;
        for (uint32_t k = 0; k < rig->locks.len; ++k) {
            const HairLock *lk = &rig->locks.data[k];
            uint32_t cnt = sculpt_lock_verts(&lk->shape);
            const CharBind *r = &lk->root;
            bool m = all || ((moved >> lk->g0) & 1) || ((moved >> lk->g1) & 1) || memcmp(&ps->p[r->a], &base_p[r->a], sizeof(KlyVec3)) ||
                     memcmp(&ps->p[r->b], &base_p[r->b], sizeof(KlyVec3)) || memcmp(&ps->p[r->c], &base_p[r->c], sizeof(KlyVec3));
            if (m) {
                /* (its positions alone) */
                SculptLock L;
                KlyVec3 pts[SCULPT_PTS * SCULPT_SIDES + 2];
                lock_shape(lk, gp, ps, &L);
                sculpt_lock_points(&L, pts);
                uint32_t o = part_off[kinds] + li;
                for (uint32_t i = 0; i < cnt && li + i < was->p.len && o + i < nv; ++i) dv[o + i] = kly_v3_sub(pts[i], was->p.data[li + i]);
            }
            li += cnt;
        }
    }
    /* the torso the strips hang by: where it moved, every strip again */
    TorsoDepth *td = NULL;
    bool torso_moved = false;
    if (rig->strips.len) {
        td = kly_alloc(sizeof *td);
        TorsoDepth *t0 = kly_alloc(sizeof *t0);
        torso_depth(ps->base, ps->p, ps, td);
        torso_depth(ps->base, base_p, ps, t0);
        torso_moved = memcmp(td->front, t0->front, sizeof td->front) != 0 || memcmp(td->back, t0->back, sizeof td->back) != 0;
        kly_free(t0);
    }
    if (!moved && !torso_moved) {
        kly_free(td);
        return;
    }
    /* the strips on them, at their places among the strand parts' vertices */
    uint32_t loc[2] = { 0, 0 }, off1 = part_off[1];
    for (uint32_t si = 0; si < rig->strips.len; ++si) {
        const HairStrip *s = &rig->strips.data[si];
        uint32_t k = s->kind == first_kind ? 0 : 1;
        uint32_t li = loc[k];
        loc[k] += s->kind == HAIR_CARD ? 2 * HAIR_PTS : (uint32_t)s->rings * (uint32_t)s->sides + 2;
        if (!torso_moved && !((moved >> s->g0) & 1) && !((moved >> s->g1) & 1)) continue;
        if (k >= nparts) continue;
        part_clear(scratch);
        strip_eval(rig, s, gp, ps, cc, ncc, prm.radius, first_joint, td, scratch);
        const CharPart *was = &base_parts[k];
        uint32_t o = (k ? off1 : 0) + li;
        for (uint32_t i = 0; i < scratch->p.len && li + i < was->p.len && o + i < nv; ++i)
            dv[o + i] = kly_v3_sub(scratch->p.data[i], was->p.data[li + i]);
    }
    kly_free(td);
}
