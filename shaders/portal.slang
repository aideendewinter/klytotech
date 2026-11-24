// Portal surfaces: the portal face (or, with the camera at the plane, a thin
// box extruded behind it) is drawn with clip-space positions
// computed on the CPU and samples the portal view's target in screen space.
// A blit copies a portal view into its pooled target, so the image is still
// there next frame for previous-frame reuse.
import bindless;

struct CompositePush {
    uint verts;         // storage buffer of float4 clip positions
    uint first;         // first vertex (float4 index) of this portal
    uint box;           // 0 = quad (6 indices), 1 = open box (30 indices)
    uint texture;       // portal target, 0xffffffff = fallback colour
    uint sampler;
    uint pad0;
    float2 origin;      // pixel origin of the portal rectangle in this target
    float2 uv_scale;    // resolution scale / portal target size
    uint pad1, pad2;
    float4 color;       // fallback colour
};
[[vk::push_constant]] ConstantBuffer<CompositePush> pc;

// Corners 0-3: the rectangle on the plane; 4-7: the same, extruded behind
// the plane (away from the camera). The box is open on the plane side.
static const uint k_quad[6] = { 0, 1, 2, 0, 2, 3 };
static const uint k_box[30] = { 4, 5, 6, 4, 6, 7,
                                0, 1, 5, 0, 5, 4,
                                1, 2, 6, 1, 6, 5,
                                2, 3, 7, 2, 7, 6,
                                3, 0, 4, 3, 4, 7 };

struct VsOut {
    float4 pos : SV_Position;
};

[shader("vertex")]
VsOut vs_composite(uint vid: SV_VulkanVertexID) {
    uint corner = pc.box != 0 ? k_box[vid] : k_quad[vid];
    VsOut o;
    o.pos = asfloat(buf(pc.verts).Load4((pc.first + corner) * 16));
    return o;
}

[shader("fragment")]
float4 fs_composite(VsOut i) : SV_Target {
    if (pc.texture == 0xffffffffu) return pc.color;
    float2 uv = (i.pos.xy - pc.origin) * pc.uv_scale;
    return tex(pc.texture).SampleLevel(smp(pc.sampler), uv, 0);
}

struct BlitPush {
    uint src;
};
[[vk::push_constant]] ConstantBuffer<BlitPush> bp;

[shader("vertex")]
VsOut vs_blit(uint vid: SV_VulkanVertexID) {
    float2 p = float2(float((vid << 1) & 2), float(vid & 2));
    VsOut o;
    o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0);
    return o;
}

[shader("fragment")]
float4 fs_blit(VsOut i) : SV_Target {
    return tex(bp.src).Load(int3(int2(i.pos.xy), 0));
}
