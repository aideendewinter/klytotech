// Shaders used by tests/test_rhi*.c.
import bindless;

struct FillPush {
    uint src;   // storage buffer: uint values
    uint dst;   // storage buffer: uint results, [0] = atomic counter
    uint count;
    uint mul;
};
[[vk::push_constant]] ConstantBuffer<FillPush> fill;

// dst[1 + i] = src[i] * mul + i; dst[0] counts invocations.
[shader("compute")]
[numthreads(64, 1, 1)]
void cs_fill(uint3 id: SV_DispatchThreadID) {
    if (id.x >= fill.count) return;
    uint v = buf(fill.src).Load<uint>(id.x * 4);
    buf(fill.dst).Store<uint>((1 + id.x) * 4, v * fill.mul + id.x);
    uint old;
    buf(fill.dst).InterlockedAdd(0, 1, old);
}

// Twelve-byte reads (bindless.slang load3) at constant offsets that are
// multiples of 12 (the view constants' eye at 912, the fog's colour at
// 1440) and at one that isn't: dst[3 k .. 3 k + 2] = the words at each.
// Then the view constants' way, Load4 of a 16-byte slot at the same
// offsets and the sky harmonics' 1296: dst[9 + 4 k .. 9 + 4 k + 3].
[shader("compute")]
[numthreads(1, 1, 1)]
void cs_load3(uint3 id: SV_DispatchThreadID) {
    RWByteAddressBuffer s = buf(fill.src), d = buf(fill.dst);
    uint3 a = load3(s, 912), b = load3(s, 1440), c = load3(s, 1136);
    uint3 r[3] = { a, b, c };
    for (uint k = 0; k < 3; k++) {
        d.Store(k * 12, r[k].x);
        d.Store(k * 12 + 4, r[k].y);
        d.Store(k * 12 + 8, r[k].z);
    }
    uint4 q[4] = { s.Load4(912), s.Load4(1440), s.Load4(1136), s.Load4(1296) };
    for (uint k = 0; k < 4; k++) {
        d.Store(36 + k * 16, q[k].x);
        d.Store(36 + k * 16 + 4, q[k].y);
        d.Store(36 + k * 16 + 8, q[k].z);
        d.Store(36 + k * 16 + 12, q[k].w);
    }
}

struct TriPush {
    float4 color;
    uint texture; // bindless texture, or 0xffffffff
    uint sampler;
};
[[vk::push_constant]] ConstantBuffer<TriPush> tri;

struct TriOut {
    float4 pos: SV_Position;
    float2 uv;
};

// One triangle covering the left half of the target (x < 0 in NDC).
[shader("vertex")]
TriOut vs_tri(uint vid: SV_VulkanVertexID) {
    float2 p[3] = { float2(-1, -1), float2(0, -1), float2(-1, 3) };
    TriOut o;
    o.pos = float4(p[vid], 0.5, 1);
    o.uv = p[vid] * 0.5 + 0.5;
    return o;
}

[shader("fragment")]
float4 fs_tri(TriOut i) : SV_Target {
    if (tri.texture != 0xffffffffu) return tex(tri.texture).SampleLevel(smp(tri.sampler), i.uv, 0) * tri.color;
    return tri.color;
}
