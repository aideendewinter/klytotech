// FULL path lit pass (opaque and transparent): metallic-roughness PBR with
// normal maps (cooked tangents), sun with cascaded shadows, clustered
// point/spot lights with atlas shadows (lighting.slang direct_lighting),
// hemisphere + sky ambient darkened by material and screen-space AO, emissive.
// Output is linear HDR; the alpha is used by transparent (blended) groups,
// which also apply the view's volumetric fog in front of them.
import bindless;
import render_common;
import lighting;

[[vk::push_constant]] ConstantBuffer<DrawPush> pc;

[shader("fragment")]
float4 fs_pbr(MeshVsOut i, bool front: SV_IsFrontFace) : SV_Target {
    if (dither_discard(pc, i.pos.xy)) discard;
    Material m = load_material(pc.materials, pc.material);
    SamplerState s = smp(pc.sampler);
    float4 base = m.base_color;
    if (m.base_tex != 0xffffffffu) {
        float4 t = material_sample(pc.textures, m.base_tex, s, i.uv, float4(1, 1, 1, 1));
        base *= t;
    }
    if ((m.flags & MAT_ALPHA_MASK) != 0 && base.a < m.alpha_cutoff) discard;
    float3 emissive = m.emissive;
    if (m.emissive_tex != 0xffffffffu) emissive *= material_sample(pc.textures, m.emissive_tex, s, i.uv, float4(0, 0, 0, 0)).rgb;
    if ((m.flags & MAT_UNLIT) != 0) {
        float3 c = base.rgb + emissive;
        if ((m.flags & MAT_ALPHA_BLEND) != 0) {
            float4x4 uvm = load_mat(pc.view, VIEW_VIEW);
            float4 fog = froxel_fog(pc.view, i.pos.xy, -mat_point(uvm, i.world).z);
            c = fog.rgb + fog.a * c;
        }
        return float4(c, base.a);
    }

    float roughness = m.roughness, metallic = m.metallic;
    if (m.mr_tex != 0xffffffffu) {
        float4 t = material_sample(pc.textures, m.mr_tex, s, i.uv, float4(1, 1, 1, 1));
        roughness *= t.g;
        metallic *= t.b;
    }
    roughness = clamp(roughness, 0.045, 1.0);
    metallic = saturate(metallic);
    float ao = 1.0;
    if (m.occlusion_tex != 0xffffffffu)
        ao = lerp(1.0, material_sample(pc.textures, m.occlusion_tex, s, i.uv, float4(1, 1, 1, 1)).r, m.occlusion_strength);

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

    RWByteAddressBuffer vb = buf(pc.view);
    ViewData view = load_view(pc.view);
    float3 eye = asfloat(vb.Load3(VIEW_EYE));
    Surface surf;
    surf.albedo = base.rgb * (1.0 - metallic);
    surf.f0 = lerp(float3(0.04, 0.04, 0.04), base.rgb, metallic);
    surf.alpha = roughness * roughness;
    surf.n = n;
    surf.v = normalize(eye - i.world);
    surf.wrap = m.wrap;
    surf.toon = m.toon;

    float4x4 vm = load_mat(pc.view, VIEW_VIEW);
    float view_depth = -mat_point(vm, i.world).z;

    float3 color = direct_lighting(pc.view, surf, i.world, ng, i.pos.xy, view_depth);
    float3 l = view.sun_dir.xyz;
    // screen-space AO describes the opaque surface (transparent ones are not in the depth buffer)
    if ((m.flags & MAT_ALPHA_BLEND) == 0) ao *= screen_ao(pc.view, i.pos.xy);

    // ambient: hemisphere irradiance for diffuse, the sky along the
    // reflection for specular
    float4 ground = asfloat(vb.Load4(VIEW_GROUND));
    float4 sky = asfloat(vb.Load4(VIEW_SKY));
    float3 hemi = lerp(ground.rgb, view.ambient.rgb, n.y * 0.5 + 0.5);
    float ndv = max(dot(n, surf.v), 1e-4);
    float3 r = reflect(-surf.v, n);
    float3 env = lerp(hemi, sky_radiance(r, sky.rgb, ground.rgb, l, float3(0, 0, 0)), 1.0 - roughness);
    color += (surf.albedo * hemi + env_brdf(surf.f0, roughness, ndv) * env) * ao;
    color += emissive;
    // Transparent surfaces are drawn over the fogged opaque image, so they
    // take the fog between the eye and themselves here: with alpha
    // blending, (S + T c) a + dst (1 - a) is exactly the fogged result.
    if ((m.flags & MAT_ALPHA_BLEND) != 0) {
        float4 fog = froxel_fog(pc.view, i.pos.xy, view_depth);
        color = fog.rgb + fog.a * color;
    }
    return float4(color, base.a);
}
