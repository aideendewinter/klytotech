/* World-shift blend rendering through the renderer's composite pass. */
#include "kly/shift_render.h"

/* Distortion 1 ripples by 5% of the screen. */
#define SHIFT_DISTORTION_UV 0.05f

static KlyShiftPost shift_post(const KlyFxPost *p, float w) {
    if (!p) return (KlyShiftPost){ 0, 0, { 1, 1, 1 } };
    KlyVec3 tint = p->tint;
    return (KlyShiftPost){ KLY_CLAMP(p->desaturate, 0.0f, 1.0f) * w, KLY_MAX(p->distortion, 0.0f) * SHIFT_DISTORTION_UV * w,
                           kly_v3(1 + (tint.x - 1) * w, 1 + (tint.y - 1) * w, 1 + (tint.z - 1) * w) };
}

KlyShiftComposite kly_shift_composite_desc(const KlyShiftBlend *b, KlyViewOutputs from, KlyViewOutputs to,
                                           KlyVec2 center_uv, bool simplified) {
    KlyShiftEffect e = KLY_SHIFT_CROSSFADE;
    switch ((KlyFxComposite)b->composite) {
    case KLY_FX_DISSOLVE: e = KLY_SHIFT_DISSOLVE; break;
    case KLY_FX_RADIAL_WIPE: e = KLY_SHIFT_RADIAL_WIPE; break;
    case KLY_FX_HEAT_HAZE: e = KLY_SHIFT_HEAT_HAZE; break;
    default: break; /* crossfade (custom: below) */
    }
    if (simplified) e = KLY_SHIFT_CROSSFADE;
    /* a custom composite draws through its own shader, unless simplified */
    const char *custom = !simplified && b->composite == KLY_FX_CUSTOM && b->shader && b->shader[0] ? b->shader : NULL;
    KlyShiftComposite c = { from.color, from.depth, to.color, to.depth, b->t, e, center_uv,
                            { b->params[0], b->params[1], b->params[2], b->params[3] }, custom };
    c.to_velocity = to.velocity;
    c.view_constants = to.view_constants;
    /* each world's post, scaled by the blend: the source's by 1 - t, the
     * destination's by t (simplified: none) */
    if (!simplified && (b->from_post || b->to_post)) {
        float t = KLY_CLAMP(b->t, 0.0f, 1.0f);
        c.post = true;
        c.from_post = shift_post(b->from_post, 1.0f - t);
        c.to_post = shift_post(b->to_post, t);
    }
    return c;
}

KlyRgTexture kly_shift_render(KlyRenderGraph *g, KlyRenderer *r, const KlyShiftBlend *b, KlyViewOutputs from,
                              KlyViewOutputs to, KlyVec2 center_uv, bool simplified) {
    KlyShiftComposite c = kly_shift_composite_desc(b, from, to, center_uv, simplified);
    return kly_render_add_shift_composite(g, r, &c);
}
