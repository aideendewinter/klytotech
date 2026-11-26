// FULL path lit pass (opaque and transparent): metallic-roughness PBR with
// normal maps (cooked tangents), sun with cascaded shadows, clustered
// point/spot lights with atlas shadows (lighting.slang direct_lighting),
// hemisphere + sky ambient darkened by material and screen-space AO, emissive.
// Output is linear HDR; the alpha is used by transparent (blended) groups,
// which also apply the view's volumetric fog in front of them. The shading
// itself is lighting.slang's lit_color, shared with shader-graph materials.
import bindless;
import render_common;
import lighting;

[[vk::push_constant]] ConstantBuffer<DrawPush> pc;

[shader("fragment")]
float4 fs_pbr(MeshVsOut i, bool front: SV_IsFrontFace) : SV_Target {
    if (dither_discard(pc, i.pos.xy)) discard;
    Material m = load_material(pc.materials, pc.material);
    SamplerState s = smp(pc.sampler);
    float4 base = m.base_color * i.color;
    if (m.base_tex != 0xffffffffu) {
        float4 t = material_sample(pc.textures, m.base_tex, s, i.uv, float4(1, 1, 1, 1));
        base *= t;
    }
    if (alpha_rejected(m.flags, base.a, m.alpha_cutoff, pc.view, i.pos.xy, pc.frame)) discard;
    LitSurface ls = lit_surface_default();
    ls.base = base.rgb;
    ls.emissive = m.emissive;
    if (m.emissive_tex != 0xffffffffu) ls.emissive *= material_sample(pc.textures, m.emissive_tex, s, i.uv, float4(0, 0, 0, 0)).rgb;
    ls.blend = (m.flags & MAT_ALPHA_BLEND) != 0;
    ls.unlit = (m.flags & MAT_UNLIT) != 0;
    if (ls.unlit) return float4(lit_color(pc.view, ls, i.world, i.pos.xy), base.a);

    float roughness = m.roughness, metallic = m.metallic;
    if (m.mr_tex != 0xffffffffu) {
        float4 t = material_sample(pc.textures, m.mr_tex, s, i.uv, float4(1, 1, 1, 1));
        roughness *= t.g;
        metallic *= t.b;
    }
    ls.roughness = roughness;
    ls.metallic = metallic;
    if (m.occlusion_tex != 0xffffffffu)
        ls.occlusion = lerp(1.0, material_sample(pc.textures, m.occlusion_tex, s, i.uv, float4(1, 1, 1, 1)).r, m.occlusion_strength);

    float side = front ? 1.0 : -1.0;
    float3 ng = normalize(i.normal) * side;
    float3 n = ng;
    if (m.normal_tex != 0xffffffffu) {
        float3 t = i.tangent - ng * dot(ng, i.tangent);
        float tl = length(t);
        if (tl > 1e-5) {
            t /= tl;
            float3 bt = cross(ng, t) * i.tangent_sign * side;
            float2 xy = (material_sample(pc.textures, m.normal_tex, s, i.uv, float4(0.5, 0.5, 1, 1)).xy * 2.0 - 1.0) * m.normal_scale;
            float z = sqrt(saturate(1.0 - dot(xy, xy)));
            n = normalize(t * xy.x + bt * xy.y + ng * z);
        }
    }
    ls.n = n;
    ls.ng = ng;
    ls.wrap = m.wrap;
    ls.toon = m.toon;
    return float4(lit_color(pc.view, ls, i.world, i.pos.xy), base.a);
}
