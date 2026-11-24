/* kgui — UTF-8 helpers, the built-in fixed-metrics font and line breaking. */
#include "kgui_internal.h"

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
