/* The procedural sky on the CPU (see "Sky, environment lighting and colour
 * grading" in kly/render.h): the model a view lights with, derived from a
 * KlySkyDesc, and the sky function the ambient is projected from. The GPU
 * side is shaders/lighting.slang (sky_eval, sky_ambient); the two share the
 * gradient, glow and ground terms and the cloud noise (sky_cloud_noise
 * below hashes like the shader's), so the ambient matches the drawn sky.
 * Colour grading presets live here too. */
#include "render_internal.h"

#include "kly/kdl.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static float clampf(float x, float lo, float hi) { return x < lo ? lo : x > hi ? hi : x; }
static float smooth(float e0, float e1, float x) {
    float t = clampf((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
static float lum(KlyVec3 c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; }
static KlyVec3 v3s(float s) { return kly_v3(s, s, s); }
static KlyVec3 v3exp(KlyVec3 v) { return kly_v3(expf(v.x), expf(v.y), expf(v.z)); }
static KlyVec3 v3pow(KlyVec3 v, float e) { return kly_v3(powf(v.x, e), powf(v.y, e), powf(v.z, e)); }
static KlyVec3 madd(KlyVec3 a, KlyVec3 b, float s) { return kly_v3_add(a, kly_v3_scale(b, s)); }

void kly_sky_desc_default(KlySkyDesc *d) {
    *d = (KlySkyDesc){
        .time_of_day = 15.5f, .sun_azimuth = 0.0f, .sun_elevation = 58.0f, .sun_direction = { 0.35f, 1.0f, 0.55f },
        .turbidity = 2.5f, .zenith_tint = { 1, 1, 1 }, .horizon_tint = { 1, 1, 1 }, .ground_albedo = { 0.15f, 0.14f, 0.11f },
        .sun_tint = { 1, 1, 1 }, .sun_intensity = 1.0f, .ambient = 0.7f, .cloud_coverage = 0.35f, .cloud_scale = 1.0f,
        .cloud_speed = 4.0f, .cloud_direction = 30.0f,
    };
}

KlyVec3 kly_sky_sun_direction(const KlySkyDesc *d) {
    if (!(d->time_of_day >= 0.0f)) {
        KlyVec3 s = kly_v3_norm(d->sun_direction);
        return kly_v3_len2(s) > 0 ? s : kly_v3(0, 1, 0);
    }
    /* the day arc: east at 6 h, the noon sun at its elevation towards +Z,
     * west at 18 h, below the horizon at night */
    float t = (fmodf(d->time_of_day, 24.0f) - 6.0f) * (KLY_PI / 12.0f);
    float az = d->sun_azimuth * KLY_DEG2RAD, el = clampf(d->sun_elevation, 1.0f, 90.0f) * KLY_DEG2RAD;
    float ca = cosf(az), sa = sinf(az);
    KlyVec3 east = kly_v3(ca, 0.0f, -sa);
    KlyVec3 noon = kly_v3(sa * cosf(el), sinf(el), ca * cosf(el));
    return kly_v3_norm(kly_v3_add(kly_v3_scale(east, cosf(t)), kly_v3_scale(noon, sinf(t))));
}

/* ---- the shared sky function ---- */

/* Normalised Henyey-Greenstein-like lobe: 1 towards the sun. */
static float glow_lobe(float g, float mu) {
    float d = 1.0f + g * g - 2.0f * g * mu;
    return (1.0f - g) * (1.0f - g) * (1.0f - g) / (d * sqrtf(d));
}

/* The gradient, glow and ground (no clouds, no disc): sky_gradient in
 * lighting.slang. */
static KlyVec3 gradient(const KlySkyModel *m, KlyVec3 dir) {
    float h = fmaxf(dir.y, 0.0f);
    float t = powf(1.0f - h, m->haze);
    KlyVec3 c = kly_v3_lerp(m->zenith, m->horizon, t);
    float mu = kly_v3_dot(dir, m->sun_direction);
    c = kly_v3_scale(c, 0.85f + 0.15f * mu * mu);
    c = madd(c, m->glow, glow_lobe(m->glow_g, mu) * (0.35f + 0.65f * t));
    return kly_v3_lerp(c, m->ground, smooth(0.0f, 0.12f, -dir.y));
}

/* Value noise with a 256-cell period (the shader's sky_noise). */
static float hash2(int32_t x, int32_t y) {
    uint32_t h = (uint32_t)(x & 255) * 0x8da6b343u ^ (uint32_t)(y & 255) * 0xd8163841u;
    h = (h ^ (h >> 15)) * 0x2c1b3c6du;
    h = (h ^ (h >> 12)) * 0x297a2d39u;
    return (float)(h >> 8) / 16777216.0f;
}

static float vnoise(float px, float py) {
    float ix = floorf(px), iy = floorf(py), fx = px - ix, fy = py - iy;
    fx = fx * fx * fx * (fx * (fx * 6.0f - 15.0f) + 10.0f);
    fy = fy * fy * fy * (fy * (fy * 6.0f - 15.0f) + 10.0f);
    int32_t x = (int32_t)ix, y = (int32_t)iy;
    float a = hash2(x, y), b = hash2(x + 1, y), c = hash2(x, y + 1), d = hash2(x + 1, y + 1);
    return (a + (b - a) * fx) * (1.0f - fy) + (c + (d - c) * fx) * fy;
}

/* Two octaves (the shader's sky_fbm). */
static float fbm2(float px, float py) {
    return 0.65f * vnoise(px, py) + 0.35f * vnoise(px * 2.03f + 17.0f, py * 2.03f + 31.0f);
}

/* Cloud cover of a noise value for a coverage (the shader's sky_cover). */
static float cover(float n, float coverage) {
    float th = 0.78f - 0.56f * coverage;
    return smooth(th - 0.10f, th + 0.16f, n) * clampf(coverage * 4.0f, 0.0f, 1.0f);
}

/* Mean cover over the noise's period (clouds as the CPU sees them). */
static float mean_cover(float coverage) {
    if (coverage <= 0.0f) return 0.0f;
    double s = 0.0;
    const int n = 48;
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) s += cover(fbm2(((float)i + 0.37f) * (16.0f / n), ((float)j + 0.61f) * (16.0f / n)), coverage);
    return (float)(s / (n * n));
}

static KlyVec3 cpu_radiance(const KlySkyModel *m, KlyVec3 dir, float mean) {
    KlyVec3 c = gradient(m, dir);
    if (mean > 0.0f && dir.y > 0.0f) {
        /* the clouds' average colour over their average cover, faded to the horizon */
        KlyVec3 cl = kly_v3_lerp(m->cloud_shade, m->cloud_lit, 0.55f);
        c = kly_v3_lerp(c, cl, mean * smooth(0.0f, 0.2f, dir.y));
    }
    return c;
}

KlyVec3 kly_sky_radiance(const KlySkyModel *m, KlyVec3 dir) {
    return cpu_radiance(m, kly_v3_norm(dir), m->cloud_mean);
}

KlyVec3 kly_sky_ambient(const KlySkyModel *m, KlyVec3 n) {
    float x = n.x, y = n.y, z = n.z;
    float b[9] = { 1.0f, y, z, x, x * y, y * z, 3.0f * z * z - 1.0f, x * z, x * x - y * y };
    KlyVec3 r = kly_v3(0, 0, 0);
    for (int i = 0; i < 9; ++i) r = madd(r, m->sh[i], b[i]);
    return kly_v3_max(r, kly_v3(0, 0, 0));
}

/* ---- the model ---- */

/* The model's sun, gradient, glow and ground (no clouds, no ambient). */
static void sky_colours(const KlySkyDesc *d, KlySkyModel *m) {
    memset(m, 0, sizeof *m);
    KlyVec3 sun = kly_sky_sun_direction(d);
    float s = sun.y;
    float turb = clampf(d->turbidity > 0 ? d->turbidity : 2.5f, 1.0f, 10.0f);
    float cov = clampf(d->cloud_coverage, 0.0f, 1.0f);
    m->sun_direction = sun;

    /* sunlight through the air mass of its elevation (Kasten-Young), with
     * Rayleigh (blue), haze (grey) and a little ozone extinction */
    float el_deg = asinf(clampf(s, -1.0f, 1.0f)) * (180.0f / KLY_PI);
    float airmass = 1.0f / (fmaxf(s, 0.0f) + 0.50572f * powf(fmaxf(el_deg + 6.07995f, 0.5f), -1.6364f));
    airmass = fminf(airmass, 40.0f);
    KlyVec3 beta = kly_v3(0.040f + 0.010f * turb, 0.092f + 0.010f * turb, 0.215f + 0.011f * turb);
    KlyVec3 trans = v3exp(kly_v3_scale(beta, -airmass));
    float up = smooth(-0.035f, 0.06f, s);   /* the disc sinking below the horizon */
    float day = smooth(-0.22f, 0.25f, s);   /* daylight in the sky */
    float bright = smooth(-0.05f, 0.6f, s); /* how high the sun stands */
    float golden = (1.0f - smooth(0.03f, 0.42f, s)) * smooth(-0.2f, 0.0f, s);
    float dusk = smooth(-0.28f, -0.02f, s) * (1.0f - smooth(-0.02f, 0.12f, s));
    KlyVec3 tint = kly_v3_mul(d->sun_tint, v3s(d->sun_intensity));
    KlyVec3 warm = v3pow(trans, 0.75f); /* stylized: golden hour stays bright */
    m->sun_radiance = kly_v3_mul(kly_v3_scale(warm, 2.6f * up * (1.0f - 0.35f * cov * sqrtf(cov))), tint);
    m->sun_disc = kly_v3_mul(kly_v3_scale(trans, 30.0f * up), tint);
    m->sun_cos = cosf(1.1f * KLY_DEG2RAD);

    /* the gradient: a saturated but soft day blue, deeper towards dusk */
    KlyVec3 zenith = kly_v3_lerp(kly_v3(0.008f, 0.012f, 0.03f), kly_v3_scale(kly_v3(0.22f, 0.56f, 1.6f), 0.35f + 0.65f * bright), day);
    zenith = kly_v3_mul(zenith, kly_v3_lerp(v3s(1.0f), kly_v3(0.82f, 0.86f, 1.05f), golden));
    zenith = kly_v3_lerp(zenith, v3s(lum(zenith) * 1.1f), clampf((turb - 1.0f) / 14.0f, 0.0f, 0.6f));
    KlyVec3 hue = kly_v3_scale(trans, 1.0f / fmaxf(fmaxf(trans.x, trans.y), fmaxf(trans.z, 1e-4f)));
    KlyVec3 gold = kly_v3_mul(kly_v3_lerp(v3s(1.0f), hue, 0.85f), kly_v3(1.1f, 0.92f, 0.8f));
    KlyVec3 horizon_day = kly_v3_scale(kly_v3(1.0f, 1.08f, 1.18f), 0.45f + 0.55f * bright);
    KlyVec3 horizon = kly_v3_lerp(kly_v3(0.02f, 0.025f, 0.05f), kly_v3_lerp(horizon_day, gold, golden * 0.85f), day);
    horizon = madd(horizon, kly_v3(0.22f, 0.10f, 0.16f), dusk); /* the purple band after sunset */
    horizon = kly_v3_lerp(horizon, v3s(lum(horizon) * 1.05f), clampf(0.04f * turb, 0.0f, 0.4f));
    m->zenith = kly_v3_mul(zenith, d->zenith_tint);
    m->horizon = kly_v3_mul(horizon, d->horizon_tint);
    m->haze = 3.2f * 2.5f / (1.0f + 0.6f * turb);
    float glow_up = smooth(-0.12f, 0.05f, s);
    m->glow = kly_v3_mul(kly_v3_scale(v3pow(trans, 0.5f), (0.22f + 0.07f * turb) * glow_up * (1.0f + 1.6f * golden)), tint);
    m->glow_g = clampf(0.82f - 0.03f * turb, 0.4f, 0.9f);
    /* the ground below the horizon bounces sun and sky */
    KlyVec3 sky_avg = kly_v3_lerp(m->zenith, m->horizon, 0.55f);
    m->ground = kly_v3_mul(d->ground_albedo, madd(sky_avg, m->sun_radiance, fmaxf(s, 0.0f)));
}

/* Clouds, the ambient harmonics and the fog's colour of a model whose
 * colours are set. */
static void sky_finish(const KlySkyDesc *d, KlySkyModel *m) {
    float cov = clampf(d->cloud_coverage, 0.0f, 1.0f);
    /* clouds: white on the sun side, sky-blue grey in their shadow */
    m->cloud_coverage = cov;
    m->cloud_scale = d->cloud_scale > 0 ? d->cloud_scale : 1.0f;
    m->cloud_speed = d->cloud_speed;
    m->cloud_direction = d->cloud_direction;
    m->cloud_lit = madd(kly_v3_scale(kly_v3_lerp(m->zenith, m->horizon, 0.7f), 1.05f), m->sun_radiance, 0.5f);
    m->cloud_shade = madd(kly_v3_lerp(m->zenith, m->horizon, 0.65f), m->sun_radiance, 0.16f);
    m->cloud_mean = mean_cover(cov);
    m->cloud_shadows = clampf(d->cloud_shadows, 0.0f, 1.0f);

    /* diffuse ambient: the sky projected on second-order harmonics over a
     * fixed equal-area grid, cosine-convolved (Ramamoorthi & Hanrahan) and
     * expressed as what a white Lambertian surface reflects */
    enum { NY = 32, NP = 64 };
    double acc[9][3] = { { 0 } };
    for (int i = 0; i < NY; ++i) {
        float y = 1.0f - 2.0f * ((float)i + 0.5f) / NY, r = sqrtf(fmaxf(1.0f - y * y, 0.0f));
        for (int j = 0; j < NP; ++j) {
            float phi = 2.0f * KLY_PI * ((float)j + 0.5f) / NP;
            KlyVec3 dir = kly_v3(r * cosf(phi), y, r * sinf(phi));
            KlyVec3 l = cpu_radiance(m, dir, m->cloud_mean);
            float x = dir.x, z = dir.z;
            float b[9] = { 0.282095f, 0.488603f * y, 0.488603f * z, 0.488603f * x, 1.092548f * x * y, 1.092548f * y * z,
                           0.315392f * (3.0f * z * z - 1.0f), 1.092548f * x * z, 0.546274f * (x * x - y * y) };
            for (int k = 0; k < 9; ++k) {
                acc[k][0] += (double)(l.x * b[k]);
                acc[k][1] += (double)(l.y * b[k]);
                acc[k][2] += (double)(l.z * b[k]);
            }
        }
    }
    const float dw = 4.0f * KLY_PI / (NY * NP);
    /* band convolution / pi times each basis function's constant */
    const float band[9] = { 1.0f, 2.0f / 3.0f, 2.0f / 3.0f, 2.0f / 3.0f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f };
    const float cst[9] = { 0.282095f, 0.488603f, 0.488603f, 0.488603f, 1.092548f, 1.092548f, 0.315392f, 1.092548f, 0.546274f };
    float amb = d->ambient > 0 ? d->ambient : 0.0f;
    for (int k = 0; k < 9; ++k) {
        float f = dw * band[k] * cst[k] * amb;
        m->sh[k] = kly_v3((float)acc[k][0] * f, (float)acc[k][1] * f, (float)acc[k][2] * f);
    }
    /* the fog's ambient: the sky just above the horizon, all round */
    KlyVec3 fog = kly_v3(0, 0, 0);
    for (int j = 0; j < 16; ++j) {
        float phi = 2.0f * KLY_PI * ((float)j + 0.5f) / 16.0f;
        fog = madd(fog, cpu_radiance(m, kly_v3_norm(kly_v3(cosf(phi), 0.06f, sinf(phi))), m->cloud_mean), 1.0f / 16.0f);
    }
    m->fog = fog;
}

void kly_sky_model(const KlySkyDesc *d, KlySkyModel *m) {
    sky_colours(d, m);
    sky_finish(d, m);
}

/* ---- celestial skies ---- */

/* Light through the air mass of an elevation (sin s), as the model's sun:
 * the transmittance and how far the body has sunk under the horizon. */
static KlyVec3 air_transmittance(float s, float turb, float *up) {
    float el_deg = asinf(clampf(s, -1.0f, 1.0f)) * (180.0f / KLY_PI);
    float airmass = 1.0f / (fmaxf(s, 0.0f) + 0.50572f * powf(fmaxf(el_deg + 6.07995f, 0.5f), -1.6364f));
    airmass = fminf(airmass, 40.0f);
    KlyVec3 beta = kly_v3(0.040f + 0.010f * turb, 0.092f + 0.010f * turb, 0.215f + 0.011f * turb);
    *up = smooth(-0.035f, 0.06f, s);
    return v3exp(kly_v3_scale(beta, -airmass));
}

typedef struct CelLight {
    KlyVec3 dir, color;
    bool shadows;
} CelLight;

static void add_light(CelLight *v, uint32_t *n, uint32_t cap, KlyVec3 dir, KlyVec3 color, bool shadows) {
    if (lum(color) < 1e-6f) return;
    if (*n < cap) {
        v[(*n)++] = (CelLight){ dir, color, shadows };
        return;
    }
    /* full: replace the dimmest if brighter */
    uint32_t k = 0;
    for (uint32_t i = 1; i < cap; ++i)
        if (lum(v[i].color) < lum(v[k].color)) k = i;
    if (lum(color) > lum(v[k].color)) v[k] = (CelLight){ dir, color, shadows };
}

uint32_t kly_sky_celestial(const KlySkyDesc *base, const KlyCelestialDesc *cd, const KlyCelestialState *st, KlySkyModel *model,
                           KlySkyCelestial *sky, KlyVec3 *sun_direction, KlyVec3 *sun_color, KlyRenderSun *suns) {
    memset(sky, 0, sizeof *sky);
    float turb = clampf(base->turbidity > 0 ? base->turbidity : 2.5f, 1.0f, 10.0f);
    KlySkyDesc nd = *base;
    nd.time_of_day = -1.0f;
    nd.sun_direction = kly_v3(0, -1, 0);
    KlySkyModel night;
    sky_colours(&nd, &night);
    KlyVec3 zenith = night.zenith, horizon = night.horizon, lit_ground = kly_v3(0, 0, 0);
    KlySkyModel primary = night;
    float primary_lum = 0;
    CelLight lights[KLY_RENDER_MAX_SUNS + 1];
    uint32_t nl = 0;
    const float r_ref = 0.265f * KLY_DEG2RAD;
    uint32_t used_suns = 0;
    for (uint32_t i = 0; i < st->sun_count && i < st->body_count; ++i) {
        const KlyCelestialBody *b = &st->bodies[i];
        if (b->light <= 0 || used_suns >= 8) continue;
        used_suns++;
        KlySkyDesc sd = *base;
        sd.time_of_day = -1.0f;
        sd.sun_direction = b->direction;
        sd.sun_tint = kly_v3_mul(base->sun_tint, b->color);
        sd.sun_intensity = base->sun_intensity * b->light;
        KlySkyModel mi;
        sky_colours(&sd, &mi);
        /* the sky this sun lights, by how much light it gives */
        float w = sqrtf(fminf(b->light, 1.0f));
        zenith = kly_v3_add(zenith, kly_v3_scale(kly_v3_mul(kly_v3_sub(mi.zenith, night.zenith), b->color), w));
        horizon = kly_v3_add(horizon, kly_v3_scale(kly_v3_mul(kly_v3_sub(mi.horizon, night.horizon), b->color), w));
        lit_ground = madd(lit_ground, mi.sun_radiance, fmaxf(b->direction.y, 0.0f));
        if (lum(mi.sun_radiance) > primary_lum || i == 0) {
            if (lum(mi.sun_radiance) >= primary_lum) {
                primary = mi;
                primary_lum = lum(mi.sun_radiance);
            }
        }
        if (sky->body_count < KLY_SKY_MAX_BODIES && b->visible) {
            KlySkyBody *o = &sky->bodies[sky->body_count++];
            memset(o, 0, sizeof *o);
            o->kind = KLY_SKY_BODY_SUN;
            o->direction = b->direction;
            o->angular_radius = fmaxf(b->angular_radius, 1e-5f);
            float rr = r_ref / o->angular_radius;
            o->color = kly_v3_scale(mi.sun_disc, rr * rr);
            o->limb_darkening = b->limb_darkening;
            o->corona = b->corona;
            o->spots = b->spots;
            o->seed = b->seed;
            o->glow = mi.glow;
            o->glow_g = mi.glow_g;
            o->texture = o->shape = KLY_BINDLESS_NONE;
        }
        add_light(lights, &nl, KLY_RENDER_MAX_SUNS + 1, b->direction, mi.sun_radiance, b->shadows);
    }
    /* moons: lit by their lights, light the world by what they reflect */
    float moon_sky = 0;
    for (uint32_t i = st->sun_count; i < st->body_count; ++i) {
        const KlyCelestialBody *b = &st->bodies[i];
        if (!b->visible) continue;
        float up;
        KlyVec3 tr = air_transmittance(b->direction.y, turb, &up);
        KlyVec3 att = kly_v3_scale(tr, up);
        float cl = fmaxf(lum(b->color), 1e-4f);
        KlyVec3 rad = kly_v3_scale(kly_v3_mul(kly_v3_scale(b->color, 1.0f / cl), att), 2.6f * b->light * base->sun_intensity);
        add_light(lights, &nl, KLY_RENDER_MAX_SUNS + 1, b->direction, rad, true);
        moon_sky += lum(rad);
        if (sky->body_count >= KLY_SKY_MAX_BODIES) continue;
        KlySkyBody *o = &sky->bodies[sky->body_count++];
        memset(o, 0, sizeof *o);
        o->kind = KLY_SKY_BODY_MOON;
        o->direction = b->direction;
        o->angular_radius = fmaxf(b->angular_radius, 1e-5f);
        o->color = kly_v3_mul(b->color, att);
        o->axis_x = b->axis_x;
        o->axis_y = b->axis_y;
        o->axis_z = b->axis_z;
        o->light_direction = b->light_direction;
        o->light_color = kly_v3_scale(b->light_color, 2.6f * base->sun_intensity);
        o->light2_direction = b->light2_direction;
        o->light2_color = kly_v3_scale(b->light2_color, 2.6f * base->sun_intensity);
        o->texture = o->shape = KLY_BINDLESS_NONE;
        o->maria = cd && b->index < KLY_CELESTIAL_MAX_MOONS ? cd->moons[b->index].maria : 0;
        o->seed = b->seed;
    }
    /* moonlight brightens the night sky a little */
    KlyVec3 moon_blue = kly_v3_scale(kly_v3(0.22f, 0.56f, 1.6f), 0.35f * fminf(moon_sky, 1.0f) * 0.6f);
    zenith = kly_v3_add(zenith, kly_v3_mul(moon_blue, base->zenith_tint));
    horizon = kly_v3_add(horizon, kly_v3_mul(kly_v3_scale(moon_blue, 0.8f), base->horizon_tint));

    *model = primary;
    model->zenith = zenith;
    model->horizon = horizon;
    model->sun_disc = kly_v3(0, 0, 0); /* the bodies draw the discs */
    model->sun_cos = 1.0f;
    KlyVec3 sky_avg = kly_v3_lerp(zenith, horizon, 0.55f);
    model->ground = kly_v3_mul(base->ground_albedo, kly_v3_add(sky_avg, lit_ground));
    KlySkyDesc fd = *base;
    sky_finish(&fd, model);

    /* the lights, brightest first */
    for (uint32_t a = 1; a < nl; ++a) {
        CelLight t = lights[a];
        uint32_t b = a;
        while (b > 0 && lum(lights[b - 1].color) < lum(t.color)) {
            lights[b] = lights[b - 1];
            --b;
        }
        lights[b] = t;
    }
    if (nl) {
        *sun_direction = lights[0].dir;
        *sun_color = lights[0].color;
    } else {
        *sun_direction = kly_v3(0, 1, 0);
        *sun_color = kly_v3(0, 0, 0);
    }
    uint32_t ns = 0;
    for (uint32_t i = 1; i < nl && ns < KLY_RENDER_MAX_SUNS; ++i) suns[ns++] = (KlyRenderSun){ lights[i].dir, lights[i].color, lights[i].shadows };

    /* stars */
    if (cd) {
        sky->stars = cd->stars.kind;
        sky->star_brightness = cd->stars.brightness;
        sky->star_limit = cd->stars.magnitude_limit;
        sky->star_density = cd->stars.density;
        sky->twinkle = cd->stars.twinkle;
        sky->star_seed = cd->stars.seed;
    }
    for (int k = 0; k < 3; ++k) sky->star_rotation[k] = st->star_rotation[k];
    return ns;
}

/* ---- grading presets ---- */

void kly_render_grade_identity(KlyRenderGrade *g) {
    *g = (KlyRenderGrade){ .gamma = { 1, 1, 1 }, .gain = { 1, 1, 1 }, .saturation = 1.0f, .contrast = 1.0f,
                           .lut = KLY_BINDLESS_NONE, .lut_strength = 1.0f };
}

void kly_render_grade_default(KlyRenderGrade *g) {
    kly_render_grade_identity(g);
    g->lift = kly_v3(0.012f, 0.010f, 0.016f); /* soft, slightly cool shadows */
    g->gain = kly_v3(1.0f, 0.99f, 0.97f);
    g->saturation = 1.06f;
    g->contrast = 0.9f;
    g->temperature = 0.12f;
    g->tint = 0.02f;
}

/* ---- the world file's environment node ---- */

void kly_environment_default(KlyEnvironmentDesc *e) {
    memset(e, 0, sizeof *e);
    kly_celestial_default(&e->celestial);
    kly_sky_desc_default(&e->sky);
    e->grading = true;
    kly_render_grade_default(&e->grade);
}

static float prop_f(const KlyKdlNode *n, const char *key, float dflt) {
    return n ? (float)kly_kdl_as_float(kly_kdl_get_prop(n, key), dflt) : dflt;
}

static KlyVec3 child_v3(const KlyKdlNode *n, const char *name, KlyVec3 dflt) {
    const KlyKdlNode *c = n ? kly_kdl_child(n, name) : NULL;
    if (!c) return dflt;
    return kly_v3((float)kly_kdl_as_float(kly_kdl_get_arg(c, 0), dflt.x), (float)kly_kdl_as_float(kly_kdl_get_arg(c, 1), dflt.y),
                  (float)kly_kdl_as_float(kly_kdl_get_arg(c, 2), dflt.z));
}

void kly_environment_read(const KlyKdlNode *env, KlyEnvironmentDesc *e) {
    kly_environment_default(e);
    if (!env) return;
    const KlyKdlNode *fog = kly_kdl_child(env, "fog");
    if (fog) {
        e->fog.density = prop_f(fog, "density", 0);
        e->fog.height_falloff = prop_f(fog, "height_falloff", 0);
        e->fog.base_height = prop_f(fog, "base_height", 0);
        e->fog.anisotropy = prop_f(fog, "anisotropy", 0.6f);
        e->fog.distance = prop_f(fog, "distance", 0);
        e->fog.albedo = child_v3(fog, "albedo", kly_v3(0, 0, 0));
        e->fog.color = child_v3(fog, "color", kly_v3(0, 0, 0));
    }
    const KlyKdlNode *ex = kly_kdl_child(env, "exposure");
    if (ex) e->exposure = (float)kly_kdl_as_float(kly_kdl_get_arg(ex, 0), 0);
    const KlyKdlNode *sky = kly_kdl_child(env, "sky");
    if (sky) {
        KlySkyDesc *s = &e->sky;
        s->time_of_day = prop_f(sky, "time_of_day", s->time_of_day);
        s->sun_azimuth = prop_f(sky, "sun_azimuth", s->sun_azimuth);
        s->sun_elevation = prop_f(sky, "sun_elevation", s->sun_elevation);
        s->turbidity = prop_f(sky, "turbidity", s->turbidity);
        s->sun_intensity = prop_f(sky, "sun_intensity", s->sun_intensity);
        s->ambient = prop_f(sky, "ambient", s->ambient);
        s->sun_direction = child_v3(sky, "sun_direction", s->sun_direction);
        s->sun_tint = child_v3(sky, "sun_tint", s->sun_tint);
        s->zenith_tint = child_v3(sky, "zenith", s->zenith_tint);
        s->horizon_tint = child_v3(sky, "horizon", s->horizon_tint);
        s->ground_albedo = child_v3(sky, "ground", s->ground_albedo);
        const KlyKdlNode *cl = kly_kdl_child(sky, "clouds");
        if (cl) {
            s->cloud_coverage = prop_f(cl, "coverage", s->cloud_coverage);
            s->cloud_scale = prop_f(cl, "scale", s->cloud_scale);
            s->cloud_speed = prop_f(cl, "speed", s->cloud_speed);
            s->cloud_direction = prop_f(cl, "direction", s->cloud_direction);
            s->cloud_shadows = prop_f(cl, "shadows", s->cloud_shadows);
        }
    }
    const KlyKdlNode *cel = kly_kdl_child(env, "celestial");
    if (cel) kly_celestial_read(cel, &e->celestial);
    const KlyKdlNode *gr = kly_kdl_child(env, "grade");
    if (gr) {
        KlyRenderGrade *g = &e->grade;
        const char *preset = kly_kdl_as_str(kly_kdl_get_prop(gr, "preset"), "painterly");
        if (strcmp(preset, "neutral") == 0) kly_render_grade_identity(g);
        e->grading = !kly_kdl_as_bool(kly_kdl_get_prop(gr, "off"), false);
        g->saturation = prop_f(gr, "saturation", g->saturation);
        g->contrast = prop_f(gr, "contrast", g->contrast);
        g->temperature = prop_f(gr, "temperature", g->temperature);
        g->tint = prop_f(gr, "tint", g->tint);
        g->lut_strength = prop_f(gr, "lut_strength", g->lut_strength);
        e->grade_lut = kly_kdl_as_uint(kly_kdl_get_prop(gr, "lut"), 0);
        g->lift = child_v3(gr, "lift", g->lift);
        g->gamma = child_v3(gr, "gamma", g->gamma);
        g->gain = child_v3(gr, "gain", g->gain);
    }
}

/* The float as the shortest decimal that reads back as it (0.0035, not
 * 0.0035000001080334187). */
static double short_float(float v) {
    char buf[32];
    for (int p = 1; p <= 9; ++p) {
        snprintf(buf, sizeof buf, "%.*g", p, (double)v);
        if (strtof(buf, NULL) == v) return strtod(buf, NULL);
    }
    return (double)v;
}

static void put_f(KlyKdlDoc *d, KlyKdlNode *n, const char *key, float v) { kly_kdl_prop(d, n, key, kly_kdl_float(short_float(v))); }

static void put_v3(KlyKdlDoc *d, KlyKdlNode *parent, const char *name, KlyVec3 v) {
    KlyKdlNode *c = kly_kdl_add(d, parent, name);
    kly_kdl_arg(d, c, kly_kdl_float(short_float(v.x)));
    kly_kdl_arg(d, c, kly_kdl_float(short_float(v.y)));
    kly_kdl_arg(d, c, kly_kdl_float(short_float(v.z)));
}

KlyKdlNode *kly_environment_write(const KlyEnvironmentDesc *e, KlyKdlDoc *d, KlyKdlNode *parent) {
    KlyKdlNode *env = kly_kdl_add(d, parent, "environment");
    kly_kdl_arg(d, kly_kdl_add(d, env, "exposure"), kly_kdl_float(short_float(e->exposure)));
    if (e->fog.density > 0) {
        KlyKdlNode *fog = kly_kdl_add(d, env, "fog");
        put_f(d, fog, "density", e->fog.density);
        put_f(d, fog, "height_falloff", e->fog.height_falloff);
        put_f(d, fog, "base_height", e->fog.base_height);
        put_f(d, fog, "anisotropy", e->fog.anisotropy);
        put_f(d, fog, "distance", e->fog.distance);
        if (kly_v3_len2(e->fog.albedo) > 0) put_v3(d, fog, "albedo", e->fog.albedo);
        if (kly_v3_len2(e->fog.color) > 0) put_v3(d, fog, "color", e->fog.color);
    }
    const KlySkyDesc *s = &e->sky;
    KlyKdlNode *sky = kly_kdl_add(d, env, "sky");
    put_f(d, sky, "time_of_day", s->time_of_day);
    put_f(d, sky, "sun_azimuth", s->sun_azimuth);
    put_f(d, sky, "sun_elevation", s->sun_elevation);
    put_f(d, sky, "turbidity", s->turbidity);
    put_f(d, sky, "sun_intensity", s->sun_intensity);
    put_f(d, sky, "ambient", s->ambient);
    put_v3(d, sky, "sun_direction", s->sun_direction);
    put_v3(d, sky, "sun_tint", s->sun_tint);
    put_v3(d, sky, "zenith", s->zenith_tint);
    put_v3(d, sky, "horizon", s->horizon_tint);
    put_v3(d, sky, "ground", s->ground_albedo);
    KlyKdlNode *cl = kly_kdl_add(d, sky, "clouds");
    put_f(d, cl, "coverage", s->cloud_coverage);
    put_f(d, cl, "scale", s->cloud_scale);
    put_f(d, cl, "speed", s->cloud_speed);
    put_f(d, cl, "direction", s->cloud_direction);
    if (s->cloud_shadows > 0) put_f(d, cl, "shadows", s->cloud_shadows);
    const KlyRenderGrade *g = &e->grade;
    KlyKdlNode *gr = kly_kdl_add(d, env, "grade");
    kly_kdl_prop(d, gr, "preset", kly_kdl_str(d, "neutral")); /* every value follows */
    if (!e->grading) kly_kdl_prop(d, gr, "off", kly_kdl_bool(true));
    put_f(d, gr, "saturation", g->saturation);
    put_f(d, gr, "contrast", g->contrast);
    put_f(d, gr, "temperature", g->temperature);
    put_f(d, gr, "tint", g->tint);
    if (e->grade_lut) kly_kdl_prop(d, gr, "lut", kly_kdl_uint(e->grade_lut));
    put_f(d, gr, "lut_strength", g->lut_strength);
    put_v3(d, gr, "lift", g->lift);
    put_v3(d, gr, "gamma", g->gamma);
    put_v3(d, gr, "gain", g->gain);
    KlyCelestialDesc dflt;
    kly_celestial_default(&dflt);
    if (e->celestial.enabled || memcmp(&dflt, &e->celestial, sizeof dflt) != 0) kly_celestial_write(&e->celestial, d, env);
    return env;
}
