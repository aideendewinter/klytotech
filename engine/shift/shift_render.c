/* World-shift blend rendering through the renderer's composite pass. */
#include "kly/shift_render.h"

KlyShiftComposite kly_shift_composite_desc(const KlyShiftBlend *b, KlyViewOutputs from, KlyViewOutputs to,
                                           KlyVec2 center_uv, bool simplified) {
    KlyShiftEffect e = KLY_SHIFT_CROSSFADE;
    switch ((KlyFxComposite)b->composite) {
    case KLY_FX_DISSOLVE: e = KLY_SHIFT_DISSOLVE; break;
    case KLY_FX_RADIAL_WIPE: e = KLY_SHIFT_RADIAL_WIPE; break;
    case KLY_FX_HEAT_HAZE: e = KLY_SHIFT_HEAT_HAZE; break;
    default: break; /* crossfade; custom shaders are not supported yet */
    }
    if (simplified) e = KLY_SHIFT_CROSSFADE;
    return (KlyShiftComposite){ from.color, from.depth, to.color, to.depth, b->t, e, center_uv,
                                { b->params[0], b->params[1], b->params[2], b->params[3] } };
}

KlyRgTexture kly_shift_render(KlyRenderGraph *g, KlyRenderer *r, const KlyShiftBlend *b, KlyViewOutputs from,
                              KlyViewOutputs to, KlyVec2 center_uv, bool simplified) {
    KlyShiftComposite c = kly_shift_composite_desc(b, from, to, center_uv, simplified);
    return kly_render_add_shift_composite(g, r, &c);
}
