// Mesh passes: vertex pulling from the zone's storage buffers, one shared
// vertex shader for the depth pre-pass, shadow maps and the lit passes
// (identical positions, so lit passes test depth with LESS_EQUAL and don't
// write it). fs_main is the BASIC path (Lambert); fs_depth only discards
// (alpha mask, cross-fade dither) for depth and shadow passes. The FULL
// path's lit shader is in pbr.slang.
import bindless;
import render_common;

[[vk::push_constant]] ConstantBuffer<DrawPush> pc;

[shader("vertex")]
MeshVsOut vs_main(uint vid: SV_VulkanVertexID, uint iid: SV_VulkanInstanceID) {
    Vertex v = load_vertex(pc.vertices, vid);
    Instance inst = load_instance(pc.instances, iid);
    ViewData view = load_view(pc.view);
    MeshVsOut o;
    o.world = instance_point(inst, v.pos) + pc.zone_offset;
    o.pos = view_project(view, o.world);
    o.normal = instance_normal(inst, v.normal);
    o.tangent = normalize(instance_dir(inst, v.tangent));
    // A mirroring instance flips the handedness of the tangent frame.
    float det = dot(inst.r0.xyz, cross(inst.r1.xyz, inst.r2.xyz));
    o.tangent_sign = det < 0.0 ? -v.tangent_sign : v.tangent_sign;
    o.uv = v.uv;
    return o;
}

[shader("fragment")]
float4 fs_main(MeshVsOut i, bool front: SV_IsFrontFace) : SV_Target {
    if (dither_discard(pc, i.pos.xy)) discard;
    Material m = load_material(pc.materials, pc.material);
    float4 base = m.base_color;
    if (m.base_tex != 0xffffffffu) base *= tex(m.base_tex).Sample(smp(pc.sampler), i.uv);
    if ((m.flags & MAT_ALPHA_MASK) != 0 && base.a < m.alpha_cutoff) discard;
    ViewData view = load_view(pc.view);
    float3 n = normalize(i.normal) * (front ? 1.0 : -1.0);
    float ndl = max(dot(n, view.sun_dir.xyz), 0.0);
    float3 color = base.rgb * (view.ambient.rgb + view.sun_color.rgb * ndl);
    return float4(color, base.a);
}

// Depth-only passes of alpha-masked or cross-fading draws.
[shader("fragment")]
void fs_depth(MeshVsOut i) {
    if (dither_discard(pc, i.pos.xy)) discard;
    Material m = load_material(pc.materials, pc.material);
    if ((m.flags & MAT_ALPHA_MASK) != 0) {
        float a = m.base_color.a;
        if (m.base_tex != 0xffffffffu) a *= tex(m.base_tex).Sample(smp(pc.sampler), i.uv).a;
        if (a < m.alpha_cutoff) discard;
    }
}
