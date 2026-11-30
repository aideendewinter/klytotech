// Terrain: chunk grids pulled from the tile's vertex buffer (position and
// octahedral normal, 16 bytes), splat layers blended from RGBA8 weight
// textures with procedural detail, and holes discarded per full-resolution
// triangle (a triangle exists only if none of its three samples is a hole,
// like the physics heightfield). Foliage: instanced low meshes.
// The *_lit fragment shaders shade with the renderer's lighting (its view
// constants in `light_view`: sun with cascaded shadows, clustered lights,
// screen-space AO; lighting.slang); fs_terrain_depth serves the depth
// pre-pass and the shadow cascades (holes cast no shadow).
// Layouts match engine/terrain/terrain_render.c.
import bindless;
import render_common;
import lighting;

struct TerrainPush {
    uint view;          // TerrainViewData buffer
    uint vertices;      // KlyTerrainVertex[]
    uint splat0;        // layers 0-3
    uint splat1;        // layers 4-7 (0xffffffff = none)
    uint holes;         // R8, 1 = hole
    uint sampler;       // linear clamp
    uint materials;     // TerrainMaterials buffer
    uint res;           // samples per side
    uint layers;
    uint light_view;    // the renderer's view constants (lit pipelines)
    uint offsets;       // vertex offsets of the terrain's material layers (float4 per vertex; NONE = none)
    uint off_base;      // this tile's first vertex in them
    float3 offset;      // tile origin relative to the camera
    uint surface_share; // fs_terrain_lit_blend: the toon layers' share (R16F)
    float2 tile_size;   // metres
    float2 noise_origin; // tile origin, wrapped, for stable detail noise
    uint4 surface;      // fs_terrain_lit_blend: the material layers' surface targets (material_entries.slang)
};
[[vk::push_constant]] ConstantBuffer<TerrainPush> pc;

// TerrainViewData: view-projection columns, sun direction, sun colour, ambient.
struct View {
    float4 c0, c1, c2, c3;
    float4 sun_dir, sun_color, ambient;
};

View load_tview(uint b) {
    RWByteAddressBuffer v = buf(b);
    View o;
    o.c0 = asfloat(v.Load4(0));
    o.c1 = asfloat(v.Load4(16));
    o.c2 = asfloat(v.Load4(32));
    o.c3 = asfloat(v.Load4(48));
    o.sun_dir = asfloat(v.Load4(64));
    o.sun_color = asfloat(v.Load4(80));
    o.ambient = asfloat(v.Load4(96));
    return o;
}

float hash2(int2 p) {
    uint h = uint(p.x) * 0x8da6b343u ^ uint(p.y) * 0xd8163841u;
    h = (h ^ (h >> 15)) * 0x2c1b3c6du;
    h = (h ^ (h >> 12)) * 0x297a2d39u;
    return float(h >> 8) / 16777216.0;
}

float value_noise(float2 p) {
    float2 i = floor(p), f = p - i;
    f = f * f * (3.0 - 2.0 * f);
    int2 c = int2(i);
    float a = hash2(c), b = hash2(c + int2(1, 0)), d = hash2(c + int2(0, 1)), e = hash2(c + int2(1, 1));
    return lerp(lerp(a, b, f.x), lerp(d, e, f.x), f.y);
}

float3 lit(View v, float3 albedo, float3 n) {
    float ndl = max(dot(normalize(n), v.sun_dir.xyz), 0.0);
    return albedo * (v.ambient.rgb + v.sun_color.rgb * ndl);
}

struct VsOut {
    float4 pos : SV_Position;
    float3 normal;
    float2 local;       // tile-local x, z
    float3 world;       // camera-relative position
};

// Shading with the renderer's lights: rough dielectric, the sky's ambient
// and its reflection, darkened by screen-space AO.
float3 lit_full(uint lv, float3 albedo, float3 n, float3 world, float2 frag, float roughness) {
    RWByteAddressBuffer vb = buf(lv);
    Surface s;
    s.albedo = albedo;
    s.f0 = float3(0.04, 0.04, 0.04);
    s.alpha = roughness * roughness;
    s.n = n;
    s.v = normalize(asfloat(vb.Load3(VIEW_EYE)) - world);
    s.wrap = 0.0;
    s.toon = 0.0;
    s.ramp = 0xffffffffu;
    s.ramp_sampler = 0;
    float view_depth = -mat_point(load_mat(lv, VIEW_VIEW), world).z;
    float3 c = direct_lighting(lv, s, world, n, frag, view_depth);
    float3 hemi = sky_ambient(lv, n);
    float ndv = max(dot(n, s.v), 1e-4);
    float3 env = sky_specular(lv, reflect(-s.v, n), roughness, hemi);
    return c + (albedo * hemi + env_brdf(s.f0, roughness, ndv) * env) * screen_ao(lv, frag);
}

[shader("vertex")]
VsOut vs_terrain(uint vid: SV_VulkanVertexID) {
    uint4 a = buf(pc.vertices).Load4(vid * 16);
    float3 p = asfloat(a.xyz);
    View v = load_tview(pc.view);
    VsOut o;
    o.local = p.xz;
    if (pc.offsets != 0xffffffffu) p += asfloat(buf(pc.offsets).Load3((pc.off_base + vid) * 16)); // material layers' vertex offsets
    float3 rel = p + pc.offset;
    o.pos = v.c0 * rel.x + v.c1 * rel.y + v.c2 * rel.z + v.c3;
    o.normal = oct_decode(a.w);
    o.world = rel;
    return o;
}

// A full-resolution triangle with a hole sample is not there.
bool terrain_hole(float2 local) {
    float q = float(pc.res - 1);
    float2 s = local / pc.tile_size * q;
    int2 c = clamp(int2(floor(s)), int2(0, 0), int2(pc.res - 2, pc.res - 2));
    float2 f = s - float2(c);
    Texture2D ht = tex(pc.holes);
    float h00 = ht.Load(int3(c, 0)).r;
    float h11 = ht.Load(int3(c + int2(1, 1), 0)).r;
    float hc = f.y > f.x ? ht.Load(int3(c + int2(0, 1), 0)).r : ht.Load(int3(c + int2(1, 0), 0)).r;
    return h00 + h11 + hc > 0.5;
}

// TerrainMaterials: 8 layer colours (float4), 8 detail strengths (float),
// then 16 foliage colours (float4) and 16 foliage sizes (float).
float3 terrain_albedo(float2 local) {
    float2 s = local / pc.tile_size * float(pc.res - 1);
    float2 uv = (s + 0.5) / float(pc.res);
    float4 w0 = tex(pc.splat0).SampleLevel(smp(pc.sampler), uv, 0);
    float4 w1 = pc.splat1 != 0xffffffffu ? tex(pc.splat1).SampleLevel(smp(pc.sampler), uv, 0) : float4(0, 0, 0, 0);
    float w[8] = { w0.x, w0.y, w0.z, w0.w, w1.x, w1.y, w1.z, w1.w };
    RWByteAddressBuffer m = buf(pc.materials);
    float2 wp = local + pc.noise_origin;
    float n1 = value_noise(wp * 0.6), n2 = value_noise(wp * 0.13 + 17.0);
    float detail = n1 * 0.6 + n2 * 0.4 - 0.5;
    float3 albedo = float3(0, 0, 0);
    float total = 0;
    for (uint l = 0; l < pc.layers; l++) {
        float3 col = asfloat(m.Load3(l * 16));
        float d = asfloat(m.Load(128 + l * 4));
        albedo += w[l] * col * (1.0 + d * detail);
        total += w[l];
    }
    return albedo / max(total, 1e-4);
}

[shader("fragment")]
float4 fs_terrain(VsOut i) : SV_Target {
    if (terrain_hole(i.local)) discard;
    return float4(lit(load_tview(pc.view), terrain_albedo(i.local), i.normal), 1.0);
}

[shader("fragment")]
float4 fs_terrain_lit(VsOut i) : SV_Target {
    if (terrain_hole(i.local)) discard;
    return float4(lit_full(pc.light_view, terrain_albedo(i.local), normalize(i.normal), i.world, i.pos.xy, 0.9), 1.0);
}

// Material layers blend surfaces: the terrain's own layers (the material
// layers' colours are zero in TerrainMaterials, so terrain_albedo is their
// weighted share) give a rough dielectric surface with the geometric
// normal, the material layers' weighted surfaces come from pc.surface, and
// the blend is lit once, with the function every mesh material ends in;
// where toon layers share the pixel with smooth ones (pc.surface_share),
// it is lit toon (their bands and wrap) and smooth and the two mixed by
// the toon share.
[shader("fragment")]
float4 fs_terrain_lit_blend(VsOut i) : SV_Target {
    if (terrain_hole(i.local)) discard;
    int3 px = int3(int2(i.pos.xy), 0);
    float4 s0 = tex(pc.surface.x).Load(px), s1 = tex(pc.surface.y).Load(px);
    float4 s2 = tex(pc.surface.z).Load(px), s3 = tex(pc.surface.w).Load(px);
    float own = saturate(1.0 - s0.a); // the terrain's own layers' share
    float unlit = saturate(s3.a);    // unlit material layers' share
    float lit = max(1.0 - unlit, 1e-3); // the lit layers' (own included), lit once
    float3 ng = normalize(i.normal);
    LitSurface ls = lit_surface_default();
    ls.base = (terrain_albedo(i.local) + s0.rgb) / lit;
    ls.metallic = s2.x / lit;
    ls.roughness = (own * 0.9 + s2.y) / lit;
    float3 n = own * ng + s1.xyz;
    ls.n = dot(n, n) > 1e-8 ? normalize(n) : ng;
    ls.ng = ng;
    ls.occlusion = (own + s1.w) / max(own + s0.a, 1e-3);
    ls.emissive = s3.rgb / lit; // scaled back below with the lit share
    float t = min(tex(pc.surface_share).Load(px).r, lit); // the toon layers' share
    bool any_toon = t > 1e-3, all_toon = any_toon && t >= lit - 1e-3;
    float3 smooth = float3(0, 0, 0), toon = float3(0, 0, 0);
    if (!all_toon) smooth = lit_color(pc.light_view, ls, i.world, i.pos.xy);
    if (any_toon) {
        float bands = s2.z / t; // the toon layers' bands and wrap, over their share
        ls.toon = bands >= 2.0 ? round(bands) : 0.0;
        ls.wrap = saturate(s2.w / t);
        toon = lit_color(pc.light_view, ls, i.world, i.pos.xy);
    }
    float3 c = !any_toon ? smooth : all_toon ? toon : (toon * t + smooth * (lit - t)) / lit;
    return float4(c * lit, 1.0);
}

[shader("fragment")]
void fs_terrain_depth(VsOut i) {
    if (terrain_hole(i.local)) discard;
}

// Motion vectors of the terrain where material layers animate its
// vertices (waves): the velocity pass draws each visible chunk with this
// frame's offsets (pc.offsets) and last frame's (pc.surface.x: the same
// layers evaluated with last frame's inputs, cs_terrain_offset with
// TERRAIN_PREV_FRAME), rasterised like the depth pass, and writes
// previous minus current NDC through the renderer's view constants
// (pc.light_view: VIEW_UNJIT_VP, VIEW_PREV_VP, which folds the camera's
// motion in) where the terrain is the visible surface (pc.surface.y: the
// view's depth).
struct VelOut {
    float4 pos : SV_Position;
    float2 local;
    float4 cur;
    float4 prev;
};

[shader("vertex")]
VelOut vs_terrain_velocity(uint vid: SV_VulkanVertexID) {
    uint4 a = buf(pc.vertices).Load4(vid * 16);
    float3 p = asfloat(a.xyz), now = p, before = p;
    View v = load_tview(pc.view);
    if (pc.offsets != 0xffffffffu) now += asfloat(buf(pc.offsets).Load3((pc.off_base + vid) * 16));
    if (pc.surface.x != 0xffffffffu) before += asfloat(buf(pc.surface.x).Load3((pc.off_base + vid) * 16));
    float3 rel = now + pc.offset;
    VelOut o;
    o.pos = v.c0 * rel.x + v.c1 * rel.y + v.c2 * rel.z + v.c3;
    o.local = p.xz;
    o.cur = mat_point(load_mat(pc.light_view, VIEW_UNJIT_VP), rel);
    o.prev = mat_point(load_mat(pc.light_view, VIEW_PREV_VP), before + pc.offset);
    return o;
}

[shader("fragment")]
float2 fs_terrain_velocity(VelOut i) : SV_Target {
    if (terrain_hole(i.local)) discard;
    float scene = tex(pc.surface.y).Load(int3(int2(i.pos.xy), 0)).r;
    if (i.pos.z > scene + 2.0 * fwidth(i.pos.z) + 1e-6) discard; // behind the visible surface
    float2 cur = i.cur.xy / max(i.cur.w, 1e-6), prev = i.prev.xy / max(i.prev.w, 1e-6);
    return prev - cur;
}

// ---- foliage ----

struct FoliagePush {
    uint view;
    uint vertices;      // shape mesh (KlyTerrainVertex[])
    uint instances;     // FoliageGpuInstance[]: pos.xyz, yaw, scale, pad*3 (32 bytes)
    uint materials;
    uint type;
    uint light_view;    // the renderer's view constants (lit pipeline)
    float skip;         // fraction of instances not drawn (render.foliage.density)
    uint pad2;
    float3 offset;      // zone origin relative to the camera
    float pad3;
};
[[vk::push_constant]] ConstantBuffer<FoliagePush> fp;

// A stable per-instance threshold in [0, 1): thinning by density drops the
// same instances every frame, evenly over the area.
float instance_hash(uint i) {
    uint h = i * 0x9e3779b1u;
    h = (h ^ (h >> 16)) * 0x85ebca6bu;
    h ^= h >> 13;
    return float(h >> 8) / 16777216.0;
}

struct FsIn {
    float4 pos : SV_Position;
    float3 normal;
    float shade;
    float3 world;
};

[shader("vertex")]
FsIn vs_foliage(uint vid: SV_VulkanVertexID, uint iid: SV_VulkanInstanceID) {
    uint4 a = buf(fp.vertices).Load4(vid * 16);
    float3 p = asfloat(a.xyz);
    float3 n = oct_decode(a.w);
    RWByteAddressBuffer ib = buf(fp.instances);
    float4 ia = asfloat(ib.Load4(iid * 32));
    float scale = asfloat(ib.Load(iid * 32 + 16));
    RWByteAddressBuffer m = buf(fp.materials);
    float size = asfloat(m.Load(160 + 256 + fp.type * 4));
    float cy = cos(ia.w), sy = sin(ia.w);
    float3 rp = float3(p.x * cy + p.z * sy, p.y, -p.x * sy + p.z * cy) * (scale * size);
    float3 rn = float3(n.x * cy + n.z * sy, n.y, -n.x * sy + n.z * cy);
    float3 rel = ia.xyz + rp + fp.offset;
    View v = load_tview(fp.view);
    FsIn o;
    o.pos = v.c0 * rel.x + v.c1 * rel.y + v.c2 * rel.z + v.c3;
    if (fp.skip > 0.0 && instance_hash(iid) < fp.skip) o.pos = float4(2.0, 2.0, 2.0, 1.0); // outside the clip volume
    o.normal = rn;
    o.shade = 0.75 + 0.25 * p.y; // darker at the base
    o.world = rel;
    return o;
}

[shader("fragment")]
float4 fs_foliage(FsIn i, bool front: SV_IsFrontFace) : SV_Target {
    RWByteAddressBuffer m = buf(fp.materials);
    float3 col = asfloat(m.Load3(160 + fp.type * 16));
    float3 n = normalize(i.normal) * (front ? 1.0 : -1.0);
    return float4(lit(load_tview(fp.view), col * i.shade, n), 1.0);
}

[shader("fragment")]
float4 fs_foliage_lit(FsIn i, bool front: SV_IsFrontFace) : SV_Target {
    RWByteAddressBuffer m = buf(fp.materials);
    float3 col = asfloat(m.Load3(160 + fp.type * 16));
    float3 n = normalize(i.normal) * (front ? 1.0 : -1.0);
    return float4(lit_full(fp.light_view, col * i.shade, n, i.world, i.pos.xy, 0.8), 1.0);
}
