#line 2 "sg-graph"
// Klytotech shader graph (generated from a .kgraph; do not edit).
import kly_material;

static const uint SG_MODEL = SG_MODEL_UNLIT;
static const bool SG_ALPHA_CLIP = false;
static const bool SG_VERTEX_OFFSET = false;
static const bool SG_OFFSET_WORLD = false;
static const bool SG_NORMAL_WORLD = false;

// parameters (word offsets in the parameter block):
//   glow                     color   @0

// subgraph 1 "pulse"
struct SgSub1Out {
    float value;
};

SgSub1Out sg_sub1_p(SgPixel p, float a_t, float a_rate) {
    SgSub1Out o;
    float n4 = (a_t * a_rate);
    float n7 = sin(n4);
    float n9 = ((n7 - (-1.0)) * 0.5);
    o.value = n9;
    return o;
}

// custom node 20
void sg_custom_20(SgMaterial m, float2 uv, float t, out float bands) {
    bands = 0.0;
#line 1 "sgnode-0-20"
float f = frac(uv.y * 8.0 - t);
bands = smoothstep(0.0, 0.2, f) * (1.0 - smoothstep(0.5, 0.7, f));
}
#line 36 "sg-graph"

float3 sg_vertex_offset(SgVertex v) {
    return float3(0.0);
}

float3 sg_vertex_offset_animated(SgVertex v) {
    return float3(0.0);
}

SgSurface sg_surface(SgPixel p) {
    SgSurface s = sg_surface_default();
    float4 n14 = sg_param4(p.m, 0, float4(0.4, 0.8, 2.5, 1.0));
    SgSub1Out n16 = sg_sub1_p(p, p.m.time, 3.0);
    float n20_bands;
    sg_custom_20(p.m, p.uv, p.m.time, n20_bands);
    float n24 = (n16.value * n20_bands);
    float4 n27 = (n14 * float4(float3(n24), 1.0));
    s.base_color = n27.rgb;
    s.alpha = 1.0;
    s.alpha_cutoff = 0.5;
    return s;
}

#include "material_entries.slang"
