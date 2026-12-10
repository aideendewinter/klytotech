/* Klytotech — drawing water: the endless ocean and water volumes.
 *
 * A KlyWaterRenderer adds render graph passes to a FULL view's OPAQUE hook
 * stage (kly/render.h KlyRenderHookContext), after the opaque geometry and
 * the terrain and before fog, the transparent pass and post-processing:
 *
 *   copy        the lit image and the depth so far are copied (the water
 *               reads them: what is under the surface and how far below).
 *   ocean       a camera-centred polar grid (rings growing geometrically
 *               from half a metre apart under the camera to the view's far
 *               distance, then a skirt to the horizon), displaced by the
 *               same Gerstner waves the simulation uses (kly/water.h
 *               kly_ocean_waves, their phases folded with the camera's
 *               position and the time in double on the CPU), faded flat
 *               with distance; per-pixel normals from the waves plus
 *               rendered ripples.
 *   volumes     each a grid over its box's top, at its level, rippled.
 *   shading     depth colour (light absorbed along the view ray through
 *               the water, the deep colour scattered back), refraction of
 *               what is below (screen space), reflection of the sky and of
 *               the scene (a short screen-space march), the sun's glint
 *               with its shadow, foam on crests and where the water is
 *               shallow, haze towards the horizon so the sea meets the sky.
 *               Seen from below, the surface shows the sky inside Snell's
 *               window and the deep colour outside it.
 *   underwater  when the camera is under a surface, the view is fogged
 *               with that water's colour by distance.
 *
 * The water writes depth, so fog and transparent surfaces drawn later sort
 * against it. Coordinates are camera-relative like the renderer's.
 * Presentation only, main thread. Kept apart from kly/water.h, like the
 * terrain's, because the RHI headers can't share a translation unit with
 * the ECS headers. */
#ifndef KLY_WATER_RENDER_H
#define KLY_WATER_RENDER_H

#include "render.h"
#include "render_graph.h"
#include "water_types.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyWaterRenderer KlyWaterRenderer;

KlyWaterRenderer *kly_water_renderer_create(KlyRhi *rhi, KlyFormat color_format, KlyFormat depth_format);
void kly_water_renderer_destroy(KlyWaterRenderer *r);

/* Whether the camera is under the ocean's surface (its waves included) or
 * inside a volume, and that water's look. */
bool kly_water_view_underwater(const KlyWaterView *v, KlyWaterLook *look);

/* The water passes in a FULL view's OPAQUE hook stage (c->stage must be
 * KLY_RENDER_HOOK_OPAQUE with view constants; anything else draws
 * nothing). Nothing is added when there is no water. */
void kly_water_render_add(KlyRenderGraph *g, KlyWaterRenderer *r, const KlyWaterView *v, const KlyRenderHookContext *c,
                          const char *scope);

typedef struct KlyWaterRenderStats {
    uint32_t frames;      /* calls that drew water */
    uint32_t bodies;      /* volumes drawn by the last one */
    bool ocean;           /* the last one drew the ocean */
    bool underwater;      /* the last one fogged the view as under water */
} KlyWaterRenderStats;
KlyWaterRenderStats kly_water_render_stats(const KlyWaterRenderer *r);

KLY_EXTERN_C_END

#endif
