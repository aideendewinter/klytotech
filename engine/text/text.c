/* Text backend: allocator hooks for FreeType / HarfBuzz / SheenBidi, faces,
 * fonts, metrics, the kgui backend table and reference rasterisation. */
#include "text/text_internal.h"

#include <SheenBidi/SBAllocator.h>
#include <stdatomic.h>
#include <stdlib.h>

/* ---- allocators ---- */

/* HarfBuzz allocates through these (hb_*_impl, set when building it). Each
 * block carries a header telling kly_alloc blocks from the process-lifetime
 * ones made while untracked (see text_hb_untracked_begin). */
typedef struct HbHeader {
    size_t size;
    size_t tracked;
} HbHeader;
_Static_assert(sizeof(HbHeader) % 16 == 0, "keep HarfBuzz blocks 16-byte aligned");

static _Thread_local int g_hb_untracked;

void text_hb_untracked_begin(void) { g_hb_untracked++; }
void text_hb_untracked_end(void) { g_hb_untracked--; }

void *kly_hb_malloc(size_t size);
void *kly_hb_calloc(size_t count, size_t size);
void *kly_hb_realloc(void *ptr, size_t size);
void kly_hb_free(void *ptr);

void *kly_hb_malloc(size_t size) {
    HbHeader *h;
    if (g_hb_untracked) {
        h = (HbHeader *)malloc(sizeof(HbHeader) + size);
        if (!h) return NULL;
    } else {
        h = (HbHeader *)kly_alloc(sizeof(HbHeader) + size);
    }
    h->size = size;
    h->tracked = !g_hb_untracked;
    return h + 1;
}

void *kly_hb_calloc(size_t count, size_t size) {
    if (size && count > SIZE_MAX / size) return NULL;
    void *p = kly_hb_malloc(count * size);
    if (p) memset(p, 0, count * size);
    return p;
}

void kly_hb_free(void *ptr) {
    if (!ptr) return;
    HbHeader *h = (HbHeader *)ptr - 1;
    if (h->tracked) kly_free(h);
    else free(h);
}

void *kly_hb_realloc(void *ptr, size_t size) {
    if (!ptr) return kly_hb_malloc(size);
    HbHeader *h = (HbHeader *)ptr - 1;
    if (!size) {
        kly_hb_free(ptr);
        return NULL;
    }
    HbHeader *n = h->tracked ? (HbHeader *)kly_realloc(h, sizeof(HbHeader) + size)
                             : (HbHeader *)realloc(h, sizeof(HbHeader) + size);
    if (!n) return NULL;
    n->size = size;
    return n + 1;
}

static void *ft_alloc(FT_Memory m, long size) {
    KLY_UNUSED(m);
    return kly_alloc((size_t)size);
}
static void ft_free(FT_Memory m, void *block) {
    KLY_UNUSED(m);
    kly_free(block);
}
static void *ft_realloc(FT_Memory m, long cur, long size, void *block) {
    KLY_UNUSED(m);
    KLY_UNUSED(cur);
    return kly_realloc(block, (size_t)size);
}

static void *sb_alloc(SBUInteger size, void *info) {
    KLY_UNUSED(info);
    return kly_alloc(size ? size : 1);
}
static void *sb_realloc(void *ptr, SBUInteger size, void *info) {
    KLY_UNUSED(info);
    return kly_realloc(ptr, size ? size : 1);
}
static void sb_free(void *ptr, void *info) {
    KLY_UNUSED(info);
    kly_free(ptr);
}

/* Once per process: SheenBidi's default allocator, and HarfBuzz's lazily
 * created tables (Unicode functions, OpenType font functions, shaper list)
 * warmed outside the kly_alloc accounting, like kly_intern's table. */
static _Atomic int g_init;

static void process_init(void) {
    int expected = 0;
    if (atomic_compare_exchange_strong(&g_init, &expected, 1)) {
        static const SBAllocatorProtocol proto = { sb_alloc, sb_realloc, sb_free, NULL, NULL, NULL };
        SBAllocatorSetDefault(SBAllocatorCreate(&proto, NULL));
        text_hb_untracked_begin();
        hb_unicode_funcs_get_default();
        hb_font_t *font = hb_font_create(hb_face_get_empty());
        hb_buffer_t *buf = hb_buffer_create();
        hb_buffer_add_utf8(buf, "a", 1, 0, 1);
        hb_buffer_set_direction(buf, HB_DIRECTION_LTR);
        hb_shape(font, buf, NULL, 0);
        hb_buffer_destroy(buf);
        hb_font_destroy(font);
        text_hb_untracked_end();
        atomic_store(&g_init, 2);
    }
    while (atomic_load(&g_init) != 2) {
    }
}

hb_language_t text_language(const char *bcp47) {
    if (!bcp47 || !*bcp47) return HB_LANGUAGE_INVALID;
    /* languages are interned in a process-lifetime list */
    text_hb_untracked_begin();
    hb_language_t l = hb_language_from_string(bcp47, -1);
    text_hb_untracked_end();
    return l;
}

/* ---- backend table ---- */

static uint32_t be_find(void *user, const char *name) {
    uint32_t f = kly_text_font_find(user, name);
    return f == KLY_TEXT_INVALID ? 0 : f;
}
static void be_metrics(void *user, uint32_t font, float size, KlyGuiFontMetrics *out) {
    kly_text_metrics(user, font, size, out);
}
static uint32_t be_shape(void *user, uint32_t font, float size, KlyStr text, bool rtl, KlyGuiGlyph *out, uint32_t cap) {
    return kly_text_shape(user, font, size, text, rtl, out, cap);
}
static bool be_glyph(void *user, uint32_t font, float size, uint32_t glyph, KlyGuiGlyphImage *out) {
    KLY_UNUSED(font); /* the glyph id names its face */
    return kly_text_glyph(user, size, glyph, out);
}

/* ---- lifetime ---- */

KlyText *kly_text_create(const KlyTextDesc *desc) {
    process_init();
    KlyText *t = KLY_NEW(KlyText);
    if (desc) t->d = *desc;
    if (!t->d.texture_base) t->d.texture_base = KLY_TEXT_TEXTURE_BASE;
    if (!t->d.page_size) t->d.page_size = 1024;
    t->d.page_size = KLY_CLAMP(t->d.page_size, 64u, 8192u);
    if (!(t->d.sdf_em > 0)) t->d.sdf_em = 32;
    if (!(t->d.sdf_range > 0)) t->d.sdf_range = 4;
    t->memory = (struct FT_MemoryRec_){ NULL, ft_alloc, ft_free, ft_realloc };
    if (FT_New_Library(&t->memory, &t->ft) != 0) {
        kly_log_error("text: FreeType failed to initialise");
        kly_free(t);
        return NULL;
    }
    FT_Add_Default_Modules(t->ft);
    t->buf = hb_buffer_create();
    t->ufuncs = hb_unicode_funcs_get_default();
    t->backend = (KlyGuiFontBackend){ t, be_find, be_metrics, be_shape, be_glyph };
    return t;
}

void kly_text_destroy(KlyText *t) {
    if (!t) return;
    kly_vec_foreach(TextFont, f, &t->fonts) {
        kly_free(f->name);
        kly_free(f->faces);
        kly_free(f->features);
    }
    kly_vec_free(&t->fonts);
    kly_vec_foreach(TextFace *, fp, &t->faces) {
        TextFace *f = *fp;
        hb_font_destroy(f->hb);
        hb_face_destroy(f->hb_face);
        hb_blob_destroy(f->blob);
        FT_Done_Face(f->ft);
        kly_free(f->family);
        kly_free(f->style);
        kly_free(f->data);
        kly_free(f);
    }
    kly_vec_free(&t->faces);
    text_atlas_free(t);
    kly_vec_free(&t->runs);
    hb_buffer_destroy(t->buf);
    FT_Done_Library(t->ft);
    kly_free(t);
}

const KlyGuiFontBackend *kly_text_backend(KlyText *t) { return &t->backend; }

/* kly_ui_font.c (build_deps.zig, ui_font): Inter Regular. */
extern const unsigned char kly_font_inter_regular[];
extern const size_t kly_font_inter_regular_size;

const void *kly_text_default_font(size_t *size) {
    if (size) *size = kly_font_inter_regular_size;
    return kly_font_inter_regular;
}

uint32_t kly_text_add_default_font(KlyText *t) {
    size_t n = 0;
    const void *data = kly_text_default_font(&n);
    uint32_t face = kly_text_face_add(t, data, n, 0);
    if (face == KLY_TEXT_INVALID) return KLY_TEXT_INVALID;
    return kly_text_font_add(t, "default", &face, 1);
}

KlyTextStats kly_text_stats(const KlyText *t) {
    KlyTextStats s = t->stats;
    s.faces = t->faces.len;
    s.fonts = t->fonts.len;
    s.glyphs = t->glyphs.len;
    s.pages = t->pages.len;
    return s;
}

/* ---- faces ---- */

uint32_t kly_text_face_add(KlyText *t, const void *data, size_t size, uint32_t index) {
    if (!data || !size || t->faces.len >= 0xFFFF) return KLY_TEXT_INVALID;
    TextFace *f = KLY_NEW(TextFace);
    f->data = (uint8_t *)kly_alloc(size);
    memcpy(f->data, data, size);
    f->size = size;
    if (FT_New_Memory_Face(t->ft, f->data, (FT_Long)size, (FT_Long)index, &f->ft) != 0 || !FT_IS_SCALABLE(f->ft)) {
        kly_log_error("text: not a scalable font (face %u)", index);
        if (f->ft) FT_Done_Face(f->ft);
        kly_free(f->data);
        kly_free(f);
        return KLY_TEXT_INVALID;
    }
    f->blob = hb_blob_create((const char *)f->data, (unsigned)size, HB_MEMORY_MODE_READONLY, NULL, NULL);
    f->hb_face = hb_face_create(f->blob, index);
    f->hb = hb_font_create(f->hb_face);
    f->upem = f->ft->units_per_EM ? f->ft->units_per_EM : 1000;
    hb_font_set_scale(f->hb, (int)f->upem, (int)f->upem);
    f->family = kly_strdup(f->ft->family_name ? f->ft->family_name : "");
    f->style = kly_strdup(f->ft->style_name ? f->ft->style_name : "");
    hb_font_extents_t ext;
    if (hb_font_get_h_extents(f->hb, &ext)) {
        f->ascent = (float)ext.ascender / (float)f->upem;
        f->descent = (float)-ext.descender / (float)f->upem;
        f->line_gap = (float)ext.line_gap / (float)f->upem;
    } else {
        f->ascent = (float)f->ft->ascender / (float)f->upem;
        f->descent = (float)-f->ft->descender / (float)f->upem;
        f->line_gap = 0;
    }
    kly_vec_push(&t->faces, f);
    return t->faces.len - 1;
}

bool kly_text_face_info(const KlyText *t, uint32_t face, KlyTextFaceInfo *out) {
    if (face >= t->faces.len) return false;
    const TextFace *f = t->faces.data[face];
    *out = (KlyTextFaceInfo){ f->family, f->style, f->upem, (uint32_t)f->ft->num_glyphs, f->ascent, f->descent,
                              f->line_gap };
    return true;
}

bool kly_text_face_has(const KlyText *t, uint32_t face, uint32_t codepoint) {
    if (face >= t->faces.len) return false;
    hb_codepoint_t g;
    return hb_font_get_nominal_glyph(t->faces.data[face]->hb, codepoint, &g) && g != 0;
}

/* ---- fonts ---- */

uint32_t kly_text_font_add(KlyText *t, const char *name, const uint32_t *faces, uint32_t count) {
    if (!name || !count) return KLY_TEXT_INVALID;
    for (uint32_t i = 0; i < t->fonts.len; ++i)
        if (strcmp(t->fonts.data[i].name, name) == 0) return KLY_TEXT_INVALID;
    for (uint32_t i = 0; i < count; ++i)
        if (faces[i] >= t->faces.len) return KLY_TEXT_INVALID;
    TextFont f = { 0 };
    f.name = kly_strdup(name);
    f.faces = KLY_NEW_ARRAY(uint32_t, count);
    memcpy(f.faces, faces, sizeof(uint32_t) * count);
    f.count = count;
    f.lang = HB_LANGUAGE_INVALID;
    kly_vec_push(&t->fonts, f);
    return t->fonts.len - 1;
}

uint32_t kly_text_font_find(const KlyText *t, const char *name) {
    if (!t->fonts.len) return KLY_TEXT_INVALID;
    if (name && *name)
        for (uint32_t i = 0; i < t->fonts.len; ++i)
            if (strcmp(t->fonts.data[i].name, name) == 0) return i;
    return 0;
}

void kly_text_font_set_language(KlyText *t, uint32_t font, const char *lang) {
    if (font < t->fonts.len) t->fonts.data[font].lang = text_language(lang);
}

bool kly_text_font_set_features(KlyText *t, uint32_t font, const char *features) {
    if (font >= t->fonts.len) return false;
    KlyVec(hb_feature_t) list = { 0 };
    const char *p = features ? features : "";
    while (*p) {
        while (*p == ',' || *p == ' ') p++;
        const char *s = p;
        while (*p && *p != ',' && *p != ' ') p++;
        if (p == s) continue;
        hb_feature_t f;
        if (!hb_feature_from_string(s, (int)(p - s), &f)) {
            kly_log_warn("text: bad OpenType feature \"%.*s\"", (int)(p - s), s);
            kly_vec_free(&list);
            return false;
        }
        kly_vec_push(&list, f);
    }
    TextFont *tf = &t->fonts.data[font];
    kly_free(tf->features);
    tf->features = list.data;
    tf->feature_count = list.len;
    return true;
}

void kly_text_metrics(const KlyText *t, uint32_t font, float size, KlyGuiFontMetrics *out) {
    *out = (KlyGuiFontMetrics){ 0.8f * size, 0.2f * size, 0 };
    if (font >= t->fonts.len) font = 0;
    if (font >= t->fonts.len) return;
    const TextFace *f = t->faces.data[t->fonts.data[font].faces[0]];
    out->ascent = f->ascent * size;
    out->descent = f->descent * size;
    out->line_gap = f->line_gap * size;
}

/* ---- reference rasterisation ---- */

bool kly_text_rasterize(KlyText *t, uint32_t glyph, float size, KlyTextBitmap *out) {
    memset(out, 0, sizeof *out);
    uint32_t face = KLY_TEXT_GLYPH_FACE(glyph);
    if (glyph == KLY_TEXT_GLYPH_BREAK || face >= t->faces.len || !(size > 0)) return false;
    FT_Face ft = t->faces.data[face]->ft;
    if (FT_Set_Char_Size(ft, 0, (FT_F26Dot6)lroundf(size * 64.0f), 72, 72) != 0) return false;
    if (FT_Load_Glyph(ft, KLY_TEXT_GLYPH_INDEX(glyph), FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) != 0) return false;
    if (FT_Render_Glyph(ft->glyph, FT_RENDER_MODE_NORMAL) != 0) return false;
    const FT_Bitmap *bm = &ft->glyph->bitmap;
    out->x = ft->glyph->bitmap_left;
    out->y = -ft->glyph->bitmap_top;
    out->w = bm->width;
    out->h = bm->rows;
    out->coverage = (uint8_t *)kly_calloc((size_t)out->w * out->h + 1, 1);
    for (uint32_t j = 0; j < out->h; ++j)
        memcpy(out->coverage + (size_t)j * out->w, bm->buffer + (ptrdiff_t)j * bm->pitch, out->w);
    return true;
}

void kly_text_bitmap_free(KlyTextBitmap *b) {
    kly_free(b->coverage);
    memset(b, 0, sizeof *b);
}
