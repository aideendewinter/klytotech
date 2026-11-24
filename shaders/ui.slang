// Game UI quads (engine/render/render_ui.c): one instance per quad, pulled
// from a storage buffer (KlyUiQuad, 64 bytes). Solid quads are rounded
// rectangles with an optional border, image quads sample a bindless
// texture, glyph quads an MSDF atlas page. Colours are display values
// blended straight into a UNORM target (an sRGB target gets them decoded),
// exactly what the CPU reference in the runtime computes.
import bindless;
import render_common;

struct UiPush {
    uint quads;
    uint sampler;   // linear clamp
    uint flags;     // 1 = sRGB target
    uint pad;
    float2 inv_size; // 1 / target size
};
[[vk::push_constant]] ConstantBuffer<UiPush> pc;

static const uint UI_SOLID = 1;
static const uint UI_IMAGE = 2;
static const uint UI_GLYPH = 4;
static const uint UI_GLYPH_CELL = 8;

struct VsOut {
    float4 pos : SV_Position;
    nointerpolation uint quad;
};

[shader("vertex")]
VsOut vs_ui(uint vid: SV_VulkanVertexID, uint iid: SV_VulkanInstanceID) {
    float4 r = asfloat(buf(pc.quads).Load4(iid * 64));
    // two triangles: (0,0) (1,0) (0,1), (0,1) (1,0) (1,1)
    static const float2 corners[6] = { float2(0, 0), float2(1, 0), float2(0, 1), float2(0, 1), float2(1, 0), float2(1, 1) };
    float2 c = corners[vid % 6];
    float2 p = lerp(r.xy, r.zw, c);
    VsOut o;
    o.pos = float4(p * pc.inv_size * 2.0 - 1.0, 0.0, 1.0);
    o.quad = iid;
    return o;
}

float4 unpack_rgba(uint c) {
    return float4(float(c >> 24), float((c >> 16) & 0xff), float((c >> 8) & 0xff), float(c & 0xff)) / 255.0;
}

// Signed distance to a rounded rectangle (negative inside).
float round_rect_sd(float2 p, float2 center, float2 half_size, float r) {
    float2 q = abs(p - center) - (half_size - r);
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

float median3(float a, float b, float c) { return max(min(a, b), min(max(a, b), c)); }

[shader("fragment")]
float4 fs_ui(VsOut i) : SV_Target {
    RWByteAddressBuffer b = buf(pc.quads);
    uint at = i.quad * 64;
    float4 rect = asfloat(b.Load4(at));
    float4 uvs = asfloat(b.Load4(at + 16));
    uint4 m = b.Load4(at + 32); // color, border colour, radius, border
    uint4 n = b.Load4(at + 48); // flags, texture, px range, pad
    float2 p = i.pos.xy;
    float2 size = rect.zw - rect.xy;
    float4 color = unpack_rgba(m.x);
    float cover = 1.0;
    if ((n.x & UI_GLYPH_CELL) != 0) {
        cover = 0.6; // no atlas (the built-in font): a solid cell
    } else if ((n.x & UI_GLYPH) != 0) {
        float2 uv = lerp(uvs.xy, uvs.zw, (p - rect.xy) / size);
        float3 s = tex(n.y).SampleLevel(smp(pc.sampler), uv, 0).rgb;
        cover = saturate((median3(s.r, s.g, s.b) - 0.5) * asfloat(n.z) + 0.5);
    } else if ((n.x & UI_IMAGE) != 0) {
        float2 uv = lerp(uvs.xy, uvs.zw, (p - rect.xy) / size);
        color *= tex(n.y).SampleLevel(smp(pc.sampler), uv, 0);
    } else {
        float2 hs = size * 0.5;
        float r = min(asfloat(m.z), min(hs.x, hs.y));
        float d = round_rect_sd(p, rect.xy + hs, hs, r);
        cover = saturate(0.5 - d);
        float border = asfloat(m.w);
        if (border > 0.0 && d > -border) color = unpack_rgba(m.y);
    }
    float a = color.a * cover;
    if (a <= 0.0) discard;
    float3 rgb = (pc.flags & 1u) != 0 ? srgb_decode(color.rgb) : color.rgb;
    return float4(rgb, a);
}
