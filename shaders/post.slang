// FULL path full-screen passes: sky, TAA, bloom, tonemapping and FXAA
// (ambient occlusion, fog, depth of field, motion blur and auto exposure
// are in effects.slang).
// Everything is a fragment shader on a fullscreen triangle, reading the
// bindless heap, so no storage-image formats are needed.
import bindless;
import render_common;
import lighting;

struct PostPush {
    uint src;        // main input texture
    uint aux;        // second input (history, bloom, depth)
    uint aux2;       // third input (depth for TAA)
    uint sampler;    // linear clamp
    uint view;       // view constants
    uint flags;      // pass-specific
    float p0, p1;    // pass-specific parameters
    float2 src_texel; // 1 / source size
    float2 dst_texel; // 1 / target size
    float p2, p3;
    uint frame;
    uint aux3;       // TAA, motion blur: velocity texture (NONE = camera motion only)
};
[[vk::push_constant]] ConstantBuffer<PostPush> pc;

[shader("vertex")]
FullscreenOut vs_fullscreen(uint vid: SV_VulkanVertexID) { return fullscreen_vertex(vid, 0.0); }

// At the far plane: with LESS_EQUAL against the cleared depth it only
// covers pixels no geometry wrote.
[shader("vertex")]
FullscreenOut vs_far(uint vid: SV_VulkanVertexID) { return fullscreen_vertex(vid, 1.0); }

// ---- sky ----

[shader("fragment")]
float4 fs_sky(FullscreenOut i) : SV_Target {
    RWByteAddressBuffer vb = buf(pc.view);
    float4x4 inv_proj = load_mat(pc.view, VIEW_INV_PROJ);
    float4x4 vm = load_mat(pc.view, VIEW_VIEW);
    float4 p = mat_point(inv_proj, float3(i.uv * 2.0 - 1.0, 1.0));
    float3 v = normalize(p.xyz / p.w);
    // inverse rotation of the (rigid) view matrix
    float3 dir = normalize(float3(dot(vm[0].xyz, v), dot(vm[1].xyz, v), dot(vm[2].xyz, v)));
    Sky s = load_sky(pc.view);
    if (s.model) return float4(sky_eval(s, dir, true, 1.0), 1.0);
    ViewData view = load_view(pc.view);
    float4 sky = asfloat(vb.Load4(VIEW_SKY));
    float4 ground = asfloat(vb.Load4(VIEW_GROUND));
    return float4(sky_radiance(dir, sky.rgb, ground.rgb * 0.5, view.sun_dir.xyz, view.sun_color.rgb), 1.0);
}

// ---- TAA ----
// Reprojects with the moving zones' motion vectors where they have them and
// with the depth buffer elsewhere (camera motion),
// clips the history to the current 3x3 neighbourhood in YCoCg and blends
// in tonemapped space so bright pixels don't dominate.

float3 rgb_to_ycocg(float3 c) {
    return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0.0, -0.5)), dot(c, float3(-0.25, 0.5, -0.25)));
}

float3 ycocg_to_rgb(float3 c) { return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }

float3 clip_aabb(float3 lo, float3 hi, float3 h) {
    float3 center = 0.5 * (hi + lo), ext = 0.5 * (hi - lo) + 1e-5;
    float3 d = h - center;
    float3 u = abs(d / ext);
    float m = max(u.x, max(u.y, u.z));
    return m > 1.0 ? center + d / m : h;
}

[shader("fragment")]
float4 fs_taa(FullscreenOut i) : SV_Target {
    int2 px = int2(i.pos.xy);
    float3 cur = tex(pc.src).Load(int3(px, 0)).rgb;
    float3 lo = float3(1e30), hi = float3(-1e30), m1 = float3(0), m2 = float3(0);
    for (int y = -1; y <= 1; y++) {
        for (int x = -1; x <= 1; x++) {
            float3 c = rgb_to_ycocg(tex(pc.src).Load(int3(px + int2(x, y), 0)).rgb);
            lo = min(lo, c);
            hi = max(hi, c);
            m1 += c;
            m2 += c * c;
        }
    }
    // variance clipping, tighter than min/max (less ghosting)
    float3 mu = m1 / 9.0, sigma = sqrt(max(m2 / 9.0 - mu * mu, 0.0));
    lo = max(lo, mu - 1.25 * sigma);
    hi = min(hi, mu + 1.25 * sigma);
    if (pc.flags == 0) return float4(cur, 1.0); // no valid history
    // reproject: depth -> camera-relative position (unjittered inverse, so a
    // still camera maps every pixel onto itself) -> previous frame
    float depth = tex(pc.aux2).Load(int3(px, 0)).r;
    float4x4 inv_vp = load_mat(pc.view, VIEW_INV_UNJIT_VP);
    float2 ndc = (float2(px) + 0.5) * pc.dst_texel * 2.0 - 1.0;
    float2 prev_uv;
    // moving objects carry their own motion (velocity target); the rest
    // moved with the camera
    float2 mv = pc.aux3 != 0xffffffffu ? tex(pc.aux3).Load(int3(px, 0)).rg : float2(1e5, 1e5);
    if (mv.x < 30000.0) {
        prev_uv = (ndc + mv) * 0.5 + 0.5;
    } else {
        float4 w = mat_point(inv_vp, float3(ndc, depth));
        float4x4 prev_vp = load_mat(pc.view, VIEW_PREV_VP);
        float4 prev = mat_point(prev_vp, w.xyz / w.w);
        if (prev.w <= 1e-6) return float4(cur, 1.0);
        prev_uv = prev.xy / prev.w * 0.5 + 0.5;
    }
    if (any(prev_uv < 0.0) || any(prev_uv > 1.0)) return float4(cur, 1.0);
    float3 hist = tex(pc.aux).SampleLevel(smp(pc.sampler), prev_uv, 0).rgb;
    hist = ycocg_to_rgb(clip_aabb(lo, hi, rgb_to_ycocg(hist)));
    float a = pc.p0; // current frame weight
    float wc = a / (1.0 + luminance(cur)), wh = (1.0 - a) / (1.0 + luminance(hist));
    return float4(max((cur * wc + hist * wh) / (wc + wh), 0.0), 1.0);
}

// ---- bloom ----
// 13-tap downsample (Jimenez, CoD: AW) with a Karis average and a soft
// threshold on the first level; 3x3 tent upsample added onto the level
// above with additive blending.

float3 karis(float3 c) { return c / (1.0 + luminance(c)); }

// The adapted exposure of the view (RenderExposure.exposure), 1 without one.
float auto_exposure(uint view) {
    uint4 fx = buf(view).Load4(VIEW_EFFECTS);
    if ((fx.w & VIEW_FX_AUTO_EXPOSURE) == 0) return 1.0;
    float e = asfloat(buf(fx.y).Load(0));
    return e > 0.0 ? e : 1.0;
}

[shader("fragment")]
float4 fs_bloom_down(FullscreenOut i) : SV_Target {
    Texture2D t = tex(pc.src);
    SamplerState s = smp(pc.sampler);
    float2 uv = i.uv, d = pc.src_texel;
    float3 a = t.SampleLevel(s, uv + d * float2(-2, -2), 0).rgb, b = t.SampleLevel(s, uv + d * float2(0, -2), 0).rgb;
    float3 c = t.SampleLevel(s, uv + d * float2(2, -2), 0).rgb, dd = t.SampleLevel(s, uv + d * float2(-2, 0), 0).rgb;
    float3 e = t.SampleLevel(s, uv, 0).rgb, f = t.SampleLevel(s, uv + d * float2(2, 0), 0).rgb;
    float3 g = t.SampleLevel(s, uv + d * float2(-2, 2), 0).rgb, h = t.SampleLevel(s, uv + d * float2(0, 2), 0).rgb;
    float3 k = t.SampleLevel(s, uv + d * float2(2, 2), 0).rgb;
    float3 j0 = t.SampleLevel(s, uv + d * float2(-1, -1), 0).rgb, j1 = t.SampleLevel(s, uv + d * float2(1, -1), 0).rgb;
    float3 j2 = t.SampleLevel(s, uv + d * float2(-1, 1), 0).rgb, j3 = t.SampleLevel(s, uv + d * float2(1, 1), 0).rgb;
    float3 o;
    if (pc.flags != 0) {
        // first level: Karis average per 2x2 group kills fireflies
        float3 g0 = karis((j0 + j1 + j2 + j3) * 0.25), g1 = karis((a + b + dd + e) * 0.25), g2 = karis((b + c + e + f) * 0.25);
        float3 g3 = karis((dd + e + g + h) * 0.25), g4 = karis((e + f + h + k) * 0.25);
        o = g0 * 0.5 + (g1 + g2 + g3 + g4) * 0.125;
        o = o / max(1.0 - luminance(o), 1e-3); // undo the Karis weighting
        // soft threshold (p0 = threshold, p1 = knee) on exposed values:
        // with auto exposure (flags & 2) the scene's exposure applies first
        if ((pc.flags & 2u) != 0) o *= auto_exposure(pc.view);
        float br = max(o.r, max(o.g, o.b));
        float rq = clamp(br - pc.p0 + pc.p1, 0.0, 2.0 * pc.p1);
        rq = rq * rq / (4.0 * pc.p1 + 1e-5);
        o *= max(rq, br - pc.p0) / max(br, 1e-5);
    } else {
        o = (j0 + j1 + j2 + j3) * 0.125 + (a + c + g + k) * 0.03125 + (b + dd + f + h) * 0.0625 + e * 0.125;
    }
    return float4(max(o, 0.0), 1.0);
}

[shader("fragment")]
float4 fs_bloom_up(FullscreenOut i) : SV_Target {
    Texture2D t = tex(pc.src);
    SamplerState s = smp(pc.sampler);
    float2 uv = i.uv, d = pc.src_texel * pc.p0;
    float3 o = t.SampleLevel(s, uv, 0).rgb * 4.0;
    o += (t.SampleLevel(s, uv + float2(-d.x, 0), 0).rgb + t.SampleLevel(s, uv + float2(d.x, 0), 0).rgb +
          t.SampleLevel(s, uv + float2(0, -d.y), 0).rgb + t.SampleLevel(s, uv + float2(0, d.y), 0).rgb) * 2.0;
    o += t.SampleLevel(s, uv - d, 0).rgb + t.SampleLevel(s, uv + d, 0).rgb + t.SampleLevel(s, uv + float2(-d.x, d.y), 0).rgb +
         t.SampleLevel(s, uv + float2(d.x, -d.y), 0).rgb;
    return float4(o / 16.0, 1.0);
}

// ---- tonemapping ----

static const uint TM_SRGB = 1;          // encode for a UNORM target
static const uint TM_BLOOM = 2;
static const uint TM_CHROMATIC = 4;
static const uint TM_GRAIN = 8;
static const uint TM_SHARPEN = 16;
static const uint TM_CLEAR = 32;        // background (depth 1) shows the clear colour as given
static const uint TM_AUTO = 64;         // multiply by the view's adapted exposure (bloom is already exposed)

// ACES filmic fit (Narkowicz), including the fit's 0.6 input scale.
float3 aces(float3 x) {
    x *= 0.6;
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}

// A 2D strip LUT (kly_renderer_lut_create): `size` slices of size x size
// side by side, blue picking the slice; trilinear from two bilinear taps.
float3 lut_sample(uint lut, uint size, float3 e) {
    float n = float(size);
    float3 s = saturate(e) * (n - 1.0);
    float b0 = floor(s.b), fb = s.b - b0, b1 = min(b0 + 1.0, n - 1.0);
    float2 uv = float2((s.r + 0.5) / (n * n), (s.g + 0.5) / n);
    Texture2D t = tex(lut);
    float3 a = t.SampleLevel(smp(pc.sampler), float2(uv.x + b0 / n, uv.y), 0).rgb;
    float3 b = t.SampleLevel(smp(pc.sampler), float2(uv.x + b1 / n, uv.y), 0).rgb;
    return lerp(a, b, fb);
}

[shader("fragment")]
float4 fs_tonemap(FullscreenOut i) : SV_Target {
    int2 px = int2(i.pos.xy);
    if ((pc.flags & TM_CLEAR) != 0 && tex(pc.aux2).Load(int3(px, 0)).r >= 1.0)
        return asfloat(buf(pc.view).Load4(VIEW_CLEAR));
    Texture2D t = tex(pc.src);
    float3 c = t.Load(int3(px, 0)).rgb;
    if ((pc.flags & TM_CHROMATIC) != 0) {
        float2 dir = (i.uv - 0.5) * 0.004;
        c.r = t.SampleLevel(smp(pc.sampler), i.uv + dir, 0).r;
        c.b = t.SampleLevel(smp(pc.sampler), i.uv - dir, 0).b;
    }
    if ((pc.flags & TM_SHARPEN) != 0) {
        float3 n = t.Load(int3(px + int2(0, -1), 0)).rgb + t.Load(int3(px + int2(0, 1), 0)).rgb +
                   t.Load(int3(px + int2(-1, 0), 0)).rgb + t.Load(int3(px + int2(1, 0), 0)).rgb;
        c = max(c + (c * 4.0 - n) * (pc.p2 * 0.25), 0.0);
    }
    float exposure = pc.p0;
    float3 bloom = float3(0, 0, 0);
    if ((pc.flags & TM_BLOOM) != 0) bloom = tex(pc.aux).SampleLevel(smp(pc.sampler), i.uv, 0).rgb * pc.p1;
    if ((pc.flags & TM_AUTO) != 0) {
        float e = auto_exposure(pc.view);
        c = c * e + bloom; // the bloom chain thresholded exposed values
    } else {
        c += bloom;
    }
    c *= exposure;
    // colour grading (KlyRenderGrade): white balance, saturation and
    // contrast on the exposed scene colour, lift / gamma / gain and the LUT
    // on display values
    bool grade = false;
    float4 lift = float4(0, 0, 0, 1), gam = float4(1, 1, 1, 1), gain = float4(1, 1, 1, 0);
    if (pc.view != 0xffffffffu) {
        RWByteAddressBuffer vb = buf(pc.view);
        float4 wb = asfloat(vb.Load4(VIEW_GRADE_WB));
        grade = wb.w > 0.5;
        if (grade) {
            lift = asfloat(vb.Load4(VIEW_GRADE_LIFT));
            gam = asfloat(vb.Load4(VIEW_GRADE_GAMMA));
            gain = asfloat(vb.Load4(VIEW_GRADE_GAIN));
            c *= wb.rgb;
            float y = luminance(c);
            c = max(y + (c - y) * lift.w, 0.0);
            c = 0.18 * pow(max(c, 1e-7) / 0.18, gam.w);
        }
    }
    c = aces(c);
    if (grade) {
        c = saturate(c * gain.rgb + lift.rgb * (1.0 - c));
        c = pow(c, gam.rgb);
        uint4 lut = buf(pc.view).Load4(VIEW_GRADE_LUT);
        if (lut.x != 0xffffffffu && gain.w > 0.0) {
            float3 e = srgb_encode(c);
            c = srgb_decode(lerp(e, lut_sample(lut.x, lut.y, e), gain.w));
        }
    }
    if ((pc.flags & TM_GRAIN) != 0) c += (dither_noise(uint2(px), pc.frame) - 0.5) * 0.04;
    if ((pc.flags & TM_SRGB) != 0) c = srgb_encode(c);
    return float4(saturate(c), 1.0);
}

// ---- exposure only (linear views) ----
// KLY_VIEW_LINEAR: the view's exposure (p0, times the adapted one with
// flags & TM_AUTO) on the linear image; bloom and tonemapping come after
// the composites and the temporal upscaler.

[shader("fragment")]
float4 fs_expose(FullscreenOut i) : SV_Target {
    float3 c = tex(pc.src).Load(int3(int2(i.pos.xy), 0)).rgb * pc.p0;
    if ((pc.flags & TM_AUTO) != 0) c *= auto_exposure(pc.view);
    return float4(max(c, 0.0), 1.0);
}

// ---- selection outline ----
// Edge pixels of the selection mask (R covered, G visible) get the outline
// colour (p0..p3, alpha dimmed where the selection is hidden); covered
// pixels get a faint tint. Blended over the image.

[shader("fragment")]
float4 fs_outline(FullscreenOut i) : SV_Target {
    int2 px = int2(i.pos.xy);
    float2 m = tex(pc.src).Load(int3(px, 0)).rg;
    float4 color = float4(pc.p0, pc.p1, pc.p2, pc.p3);
    if (m.r > 0.5) return float4(color.rgb, 0.12);
    float covered = 0.0, visible = 0.0;
    int2 size = int2(1.0 / pc.src_texel);
    for (int y = -2; y <= 2; y++) {
        for (int x = -2; x <= 2; x++) {
            int2 q = clamp(px + int2(x, y), int2(0, 0), size - 1);
            float2 n = tex(pc.src).Load(int3(q, 0)).rg;
            covered = max(covered, n.r);
            visible = max(visible, n.g);
        }
    }
    if (covered < 0.5) discard;
    return float4(color.rgb, color.a * (visible > 0.5 ? 1.0 : 0.45));
}

// ---- FXAA (after tonemapping, on display values) ----

float luma_at(Texture2D t, SamplerState s, float2 uv) { return dot(t.SampleLevel(s, uv, 0).rgb, float3(0.299, 0.587, 0.114)); }

[shader("fragment")]
float4 fs_fxaa(FullscreenOut i) : SV_Target {
    Texture2D t = tex(pc.src);
    SamplerState s = smp(pc.sampler);
    float2 uv = i.uv, r = pc.src_texel;
    float lm = luma_at(t, s, uv);
    float ln = luma_at(t, s, uv + float2(0, -r.y)), ls = luma_at(t, s, uv + float2(0, r.y));
    float lw = luma_at(t, s, uv + float2(-r.x, 0)), le = luma_at(t, s, uv + float2(r.x, 0));
    float lo = min(lm, min(min(ln, ls), min(lw, le))), hi = max(lm, max(max(ln, ls), max(lw, le)));
    float range = hi - lo;
    float4 center = t.SampleLevel(s, uv, 0);
    if (range < max(0.0312, hi * 0.125)) return center;
    float lnw = luma_at(t, s, uv - r), lse = luma_at(t, s, uv + r);
    float lne = luma_at(t, s, uv + float2(r.x, -r.y)), lsw = luma_at(t, s, uv + float2(-r.x, r.y));
    float2 dir;
    dir.x = -((lnw + lne) - (lsw + lse));
    dir.y = ((lnw + lsw) - (lne + lse));
    float reduce = max((lnw + lne + lsw + lse) * 0.25 * 0.125, 1.0 / 128.0);
    float scale = 1.0 / (min(abs(dir.x), abs(dir.y)) + reduce);
    dir = clamp(dir * scale, -8.0, 8.0) * r;
    float4 a = 0.5 * (t.SampleLevel(s, uv + dir * (1.0 / 3.0 - 0.5), 0) + t.SampleLevel(s, uv + dir * (2.0 / 3.0 - 0.5), 0));
    float4 b = a * 0.5 + 0.25 * (t.SampleLevel(s, uv - dir * 0.5, 0) + t.SampleLevel(s, uv + dir * 0.5, 0));
    float lb = dot(b.rgb, float3(0.299, 0.587, 0.114));
    return (lb < lo || lb > hi) ? a : b;
}
