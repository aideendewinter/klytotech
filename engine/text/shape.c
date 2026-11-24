/* Shaping: paragraphs, UAX #9 levels (SheenBidi), itemisation into runs of
 * one level, script and face (fallback chains), HarfBuzz per run, glyphs
 * back in logical order. */
#include "text/text_internal.h"

#include <SheenBidi/SheenBidi.h>

static uint32_t utf8_next(const char *s, size_t len, size_t *i) {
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

static bool real_script(hb_script_t s) {
    return s != HB_SCRIPT_COMMON && s != HB_SCRIPT_INHERITED && s != HB_SCRIPT_UNKNOWN;
}

static bool chain_has(const KlyText *t, const TextFont *f, uint32_t k, uint32_t cp) {
    return kly_text_face_has(t, f->faces[k], cp);
}

/* Index into the font's chain for a character. Characters of no script of
 * their own stay with the text before them: always for combining marks and
 * joiners (Inherited), when it covers them for the rest (Common). */
static uint32_t pick_face(const KlyText *t, const TextFont *f, uint32_t cp, hb_script_t script, uint32_t prev) {
    if (prev != UINT32_MAX) {
        if (script == HB_SCRIPT_INHERITED) return prev;
        if (!real_script(script) && chain_has(t, f, prev, cp)) return prev;
    }
    for (uint32_t k = 0; k < f->count; ++k)
        if (chain_has(t, f, k, cp)) return k;
    return prev != UINT32_MAX && !real_script(script) ? prev : 0;
}

typedef struct CharInfo {
    uint32_t offset;   /* byte offset in the paragraph */
    uint32_t cp;
    uint8_t level;
    hb_script_t script;
} CharInfo;

typedef KlyVec(CharInfo) CharVec;

typedef struct ShapeOut {
    KlyGuiGlyph *out;
    uint32_t cap, n;
} ShapeOut;

static void emit(ShapeOut *o, KlyGuiGlyph g) {
    if (o->n < o->cap) o->out[o->n] = g;
    o->n++;
}

static void shape_run(KlyText *t, const TextFont *f, float size, const char *para, size_t para_len, uint32_t base,
                      const TextRun *r, ShapeOut *o) {
    uint32_t face_id = f->faces[r->face];
    const TextFace *face = t->faces.data[face_id];
    hb_buffer_t *buf = t->buf;
    hb_buffer_clear_contents(buf);
    hb_buffer_add_utf8(buf, para, (int)para_len, r->start, (int)(r->end - r->start));
    hb_buffer_set_direction(buf, (r->level & 1) ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
    hb_buffer_set_script(buf, r->script);
    hb_buffer_set_language(buf, f->lang);
    hb_shape(face->hb, buf, f->features, f->feature_count);
    t->stats.runs_shaped++;
    if (r->face) t->stats.fallback_runs++;
    unsigned count = 0;
    const hb_glyph_info_t *info = hb_buffer_get_glyph_infos(buf, &count);
    const hb_glyph_position_t *pos = hb_buffer_get_glyph_positions(buf, NULL);
    float s = size / (float)face->upem;
    bool rtl = (r->level & 1) != 0;
    for (unsigned k = 0; k < count; ++k) {
        /* HarfBuzz returns visual order; RTL runs go back to logical order */
        unsigned i = rtl ? count - 1 - k : k;
        KlyGuiGlyph g = { .glyph = face_id << 16 | (info[i].codepoint & 0xFFFFu),
                          .cluster = base + info[i].cluster,
                          .advance = (float)pos[i].x_advance * s,
                          .x_offset = (float)pos[i].x_offset * s,
                          .y_offset = (float)-pos[i].y_offset * s,
                          .level = r->level };
        emit(o, g);
    }
}

/* One paragraph (no '\n'): levels, runs, shaping. */
static void shape_paragraph(KlyText *t, const TextFont *f, float size, const char *para, size_t len, uint32_t base,
                            bool rtl, ShapeOut *o) {
    if (!len) return;
    CharVec chars = { 0 };
    for (size_t i = 0; i < len;) {
        size_t at = i;
        uint32_t cp = utf8_next(para, len, &i);
        kly_vec_push(&chars, ((CharInfo){ (uint32_t)at, cp, rtl ? 1 : 0, hb_unicode_script(t->ufuncs, cp) }));
    }
    /* UAX #9. SheenBidi may end a paragraph early at other separators
     * (U+2029, CR); continue with the rest. */
    SBCodepointSequence seq = { SBStringEncodingUTF8, para, len };
    SBAlgorithmRef alg = SBAlgorithmCreate(&seq);
    if (alg) {
        SBUInteger off = 0;
        uint32_t ci = 0;
        while (off < len) {
            SBParagraphRef p = SBAlgorithmCreateParagraph(alg, off, len - off, rtl ? 1 : 0);
            if (!p) break;
            SBUInteger plen = SBParagraphGetLength(p);
            const SBLevel *lv = SBParagraphGetLevelsPtr(p);
            for (; ci < chars.len && chars.data[ci].offset < off + plen; ++ci) {
                SBLevel l = lv[chars.data[ci].offset - off];
                chars.data[ci].level = l == SBLevelInvalid ? (rtl ? 1 : 0) : l;
            }
            SBParagraphRelease(p);
            if (!plen) break;
            off += plen;
        }
        SBAlgorithmRelease(alg);
    }
    /* Characters without a script take the script of the text before them
     * (or after, at the start). */
    hb_script_t *resolved = KLY_NEW_ARRAY(hb_script_t, chars.len);
    hb_script_t cur = HB_SCRIPT_COMMON;
    for (uint32_t i = 0; i < chars.len; ++i)
        if (real_script(chars.data[i].script)) {
            cur = chars.data[i].script;
            break;
        }
    for (uint32_t i = 0; i < chars.len; ++i) {
        if (real_script(chars.data[i].script)) cur = chars.data[i].script;
        resolved[i] = cur;
    }
    /* Runs of one level, script and face. */
    kly_vec_clear(&t->runs);
    uint32_t prev_face = UINT32_MAX;
    for (uint32_t i = 0; i < chars.len; ++i) {
        const CharInfo *c = &chars.data[i];
        uint32_t face = pick_face(t, f, c->cp, c->script, prev_face);
        uint32_t end = i + 1 < chars.len ? chars.data[i + 1].offset : (uint32_t)len;
        TextRun *last = t->runs.len ? &kly_vec_last(&t->runs) : NULL;
        if (last && last->level == c->level && last->script == resolved[i] && last->face == face) {
            last->end = end;
        } else {
            kly_vec_push(&t->runs, ((TextRun){ c->offset, end, face, c->level, resolved[i] }));
        }
        prev_face = face;
    }
    kly_free(resolved);
    kly_vec_free(&chars);
    for (uint32_t r = 0; r < t->runs.len; ++r) {
        TextRun run = t->runs.data[r];
        shape_run(t, f, size, para, len, base, &run, o);
    }
}

uint32_t kly_text_shape(KlyText *t, uint32_t font, float size, KlyStr text, bool rtl, KlyGuiGlyph *out,
                        uint32_t cap) {
    t->stats.shape_calls++;
    if (!t->fonts.len) return 0;
    if (font >= t->fonts.len) font = 0;
    const TextFont *f = &t->fonts.data[font];
    ShapeOut o = { out, out ? cap : 0, 0 };
    size_t p = 0;
    for (;;) {
        size_t e = p;
        while (e < text.len && text.ptr[e] != '\n') e++;
        shape_paragraph(t, f, size, text.ptr + p, e - p, (uint32_t)p, rtl, &o);
        if (e >= text.len) break;
        emit(&o, (KlyGuiGlyph){ .glyph = KLY_TEXT_GLYPH_BREAK, .cluster = (uint32_t)e, .level = rtl ? 1 : 0 });
        p = e + 1;
    }
    return o.n;
}
