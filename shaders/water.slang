// Water: the endless ocean (a camera-centred polar grid displaced by
// Gerstner waves) and water volumes (a grid over a box's top), shaded with
// depth colour, screen-space refraction and reflection, the sky, the sun's
// glint, crest and shore foam, and haze towards the horizon; seen from
// below, Snell's window. fs_copy copies the lit image and depth the water
// reads; fs_underwater fogs the view when the camera is under a surface.
// Layouts match engine/water/water_render.c.
import bindless;
import render_common;
import lighting;

struct WaterPush {
    uint consts;  // WaterConsts buffer
    uint view;    // the renderer's view constants
    uint scene;   // the lit image before the water (HDR)
    uint depth;   // its depth (R32F copy of the depth buffer)
    uint body;    // 0xffffffff: the ocean; else a volume's index
    uint flags;   // 1: the camera is under water
    uint sampler; // linear clamp
    uint pad;
};
[[vk::push_constant]] ConstantBuffer<WaterPush> pc;

static const uint NONE = 0xffffffffu;

// WaterConsts (water_render.c): byte offsets.
static const uint C_OCEAN = 0;    // level (camera-relative y), inner ring spacing, ring growth, last ring radius
static const uint C_GRID = 16;    // rings, segments, grid centre x, z (camera-relative)
static const uint C_TIME = 32;    // ripple time, wind x, z, wave count
static const uint C_RIPPLE = 48;  // camera xz wrapped for ripple noise, far distance, horizon haze distance
static const uint C_UNDER = 64;   // underwater: deep rgb, extinction per metre
static const uint C_WAVES = 80;   // 12 x (dir x, dir z, k, amplitude), (steepness, phase, fade distance, 0)
static const uint C_LOOK = 464;   // ocean look: shallow rgb + clarity, deep rgb + foam, shore foam, refraction, ripples
static const uint C_BODIES = 512; // 32 x 80 bytes: centre xyz + half x, half z, cos, sin, depth, look (3 x float4)
static const uint BODY_SIZE = 80;
static const uint BODY_GRID = 32;

float4 c4(uint off) { return asfloat(buf(pc.consts).Load4(off)); }

struct WaterVsOut {
    float4 pos : SV_Position;
    float3 world;  // camera-relative surface point
    float2 rest;   // the undisplaced grid point (camera-relative xz)
    float fade;    // waves' share (1 near, 0 far)
};

struct Look {
    float3 shallow, deep;
    float clarity, foam, shore, refraction, ripples;
};

Look load_look(uint off) {
    float4 a = c4(off), b = c4(off + 16), c = c4(off + 32);
    Look l;
    l.shallow = a.rgb;
    l.clarity = max(a.w, 0.05);
    l.deep = b.rgb;
    l.foam = b.w;
    l.shore = c.x;
    l.refraction = c.y;
    l.ripples = c.z;
    return l;
}

// ---- waves ----------------------------------------------------------------------------

float wave_fade(float dist, float fade_dist) { return saturate(1.0 - dist / max(fade_dist, 1.0)); }

// Gerstner displacement of the rest point p (camera-relative xz).
float3 gerstner(float2 p, float dist) {
    uint n = uint(c4(C_TIME).w);
    float3 d = float3(0, 0, 0);
    for (uint i = 0; i < n; i++) {
        float4 a = c4(C_WAVES + i * 32), b = c4(C_WAVES + i * 32 + 16);
        float amp = a.w * wave_fade(dist, b.z);
        float th = a.z * dot(a.xy, p) + b.y;
        float s = sin(th), c = cos(th);
        d.x += b.x * amp * a.x * c;
        d.z += b.x * amp * a.y * c;
        d.y += amp * s;
    }
    return d;
}

// The wave normal at the rest point and how folded the surface is.
float3 gerstner_normal(float2 p, float dist, out float crest) {
    uint n = uint(c4(C_TIME).w);
    float3 nn = float3(0, 1, 0);
    for (uint i = 0; i < n; i++) {
        float4 a = c4(C_WAVES + i * 32), b = c4(C_WAVES + i * 32 + 16);
        float amp = a.w * wave_fade(dist, b.z);
        float th = a.z * dot(a.xy, p) + b.y;
        float wa = a.z * amp;
        float s = sin(th), c = cos(th);
        nn.x -= a.x * wa * c;
        nn.z -= a.y * wa * c;
        nn.y -= b.x * wa * s;
    }
    crest = saturate(1.0 - nn.y);
    return normalize(nn);
}

// ---- ripples: value noise with a 256-cell period, its gradient bends the normal ----

float r_hash(int2 p) {
    uint h = uint(p.x & 255) * 0x8da6b343u ^ uint(p.y & 255) * 0xd8163841u;
    h = (h ^ (h >> 15)) * 0x2c1b3c6du;
    h = (h ^ (h >> 12)) * 0x297a2d39u;
    return float(h >> 8) / 16777216.0;
}

// value and gradient
float3 r_noise(float2 p) {
    float2 i = floor(p), f = p - i;
    float2 u = f * f * (3.0 - 2.0 * f), du = 6.0 * f * (1.0 - f);
    int2 c = int2(i);
    float a = r_hash(c), b = r_hash(c + int2(1, 0)), d = r_hash(c + int2(0, 1)), e = r_hash(c + int2(1, 1));
    float v = lerp(lerp(a, b, u.x), lerp(d, e, u.x), u.y);
    float2 g = du * float2(lerp(b - a, e - d, u.y), lerp(d - a, e - b, u.x));
    return float3(v, g);
}

// The slope ripples add at a camera-relative point (world-anchored through
// the wrapped camera position).
float2 ripple_slope(float2 p, float strength, float dist) {
    if (strength <= 0.0) return float2(0, 0);
    float4 t = c4(C_TIME), rp = c4(C_RIPPLE);
    float2 w = rp.xy + p;
    float2 drift = t.yz * 0.08 * t.x;
    // scales 0.5, 2 and 4 cells a metre: every octave repeats within the
    // 512 m the camera position is wrapped at
    float3 n1 = r_noise(w * 2.0 - drift);
    float3 n2 = r_noise(w * 4.0 + drift.yx * 1.3 + 31.0);
    float3 n3 = r_noise(w * 0.5 + drift * 0.4 + 7.0);
    float2 s = n1.yz * 0.10 * 2.0 + n2.yz * 0.05 * 4.0 + n3.yz * 0.10 * 0.5;
    return s * strength * saturate(1.0 - dist / 250.0);
}

// ---- vertex shaders ----------------------------------------------------------------------

[shader("vertex")]
WaterVsOut vs_ocean(uint vid: SV_VulkanVertexID) {
    float4 oc = c4(C_OCEAN), gr = c4(C_GRID);
    uint segs = uint(gr.y), rings = uint(gr.x);
    uint quad = vid / 6, corner = vid % 6;
    uint ring = quad / segs, seg = quad % segs;
    // two triangles: (r, s) (r+1, s) (r+1, s+1) / (r, s) (r+1, s+1) (r, s+1)
    uint dr = (corner == 1 || corner == 2 || corner == 4) ? 1u : 0u;
    uint ds = (corner == 2 || corner == 4 || corner == 5) ? 1u : 0u;
    uint ri = ring + dr, si = (seg + ds) % segs;
    float radius;
    if (ri >= rings) radius = 1.0e6; // the skirt to the horizon
    else radius = oc.y * (pow(oc.z, float(ri)) - 1.0) / max(oc.z - 1.0, 1e-4);
    float ang = float(si) * (6.28318530718 / float(segs));
    float2 rest = gr.zw + float2(cos(ang), sin(ang)) * radius;
    float dist = length(rest);
    float3 d = ri >= rings ? float3(0, 0, 0) : gerstner(rest, dist);
    WaterVsOut o;
    o.world = float3(rest.x + d.x, oc.x + d.y, rest.y + d.z);
    o.rest = rest;
    o.fade = 1.0;
    float4 clip = view_project(load_view(pc.view), o.world);
    // the skirt stays in front of the far plane (the sky is behind it)
    if (clip.w > 0.0) clip.z = min(clip.z, clip.w * 0.999995);
    o.pos = clip;
    return o;
}

[shader("vertex")]
WaterVsOut vs_body(uint vid: SV_VulkanVertexID) {
    uint base = C_BODIES + pc.body * BODY_SIZE;
    float4 b0 = c4(base), b1 = c4(base + 16);
    uint quad = vid / 6, corner = vid % 6;
    uint qx = quad % BODY_GRID, qz = quad / BODY_GRID;
    uint dx = (corner == 1 || corner == 2 || corner == 4) ? 1u : 0u;
    uint dz = (corner == 2 || corner == 4 || corner == 5) ? 1u : 0u;
    float2 uv = float2(float(qx + dx), float(qz + dz)) / float(BODY_GRID) * 2.0 - 1.0;
    float2 l = uv * float2(b0.w, b1.x);
    float2 r = float2(l.x * b1.y - l.y * b1.z, l.x * b1.z + l.y * b1.y);
    WaterVsOut o;
    o.world = float3(b0.x + r.x, b0.y, b0.z + r.y);
    o.rest = o.world.xz;
    o.fade = 0.0;
    o.pos = view_project(load_view(pc.view), o.world);
    return o;
}

// ---- shading ---------------------------------------------------------------------------

// View depth (metres in front of the eye) of a pixel of the depth copy;
// 1e5 where nothing was drawn (the sky).
float scene_view_depth(float2 uv) {
    RWByteAddressBuffer vb = buf(pc.view);
    float4 screen = asfloat(vb.Load4(VIEW_SCREEN));
    int2 px = clamp(int2(uv * screen.xy), int2(0, 0), int2(screen.xy) - 1);
    float d = tex(pc.depth).Load(int3(px, 0)).r;
    if (d >= 1.0) return 1.0e5;
    return -view_position(load_mat(pc.view, VIEW_INV_PROJ), uv, d).z;
}

float3 scene_color(float2 uv) { return tex(pc.scene).SampleLevel(smp(pc.sampler), uv, 0).rgb; }

float2 project_uv(float3 world, out float view_z) {
    float4 c = view_project(load_view(pc.view), world);
    view_z = -mat_point(load_mat(pc.view, VIEW_VIEW), world).z;
    float2 ndc = c.xy / max(c.w, 1e-5);
    return ndc * 0.5 + 0.5;
}

// A short screen-space march along the reflection: the scene's colour where
// the ray passes behind what the depth copy holds, with how sure the hit is.
float4 ssr(float3 world, float3 r) {
    if (r.y < 0.02) return float4(0, 0, 0, 0);
    float step = 0.6;
    float3 p = world;
    for (uint i = 0; i < 16; i++) {
        p += r * step;
        step *= 1.35;
        float vz;
        float2 uv = project_uv(p, vz);
        if (any(uv < 0.0) || any(uv > 1.0) || vz <= 0.0) return float4(0, 0, 0, 0);
        float sd = scene_view_depth(uv);
        if (sd < vz && vz - sd < step * 2.5 + 0.5 && sd < 1.0e4) {
            float2 e = min(uv, 1.0 - uv);
            float edge = saturate(min(e.x, e.y) * 8.0);
            return float4(scene_color(uv), edge * saturate(1.0 - float(i) / 16.0));
        }
    }
    return float4(0, 0, 0, 0);
}

// Light the water scatters back: the deep colour lit by the sky and sun.
float3 scatter_light(uint view, float3 deep) {
    ViewData v = load_view(view);
    float3 amb = sky_ambient(view, float3(0, 1, 0));
    return deep * (amb + v.sun_color.rgb * saturate(v.sun_dir.y) * 0.5);
}

float foam_pattern(float2 p, float t) {
    float a = r_noise(p + float2(t * 0.05, 0)).x;
    float b = r_noise(p * 2.0 - float2(0, t * 0.07) + 17.0).x;
    return saturate(a * 0.65 + b * 0.35);
}

[shader("fragment")]
float4 fs_water(WaterVsOut i, bool front: SV_IsFrontFace) : SV_Target {
    RWByteAddressBuffer vb = buf(pc.view);
    float3 eye = asfloat(vb.Load4(VIEW_EYE).xyz);
    float4 screen = asfloat(vb.Load4(VIEW_SCREEN));
    float2 uv = i.pos.xy * screen.zw;
    bool ocean = pc.body == NONE;
    Look look = load_look(ocean ? C_LOOK : C_BODIES + pc.body * BODY_SIZE + 32);
    float3 to_eye = eye - i.world;
    float dist = length(to_eye);
    float3 v = to_eye / max(dist, 1e-4);
    float crest = 0.0;
    float3 n = ocean ? gerstner_normal(i.rest, length(i.rest), crest) : float3(0, 1, 0);
    float2 slope = ripple_slope(i.world.xz, look.ripples, dist);
    n = normalize(float3(n.x - slope.x, n.y, n.z - slope.y));
    float view_z = -mat_point(load_mat(pc.view, VIEW_VIEW), i.world).z;
    ViewData vd = load_view(pc.view);
    float3 sun = vd.sun_dir.xyz, sun_col = vd.sun_color.rgb;
    float t = c4(C_TIME).x;
    float3 scatter = scatter_light(pc.view, look.deep);
    float3 ext = (float3(1, 1, 1) - saturate(look.shallow) * 0.85) * (3.0 / look.clarity);

    if (!front && (pc.flags & 1u) != 0) {
        // from below: the sky inside Snell's window, the deep colour outside it
        float3 nd = -n;
        float3 tr = refract(-v, nd, 1.33);
        float3 c;
        if (dot(tr, tr) < 1e-4) {
            c = scatter;
        } else {
            Sky s = load_sky(pc.view);
            c = s.model ? sky_eval(s, normalize(tr), true, 1.0) : sky_specular(pc.view, normalize(tr), 0.05, sky_ambient(pc.view, float3(0, 1, 0)));
            float fr = 0.02 + 0.98 * pow(1.0 - saturate(dot(v, nd)), 5.0);
            c = lerp(c, scatter, fr);
        }
        return float4(c, 1.0);
    }
    if (dot(n, v) < 0.02) n = normalize(n + v * (0.02 - dot(n, v)));

    // what is below, and how much water the view crosses to reach it
    float scene_z = scene_view_depth(uv);
    float through = max(scene_z - view_z, 0.0) * dist / max(view_z, 1e-3);
    float vertical = through * saturate(v.y + 0.05);
    float2 ruv = uv + n.xz * (look.refraction * 0.05) * saturate(through * 0.5) / max(1.0, view_z * 0.05);
    float rz = scene_view_depth(ruv);
    if (rz < view_z || any(ruv < 0.0) || any(ruv > 1.0)) ruv = uv; // something above the water there
    else through = max(rz - view_z, 0.0) * dist / max(view_z, 1e-3);
    float3 below = scene_color(ruv);
    float3 T = exp(-ext * min(through, 1.0e3));
    float3 water = below * T + scatter * (float3(1, 1, 1) - T);
    // a touch of the shallow colour where the bottom shows
    water = lerp(water, water * (look.shallow * 1.6 + 0.2), saturate(1.0 - T.g) * 0.25);

    // reflection: the scene where the march finds it, else the sky
    float3 r = reflect(-v, n);
    r.y = abs(r.y);
    float3 hemi = sky_ambient(pc.view, n);
    float3 env = sky_specular(pc.view, r, 0.04, hemi);
    float4 sr = ssr(i.world, r);
    env = lerp(env, sr.rgb, sr.a);
    float ndv = saturate(dot(n, v));
    float fres = (0.02 + 0.98 * pow(1.0 - ndv, 5.0)) * saturate(through * 3.0 + 0.1);
    float3 c = lerp(water, env, fres);

    // the sun's glint
    float shadow = sun_shadow(pc.view, i.world, n, view_z);
    float3 h = normalize(sun + v);
    float nh = saturate(dot(n, h));
    float spec = pow(nh, 900.0) * 60.0 + pow(nh, 120.0) * 1.5;
    c += sun_col * spec * shadow * fres * 4.0 * saturate(sun.y * 4.0);

    // foam on crests and where the water is shallow
    float foam = 0.0;
    float2 fp = (c4(C_RIPPLE).xy + i.world.xz);
    if (ocean && look.foam > 0.0) foam = smoothstep(0.22, 0.55, crest) * look.foam * foam_pattern(fp * 0.5, t);
    if (look.shore > 0.0) {
        float band = 1.0 - saturate(vertical / look.shore);
        float lines = 0.5 + 0.5 * sin(vertical / look.shore * 9.0 - t * 1.4);
        foam = max(foam, band * band * smoothstep(0.35, 0.75, foam_pattern(fp, t) * 0.7 + lines * 0.45));
    }
    float3 foam_lit = float3(0.9, 0.93, 0.95) * (sun_col * saturate(dot(n, sun)) * shadow + sky_ambient(pc.view, float3(0, 1, 0)));
    c = lerp(c, foam_lit, saturate(foam));

    // haze towards the horizon, so the far sea meets the sky
    if (ocean) {
        float haze_d = c4(C_RIPPLE).w;
        float hz = saturate(1.0 - exp(-dist / max(haze_d, 1.0)));
        Sky s = load_sky(pc.view);
        float3 dir = normalize(float3(-v.x, 0.0, -v.z));
        float3 horizon = s.model ? sky_eval(s, dir, false, 0.0) : sky_specular(pc.view, dir, 0.3, hemi);
        c = lerp(c, horizon, hz * hz);
    }
    return float4(c, 1.0);
}

// ---- copy and underwater fog -----------------------------------------------------------

struct CopyOut {
    float4 color : SV_Target0;
    float4 depth : SV_Target1;
};

[shader("vertex")]
FullscreenOut vs_full(uint vid: SV_VulkanVertexID) { return fullscreen_vertex(vid, 0.0); }

[shader("fragment")]
CopyOut fs_copy(FullscreenOut i) {
    int3 px = int3(int2(i.pos.xy), 0);
    CopyOut o;
    o.color = float4(tex(pc.scene).Load(px).rgb, 1.0);
    o.depth = float4(tex(pc.depth).Load(px).r, 0, 0, 1);
    return o;
}

// Under a surface: the view fogged with the water's scattered colour by
// distance (premultiplied over the image).
[shader("fragment")]
float4 fs_underwater(FullscreenOut i) : SV_Target {
    RWByteAddressBuffer vb = buf(pc.view);
    float4 screen = asfloat(vb.Load4(VIEW_SCREEN));
    int2 px = int2(i.pos.xy);
    float d = tex(pc.depth).Load(int3(px, 0)).r;
    float2 uv = (float2(px) + 0.5) * screen.zw;
    float dist = 1.0e4;
    if (d < 1.0) dist = length(view_position(load_mat(pc.view, VIEW_INV_PROJ), uv, d));
    float4 u = c4(C_UNDER);
    float a = 1.0 - exp(-dist * u.w);
    float3 col = scatter_light(pc.view, u.rgb);
    return float4(col * a, a);
}
