// GPU cluster culling: one thread per draw item (cluster x instance). Each
// item writes a DrawIndexedIndirect command into its own slot (instance
// count 1 when drawn, 0 when culled); cs_compact_count and cs_compact then
// pack each group's drawn commands to the front of its range of the packed
// buffer, in item order, chunk by chunk in parallel, and set
// counts[group], which feeds vkCmdDrawIndexedIndirectCount. An atomic
// append would order the commands by thread timing, and the draw order
// decides depth ties and blending: the same view must draw the same image.
// Mirrors kly_cull_item_cpu (engine/render/render_cull.c) operation for
// operation.
//
// Every zone of a view is culled into one command/count buffer (item_base,
// group_base). Two-phase occlusion: phase 1 tests HiZ against the previous
// frame's depth (hiz_view projects with last frame's matrix) and flags the
// items that failed only that test; phase 2 re-tests just those against
// this frame's depth after the first depth pass.
import bindless;
import render_common;

static const uint CULL_FRUSTUM = 1;
static const uint CULL_CONE = 2;
static const uint CULL_HIZ = 4;

struct CullPush {
    uint view;        // ViewData
    uint items;       // KlyDrawItem[]
    uint clusters;    // KlyGpuCluster[]
    uint instances;   // KlyGpuInstance[]
    uint item_groups; // uint[] group of each item
    uint groups;      // KlyDrawGroup[]
    uint commands;    // KlyDrawIndexedIndirect[item_count], grouped like the items: each item's slot
    uint counts;      // uint[group_count]
    uint item_count;
    uint flags;
    uint hiz;         // sampled texture: max-depth pyramid
    uint hiz_mips;
    float3 zone_offset;
    uint hiz_width;
    uint hiz_height;
    uint item_base;  // first command slot / late flag of this zone
    uint group_base; // first count of this zone
    uint late;       // uint per item: failed only HiZ in phase 1 (NONE = no flags)
    uint phase;      // 0 = single pass, 1 = phase 1, 2 = phase 2 (flagged items only)
    uint hiz_view;   // its first 64 bytes: the matrix the HiZ test projects with
    uint item_lods;  // uint per item: (lod group << 2) | level, 0xffffffff = no LOD (NONE = no LODs at all)
    uint lod_groups; // KlyGpuLodGroup[]: center, radius, error[3], levels
    float lod_scale; // level l is drawn while error[l] * scale * lod_scale <= distance; 0 = level 0 only
    uint placements; // RenderGpuPlacement[] (NONE = none)
    uint placement;  // this zone's (NONE = zone_offset only): a rigid transform before the offset
    uint packed;     // KlyDrawIndexedIndirect[item_count]: each group's drawn commands at its front (what draws read)
    uint chunks;     // uint per item: the drawn count of the chunk starting there (packing's scratch)
};
[[vk::push_constant]] ConstantBuffer<CullPush> pc;

bool hiz_visible(float4x4 vp, float3 bmin, float3 bmax) {
    float minx = 1, miny = 1, maxx = 0, maxy = 0, minz = 1;
    for (uint i = 0; i < 8; i++) {
        float3 c = float3((i & 1) != 0 ? bmax.x : bmin.x, (i & 2) != 0 ? bmax.y : bmin.y, (i & 4) != 0 ? bmax.z : bmin.z);
        float4 p = mat_point(vp, c);
        if (p.w <= 1e-4) return true;
        float x = p.x / p.w * 0.5 + 0.5, y = p.y / p.w * 0.5 + 0.5, z = p.z / p.w;
        minx = min(minx, x);
        miny = min(miny, y);
        maxx = max(maxx, x);
        maxy = max(maxy, y);
        minz = min(minz, z);
    }
    minx = max(minx, 0.0);
    miny = max(miny, 0.0);
    maxx = min(maxx, 1.0);
    maxy = min(maxy, 1.0);
    if (minx > maxx || miny > maxy) return false;
    int w = int(pc.hiz_width), h = int(pc.hiz_height);
    int x0 = clamp(int(floor(minx * float(w))), 0, w - 1);
    int x1 = clamp(int(floor(maxx * float(w))), 0, w - 1);
    int y0 = clamp(int(floor(miny * float(h))), 0, h - 1);
    int y1 = clamp(int(floor(maxy * float(h))), 0, h - 1);
    uint level = 0;
    while (level + 1 < pc.hiz_mips && (((x1 >> level) - (x0 >> level)) > 1 || ((y1 >> level) - (y0 >> level)) > 1)) level++;
    int lw = max(w >> level, 1), lh = max(h >> level, 1);
    float far = 0.0;
    // odd sizes fold their last row/column into the previous texel of the
    // next mip, so clamp both ends of the range
    for (int y = min(y0 >> level, lh - 1); y <= min(y1 >> level, lh - 1); y++) {
        for (int x = min(x0 >> level, lw - 1); x <= min(x1 >> level, lw - 1); x++)
            far = max(far, tex(pc.hiz).Load(int3(x, y, int(level))).r);
    }
    return minz <= far;
}

// Whether item i (zone-relative) is drawn in this pass; phase 1 also
// flags the items that failed only the HiZ test.
bool item_drawn(uint i, Cluster c, Instance inst) {
    bool late_flags = pc.late != 0xffffffffu;
    if (pc.phase == 2 && buf(pc.late).Load((pc.item_base + i) * 4) == 0) return false;
    if ((inst.flags & INSTANCE_HIDDEN) != 0) return false;
    Placement pl = load_placement(pc.placements, pc.placement);
    // (phase 2 only re-tests items phase 1 flagged, which passed the LOD test)
    ViewData v = load_view(pc.view);
    float3 center = place_point(pl, instance_point(inst, c.center)) + pc.zone_offset;
    float radius = c.radius * inst.max_scale;
    if (pc.phase != 2) {
        if (late_flags) buf(pc.late).Store((pc.item_base + i) * 4, 0);
        // mesh LODs: only the instance's selected level is drawn
        uint lodw = pc.item_lods != 0xffffffffu ? buf(pc.item_lods).Load(i * 4) : 0xffffffffu;
        if (lodw != 0xffffffffu) {
            RWByteAddressBuffer lg = buf(pc.lod_groups);
            uint at = (lodw >> 2) * 32;
            float4 sphere = asfloat(lg.Load4(at));
            uint4 el = lg.Load4(at + 16); // errors of levels 1..3, level count
            float3 err = asfloat(el.xyz);
            uint levels = el.w;
            float dist = length(place_point(pl, instance_point(inst, sphere.xyz)) + pc.zone_offset) - sphere.w * inst.max_scale;
            uint sel = 0;
            if (pc.lod_scale > 0.0 && dist > 0.0) {
                for (uint l = 1; l < levels; l++)
                    if (err[l - 1] * inst.max_scale * pc.lod_scale <= dist) sel = l;
            }
            if (sel != (lodw & 3u)) return false;
        }
        if ((pc.flags & CULL_FRUSTUM) != 0) {
            for (uint p = 0; p < 6; p++) {
                if (dot(v.planes[p].xyz, center) + v.planes[p].w + radius < 0.0) return false;
            }
        }
        // back faces of double-sided materials are seen: no cone test
        bool two_sided = (buf(pc.groups).Load(buf(pc.item_groups).Load(i * 4) * 24) & 1u) != 0;
        if ((pc.flags & CULL_CONE) != 0 && c.cone_cutoff < 1.0 && !two_sided) {
            float3 axis = normalize(place_dir(pl, instance_dir(inst, c.cone_axis)));
            if (dot(center, axis) >= c.cone_cutoff * length(center) + radius) return false;
        }
    }
    if ((pc.flags & CULL_HIZ) != 0) {
        float3 lo = float3(1e30), hi = float3(-1e30);
        for (uint k = 0; k < 8; k++) {
            float3 p = float3((k & 1) != 0 ? c.aabb_max.x : c.aabb_min.x, (k & 2) != 0 ? c.aabb_max.y : c.aabb_min.y,
                              (k & 4) != 0 ? c.aabb_max.z : c.aabb_min.z);
            p = place_point(pl, instance_point(inst, p)) + pc.zone_offset;
            lo = min(lo, p);
            hi = max(hi, p);
        }
        float4x4 hvp = load_mat(pc.hiz_view, 0);
        if (!hiz_visible(hvp, lo, hi)) {
            if (pc.phase == 1 && late_flags) buf(pc.late).Store((pc.item_base + i) * 4, 1);
            return false;
        }
    }
    return true;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_cull(uint3 id: SV_DispatchThreadID) {
    uint i = id.x;
    if (i >= pc.item_count) return;
    uint2 item = buf(pc.items).Load2(i * 8);
    Cluster c = load_cluster(pc.clusters, item.x);
    Instance inst = load_instance(pc.instances, item.y);
    bool drawn = item_drawn(i, c, inst);
    // the item's own slot (each group owns a contiguous range of items)
    uint at = (pc.item_base + i) * 20;
    RWByteAddressBuffer cmds = buf(pc.commands);
    cmds.Store4(at, uint4(c.index_count, drawn ? 1u : 0u, c.first_index, 0));
    cmds.Store(at + 16, item.y);
}

// Packing, in parallel over chunks of CULL_CHUNK items of every draw group
// (workgroup (chunk, group), a dispatch of (the zone's largest group in
// chunks) x (its groups); a chunk past its group's end returns at once):
// cs_compact_count stores each chunk's number of drawn commands at its
// first item in pc.chunks, then cs_compact places each chunk's drawn
// commands after those of the group's earlier chunks, in item order, from
// the slots cs_cull wrote (pc.commands) into pc.packed, and the group's last
// chunk sets counts[group]. The order and counts are exactly a sequential
// pass's; a group of thousands of clusters is packed by as many
// workgroups as it has chunks, not in steps by one.
static const uint CULL_CHUNK = 256;
groupshared uint g_scan[256];
groupshared uint g_sum[256];

struct GroupRange {
    uint first, count;
};

GroupRange group_range(uint group) {
    RWByteAddressBuffer groups = buf(pc.groups);
    GroupRange r;
    r.first = pc.item_base + groups.Load(group * 24 + 8);
    r.count = groups.Load(group * 24 + 12);
    return r;
}

// g_scan[t] becomes the inclusive prefix sum of g_scan[0..t] (Hillis-Steele)
void scan256(uint t) {
    for (uint off = 1; off < CULL_CHUNK; off <<= 1) {
        uint add = t >= off ? g_scan[t - off] : 0u;
        GroupMemoryBarrierWithGroupSync();
        g_scan[t] += add;
        GroupMemoryBarrierWithGroupSync();
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void cs_compact_count(uint3 gid: SV_GroupID, uint t: SV_GroupIndex) {
    GroupRange g = group_range(gid.y);
    uint base = gid.x * CULL_CHUNK;
    if (base >= g.count) return; // the whole workgroup: past its group's end
    uint k = base + t;
    uint drawn = 0;
    if (k < g.count) drawn = buf(pc.commands).Load((g.first + k) * 20 + 4) != 0 ? 1u : 0u;
    g_scan[t] = drawn;
    GroupMemoryBarrierWithGroupSync();
    scan256(t);
    if (t == 0) buf(pc.chunks).Store((g.first + base) * 4, g_scan[CULL_CHUNK - 1]);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void cs_compact(uint3 gid: SV_GroupID, uint t: SV_GroupIndex) {
    GroupRange g = group_range(gid.y);
    uint chunk = gid.x, base = chunk * CULL_CHUNK;
    if (base >= g.count) return;
    RWByteAddressBuffer slots = buf(pc.commands), chunks = buf(pc.chunks), packed = buf(pc.packed);
    // the drawn commands of the group's earlier chunks: each thread sums every 256th
    uint before = 0;
    for (uint e = t; e < chunk; e += CULL_CHUNK) before += chunks.Load((g.first + e * CULL_CHUNK) * 4);
    g_sum[t] = before;
    uint k = base + t;
    uint4 head = uint4(0, 0, 0, 0);
    uint tail = 0;
    if (k < g.count) {
        head = slots.Load4((g.first + k) * 20);
        tail = slots.Load((g.first + k) * 20 + 16);
    }
    bool drawn = k < g.count && head.y != 0;
    g_scan[t] = drawn ? 1u : 0u;
    GroupMemoryBarrierWithGroupSync();
    for (uint off = CULL_CHUNK / 2; off > 0; off >>= 1) { // integer sum: the same whatever the order
        if (t < off) g_sum[t] += g_sum[t + off];
        GroupMemoryBarrierWithGroupSync();
    }
    scan256(t);
    uint offset = g_sum[0];
    if (drawn) {
        uint slot = offset + g_scan[t] - 1u;
        packed.Store4((g.first + slot) * 20, head);
        packed.Store((g.first + slot) * 20 + 16, tail);
    }
    if (t == 0 && base + CULL_CHUNK >= g.count) buf(pc.counts).Store((pc.group_base + gid.y) * 4, offset + g_scan[CULL_CHUNK - 1]);
}
