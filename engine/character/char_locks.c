/* What grows from a style's hair volume (HairVol, char_hair.c) besides
 * the cap and the guide strands: lock cards over the scalp, the
 * hairline's fringe and edges, facial hair's locks, and the scalp's own
 * braids, knots, buns and puffs.
 *
 * Lock cards are the hair volume's layers (after the layered cards of
 * production card hair, and the wisps Strands2Cards groups strands into:
 * Tojo et al., "Strands2Cards", SIGGRAPH Asia 2025): every lock is a
 * ribbon grown from a root on the scalp along the style's growth field,
 * lying on the volume at its layer's height (rising from the under-layer
 * at the root, so it tucks in, to its layer: a mid layer and a top one),
 * three vertices across with the middle one raised, so its normals roll
 * across it like a rounded lock. Ribbons sample the cards' strand texture
 * (one column each: straight locks, or the coils of curly and coily hair,
 * defined or picked out by the coil definition). They are bound to the
 * body like the cap (the nearest triangle and an offset in its frame) and
 * not pushed out (they lie over the cap, which is), so they follow every
 * morph and live shape through their bindings; short and coily styles'
 * locks spring with the cap's guides.
 *
 * The scalp's own shapes (cornrows along their parting lines, the roots
 * of box braids, locs and twists down to where their strands hang, bantu
 * knots on their sections, afro puffs, a bun) are tubes and knots on the
 * cap, in the atlas's strand strip; the style guides for Black hair in
 * games and graphics (Darke, Olander and Kim, "More Than Killmonger Locs:
 * A Style Guide for Black Hair (in Computer Graphics)", 2024; Dove and
 * Unilever, "Code My Crown", 2022) list these protective styles, the
 * edges laid along the hairline, and coiled textures from defined coils
 * to picked-out afros, which the creator covers. */
#include "character_internal.h"

#include <math.h>

#include "kly/job.h"

/* Appends a generated part's triangles to an attachment, every vertex to
 * be bound to the nearest triangle (attach_bind). */
static void append_part(CharAttach *a, const CharPart *p) {
    bool weld = a->weld.len == a->p.len;
    uint32_t base = a->p.len;
    for (uint32_t i = 0; i < p->p.len; ++i) {
        if (weld) kly_vec_push(&a->weld, a->p.len);
        kly_vec_push(&a->p, p->p.data[i]);
        kly_vec_push(&a->uv, p->uv.data[i]);
        CharBind bd = { 0 };
        bd.kind = 1;
        kly_vec_push(&a->bind, bd);
    }
    for (uint32_t i = 0; i < p->tri.len; ++i) kly_vec_push(&a->tri, base + p->tri.data[i]);
    /* its levels of detail (sculpted hair: every one of its triangles is
     * in each level, coarser or as it is) */
    for (int l = 0; l < 2; ++l)
        for (uint32_t i = 0; i < p->tri_lod[l].len; ++i) kly_vec_push(&a->tri_lod[l], base + p->tri_lod[l].data[i]);
}

/* The root each lock vertex grew from (one per vertex of the part being
 * built): a lock binds to the body where its root is. */
typedef Vec3Vec RootVec;

static void own_fill(RootVec *own, uint32_t upto, KlyVec3 root) {
    while (own->len < upto) kly_vec_push(own, root);
}

/* Binds an attachment's vertices (own: each one's root) to the template
 * triangle nearest their lock's root, each with its own offset in that
 * triangle's frame: a lock follows the skin under its root, whole (one
 * nearest-triangle search per lock, not per vertex). */
static void bind_by_roots(const CharBase *b, CharAttach *a, const RootVec *own, uint32_t mask) {
    CharAttach r = { 0 };
    KlyVec(uint32_t) run = { 0 }; /* the first vertex of each run of one root */
    for (uint32_t i = 0; i < a->p.len; ++i) {
        if (i && !memcmp(&own->data[i], &own->data[i - 1], sizeof(KlyVec3))) continue;
        kly_vec_push(&run, i);
        kly_vec_push(&r.p, own->data[i]);
        kly_vec_push(&r.uv, kly_v2(0, 0));
        CharBind bd = { 0 };
        bd.kind = 1;
        kly_vec_push(&r.bind, bd);
    }
    attach_bind_near(b, &r, mask, 0.03f);
    for (uint32_t k = 0; k < run.len; ++k) {
        uint32_t end = k + 1 < run.len ? run.data[k + 1] : a->p.len;
        CharBind bd = r.bind.data[k];
        for (uint32_t i = run.data[k]; i < end; ++i) {
            CharBind o = bd;
            if (bd.kind == 1) {
                KlyVec3 pa = b->v0[bd.a], pb = b->v0[bd.b], pc = b->v0[bd.c];
                KlyVec3 q = kly_v3_add(kly_v3_add(kly_v3_scale(pa, 1.0f - bd.u - bd.v), kly_v3_scale(pb, bd.u)), kly_v3_scale(pc, bd.v));
                KlyVec3 n = kly_v3_norm(kly_v3_cross(kly_v3_sub(pb, pa), kly_v3_sub(pc, pa)));
                KlyVec3 t1 = kly_v3_norm(kly_v3_sub(pb, pa)), t2 = kly_v3_cross(n, t1);
                KlyVec3 d = kly_v3_sub(a->p.data[i], q);
                o.off = kly_v3(kly_v3_dot(d, n), kly_v3_dot(d, t1), kly_v3_dot(d, t2));
            }
            a->bind.data[i] = o;
        }
    }
    kly_vec_free(&run);
    attach_free(&r);
}


/* The field's gradient by forward differences from its value d at p
 * (three evaluations, not six: the locks take thousands). */
static KlyVec3 fgrad(const CharBody *bd, KlyVec3 p, uint32_t mask, float d) {
    const float h = 2e-4f;
    KlyVec3 g = kly_v3(body_sdf(bd, kly_v3(p.x + h, p.y, p.z), mask) - d, body_sdf(bd, kly_v3(p.x, p.y + h, p.z), mask) - d,
                       body_sdf(bd, kly_v3(p.x, p.y, p.z + h), mask) - d);
    return kly_v3_len2(g) > 0 ? kly_v3_norm(g) : kly_v3(0, 1, 0);
}

/* body_ray for the locks: inside, sphere-traced by the field's value
 * (steps of at least a millimetre), then bisected to a few micrometres. */
bool hair_fast_ray(const CharBody *bd, KlyVec3 o, KlyVec3 d, uint32_t mask, float tmax, KlyVec3 *out) {
    float prev_t = 0, prev = body_sdf(bd, o, mask), t = 0;
    while (t < tmax) {
        float step = prev < 0 ? fmaxf(-prev * 0.8f, 0.001f) : prev > 0.004f ? fminf(prev * 0.8f, 0.01f) : 0.002f;
        t = fminf(t + step, tmax);
        float s = body_sdf(bd, kly_v3_add(o, kly_v3_scale(d, t)), mask);
        if (prev < 0 && s >= 0) {
            float lo = prev_t, hi = t;
            for (int it = 0; it < 12; ++it) {
                float mid = 0.5f * (lo + hi);
                if (body_sdf(bd, kly_v3_add(o, kly_v3_scale(d, mid)), mask) < 0) lo = mid;
                else hi = mid;
            }
            *out = kly_v3_add(o, kly_v3_scale(d, 0.5f * (lo + hi)));
            return true;
        }
        prev = s, prev_t = t;
    }
    return false;
}

static void bias_bin(const HairVol *v, KlyVec3 p, int *e, int *a) {
    KlyVec3 d = kly_v3_norm(kly_v3_sub(p, v->hc));
    float el = cm_acos(cm_clamp(d.y, -1.0f, 1.0f)) / KLY_PI, az = (cm_atan2(d.x, d.z) / KLY_PI + 1.0f) * 0.5f;
    *e = KLY_MIN((int)(el * 24.0f), 23), *a = KLY_MIN((int)(az * 48.0f), 47);
}

float hair_vol_bias_at(const HairVol *v, KlyVec3 p) {
    if (!v->biased) return 0.0f;
    int e, a;
    bias_bin(v, p, &e, &a);
    return v->bias[e][a];
}


/* The head mesh's offset from the body field by bearing: between the
 * mean and the largest at the head's vertices in each bin (fine bins:
 * the largest over wide ones lifted what grows by the brow, the ears' sides
 * and the nose off the mesh), empty bins from their neighbours. */
void hair_vol_bias(HairVol *v, const CharBase *b) {
    enum { E = 24, A = 48 };
    static const float none = -1.0f;
    float mx[E][A], sum[E][A];
    uint32_t cnt[E][A];
    for (int e = 0; e < E; ++e)
        for (int a = 0; a < A; ++a) mx[e][a] = none, sum[e][a] = 0, cnt[e][a] = 0;
    for (uint32_t f = 0; f < b->nf; ++f) {
        if (b->ftag[f].part != G_HEAD || (b->ftag[f].flags & FL_ANALYTIC)) continue;
        for (int k = 0; k < 4; ++k) {
            KlyVec3 p = b->v0[b->quads[4 * f + k]];
            int e, a;
            bias_bin(v, p, &e, &a);
            float d = body_sdf(v->bd, p, GB(G_HEAD));
            mx[e][a] = fmaxf(mx[e][a], d), sum[e][a] += d, cnt[e][a]++;
        }
    }
    for (int e = 0; e < E; ++e)
        for (int a = 0; a < A; ++a) {
            float val = none;
            if (cnt[e][a]) val = 0.5f * (mx[e][a] + sum[e][a] / (float)cnt[e][a]);
            else
                for (int r = 1; r <= 2 && val == none; ++r)
                    for (int de = -r; de <= r; ++de)
                        for (int da = -r; da <= r; ++da) {
                            int ee = e + de, aa = (a + da + A) % A;
                            if (ee >= 0 && ee < E && cnt[ee][aa]) val = fmaxf(val, 0.5f * (mx[ee][aa] + sum[ee][aa] / (float)cnt[ee][aa]));
                        }
            v->bias[e][a] = cm_clamp(val, 0.0f, 0.02f);
        }
    v->biased = true;
}

/* p moved onto the surface `h` over the head (and `cap` of the volume
 * when given; both over the head's mesh); its normal there. */
static KlyVec3 onto(const CharBody *bd, const HairVol *v, KlyVec3 p, float h, bool cap, uint32_t mask, KlyVec3 *n) {
    KlyVec3 g = kly_v3(0, 1, 0);
    for (int it = 0; it < 2; ++it) {
        float d = body_sdf(bd, p, mask);
        g = fgrad(bd, p, mask, d);
        float want = h + (cap ? hair_vol_cap(v, p) : 0.0f);
        if (v->biased) {
            int e, a;
            bias_bin(v, p, &e, &a);
            want += v->bias[e][a];
        }
        p = kly_v3_sub(p, kly_v3_scale(g, d - want));
    }
    *n = g;
    return p;
}

typedef struct LockSpec {
    float len, hw;     /* length, half width (template metres) */
    float h0, h1;      /* height over the cap at the root and along the lock */
    float tilt;        /* 0 lying on the volume, 1 standing straight out */
    float tip_lift;    /* the tip's rise off the volume (metres) */
    float fall_y;      /* below this a long lock leaves the scalp and hangs */
    float bend;        /* swing of the growth direction (radians; edges) */
    int pts;
    float u0, u1;      /* texture column */
    float v0;          /* where along the column the lock starts (0 its root; later: finer, sparser strands) */
    float camber;      /* the middle's rise, of the half width (0: 0.35) */
} LockSpec;

/* A lock grown from `root` along the growth field: its centre line and
 * the normals of the volume along it; the number of points made. */
static int lock_path(const HairVol *v, KlyVec3 root, const LockSpec *ls, uint32_t mask, KlyVec3 *P, KlyVec3 *N) {
    const CharBody *bd = v->bd;
    float step = ls->len / (float)(ls->pts - 1);
    KlyVec3 n, p = onto(bd, v, root, ls->h0, true, mask, &n), dir = kly_v3(0, 0, 0);
    bool fall = false;
    for (int i = 0; i < ls->pts; ++i) {
        float t = (float)i / (float)(ls->pts - 1);
        float h = cm_lerp(ls->h0, ls->h1, cm_smoothstep(0.0f, 0.35f, t)) + ls->tip_lift * t * t;
        if (!fall) {
            KlyVec3 q = onto(bd, v, p, h + ls->tilt * step * (float)i * 0.5f, true, mask, &n);
            if (i == 0 || ls->tilt < 0.5f) p = q;
            KlyVec3 g = hair_vol_growth(v, p, n);
            if (ls->bend != 0) g = cm_rotate(g, n, ls->bend * t);
            dir = kly_v3_norm(kly_v3_add(kly_v3_scale(g, 1.0f - ls->tilt), kly_v3_scale(n, ls->tilt)));
            if (p.y < ls->fall_y) fall = true;
        } else {
            /* hanging: down, kept off the head and neck */
            dir = kly_v3_norm(kly_v3_add(dir, kly_v3(0, -0.9f, 0)));
            float d = body_sdf(bd, p, mask | GB(G_NECK));
            if (d < h + 0.004f) p = kly_v3_add(p, kly_v3_scale(body_sdf_grad(bd, p, mask | GB(G_NECK)), h + 0.004f - d));
            n = kly_v3_norm(kly_v3_sub(p, kly_v3(v->hc.x, p.y, v->hc.z - 0.01f)));
        }
        P[i] = p, N[i] = n;
        /* a long lock ends a little below where it leaves the scalp (the
         * strands' cards hang on from there) */
        if (fall && i >= 3 && p.y < ls->fall_y - 0.035f) return i + 1;
        p = kly_v3_add(p, kly_v3_scale(dir, step));
    }
    return ls->pts;
}



/* Roots over the scalp: directions out of the head centre on a Fibonacci
 * sphere (deterministic, even), kept where the hair grows at least `in`
 * inside the hairline, in the directions' order (each found on the
 * workers when there are some). Returns the count. */
typedef struct RootJob {
    const HairVol *v;
    uint32_t n_dirs;
    float in;
    KlyVec3 *pt;
    uint8_t *ok;
} RootJob;

static void root_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    const RootJob *j = ctx;
    const HairVol *v = j->v;
    const CharBody *bd = v->bd;
    KlyVec3 o = kly_v3(v->hc.x, v->hc.y - 0.01f, v->hc.z - 0.01f);
    for (uint32_t i = begin; i < end; ++i) {
        j->ok[i] = 0;
        float y = 1.0f - 2.0f * ((float)i + 0.5f) / (float)j->n_dirs;
        if (y < -0.45f) continue;
        float r = sqrtf(fmaxf(0.0f, 1.0f - y * y)), a = 2.39996323f * (float)i;
        KlyVec3 d = kly_v3(r * cm_cos(a), y, r * cm_sin(a)), p;
        if (!hair_fast_ray(bd, o, d, GB(G_HEAD), 0.25f, &p)) continue;
        if (p.y < hair_vol_hairline(v, p) + j->in) continue;
        /* nothing on the ears or the face */
        if (kly_v3_dist(p, bd->land[L_EAR_L]) < 0.03f || kly_v3_dist(p, bd->land[L_EAR_R]) < 0.03f) continue;
        j->pt[i] = p, j->ok[i] = 1;
    }
}

static uint32_t scalp_roots(const HairVol *v, uint32_t n_dirs, float in, KlyJobSystem *jobs, KlyVec3 *out, uint32_t cap) {
    RootJob j = { v, n_dirs, in, kly_alloc(sizeof(KlyVec3) * (n_dirs ? n_dirs : 1)), kly_alloc(n_dirs ? n_dirs : 1) };
    kly_job_parallel_for(jobs, n_dirs, 64, root_chunk, &j);
    uint32_t k = 0;
    for (uint32_t i = 0; i < n_dirs && k < cap; ++i)
        if (j.ok[i]) out[k++] = j.pt[i];
    kly_free(j.pt);
    kly_free(j.ok);
    return k;
}

/* ---- the scalp's own braids, knots, buns and puffs ---- */

void hair_scalp_extras(const CharBase *b, const HairVol *v0, CharAttach *cap) {
    const CharBody *bd = &b->body0;
    HairVol vb = *v0, *v = &vb;
    hair_vol_bias(v, b);
    KlyVec3 hc = v->hc;
    KlyVec2 s0 = kly_v2(CHAR_UV_STRANDS[0], CHAR_UV_STRANDS[1]), s1 = kly_v2(CHAR_UV_STRANDS[2], CHAR_UV_STRANDS[3]);
    CharPart tmp = { 0 };
    switch (v->style) {
    case KLY_CHAR_HAIR_BUN:
    case KLY_CHAR_HAIR_BANTU_KNOTS:
        /* a bun: the tail wound into a flat coil round its middle; bantu
         * knots: each section twisted and coiled into a cone */
        for (int k = 0; k < v->ties; ++k) {
            bool bun = v->style == KLY_CHAR_HAIR_BUN;
            KlyVec3 n = bun ? kly_v3_norm(kly_v3(0, 0.5f, -1)) : kly_v3_norm(body_sdf_grad(bd, v->tie[k], GB(G_HEAD)));
            float R = bun ? 0.030f + 0.014f * v->volume : v->tie_r;
            KlyVec3 ax = cm_perp(n), ay = kly_v3_cross(n, ax);
            KlyVec3 base = kly_v3_add(v->tie[k], kly_v3_scale(n, bun ? 0.25f * R : 0.1f * R));
            enum { NP = 40 };
            KlyVec3 pts[NP];
            float rad[NP];
            float turns = bun ? 1.8f : 2.4f, phase = 2.3f * (float)k;
            for (int i = 0; i < NP; ++i) {
                float t = (float)i / (float)(NP - 1), th = phase + 6.2831853f * turns * t;
                float rr = R * (bun ? 1.0f - 0.78f * t : 1.0f - 0.88f * t) * 0.62f;
                float hh = R * (bun ? 0.55f : 1.15f) * t;
                pts[i] = kly_v3_add(base, kly_v3_add(kly_v3_scale(n, hh), kly_v3_add(kly_v3_scale(ax, rr * cm_cos(th)), kly_v3_scale(ay, rr * cm_sin(th)))));
                rad[i] = R * (bun ? 0.42f : 0.40f) * (1.0f - 0.55f * t) * (0.6f + 0.4f * cm_smoothstep(0.0f, 0.08f, t));
            }
            uint32_t first = tmp.p.len;
            part_tube_mirrored(&tmp, pts, rad, NP, 8, 1.0f, n, true, 0, s0, s1);
            hair_tube_relief(&tmp, first, pts, NP, 8, HAIR_RELIEF_TWIST, R * 0.9f, v->seed + (uint32_t)k, false);
        }
        break;
    case KLY_CHAR_HAIR_PUFFS: break; /* the sculpted hair's clouds (char_sculpt.c) */
    case KLY_CHAR_HAIR_CORNROWS: {
        /* rows from the forehead over the crown to the nape, along their
         * parting lines, fanning out a little towards the back */
        int rows = 7 + (int)(4.0f * (1.0f - v->clump));
        float r = 0.0042f + 0.0028f * v->clump, gap = 0.105f / (float)rows;
        for (int k = 0; k < rows; ++k) {
            float x = ((float)k - 0.5f * (float)(rows - 1)) * gap;
            KlyVec3 pts[28];
            float rad[28];
            int n = 0;
            for (int i = 0; i < 40 && n < 28; ++i) {
                float ph = (0.10f + 1.12f * (float)i / 39.0f) * KLY_PI; /* from the front over the top to the back */
                KlyVec3 d = kly_v3(0, cm_sin(ph), cm_cos(ph)), p;
                float fan = 1.0f + 0.25f * cm_saturate(-d.z);
                KlyVec3 o = kly_v3(hc.x + x * fan, hc.y - 0.005f, hc.z - 0.01f);
                if (!hair_fast_ray(bd, o, d, GB(G_HEAD), 0.25f, &p)) continue;
                if (p.y < hair_vol_hairline(v, p) - 0.002f) {
                    if (n) break;
                    continue;
                }
                KlyVec3 nn = kly_v3_norm(body_sdf_grad(bd, p, GB(G_HEAD)));
                pts[n] = kly_v3_add(p, kly_v3_scale(nn, 0.0012f + hair_vol_cap(v, p) + 0.6f * r));
                /* tapering in at the front, full along the row */
                rad[n] = r * (0.55f + 0.45f * cm_smoothstep(0.0f, 3.0f, (float)n));
                n++;
            }
            if (n >= 3) part_tube_mirrored(&tmp, pts, rad, (uint32_t)n, 6, 0.6f, kly_v3(1, 0, 0), true, 0, s0, s1);
        }
        break;
    }
    case KLY_CHAR_HAIR_LOCS:
    case KLY_CHAR_HAIR_BOX_BRAIDS:
    case KLY_CHAR_HAIR_TWISTS: {
        /* the sections over the crown: their braids, locs or twists run
         * down the scalp to where the strands hang from */
        float r = v->style == KLY_CHAR_HAIR_LOCS ? 0.0055f : v->style == KLY_CHAR_HAIR_TWISTS ? 0.0062f : 0.0045f;
        r *= 0.8f + 0.4f * v->clump;
        KlyVec3 roots[64];
        uint32_t nr = scalp_roots(v, v->style == KLY_CHAR_HAIR_BOX_BRAIDS ? 150 : 110, 0.004f, NULL, roots, 64);
        LockSpec ls = { .len = 0.16f, .h0 = 0.0012f + 0.7f * r, .h1 = 0.0012f + 0.8f * r, .pts = 10, .fall_y = -1e9f };
        for (uint32_t k = 0; k < nr; ++k) {
            if (roots[k].y < hc.y + 0.03f) continue; /* the band's strands start there */
            KlyVec3 P[10], N[10];
            float rad[10];
            int n = lock_path(v, roots[k], &ls, GB(G_HEAD), P, N), m = 0;
            for (; m < n && P[m].y > hc.y + 0.012f; ++m) rad[m] = r * (0.7f + 0.3f * cm_smoothstep(0.0f, 2.0f, (float)m));
            if (m >= 3) part_tube_mirrored(&tmp, P, rad, (uint32_t)m, 6, 0.85f, kly_v3(0, 1, 0), true, 0, s0, s1);
        }
        break;
    }
    default: break;
    }
    if (tmp.p.len) append_part(cap, &tmp);
    part_free(&tmp);
}

void hair_strand_dirs(const CharBase *b, const KlyCharHair *h, const CharAttach *a, void *out_vec) {
    KlyVec(KlyVec3) *out = out_vec;
    kly_vec_resize(out, a->p.len);
    HairVol v;
    if (h) hair_vol_init(&v, &b->body0, h);
    const float *r = CHAR_UV_STRANDS;
    for (uint32_t i = 0; i < a->p.len; ++i) {
        KlyVec2 uv = a->uv.data[i];
        KlyVec3 p = a->p.data[i];
        bool strip = uv.x >= r[0] - 0.001f && uv.x <= r[2] + 0.001f && uv.y >= r[1] - 0.001f && uv.y <= r[3] + 0.001f;
        if (strip) {
            out->data[i] = kly_v3(0, 0, 0);
            continue;
        }
        KlyVec3 n = kly_v3_norm(body_sdf_grad(&b->body0, p, GB(G_HEAD) | GB(G_NECK)));
        out->data[i] = h ? hair_vol_growth(&v, p, n) : kly_v3_norm(kly_v3(0, -1.0f, 0.2f));
    }
}

/* ---- the sculpted hair as an attachment ---- */

/* The locks over the cap (tips false: the mass and the free locks; true:
 * the small locks alone, in their own material). */
bool attach_hair_locks(const CharBase *b, const HairSculpt *sc, bool tips, CharAttach *out) {
    memset(out, 0, sizeof *out);
    out->material = tips ? MAT_HAIR_TIPS : MAT_HAIR_LOCKS;
    out->min_gap = 0.0f; /* over the cap, which is pushed out */
    if (!sc || !sc->mass.p.len) return false;
    if (!tips) {
        /* the mass: each vertex bound to the skin under it (found from its
         * point on the scalp, near the skin: quick) */
        CharAttach mass = { 0 };
        append_part(&mass, &sc->mass);
        bind_by_roots(b, &mass, &sc->mass_root, GB(G_HEAD));
        for (uint32_t i = 0; i < mass.p.len; ++i) {
            kly_vec_push(&out->p, mass.p.data[i]);
            kly_vec_push(&out->uv, mass.uv.data[i]);
            kly_vec_push(&out->bind, mass.bind.data[i]);
            kly_vec_push(&out->col, sc->mass.col.data[i]);
            kly_vec_push(&out->dir, sc->mass.dir.data[i]);
        }
        for (uint32_t i = 0; i < mass.tri.len; ++i) kly_vec_push(&out->tri, mass.tri.data[i]);
        for (int l = 0; l < 2; ++l)
            for (uint32_t i = 0; i < mass.tri_lod[l].len; ++i) kly_vec_push(&out->tri_lod[l], mass.tri_lod[l].data[i]);
        attach_free(&mass);
    }
    /* the free locks, each bound whole where its root is */
    const SculptLockVec *lv = tips ? &sc->tips : &sc->locks;
    if (lv->len) {
        CharPart lp = { 0 };
        RootVec own = { 0 };
        for (uint32_t k = 0; k < lv->len; ++k) {
            sculpt_lock_mesh(&lp, &lv->data[k]);
            own_fill(&own, lp.p.len, lv->data[k].P[0]);
        }
        CharAttach la = { 0 };
        append_part(&la, &lp);
        bind_by_roots(b, &la, &own, GB(G_HEAD));
        uint32_t base = out->p.len;
        for (uint32_t i = 0; i < la.p.len; ++i) {
            kly_vec_push(&out->p, la.p.data[i]);
            kly_vec_push(&out->uv, la.uv.data[i]);
            kly_vec_push(&out->bind, la.bind.data[i]);
            kly_vec_push(&out->col, lp.col.data[i]);
            kly_vec_push(&out->dir, lp.dir.data[i]);
        }
        for (uint32_t i = 0; i < la.tri.len; ++i) kly_vec_push(&out->tri, base + la.tri.data[i]);
        for (int l = 0; l < 2; ++l)
            for (uint32_t i = 0; i < la.tri_lod[l].len; ++i) kly_vec_push(&out->tri_lod[l], base + la.tri_lod[l].data[i]);
        attach_free(&la);
        part_free(&lp);
        kly_vec_free(&own);
    }
    return out->p.len > 0;
}

/* ---- facial hair's locks ---- */

/* The face mesh's own height over the body field at p along its normal n
 * (the mean of the template's face vertices within a few millimetres of
 * that line): the shell is there. The bins' bias is the largest offset
 * in a wide bearing, the nose's by the lips, which floated cards there. */
static float mesh_offset(const KlyVec3 *fv, uint32_t n_fv, KlyVec3 p, KlyVec3 n, float fallback) {
    double sum = 0, wsum = 0;
    for (uint32_t i = 0; i < n_fv; ++i) {
        KlyVec3 d = kly_v3_sub(fv[i], p);
        float along = kly_v3_dot(d, n);
        if (along < -0.01f || along > 0.03f) continue;
        float lat2 = kly_v3_len2(kly_v3_sub(d, kly_v3_scale(n, along)));
        if (lat2 > 0.004f * 0.004f) continue;
        float w = 1.0f - lat2 / (0.004f * 0.004f);
        sum += (double)(w * along), wsum += w;
    }
    return wsum > 0 ? cm_clamp((float)(sum / wsum), 0.0f, 0.02f) : fallback;
}

/* p onto the face at height h over its mesh (the field plus the face
 * mesh's own offset there); its normal. */
static KlyVec3 face_onto(const CharBody *bd, const KlyVec3 *fv, uint32_t nfv, KlyVec3 p, float h, KlyVec3 *n) {
    uint32_t mask = GB(G_HEAD) | GB(G_NECK);
    for (int it = 0; it < 3; ++it) {
        float d = body_sdf(bd, p, mask);
        *n = kly_v3_norm(body_sdf_grad(bd, p, mask));
        KlyVec3 s = kly_v3_sub(p, kly_v3_scale(*n, d));
        float off = mesh_offset(fv, nfv, s, *n, 0.0f);
        p = kly_v3_add(s, kly_v3_scale(*n, off + h));
    }
    return p;
}

/* A sculpted lock through control points C (nc) resampled to n rings,
 * lying h over the face, its half width w0 .. w1 and thickness ht,
 * tapering to a point over its last share `taper`. */
static void face_lock(const CharBody *bd, const KlyVec3 *fv, uint32_t nfv, const KlyVec3 *C, int nc, int n, float w0, float w1, float ht,
                      float taper, float hface, float proj, uint32_t seed, SculptLock *L) {
    memset(L, 0, sizeof *L);
    L->n = n;
    for (int i = 0; i < n; ++i) {
        float t = (float)i / (float)(n - 1), f = t * (float)(nc - 1);
        int k = KLY_MIN((int)f, nc - 2);
        float u = f - (float)k;
        /* Catmull-Rom through the control points */
        KlyVec3 p0 = C[k ? k - 1 : 0], p1 = C[k], p2 = C[k + 1], p3 = C[k + 2 < nc ? k + 2 : nc - 1];
        float u2 = u * u, u3 = u2 * u;
        KlyVec3 q = kly_v3_scale(kly_v3_add(kly_v3_add(kly_v3_scale(p1, 2.0f), kly_v3_scale(kly_v3_sub(p2, p0), u)),
                                            kly_v3_add(kly_v3_scale(kly_v3_add(kly_v3_sub(kly_v3_scale(p0, 2.0f), kly_v3_scale(p1, 5.0f)),
                                                                               kly_v3_sub(kly_v3_scale(p2, 4.0f), p3)),
                                                                    u2),
                                                       kly_v3_scale(kly_v3_add(kly_v3_sub(kly_v3_scale(p1, 3.0f), p0),
                                                                               kly_v3_sub(p3, kly_v3_scale(p2, 3.0f))),
                                                                    u3))),
                                 0.5f);
        float prof = 1.0f - cm_smoothstep(1.0f - taper, 1.0f, t) * 0.94f;
        L->ht[i] = ht * (0.7f + 0.3f * prof) * prof + 0.0003f;
        KlyVec3 n_;
        uint32_t mask = GB(G_HEAD) | GB(G_NECK) | GB(G_TORSO);
        if (t <= proj) {
            /* lying on the face (hface: its centre's height, < 0: on the skin) */
            /* (a clump's tip comes down onto the skin past the shell's edge) */
            float hh = hface >= 0 ? cm_lerp(hface, L->ht[i] + 0.0006f, proj > 1.5f ? cm_smoothstep(0.45f, 1.0f, t) : 0.0f)
                                  : L->ht[i] + 0.0006f;
            L->P[i] = face_onto(bd, fv, nfv, q, hh, &n_);
        } else {
            /* free: kept off the body */
            float d = body_sdf(bd, q, mask), want = L->ht[i] + 0.0008f;
            n_ = kly_v3_norm(body_sdf_grad(bd, q, mask));
            if (d < want) q = kly_v3_add(q, kly_v3_scale(n_, want - d));
            L->P[i] = q;
        }
        L->U[i] = n_;
        L->hw[i] = cm_lerp(w0, w1, t) * prof + 0.0003f;
        L->ao[i] = cm_lerp(0.7f, 1.0f, cm_smoothstep(0.0f, 0.3f, t));
    }
    L->flat = 0.5f;
    L->seed = seed;
    L->value = (cm_hash_f(cm_hash_u32(seed + 1u)) - 0.5f) * 0.4f;
    L->shift = (cm_hash_f(cm_hash_u32(seed + 2u)) - 0.5f) * 1.4f;
}

/* Facial hair's sculpted forms over its shell: the beard's mass
 * (char_beard.c; a moustache's own, the lip's part) and the moustache's
 * two masses lying on it, from the philtrum out over the upper lip and
 * down past the corners into the beard. */
bool attach_facial_locks(const CharBase *b, int facial, CharAttach *out) {
    memset(out, 0, sizeof *out);
    out->material = MAT_HAIR_LOCKS;
    out->min_gap = 0.0f;
    if (facial == KLY_CHAR_FACIAL_NONE || facial == KLY_CHAR_FACIAL_STUBBLE) return false;
    const CharBody *bd = &b->body0;
    KlyVec3 m = bd->land[L_MOUTH];
    float mw = bd->land[L_MOUTH_L].x - m.x;
    KlyVec(KlyVec3) fv = { 0 };
    for (uint32_t f = 0; f < b->nf; ++f) {
        if ((b->ftag[f].part != G_HEAD && b->ftag[f].part != G_NECK) || (b->ftag[f].flags & FL_ANALYTIC)) continue;
        KlyVec3 q0 = b->v0[b->quads[4 * f]];
        if (q0.y > bd->land[L_NOSE_TIP].y + 0.01f || q0.z < bd->land[L_EAR_L].z - 0.02f) continue;
        for (int k = 0; k < 4; ++k) kly_vec_push(&fv, b->v0[b->quads[4 * f + k]]);
    }
    CharPart part = { 0 };
    RootVec own = { 0 };
    /* the mass */
    struct BeardMass *bm = beard_mass_build(b, facial, &part, &own);
    SculptLockVec locks = { 0 };
    SculptLock L;
    bool full = facial == KLY_CHAR_FACIAL_FULL_BEARD, shortb = facial == KLY_CHAR_FACIAL_SHORT_BEARD;
    /* the moustache: two shaped masses on the mass */
    {
        float sz = full ? 1.15f : shortb ? 0.85f : facial == KLY_CHAR_FACIAL_GOATEE ? 0.9f : 1.0f;
        for (int s = 0; s < 2; ++s) {
            float sx = s ? -1.0f : 1.0f;
            /* from the philtrum out over the upper lip, down past the corner */
            KlyVec3 C[4] = { kly_v3(m.x + sx * 0.002f, m.y + 0.0150f, m.z + 0.02f), kly_v3(m.x + sx * 0.55f * mw, m.y + 0.0125f, m.z + 0.02f),
                             kly_v3(m.x + sx * (mw + 0.003f), m.y + 0.005f, m.z + 0.02f),
                             kly_v3(m.x + sx * (mw + 0.006f), m.y - (full ? 0.010f : 0.005f) * sz, m.z + 0.02f) };
            float mt = (bm ? 0.0017f : 0.0026f) * sz;
            /* lying on the mass (its height where the moustache starts) */
            KlyVec3 n_;
            KlyVec3 on = face_onto(bd, fv.data, fv.len, C[1], 0.0f, &n_);
            float sh = fmaxf(beard_mass_height(bm, on), 0.002f) + 0.4f * mt;
            face_lock(bd, fv.data, fv.len, C, 4, 12, 0.0095f * sz, 0.0055f * sz, mt, 0.45f, sh, 1.0f, 0x5ac1u + (uint32_t)s, &L);
            kly_vec_push(&locks, L);
        }
    }
    beard_mass_free(bm);
    /* each ring bound to the skin under it (the moustache's ends follow the
     * mouth's corners, not the philtrum) */
    KlyVec(KlyVec3) ring_root = { 0 };
    for (uint32_t k = 0; k < locks.len; ++k)
        for (int i = 0; i < locks.data[k].n; ++i) {
            KlyVec3 n_;
            kly_vec_push(&ring_root, face_onto(bd, fv.data, fv.len, locks.data[k].P[i], 0.0f, &n_));
        }
    kly_vec_free(&fv);
    uint32_t rr = 0;
    for (uint32_t k = 0; k < locks.len; ++k) {
        const SculptLock *lk = &locks.data[k];
        sculpt_lock_mesh(&part, lk);
        for (int i = 0; i < lk->n; ++i)
            for (int q = 0; q < SCULPT_SIDES; ++q) kly_vec_push(&own, ring_root.data[rr + (uint32_t)i]);
        kly_vec_push(&own, ring_root.data[rr]);                         /* its root's end */
        kly_vec_push(&own, ring_root.data[rr + (uint32_t)lk->n - 1]); /* its tip */
        rr += (uint32_t)lk->n;
    }
    kly_vec_free(&ring_root);
    kly_vec_free(&locks);
    if (!part.p.len) {
        part_free(&part);
        kly_vec_free(&own);
        return false;
    }
    append_part(out, &part);
    for (uint32_t i = 0; i < part.p.len; ++i) {
        kly_vec_push(&out->col, part.col.data[i]);
        kly_vec_push(&out->dir, part.dir.data[i]);
    }
    part_free(&part);
    bind_by_roots(b, out, &own, GB(G_HEAD) | GB(G_NECK));
    kly_vec_free(&own);
    return true;
}
