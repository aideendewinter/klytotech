// Lighting shared by the FULL path: lights, PBR BRDF (GGX + Smith +
// Schlick, Lambert diffuse), cascaded sun shadows and the point/spot shadow
// atlas (PCF built from gathers, so no comparison samplers are needed),
// and the procedural sky the ambient and reflections come from.
//
// Light units: colours are radiance scaled so that a white Lambertian
// surface facing a light of colour c reflects c (the 1/pi of the BRDF is
// folded into the light).
module lighting;

import bindless;
import render_common;

public static const float PI = 3.14159265;

// RenderGpuLight (render_internal.h): 64 bytes.
public struct Light {
    public float3 pos;
    public float range;
    public float3 color;
    public uint type; // 0 point, 1 spot
    public float3 dir;
    public float cos_outer;
    public float cos_inner;
    public int shadow_tile; // first tile in the local shadow atlas, -1 = none
};

public Light load_light(uint buffer, uint index) {
    RWByteAddressBuffer b = buf(buffer);
    uint at = index * 64;
    float4 a = asfloat(b.Load4(at));
    float4 c = asfloat(b.Load4(at + 16));
    float4 d = asfloat(b.Load4(at + 32));
    uint4 e = b.Load4(at + 48);
    Light l;
    l.pos = a.xyz;
    l.range = a.w;
    l.color = c.xyz;
    l.type = asuint(c.w);
    l.dir = d.xyz;
    l.cos_outer = d.w;
    l.cos_inner = asfloat(e.x);
    l.shadow_tile = int(e.y);
    return l;
}

// ---- BRDF ----

public float d_ggx(float ndh, float a) {
    float a2 = a * a;
    float d = ndh * ndh * (a2 - 1.0) + 1.0;
    return a2 / (PI * d * d);
}

public float v_smith(float ndv, float ndl, float a) {
    float a2 = a * a;
    float gv = ndl * sqrt(ndv * ndv * (1.0 - a2) + a2);
    float gl = ndv * sqrt(ndl * ndl * (1.0 - a2) + a2);
    return 0.5 / max(gv + gl, 1e-5);
}

public float3 f_schlick(float3 f0, float vdh) {
    float f = pow(1.0 - vdh, 5.0);
    return f0 + (1.0 - f0) * f;
}

public struct Surface {
    public float3 albedo;  // diffuse colour
    public float3 f0;      // specular reflectance at normal incidence
    public float alpha;    // roughness^2
    public float3 n;
    public float3 v;
    public float wrap;     // 0..1: diffuse wraps past the terminator, warm-tinted (skin)
    public float toon;     // >= 2: diffuse quantised into soft bands; 0 = off
    public uint ramp;      // diffuse ramp texture (x = diffuse response), 0xffffffff = none
    public uint ramp_sampler;
};

// Diffuse response of a stylized surface for n.l (wrap and toon bands);
// `scatter` is the part of it that comes from wrapping.
float stylized_ndl(Surface s, float ndl_raw, out float scatter) {
    float ndl = saturate(ndl_raw);
    float d = s.wrap > 0.0 ? saturate((ndl_raw + s.wrap) / (1.0 + s.wrap)) : ndl;
    scatter = saturate(d - ndl);
    if (s.toon >= 2.0) {
        float q = d * s.toon, f = floor(q);
        d = (f + smoothstep(0.42, 0.58, q - f)) / s.toon;
    }
    return d;
}

// Reflected radiance from a light with radiance `radiance` along l.
public float3 shade(Surface s, float3 l, float3 radiance) {
    float ndl_raw = dot(s.n, l);
    float scatter;
    float ndl_d = stylized_ndl(s, ndl_raw, scatter);
    if (ndl_d <= 0.0) return float3(0);
    float ndl = saturate(ndl_raw);
    float3 h = normalize(s.v + l);
    float ndv = max(dot(s.n, s.v), 1e-4);
    float ndh = saturate(dot(s.n, h));
    float vdh = saturate(dot(s.v, h));
    float3 f = f_schlick(s.f0, vdh);
    float3 spec = ndl > 0.0 ? f * (d_ggx(ndh, s.alpha) * v_smith(max(ndv, 1e-4), max(ndl, 1e-4), s.alpha) * PI) : float3(0);
    // light wrapping past the terminator picks up a warm tint, as light
    // scattered under skin would; it scales with the albedo, so it reads
    // the same at every skin tone
    float3 diff = (1.0 - f) * s.albedo * lerp(float3(1.0, 1.0, 1.0), float3(1.0, 0.55, 0.42), saturate(scatter * 2.5));
    // a ramp texture maps the (wrapped, banded) response to a colour
    float3 resp = float3(ndl_d, ndl_d, ndl_d);
    if (s.ramp != 0xffffffffu) resp = tex(s.ramp).SampleLevel(smp(s.ramp_sampler), float2(saturate(ndl_d), 0.5), 0).rgb;
    return (diff * resp + spec * ndl) * radiance;
}

// Karis' analytic approximation of the split-sum environment BRDF.
public float3 env_brdf(float3 f0, float roughness, float ndv) {
    float4 c0 = float4(-1.0, -0.0275, -0.572, 0.022);
    float4 c1 = float4(1.0, 0.0425, 1.04, -0.04);
    float4 r = roughness * c0 + c1;
    float a004 = min(r.x * r.x, exp2(-9.28 * ndv)) * r.x + r.y;
    float2 ab = float2(-1.04, 1.04) * a004 + r.zw;
    return f0 * ab.x + ab.y;
}

// ---- Sky ----

// The plain sky of a view without a sky model: zenith colour, horizon
// brightening, ground below, sun disk and glow.
public float3 sky_radiance(float3 dir, float3 zenith, float3 ground, float3 sun_dir, float3 sun_color) {
    float3 horizon = lerp(zenith, float3(1.0, 1.0, 1.0) * max(luminance(zenith), 0.05) * 1.6, 0.35);
    float3 c;
    if (dir.y >= 0.0) c = lerp(horizon, zenith, pow(saturate(dir.y), 0.35));
    else c = lerp(horizon, ground, saturate(-dir.y * 6.0));
    float cd = dot(dir, sun_dir);
    c += sun_color * (pow(saturate(cd), 256.0) * 0.6 + pow(saturate(cd), 8.0) * 0.08);
    if (cd > 0.99995) c += sun_color * 40.0;
    return c;
}

// The procedural sky (KlySkyModel; engine/render/render_sky.c keeps a CPU
// copy of sky_gradient and of the cloud noise, which the ambient harmonics
// are projected from).
public struct Sky {
    public bool model;      // false: the plain sky (sky_radiance) and hemisphere ambient
    public float3 zenith, horizon, ground, disc, glow, sun;
    public float haze, sun_cos, glow_g, coverage, scale;
    public float3 cloud_lit, cloud_shade;
    public float2 offset;
};

public Sky load_sky(uint view) {
    RWByteAddressBuffer b = buf(view);
    Sky s;
    float4 z = asfloat(b.Load4(VIEW_SKY_ZENITH)), h = asfloat(b.Load4(VIEW_SKY_HORIZON));
    float4 g = asfloat(b.Load4(VIEW_SKY_GROUND)), d = asfloat(b.Load4(VIEW_SKY_SUN));
    float4 gl = asfloat(b.Load4(VIEW_SKY_GLOW)), cl = asfloat(b.Load4(VIEW_CLOUD_LIT));
    s.model = z.w > 0.5;
    s.zenith = z.rgb;
    s.horizon = h.rgb;
    s.haze = h.w;
    s.ground = g.rgb;
    s.sun_cos = g.w;
    s.disc = d.rgb;
    s.glow_g = d.w;
    s.glow = gl.rgb;
    s.coverage = gl.w;
    s.cloud_lit = cl.rgb;
    s.scale = max(cl.w, 1e-3);
    s.cloud_shade = asfloat(b.Load4(VIEW_CLOUD_SHADE).xyz);
    float4 off = asfloat(b.Load4(VIEW_CLOUD_OFFSET));
    s.offset = off.xy + off.zw; // zw: the camera's place (with cloud shadows)
    s.sun = load_view(view).sun_dir.xyz;
    if ((b.Load(VIEW_CELESTIAL + 12) & VIEW_CEL_SKY) != 0) s.sun = asfloat(b.Load4(VIEW_SKY_SUNDIR).xyz);
    return s;
}

// Normalised Henyey-Greenstein-like lobe: 1 towards the sun.
public float glow_lobe(float g, float mu) {
    float d = 1.0 + g * g - 2.0 * g * mu;
    return (1.0 - g) * (1.0 - g) * (1.0 - g) / (d * sqrt(d));
}

// Zenith-to-horizon gradient, Rayleigh-like brightening along the sun's
// axis, the Mie glow around the sun (strongest low in the sky) and the
// ground below the horizon.
public float3 sky_gradient(Sky s, float3 dir) {
    float h = max(dir.y, 0.0);
    float t = pow(1.0 - h, s.haze);
    float3 c = lerp(s.zenith, s.horizon, t);
    float mu = dot(dir, s.sun);
    c *= 0.85 + 0.15 * mu * mu;
    c += s.glow * (glow_lobe(s.glow_g, mu) * (0.35 + 0.65 * t));
    return lerp(c, s.ground, smoothstep(0.0, 0.12, -dir.y));
}

// Value noise with a 256-cell period (the drift wraps at it).
float sky_hash(int2 p) {
    uint h = uint(p.x & 255) * 0x8da6b343u ^ uint(p.y & 255) * 0xd8163841u;
    h = (h ^ (h >> 15)) * 0x2c1b3c6du;
    h = (h ^ (h >> 12)) * 0x297a2d39u;
    return float(h >> 8) / 16777216.0;
}

float sky_noise(float2 p) {
    float2 i = floor(p), f = p - i;
    f = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    int2 c = int2(i);
    float a = sky_hash(c), b = sky_hash(c + int2(1, 0)), d = sky_hash(c + int2(0, 1)), e = sky_hash(c + int2(1, 1));
    return lerp(lerp(a, b, f.x), lerp(d, e, f.x), f.y);
}

public float sky_fbm(float2 p) { return 0.65 * sky_noise(p) + 0.35 * sky_noise(p * 2.03 + float2(17.0, 31.0)); }

float sky_cover(float n, float coverage) {
    float th = 0.78 - 0.56 * coverage;
    return smoothstep(th - 0.10, th + 0.16, n) * saturate(coverage * 4.0);
}

// The painterly cloud layer over `behind` (the gradient): rgb colour, a
// cover. Lit from the sun's side (the noise a little towards the sun is
// thinner there), thin edges glow when the sun is behind them, far clouds
// melt into the haze.
public float4 sky_clouds(Sky s, float3 dir, float3 behind) {
    if (s.coverage <= 0.0 || dir.y <= 0.0) return float4(0, 0, 0, 0);
    float k = 1.5 / s.scale;
    float2 p = dir.xz / (dir.y + 0.12) * k + s.offset;
    float n = sky_fbm(p);
    float a = sky_cover(n, s.coverage) * smoothstep(0.0, 0.2, dir.y);
    if (a <= 0.0) return float4(0, 0, 0, 0);
    float n2 = sky_fbm(p + s.sun.xz * (0.35 * k));
    float lit = saturate(0.55 + (n - n2) * 3.0);
    float3 c = lerp(s.cloud_shade, s.cloud_lit, lit);
    c += s.glow * (glow_lobe(s.glow_g, dot(dir, s.sun)) * (1.0 - a) * 0.6);
    c = lerp(c, behind, pow(1.0 - dir.y, s.haze) * 0.5);
    return float4(c, a);
}

// The sky towards `dir`: the gradient, clouds weighted by `clouds` (0..1)
// and optionally the sun disc (dimmed behind clouds).
public float3 sky_eval(Sky s, float3 dir, bool disc, float clouds) {
    float cover;
    return sky_eval_cover(s, dir, disc, clouds, cover);
}

// sky_eval, and how much cloud covers the sky there (0..1).
public float3 sky_eval_cover(Sky s, float3 dir, bool disc, float clouds, out float cover) {
    float3 c = sky_gradient(s, dir);
    cover = 0.0;
    if (clouds > 0.0) {
        float4 cl = sky_clouds(s, dir, c);
        cover = cl.a * clouds;
        c = lerp(c, cl.rgb, cover);
    }
    if (disc) {
        float mu = dot(dir, s.sun);
        if (mu > s.sun_cos) c += s.disc * (smoothstep(s.sun_cos, lerp(s.sun_cos, 1.0, 0.35), mu) * (1.0 - cover * 0.92));
    }
    return c;
}

// Diffuse ambient a white Lambertian surface facing n reflects: the sky
// model's harmonics, or the hemisphere between ground and ambient.
public float3 sky_ambient(uint view, float3 n) {
    RWByteAddressBuffer b = buf(view);
    if (asfloat(b.Load(VIEW_SKY_ZENITH + 12)) > 0.5) {
        float x = n.x, y = n.y, z = n.z;
        float bs[9] = { 1.0, y, z, x, x * y, y * z, 3.0 * z * z - 1.0, x * z, x * x - y * y };
        float3 r = float3(0, 0, 0);
        for (uint i = 0; i < 9; i++) r += asfloat(b.Load4(VIEW_SKY_SH + i * 16).xyz) * bs[i];
        return max(r, 0.0);
    }
    float4 ground = asfloat(b.Load4(VIEW_GROUND));
    return lerp(ground.rgb, load_view(view).ambient.rgb, n.y * 0.5 + 0.5);
}

// Specular environment along the reflection r: the sky (its clouds fading
// out with roughness) towards smooth, the ambient towards rough. `hemi` is
// the surface's diffuse ambient (the plain sky's rough end).
public float3 sky_specular(uint view, float3 r, float roughness, float3 hemi) {
    Sky s = load_sky(view);
    if (s.model) return lerp(sky_ambient(view, r), sky_eval(s, r, false, saturate(1.0 - 2.0 * roughness)), 1.0 - roughness);
    float4 ground = asfloat(buf(view).Load4(VIEW_GROUND));
    float4 sky = asfloat(buf(view).Load4(VIEW_SKY));
    return lerp(hemi, sky_radiance(r, sky.rgb, ground.rgb, s.sun, float3(0, 0, 0)), 1.0 - roughness);
}

// ---- Shadows ----

// Shadow lookup with a bilinear-filtered comparison built from one gather:
// 1 = lit. `uv` in atlas texture coordinates, `size` the atlas size.
float pcf_gather(uint atlas, uint sampler, float2 uv, float2 size, float ref, float4 clamp_rect) {
    float2 p = uv * size - 0.5;
    float2 base = floor(p);
    float2 f = p - base;
    float2 at = clamp((base + 1.0) / size, clamp_rect.xy, clamp_rect.zw);
    float4 g = tex(atlas).GatherRed(smp(sampler), at);
    // gather order: (0,1), (1,1), (1,0), (0,0)
    float4 lit = float4(ref <= g.x ? 1.0 : 0.0, ref <= g.y ? 1.0 : 0.0, ref <= g.z ? 1.0 : 0.0, ref <= g.w ? 1.0 : 0.0);
    return lerp(lerp(lit.w, lit.z, f.x), lerp(lit.x, lit.y, f.x), f.y);
}

// The clouds' shadow on a camera-relative point for light from l: the
// sky's cloud pattern where the ray towards the light meets the cloud
// layer (sky_clouds maps directions to that layer), 1 = no shadow.
public float cloud_shadow(uint view, float3 world, float3 l) {
    RWByteAddressBuffer b = buf(view);
    float strength = asfloat(b.Load(VIEW_SKY_SUNDIR + 12));
    if (strength <= 0.0 || l.y <= 0.0) return 1.0;
    Sky s = load_sky(view);
    if (!s.model || s.coverage <= 0.0) return 1.0;
    float k = 1.5 / s.scale;
    float2 p = world.xz * (k * 0.001) + l.xz / (l.y + 0.12) * k + s.offset;
    float a = sky_cover(sky_fbm(p), s.coverage);
    return 1.0 - strength * a;
}

// Sun visibility from the cascade covering `view_depth` (and the clouds).
// World positions are camera-relative; n is the geometric normal (normal
// offset).
public float sun_shadow(uint view, float3 world, float3 n, float view_depth) {
    return sun_cascades(view, 0, world, n, view_depth) * cloud_shadow(view, world, load_view(view).sun_dir.xyz);
}

// The visibility from one set of sun cascades: 0 the view's sun's, 1 the
// second shadowed sun's (VIEW_SHADOW2: the same splits, to the right of
// the first set in the same atlas).
public float sun_cascades(uint view, uint set, float3 world, float3 n, float view_depth) {
    RWByteAddressBuffer b = buf(view);
    uint4 sh = b.Load4(VIEW_SHADOW);
    uint4 s2 = b.Load4(VIEW_SHADOW2); // x: the atlas holds two sets side by side, y: the second's count
    if (set == 1) sh.y = s2.x != 0 ? s2.y : 0;
    uint vp_at = set == 1 ? VIEW_CASCADE_VP2 : VIEW_CASCADE_VP;
    uint count = sh.y;
    if (count == 0) return 1.0;
    float4 params = asfloat(b.Load4(VIEW_SHADOW_PARAMS));
    float4 texel = asfloat(b.Load4(VIEW_LOCAL_PARAMS));
    uint4 misc = b.Load4(VIEW_MISC);
    uint c = 0;
    float4 clip;
    float2 uv;
    if (set == 0 && (b.Load(VIEW_EFFECTS + 12) & VIEW_FX_SHARED_CASCADES) != 0) {
        // Another view's cascades (reduced portal views): move into its
        // camera-relative space and take the first cascade that covers the
        // point, since the split depths belong to the other camera.
        world += asfloat(b.Load4(VIEW_SHADOW_OFFSET)).xyz;
        for (; c < count; c++) {
            clip = mat_point(load_mat(view, vp_at + c * 64), world + n * (texel[c] * 1.5));
            uv = clip.xy * 0.5 + 0.5;
            if (all(uv > 0.0) && all(uv < 1.0) && clip.z <= 1.0) break;
        }
        if (c >= count) return 1.0;
    } else {
        float4 far = asfloat(b.Load4(VIEW_CASCADE_FAR));
        while (c < count && view_depth > far[c]) c++;
        if (c >= count) return 1.0;
        clip = mat_point(load_mat(view, vp_at + c * 64), world + n * (texel[c] * 1.5));
        uv = clip.xy * 0.5 + 0.5;
        if (any(uv < 0.0) || any(uv > 1.0) || clip.z > 1.0) return 1.0;
    }
    uint cols = count > 1 ? 2 : 1, rows = count > 2 ? 2 : 1;
    float2 tile = float2(float(c % cols + (set == 1 ? cols : 0)), float(c / cols));
    float2 scale = float2(1.0 / float(cols * (s2.x != 0 ? 2 : 1)), 1.0 / float(rows));
    float2 size = float2(1.0 / params.x, 1.0 / params.y);
    float2 half_texel = 0.5 * params.xy;
    float4 rect = float4(tile * scale + half_texel, (tile + 1.0) * scale - half_texel);
    float2 auv = (tile + uv) * scale;
    float ref = clip.z - 0.0005;
    int taps = int(params.w); // 1: one bilinear tap, 2: 2x2, 3: 3x3
    if (taps <= 1) return pcf_gather(sh.x, misc.z, auv, size, ref, rect);
    float sum = 0.0, n_taps = 0.0;
    float lo = taps == 2 ? -0.5 : -1.0, hi = taps == 2 ? 0.5 : 1.0;
    for (float y = lo; y <= hi + 0.01; y += 1.0) {
        for (float x = lo; x <= hi + 0.01; x += 1.0) {
            sum += pcf_gather(sh.x, misc.z, auv + float2(x, y) * params.xy, size, ref, rect);
            n_taps += 1.0;
        }
    }
    return sum / n_taps;
}

// Point/spot visibility from the local shadow atlas. Tiles (80 bytes):
// float4x4 view-projection (camera-relative), float4 uv rect (x, y, w, h).
public float local_shadow(uint view, Light l, float3 world, float3 n) {
    if (l.shadow_tile < 0) return 1.0;
    RWByteAddressBuffer b = buf(view);
    uint4 sh = b.Load4(VIEW_SHADOW);
    uint4 misc = b.Load4(VIEW_MISC);
    float4 params = asfloat(b.Load4(VIEW_SHADOW_PARAMS));
    uint tile = uint(l.shadow_tile);
    float3 d = world - l.pos;
    if (l.type == 0) { // point: cube face by the major axis (+X, -X, +Y, -Y, +Z, -Z)
        float3 a = abs(d);
        uint face = a.x >= a.y && a.x >= a.z ? (d.x >= 0.0 ? 0 : 1) : a.y >= a.z ? (d.y >= 0.0 ? 2 : 3) : (d.z >= 0.0 ? 4 : 5);
        tile += face;
    }
    float dist = length(d);
    float4x4 vp = load_mat(sh.w, tile * 80);
    float4 rect = asfloat(buf(sh.w).Load4(tile * 80 + 64));
    float4 clip = mat_point(vp, world + n * (0.02 + dist * 0.01));
    if (clip.w <= 1e-4) return 1.0;
    float3 p = clip.xyz / clip.w;
    float2 uv = p.xy * 0.5 + 0.5;
    if (any(uv < 0.0) || any(uv > 1.0) || p.z > 1.0) return 1.0;
    float2 size = float2(1.0 / params.z, 1.0 / params.z);
    float2 auv = rect.xy + uv * rect.zw;
    float4 clamp_rect = float4(rect.xy + 0.5 * params.z, rect.xy + rect.zw - 0.5 * params.z);
    return pcf_gather(sh.z, misc.z, auv, size, p.z - 0.0002, clamp_rect);
}

// ---- Clustered lights and ambient occlusion ----

// Cluster of a fragment (screen pixel, view depth); UINT_MAX without lights.
public uint light_cluster(uint view, float2 frag, float view_depth) {
    RWByteAddressBuffer vb = buf(view);
    uint4 lb = vb.Load4(VIEW_LIGHTS);
    if (lb.y == 0) return 0xffffffffu;
    uint4 dims = vb.Load4(VIEW_CLUSTER_DIMS);
    float4 cz = asfloat(vb.Load4(VIEW_CLUSTER_Z));
    uint2 tile = min(uint2(frag) / dims.w, dims.xy - 1);
    uint slice = uint(clamp(log(max(view_depth, cz.x)) * cz.z - cz.w, 0.0, float(dims.z - 1)));
    return (slice * dims.y + tile.y) * dims.x + tile.x;
}

// Radiance of a point or spot light arriving at `world` (inverse square
// with a smooth range window, spot cone), 0 outside its range.
public float3 light_radiance(Light lt, float3 world, out float3 ld) {
    float3 d = lt.pos - world;
    float dist2 = dot(d, d);
    ld = float3(0, 1, 0);
    if (dist2 >= lt.range * lt.range) return float3(0, 0, 0);
    float dist = sqrt(dist2);
    ld = d / max(dist, 1e-4);
    float r = dist / lt.range;
    float window = saturate(1.0 - r * r * r * r);
    float atten = window * window / max(dist2, 0.01);
    if (lt.type == 1) {
        float cd = dot(-ld, lt.dir);
        atten *= saturate((cd - lt.cos_outer) / max(lt.cos_inner - lt.cos_outer, 1e-4));
    }
    return lt.color * atten;
}

// The view's other suns and moons (KlyRenderView.suns): the second set of
// cascades for the one marked, the clouds' shadows for all.
public float3 extra_suns(uint view, Surface s, float3 world, float3 ng, float view_depth) {
    RWByteAddressBuffer vb = buf(view);
    uint n = vb.Load(VIEW_CELESTIAL + 8);
    float3 color = float3(0, 0, 0);
    for (uint k = 0; k < min(n, 4u); k++) {
        float4 d = asfloat(vb.Load4(VIEW_SUNS + k * 32));
        float3 rad = asfloat(vb.Load4(VIEW_SUNS + k * 32 + 16).xyz);
        if (!(dot(ng, d.xyz) > -s.wrap || dot(s.n, d.xyz) > -s.wrap)) continue;
        float vis = cloud_shadow(view, world, d.xyz);
        if (d.w > 0.5) vis *= sun_cascades(view, 1, world, ng, view_depth);
        color += shade(s, d.xyz, rad * vis);
    }
    return color;
}

// Sun (cascaded shadows) and clustered point/spot lights (atlas shadows)
// reflected by a surface. `ng` is the geometric normal (shadow offsets).
public float3 direct_lighting(uint view, Surface s, float3 world, float3 ng, float2 frag, float view_depth) {
    RWByteAddressBuffer vb = buf(view);
    ViewData v = load_view(view);
    float3 color = float3(0, 0, 0);
    float3 l = v.sun_dir.xyz;
    if (dot(ng, l) > -s.wrap || dot(s.n, l) > -s.wrap) color += shade(s, l, v.sun_color.rgb * sun_shadow(view, world, ng, view_depth));
    color += extra_suns(view, s, world, ng, view_depth);
    uint cluster = light_cluster(view, frag, view_depth);
    if (cluster == 0xffffffffu) return color;
    uint4 lb = vb.Load4(VIEW_LIGHTS);
    uint count = min(buf(lb.z).Load(cluster * 4), CLUSTER_MAX_LIGHTS);
    for (uint k = 0; k < count; k++) {
        Light lt = load_light(lb.x, buf(lb.w).Load((cluster * CLUSTER_MAX_LIGHTS + k) * 4));
        float3 ld;
        float3 rad = light_radiance(lt, world, ld);
        if (all(rad <= 0.0)) continue;
        color += shade(s, ld, rad * local_shadow(view, lt, world, ng));
    }
    return color;
}

// Screen-space ambient occlusion at a fragment (1 = open), from the view's
// half-resolution AO texture.
public float screen_ao(uint view, float2 frag) {
    RWByteAddressBuffer vb = buf(view);
    uint4 fx = vb.Load4(VIEW_EFFECTS);
    if ((fx.w & VIEW_FX_AO) == 0) return 1.0;
    float4 screen = asfloat(vb.Load4(VIEW_SCREEN));
    uint4 misc = vb.Load4(VIEW_MISC);
    return tex(fx.x).SampleLevel(smp(misc.y), frag * screen.zw, 0).r;
}

// ---- volumetric fog lookup ------------------------------------------------------------
// The integrated froxel fog of the view (effects.slang cs_fog_integrate):
// rgb = light scattered in between the eye and view depth d, a =
// transmittance over that distance, trilinear over froxels. (0, 0, 0, 1)
// without fog. A surface of colour c shows as rgb + a * c.

float4 fog_texel(uint b, uint4 dims, int2 xy, int z) {
    if (z < 0) return float4(0, 0, 0, 1);
    xy = clamp(xy, int2(0, 0), int2(dims.xy) - 1);
    uint at = ((uint(z) * dims.y + uint(xy.y)) * dims.x + uint(xy.x)) * 16;
    return asfloat(buf(b).Load4(at));
}

public float4 froxel_fog(uint view, float2 frag, float d) {
    RWByteAddressBuffer vb = buf(view);
    uint4 fx = vb.Load4(VIEW_EFFECTS);
    if ((fx.w & VIEW_FX_FOG) == 0 || fx.z == 0xffffffffu) return float4(0, 0, 0, 1);
    uint4 dims = vb.Load4(VIEW_FOG_DIMS);
    float4 fz = asfloat(vb.Load4(VIEW_FOG_Z));
    // stored slice z holds the integral up to its far boundary
    float sz = clamp(log(max(d, 1e-4)) * fz.z - fz.w, 0.0, float(dims.z)) - 1.0;
    int z0 = int(floor(sz));
    float fzw = sz - float(z0);
    float2 f = frag / float(dims.w) - 0.5;
    int2 b = int2(floor(f));
    float2 w = f - float2(b);
    float4 r = float4(0, 0, 0, 0);
    for (int k = 0; k < 4; k++) {
        int2 o = int2(k & 1, k >> 1);
        float wx = (o.x != 0 ? w.x : 1.0 - w.x) * (o.y != 0 ? w.y : 1.0 - w.y);
        float4 a = fog_texel(fx.z, dims, b + o, min(z0, int(dims.z) - 1));
        float4 c = fog_texel(fx.z, dims, b + o, min(z0 + 1, int(dims.z) - 1));
        r += lerp(a, c, fzw) * wx;
    }
    return r;
}

// ---- light and reflection probes (render_probes.c) ------------------------------------
// The view's probe table (VIEW_PROBES): a header (grids, reflection probes),
// per grid three float4 (its first probe's camera-relative position, the
// step between probes, uint4 dims and its buffer), per reflection probe four
// (capture position and valid, box min and blend band, box max, uint4 maps).

static const uint PROBE_TABLE_GRID = 1;
static const uint PROBE_TABLE_REFL = 1 + 16 * 3;

float sh_eval9(float b[9], float4 c[9], out float vis, out float3 bounce) {
    bounce = float3(0, 0, 0);
    vis = 0.0;
    for (uint k = 0; k < 9; k++) {
        bounce += c[k].xyz * b[k];
        vis += c[k].w * b[k];
    }
    return vis;
}

// Diffuse ambient from the probe grids around `world` (what a white
// Lambertian surface facing n reflects, like sky_ambient): the trilinear
// mix of the eight probes around the point (pushed off the surface along
// ng), each weighted by whether it is valid and by how much it faces the
// surface; the sky's ambient as the probes see the sky, plus the light they
// see bounced. w = how much the probes count (0 outside every grid, fading
// in over 15 cm outside its box).
public float4 probe_irradiance(uint view, float3 world, float3 n, float3 ng, float3 sky) {
    uint4 pv = buf(view).Load4(VIEW_PROBES);
    if (pv.y == 0 || pv.x == 0xffffffffu) return float4(0, 0, 0, 0);
    world += asfloat(buf(view).Load4(VIEW_PROBE_ORIGIN).xyz);
    RWByteAddressBuffer t = buf(pv.x);
    float x = n.x, y = n.y, z = n.z;
    float b[9] = { 1.0, y, z, x, x * y, y * z, 3.0 * z * z - 1.0, x * z, x * x - y * y };
    for (uint g = 0; g < min(pv.y, 16u); g++) {
        uint at = (PROBE_TABLE_GRID + g * 3) * 16;
        float3 origin = asfloat(t.Load4(at).xyz), cell = asfloat(t.Load4(at + 16).xyz);
        uint4 dims = t.Load4(at + 32);
        float3 p = world + ng * (0.3 * min(cell.x, min(cell.y, cell.z)));
        float3 lp = (p - origin) / cell;
        float3 hi = float3(dims.xyz) - 1.0;
        // inside the grid's box, fading out over 15 cm past it (a wall's
        // far side, outside the room, is not lit by the room's probes)
        float3 em = min(p - origin, origin + hi * cell - p);
        float edge = min(em.x, min(em.y, em.z));
        if (edge < -0.15) continue;
        float fade = saturate(1.0 + edge / 0.15);
        float3 lc = clamp(lp, 0.0, hi);
        int3 base = min(int3(floor(lc)), int3(dims.xyz) - 2);
        float3 f = lc - float3(base);
        RWByteAddressBuffer sb = buf(dims.w);
        float3 e = float3(0, 0, 0);
        float wsum = 0.0;
        for (uint c = 0; c < 8; c++) {
            int3 o = int3(c & 1, (c >> 1) & 1, (c >> 2) & 1);
            int3 q = base + o;
            uint idx = (uint(q.z) * dims.y + uint(q.y)) * dims.x + uint(q.x);
            uint pa = idx * 160;
            float valid = asfloat(sb.Load(pa + 144));
            if (valid <= 0.0) continue;
            float3 tri = lerp(1.0 - f, f, float3(o));
            float3 to = origin + float3(q) * cell - world;
            float facing = dot(normalize(to + n * 1e-3), n) * 0.5 + 0.5;
            float w = tri.x * tri.y * tri.z * (0.05 + facing * facing) * valid;
            if (w <= 0.0) continue;
            float4 sh[9];
            for (uint k = 0; k < 9; k++) sh[k] = asfloat(sb.Load4(pa + k * 16));
            float vis;
            float3 bounce;
            sh_eval9(b, sh, vis, bounce);
            e += (max(bounce, 0.0) + sky * saturate(vis)) * w;
            wsum += w;
        }
        if (wsum <= 1e-5) continue;
        return float4(e / wsum, fade);
    }
    return float4(0, 0, 0, 0);
}

// A direction's texel position in an octahedral map (uv 0..1).
public float2 probe_octa_uv(float3 d) {
    d /= abs(d.x) + abs(d.y) + abs(d.z);
    float2 e = d.xz;
    if (d.y < 0.0) e = (1.0 - abs(d.zx)) * float2(d.x >= 0.0 ? 1.0 : -1.0, d.z >= 0.0 ? 1.0 : -1.0);
    return e * 0.5 + 0.5;
}

// The reflection along r of a surface at `world` from the reflection probe
// whose box holds it (the reflected ray met with the box: parallax), sharp
// to blurred with roughness. w = how much it counts (0 outside every box,
// fading in over the box's blend band).
public float4 probe_reflection(uint view, float3 world, float3 r, float roughness) {
    uint4 pv = buf(view).Load4(VIEW_PROBES);
    if (pv.z == 0 || pv.x == 0xffffffffu) return float4(0, 0, 0, 0);
    world += asfloat(buf(view).Load4(VIEW_PROBE_ORIGIN).xyz);
    RWByteAddressBuffer t = buf(pv.x);
    uint4 misc = buf(view).Load4(VIEW_MISC);
    for (uint i = 0; i < min(pv.z, 16u); i++) {
        uint at = (PROBE_TABLE_REFL + i * 4) * 16;
        float4 cv = asfloat(t.Load4(at));
        if (cv.w <= 0.0) continue; // not captured yet
        float4 lo = asfloat(t.Load4(at + 16));
        float3 hi = asfloat(t.Load4(at + 32).xyz);
        if (any(world < lo.xyz) || any(world > hi)) continue;
        float3 inner = min(world - lo.xyz, hi - world);
        float fade = saturate(min(inner.x, min(inner.y, inner.z)) / max(lo.w, 1e-3));
        // the box's far side along r
        float3 rr = select(abs(r) > 1e-5, r, float3(1e-5, 1e-5, 1e-5));
        float3 t1 = (hi - world) / rr, t2 = (lo.xyz - world) / rr;
        float3 tf = max(t1, t2);
        float dist = min(tf.x, min(tf.y, tf.z));
        float3 dir = normalize(world + r * dist - cv.xyz);
        uint4 maps = t.Load4(at + 48);
        float2 uv = probe_octa_uv(dir);
        SamplerState s = smp(misc.y);
        float k = saturate(roughness) * 2.0; // 0 sharp .. 1 a quarter .. 2 a sixteenth
        float3 c0 = tex(maps.x).SampleLevel(s, uv, 0).rgb, c1 = tex(maps.y).SampleLevel(s, uv, 0).rgb;
        float3 c = k < 1.0 ? lerp(c0, c1, k) : lerp(c1, tex(maps.z).SampleLevel(s, uv, 0).rgb, k - 1.0);
        return float4(c, fade);
    }
    return float4(0, 0, 0, 0);
}

// ---- a lit surface ---------------------------------------------------------------------
// Everything the FULL path's lit pass does once a surface is known: the
// built-in material (pbr.slang) and shader-graph materials (kly_material.slang)
// both end here, so the same inputs shade identically.

public struct LitSurface {
    public float3 base;      // base colour
    public float metallic;
    public float roughness;  // perceptual, clamped to [0.045, 1]
    public float3 n;         // shading normal (camera-relative world space)
    public float3 ng;        // geometric normal, facing the viewer
    public float occlusion;  // material ambient occlusion (1 = open)
    public float3 emissive;
    public float wrap;       // stylized diffuse (Surface.wrap / toon / ramp)
    public float toon;
    public uint ramp;
    public uint ramp_sampler;
    public bool blend;       // alpha blended: no screen-space AO, fog in front
    public bool unlit;       // base colour + emissive only
};

public LitSurface lit_surface_default() {
    LitSurface s;
    s.base = float3(1, 1, 1);
    s.metallic = 0.0;
    s.roughness = 1.0;
    s.n = float3(0, 1, 0);
    s.ng = float3(0, 1, 0);
    s.occlusion = 1.0;
    s.emissive = float3(0, 0, 0);
    s.wrap = 0.0;
    s.toon = 0.0;
    s.ramp = 0xffffffffu;
    s.ramp_sampler = 0;
    s.blend = false;
    s.unlit = false;
    return s;
}

// Linear HDR radiance of a surface at `world` (camera-relative), seen from
// the view's eye, for the fragment at `frag`.
public float3 lit_color(uint view, LitSurface m, float3 world, float2 frag) {
    if (m.unlit) {
        float3 c = m.base + m.emissive;
        if (m.blend) {
            float4x4 uvm = load_mat(view, VIEW_VIEW);
            float4 fog = froxel_fog(view, frag, -mat_point(uvm, world).z);
            c = fog.rgb + fog.a * c;
        }
        return c;
    }
    float roughness = clamp(m.roughness, 0.045, 1.0);
    float metallic = saturate(m.metallic);
    float ao = m.occlusion;
    float3 n = m.n;
    RWByteAddressBuffer vb = buf(view);
    float3 eye = asfloat(vb.Load4(VIEW_EYE).xyz);
    Surface surf;
    surf.albedo = m.base * (1.0 - metallic);
    surf.f0 = lerp(float3(0.04, 0.04, 0.04), m.base, metallic);
    surf.alpha = roughness * roughness;
    surf.n = n;
    surf.v = normalize(eye - world);
    surf.wrap = m.wrap;
    surf.toon = m.toon;
    surf.ramp = m.ramp;
    surf.ramp_sampler = m.ramp_sampler;

    float4x4 vm = load_mat(view, VIEW_VIEW);
    float view_depth = -mat_point(vm, world).z;

    float3 color = direct_lighting(view, surf, world, m.ng, frag, view_depth);
    // screen-space AO describes the opaque surface (transparent ones are not in the depth buffer)
    if (!m.blend) ao *= screen_ao(view, frag);

    // ambient: the sky's irradiance for diffuse, the sky along the
    // reflection for specular; inside probe volumes what the probes saw
    // (walls shut the sky out), the reflection probe's surroundings
    float3 sky_hemi = sky_ambient(view, n);
    float4 probe = probe_irradiance(view, world, n, m.ng, sky_hemi);
    float3 hemi = lerp(sky_hemi, probe.rgb, probe.w);
    float ndv = max(dot(n, surf.v), 1e-4);
    float3 r = reflect(-surf.v, n);
    float3 env = sky_specular(view, r, roughness, hemi);
    float4 refl = probe_reflection(view, world, r, roughness);
    if (refl.w > 0.0) {
        env = lerp(env, refl.rgb, refl.w);
    } else if (probe.w > 0.0) {
        // no reflection probe: the sky's reflection dimmed as the probes are
        float lum_sky = dot(sky_hemi, float3(0.2126, 0.7152, 0.0722));
        float occ = saturate(dot(probe.rgb, float3(0.2126, 0.7152, 0.0722)) / max(lum_sky, 1e-4));
        env *= lerp(1.0, occ, probe.w);
    }
    color += (surf.albedo * hemi + env_brdf(surf.f0, roughness, ndv) * env) * ao;
    color += m.emissive;
    // Transparent surfaces are drawn over the fogged opaque image, so they
    // take the fog between the eye and themselves here: with alpha
    // blending, (S + T c) a + dst (1 - a) is exactly the fogged result.
    if (m.blend) {
        float4 fog = froxel_fog(view, frag, view_depth);
        color = fog.rgb + fog.a * color;
    }
    return color;
}

// ---- painted shading: the contour line and tempera modelling ----------------------------
// KlyMaterialDesc.contour_* and .tempera (RenderGpuMaterial.contour_tempera,
// .contour_width): the built-in shaders (pbr.slang, forward.slang) and
// shader-graph materials (material_entries.slang) all paint with these.

public float srgb_decode1(float v) { return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4); }

// The material's contour colour (linear multiplier), width in pixels and
// tempera amount; width 0 = no contour.
public struct Painted {
    public float3 color;
    public float width;
    public float tempera;
};

public Painted load_painted(uint materials, uint index) {
    uint2 ct = buf(materials).Load2(index * MAT_STRIDE + 88);
    Painted p;
    p.color = float3(srgb_decode1(float(ct.x & 255u) / 255.0), srgb_decode1(float((ct.x >> 8) & 255u) / 255.0),
                     srgb_decode1(float((ct.x >> 16) & 255u) / 255.0));
    p.tempera = float(ct.x >> 24) / 255.0;
    p.width = asfloat(ct.y);
    return p;
}

// Björn Ottosson's Oklab (2020): a perceptual space where turning the hue
// at a fixed lightness and chroma keeps a colour's value and richness.
public float3 oklab_from_linear(float3 c) {
    float l = 0.4122214708 * c.r + 0.5363325363 * c.g + 0.0514459929 * c.b;
    float m = 0.2119034982 * c.r + 0.6806995451 * c.g + 0.1073969566 * c.b;
    float s = 0.0883024619 * c.r + 0.2817188376 * c.g + 0.6299787005 * c.b;
    float3 q = pow(max(float3(l, m, s), 0.0), 1.0 / 3.0);
    return float3(0.2104542553 * q.x + 0.7936177850 * q.y - 0.0040720468 * q.z,
                  1.9779984951 * q.x - 2.4285922050 * q.y + 0.4505937099 * q.z,
                  0.0259040371 * q.x + 0.7827717662 * q.y - 0.8086757660 * q.z);
}

public float3 linear_from_oklab(float3 c) {
    float l = c.x + 0.3963377774 * c.y + 0.2158037573 * c.z;
    float m = c.x - 0.1055613458 * c.y - 0.0638541728 * c.z;
    float s = c.x - 0.0894841775 * c.y - 1.2914855480 * c.z;
    l = l * l * l;
    m = m * m * m;
    s = s * s * s;
    return max(float3(4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s,
                      -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s,
                      -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s), 0.0);
}

// The tempera painter's flesh: half-tones over a green-earth underlayer
// (cooler, towards olive), lights in warm pinks, the deep shadows warm
// umber. `k` is the light's turn on the surface (tempera_key: -1 away .. 1
// facing, cast shadows counting as turned away). The hue turns at the same
// chroma, a little darker in the half-tones, so a deep tone's half-tones
// are olive-brown, never ashy, and a light one's a soft greenish pink.
public float3 tempera_base(float3 base, float k, float amount) {
    float ht = smoothstep(-0.30, 0.12, k) * (1.0 - smoothstep(0.18, 0.62, k));
    float lights = smoothstep(0.50, 0.95, k);
    float deep = 1.0 - smoothstep(-0.45, -0.05, k);
    float3 lab = oklab_from_linear(base);
    float turn = (0.42 * ht - 0.12 * lights - 0.16 * deep) * amount; // radians, + towards yellow-green
    float cs = cos(turn), sn = sin(turn);
    float2 ab = float2(lab.y * cs - lab.z * sn, lab.y * sn + lab.z * cs);
    ab *= 1.0 + (0.06 * lights + 0.14 * deep) * amount;
    float L = lab.x * (1.0 - 0.05 * ht * amount + 0.025 * lights * amount);
    return linear_from_oklab(float3(L, ab));
}

// Where the painted modelling turns a surface: n.l of every light that
// reaches it (the sun and the fragment's clustered lights), each weighted
// by how bright it is there, a light the surface is in the cast shadow of
// counting as turned away. The sun's n.l without lights.
public float tempera_key(uint view, float3 n, float3 ng, float3 world, float2 frag, float view_depth) {
    ViewData v = load_view(view);
    float3 l = v.sun_dir.xyz;
    float ws = dot(v.sun_color.rgb, float3(0.2126, 0.7152, 0.0722));
    float ks = 0.0, wsum = 0.0;
    if (ws > 0.0) {
        float ndl = dot(n, l);
        float sh = ndl > -0.4 ? sun_shadow(view, world, ng, view_depth) : 1.0;
        ks += ws * lerp(min(ndl, -0.35), ndl, sh);
        wsum += ws;
    }
    uint cluster = light_cluster(view, frag, view_depth);
    if (cluster != 0xffffffffu) {
        uint4 lb = buf(view).Load4(VIEW_LIGHTS);
        uint count = min(buf(lb.z).Load(cluster * 4), CLUSTER_MAX_LIGHTS);
        for (uint k = 0; k < count; k++) {
            Light lt = load_light(lb.x, buf(lb.w).Load((cluster * CLUSTER_MAX_LIGHTS + k) * 4));
            float3 ld;
            float3 rad = light_radiance(lt, world, ld);
            float w = dot(rad, float3(0.2126, 0.7152, 0.0722));
            if (w <= 0.0) continue;
            float ndl = dot(n, ld);
            float sh = ndl > -0.4 ? local_shadow(view, lt, world, ng) : 1.0;
            ks += w * lerp(min(ndl, -0.35), ndl, sh);
            wsum += w;
        }
    }
    return wsum > 0.0 ? ks / wsum : dot(n, l);
}

// How much of the contour line covers a fragment where the smooth normal
// turns from the eye (ndv towards 0) within about `width` pixels (ndv's
// screen derivative turns the distance into pixels), only where the
// surface really turns away (ndv under ~0.35), heavier away from the light
// (`lit` 0..1), fading as a pixel's footprint grows past a few
// millimetres (far away a contour would only darken the figure).
public float contour_cover(float ndv, float fw, float width, float lit, float footprint) {
    float w = width * lerp(1.35, 0.7, lit);
    float px = ndv / max(fw, 1e-5);
    float c = 1.0 - smoothstep(0.35 * w, 1.1 * w, px);
    c *= 1.0 - smoothstep(0.18, 0.38, ndv);
    return c * contour_far_fade(footprint);
}

public float contour_far_fade(float footprint) { return 1.0 - smoothstep(0.012, 0.03, footprint); }

// The contour where one form passes in front of another without turning
// away (a cheek over the far wing of the nose in three-quarter view): the
// view's depth (depth_tex, the read-only depth buffer) around the fragment
// against its own plane (view depth z, its screen derivatives dz), within
// `width` pixels: a neighbour well behind the plane means this fragment is
// the front form's edge. 0..1 of the line, wider away from the light.
public float contour_depth_cover(uint view, uint depth_tex, float2 frag, float z, float2 dz, float width, float lit) {
    if (depth_tex == 0xffffffffu || width <= 0.0) return 0.0;
    RWByteAddressBuffer vb = buf(view);
    float4 screen = asfloat(vb.Load4(VIEW_SCREEN));
    float4x4 ip = load_mat(view, VIEW_INV_PROJ);
    float w = max(width * lerp(1.2, 0.8, lit), 1.0);
    // a gap of a few percent of the distance: forms, not the surface's own relief
    float gap = max(0.012 * z, 0.004);
    float cover = 0.0;
    for (uint k = 0; k < 8; k++) {
        float a = float(k) * 0.78539816;
        float2 dir = float2(cos(a), sin(a));
        for (uint ri = 0; ri < 2; ri++) {
            float r = ri == 0 ? 0.55 * w : w;
            float2 q = frag + dir * r;
            if (any(q < 0.0) || any(q >= screen.xy)) continue;
            float d = tex(depth_tex).Load(int3(int2(q), 0)).r;
            float zq = d >= 1.0 ? 1e6 : -view_position(ip, q * screen.zw, d).z;
            float expect = z + dot(dz, dir * r);
            if (zq > max(expect, z) + gap) cover = max(cover, ri == 0 ? 1.0 : 0.55);
        }
    }
    return cover;
}

// The painted surface of a lit fragment: tempera's hue turn on the base
// colour (and a broad, low sheen), then the contour (silhouettes and folds
// from ndv, overlaps from the depth). ndv / ndv_fw / footprint / z / dz
// come from painted_derivatives, taken in uniform control flow.
public struct PaintedDerivatives {
    public float ndv, ndv_fw, footprint, z;
    public float2 dz;
};

public PaintedDerivatives painted_derivatives(uint view, float3 world, float3 normal, bool active) {
    PaintedDerivatives d;
    d.ndv = 1.0;
    d.ndv_fw = 0.0;
    d.footprint = 0.0;
    d.z = 0.0;
    d.dz = float2(0, 0);
    if (!active) return d;
    float4x4 vm = load_mat(view, VIEW_VIEW);
    float3 pv = mat_point(vm, world).xyz, nv = mat_point(vm, world + normalize(normal)).xyz - pv;
    d.ndv = dot(normalize(nv), normalize(-pv));
    d.ndv_fw = fwidth(d.ndv);
    d.footprint = length(fwidth(world));
    d.z = -pv.z;
    d.dz = float2(ddx(d.z), ddy(d.z));
    return d;
}

// `k`: the light's turn (tempera_key, or the sun's n.l without lights);
// `front`: the contour only on front faces.
public void painted_apply(inout float3 base, inout float roughness, Painted p, PaintedDerivatives d, float k, uint view,
                          uint depth_tex, float2 frag, bool front) {
    if (p.tempera > 0.0) {
        base = tempera_base(base, k, p.tempera);
        roughness = lerp(roughness, max(roughness, 0.82), p.tempera);
    }
    if (p.width > 0.0 && front) {
        float lit = saturate(k);
        float c = contour_cover(d.ndv, d.ndv_fw, p.width, lit, d.footprint);
        c = max(c, contour_depth_cover(view, depth_tex, frag, d.z, d.dz, p.width, lit) * contour_far_fade(d.footprint));
        base = lerp(base, base * p.color, c);
    }
}
