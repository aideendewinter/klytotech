// Terrain: chunk grids pulled from the tile's vertex buffer (position and
// octahedral normal, 16 bytes), splat layers blended from RGBA8 weight
// textures with procedural detail, and holes discarded per full-resolution
// triangle (a triangle exists only if none of its three samples is a hole,
// like the physics heightfield). Foliage: instanced low meshes.
// Layouts match engine/terrain/terrain_render.c.
import bindless;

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
    uint pad0, pad1, pad2;
    float3 offset;      // tile origin relative to the camera
    float pad3;
    float2 tile_size;   // metres
    float2 noise_origin; // tile origin, wrapped, for stable detail noise
};
[[vk::push_constant]] ConstantBuffer<TerrainPush> pc;

// TerrainViewData: view-projection columns, sun direction, sun colour, ambient.
struct View {
    float4 c0, c1, c2, c3;
    float4 sun_dir, sun_color, ambient;
};

View load_view(uint b) {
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

float3 oct_decode(uint p) {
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
};

[shader("vertex")]
VsOut vs_terrain(uint vid: SV_VulkanVertexID) {
    uint4 a = buf(pc.vertices).Load4(vid * 16);
    float3 p = asfloat(a.xyz);
    View v = load_view(pc.view);
    float3 rel = p + pc.offset;
    VsOut o;
    o.pos = v.c0 * rel.x + v.c1 * rel.y + v.c2 * rel.z + v.c3;
    o.normal = oct_decode(a.w);
    o.local = p.xz;
    return o;
}

// TerrainMaterials: 8 layer colours (float4), 8 detail strengths (float),
// then 16 foliage colours (float4) and 16 foliage sizes (float).
[shader("fragment")]
float4 fs_terrain(VsOut i) : SV_Target {
    float q = float(pc.res - 1);
    float2 s = i.local / pc.tile_size * q;
    int2 c = clamp(int2(floor(s)), int2(0, 0), int2(pc.res - 2, pc.res - 2));
    float2 f = s - float2(c);
    Texture2D ht = tex(pc.holes);
    float h00 = ht.Load(int3(c, 0)).r;
    float h11 = ht.Load(int3(c + int2(1, 1), 0)).r;
    float hc = f.y > f.x ? ht.Load(int3(c + int2(0, 1), 0)).r : ht.Load(int3(c + int2(1, 0), 0)).r;
    if (h00 + h11 + hc > 0.5) discard;

    float2 uv = (s + 0.5) / float(pc.res);
    float4 w0 = tex(pc.splat0).SampleLevel(smp(pc.sampler), uv, 0);
    float4 w1 = pc.splat1 != 0xffffffffu ? tex(pc.splat1).SampleLevel(smp(pc.sampler), uv, 0) : float4(0, 0, 0, 0);
    float w[8] = { w0.x, w0.y, w0.z, w0.w, w1.x, w1.y, w1.z, w1.w };
    RWByteAddressBuffer m = buf(pc.materials);
    float2 wp = i.local + pc.noise_origin;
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
    albedo /= max(total, 1e-4);
    return float4(lit(load_view(pc.view), albedo, i.normal), 1.0);
}

// ---- foliage ----

struct FoliagePush {
    uint view;
    uint vertices;      // shape mesh (KlyTerrainVertex[])
    uint instances;     // FoliageGpuInstance[]: pos.xyz, yaw, scale, pad*3 (32 bytes)
    uint materials;
    uint type;
    uint pad0, pad1, pad2;
    float3 offset;      // zone origin relative to the camera
    float pad3;
};
[[vk::push_constant]] ConstantBuffer<FoliagePush> fp;

struct FsIn {
    float4 pos : SV_Position;
    float3 normal;
    float shade;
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
    View v = load_view(fp.view);
    FsIn o;
    o.pos = v.c0 * rel.x + v.c1 * rel.y + v.c2 * rel.z + v.c3;
    o.normal = rn;
    o.shade = 0.75 + 0.25 * p.y; // darker at the base
    return o;
}

[shader("fragment")]
float4 fs_foliage(FsIn i, bool front: SV_IsFrontFace) : SV_Target {
    RWByteAddressBuffer m = buf(fp.materials);
    float3 col = asfloat(m.Load3(160 + fp.type * 16));
    float3 n = normalize(i.normal) * (front ? 1.0 : -1.0);
    return float4(lit(load_view(fp.view), col * i.shade, n), 1.0);
}
