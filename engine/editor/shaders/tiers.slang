// Viewport tier visuals over the lit scene image: pixels whose surface lies
// in a Full neighbour's core get a faint tint, pixels in an LOD zone are
// desaturated and dimmed, and the active zone stays as it is. The surface
// position comes from the scene depth (camera-relative space), so meshes,
// terrain and proxy boxes are all treated alike.
import bindless;

struct TierPush {
    float4 inv_col0;   // inverse view-projection, columns (camera-relative)
    float4 inv_col1;
    float4 inv_col2;
    float4 inv_col3;
    uint color;        // scene colour (bindless texture)
    uint depth;        // scene depth (bindless texture)
    uint zones;        // storage buffer of TierZone
    uint zone_count;
    float4 full_tint;  // rgb, strength
    float lod_desaturate;
    float lod_dim;
    float2 texel;      // 1 / image size
};
[[vk::push_constant]] ConstantBuffer<TierPush> pc;

// TierZone: float3 min; uint tier; float3 max; float pad  (32 bytes)
static const uint TIER_LOD = 1;
static const uint TIER_FULL = 2;

struct VsOut {
    float4 pos : SV_Position;
    float2 uv;
};

[shader("vertex")]
VsOut vs_tiers(uint vid: SV_VulkanVertexID) {
    float2 p = float2(float((vid << 1) & 2), float(vid & 2));
    VsOut o;
    o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0);
    o.uv = p;
    return o;
}

[shader("fragment")]
float4 fs_tiers(VsOut i) : SV_Target {
    int2 px = int2(i.pos.xy);
    float4 c = tex(pc.color).Load(int3(px, 0));
    float d = tex(pc.depth).Load(int3(px, 0)).r;
    if (d >= 1.0) return c;
    float2 ndc = (float2(px) + 0.5) * pc.texel * 2.0 - 1.0;
    float4 h = pc.inv_col0 * ndc.x + pc.inv_col1 * ndc.y + pc.inv_col2 * d + pc.inv_col3;
    float3 p = h.xyz / h.w;
    RWByteAddressBuffer zb = buf(pc.zones);
    uint tier = 0;
    for (uint z = 0; z < pc.zone_count; z++) {
        float3 mn = asfloat(zb.Load4(z * 32).xyz);
        uint t = zb.Load(z * 32 + 12);
        float3 mx = asfloat(zb.Load4(z * 32 + 16).xyz);
        if (all(p >= mn) && all(p <= mx)) {
            tier = t;
            break;
        }
    }
    if (tier == TIER_FULL) {
        c.rgb = lerp(c.rgb, pc.full_tint.rgb, pc.full_tint.a);
    } else if (tier == TIER_LOD) {
        float l = dot(c.rgb, float3(0.299, 0.587, 0.114));
        c.rgb = lerp(c.rgb, float3(l, l, l), pc.lod_desaturate) * pc.lod_dim;
    }
    return c;
}
