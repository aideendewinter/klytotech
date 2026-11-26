// GPU cluster culling: one thread per draw item (cluster x instance). Visible
// items append a DrawIndexedIndirect command to their draw group's range;
// counts[group] feeds vkCmdDrawIndexedIndirectCount. Mirrors
// kly_cull_item_cpu (engine/render/render_cull.c) operation for operation.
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
    uint commands;    // KlyDrawIndexedIndirect[item_count], grouped like the items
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

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_cull(uint3 id: SV_DispatchThreadID) {
    uint i = id.x;
    if (i >= pc.item_count) return;
    bool late_flags = pc.late != 0xffffffffu;
    if (pc.phase == 2 && buf(pc.late).Load((pc.item_base + i) * 4) == 0) return;
    uint2 item = buf(pc.items).Load2(i * 8);
    Cluster c = load_cluster(pc.clusters, item.x);
    Instance inst = load_instance(pc.instances, item.y);
    if ((inst.flags & INSTANCE_HIDDEN) != 0) return;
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
            float3 err = asfloat(lg.Load3(at + 16));
            uint levels = lg.Load(at + 28);
            float dist = length(place_point(pl, instance_point(inst, sphere.xyz)) + pc.zone_offset) - sphere.w * inst.max_scale;
            uint sel = 0;
            if (pc.lod_scale > 0.0 && dist > 0.0) {
                for (uint l = 1; l < levels; l++)
                    if (err[l - 1] * inst.max_scale * pc.lod_scale <= dist) sel = l;
            }
            if (sel != (lodw & 3u)) return;
        }
        if ((pc.flags & CULL_FRUSTUM) != 0) {
            for (uint p = 0; p < 6; p++) {
                if (dot(v.planes[p].xyz, center) + v.planes[p].w + radius < 0.0) return;
            }
        }
        // back faces of double-sided materials are seen: no cone test
        bool two_sided = (buf(pc.groups).Load(buf(pc.item_groups).Load(i * 4) * 24) & 1u) != 0;
        if ((pc.flags & CULL_CONE) != 0 && c.cone_cutoff < 1.0 && !two_sided) {
            float3 axis = normalize(place_dir(pl, instance_dir(inst, c.cone_axis)));
            if (dot(center, axis) >= c.cone_cutoff * length(center) + radius) return;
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
            return;
        }
    }
    uint group = buf(pc.item_groups).Load(i * 4);
    uint first_item = buf(pc.groups).Load(group * 24 + 8);
    uint slot;
    buf(pc.counts).InterlockedAdd((pc.group_base + group) * 4, 1, slot);
    uint at = (pc.item_base + first_item + slot) * 20;
    RWByteAddressBuffer cmds = buf(pc.commands);
    cmds.Store4(at, uint4(c.index_count, 1, c.first_index, 0));
    cmds.Store(at + 16, item.y);
}
