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
//   vs_velocity  motion vectors of moving zones and of animated vertex
//   fs_velocity  offsets: the previous end evaluates the offset on last
//                frame's vertex and instance with last frame's inputs
//                (time, camera, eye, view: VIEW_PREV)

[[vk::push_constant]] ConstantBuffer<DrawPush> pc;

struct SgVsOut {
    float4 pos : SV_Position;
    float3 world;   // camera-relative position
    float3 normal;
    float3 tangent;
    float tangent_sign;
    float2 uv;
    float2 uv1;
    float4 color;
    float3 pos_os;
    float3 normal_os;
    float clip : SV_ClipDistance; // placement clip plane (portal ghosts)
};

struct SgVelOut {
    float4 pos : SV_Position;
    float3 world;
    float3 normal;
    float3 tangent;
    float tangent_sign;
    float2 uv;
    float2 uv1;
    float4 color;
    float3 pos_os;
    float3 normal_os;
    float4 cur;
    float4 prev;
    float clip : SV_ClipDistance;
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

float3 sg_camera_ws() { return asfloat(buf(pc.view).Load4(VIEW_CAMERA).xyz); }

// A vertex's frame inputs (time, the view, camera, eye) for a
// camera-relative position `world` (relative to this frame's camera):
// this frame's, or with `prev` the previous frame's (velocity passes): its
// view constants (VIEW_PREV: time, camera, eye and view of last frame), so
// time-, camera- and view-dependent offsets are evaluated as last frame
// drew them; without them (no history) last frame's time with this
// frame's camera.
void sg_vertex_frame(inout SgVertex sv, float3 world, bool prev) {
    sv.m.time = asfloat(buf(pc.view).Load(VIEW_TIME));
    sv.pos_cs = world;
    sv.camera_ws = sg_camera_ws();
    sv.pos_ws = world + sv.camera_ws;
    sv.view_dir = normalize(asfloat(buf(pc.view).Load4(VIEW_EYE).xyz) - world);
    if (!prev) return;
    uint pv = buf(pc.view).Load(VIEW_PREV);
    if (pv == 0u) {
        sv.m.time = asfloat(buf(pc.view).Load(VIEW_TIME + 4));
        return;
    }
    uint vc = pv - 1u;
    sv.m.view = vc;
    sv.m.time = asfloat(buf(vc).Load(VIEW_TIME));
    sv.camera_ws = asfloat(buf(vc).Load4(VIEW_CAMERA).xyz);
    sv.pos_cs = sv.pos_ws - sv.camera_ws; // relative to last frame's camera (the same wrap)
    sv.view_dir = normalize(asfloat(buf(vc).Load4(VIEW_EYE).xyz) - sv.pos_cs);
}

// The graph's vertex offset of an object-space vertex on an instance, with
// this frame's inputs or (`prev`) last frame's (sg_vertex_frame); `world`
// is its camera-relative position without the offset. Returns the offset
// in object space (os) or world space (ws).
void sg_offset(Vertex v, VertexAttr va, Instance inst, float3 world, bool prev, out float3 off_os, out float3 off_ws) {
    off_os = float3(0, 0, 0);
    off_ws = float3(0, 0, 0);
    if (!SG_VERTEX_OFFSET) return;
    float3 normal = instance_normal(inst, v.normal);
    float3 tangent = normalize(instance_dir(inst, v.tangent));
    float det = dot(inst.r0.xyz, cross(inst.r1.xyz, inst.r2.xyz));
    float tsign = det < 0.0 ? -v.tangent_sign : v.tangent_sign;
    SgVertex sv;
    sv.m = sg_draw_material();
    sv.pos_os = v.pos;
    sv.normal_os = v.normal;
    sv.tangent_os = v.tangent;
    sv.tangent_sign = tsign;
    sv.uv = v.uv;
    sv.uv1 = va.uv1;
    sv.color = va.color;
    sg_vertex_frame(sv, world, prev);
    sv.normal_ws = normal;
    sv.tangent_ws = tangent;
    sv.bitangent_ws = cross(normal, tangent) * tsign;
    float3 off = sg_vertex_offset(sv);
    if (SG_OFFSET_WORLD) off_ws = off;
    else off_os = off;
}

// Object-space vertex -> camera-relative world, with the graph's offset.
SgVsOut sg_vertex(uint vid, uint iid, Instance inst, out float3 off_os, out float3 off_ws) {
    Vertex v = morph_vertex(load_vertex(pc.vertices, vid), pc.morph, pc.morph_t, vid);
    VertexAttr va = load_vertex_attr(pc.attrs, vid, v.uv);
    ViewData view = load_view(pc.view);
    Placement pl = load_placement(pc.placements, pc.placement);
    float3 pos = v.pos;
    float3 world = place_point(pl, instance_point(inst, v.pos)) + pc.zone_offset;
    float3 normal = place_normal(pl, instance_normal(inst, v.normal));
    float3 tangent = normalize(place_dir(pl, instance_dir(inst, v.tangent)));
    // A mirroring instance flips the handedness of the tangent frame.
    float det = dot(inst.r0.xyz, cross(inst.r1.xyz, inst.r2.xyz));
    float tsign = det < 0.0 ? -v.tangent_sign : v.tangent_sign;
    sg_offset(v, va, inst, world, false, off_os, off_ws);
    world += off_ws + place_dir(pl, instance_dir(inst, off_os));
    pos += off_os;
    SgVsOut o;
    o.pos = view_project(view, world);
    o.clip = place_clip(pl, world);
    o.world = world;
    o.normal = normal;
    o.tangent = tangent;
    o.tangent_sign = tsign;
    o.uv = v.uv;
    o.uv1 = va.uv1;
    o.color = va.color;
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
    p.uv1 = i.uv1;
    p.color = i.color;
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
    float3 eye = asfloat(buf(pc.view).Load4(VIEW_EYE).xyz);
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

// The graph's alpha test: its cutoff, dithered per pixel and frame under
// temporal AA when the material asks for it (MAT_ALPHA_DITHER: the same
// test as built-in masked materials, render_common's alpha_rejected).
bool sg_alpha_clipped(SgSurface s, float2 frag) {
    if (!SG_ALPHA_CLIP) return false;
    uint flags = load_material(pc.materials, pc.material).flags | MAT_ALPHA_MASK;
    return alpha_rejected(flags, s.alpha, s.alpha_cutoff, pc.view, frag, pc.frame);
}

// Terrain foliage (vs_foliage, draw_flags FOLIAGE_COVERAGE): instances are
// drawn unsorted in one instanced draw per type, so a transparent material
// can't blend; its alpha becomes coverage instead, in the lit pass, the
// depth pre-pass and the shadow views alike: a fragment is kept where
// alpha is above a per-pixel hash (changing every frame under temporal
// AA, which resolves it into soft transparency; still without), a masked
// one as its alpha test says (dithered for MAT_ALPHA_DITHER under TAA).
static const uint FOLIAGE_COVERAGE = 32;

// Foliage vertices carry their instance's level cross-fade in uv1 (fade
// in x far fade, fade out; foliage_vertex): taken out here, uv1 set back
// to the shape's uv for the material. (1, 0) = fully drawn.
float2 foliage_fades(inout SgVsOut i) {
    if ((pc.draw_flags & FOLIAGE_COVERAGE) == 0) return float2(1, 0);
    float2 f = i.uv1;
    i.uv1 = i.uv;
    return f;
}

bool foliage_cut(SgSurface s, float2 frag, float2 fades) {
    if ((pc.draw_flags & FOLIAGE_COVERAGE) == 0) return false;
    Material mat = load_material(pc.materials, pc.material);
    bool taa = asfloat(buf(pc.view).Load(VIEW_TIME + 12)) > 0.5;
    // the level cross-fade: complementary dither between neighbouring levels
    float n = dither_noise(uint2(frag), taa ? pc.frame : 0u);
    if (n >= fades.x || n < fades.y) return true;
    if ((mat.flags & MAT_ALPHA_BLEND) != 0) return saturate(s.alpha) <= dither_noise(uint2(frag), taa ? pc.frame : 0u);
    return alpha_rejected(mat.flags, s.alpha, s.alpha_cutoff, pc.view, frag, pc.frame);
}

[shader("fragment")]
float4 fs_lit(SgVsOut i, bool front: SV_IsFrontFace) : SV_Target {
    float2 fades = foliage_fades(i);
    Painted painted = load_painted(pc.materials, pc.material);
    PaintedDerivatives pd = painted_derivatives(pc.view, i.world, i.normal, painted.width > 0.0); // (uniform control flow)
    if (dither_discard(pc, i.pos.xy)) discard;
    SgMaterial m = sg_draw_material();
    SgPixel p = sg_pixel(i, front, m);
    SgSurface s = sg_surface(p);
    if (sg_alpha_clipped(s, i.pos.xy)) discard;
    if (foliage_cut(s, i.pos.xy, fades)) discard;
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
    if (!ls.unlit && (painted.tempera > 0.0 || painted.width > 0.0)) { // the material's painted shading
        float view_depth = -mat_point(load_mat(pc.view, VIEW_VIEW), i.world).z;
        float k = tempera_key(pc.view, ls.n, ls.ng, i.world, i.pos.xy, view_depth);
        painted_apply(ls.base, ls.roughness, painted, pd, k, pc.view, pc.depth, i.pos.xy, front);
    }
    return float4(lit_color(pc.view, ls, i.world, i.pos.xy), s.alpha);
}

[shader("fragment")]
float4 fs_basic(SgVsOut i, bool front: SV_IsFrontFace) : SV_Target {
    Painted painted = load_painted(pc.materials, pc.material);
    PaintedDerivatives pd = painted_derivatives(pc.view, i.world, i.normal, painted.width > 0.0); // (uniform control flow)
    if (dither_discard(pc, i.pos.xy)) discard;
    SgMaterial m = sg_draw_material();
    SgPixel p = sg_pixel(i, front, m);
    SgSurface s = sg_surface(p);
    if (sg_alpha_clipped(s, i.pos.xy)) discard;
    if (SG_MODEL == SG_MODEL_UNLIT) return float4(s.base_color + s.emissive, s.alpha);
    ViewData view = load_view(pc.view);
    float3 n = sg_shading_normal(p, s);
    float k = dot(n, view.sun_dir.xyz);
    float3 base = s.base_color;
    if (painted.tempera > 0.0 || painted.width > 0.0) {
        float rough = 1.0;
        painted_apply(base, rough, painted, pd, k, pc.view, pc.depth, i.pos.xy, front);
    }
    return float4(base * (view.ambient.rgb + view.sun_color.rgb * max(k, 0.0)) + s.emissive, s.alpha);
}

[shader("fragment")]
void fs_depth(SgVsOut i, bool front: SV_IsFrontFace) {
    float2 fades = foliage_fades(i);
    if (dither_discard(pc, i.pos.xy)) discard;
    bool foliage = (pc.draw_flags & FOLIAGE_COVERAGE) != 0;
    if (SG_ALPHA_CLIP || foliage) {
        SgMaterial m = sg_draw_material();
        SgSurface s = sg_surface(sg_pixel(i, front, m));
        if (sg_alpha_clipped(s, i.pos.xy)) discard;
        if (foliage_cut(s, i.pos.xy, fades)) discard;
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
    // last frame: its vertex (skinning) on its instance, offset with its inputs
    Vertex pv = morph_vertex(load_vertex(pc.vertices, vid), pc.morph, pc.morph_t, vid);
    if (pc.prev_positions != 0xffffffffu) pv.pos = asfloat(buf(pc.prev_positions).Load4(vid * 16).xyz);
    Instance pi = pc.prev_instances != 0xffffffffu ? load_instance(pc.prev_instances, iid) : inst;
    Placement pl = load_prev_placement(pc.placements, pc.placement);
    float3 prev_world = place_point(pl, instance_point(pi, pv.pos)) + pc.zone_offset;
    float3 poff_os, poff_ws;
    sg_offset(pv, load_vertex_attr(pc.attrs, vid, pv.uv), pi, prev_world, true, poff_os, poff_ws);
    prev_world += poff_ws + place_dir(pl, instance_dir(pi, poff_os));
    SgVelOut o;
    o.clip = c.clip;
    o.pos = c.pos;
    o.world = c.world;
    o.normal = c.normal;
    o.tangent = c.tangent;
    o.tangent_sign = c.tangent_sign;
    o.uv = c.uv;
    o.uv1 = c.uv1;
    o.color = c.color;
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
    bool foliage = (pc.draw_flags & FOLIAGE_COVERAGE) != 0;
    if (SG_ALPHA_CLIP || foliage) {
        SgVsOut v;
        v.pos = i.pos;
        v.world = i.world;
        v.normal = i.normal;
        v.tangent = i.tangent;
        v.tangent_sign = i.tangent_sign;
        v.uv = i.uv;
        v.uv1 = i.uv1;
        v.color = i.color;
        v.pos_os = i.pos_os;
        v.normal_os = i.normal_os;
        v.clip = 1.0;
        float2 fades = foliage_fades(v);
        SgSurface s = sg_surface(sg_pixel(v, front, sg_draw_material()));
        if (sg_alpha_clipped(s, i.pos.xy)) discard;
        if (foliage_cut(s, i.pos.xy, fades)) discard;
    }
    float2 cur = i.cur.xy / max(i.cur.w, 1e-6), prev = i.prev.xy / max(i.prev.w, 1e-6);
    return prev - cur;
}

// ---- terrain layers -------------------------------------------------------------------
// A splat layer of the terrain drawn with this material (kly/terrain_render.h).
// Layers blend surfaces, not lit results: fs_terrain_surface writes the
// material's surface weighted by the layer's share of the splat weights into
// the terrain's surface targets (added up over the material layers), and the
// terrain's lit pass (shaders/terrain.slang fs_terrain_lit_blend) adds its own
// layers' surface and lights the blend once.
// Inputs: the tile's chunk vertices (16 bytes: position, octahedral normal;
// zone_offset = the tile's camera-relative origin). UV sets 0 and 1 run 0..1
// across the tile; "object" space is the tile's. Holes are discarded by the
// terrain's rule (a triangle with a hole sample isn't there). pc.layer holds
// the tile's constants (TerrainLayerGpu in engine/terrain/terrain_render.c):
// splat0, splat1 (NONE), holes, sampler, resolution, layer count, tile size
// x, z; the layer is draw_flags >> 8. pc.prev_positions is the terrain's
// vertex offsets (float4 per vertex, NONE = none: what cs_terrain_offset
// added up) and pc.morph the tile's first vertex in them.

struct SgTerrainOut {
    float4 pos : SV_Position;
    float3 world;
    float3 normal;
    float2 local;   // tile-local x, z (metres)
    float3 pos_os;
};

// The tile's constants and a tile-local point's share of this layer.
struct TerrainTile {
    uint4 ta;       // splat0, splat1, holes, sampler
    uint res, layers, layer;
    float2 size;
};

TerrainTile terrain_tile() {
    RWByteAddressBuffer tb = buf(pc.layer);
    TerrainTile t;
    t.ta = tb.Load4(0);
    uint2 tr = tb.Load2(16);
    t.res = tr.x;
    t.layers = tr.y;
    t.size = asfloat(tb.Load2(24));
    t.layer = pc.draw_flags >> 8;
    return t;
}

float terrain_layer_weight(TerrainTile t, float2 local) {
    float2 s = local / t.size * float(t.res - 1);
    float2 uv = (s + 0.5) / float(t.res);
    float4 w0 = tex(t.ta.x).SampleLevel(smp(t.ta.w), uv, 0);
    float4 w1 = t.ta.y != 0xffffffffu ? tex(t.ta.y).SampleLevel(smp(t.ta.w), uv, 0) : float4(0, 0, 0, 0);
    float w[8] = { w0.x, w0.y, w0.z, w0.w, w1.x, w1.y, w1.z, w1.w };
    float total = 0;
    for (uint l = 0; l < t.layers && l < 8; l++) total += w[l];
    return t.layer < 8 ? w[t.layer] / max(total, 1e-4) : 0.0;
}

bool terrain_tile_hole(TerrainTile t, float2 local) {
    float q = float(t.res - 1);
    float2 s = local / t.size * q;
    int2 c = clamp(int2(floor(s)), int2(0, 0), int2(int(t.res) - 2, int(t.res) - 2));
    float2 f = s - float2(c);
    Texture2D ht = tex(t.ta.z);
    float h00 = ht.Load(int3(c, 0)).r, h11 = ht.Load(int3(c + int2(1, 1), 0)).r;
    float hc = f.y > f.x ? ht.Load(int3(c + int2(0, 1), 0)).r : ht.Load(int3(c + int2(1, 0), 0)).r;
    return h00 + h11 + hc > 0.5;
}

[shader("vertex")]
SgTerrainOut vs_terrain_layer(uint vid: SV_VulkanVertexID) {
    uint4 a = buf(pc.vertices).Load4(vid * 16);
    float3 p = asfloat(a.xyz);
    SgTerrainOut o;
    o.local = p.xz;
    o.pos_os = p;
    if (pc.prev_positions != 0xffffffffu) p += asfloat(buf(pc.prev_positions).Load4((pc.morph + vid) * 16).xyz);
    o.world = p + pc.zone_offset;
    o.pos = view_project(load_view(pc.view), o.world);
    o.normal = oct_decode(a.w);
    return o;
}

// The weighted surface, added into the terrain's surface targets:
//   0: base colour * w, w          (w: this layer's share at the pixel)
//   1: shading normal * w, occlusion * w
//   2: metallic * w, roughness * w, toon bands * w, wrap * w
//   3: emission * w, unlit share (w for unlit materials)
//   4: toon share (w for toon materials; R16F)
// Shading terms blend like the surface: fs_terrain_lit_blend lights the
// lit layers' share (their surface divided by it) and adds the unlit
// layers' colour unlit; where toon and smooth layers share a pixel it
// lights the blend both ways, toon with the toon layers' bands and wrap
// (their sums over their share) and smooth, and mixes the two by the
// toon share, so a pixel all one layer shades exactly as that material
// does on a mesh and a border between a toon and a PBR layer fades from
// one shading to the other.
struct TerrainSurfaceOut {
    float4 base : SV_Target0;
    float4 normal : SV_Target1;
    float4 params : SV_Target2;
    float4 emissive : SV_Target3;
    float toon : SV_Target4;
};

[shader("fragment")]
TerrainSurfaceOut fs_terrain_surface(SgTerrainOut i, bool front: SV_IsFrontFace) {
    TerrainTile t = terrain_tile();
    if (terrain_tile_hole(t, i.local)) discard;
    float weight = terrain_layer_weight(t, i.local);
    if (weight <= 0.0) discard;
    SgVsOut v;
    v.pos = i.pos;
    v.world = i.world;
    v.normal = i.normal;
    float3 n = normalize(i.normal);
    v.tangent = normalize(float3(1, 0, 0) - n * n.x + float3(0, 0, 1e-6));
    v.tangent_sign = 1.0;
    v.uv = i.local / t.size;
    v.uv1 = v.uv;
    v.color = float4(1, 1, 1, 1);
    v.pos_os = i.pos_os;
    v.normal_os = i.normal;
    v.clip = 1.0;
    SgMaterial m = sg_draw_material();
    SgPixel p = sg_pixel(v, front, m);
    SgSurface su = sg_surface(p);
    if (SG_ALPHA_CLIP && su.alpha < su.alpha_cutoff) discard;
    bool unlit = SG_MODEL == SG_MODEL_UNLIT;
    bool toon = SG_MODEL == SG_MODEL_TOON;
    float3 base = unlit ? float3(0, 0, 0) : su.base_color;
    float3 emissive = unlit ? su.base_color + su.emissive : su.emissive;
    TerrainSurfaceOut o;
    o.base = float4(base * weight, weight);
    o.normal = float4(sg_shading_normal(p, su) * weight, saturate(su.occlusion) * weight);
    o.params = unlit ? float4(0, 0, 0, 0)
                     : float4(saturate(su.metallic) * weight, saturate(su.roughness) * weight,
                              toon && su.toon >= 2.0 ? su.toon * weight : 0.0, toon ? saturate(su.wrap) * weight : 0.0);
    o.emissive = float4(emissive * weight, unlit ? weight : 0.0);
    o.toon = toon ? weight : 0.0;
    return o;
}

// Vertex offsets of a terrain layer: one thread per tile vertex adds the
// material's offset weighted by the layer's share at the vertex into
// pc.prev_positions (float4 per vertex; layers run one after another).
// pc.instances is the tile's vertex count, pc.morph its first vertex in the
// buffer; offsets are in the tile's space
// (object and world space only differ by the tile's origin). With
// TERRAIN_STATIC_BAKED in draw_flags the CPU has already added this
// layer's static part to the vertices (the heights physics collides with,
// kly/terrain.h): only the animated part is added here. With
// TERRAIN_PREV_FRAME the offset is the previous frame's (sg_vertex_frame:
// the terrain's velocity pass reads both).
static const uint TERRAIN_STATIC_BAKED = 16;
static const uint TERRAIN_PREV_FRAME = 64;

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_terrain_offset(uint3 id: SV_DispatchThreadID) {
    uint vid = id.x;
    if (!SG_VERTEX_OFFSET || vid >= pc.instances || pc.prev_positions == 0xffffffffu) return;
    uint4 a = buf(pc.vertices).Load4(vid * 16);
    float3 p = asfloat(a.xyz);
    TerrainTile t = terrain_tile();
    float weight = terrain_layer_weight(t, p.xz);
    if (weight <= 0.0) return;
    float3 n = oct_decode(a.w);
    float3 tangent = normalize(float3(1, 0, 0) - n * n.x + float3(0, 0, 1e-6));
    SgVertex sv;
    sv.m = sg_draw_material();
    sv.pos_os = p;
    sv.normal_os = n;
    sv.tangent_os = tangent;
    sv.tangent_sign = 1.0;
    sv.uv = p.xz / t.size;
    sv.uv1 = sv.uv;
    sv.color = float4(1, 1, 1, 1);
    sg_vertex_frame(sv, p + pc.zone_offset, (pc.draw_flags & TERRAIN_PREV_FRAME) != 0);
    sv.normal_ws = n;
    sv.tangent_ws = tangent;
    sv.bitangent_ws = cross(n, tangent);
    bool baked = (pc.draw_flags & TERRAIN_STATIC_BAKED) != 0;
    float3 off = (baked ? sg_vertex_offset_animated(sv) : sg_vertex_offset(sv)) * weight;
    RWByteAddressBuffer ob = buf(pc.prev_positions);
    uint at = (pc.morph + vid) * 16;
    uint4 was = ob.Load4(at);
    ob.Store4(at, uint4(asuint(asfloat(was.xyz) + off), was.w));
}

// ---- foliage ---------------------------------------------------------------------------
// Terrain foliage drawn with this material (kly/terrain_render.h): vs_foliage
// places the foliage shape's vertices (24 bytes: position, octahedral normal,
// uv as two halves, slot and weights) on the instances (32 bytes: position,
// yaw, scale, a random number), like shaders/terrain.slang does, and the lit
// pass is fs_lit. pc.vertices = the shapes, pc.instances = the zone's
// instances, pc.zone_offset = the zone's camera-relative origin, pc.morph_t =
// the type's size (metres at scale 1), pc.layer = the fraction of instances
// not drawn (render.foliage.density, float bits; pc.fade stays 1: no
// cross-fade dither), pc.attrs = the terrain's materials buffer and
// pc.placement = the type | the draw's level of detail << 8: an instance is
// drawn by the levels whose distance bands hold it, neighbouring levels
// cross-fading dithered and the last fading out over the last fifth of
// the type's far distance, like the built-in shader's (terrain.slang; the
// fades ride in uv1, foliage_fades). UV is the shape's own (cards 0..1,
// root to tip); "object" space is the shape's (scaled). The terrain's wind
// sways it like the built-in foliage (the type's wind weight, each
// vertex's bend), then the material's vertex offset moves the shape as it
// would a mesh instanced there (in every pass: the depth and shadow passes
// draw vs_foliage too); alpha is coverage (foliage_cut).

float foliage_hash(uint i) {
    uint h = i * 0x9e3779b1u;
    h = (h ^ (h >> 16)) * 0x85ebca6bu;
    h ^= h >> 13;
    return float(h >> 8) / 16777216.0;
}

// A foliage instance's shape vertex placed (camera-relative world), with the
// material's offset for this frame's or (`prev`) last frame's inputs.
// The level band of an instance at camera distance d, as terrain.slang's
// foliage_vertex has it: (fade in x far fade, fade out); drawn where x > y.
// The terrain's materials buffer holds each type's level starts, far
// distance and level count at 304 + type * 128 + 32 (terrain_render.c).
float2 foliage_band(float d) {
    if (pc.attrs == 0xffffffffu) return float2(1, 0);
    uint type = pc.placement & 0xffu, lod = (pc.placement >> 8) & 0xffu;
    float4 l = asfloat(buf(pc.attrs).Load4(304 + type * 128 + 32));
    uint levels = uint(l.w);
    bool last = lod + 1 >= levels;
    float start = lod == 0 ? 0.0 : lod == 1 ? l.x : l.y;
    float next = last ? 1e30 : lod == 0 ? l.x : l.y;
    float win = start * 0.15, wout = next * 0.15; // terrain.slang LOD_FADE
    float t_in = lod == 0 ? 1.0 : saturate((d - (start - win)) / max(win, 1e-3));
    float t_out = last ? 0.0 : saturate((d - (next - wout)) / max(wout, 1e-3));
    float far_fade = saturate((l.z - d) / max(0.2 * l.z, 1e-3)); // FAR_FADE
    return float2(t_in * far_fade, t_out);
}

// The terrain's wind (terrain.slang wind_offset's sway; gusts of the same
// scale and drift from the material library's noise):
// the wind at 288 of the terrain's materials buffer, the type's weight at
// 304 + type * 128 + 28.
float3 foliage_wind(float t, float2 wxz, float3 p, float bend, float rnd, float height) {
    if (pc.attrs == 0xffffffffu) return float3(0, 0, 0);
    RWByteAddressBuffer m = buf(pc.attrs);
    float4 wind = asfloat(m.Load4(288));
    float weight = asfloat(m.Load(304 + (pc.placement & 0xffu) * 128 + 28));
    float strength = wind.z * weight;
    if (strength <= 0.0 || bend <= 0.0) return float3(0, 0, 0);
    float2 dir = wind.xy;
    float2 q = wxz * 0.04 - dir * (t * 0.55);
    float gust = sg_value_noise(q) * 0.7 + sg_value_noise(q * 2.3 + 17.0) * 0.3;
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

SgVsOut foliage_vertex(uint vid, uint iid, bool prev) {
    RWByteAddressBuffer vb = buf(pc.vertices);
    uint3 va = load3(vb, vid * 24), vq = load3(vb, vid * 24 + 12);
    float3 p = asfloat(va);
    float3 n = oct_decode(vq.x);
    float2 uv = float2(f16tof32(vq.y & 0xffffu), f16tof32(vq.y >> 16));
    RWByteAddressBuffer ib = buf(pc.instances);
    float4 ia = asfloat(ib.Load4(iid * 32));
    float2 band = foliage_band(length(ia.xyz + pc.zone_offset));
    float4 sr = asfloat(ib.Load4(iid * 32 + 16));
    float scale = sr.x * pc.morph_t;
    float cy = cos(ia.w), sy = sin(ia.w);
    // trees' crowding and age (terrain.slang crown_shape)
    float bend = float((vq.z >> 8) & 0xffu) / 255.0;
    float spread = (1.0 - 0.3 * sr.z) * (1.0 + 0.24 * (sr.w - 0.5)), lift = 1.0 + 0.15 * sr.z;
    float shade = (1.0 - 0.35 * sr.z * (1.0 - bend)) * (1.0 - 0.1 * (sr.w - 0.5));
    p = float3(p.x * lerp(1.0, spread, bend), p.y * lerp(1.0, lift, bend), p.z * lerp(1.0, spread, bend));
    float3 rp = float3(p.x * cy + p.z * sy, p.y, -p.x * sy + p.z * cy) * scale;
    float3 rn = float3(n.x * cy + n.z * sy, n.y, -n.x * sy + n.z * cy);
    float3 rt = normalize(float3(cy, 0, -sy));
    float3 pos_os = p * scale;
    SgVsOut o;
    o.world = ia.xyz + rp + pc.zone_offset;
    // the terrain's wind: world xz for the gusts (the camera's position
    // folded in, the same in every pass of the view)
    float2 tnow = asfloat(buf(pc.view).Load2(VIEW_TIME));
    float2 wxz = (ia.xz + pc.zone_offset.xz) + asfloat(buf(pc.view).Load4(VIEW_CAMERA)).xz;
    o.world += foliage_wind(prev ? tnow.y : tnow.x, wxz, p, bend, sr.y, scale);
    if (SG_VERTEX_OFFSET) { // the material's offset, as on a mesh instanced where the foliage stands
        SgVertex sv;
        sv.m = sg_draw_material();
        sv.pos_os = pos_os;
        sv.normal_os = n;
        sv.tangent_os = float3(1, 0, 0);
        sv.tangent_sign = 1.0;
        sv.uv = uv;
        sv.uv1 = uv;
        sv.color = float4(1, 1, 1, 1);
        sg_vertex_frame(sv, o.world, prev);
        sv.normal_ws = rn;
        sv.tangent_ws = rt;
        sv.bitangent_ws = cross(rn, rt);
        float3 off = sg_vertex_offset(sv);
        if (SG_OFFSET_WORLD) {
            o.world += off;
        } else { // object space: the shape's (scaled), turned with the instance
            o.world += float3(off.x * cy + off.z * sy, off.y, -off.x * sy + off.z * cy);
            pos_os += off;
        }
    }
    o.pos = view_project(load_view(pc.view), o.world);
    float skip = asfloat(pc.layer);
    if ((skip > 0.0 && foliage_hash(iid) < skip) || band.x <= band.y) o.pos = float4(2.0, 2.0, 2.0, 1.0); // thinned out, or not this level
    o.normal = rn;
    o.tangent = rt;
    o.tangent_sign = 1.0;
    o.uv = uv;
    o.uv1 = band; // the fades (foliage_fades)
    o.color = float4(shade, shade, shade, 1); // crowding's shade (vertex colour)
    o.pos_os = pos_os;
    o.normal_os = n;
    o.clip = 1.0;
    return o;
}

[shader("vertex")]
SgVsOut vs_foliage(uint vid: SV_VulkanVertexID, uint iid: SV_VulkanInstanceID) { return foliage_vertex(vid, iid, false); }

// Motion vectors of foliage whose material animates its offset (wind): the
// shape now and as last frame's inputs placed it (instances don't move);
// fs_velocity, which cuts by coverage like the depth pass.
[shader("vertex")]
SgVelOut vs_foliage_velocity(uint vid: SV_VulkanVertexID, uint iid: SV_VulkanInstanceID) {
    SgVsOut c = foliage_vertex(vid, iid, false);
    SgVsOut p = foliage_vertex(vid, iid, true);
    SgVelOut o;
    o.clip = 1.0;
    o.pos = c.pos;
    o.world = c.world;
    o.normal = c.normal;
    o.tangent = c.tangent;
    o.tangent_sign = c.tangent_sign;
    o.uv = c.uv;
    o.uv1 = c.uv1;
    o.color = c.color;
    o.pos_os = c.pos_os;
    o.normal_os = c.normal_os;
    o.cur = mat_point(load_mat(pc.view, VIEW_UNJIT_VP), c.world);
    o.prev = mat_point(load_mat(pc.view, VIEW_PREV_VP), p.world);
    return o;
}

// ---- HLOD atlas bake -------------------------------------------------------------------
// kly_hlod_atlas_bake_gpu (render.h) draws an HLOD's triangles of this
// material in atlas space: pc.vertices holds KlyAtlasBakeVertex (96 bytes:
// atlas position 0..1, the source's position, normal, the chart's tangent,
// UV sets 0 and 1, colour, then the vertex's barycentric weights in its
// source triangle and that triangle's first vertex). The rasterizer
// interpolates only the weights: fs_bake reads the triangle's three
// corners and interpolates their attributes with the weights clamped to
// 0..1 and renormalised, as the CPU bake does, so a slack copy grown past
// the triangle takes the values at its edges. fs_bake writes the
// material's surface into four float targets: base colour and alpha, the
// normal in the chart's frame (x, y as * 0.5 + 0.5, z = facing),
// occlusion / roughness / metallic, and emission with coverage (1) in
// alpha. "Object" and world space are the HLOD's; the view constants are
// zero (time 0).

static const uint SG_BAKE_STRIDE = 96;

struct SgBakeOut {
    float4 pos : SV_Position;
    float3 bary;
    nointerpolation uint tri;
};

[shader("vertex")]
SgBakeOut vs_bake(uint vid: SV_VulkanVertexID) {
    RWByteAddressBuffer b = buf(pc.vertices);
    uint at = vid * SG_BAKE_STRIDE;
    float2 atlas = asfloat(b.Load2(at));
    SgBakeOut o;
    o.pos = float4(atlas * 2.0 - 1.0, 0.5, 1.0);
    uint4 bt = b.Load4(at + 80); // barycentrics, triangle
    o.bary = asfloat(bt.xyz);
    o.tri = bt.w;
    return o;
}

struct SgBakeTargets {
    float4 base : SV_Target0;
    float4 normal : SV_Target1;
    float4 orm : SV_Target2;
    float4 emissive : SV_Target3;
};

[shader("fragment")]
SgBakeTargets fs_bake(SgBakeOut i) {
    RWByteAddressBuffer b = buf(pc.vertices);
    // the CPU bake's weights: clamped to the triangle, renormalised
    float3 c = saturate(i.bary);
    c = c / max(c.x + c.y + c.z, 1e-20);
    float3 world = float3(0, 0, 0), nrm = float3(0, 0, 0);
    float2 uv = float2(0, 0), uv1 = float2(0, 0);
    float4 color = float4(0, 0, 0, 0);
    for (uint k = 0; k < 3; k++) {
        uint at = (i.tri + k) * SG_BAKE_STRIDE;
        // words 2..7: world position, normal (read as aligned quads)
        float4 q0 = asfloat(b.Load4(at)), q1 = asfloat(b.Load4(at + 16));
        world += float3(q0.zw, q1.x) * c[k];
        nrm += q1.yzw * c[k];
        uv += asfloat(b.Load2(at + 48)) * c[k];
        uv1 += asfloat(b.Load2(at + 56)) * c[k];
        color += asfloat(b.Load4(at + 64)) * c[k];
    }
    float3 tangent = asfloat(b.Load4(i.tri * SG_BAKE_STRIDE + 32).xyz); // the chart's (one per triangle)
    float3 ng = normalize(nrm);
    float3 tc = tangent - ng * dot(ng, tangent);
    float tl = length(tc);
    float3 t = tl > 1e-6 ? tc / tl : float3(1, 0, 0);
    float3 bt = cross(ng, t);
    SgVsOut v;
    v.pos = i.pos;
    v.world = world;
    v.normal = ng;
    v.tangent = t;
    v.tangent_sign = 1.0;
    v.uv = uv;
    v.uv1 = uv1;
    v.color = color;
    v.pos_os = world;
    v.normal_os = ng;
    v.clip = 1.0;
    SgMaterial m = sg_draw_material();
    SgPixel p = sg_pixel(v, true, m);
    SgSurface s = sg_surface(p);
    float3 w = sg_shading_normal(p, s);
    bool unlit = SG_MODEL == SG_MODEL_UNLIT;
    SgBakeTargets o;
    o.base = float4(unlit ? float3(0, 0, 0) : s.base_color, saturate(s.alpha));
    o.normal = float4(dot(w, t) * 0.5 + 0.5, dot(w, bt) * 0.5 + 0.5, max(dot(w, ng), 0.0), 1.0);
    o.orm = float4(saturate(s.occlusion), saturate(s.roughness), saturate(s.metallic), 1.0);
    o.emissive = float4(max(unlit ? s.base_color + s.emissive : s.emissive, float3(0, 0, 0)), 1.0);
    return o;
}
