// FULL path lit pass (opaque and transparent): metallic-roughness PBR with
// normal maps (cooked tangents), sun with cascaded shadows, clustered
// point/spot lights with atlas shadows (lighting.slang direct_lighting),
// hemisphere + sky ambient darkened by material and screen-space AO, emissive.
// Output is linear HDR; the alpha is used by transparent (blended) groups,
// which also apply the view's volumetric fog in front of them. The shading
// itself is lighting.slang's lit_color, shared with shader-graph materials.
import bindless;
import render_common;
import lighting;

[[vk::push_constant]] ConstantBuffer<DrawPush> pc;

// KLY_RENDER_MATERIAL_HAIR (render.h): the built-in shader's own flag, so
// the shader-graph contract (render_common, lighting) is unchanged.
static const uint MAT_HAIR = 32;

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

// Kajiya-Kay's strand term: the sine between the strand and the half
// vector, sharpened, faded where the light comes from behind the strand.
float strand_spec(float3 t, float3 h, float e) {
    float th = dot(t, h);
    float s = sqrt(saturate(1.0 - th * th));
    return pow(s, e) * smoothstep(-1.0, 0.0, th);
}

// Painterly bands: a lobe's falloff gathered into a soft-edged band (the
// stylized cartoon hair highlight of Shin, Haller and Mukundan, "A
// Stylized Cartoon Hair Renderer", 2006), keeping a little of the
// gradient so it doesn't read as a sticker.
float hair_band(float x) { return smoothstep(0.35, 0.6, x) * 0.65 + x * 0.35; }

// A stylized hair highlight added to the lit colour: two lobes along the
// strands (t, root to tip; Kajiya and Kay's strand term with Marschner's
// two shifted lobes, as Scheuermann's card hair shading mixes them:
// "Practical Real-Time Hair Rendering and Shading", 2004), a whitish one
// shifted towards the root and a tinted one towards the tip, banded, from
// the sun (shadowed) and, softer, from the sky above; and the sun through
// the hair where it is behind it (a rim along the silhouette, the hair's
// colour, deeper and warmer).
float3 hair_highlight(uint view, float3 base, float3 n, float3 ng, float3 t, float3 world, float2 frag, float roughness) {
    ViewData v = load_view(view);
    float3 eye = asfloat(buf(view).Load3(VIEW_EYE));
    float3 vdir = normalize(eye - world);
    float3 l = v.sun_dir.xyz;
    float view_depth = -mat_point(load_mat(view, VIEW_VIEW), world).z;
    float soft = saturate(dot(n, l) * 0.6 + 0.4); // the strands catch light past the terminator
    float shadow = sun_shadow(view, world, ng, view_depth);
    float lit = dot(ng, l) > -0.4 ? shadow : 0.0;
    float e1 = lerp(140.0, 40.0, saturate(roughness)), e2 = e1 * 0.35;
    float3 t1 = normalize(t - n * 0.10), t2 = normalize(t + n * 0.18);
    float3 h = normalize(l + vdir);
    float3 hue = base / max(max(base.r, max(base.g, base.b)), 1e-3);
    float3 tint = lerp(float3(1, 1, 1), hue, 0.85);
    // dark hair's primary lobe keeps a little of its hue (a sheen, not grey)
    float dark = saturate(1.0 - max(base.r, max(base.g, base.b)) * 6.0);
    float3 white = lerp(float3(1.0, 0.97, 0.92), lerp(float3(1, 1, 1), hue, 0.35), dark);
    float3 sun = (hair_band(strand_spec(t1, h, e1)) * 0.18 * white + hair_band(strand_spec(t2, h, e2)) * 0.30 * tint * base) * soft *
                 lit * v.sun_color.rgb;
    // the sky's sheen: light from above, its colour from the sky's ambient
    float3 up = float3(0, 1, 0);
    float3 hs = normalize(normalize(up + vdir * 0.2) + vdir);
    float3 sky = strand_spec(t1, hs, e1 * 0.5) * 0.18 * sky_ambient(view, up) * saturate(n.y * 0.5 + 0.6) * screen_ao(view, frag);
    // backlight: light scattered through the hair's edges
    float behind = pow(saturate(dot(-l, vdir)), 2.0);
    float edge = 1.0 - saturate(abs(dot(n, vdir)));
    float3 through = base * hue * v.sun_color.rgb * behind * (0.15 + 0.85 * edge * edge) * 0.55 * max(shadow, 0.3);
    return sun + sky + through;
}

[shader("fragment")]
float4 fs_pbr(MeshVsOut i, bool front: SV_IsFrontFace) : SV_Target {
    Material m = load_material(pc.materials, pc.material);
    float fade_cut = card_fade_cut(m.flags, i.world); // before any discard
    if (dither_discard(pc, i.pos.xy)) discard;
    SamplerState s = smp(pc.sampler);
    float4 base = m.base_color * i.color;
    if (m.base_tex != 0xffffffffu) {
        float4 t = material_sample(pc.textures, m.base_tex, s, i.uv, float4(1, 1, 1, 1));
        base *= t;
    }
    if (alpha_rejected(m.flags, base.a, m.alpha_cutoff + fade_cut, pc.view, i.pos.xy, pc.frame)) discard;
    LitSurface ls = lit_surface_default();
    ls.base = base.rgb;
    ls.emissive = m.emissive;
    if (m.emissive_tex != 0xffffffffu) ls.emissive *= material_sample(pc.textures, m.emissive_tex, s, i.uv, float4(0, 0, 0, 0)).rgb;
    ls.blend = (m.flags & MAT_ALPHA_BLEND) != 0;
    ls.unlit = (m.flags & MAT_UNLIT) != 0;
    if (ls.unlit) return float4(lit_color(pc.view, ls, i.world, i.pos.xy), base.a);

    float roughness = m.roughness, metallic = m.metallic;
    if (m.mr_tex != 0xffffffffu) {
        float4 t = material_sample(pc.textures, m.mr_tex, s, i.uv, float4(1, 1, 1, 1));
        roughness *= t.g;
        metallic *= t.b;
    }
    ls.roughness = roughness;
    ls.metallic = metallic;
    if (m.occlusion_tex != 0xffffffffu)
        ls.occlusion = lerp(1.0, material_sample(pc.textures, m.occlusion_tex, s, i.uv, float4(1, 1, 1, 1)).r, m.occlusion_strength);

    // hair keeps its shading normal on back faces: two-sided cards shade
    // as the volume they belong to
    bool hair = (m.flags & MAT_HAIR) != 0;
    float side = front || hair ? 1.0 : -1.0;
    float3 ng = normalize(i.normal) * side;
    float3 n = ng;
    if (m.normal_tex != 0xffffffffu) {
        float3 t = i.tangent - ng * dot(ng, i.tangent);
        float tl = length(t);
        if (tl > 1e-5) {
            t /= tl;
            float3 bt = cross(ng, t) * i.tangent_sign * side;
            float2 xy = (material_sample(pc.textures, m.normal_tex, s, i.uv, float4(0.5, 0.5, 1, 1)).xy * 2.0 - 1.0) * m.normal_scale;
            float z = sqrt(saturate(1.0 - dot(xy, xy)));
            n = normalize(t * xy.x + bt * xy.y + ng * z);
        }
    }
    ls.n = n;
    ls.ng = ng;
    ls.wrap = m.wrap;
    ls.toon = m.toon;
    if (hair) {
        // the strands run along the bitangent (+v); their highlight
        // replaces the round one (the surface lit as fully rough)
        float3 t = i.tangent - ng * dot(ng, i.tangent);
        float3 strand = length(t) > 1e-5 ? normalize(cross(ng, normalize(t)) * i.tangent_sign) : float3(0, -1, 0);
        ls.roughness = 1.0;
        ls.wrap = max(ls.wrap, 0.25);
        float3 c = lit_color(pc.view, ls, i.world, i.pos.xy);
        if (m.toon < 2.0) c += hair_highlight(pc.view, base.rgb, n, ng, strand, i.world, i.pos.xy, roughness) * ls.occlusion;
        return float4(c, base.a);
    }
    return float4(lit_color(pc.view, ls, i.world, i.pos.xy), base.a);
}
