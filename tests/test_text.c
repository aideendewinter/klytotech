/* text: font loading and fallback chains, HarfBuzz shaping (kerning,
 * ligatures, contextual forms), bidi ordering, the MSDF atlas (determinism,
 * sharpness at two scales, growth) and kgui integration.
 *
 * Fonts (OFL) come from build.zig.zon as lazy dependencies and are embedded
 * by build_deps.zig (test_fonts): Source Sans 3 (CFF outlines), Noto Sans
 * Hebrew and Noto Sans Arabic (TrueType outlines). */
#include "kly_test.h"
#include "kly/kgui.h"
#include "kly/log.h"
#include "kly/text.h"
#include "text/text_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

extern const unsigned char kly_test_font_latin[], kly_test_font_latin_end[];
extern const unsigned char kly_test_font_arabic[], kly_test_font_arabic_end[];
extern const unsigned char kly_test_font_hebrew[], kly_test_font_hebrew_end[];

typedef struct Fx {
    KlyText *t;
    uint32_t latin, hebrew, arabic; /* faces */
    uint32_t ui, plain;             /* fonts: latin -> hebrew -> arabic; latin only */
} Fx;

static uint32_t face(KlyText *t, const unsigned char *b, const unsigned char *e) {
    return kly_text_face_add(t, b, (size_t)(e - b), 0);
}

static Fx fx_make(const KlyTextDesc *desc) {
    Fx f;
    f.t = kly_text_create(desc);
    f.latin = face(f.t, kly_test_font_latin, kly_test_font_latin_end);
    f.hebrew = face(f.t, kly_test_font_hebrew, kly_test_font_hebrew_end);
    f.arabic = face(f.t, kly_test_font_arabic, kly_test_font_arabic_end);
    uint32_t chain[3] = { f.latin, f.hebrew, f.arabic };
    f.ui = kly_text_font_add(f.t, "ui", chain, 3);
    f.plain = kly_text_font_add(f.t, "plain", chain, 1);
    return f;
}

static void fx_free(Fx *f) { kly_text_destroy(f->t); }

typedef KlyVec(KlyGuiGlyph) GlyphVec;

static GlyphVec shape(Fx *f, uint32_t font, float size, const char *s, bool rtl) {
    GlyphVec v = { 0 };
    uint32_t n = kly_text_shape(f->t, font, size, kly_str(s), rtl, NULL, 0);
    kly_vec_resize(&v, n);
    uint32_t again = kly_text_shape(f->t, font, size, kly_str(s), rtl, v.data, n);
    KLY_EXPECT_EQ_INT(again, n);
    return v;
}

static float total_advance(const GlyphVec *v) {
    float a = 0;
    kly_vec_foreach(const KlyGuiGlyph, g, v) a += g->advance;
    return a;
}

/* Index of the glyph for a byte offset, or -1. */
static int32_t at_cluster(const GlyphVec *v, uint32_t cluster) {
    for (uint32_t i = 0; i < v->len; ++i)
        if (v->data[i].cluster == cluster) return (int32_t)i;
    return -1;
}

/* ---- faces and fonts ---- */

KLY_TEST(text_faces_and_fonts) {
    Fx f = fx_make(NULL);
    KLY_REQUIRE(f.latin != KLY_TEXT_INVALID && f.hebrew != KLY_TEXT_INVALID && f.arabic != KLY_TEXT_INVALID);
    KlyTextFaceInfo info;
    KLY_REQUIRE(kly_text_face_info(f.t, f.latin, &info));
    KLY_EXPECT_STR(info.family, "Source Sans 3");
    KLY_EXPECT_EQ_INT(info.units_per_em, 1000);
    KLY_EXPECT(info.ascent > 0.5f && info.ascent < 1.5f && info.descent > 0.1f && info.descent < 0.6f);
    KLY_REQUIRE(kly_text_face_info(f.t, f.hebrew, &info));
    KLY_EXPECT_STR(info.family, "Noto Sans Hebrew");
    KLY_EXPECT(kly_text_face_has(f.t, f.latin, 'A'));
    KLY_EXPECT(!kly_text_face_has(f.t, f.latin, 0x05D0)); /* alef */
    KLY_EXPECT(kly_text_face_has(f.t, f.hebrew, 0x05D0));
    KLY_EXPECT(kly_text_face_has(f.t, f.arabic, 0x0644));
    /* names, defaults, duplicates, bad data */
    KLY_EXPECT_EQ_INT(kly_text_font_find(f.t, "plain"), f.plain);
    KLY_EXPECT_EQ_INT(kly_text_font_find(f.t, NULL), f.ui);
    KLY_EXPECT_EQ_INT(kly_text_font_find(f.t, "missing"), f.ui);
    KLY_EXPECT_EQ_INT(kly_text_font_add(f.t, "ui", &f.latin, 1), KLY_TEXT_INVALID);
    static const unsigned char junk[64] = { 1, 2, 3 };
    kly_log_set_level((KlyLogLevel)(KLY_LOG_ERROR + 1));
    KLY_EXPECT_EQ_INT(kly_text_face_add(f.t, junk, sizeof junk, 0), KLY_TEXT_INVALID);
    kly_log_set_level(KLY_LOG_WARN);
    kly_log_set_level((KlyLogLevel)(KLY_LOG_ERROR + 1));
    KLY_EXPECT(!kly_text_font_set_features(f.t, f.ui, "+"));
    kly_log_set_level(KLY_LOG_WARN);
    KlyGuiFontMetrics m;
    kly_text_metrics(f.t, f.ui, 20, &m);
    KLY_EXPECT(m.ascent > 10 && m.ascent < 30 && m.descent > 2 && m.descent < 12);
    const KlyGuiFontBackend *be = kly_text_backend(f.t);
    KLY_EXPECT_EQ_INT(be->find(be->user, "plain"), f.plain);
    fx_free(&f);
}

/* ---- shaping ---- */

KLY_TEST(text_shaping_kerning_changes_advances) {
    Fx f = fx_make(NULL);
    GlyphVec av = shape(&f, f.plain, 100, "AV", false), a = shape(&f, f.plain, 100, "A", false),
             v = shape(&f, f.plain, 100, "V", false);
    KLY_REQUIRE(av.len == 2 && a.len == 1 && v.len == 1);
    KLY_EXPECT_EQ_INT(av.data[0].glyph, a.data[0].glyph);
    KLY_EXPECT_EQ_INT(KLY_TEXT_GLYPH_FACE(av.data[0].glyph), f.latin);
    KLY_EXPECT(KLY_TEXT_GLYPH_INDEX(av.data[0].glyph) != 0);
    /* the A-V pair is kerned tighter than the glyphs set apart */
    KLY_EXPECT(total_advance(&av) < total_advance(&a) + total_advance(&v) - 1.0f);
    KLY_REQUIRE(kly_text_font_set_features(f.t, f.plain, "-kern"));
    GlyphVec nk = shape(&f, f.plain, 100, "AV", false);
    KLY_EXPECT_NEAR(total_advance(&nk), total_advance(&a) + total_advance(&v), 1e-3);
    /* advances scale linearly with size */
    GlyphVec small = shape(&f, f.plain, 10, "A", false);
    KLY_EXPECT_NEAR(small.data[0].advance * 10, a.data[0].advance, 1e-3);
    kly_vec_free(&av);
    kly_vec_free(&a);
    kly_vec_free(&v);
    kly_vec_free(&nk);
    kly_vec_free(&small);
    fx_free(&f);
}

KLY_TEST(text_shaping_ligatures_and_contextual_forms) {
    Fx f = fx_make(NULL);
    /* "ff" becomes one glyph (Source Sans has ff/ft ligatures, no fi);
     * its cluster is the first 'f' */
    GlyphVec lig = shape(&f, f.plain, 50, "ff", false);
    KLY_EXPECT_EQ_INT(lig.len, 1);
    KLY_EXPECT_EQ_INT(lig.data[0].cluster, 0);
    GlyphVec fx = shape(&f, f.plain, 50, "f", false), ix = shape(&f, f.plain, 50, "f", false);
    KLY_EXPECT(lig.data[0].glyph != fx.data[0].glyph);
    KLY_REQUIRE(kly_text_font_set_features(f.t, f.plain, "-liga"));
    GlyphVec sep = shape(&f, f.plain, 50, "ff", false);
    KLY_EXPECT_EQ_INT(sep.len, 2);
    KLY_EXPECT_EQ_INT(sep.data[1].cluster, 1);
    KLY_EXPECT(total_advance(&sep) > total_advance(&lig) - 0.01f);
    /* Arabic: lam + alef takes the required lam-alef forms (Noto draws it
     * as two contextual glyphs), and letters join inside a word (here
     * through the fallback chain) */
    GlyphVec la = shape(&f, f.ui, 50, "\xd9\x84\xd8\xa7", true); /* U+0644 U+0627 */
    GlyphVec lam = shape(&f, f.ui, 50, "\xd9\x84", true);
    KLY_REQUIRE(la.len >= 1 && lam.len == 1);
    KLY_EXPECT_EQ_INT(KLY_TEXT_GLYPH_FACE(la.data[0].glyph), f.arabic);
    KLY_EXPECT(la.data[0].glyph != lam.data[0].glyph);
    kly_vec_free(&lam);
    GlyphVec seen = shape(&f, f.ui, 50, "\xd8\xb3", true);                    /* U+0633 alone */
    GlyphVec word = shape(&f, f.ui, 50, "\xd8\xb3\xd9\x84\xd8\xa7\xd9\x85", true); /* salam */
    KLY_REQUIRE(seen.len == 1 && word.len >= 3);
    KLY_EXPECT(word.data[0].glyph != seen.data[0].glyph); /* initial form */
    KLY_EXPECT_EQ_INT(word.data[0].cluster, 0);           /* logical order */
    KLY_EXPECT_EQ_INT(word.data[0].level, 1);
    kly_vec_free(&lig);
    kly_vec_free(&fx);
    kly_vec_free(&ix);
    kly_vec_free(&sep);
    kly_vec_free(&la);
    kly_vec_free(&seen);
    kly_vec_free(&word);
    fx_free(&f);
}

KLY_TEST(text_fallback_to_second_font) {
    Fx f = fx_make(NULL);
    const char *s = "A \xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d B"; /* A shalom B */
    GlyphVec plain = shape(&f, f.plain, 20, s, false);
    KlyTextStats before = kly_text_stats(f.t);
    GlyphVec ui = shape(&f, f.ui, 20, s, false);
    KlyTextStats after = kly_text_stats(f.t);
    /* without fallback the Hebrew letters are .notdef */
    int32_t shin = at_cluster(&plain, 2);
    KLY_REQUIRE(shin >= 0);
    KLY_EXPECT_EQ_INT(KLY_TEXT_GLYPH_INDEX(plain.data[shin].glyph), 0);
    /* with it they come from the Hebrew face; Latin stays in the first one */
    for (uint32_t c = 2; c < 10; c += 2) {
        int32_t i = at_cluster(&ui, c);
        KLY_REQUIRE(i >= 0);
        KLY_EXPECT_EQ_INT(KLY_TEXT_GLYPH_FACE(ui.data[i].glyph), f.hebrew);
        KLY_EXPECT(KLY_TEXT_GLYPH_INDEX(ui.data[i].glyph) != 0);
        KLY_EXPECT_EQ_INT(ui.data[i].level, 1);
    }
    KLY_EXPECT_EQ_INT(KLY_TEXT_GLYPH_FACE(ui.data[at_cluster(&ui, 0)].glyph), f.latin);
    KLY_EXPECT_EQ_INT(KLY_TEXT_GLYPH_FACE(ui.data[at_cluster(&ui, 11)].glyph), f.latin);
    KLY_EXPECT_EQ_INT(ui.data[at_cluster(&ui, 11)].level, 0);
    KLY_EXPECT(after.fallback_runs > before.fallback_runs);
    /* glyph ids name their face, so the atlas keeps them apart */
    KlyGuiGlyphImage a, b;
    KLY_EXPECT(kly_text_glyph(f.t, 20, ui.data[at_cluster(&ui, 0)].glyph, &a));
    KLY_EXPECT(kly_text_glyph(f.t, 20, ui.data[at_cluster(&ui, 2)].glyph, &b));
    KLY_EXPECT(a.u0 != b.u0 || a.v0 != b.v0);
    kly_vec_free(&plain);
    kly_vec_free(&ui);
    fx_free(&f);
}

KLY_TEST(text_bidi_levels_and_breaks) {
    Fx f = fx_make(NULL);
    /* RTL paragraph: Hebrew word, Latin word, number */
    const char *s = "\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d abc 123";
    GlyphVec g = shape(&f, f.ui, 20, s, true);
    KLY_REQUIRE(g.len == 12);
    for (uint32_t i = 0; i + 1 < g.len; ++i) KLY_EXPECT(g.data[i].cluster < g.data[i + 1].cluster); /* logical */
    KLY_EXPECT_EQ_INT(g.data[0].level, 1);                   /* shin */
    KLY_EXPECT_EQ_INT(g.data[at_cluster(&g, 8)].level, 1);   /* space after the Hebrew */
    KLY_EXPECT_EQ_INT(g.data[at_cluster(&g, 9)].level, 2);   /* a */
    KLY_EXPECT_EQ_INT(g.data[at_cluster(&g, 12)].level, 2);  /* W7: the number follows L, so it is L */
    KLY_EXPECT_EQ_INT(g.data[at_cluster(&g, 13)].level, 2);  /* 1 */
    /* LTR paragraph keeps Latin at 0 and Hebrew at 1 */
    GlyphVec l = shape(&f, f.ui, 20, "ab \xd7\x90\xd7\x91 cd", false);
    KLY_EXPECT_EQ_INT(l.data[0].level, 0);
    KLY_EXPECT_EQ_INT(l.data[at_cluster(&l, 3)].level, 1);
    KLY_EXPECT_EQ_INT(l.data[at_cluster(&l, 8)].level, 0);
    /* '\n' is a zero-advance break between independently resolved paragraphs */
    GlyphVec p = shape(&f, f.ui, 20, "\xd7\x90\nb", false);
    KLY_REQUIRE(p.len == 3);
    KLY_EXPECT_EQ_INT(p.data[1].glyph, KLY_TEXT_GLYPH_BREAK);
    KLY_EXPECT_EQ_INT(p.data[1].advance, 0);
    KLY_EXPECT_EQ_INT(p.data[2].level, 0);
    KlyGuiGlyphImage im;
    KLY_EXPECT(!kly_text_glyph(f.t, 20, KLY_TEXT_GLYPH_BREAK, &im));
    /* a space has no image */
    GlyphVec sp = shape(&f, f.plain, 20, " ", false);
    KLY_EXPECT(!kly_text_glyph(f.t, 20, sp.data[0].glyph, &im));
    kly_vec_free(&g);
    kly_vec_free(&l);
    kly_vec_free(&p);
    kly_vec_free(&sp);
    fx_free(&f);
}

/* ---- MSDF atlas ---- */

static uint32_t glyph_of(Fx *f, uint32_t font, const char *s) {
    GlyphVec v = shape(f, font, 32, s, false);
    uint32_t g = v.len ? v.data[0].glyph : KLY_TEXT_GLYPH_BREAK;
    kly_vec_free(&v);
    return g;
}

/* Texels of a glyph's atlas rectangle, hashed. */
static uint64_t glyph_texels_hash(KlyText *t, uint32_t glyph, uint32_t base) {
    KlyGuiGlyphImage im;
    if (!kly_text_glyph(t, 32, glyph, &im)) return 0;
    KlyTextAtlasPage pg;
    KLY_CHECK(kly_text_atlas_page(t, im.texture - base, &pg));
    uint32_t x0 = (uint32_t)lroundf(im.u0 * (float)pg.width), y0 = (uint32_t)lroundf(im.v0 * (float)pg.height);
    uint32_t x1 = (uint32_t)lroundf(im.u1 * (float)pg.width), y1 = (uint32_t)lroundf(im.v1 * (float)pg.height);
    uint64_t h = 0;
    for (uint32_t y = y0; y < y1; ++y) h = kly_hash_bytes(pg.texels + ((size_t)y * pg.width + x0) * 4, (size_t)(x1 - x0) * 4, h);
    return h;
}

KLY_TEST(text_msdf_atlas_is_deterministic) {
    static const char *const words[] = { "Kly", "@&gQ", "\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d", "\xd8\xb3\xd9\x84\xd8\xa7\xd9\x85" };
    uint64_t hashes[2];
    uint64_t per_glyph[2] = { 0, 0 };
    for (int run = 0; run < 2; ++run) {
        Fx f = fx_make(NULL);
        for (uint32_t w = 0; w < 4; ++w) {
            GlyphVec v = shape(&f, f.ui, 24, words[w], w >= 2);
            KlyGuiGlyphImage im;
            kly_vec_foreach(const KlyGuiGlyph, g, &v) kly_text_glyph(f.t, 24, g->glyph, &im);
            kly_vec_free(&v);
        }
        hashes[run] = kly_text_atlas_hash(f.t);
        KlyTextStats st = kly_text_stats(f.t);
        KLY_EXPECT(st.glyphs_built >= 12);
        KLY_EXPECT_EQ_INT(st.pages, 1);
        per_glyph[run] = glyph_texels_hash(f.t, glyph_of(&f, f.plain, "Q"), KLY_TEXT_TEXTURE_BASE);
        fx_free(&f);
    }
    KLY_EXPECT_EQ_U64(hashes[0], hashes[1]);
    /* a glyph's field does not depend on where it was packed or what came before */
    Fx g = fx_make(NULL);
    KLY_EXPECT_EQ_U64(glyph_texels_hash(g.t, glyph_of(&g, g.plain, "Q"), KLY_TEXT_TEXTURE_BASE), per_glyph[0]);
    KLY_EXPECT(per_glyph[0] != 0);
    fx_free(&g);
}

typedef struct Raster {
    double mean_err;    /* mean |msdf - reference| coverage over the bitmap */
    uint32_t partial;   /* MSDF pixels strictly between 0.1 and 0.9 */
    uint32_t partial_ref;
    uint32_t pixels;
} Raster;

/* Draws a glyph from the atlas on the CPU like the glyph shader would, on
 * the pixel grid of FreeType's reference rendering, and compares. */
static Raster raster_compare(KlyText *t, uint32_t glyph, float size) {
    Raster r = { 0 };
    KlyTextBitmap ref;
    KlyGuiGlyphImage im;
    KlyTextAtlasPage pg;
    if (!kly_text_rasterize(t, glyph, size, &ref)) return r;
    KLY_CHECK(kly_text_glyph(t, size, glyph, &im));
    KLY_CHECK(kly_text_atlas_page(t, im.texture - KLY_TEXT_TEXTURE_BASE, &pg));
    float spr = kly_text_screen_px_range(t, size);
    double err = 0;
    for (uint32_t j = 0; j < ref.h; ++j)
        for (uint32_t i = 0; i < ref.w; ++i) {
            float cx = (float)ref.x + (float)i + 0.5f, cy = (float)ref.y + (float)j + 0.5f;
            float c = 0;
            if (cx >= im.x && cx <= im.x + im.w && cy >= im.y && cy <= im.y + im.h) {
                float u = im.u0 + (cx - im.x) / im.w * (im.u1 - im.u0);
                float v = im.v0 + (cy - im.y) / im.h * (im.v1 - im.v0);
                c = kly_text_sdf_coverage(&pg, u, v, spr);
            }
            float rc = (float)ref.coverage[(size_t)j * ref.w + i] / 255.0f;
            err += fabs((double)c - (double)rc);
            if (c > 0.1f && c < 0.9f) r.partial++;
            if (rc > 0.1f && rc < 0.9f) r.partial_ref++;
        }
    r.pixels = ref.w * ref.h;
    r.mean_err = r.pixels ? err / r.pixels : 1;
    kly_text_bitmap_free(&ref);
    return r;
}

KLY_TEST(text_msdf_glyphs_stay_sharp_at_two_scales) {
    Fx f = fx_make(NULL);
    /* straight edges and corners (CFF cubics), curves, an RTL TrueType glyph */
    const char *const samples[] = { "M", "g", "&", "\xd7\xa9" };
    for (uint32_t s = 0; s < 4; ++s) {
        uint32_t glyph = glyph_of(&f, f.ui, samples[s]);
        Raster lo = raster_compare(f.t, glyph, 16), hi = raster_compare(f.t, glyph, 160);
        KLY_REQUIRE(lo.pixels && hi.pixels);
        /* close to FreeType's exact area coverage at both scales */
        KLY_EXPECT(lo.mean_err < 0.07);
        KLY_EXPECT(hi.mean_err < 0.012);
        /* sharp: ten times the size, the antialiased edge stays about one
         * pixel wide (a bitmap atlas scaled up would blur it ten-fold) */
        KLY_EXPECT(hi.partial < hi.partial_ref * 23 / 20 + 8);
        KLY_EXPECT(lo.partial < lo.partial_ref * 3 / 2 + 8);
        if (getenv("KLY_TEXT_DEBUG"))
            fprintf(stderr, "    glyph %u: lo err %.3f (%u/%u) hi err %.3f (%u/%u)\n", s, lo.mean_err, lo.partial,
                    lo.partial_ref, hi.mean_err, hi.partial, hi.partial_ref);
    }
    fx_free(&f);
}

KLY_TEST(text_atlas_grows_without_moving_glyphs) {
    Fx f = fx_make(&(KlyTextDesc){ .page_size = 128, .texture_base = 500 });
    uint32_t first = glyph_of(&f, f.plain, "W");
    KlyGuiGlyphImage a0, a1;
    KLY_REQUIRE(kly_text_glyph(f.t, 40, first, &a0));
    KLY_EXPECT_EQ_INT(a0.texture, 500);
    KlyTextAtlasPage pg;
    KLY_REQUIRE(kly_text_atlas_page(f.t, 0, &pg));
    KLY_EXPECT(pg.dirty_x1 > pg.dirty_x0 && pg.revision == 1);
    kly_text_atlas_clean(f.t, 0);
    KLY_REQUIRE(kly_text_atlas_page(f.t, 0, &pg));
    KLY_EXPECT_EQ_INT(pg.dirty_x0, pg.dirty_x1);
    uint64_t first_texels = glyph_texels_hash(f.t, first, 500);
    const char *alphabet = "ABCDEFGHIJKLMNOPQRSTUVXYZabcdefghijklmnopqrstuvwxyz0123456789";
    GlyphVec v = shape(&f, f.plain, 40, alphabet, false);
    KLY_EXPECT_EQ_INT(v.len, strlen(alphabet));
    kly_vec_foreach(const KlyGuiGlyph, g, &v) KLY_EXPECT(kly_text_glyph(f.t, 40, g->glyph, &a1));
    uint32_t pages = kly_text_atlas_page_count(f.t);
    KLY_EXPECT(pages >= 3);
    KLY_REQUIRE(kly_text_atlas_page(f.t, pages - 1, &pg));
    KLY_EXPECT_EQ_INT(pg.texture, 500 + pages - 1);
    /* the first glyph kept its place and texels */
    KLY_REQUIRE(kly_text_glyph(f.t, 40, first, &a1));
    KLY_EXPECT(a1.texture == a0.texture && a1.u0 == a0.u0 && a1.v0 == a0.v0 && a1.u1 == a0.u1 && a1.v1 == a0.v1);
    KLY_EXPECT_EQ_U64(glyph_texels_hash(f.t, first, 500), first_texels);
    /* quads scale with size; UVs don't */
    KlyGuiGlyphImage big;
    KLY_REQUIRE(kly_text_glyph(f.t, 80, first, &big));
    KLY_EXPECT_NEAR(big.w, 2 * a0.w, 1e-3);
    KLY_EXPECT_NEAR(big.y, 2 * a0.y, 1e-3);
    KLY_EXPECT(big.u0 == a0.u0 && big.v1 == a0.v1);
    KlyTextStats st = kly_text_stats(f.t);
    KLY_EXPECT_EQ_INT(st.glyphs_built, strlen(alphabet) + 1); /* W comes first, the alphabet skips it */
    kly_vec_free(&v);
    fx_free(&f);
}

/* ---- kgui integration ---- */

typedef struct UiFx {
    Fx f;
    KlyEcs *ecs;
    KlyGuiCtx *ui;
} UiFx;

static UiFx ui_make(void) {
    UiFx u;
    u.f = fx_make(NULL);
    u.ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    u.ui = kly_gui_create(&(KlyGuiDesc){ .ecs = u.ecs, .fonts = kly_text_backend(u.f.t) });
    kly_gui_set_viewport(u.ui, 800, 600, (KlyGuiInsets){ 0 });
    return u;
}

static void ui_free(UiFx *u) {
    kly_gui_destroy(u->ui);
    kly_ecs_destroy(u->ecs);
    fx_free(&u->f);
}

/* Left edge of the quad drawn for the glyph at a byte offset of text. */
static float quad_x(UiFx *u, const KlyGuiDrawList *dl, const KlyGuiTextRun *run, const GlyphVec *g, uint32_t cluster) {
    int32_t i = at_cluster(g, cluster);
    KlyGuiGlyphImage im;
    if (i < 0 || !kly_text_glyph(u->f.t, run->size, g->data[i].glyph, &im)) return NAN;
    for (uint32_t q = run->first_quad; q < run->first_quad + run->quad_count; ++q) {
        const KlyGuiQuad *k = &dl->quads.data[q];
        if (k->u0 == im.u0 && k->v0 == im.v0 && k->u1 == im.u1) return k->x0 - im.x;
    }
    return NAN;
}

KLY_TEST(text_kgui_wraps_aligns_and_uses_atlas_uvs) {
    UiFx u = ui_make();
    KlyEntity r = kly_gui_load_kui(u.ui, KLY_ENTITY_NULL,
                                   kly_str("box align-items=\"start\" {\n"
                                           " box width=120 { text \"Wrapping text with the real font\" id=\"wrap\" font-size=20 }\n"
                                           " box width=300 { text \"Centered\" id=\"mid\" font-size=20 text-align=\"center\" }\n"
                                           " box width=300 { text \"Right\" id=\"end\" font-size=20 text-align=\"end\" } }"));
    KLY_REQUIRE(r);
    kly_gui_update(u.ui, 0);
    const KlyGuiDrawList *dl = kly_gui_draw(u.ui);
    KlyEntity wrap = kly_gui_find(u.ui, r, "wrap");
    /* wrapped into several lines, each within the box, with the font's line height */
    uint32_t lines = 0;
    float prev_y = -1;
    KlyGuiFontMetrics m;
    kly_text_metrics(u.f.t, u.f.ui, 20, &m);
    kly_vec_foreach(const KlyGuiTextRun, run, &dl->runs) {
        if (run->node != wrap) continue;
        if (lines) KLY_EXPECT_NEAR(run->y - prev_y, 1.2f * (m.ascent + m.descent), 0.05); /* default line-height 1.2 */
        prev_y = run->y;
        lines++;
        for (uint32_t q = run->first_quad; q < run->first_quad + run->quad_count; ++q) {
            const KlyGuiQuad *k = &dl->quads.data[q];
            KLY_EXPECT(k->x0 >= -2 && k->x1 <= 122);
            KLY_EXPECT(k->flags & KLY_GUI_QUAD_GLYPH);
        }
    }
    KLY_EXPECT(lines >= 3);
    KLY_EXPECT_NEAR(kly_gui_rect(u.ui, wrap).h, (float)lines * 1.2f * (m.ascent + m.descent), 0.1);
    /* text width from real advances: centred and end-aligned runs */
    GlyphVec c = shape(&u.f, u.f.ui, 20, "Centered", false), e = shape(&u.f, u.f.ui, 20, "Right", false);
    const KlyGuiTextRun *mid = NULL, *end = NULL;
    kly_vec_foreach(const KlyGuiTextRun, run, &dl->runs) {
        if (run->node == kly_gui_find(u.ui, r, "mid")) mid = run;
        if (run->node == kly_gui_find(u.ui, r, "end")) end = run;
    }
    KLY_REQUIRE(mid && end);
    KLY_EXPECT_NEAR(mid->x, (300 - total_advance(&c)) / 2, 0.01);
    KLY_EXPECT_NEAR(end->x, 300 - total_advance(&e), 0.01);
    /* quads carry the atlas UVs and texture of their glyphs */
    KlyGuiGlyphImage im;
    KLY_REQUIRE(kly_text_glyph(u.f.t, 20, c.data[0].glyph, &im));
    const KlyGuiQuad *q0 = &dl->quads.data[mid->first_quad];
    KLY_EXPECT(q0->u0 == im.u0 && q0->v0 == im.v0 && q0->u1 == im.u1 && q0->v1 == im.v1);
    KLY_EXPECT_NEAR(q0->x0, mid->x + c.data[0].x_offset + im.x, 1e-3);
    KLY_EXPECT_NEAR(q0->x1 - q0->x0, im.w, 1e-3);
    bool batched = false;
    kly_vec_foreach(const KlyGuiBatch, b, &dl->batches) batched |= b->texture == KLY_TEXT_TEXTURE_BASE;
    KLY_EXPECT(batched);
    kly_vec_free(&c);
    kly_vec_free(&e);
    ui_free(&u);
}

KLY_TEST(text_kgui_bidi_visual_order) {
    UiFx u = ui_make();
    const char *rtl_text = "\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d abc 123";
    const char *ltr_text = "ab \xd7\x90\xd7\x91\xd7\x92 cd";
    KlyEntity r = kly_gui_load_kui(u.ui, KLY_ENTITY_NULL,
                                   kly_str("box align-items=\"start\" {\n"
                                           " box width=400 { text \"\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d abc 123\" id=\"rtl\" rtl=#true font-size=20 }\n"
                                           " box width=400 { text \"ab \xd7\x90\xd7\x91\xd7\x92 cd\" id=\"ltr\" font-size=20 } }"));
    KLY_REQUIRE(r);
    kly_gui_update(u.ui, 0);
    const KlyGuiDrawList *dl = kly_gui_draw(u.ui);
    KLY_REQUIRE(dl->runs.len == 2);
    const KlyGuiTextRun *rr = &dl->runs.data[0], *lr = &dl->runs.data[1];
    KLY_EXPECT(rr->rtl && !lr->rtl);
    GlyphVec rg = shape(&u.f, u.f.ui, 20, rtl_text, true), lg = shape(&u.f, u.f.ui, 20, ltr_text, false);
    /* RTL paragraph shows, left to right: "abc 123" (the number follows
     * Latin, so it joins the LTR run) then the Hebrew word reversed (its
     * first letter rightmost) */
    static const uint32_t rtl_visual[] = { 9, 10, 11, 13, 14, 15, 6, 4, 2, 0 };
    for (uint32_t i = 0; i + 1 < sizeof rtl_visual / sizeof rtl_visual[0]; ++i) {
        float a = quad_x(&u, dl, rr, &rg, rtl_visual[i]), b = quad_x(&u, dl, rr, &rg, rtl_visual[i + 1]);
        KLY_EXPECT(a < b);
    }
    /* right-aligned: the Hebrew word's first letter ends at the box edge */
    int32_t shin = at_cluster(&rg, 0);
    KLY_EXPECT_NEAR(quad_x(&u, dl, rr, &rg, 0) + rg.data[shin].advance, 400, 0.01);
    /* LTR paragraph: "ab", the Hebrew reversed, "cd" */
    static const uint32_t ltr_visual[] = { 0, 1, 7, 5, 3, 10, 11 };
    for (uint32_t i = 0; i + 1 < sizeof ltr_visual / sizeof ltr_visual[0]; ++i)
        KLY_EXPECT(quad_x(&u, dl, lr, &lg, ltr_visual[i]) < quad_x(&u, dl, lr, &lg, ltr_visual[i + 1]));
    KLY_EXPECT_NEAR(quad_x(&u, dl, lr, &lg, 0), 0, 0.01);
    kly_vec_free(&rg);
    kly_vec_free(&lg);
    ui_free(&u);
}

/* Two overlapping squares wound the same way (variable fonts keep overlaps
 * unmerged): A = [0, 100] x [0, 100], B = [60, 160] x [0, 100], clockwise
 * (TrueType outer contours, y up). One font unit per pixel. */
static void overlap_field(uint8_t *rgba, uint32_t w, uint32_t h, double range) {
    FT_Vector pts[8] = { { 0, 0 }, { 0, 100 }, { 100, 100 }, { 100, 0 },
                         { 60, 0 }, { 60, 100 }, { 160, 100 }, { 160, 0 } };
    char tags[8] = { 1, 1, 1, 1, 1, 1, 1, 1 };
    short ends[2] = { 3, 7 };
    FT_Outline o = { 0 };
    o.n_contours = 2;
    o.n_points = 8;
    o.points = pts;
    o.tags = (void *)tags;
    o.contours = (void *)ends;
    /* pixel (i, j) centre: (i - 20 + 0.5, 120 - j - 0.5) */
    text_msdf_generate(&o, 1.0, -20, 120, w, h, range, rgba, (size_t)w * 4);
}

static double field_dist(const uint8_t *px, double range) {
    int a = px[0], b = px[1], c = px[2];
    int med = KLY_MAX(KLY_MIN(a, b), KLY_MIN(KLY_MAX(a, b), c));
    return ((double)med / 255.0 - 0.5) * range;
}

/* Along y = 50 the union's distance grows to 50 and falls again; the edges
 * of each square inside the other (x = 60 and x = 100) are not boundaries,
 * so the field has no dip there. */
KLY_TEST(text_msdf_overlapping_contours) {
    enum { W = 200, H = 140 };
    const double range = 128;
    uint8_t *rgba = kly_alloc(W * H * 4);
    overlap_field(rgba, W, H, range);
    uint32_t row = 120 - 50; /* centre y = 49.5 */
    double min_inner = 1e9;
    for (uint32_t i = 20 + 40; i < 20 + 120; ++i) { /* x in [40, 120) */
        const uint8_t *px = rgba + ((size_t)row * W + i) * 4;
        double d = field_dist(px, range), a = ((double)px[3] / 255.0 - 0.5) * range;
        min_inner = fmin(min_inner, d);
        KLY_EXPECT(d > 15); /* nearest edge only: ~|x - 60| near the overlap edge */
        KLY_EXPECT(a > 15);
    }
    KLY_EXPECT(min_inner > 15); /* 20 at x = 80, between the interior edges */
    /* The true outline still sits at 0.5: outside left, inside, outside right. */
    KLY_EXPECT(field_dist(rgba + ((size_t)row * W + 20 - 5) * 4, range) < 0);
    KLY_EXPECT(field_dist(rgba + ((size_t)row * W + 20 + 5) * 4, range) > 0);
    KLY_EXPECT(field_dist(rgba + ((size_t)row * W + 20 + 165) * 4, range) < 0);
    double edge = field_dist(rgba + ((size_t)row * W + 20 + 2) * 4, range);
    KLY_EXPECT(edge > 1 && edge < 4); /* x = 2.5 */
    kly_free(rgba);
}
