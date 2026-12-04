/* Klytotech — rendering a world-shift blend.
 *
 * During a shift the caller renders the source and destination worlds from
 * the same camera (kly_render_add_view twice) and merges them here with
 * the effect's composite at the blend's t (kly_shift_blend). Built-in
 * composites map onto the renderer's shift composite pass; a custom
 * composite draws with the shader registered under its name
 * (kly_renderer_shift_shader; a crossfade until it is). The effect's
 * per-world `post` (desaturate, distortion, tint) applies to each view
 * before the composite, scaled by the blend: the source's by 1 - t, the
 * destination's by t (distortion 1 = a ripple of 5% of the screen). With
 * render.shift.quality = simplified every effect draws as a crossfade
 * without post.
 * Presentation only. Separate from shift.h because ecs.h cannot be mixed
 * with the renderer headers. */
#ifndef KLY_SHIFT_RENDER_H
#define KLY_SHIFT_RENDER_H

#include "render.h"
#include "shift_fx.h"

KLY_EXTERN_C_BEGIN

/* The renderer's composite description for a blend. center_uv is the
 * player's position on screen (radial wipe). */
KlyShiftComposite kly_shift_composite_desc(const KlyShiftBlend *b, KlyViewOutputs from, KlyViewOutputs to,
                                           KlyVec2 center_uv, bool simplified);
/* Adds the composite pass; returns the blended colour. */
KlyRgTexture kly_shift_render(KlyRenderGraph *g, KlyRenderer *r, const KlyShiftBlend *b, KlyViewOutputs from,
                              KlyViewOutputs to, KlyVec2 center_uv, bool simplified);

KLY_EXTERN_C_END

#endif
