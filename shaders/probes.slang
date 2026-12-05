// Light probe and reflection probe captures (render_probes.c): six small
// views rendered from the probe's position (linear HDR, depth, their view
// constants) projected to what the lit passes read (lighting.slang
// probe_irradiance, probe_reflection).
import bindless;
import render_common;

struct ProbePush {
    uint color[6];  // the faces' linear HDR images
    uint depth[6];  // their depth (grid probes)
    uint views[6];  // their view constants (VIEW_INV_UNJIT_VP, VIEW_UNJIT_VP)
    uint out;       // grid probes: the grid's buffer
    uint probe;     // grid probes: the probe's index
    uint face;      // face size in pixels
    uint flags;
    float near_limit; // grid probes: a view ending closer than this is blocked
    float pad0, pad1, pad2;
};
[[vk::push_constant]] ConstantBuffer<ProbePush> pc;

// ---- grid probes: second-order harmonics ----
// Each face pixel's direction and solid angle; the bounce (anything drawn:
// lit surfaces) and the sky's visibility (pixels that show the sky)
// projected on the basis the sky's ambient uses (render_sky.c, lighting.slang
// sky_ambient): cosine-convolved and expressed as what a white Lambertian
// surface reflects, so a probe in the open sees visibility 1 everywhere and
// sky_ambient times the visibility is the sky's share. Stored per probe as
// 9 float4 (bounce rgb, visibility) and float4 (valid, ...).

static const uint THREADS = 64;
groupshared float4 g_acc[THREADS][9];
groupshared float g_near[THREADS];

void basis(float3 d, out float b[9]) {
    float x = d.x, y = d.y, z = d.z;
    b[0] = 0.282095;
    b[1] = 0.488603 * y;
    b[2] = 0.488603 * z;
    b[3] = 0.488603 * x;
    b[4] = 1.092548 * x * y;
    b[5] = 1.092548 * y * z;
    b[6] = 0.315392 * (3.0 * z * z - 1.0);
    b[7] = 1.092548 * x * z;
    b[8] = 0.546274 * (x * x - y * y);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_project(uint3 id: SV_DispatchThreadID, uint gi: SV_GroupIndex) {
    float4 acc[9];
    for (uint k = 0; k < 9; k++) acc[k] = float4(0, 0, 0, 0);
    float blocked = 0.0;
    uint n = pc.face;
    uint total = 6 * n * n;
    for (uint t = gi; t < total; t += THREADS) {
        uint f = t / (n * n), r = t % (n * n);
        uint2 px = uint2(r % n, r / n);
        float2 ndc = (float2(px) + 0.5) / float(n) * 2.0 - 1.0;
        float4 w = mat_point(load_mat(pc.views[f], VIEW_INV_UNJIT_VP), float3(ndc, 1.0));
        float3 dir = normalize(w.xyz / w.w);
        // a 90 degree face: solid angle (2 / n)^2 / (1 + u^2 + v^2)^(3/2)
        float q = 1.0 + dot(ndc, ndc);
        float dw = (4.0 / float(n * n)) / (q * sqrt(q));
        float d = tex(pc.depth[f]).Load(int3(int2(px), 0)).r;
        float3 c = max(tex(pc.color[f]).Load(int3(int2(px), 0)).rgb, 0.0);
        bool sky = d >= 1.0;
        if (!sky) {
            float4 p = mat_point(load_mat(pc.views[f], VIEW_INV_UNJIT_VP), float3(ndc, d));
            if (length(p.xyz / p.w) < pc.near_limit) blocked += dw;
        }
        float b[9];
        basis(dir, b);
        for (uint k = 0; k < 9; k++) acc[k] += float4(sky ? float3(0, 0, 0) : c, sky ? 1.0 : 0.0) * (b[k] * dw);
    }
    for (uint k = 0; k < 9; k++) g_acc[gi][k] = acc[k];
    g_near[gi] = blocked;
    GroupMemoryBarrierWithGroupSync();
    for (uint s = THREADS / 2; s > 0; s >>= 1) {
        if (gi < s) {
            for (uint k = 0; k < 9; k++) g_acc[gi][k] += g_acc[gi + s][k];
            g_near[gi] += g_near[gi + s];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (gi != 0) return;
    // band convolution / pi times each basis function's constant
    static const float band[9] = { 1.0, 2.0 / 3.0, 2.0 / 3.0, 2.0 / 3.0, 0.25, 0.25, 0.25, 0.25, 0.25 };
    static const float cst[9] = { 0.282095, 0.488603, 0.488603, 0.488603, 1.092548, 1.092548, 0.315392, 1.092548, 0.546274 };
    RWByteAddressBuffer o = buf(pc.out);
    uint at = pc.probe * 160;
    for (uint k = 0; k < 9; k++) o.Store4(at + k * 16, asuint(g_acc[0][k] * (band[k] * cst[k])));
    // inside a wall or a solid prop: more than half of what it sees is right next to it
    float valid = g_near[0] > 0.5 * 4.0 * 3.14159265 ? 0.0 : 1.0;
    o.Store4(at + 144, asuint(float4(valid, 0, 0, 0)));
}

// ---- reflection probes: octahedral maps ----

[shader("vertex")]
FullscreenOut vs_fullscreen(uint vid: SV_VulkanVertexID) { return fullscreen_vertex(vid, 0.0); }

// The direction of an octahedral map's texel (uv 0..1), lighting.slang's
// probe_octa_uv inverted.
float3 octa_dir(float2 uv) {
    float2 e = uv * 2.0 - 1.0;
    float3 v = float3(e.x, 1.0 - abs(e.x) - abs(e.y), e.y);
    if (v.y < 0.0) {
        float2 s = float2(v.x >= 0.0 ? 1.0 : -1.0, v.z >= 0.0 ? 1.0 : -1.0);
        v.xz = (1.0 - abs(v.zx)) * s;
    }
    return normalize(v);
}

[shader("fragment")]
float4 fs_octa(FullscreenOut i) : SV_Target {
    float3 dir = octa_dir(i.uv);
    for (uint f = 0; f < 6; f++) {
        float4 c = mat_point(load_mat(pc.views[f], VIEW_UNJIT_VP), dir);
        if (c.w <= 1e-5) continue;
        float2 ndc = c.xy / c.w;
        if (any(abs(ndc) > 1.0)) continue;
        int2 px = clamp(int2((ndc * 0.5 + 0.5) * float(pc.face)), int2(0, 0), int2(int(pc.face) - 1, int(pc.face) - 1));
        return float4(max(tex(pc.color[f]).Load(int3(px, 0)).rgb, 0.0), 1.0);
    }
    return float4(0, 0, 0, 1);
}

// Halves a level with a 4x4 tent (two bilinear taps per axis).
[shader("fragment")]
float4 fs_blur(FullscreenOut i) : SV_Target {
    Texture2D t = tex(pc.color[0]);
    uint2 size;
    t.GetDimensions(size.x, size.y);
    float2 d = 1.0 / float2(size);
    int2 base = int2(i.pos.xy) * 2;
    float3 c = float3(0, 0, 0);
    float wsum = 0.0;
    for (int y = -1; y <= 2; y++) {
        for (int x = -1; x <= 2; x++) {
            float w = (x == -1 || x == 2 ? 1.0 : 3.0) * (y == -1 || y == 2 ? 1.0 : 3.0);
            int2 q = clamp(base + int2(x, y), int2(0, 0), int2(size) - 1);
            c += t.Load(int3(q, 0)).rgb * w;
            wsum += w;
        }
    }
    return float4(c / wsum, 1.0);
}
