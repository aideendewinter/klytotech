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

// ---- celestial skies ----
// Suns, moons and stars of a celestial sky (render.h KlySkyCelestial): the
// bodies buffer holds 12 float4 a body (render_frame.c
// render_view_celestial), the star catalogue a grid of cube cells
// (render_celestial.c).

static const float CEL_PI = 3.14159265;

uint cel_hash(uint a, uint b) {
    uint h = a * 0x9e3779b9u ^ (b + 0x7f4a7c15u) * 0x85ebca6bu;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return h;
}
float cel_unit(uint h) { return float(h >> 8) / 16777216.0; }

// The angle between unit vectors, accurate when it is tiny.
float cel_angle(float3 a, float3 b) { return atan2(length(cross(a, b)), dot(a, b)); }

// Cube face and face coordinates (-1..1) of a direction (render_celestial.c cube_cell).
uint cel_face(float3 d, out float2 uv) {
    float3 a = abs(d);
    if (a.x >= a.y && a.x >= a.z) {
        uv = d.yz / a.x;
        return d.x >= 0.0 ? 0u : 1u;
    }
    if (a.y >= a.z) {
        uv = d.xz / a.y;
        return d.y >= 0.0 ? 2u : 3u;
    }
    uv = d.xy / a.z;
    return d.z >= 0.0 ? 4u : 5u;
}

// A direction on cube face f at face coordinates uv.
float3 cel_face_dir(uint f, float2 uv) {
    float s = (f & 1u) != 0 ? -1.0 : 1.0;
    if (f < 2u) return normalize(float3(s, uv.x, uv.y));
    if (f < 4u) return normalize(float3(uv.x, s, uv.y));
    return normalize(float3(uv.x, uv.y, s));
}

float3 cel_star_colour(float bv) {
    float t = clamp(bv, -0.4, 2.0);
    float3 blue = float3(0.72, 0.82, 1.2), white = float3(1.0, 0.98, 0.95), red = float3(1.2, 0.82, 0.55);
    return t < 0.4 ? lerp(blue, white, saturate((t + 0.3) / 0.7)) : lerp(white, red, saturate((t - 0.4) / 1.2));
}

// One star of magnitude m at angle a from the pixel (pixel angle px).
float3 cel_star(float a, float px, float m, float bv, float bright, float twinkle, uint id, float t, float low) {
    float sig = px * 0.8;
    if (a > sig * 3.0) return float3(0, 0, 0);
    float w = exp(-(a * a) / (sig * sig));
    float tw = 1.0 + twinkle * (0.5 + 1.5 * low) * 0.5 * sin(t * (6.0 + 9.0 * cel_unit(cel_hash(id, 3u))) + 6.2831 * cel_unit(cel_hash(id, 7u)));
    return cel_star_colour(bv) * (bright * 0.15 * pow(10.0, -0.4 * m) * w * max(tw, 0.0));
}

float3 cel_stars(uint view, float3 dir, float px) {
    RWByteAddressBuffer vb = buf(view);
    uint flags = vb.Load(VIEW_CELESTIAL + 12);
    float4 st = asfloat(vb.Load4(VIEW_STARS));
    float3 r0 = asfloat(vb.Load4(VIEW_STAR_ROT).xyz), r1 = asfloat(vb.Load4(VIEW_STAR_ROT + 16).xyz),
           r2 = asfloat(vb.Load4(VIEW_STAR_ROT + 32).xyz);
    float3 sd = normalize(r0 * dir.x + r1 * dir.y + r2 * dir.z); // world -> star frame
    float t = asfloat(vb.Load(VIEW_TIME));
    float low = 1.0 - saturate(dir.y);
    float3 c = float3(0, 0, 0);
    float2 uv;
    uint face = cel_face(sd, uv);
    if ((flags & VIEW_CEL_CATALOGUE) != 0) {
        uint4 grid = vb.Load4(VIEW_STAR_GRID);
        RWByteAddressBuffer gb = buf(grid.x);
        uint G = grid.y;
        int2 cell = clamp(int2(floor((uv * 0.5 + 0.5) * float(G))), int2(0, 0), int2(int(G) - 1, int(G) - 1));
        uint ci = face * G * G + uint(cell.y) * G + uint(cell.x);
        uint head = ((6u * G * G + 1u) + 3u) & ~3u;
        uint a = gb.Load(ci * 4), b = min(gb.Load(ci * 4 + 4), a + 96u);
        for (uint k = a; k < b; k++) {
            float4 s0 = asfloat(gb.Load4((head + k * 8u) * 4));
            if (s0.w > st.y) continue;
            float bv = asfloat(gb.Load((head + k * 8u + 4u) * 4));
            c += cel_star(cel_angle(sd, s0.xyz), px, s0.w, bv, st.x, st.z, k, t, low);
        }
    }
    if ((flags & VIEW_CEL_PROCEDURAL) != 0) {
        const uint G = 160u;
        uint seed = uint(st.w);
        int2 cell = int2(floor((uv * 0.5 + 0.5) * float(G)));
        for (int y = -1; y <= 1; y++) {
            for (int x = -1; x <= 1; x++) {
                int2 cc = cell + int2(x, y);
                if (any(cc < 0) || any(cc >= int(G))) continue;
                uint id = (face * G + uint(cc.y)) * G + uint(cc.x);
                uint h = cel_hash(id, seed);
                if (cel_unit(h) >= st.y) continue;
                float2 j = float2(cel_unit(cel_hash(h, 1u)), cel_unit(cel_hash(h, 2u))) * 0.8 + 0.1;
                float3 p = cel_face_dir(face, (float2(cc) + j) / float(G) * 2.0 - 1.0);
                float m = max(6.5 + 2.2 * log10(max(cel_unit(cel_hash(h, 3u)), 1e-4)), -1.5);
                float bv = lerp(-0.3, 1.7, pow(cel_unit(cel_hash(h, 4u)), 1.5));
                c += cel_star(cel_angle(sd, p), px, m, bv, st.x, st.z, id, t, low);
            }
        }
    }
    return c;
}

// The radius of a moon shape towards local direction d (celestial_shape.c
// kly_celestial_shape_radius): its radii from word `base` of s.
float cel_shape_radius(RWByteAddressBuffer s, uint base, float3 d) {
    const uint W = 64u, H = 32u;
    float l = max(length(d), 1e-6);
    float lon = atan2(d.x, d.z), lat = asin(clamp(d.y / l, -1.0, 1.0));
    float fx = lon / (2.0 * CEL_PI) * float(W) - 0.5, fy = clamp((lat / CEL_PI + 0.5) * float(H) - 0.5, 0.0, float(H - 1u));
    if (fx < 0.0) fx += float(W);
    // indices clamped: a degenerate direction (NaN) still reads inside the buffer
    int x0 = clamp(int(floor(fx)), 0, int(W) - 1), y0 = clamp(int(floor(fy)), 0, int(H) - 1);
    float tx = saturate(fx - floor(fx)), ty = saturate(fy - float(y0));
    int x1 = (x0 + 1) % int(W), y1 = min(y0 + 1, int(H) - 1);
    float a = asfloat(s.Load((base + uint(y0 * int(W) + x0)) * 4)), c = asfloat(s.Load((base + uint(y0 * int(W) + x1)) * 4));
    float e = asfloat(s.Load((base + uint(y1 * int(W) + x0)) * 4)), f = asfloat(s.Load((base + uint(y1 * int(W) + x1)) * 4));
    return lerp(lerp(a, c, tx), lerp(e, f, tx), ty);
}

// A moon over what is behind it: rgb its light, a its coverage.
float4 cel_moon(uint view, uint bb, uint i, float3 dir, float px) {
    RWByteAddressBuffer b = buf(bb);
    uint at = i * 192u;
    // the texture's index and the shape's first word (its radii follow
    // the bodies in this buffer; NONE: a sphere)
    uint albedo_tex = b.Load(at + 92), shape = b.Load(at + 108);
    float4 d0 = asfloat(b.Load4(at));
    float3 m = d0.xyz;
    float R = d0.w;
    float th = cel_angle(dir, m);
    if (th > R * 1.05 + px * 2.0 || dot(dir, m) <= 0.0) return float4(0, 0, 0, 0);
    float3 ax = asfloat(b.Load4(at + 64).xyz), ay = asfloat(b.Load4(at + 80).xyz), az = asfloat(b.Load4(at + 96).xyz);
    uint maria = uint(asfloat(b.Load(at + 76)));
    float D = 1.0 / max(sin(R), 1e-7);
    float ds = D * sin(th);
    float disc = 1.0 - ds * ds;
    float pxw = max(px * D, 1e-4); // a pixel at the moon, in moon radii
    float cover = saturate((1.0 - ds) / pxw + 0.5);
    float3 q = D * (dir * cos(th) - m); // the ray's closest approach to the centre
    float3 p, n;
    if (shape == 0xffffffffu) {
        if (cover <= 0.0) return float4(0, 0, 0, 0);
        p = q - dir * sqrt(max(disc, 0.0));
        n = normalize(p);
    } else {
        if (disc <= 0.0) return float4(0, 0, 0, 0);
        float h = sqrt(disc), s0 = -h, ds_ = 2.0 * h / 48.0;
        bool hit = false;
        float sa = s0, sb = s0;
        for (uint k = 0; k <= 48u; k++) {
            float sk = s0 + ds_ * float(k);
            float3 pk = q + dir * sk;
            float3 lk = float3(dot(pk, ax), dot(pk, ay), dot(pk, az));
            if (length(pk) <= cel_shape_radius(b, shape, lk)) {
                hit = true;
                sb = sk;
                sa = sk - ds_;
                break;
            }
        }
        if (!hit) return float4(0, 0, 0, 0);
        for (uint k = 0; k < 6u; k++) {
            float sm = 0.5 * (sa + sb);
            float3 pm = q + dir * sm;
            if (length(pm) <= cel_shape_radius(b, shape, float3(dot(pm, ax), dot(pm, ay), dot(pm, az)))) sb = sm;
            else sa = sm;
        }
        p = q + dir * sb;
        // the normal: the gradient of |p| - r(p) (finite differences)
        float e = 0.02;
        float3 g;
        for (uint k = 0; k < 3u; k++) {
            float3 o = float3(k == 0u ? e : 0.0, k == 1u ? e : 0.0, k == 2u ? e : 0.0);
            float3 pa = p + o, pb = p - o;
            float fa = length(pa) - cel_shape_radius(b, shape, float3(dot(pa, ax), dot(pa, ay), dot(pa, az)));
            float fb = length(pb) - cel_shape_radius(b, shape, float3(dot(pb, ax), dot(pb, ay), dot(pb, az)));
            g[k] = fa - fb;
        }
        n = normalize(g);
        cover = 1.0;
    }
    float3 lp = normalize(float3(dot(p, ax), dot(p, ay), dot(p, az)));
    float3 albedo = asfloat(b.Load4(at + 16).xyz);
    if (albedo_tex != 0xffffffffu) {
        uint4 misc = buf(view).Load4(VIEW_MISC);
        float2 tuv = float2(atan2(lp.x, lp.z) / (2.0 * CEL_PI) + 0.5, 0.5 - asin(clamp(lp.y, -1.0, 1.0)) / CEL_PI);
        albedo *= tex(albedo_tex).SampleLevel(smp(misc.y), tuv, 0).rgb * 2.0;
    } else {
        // seeded seas: darker, smoother patches, and a fine mottle
        uint seed = uint(asfloat(b.Load(at + 44)));
        float sea = 0.0;
        for (uint k = 0; k < min(maria, 12u); k++) {
            float z = cel_unit(cel_hash(seed, k * 4u)) * 2.0 - 1.0, a = cel_unit(cel_hash(seed, k * 4u + 1u)) * 2.0 * CEL_PI;
            float3 c = float3(sqrt(1.0 - z * z) * cos(a), z, sqrt(1.0 - z * z) * sin(a));
            float w = 0.80 + 0.15 * cel_unit(cel_hash(seed, k * 4u + 2u));
            sea = max(sea, smoothstep(w, w + 0.06, dot(lp, c)));
        }
        float2 nuv = float2(atan2(lp.x, lp.z), asin(clamp(lp.y, -1.0, 1.0))) * 3.0 + float2(seed % 97u, seed % 31u);
        float mottle = sky_fbm(nuv * 4.0);
        albedo *= (1.0 - 0.45 * sea) * (0.82 + 0.36 * mottle);
    }
    float3 c = float3(0, 0, 0);
    float mu = max(dot(n, -dir), 0.0);
    for (uint k = 0; k < 2u; k++) {
        float3 l = asfloat(b.Load4(at + 112 + k * 32).xyz);
        float3 lc = asfloat(b.Load4(at + 128 + k * 32).xyz);
        float mu0 = max(dot(n, l), 0.0);
        if (mu0 <= 0.0 || all(lc <= 0.0)) continue;
        float ls = 2.0 * mu0 / (mu0 + mu + 1e-4); // Lommel-Seeliger: the full moon's flat face
        c += lc * albedo * ((0.5 * mu0 + 0.5 * ls * mu0) / CEL_PI) * 1.6;
    }
    return float4(c, cover);
}

// The sun discs, moons and stars over the gradient and clouds (cover).
float3 celestial_sky(uint view, Sky s, float3 dir, float cover) {
    RWByteAddressBuffer vb = buf(view);
    uint4 cel = vb.Load4(VIEW_CELESTIAL);
    float px = max(length(fwidth(dir)), 2e-5);
    float above = smoothstep(-0.02, 0.02, dir.y);
    float3 behind = float3(0, 0, 0), glow = float3(0, 0, 0);
    if ((cel.w & (VIEW_CEL_CATALOGUE | VIEW_CEL_PROCEDURAL)) != 0 && dir.y > -0.02) behind = cel_stars(view, dir, px) * smoothstep(-0.02, 0.25, dir.y);
    float t = pow(1.0 - max(dir.y, 0.0), s.haze);
    for (uint i = 0; i < cel.y; i++) {
        uint at = i * 192u;
        RWByteAddressBuffer b = buf(cel.x);
        float4 d0 = asfloat(b.Load4(at)), d1 = asfloat(b.Load4(at + 16));
        if (d1.w > 0.5) {
            float4 m = cel_moon(view, cel.x, i, dir, px);
            behind = lerp(behind, m.rgb, m.a);
            continue;
        }
        float4 d2 = asfloat(b.Load4(at + 32)), d3 = asfloat(b.Load4(at + 48));
        float a = cel_angle(dir, d0.xyz), R = d0.w;
        float mu = dot(dir, d0.xyz);
        if (dot(d0.xyz, s.sun) < 0.99999) glow += d3.rgb * (glow_lobe(d3.w, mu) * (0.35 + 0.65 * t));
        float r = a / R;
        float edge = saturate((R - a) / px + 0.5);
        if (edge > 0.0) {
            float rr = min(r, 1.0);
            float z = sqrt(1.0 - rr * rr);
            float limb = 1.0 - d2.x * (1.0 - z);
            float spot = 1.0;
            if (d2.z > 0.0) {
                float3 t1 = normalize(cross(d0.xyz, abs(d0.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0)));
                float3 t2 = cross(d0.xyz, t1);
                float2 q = float2(dot(dir, t1), dot(dir, t2)) / max(R, 1e-6);
                float2 sp = q / (0.35 + z) * 3.0 + float2(d2.w * 0.013, d2.w * 0.029);
                spot = 1.0 - 0.8 * d2.z * smoothstep(0.66, 0.74, sky_fbm(sp));
            }
            behind = lerp(behind, d1.rgb * (limb * spot), edge);
        }
        if (d2.y > 0.0 && r > 1.0) behind += d1.rgb * (d2.y * 0.01 * exp(-(r - 1.0) * 2.0) / r);
    }
    return glow * (1.0 - 0.5 * cover) + behind * (above * (1.0 - cover));
}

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
    if (s.model) {
        float cover;
        float3 c = sky_eval_cover(s, dir, true, 1.0, cover);
        if ((vb.Load(VIEW_CELESTIAL + 12) & VIEW_CEL_SKY) != 0) c += celestial_sky(pc.view, s, dir, cover);
        return float4(c, 1.0);
    }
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
