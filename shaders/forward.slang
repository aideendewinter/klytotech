// Mesh passes: vertex pulling from the zone's storage buffers, one shared
// vertex shader for the depth pre-pass, shadow maps and the lit passes
// (identical positions, so lit passes test depth with LESS_EQUAL and don't
// write it). Vertex colours (glTF COLOR_0) multiply the base colour.
// fs_main is the BASIC path (Lambert); fs_depth only discards
// (alpha mask, cross-fade dither) for depth and shadow passes. The FULL
// path's lit shader is in pbr.slang.
import bindless;
import render_common;
import lighting;

[[vk::push_constant]] ConstantBuffer<DrawPush> pc;

static const uint MAT_HAIR = 32; // KLY_RENDER_MATERIAL_HAIR
static const uint MAT_CARD_FADE = 64;

// KLY_RENDER_MATERIAL_CARD_FADE (render.h): what a card's cut-off rises by
// as its own plane (the position's derivatives, taken before any discard)
// turns from the eye (camera-relative `world`), so a card seen edge on
// thins out rather than reading as a plank; 0 for other materials. The same
// in forward.slang and pbr.slang (kept out of render_common, the
// shader-graph contract).
float card_fade_cut(uint flags, float3 world) {
    float3 plane = cross(ddx(world), ddy(world)); // in uniform control flow
    if ((flags & MAT_CARD_FADE) == 0) return 0.0;
    float pl = length(plane), dl = length(world);
    float facing = pl > 1e-14 && dl > 1e-6 ? abs(dot(plane, world)) / (pl * dl) : 1.0;
    return (1.0 - smoothstep(0.12, 0.45, facing)) * 0.45;
}

[shader("vertex")]
MeshVsOut vs_main(uint vid: SV_VulkanVertexID, uint iid: SV_VulkanInstanceID) {
    Vertex v = morph_vertex(load_vertex(pc.vertices, vid), pc.morph, pc.morph_t, vid);
    Instance inst = load_instance(pc.instances, iid);
    Placement pl = load_placement(pc.placements, pc.placement);
    ViewData view = load_view(pc.view);
    MeshVsOut o;
    o.world = place_point(pl, instance_point(inst, v.pos)) + pc.zone_offset;
    o.pos = view_project(view, o.world);
    o.clip = place_clip(pl, o.world);
    o.normal = place_normal(pl, instance_normal(inst, v.normal));
    o.tangent = normalize(place_dir(pl, instance_dir(inst, v.tangent)));
    // A mirroring instance flips the handedness of the tangent frame.
    float det = dot(inst.r0.xyz, cross(inst.r1.xyz, inst.r2.xyz));
    o.tangent_sign = det < 0.0 ? -v.tangent_sign : v.tangent_sign;
    o.uv = v.uv;
    o.color = load_vertex_attr(pc.attrs, vid, v.uv).color;
    return o;
}

[shader("fragment")]
float4 fs_main(MeshVsOut i, bool front: SV_IsFrontFace) : SV_Target {
    Material m = load_material(pc.materials, pc.material);
    float fade_cut = card_fade_cut(m.flags, i.world); // before any discard
    Painted painted = load_painted(pc.materials, pc.material);
    PaintedDerivatives pd = painted_derivatives(pc.view, i.world, i.normal, painted.width > 0.0); // (uniform control flow)
    if (dither_discard(pc, i.pos.xy)) discard;
    // hair's vertex colour is its shader's data (pbr.slang): only its
    // coverage and occlusion apply here
    bool hair = (m.flags & MAT_HAIR) != 0;
    float4 base = m.base_color * (hair ? float4(i.color.rrr, i.color.a) : i.color);
    if (m.base_tex != 0xffffffffu) base *= material_sample(pc.textures, m.base_tex, smp(pc.sampler), i.uv, float4(1, 1, 1, 1));
    if (alpha_rejected(m.flags, base.a, m.alpha_cutoff + fade_cut, pc.view, i.pos.xy, pc.frame)) discard;
    ViewData view = load_view(pc.view);
    float3 n = normalize(i.normal) * (front ? 1.0 : -1.0);
    float k = dot(n, view.sun_dir.xyz);
    if (!hair && (painted.tempera > 0.0 || painted.width > 0.0)) { // painted: the sun is the only light here
        float rough = 1.0;
        painted_apply(base.rgb, rough, painted, pd, k, pc.view, pc.depth, i.pos.xy, front);
    }
    float3 color = base.rgb * (view.ambient.rgb + view.sun_color.rgb * max(k, 0.0));
    return float4(color, base.a);
}

// Selection mask (kly_render_add_outline): R = covered, G = covered and
// in front of the scene depth (misc.w of the view: the depth texture).
[shader("fragment")]
float4 fs_mask(MeshVsOut i) : SV_Target {
    uint4 misc = buf(pc.view).Load4(VIEW_MISC);
    float scene = tex(misc.w).Load(int3(int2(i.pos.xy), 0)).r;
    // the scene may be jittered (TAA): allow a couple of pixels' depth slope
    float slack = 2.0 * fwidth(i.pos.z) + 1e-5;
    return float4(1.0, i.pos.z <= scene + slack ? 1.0 : 0.0, 0.0, 1.0);
}

// Depth-only passes of alpha-masked or cross-fading draws.
[shader("fragment")]
void fs_depth(MeshVsOut i) {
    Material m = load_material(pc.materials, pc.material);
    float fade_cut = card_fade_cut(m.flags, i.world); // before any discard
    if (dither_discard(pc, i.pos.xy)) discard;
    if ((m.flags & MAT_ALPHA_MASK) != 0) {
        float a = m.base_color.a * i.color.a;
        if (m.base_tex != 0xffffffffu) a *= material_sample(pc.textures, m.base_tex, smp(pc.sampler), i.uv, float4(1, 1, 1, 1)).a;
        if (alpha_rejected(m.flags, a, m.alpha_cutoff + fade_cut, pc.view, i.pos.xy, pc.frame)) discard;
    }
}

// ---- motion vectors -------------------------------------------------------------------
// Moving zones only (kly_renderer_zone_set_transforms, skinning): each
// pixel where the zone is the visible surface gets the screen motion of
// the point it shows, as previous minus current unjittered NDC. The
// position this frame is computed exactly like vs_main; the previous one
// from last frame's instance (prev_instances) and vertex position
// (prev_positions, written by skinning), through the previous
// view-projection (camera motion included). Hidden fragments are rejected
// against the view's depth.

struct VelocityOut {
    float4 pos : SV_Position;
    float4 cur;
    float4 prev;
    float2 uv;
    float alpha; // vertex colour alpha (alpha mask)
    float3 world; // camera-relative position (cards' edge-on fade)
    float clip : SV_ClipDistance;
};

[shader("vertex")]
VelocityOut vs_velocity(uint vid: SV_VulkanVertexID, uint iid: SV_VulkanInstanceID) {
    Vertex v = morph_vertex(load_vertex(pc.vertices, vid), pc.morph, pc.morph_t, vid);
    Instance inst = load_instance(pc.instances, iid);
    Placement pl = load_placement(pc.placements, pc.placement);
    ViewData view = load_view(pc.view);
    float3 world = place_point(pl, instance_point(inst, v.pos)) + pc.zone_offset;
    float3 pp = pc.prev_positions != 0xffffffffu ? asfloat(buf(pc.prev_positions).Load4(vid * 16).xyz) : v.pos;
    Instance pi = pc.prev_instances != 0xffffffffu ? load_instance(pc.prev_instances, iid) : inst;
    float3 prev_world = place_point(load_prev_placement(pc.placements, pc.placement), instance_point(pi, pp)) + pc.zone_offset;
    VelocityOut o;
    o.pos = view_project(view, world);
    o.clip = place_clip(pl, world);
    o.cur = mat_point(load_mat(pc.view, VIEW_UNJIT_VP), world);
    o.prev = mat_point(load_mat(pc.view, VIEW_PREV_VP), prev_world);
    o.uv = v.uv;
    o.alpha = load_vertex_attr(pc.attrs, vid, v.uv).color.a;
    o.world = world;
    return o;
}

[shader("fragment")]
float2 fs_velocity(VelocityOut i) : SV_Target {
    Material m = load_material(pc.materials, pc.material);
    float fade_cut = card_fade_cut(m.flags, i.world); // before any discard
    float scene = tex(pc.depth).Load(int3(int2(i.pos.xy), 0)).r;
    if (i.pos.z > scene + 2.0 * fwidth(i.pos.z) + 1e-6) discard; // behind the visible surface
    if ((m.flags & MAT_ALPHA_MASK) != 0) {
        float a = m.base_color.a * i.alpha;
        if (m.base_tex != 0xffffffffu) a *= material_sample(pc.textures, m.base_tex, smp(pc.sampler), i.uv, float4(1, 1, 1, 1)).a;
        if (alpha_rejected(m.flags, a, m.alpha_cutoff + fade_cut, pc.view, i.pos.xy, pc.frame)) discard;
    }
    float2 cur = i.cur.xy / max(i.cur.w, 1e-6), prev = i.prev.xy / max(i.prev.w, 1e-6);
    return prev - cur;
}
