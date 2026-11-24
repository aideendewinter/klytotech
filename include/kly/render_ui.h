/* Klytotech — game UI on the GPU.
 *
 * Draws a UI frame (kgui's draw list, converted by the caller into the
 * plain arrays below, so this module needs no UI headers) after
 * post-processing: every quad is an instance pulled from one storage
 * buffer, and consecutive batches that share a clip rectangle are one
 * instanced draw with that rectangle as the scissor, so a typical frame is
 * a handful of draw calls whatever the textures (they are bindless indices
 * per quad).
 *
 * - Solid quads: rounded rectangles with an optional border, coverage from
 *   the signed distance (anti-aliased edges).
 * - Image quads: a bindless sampled texture times the colour.
 * - Glyph quads: MSDF atlas pages (kly/text.h), uploaded by
 *   kly_ui_page_update: a new page whole, afterwards only its dirty
 *   rectangle; coverage = clamp((median(rgb) - 0.5) * px_range + 0.5).
 * - Colours are display values (0xRRGGBBAA) blended over a UNORM target as
 *   they are, matching the runtime's CPU reference rasteriser
 *   (kly_runtime_ui_composite) within rounding.
 *
 * World-space panels: a surface other than 0 renders into a persistent
 * texture (kly_ui_panel_texture, RGBA8 sRGB) that any material can sample
 * by its bindless index, so a panel shows on a mesh surface the way a
 * portal view shows on a portal face. List the panel's graph handle
 * (kly_ui_panel_target) in KlyRenderView.material_textures so the views
 * that sample it are ordered after the panel pass.
 *
 * Presentation only, main thread. */
#ifndef KLY_RENDER_UI_H
#define KLY_RENDER_UI_H

#include "render_graph.h"

KLY_EXTERN_C_BEGIN

enum {
    KLY_UI_SOLID = 1u << 0,      /* rounded rectangle with an optional border */
    KLY_UI_IMAGE = 1u << 1,      /* texture * colour */
    KLY_UI_GLYPH = 1u << 2,      /* MSDF glyph from an atlas page */
    KLY_UI_GLYPH_CELL = 1u << 3, /* glyph without an atlas (built-in font): a cell at 60% coverage */
};

/* KlyUiQuad.texture of a glyph: atlas page `i` (resolved by the renderer). */
#define KLY_UI_PAGE(i) (0x80000000u | (uint32_t)(i))

typedef struct KlyUiQuad {
    float x0, y0, x1, y1;         /* target pixels, origin top-left, y down */
    float u0, v0, u1, v1;
    uint32_t color, border_color; /* 0xRRGGBBAA, display values */
    float radius, border;
    uint32_t flags;               /* KLY_UI_* */
    uint32_t texture;             /* IMAGE: bindless index; GLYPH: KLY_UI_PAGE(page) */
    float px_range;               /* GLYPH: distance range in screen pixels */
    uint32_t pad;
} KlyUiQuad;

typedef struct KlyUiBatch {
    uint32_t surface;     /* 0 = the screen, else a world-space panel */
    float clip[4];        /* x, y, w, h in pixels: pixels whose centre is inside are drawn */
    uint32_t first, count; /* quads */
} KlyUiBatch;

typedef struct KlyUiDraw {
    const KlyUiQuad *quads;
    uint32_t quad_count;
    const KlyUiBatch *batches;
    uint32_t batch_count;
} KlyUiDraw;

typedef struct KlyUiRenderer KlyUiRenderer;

KlyUiRenderer *kly_ui_renderer_create(KlyRhi *rhi);
void kly_ui_renderer_destroy(KlyUiRenderer *u);

/* Atlas page `page` (RGBA8, rows top to bottom, `width` x `height`): the
 * first call creates and uploads the whole page, later calls only the
 * `dirty` rectangle (empty: nothing). Blocking; call before building the
 * frame's graph. */
bool kly_ui_page_update(KlyUiRenderer *u, uint32_t page, uint32_t width, uint32_t height, const uint8_t *texels,
                        KlyRect dirty);

/* Draws the batches of `surface` over `target` (loaded, or cleared to
 * transparent with `clear`). Formats: RGBA8 / BGRA8, UNORM or sRGB. */
void kly_render_add_ui(KlyRenderGraph *g, KlyUiRenderer *u, const KlyUiDraw *d, uint32_t surface, KlyRgTexture target,
                       bool clear);

/* The persistent texture of a world-space panel surface (created or
 * resized here, initially transparent); returns its bindless index. */
uint32_t kly_ui_panel_texture(KlyUiRenderer *u, uint32_t surface, uint32_t width, uint32_t height);
/* The panel's texture imported into `g` (left shader-readable), the
 * target for kly_render_add_ui. Zero when the panel doesn't exist. */
KlyRgTexture kly_ui_panel_target(KlyRenderGraph *g, KlyUiRenderer *u, uint32_t surface);
void kly_ui_panel_release(KlyUiRenderer *u, uint32_t surface);

typedef struct KlyUiStats {
    uint32_t draw_calls;      /* last kly_render_add_ui */
    uint32_t quads;           /* last kly_render_add_ui */
    uint32_t pages;           /* atlas pages resident */
    uint32_t page_uploads;    /* uploads so far (whole pages and dirty rectangles) */
    uint64_t uploaded_texels; /* texels uploaded so far */
} KlyUiStats;
KlyUiStats kly_ui_renderer_stats(const KlyUiRenderer *u);

KLY_EXTERN_C_END

#endif
