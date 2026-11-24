// World-shift composite: blends two views of the same camera (source and
// destination world). Built-in effects; authored .kfx composite shaders will
// receive the same inputs (both colours and depths, t).
import bindless;

struct ShiftPush {
    uint from_color, to_color, from_depth, to_depth;
    uint effect; // KlyShiftEffect
    float t;
    float2 center;
    uint width, height;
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
    return lerp(a, b, t);
}
