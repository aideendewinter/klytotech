#line 2 "sg-graph"
// Klytotech shader graph (generated from a .kgraph; do not edit).
import kly_material;

static const uint SG_MODEL = SG_MODEL_TOON;
static const bool SG_ALPHA_CLIP = true;
static const bool SG_VERTEX_OFFSET = false;
static const bool SG_OFFSET_WORLD = false;
static const bool SG_NORMAL_WORLD = false;

// parameters (word offsets in the parameter block):
//   ramp                     texture @4
//   tint                     color   @0

float3 sg_vertex_offset(SgVertex v) {
    return float3(0.0);
}

float3 sg_vertex_offset_animated(SgVertex v) {
    return float3(0.0);
}

SgSurface sg_surface(SgPixel p) {
    SgSurface s = sg_surface_default();
    float4 n2 = sg_param4(p.m, 0, float4(0.9, 0.5, 0.3, 1.0));
    s.base_color = n2.rgb;
    float4 n6 = lerp(float4(0.0), float4(1.0), sg_checker(p.uv, float2(8.0)));
    s.alpha = n6.w;
    s.alpha_cutoff = 0.5;
    s.roughness = 0.75;
    s.normal = float3(0.0, 0.0, 1.0);
    s.emissive = float3(0.0);
    s.wrap = 0.4;
    s.toon = 3.0;
    uint n4 = sg_param_tex(p.m, 4);
    s.ramp = n4;
    s.ramp_sampler = 1u;
    return s;
}

#include "material_entries.slang"
