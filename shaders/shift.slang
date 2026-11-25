// World-shift composite: blends two views of the same camera (source and
// destination world). Built-in effects; custom .kfx composites get the same
// inputs through the kly_shift module (kly_render_shift_shader_module) and
// use vs_fullscreen below.
import bindless;

struct ShiftPush {
    uint from_color, to_color, from_depth, to_depth;
    uint effect; // KlyShiftEffect
    float t;
    float2 center;
    uint width, height;
    uint sampler, pad1; // linear clamp sampler (custom composites, kly_render_shift_shader_module)
    float4 params; // effect parameters, 0 = default
};
[[vk::push_constant]] ConstantBuffer<ShiftPush> pc;

struct VsOut {
    float4 pos : SV_Position;
};

[shader("vertex")]
VsOut vs_fullscreen(uint vid: SV_VulkanVertexID) {
    float2 p = float2(float((vid << 1) & 2), float(vid & 2));
    VsOut o;
    o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0);
    return o;
}

float hash12(uint2 p) {
    uint h = p.x * 0x8da6b343u ^ p.y * 0xd8163841u;
    h = (h ^ (h >> 15)) * 0x2c1b3c6du;
    h = (h ^ (h >> 12)) * 0x297a2d39u;
    h ^= h >> 15;
    return float(h >> 8) / 16777216.0;
}

[shader("fragment")]
float4 fs_composite(VsOut i) : SV_Target {
    int2 px = int2(i.pos.xy);
    float4 a = tex(pc.from_color).Load(int3(px, 0));
    float4 b = tex(pc.to_color).Load(int3(px, 0));
    float t = saturate(pc.t);
    if (pc.effect == 1) { // dissolve
        return hash12(uint2(px)) < t ? b : a;
    }
    if (pc.effect == 2) { // radial wipe, radius grows to the farthest corner
        float2 uv = (float2(px) + 0.5) / float2(pc.width, pc.height);
        float2 d = max(abs(float2(0, 0) - pc.center), abs(float2(1, 1) - pc.center));
        return distance(uv, pc.center) < t * length(d) ? b : a;
    }
    if (pc.effect == 3) { // heat haze: ripple both views, strongest mid-blend, cross-fade
        float2 size = float2(pc.width, pc.height);
        float2 uv = (float2(px) + 0.5) / size;
        float amp = (pc.params.x > 0.0 ? pc.params.x : 0.02) * sin(t * 3.14159265);
        float freq = pc.params.y > 0.0 ? pc.params.y : 40.0;
        float2 off = float2(sin(uv.y * freq + t * 20.0), cos(uv.x * freq * 0.7 + t * 17.0)) * amp;
        int2 q = clamp(int2((uv + off) * size), int2(0, 0), int2(pc.width - 1, pc.height - 1));
        return lerp(tex(pc.from_color).Load(int3(q, 0)), tex(pc.to_color).Load(int3(q, 0)), t);
    }
    return lerp(a, b, t);
}
