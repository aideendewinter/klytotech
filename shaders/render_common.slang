// GPU data layouts shared with include/kly/render.h. Everything is read from
// untyped storage buffers word by word, so layouts match the C structs
// exactly (no packing rules involved).
module render_common;

import bindless;

public struct Vertex {
    public float3 pos;
    public float3 normal;
    public float3 tangent;
    public float tangent_sign; // bitangent = cross(n, t) * sign
    public float2 uv;
};

public float3 oct_decode(uint p) {
    float x = float(int(p << 16) >> 16) / 32767.0;
    float y = float(int(p) >> 16) / 32767.0;
    float z = 1.0 - abs(x) - abs(y);
    if (z < 0.0) {
        float ox = (1.0 - abs(y)) * (x >= 0.0 ? 1.0 : -1.0);
        float oy = (1.0 - abs(x)) * (y >= 0.0 ? 1.0 : -1.0);
        x = ox;
        y = oy;
    }
    return normalize(float3(x, y, z));
}

// KlyGpuVertex: 32 bytes.
public Vertex load_vertex(uint buffer, uint index) {
    uint4 a = buf(buffer).Load4(index * 32);
    uint4 b = buf(buffer).Load4(index * 32 + 16);
    Vertex v;
    v.pos = asfloat(a.xyz);
    v.normal = oct_decode(a.w);
    v.tangent = oct_decode(b.x);
    v.tangent_sign = b.w != 0 ? -1.0 : 1.0;
    v.uv = asfloat(b.yz);
    return v;
}

// KlyGpuInstance: 96 bytes (model rows, normal matrix rows, entity, max_scale).
public struct Instance {
    public float4 r0, r1, r2;
    public float3 n0, n1, n2;
    public uint entity;
    public float max_scale;
    public uint flags; // KLY_GPU_INSTANCE_*
};
public static const uint INSTANCE_HIDDEN = 1;

public Instance load_instance(uint buffer, uint index) {
    uint base = index * 96;
    RWByteAddressBuffer b = buf(buffer);
    Instance i;
    i.r0 = asfloat(b.Load4(base));
    i.r1 = asfloat(b.Load4(base + 16));
    i.r2 = asfloat(b.Load4(base + 32));
    // the normal rows are packed (48..84), then entity, max_scale, flags:
    // read as three aligned quads
    uint4 q0 = b.Load4(base + 48), q1 = b.Load4(base + 64), q2 = b.Load4(base + 80);
    i.n0 = asfloat(q0.xyz);
    i.n1 = asfloat(uint3(q0.w, q1.xy));
    i.n2 = asfloat(uint3(q1.zw, q2.x));
    i.entity = q2.y;
    i.max_scale = asfloat(q2.z);
    i.flags = q2.w;
    if ((i.flags & INSTANCE_HIDDEN) != 0) {
        // hidden: every vertex lands on one point, so passes that draw
        // without culling (static draws) rasterize nothing either
        i.r0 = float4(0);
        i.r1 = float4(0);
        i.r2 = float4(0);
        i.max_scale = 0;
    }
    return i;
}

public float3 instance_point(Instance i, float3 p) {
    return float3(dot(i.r0.xyz, p) + i.r0.w, dot(i.r1.xyz, p) + i.r1.w, dot(i.r2.xyz, p) + i.r2.w);
}

public float3 instance_dir(Instance i, float3 d) {
    return float3(dot(i.r0.xyz, d), dot(i.r1.xyz, d), dot(i.r2.xyz, d));
}

public float3 instance_normal(Instance i, float3 n) {
    return normalize(float3(dot(i.n0, n), dot(i.n1, n), dot(i.n2, n)));
}

// KlyGpuCluster: 64 bytes.
public struct Cluster {
    public float3 center;
    public float radius;
    public float3 aabb_min;
    public uint first_index;
    public float3 aabb_max;
    public uint index_count;
    public float3 cone_axis;
    public float cone_cutoff;
};

public Cluster load_cluster(uint buffer, uint index) {
    RWByteAddressBuffer b = buf(buffer);
    uint4 a = b.Load4(index * 64), c = b.Load4(index * 64 + 16), d = b.Load4(index * 64 + 32), e = b.Load4(index * 64 + 48);
    Cluster cl;
    cl.center = asfloat(a.xyz);
    cl.radius = asfloat(a.w);
    cl.aabb_min = asfloat(c.xyz);
    cl.first_index = c.w;
    cl.aabb_max = asfloat(d.xyz);
    cl.index_count = d.w;
    cl.cone_axis = asfloat(e.xyz);
    cl.cone_cutoff = asfloat(e.w);
    return cl;
}

// View data written by the renderer (RenderGpuView in render_renderer.c): 208 bytes.
public struct ViewData {
    public float4 c0, c1, c2, c3; // view-projection columns
    public float4 planes[6];      // frustum planes, inward
    public float4 sun_dir;
    public float4 sun_color;
    public float4 ambient;
};

public ViewData load_view(uint buffer) {
    RWByteAddressBuffer b = buf(buffer);
    ViewData v;
    v.c0 = asfloat(b.Load4(0));
    v.c1 = asfloat(b.Load4(16));
    v.c2 = asfloat(b.Load4(32));
    v.c3 = asfloat(b.Load4(48));
    for (uint i = 0; i < 6; i++) v.planes[i] = asfloat(b.Load4(64 + i * 16));
    v.sun_dir = asfloat(b.Load4(160));
    v.sun_color = asfloat(b.Load4(176));
    v.ambient = asfloat(b.Load4(192));
    return v;
}

public float4 view_project(ViewData v, float3 p) {
    return v.c0 * p.x + v.c1 * p.y + v.c2 * p.z + v.c3;
}

public float4x4 load_mat(uint buffer, uint offset) {
    RWByteAddressBuffer b = buf(buffer);
    // columns, so mul(m, v) below is written as column combinations
    return float4x4(asfloat(b.Load4(offset)), asfloat(b.Load4(offset + 16)), asfloat(b.Load4(offset + 32)),
                    asfloat(b.Load4(offset + 48)));
}

// Column-major matrix (rows of the float4x4 hold the columns) times a point.
public float4 mat_point(float4x4 cols, float3 p) {
    return cols[0] * p.x + cols[1] * p.y + cols[2] * p.z + cols[3];
}

// The FULL-path part of the view constants (RenderGpuView, render_internal.h).
public static const uint VIEW_GROUND = 208;
public static const uint VIEW_VIEW = 224;
public static const uint VIEW_INV_PROJ = 288;
public static const uint VIEW_UNJIT_VP = 352;
public static const uint VIEW_PREV_VP = 416;
public static const uint VIEW_SCREEN = 480;
public static const uint VIEW_JITTER = 496;
public static const uint VIEW_CLUSTER_Z = 512;
public static const uint VIEW_CLUSTER_DIMS = 528;
public static const uint VIEW_LIGHTS = 544;
public static const uint VIEW_SHADOW = 560;
public static const uint VIEW_CASCADE_FAR = 576;
public static const uint VIEW_CASCADE_VP = 592;
public static const uint VIEW_SHADOW_PARAMS = 848;
public static const uint VIEW_MISC = 864;
public static const uint VIEW_LOCAL_PARAMS = 880;
public static const uint VIEW_SKY = 896;
public static const uint VIEW_EYE = 912;
public static const uint VIEW_INV_UNJIT_VP = 928;
public static const uint VIEW_CLEAR = 992;
public static const uint VIEW_EFFECTS = 1008;     // AO texture, exposure buffer, fog buffer, VIEW_FX_*
public static const uint VIEW_FOG = 1024;         // density, height falloff, base height, anisotropy
public static const uint VIEW_FOG_ALBEDO = 1040;  // rgb, froxel range
public static const uint VIEW_FOG_DIMS = 1056;    // froxels x, y, slices, tile px
public static const uint VIEW_FOG_Z = 1072;       // near, far, scale, bias of the exponential slices
public static const uint VIEW_AO = 1088;          // radius (m), power, AO texture w, h
public static const uint VIEW_SHADOW_OFFSET = 1104;
public static const uint VIEW_TIME = 1120;        // presentation seconds, the previous frame's (= now without history), frame, temporal AA (1/0)
public static const uint VIEW_CAMERA = 1136;      // xyz: the camera's world position relative to the view's anchor (doubles folded)
public static const uint VIEW_PREV = 1152;        // x: the previous frame's view constants (bindless) + 1, 0 = none (velocity passes)
public static const uint VIEW_SKY_ZENITH = 1168;  // rgb, 1 = procedural sky model (0 = the plain sky of VIEW_SKY and the hemisphere)
public static const uint VIEW_SKY_HORIZON = 1184; // rgb, haze exponent
public static const uint VIEW_SKY_GROUND = 1200;  // rgb, cos of the sun disc's radius
public static const uint VIEW_SKY_SUN = 1216;     // disc radiance rgb, glow sharpness
public static const uint VIEW_SKY_GLOW = 1232;    // glow rgb, cloud coverage
public static const uint VIEW_CLOUD_LIT = 1248;   // rgb, cloud scale
public static const uint VIEW_CLOUD_SHADE = 1264; // rgb
public static const uint VIEW_CLOUD_OFFSET = 1280; // xy: drift of the cloud noise
public static const uint VIEW_SKY_SH = 1296;      // 9 x float4: ambient harmonics (rgb)
public static const uint VIEW_FOG_COLOR = 1440;   // the fog's ambient in-scattering
public static const uint VIEW_GRADE_WB = 1456;    // white balance rgb, 1 = grading on
public static const uint VIEW_GRADE_LIFT = 1472;  // rgb, saturation
public static const uint VIEW_GRADE_GAMMA = 1488; // 1 / gamma rgb, contrast
public static const uint VIEW_GRADE_GAIN = 1504;  // rgb, LUT strength
public static const uint VIEW_GRADE_LUT = 1520;   // LUT texture (NONE = none), cells per side
public static const uint VIEW_PROBES = 1536;      // probe table (bindless, NONE = none), grids, reflection probes
public static const uint VIEW_PROBE_ORIGIN = 1552; // this view's origin in the probe table's space
public static const uint VIEW_CELESTIAL = 1568;   // bodies buffer, body count, extra sun count, VIEW_CEL_* flags
public static const uint VIEW_SKY_SUNDIR = 1584;  // xyz: the sky's sun (glow, clouds), w: cloud shadow strength
public static const uint VIEW_STARS = 1600;       // brightness, limit / density, twinkle, seed
public static const uint VIEW_STAR_ROT = 1616;    // 3 x float4: rows of star frame -> world
public static const uint VIEW_STAR_GRID = 1664;   // catalogue buffer, cells per face side, 0, 0
public static const uint VIEW_SUNS = 1680;        // 4 x (direction xyz + shadow set, radiance rgb)
public static const uint VIEW_SHADOW2 = 1808;     // second sun's atlas, cascade count
public static const uint VIEW_CASCADE_VP2 = 1824; // its cascades' view-projections
public static const uint VIEW_SIZE = 2080;

public static const uint VIEW_FX_AO = 1;
public static const uint VIEW_FX_FOG = 2;
public static const uint VIEW_FX_SHARED_CASCADES = 4;
public static const uint VIEW_FX_AUTO_EXPOSURE = 8;
public static const uint VIEW_CEL_SKY = 1;        // a celestial sky: VIEW_SKY_SUNDIR places the glow and clouds
public static const uint VIEW_CEL_CATALOGUE = 2;  // catalogue stars (VIEW_STAR_GRID)
public static const uint VIEW_CEL_PROCEDURAL = 4; // a procedural star field

// View-space position (camera looks down -z) of a pixel's depth through an
// inverse projection; ndc = uv * 2 - 1 as the rasteriser maps it.
public float3 view_position(float4x4 inv_proj, float2 uv, float depth) {
    float4 p = mat_point(inv_proj, float3(uv * 2.0 - 1.0, depth));
    return p.xyz / p.w;
}

// Camera-relative direction of a view-space vector (rigid view: transpose).
public float3 view_to_world_dir(float4x4 view_cols, float3 v) {
    return float3(dot(view_cols[0].xyz, v), dot(view_cols[1].xyz, v), dot(view_cols[2].xyz, v));
}

public static const uint CLUSTER_MAX_LIGHTS = 32;

// KlyMaterialDesc on the GPU (RenderGpuMaterial): 96 bytes.
public static const uint MAT_STRIDE = 96;
public static const uint MAT_DOUBLE_SIDED = 1;
public static const uint MAT_ALPHA_MASK = 2;
public static const uint MAT_ALPHA_BLEND = 4;
public static const uint MAT_UNLIT = 8;
public static const uint MAT_ALPHA_DITHER = 16;

public struct Material {
    public float4 base_color;
    public float roughness, metallic, normal_scale, alpha_cutoff;
    public float3 emissive;
    public uint flags;
    public uint base_tex, normal_tex, mr_tex, emissive_tex;
    public uint occlusion_tex;
    public float occlusion_strength;
    public float wrap; // soft diffuse wrap with a warm tint (skin), 0 = off
    public float toon; // diffuse bands (>= 2), 0 = off
    public uint params;   // shader-graph materials: parameter block buffer (NONE = none)
    public uint samplers; // the renderer's material sampler table (uint per KlyMaterialSampler)
};

public Material load_material(uint buffer, uint index) {
    RWByteAddressBuffer b = buf(buffer);
    uint at = index * MAT_STRIDE;
    Material m;
    m.base_color = asfloat(b.Load4(at));
    float4 p = asfloat(b.Load4(at + 16));
    m.roughness = p.x;
    m.metallic = p.y;
    m.normal_scale = p.z;
    m.alpha_cutoff = p.w;
    uint4 e = b.Load4(at + 32);
    m.emissive = asfloat(e.xyz);
    m.flags = e.w;
    uint4 t = b.Load4(at + 48);
    m.base_tex = t.x;
    m.normal_tex = t.y;
    m.mr_tex = t.z;
    m.emissive_tex = t.w;
    uint4 o = b.Load4(at + 64);
    m.occlusion_tex = o.x;
    m.occlusion_strength = asfloat(o.y);
    m.wrap = asfloat(o.z);
    m.toon = asfloat(o.w);
    uint4 q = b.Load4(at + 80);
    m.params = q.x;
    m.samplers = q.y;
    return m;
}

// Per-draw push constants shared by every mesh pass (DrawPush in
// render_internal.h): 88 bytes.
public struct DrawPush {
    public uint view;
    public uint vertices;
    public uint instances;
    public uint materials;
    public uint material;
    public uint sampler;
    public float fade;     // dither coverage, 1 = everything
    public uint draw_flags; // DRAW_*
    public float3 zone_offset;
    public uint frame;
    public uint prev_instances; // velocity pass: last frame's KlyGpuInstance[] (NONE = as now)
    public uint prev_positions; // velocity pass: last frame's vertex positions, float4 each (skinning; NONE = as now)
    public uint depth;          // velocity pass: the view's depth texture
    public uint textures;       // residency table of streamed textures (NONE without streaming)
    public uint morph;          // KlyGpuMorph[] per vertex (world-shift geometry morphing; NONE = none)
    public float morph_t;       // how far towards the morph target, 0..1
    public uint attrs;          // KlyGpuVertexAttr[] per vertex (UV set 1, colour; NONE = set 0 and white)
    public uint layer;          // terrain-layer draws: the tile's layer constants (material_entries.slang); NONE otherwise
    public uint placements;     // RenderGpuPlacement[] of the frame (NONE = none)
    public uint placement;      // this zone's entry (NONE = placed by zone_offset only)
};

// A zone drawn somewhere else (portal ghosts, KlyViewZone.placement): a
// rigid transform applied to its zone-space geometry before zone_offset,
// and a clip plane in camera-relative space (hardware clip distance in
// every mesh pass). RenderGpuPlacement in render_internal.h: 160 bytes
// (last frame's transform after the plane, for motion vectors).
public struct Placement {
    public float4 r0, r1, r2;   // rows of the 3x4 transform
    public float3 n0, n1, n2;   // rows of its normal matrix
    public float4 plane;        // kept where dot(xyz, p) + w >= 0
    public bool on;
};

public Placement load_placement(uint buffer, uint index) {
    Placement p;
    p.on = buffer != 0xffffffffu && index != 0xffffffffu;
    if (!p.on) {
        p.r0 = float4(1, 0, 0, 0);
        p.r1 = float4(0, 1, 0, 0);
        p.r2 = float4(0, 0, 1, 0);
        p.n0 = float3(1, 0, 0);
        p.n1 = float3(0, 1, 0);
        p.n2 = float3(0, 0, 1);
        p.plane = float4(0, 0, 0, 1);
        return p;
    }
    RWByteAddressBuffer b = buf(buffer);
    uint at = index * 160;
    p.r0 = asfloat(b.Load4(at));
    p.r1 = asfloat(b.Load4(at + 16));
    p.r2 = asfloat(b.Load4(at + 32));
    p.n0 = asfloat(b.Load4(at + 48).xyz);
    p.n1 = asfloat(b.Load4(at + 64).xyz);
    p.n2 = asfloat(b.Load4(at + 80).xyz);
    p.plane = asfloat(b.Load4(at + 96));
    return p;
}

// Last frame's placement (only the transform: place_point / place_dir).
public Placement load_prev_placement(uint buffer, uint index) {
    Placement p = load_placement(buffer, index);
    if (!p.on) return p;
    RWByteAddressBuffer b = buf(buffer);
    uint at = index * 160 + 112;
    p.r0 = asfloat(b.Load4(at));
    p.r1 = asfloat(b.Load4(at + 16));
    p.r2 = asfloat(b.Load4(at + 32));
    return p;
}

public float3 place_point(Placement p, float3 v) {
    if (!p.on) return v;
    return float3(dot(p.r0.xyz, v) + p.r0.w, dot(p.r1.xyz, v) + p.r1.w, dot(p.r2.xyz, v) + p.r2.w);
}
public float3 place_dir(Placement p, float3 v) {
    if (!p.on) return v;
    return float3(dot(p.r0.xyz, v), dot(p.r1.xyz, v), dot(p.r2.xyz, v));
}
public float3 place_normal(Placement p, float3 n) {
    if (!p.on) return n;
    return normalize(float3(dot(p.n0, n), dot(p.n1, n), dot(p.n2, n)));
}
// camera-relative world position -> clip distance (1 without a plane)
public float place_clip(Placement p, float3 world) { return dot(p.plane.xyz, world) + p.plane.w; }

// KlyGpuVertexAttr: 16 bytes (UV set 1, colour as unorm16x4).
public struct VertexAttr {
    public float2 uv1;
    public float4 color;
};

public VertexAttr load_vertex_attr(uint buffer, uint index, float2 uv0) {
    VertexAttr a;
    if (buffer == 0xffffffffu) {
        a.uv1 = uv0;
        a.color = float4(1, 1, 1, 1);
        return a;
    }
    uint4 w = buf(buffer).Load4(index * 16);
    a.uv1 = asfloat(w.xy);
    a.color = float4(float(w.z & 0xffffu), float(w.z >> 16), float(w.w & 0xffffu), float(w.w >> 16)) / 65535.0;
    return a;
}

// World-shift geometry morphing: the vertex blended towards its target.
public Vertex morph_vertex(Vertex v, uint morph, float t, uint vid) {
    if (morph == 0xffffffffu || t <= 0.0) return v;
    uint4 m = buf(morph).Load4(vid * 16);
    v.pos = lerp(v.pos, asfloat(m.xyz), t);
    v.normal = normalize(lerp(v.normal, oct_decode(m.w), t) + 1e-6);
    return v;
}

// A material texture: a bindless index, or a streamed one (top bit set)
// resolved through the residency table to the image holding its resident
// mips; `fallback` until the first upload is done. `t` is not NONE.
public static const uint TEXTURE_STREAMED = 0x80000000u;
public float4 material_sample(uint table, uint t, SamplerState s, float2 uv, float4 fallback) {
    if ((t & TEXTURE_STREAMED) != 0) {
        if (table == 0xffffffffu) return fallback;
        t = buf(table).Load((t & ~TEXTURE_STREAMED) * 4);
        if (t == 0xffffffffu) return fallback;
    }
    return tex(t).Sample(s, uv);
}
public static const uint DRAW_FADE_COMPLEMENT = 1;
public static const uint DRAW_FLIP = 2;

// Temporal dither in [0, 1): a hashed per-pixel threshold that changes every
// frame (TAA averages it into a smooth cross-fade).
public float dither_noise(uint2 px, uint frame) {
    uint h = px.x * 0x8da6b343u ^ px.y * 0xd8163841u ^ (frame & 63u) * 0xcb1ab31fu;
    h = (h ^ (h >> 15)) * 0x2c1b3c6du;
    h = (h ^ (h >> 12)) * 0x297a2d39u;
    h ^= h >> 15;
    return float(h >> 8) / 16777216.0;
}

// True when the fragment is hidden by the zone's cross-fade.
// The alpha test of a masked material (MAT_ALPHA_MASK): below its cutoff,
// or for MAT_ALPHA_DITHER under temporal AA (the view's VIEW_TIME.w) below a
// threshold dithered per pixel and frame around it, which TAA averages into
// soft coverage.
public bool alpha_rejected(uint flags, float a, float cutoff, uint view, float2 frag, uint frame) {
    if ((flags & MAT_ALPHA_MASK) == 0) return false;
    if ((flags & MAT_ALPHA_DITHER) != 0 && asfloat(buf(view).Load(VIEW_TIME + 12)) > 0.5)
        return a < cutoff + (dither_noise(uint2(frag), frame) - 0.5) * 0.5;
    return a < cutoff;
}

// The cross-fade pattern turns with the frame only under temporal AA (the
// view's VIEW_TIME.w), which averages it into a blend; without, it holds
// still, like AO, fog and motion blur noise, so a frame is a function of
// the fade state alone.
public bool dither_discard(DrawPush p, float2 frag) {
    if (p.fade >= 1.0) return false;
    bool temporal = asfloat(buf(p.view).Load(VIEW_TIME + 12)) > 0.5;
    float n = dither_noise(uint2(frag), temporal ? p.frame : 0u);
    if ((p.draw_flags & DRAW_FADE_COMPLEMENT) != 0) return n < 1.0 - p.fade;
    return n >= p.fade;
}

// Vertex -> fragment interface of every mesh pass.
public struct MeshVsOut {
    public float4 pos : SV_Position;
    public float3 world;   // camera-relative position
    public float3 normal;
    public float3 tangent;
    public float tangent_sign;
    public float2 uv;
    public float4 color;   // vertex colour (white without)
    public float clip : SV_ClipDistance; // placement clip plane (portal ghosts)
};

// Fullscreen triangle (post passes, sky).
public struct FullscreenOut {
    public float4 pos : SV_Position;
    public float2 uv;
};

public FullscreenOut fullscreen_vertex(uint vid, float z) {
    float2 p = float2(float((vid << 1) & 2), float(vid & 2));
    FullscreenOut o;
    o.pos = float4(p * 2.0 - 1.0, z, 1.0);
    o.uv = p;
    return o;
}

public float3 srgb_encode(float3 c) {
    c = saturate(c);
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(c, float3(1.0 / 2.4)) - 0.055;
    return float3(c.x <= 0.0031308 ? lo.x : hi.x, c.y <= 0.0031308 ? lo.y : hi.y, c.z <= 0.0031308 ? lo.z : hi.z);
}

public float3 srgb_decode(float3 c) {
    float3 lo = c / 12.92;
    float3 hi = pow((c + 0.055) / 1.055, float3(2.4));
    return float3(c.x <= 0.04045 ? lo.x : hi.x, c.y <= 0.04045 ? lo.y : hi.y, c.z <= 0.04045 ? lo.z : hi.z);
}

public float luminance(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
