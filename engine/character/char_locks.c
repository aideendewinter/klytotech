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
}

/* The root each lock vertex grew from (one per vertex of the part being
 * built): a lock binds to the body where its root is. */
typedef KlyVec(KlyVec3) RootVec;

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

static float lhash(uint32_t h, uint32_t k) { return cm_hash_f(cm_hash_u32(h * 0x2545f491u + k * 0x9e3779b9u + 1u)); }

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
static bool fast_ray(const CharBody *bd, KlyVec3 o, KlyVec3 d, uint32_t mask, float tmax, KlyVec3 *out) {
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
    *e = KLY_MIN((int)(el * 12.0f), 11), *a = KLY_MIN((int)(az * 24.0f), 23);
}

/* The head mesh's offset from the body field by bearing: the largest at
 * the head's vertices in each bin (and its neighbours, filling gaps). */
static void vol_bias(HairVol *v, const CharBase *b) {
    float raw[12][24];
    for (int e = 0; e < 12; ++e)
        for (int a = 0; a < 24; ++a) raw[e][a] = -1.0f;
    for (uint32_t f = 0; f < b->nf; ++f) {
        if (b->ftag[f].part != G_HEAD || (b->ftag[f].flags & FL_ANALYTIC)) continue;
        for (int k = 0; k < 4; ++k) {
            KlyVec3 p = b->v0[b->quads[4 * f + k]];
            int e, a;
            bias_bin(v, p, &e, &a);
            raw[e][a] = fmaxf(raw[e][a], body_sdf(v->bd, p, GB(G_HEAD)));
        }
    }
    for (int e = 0; e < 12; ++e)
        for (int a = 0; a < 24; ++a) {
            float m = -1.0f;
            for (int de = -1; de <= 1; ++de)
                for (int da = -1; da <= 1; ++da) {
                    int ee = e + de, aa = (a + da + 24) % 24;
                    if (ee >= 0 && ee < 12) m = fmaxf(m, raw[ee][aa]);
                }
            v->bias[e][a] = cm_clamp(m, 0.0f, 0.02f);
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

/* A ribbon along P (normals of the volume N): three vertices across (the
 * middle one raised by `camber` of the half width), half widths hw. */
static void ribbon(CharPart *out, const KlyVec3 *P, const KlyVec3 *N, int n, const float *hw, float camber, float u0, float u1) {
    uint32_t first = out->p.len;
    KlyVec3 prev_side = kly_v3(0, 0, 0);
    for (int i = 0; i < n; ++i) {
        KlyVec3 t = kly_v3_norm(kly_v3_sub(P[i + 1 < n ? i + 1 : i], P[i ? i - 1 : 0]));
        KlyVec3 up = kly_v3_sub(N[i], kly_v3_scale(t, kly_v3_dot(N[i], t)));
        up = kly_v3_len2(up) > 1e-12f ? kly_v3_norm(up) : cm_perp(t);
        KlyVec3 side = kly_v3_norm(kly_v3_cross(up, t));
        if (i && kly_v3_dot(side, prev_side) < 0) side = kly_v3_neg(side);
        prev_side = side;
        float vv = (float)i / (float)(n - 1);
        part_vertex(out, kly_v3_sub(P[i], kly_v3_scale(side, hw[i])), kly_v2(u0, vv), 0);
        part_vertex(out, kly_v3_add(P[i], kly_v3_scale(up, camber * hw[i])), kly_v2(0.5f * (u0 + u1), vv), 0);
        part_vertex(out, kly_v3_add(P[i], kly_v3_scale(side, hw[i])), kly_v2(u1, vv), 0);
    }
    /* winding so the face normal is `up` (side = up x t) */
    for (int i = 0; i + 1 < n; ++i)
        for (int c = 0; c < 2; ++c) {
            uint32_t a = first + (uint32_t)(3 * i + c), b = a + 3, cc = a + 4, d = a + 1;
            part_tri(out, a, b, cc);
            part_tri(out, a, cc, d);
        }
}

static void lock_widths(const LockSpec *ls, float *hw) {
    for (int i = 0; i < ls->pts; ++i) {
        float t = (float)i / (float)(ls->pts - 1);
        hw[i] = ls->hw * (0.75f + 0.25f * cm_smoothstep(0.0f, 0.25f, t)) * (1.0f - 0.3f * cm_smoothstep(0.6f, 1.0f, t));
    }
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
        if (!fast_ray(bd, o, d, GB(G_HEAD), 0.25f, &p)) continue;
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
    vol_bias(v, b);
    KlyVec3 hc = v->hc;
    KlyVec2 s0 = kly_v2(CHAR_UV_STRANDS[0], CHAR_UV_STRANDS[1]), s1 = kly_v2(CHAR_UV_STRANDS[2], CHAR_UV_STRANDS[3]);
    CharPart tmp = { 0 };
    switch (v->style) {
    case KLY_CHAR_HAIR_BUN: {
        KlyVec3 dir = kly_v3_norm(kly_v3(0, 0.5f, -1));
        if (!v->ties) break;
        float r = 0.030f + 0.014f * v->volume;
        KlyVec3 c = kly_v3_add(v->tie[0], kly_v3_scale(dir, r * 0.7f));
        part_sphere(&tmp, c, kly_v3(1, 0, 0), kly_v3(0, 1, 0), kly_v3(0, 0, 1), kly_v3(r * 1.1f, r * 0.9f, r), 8, 12, 0, s0, s1);
        break;
    }
    case KLY_CHAR_HAIR_BANTU_KNOTS:
    case KLY_CHAR_HAIR_PUFFS:
        for (int k = 0; k < v->ties; ++k) {
            KlyVec3 n = kly_v3_norm(body_sdf_grad(bd, v->tie[k], GB(G_HEAD)));
            float r = v->tie_r;
            bool puff = v->style == KLY_CHAR_HAIR_PUFFS;
            KlyVec3 c = kly_v3_add(v->tie[k], kly_v3_scale(n, r * (puff ? 0.72f : 0.55f)));
            KlyVec3 ax = cm_perp(n), ay = kly_v3_cross(n, ax);
            part_sphere(&tmp, c, ax, ay, n, kly_v3(r, r, r * (puff ? 0.95f : 0.85f)), puff ? 9 : 6, puff ? 16 : 10, 0, s0, s1);
        }
        break;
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
                if (!fast_ray(bd, o, d, GB(G_HEAD), 0.25f, &p)) continue;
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

/* ---- lock cards ---- */

static bool afro_textured(int style) {
    return style == KLY_CHAR_HAIR_COILY || style == KLY_CHAR_HAIR_PUFFS || style == KLY_CHAR_HAIR_CORNROWS ||
           style == KLY_CHAR_HAIR_BOX_BRAIDS || style == KLY_CHAR_HAIR_TWISTS || style == KLY_CHAR_HAIR_LOCS ||
           style == KLY_CHAR_HAIR_BANTU_KNOTS || style == KLY_CHAR_HAIR_CURLY;
}

/* The column of a lock: straight (0-3) or coiled (4, 5 defined; 6, 7
 * picked out, chosen by the coil definition). */
static void lock_column(const HairVol *v, bool curly, uint32_t h, float *u0, float *u1) {
    int col;
    if (!curly) col = (int)(lhash(h, 31) * 4.0f) & 3;
    else col = (lhash(h, 32) < v->coil ? 4 : 6) + ((int)(lhash(h, 33) * 2.0f) & 1);
    *u0 = (float)col / HAIR_TEX_COLS, *u1 = (float)(col + 1) / HAIR_TEX_COLS;
}

/* A lock grown on a worker: its centre line, normals and widths. */
typedef struct LockOut {
    KlyVec3 P[16], N[16];
    float hw[16];
    int n;
    float u0, u1;
} LockOut;

typedef struct LockJob {
    const HairVol *v;
    const KlyVec3 *roots;
    const LockSpec *spec; /* per lock (pts 0: none) */
    LockOut *out;
    uint32_t mask;
} LockJob;

static void lock_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    const LockJob *j = ctx;
    for (uint32_t i = begin; i < end; ++i) {
        LockSpec ls = j->spec[i];
        LockOut *o = &j->out[i];
        o->n = 0;
        if (ls.pts < 2) continue;
        if (ls.pts > 16) ls.pts = 16;
        o->n = lock_path(j->v, j->roots[i], &ls, j->mask, o->P, o->N);
        ls.pts = o->n;
        lock_widths(&ls, o->hw);
        o->u0 = ls.u0, o->u1 = ls.u1;
    }
}

/* Grows locks from roots with their specs on the workers, then appends
 * their ribbons in order (the same bytes on any number of workers). */
static void grow_locks(CharPart *part, RootVec *own, const HairVol *v, const KlyVec3 *roots, const LockSpec *spec, uint32_t n,
                       uint32_t mask, KlyJobSystem *jobs) {
    LockOut *out = kly_alloc(sizeof(LockOut) * (n ? n : 1));
    LockJob j = { v, roots, spec, out, mask };
    kly_job_parallel_for(jobs, n, 16, lock_chunk, &j);
    for (uint32_t i = 0; i < n; ++i)
        if (out[i].n >= 2) {
            ribbon(part, out[i].P, out[i].N, out[i].n, out[i].hw, 0.35f, out[i].u0, out[i].u1);
            own_fill(own, part->p.len, roots[i]);
        }
    kly_free(out);
}

bool attach_hair_locks(const CharBase *b, const KlyCharHair *h, KlyJobSystem *jobs, CharAttach *out) {
    memset(out, 0, sizeof *out);
    out->material = MAT_HAIR_LOCKS;
    out->min_gap = 0.0f; /* over the cap, which is pushed out */
    if (h->style == KLY_CHAR_HAIR_BALD || h->style == KLY_CHAR_HAIR_BUZZ) return false;
    HairVol v;
    hair_vol_init(&v, &b->body0, h);
    vol_bias(&v, b);
    const CharBody *bd = &b->body0;
    KlyVec3 hc = v.hc;
    CharPart part = { 0 };
    RootVec own = { 0 };
    float clump = 0.75f + 0.5f * v.clump; /* lock size */
    KlyVec3 *roots = kly_alloc(sizeof(KlyVec3) * 1024);
    LockSpec *specs = kly_alloc(sizeof(LockSpec) * 1024);
    /* the layers over the scalp */
    LockSpec ls = { .pts = 7, .fall_y = -1e9f };
    uint32_t dirs = 0;
    bool curly = v.curl;
    float layer[2] = { 0.004f, v.lift }; /* mid, top: over the cap */
    switch (h->style) {
    case KLY_CHAR_HAIR_LONG:
        ls.len = 0.22f, ls.hw = 0.018f * clump, ls.pts = 10, ls.fall_y = hc.y - 0.03f, dirs = 440;
        layer[1] = 0.006f + 0.006f * v.volume;
        break;
    case KLY_CHAR_HAIR_SHORT:
        ls.len = 0.045f + 0.05f * v.length, ls.hw = 0.0050f * clump, ls.pts = 7, ls.tip_lift = 0.0015f, dirs = 1100;
        layer[1] = 0.004f + 0.4f * v.lift;
        break;
    case KLY_CHAR_HAIR_CURLY:
        ls.len = 0.035f + 0.03f * v.length, ls.hw = 0.011f * clump, ls.pts = 7, ls.tilt = 0.2f, dirs = 520;
        layer[0] = 0.0f, layer[1] = 0.003f;
        break;
    case KLY_CHAR_HAIR_COILY:
        /* coils over the puffed volume, tilted out of it: its silhouette
         * a halo of coils (finer and more of them picked out) */
        ls.len = (0.022f + 0.02f * v.length) * (1.2f - 0.4f * v.shrinkage), ls.hw = 0.009f * clump, ls.pts = 6;
        ls.tilt = 0.35f, dirs = (uint32_t)cm_lerp(900.0f, 600.0f, v.coil);
        layer[0] = -0.004f, layer[1] = 0.0f;
        break;
    case KLY_CHAR_HAIR_PONYTAIL:
    case KLY_CHAR_HAIR_BUN:
    case KLY_CHAR_HAIR_BRAIDS:
    case KLY_CHAR_HAIR_PUFFS:
        /* sleek, pulled to the ties */
        ls.len = 0.08f, ls.hw = 0.012f * clump, ls.pts = 8, dirs = 300;
        layer[0] = 0.001f, layer[1] = 0.0022f;
        curly = false;
        break;
    default: break; /* cornrows, knots, braids and locs: the scalp shows its parts */
    }
    uint32_t nr = dirs ? scalp_roots(&v, dirs, h->style == KLY_CHAR_HAIR_LONG ? 0.012f : 0.004f, jobs, roots, 1024) : 0;
    for (uint32_t k = 0; k < nr; ++k) {
        uint32_t hk = cm_hash_u32(k * 2654435761u + 0x51u);
        LockSpec l = ls;
        int lay = lhash(hk, 1) < 0.55f ? 0 : 1;
        l.h1 = layer[lay], l.h0 = fminf(0.0012f, l.h1);
        l.len *= 0.8f + 0.4f * lhash(hk, 2);
        l.hw *= 0.8f + 0.4f * lhash(hk, 3);
        lock_column(&v, curly, hk, &l.u0, &l.u1);
        if (h->style == KLY_CHAR_HAIR_PUFFS && v.ties) {
            /* inside a puff: none (the puff's own coils cover it) */
            bool inside = false;
            for (int t = 0; t < v.ties; ++t) inside = inside || kly_v3_dist(roots[k], v.tie[t]) < v.tie_r * 0.7f;
            if (inside) l.pts = 0;
        }
        specs[k] = l;
    }
    grow_locks(&part, &own, &v, roots, specs, nr, GB(G_HEAD), jobs);
    /* afro puffs: coils over each puff, tilted out of it */
    if (h->style == KLY_CHAR_HAIR_PUFFS)
        for (int t = 0; t < v.ties; ++t) {
            KlyVec3 n0 = kly_v3_norm(body_sdf_grad(bd, v.tie[t], GB(G_HEAD)));
            KlyVec3 c = kly_v3_add(v.tie[t], kly_v3_scale(n0, v.tie_r * 0.72f));
            uint32_t m = (uint32_t)cm_lerp(260.0f, 170.0f, v.coil);
            for (uint32_t i = 0; i < m; ++i) {
                uint32_t hk = cm_hash_u32(i * 977u + (uint32_t)t * 7919u + 3u);
                float y = 1.0f - 2.0f * ((float)i + 0.5f) / (float)m, r = sqrtf(fmaxf(0.0f, 1.0f - y * y)), a = 2.39996323f * (float)i;
                KlyVec3 d = kly_v3(r * cm_cos(a), y, r * cm_sin(a));
                if (kly_v3_dot(d, n0) < -0.35f) continue; /* not into the head */
                KlyVec3 out_d = d, tan = kly_v3_sub(kly_v3(0, -1, 0), kly_v3_scale(d, -d.y));
                tan = kly_v3_len2(tan) > 1e-6f ? kly_v3_norm(tan) : cm_perp(d);
                KlyVec3 P[6], N[6];
                float hw[6];
                float len = 0.022f * (0.8f + 0.4f * lhash(hk, 1));
                LockSpec l = { .len = len, .hw = 0.007f * clump * (0.8f + 0.4f * lhash(hk, 2)), .pts = 6 };
                KlyVec3 dir = kly_v3_norm(kly_v3_add(kly_v3_scale(out_d, 0.45f), tan));
                for (int j = 0; j < 6; ++j) {
                    float s = (float)j / 5.0f;
                    KlyVec3 p = kly_v3_add(c, kly_v3_scale(out_d, v.tie_r * 0.97f));
                    p = kly_v3_add(p, kly_v3_scale(dir, len * s));
                    /* kept on the puff's surface, a little off it towards the tip */
                    KlyVec3 rp = kly_v3_sub(p, c);
                    float rl = kly_v3_len(rp);
                    P[j] = kly_v3_add(c, kly_v3_scale(rp, (v.tie_r * (0.97f + 0.12f * s)) / fmaxf(rl, 1e-6f)));
                    N[j] = kly_v3_norm(rp);
                }
                lock_column(&v, true, hk, &l.u0, &l.u1);
                lock_widths(&l, hw);
                ribbon(&part, P, N, 6, hw, 0.35f, l.u0, l.u1);
                own_fill(&own, part.p.len, kly_v3_add(c, kly_v3_scale(out_d, v.tie_r * 0.97f)));
            }
        }
    /* the hairline's fringe: fine short locks just inside and outside it;
     * laid edges (coiled, swept along the hairline) on textured hair */
    {
        bool edges = afro_textured(h->style);
        uint32_t nf = 0;
        for (int k = 0; k < 64; ++k) {
            uint32_t hk = cm_hash_u32((uint32_t)k * 7349u + 0x77u);
            float a = (-0.62f + 1.24f * ((float)k + lhash(hk, 1)) / 64.0f) * KLY_PI; /* front +-110 degrees */
            KlyVec3 dir = kly_v3(cm_sin(a), 0, cm_cos(a)), p;
            KlyVec3 probe = kly_v3_add(hc, kly_v3_scale(dir, 0.2f));
            float y = hair_vol_hairline(&v, probe) + (lhash(hk, 2) - 0.35f) * 0.008f;
            if (!fast_ray(bd, kly_v3(hc.x, y, hc.z - 0.01f), dir, GB(G_HEAD), 0.2f, &p)) continue;
            if (kly_v3_dist(p, bd->land[L_EAR_L]) < 0.028f || kly_v3_dist(p, bd->land[L_EAR_R]) < 0.028f) continue;
            LockSpec l = { .pts = 5, .fall_y = -1e9f };
            l.len = (edges ? 0.010f : 0.014f) + 0.008f * lhash(hk, 3);
            l.hw = (edges ? 0.0032f : 0.0040f) * (0.8f + 0.4f * lhash(hk, 4));
            l.h0 = 0.0004f, l.h1 = 0.0009f;
            if (edges) l.bend = (lhash(hk, 5) < 0.5f ? -1.0f : 1.0f) * (0.9f + 0.6f * lhash(hk, 6));
            lock_column(&v, edges, hk, &l.u0, &l.u1);
            roots[nf] = p, specs[nf] = l, nf++;
        }
        grow_locks(&part, &own, &v, roots, specs, nf, GB(G_HEAD), jobs);
    }
    kly_free(roots);
    kly_free(specs);
    if (!part.p.len) {
        part_free(&part);
        kly_vec_free(&own);
        return false;
    }
    append_part(out, &part);
    part_free(&part);
    bind_by_roots(b, out, &own, GB(G_HEAD));
    kly_vec_free(&own);
    return true;
}

/* ---- facial hair's locks ---- */

bool attach_facial_locks(const CharBase *b, int facial, CharAttach *out) {
    memset(out, 0, sizeof *out);
    out->material = MAT_HAIR_LOCKS;
    out->min_gap = 0.0f;
    if (facial == KLY_CHAR_FACIAL_NONE || facial == KLY_CHAR_FACIAL_STUBBLE) return false;
    const CharBody *bd = &b->body0;
    KlyVec3 m = bd->land[L_MOUTH];
    CharPart part = { 0 };
    RootVec own = { 0 };
    HairVol hv;
    memset(&hv, 0, sizeof hv);
    hv.bd = bd, hv.hc = bd->land[L_HEAD_CENTER];
    vol_bias(&hv, b);
    /* roots over the beard: rays out of the jaw's middle */
    KlyVec3 o = kly_v3(m.x, m.y - 0.01f, m.z - 0.065f);
    uint32_t n_dirs = facial == KLY_CHAR_FACIAL_FULL_BEARD ? 1500 : facial == KLY_CHAR_FACIAL_SHORT_BEARD ? 1100 : 1600;
    for (uint32_t i = 0; i < n_dirs; ++i) {
        float y = 1.0f - 2.0f * ((float)i + 0.5f) / (float)n_dirs;
        float r = sqrtf(fmaxf(0.0f, 1.0f - y * y)), a = 2.39996323f * (float)i;
        KlyVec3 d = kly_v3(r * cm_cos(a), y, r * cm_sin(a)), p;
        if (d.z < -0.2f) continue;
        if (!fast_ray(bd, o, d, GB(G_HEAD) | GB(G_NECK), 0.2f, &p)) continue;
        bool neck = body_sdf(bd, p, GB(G_HEAD)) > 0.004f;
        float f = char_beard_field(bd, p, facial, neck);
        if (f < 0.003f) continue;
        uint32_t hk = cm_hash_u32(i * 2246822519u + 0x9du);
        bool stache = p.y > m.y + 0.004f && fabsf(p.x - m.x) < bd->land[L_MOUTH_L].x - m.x + 0.012f;
        /* growth: down and a little forward on the jaw and chin, out and
         * down from the philtrum on the moustache */
        KlyVec3 nrm = kly_v3_norm(body_sdf_grad(bd, p, GB(G_HEAD) | GB(G_NECK)));
        KlyVec3 g = stache ? kly_v3((p.x - m.x) >= 0 ? 0.9f : -0.9f, -0.7f, 0.1f) : kly_v3(0, -1.0f, 0.25f);
        if (facial == KLY_CHAR_FACIAL_SHORT_BEARD && f > 0.008f && lhash(hk, 9) < 0.8f) continue; /* inside: the shell */
        float len = facial == KLY_CHAR_FACIAL_FULL_BEARD ? 0.032f + 0.022f * cm_saturate((m.y - p.y) / 0.05f)
                    : facial == KLY_CHAR_FACIAL_SHORT_BEARD ? 0.012f
                    : stache ? 0.018f : 0.024f;
        len *= 0.8f + 0.4f * lhash(hk, 1);
        float base = facial == KLY_CHAR_FACIAL_FULL_BEARD ? 0.012f + 0.012f * cm_saturate((m.y - p.y) / 0.06f)
                     : facial == KLY_CHAR_FACIAL_SHORT_BEARD ? 0.0045f : 0.0035f;
        float hw = (facial == KLY_CHAR_FACIAL_FULL_BEARD ? 0.0042f : 0.0028f) * (0.8f + 0.4f * lhash(hk, 2));
        KlyVec3 P[6], N[6];
        float w[6];
        int be, ba;
        bias_bin(&hv, p, &be, &ba);
        float bias = neck ? 0.0f : hv.bias[be][ba];
        KlyVec3 q = kly_v3_add(p, kly_v3_scale(nrm, bias + 0.0008f + base * (0.85f + 0.25f * lhash(hk, 3))));
        for (int j = 0; j < 6; ++j) {
            float t = (float)j / 5.0f;
            KlyVec3 dir = kly_v3_sub(g, kly_v3_scale(nrm, kly_v3_dot(g, nrm)));
            dir = kly_v3_norm(kly_v3_add(kly_v3_norm(dir), kly_v3_scale(nrm, 0.15f + 0.25f * t)));
            P[j] = q, N[j] = nrm;
            q = kly_v3_add(q, kly_v3_scale(dir, len / 5.0f));
            /* stay over the face (and off the lips) */
            float dd = body_sdf(bd, q, GB(G_HEAD) | GB(G_NECK));
            float want = bias + 0.0008f + 0.95f * base;
            if (dd < want) q = kly_v3_add(q, kly_v3_scale(body_sdf_grad(bd, q, GB(G_HEAD) | GB(G_NECK)), want - dd));
            nrm = kly_v3_norm(body_sdf_grad(bd, q, GB(G_HEAD) | GB(G_NECK)));
            w[j] = hw * (0.8f + 0.2f * cm_smoothstep(0.0f, 0.3f, t)) * (1.0f - 0.3f * cm_smoothstep(0.6f, 1.0f, t));
        }
        int col = (int)(lhash(hk, 4) * 4.0f) & 3;
        ribbon(&part, P, N, 6, w, 0.35f, (float)col / HAIR_TEX_COLS, (float)(col + 1) / HAIR_TEX_COLS);
        own_fill(&own, part.p.len, p);
    }
    if (!part.p.len) {
        part_free(&part);
        kly_vec_free(&own);
        return false;
    }
    append_part(out, &part);
    part_free(&part);
    bind_by_roots(b, out, &own, GB(G_HEAD) | GB(G_NECK));
    kly_vec_free(&own);
    return true;
}
