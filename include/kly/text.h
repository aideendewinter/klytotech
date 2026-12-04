/* Klytotech — text: fonts, shaping, bidi and glyph atlases for kgui.
 *
 * A KlyText is a kgui font backend (kly_text_backend) built on FreeType
 * (outlines), HarfBuzz (shaping) and SheenBidi (the Unicode bidirectional
 * algorithm, UAX #9). Glyphs are stored as multi-channel signed distance
 * fields (MSDF), so one atlas entry serves every size.
 *
 * Faces and fonts. Faces are loaded from memory (the bytes are copied; a
 * cooked font asset later hands its blob over the same way). A font is a
 * name plus a fallback chain of faces: each character is drawn with the
 * first face of the chain that has it, except that characters without a
 * script of their own (spaces, punctuation, digits, combining marks) stay in
 * the face of the text around them when it covers them. The first font
 * added is the default (kgui's font NULL / "" and unknown names).
 *
 * Shaping. kly_text_shape (and the backend's shape) splits UTF-8 text into
 * paragraphs at '\n', runs UAX #9 on each with the given base direction,
 * itemises the result into runs of one embedding level, script and face,
 * and shapes every run with HarfBuzz (kerning, ligatures, contextual forms,
 * the font's language and features). Glyphs come back in logical order with
 * their bidi level in KlyGuiGlyph.level; kgui breaks lines in logical order
 * and reorders each line by level (UAX #9 rule L2), so mixed-direction text
 * lays out like a full bidi implementation. A glyph id packs the face and
 * the face's glyph index (KLY_TEXT_GLYPH_FACE / _INDEX); '\n' gives a
 * zero-advance KLY_TEXT_GLYPH_BREAK. Positions are unhinted, in pixels for
 * the requested size (a pixel is a kgui layout unit).
 *
 * Atlas. Glyphs are generated on first use (the backend's glyph callback)
 * from the face outline at sdf_em texels per em: RGB hold the MSDF (median
 * of the three = signed distance with sharp corners), A the true signed
 * distance. A texel value v means distance (v / 255 - 0.5) * sdf_range
 * texels, positive inside. Glyphs are shelf-packed into fixed-size pages
 * (texture ids texture_base + page); a full page opens a new one, nothing is
 * ever evicted or moved, so returned UVs stay valid for the life of the
 * KlyText. The renderer uploads each page's dirty rectangle and calls
 * kly_text_atlas_clean. kly_text_sdf_coverage is the reference for the glyph
 * shader: coverage = clamp((median - 0.5) * screen_px_range + 0.5).
 *
 * Determinism: shaping and atlas content depend only on the font bytes, the
 * calls made and their order (no clock, locale or environment); the same
 * sequence of calls gives byte-identical pages on a given platform.
 *
 * Memory: FreeType, HarfBuzz and SheenBidi allocate through kly_alloc.
 * HarfBuzz keeps a few process-lifetime tables (Unicode data, language
 * tags); those are allocated outside the kly_alloc accounting.
 *
 * Not thread-safe: one KlyText per thread (kgui runs on one thread). */
#ifndef KLY_TEXT_H
#define KLY_TEXT_H

#include "base.h"
#include "kgui.h"

KLY_EXTERN_C_BEGIN

#define KLY_TEXT_INVALID UINT32_MAX
#define KLY_TEXT_TEXTURE_BASE 0x7E000000u
#define KLY_TEXT_GLYPH_FACE(g) ((uint32_t)(g) >> 16)
#define KLY_TEXT_GLYPH_INDEX(g) ((uint32_t)(g) & 0xFFFFu)
#define KLY_TEXT_GLYPH_BREAK 0xFFFFFFFFu /* '\n': no image, no advance */

typedef struct KlyText KlyText;

typedef struct KlyTextDesc {
    uint32_t texture_base; /* page i is texture texture_base + i (default KLY_TEXT_TEXTURE_BASE) */
    uint32_t page_size;    /* page width and height in texels, 64..8192 (default 1024) */
    float sdf_em;          /* texels per em of stored glyphs (default 32) */
    float sdf_range;       /* width of the distance range in texels (default 4) */
} KlyTextDesc;

/* NULL desc = defaults. */
KlyText *kly_text_create(const KlyTextDesc *desc);

/* The engine's default UI face, Inter Regular (SIL Open Font License 1.1,
 * see CREDITS.md), built into the engine: what kgui text uses when a game or
 * project ships no fonts. Static bytes; *size gets their length. */
const void *kly_text_default_font(size_t *size);
/* Adds the default face and a font "default" over it (the first font, so
 * kgui's default when none was added before). Returns the font id. */
uint32_t kly_text_add_default_font(KlyText *t);
void kly_text_destroy(KlyText *t);
/* The kgui font backend (valid while t lives). */
const KlyGuiFontBackend *kly_text_backend(KlyText *t);

/* ---- faces and fonts ------------------------------------------------------- */

/* Loads face `index` of a font file (TrueType, OpenType/CFF, collections)
 * from memory; the bytes are copied. Returns a face id or KLY_TEXT_INVALID. */
uint32_t kly_text_face_add(KlyText *t, const void *data, size_t size, uint32_t index);

typedef struct KlyTextFaceInfo {
    const char *family, *style; /* owned by t */
    uint32_t units_per_em;
    uint32_t glyph_count;
    float ascent, descent, line_gap; /* in em; descent positive below the baseline */
} KlyTextFaceInfo;
bool kly_text_face_info(const KlyText *t, uint32_t face, KlyTextFaceInfo *out);
/* Whether the face maps the codepoint to a glyph. */
bool kly_text_face_has(const KlyText *t, uint32_t face, uint32_t codepoint);

/* A font: name and fallback chain (faces[0] first). Returns its id (what
 * kgui passes around), or KLY_TEXT_INVALID for a duplicate name or a bad
 * face. The first font added is the default. */
uint32_t kly_text_font_add(KlyText *t, const char *name, const uint32_t *faces, uint32_t count);
/* Font by name; NULL, "" and unknown names give the default font
 * (KLY_TEXT_INVALID while there is none). */
uint32_t kly_text_font_find(const KlyText *t, const char *name);
/* BCP 47 language used for shaping (language-specific forms); NULL or ""
 * = none. */
void kly_text_font_set_language(KlyText *t, uint32_t font, const char *lang);
/* OpenType features as HarfBuzz feature strings separated by commas or
 * spaces, e.g. "-liga,-kern" or "smcp". Returns false (and keeps the old
 * set) when one does not parse. */
bool kly_text_font_set_features(KlyText *t, uint32_t font, const char *features);

/* ---- shaping and glyphs ------------------------------------------------------- */

/* Vertical metrics of the font's first face at size (pixels). */
void kly_text_metrics(const KlyText *t, uint32_t font, float size, KlyGuiFontMetrics *out);
/* Shapes text (see the top of this file). Writes at most cap glyphs and
 * returns the count needed. rtl is the paragraph base direction. */
uint32_t kly_text_shape(KlyText *t, uint32_t font, float size, KlyStr text, bool rtl, KlyGuiGlyph *out,
                        uint32_t cap);
/* The atlas image of a glyph at size, generating it on first use. False
 * for glyphs without an outline (spaces, breaks). */
bool kly_text_glyph(KlyText *t, float size, uint32_t glyph, KlyGuiGlyphImage *out);

/* ---- atlas ---------------------------------------------------------------------- */

typedef struct KlyTextAtlasPage {
    uint32_t texture;
    uint32_t width, height;
    const uint8_t *texels;  /* RGBA8, rows top to bottom (v grows down) */
    uint32_t revision;      /* bumped whenever texels change */
    uint32_t dirty_x0, dirty_y0, dirty_x1, dirty_y1; /* changed since the last clean (empty: x0 == x1) */
} KlyTextAtlasPage;

uint32_t kly_text_atlas_page_count(const KlyText *t);
bool kly_text_atlas_page(const KlyText *t, uint32_t index, KlyTextAtlasPage *out);
/* The renderer uploaded the page: clears its dirty rectangle. */
void kly_text_atlas_clean(KlyText *t, uint32_t index);
/* Hash of every page's texels and the glyph table (determinism tests). */
uint64_t kly_text_atlas_hash(const KlyText *t);
/* Distance range in screen pixels when drawing at size (the shader input). */
float kly_text_screen_px_range(const KlyText *t, float size);
/* Reference glyph shading: bilinear sample of the page at (u, v), median of
 * RGB, mapped to coverage 0..1. */
float kly_text_sdf_coverage(const KlyTextAtlasPage *page, float u, float v, float screen_px_range);

/* ---- reference rasterisation ------------------------------------------------------ */

/* FreeType's anti-aliased coverage of a glyph at size (unhinted), for
 * tools, software paths and tests. Pixel (i, j) covers [x + i, x + i + 1] x
 * [y + j, y + j + 1] relative to the pen on the baseline, y down. */
typedef struct KlyTextBitmap {
    int32_t x, y;
    uint32_t w, h;
    uint8_t *coverage; /* w * h, rows top to bottom */
} KlyTextBitmap;
bool kly_text_rasterize(KlyText *t, uint32_t glyph, float size, KlyTextBitmap *out);
void kly_text_bitmap_free(KlyTextBitmap *b);

typedef struct KlyTextStats {
    uint32_t faces, fonts;
    uint32_t glyphs;          /* atlas entries (including empty glyphs) */
    uint32_t glyphs_built;    /* distance fields generated */
    uint32_t pages;
    uint64_t shape_calls, runs_shaped;
    uint64_t fallback_runs;   /* runs shaped with a face other than the chain's first */
} KlyTextStats;
KlyTextStats kly_text_stats(const KlyText *t);

KLY_EXTERN_C_END

#endif
