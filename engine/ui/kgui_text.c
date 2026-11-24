/* kgui — UTF-8 helpers, the built-in fixed-metrics font and line breaking. */
#include "kgui_internal.h"

#include <stdlib.h>

/* ---- UTF-8 ---- */

uint32_t gui_utf8_decode(const char *s, size_t len, size_t *i) {
    const unsigned char *p = (const unsigned char *)s;
    size_t k = *i;
    uint32_t c = p[k];
    uint32_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
    if (k + n > len) n = 1;
    uint32_t cp = n == 1 ? c : n == 2 ? c & 0x1F : n == 3 ? c & 0x0F : c & 0x07;
    for (uint32_t j = 1; j < n; ++j) {
        if ((p[k + j] & 0xC0) != 0x80) {
            *i = k + 1;
            return 0xFFFD;
        }
        cp = cp << 6 | (p[k + j] & 0x3F);
    }
    if (n == 1 && c >= 0x80) cp = 0xFFFD;
    *i = k + n;
    return cp;
}

size_t gui_utf8_prev(const char *s, size_t i) {
    if (i == 0) return 0;
    i--;
    while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) i--;
    return i;
}

size_t gui_utf8_next(const char *s, size_t len, size_t i) {
    if (i >= len) return len;
    gui_utf8_decode(s, len, &i);
    return i;
}

/* ---- built-in font ---- */

static uint32_t builtin_find(void *user, const char *name) {
    KLY_UNUSED(user);
    KLY_UNUSED(name);
    return 0;
}

static void builtin_metrics(void *user, uint32_t font, float size, KlyGuiFontMetrics *out) {
    KLY_UNUSED(user);
    KLY_UNUSED(font);
    out->ascent = 0.8f * size;
    out->descent = 0.2f * size;
    out->line_gap = 0;
}

static uint32_t builtin_shape(void *user, uint32_t font, float size, KlyStr text, bool rtl, KlyGuiGlyph *out,
                              uint32_t cap) {
    KLY_UNUSED(user);
    KLY_UNUSED(font);
    uint32_t n = 0;
    for (size_t i = 0; i < text.len;) {
        size_t start = i;
        uint32_t cp = gui_utf8_decode(text.ptr, text.len, &i);
        if (n < cap)
            out[n] = (KlyGuiGlyph){ .glyph = cp, .cluster = (uint32_t)start, .advance = cp == '\n' ? 0 : 0.5f * size,
                                    .level = rtl ? 1 : 0 };
        n++;
    }
    return n;
}

static bool builtin_glyph(void *user, uint32_t font, float size, uint32_t glyph, KlyGuiGlyphImage *out) {
    KLY_UNUSED(user);
    KLY_UNUSED(font);
    if (glyph <= ' ') return false;
    uint32_t cell = glyph < 256 ? glyph : '?';
    float u = (float)(cell % 16) / 16.0f, v = (float)(cell / 16) / 16.0f;
    *out = (KlyGuiGlyphImage){ .texture = KLY_GUI_BUILTIN_ATLAS, .u0 = u, .v0 = v, .u1 = u + 1.0f / 16, .v1 = v + 1.0f / 16,
                               .x = 0, .y = -0.8f * size, .w = 0.5f * size, .h = size };
    return true;
}

static const KlyGuiFontBackend g_builtin = { NULL, builtin_find, builtin_metrics, builtin_shape, builtin_glyph };

const KlyGuiFontBackend *kly_gui_builtin_font(void) { return &g_builtin; }

/* ---- layout ---- */

void gui_text_free(TextLayout *t) {
    kly_vec_free(&t->glyphs);
    kly_vec_free(&t->lines);
    kly_free(t->source);
    memset(t, 0, sizeof *t);
}

static bool is_space_at(const char *text, uint32_t cluster) { return text[cluster] == ' ' || text[cluster] == '\t'; }

typedef KlyVec(TextLine) LineVec;

static void push_line(TextLayout *t, LineVec *lines, float *width, uint32_t first, uint32_t end, const char *text) {
    float w = 0, trailing = 0;
    for (uint32_t i = first; i < end; ++i) {
        const KlyGuiGlyph *g = &t->glyphs.data[i];
        if (is_space_at(text, g->cluster)) trailing += g->advance;
        else {
            w += trailing + g->advance;
            trailing = 0;
        }
    }
    kly_vec_push(lines, (TextLine){ first, end - first, w });
    if (w > *width) *width = w;
}

/* Greedy line breaking. Break opportunities are after spaces and after '-';
 * '\n' forces a break; a word wider than the line breaks between glyphs.
 * Trailing spaces hang past the edge and don't count toward the width. */
static float break_lines(TextLayout *t, LineVec *lines, const char *text, float max_w) {
    kly_vec_clear(lines);
    float width = 0;
    uint32_t n = t->glyphs.len, start = 0, brk = UINT32_MAX;
    float w = 0;        /* width from start to here, excluding trailing spaces */
    float pending = 0;  /* trailing space advance not yet counted */
    for (uint32_t i = 0; i < n; ++i) {
        const KlyGuiGlyph *g = &t->glyphs.data[i];
        char c = text[g->cluster];
        if (c == '\n') {
            push_line(t, lines, &width, start, i, text);
            start = i + 1;
            brk = UINT32_MAX;
            w = pending = 0;
            continue;
        }
        if (c == ' ' || c == '\t') {
            pending += g->advance;
            brk = i + 1;
            continue;
        }
        float nw = w + pending + g->advance;
        if (!isnan(max_w) && nw > max_w + 0.001f && i > start) {
            uint32_t end = brk != UINT32_MAX && brk > start ? brk : i;
            push_line(t, lines, &width, start, end, text);
            start = end;
            brk = UINT32_MAX;
            /* Re-measure what moved to the new line. */
            w = pending = 0;
            for (uint32_t k = start; k < i; ++k) {
                const KlyGuiGlyph *gk = &t->glyphs.data[k];
                if (is_space_at(text, gk->cluster)) pending += gk->advance;
                else {
                    w += pending + gk->advance;
                    pending = 0;
                }
            }
            nw = w + pending + g->advance;
        }
        w = nw;
        pending = 0;
        if (c == '-') brk = i + 1;
    }
    if (start < n || n == 0 || lines->len == 0 || text[t->glyphs.data[n - 1].cluster] == '\n')
        push_line(t, lines, &width, start, n, text);
    return width;
}

void gui_text_layout(KlyGuiCtx *ctx, NodeRt *n, const char *text, float wrap_width, bool commit, float *out_w,
                     uint32_t *out_lines) {
    if (!n->text) n->text = KLY_NEW(TextLayout);
    TextLayout *t = n->text;
    const KlyGuiStyle *s = &n->cs;
    bool rtl = false;
    if (n->kind == KLY_GUI_TEXT) {
        const KlyGuiText *tc = kly_get_id(ctx->ecs, n->e, KlyGuiText__kly_type);
        rtl = tc && tc->rtl;
    } else if (n->kind == KLY_GUI_EDIT) {
        const KlyGuiEdit *ed = kly_get_id(ctx->ecs, n->e, KlyGuiEdit__kly_type);
        rtl = ed && ed->rtl;
    }
    if (!s->text_wrap) wrap_width = NAN;
    bool same_shape = t->source && strcmp(t->source, text) == 0 && t->font == n->font && t->size == s->font_size &&
                      t->rtl == rtl;
    if (!same_shape) {
        ctx->stats.text_shaped++;
        KlyStr str = kly_str(text);
        uint32_t cnt = ctx->fonts.shape(ctx->fonts.user, n->font, s->font_size, str, rtl, NULL, 0);
        kly_vec_resize(&t->glyphs, cnt);
        if (cnt) ctx->fonts.shape(ctx->fonts.user, n->font, s->font_size, str, rtl, t->glyphs.data, cnt);
        kly_free(t->source);
        t->source = kly_strdup(text);
        t->font = n->font;
        t->size = s->font_size;
        t->rtl = rtl;
        KlyGuiFontMetrics m = { 0 };
        ctx->fonts.metrics(ctx->fonts.user, n->font, s->font_size, &m);
        t->ascent = m.ascent;
        t->descent = m.descent;
        t->lines.len = 0;
        t->wrap_width = -1; /* force a re-break */
    }
    t->line_height = (t->ascent + t->descent) * s->line_height;
    if (commit) {
        if (!(same_shape && t->lines.len && gui_feq(t->wrap_width, wrap_width))) {
            t->width = break_lines(t, (LineVec *)(void *)&t->lines, text, wrap_width);
            t->wrap_width = wrap_width;
        }
        if (out_w) *out_w = t->width;
        if (out_lines) *out_lines = t->lines.len;
        return;
    }
    if (t->lines.len && gui_feq(t->wrap_width, wrap_width)) {
        if (out_w) *out_w = t->width;
        if (out_lines) *out_lines = t->lines.len;
        return;
    }
    float w = break_lines(t, (LineVec *)(void *)&ctx->scratch_lines, text, wrap_width);
    if (out_w) *out_w = w;
    if (out_lines) *out_lines = ctx->scratch_lines.len;
}

/* ---- visual order, caret and selection (bidi) ---- */

float gui_line_offset(uint8_t align, bool rtl, float cw, float lw) {
    if (align == KLY_GUI_TEXT_START) align = rtl ? KLY_GUI_TEXT_RIGHT : KLY_GUI_TEXT_LEFT;
    else if (align == KLY_GUI_TEXT_END) align = rtl ? KLY_GUI_TEXT_LEFT : KLY_GUI_TEXT_RIGHT;
    switch (align) {
    case KLY_GUI_TEXT_RIGHT: return cw - lw;
    case KLY_GUI_TEXT_CENTER: return (cw - lw) / 2;
    default: return 0;
    }
}

static bool space_glyph(const TextLayout *t, const KlyGuiGlyph *g) {
    char c = t->source[g->cluster];
    return c == ' ' || c == '\t';
}

float gui_line_visual(const TextLayout *t, const TextLine *ln, uint32_t *ord, float *x) {
    uint32_t cnt = ln->count;
    const KlyGuiGlyph *gs = t->glyphs.data + ln->first;
    uint8_t *lv = (uint8_t *)kly_alloc(cnt ? cnt : 1);
    uint8_t para = t->rtl ? 1 : 0, maxl = 0, minodd = UINT8_MAX;
    for (uint32_t i = 0; i < cnt; ++i) lv[i] = gs[i].level;
    float trailing = 0;
    /* UAX #9 L1: trailing whitespace takes the paragraph level. */
    for (uint32_t i = cnt; i-- > 0 && space_glyph(t, &gs[i]);) {
        lv[i] = para;
        trailing += gs[i].advance;
    }
    for (uint32_t i = 0; i < cnt; ++i) {
        ord[i] = i;
        if (lv[i] > maxl) maxl = lv[i];
        if ((lv[i] & 1) && lv[i] < minodd) minodd = lv[i];
    }
    /* L2: reverse every run at or above each level, highest first. */
    for (uint32_t lev = maxl; lev >= minodd && lev > 0; --lev)
        for (uint32_t k = 0; k < cnt;) {
            if (lv[ord[k]] < lev) {
                k++;
                continue;
            }
            uint32_t e = k;
            while (e < cnt && lv[ord[e]] >= lev) e++;
            for (uint32_t a = k, b = e - 1; a < b; ++a, --b) {
                uint32_t tmp = ord[a];
                ord[a] = ord[b];
                ord[b] = tmp;
            }
            k = e;
        }
    kly_free(lv);
    /* Trailing spaces sit at the paragraph's end: on the left in RTL. */
    float start = t->rtl ? -trailing : 0;
    if (x) {
        float pen = start;
        for (uint32_t k = 0; k < cnt; ++k) {
            x[ord[k]] = pen;
            pen += gs[ord[k]].advance;
        }
    }
    return start;
}

/* The first line's clusters (glyphs sharing a cluster form one group) with
 * their logical byte ranges and visual edges: a group's start edge is where
 * its text begins (left for LTR, right for RTL), its end edge where it ends. */
typedef struct CaretMap {
    uint32_t n;
    uint32_t *byte;   /* n + 1: group starts, then the end of the text */
    float *s, *e;     /* start and end edges */
    uint8_t *level;
    uint8_t para;
    float para_start, para_end; /* x of the paragraph's start and end sides */
} CaretMap;

static void caret_map(const TextLayout *t, CaretMap *m) {
    memset(m, 0, sizeof *m);
    m->para = t->rtl ? 1 : 0;
    const TextLine *ln = t->lines.len ? &t->lines.data[0] : NULL;
    uint32_t cnt = ln ? ln->count : 0;
    uint32_t end = ln && ln->first + cnt < t->glyphs.len ? t->glyphs.data[ln->first + cnt].cluster
                   : t->source                           ? (uint32_t)strlen(t->source)
                                                         : 0;
    m->byte = (uint32_t *)kly_alloc(sizeof(uint32_t) * (cnt + 1));
    m->s = (float *)kly_alloc(sizeof(float) * (cnt + 1));
    m->e = (float *)kly_alloc(sizeof(float) * (cnt + 1));
    m->level = (uint8_t *)kly_alloc(cnt + 1);
    if (!cnt) {
        m->byte[0] = end;
        return;
    }
    const KlyGuiGlyph *gs = t->glyphs.data + ln->first;
    uint32_t *ord = (uint32_t *)kly_alloc(sizeof(uint32_t) * cnt);
    float *x = (float *)kly_alloc(sizeof(float) * cnt);
    float start = gui_line_visual(t, ln, ord, x), total = 0;
    for (uint32_t i = 0; i < cnt;) {
        uint32_t j = i;
        float x0 = x[i], x1 = x[i] + gs[i].advance;
        for (; j < cnt && gs[j].cluster == gs[i].cluster; ++j) {
            x0 = fminf(x0, x[j]);
            x1 = fmaxf(x1, x[j] + gs[j].advance);
            total += gs[j].advance;
        }
        bool rtl = gs[i].level & 1;
        m->byte[m->n] = gs[i].cluster;
        m->s[m->n] = rtl ? x1 : x0;
        m->e[m->n] = rtl ? x0 : x1;
        m->level[m->n] = gs[i].level;
        m->n++;
        i = j;
    }
    m->byte[m->n] = end;
    m->para_start = t->rtl ? start + total : start;
    m->para_end = t->rtl ? start : start + total;
    kly_free(ord);
    kly_free(x);
}

static void caret_map_free(CaretMap *m) {
    kly_free(m->byte);
    kly_free(m->s);
    kly_free(m->e);
    kly_free(m->level);
}

/* Where a logical position shows. Inside a run it is the shared edge of
 * its neighbours; at a direction change the less embedded neighbour (lower
 * level) owns it, and the text's ends count as neighbours at the paragraph
 * level on the paragraph's sides. That way each visual boundary of a line
 * with simple runs is reached by exactly one position. */
static float caret_at(const CaretMap *m, uint32_t byte) {
    if (!m->n) return m->para_start;
    if (byte >= m->byte[m->n]) {
        uint32_t p = m->n - 1;
        return m->level[p] > m->para ? m->para_end : m->e[p];
    }
    uint32_t g = 0;
    while (g + 1 < m->n && m->byte[g + 1] <= byte) g++;
    if (byte < m->byte[g]) return m->level[0] > m->para ? m->para_start : m->s[0];
    if (byte > m->byte[g]) { /* inside a cluster (ligature): interpolate */
        float f = (float)(byte - m->byte[g]) / (float)(m->byte[g + 1] - m->byte[g]);
        return m->s[g] + (m->e[g] - m->s[g]) * f;
    }
    if (g == 0) return m->level[0] > m->para ? m->para_start : m->s[0];
    uint32_t p = g - 1;
    if (m->level[p] == m->level[g]) return m->s[g];
    return m->level[p] < m->level[g] ? m->e[p] : m->s[g];
}

float gui_caret_x(const TextLayout *t, uint32_t byte) {
    CaretMap m;
    caret_map(t, &m);
    float x = caret_at(&m, byte);
    caret_map_free(&m);
    return x;
}

uint32_t gui_caret_hit(const TextLayout *t, float x) {
    CaretMap m;
    caret_map(t, &m);
    uint32_t best = m.byte[0];
    float best_d = INFINITY;
    for (uint32_t g = 0; g <= m.n; ++g) {
        float d = fabsf(caret_at(&m, m.byte[g]) - x);
        if (d < best_d || (d == best_d && m.byte[g] < best)) {
            best_d = d;
            best = m.byte[g];
        }
    }
    caret_map_free(&m);
    return best;
}

uint32_t gui_caret_move(const TextLayout *t, uint32_t byte, int dir) {
    CaretMap m;
    caret_map(t, &m);
    float cur = caret_at(&m, byte), best_x = 0;
    uint32_t best = byte;
    bool found = false;
    for (uint32_t g = 0; g <= m.n; ++g) {
        float x = caret_at(&m, m.byte[g]);
        if (dir > 0 ? x <= cur + 1e-4f : x >= cur - 1e-4f) continue;
        bool closer = !found || (dir > 0 ? x < best_x : x > best_x) || (x == best_x && m.byte[g] < best);
        if (closer) {
            found = true;
            best_x = x;
            best = m.byte[g];
        }
    }
    caret_map_free(&m);
    return best;
}

typedef struct Span {
    float x0, x1;
} Span;

static int span_cmp(const void *a, const void *b) {
    const Span *x = a, *y = b;
    return x->x0 < y->x0 ? -1 : x->x0 > y->x0;
}

uint32_t gui_selection_spans(const TextLayout *t, uint32_t from, uint32_t to, float *out, uint32_t cap) {
    if (from > to) {
        uint32_t tmp = from;
        from = to;
        to = tmp;
    }
    CaretMap m;
    caret_map(t, &m);
    Span *sp = (Span *)kly_alloc(sizeof(Span) * (m.n ? m.n : 1));
    uint32_t k = 0;
    for (uint32_t g = 0; g < m.n; ++g)
        if (m.byte[g] < to && m.byte[g + 1] > from)
            sp[k++] = (Span){ fminf(m.s[g], m.e[g]), fmaxf(m.s[g], m.e[g]) };
    if (k > 1) qsort(sp, k, sizeof(Span), span_cmp);
    uint32_t n = 0;
    for (uint32_t i = 0; i < k; ++i) {
        if (n && sp[i].x0 <= out[2 * (n - 1) + 1] + 1e-3f) {
            out[2 * (n - 1) + 1] = fmaxf(out[2 * (n - 1) + 1], sp[i].x1);
            continue;
        }
        if (n == cap) break;
        out[2 * n] = sp[i].x0;
        out[2 * n + 1] = sp[i].x1;
        n++;
    }
    kly_free(sp);
    caret_map_free(&m);
    return n;
}
