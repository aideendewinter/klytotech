// Terrain: chunk grids pulled from the tile's vertex buffer (position and
// octahedral normal, 16 bytes), splat layers blended from RGBA8 weight
// textures, each painted with its style (a procedural painterly texture
// and normal map tinted by the layer's colour, rock projected on three
// axes) or its plain colour with value noise, and holes discarded per
// full-resolution triangle (a triangle exists only if none of its three
// samples is a hole, like the physics heightfield). Foliage: instanced
// procedural plants (or meshes) with painterly cut-out cards, swaying in
// the wind, levels of detail cross-faded by distance.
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
    uint surface_share; // fs_terrain_lit_blend: the toon share target
    float2 tile_size;   // metres
    float2 noise_origin; // tile origin, wrapped, for stable detail noise
    uint4 surface;      // fs_terrain_lit_blend: the material layers' surface targets (material_entries.slang)
};
[[vk::push_constant]] ConstantBuffer<TerrainPush> pc;

// TerrainViewData: view-projection columns, sun direction, sun colour,
// ambient (w: presentation seconds, when there are no view constants).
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

// TerrainMaterials (engine/terrain/terrain_render.c Materials): byte offsets.
static const uint M_DETAIL = 128;    // float[8]
static const uint M_STYLE = 160;     // uint[8]: KlyTerrainStyle per layer
static const uint M_STYLE_TEX = 192; // uint[8]: albedo, normal map of styles 1..4
static const uint M_SLOT_TEX = 224;  // uint[16]: texture per KlyProcSlot (NONE = untextured), [15] = the wrap sampler
static const uint M_WIND = 288;      // float4: direction x, z, strength
static const uint M_TYPES = 304;     // FoliageTypeGpu[16], 128 bytes each
static const uint M_TYPE_SIZE = 128;
static const uint NONE = 0xffffffffu;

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

// The same with wrapped diffuse (soft foliage).
float3 lit_wrap(View v, float3 albedo, float3 n, float wrap) {
    float ndl = saturate((dot(normalize(n), v.sun_dir.xyz) + wrap) / (1.0 + wrap));
    return albedo * (v.ambient.rgb + v.sun_color.rgb * ndl);
}

struct VsOut {
    float4 pos : SV_Position;
    float3 normal;
    float3 local;       // tile-local x, height, z
    float3 world;       // camera-relative position
};

// Shading with the renderer's lights: rough dielectric, the sky's ambient
// and its reflection, darkened by screen-space AO. `wrap` softens the
// terminator, `spec` scales the sky's reflection (foliage: thin, matte
// shapes that would otherwise catch the blue sky at grazing angles).
float3 lit_full(uint lv, float3 albedo, float3 n, float3 world, float2 frag, float roughness, float wrap, float spec) {
    return lit_full_metal(lv, albedo, 0.0, n, world, frag, roughness, wrap, spec);
}

// The same with a metalness (models' foliage materials).
float3 lit_full_metal(uint lv, float3 base, float metal, float3 n, float3 world, float2 frag, float roughness, float wrap,
                      float spec) {
    RWByteAddressBuffer vb = buf(lv);
    Surface s;
    float3 albedo = base * (1.0 - metal);
    s.albedo = albedo;
    s.f0 = lerp(float3(0.04, 0.04, 0.04), base, metal);
    s.alpha = roughness * roughness;
    s.n = n;
    s.v = normalize(asfloat(vb.Load4(VIEW_EYE).xyz) - world);
    s.wrap = wrap;
    s.toon = 0.0;
    s.ramp = 0xffffffffu;
    s.ramp_sampler = 0;
    float view_depth = -mat_point(load_mat(lv, VIEW_VIEW), world).z;
    float3 c = direct_lighting(lv, s, world, n, frag, view_depth);
    float3 hemi = sky_ambient(lv, n);
    float ndv = max(dot(n, s.v), 1e-4);
    float3 env = sky_specular(lv, reflect(-s.v, n), roughness, hemi);
    return c + (albedo * hemi + env_brdf(s.f0, roughness, ndv) * env * spec) * screen_ao(lv, frag);
}

[shader("vertex")]
VsOut vs_terrain(uint vid: SV_VulkanVertexID) {
    uint4 a = buf(pc.vertices).Load4(vid * 16);
    float3 p = asfloat(a.xyz);
    View v = load_tview(pc.view);
    VsOut o;
    o.local = p;
    if (pc.offsets != 0xffffffffu) p += asfloat(buf(pc.offsets).Load4((pc.off_base + vid) * 16).xyz); // material layers' vertex offsets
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

// Metres one tile of a style's texture covers.
float style_scale(uint style) { return style == 1 ? 4.0 : style == 2 ? 3.5 : style == 3 ? 6.0 : 4.5; }

struct TerrainSurf {
    float3 albedo;      // the own layers' share (material layers' colours are zero)
    float3 n;           // shading normal
};

// The layers' painted surface: TerrainMaterials holds 8 layer colours
// (float4), 8 detail strengths, 8 styles and the styles' textures. A
// styled layer is its texture (tint multipliers around 1) times its
// colour, with its normal map; rock is projected on three axes so steep
// slopes don't stretch. Plain layers are their colour with value noise.
TerrainSurf terrain_surface(float3 local, float3 ng) {
    float2 s = local.xz / pc.tile_size * float(pc.res - 1);
    float2 uv = (s + 0.5) / float(pc.res);
    float4 w0 = tex(pc.splat0).SampleLevel(smp(pc.sampler), uv, 0);
    float4 w1 = pc.splat1 != 0xffffffffu ? tex(pc.splat1).SampleLevel(smp(pc.sampler), uv, 0) : float4(0, 0, 0, 0);
    float w[8] = { w0.x, w0.y, w0.z, w0.w, w1.x, w1.y, w1.z, w1.w };
    RWByteAddressBuffer m = buf(pc.materials);
    float2 wp = local.xz + pc.noise_origin;
    float n1 = value_noise(wp * 0.6), n2 = value_noise(wp * 0.13 + 17.0);
    float detail = n1 * 0.6 + n2 * 0.4 - 0.5;
    SamplerState ws = smp(m.Load(M_SLOT_TEX + 15 * 4));
    float3 albedo = float3(0, 0, 0), tn = float3(0, 0, 0);
    float total = 0;
    for (uint l = 0; l < pc.layers; l++) {
        if (w[l] <= 0.002) continue;
        float3 col = asfloat(m.Load4(l * 16).xyz);
        float d = asfloat(m.Load(M_DETAIL + l * 4));
        uint style = m.Load(M_STYLE + l * 4);
        total += w[l];
        if (style == 0 || style > 4) {
            albedo += w[l] * col * (1.0 + d * detail);
            tn += w[l] * float3(0, 0, 1);
            continue;
        }
        Texture2D at = tex(m.Load(M_STYLE_TEX + (style - 1) * 8)), nt = tex(m.Load(M_STYLE_TEX + (style - 1) * 8 + 4));
        float k = 1.0 / style_scale(style);
        float4 a;
        float3 nn;
        if (style == 3 && ng.y < 0.85) { // steep rock: three projections, the top one with its normal map
            float3 bw = pow(abs(ng), float3(4, 4, 4));
            bw /= bw.x + bw.y + bw.z;
            float3 pw = float3(wp.x, local.y, wp.y) * k;
            a = at.Sample(ws, pw.xz) * bw.y + at.Sample(ws, pw.zy + 0.37) * bw.x + at.Sample(ws, pw.xy + 0.71) * bw.z;
            float3 nm = nt.Sample(ws, pw.xz).xyz * 2.0 - 1.0;
            nn = normalize(lerp(float3(0, 0, 1), nm, bw.y) + float3(0, 0, 1e-4));
        } else {
            float2 tuv = wp * k;
            a = at.Sample(ws, tuv);
            nn = nt.Sample(ws, tuv).xyz * 2.0 - 1.0;
        }
        albedo += w[l] * col * a.rgb * 2.0 * (1.0 + d * detail * 0.6);
        tn += w[l] * nn;
    }
    TerrainSurf o;
    o.albedo = albedo / max(total, 1e-4);
    float3 t = normalize(float3(1, 0, 0) - ng * ng.x + float3(0, 0, 1e-5));
    float3 b = cross(t, ng);
    float3 n = t * tn.x + b * tn.y + ng * max(tn.z, 1e-3);
    o.n = dot(n, n) > 1e-8 ? normalize(n) : ng;
    return o;
}

float3 terrain_albedo(float3 local) { return terrain_surface(local, float3(0, 1, 0)).albedo; }

[shader("fragment")]
float4 fs_terrain(VsOut i) : SV_Target {
    if (terrain_hole(i.local.xz)) discard;
    TerrainSurf s = terrain_surface(i.local, normalize(i.normal));
    return float4(lit(load_tview(pc.view), s.albedo, s.n), 1.0);
}

[shader("fragment")]
float4 fs_terrain_lit(VsOut i) : SV_Target {
    if (terrain_hole(i.local.xz)) discard;
    TerrainSurf s = terrain_surface(i.local, normalize(i.normal));
    return float4(lit_full(pc.light_view, s.albedo, s.n, i.world, i.pos.xy, 0.9, 0.0, 1.0), 1.0);
}

// Material layers blend surfaces: the terrain's own layers (the material
// layers' colours are zero in TerrainMaterials, so terrain_surface is their
// weighted share) give a rough dielectric surface with their painted
// normal, the material layers' weighted surfaces come from pc.surface, and
// the blend is lit once, with the function every mesh material ends in;
// where toon layers share the pixel with smooth ones (pc.surface_share),
// it is lit toon (their bands and wrap) and smooth and the two mixed by
// the toon share.
[shader("fragment")]
float4 fs_terrain_lit_blend(VsOut i) : SV_Target {
    if (terrain_hole(i.local.xz)) discard;
    int3 px = int3(int2(i.pos.xy), 0);
    float4 s0 = tex(pc.surface.x).Load(px), s1 = tex(pc.surface.y).Load(px);
    float4 s2 = tex(pc.surface.z).Load(px), s3 = tex(pc.surface.w).Load(px);
    float own = saturate(1.0 - s0.a); // the terrain's own layers' share
    float unlit = saturate(s3.a);    // unlit material layers' share
    float lit = max(1.0 - unlit, 1e-3); // the lit layers' (own included), lit once
    float3 ng = normalize(i.normal);
    TerrainSurf ts = terrain_surface(i.local, ng);
    LitSurface ls = lit_surface_default();
    ls.base = (ts.albedo + s0.rgb) / lit;
    ls.metallic = s2.x / lit;
    ls.roughness = (own * 0.9 + s2.y) / lit;
    float3 n = own * ts.n + s1.xyz;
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
    if (terrain_hole(i.local.xz)) discard;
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
    if (pc.offsets != 0xffffffffu) now += asfloat(buf(pc.offsets).Load4((pc.off_base + vid) * 16).xyz);
    if (pc.surface.x != 0xffffffffu) before += asfloat(buf(pc.surface.x).Load4((pc.off_base + vid) * 16).xyz);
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

// ---- foliage ----------------------------------------------------------------------------
// Instances (32 bytes: zone-local position, yaw, scale, a random number)
// of a type's shape or mesh (24-byte vertices: position, octahedral
// normal, uv as two halves, slot | wind weight << 8 | occlusion << 16 |
// flags << 24). One draw covers runs of instances for one level of
// detail: the vertex shader keeps the instances whose distance falls in
// that level's band and passes the cross-fade to the fragment, which
// dithers it (complementary between neighbouring levels, so a fading
// pair always covers each pixel once) and cuts cards by their alpha.
// Under temporal AA (the view constants' VIEW_TIME.w) the dither turns
// every frame and resolves into soft fades and edges.

struct FoliagePush {
    uint view;
    uint vertices;      // FoliageVertex[]
    uint instances;     // FoliageGpuInstance[]
    uint materials;
    uint type;
    uint light_view;    // the renderer's view constants (time, TAA, lighting); NONE = none
    float skip;         // fraction of instances not drawn (render.foliage.density)
    uint lod;           // the level of detail this draw holds
    float3 offset;      // zone origin relative to the camera
    uint frame;
    float2 origin;      // zone origin xz, wrapped every 4096 m (wind gusts)
    uint depth;         // velocity: the view's depth texture
    uint textures;      // the renderer's residency table (models' streamed textures); NONE = none
};
[[vk::push_constant]] ConstantBuffer<FoliagePush> fp;

static const uint SLOT_BLADE = 0, SLOT_STEM = 1, SLOT_PETAL = 2, SLOT_CENTRE = 3, SLOT_LEAF_CARD = 4, SLOT_CANOPY = 5,
                  SLOT_NEEDLE_CARD = 6, SLOT_NEEDLE_FILL = 7, SLOT_BARK = 8, SLOT_STONE = 9, SLOT_PALE_BARK = 10, SLOT_MESH = 16;
static const uint VERTEX_CARD = 1, VERTEX_TRIPLANAR = 2;
static const float LOD_FADE = 0.15;  // share of a level's start distance it fades in over
static const float FAR_FADE = 0.2;   // share of the far distance the last level fades out over

// A stable per-instance threshold in [0, 1): thinning by density drops the
// same instances every frame, evenly over the area.
float instance_hash(uint i) {
    uint h = i * 0x9e3779b1u;
    h = (h ^ (h >> 16)) * 0x85ebca6bu;
    h ^= h >> 13;
    return float(h >> 8) / 16777216.0;
}

struct FVert {
    float3 pos, n;
    float2 uv;
    uint slot, flags;
    float bend, ao;
};

FVert load_fvert(uint vid) {
    RWByteAddressBuffer b = buf(fp.vertices);
    uint3 p = load3(b, vid * 24), q = load3(b, vid * 24 + 12);
    FVert v;
    v.pos = asfloat(p);
    v.n = oct_decode(q.x);
    v.uv = float2(f16tof32(q.y & 0xffffu), f16tof32(q.y >> 16));
    v.slot = q.z & 0xffu;
    v.bend = float((q.z >> 8) & 0xffu) / 255.0;
    v.ao = float((q.z >> 16) & 0xffu) / 255.0;
    v.flags = q.z >> 24;
    return v;
}

struct FType {
    float3 color;
    float size;
    float3 stem;
    float wind;
    float4 lod;         // level 1 start, level 2 start, far distance, levels
};

FType load_ftype(uint type) {
    RWByteAddressBuffer m = buf(fp.materials);
    uint at = M_TYPES + type * M_TYPE_SIZE;
    float4 a = asfloat(m.Load4(at)), b = asfloat(m.Load4(at + 16));
    FType t;
    t.color = a.rgb;
    t.size = a.w;
    t.stem = b.rgb;
    t.wind = b.w;
    t.lod = asfloat(m.Load4(at + 32));
    return t;
}

// Presentation seconds now and last frame (the renderer's view constants
// when there are some, else the terrain view's).
float2 foliage_time() {
    if (fp.light_view != NONE) return asfloat(buf(fp.light_view).Load2(VIEW_TIME));
    float t = asfloat(buf(fp.view).Load(108));
    return float2(t, t);
}

bool foliage_taa() { return fp.light_view != NONE && asfloat(buf(fp.light_view).Load(VIEW_TIME + 12)) > 0.5; }

// Wind: gusts roll over the ground along the wind (world-space value
// noise drifting with time), each plant sways from its root (weight
// `bend`, 0 at the root), with a phase of its own, and its leaves and tips
// flutter. Tips swing in an arc (they drop a little as they lean).
float3 wind_offset(float t, float2 wxz, float3 p, float bend, float rnd, float height, float weight) {
    float4 wind = asfloat(buf(fp.materials).Load4(M_WIND));
    float strength = wind.z * weight;
    if (strength <= 0.0 || bend <= 0.0) return float3(0, 0, 0);
    float2 dir = wind.xy;
    float2 q = wxz * 0.04 - dir * (t * 0.55);
    float gust = value_noise(q) * 0.7 + value_noise(q * 2.3 + 17.0) * 0.3;
    float sway = strength * (0.25 + 0.95 * gust * gust);
    float osc = sin(t * (1.2 + 0.5 * rnd) + rnd * 6.2831 + dot(wxz, dir) * 0.11);
    float amp = bend * sway * (0.06 + 0.03 * height);
    float2 perp = float2(-dir.y, dir.x);
    float2 d = dir * amp * (0.62 + 0.38 * osc) + perp * amp * 0.2 * sin(t * 1.7 + rnd * 11.0);
    float flutter = bend * bend * sway * 0.02 * sqrt(max(height, 0.1)) * sin(t * 6.3 + dot(p, float3(5.1, 3.7, 4.3)) + rnd * 9.0);
    float3 off = float3(d.x + flutter, flutter * 0.5, d.y - flutter * 0.7);
    off.y -= 0.5 * dot(d, d) / max(height, 0.25);
    return off;
}

struct FsIn {
    float4 pos : SV_Position;
    float3 normal;
    float3 world;       // camera-relative
    float2 uv;
    float3 obj;         // the shape's own (unit) position: projections, noise
    float3 nobj;
    float ao;
    nointerpolation uint slot;
    nointerpolation uint flags;
    nointerpolation float4 inst; // random number, fade in, fade out, far fade
};

// Crowding and age of trees (kly_foliage_crowding; 0 and 0.5 for the rest):
// a crowded crown grows narrower and taller and is shaded towards its
// base, an old tree's crown spreads wider and darker. `crown` is the
// vertex's bend weight (0 on the trunk, 1 at the tips).
float3 crown_shape(float3 p, float crown, float crowd, float age, out float shade) {
    float spread = (1.0 - 0.3 * crowd) * (1.0 + 0.24 * (age - 0.5));
    float lift = 1.0 + 0.15 * crowd;
    shade = (1.0 - 0.35 * crowd * (1.0 - crown)) * (1.0 - 0.1 * (age - 0.5));
    return float3(p.x * lerp(1.0, spread, crown), p.y * lerp(1.0, lift, crown), p.z * lerp(1.0, spread, crown));
}

// A vertex of instance `iid` placed with this frame's wind (and `prev_rel`
// with last frame's), outside the clip volume when the instance isn't in
// this draw's level band, thinned out, or past the far distance.
FsIn foliage_vertex(uint vid, uint iid, out float3 prev_rel) {
    FVert v = load_fvert(vid);
    RWByteAddressBuffer ib = buf(fp.instances);
    float4 ia = asfloat(ib.Load4(iid * 32));
    float4 ib2 = asfloat(ib.Load4(iid * 32 + 16));
    float scale = ib2.x, rnd = ib2.y;
    FType ty = load_ftype(fp.type);
    float s = scale * ty.size;
    float cy = cos(ia.w), sy = sin(ia.w);
    float shade;
    float3 p = crown_shape(v.pos, v.bend, ib2.z, ib2.w, shade);
    float3 rp = float3(p.x * cy + p.z * sy, p.y, -p.x * sy + p.z * cy) * s;
    float3 rn = float3(v.n.x * cy + v.n.z * sy, v.n.y, -v.n.x * sy + v.n.z * cy);
    float3 base = ia.xyz + fp.offset;
    float2 wxz = fp.origin + ia.xz;
    float2 t = foliage_time();
    float3 rel = base + rp + wind_offset(t.x, wxz, p, v.bend, rnd, s, ty.wind);
    prev_rel = base + rp + wind_offset(t.y, wxz, p, v.bend, rnd, s, ty.wind);
    // the level band and the fades
    float d = length(base);
    uint levels = uint(ty.lod.w);
    float start = fp.lod == 0 ? 0.0 : fp.lod == 1 ? ty.lod.x : ty.lod.y;
    bool last = fp.lod + 1 >= levels;
    float next = last ? 1e30 : fp.lod == 0 ? ty.lod.x : ty.lod.y;
    float win = start * LOD_FADE, wout = next * LOD_FADE;
    float t_in = fp.lod == 0 ? 1.0 : saturate((d - (start - win)) / max(win, 1e-3));
    float t_out = last ? 0.0 : saturate((d - (next - wout)) / max(wout, 1e-3));
    float far_fade = saturate((ty.lod.z - d) / max(FAR_FADE * ty.lod.z, 1e-3));
    View view = load_tview(fp.view);
    FsIn o;
    o.pos = view.c0 * rel.x + view.c1 * rel.y + view.c2 * rel.z + view.c3;
    bool thinned = fp.skip > 0.0 && instance_hash(iid) < fp.skip;
    if (thinned || t_in <= 0.0 || t_out >= 1.0 || far_fade <= 0.0) o.pos = float4(2.0, 2.0, 2.0, 1.0); // outside the clip volume
    o.normal = rn;
    o.world = rel;
    o.uv = v.uv;
    o.obj = p;
    o.nobj = v.n;
    o.ao = v.ao * shade;
    o.slot = v.slot;
    o.flags = v.flags;
    o.inst = float4(rnd, t_in, t_out, far_fade);
    return o;
}

[shader("vertex")]
FsIn vs_foliage(uint vid: SV_VulkanVertexID, uint iid: SV_VulkanInstanceID) {
    float3 prev;
    return foliage_vertex(vid, iid, prev);
}

// A model's material slot (terrain_render.c MeshSlotGpu): the type's slot
// buffer (FoliageTypeGpu.mesh_slots at 48) holds 16 of 64 bytes.
static const uint SLOT_PBR = 1;
struct MeshSlot {
    float4 color;
    uint4 tex;          // base colour, normal map, metal-roughness, emission
    float roughness, metallic, normal_scale;
    uint flags;
    float3 emissive;
};

MeshSlot load_mesh_slot(uint slot) {
    MeshSlot o;
    uint sb = buf(fp.materials).Load(M_TYPES + fp.type * M_TYPE_SIZE + 48);
    if (sb == NONE) {
        o.color = float4(1, 1, 1, 0);
        o.tex = uint4(NONE, NONE, NONE, NONE);
        o.roughness = 0.7;
        o.metallic = 0.0;
        o.normal_scale = 1.0;
        o.flags = 0;
        o.emissive = float3(0, 0, 0);
        return o;
    }
    RWByteAddressBuffer b = buf(sb);
    uint at = min(slot - SLOT_MESH, 15u) * 64;
    o.color = asfloat(b.Load4(at));
    o.tex = b.Load4(at + 16);
    float4 p = asfloat(b.Load4(at + 32));
    o.roughness = p.x;
    o.metallic = p.y;
    o.normal_scale = p.z;
    o.flags = asuint(p.w);
    o.emissive = asfloat(b.Load4(at + 48).xyz);
    return o;
}

// The surface of a foliage fragment: colour (tint x texture multiplier,
// painterly touches per slot, the instance's hue and value jitter, baked
// occlusion) and alpha.
float4 foliage_albedo(FsIn i, float3 n) {
    RWByteAddressBuffer m = buf(fp.materials);
    FType ty = load_ftype(fp.type);
    SamplerState ws = smp(m.Load(M_SLOT_TEX + 15 * 4));
    float rnd = i.inst.x;
    if (i.slot >= SLOT_MESH) { // a mesh's material: base colour factor x texture
        MeshSlot ms = load_mesh_slot(i.slot);
        float4 c = ms.tex.x != NONE ? material_sample(fp.textures, ms.tex.x, ws, i.uv, float4(1, 1, 1, 1)) : float4(1, 1, 1, 1);
        float jit = 0.92 + 0.16 * rnd;
        return float4(c.rgb * ms.color.rgb * jit * i.ao, c.a);
    }
    uint ti = m.Load(M_SLOT_TEX + i.slot * 4);
    bool mass = i.slot == SLOT_CANOPY || i.slot == SLOT_NEEDLE_FILL;
    if (mass && (i.flags & VERTEX_TRIPLANAR) == 0) ti = NONE; // bushes' blobs: untextured
    float4 c = float4(0.5, 0.5, 0.5, 1.0);
    if (ti != NONE) {
        if ((i.flags & VERTEX_TRIPLANAR) != 0) {
            float3 bw = pow(abs(i.nobj), float3(4, 4, 4));
            bw /= bw.x + bw.y + bw.z;
            float3 q = i.obj * (mass ? 6.0 : 1.3) + rnd * 7.0; // tree masses: leaves or needles painted round them
            Texture2D tt = tex(ti);
            c = tt.Sample(ws, q.zy) * bw.x + tt.Sample(ws, q.xz) * bw.y + tt.Sample(ws, q.xy) * bw.z;
        } else {
            c = tex(ti).Sample(ws, i.uv);
        }
    }
    float3 tint = i.slot == SLOT_STEM || i.slot == SLOT_BARK || i.slot == SLOT_PALE_BARK ? ty.stem : i.slot == SLOT_CENTRE ? float3(0.95, 0.6, 0.12) : ty.color;
    float3 a = tint * c.rgb * 2.0;
    if (i.slot == SLOT_BLADE || i.slot == SLOT_STEM) // darker, cooler at the root, light and warm at the tip
        a *= lerp(float3(0.62, 0.72, 0.62), float3(1.0, 1.12, 0.92), saturate(i.uv.y));
    if (i.slot == SLOT_CANOPY || i.slot == SLOT_NEEDLE_FILL) // the mass under the cards: darker, softly mottled
        a *= 0.72 * (0.86 + 0.28 * value_noise(i.obj.xz * 9.0 + i.obj.y * 6.0 + rnd * 31.0));
    if (i.slot == SLOT_LEAF_CARD || i.slot == SLOT_NEEDLE_CARD) a *= 1.05;
    if (i.slot == SLOT_STONE) { // moss on the tops, in soft patches
        float patch = value_noise(i.obj.xz * 5.0 + rnd * 13.0) * 0.5 + value_noise(i.obj.xz * 13.0) * 0.25;
        float moss = smoothstep(0.5, 0.8, i.nobj.y + patch * 0.5 - 0.2) * 0.85;
        a = lerp(a, ty.stem * (0.8 + 0.4 * c.g), moss);
    }
    // per-instance jitter: value, and hue between yellower and bluer
    float j2 = frac(rnd * 7.31);
    a *= 0.88 + 0.24 * rnd;
    a.r *= 1.0 + (j2 - 0.5) * 0.16;
    a.b *= 1.0 - (j2 - 0.5) * 0.16;
    return float4(a * i.ao, c.a);
}

// Level cross-fade, far fade and card cut-out (dithered under temporal AA).
// Leaf sprays seen edge-on thin out (their cut-off rises as the
// card's own plane turns from the eye), so no card reads as a sliver or
// a stick against the sky; the plane comes from the position's
// derivatives (the shading normal is the crown's, bent).
bool foliage_cut(FsIn i, float alpha) {
    float3 plane = cross(ddx(i.world), ddy(i.world)); // in uniform control flow
    bool taa = foliage_taa();
    uint frame = taa ? fp.frame : 0u;
    uint2 px = uint2(i.pos.xy);
    float n = dither_noise(px, frame);
    if (n >= i.inst.y || n < i.inst.z) return true;
    if (i.inst.w < 1.0 && dither_noise(px.yx + uint2(17, 5), frame) >= i.inst.w) return true;
    if ((i.flags & VERTEX_CARD) != 0 || i.slot >= SLOT_MESH) {
        float cut = 0.5;
        if (i.slot == SLOT_LEAF_CARD) {
            float pl = length(plane), dl = length(i.world);
            float facing = pl > 1e-12 && dl > 1e-6 ? abs(dot(plane, i.world)) / (pl * dl) : 1.0;
            cut += (1.0 - smoothstep(0.1, 0.4, facing)) * 0.42;
        }
        if (taa) cut += (dither_noise(px + uint2(3, 11), frame) - 0.5) * 0.45;
        if (alpha < cut) return true;
    }
    return false;
}

// Alpha alone (depth, shadows, velocity): only cards and meshes sample.
float foliage_alpha(FsIn i) {
    if ((i.flags & VERTEX_CARD) == 0 && i.slot < SLOT_MESH) return 1.0;
    return foliage_albedo(i, i.normal).a;
}

float foliage_roughness(uint slot) { return slot == SLOT_STONE || slot == SLOT_BARK || slot == SLOT_PALE_BARK ? 0.85 : 0.7; }
float foliage_wrap(FsIn i) { return (i.flags & VERTEX_CARD) != 0 ? 0.45 : i.slot == SLOT_STONE || i.slot == SLOT_BARK || i.slot == SLOT_PALE_BARK ? 0.1 : 0.3; }

[shader("fragment")]
float4 fs_foliage(FsIn i) : SV_Target {
    float3 n = normalize(i.normal);
    float4 a = foliage_albedo(i, n);
    if (foliage_cut(i, a.a)) discard;
    return float4(lit_wrap(load_tview(fp.view), a.rgb, n, foliage_wrap(i)), 1.0);
}

// Sunlight through leaves and needles seen against the sun: a soft,
// warm-green glow strongest at the crown's rim (where the normals turn
// from the eye), shadowed like the sun (a crown's own leaves block it
// inside); only the sprays glow, the masses under them stay dark.
float3 foliage_transmit(FsIn i, float3 albedo, float3 n) {
    if (i.slot != SLOT_LEAF_CARD && i.slot != SLOT_NEEDLE_CARD) return float3(0, 0, 0); // the sprays at a crown's edge
    ViewData v = load_view(fp.light_view);
    float3 l = v.sun_dir.xyz;
    float3 e = normalize(asfloat(buf(fp.light_view).Load4(VIEW_EYE).xyz) - i.world);
    float back = pow(saturate(dot(-e, l)), 3.0);
    if (back <= 1e-3) return float3(0, 0, 0);
    float rim = 0.3 + 0.7 * saturate(1.0 - abs(dot(n, e)));
    float view_depth = -mat_point(load_mat(fp.light_view, VIEW_VIEW), i.world).z;
    float sh = sun_shadow(fp.light_view, i.world, n, view_depth);
    return albedo * float3(1.05, 1.15, 0.6) * v.sun_color.rgb * (back * rim * (0.2 + 0.8 * sh) * 0.6);
}

[shader("fragment")]
float4 fs_foliage_lit(FsIn i) : SV_Target {
    float3 n = normalize(i.normal);
    // a cotangent frame for models' normal maps (derivatives in uniform control flow)
    float3 dp1 = ddx(i.world), dp2 = ddy(i.world);
    float2 duv1 = ddx(i.uv), duv2 = ddy(i.uv);
    float4 a = foliage_albedo(i, n);
    if (foliage_cut(i, a.a)) discard;
    if (i.slot >= SLOT_MESH) { // a model's slot: its roughness, metalness, normal map and emission
        MeshSlot ms = load_mesh_slot(i.slot);
        if ((ms.flags & SLOT_PBR) != 0) {
            SamplerState ws = smp(buf(fp.materials).Load(M_SLOT_TEX + 15 * 4));
            float rough = ms.roughness, metal = ms.metallic;
            if (ms.tex.z != NONE) {
                float4 mr = material_sample(fp.textures, ms.tex.z, ws, i.uv, float4(1, 1, 1, 1));
                rough *= mr.g;
                metal *= mr.b;
            }
            if (ms.tex.y != NONE) {
                float3 tn = material_sample(fp.textures, ms.tex.y, ws, i.uv, float4(0.5, 0.5, 1, 1)).xyz * 2.0 - 1.0;
                tn.xy *= ms.normal_scale;
                float3 dp2perp = cross(dp2, n), dp1perp = cross(n, dp1);
                float3 tg = dp2perp * duv1.x + dp1perp * duv2.x, bt = dp2perp * duv1.y + dp1perp * duv2.y;
                float inv = rsqrt(max(max(dot(tg, tg), dot(bt, bt)), 1e-20));
                n = normalize(tg * inv * tn.x + bt * inv * tn.y + n * tn.z);
            }
            float3 e = ms.emissive;
            if (ms.tex.w != NONE) e *= material_sample(fp.textures, ms.tex.w, ws, i.uv, float4(1, 1, 1, 1)).rgb;
            float3 c = lit_full_metal(fp.light_view, a.rgb, metal, n, i.world, i.pos.xy, clamp(rough, 0.04, 1.0), 0.1, 1.0);
            return float4(c + e, 1.0);
        }
    }
    float3 c = lit_full(fp.light_view, a.rgb, n, i.world, i.pos.xy, foliage_roughness(i.slot), foliage_wrap(i), 0.3);
    return float4(c + foliage_transmit(i, a.rgb, n), 1.0);
}

[shader("fragment")]
void fs_foliage_depth(FsIn i) {
    if (foliage_cut(i, foliage_alpha(i))) discard;
}

// Motion vectors of swaying foliage: the instance as this frame's wind and
// last frame's place it, through the renderer's unjittered and previous
// view-projections (fp.light_view), where it is the visible surface
// (fp.depth), cut like the depth pass.
struct FVelOut {
    FsIn f;
    float4 cur;
    float4 prev;
};

[shader("vertex")]
FVelOut vs_foliage_velocity(uint vid: SV_VulkanVertexID, uint iid: SV_VulkanInstanceID) {
    float3 prev;
    FVelOut o;
    o.f = foliage_vertex(vid, iid, prev);
    o.cur = mat_point(load_mat(fp.light_view, VIEW_UNJIT_VP), o.f.world);
    o.prev = mat_point(load_mat(fp.light_view, VIEW_PREV_VP), prev);
    return o;
}

[shader("fragment")]
float2 fs_foliage_velocity(FVelOut i) : SV_Target {
    float scene = tex(fp.depth).Load(int3(int2(i.f.pos.xy), 0)).r;
    if (i.f.pos.z > scene + 2.0 * fwidth(i.f.pos.z) + 1e-6) discard; // behind the visible surface
    if (foliage_cut(i.f, foliage_alpha(i.f))) discard;
    float2 cur = i.cur.xy / max(i.cur.w, 1e-6), prev = i.prev.xy / max(i.prev.w, 1e-6);
    return prev - cur;
}
