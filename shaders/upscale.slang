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

// ---- temporal upscaling ------------------------------------------------------------------
// render.aa.upscaler = temporal: the engine's own FSR 2 style upscaler. The
// view renders at the internal resolution with a sub-pixel jitter and no
// TAA, and hands over its exposed linear HDR image (before bloom and
// tonemapping). Every frame each output pixel reprojects its accumulated
// history (the composite's motion vectors where moving zones, portals or a
// world shift wrote them, camera motion from depth elsewhere, taken at the
// nearest depth of the 3x3 input neighbourhood so thin edges carry their
// motion), clips it to the current input neighbourhood (YCoCg of
// tonemapped values: a min-max box while still, tightened to the variance
// as it moves) and accumulates the jittered input samples weighted by
// their distance to the output pixel's centre in output pixels, so each
// sample lands where it was taken and over the jitter sequence the history
// converges on a full-resolution image. Blending weighs each colour by
// 1 / (1 + luminance), so a bright sample can't streak. The history's
// alpha is the accumulated sample weight (capped). Output: RGBA16F linear
// history; bloom, tonemapping and fs_rcas follow.
//
// Push: src = jittered input (exposed linear HDR), aux = previous history
// (NONE on reset), aux2 = input depth, aux3 = velocity (NONE = camera
// motion only), view = the view's constants (VIEW_INV_UNJIT_VP,
// VIEW_PREV_VP, VIEW_JITTER), src_texel = 1 / input size, dst_texel = 1 /
// output size, p0 = the most frames of weight kept, flags = 1 with a valid
// history.

float3 t_ycocg(float3 c) { return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0.0, -0.5)), dot(c, float3(-0.25, 0.5, -0.25))); }
float3 t_rgb(float3 c) { return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }

float3 t_clip(float3 lo, float3 hi, float3 h) {
    float3 center = 0.5 * (hi + lo), ext = 0.5 * (hi - lo) + 1e-5;
    float3 d = h - center;
    float3 u = abs(d / ext);
    float m = max(u.x, max(u.y, u.z));
    return m > 1.0 ? center + d / m : h;
}

// Catmull-Rom history sample (sharper than bilinear over many frames).
float4 t_history(uint t, float2 uv, float2 size) {
    float2 pos = uv * size - 0.5, f = frac(pos), p0 = floor(pos);
    float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
    float4 acc = float4(0, 0, 0, 0);
    float wsum = 0;
    for (int y = -1; y <= 2; y++) {
        float wy = y == -1 ? w0.y : y == 0 ? w1.y : y == 1 ? w2.y : w3.y;
        for (int x = -1; x <= 2; x++) {
            float wx = x == -1 ? w0.x : x == 0 ? w1.x : x == 1 ? w2.x : w3.x;
            int2 q = clamp(int2(p0) + int2(x, y), int2(0, 0), int2(size) - 1);
            acc += tex(t).Load(int3(q, 0)) * (wx * wy);
            wsum += wx * wy;
        }
    }
    return max(acc / max(wsum, 1e-4), 0.0);
}

float t_lum(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
float3 t_tone(float3 c) { return c / (1.0 + t_lum(c)); }
float3 t_untone(float3 c) { return c / max(1.0 - t_lum(c), 1e-3); }

[shader("fragment")]
float4 fs_temporal(FullscreenOut i) : SV_Target {
    float2 out_size = 1.0 / pc.dst_texel, in_size = 1.0 / pc.src_texel;
    int2 isz = int2(in_size + 0.5);
    float2 uv = i.uv;
    float2 jit = asfloat(buf(pc.view).Load2(VIEW_JITTER)); // NDC
    // the input texel under this pixel; sample k sits at (k + 0.5) / size - jitter / 2 in uv
    float2 ipos = uv * in_size - 0.5 + jit * 0.5 * in_size;
    int2 ic = int2(floor(ipos + 0.5));
    float out_per_in = out_size.x / in_size.x; // output pixels per input pixel
    float3 wide = float3(0, 0, 0), near_c = float3(0, 0, 0);
    float3 lo = float3(1e30), hi = float3(-1e30), m1 = float3(0), m2 = float3(0);
    float wwide = 0.0, wnear = 0.0, nearest = 1.0;
    int2 near_px = ic;
    for (int y = -1; y <= 1; y++) {
        for (int x = -1; x <= 1; x++) {
            int2 q = clamp(ic + int2(x, y), int2(0, 0), isz - 1);
            float3 c = max(tex(pc.src).Load(int3(q, 0)).rgb, 0.0);
            float2 d = float2(ic + int2(x, y)) - ipos;
            // the reconstruction without a history: Lanczos-2 in input pixels
            float w = lanczos2(length(d));
            wide += c * w;
            wwide += w;
            // this frame's contribution: the samples within about an output
            // pixel, by their distance in output pixels
            float2 dout = d * out_per_in;
            float wn = exp(-2.5 * dot(dout, dout));
            near_c += c * wn;
            wnear += wn;
            float3 yc = t_ycocg(t_tone(c));
            lo = min(lo, yc);
            hi = max(hi, yc);
            m1 += yc;
            m2 += yc * yc;
            float z = tex(pc.aux2).Load(int3(q, 0)).r;
            if (z < nearest) {
                nearest = z;
                near_px = q;
            }
        }
    }
    float3 c0 = max(tex(pc.src).Load(int3(clamp(ic, int2(0, 0), isz - 1), 0)).rgb, 0.0);
    wide = wwide > 1e-3 ? max(wide / wwide, 0.0) : c0;
    near_c = wnear > 1e-4 ? near_c / wnear : wide;
    float sample_w = min(wnear, 1.0);
    if (pc.flags == 0) return float4(wide, 0.25);
    // reprojection at the nearest depth of the neighbourhood
    float2 ndc = uv * 2.0 - 1.0;
    float2 mv = pc.aux3 != 0xffffffffu ? tex(pc.aux3).Load(int3(near_px, 0)).rg : float2(1e5, 1e5);
    float2 prev_uv;
    if (mv.x < 30000.0) {
        prev_uv = (ndc + mv) * 0.5 + 0.5;
    } else {
        float4 w = mat_point(load_mat(pc.view, VIEW_INV_UNJIT_VP), float3(ndc, nearest));
        float4 prev = mat_point(load_mat(pc.view, VIEW_PREV_VP), w.xyz / w.w);
        if (prev.w <= 1e-6) return float4(wide, 0.25);
        prev_uv = prev.xy / prev.w * 0.5 + 0.5;
    }
    if (any(prev_uv < 0.0) || any(prev_uv > 1.0)) return float4(wide, 0.25); // disoccluded: restart
    float4 hist = t_history(pc.aux, prev_uv, out_size);
    // the clip box: the neighbourhood's range while still (detail between
    // the input samples survives), its variance once it moves
    float motion = length((prev_uv - uv) * out_size);
    float3 mu = m1 / 9.0, sigma = sqrt(max(m2 / 9.0 - mu * mu, 0.0));
    float gamma = lerp(4.0, 1.25, saturate(motion * 0.5));
    lo = max(lo, mu - gamma * sigma);
    hi = min(hi, mu + gamma * sigma);
    float3 ht = t_tone(hist.rgb);
    float3 hct = t_rgb(t_clip(lo, hi, t_ycocg(ht)));
    float3 hc = t_untone(hct);
    // a history the clip moved a lot is less trustworthy
    float moved = length(hct - ht) / (t_lum(ht) + 0.05);
    float hw = min(hist.a, pc.p0) * saturate(1.0 - moved * 0.5);
    // blended in linear HDR, each colour weighted by 1 / (1 + luminance)
    float a = hw / (1.0 + t_lum(hc)), b = sample_w / (1.0 + t_lum(near_c)), c = 0.02 / (1.0 + t_lum(wide));
    float3 col = (hc * a + near_c * b + wide * c) / max(a + b + c, 1e-6);
    return float4(max(col, 0.0), min(hw + sample_w, pc.p0));
}
