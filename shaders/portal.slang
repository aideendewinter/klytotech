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
    uint depth;         // fs_velocity: the portal view's depth (R32F copy)
    float2 origin;      // pixel origin of the portal rectangle in this target
    float2 uv_scale;    // resolution scale / portal target size
    float2 screen;      // fs_velocity: the target's size in pixels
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

// The motion seen through a portal (temporal upscaling): the portal view's
// depth under this pixel, through the matrix after the surface's corners
// (its NDC and depth to the main camera's last-frame clip space), against
// this pixel's NDC; previous - current, as the views' motion vectors.
[shader("fragment")]
float4 fs_velocity(VsOut i) : SV_Target {
    float2 tpx = (i.pos.xy - pc.origin) * pc.uv_scale; // uv in the target
    uint2 size;
    tex(pc.depth).GetDimensions(size.x, size.y);
    float2 vpx = tpx * float2(size);                  // pixel position in the portal view
    float d = tex(pc.depth).Load(int3(clamp(int2(vpx), int2(0, 0), int2(size) - 1), 0)).r;
    RWByteAddressBuffer b = buf(pc.verts);
    uint m = (pc.first + 8) * 16;
    float4x4 cols = float4x4(asfloat(b.Load4(m)), asfloat(b.Load4(m + 16)), asfloat(b.Load4(m + 32)), asfloat(b.Load4(m + 48)));
    float2 ndc_view = vpx / float2(size) * 2.0 - 1.0;
    float4 p = float4(ndc_view, d, 1.0);
    float4 prev = cols[0] * p.x + cols[1] * p.y + cols[2] * p.z + cols[3];
    float2 ndc = i.pos.xy / pc.screen * 2.0 - 1.0;
    if (prev.w <= 1e-6) return float4(0, 0, 0, 0);
    return float4(prev.xy / prev.w - ndc, 0, 0);
}

struct BlitPush {
    uint src;
    uint depth;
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

// Linear portal views with motion: the image and its depth (R32F).
struct BlitOut {
    float4 color : SV_Target0;
    float4 depth : SV_Target1;
};

[shader("fragment")]
BlitOut fs_blit_depth(VsOut i) {
    BlitOut o;
    o.color = tex(bp.src).Load(int3(int2(i.pos.xy), 0));
    o.depth = float4(tex(bp.depth).Load(int3(int2(i.pos.xy), 0)).r, 0, 0, 0);
    return o;
}
