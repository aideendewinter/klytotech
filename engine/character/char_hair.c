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

float char_hairline(const CharBody *bd, KlyVec3 p) {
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

void hair_vol_init(HairVol *v, const CharBody *bd, const KlyCharHair *h) {
    memset(v, 0, sizeof *v);
    v->bd = bd;
    v->style = h->style;
    v->length = cm_saturate(h->length), v->volume = cm_saturate(h->volume);
    v->seed = 0x4a1du;
    KlyVec3 hc = v->hc = bd->land[L_HEAD_CENTER];
    v->crown = kly_v3_add(hc, kly_v3(0.0f, 0.065f, -0.045f));
    /* a parting a little to one side (long and short hair) */
    v->part_x = hc.x + 0.018f;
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
        body_ray(bd, kly_v3(hc.x, hc.y + 0.02f, hc.z), kly_v3_norm(kly_v3(0, 0.25f, -1)), GB(G_HEAD), 0.2f, &root))
        v->tie[v->ties++] = root;
    if (h->style == KLY_CHAR_HAIR_BUN && body_ray(bd, kly_v3(hc.x, hc.y + 0.04f, hc.z), kly_v3_norm(kly_v3(0, 0.5f, -1)), GB(G_HEAD), 0.2f, &root))
        v->tie[v->ties++] = root;
    if (h->style == KLY_CHAR_HAIR_BRAIDS)
        for (int s = 0; s < 2; ++s)
            v->tie[v->ties++] = kly_v3_add(bd->land[s ? L_EAR_R : L_EAR_L], kly_v3((s ? 0.006f : -0.006f), -0.004f, -0.034f));
    if (h->style == KLY_CHAR_HAIR_PUFFS) {
        /* two puffs high on either side of the crown */
        v->tie_r = (0.045f + 0.035f * v->volume) * (0.7f + 0.6f * v->length * (1.0f - 0.5f * v->shrinkage));
        for (int s = 0; s < 2; ++s)
            if (body_ray(bd, hc, kly_v3_norm(kly_v3(s ? 0.62f : -0.62f, 0.85f, -0.25f)), GB(G_HEAD), 0.2f, &root)) v->tie[v->ties++] = root;
    }
    if (h->style == KLY_CHAR_HAIR_BANTU_KNOTS) {
        /* knots on parted sections: a row over the top, two rows around */
        static const float dirs[][3] = { { -0.28f, 1.0f, 0.35f }, { 0.28f, 1.0f, 0.35f }, { -0.30f, 1.0f, -0.45f }, { 0.30f, 1.0f, -0.45f },
                                         { -0.85f, 0.75f, 0.05f }, { 0.85f, 0.75f, 0.05f }, { -0.65f, 0.55f, -0.75f },
                                         { 0.65f, 0.55f, -0.75f }, { 0.0f, 0.35f, -1.0f }, { 0.0f, 1.0f, -0.05f } };
        v->tie_r = 0.016f + 0.010f * v->volume;
        for (size_t k = 0; k < KLY_ARRAY_COUNT(dirs); ++k)
            if (body_ray(bd, hc, kly_v3_norm(kly_v3(dirs[k][0], dirs[k][1], dirs[k][2])), GB(G_HEAD), 0.2f, &root))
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
        d = kly_v3_add(d, kly_v3(0, 0, (v->style == KLY_CHAR_HAIR_SHORT ? 0.3f : -0.4f) * front));
    }
    d = kly_v3_sub(d, kly_v3_scale(n, kly_v3_dot(d, n)));
    return kly_v3_len2(d) > 1e-12f ? kly_v3_norm(d) : cm_perp(n);
}

float hair_vol_cap(const HairVol *v, KlyVec3 p) {
    float top = cm_saturate((p.y - (v->hc.y - 0.06f)) / 0.15f);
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

static KlyVec3 head_out(const CharBody *bd, KlyVec3 p) {
    KlyVec3 hc = bd->land[L_HEAD_CENTER];
    return kly_v3_norm(kly_v3_sub(p, kly_v3(hc.x, hc.y - 0.02f, hc.z - 0.01f)));
}

/* A strand grown down from a root, kept outside the body (template). */
static bool grow_strand(const CharBody *bd, KlyVec3 root, KlyVec3 dir, float len, float clear, KlyVec3 *pts) {
    uint32_t mask = GB(G_HEAD) | GB(G_NECK) | GB(G_TORSO) | GB(G_ARM_L) | GB(G_ARM_R) | GB(G_EAR_L) | GB(G_EAR_R);
    float step = len / (float)(HAIR_PTS - 1);
    KlyVec3 p = root;
    pts[0] = p;
    for (uint32_t n = 1; n < HAIR_PTS; ++n) {
        dir = kly_v3_norm(kly_v3_add(dir, kly_v3(0, -0.55f, 0)));
        KlyVec3 q = kly_v3_add(p, kly_v3_scale(dir, step));
        for (int it = 0; it < 4; ++it) {
            float d = body_sdf(bd, q, mask);
            if (d >= clear) break;
            KlyVec3 g = body_sdf_grad(bd, q, mask);
            q = kly_v3_add(q, kly_v3_scale(g, clear - d));
        }
        /* keep the step length (the rig's bones are rigid) */
        KlyVec3 dq = kly_v3_sub(q, p);
        float l = kly_v3_len(dq);
        if (l < 1e-6f) return false;
        q = kly_v3_add(p, kly_v3_scale(dq, step / l));
        dir = kly_v3_scale(dq, 1.0f / l);
        if (q.y < 0.05f) return false;
        pts[n] = p = q;
    }
    return true;
}

/* The root's binding: the nearest head triangle (CharBind kind 1). */
static void bind_root(const CharBase *b, KlyVec3 p, CharBind *out) {
    CharAttach a = { 0 };
    kly_vec_push(&a.p, p);
    kly_vec_push(&a.uv, kly_v2(0, 0));
    CharBind bd = { 0 };
    bd.kind = 1;
    kly_vec_push(&a.bind, bd);
    attach_bind(b, &a, GB(G_HEAD));
    *out = a.bind.data[0];
    attach_free(&a);
}

static uint32_t add_guide(const CharBase *b, HairRig *r, const KlyVec3 *pts) {
    HairGuide g;
    memset(&g, 0, sizeof g);
    memcpy(g.p, pts, sizeof g.p);
    bind_root(b, pts[0], &g.root);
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
    kly_vec_push(&r->strips, s);
}

/* Guides and strips of a hair style; false when the style has none. */
bool hair_rig_build(const CharBase *b, const KlyCharHair *h, HairRig *out) {
    memset(out, 0, sizeof *out);
    out->bun = -1;
    const CharBody *bd = &b->body0;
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
        float tube_r = (h->style == KLY_CHAR_HAIR_BOX_BRAIDS ? 0.0042f : h->style == KLY_CHAR_HAIR_TWISTS ? 0.0058f : 0.0055f) * clump;
        if (h->style == KLY_CHAR_HAIR_TWISTS) L *= 0.75f;
        /* guides on a band around the back and sides of the head */
        enum { NG = 7 };
        float ga[NG];
        uint32_t gi[NG];
        uint32_t ng = 0;
        for (int g = 0; g < NG; ++g) {
            float a = (-0.62f + 1.24f * (float)g / (float)(NG - 1)) * KLY_PI;
            KlyVec3 dir = kly_v3(cm_sin(a), 0, -cm_cos(a)), root;
            if (!body_ray(bd, kly_v3(hc.x, hc.y + 0.0f, hc.z - 0.01f), dir, GB(G_HEAD), 0.2f, &root)) continue;
            root = kly_v3_add(root, kly_v3_scale(dir, 0.004f + 0.006f * volume));
            if (!grow_strand(bd, root, kly_v3_add(dir, kly_v3(0, 0.3f, 0)), L, 0.010f + 0.012f * volume, pts)) continue;
            ga[ng] = a;
            gi[ng++] = add_guide(b, out, pts);
        }
        if (ng < 2) break;
        /* strips: three rows of roots across the same band */
        int rows = 3, cols = !locs ? 17 : h->style == KLY_CHAR_HAIR_BOX_BRAIDS ? 18 : 14;
        if (locs) cols = (int)((float)cols / clump + 0.5f);
        for (int r = 0; r < rows; ++r)
            for (int c = 0; c < cols; ++c) {
                float a = (-0.62f + 1.24f * (float)c / (float)(cols - 1)) * KLY_PI + (r & 1 ? 0.04f : 0.0f);
                float y = hc.y + 0.035f - 0.035f * (float)r;
                KlyVec3 dir = kly_v3(cm_sin(a), 0, -cm_cos(a)), root;
                if (!body_ray(bd, kly_v3(hc.x, y, hc.z - 0.01f), dir, GB(G_HEAD), 0.2f, &root)) continue;
                root = kly_v3_add(root, kly_v3_scale(dir, 0.004f + 0.006f * volume + 0.003f * (float)(2 - r)));
                float len = L * (locs ? 1.0f : (0.85f + 0.15f * (float)((c * 7 + r * 3) % 5) / 4.0f));
                if (!grow_strand(bd, root, kly_v3_add(dir, kly_v3(0, 0.3f, 0)), len, 0.008f + 0.012f * volume + 0.004f * (float)(2 - r),
                                 pts))
                    continue;
                /* the two guides around this angle */
                uint32_t k = 0;
                while (k + 2 < ng && ga[k + 1] < a) k++;
                float wg = cm_saturate((a - ga[k]) / (ga[k + 1] - ga[k]));
                for (int i = 0; i < HAIR_PTS; ++i) {
                    float t = (float)i / (float)(HAIR_PTS - 1);
                    width[i] = locs ? tube_r * (1.0f - 0.2f * t) : (0.023f + 0.010f * volume) * (1.0f - 0.40f * t * t);
                }
                add_strip(out, locs ? HAIR_TUBE : HAIR_CARD, gi[k], gi[k + 1], wg, pts, width);
                HairStrip *s = &kly_vec_last(&out->strips);
                s->u0 = (1.0f / HAIR_TEX_COLS) * (float)((c + r) % 4);
                s->u1 = s->u0 + 1.0f / HAIR_TEX_COLS;
                if (locs) {
                    s->sides = 6;
                    s->flatten = 1.0f;
                }
            }
        out->radius = locs ? 0.006f : 0.004f + 0.004f * volume;
        break;
    }
    case KLY_CHAR_HAIR_PONYTAIL: {
        KlyVec3 root;
        if (!body_ray(bd, kly_v3(hc.x, hc.y + 0.02f, hc.z), kly_v3_norm(kly_v3(0, 0.25f, -1)), GB(G_HEAD), 0.2f, &root)) break;
        root = kly_v3_add(root, kly_v3(0, 0, -0.012f));
        if (!grow_strand(bd, root, kly_v3(0, 0.2f, -1), 0.6f * L + 0.06f, 0.012f, pts)) break;
        uint32_t g = add_guide(b, out, pts);
        /* a star of crossed cards around the tail */
        for (int k = 0; k < 4; ++k) {
            for (int i = 0; i < HAIR_PTS; ++i) {
                float t = (float)i / (float)(HAIR_PTS - 1);
                width[i] = (0.022f + 0.012f * volume) * (0.55f + 0.45f * cm_sin(KLY_PI * (0.15f + 0.85f * (1.0f - t)) * 0.6f + 0.6f)) *
                           (1.0f - 0.5f * t);
            }
            add_strip(out, HAIR_CARD, g, g, 0, pts, width);
            HairStrip *s = &kly_vec_last(&out->strips);
            s->twist = (float)k * 0.25f * KLY_PI;
            s->u0 = (1.0f / HAIR_TEX_COLS) * (float)k;
            s->u1 = s->u0 + 1.0f / HAIR_TEX_COLS;
        }
        out->radius = 0.012f;
        break;
    }
    case KLY_CHAR_HAIR_BRAIDS: {
        for (int side = 0; side < 2; ++side) {
            KlyVec3 ear = bd->land[side ? L_EAR_R : L_EAR_L];
            KlyVec3 root = kly_v3_add(ear, kly_v3((side ? 0.006f : -0.006f), -0.004f, -0.034f));
            KlyVec3 dir = kly_v3((side ? -0.2f : 0.2f), 0.0f, -0.6f);
            if (!grow_strand(bd, root, dir, 0.7f * L + 0.05f, 0.014f, pts)) continue;
            uint32_t g = add_guide(b, out, pts);
            /* lumpy, slightly zig-zag plait */
            KlyVec3 lumpy[HAIR_PTS];
            for (int i = 0; i < HAIR_PTS; ++i) {
                float t = (float)i / (float)(HAIR_PTS - 1), ph = (float)i * 2.1f;
                lumpy[i] = kly_v3_add(pts[i], kly_v3(0.003f * cm_sin(ph), 0, 0.003f * cm_cos(ph)));
                width[i] = (0.011f + 0.004f * volume) * (0.8f + 0.25f * fabsf(cm_sin(ph))) * (1.0f - 0.35f * t);
            }
            add_strip(out, HAIR_TUBE, g, g, 0, lumpy, width);
            HairStrip *s = &kly_vec_last(&out->strips);
            s->sides = 7;
            s->flatten = 0.9f;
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
            if (!body_ray(bd, kly_v3(hc.x, hc.y, hc.z - 0.01f), dir, GB(G_HEAD), 0.2f, &root)) continue;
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
        if (!body_ray(bd, o, dir, GB(G_HEAD), 0.2f, &root)) break;
        /* the knot attach_hair puts there, on one guide through it */
        float r = 0.030f + 0.014f * volume;
        out->bun_c = kly_v3_add(root, kly_v3_scale(dir, r * 0.7f));
        out->bun_r = r;
        for (int i = 0; i < HAIR_PTS; ++i) pts[i] = kly_v3_add(root, kly_v3_scale(dir, 2.0f * r * (float)i / (float)(HAIR_PTS - 1)));
        out->bun = (int32_t)add_guide(b, out, pts);
        out->shell = false;
        out->radius = 0.004f;
        out->stiffness = 0.5f;
        break;
    }
    default: break;
    }
    KLY_UNUSED(head_out);
    return out->guides.len > 0 && (out->strips.len > 0 || out->shell || out->bun >= 0);
}

void hair_shell_skin(const HairRig *rig, const KlyVec3 *tp, const CharBind *bind, uint32_t first_joint, CharPart *part) {
    if (!rig->shell && rig->bun < 0) return;
    for (uint32_t i = 0; i < part->p.len; ++i) {
        KlyVec3 q = tp[i];
        /* up to three guide bones and their shares of w */
        int32_t gb[3] = { -1, -1, -1 };
        float gw[3] = { 0, 0, 0 }, w = 0;
        int ng = 0;
        if (rig->bun >= 0) {
            /* the knot: all on the bun's first bone */
            if (kly_v3_dist(q, rig->bun_c) > 1.35f * rig->bun_r) continue;
            gb[0] = rig->bun * HAIR_BONES, gw[0] = 1.0f, ng = 1, w = 1.0f;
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

static float weight_of(const CharBase *b, uint32_t v, int joint) {
    float w = 0;
    for (int k = 0; k < 4; ++k)
        if (b->sj[v][k] == joint) w += b->sw[v][k];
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
    /* head: a sphere through the skull (back and top, above the ears) */
    if (KEEP_(GB(G_HEAD))) COPY_();
    else {
        KlyVec3 hc = Lm[L_HEAD_CENTER];
        double sum = 0;
        uint32_t cnt = 0;
        FOR_PART_(G_HEAD, v) {
            if (ps->p[v].y < Lm[L_EAR_L].y || ps->p[v].z > Lm[L_BROW].z - 0.03f * S) continue;
            sum += kly_v3_dist(ps->p[v], hc);
            cnt++;
        }
        float r = cnt ? (float)(sum / cnt) : 0.09f * S;
        ADD_(KLY_CHAR_COLLIDER_HAIR, J_HEAD, hc, hc, r, r);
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
static CharSkinW strip_skin(const HairStrip *s, uint32_t first_joint, int i) {
    float f = (float)i / (float)HAIR_STEP;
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

/* One strip's vertices appended to p (its guides' points gp). */
static void strip_eval(const HairRig *rig, const HairStrip *s, const KlyVec3 *gp, const CharPose *ps, const KlyChainCollider *cc,
                       uint32_t ncc, float radius, uint32_t first_joint, CharPart *p) {
    float S = ps->scale;
    KlyVec3 P[HAIR_PTS];
    for (int i = 0; i < HAIR_PTS; ++i) {
        KlyVec3 a = gp[s->g0 * HAIR_PTS + (uint32_t)i], c = gp[s->g1 * HAIR_PTS + (uint32_t)i];
        P[i] = kly_v3_add(kly_v3_lerp(a, c, s->wg), kly_v3_scale(s->off[i], S));
        if (i) for (uint32_t k = 0; k < ncc; ++k) {
                KlyVec3 nrm;
                float d = kly_chain_collider_distance(&cc[k], P[i], &nrm) - radius;
                if (d < 0) P[i] = kly_v3_sub(P[i], kly_v3_scale(nrm, d));
            }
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
            CharSkinW sk = strip_skin(s, first_joint, i);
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
        float rad[HAIR_PTS];
        for (int i = 0; i < HAIR_PTS; ++i) rad[i] = s->width[i] * S;
        part_tube_mirrored(p, P, rad, HAIR_PTS, s->sides, s->flatten, s->flat, true, 0, kly_v2(CHAR_UV_STRANDS[0], CHAR_UV_STRANDS[1]),
                           kly_v2(CHAR_UV_STRANDS[2], CHAR_UV_STRANDS[3]));
        /* skin: ring i belongs to point i; the caps to the ends */
        uint32_t ring = (uint32_t)s->sides;
        for (uint32_t k = first; k < p->p.len; ++k) {
            uint32_t rel = k - first;
            int i = rel < HAIR_PTS * ring ? (int)(rel / ring) : (rel == HAIR_PTS * ring ? 0 : HAIR_PTS - 1);
            p->skin.data[k] = strip_skin(s, first_joint, i);
            kly_vec_push(&p->bind, *root);
        }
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
        strip_eval(rig, s, gp, ps, cc, ncc, prm.radius, first_joint, *pp);
    }
    /* tubes get smooth normals; cards keep theirs (the hair volume's, rolled across each card) */
    if (tubes) part_normals(tubes);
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
        moved |= 1ull << g;
        guide_eval(rig, g, ps, cc, ncc, &prm, first_joint, gp, joints);
    }
    for (uint32_t i = 0; i < nv; ++i) dv[i] = kly_v3(0, 0, 0);
    if (!moved) return;
    /* the strips on them, at their places among the strand parts' vertices
     * (a part per kind, in the order the kinds first appear) */
    int first_kind = rig->strips.len ? rig->strips.data[0].kind : HAIR_CARD;
    uint32_t loc[2] = { 0, 0 }, off1 = nparts > 1 ? base_parts[0].p.len : 0;
    for (uint32_t si = 0; si < rig->strips.len; ++si) {
        const HairStrip *s = &rig->strips.data[si];
        uint32_t k = s->kind == first_kind ? 0 : 1;
        uint32_t li = loc[k];
        loc[k] += s->kind == HAIR_CARD ? 2 * HAIR_PTS : HAIR_PTS * (uint32_t)s->sides + 2;
        if (!((moved >> s->g0) & 1) && !((moved >> s->g1) & 1)) continue;
        if (k >= nparts) continue;
        part_clear(scratch);
        strip_eval(rig, s, gp, ps, cc, ncc, prm.radius, first_joint, scratch);
        const CharPart *was = &base_parts[k];
        uint32_t o = (k ? off1 : 0) + li;
        for (uint32_t i = 0; i < scratch->p.len && li + i < was->p.len && o + i < nv; ++i)
            dv[o + i] = kly_v3_sub(scratch->p.data[i], was->p.data[li + i]);
    }
}

/* ---- the strand texture ---- */

/* The cards' strand texture: HAIR_TEX_COLS columns side by side (u in
 * eighths), each one lock, v from its root (0) to its tips (1). Grey (the
 * bake colours a copy in the hair's colour, hair_colorize); alpha covers
 * the strands. Mips keep the alpha coverage of the top level at the 0.5
 * cut-off, so cards don't thin out with distance.
 *
 * Columns 0-3: straight and wavy locks, painted in value groups rather
 * than per strand (two or three sub-clumps per lock, each of one tone:
 * the painterly look), a lit middle and darker sides (a lock with
 * volume), the roots tucked in (fading in, darker) and tips tapering at
 * uneven lengths, with a stray strand or two.
 *
 * Columns 4-7: coils, after Curly-Cue (Wu, Shi, Darke and Kim, "Curly-Cue:
 * Geometric Methods for Highly Coiled Hair", SIGGRAPH Asia 2024): every
 * strand is a tight helix (seen side on: x = R cos th, its depth sin th
 * shading the front of each turn lighter than the back); the strands of a
 * lock are phase locked into one coalesced curl near the root (their
 * phases pulled to the clump's, the pull easing towards the tips, where
 * they come apart), single strands skip a period (leave the curl for a
 * turn, a straight run across it, and rejoin), and the helices switch
 * back (a perversion: the turning reverses, which makes the kink coiled
 * hair has). Columns 4 and 5 are defined coils (large, tightly locked
 * clumps), 6 and 7 picked out (finer, looser coils, more strands, a fuzz
 * of loose ends). */

typedef struct StrandCanvas {
    uint32_t W, H;
    float *val, *alpha, *depth;
} StrandCanvas;

/* A round dab of half width hw at (x, y) texels, at depth z (higher is
 * nearer: a nearer dab paints over a farther one), value `tone`. */
static void dab(StrandCanvas *c, uint32_t x0, uint32_t cw, float x, float y, float hw, float a0, float z, float tone) {
    int xa = (int)floorf(x - hw - 1.0f) + 1, xb = (int)ceilf(x + hw) - 1;
    int ya = (int)floorf(y - hw - 1.0f) + 1, yb = (int)ceilf(y + hw) - 1;
    for (int yi = ya; yi <= yb; ++yi) {
        if (yi < 0 || yi >= (int)c->H) continue;
        for (int xi = xa; xi <= xb; ++xi) {
            if (xi < 0 || xi >= (int)cw) continue;
            float dx = ((float)xi + 0.5f) - x, dy = ((float)yi + 0.5f) - y, d = sqrtf(dx * dx + dy * dy);
            float a = cm_saturate(hw + 0.5f - d) * a0;
            if (a <= 0) continue;
            size_t at = (size_t)yi * c->W + x0 + (uint32_t)xi;
            float rim = 1.0f - 0.10f * cm_saturate(d / (hw + 0.5f));
            if (z > c->depth[at] || c->alpha[at] < 0.5f * a) {
                if (z >= c->depth[at] || a > c->alpha[at]) c->val[at] = tone * rim;
                c->depth[at] = fmaxf(c->depth[at], z);
            }
            c->alpha[at] = fmaxf(c->alpha[at], a);
        }
    }
}

static float hfrand(uint32_t h, uint32_t k) { return cm_hash_f(cm_hash_u32(h + k * 0x9e3779b9u)); }

/* One straight lock in column [x0, x0 + cw). */
static void paint_lock(StrandCanvas *c, uint32_t x0, uint32_t cw, uint32_t seed) {
    float fw = (float)cw, H = (float)c->H;
    int groups = 2 + (int)(hfrand(seed, 1) * 2.0f);
    for (int g = 0; g < groups; ++g) {
        uint32_t hg = cm_hash_u32(seed * 31u + (uint32_t)g * 7u + 3u);
        /* a sub-clump: its place across the lock, its tone, its wave */
        float gc = fw * (0.14f + 0.72f * ((float)g + 0.5f) / (float)groups + 0.06f * (hfrand(hg, 2) - 0.5f));
        float gtone = 0.70f + 0.30f * hfrand(hg, 3);
        float gwave = 1.0f + 2.0f * hfrand(hg, 4), gph = 6.28f * hfrand(hg, 5), gfreq = 6.0f + 5.0f * hfrand(hg, 6);
        float gspread = fw * (0.50f + 0.12f * hfrand(hg, 7)) / (float)groups;
        int strands = 34 + (int)(14.0f * hfrand(hg, 8));
        for (int s = 0; s < strands; ++s) {
            uint32_t hs = cm_hash_u32(hg * 131u + (uint32_t)s * 977u + 11u);
            float off = gspread * (2.0f * hfrand(hs, 1) - 1.0f);
            float width = 1.4f + 1.8f * hfrand(hs, 2);
            float start = 0.01f + 0.08f * hfrand(hs, 3);
            float end = 0.70f + 0.30f * hfrand(hs, 4);
            float tone = gtone * (0.94f + 0.12f * hfrand(hs, 5));
            bool stray = hfrand(hs, 6) < 0.06f;
            for (float y = start * H; y < end * H; y += 1.0f) {
                float v = y / H;
                float taper = 1.0f - cm_smoothstep(end - 0.25f, end, v);
                float in = cm_smoothstep(start, start + 0.08f, v);
                float x = gc + off * (1.0f - 0.35f * v) + gwave * cm_sin(v * gfreq + gph);
                x = fw * 0.5f + (x - fw * 0.5f) * (1.0f - 0.10f * v); /* the lock narrows a little to its tips */
                if (stray) x += (off >= 0 ? 1.0f : -1.0f) * 9.0f * cm_smoothstep(0.45f, 1.0f, v) * cm_smoothstep(0.45f, 1.0f, v);
                float rel = (x - fw * 0.5f) / (fw * 0.5f);
                float vol = 1.0f - 0.12f * rel * rel; /* soft: no outline round each lock */
                float root = 0.72f + 0.28f * cm_smoothstep(0.0f, 0.35f, v);
                float tip = 1.0f + 0.12f * cm_smoothstep(0.45f, 0.95f, v);
                float hw = 0.5f * width * (0.35f + 0.65f * taper);
                dab(c, x0, cw, x, y, hw, (0.6f + 0.4f * taper) * in, 0.0f, tone * vol * root * tip);
            }
        }
    }
}

/* One coiled lock (Curly-Cue's helices, phase locking, period skipping
 * and switchbacks) in column [x0, x0 + cw). defined: 1 a defined coil, 0
 * picked out. */
static void paint_coils(StrandCanvas *c, uint32_t x0, uint32_t cw, uint32_t seed, float defined) {
    float fw = (float)cw, H = (float)c->H;
    /* the coalesced curl: radius (texels), period (in v), its own phase */
    float R = cm_lerp(6.5f, 10.0f, defined) * (0.9f + 0.2f * hfrand(seed, 1));
    float P = cm_lerp(0.055f, 0.10f, defined) * (0.9f + 0.2f * hfrand(seed, 2));
    float ph0 = 6.2832f * hfrand(seed, 3);
    /* switchbacks along the lock: where the turning reverses */
    float sw[3];
    int nsw = 1 + (int)(2.0f * hfrand(seed, 4));
    for (int k = 0; k < nsw; ++k) sw[k] = 0.25f + 0.6f * ((float)k + hfrand(seed, 5 + (uint32_t)k)) / (float)nsw;
    int clumps = defined > 0.5f ? 2 : 3;
    int strands = (int)cm_lerp(24.0f, 16.0f, defined);
    for (int g = 0; g < clumps; ++g) {
        uint32_t hg = cm_hash_u32(seed * 17u + (uint32_t)g * 101u + 5u);
        float gc = fw * (0.5f + (clumps > 1 ? 0.62f * (((float)g + 0.5f) / (float)clumps - 0.5f) * 2.0f * (clumps > 2 ? 0.75f : 0.65f) : 0.0f));
        float gph = ph0 + 1.7f * (float)g + 0.5f * hfrand(hg, 1);
        float gtone = 0.74f + 0.26f * hfrand(hg, 2);
        for (int s = 0; s < strands; ++s) {
            uint32_t hs = cm_hash_u32(hg * 977u + (uint32_t)s * 131u + 3u);
            float own = 6.2832f * (hfrand(hs, 1) - 0.5f);             /* the strand's own phase */
            float r = R * (0.75f + 0.5f * hfrand(hs, 2));             /* and radius */
            float dx = (hfrand(hs, 3) - 0.5f) * R * 0.7f;
            float width = cm_lerp(0.9f, 1.3f, defined) + 0.8f * hfrand(hs, 4);
            float start = 0.01f + 0.06f * hfrand(hs, 5), end = 0.72f + 0.28f * hfrand(hs, 6);
            float tone = gtone * (0.94f + 0.12f * hfrand(hs, 7));
            /* period skipping: a run of one period where the strand leaves the curl */
            bool skips = hfrand(hs, 8) < cm_lerp(0.35f, 0.12f, defined);
            float sk0 = 0.2f + 0.6f * hfrand(hs, 9), sk1 = sk0 + P;
            float th_prev = 0, x_prev = 0;
            bool in_skip = false;
            float th = gph + own;
            for (float y = start * H; y < end * H; y += 0.35f) {
                float v = y / H;
                /* phase locking: strong at the root, easing off to the tips (picked-out hair less) */
                float lock = cm_lerp(0.55f, 0.95f, defined) * (1.0f - 0.75f * cm_smoothstep(0.15f, 0.95f, v));
                /* the turning, reversed past each switchback */
                float dir = 1.0f;
                for (int k = 0; k < nsw; ++k)
                    if (v > sw[k]) dir = -dir;
                float dth = 6.2832f / (P * H) * 0.35f * dir;
                th += dth;
                float phase = th - own * lock;
                float x, z;
                if (skips && v > sk0 && v < sk1) {
                    /* a straight run across the turn it skips */
                    float t = (v - sk0) / P;
                    if (!in_skip) th_prev = phase, x_prev = gc + dx + r * cm_cos(phase), in_skip = true;
                    float x_end = gc + dx + r * cm_cos(th_prev + 6.2832f * dir);
                    x = cm_lerp(x_prev, x_end, t) + r * 0.6f * cm_sin(t * 3.1416f) * (dx >= 0 ? 1.0f : -1.0f);
                    z = 0.8f;
                } else {
                    x = gc + dx + r * cm_cos(phase);
                    z = cm_sin(phase);
                }
                /* the loose ends of picked-out hair fan out */
                x += (1.0f - defined) * 3.0f * cm_noise3(kly_v3(v * 40.0f, (float)s, (float)g), seed) * cm_smoothstep(0.5f, 1.0f, v);
                float taper = 1.0f - cm_smoothstep(end - 0.2f, end, v);
                float in = cm_smoothstep(start, start + 0.06f, v);
                /* the front of a turn lighter than its back; darker roots */
                float shade = 0.62f + 0.38f * (0.5f + 0.5f * z);
                float root = 0.6f + 0.4f * cm_smoothstep(0.0f, 0.3f, v);
                float hw = 0.5f * width * (0.4f + 0.6f * taper);
                dab(c, x0, cw, x, y, hw, (0.65f + 0.35f * taper) * in, z, tone * shade * root);
            }
        }
    }
}

/* Each column paints only its own texels: the columns on the workers. */
static void column_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    StrandCanvas *cv = ctx;
    for (uint32_t col = begin; col < end; ++col) {
        uint32_t x0 = col * 64u, seed = cm_hash_u32(col * 7919u + 17u);
        if (col < 4) paint_lock(cv, x0, 64, seed);
        else paint_coils(cv, x0, 64, seed, col < 6 ? 1.0f : 0.0f);
    }
}

void hair_texture(KlyCharBytes *px, uint32_t *w, uint32_t *h, uint32_t *mips, KlyJobSystem *jobs) {
    const uint32_t W = 64 * HAIR_TEX_COLS, H = 256;
    *w = W, *h = H;
    kly_vec_resize(px, W * H * 4);
    StrandCanvas cv = { W, H, kly_calloc((size_t)W * H, sizeof(float)), kly_calloc((size_t)W * H, sizeof(float)),
                        kly_alloc(sizeof(float) * W * H) };
    for (size_t i = 0; i < (size_t)W * H; ++i) cv.depth[i] = -2.0f;
    kly_job_parallel_for(jobs, HAIR_TEX_COLS, 1, column_chunk, &cv);
    float *val = cv.val, *alpha = cv.alpha;
    kly_free(cv.depth);
    for (uint32_t i = 0; i < W * H; ++i) {
        /* the tips a touch warmer (sun-bleached), as a tint of the colour */
        float tip = cm_smoothstep(0.5f, 0.98f, ((float)(i / W) + 0.5f) / (float)H);
        KlyVec3 s = char_linear_to_srgb3(kly_v3(val[i], val[i] * (1.0f - 0.04f * tip), val[i] * (1.0f - 0.12f * tip)));
        px->data[4 * i] = (uint8_t)(cm_saturate(s.x) * 255.0f + 0.5f);
        px->data[4 * i + 1] = (uint8_t)(cm_saturate(s.y) * 255.0f + 0.5f);
        px->data[4 * i + 2] = (uint8_t)(cm_saturate(s.z) * 255.0f + 0.5f);
        px->data[4 * i + 3] = (uint8_t)(cm_saturate(alpha[i]) * 255.0f + 0.5f);
    }
    kly_free(val);
    kly_free(alpha);
    /* mips: colour averaged where there is coverage, alpha rescaled to the
     * top level's coverage */
    uint32_t total0 = 0;
    for (uint32_t i = 0; i < W * H; ++i) total0 += px->data[4 * i + 3] >= 128;
    float cov0 = (float)total0 / (float)(W * H);
    uint32_t levels = 1, cw = W, ch = H;
    size_t off = 0;
    float *a = kly_alloc(sizeof(float) * (W / 2) * (H / 2));
    while (cw > 1 || ch > 1) {
        uint32_t nw = cw > 1 ? cw / 2 : 1, nh = ch > 1 ? ch / 2 : 1;
        size_t at = px->len;
        kly_vec_resize(px, (uint32_t)(at + (size_t)nw * nh * 4));
        const uint8_t *src = px->data + off;
        uint8_t *dst = px->data + at;
        for (uint32_t y = 0; y < nh; ++y)
            for (uint32_t x = 0; x < nw; ++x) {
                float cs[3] = { 0, 0, 0 }, as = 0;
                for (int k = 0; k < 4; ++k) {
                    uint32_t sx = KLY_MIN(2 * x + (uint32_t)(k & 1), cw - 1), sy = KLY_MIN(2 * y + (uint32_t)(k >> 1), ch - 1);
                    const uint8_t *s = &src[((size_t)sy * cw + sx) * 4];
                    float al = (float)s[3] / 255.0f;
                    for (int c = 0; c < 3; ++c) cs[c] += (float)s[c] * al;
                    as += al;
                }
                uint8_t *d = &dst[((size_t)y * nw + x) * 4];
                const uint8_t *first = &src[((size_t)KLY_MIN(2 * y, ch - 1) * cw + KLY_MIN(2 * x, cw - 1)) * 4];
                for (int c = 0; c < 3; ++c) d[c] = as > 0 ? (uint8_t)(cs[c] / as + 0.5f) : first[c];
                a[(size_t)y * nw + x] = as * 0.25f;
            }
        /* the scale that gives the top level's coverage (bisection) */
        float lo = 0.25f, hi = 8.0f;
        for (int it = 0; it < 20; ++it) {
            float mid = 0.5f * (lo + hi);
            uint32_t c = 0;
            for (uint32_t i = 0; i < nw * nh; ++i) c += a[i] * mid >= 0.5f;
            if ((float)c / (float)(nw * nh) < cov0) lo = mid;
            else hi = mid;
        }
        float scale = 0.5f * (lo + hi);
        for (uint32_t i = 0; i < nw * nh; ++i) dst[4 * i + 3] = (uint8_t)(cm_saturate(a[i] * scale) * 255.0f + 0.5f);
        off = at;
        cw = nw, ch = nh;
        levels++;
    }
    kly_free(a);
    *mips = levels;
}
