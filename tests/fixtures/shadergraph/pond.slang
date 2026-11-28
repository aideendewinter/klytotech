#line 2 "sg-graph"
// Klytotech shader graph (generated from a .kgraph; do not edit).
import kly_material;

static const uint SG_MODEL = SG_MODEL_PBR;
static const bool SG_ALPHA_CLIP = false;
static const bool SG_VERTEX_OFFSET = true;
static const bool SG_OFFSET_WORLD = false;
static const bool SG_NORMAL_WORLD = false;

// parameters (word offsets in the parameter block):
//   deep_color               color   @0
//   shallow_color            color   @4
//   wave_height              float   @8
//   wave_speed               float   @9

float3 sg_vertex_offset(SgVertex v) {
    float n30 = float4(v.pos_os, 1.0).x;
    float n13 = sg_param1(v.m, 9, 0.6);
    float n14 = (v.m.time * n13);
    float n34 = (n30 + n14);
    float n37 = sin(n34);
    float n39 = sg_param1(v.m, 8, 0.03);
    float n40 = (n37 * n39);
    float3 n43_1 = float3(0.0, n40, 0.0);
    return n43_1;
}

float3 sg_vertex_offset_animated(SgVertex v) {
    float n30 = float4(v.pos_os, 1.0).x;
    float n13 = sg_param1(v.m, 9, 0.6);
    float n14 = (v.m.time * n13);
    float n34 = (n30 + n14);
    float n37 = sin(n34);
    float n39 = sg_param1(v.m, 8, 0.03);
    float n40 = (n37 * n39);
    float3 n43_1 = float3(0.0, n40, 0.0);
    return n43_1;
}

SgSurface sg_surface(SgPixel p) {
    SgSurface s = sg_surface_default();
    float4 n2 = sg_param4(p.m, 0, float4(0.02, 0.12, 0.16, 1.0));
    float4 n3 = sg_param4(p.m, 4, float4(0.1, 0.45, 0.5, 1.0));
    float n4 = sg_fresnel(p.normal_ws, p.view_dir, 3.0);
    float4 n5 = lerp(n2, n3, float4(float3(n4), 1.0));
    s.base_color = n5.rgb;
    s.alpha = 1.0;
    s.alpha_cutoff = 0.5;
    s.metallic = 0.0;
    s.roughness = 0.08;
    float n13 = sg_param1(p.m, 9, 0.6);
    float n14 = (p.m.time * n13);
    float2 n18 = (p.uv + float2(n14));
    float n21 = sg_gradient_noise(n18 * 6.0);
    float n23 = ((n21 * 0.5) + (-0.25));
    float3 n25_1 = float3(n23, n23, 1.0);
    s.normal = n25_1;
    s.emissive = float3(0.0);
    s.occlusion = 1.0;
    return s;
}

#include "material_entries.slang"
