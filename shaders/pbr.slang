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

// The painted value of a hair vertex (v: -1 darkest .. 0 the hair's own
// colour .. 1 lightest): darker strokes deepen the colour, lighter ones
// lift it and add a little of its hue, so they read on black hair as on
// blond.
float3 hair_value(float3 c, float v) {
    float3 hue = c / max(max(c.r, max(c.g, c.b)), 1e-3);
    return v >= 0.0 ? c * (1.0 + 0.8 * v) + v * 0.018 * lerp(float3(1, 1, 1), hue, 0.6) : c * (1.0 + 0.55 * v);
}

// The highlight of stylized hair, added to the lit colour: a soft band
// along the strands (t, root to tip) where Kajiya and Kay's strand term
// peaks, gathered into a painterly band with soft edges (the stylized
// cartoon hair highlight of Shin, Haller and Mukundan, "A Stylized Cartoon
// Hair Renderer", 2006), shifted along the strands per lock (shift: the
// vertices' data) so the band across the crown (the "angel ring") breaks
// up lock by lock, as Scheuermann shifts it with a texture ("Practical
// Real-Time Hair Rendering and Shading", 2004); a second, wider and tinted
// lobe towards the tips; on dark hair the band keeps the hair's hue (a
// coloured sheen, not grey); a softer sheen from the sky; a rim of sky
// light along the silhouette; and the sun through the hair where it is
// behind it (its colour, deeper and warmer).
// Fine painted highlights along the locks of sculpted hair (uv: u across
// its lock, v along it), as Botticelli paints them with gold in The Birth
// of Venus and Primavera: a few thin lines along each lock (shift turns
// them per lock), broken now and then along it, lit where the strands
// catch the light (a broad strand lobe) and faintly everywhere (painted,
// not a reflection). 0..1 of the lines' colour.
float hair_lines(float2 uv, float shift, float catchl) {
    float a = uv.x * 6.2831853 * 2.5 + shift * 5.0;
    float c = 0.5 + 0.5 * cos(a);
    float w = min(fwidth(a) * 0.25, 0.3); // (thin lines fade, not alias, far away)
    float line = smoothstep(0.86 - w, 0.97, c) * (1.0 - w * 2.0);
    float brk = smoothstep(-0.2, 0.4, sin(uv.y * 3.1 + shift * 11.0) + 0.6 * sin(uv.y * 7.3 + uv.x * 3.0));
    return line * brk * (0.3 + 0.7 * catchl);
}

float3 hair_highlight(uint view, float3 base, float3 n, float3 ng, float3 t, float shift, float3 world, float2 frag, float roughness,
                      bool painted, float2 uv) {
    ViewData v = load_view(view);
    // the view direction from the view matrix the depth is measured with
    // (as the contour takes it): the view-space position turned back to
    // world space (the matrix's rotation transposed)
    float4x4 vm = load_mat(view, VIEW_VIEW);
    float3 pv = mat_point(vm, world).xyz;
    float3 vdir = normalize(-float3(dot(mat_point(vm, world + float3(1, 0, 0)).xyz - pv, pv),
                                    dot(mat_point(vm, world + float3(0, 1, 0)).xyz - pv, pv),
                                    dot(mat_point(vm, world + float3(0, 0, 1)).xyz - pv, pv)));
    float3 l = v.sun_dir.xyz;
    float view_depth = -pv.z;
    float soft = saturate(dot(n, l) * 0.6 + 0.4); // the strands catch light past the terminator
    float shadow = sun_shadow(view, world, ng, view_depth);
    float lit = dot(ng, l) > -0.4 ? shadow : 0.0;
    float e1 = lerp(48.0, 18.0, saturate(roughness)), e2 = e1 * 0.3;
    float3 t1 = normalize(t - n * (0.08 + 0.25 * shift)), t2 = normalize(t + n * (0.20 + 0.25 * shift));
    float3 h = normalize(l + vdir);
    float peak = max(max(base.r, base.g), base.b);
    float3 hue = base / max(peak, 1e-3);
    float3 tint = lerp(float3(1, 1, 1), hue, 0.85);
    float dark = saturate(1.0 - peak * 6.0);
    float3 band_col = lerp(lerp(float3(1.0, 0.97, 0.92), hue, 0.30), lerp(float3(1, 1, 1), hue, 0.75) * 0.6, dark);
    float band = smoothstep(0.42, 0.72, strand_spec(t1, h, e1));
    float3 sun = (band * (painted ? 0.10 : 0.34) * band_col + smoothstep(0.2, 0.9, strand_spec(t2, h, e2)) * 0.28 * tint * base) *
                 soft * lit * v.sun_color.rgb;
    if (painted) {
        // its fine lines: gold on fair and red hair, the hair's own hue
        // lifted on dark hair (a sheen, not grey)
        float catchl = strand_spec(t1, h, 6.0) * soft * lit;
        float3 gold = lerp(float3(1.0, 0.90, 0.62), lerp(float3(1, 1, 1), hue, 0.7) * 0.75, dark);
        sun += hair_lines(uv, shift, catchl) * gold * (0.06 + 0.30 * v.sun_color.rgb * catchl + 0.22 * peak);
    }
    // the sky's sheen: light from above, its colour from the sky's ambient
    float3 up = float3(0, 1, 0);
    float3 hs = normalize(normalize(up + vdir * 0.2) + vdir);
    float3 sky = smoothstep(0.3, 0.8, strand_spec(t1, hs, e1 * 0.5)) * 0.12 * band_col * sky_ambient(view, up) *
                 saturate(n.y * 0.5 + 0.6) * screen_ao(view, frag);
    // a rim of sky light along the silhouette
    float edge = 1.0 - saturate(abs(dot(n, vdir)));
    float3 rim = smoothstep(0.55, 0.95, edge) * 0.18 * lerp(float3(1, 1, 1), hue, 0.5) * sky_ambient(view, n) * screen_ao(view, frag);
    // backlight: light scattered through the hair's edges
    float behind = pow(saturate(dot(-l, vdir)), 2.0);
    float3 through = base * hue * v.sun_color.rgb * behind * (0.15 + 0.85 * edge * edge) * 0.55 * max(shadow, 0.3);
    return sun + sky + rim + through;
}

// ---- painted faces: the contour line and tempera modelling ----
// KlyMaterialDesc.contour_* and .tempera: the built-in shader's own words
// of the material (RenderGpuMaterial.contour_tempera, .contour_width), so
// the shader-graph contract is unchanged.

float srgb_decode(float v) { return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4); }

// Björn Ottosson's Oklab (2020): a perceptual space where turning the hue
// at a fixed lightness and chroma keeps a colour's value and richness.
float3 oklab_from_linear(float3 c) {
    float l = 0.4122214708 * c.r + 0.5363325363 * c.g + 0.0514459929 * c.b;
    float m = 0.2119034982 * c.r + 0.6806995451 * c.g + 0.1073969566 * c.b;
    float s = 0.0883024619 * c.r + 0.2817188376 * c.g + 0.6299787005 * c.b;
    float3 q = pow(max(float3(l, m, s), 0.0), 1.0 / 3.0);
    return float3(0.2104542553 * q.x + 0.7936177850 * q.y - 0.0040720468 * q.z,
                  1.9779984951 * q.x - 2.4285922050 * q.y + 0.4505937099 * q.z,
                  0.0259040371 * q.x + 0.7827717662 * q.y - 0.8086757660 * q.z);
}

float3 linear_from_oklab(float3 c) {
    float l = c.x + 0.3963377774 * c.y + 0.2158037573 * c.z;
    float m = c.x - 0.1055613458 * c.y - 0.0638541728 * c.z;
    float s = c.x - 0.0894841775 * c.y - 1.2914855480 * c.z;
    l = l * l * l;
    m = m * m * m;
    s = s * s * s;
    return max(float3(4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s,
                      -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s,
                      -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s), 0.0);
}

// The tempera painter's flesh: half-tones over a green-earth underlayer
// (cooler, towards olive), lights in warm pinks, the deep shadows warm
// umber. `k` is the sun's light on the surface (n.l with its shadow). The
// hue turns at the same chroma, a little darker in the half-tones, so a
// deep tone's half-tones are olive-brown, never ashy, and a light one's a
// soft greenish pink.
float3 tempera_base(float3 base, float k, float amount) {
    float ht = smoothstep(-0.30, 0.12, k) * (1.0 - smoothstep(0.18, 0.62, k));
    float lights = smoothstep(0.50, 0.95, k);
    float deep = 1.0 - smoothstep(-0.45, -0.05, k);
    float3 lab = oklab_from_linear(base);
    float turn = (0.42 * ht - 0.12 * lights - 0.16 * deep) * amount; // radians, + towards yellow-green
    float cs = cos(turn), sn = sin(turn);
    float2 ab = float2(lab.y * cs - lab.z * sn, lab.y * sn + lab.z * cs);
    ab *= 1.0 + (0.06 * lights + 0.14 * deep) * amount;
    float L = lab.x * (1.0 - 0.05 * ht * amount + 0.025 * lights * amount);
    return linear_from_oklab(float3(L, ab));
}

// How much of the contour line covers a fragment: where the smooth normal
// turns from the eye (ndv towards 0) within about `width` pixels (ndv's
// screen derivative turns the distance into pixels), only where the
// surface really turns away (ndv under ~0.35), heavier away from the sun
// (`lit` 0..1), fading as a pixel's footprint grows past a few
// millimetres (far away a contour would only darken the figure).
float contour_cover(float ndv, float fw, float width, float lit, float footprint) {
    float w = width * lerp(1.35, 0.7, lit);
    float px = ndv / max(fw, 1e-5);
    float c = 1.0 - smoothstep(0.35 * w, 1.1 * w, px);
    c *= 1.0 - smoothstep(0.18, 0.38, ndv);
    return c * (1.0 - smoothstep(0.012, 0.03, footprint));
}

[shader("fragment")]
float4 fs_pbr(MeshVsOut i, bool front: SV_IsFrontFace) : SV_Target {
    Material m = load_material(pc.materials, pc.material);
    float fade_cut = card_fade_cut(m.flags, i.world); // before any discard
    // the contour's screen derivatives, also in uniform control flow (the
    // material is the same for the whole draw), in view space, from the
    // view matrix the depth is measured with
    uint2 ct = buf(pc.materials).Load2(pc.material * MAT_STRIDE + 88);
    float ndv_c = 1.0, ndv_fw = 0.0, footprint = 0.0;
    if (asfloat(ct.y) > 0.0) {
        float4x4 vm = load_mat(pc.view, VIEW_VIEW);
        float3 pv = mat_point(vm, i.world).xyz, nv = mat_point(vm, i.world + normalize(i.normal)).xyz - pv;
        ndv_c = dot(normalize(nv), normalize(-pv));
        ndv_fw = fwidth(ndv_c);
        footprint = length(fwidth(i.world));
    }
    if (dither_discard(pc, i.pos.xy)) discard;
    SamplerState s = smp(pc.sampler);
    // hair's vertex colour is its shader's data (KlyCharBake.colors):
    // occlusion, painted value, the highlight's shift, coverage
    bool hair = (m.flags & MAT_HAIR) != 0;
    float4 base = m.base_color * (hair ? float4(1, 1, 1, i.color.a) : i.color);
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
    float tempera = float(ct.x >> 24) / 255.0, cwidth = asfloat(ct.y);
    if (!hair && (tempera > 0.0 || cwidth > 0.0)) {
        // the form's turn from the sun alone: painted modelling, which
        // knows no cast shadows (the lighting adds those)
        float k = dot(n, load_view(pc.view).sun_dir.xyz);
        if (tempera > 0.0) {
            ls.base = tempera_base(ls.base, k, tempera);
            ls.roughness = lerp(ls.roughness, max(ls.roughness, 0.62), 0.8 * tempera);
        }
        if (cwidth > 0.0 && front) {
            float3 col = float3(srgb_decode(float(ct.x & 255u) / 255.0), srgb_decode(float((ct.x >> 8) & 255u) / 255.0),
                                srgb_decode(float((ct.x >> 16) & 255u) / 255.0));
            ls.base = lerp(ls.base, ls.base * col, contour_cover(ndv_c, ndv_fw, cwidth, saturate(k), footprint));
        }
    }
    if (hair) {
        // the strands run along the bitangent (+v); their highlight
        // replaces the round one (the surface lit as fully rough)
        float3 t = i.tangent - ng * dot(ng, i.tangent);
        float3 strand = length(t) > 1e-5 ? normalize(cross(ng, normalize(t)) * i.tangent_sign) : float3(0, -1, 0);
        float ao = i.color.r;
        ls.base = hair_value(base.rgb, i.color.g * 2.0 - 1.0) * lerp(1.0, ao, 0.55);
        ls.occlusion *= ao;
        ls.roughness = 1.0;
        ls.wrap = max(ls.wrap, 0.25);
        float3 c = lit_color(pc.view, ls, i.world, i.pos.xy);
        if (m.toon < 2.0)
            c += hair_highlight(pc.view, ls.base, n, ng, strand, i.color.b * 2.0 - 1.0, i.world, i.pos.xy, roughness,
                                m.base_tex == 0xffffffffu, i.uv) *
                 ls.occlusion;
        return float4(c, base.a);
    }
    return float4(lit_color(pc.view, ls, i.world, i.pos.xy), base.a);
}
