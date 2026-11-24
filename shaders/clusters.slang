// Froxel light lists for clustered forward shading: the view frustum is
// split into screen tiles x exponential depth slices; one thread per
// cluster tests every light's bounding sphere against the cluster's
// view-space box and writes up to CLUSTER_MAX_LIGHTS light indices.
import bindless;
import render_common;
import lighting;

struct ClusterPush {
    uint view;
};
[[vk::push_constant]] ConstantBuffer<ClusterPush> pc;

// View-space point on the ray through an NDC position, at depth d (> 0).
float3 ray_at(float4x4 inv_proj, float2 ndc, float d) {
    float4 p = mat_point(inv_proj, float3(ndc, 0.5));
    float3 dir = p.xyz / p.w;
    return dir * (d / max(-dir.z, 1e-6));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_clusters(uint3 id: SV_DispatchThreadID) {
    RWByteAddressBuffer vb = buf(pc.view);
    uint4 dims = vb.Load4(VIEW_CLUSTER_DIMS);
    uint total = dims.x * dims.y * dims.z;
    uint c = id.x;
    if (c >= total) return;
    uint tx = c % dims.x, ty = (c / dims.x) % dims.y, slice = c / (dims.x * dims.y);
    float4 cz = asfloat(vb.Load4(VIEW_CLUSTER_Z));
    float4 screen = asfloat(vb.Load4(VIEW_SCREEN));
    uint4 lb = vb.Load4(VIEW_LIGHTS);
    float d0 = exp((float(slice) + cz.w) / cz.z), d1 = exp((float(slice + 1) + cz.w) / cz.z);
    if (slice == 0) d0 = 0.0;
    if (slice + 1 == dims.z) d1 = max(d1, cz.y);
    float2 p0 = float2(float(tx * dims.w), float(ty * dims.w)) * screen.zw * 2.0 - 1.0;
    float2 p1 = min(float2(float((tx + 1) * dims.w), float((ty + 1) * dims.w)) * screen.zw * 2.0 - 1.0, float2(1, 1));
    float4x4 inv_proj = load_mat(pc.view, VIEW_INV_PROJ);
    float3 lo = float3(1e30, 1e30, 1e30), hi = float3(-1e30, -1e30, -1e30);
    for (uint k = 0; k < 4; k++) {
        float2 ndc = float2((k & 1) != 0 ? p1.x : p0.x, (k & 2) != 0 ? p1.y : p0.y);
        float3 a = ray_at(inv_proj, ndc, max(d0, 1e-3)), b = ray_at(inv_proj, ndc, d1);
        if (d0 == 0.0) a = float3(0, 0, 0);
        lo = min(lo, min(a, b));
        hi = max(hi, max(a, b));
    }
    float4x4 vm = load_mat(pc.view, VIEW_VIEW);
    uint n = 0;
    RWByteAddressBuffer idx = buf(lb.w);
    for (uint i = 0; i < lb.y && n < CLUSTER_MAX_LIGHTS; i++) {
        Light l = load_light(lb.x, i);
        float3 center = mat_point(vm, l.pos).xyz;
        float3 q = clamp(center, lo, hi) - center;
        if (dot(q, q) > l.range * l.range) continue;
        idx.Store((c * CLUSTER_MAX_LIGHTS + n) * 4, i);
        n++;
    }
    buf(lb.z).Store(c * 4, n);
}
