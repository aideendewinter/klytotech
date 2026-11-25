// Lighting shared by the FULL path: lights, PBR BRDF (GGX + Smith +
// Schlick, Lambert diffuse), cascaded sun shadows and the point/spot shadow
// atlas (PCF built from gathers, so no comparison samplers are needed),
// and the procedural sky also used for the ambient term.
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

// Zenith colour, horizon brightening, ground below, sun disk and glow.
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

// Sun visibility from the cascade covering `view_depth`. World positions
// are camera-relative; n is the geometric normal (normal offset).
public float sun_shadow(uint view, float3 world, float3 n, float view_depth) {
    RWByteAddressBuffer b = buf(view);
    uint4 sh = b.Load4(VIEW_SHADOW);
    uint count = sh.y;
    if (count == 0) return 1.0;
    float4 params = asfloat(b.Load4(VIEW_SHADOW_PARAMS));
    float4 texel = asfloat(b.Load4(VIEW_LOCAL_PARAMS));
    uint4 misc = b.Load4(VIEW_MISC);
    uint c = 0;
    float4 clip;
    float2 uv;
    if ((b.Load(VIEW_EFFECTS + 12) & VIEW_FX_SHARED_CASCADES) != 0) {
        // Another view's cascades (reduced portal views): move into its
        // camera-relative space and take the first cascade that covers the
        // point, since the split depths belong to the other camera.
        world += asfloat(b.Load4(VIEW_SHADOW_OFFSET)).xyz;
        for (; c < count; c++) {
            clip = mat_point(load_mat(view, VIEW_CASCADE_VP + c * 64), world + n * (texel[c] * 1.5));
            uv = clip.xy * 0.5 + 0.5;
            if (all(uv > 0.0) && all(uv < 1.0) && clip.z <= 1.0) break;
        }
        if (c >= count) return 1.0;
    } else {
        float4 far = asfloat(b.Load4(VIEW_CASCADE_FAR));
        while (c < count && view_depth > far[c]) c++;
        if (c >= count) return 1.0;
        clip = mat_point(load_mat(view, VIEW_CASCADE_VP + c * 64), world + n * (texel[c] * 1.5));
        uv = clip.xy * 0.5 + 0.5;
        if (any(uv < 0.0) || any(uv > 1.0) || clip.z > 1.0) return 1.0;
    }
    uint cols = count > 1 ? 2 : 1, rows = count > 2 ? 2 : 1;
    float2 tile = float2(float(c % cols), float(c / cols));
    float2 scale = float2(1.0 / float(cols), 1.0 / float(rows));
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

// Sun (cascaded shadows) and clustered point/spot lights (atlas shadows)
// reflected by a surface. `ng` is the geometric normal (shadow offsets).
public float3 direct_lighting(uint view, Surface s, float3 world, float3 ng, float2 frag, float view_depth) {
    RWByteAddressBuffer vb = buf(view);
    ViewData v = load_view(view);
    float3 color = float3(0, 0, 0);
    float3 l = v.sun_dir.xyz;
    if (dot(ng, l) > -s.wrap || dot(s.n, l) > -s.wrap) color += shade(s, l, v.sun_color.rgb * sun_shadow(view, world, ng, view_depth));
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
    ViewData v = load_view(view);
    float3 eye = asfloat(vb.Load3(VIEW_EYE));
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
    float3 l = v.sun_dir.xyz;
    // screen-space AO describes the opaque surface (transparent ones are not in the depth buffer)
    if (!m.blend) ao *= screen_ao(view, frag);

    // ambient: hemisphere irradiance for diffuse, the sky along the
    // reflection for specular
    float4 ground = asfloat(vb.Load4(VIEW_GROUND));
    float4 sky = asfloat(vb.Load4(VIEW_SKY));
    float3 hemi = lerp(ground.rgb, v.ambient.rgb, n.y * 0.5 + 0.5);
    float ndv = max(dot(n, surf.v), 1e-4);
    float3 r = reflect(-surf.v, n);
    float3 env = lerp(hemi, sky_radiance(r, sky.rgb, ground.rgb, l, float3(0, 0, 0)), 1.0 - roughness);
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
