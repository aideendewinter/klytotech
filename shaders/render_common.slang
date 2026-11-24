// GPU data layouts shared with include/kly/render.h. Everything is read from
// untyped storage buffers word by word, so layouts match the C structs
// exactly (no packing rules involved).
module render_common;

import bindless;

public struct Vertex {
    public float3 pos;
    public float3 normal;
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
    v.uv = asfloat(b.yz);
    return v;
}

// KlyGpuInstance: 96 bytes (model rows, normal matrix rows, entity, max_scale).
public struct Instance {
    public float4 r0, r1, r2;
    public float3 n0, n1, n2;
    public uint entity;
    public float max_scale;
};

public Instance load_instance(uint buffer, uint index) {
    uint base = index * 96;
    RWByteAddressBuffer b = buf(buffer);
    Instance i;
    i.r0 = asfloat(b.Load4(base));
    i.r1 = asfloat(b.Load4(base + 16));
    i.r2 = asfloat(b.Load4(base + 32));
    i.n0 = asfloat(b.Load3(base + 48));
    i.n1 = asfloat(b.Load3(base + 60));
    i.n2 = asfloat(b.Load3(base + 72));
    i.entity = b.Load(base + 84);
    i.max_scale = asfloat(b.Load(base + 88));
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
