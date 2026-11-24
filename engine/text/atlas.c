/* Glyph atlas: MSDF glyphs generated on first use, shelf-packed into fixed
 * pages that only ever grow in number (no eviction, no moves). */
#include "text/text_internal.h"

#include FT_BBOX_H

#include <math.h>

void text_atlas_free(KlyText *t) {
    kly_vec_foreach(TextPage, p, &t->pages) {
        kly_free(p->texels);
        kly_vec_free(&p->shelves);
    }
    kly_vec_free(&t->pages);
    kly_vec_free(&t->glyphs);
    kly_map_free(&t->glyph_index);
}

static TextPage *page_new(KlyText *t) {
    TextPage *p = kly_vec_push_zero(&t->pages);
    p->texels = (uint8_t *)kly_calloc((size_t)t->d.page_size * t->d.page_size, 4);
    return p;
}

/* First fit over every page's shelves in order, then a new shelf, then a
 * new page: a pure function of the sequence of requests. Rectangles keep a
 * one-texel gutter so bilinear sampling never reaches a neighbour. */
static bool atlas_alloc(KlyText *t, uint32_t w, uint32_t h, uint32_t *page, uint32_t *x, uint32_t *y) {
    const uint32_t size = t->d.page_size;
    uint32_t pw = w + 1, ph = h + 1;
    if (pw > size || ph > size) return false;
    for (uint32_t pi = 0; pi < t->pages.len; ++pi) {
        TextPage *p = &t->pages.data[pi];
        kly_vec_foreach(TextShelf, s, &p->shelves) {
            if (ph <= s->h && s->h <= ph + ph / 2 && s->x + pw <= size) {
                *page = pi;
                *x = s->x;
                *y = s->y;
                s->x += pw;
                return true;
            }
        }
        if (p->bottom + ph <= size) {
            kly_vec_push(&p->shelves, ((TextShelf){ p->bottom, ph, pw }));
            *page = pi;
            *x = 0;
            *y = p->bottom;
            p->bottom += ph;
            return true;
        }
    }
    TextPage *p = page_new(t);
    kly_vec_push(&p->shelves, ((TextShelf){ 0, ph, pw }));
    p->bottom = ph;
    *page = t->pages.len - 1;
    *x = *y = 0;
    return true;
}

static void mark_dirty(TextPage *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (p->dx0 == p->dx1) {
        p->dx0 = x;
        p->dy0 = y;
        p->dx1 = x + w;
        p->dy1 = y + h;
    } else {
        p->dx0 = KLY_MIN(p->dx0, x);
        p->dy0 = KLY_MIN(p->dy0, y);
        p->dx1 = KLY_MAX(p->dx1, x + w);
        p->dy1 = KLY_MAX(p->dy1, y + h);
    }
    p->revision++;
}

static void build_glyph(KlyText *t, uint32_t glyph, TextGlyph *g) {
    uint32_t face_id = KLY_TEXT_GLYPH_FACE(glyph);
    if (glyph == KLY_TEXT_GLYPH_BREAK || face_id >= t->faces.len) return;
    const TextFace *face = t->faces.data[face_id];
    FT_Face ft = face->ft;
    if (FT_Load_Glyph(ft, KLY_TEXT_GLYPH_INDEX(glyph), FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) != 0)
        return;
    FT_GlyphSlot slot = ft->glyph;
    if (slot->format != FT_GLYPH_FORMAT_OUTLINE || slot->outline.n_contours <= 0) return;
    FT_BBox bb;
    FT_Outline_Get_BBox(&slot->outline, &bb);
    const double scale = (double)t->d.sdf_em / (double)face->upem;
    const int32_t pad = (int32_t)ceil(t->d.sdf_range * 0.5) + 1;
    int32_t left = (int32_t)floor((double)bb.xMin * scale) - pad;
    int32_t right = (int32_t)ceil((double)bb.xMax * scale) + pad;
    int32_t bottom = (int32_t)floor((double)bb.yMin * scale) - pad;
    int32_t top = (int32_t)ceil((double)bb.yMax * scale) + pad;
    uint32_t w = (uint32_t)(right - left), h = (uint32_t)(top - bottom);
    uint32_t page, x, y;
    if (!atlas_alloc(t, w, h, &page, &x, &y)) {
        kly_log_warn("text: glyph %u of face %u is too large for a %u-texel atlas page", KLY_TEXT_GLYPH_INDEX(glyph),
                     face_id, t->d.page_size);
        return;
    }
    TextPage *p = &t->pages.data[page];
    size_t stride = (size_t)t->d.page_size * 4;
    text_msdf_generate(&slot->outline, scale, left, top, w, h, t->d.sdf_range, p->texels + y * stride + (size_t)x * 4,
                       stride);
    mark_dirty(p, x, y, w, h);
    *g = (TextGlyph){ page, x, y, w, h, (float)left, (float)-top, (float)w, (float)h };
    t->stats.glyphs_built++;
}

const TextGlyph *text_atlas_glyph(KlyText *t, uint32_t glyph) {
    uint64_t idx;
    if (kly_map_get(&t->glyph_index, glyph, &idx)) return &t->glyphs.data[idx];
    TextGlyph g = { 0 };
    build_glyph(t, glyph, &g);
    kly_vec_push(&t->glyphs, g);
    kly_map_set(&t->glyph_index, glyph, t->glyphs.len - 1);
    return &kly_vec_last(&t->glyphs);
}

bool kly_text_glyph(KlyText *t, float size, uint32_t glyph, KlyGuiGlyphImage *out) {
    if (glyph == KLY_TEXT_GLYPH_BREAK) return false;
    const TextGlyph *g = text_atlas_glyph(t, glyph);
    if (!g->w) return false;
    const float inv = 1.0f / (float)t->d.page_size, s = size / t->d.sdf_em;
    *out = (KlyGuiGlyphImage){ .texture = t->d.texture_base + g->page,
                               .u0 = (float)g->x * inv,
                               .v0 = (float)g->y * inv,
                               .u1 = (float)(g->x + g->w) * inv,
                               .v1 = (float)(g->y + g->h) * inv,
                               .x = g->qx * s,
                               .y = g->qy * s,
                               .w = g->qw * s,
                               .h = g->qh * s };
    return true;
}

uint32_t kly_text_atlas_page_count(const KlyText *t) { return t->pages.len; }

bool kly_text_atlas_page(const KlyText *t, uint32_t index, KlyTextAtlasPage *out) {
    if (index >= t->pages.len) return false;
    const TextPage *p = &t->pages.data[index];
    *out = (KlyTextAtlasPage){ t->d.texture_base + index, t->d.page_size, t->d.page_size, p->texels, p->revision,
                               p->dx0, p->dy0, p->dx1, p->dy1 };
    return true;
}

void kly_text_atlas_clean(KlyText *t, uint32_t index) {
    if (index >= t->pages.len) return;
    TextPage *p = &t->pages.data[index];
    p->dx0 = p->dy0 = p->dx1 = p->dy1 = 0;
}

uint64_t kly_text_atlas_hash(const KlyText *t) {
    uint64_t h = kly_hash_u64(t->pages.len);
    kly_vec_foreach(const TextPage, p, &t->pages)
        h = kly_hash_bytes(p->texels, (size_t)t->d.page_size * t->d.page_size * 4, h);
    for (uint32_t i = 0; i < t->glyphs.len; ++i) {
        const TextGlyph *g = &t->glyphs.data[i];
        uint32_t rec[6] = { (uint32_t)t->glyph_index.keys[i], g->page, g->x, g->y, g->w, g->h };
        h = kly_hash_bytes(rec, sizeof rec, h);
    }
    return h;
}

float kly_text_screen_px_range(const KlyText *t, float size) { return t->d.sdf_range * size / t->d.sdf_em; }

static inline float median3(float a, float b, float c) { return fmaxf(fminf(a, b), fminf(fmaxf(a, b), c)); }

float kly_text_sdf_coverage(const KlyTextAtlasPage *page, float u, float v, float screen_px_range) {
    float fx = u * (float)page->width - 0.5f, fy = v * (float)page->height - 0.5f;
    float x0f = floorf(fx), y0f = floorf(fy);
    float ax = fx - x0f, ay = fy - y0f;
    int32_t x0 = (int32_t)x0f, y0 = (int32_t)y0f;
    float c[3] = { 0, 0, 0 };
    for (int k = 0; k < 4; ++k) {
        int32_t x = KLY_CLAMP(x0 + (k & 1), 0, (int32_t)page->width - 1);
        int32_t y = KLY_CLAMP(y0 + (k >> 1), 0, (int32_t)page->height - 1);
        float wgt = ((k & 1) ? ax : 1 - ax) * ((k >> 1) ? ay : 1 - ay);
        const uint8_t *p = page->texels + ((size_t)y * page->width + (size_t)x) * 4;
        for (int ch = 0; ch < 3; ++ch) c[ch] += wgt * (float)p[ch] / 255.0f;
    }
    float d = (median3(c[0], c[1], c[2]) - 0.5f) * screen_px_range + 0.5f;
    return KLY_CLAMP(d, 0.0f, 1.0f);
}
