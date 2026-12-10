// FULL path effects beyond the basic post chain (render_effects.c,
// render_post.c): ambient occlusion (GTAO / SSAO) at half resolution with a
// bilateral denoise, froxel volumetric fog (inject, integrate, apply),
// auto exposure (log-luminance histogram and temporal adaptation), depth of
// field (half-resolution bokeh gather) and camera motion blur. Fullscreen
// passes use post.slang's push layout; compute passes too.
import bindless;
import render_common;
import lighting;

struct FxPush {
    uint src;        // main input
    uint aux;        // second input
    uint aux2;       // third input
    uint sampler;    // linear clamp
    uint view;       // view constants
    uint flags;
    float p0, p1;
    float2 src_texel;
    float2 dst_texel;
    float p2, p3;
    uint frame;
    uint out_buf;    // compute output buffer
};
[[vk::push_constant]] ConstantBuffer<FxPush> pc;

// Interleaved gradient noise (Jimenez), rotated per frame for TAA.
float ign(float2 px, uint frame) {
    px += float(frame % 64u) * 5.588238;
    return frac(52.9829189 * frac(dot(px, float2(0.06711056, 0.00583715))));
}

// ---- ambient occlusion --------------------------------------------------------------
// Inputs: src = depth (full resolution), view constants. Output RG16F at
// half resolution: visibility (1 = open) and linear view depth for the
// bilateral blur. flags: 1 = SSAO (hemisphere samples), else GTAO.

// Depth is read with Load: depth formats need not support linear filtering.
float depth_at(uint t, float2 uv, float2 size) {
    int2 q = clamp(int2(uv * size), int2(0, 0), int2(size) - 1);
    return tex(t).Load(int3(q, 0)).r;
}

float3 ao_pos(float4x4 inv_proj, float2 uv, float2 size) {
    return view_position(inv_proj, uv, depth_at(pc.src, uv, size));
}

[shader("fragment")]
float4 fs_ao(FullscreenOut i) : SV_Target {
    RWByteAddressBuffer vb = buf(pc.view);
    float4x4 inv_proj = load_mat(pc.view, VIEW_INV_PROJ);
    float4 screen = asfloat(vb.Load4(VIEW_SCREEN));
    float4 aop = asfloat(vb.Load4(VIEW_AO));
    // the top-left full-resolution pixel of the 2x2 block, at its centre
    int2 full = int2(i.pos.xy) * 2;
    float2 uv = (float2(full) + 0.5) * screen.zw;
    float depth = tex(pc.src).Load(int3(full, 0)).r;
    if (depth >= 1.0) return float4(1.0, 1e4, 0, 1);
    float3 p = view_position(inv_proj, uv, depth);
    // normal from the smaller depth difference on each axis (no smearing over edges)
    float2 t = screen.zw;
    float2 fs = screen.xy;
    float3 pr = ao_pos(inv_proj, uv + float2(t.x, 0), fs), pl = ao_pos(inv_proj, uv - float2(t.x, 0), fs);
    float3 pd = ao_pos(inv_proj, uv + float2(0, t.y), fs), pu = ao_pos(inv_proj, uv - float2(0, t.y), fs);
    float3 dx = abs(pr.z - p.z) < abs(p.z - pl.z) ? pr - p : p - pl;
    float3 dy = abs(pd.z - p.z) < abs(p.z - pu.z) ? pd - p : p - pu;
    float3 n = normalize(cross(dx, dy));
    float3 v = normalize(-p);
    if (dot(n, v) < 0.0) n = -n;
    float radius = aop.x;
    float noise = ign(i.pos.xy, pc.frame), noise2 = ign(i.pos.xy + 17.0, pc.frame + 7u);
    // pixels per metre at this depth: projected radius
    float4 q = mat_point(inv_proj, float3(1.0, 1.0, depth));
    float3 qv = q.xyz / q.w;
    float px_per_m = screen.x * 0.5 / max(abs(qv.x / qv.z) * -p.z, 1e-4);
    float radius_px = clamp(radius * px_per_m, 2.0, 96.0);
    float vis = 0.0;
    if ((pc.flags & 1u) != 0) {
        // SSAO: 8 samples in the normal-oriented hemisphere, tested against the depth buffer
        ViewData view = load_view(pc.view);
        float4x4 vm = load_mat(pc.view, VIEW_VIEW);
        float3 tng = normalize(abs(n.y) < 0.99 ? cross(n, float3(0, 1, 0)) : cross(n, float3(1, 0, 0)));
        float3 btg = cross(n, tng);
        float a = noise * 6.2831853;
        float3 rt = tng * cos(a) + btg * sin(a), rb = cross(n, rt);
        float occl = 0.0;
        for (uint k = 0; k < 8; k++) {
            float fk = (float(k) + noise2) / 8.0;
            float phi = float(k) * 2.39996323;
            float r = sqrt(fk);
            float3 h = float3(cos(phi) * r, sin(phi) * r, sqrt(max(1.0 - fk, 0.0)));
            float scale = lerp(0.15, 1.0, fk * fk);
            float3 s = p + (rt * h.x + rb * h.y + n * h.z) * (radius * scale);
            // back to the screen with the view's (jittered) projection
            float4 sc = view_project(view, view_to_world_dir(vm, s));
            float2 suv = sc.xy / max(sc.w, 1e-6) * 0.5 + 0.5;
            float sz = ao_pos(inv_proj, suv, fs).z;
            float range = smoothstep(0.0, 1.0, radius / max(abs(p.z - sz), 1e-4));
            occl += (sz >= s.z + 0.02 * radius ? 1.0 : 0.0) * range;
        }
        vis = 1.0 - occl / 8.0;
    } else {
        // GTAO (Jimenez et al. 2016): two slices, six steps a side, cosine-weighted
        const uint SLICES = 2, STEPS = 6;
        for (uint sl = 0; sl < SLICES; sl++) {
            float phi = (float(sl) + noise) * 3.14159265 / float(SLICES);
            float2 omega = float2(cos(phi), sin(phi));
            // the slice direction in view space (a point at the same depth)
            float3 dir = view_position(inv_proj, uv + omega * t * 8.0, depth) - p;
            dir = normalize(dir - v * dot(dir, v));
            float3 axis = normalize(cross(dir, v));
            float3 pn = n - axis * dot(n, axis);
            float plen = max(length(pn), 1e-4);
            float cos_n = saturate(dot(pn, v) / plen);
            float n_angle = (dot(dir, pn) >= 0.0 ? 1.0 : -1.0) * acos(cos_n);
            float hc0 = -1.0, hc1 = -1.0;
            for (uint st = 0; st < STEPS; st++) {
                float s = (float(st) + noise2) / float(STEPS);
                float2 off = omega * (s * s * radius_px + 1.0) * t;
                float3 d0 = ao_pos(inv_proj, uv + off, fs) - p, d1 = ao_pos(inv_proj, uv - off, fs) - p;
                float l0 = length(d0), l1 = length(d1);
                float w0 = saturate((radius - l0) / (radius * 0.5)), w1 = saturate((radius - l1) / (radius * 0.5));
                hc0 = max(hc0, lerp(-1.0, dot(d0 / max(l0, 1e-4), v), w0));
                hc1 = max(hc1, lerp(-1.0, dot(d1 / max(l1, 1e-4), v), w1));
            }
            float h1 = n_angle + clamp(acos(clamp(hc0, -1.0, 1.0)) - n_angle, -1.5707963, 1.5707963);
            float h0 = n_angle + clamp(-acos(clamp(hc1, -1.0, 1.0)) - n_angle, -1.5707963, 1.5707963);
            float sn = sin(n_angle);
            float a0 = (cos_n + 2.0 * h0 * sn - cos(2.0 * h0 - n_angle)) * 0.25;
            float a1 = (cos_n + 2.0 * h1 * sn - cos(2.0 * h1 - n_angle)) * 0.25;
            vis += plen * (a0 + a1);
        }
        vis = saturate(vis / float(SLICES));
    }
    return float4(pow(saturate(vis), aop.y), -p.z, 0, 1);
}

// 4x4 bilateral blur at half resolution (depth-weighted), spreading the
// per-pixel noise that TAA then averages over frames.
[shader("fragment")]
float4 fs_ao_blur(FullscreenOut i) : SV_Target {
    int2 px = int2(i.pos.xy);
    int2 size = int2(1.0 / pc.src_texel);
    float2 c = tex(pc.src).Load(int3(px, 0)).rg;
    if (c.y >= 1e4) return float4(1.0, c.y, 0, 1);
    float sum = 0.0, wsum = 0.0;
    for (int y = -2; y <= 1; y++) {
        for (int x = -2; x <= 1; x++) {
            float2 s = tex(pc.src).Load(int3(clamp(px + int2(x, y), int2(0, 0), size - 1), 0)).rg;
            float w = exp(-abs(s.y - c.y) / max(0.05 * c.y, 1e-3));
            sum += s.x * w;
            wsum += w;
        }
    }
    return float4(sum / max(wsum, 1e-5), c.y, 0, 1);
}

// ---- volumetric fog -------------------------------------------------------------------
// The froxel grid covers the screen in tiles (VIEW_FOG_DIMS) and
// exponential depth slices up to the fog range. Inject: one thread per
// froxel computes in-scattered light (sun through the cascades with a
// Henyey-Greenstein phase, ambient, the cluster's point and spot lights)
// times the local density. Integrate: one thread per column accumulates
// scattering and transmittance front to back. Apply: each pixel reads the
// integral at its depth (trilinear) and blends over the HDR image.

float slice_depth(float4 fz, float s) { return exp((s + fz.w) / fz.z); }

float hg_phase(float cos_t, float g) {
    float g2 = g * g;
    // normalised so an isotropic medium (g = 0) gives 1
    return (1.0 - g2) / pow(max(1.0 + g2 - 2.0 * g * cos_t, 1e-4), 1.5);
}

[shader("compute")]
[numthreads(4, 4, 4)]
void cs_fog_inject(uint3 id: SV_DispatchThreadID) {
    RWByteAddressBuffer vb = buf(pc.view);
    uint4 dims = vb.Load4(VIEW_FOG_DIMS);
    if (any(id >= dims.xyz)) return;
    float4 fz = asfloat(vb.Load4(VIEW_FOG_Z));
    float4 fog = asfloat(vb.Load4(VIEW_FOG));
    float4 albedo = asfloat(vb.Load4(VIEW_FOG_ALBEDO));
    float4 screen = asfloat(vb.Load4(VIEW_SCREEN));
    float2 frag = min((float2(id.xy) + 0.5) * float(dims.w), screen.xy - 0.5);
    float2 uv = frag * screen.zw;
    // a jittered depth inside the slice (TAA averages the slice)
    float jitter = ign(float2(id.xy) + float2(id.z * 7, id.z * 13), pc.frame);
    float d = slice_depth(fz, float(id.z) + jitter);
    float4x4 inv_proj = load_mat(pc.view, VIEW_INV_PROJ);
    float3 ray = view_position(inv_proj, uv, 0.5);
    float3 vpos = ray * (d / max(-ray.z, 1e-6));
    float4x4 vm = load_mat(pc.view, VIEW_VIEW);
    float3 world = view_to_world_dir(vm, vpos);
    float density = fog.x * exp(-fog.y * max(world.y - fog.z, 0.0));
    float3 L = float3(0, 0, 0);
    if (density > 0.0) {
        ViewData v = load_view(pc.view);
        float3 vd = normalize(world);
        float sun_vis = sun_shadow(pc.view, world, float3(0, 0, 0), d);
        L += v.sun_color.rgb * sun_vis * hg_phase(dot(vd, v.sun_dir.xyz), fog.w);
        for (uint k = 0; k < min(vb.Load(VIEW_CELESTIAL + 8), 4u); k++) { // the other suns and moons
            float4 sd = asfloat(vb.Load4(VIEW_SUNS + k * 32));
            float vis = cloud_shadow(pc.view, world, sd.xyz) * (sd.w > 0.5 ? sun_cascades(pc.view, 1, world, float3(0, 0, 0), d) : 1.0);
            L += asfloat(vb.Load4(VIEW_SUNS + k * 32 + 16).xyz) * vis * hg_phase(dot(vd, sd.xyz), fog.w);
        }
        L += asfloat(vb.Load4(VIEW_FOG_COLOR).xyz); // the sky's horizon, or the hemisphere's average
        uint cluster = light_cluster(pc.view, frag, d);
        if (cluster != 0xffffffffu) {
            uint4 lb = vb.Load4(VIEW_LIGHTS);
            uint count = min(buf(lb.z).Load(cluster * 4), CLUSTER_MAX_LIGHTS);
            for (uint k = 0; k < count; k++) {
                Light lt = load_light(lb.x, buf(lb.w).Load((cluster * CLUSTER_MAX_LIGHTS + k) * 4));
                float3 ld;
                float3 rad = light_radiance(lt, world, ld);
                if (all(rad <= 0.0)) continue;
                if ((pc.flags & 1u) != 0) rad *= local_shadow(pc.view, lt, world, float3(0, 0, 0));
                L += rad * hg_phase(dot(vd, ld), fog.w);
            }
        }
    }
    uint at = ((id.z * dims.y + id.y) * dims.x + id.x) * 16;
    buf(pc.out_buf).Store4(at, asuint(float4(L * albedo.rgb * density, density)));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_fog_integrate(uint3 id: SV_DispatchThreadID) {
    RWByteAddressBuffer vb = buf(pc.view);
    uint4 dims = vb.Load4(VIEW_FOG_DIMS);
    if (any(id.xy >= dims.xy)) return;
    float4 fz = asfloat(vb.Load4(VIEW_FOG_Z));
    float4 screen = asfloat(vb.Load4(VIEW_SCREEN));
    float2 uv = min((float2(id.xy) + 0.5) * float(dims.w), screen.xy - 0.5) * screen.zw;
    float3 ray = view_position(load_mat(pc.view, VIEW_INV_PROJ), uv, 0.5);
    float ray_scale = length(ray) / max(-ray.z, 1e-6); // metres along the ray per metre of depth
    float3 s = float3(0, 0, 0);
    float trans = 1.0, prev = 0.0;
    RWByteAddressBuffer src = buf(pc.src), dst = buf(pc.out_buf);
    for (uint z = 0; z < dims.z; z++) {
        uint at = ((z * dims.y + id.y) * dims.x + id.x) * 16;
        float4 f = asfloat(src.Load4(at));
        float d1 = slice_depth(fz, float(z + 1));
        float ds = (d1 - prev) * ray_scale;
        prev = d1;
        float tr = exp(-f.w * ds);
        // energy-conserving integral of the slice (Hillaire 2015)
        s += trans * (f.w > 1e-7 ? f.rgb * (1.0 - tr) / f.w : f.rgb * ds);
        trans *= tr;
        dst.Store4(at, asuint(float4(s, trans)));
    }
}

// Output: rgb = in-scattered light, a = 1 - transmittance, blended with
// ONE / ONE_MINUS_SRC_ALPHA over the HDR image (lighting.slang froxel_fog;
// transparent surfaces apply the same lookup themselves).
[shader("fragment")]
float4 fs_fog_apply(FullscreenOut i) : SV_Target {
    RWByteAddressBuffer vb = buf(pc.view);
    float4 fz = asfloat(vb.Load4(VIEW_FOG_Z));
    float4 screen = asfloat(vb.Load4(VIEW_SCREEN));
    int2 px = int2(i.pos.xy);
    float depth = tex(pc.aux).Load(int3(px, 0)).r;
    float d = depth >= 1.0 ? fz.y : -view_position(load_mat(pc.view, VIEW_INV_PROJ), (float2(px) + 0.5) * screen.zw, depth).z;
    float4 r = froxel_fog(pc.view, i.pos.xy, d);
    return float4(r.rgb, 1.0 - r.a);
}

// ---- auto exposure --------------------------------------------------------------------
// Histogram of log2 luminance (every second pixel each way) in 64 bins
// over [2^-10, 2^10]; bin 0 holds black. Adaptation keeps RenderExposure
// in the output buffer: exposure, average luminance, target, frames.
// Pixels are weighted (aux = the view's depth): the scene centre-weighted
// (4 at the edges to 16 in the middle) and the sky 1, so a bright sky
// barely moves the exposure while anything else is in view, and a view of
// sky alone still meters it.

static const uint BINS = 64;
static const float LOG_MIN = -10.0, LOG_RANGE = 20.0;
groupshared uint g_hist[64];

uint exposure_weight(uint2 px, float2 size) {
    if (pc.aux != 0xffffffffu && tex(pc.aux).Load(int3(px, 0)).r >= 1.0) return 1u;
    float2 d = (float2(px) + 0.5) / size * 2.0 - 1.0;
    return 4u + uint(12.0 * saturate(1.0 - dot(d, d) * 0.5) + 0.5);
}

[shader("compute")]
[numthreads(16, 16, 1)]
void cs_exposure_histogram(uint3 id: SV_DispatchThreadID, uint gi: SV_GroupIndex) {
    if (gi < BINS) g_hist[gi] = 0;
    GroupMemoryBarrierWithGroupSync();
    uint2 px = id.xy * 2;
    uint2 size = uint2(1.0 / pc.src_texel + 0.5);
    if (all(px < size)) {
        float l = luminance(tex(pc.src).Load(int3(px, 0)).rgb);
        uint bin = l < 1e-5 ? 0 : 1 + uint(saturate((log2(l) - LOG_MIN) / LOG_RANGE) * float(BINS - 2));
        InterlockedAdd(g_hist[bin], exposure_weight(px, float2(size)));
    }
    GroupMemoryBarrierWithGroupSync();
    if (gi < BINS && g_hist[gi] != 0) {
        uint unused;
        buf(pc.out_buf).InterlockedAdd(gi * 4, g_hist[gi], unused);
    }
}

[shader("compute")]
[numthreads(1, 1, 1)]
void cs_exposure_adapt(uint3 id: SV_DispatchThreadID) {
    RWByteAddressBuffer h = buf(pc.aux), state = buf(pc.out_buf);
    uint total = 0;
    for (uint b = 0; b < BINS; b++) total += h.Load(b * 4);
    if (total == 0) return;
    // mean log luminance of the pixels between the 40th and 95th percentile
    float lo = float(total) * 0.4, hi = float(total) * 0.95;
    float seen = 0.0, sum = 0.0, weight = 0.0;
    for (uint b = 0; b < BINS; b++) {
        float n = float(h.Load(b * 4));
        float take = max(min(seen + n, hi) - max(seen, lo), 0.0);
        seen += n;
        float lg = b == 0 ? LOG_MIN : LOG_MIN + (float(b - 1) + 0.5) / float(BINS - 2) * LOG_RANGE;
        sum += lg * take;
        weight += take;
    }
    float avg = exp2(sum / max(weight, 1.0));
    float4 st = asfloat(state.Load4(0));
    // p3: the image was exposed by the current exposure (1 without one)
    if (pc.p3 > 0.0) avg /= st.x > 0.0 ? st.x : 1.0;
    // middle grey (0.18) lands at 0.18 after the exposure, clamped to +-8 EV
    float target = clamp(0.18 / max(avg, 1e-5), 1.0 / 256.0, 256.0);
    float e = target;
    if (pc.p0 >= 0.0 && st.w > 0.0 && st.x > 0.0) {
        float k = 1.0 - exp(-pc.p0 * (target > st.x ? pc.p1 : pc.p2));
        e = exp2(lerp(log2(st.x), log2(target), k));
    }
    state.Store4(0, asuint(float4(e, avg, target, st.w + 1.0)));
}

// ---- depth of field ---------------------------------------------------------------------
// Signed circle of confusion in pixels (negative: in front of the focal
// plane): coc = max_px * saturate((|d - focus| - range) / d), which grows
// with distance from the focal plane and levels off far away.
// Push: p0 = focus distance, p1 = sharp range, p2 = max CoC in full-res px.

float view_depth_at(float2 uv, float depth) {
    return -view_position(load_mat(pc.view, VIEW_INV_PROJ), uv, depth).z;
}

float coc_px(float d) {
    float e = max(abs(d - pc.p0) - pc.p1, 0.0);
    return (d < pc.p0 ? -1.0 : 1.0) * pc.p2 * saturate(e / max(d, 1e-3));
}

// Half resolution: the average colour of each 2x2 block and the CoC of
// its nearest pixel (foreground spreads), in half-res pixels.
[shader("fragment")]
float4 fs_dof_prepare(FullscreenOut i) : SV_Target {
    int2 full = int2(i.pos.xy) * 2;
    float3 c = float3(0, 0, 0);
    float dmin = 1.0;
    for (int k = 0; k < 4; k++) {
        int2 q = full + int2(k & 1, k >> 1);
        c += tex(pc.src).Load(int3(q, 0)).rgb;
        dmin = min(dmin, tex(pc.aux).Load(int3(q, 0)).r);
    }
    float2 uv = (float2(full) + 1.0) * pc.src_texel;
    float d = dmin >= 1.0 ? 1e5 : view_depth_at(uv, dmin);
    return float4(c * 0.25, coc_px(d) * 0.5);
}

// Scatter-as-gather on a golden-angle disk: a sample counts where its own
// CoC reaches this pixel; samples behind the pixel only within the pixel's
// own CoC, so sharp foreground keeps its edges.
[shader("fragment")]
float4 fs_dof_blur(FullscreenOut i) : SV_Target {
    int2 px = int2(i.pos.xy);
    int2 size = int2(1.0 / pc.src_texel + 0.5);
    float4 center = tex(pc.src).Load(int3(px, 0));
    float rmax = pc.p2 * 0.5;
    float3 sum = center.rgb;
    float wsum = 1.0;
    const uint N = 40;
    for (uint k = 1; k < N; k++) {
        float r = sqrt(float(k) / float(N - 1)) * rmax;
        float a = float(k) * 2.39996323;
        int2 q = clamp(px + int2(round(float2(cos(a), sin(a)) * r)), int2(0, 0), size - 1);
        float4 s = tex(pc.src).Load(int3(q, 0));
        float w = saturate(abs(s.a) - r + 1.0);
        if (s.a > center.a) w *= saturate(abs(center.a) - r + 1.0);
        sum += s.rgb * w;
        wsum += w;
    }
    return float4(sum / wsum, abs(center.a));
}

// Full resolution: the sharp image blended with the blurred one by the
// pixel's CoC (or the half-res neighbourhood's, for spreading foreground).
[shader("fragment")]
float4 fs_dof_composite(FullscreenOut i) : SV_Target {
    int2 px = int2(i.pos.xy);
    float3 sharp = tex(pc.src).Load(int3(px, 0)).rgb;
    float depth = tex(pc.aux2).Load(int3(px, 0)).r;
    float2 uv = i.uv;
    float coc = depth >= 1.0 ? abs(coc_px(1e5)) : abs(coc_px(view_depth_at(uv, depth)));
    float4 blur = tex(pc.aux).SampleLevel(smp(pc.sampler), uv, 0);
    float t = saturate(max(coc, blur.a * 2.0) - 0.75);
    return float4(lerp(sharp, blur.rgb, t), 1.0);
}

// ---- motion blur ----------------------------------------------------------------------------
// Per-pixel motion: moving zones' motion vectors where there are any (the
// velocity target), elsewhere reprojecting the depth with the previous
// frame's view-projection (camera motion), scaled by the shutter (p0, fraction of a frame) and capped at p1
// pixels; 12 taps centred on the pixel, skipping taps much closer to the
// camera than it (no foreground smeared over the background).

[shader("fragment")]
float4 fs_motion_blur(FullscreenOut i) : SV_Target {
    int2 px = int2(i.pos.xy);
    float3 c = tex(pc.src).Load(int3(px, 0)).rgb;
    float depth = tex(pc.aux).Load(int3(px, 0)).r;
    float4x4 inv_vp = load_mat(pc.view, VIEW_INV_UNJIT_VP);
    float2 ndc = (float2(px) + 0.5) * pc.dst_texel * 2.0 - 1.0;
    // background pixels move like a point far away
    float2 vel;
    // out_buf (PostPush.aux3): the moving zones' motion vectors
    float2 mv = pc.out_buf != 0xffffffffu ? tex(pc.out_buf).Load(int3(px, 0)).rg : float2(1e5, 1e5);
    if (mv.x < 30000.0) {
        vel = -mv * 0.5 / pc.dst_texel; // previous - current NDC -> pixels moved this frame
    } else {
        float4 w = mat_point(inv_vp, float3(ndc, min(depth, 0.99999)));
        float4 prev = mat_point(load_mat(pc.view, VIEW_PREV_VP), w.xyz / w.w);
        if (prev.w <= 1e-6) return float4(c, 1.0);
        vel = (ndc - prev.xy / prev.w) * 0.5 / pc.dst_texel; // pixels this frame
    }
    vel *= pc.p0;
    float len = length(vel);
    if (len < 0.5) return float4(c, 1.0);
    vel *= min(len, pc.p1) / len;
    float lin = depth;
    float3 sum = c;
    float wsum = 1.0;
    float n = ign(i.pos.xy, pc.frame) - 0.5;
    for (int k = 0; k < 12; k++) {
        float t = (float(k) + 0.5 + n) / 12.0 - 0.5;
        float2 q = (float2(px) + 0.5 + vel * t) * pc.dst_texel;
        float sd = depth_at(pc.aux, q, 1.0 / pc.dst_texel);
        float wt = sd + 0.002 < lin ? 0.0 : 1.0; // a nearer surface does not smear onto this one
        sum += tex(pc.src).SampleLevel(smp(pc.sampler), q, 0).rgb * wt;
        wsum += wt;
    }
    return float4(sum / wsum, 1.0);
}
