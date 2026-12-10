/* Klytotech — water's plain types, shared by the simulation (kly/water.h)
 * and the renderer (kly/water_render.h), which can't include the ECS. */
#ifndef KLY_WATER_TYPES_H
#define KLY_WATER_TYPES_H

#include "base.h"
#include "math.h"

KLY_EXTERN_C_BEGIN

#define KLY_OCEAN_MAX_WAVES 12u

/* How water looks (the ocean and volumes alike). */
typedef struct KlyWaterLook {
    KlyVec3 shallow_color; /* linear: water seen over a near bottom */
    KlyVec3 deep_color;    /* linear: light scattered back by deep water */
    float clarity;         /* metres light travels before most of it is gone (0 = 6) */
    float foam;            /* 0..1: foam on wave crests */
    float shore_foam;      /* metres: band of foam where the water is this shallow (0 = none) */
    float refraction;      /* 0..1: how much the surface bends what is below it */
    float ripples;         /* 0..1: small rendered ripples (no effect on physics) */
} KlyWaterLook;

/* One Gerstner wave: a crest line travelling along (dir_x, dir_z) with
 * wavenumber k (2 pi / length), angular frequency omega (deep water:
 * sqrt(g k)), amplitude (m), steepness (Q: horizontal pull of the crests,
 * Q k amplitude <= 1 / count) and phase at the origin at time 0. */
typedef struct KlyWave {
    float dir_x, dir_z;
    float k, omega;
    float amplitude, steepness;
    float phase;
} KlyWave;

typedef struct KlyWaveSet {
    uint32_t count;
    KlyWave waves[KLY_OCEAN_MAX_WAVES];
    float height;         /* significant wave height (m): four times the surface's standard deviation */
    float max_height;     /* highest crest above the level (sum of amplitudes) */
} KlyWaveSet;

/* The water surface over (x, z) at `time`: height above the level, the
 * surface normal and the water's velocity there (orbital motion). The
 * Gerstner surface moves points sideways, so the point whose crest lands
 * on (x, z) is found by fixed-point iteration (a fixed number of steps). */
typedef struct KlyWaterSample {
    float height;
    KlyVec3 normal;
    KlyVec3 velocity;
    float crest;          /* 0..1: how folded the surface is (crest foam) */
} KlyWaterSample;
void kly_waves_sample(const KlyWaveSet *ws, double time, double x, double z, KlyWaterSample *out);
/* Just the height (the same number kly_waves_sample gives). */
float kly_waves_height(const KlyWaveSet *ws, double time, double x, double z);
/* A digest of a wave set (determinism tests). */
uint64_t kly_waves_hash(const KlyWaveSet *ws);

/* ---- what the renderer draws (kly/water_render.h) ---- */

#define KLY_WATER_MAX_BODIES 32u

/* A water volume this frame. */
typedef struct KlyWaterBodyView {
    KlyVec3 center;       /* camera-relative centre of its surface */
    float half_x, half_z; /* the surface's half size */
    float yaw;            /* radians about +Y */
    float depth;          /* metres the volume reaches below its surface */
    KlyWaterLook look;
} KlyWaterBodyView;

typedef struct KlyWaterView {
    KlyDVec3 camera;      /* the camera's world position (metres) */
    double time;          /* seconds: the waves' time (the simulation's) */
    float far;            /* the view's far distance (0 = 4000 m) */
    bool ocean;
    double ocean_level;   /* world Y of the sea level now (mean and tide) */
    KlyWaveSet waves;
    KlyWaterLook ocean_look;
    KlyVec3 wind;         /* the wind (ripples drift with it; 0 = still) */
    const KlyWaterBodyView *bodies;
    uint32_t body_count;  /* the first KLY_WATER_MAX_BODIES are drawn */
} KlyWaterView;

KLY_EXTERN_C_END

#endif
