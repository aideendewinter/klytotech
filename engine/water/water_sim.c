/* Water and wind as pure functions: the wind field, the ocean's wave set
 * and its surface, the `wind` and `ocean` nodes, and the components.
 *
 * Noise is value noise on integer lattices: each lattice point's value is
 * an integer hash of the seed and its coordinates (water_hash), smoothed
 * with a quintic between points, in double. Nothing here keeps state, so
 * the same inputs give the same bits on every call and any thread. */
#include "kly/water.h"
#include "kly/kdl.h"
#include "kly/mem.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TWO_PI 6.283185307179586

KLY_COMPONENT_IMPL(KlyWater, KLY_WATER_FIELDS)
KLY_COMPONENT_IMPL(KlyBuoyancy, KLY_BUOYANCY_FIELDS)

void kly_water_register(KlyEcs *ecs) {
    if (!kly_component_lookup(ecs, "KlyWater")) kly_register(ecs, KlyWater);
    if (!kly_component_lookup(ecs, "KlyBuoyancy")) kly_register(ecs, KlyBuoyancy);
}

/* ---- noise ---- */

/* A 32-bit mix of a seed and three lattice coordinates; it must never
 * change (wind and wave phases are made from it). */
static uint32_t water_hash(uint32_t seed, int64_t x, int64_t y, int64_t z) {
    uint64_t h = (uint64_t)seed * 0x9e3779b97f4a7c15ull;
    h ^= (uint64_t)x * 0xbf58476d1ce4e5b9ull;
    h = (h ^ (h >> 31)) * 0x94d049bb133111ebull;
    h ^= (uint64_t)y * 0xd6e8feb86659fd93ull;
    h = (h ^ (h >> 29)) * 0xbf58476d1ce4e5b9ull;
    h ^= (uint64_t)z * 0x94d049bb133111ebull;
    h = (h ^ (h >> 32)) * 0xd6e8feb86659fd93ull;
    return (uint32_t)(h >> 32);
}

/* [-1, 1) */
static double lattice(uint32_t seed, int64_t x, int64_t y, int64_t z) {
    return (double)water_hash(seed, x, y, z) / 2147483648.0 - 1.0;
}

static double quintic(double t) { return t * t * t * (t * (t * 6.0 - 15.0) + 10.0); }

static double lerp_d(double a, double b, double t) { return a + (b - a) * t; }

static double noise1(uint32_t seed, double t) {
    double f = floor(t);
    int64_t i = (int64_t)f;
    return lerp_d(lattice(seed, i, 0, 0), lattice(seed, i + 1, 0, 0), quintic(t - f));
}

static double noise3(uint32_t seed, double x, double y, double z) {
    double fx = floor(x), fy = floor(y), fz = floor(z);
    int64_t ix = (int64_t)fx, iy = (int64_t)fy, iz = (int64_t)fz;
    double u = quintic(x - fx), v = quintic(y - fy), w = quintic(z - fz);
    double c[2][2];
    for (int k = 0; k < 2; ++k)
        for (int j = 0; j < 2; ++j)
            c[k][j] = lerp_d(lattice(seed, ix, iy + j, iz + k), lattice(seed, ix + 1, iy + j, iz + k), u);
    return lerp_d(lerp_d(c[0][0], c[0][1], v), lerp_d(c[1][0], c[1][1], v), w);
}

/* [0, 1) from a seed and an index (wave directions and phases). */
static double unit_hash(uint32_t seed, uint32_t i, uint32_t salt) { return (double)water_hash(seed, i, salt, 0x77u) / 4294967296.0; }

/* ---- wind ---- */

void kly_wind_default(KlyWindDesc *out) {
    *out = (KlyWindDesc){ .speed = 5.0f, .direction = 30.0f, .gusts = 0.35f, .gust_size = 40.0f, .variation = 0.3f,
                          .veer = 20.0f, .period = 600.0f, .seed = 1 };
}

KlyVec3 kly_wind_mean(const KlyWindDesc *w) {
    double a = (double)w->direction * (TWO_PI / 360.0);
    double s = w->speed > 0 ? w->speed : 0.0;
    return kly_v3((float)(kly_dcos(a) * s), 0.0f, (float)(kly_dsin(a) * s));
}

/* The weather's speed and direction (radians) at `time`. */
static void weather(const KlyWindDesc *w, double time, double *speed, double *dir) {
    double period = w->period > 1.0f ? w->period : 600.0;
    double t = time / period;
    double s = w->speed > 0 ? w->speed : 0.0;
    double var = KLY_CLAMP(w->variation, 0.0f, 1.0f);
    *speed = s * (1.0 + var * noise1(w->seed ^ 0x5e17u, t));
    if (*speed < 0) *speed = 0;
    *dir = ((double)w->direction + (double)w->veer * noise1(w->seed ^ 0xd17eu, t * 0.7 + 13.0)) * (TWO_PI / 360.0);
}

KlyVec3 kly_wind_weather(const KlyWindDesc *w, double time) {
    double s, a;
    weather(w, time, &s, &a);
    return kly_v3((float)(kly_dcos(a) * s), 0.0f, (float)(kly_dsin(a) * s));
}

KlyVec3 kly_wind_at(const KlyWindDesc *w, double time, double x, double z) {
    double s, a;
    weather(w, time, &s, &a);
    double dx = kly_dcos(a), dz = kly_dsin(a);
    double g = KLY_CLAMP(w->gusts, 0.0f, 1.0f);
    if (g > 0 && s > 0) {
        /* gust fronts travel with the mean wind and change as they go */
        double mean = w->speed > 0.5f ? w->speed : 0.5;
        double size = w->gust_size > 1.0f ? w->gust_size : 40.0;
        double ma = (double)w->direction * (TWO_PI / 360.0);
        double mx = kly_dcos(ma), mz = kly_dsin(ma);
        double along = (x * mx + z * mz - mean * time) / size, across = (z * mx - x * mz) / (size * 1.6);
        double evolve = time * mean / (size * 4.0);
        double n = noise3(w->seed ^ 0x6057u, along, across, evolve) * 0.7 +
                   noise3(w->seed ^ 0x6058u, along * 2.1 + 5.3, across * 2.1 - 1.7, evolve * 1.9) * 0.3;
        double f = 1.0 + g * (n * 1.6);
        s *= f > 0 ? f : 0.0;
    }
    return kly_v3((float)(dx * s), 0.0f, (float)(dz * s));
}

/* ---- KDL helpers ---- */

static float pf(const KlyKdlNode *n, const char *k, float dflt) { return (float)kly_kdl_as_float(kly_kdl_get_prop(n, k), dflt); }
static double pd(const KlyKdlNode *n, const char *k, double dflt) { return kly_kdl_as_float(kly_kdl_get_prop(n, k), dflt); }
static uint32_t pu(const KlyKdlNode *n, const char *k, uint32_t dflt) { return (uint32_t)kly_kdl_as_uint(kly_kdl_get_prop(n, k), dflt); }
static bool pb(const KlyKdlNode *n, const char *k, bool dflt) { return kly_kdl_as_bool(kly_kdl_get_prop(n, k), dflt); }

static KlyVec3 cv3(const KlyKdlNode *n, KlyVec3 dflt) {
    if (!n) return dflt;
    return kly_v3((float)kly_kdl_as_float(kly_kdl_get_arg(n, 0), dflt.x), (float)kly_kdl_as_float(kly_kdl_get_arg(n, 1), dflt.y),
                  (float)kly_kdl_as_float(kly_kdl_get_arg(n, 2), dflt.z));
}

/* The shortest decimal that reads back as the float. */
static double short_float(float v) {
    char buf[32];
    for (int p = 1; p <= 9; ++p) {
        snprintf(buf, sizeof buf, "%.*g", p, (double)v);
        if (strtof(buf, NULL) == v) return strtod(buf, NULL);
    }
    return (double)v;
}

static void wf(KlyKdlDoc *doc, KlyKdlNode *n, const char *k, float v) { kly_kdl_prop(doc, n, k, kly_kdl_float(short_float(v))); }
static void wd(KlyKdlDoc *doc, KlyKdlNode *n, const char *k, double v) { kly_kdl_prop(doc, n, k, kly_kdl_float(v)); }
static void wu(KlyKdlDoc *doc, KlyKdlNode *n, const char *k, uint64_t v) { kly_kdl_prop(doc, n, k, kly_kdl_uint(v)); }
static void wv3(KlyKdlDoc *doc, KlyKdlNode *parent, const char *name, KlyVec3 v) {
    KlyKdlNode *c = kly_kdl_add(doc, parent, name);
    kly_kdl_arg(doc, c, kly_kdl_float(short_float(v.x)));
    kly_kdl_arg(doc, c, kly_kdl_float(short_float(v.y)));
    kly_kdl_arg(doc, c, kly_kdl_float(short_float(v.z)));
}

void kly_wind_read(const KlyKdlNode *n, KlyWindDesc *out) {
    kly_wind_default(out);
    if (!n) return;
    out->speed = pf(n, "speed", out->speed);
    out->direction = pf(n, "direction", out->direction);
    out->gusts = pf(n, "gusts", out->gusts);
    out->gust_size = pf(n, "gust_size", out->gust_size);
    out->variation = pf(n, "variation", out->variation);
    out->veer = pf(n, "veer", out->veer);
    out->period = pf(n, "period", out->period);
    out->seed = pu(n, "seed", out->seed);
}

KlyKdlNode *kly_wind_write(const KlyWindDesc *w, KlyKdlDoc *doc, KlyKdlNode *parent) {
    KlyKdlNode *n = kly_kdl_add(doc, parent, "wind");
    wf(doc, n, "speed", w->speed);
    wf(doc, n, "direction", w->direction);
    wf(doc, n, "gusts", w->gusts);
    wf(doc, n, "gust_size", w->gust_size);
    wf(doc, n, "variation", w->variation);
    wf(doc, n, "veer", w->veer);
    wf(doc, n, "period", w->period);
    wu(doc, n, "seed", w->seed);
    return n;
}

/* ---- looks ---- */

void kly_water_look_default(KlyWaterLook *out) {
    *out = (KlyWaterLook){ .shallow_color = { 0.10f, 0.42f, 0.42f }, .deep_color = { 0.01f, 0.07f, 0.10f }, .clarity = 6.0f,
                           .foam = 0.6f, .shore_foam = 1.2f, .refraction = 0.5f, .ripples = 0.5f };
}

static bool zero3(KlyVec3 v) { return v.x == 0 && v.y == 0 && v.z == 0; }

void kly_water_volume_look(const KlyWater *w, KlyWaterLook *out) {
    kly_water_look_default(out);
    out->shore_foam = 0.4f;
    out->foam = 0.0f;
    out->clarity = 3.0f;
    out->ripples = 0.4f;
    if (!w) return;
    if (!zero3(w->shallow_color)) out->shallow_color = w->shallow_color;
    if (!zero3(w->deep_color)) out->deep_color = w->deep_color;
    if (w->clarity > 0) out->clarity = w->clarity;
    if (w->foam > 0) out->foam = w->foam;
    if (w->shore_foam > 0) out->shore_foam = w->shore_foam;
    if (w->refraction > 0) out->refraction = w->refraction;
    if (w->ripples > 0) out->ripples = w->ripples;
}

float kly_water_volume_density(const KlyWater *w) { return w && w->density > 0 ? w->density : 1000.0f; }

/* ---- the ocean ---- */

void kly_ocean_default(KlyOceanDesc *out) {
    memset(out, 0, sizeof *out);
    out->tides = true;
    out->wave_scale = 1.0f;
    out->choppiness = 0.6f;
    out->spread = 45.0f;
    out->wave_count = 8;
    out->seed = 1;
    out->density = 1025.0f;
    kly_water_look_default(&out->look);
}

void kly_ocean_read(const KlyKdlNode *n, KlyOceanDesc *out) {
    kly_ocean_default(out);
    if (!n) return;
    out->enabled = !pb(n, "off", false);
    out->level = pd(n, "level", out->level);
    out->tides = pb(n, "tides", out->tides);
    out->wave_scale = pf(n, "wave_scale", out->wave_scale);
    out->wave_length = pf(n, "wave_length", out->wave_length);
    out->choppiness = pf(n, "choppiness", out->choppiness);
    out->spread = pf(n, "spread", out->spread);
    out->wave_count = pu(n, "waves", out->wave_count);
    out->seed = pu(n, "seed", out->seed);
    out->density = pf(n, "density", out->density);
    const KlyKdlNode *ta = kly_kdl_child(n, "tide_at");
    if (ta) {
        out->tide_x = kly_kdl_as_float(kly_kdl_get_arg(ta, 0), out->tide_x);
        out->tide_z = kly_kdl_as_float(kly_kdl_get_arg(ta, 1), out->tide_z);
    }
    const KlyKdlNode *lk = kly_kdl_child(n, "look");
    if (lk) {
        KlyWaterLook *l = &out->look;
        l->clarity = pf(lk, "clarity", l->clarity);
        l->foam = pf(lk, "foam", l->foam);
        l->shore_foam = pf(lk, "shore_foam", l->shore_foam);
        l->refraction = pf(lk, "refraction", l->refraction);
        l->ripples = pf(lk, "ripples", l->ripples);
        l->shallow_color = cv3(kly_kdl_child(lk, "shallow"), l->shallow_color);
        l->deep_color = cv3(kly_kdl_child(lk, "deep"), l->deep_color);
    }
}

KlyKdlNode *kly_ocean_write(const KlyOceanDesc *o, KlyKdlDoc *doc, KlyKdlNode *parent) {
    KlyKdlNode *n = kly_kdl_add(doc, parent, "ocean");
    if (!o->enabled) kly_kdl_prop(doc, n, "off", kly_kdl_bool(true));
    wd(doc, n, "level", o->level);
    kly_kdl_prop(doc, n, "tides", kly_kdl_bool(o->tides));
    wf(doc, n, "wave_scale", o->wave_scale);
    wf(doc, n, "wave_length", o->wave_length);
    wf(doc, n, "choppiness", o->choppiness);
    wf(doc, n, "spread", o->spread);
    wu(doc, n, "waves", o->wave_count);
    wu(doc, n, "seed", o->seed);
    wf(doc, n, "density", o->density);
    KlyKdlNode *ta = kly_kdl_add(doc, n, "tide_at");
    kly_kdl_arg(doc, ta, kly_kdl_float(o->tide_x));
    kly_kdl_arg(doc, ta, kly_kdl_float(o->tide_z));
    const KlyWaterLook *l = &o->look;
    KlyKdlNode *lk = kly_kdl_add(doc, n, "look");
    wf(doc, lk, "clarity", l->clarity);
    wf(doc, lk, "foam", l->foam);
    wf(doc, lk, "shore_foam", l->shore_foam);
    wf(doc, lk, "refraction", l->refraction);
    wf(doc, lk, "ripples", l->ripples);
    wv3(doc, lk, "shallow", l->shallow_color);
    wv3(doc, lk, "deep", l->deep_color);
    return n;
}

/* ---- waves ---- */

void kly_ocean_waves(const KlyOceanDesc *o, const KlyWindDesc *w, KlyWaveSet *out) {
    memset(out, 0, sizeof *out);
    uint32_t n = o->wave_count ? KLY_MIN(o->wave_count, KLY_OCEAN_MAX_WAVES) : 8u;
    double g = KLY_WATER_GRAVITY;
    double u = w && w->speed > 0.5f ? w->speed : 0.5;
    /* the peak of a fully developed sea (Pierson-Moskowitz): omega_p =
     * 0.877 g / U, its significant height 0.21 U^2 / g, about L / 39 */
    double peak = o->wave_length > 0 ? o->wave_length : TWO_PI * u * u / (0.877 * 0.877 * g);
    peak = KLY_CLAMP(peak, 0.5, 600.0);
    double hs = 0.0257 * peak * (o->wave_scale > 0 ? o->wave_scale : 0.0);
    double base = w ? (double)w->direction : 0.0;
    double spread = KLY_CLAMP(o->spread, 0.0f, 180.0f);
    double chop = KLY_CLAMP(o->choppiness, 0.0f, 1.0f);
    double raw[KLY_OCEAN_MAX_WAVES], sum = 0;
    double len = peak;
    for (uint32_t i = 0; i < n; ++i) {
        /* each shorter wave a little flatter than a constant steepness would make it */
        raw[i] = len * kly_dpow(len / peak, 0.25);
        sum += raw[i] * raw[i];
        double a = (base + spread * (unit_hash(o->seed, i, 1) * 2.0 - 1.0) * (i == 0 ? 0.25 : 1.0)) * (TWO_PI / 360.0);
        KlyWave *wv = &out->waves[i];
        wv->dir_x = (float)kly_dcos(a);
        wv->dir_z = (float)kly_dsin(a);
        wv->k = (float)(TWO_PI / len);
        wv->omega = (float)sqrt(g * TWO_PI / len);
        wv->phase = (float)(unit_hash(o->seed, i, 2) * TWO_PI);
        len *= 0.68 + 0.08 * unit_hash(o->seed, i, 3);
    }
    /* Hs = 4 sqrt(sum a^2 / 2) */
    double scale = sum > 0 ? hs / (4.0 * sqrt(sum * 0.5)) : 0.0;
    float total = 0;
    for (uint32_t i = 0; i < n; ++i) {
        KlyWave *wv = &out->waves[i];
        wv->amplitude = (float)(raw[i] * scale);
        double ka = (double)wv->k * wv->amplitude;
        wv->steepness = ka > 1e-9 ? (float)(chop / (ka * n)) : 0.0f;
        total += wv->amplitude;
    }
    out->count = n;
    out->height = (float)hs;
    out->max_height = total;
}

static double theta(const KlyWave *w, double time, double x, double z) {
    return (double)w->k * ((double)w->dir_x * x + (double)w->dir_z * z) - (double)w->omega * time + (double)w->phase;
}

/* The undisplaced point whose Gerstner crest lands on (x, z). */
static void undisplace(const KlyWaveSet *ws, double time, double x, double z, double *x0, double *z0) {
    double px = x, pz = z;
    for (int it = 0; it < 4; ++it) {
        double dx = 0, dz = 0;
        for (uint32_t i = 0; i < ws->count; ++i) {
            const KlyWave *w = &ws->waves[i];
            double c = kly_dcos(theta(w, time, px, pz)) * (double)w->steepness * (double)w->amplitude;
            dx += c * w->dir_x;
            dz += c * w->dir_z;
        }
        px = x - dx;
        pz = z - dz;
    }
    *x0 = px;
    *z0 = pz;
}

float kly_waves_height(const KlyWaveSet *ws, double time, double x, double z) {
    if (!ws || !ws->count) return 0.0f;
    double x0, z0;
    undisplace(ws, time, x, z, &x0, &z0);
    double h = 0;
    for (uint32_t i = 0; i < ws->count; ++i) h += (double)ws->waves[i].amplitude * kly_dsin(theta(&ws->waves[i], time, x0, z0));
    return (float)h;
}

void kly_waves_sample(const KlyWaveSet *ws, double time, double x, double z, KlyWaterSample *out) {
    *out = (KlyWaterSample){ .normal = { 0, 1, 0 } };
    if (!ws || !ws->count) return;
    double x0, z0;
    undisplace(ws, time, x, z, &x0, &z0);
    double h = 0, nx = 0, ny = 1, nz = 0, vx = 0, vy = 0, vz = 0;
    for (uint32_t i = 0; i < ws->count; ++i) {
        const KlyWave *w = &ws->waves[i];
        double th = theta(w, time, x0, z0), s = kly_dsin(th), c = kly_dcos(th);
        double a = w->amplitude, q = w->steepness, wa = (double)w->k * a, om = w->omega;
        h += a * s;
        nx -= w->dir_x * wa * c;
        nz -= w->dir_z * wa * c;
        ny -= q * wa * s;
        vx += q * a * om * w->dir_x * s;
        vz += q * a * om * w->dir_z * s;
        vy -= a * om * c;
    }
    double len = sqrt(nx * nx + ny * ny + nz * nz);
    out->height = (float)h;
    out->normal = len > 0 ? kly_v3((float)(nx / len), (float)(ny / len), (float)(nz / len)) : kly_v3(0, 1, 0);
    out->velocity = kly_v3((float)vx, (float)vy, (float)vz);
    double fold = 1.0 - ny; /* 0 flat, up to the choppiness at a sharp crest */
    out->crest = (float)KLY_CLAMP(fold, 0.0, 1.0);
}

uint64_t kly_waves_hash(const KlyWaveSet *ws) {
    uint64_t h = kly_hash_bytes(&ws->count, sizeof ws->count, 0x0ce4u);
    for (uint32_t i = 0; i < ws->count && i < KLY_OCEAN_MAX_WAVES; ++i) h = kly_hash_bytes(&ws->waves[i], sizeof ws->waves[i], h);
    return h;
}
