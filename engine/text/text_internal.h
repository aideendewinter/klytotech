/* Klytotech text: internal structures shared by the text module sources. */
#ifndef KLY_TEXT_INTERNAL_H
#define KLY_TEXT_INTERNAL_H

#include "kly/log.h"
#include "kly/mem.h"
#include "kly/text.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include FT_MODULE_H
#include <hb.h>

typedef struct TextFace {
    uint8_t *data; /* owned copy of the font file */
    size_t size;
    FT_Face ft;
    hb_blob_t *blob;
    hb_face_t *hb_face;
    hb_font_t *hb;  /* scale = units per em: positions in font units */
    uint32_t upem;
    char *family, *style;
    float ascent, descent, line_gap; /* em */
} TextFace;

typedef struct TextFont {
    char *name;
    uint32_t *faces;
    uint32_t count;
    hb_language_t lang;      /* HB_LANGUAGE_INVALID: none */
    hb_feature_t *features;
    uint32_t feature_count;
} TextFont;

/* An atlas entry. w == 0: the glyph has no image. */
typedef struct TextGlyph {
    uint32_t page;
    uint32_t x, y, w, h;      /* texels */
    float qx, qy, qw, qh;     /* quad at sdf_em pixels per em, relative to the pen, y down */
} TextGlyph;

typedef struct TextShelf {
    uint32_t y, h, x;
} TextShelf;

typedef struct TextPage {
    uint8_t *texels;
    uint32_t revision;
    uint32_t dx0, dy0, dx1, dy1;
    KlyVec(TextShelf) shelves;
    uint32_t bottom;          /* first free row below the shelves */
} TextPage;

/* One shaped run, collected before glyphs are written (scratch). */
typedef struct TextRun {
    uint32_t start, end;      /* byte range */
    uint32_t face;            /* index into the font's chain */
    uint8_t level;
    hb_script_t script;
} TextRun;

struct KlyText {
    KlyTextDesc d;
    KlyGuiFontBackend backend;
    struct FT_MemoryRec_ memory;
    FT_Library ft;
    KlyVec(TextFace *) faces;
    KlyVec(TextFont) fonts;
    KlyVec(TextGlyph) glyphs;
    KlyMap glyph_index;       /* glyph id -> index into glyphs */
    KlyVec(TextPage) pages;
    hb_buffer_t *buf;
    hb_unicode_funcs_t *ufuncs;
    KlyVec(TextRun) runs;     /* scratch */
    KlyTextStats stats;
};

/* Process-lifetime HarfBuzz state (Unicode tables, languages) is allocated
 * outside the kly_alloc accounting while this is set. */
void text_hb_untracked_begin(void);
void text_hb_untracked_end(void);
hb_language_t text_language(const char *bcp47);

/* Glyph atlas (atlas.c). */
const TextGlyph *text_atlas_glyph(KlyText *t, uint32_t glyph);
void text_atlas_free(KlyText *t);

/* MSDF of an outline in font units (y up) into a w * h RGBA8 block: pixel
 * (i, j) has its centre at ((left + i + 0.5) / scale, (top - j - 0.5) /
 * scale); `range` is the distance range in pixels. RGB = MSDF, A = true
 * signed distance, 0.5 on the edge, inside above. */
void text_msdf_generate(const FT_Outline *outline, double scale, int32_t left, int32_t top, uint32_t w, uint32_t h,
                        double range, uint8_t *rgba, size_t stride);

#endif
