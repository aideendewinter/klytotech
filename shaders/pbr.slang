// FULL path lit pass (opaque and transparent): metallic-roughness PBR with
// normal maps (cooked tangents), sun with cascaded shadows, clustered
// point/spot lights with atlas shadows, hemisphere + sky ambient, emissive.
// Output is linear HDR; the alpha is used by transparent (blended) groups.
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
        float4 t = tex(m.base_tex).Sample(s, i.uv);
        base *= t;
    }
    if ((m.flags & MAT_ALPHA_MASK) != 0 && base.a < m.alpha_cutoff) discard;
    float3 emissive = m.emissive;
    if (m.emissive_tex != 0xffffffffu) emissive *= tex(m.emissive_tex).Sample(s, i.uv).rgb;
    if ((m.flags & MAT_UNLIT) != 0) return float4(base.rgb + emissive, base.a);

    float roughness = m.roughness, metallic = m.metallic;
    if (m.mr_tex != 0xffffffffu) {
        float4 t = tex(m.mr_tex).Sample(s, i.uv);
        roughness *= t.g;
        metallic *= t.b;
    }
    roughness = clamp(roughness, 0.045, 1.0);
    metallic = saturate(metallic);
    float ao = 1.0;
    if (m.occlusion_tex != 0xffffffffu) ao = lerp(1.0, tex(m.occlusion_tex).Sample(s, i.uv).r, m.occlusion_strength);

    float side = front ? 1.0 : -1.0;
    float3 ng = normalize(i.normal) * side;
    float3 n = ng;
    if (m.normal_tex != 0xffffffffu) {
        float3 t = i.tangent - ng * dot(ng, i.tangent);
        float tl = length(t);
        if (tl > 1e-5) {
            t /= tl;
            float3 bt = cross(ng, t) * i.tangent_sign * side;
            float2 xy = (tex(m.normal_tex).Sample(s, i.uv).xy * 2.0 - 1.0) * m.normal_scale;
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

    float4x4 vm = load_mat(pc.view, VIEW_VIEW);
    float view_depth = -mat_point(vm, i.world).z;

    // sun
    float3 color = float3(0, 0, 0);
    float3 l = view.sun_dir.xyz;
    if (dot(ng, l) > 0.0 || dot(n, l) > 0.0) {
        float vis = sun_shadow(pc.view, i.world, ng, view_depth);
        color += shade(surf, l, view.sun_color.rgb * vis);
    }

    // clustered point and spot lights
    uint4 lb = vb.Load4(VIEW_LIGHTS);
    if (lb.y > 0) {
        uint4 dims = vb.Load4(VIEW_CLUSTER_DIMS);
        float4 cz = asfloat(vb.Load4(VIEW_CLUSTER_Z));
        uint2 tile = min(uint2(i.pos.xy) / dims.w, dims.xy - 1);
        uint slice = uint(clamp(log(max(view_depth, cz.x)) * cz.z - cz.w, 0.0, float(dims.z - 1)));
        uint cluster = (slice * dims.y + tile.y) * dims.x + tile.x;
        uint count = min(buf(lb.z).Load(cluster * 4), CLUSTER_MAX_LIGHTS);
        for (uint k = 0; k < count; k++) {
            Light lt = load_light(lb.x, buf(lb.w).Load((cluster * CLUSTER_MAX_LIGHTS + k) * 4));
            float3 d = lt.pos - i.world;
            float dist2 = dot(d, d);
            if (dist2 >= lt.range * lt.range) continue;
            float dist = sqrt(dist2);
            float3 ld = d / max(dist, 1e-4);
            float r = dist / lt.range;
            float window = saturate(1.0 - r * r * r * r);
            float atten = window * window / max(dist2, 0.01);
            if (lt.type == 1) {
                float cd = dot(-ld, lt.dir);
                atten *= saturate((cd - lt.cos_outer) / max(lt.cos_inner - lt.cos_outer, 1e-4));
            }
            if (atten <= 0.0) continue;
            float vis = local_shadow(pc.view, lt, i.world, ng);
            color += shade(surf, ld, lt.color * atten * vis);
        }
    }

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
    return float4(color, base.a);
}
