/* The KCB2 UV chunk's layout: MakeHuman's UV islands repacked as charts.
 *
 * An island is a set of faces joined by shared texture vertices (render
 * vertices). Each becomes a chart named from its faces' groups (the
 * majority kind: body and limbs, head, hand, foot) and its side, the
 * largest head island the head, the others the mouth (on the mid-plane)
 * and the eye sockets. Every island keeps its shape: all are scaled by one
 * common factor (MakeHuman's relative texel density, and its mirror pairs
 * exact reflections of each other) and moved, by a skyline packer, into
 * u, v < MH_UV_LIMIT with a gap between them; the factor is the largest
 * that packs (a bisection). The strip right of them is CH_CAPS, the skin
 * the limb caps and similar parts sample.
 *
 * MakeHuman's body island carries the arms and legs, and each hand and
 * foot is one island: the arm, leg and *_BOT charts stay empty, and the
 * skin painter tells palms and soles by their face tags (FL_PALM,
 * FL_SOLE) or geometry.
 *
 * Deterministic: islands are numbered by their first face, sorted with a
 * total order, and every coordinate follows from fixed float steps. */
#include "mh_build.h"

#include <stdio.h>
#include <string.h>

#define PAD 0.008f /* the gap between charts (about 8 texels at 1024) */

enum { K_BODY, K_HEAD, K_HAND_L, K_HAND_R, K_FOOT_L, K_FOOT_R, K_COUNT };

static int part_kind(uint8_t g) {
    if (g >= G_HAND_L && g <= G_PINKY_L) return K_HAND_L;
    if (g >= G_HAND_R && g <= G_PINKY_R) return K_HAND_R;
    if (g == G_FOOT_L) return K_FOOT_L;
    if (g == G_FOOT_R) return K_FOOT_R;
    if (g == G_HEAD || g == G_NOSE || g == G_EAR_L || g == G_EAR_R || g == G_MOUTH || g == G_EYE) return K_HEAD;
    return K_BODY;
}

static uint32_t uf_find(uint32_t *par, uint32_t a) {
    while (par[a] != a) {
        par[a] = par[par[a]];
        a = par[a];
    }
    return a;
}

typedef struct Island {
    uint32_t first_face, faces;
    float u0, v0, u1, v1;
    uint32_t kind_n[K_COUNT];
    double sx;          /* sum of corner x (side) */
    uint32_t corners;
    int chart;
    float x, y;         /* placed corner (packing units) */
} Island;

typedef struct Seg {
    float x, y, w;
} Seg;

/* Skyline bottom-left packing of the islands (in `order`) at scale s into
 * [0, MH_UV_LIMIT]^2; false if one doesn't fit. */
static bool pack(Island *is, const uint32_t *order, uint32_t n, float s, Seg *sky, Seg *tmp) {
    const float R = MH_UV_LIMIT;
    uint32_t ns = 1;
    sky[0] = (Seg){ 0, 0, R };
    for (uint32_t oi = 0; oi < n; ++oi) {
        Island *it = &is[order[oi]];
        float W = (it->u1 - it->u0) * s + PAD, H = (it->v1 - it->v0) * s + PAD;
        bool found = false;
        float bx = 0, by = 0;
        for (uint32_t k = 0; k < ns; ++k) {
            float x = sky[k].x;
            if (x + W > R) continue;
            float y = 0;
            for (uint32_t j = k; j < ns && sky[j].x < x + W; ++j)
                if (sky[j].y > y) y = sky[j].y;
            if (y + H > R) continue;
            if (!found || y < by || (y == by && x < bx)) found = true, bx = x, by = y;
        }
        if (!found) return false;
        it->x = bx, it->y = by;
        /* the skyline: the segments outside [bx, bx + W) kept (cut at its
         * ends), the new top inserted in order, equal heights merged */
        uint32_t nt = 0;
        bool put = false;
        for (uint32_t k = 0; k < ns; ++k) {
            Seg g = sky[k];
            float ge = g.x + g.w, e = bx + W;
            if (ge <= bx || g.x >= e) {
                if (!put && g.x >= e) tmp[nt++] = (Seg){ bx, by + H, W }, put = true;
                tmp[nt++] = g;
                continue;
            }
            if (g.x < bx) tmp[nt++] = (Seg){ g.x, g.y, bx - g.x };
            if (!put) tmp[nt++] = (Seg){ bx, by + H, W }, put = true;
            if (ge > e) tmp[nt++] = (Seg){ e, g.y, ge - e };
        }
        if (!put) tmp[nt++] = (Seg){ bx, by + H, W };
        ns = 0;
        for (uint32_t k = 0; k < nt; ++k) {
            if (ns && sky[ns - 1].y == tmp[k].y) sky[ns - 1].w = tmp[k].x + tmp[k].w - sky[ns - 1].x;
            else sky[ns++] = tmp[k];
        }
    }
    return true;
}

bool mh_uv_repack(CharBase *b, char *err, size_t errn) {
    /* 1. islands: render vertices joined through faces */
    uint32_t *par = kly_alloc(sizeof(uint32_t) * (b->nr ? b->nr : 1));
    for (uint32_t r = 0; r < b->nr; ++r) par[r] = r;
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int k = 1; k < 4; ++k) {
            uint32_t a = uf_find(par, b->corner_r[4 * f]), c = uf_find(par, b->corner_r[4 * f + (uint32_t)k]);
            if (a != c) par[a > c ? a : c] = a < c ? a : c;
        }
    uint32_t *rid = kly_alloc(sizeof(uint32_t) * (b->nr ? b->nr : 1)); /* root -> island (UINT32_MAX: none yet) */
    for (uint32_t r = 0; r < b->nr; ++r) rid[r] = UINT32_MAX;
    uint32_t *fisl = kly_alloc(sizeof(uint32_t) * (b->nf ? b->nf : 1));
    KlyVec(Island) is = { 0 };
    for (uint32_t f = 0; f < b->nf; ++f) {
        uint32_t root = uf_find(par, b->corner_r[4 * f]);
        if (rid[root] == UINT32_MAX) {
            rid[root] = is.len;
            Island it = { .first_face = f, .u0 = 2, .v0 = 2, .u1 = -1, .v1 = -1, .chart = -1 };
            kly_vec_push(&is, it);
        }
        uint32_t i = rid[root];
        fisl[f] = i;
        Island *it = &is.data[i];
        it->faces++;
        it->kind_n[part_kind(b->ftag[f].part)]++;
        for (int k = 0; k < 4; ++k) {
            uint32_t r = b->corner_r[4 * f + (uint32_t)k];
            KlyVec2 uv = b->r_uv[r];
            if (uv.x < it->u0) it->u0 = uv.x;
            if (uv.y < it->v0) it->v0 = uv.y;
            if (uv.x > it->u1) it->u1 = uv.x;
            if (uv.y > it->v1) it->v1 = uv.y;
            it->sx += (double)b->v0[b->r_geo[r]].x;
            it->corners++;
        }
    }
    uint32_t ni = is.len;
    Island *I = is.data;
    /* 2. names: the majority kind, the side; extra ids after MH_CH_COUNT */
    bool used[256] = { false };
    uint32_t next_extra = MH_CH_COUNT;
    int32_t head = -1;
    for (uint32_t i = 0; i < ni; ++i) {
        int best = 0;
        for (int k = 1; k < K_COUNT; ++k)
            if (I[i].kind_n[k] > I[i].kind_n[best]) best = k;
        I[i].chart = best == K_HEAD ? -2 : best == K_BODY ? CH_TORSO : best == K_HAND_L ? CH_HAND_L_TOP : best == K_HAND_R ? CH_HAND_R_TOP
                                     : best == K_FOOT_L ? CH_FOOT_L_TOP : CH_FOOT_R_TOP;
        if (best == K_HEAD && (head < 0 || I[i].faces > I[head].faces)) head = (int32_t)i;
    }
    for (uint32_t i = 0; i < ni; ++i) {
        if (I[i].chart != -2) continue;
        double cx = I[i].sx / (double)(I[i].corners ? I[i].corners : 1);
        I[i].chart = (int32_t)i == head ? CH_HEAD : cx > 0.005 ? MH_CH_SOCKET_L : cx < -0.005 ? MH_CH_SOCKET_R : CH_INNER;
    }
    bool ok = true;
    for (uint32_t i = 0; i < ni && ok; ++i) {
        if (used[I[i].chart]) {
            if (next_extra > 255) ok = false;
            else I[i].chart = (int)next_extra++;
        }
        if (ok) used[I[i].chart] = true;
    }
    if (!ok) {
        snprintf(err, errn, "base.obj: too many UV islands");
        goto done;
    }
    /* 3. packing: tallest first (then widest, then the first face) */
    uint32_t *order = kly_alloc(sizeof(uint32_t) * (ni ? ni : 1));
    for (uint32_t i = 0; i < ni; ++i) order[i] = i;
    for (uint32_t i = 1; i < ni; ++i) { /* insertion sort: a total order, few islands */
        uint32_t x = order[i], k = i;
        while (k > 0) {
            const Island *a = &I[order[k - 1]], *c = &I[x];
            float ha = a->v1 - a->v0, hc = c->v1 - c->v0, wa = a->u1 - a->u0, wc = c->u1 - c->u0;
            bool after = ha < hc || (ha == hc && (wa < wc || (wa == wc && a->first_face > c->first_face)));
            if (!after) break;
            order[k] = order[k - 1];
            k--;
        }
        order[k] = x;
    }
    float span = 0;
    for (uint32_t i = 0; i < ni; ++i) {
        if (I[i].u1 - I[i].u0 > span) span = I[i].u1 - I[i].u0;
        if (I[i].v1 - I[i].v0 > span) span = I[i].v1 - I[i].v0;
    }
    Seg *sky = kly_alloc(sizeof(Seg) * (2 * ni + 4)), *tmp = kly_alloc(sizeof(Seg) * (2 * ni + 4));
    float lo = 0, hi = span > 0 ? MH_UV_LIMIT / span : 1;
    for (int it = 0; it < 40; ++it) {
        float mid = 0.5f * (lo + hi);
        if (pack(I, order, ni, mid, sky, tmp)) lo = mid;
        else hi = mid;
    }
    ok = ni > 0 && lo > 0 && pack(I, order, ni, lo, sky, tmp);
    kly_free(sky);
    kly_free(tmp);
    kly_free(order);
    if (!ok) {
        snprintf(err, errn, "base.obj: the UV islands could not be packed");
        goto done;
    }
    /* 4. the new UVs, charts and rectangles */
    float s = lo, half = 0.5f * PAD;
    uint32_t nch = next_extra;
    kly_free(b->chart_rect);
    b->chart_count = nch;
    b->chart_rect = kly_calloc(nch, sizeof(ChartRect));
    for (uint32_t i = 0; i < ni; ++i) {
        float x0 = I[i].x + half, y0 = I[i].y + half;
        b->chart_rect[I[i].chart] = (ChartRect){ x0, y0, x0 + (I[i].u1 - I[i].u0) * s, y0 + (I[i].v1 - I[i].v0) * s };
    }
    b->chart_rect[CH_CAPS] = (ChartRect){ MH_UV_LIMIT + half, half, 1.0f - half, 1.0f - half };
    uint8_t *done_r = kly_calloc(b->nr ? b->nr : 1, 1);
    kly_free(b->f_chart);
    b->f_chart = kly_alloc(b->nf ? b->nf : 1);
    for (uint32_t f = 0; f < b->nf; ++f) {
        const Island *it = &I[fisl[f]];
        b->f_chart[f] = (uint8_t)it->chart;
        for (int k = 0; k < 4; ++k) {
            uint32_t r = b->corner_r[4 * f + (uint32_t)k];
            if (done_r[r]) continue;
            done_r[r] = 1;
            KlyVec2 uv = b->r_uv[r];
            b->r_uv[r] = kly_v2(it->x + half + (uv.x - it->u0) * s, it->y + half + (uv.y - it->v0) * s);
        }
    }
    kly_free(done_r);
done:
    kly_vec_free(&is);
    kly_free(fisl);
    kly_free(rid);
    kly_free(par);
    return ok;
}
