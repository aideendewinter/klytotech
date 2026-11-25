// Entry points of a shader-graph material: included at the end of the
// generated module (see kly_material.slang), after its SG_* constants,
// sg_vertex_offset and sg_surface. They mirror forward.slang and pbr.slang
// pass for pass, so a graph material draws wherever a built-in one does:
//
//   vs_main      depth pre-pass, shadows, lit passes (vertex offset applied)
//   fs_lit       FULL path lit pass (lighting.slang lit_color)
//   fs_basic     BASIC path (Lambert)
//   fs_depth     depth / shadow passes of alpha-clipped or cross-fading draws
//   fs_mask      selection mask (kly_render_add_outline)
//   vs_velocity  motion vectors of moving zones
//   fs_velocity  (the vertex offset moves both ends alike)

[[vk::push_constant]] ConstantBuffer<DrawPush> pc;

struct SgVsOut {
    float4 pos : SV_Position;
    float3 world;   // camera-relative position
    float3 normal;
    float3 tangent;
    float tangent_sign;
    float2 uv;
    float3 pos_os;
    float3 normal_os;
};

struct SgVelOut {
    float4 pos : SV_Position;
    float3 world;
    float3 normal;
    float3 tangent;
    float tangent_sign;
    float2 uv;
    float3 pos_os;
    float3 normal_os;
    float4 cur;
    float4 prev;
};

SgMaterial sg_draw_material() {
    Material mat = load_material(pc.materials, pc.material);
    SgMaterial m;
    m.view = pc.view;
    m.params = mat.params;
    m.samplers = mat.samplers;
    m.linear = pc.sampler;
    m.textures = pc.textures;
    m.time = asfloat(buf(pc.view).Load(VIEW_TIME));
    m.frame = pc.frame;
    return m;
}

float3 sg_camera_ws() { return asfloat(buf(pc.view).Load3(VIEW_CAMERA)); }

// Object-space vertex -> camera-relative world, with the graph's offset.
SgVsOut sg_vertex(uint vid, uint iid, Instance inst, out float3 off_os, out float3 off_ws) {
    off_os = float3(0, 0, 0);
    off_ws = float3(0, 0, 0);
    Vertex v = morph_vertex(load_vertex(pc.vertices, vid), pc.morph, pc.morph_t, vid);
    ViewData view = load_view(pc.view);
    float3 pos = v.pos;
    float3 world = instance_point(inst, v.pos) + pc.zone_offset;
    float3 normal = instance_normal(inst, v.normal);
    float3 tangent = normalize(instance_dir(inst, v.tangent));
    // A mirroring instance flips the handedness of the tangent frame.
    float det = dot(inst.r0.xyz, cross(inst.r1.xyz, inst.r2.xyz));
    float tsign = det < 0.0 ? -v.tangent_sign : v.tangent_sign;
    if (SG_VERTEX_OFFSET) {
        SgVertex sv;
        sv.m = sg_draw_material();
        sv.pos_os = v.pos;
        sv.normal_os = v.normal;
        sv.tangent_os = v.tangent;
        sv.tangent_sign = tsign;
        sv.uv = v.uv;
        sv.pos_cs = world;
        sv.camera_ws = sg_camera_ws();
        sv.pos_ws = world + sv.camera_ws;
        sv.view_dir = normalize(asfloat(buf(pc.view).Load3(VIEW_EYE)) - world);
        sv.normal_ws = normal;
        sv.tangent_ws = tangent;
        sv.bitangent_ws = cross(normal, tangent) * tsign;
        float3 off = sg_vertex_offset(sv);
        if (SG_OFFSET_WORLD) {
            world += off;
            off_ws = off;
        } else {
            world += instance_dir(inst, off);
            pos += off;
            off_os = off;
        }
    }
    SgVsOut o;
    o.pos = view_project(view, world);
    o.world = world;
    o.normal = normal;
    o.tangent = tangent;
    o.tangent_sign = tsign;
    o.uv = v.uv;
    o.pos_os = pos;
    o.normal_os = v.normal;
    return o;
}

SgPixel sg_pixel(SgVsOut i, bool front, SgMaterial m) {
    SgPixel p;
    p.m = m;
    float side = front ? 1.0 : -1.0;
    p.pos_os = i.pos_os;
    p.normal_os = i.normal_os;
    p.uv = i.uv;
    p.pos_cs = i.world;
    p.camera_ws = sg_camera_ws();
    p.pos_ws = i.world + p.camera_ws;
    float3 ng = normalize(i.normal) * side;
    p.normal_ws = ng;
    float3 t = i.tangent - ng * dot(ng, i.tangent);
    float tl = length(t);
    t = tl > 1e-5 ? t / tl : (abs(ng.y) < 0.99 ? normalize(cross(float3(0, 1, 0), ng)) : float3(1, 0, 0));
    p.tangent_ws = t;
    p.bitangent_ws = cross(ng, t) * i.tangent_sign * side;
    float3 eye = asfloat(buf(pc.view).Load3(VIEW_EYE));
    p.view_dir = normalize(eye - i.world);
    p.frag = i.pos;
    float4 screen = asfloat(buf(pc.view).Load4(VIEW_SCREEN));
    p.screen = i.pos.xy * screen.zw;
    p.front = front;
    return p;
}

[shader("vertex")]
SgVsOut vs_main(uint vid: SV_VulkanVertexID, uint iid: SV_VulkanInstanceID) {
    float3 off_os, off_ws;
    return sg_vertex(vid, iid, load_instance(pc.instances, iid), off_os, off_ws);
}

// The surface's shading normal in camera-relative world space.
float3 sg_shading_normal(SgPixel p, SgSurface s) {
    if (SG_NORMAL_WORLD) return normalize(s.normal);
    float3 v = s.normal;
    float3 n = p.tangent_ws * v.x + p.bitangent_ws * v.y + p.normal_ws * v.z;
    float l = length(n);
    return l > 1e-6 ? n / l : p.normal_ws;
}

[shader("fragment")]
float4 fs_lit(SgVsOut i, bool front: SV_IsFrontFace) : SV_Target {
    if (dither_discard(pc, i.pos.xy)) discard;
    SgMaterial m = sg_draw_material();
    SgPixel p = sg_pixel(i, front, m);
    SgSurface s = sg_surface(p);
    if (SG_ALPHA_CLIP && s.alpha < s.alpha_cutoff) discard;
    Material mat = load_material(pc.materials, pc.material);
    LitSurface ls = lit_surface_default();
    ls.base = s.base_color;
    ls.emissive = s.emissive;
    ls.blend = (mat.flags & MAT_ALPHA_BLEND) != 0;
    ls.unlit = SG_MODEL == SG_MODEL_UNLIT;
    ls.metallic = s.metallic;
    ls.roughness = s.roughness;
    ls.occlusion = s.occlusion;
    ls.ng = p.normal_ws;
    ls.n = sg_shading_normal(p, s);
    if (SG_MODEL == SG_MODEL_TOON) {
        ls.wrap = saturate(s.wrap);
        ls.toon = s.toon >= 2.0 ? s.toon : 0.0;
        ls.ramp = s.ramp;
        ls.ramp_sampler = sg_sampler_index(m, s.ramp_sampler);
    }
    return float4(lit_color(pc.view, ls, i.world, i.pos.xy), s.alpha);
}

[shader("fragment")]
float4 fs_basic(SgVsOut i, bool front: SV_IsFrontFace) : SV_Target {
    if (dither_discard(pc, i.pos.xy)) discard;
    SgMaterial m = sg_draw_material();
    SgPixel p = sg_pixel(i, front, m);
    SgSurface s = sg_surface(p);
    if (SG_ALPHA_CLIP && s.alpha < s.alpha_cutoff) discard;
    if (SG_MODEL == SG_MODEL_UNLIT) return float4(s.base_color + s.emissive, s.alpha);
    ViewData view = load_view(pc.view);
    float3 n = sg_shading_normal(p, s);
    float ndl = max(dot(n, view.sun_dir.xyz), 0.0);
    return float4(s.base_color * (view.ambient.rgb + view.sun_color.rgb * ndl) + s.emissive, s.alpha);
}

[shader("fragment")]
void fs_depth(SgVsOut i, bool front: SV_IsFrontFace) {
    if (dither_discard(pc, i.pos.xy)) discard;
    if (SG_ALPHA_CLIP) {
        SgMaterial m = sg_draw_material();
        SgSurface s = sg_surface(sg_pixel(i, front, m));
        if (s.alpha < s.alpha_cutoff) discard;
    }
}

[shader("fragment")]
float4 fs_mask(SgVsOut i) : SV_Target {
    uint4 misc = buf(pc.view).Load4(VIEW_MISC);
    float scene = tex(misc.w).Load(int3(int2(i.pos.xy), 0)).r;
    float slack = 2.0 * fwidth(i.pos.z) + 1e-5;
    return float4(1.0, i.pos.z <= scene + slack ? 1.0 : 0.0, 0.0, 1.0);
}

[shader("vertex")]
SgVelOut vs_velocity(uint vid: SV_VulkanVertexID, uint iid: SV_VulkanInstanceID) {
    Instance inst = load_instance(pc.instances, iid);
    float3 off_os, off_ws;
    SgVsOut c = sg_vertex(vid, iid, inst, off_os, off_ws);
    // last frame: the same offset on last frame's instance and vertex
    float3 pp = pc.prev_positions != 0xffffffffu ? asfloat(buf(pc.prev_positions).Load3(vid * 16))
                                                 : morph_vertex(load_vertex(pc.vertices, vid), pc.morph, pc.morph_t, vid).pos;
    Instance pi = pc.prev_instances != 0xffffffffu ? load_instance(pc.prev_instances, iid) : inst;
    float3 prev_world = instance_point(pi, pp + off_os) + pc.zone_offset + off_ws;
    SgVelOut o;
    o.pos = c.pos;
    o.world = c.world;
    o.normal = c.normal;
    o.tangent = c.tangent;
    o.tangent_sign = c.tangent_sign;
    o.uv = c.uv;
    o.pos_os = c.pos_os;
    o.normal_os = c.normal_os;
    o.cur = mat_point(load_mat(pc.view, VIEW_UNJIT_VP), c.world);
    o.prev = mat_point(load_mat(pc.view, VIEW_PREV_VP), prev_world);
    return o;
}

[shader("fragment")]
float2 fs_velocity(SgVelOut i, bool front: SV_IsFrontFace) : SV_Target {
    float scene = tex(pc.depth).Load(int3(int2(i.pos.xy), 0)).r;
    if (i.pos.z > scene + 2.0 * fwidth(i.pos.z) + 1e-6) discard; // behind the visible surface
    if (SG_ALPHA_CLIP) {
        SgVsOut v;
        v.pos = i.pos;
        v.world = i.world;
        v.normal = i.normal;
        v.tangent = i.tangent;
        v.tangent_sign = i.tangent_sign;
        v.uv = i.uv;
        v.pos_os = i.pos_os;
        v.normal_os = i.normal_os;
        SgSurface s = sg_surface(sg_pixel(v, front, sg_draw_material()));
        if (s.alpha < s.alpha_cutoff) discard;
    }
    float2 cur = i.cur.xy / max(i.cur.w, 1e-6), prev = i.prev.xy / max(i.prev.w, 1e-6);
    return prev - cur;
}
