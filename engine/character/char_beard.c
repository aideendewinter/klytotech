/* Sculpted facial hair: a beard's mass.
 *
 * A beard is sculpted the way the scalp's hair is (char_sculpt.c): one
 * mass over the skin with big locks in it, not a shell offset from the
 * face. The mass is a height field over the lower face on a cylindrical
 * grid (columns round a vertical axis behind the mouth, rows down the
 * face), each node the template's outermost skin along its ray (the head
 * and neck quads rasterized into the grid, as a depth buffer keeps the
 * nearest surface):
 *
 * - its thickness designed over the face: thin by the mouth, where it
 *   wraps the lips with a small clearance (the lips show, no ring of skin
 *   round them), fuller down the cheeks to the jaw and the chin, its edge
 *   along the cheek line soft (rounded and feathered by coverage);
 * - below the chin it hangs: each column keeps the chin's reach as it
 *   comes down over the neck (a curtain slanting in a little), to its
 *   bottom, which rises along the jaw towards the ears;
 * - its locks: the hair flows down and in towards the chin, and big
 *   clumps follow that flow as rounded ridges with grooves between them
 *   (a smooth maximum of their domes, as the scalp's locks meet); the
 *   bottom edge comes down to a tapered point under each clump, so the
 *   clumps' tips are the mass's own, not tabs stuck on it.
 *
 * The moustache's two sculpted masses (char_locks.c) lie on it; a goatee
 * is the chin's part of the mass, a short beard all of it close to the
 * skin, a moustache the lip's part alone. Every vertex binds to the skin
 * under it (char_locks.c), so the mass follows the jaw, the expressions
 * and live shapes; what hangs below the chin binds to the jaw above it. */
#include "character_internal.h"

#include <math.h>

#define BW 100 /* columns round the face (closer together in front) */
#define BH 84  /* rows down it */

typedef struct BNode {
    float r;      /* the skin's distance from the axis along the node's ray (0: none) */
    KlyVec3 s;    /* the skin point */
    uint8_t part; /* G_HEAD or G_NECK */
    uint8_t lip;  /* a lip (or the mouth) is outermost here */
} BNode;

typedef struct BSpec {
    float cheek, jaw, chin, front; /* thickness: cheeks, jaw line, chin; the chin's reach forward */
    float near;                    /* by the mouth */
    float clear;                   /* the clearance round the lips */
    float drop, tip;               /* hanging below the chin; the clumps' tips below that */
    float dphi;                    /* the clumps' spacing (radians of the flow at the bottom) */
    float conv;                    /* the flow's convergence towards the chin */
    float groove;                  /* the grooves' depth (of the thickness) */
    float band;                    /* the soft edge at the cheek line */
    float slope;                   /* the hanging part's slant in (metres in per metre down) */
    float under;                   /* the underside's rise from the bottom's reach to the throat */
} BSpec;

struct BeardMass {
    float th0, th1, y0, y1; /* the columns' angles, the rows' heights (y0 the top) */
    float ax, az;           /* the axis */
    BNode *node;            /* BH x BW */
    float *R;               /* the mass's radius per node (0: none) */
    float *Ro;              /* its outer surface's (past its edge: under the skin) */
    float yb[BW], rtip[BW]; /* per column: the bottom's height and its reach there */
    float slope;            /* the underside's rise back to the throat (metres up per metre in) */
    const CharRest *bd;
    const CharField *fd;
};

#define BLIFT 0.0011f /* the mass's least height over the skin */

static float bhash(uint32_t h, uint32_t k) { return cm_hash_f(cm_hash_u32(h * 0x2545f491u + k * 0x9e3779b9u + 11u)); }

static bool beard_spec(int kind, BSpec *sp) {
    memset(sp, 0, sizeof *sp);
    sp->clear = 0.0022f, sp->band = 0.009f, sp->slope = 0.30f, sp->conv = 0.55f, sp->under = 0.9f;
    switch (kind) {
    case KLY_CHAR_FACIAL_FULL_BEARD:
        sp->cheek = 0.0065f, sp->jaw = 0.012f, sp->chin = 0.016f, sp->front = 0.008f, sp->near = 0.0042f;
        sp->drop = 0.030f, sp->tip = 0.022f, sp->dphi = 0.36f, sp->groove = 0.38f, sp->band = 0.014f;
        return true;
    case KLY_CHAR_FACIAL_SHORT_BEARD:
        sp->cheek = 0.0032f, sp->jaw = 0.0045f, sp->chin = 0.0055f, sp->front = 0.002f, sp->near = 0.0028f;
        sp->drop = 0.004f, sp->tip = 0.005f, sp->dphi = 0.22f, sp->groove = 0.22f, sp->band = 0.006f, sp->slope = 0.6f;
        return true;
    case KLY_CHAR_FACIAL_GOATEE:
        sp->cheek = 0.005f, sp->jaw = 0.008f, sp->chin = 0.011f, sp->front = 0.006f, sp->near = 0.0038f;
        sp->drop = 0.016f, sp->tip = 0.011f, sp->dphi = 0.26f, sp->groove = 0.28f, sp->band = 0.006f, sp->conv = 0.9f;
        return true;
    default: return false; /* a moustache alone: its two masses (char_locks.c) */
    }
}

/* ---- the grid: the template's outermost skin per node ---- */

/* The columns' angles: u (-1..1 across the grid) warped so they lie four
 * times closer in front, at the mouth, than at the sides. */
#define BWARP 0.4f
static float col_angle(const struct BeardMass *g, float u) { return g->th1 * (BWARP * u + (1.0f - BWARP) * u * u * u); }
static float col_of(const struct BeardMass *g, float th) {
    float t = cm_clamp(th / g->th1, -1.2f, 1.2f), u = t;
    for (int it = 0; it < 8; ++it) u -= (BWARP * u + (1.0f - BWARP) * u * u * u - t) / (BWARP + 3.0f * (1.0f - BWARP) * u * u);
    return (u + 1.0f) * 0.5f * (float)(BW - 1);
}
static float col_th(const struct BeardMass *g, float fx) { return col_angle(g, 2.0f * fx / (float)(BW - 1) - 1.0f); }

static void node_at(const struct BeardMass *g, int ix, int iy, float *th, float *y) {
    *th = col_th(g, (float)ix);
    *y = g->y0 + (g->y1 - g->y0) * (float)iy / (float)(BH - 1);
}

static KlyVec3 ray_dir(float th) { return kly_v3(cm_sin(th), 0, cm_cos(th)); }

static void raster(struct BeardMass *g, const CharBase *b) {
    for (uint32_t f = 0; f < b->nf; ++f) {
        uint8_t part = b->ftag[f].part;
        uint32_t fl = b->ftag[f].flags;
        if (part != G_HEAD && part != G_NECK) continue;
        if (fl & (FL_EYE_SOCKET | FL_LID_UPPER | FL_LID_LOWER)) continue;
        /* the lips' red as the skin paints it (from the lip line to where
         * they meet) and the mouth's inside */
        bool lip = (fl & (FL_VERMILION | FL_MOUTH_IN | FL_LIP_INNER)) != 0;
        const uint32_t *q = &b->quads[4 * f];
        KlyVec3 P[4];
        float cx[4], cy[4], rr[4];
        bool skip = false;
        for (int k = 0; k < 4 && !skip; ++k) {
            P[k] = b->v0[q[k]];
            float dx = P[k].x - g->ax, dz = P[k].z - g->az;
            float th = cm_atan2(dx, dz);
            rr[k] = sqrtf(dx * dx + dz * dz);
            if (rr[k] < 0.01f || th < g->th0 - 0.25f || th > g->th1 + 0.25f) skip = true;
            cx[k] = col_of(g, th);
            cy[k] = (P[k].y - g->y0) / (g->y1 - g->y0) * (float)(BH - 1);
        }
        if (skip) continue;
        /* facing out along the rays (not the mouth's inside, nor what
         * turns away from them) */
        KlyVec3 fn = kly_v3_cross(kly_v3_sub(P[2], P[0]), kly_v3_sub(P[3], P[1]));
        KlyVec3 c = kly_v3_scale(kly_v3_add(kly_v3_add(P[0], P[1]), kly_v3_add(P[2], P[3])), 0.25f);
        KlyVec3 rd = kly_v3(c.x - g->ax, 0, c.z - g->az);
        if (kly_v3_dot(fn, rd) <= 0) continue;
        static const int tris[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } };
        for (int t = 0; t < 2; ++t) {
            int a = tris[t][0], bb = tris[t][1], cc = tris[t][2];
            float x0 = fminf(cx[a], fminf(cx[bb], cx[cc])), x1 = fmaxf(cx[a], fmaxf(cx[bb], cx[cc]));
            float y0 = fminf(cy[a], fminf(cy[bb], cy[cc])), y1 = fmaxf(cy[a], fmaxf(cy[bb], cy[cc]));
            int ix0 = KLY_MAX((int)ceilf(x0 - 1e-4f), 0), ix1 = KLY_MIN((int)floorf(x1 + 1e-4f), BW - 1);
            int iy0 = KLY_MAX((int)ceilf(y0 - 1e-4f), 0), iy1 = KLY_MIN((int)floorf(y1 + 1e-4f), BH - 1);
            float den = (cy[bb] - cy[cc]) * (cx[a] - cx[cc]) + (cx[cc] - cx[bb]) * (cy[a] - cy[cc]);
            if (fabsf(den) < 1e-9f) continue;
            for (int iy = iy0; iy <= iy1; ++iy)
                for (int ix = ix0; ix <= ix1; ++ix) {
                    float px = (float)ix, py = (float)iy;
                    float l0 = ((cy[bb] - cy[cc]) * (px - cx[cc]) + (cx[cc] - cx[bb]) * (py - cy[cc])) / den;
                    float l1 = ((cy[cc] - cy[a]) * (px - cx[cc]) + (cx[a] - cx[cc]) * (py - cy[cc])) / den;
                    float l2 = 1.0f - l0 - l1;
                    if (l0 < -1e-4f || l1 < -1e-4f || l2 < -1e-4f) continue;
                    float r = l0 * rr[a] + l1 * rr[bb] + l2 * rr[cc];
                    BNode *nd = &g->node[iy * BW + ix];
                    if (r <= nd->r) continue;
                    float th, yy;
                    node_at(g, ix, iy, &th, &yy);
                    KlyVec3 d = ray_dir(th);
                    nd->r = r;
                    nd->s = kly_v3(g->ax + d.x * r, yy, g->az + d.z * r);
                    nd->part = part;
                    nd->lip = lip;
                }
        }
    }
}

/* ---- the mass ---- */

/* Smooth maximum of the clumps' domes at flow coordinate phi: the top
 * dome (0..1), its side (-1..1), its clump; grooves where two meet. */
static float clump_dome(float phi, float dphi, float *side, int *clump) {
    float m1 = 0, m2 = 0;
    *side = 0, *clump = 0;
    int k0 = (int)floorf(phi / dphi + 0.5f);
    for (int k = k0 - 2; k <= k0 + 2; ++k) {
        uint32_t h = (uint32_t)(k + 1000);
        float c = ((float)k + 0.18f * (bhash(h, 1) - 0.5f)) * dphi, w = dphi * (0.62f + 0.16f * bhash(h, 2));
        float x = (phi - c) / w;
        if (fabsf(x) >= 1.0f) continue;
        float dn = cm_pow(1.0f - x * x, 0.6f);
        if (dn > m1) m2 = m1, m1 = dn, *side = x, *clump = k;
        else if (dn > m2) m2 = dn;
    }
    float kk = 0.3f, hd = m1 - m2;
    return cm_saturate(m1 + (hd < kk ? (kk - hd) * (kk - hd) / (4.0f * kk) : 0.0f));
}

/* The bottom's tips: a pointed lobe under each clump (0..1). */
static float clump_lobe(float phi, float dphi) {
    float best = 0;
    int k0 = (int)floorf(phi / dphi + 0.5f);
    for (int k = k0 - 2; k <= k0 + 2; ++k) {
        uint32_t h = (uint32_t)(k + 1000);
        float c = ((float)k + 0.18f * (bhash(h, 1) - 0.5f)) * dphi, w = dphi * (0.55f + 0.1f * bhash(h, 2));
        float x = fabsf(phi - c) / w;
        if (x >= 1.0f) continue;
        float l = (0.75f + 0.25f * bhash(h, 3)) * cm_pow(1.0f - x, 1.4f);
        best = fmaxf(best, l);
    }
    return best;
}

typedef struct BVert {
    float fx, fy;   /* grid point (columns, rows) */
    float e;        /* inside the beard (metres; < 0 out) */
    int32_t out;
} BVert;

/* The beard's field (char_hairfield.c's base layer): past the height
 * field's outer surface along the ray, or below the underside, which
 * rises from the bottom's reach (each column's) in to the throat, so what
 * hangs below the chin is a volume modelled from below, not a curtain;
 * and clear of the chest. */
static float beard_eval(const void *ctx, KlyVec3 p) {
    const struct BeardMass *g = ctx;
    float th = cm_atan2(p.x - g->ax, p.z - g->az);
    float fx = col_of(g, th), fy = (p.y - g->y0) / (g->y1 - g->y0) * (float)(BH - 1);
    int ix = (int)floorf(fx), iy = (int)floorf(fy);
    if (ix < 0 || iy < 0 || ix >= BW - 1 || iy >= BH - 1) return 0.02f;
    float tx = fx - (float)ix, ty = fy - (float)iy;
    int i = iy * BW + ix;
    if (g->node[i].r <= 0 || g->node[i + 1].r <= 0 || g->node[i + BW].r <= 0 || g->node[i + BW + 1].r <= 0) return 0.02f;
    float R = cm_lerp(cm_lerp(g->Ro[i], g->Ro[i + 1], tx), cm_lerp(g->Ro[i + BW], g->Ro[i + BW + 1], tx), ty);
    float rho = sqrtf((p.x - g->ax) * (p.x - g->ax) + (p.z - g->az) * (p.z - g->az));
    float f = rho - R;
    float yb = cm_lerp(g->yb[ix], g->yb[ix + 1], tx), rt = cm_lerp(g->rtip[ix], g->rtip[ix + 1], tx);
    if (rt > 0) {
        float under = yb + g->slope * cm_pos(rt - rho) - p.y, k = 0.002f;
        /* (a smooth maximum: the bottom's edge rounded) */
        float h = fmaxf(k - fabsf(f - under), 0.0f) / k;
        f = fmaxf(f, under) + h * h * k * 0.25f;
    }
    if (p.y < g->bd->joint[J_NECK].y + 0.01f) {
        float c = 0.002f - field_sdf(g->fd, p, GB(G_TORSO) | GB(G_CHEST));
        f = fmaxf(f, c);
    }
    return f;
}

struct BeardMass *beard_mass_build(const CharBase *b, int kind, CharPart *out, Vec3Vec *roots) {
    BSpec sp;
    if (!beard_spec(kind, &sp)) return NULL;
    const CharRest *bd = &b->rest0;
    KlyVec3 m = bd->land[L_MOUTH], chin = bd->land[L_CHIN], ear = bd->land[L_EAR_L];
    struct BeardMass *g = kly_calloc(1, sizeof *g);
    g->ax = 0.0f, g->az = ear.z - 0.004f;
    g->th0 = -1.95f, g->th1 = 1.95f;
    g->y0 = ear.y + 0.012f, g->y1 = chin.y - 0.085f;
    g->node = kly_calloc(BW * BH, sizeof(BNode));
    g->R = kly_calloc(BW * BH, sizeof(float));
    raster(g, b);
    /* a node the quads' edges left out between two found ones: between them */
    for (int iy = 1; iy + 1 < BH; ++iy)
        for (int ix = 1; ix + 1 < BW; ++ix) {
            BNode *nd = &g->node[iy * BW + ix];
            if (nd->r > 0) continue;
            for (int d = 0; d < 2 && nd->r <= 0; ++d) {
                const BNode *a = &g->node[d ? (iy - 1) * BW + ix : iy * BW + ix - 1], *c = &g->node[d ? (iy + 1) * BW + ix : iy * BW + ix + 1];
                if (a->r <= 0 || c->r <= 0) continue;
                float th, yy;
                node_at(g, ix, iy, &th, &yy);
                KlyVec3 dd = ray_dir(th);
                nd->r = 0.5f * (a->r + c->r);
                nd->s = kly_v3(g->ax + dd.x * nd->r, yy, g->az + dd.z * nd->r);
                nd->part = a->part == G_HEAD || c->part == G_HEAD ? G_HEAD : G_NECK;
                nd->lip = a->lip && c->lip;
            }
        }
    /* the lips' nodes (their skin points), for the clearance round them */
    Vec3Vec lips = { 0 };
    for (int i = 0; i < BW * BH; ++i)
        if (g->node[i].r > 0 && g->node[i].lip) kly_vec_push(&lips, g->node[i].s);
    /* per column: the jaw line (the lowest head node) and its skin point */
    float yj[BW];
    KlyVec3 sj[BW];
    for (int ix = 0; ix < BW; ++ix) {
        yj[ix] = g->y0, sj[ix] = kly_v3(0, g->y0, 0);
        for (int iy = 0; iy < BH; ++iy) {
            const BNode *nd = &g->node[iy * BW + ix];
            if (nd->r > 0 && nd->part == G_HEAD) yj[ix] = nd->s.y, sj[ix] = nd->s;
        }
    }
    float yb_front = chin.y - sp.drop;
    float *E = kly_calloc(BW * BH, sizeof(float)), *dome = kly_calloc(BW * BH, sizeof(float)), *sidev = kly_calloc(BW * BH, sizeof(float));
    int32_t *clump = kly_calloc(BW * BH, sizeof(int32_t));
    float *dmv = kly_calloc(BW * BH, sizeof(float)), *fieldv = kly_calloc(BW * BH, sizeof(float));
    float *rb = kly_calloc(BW * BH, sizeof(float)); /* the mass's base: the skin, or the lower lip's fold filled */
    float *Ro = kly_calloc(BW * BH, sizeof(float));
    uint8_t *lim = kly_calloc(BW * BH, 1); /* what bounds it there: 0 the cheek line, 1 the mouth, 2 the bottom */
    for (int ix = 0; ix < BW; ++ix) {
        float th, yy;
        node_at(g, ix, 0, &th, &yy);
        float ath = fabsf(th), fr = 1.0f - cm_smoothstep(0.3f, 1.1f, ath);
        /* the bottom: below the chin in front, rising to the jaw line at the
         * sides, pointed under each clump */
        float g_bot = 1.0f + sp.conv;
        float lobe = clump_lobe(th * g_bot, sp.dphi);
        float yb = cm_lerp(yb_front, yj[ix] + 0.003f, cm_smoothstep(0.35f, 1.05f, ath)) - sp.tip * lobe * (0.4f + 0.6f * fr);
        float Rjaw = 0, yjaw = yj[ix];
        /* the lower lip's fullest reach in this column and its lowest node */
        float rlip = 0, ylip = 1e9f;
        for (int iy = 0; iy < BH; ++iy) {
            const BNode *nd = &g->node[iy * BW + ix];
            node_at(g, ix, iy, &th, &yy);
            if (nd->r > 0 && nd->lip && yy < m.y) rlip = fmaxf(rlip, nd->r), ylip = fminf(ylip, yy);
        }
        for (int iy = 0; iy < BH; ++iy) {
            int i = iy * BW + ix;
            BNode *nd = &g->node[i];
            node_at(g, ix, iy, &th, &yy);
            E[i] = -1.0f;
            if (nd->r <= 0) continue;
            KlyVec3 s = nd->s;
            bool neck = nd->part == G_NECK;
            /* where it grows (metres from its edge; the lips' term aside:
             * the clearance round them is measured on the mesh) */
            float f = nd->lip ? -1.0f : char_beard_region(bd, s, kind, neck);
            /* a goatee: rounded round the chin, below the mouth (its
             * moustache is the two masses over the lip) */
            if (kind == KLY_CHAR_FACIAL_GOATEE) {
                float up = cm_pos(s.y - (m.y - 0.009f));
                f = fminf(f, 0.025f - sqrtf(s.x * s.x * (1.0f + 30.0f * cm_pos(m.y - 0.02f - s.y)) + 4.0f * up * up));
            }
            float dm = 1.0f;
            for (uint32_t k = 0; k < lips.len; ++k) dm = fminf(dm, kly_v3_dist(s, lips.data[k]));
            if (nd->lip) dm = 0;
            dmv[i] = dm, fieldv[i] = f;
            /* under the lower lip the beard fills the fold below it (it
             * grows out from a little inside the lip's reach, falling back
             * to the skin over a centimetre from the lip), so it meets the
             * lip's red rather than stepping down into the fold */
            rb[i] = nd->r;
            if (!nd->lip && rlip > 0 && yy < ylip) {
                float fill = rlip - 0.0015f - 0.5f * dm;
                if (fill > nd->r) rb[i] = nd->r + (fill - nd->r) * (1.0f - cm_smoothstep(0.004f, 0.012f, dm));
            }
            /* the flow down and in towards the chin, and its clumps */
            float gy = 1.0f + sp.conv * cm_smoothstep(m.y + 0.02f, yb_front, yy);
            float phi = th * gy, sd;
            int ck;
            float dn = clump_dome(phi, sp.dphi, &sd, &ck);
            dome[i] = dn, sidev[i] = sd, clump[i] = ck;
            /* the thickness designed over the face */
            float down = cm_smoothstep(m.y + 0.01f, yj[ix], yy);
            float t = sp.cheek + (cm_lerp(sp.jaw, sp.chin, fr) - sp.cheek) * down + sp.front * fr * down;
            /* thinner back towards the ear (the sideburn), so the cheek line
             * is soft, not a wall */
            t *= 0.25f + 0.75f * cm_smoothstep(ear.z + 0.004f, ear.z + 0.055f, s.z);
            t = cm_lerp(sp.near, t, cm_smoothstep(sp.clear, sp.clear + 0.018f, dm));
            float edge = cm_smoothstep(0.0f, sp.band, f);
            edge = sqrtf(edge) * (0.6f + 0.4f * edge);
            float rim = sqrtf(cm_smoothstep(sp.clear, sp.clear + 0.0028f, dm));
            float hgt = t * edge * rim;
            /* grooves between the clumps (shallower towards the edges) */
            hgt *= 1.0f - sp.groove * (1.0f - dn) * edge * rim;
            float R = rb[i] + hgt;
            float e = fminf(f, dm - sp.clear);
            lim[i] = f <= dm - sp.clear ? 0 : 1;
            /* below the jaw line: hanging from the jaw's reach, slanting in */
            if (neck && Rjaw > 0 && yy > yb - 0.02f) {
                /* (thinning out towards the sides: no cut where it stops) */
                float hang = nd->r + (Rjaw - sp.slope * (yjaw - yy) - nd->r) * (1.0f - cm_smoothstep(0.45f, 1.05f, ath));
                if (hang > R) R = hang, e = fmaxf(e, 0.004f), lim[i] = 2;
            }
            /* (the bottom is the underside's: base_eval cuts it from below) */
            E[i] = e;
            g->R[i] = e > 0 ? R : 0.0f;
            /* past its edge it dives under the skin */
            Ro[i] = e > 0 ? R + BLIFT : rb[i] + BLIFT - (BLIFT + 0.002f) * cm_smoothstep(0.0f, 0.003f, -e);
            if (!neck) Rjaw = e > 0 ? R : 0.0f, yjaw = yy;
        }
        g->yb[ix] = yb;
    }
    /* each column's reach at its bottom (where the underside starts) */
    for (int ix = 0; ix < BW; ++ix) {
        float fy = (g->yb[ix] - g->y0) / (g->y1 - g->y0) * (float)(BH - 1);
        int iy = KLY_CLAMP((int)floorf(fy + 0.5f), 0, BH - 1);
        float best = 0;
        for (int d = -2; d <= 2; ++d) {
            int y = iy + d;
            if (y < 0 || y >= BH) continue;
            if (g->R[y * BW + ix] > 0) best = fmaxf(best, g->R[y * BW + ix]);
        }
        g->rtip[ix] = best;
    }
    kly_vec_free(&lips);
    /* the mass's field: the height field's volume (skin to Ro) cut from
     * below by the underside, which rises from the bottom's reach back
     * to the throat, and kept clear of the chest */
    g->Ro = Ro;
    g->bd = bd, g->fd = b->field0;
    g->slope = sp.under;
    HairField f;
    hf_init(&f);
    f.base = beard_eval, f.ctx = g;
    /* columns: the nodes on the skin, out along their rays */
    const float dz = 0.002f, z0 = -(dz + 0.0005f);
    KlyVec3 *cs = kly_calloc(BW * BH, sizeof(KlyVec3)), *cd = kly_calloc(BW * BH, sizeof(KlyVec3));
    uint8_t *ok = kly_calloc(BW * BH, 1);
    int16_t *ztop = kly_calloc(BW * BH, sizeof(int16_t));
    float hmax = 0;
    for (int i = 0; i < BW * BH; ++i)
        if (g->node[i].r > 0) hmax = fmaxf(hmax, Ro[i] - g->node[i].r);
    int nz = KLY_CLAMP((int)ceilf((hmax + 2.0f * f.margin - z0) / dz) + 2, 4, 64);
    for (int iy = 0; iy < BH; ++iy)
        for (int ix = 0; ix < BW; ++ix) {
            int i = iy * BW + ix;
            /* (not over the lips' red or into the mouth: the mass has
             * dived under the skin before it, and goes no further) */
            if (g->node[i].r <= 0 || g->node[i].lip) continue;
            float th, yy;
            node_at(g, ix, iy, &th, &yy);
            ok[i] = 1, cs[i] = g->node[i].s, cd[i] = ray_dir(th);
            /* (up to its neighbours' heights: the sides of what hangs) */
            float h = 0;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    int x = ix + dx, y = iy + dy;
                    if (x < 0 || y < 0 || x >= BW || y >= BH || g->node[y * BW + x].r <= 0) continue;
                    h = fmaxf(h, Ro[y * BW + x] - g->node[i].r);
                }
            ztop[i] = (int16_t)KLY_CLAMP((int)ceilf((h + f.margin - z0) / dz) + 1, 1, nz - 1);
        }
    HfGrid grid = { BW, BH, nz, z0, dz, cs, cd, ok, ztop, 2 };
    HfMesh mesh = { 0 };
    hf_mesh(&f, &grid, NULL, &mesh);
    uint32_t first = out->p.len;
    for (uint32_t v = 0; v < mesh.p.len; ++v) {
        KlyVec3 p = mesh.p.data[v], nrm = mesh.n.data[v];
        float th = cm_atan2(p.x - g->ax, p.z - g->az), yy = p.y;
        float fx = cm_clamp(col_of(g, th), 0.0f, (float)(BW - 1)), fy = cm_clamp((yy - g->y0) / (g->y1 - g->y0) * (float)(BH - 1), 0.0f, (float)(BH - 1));
        /* the node nearest (its root, clump and bound) and the nodes' data
         * between (found ones only) */
        int ix = (int)floorf(fx + 0.5f), iy = (int)floorf(fy + 0.5f);
        int ni = iy * BW + ix;
        if (g->node[ni].r <= 0) {
            float bd2 = 1e9f;
            for (int dy = -2; dy <= 2; ++dy)
                for (int dx = -2; dx <= 2; ++dx) {
                    int x = ix + dx, y = iy + dy;
                    if (x < 0 || y < 0 || x >= BW || y >= BH || g->node[y * BW + x].r <= 0) continue;
                    float d2 = (float)(dx * dx + dy * dy);
                    if (d2 < bd2) bd2 = d2, ni = y * BW + x;
                }
            ix = ni % BW, iy = ni / BW;
        }
        int x0 = KLY_MIN((int)floorf(fx), BW - 2), y0 = KLY_MIN((int)floorf(fy), BH - 2);
        float tx = fx - (float)x0, ty = fy - (float)y0, wsum = 0, dn = 0, sd = 0, dm = 0, fv = 0;
        for (int k = 0; k < 4; ++k) {
            int x = x0 + (k & 1), y = y0 + (k >> 1), i = y * BW + x;
            if (g->node[i].r <= 0) continue;
            float w = ((k & 1) ? tx : 1.0f - tx) * ((k >> 1) ? ty : 1.0f - ty) + 1e-6f;
            wsum += w, dn += w * dome[i], sd += w * sidev[i], dm += w * dmv[i], fv += w * fieldv[i];
        }
        if (wsum > 0) dn /= wsum, sd /= wsum, dm /= wsum, fv /= wsum;
        else dn = dome[ni], sd = sidev[ni], dm = dmv[ni], fv = fieldv[ni];
        bool hanging = g->node[ni].part == G_NECK || lim[ni] == 2;
        /* coverage feathered just inside the cheek line (the mouth's rim
         * and what hangs are solid) */
        float nzv = cm_noise3(kly_v3(th * 40.0f, yy * 30.0f, 1.5f), 0xbea7du);
        float alpha = cm_smoothstep(0.0f, 1.0f, fv / 0.004f + 0.2f * nzv);
        if (dm < 0.02f) alpha = fmaxf(alpha, cm_smoothstep(sp.clear, sp.clear + 0.002f, dm));
        if (hanging) alpha = 1.0f;
        /* u across its clump, v down along it (decimetres) */
        part_vertex(out, p, kly_v2(0.5f + 0.5f * sd, 10.0f * (g->y0 - yy)), 0);
        /* the root it binds by: its skin, or the jaw above it */
        kly_vec_push(roots, g->node[ni].part == G_NECK ? sj[ix] : g->node[ni].s);
        /* the hair shader's data: grooves, the mouth's rim and the
         * underside darker (and where the field closes in), each clump its
         * tone, lighter towards the tips */
        float ao = cm_lerp(0.70f, 1.0f, cm_smoothstep(0.05f, 0.8f, dn));
        ao *= cm_lerp(0.82f, 1.0f, cm_smoothstep(sp.clear, sp.clear + 0.008f, dm));
        float occ = 0;
        static const float dl[2] = { 0.002f, 0.005f };
        for (int k = 0; k < 2; ++k) occ += 0.5f * cm_saturate((dl[k] - hf_eval(&f, kly_v3_add(p, kly_v3_scale(nrm, dl[k])))) / dl[k]);
        ao *= cm_lerp(0.7f, 1.0f, 1.0f - occ) * cm_lerp(1.0f, 0.72f, cm_saturate(-nrm.y));
        uint32_t ch = (uint32_t)(clump[ni] + 2000);
        float val = (bhash(ch, 5) - 0.5f) * 0.22f + 0.06f * cm_cos(5.0f * sd + 6.2831853f * bhash(ch, 6)) - 0.12f * (1.0f - dn) +
                    0.10f * cm_smoothstep(m.y - 0.01f, yb_front, yy) - 0.10f * (1.0f - cm_smoothstep(0.0f, 0.012f, fv));
        float shift = (bhash(ch, 7) - 0.5f) * 0.7f * dn;
        kly_vec_push(&out->col, kly_v4(cm_saturate(ao), cm_saturate(0.5f + 0.5f * val), cm_saturate(0.5f + 0.5f * shift), alpha));
        /* the strands: down along the flow, in towards the chin */
        float R = sqrtf((p.x - g->ax) * (p.x - g->ax) + (p.z - g->az) * (p.z - g->az));
        float gy = 1.0f + sp.conv * cm_smoothstep(m.y + 0.02f, yb_front, yy);
        float dgy = (1.0f + sp.conv * cm_smoothstep(m.y + 0.02f, yb_front, yy - 0.003f)) - gy;
        float th2 = th * gy / (gy + dgy);
        KlyVec3 d = ray_dir(th), d2 = ray_dir(th2);
        KlyVec3 dir = kly_v3_sub(kly_v3(g->ax + d2.x * R, yy - 0.003f, g->az + d2.z * R), kly_v3(g->ax + d.x * R, yy, g->az + d.z * R));
        kly_vec_push(&out->dir, kly_v3_len2(dir) > 1e-12f ? kly_v3_norm(dir) : kly_v3(0, -1, 0));
    }
    for (uint32_t i = 0; i < mesh.tri.len; ++i) kly_vec_push(&out->tri, first + mesh.tri.data[i]);
    for (int l = 0; l < 2; ++l)
        for (uint32_t i = 0; i < mesh.tri_lod[l].len; ++i) kly_vec_push(&out->tri_lod[l], first + mesh.tri_lod[l].data[i]);
    hf_mesh_free(&mesh);
    hf_free(&f);
    kly_free(cs), kly_free(cd), kly_free(ok), kly_free(ztop);
    kly_free(E);
    kly_free(dome);
    kly_free(sidev);
    kly_free(clump);
    kly_free(dmv);
    kly_free(rb);
    kly_free(fieldv);
    kly_free(lim);
    return g;
}

float beard_mass_height(const struct BeardMass *g, KlyVec3 p) {
    if (!g) return 0.0f;
    float th = cm_atan2(p.x - g->ax, p.z - g->az);
    float fx = col_of(g, th), fy = (p.y - g->y0) / (g->y1 - g->y0) * (float)(BH - 1);
    int ix = (int)floorf(fx + 0.5f), iy = (int)floorf(fy + 0.5f);
    if (ix < 0 || iy < 0 || ix >= BW || iy >= BH) return 0.0f;
    int i = iy * BW + ix;
    return g->R[i] > 0 ? g->R[i] - g->node[i].r : 0.0f;
}

void beard_mass_free(struct BeardMass *g) {
    if (!g) return;
    kly_free(g->node);
    kly_free(g->R);
    kly_free(g->Ro);
    kly_free(g);
}
