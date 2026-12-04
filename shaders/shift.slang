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
    float4 from_post, to_post; // each world's post: rgb tint multiplier, a desaturation
    float4 distortion; // x from, y to: ripple amplitude in uv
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

// A world's post (the .kfx `post`, scaled by the blend on the CPU): read
// through a ripple, desaturated, tinted. The same as the kly_shift module's
// colour reads (render_renderer.c).
float2 ripple(float2 uv, float amp) {
    return amp * float2(sin(uv.y * 40.0 + pc.t * 20.0), cos(uv.x * 28.0 + pc.t * 17.0));
}

float4 post(float4 c, float4 p) {
    float l = dot(c.rgb, float3(0.2126, 0.7152, 0.0722));
    return float4(lerp(c.rgb, float3(l, l, l), p.a) * p.rgb, c.a);
}

float4 view(uint t, int2 px, float amp, float4 p) {
    if (amp > 0.0) {
        float2 size = float2(pc.width, pc.height);
        float2 c = float2(px) + 0.5;
        px = clamp(int2(c + ripple(c / size, amp) * size), int2(0, 0), int2(pc.width - 1, pc.height - 1));
    }
    return post(tex(t).Load(int3(px, 0)), p);
}

float4 from_view(int2 px) { return view(pc.from_color, px, pc.distortion.x, pc.from_post); }
float4 to_view(int2 px) { return view(pc.to_color, px, pc.distortion.y, pc.to_post); }

[shader("fragment")]
float4 fs_composite(VsOut i) : SV_Target {
    int2 px = int2(i.pos.xy);
    float4 a = from_view(px);
    float4 b = to_view(px);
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
        return lerp(from_view(q), to_view(q), t);
    }
    return lerp(a, b, t);
}
