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
