// Forward path: vertex pulling from the zone's storage buffers, one shared
// vertex shader for the depth pre-pass and the lit pass (identical
// positions, so the lit pass can test depth with LESS_EQUAL and not write).
import bindless;
import render_common;

struct DrawPush {
    uint view;
    uint vertices;
    uint instances;
    uint materials;
    uint material;
    uint sampler;
    uint pad0, pad1;
    float3 zone_offset;
    uint pad2;
};
[[vk::push_constant]] ConstantBuffer<DrawPush> pc;

struct VsOut {
    float4 pos : SV_Position;
    float3 normal;
    float2 uv;
};

[shader("vertex")]
VsOut vs_main(uint vid: SV_VulkanVertexID, uint iid: SV_VulkanInstanceID) {
    Vertex v = load_vertex(pc.vertices, vid);
    Instance inst = load_instance(pc.instances, iid);
    ViewData view = load_view(pc.view);
    VsOut o;
    o.pos = view_project(view, instance_point(inst, v.pos) + pc.zone_offset);
    o.normal = instance_normal(inst, v.normal);
    o.uv = v.uv;
    return o;
}

// KlyMaterialDesc on the GPU (RenderGpuMaterial): 32 bytes.
[shader("fragment")]
float4 fs_main(VsOut i, bool front: SV_IsFrontFace) : SV_Target {
    RWByteAddressBuffer m = buf(pc.materials);
    float4 base = asfloat(m.Load4(pc.material * 32));
    uint texture = m.Load(pc.material * 32 + 24);
    if (texture != 0xffffffffu) base *= tex(texture).Sample(smp(pc.sampler), i.uv);
    ViewData view = load_view(pc.view);
    float3 n = normalize(i.normal) * (front ? 1.0 : -1.0);
    float ndl = max(dot(n, view.sun_dir.xyz), 0.0);
    float3 color = base.rgb * (view.ambient.rgb + view.sun_color.rgb * ndl);
    return float4(color, base.a);
}
