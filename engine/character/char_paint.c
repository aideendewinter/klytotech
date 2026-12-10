/* Painting the bake's textures: a texel function run over an image (rows
 * in fixed chunks on the job system, each writing only its own rows, so
 * the bytes are the same with or without workers), its chart borders
 * dilated, and the results encoded: base colour (sRGB, alpha), a
 * tangent-space normal map from the painted heights and an ORM map
 * (occlusion, roughness), each with its mips.
 *
 * Normals: heights are metres on the body, turned into slopes with the
 * size of a texel on the template (from the G-buffer of template
 * positions, so the normal map's strength is the same on every chart
 * whatever its texel density); x along u, y along v, the frame the bake's
 * tangents (dP/du, the bitangent's sign from dP/dv) give the shader. */
#include "character_internal.h"
#include "kly/job.h"

#include <math.h>
#include <stb_image.h>

/* sRGB encode/decode tables (per painter: no shared state, so bakes can
 * run on any thread) */
typedef struct PaintLuts {
    uint8_t enc[4096];
    float dec[256];
} PaintLuts;

static void luts_init(PaintLuts *l) {
    for (int i = 0; i < 4096; ++i) {
        KlyVec3 s = char_linear_to_srgb3(kly_v3((float)i / 4095.0f, 0, 0));
        int v = (int)(s.x * 255.0f + 0.5f);
        l->enc[i] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
    for (int i = 0; i < 256; ++i) l->dec[i] = char_srgb_to_linear3(kly_v3((float)i / 255.0f, 0, 0)).x;
}

static uint8_t enc_srgb(const PaintLuts *l, float lin) { return l->enc[(int)(cm_saturate(lin) * 4095.0f + 0.5f)]; }
static uint8_t unorm8(float x) { return (uint8_t)(cm_saturate(x) * 255.0f + 0.5f); }

void char_maps_free(CharMaps *m) {
    kly_vec_free(&m->albedo);
    kly_vec_free(&m->normal);
    kly_vec_free(&m->orm);
    memset(m, 0, sizeof *m);
}

/* ---- mips ---- */

typedef enum MipKind { MIP_SRGB, MIP_SRGB_COVERAGE, MIP_LINEAR, MIP_NORMAL } MipKind;

/* Box-filtered mips appended after level 0: colour in linear light, data
 * linearly, normals renormalised; coverage keeps level 0's share of texels
 * at or above the 0.5 cut-off (alpha-tested hair doesn't thin out). */
static uint32_t build_mips(const PaintLuts *l, KlyCharBytes *px, uint32_t w, uint32_t h, MipKind kind) {
    uint32_t levels = 1, cw = w, ch = h;
    size_t off = 0;
    float cov0 = 0;
    if (kind == MIP_SRGB_COVERAGE) {
        uint32_t n = 0;
        for (size_t i = 0; i < (size_t)w * h; ++i) n += px->data[4 * i + 3] >= 128;
        cov0 = (float)n / (float)((size_t)w * h);
    }
    float *alpha = kind == MIP_SRGB_COVERAGE ? kly_alloc(sizeof(float) * (w / 2 + 1) * (h / 2 + 1)) : NULL;
    while (cw > 1 || ch > 1) {
        uint32_t nw = cw > 1 ? cw / 2 : 1, nh = ch > 1 ? ch / 2 : 1;
        size_t at = px->len;
        kly_vec_resize(px, (uint32_t)(at + (size_t)nw * nh * 4));
        const uint8_t *src = px->data + off;
        uint8_t *dst = px->data + at;
        for (uint32_t y = 0; y < nh; ++y)
            for (uint32_t x = 0; x < nw; ++x) {
                float s[4] = { 0, 0, 0, 0 }, wsum = 0;
                for (int k = 0; k < 4; ++k) {
                    uint32_t sx = KLY_MIN(2 * x + (uint32_t)(k & 1), cw - 1), sy = KLY_MIN(2 * y + (uint32_t)(k >> 1), ch - 1);
                    const uint8_t *t = &src[((size_t)sy * cw + sx) * 4];
                    float a = (float)t[3] / 255.0f;
                    /* coverage: colour weighted by alpha (the strands' colour, not the gaps') */
                    float wt = kind == MIP_SRGB_COVERAGE ? a + 1e-3f : 1.0f;
                    for (int c = 0; c < 3; ++c) s[c] += (kind <= MIP_SRGB_COVERAGE ? l->dec[t[c]] : (float)t[c] / 255.0f) * wt;
                    s[3] += a;
                    wsum += wt;
                }
                for (int c = 0; c < 3; ++c) s[c] /= wsum;
                s[3] *= 0.25f;
                uint8_t *d = &dst[((size_t)y * nw + x) * 4];
                if (kind == MIP_NORMAL) {
                    KlyVec3 n = kly_v3(s[0] * 2 - 1, s[1] * 2 - 1, s[2] * 2 - 1);
                    float len = kly_v3_len(n);
                    n = len > 1e-6f ? kly_v3_scale(n, 1.0f / len) : kly_v3(0, 0, 1);
                    d[0] = unorm8(n.x * 0.5f + 0.5f), d[1] = unorm8(n.y * 0.5f + 0.5f), d[2] = unorm8(n.z * 0.5f + 0.5f);
                } else if (kind == MIP_LINEAR) {
                    for (int c = 0; c < 3; ++c) d[c] = unorm8(s[c]);
                } else {
                    for (int c = 0; c < 3; ++c) d[c] = enc_srgb(l, s[c]);
                }
                d[3] = unorm8(s[3]);
                if (alpha) alpha[(size_t)y * nw + x] = s[3];
            }
        if (alpha) {
            /* the scale that gives level 0's coverage (bisection) */
            float lo = 0.25f, hi = 8.0f;
            for (int it = 0; it < 20; ++it) {
                float mid = 0.5f * (lo + hi);
                uint32_t c = 0;
                for (size_t i = 0; i < (size_t)nw * nh; ++i) c += alpha[i] * mid >= 0.5f;
                if ((float)c / (float)((size_t)nw * nh) < cov0) lo = mid;
                else hi = mid;
            }
            float scale = 0.5f * (lo + hi);
            for (size_t i = 0; i < (size_t)nw * nh; ++i) dst[4 * i + 3] = unorm8(alpha[i] * scale);
        }
        off = at;
        cw = nw, ch = nh;
        levels++;
    }
    kly_free(alpha);
    return levels;
}

/* ---- textures read from files ---- */

static bool png_ok(const void *png, size_t len, int *iw, int *ih, int *comp) {
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    return png && len >= 8 && len <= INT32_MAX && memcmp(png, sig, 8) == 0 && stbi_info_from_memory(png, (int)len, iw, ih, comp) &&
           *iw > 0 && *ih > 0 && *iw <= 8192 && *ih <= 8192;
}

bool char_png_maps(const void *png, size_t len, uint32_t max_side, bool flip, CharPngKind kind, KlyCharBytes *px, uint32_t *w,
                   uint32_t *h, uint32_t *mips) {
    return char_png_maps_opacity(png, len, NULL, 0, max_side, flip, kind, px, w, h, mips);
}

bool char_png_maps_opacity(const void *png, size_t len, const void *opacity, size_t opacity_len, uint32_t max_side, bool flip,
                           CharPngKind kind, KlyCharBytes *px, uint32_t *w, uint32_t *h, uint32_t *mips) {
    kly_vec_clear(px);
    int iw = 0, ih = 0, comp = 0;
    if (max_side == 0 || !png_ok(png, len, &iw, &ih, &comp)) return false;
    uint8_t *img = stbi_load_from_memory(png, (int)len, &iw, &ih, &comp, 4);
    if (!img) return false;
    uint32_t cw = (uint32_t)iw, ch = (uint32_t)ih;
    size_t row = (size_t)cw * 4;
    kly_vec_resize(px, (uint32_t)(row * ch));
    for (uint32_t y = 0; y < ch; ++y) memcpy(px->data + row * y, img + row * (flip ? ch - 1 - y : y), row);
    stbi_image_free(img);
    /* the opacity map: its alpha (a file with one) or its grey value,
     * sampled at the nearest texel when its size differs, times the
     * colour's own alpha (in the file's row order, flipped the same) */
    int ow = 0, oh = 0, oc = 0;
    if (opacity && png_ok(opacity, opacity_len, &ow, &oh, &oc)) {
        bool has_alpha = oc == 2 || oc == 4;
        uint8_t *op = stbi_load_from_memory(opacity, (int)opacity_len, &ow, &oh, &oc, 4);
        if (op) {
            for (uint32_t y = 0; y < ch; ++y) {
                uint32_t sy = (uint32_t)(((uint64_t)(flip ? ch - 1 - y : y) * (uint32_t)oh) / ch);
                for (uint32_t x = 0; x < cw; ++x) {
                    uint32_t sx = (uint32_t)(((uint64_t)x * (uint32_t)ow) / cw);
                    const uint8_t *o = &op[((size_t)sy * (uint32_t)ow + sx) * 4];
                    uint32_t a = has_alpha ? o[3] : o[0];
                    uint8_t *d = &px->data[row * y + (size_t)x * 4 + 3];
                    *d = (uint8_t)((*d * a + 127u) / 255u);
                }
            }
            stbi_image_free(op);
        }
    }
    PaintLuts *l = kly_alloc(sizeof *l);
    luts_init(l);
    uint32_t levels = build_mips(l, px, cw, ch, kind == CHAR_PNG_COVERAGE ? MIP_SRGB_COVERAGE : kind == CHAR_PNG_NORMAL ? MIP_NORMAL : MIP_SRGB);
    kly_free(l);
    /* the first level that fits */
    size_t skip = 0;
    while ((cw > max_side || ch > max_side) && levels > 1) {
        skip += (size_t)cw * ch * 4;
        cw = cw > 1 ? cw / 2 : 1, ch = ch > 1 ? ch / 2 : 1;
        levels--;
    }
    if (skip) {
        memmove(px->data, px->data + skip, px->len - skip);
        kly_vec_resize(px, (uint32_t)(px->len - skip));
    }
    *w = cw, *h = ch, *mips = levels;
    return true;
}

/* ---- the painter ---- */

typedef struct RowJob {
    const CharPainter *p;
    PaintTexel *px;
    uint8_t *set;
} RowJob;

#define PAINT_ROWS 16u

static void paint_rows(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    const RowJob *j = ctx;
    const CharPainter *p = j->p;
    for (uint32_t c = begin; c < end; ++c)
        for (uint32_t y = c * PAINT_ROWS; y < (c + 1) * PAINT_ROWS && y < p->h; ++y)
            for (uint32_t x = 0; x < p->w; ++x) {
                size_t i = (size_t)y * p->w + x;
                PaintTexel *t = &j->px[i];
                *t = (PaintTexel){ p->background, 1.0f, 0.0f, p->rough_default, 1.0f };
                j->set[i] = p->fn(p->ctx, x, y, t) ? 1 : 0;
            }
}

/* Where texel (x, y) of the painted image is on the template (NULL: not
 * on the body). */
static const CharTexel *gtexel(const CharPainter *p, int x, int y) {
    if (!p->g || x < 0 || y < 0 || x >= (int)p->w || y >= (int)p->h) return NULL;
    uint32_t gx = (uint32_t)x * p->stride, gy = (uint32_t)y * p->stride;
    if (gx >= p->gsize || gy >= p->gsize) return NULL;
    const CharTexel *t = &p->g[(size_t)gy * p->gsize + gx];
    return t->set ? t : NULL;
}

/* Height slope along one image axis (metres per metre on the template). */
static float slope(const CharPainter *p, const PaintTexel *px, const uint8_t *orig, int x, int y, int dx, int dy) {
    size_t i = (size_t)y * p->w + (size_t)x;
    int xa = x + dx, ya = y + dy, xb = x - dx, yb = y - dy;
    bool ia = xa >= 0 && ya >= 0 && xa < (int)p->w && ya < (int)p->h && orig[(size_t)ya * p->w + (size_t)xa];
    bool ib = xb >= 0 && yb >= 0 && xb < (int)p->w && yb < (int)p->h && orig[(size_t)yb * p->w + (size_t)xb];
    float ha = ia ? px[(size_t)ya * p->w + (size_t)xa].h : px[i].h, hb = ib ? px[(size_t)yb * p->w + (size_t)xb].h : px[i].h;
    float dist;
    if (p->g) {
        const CharTexel *t0 = gtexel(p, x, y), *ta = ia ? gtexel(p, xa, ya) : NULL, *tb = ib ? gtexel(p, xb, yb) : NULL;
        if (!t0) return 0;
        /* across a chart border the neighbour is somewhere else on the body */
        if (ta && ta->chart != t0->chart) ta = NULL, ha = px[i].h;
        if (tb && tb->chart != t0->chart) tb = NULL, hb = px[i].h;
        if (ta && tb) dist = kly_v3_dist(ta->p, tb->p);
        else if (ta) dist = 2.0f * kly_v3_dist(ta->p, t0->p);
        else if (tb) dist = 2.0f * kly_v3_dist(tb->p, t0->p);
        else return 0;
    } else {
        dist = 2.0f * p->step;
    }
    return dist > 1e-7f ? (ha - hb) / dist : 0;
}

typedef struct NormalJob {
    const CharPainter *p;
    const PaintTexel *px;
    const uint8_t *orig;
    uint8_t *out;
} NormalJob;

static void normal_rows(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    const NormalJob *j = ctx;
    const CharPainter *p = j->p;
    for (uint32_t c = begin; c < end; ++c)
        for (uint32_t y = c * PAINT_ROWS; y < (c + 1) * PAINT_ROWS && y < p->h; ++y)
            for (uint32_t x = 0; x < p->w; ++x) {
                size_t i = (size_t)y * p->w + x;
                KlyVec3 n = kly_v3(0, 0, 1);
                if (j->orig[i]) {
                    float sx = slope(p, j->px, j->orig, (int)x, (int)y, 1, 0), sy = slope(p, j->px, j->orig, (int)x, (int)y, 0, 1);
                    float gain = p->relief > 0 ? p->relief : 1.0f;
                    n = kly_v3_norm(kly_v3(-sx * gain, -sy * gain, 1.0f));
                }
                uint8_t *d = &j->out[4 * i];
                d[0] = unorm8(n.x * 0.5f + 0.5f), d[1] = unorm8(n.y * 0.5f + 0.5f), d[2] = unorm8(n.z * 0.5f + 0.5f), d[3] = 255;
            }
}

void char_paint(const CharPainter *p, KlyJobSystem *jobs, CharMaps *out) {
    size_t n = (size_t)p->w * p->h;
    PaintTexel *px = kly_alloc(sizeof(PaintTexel) * n);
    uint8_t *set = kly_alloc(n), *orig = kly_alloc(n);
    RowJob rj = { p, px, set };
    uint32_t chunks = (p->h + PAINT_ROWS - 1) / PAINT_ROWS;
    kly_job_parallel_for(jobs, chunks, 1, paint_rows, &rj);
    memcpy(orig, set, n);
    /* dilate a few texels across chart borders so filtering never mixes in
     * the background (or a neighbouring chart's edge) */
    /* each pass reads the texels set before it: its new ones are kept
     * aside and written after */
    KlyVec(uint32_t) grown = { 0 };
    KlyVec(PaintTexel) grown_px = { 0 };
    for (int pass = 0; pass < p->dilate; ++pass) {
        kly_vec_clear(&grown);
        kly_vec_clear(&grown_px);
        for (uint32_t y = 0; y < p->h; ++y)
            for (uint32_t x = 0; x < p->w; ++x) {
                size_t i = (size_t)y * p->w + x;
                if (set[i]) continue;
                PaintTexel acc = { kly_v3(0, 0, 0), 0, 0, 0, 0 };
                int cnt = 0;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        int xx = (int)x + dx, yy = (int)y + dy;
                        if (xx < 0 || yy < 0 || xx >= (int)p->w || yy >= (int)p->h) continue;
                        size_t k = (size_t)yy * p->w + (size_t)xx;
                        if (!set[k]) continue;
                        const PaintTexel *s = &px[k];
                        acc.col = kly_v3_add(acc.col, s->col);
                        acc.a += s->a, acc.h += s->h, acc.rough += s->rough, acc.ao += s->ao;
                        cnt++;
                    }
                if (!cnt) continue;
                float inv = 1.0f / (float)cnt;
                kly_vec_push(&grown, (uint32_t)i);
                kly_vec_push(&grown_px,
                             ((PaintTexel){ kly_v3_scale(acc.col, inv), acc.a * inv, acc.h * inv, acc.rough * inv, acc.ao * inv }));
            }
        for (uint32_t k = 0; k < grown.len; ++k) {
            px[grown.data[k]] = grown_px.data[k];
            set[grown.data[k]] = 1;
        }
    }
    kly_vec_free(&grown);
    kly_vec_free(&grown_px);
    PaintLuts *lt = kly_alloc(sizeof(PaintLuts));
    luts_init(lt);
    out->w = p->w, out->h = p->h;
    kly_vec_resize(&out->albedo, (uint32_t)(n * 4));
    for (size_t i = 0; i < n; ++i) {
        uint8_t *d = &out->albedo.data[4 * i];
        d[0] = enc_srgb(lt, px[i].col.x), d[1] = enc_srgb(lt, px[i].col.y), d[2] = enc_srgb(lt, px[i].col.z);
        d[3] = p->alpha ? unorm8(px[i].a) : 255;
    }
    out->mips = build_mips(lt, &out->albedo, p->w, p->h, p->alpha ? MIP_SRGB_COVERAGE : MIP_SRGB);
    if (p->maps) {
        kly_vec_resize(&out->normal, (uint32_t)(n * 4));
        NormalJob nj = { p, px, orig, out->normal.data };
        kly_job_parallel_for(jobs, chunks, 1, normal_rows, &nj);
        build_mips(lt, &out->normal, p->w, p->h, MIP_NORMAL);
        kly_vec_resize(&out->orm, (uint32_t)(n * 4));
        for (size_t i = 0; i < n; ++i) {
            uint8_t *d = &out->orm.data[4 * i];
            d[0] = unorm8(px[i].ao), d[1] = unorm8(px[i].rough / p->rough_max), d[2] = 0, d[3] = 255;
        }
        build_mips(lt, &out->orm, p->w, p->h, MIP_LINEAR);
    } else {
        kly_vec_clear(&out->normal);
        kly_vec_clear(&out->orm);
    }
    kly_free(lt);
    kly_free(px);
    kly_free(set);
    kly_free(orig);
}

/* ---- shared painting helpers ---- */

float paint_texel_size(const CharTexel *g, uint32_t gsize, uint32_t gx, uint32_t gy) {
    const CharTexel *t = &g[(size_t)gy * gsize + gx];
    float best = 0;
    int n = 0;
    for (int k = 0; k < 2; ++k) {
        uint32_t nx = gx + (k == 0), ny = gy + (k == 1);
        if (nx >= gsize || ny >= gsize) continue;
        const CharTexel *o = &g[(size_t)ny * gsize + nx];
        if (!o->set || o->chart != t->chart) continue;
        best += kly_v3_dist(o->p, t->p);
        n++;
    }
    return n ? best / (float)n : 0.002f;
}

/* Soft posterised noise: fbm pushed towards a few levels with soft steps,
 * so the variation reads as brush dabs rather than smooth noise; [-1, 1]. */
float paint_dabs(KlyVec3 p, uint32_t seed, int levels) {
    /* one warp along a skewed diagonal (cheaper than three, enough to bend
     * the noise into strokes) */
    float w = cm_noise3(kly_v3_scale(p, 0.5f), seed ^ 0x51u);
    float v = cm_fbm3(kly_v3_add(p, kly_v3(0.8f * w, -0.5f * w, 0.6f * w)), seed, 2) * 1.6f;
    float q = (v * 0.5f + 0.5f) * (float)levels, f = floorf(q);
    float s = f + cm_smoothstep(0.3f, 0.7f, q - f);
    return cm_clamp(s / (float)levels * 2.0f - 1.0f, -1.0f, 1.0f);
}

/* ---- coarse fields ---- */

typedef struct CoarseJob {
    PaintCoarse *pc;
    const CharTexel *g;
    uint32_t gsize, gstride;
    PaintCoarseFn fn;
    const void *ctx;
} CoarseJob;

static void coarse_rows(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    const CoarseJob *j = ctx;
    PaintCoarse *pc = j->pc;
    for (uint32_t y = begin; y < end; ++y)
        for (uint32_t x = 0; x < pc->cw; ++x) {
            size_t i = (size_t)y * pc->cw + x;
            /* the coarse texel's middle texel of the image, on the G-buffer */
            uint32_t ix = x * pc->step + pc->step / 2, iy = y * pc->step + pc->step / 2;
            uint32_t gx = ix * j->gstride, gy = iy * j->gstride;
            const CharTexel *t = gx < j->gsize && gy < j->gsize ? &j->g[(size_t)gy * j->gsize + gx] : NULL;
            pc->chart[i] = 0xff;
            if (!t || !t->set) continue;
            pc->chart[i] = t->chart;
            j->fn(j->ctx, t->p, &pc->v[i * PAINT_COARSE_VALUES]);
        }
}

void paint_coarse_build(PaintCoarse *pc, const CharTexel *g, uint32_t gsize, uint32_t gstride, uint32_t w, uint32_t h, uint32_t step,
                        PaintCoarseFn fn, const void *ctx, KlyJobSystem *jobs) {
    pc->step = step;
    pc->cw = (w + step - 1) / step, pc->ch = (h + step - 1) / step;
    size_t n = (size_t)pc->cw * pc->ch;
    pc->v = kly_calloc(n * PAINT_COARSE_VALUES, sizeof(float));
    pc->chart = kly_alloc(n);
    CoarseJob j = { pc, g, gsize, gstride, fn, ctx };
    kly_job_parallel_for(jobs, pc->ch, 8, coarse_rows, &j);
}

void paint_coarse_free(PaintCoarse *pc) {
    kly_free(pc->v);
    kly_free(pc->chart);
    memset(pc, 0, sizeof *pc);
}

bool paint_coarse_sample(const PaintCoarse *pc, uint32_t x, uint32_t y, uint8_t chart, float *out) {
    return paint_coarse_sample_ex(pc, x, y, chart, false, out);
}

bool paint_coarse_sample_ex(const PaintCoarse *pc, uint32_t x, uint32_t y, uint8_t chart, bool whole, float *out) {
    /* bilinear between the coarse texels' middles, over those on the same
     * chart (weights renormalised); false where none is near enough, or
     * (whole) where any of the four is off the chart */
    float fx = ((float)x + 0.5f) / (float)pc->step - 0.5f, fy = ((float)y + 0.5f) / (float)pc->step - 0.5f;
    int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
    float tx = fx - (float)x0, ty = fy - (float)y0, wsum = 0;
    for (int k = 0; k < PAINT_COARSE_VALUES; ++k) out[k] = 0;
    for (int c = 0; c < 4; ++c) {
        int cx = x0 + (c & 1), cy = y0 + (c >> 1);
        if (cx < 0 || cy < 0 || cx >= (int)pc->cw || cy >= (int)pc->ch) {
            if (whole) return false;
            continue;
        }
        size_t i = (size_t)cy * pc->cw + (size_t)cx;
        if (pc->chart[i] != chart) {
            if (whole) return false;
            continue;
        }
        float w = ((c & 1) ? tx : 1.0f - tx) * ((c >> 1) ? ty : 1.0f - ty);
        if (w <= 0) continue;
        for (int k = 0; k < PAINT_COARSE_VALUES; ++k) out[k] += w * pc->v[i * PAINT_COARSE_VALUES + (size_t)k];
        wsum += w;
    }
    if (wsum < 0.05f) return false;
    for (int k = 0; k < PAINT_COARSE_VALUES; ++k) out[k] /= wsum;
    return true;
}
