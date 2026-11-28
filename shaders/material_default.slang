// A fixed shader-graph material, compiled at build time so the material
// contract (kly_material.slang, material_entries.slang) is checked by every
// build; tests use it where slangc is unavailable. Parameter block: base
// colour (words 0-3), roughness (4), metallic (5), alpha cutoff (6),
// vertex push along the normal (7); without a block it is white, rough 0.5.
import kly_material;

static const uint SG_MODEL = SG_MODEL_PBR;
static const bool SG_ALPHA_CLIP = true;
static const bool SG_VERTEX_OFFSET = true;
static const bool SG_OFFSET_WORLD = false;
static const bool SG_NORMAL_WORLD = false;

float3 sg_vertex_offset(SgVertex v) {
    return v.normal_os * sg_param1(v.m, 7, 0.0);
}

// nothing animated: on a terrain whose CPU offsets hold this layer, all of it is in the vertices
float3 sg_vertex_offset_animated(SgVertex v) { return float3(0, 0, 0); }

SgSurface sg_surface(SgPixel p) {
    SgSurface s = sg_surface_default();
    float4 c = sg_param4(p.m, 0, float4(1, 1, 1, 1));
    s.base_color = c.rgb;
    s.alpha = c.a;
    s.roughness = sg_param1(p.m, 4, 0.5);
    s.metallic = sg_param1(p.m, 5, 0.0);
    s.alpha_cutoff = sg_param1(p.m, 6, 0.0);
    return s;
}

#include "material_entries.slang"
