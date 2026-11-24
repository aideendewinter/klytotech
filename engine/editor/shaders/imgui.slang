// Dear ImGui draw lists on the RHI. Vertices are pulled from a bindless
// storage buffer of ImDrawVert (pos.xy, uv.xy, col as RGBA8, 20 bytes); the
// index buffer is bound normally, and vertex_offset of each draw selects the
// command's vertices. Colours are drawn as given (UNORM targets).
import bindless;

struct ImguiPush {
    float2 scale;
    float2 translate;
    uint vertices;  // storage buffer of ImDrawVert
    uint texture;   // sampled texture (font atlas, viewport image, ...)
    uint sampler;
    uint pad;
};
[[vk::push_constant]] ConstantBuffer<ImguiPush> pc;

struct VsOut {
    float4 pos : SV_Position;
    float2 uv;
    float4 color;
};

[shader("vertex")]
VsOut vs_imgui(uint vid: SV_VulkanVertexID) {
    RWByteAddressBuffer vb = buf(pc.vertices);
    uint base = vid * 20;
    float2 p = vb.Load<float2>(base);
    float2 uv = vb.Load<float2>(base + 8);
    uint c = vb.Load<uint>(base + 16);
    VsOut o;
    o.pos = float4(p * pc.scale + pc.translate, 0.0, 1.0);
    o.uv = uv;
    o.color = float4(float(c & 0xffu), float((c >> 8) & 0xffu), float((c >> 16) & 0xffu), float(c >> 24)) / 255.0;
    return o;
}

[shader("fragment")]
float4 fs_imgui(VsOut i) : SV_Target {
    return i.color * tex(pc.texture).Sample(smp(pc.sampler), i.uv);
}

// Present: a fullscreen triangle copying the finished editor image (uv
// from the vertex id) into the swapchain image.
struct BlitOut {
    float4 pos : SV_Position;
    float2 uv;
};

[shader("vertex")]
BlitOut vs_blit(uint vid: SV_VulkanVertexID) {
    float2 p = float2(float((vid << 1) & 2), float(vid & 2));
    BlitOut o;
    o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0);
    o.uv = p;
    return o;
}

[shader("fragment")]
float4 fs_blit(BlitOut i) : SV_Target {
    return tex(pc.texture).SampleLevel(smp(pc.sampler), i.uv, 0);
}

// Thumbnails: the same triangle, sampling with mip selection (a large image
// shrunk to a tile), opaque.
[shader("fragment")]
float4 fs_thumb(BlitOut i) : SV_Target {
    float4 c = tex(pc.texture).Sample(smp(pc.sampler), i.uv);
    return float4(c.rgb, 1.0);
}
