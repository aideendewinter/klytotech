// Klytotech shader-graph material contract (module kly_material).
//
// A shader graph (kly/shader_graph.h) compiles to one Slang file that
// imports this module, defines the material and then includes
// material_entries.slang, which holds the entry points every mesh pass
// binds (see render.h, "Shader-graph materials"):
//
//     import kly_material;
//     static const uint SG_MODEL = SG_MODEL_PBR;     // SG_MODEL_*: lighting model
//     static const bool SG_ALPHA_CLIP = false;       // surface alpha below its cutoff is discarded
//     static const bool SG_VERTEX_OFFSET = false;    // sg_vertex_offset moves vertices
//     static const bool SG_OFFSET_WORLD = false;     // ... in world (else object) space
//     static const bool SG_NORMAL_WORLD = false;     // SgSurface.normal is world (else tangent) space
//     float3 sg_vertex_offset(SgVertex v) { ... }
//     float3 sg_vertex_offset_animated(SgVertex v) { ... } // its animated addends alone (terrain layers)
//     SgSurface sg_surface(SgPixel p) { ... }
//     #include "material_entries.slang"
//
// Spaces: "world" positions are absolute, wrapped every SG_WORLD_WRAP metres
// so they stay precise as floats (procedural patterns repeat with that
// period); "camera" positions are the renderer's camera-relative space;
// "view" is camera space (looking down -z). Material data (the parameter
// block, sampler table, streamed-texture residency) reaches every stage
// through SgVertex / SgPixel.
module kly_material;

__exported import bindless;
__exported import render_common;
__exported import lighting;

public static const uint SG_MODEL_PBR = 0;
public static const uint SG_MODEL_TOON = 1;
public static const uint SG_MODEL_UNLIT = 2;
public static const float SG_WORLD_WRAP = 4096.0;
public static const uint SG_NONE = 0xffffffffu;

// Material samplers (KlyMaterialSampler, render.h): filter x address.
public static const uint SG_SAMPLER_LINEAR_REPEAT = 0;
public static const uint SG_SAMPLER_LINEAR_CLAMP = 1;
public static const uint SG_SAMPLER_LINEAR_MIRROR = 2;
public static const uint SG_SAMPLER_POINT_REPEAT = 3;
public static const uint SG_SAMPLER_POINT_CLAMP = 4;
public static const uint SG_SAMPLER_POINT_MIRROR = 5;

// What a material reads from the draw (both stages).
public struct SgMaterial {
    public uint view;     // the view's constants (render_common VIEW_*)
    public uint params;   // parameter block (32-bit words; NONE = defaults)
    public uint samplers; // sampler table (entries 1..5; 0 is `linear`)
    public uint linear;   // linear repeat with the renderer's anisotropy (DrawPush.sampler)
    public uint textures; // streamed-texture residency table
    public float time;    // presentation seconds
    public uint frame;
};

public struct SgVertex {
    public SgMaterial m;
    public float3 pos_os, normal_os, tangent_os;
    public float tangent_sign;
    public float2 uv;
    public float2 uv1;        // second UV set (the first without one)
    public float4 color;      // vertex colour (white without)
    public float3 pos_cs;     // camera-relative world position
    public float3 pos_ws;     // absolute world position (wrapped)
    public float3 normal_ws, tangent_ws, bitangent_ws;
    public float3 view_dir;   // vertex to eye, normalized
    public float3 camera_ws;  // camera position, same space as pos_ws
};

public struct SgPixel {
    public SgMaterial m;
    public float3 pos_os, normal_os;
    public float2 uv;
    public float2 uv1;
    public float4 color;
    public float3 pos_cs, pos_ws;
    public float3 normal_ws;  // interpolated, facing the viewer
    public float3 tangent_ws, bitangent_ws;
    public float3 view_dir;   // surface to eye, normalized
    public float3 camera_ws;
    public float4 frag;       // SV_Position: pixel centre xy, depth z
    public float2 screen;     // 0..1 across the target
    public bool front;
};

public struct SgSurface {
    public float3 base_color;
    public float alpha;
    public float alpha_cutoff;
    public float metallic;
    public float roughness;
    public float3 normal;     // tangent space (or world: SG_NORMAL_WORLD)
    public float3 emissive;
    public float occlusion;
    public float wrap;        // toon model: diffuse wrap (0..1)
    public float toon;        // toon model: diffuse bands (>= 2, 0 = smooth)
    public uint ramp;         // toon model: ramp texture (NONE = none)
    public uint ramp_sampler;
};

public SgSurface sg_surface_default() {
    SgSurface s;
    s.base_color = float3(1, 1, 1);
    s.alpha = 1.0;
    s.alpha_cutoff = 0.5;
    s.metallic = 0.0;
    s.roughness = 0.5;
    s.normal = float3(0, 0, 1);
    s.emissive = float3(0, 0, 0);
    s.occlusion = 1.0;
    s.wrap = 0.0;
    s.toon = 0.0;
    s.ramp = SG_NONE;
    s.ramp_sampler = 0;
    return s;
}

// ---- parameters ----------------------------------------------------------------------
// Exposed properties live in the material's parameter block at word
// offsets fixed by the compiled graph; a material without a block (NONE)
// reads the graph's defaults.

public float sg_param1(SgMaterial m, uint word, float d) {
    return m.params == SG_NONE ? d : asfloat(buf(m.params).Load(word * 4));
}
public float2 sg_param2(SgMaterial m, uint word, float2 d) {
    return m.params == SG_NONE ? d : asfloat(buf(m.params).Load2(word * 4));
}
public float3 sg_param3(SgMaterial m, uint word, float3 d) {
    return m.params == SG_NONE ? d : asfloat(buf(m.params).Load4(word * 4).xyz);
}
public float4 sg_param4(SgMaterial m, uint word, float4 d) {
    return m.params == SG_NONE ? d : asfloat(buf(m.params).Load4(word * 4));
}
// textures: a bindless index (or streamed slot), NONE = unset
public uint sg_param_tex(SgMaterial m, uint word) {
    return m.params == SG_NONE ? SG_NONE : buf(m.params).Load(word * 4);
}

// ---- textures ------------------------------------------------------------------------

public uint sg_sampler_index(SgMaterial m, uint which) {
    if (which == SG_SAMPLER_LINEAR_REPEAT || which > SG_SAMPLER_POINT_MIRROR) return m.linear;
    return buf(m.samplers).Load(which * 4);
}
public SamplerState sg_sampler(SgMaterial m, uint which) { return smp(sg_sampler_index(m, which)); }

// Fragment stage (implicit derivatives); `fallback` for unset or not yet resident textures.
public float4 sg_sample(SgMaterial m, uint t, uint s, float2 uv, float4 fallback) {
    if (t == SG_NONE) return fallback;
    return material_sample(m.textures, t, sg_sampler(m, s), uv, fallback);
}

// Explicit level (vertex stage, or a forced mip).
public float4 sg_sample_level(SgMaterial m, uint t, uint s, float2 uv, float lod, float4 fallback) {
    if (t == SG_NONE) return fallback;
    if ((t & TEXTURE_STREAMED) != 0) {
        if (m.textures == SG_NONE) return fallback;
        t = buf(m.textures).Load((t & ~TEXTURE_STREAMED) * 4);
        if (t == SG_NONE) return fallback;
    }
    return tex(t).SampleLevel(sg_sampler(m, s), uv, lod);
}

// Triplanar projection: three planar samples blended by the normal.
public float4 sg_triplanar(SgMaterial m, uint t, uint s, float3 pos, float3 n, float tiling, float sharpness, float4 fallback,
                           bool level) {
    float3 w = pow(abs(n) + 1e-5, float3(max(sharpness, 1.0)));
    w /= (w.x + w.y + w.z);
    float3 p = pos * tiling;
    float4 x, y, z;
    if (level) {
        x = sg_sample_level(m, t, s, p.zy, 0, fallback);
        y = sg_sample_level(m, t, s, p.xz, 0, fallback);
        z = sg_sample_level(m, t, s, p.xy, 0, fallback);
    } else {
        x = sg_sample(m, t, s, p.zy, fallback);
        y = sg_sample(m, t, s, p.xz, fallback);
        z = sg_sample(m, t, s, p.xy, fallback);
    }
    return x * w.x + y * w.y + z * w.z;
}

// A tangent-space normal from a normal map texel (xy in 0..1), scaled.
public float3 sg_normal_unpack(float4 texel, float strength) {
    float2 xy = (texel.xy * 2.0 - 1.0) * strength;
    return normalize(float3(xy, sqrt(saturate(1.0 - dot(xy, xy)))));
}

// Offset parallax mapping: uv shifted along the tangent-space view direction.
public float2 sg_parallax(float2 uv, float height, float amplitude, float3 view_ts) {
    float3 v = normalize(view_ts);
    return uv + v.xy / max(v.z, 0.05) * ((height - 0.5) * amplitude);
}

// World-space direction of a tangent-space vector.
public float3 sg_tangent_to_world(SgPixel p, float3 v) {
    return normalize(p.tangent_ws * v.x + p.bitangent_ws * v.y + p.normal_ws * v.z);
}
public float3 sg_world_to_tangent(SgPixel p, float3 v) {
    return float3(dot(v, p.tangent_ws), dot(v, p.bitangent_ws), dot(v, p.normal_ws));
}

// ---- spaces --------------------------------------------------------------------------

public float3 sg_view_point(float3 pos_cs, uint view) { return mat_point(load_mat(view, VIEW_VIEW), pos_cs).xyz; }
public float3 sg_view_dir(float3 dir_ws, uint view) {
    float4x4 v = load_mat(view, VIEW_VIEW);
    return v[0].xyz * dir_ws.x + v[1].xyz * dir_ws.y + v[2].xyz * dir_ws.z;
}
public float3 sg_world_dir(float3 dir_vs, uint view) { return view_to_world_dir(load_mat(view, VIEW_VIEW), dir_vs); }
// a view-space point back to camera-relative world (rigid view: transpose of the rotation)
public float3 sg_world_point(float3 p_vs, uint view) {
    float4x4 v = load_mat(view, VIEW_VIEW);
    return view_to_world_dir(v, p_vs - v[3].xyz);
}
// the camera's forward direction (world)
public float3 sg_camera_forward(uint view) { return sg_world_dir(float3(0, 0, -1), view); }

// Rotation about an axis (radians).
public float3x3 sg_rotation(float3 axis, float angle) {
    float3 a = normalize(axis);
    float s = sin(angle), c = cos(angle), t = 1.0 - c;
    return float3x3(t * a.x * a.x + c, t * a.x * a.y - s * a.z, t * a.x * a.z + s * a.y,
                    t * a.x * a.y + s * a.z, t * a.y * a.y + c, t * a.y * a.z - s * a.x,
                    t * a.x * a.z - s * a.y, t * a.y * a.z + s * a.x, t * a.z * a.z + c);
}

// ---- procedural ----------------------------------------------------------------------
// Integer hashes (PCG-style), so patterns are identical on every GPU.

public uint sg_hash1(uint x) {
    x = x * 747796405u + 2891336453u;
    uint w = ((x >> ((x >> 28u) + 4u)) ^ x) * 277803737u;
    return (w >> 22u) ^ w;
}
public uint sg_hash2(int2 p) { return sg_hash1(uint(p.x) ^ sg_hash1(uint(p.y) + 0x9e3779b9u)); }
public uint sg_hash3(int3 p) { return sg_hash1(uint(p.x) ^ sg_hash1(uint(p.y) ^ sg_hash1(uint(p.z) + 0x85ebca6bu))); }
public float sg_rand2(int2 p) { return float(sg_hash2(p) >> 8) / 16777216.0; }
public float sg_rand3(int3 p) { return float(sg_hash3(p) >> 8) / 16777216.0; }
public float2 sg_rand22(int2 p) { return float2(sg_rand2(p), float(sg_hash1(sg_hash2(p)) >> 8) / 16777216.0); }

float sg_fade(float t) { return t * t * t * (t * (t * 6.0 - 15.0) + 10.0); }

// Value noise in [0, 1].
public float sg_value_noise(float2 p) {
    int2 i = int2(floor(p));
    float2 f = frac(p);
    float2 u = float2(sg_fade(f.x), sg_fade(f.y));
    float a = sg_rand2(i), b = sg_rand2(i + int2(1, 0)), c = sg_rand2(i + int2(0, 1)), d = sg_rand2(i + int2(1, 1));
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}
public float sg_value_noise3(float3 p) {
    int3 i = int3(floor(p));
    float3 f = frac(p);
    float3 u = float3(sg_fade(f.x), sg_fade(f.y), sg_fade(f.z));
    float r[8];
    for (int k = 0; k < 8; k++) r[k] = sg_rand3(i + int3(k & 1, (k >> 1) & 1, k >> 2));
    float x0 = lerp(lerp(r[0], r[1], u.x), lerp(r[2], r[3], u.x), u.y);
    float x1 = lerp(lerp(r[4], r[5], u.x), lerp(r[6], r[7], u.x), u.y);
    return lerp(x0, x1, u.z);
}

float2 sg_grad2(int2 i) {
    float a = sg_rand2(i) * 6.2831853;
    return float2(cos(a), sin(a));
}
float3 sg_grad3(int3 i) {
    uint h = sg_hash3(i) % 12u;
    float3 g[12] = { float3(1, 1, 0), float3(-1, 1, 0), float3(1, -1, 0), float3(-1, -1, 0), float3(1, 0, 1), float3(-1, 0, 1),
                     float3(1, 0, -1), float3(-1, 0, -1), float3(0, 1, 1), float3(0, -1, 1), float3(0, 1, -1), float3(0, -1, -1) };
    return g[h];
}

// Gradient (Perlin) noise in about [0, 1] (0.5 at lattice points).
public float sg_gradient_noise(float2 p) {
    int2 i = int2(floor(p));
    float2 f = frac(p);
    float2 u = float2(sg_fade(f.x), sg_fade(f.y));
    float a = dot(sg_grad2(i), f), b = dot(sg_grad2(i + int2(1, 0)), f - float2(1, 0));
    float c = dot(sg_grad2(i + int2(0, 1)), f - float2(0, 1)), d = dot(sg_grad2(i + int2(1, 1)), f - float2(1, 1));
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y) * 0.7071 + 0.5;
}
public float sg_gradient_noise3(float3 p) {
    int3 i = int3(floor(p));
    float3 f = frac(p);
    float3 u = float3(sg_fade(f.x), sg_fade(f.y), sg_fade(f.z));
    float r[8];
    for (int k = 0; k < 8; k++) {
        int3 o = int3(k & 1, (k >> 1) & 1, k >> 2);
        r[k] = dot(sg_grad3(i + o), f - float3(o));
    }
    float x0 = lerp(lerp(r[0], r[1], u.x), lerp(r[2], r[3], u.x), u.y);
    float x1 = lerp(lerp(r[4], r[5], u.x), lerp(r[6], r[7], u.x), u.y);
    return lerp(x0, x1, u.z) * 0.5 + 0.5;
}

// Voronoi (cellular): x = distance to the nearest feature point, y = a
// random value of its cell, z = distance to the second nearest.
public float3 sg_voronoi(float2 p, float jitter) {
    int2 i = int2(floor(p));
    float2 f = frac(p);
    float d1 = 8.0, d2 = 8.0, id = 0.0;
    for (int y = -1; y <= 1; y++) {
        for (int x = -1; x <= 1; x++) {
            int2 c = i + int2(x, y);
            float2 pt = float2(x, y) + sg_rand22(c) * jitter;
            float d = length(pt - f);
            if (d < d1) {
                d2 = d1;
                d1 = d;
                id = sg_rand2(c + int2(17, 59));
            } else if (d < d2) {
                d2 = d;
            }
        }
    }
    return float3(d1, id, d2);
}

// Fractal sum of gradient noise (octaves 1..8), normalised to about [0, 1].
public float sg_fbm(float2 p, int octaves, float lacunarity, float gain) {
    float sum = 0.0, amp = 0.5, norm = 0.0;
    for (int o = 0; o < 8; o++) {
        if (o >= octaves) break;
        sum += (sg_gradient_noise(p) - 0.5) * amp;
        norm += amp;
        p *= lacunarity;
        amp *= gain;
    }
    return sum / max(norm, 1e-5) * 0.5 + 0.5;
}
public float sg_fbm3(float3 p, int octaves, float lacunarity, float gain) {
    float sum = 0.0, amp = 0.5, norm = 0.0;
    for (int o = 0; o < 8; o++) {
        if (o >= octaves) break;
        sum += (sg_gradient_noise3(p) - 0.5) * amp;
        norm += amp;
        p *= lacunarity;
        amp *= gain;
    }
    return sum / max(norm, 1e-5) * 0.5 + 0.5;
}

public float sg_checker(float2 uv, float2 freq) {
    int2 c = int2(floor(uv * freq));
    return float((c.x + c.y) & 1);
}

// ---- colour --------------------------------------------------------------------------

public float3 sg_rgb_to_hsv(float3 c) {
    float4 k = float4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0);
    float4 p = c.g < c.b ? float4(c.bg, k.wz) : float4(c.gb, k.xy);
    float4 q = c.r < p.x ? float4(p.xyw, c.r) : float4(c.r, p.yzx);
    float d = q.x - min(q.w, q.y);
    return float3(abs(q.z + (q.w - q.y) / (6.0 * d + 1e-10)), d / (q.x + 1e-10), q.x);
}
public float3 sg_hsv_to_rgb(float3 c) {
    float3 p = abs(frac(c.xxx + float3(1.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0);
    return c.z * lerp(float3(1, 1, 1), saturate(p - 1.0), c.y);
}
// hue in turns (1 = a full turn), saturation and value as multipliers
public float3 sg_hue_saturation(float3 c, float hue, float sat, float val) {
    float3 h = sg_rgb_to_hsv(max(c, 0.0));
    h.x = frac(h.x + hue);
    h.y = saturate(h.y * sat);
    h.z *= val;
    return sg_hsv_to_rgb(h);
}
public float3 sg_contrast(float3 c, float contrast) {
    float mid = 0.5;
    return (c - mid) * contrast + mid;
}

// Blend modes (base, blend layer).
public static const int SG_BLEND_MIX = 0;
public static const int SG_BLEND_MULTIPLY = 1;
public static const int SG_BLEND_SCREEN = 2;
public static const int SG_BLEND_OVERLAY = 3;
public static const int SG_BLEND_ADD = 4;
public static const int SG_BLEND_SUBTRACT = 5;
public static const int SG_BLEND_SOFT_LIGHT = 6;
public static const int SG_BLEND_LIGHTEN = 7;
public static const int SG_BLEND_DARKEN = 8;
public static const int SG_BLEND_DIFFERENCE = 9;
public float4 sg_blend(float4 a, float4 b, float opacity, int mode) {
    float4 r = b;
    if (mode == SG_BLEND_MULTIPLY) r = a * b;
    else if (mode == SG_BLEND_SCREEN) r = 1.0 - (1.0 - a) * (1.0 - b);
    else if (mode == SG_BLEND_OVERLAY) r = lerp(2.0 * a * b, 1.0 - 2.0 * (1.0 - a) * (1.0 - b), step(0.5, a));
    else if (mode == SG_BLEND_ADD) r = a + b;
    else if (mode == SG_BLEND_SUBTRACT) r = a - b;
    else if (mode == SG_BLEND_SOFT_LIGHT) r = lerp(2.0 * a * b + a * a * (1.0 - 2.0 * b), sqrt(max(a, 0.0)) * (2.0 * b - 1.0) + 2.0 * a * (1.0 - b), step(0.5, b));
    else if (mode == SG_BLEND_LIGHTEN) r = max(a, b);
    else if (mode == SG_BLEND_DARKEN) r = min(a, b);
    else if (mode == SG_BLEND_DIFFERENCE) r = abs(a - b);
    return lerp(a, r, opacity);
}

public float4 sg_posterize(float4 c, float steps) {
    float s = max(steps, 1.0);
    return floor(c * s) / s;
}

// Ordered (4x4 Bayer) dither threshold of a pixel, in (0, 1).
public float sg_bayer(float2 frag) {
    uint2 p = uint2(frag) & 3u;
    static const float m[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
    return (m[p.y * 4 + p.x] + 0.5) / 16.0;
}

// Fresnel term (Schlick-style power) and a rim mask.
public float sg_fresnel(float3 n, float3 v, float power) { return pow(1.0 - saturate(dot(normalize(n), normalize(v))), max(power, 1e-3)); }
public float sg_rim(float3 n, float3 v, float width, float softness) {
    float f = 1.0 - saturate(dot(normalize(n), normalize(v)));
    return smoothstep(1.0 - width - softness, 1.0 - width + softness, f);
}

public float4 sg_remap(float4 x, float4 in_lo, float4 in_hi, float4 out_lo, float4 out_hi) {
    return out_lo + (x - in_lo) * (out_hi - out_lo) / (in_hi - in_lo);
}

// Four-stop gradient ramp (stop positions ascending in pos).
public float4 sg_ramp4(float t, float4 c0, float4 c1, float4 c2, float4 c3, float4 pos) {
    if (t <= pos.x) return c0;
    if (t <= pos.y) return lerp(c0, c1, saturate((t - pos.x) / max(pos.y - pos.x, 1e-5)));
    if (t <= pos.z) return lerp(c1, c2, saturate((t - pos.y) / max(pos.z - pos.y, 1e-5)));
    if (t <= pos.w) return lerp(c2, c3, saturate((t - pos.z) / max(pos.w - pos.z, 1e-5)));
    return c3;
}
