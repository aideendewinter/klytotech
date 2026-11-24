// Spatial upscaling after tonemapping (render.aa.upscaler = fsr), in the
// manner of FSR 1: an edge-adaptive resampling pass (fs_easu) that
// reconstructs the image at the output resolution, then a contrast-adaptive
// sharpening pass (fs_rcas) at the output resolution. Both read display
// values (post tonemapping), so edge detection works on perceived contrast.
// fs_bilinear is the plain fallback.
//
// Push layout: post.slang's PostPush (src, sampler, src_texel = 1 / input
// size, dst_texel = 1 / output size; p0 = RCAS sharpness in stops).
import bindless;
import render_common;

struct PostPush {
    uint src;
    uint aux;
    uint aux2;
    uint sampler;
    uint view;
    uint flags;
    float p0, p1;
    float2 src_texel;
    float2 dst_texel;
    float p2, p3;
    uint frame;
    uint aux3;       // TAA, motion blur: velocity texture (NONE = camera motion only)
};
[[vk::push_constant]] ConstantBuffer<PostPush> pc;

float luma(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }

float3 texel(int2 p, int2 size) { return tex(pc.src).Load(int3(clamp(p, int2(0, 0), size - 1), 0)).rgb; }

// Lanczos-2 window: sinc(x) sinc(x / 2) for |x| < 2.
float lanczos2(float x) {
    x = abs(x);
    if (x < 1e-4) return 1.0;
    if (x >= 2.0) return 0.0;
    float px = 3.14159265 * x;
    return 2.0 * sin(px) * sin(px * 0.5) / (px * px);
}

// ---- edge-adaptive upsampling -------------------------------------------------
// For each output pixel: the 4x4 input texels around it. The luma gradient
// of the central 2x2 (central differences, bilinearly weighted by the
// sub-texel position) gives the local edge direction and strength. Every tap
// is weighted by a Lanczos-2 kernel in a frame rotated to that edge, where
// the kernel is stretched along the edge (smoothing the staircase) and kept
// tight across it (keeping the edge sharp). Stronger edges stretch more;
// flat areas get a round kernel. The result is clamped to the range of the
// four nearest texels, so the negative lobes cannot ring.

[shader("fragment")]
float4 fs_easu(FullscreenOut i) : SV_Target {
    int2 size = int2(round(1.0 / pc.src_texel));
    float2 pp = i.uv / pc.src_texel - 0.5; // input pixel space, texel centres on integers
    float2 fp = floor(pp);
    float2 f = pp - fp;
    int2 base = int2(fp);
    float3 c[4][4];
    float l[4][4];
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            c[y][x] = texel(base + int2(x - 1, y - 1), size);
            l[y][x] = luma(c[y][x]);
        }
    }
    // gradient at the four centre texels (x, y in 1..2)
    float2 g = float2(0, 0);
    float wsum_g = 0.0;
    for (int y = 1; y <= 2; y++) {
        for (int x = 1; x <= 2; x++) {
            float wx = x == 1 ? 1.0 - f.x : f.x, wy = y == 1 ? 1.0 - f.y : f.y;
            float w = wx * wy;
            float2 d = float2(l[y][x + 1] - l[y][x - 1], l[y + 1][x] - l[y - 1][x]);
            g += d * w;
            wsum_g += w;
        }
    }
    g /= max(wsum_g, 1e-6);
    float glen = length(g);
    float2 across = glen > 1e-5 ? g / glen : float2(1, 0);  // across the edge (gradient)
    float2 along = float2(-across.y, across.x);
    // edge strength in [0, 1] from the luma step (display values)
    float strength = saturate(glen * 4.0);
    float stretch = 1.0 + strength;        // kernel widens along the edge
    float tighten = 1.0 + 0.5 * strength;  // and narrows across it
    float3 acc = float3(0, 0, 0);
    float wsum = 0.0;
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            float2 d = float2(float(x - 1), float(y - 1)) - f;
            float u = dot(d, along) / stretch, v = dot(d, across) * tighten;
            float r = sqrt(u * u + v * v);
            float w = lanczos2(r);
            acc += c[y][x] * w;
            wsum += w;
        }
    }
    float3 o = acc / max(wsum, 1e-4);
    float3 lo = min(min(c[1][1], c[1][2]), min(c[2][1], c[2][2]));
    float3 hi = max(max(c[1][1], c[1][2]), max(c[2][1], c[2][2]));
    return float4(clamp(o, lo, hi), 1.0);
}

// ---- contrast-adaptive sharpening ------------------------------------------------
// A cross-shaped kernel: out = (c + w (n + s + e + w)) / (1 + 4 w) with a
// negative neighbour weight w. Per channel, w is limited so the result can
// reach neither below the local minimum's distance to black nor above the
// local maximum's distance to white (no clipping, no halos); the most
// restrictive channel wins. p0 = sharpness in stops (0 = strongest).

[shader("fragment")]
float4 fs_rcas(FullscreenOut i) : SV_Target {
    int2 size = int2(round(1.0 / pc.src_texel));
    int2 p = int2(i.pos.xy);
    float3 e = texel(p, size);
    float3 b = texel(p + int2(0, -1), size), d = texel(p + int2(-1, 0), size);
    float3 f = texel(p + int2(1, 0), size), h = texel(p + int2(0, 1), size);
    float3 mn = min(min(b, d), min(f, h)), mx = max(max(b, d), max(f, h));
    // how far the neighbours may pull before the centre would leave [0, 1]
    float3 limit_lo = min(mn, e) / max(4.0 * max(mx, e), 1e-4);
    float3 limit_hi = (1.0 - max(mx, e)) / min(4.0 * min(mn, e) - 4.0, -1e-4);
    float3 lobe3 = max(-limit_lo, limit_hi);
    float lobe = max(lobe3.r, max(lobe3.g, lobe3.b));
    // the strongest allowed sharpening is a weight of -3/16, scaled by 2^-stops
    lobe = max(-0.1875, min(lobe, 0.0)) * exp2(-max(pc.p0, 0.0));
    float3 o = (e + lobe * (b + d + f + h)) / (1.0 + 4.0 * lobe);
    return float4(saturate(o), 1.0);
}

[shader("fragment")]
float4 fs_bilinear(FullscreenOut i) : SV_Target {
    return float4(tex(pc.src).SampleLevel(smp(pc.sampler), i.uv, 0).rgb, 1.0);
}
