/* The runtime's water (runtime_water.c): each world's wind and ocean, the
 * sea level this tick, its water volumes, buoyancy and the water queries
 * characters and scripts make. Kept out of runtime_internal.h so the
 * render files don't see the ECS through kly/water.h. */
#ifndef KLY_RUNTIME_WATER_H
#define KLY_RUNTIME_WATER_H

#include "kly/celestial.h"
#include "kly/water.h"

#include "runtime_internal.h"

typedef struct RtWaterVolume {
    uint64_t guid;
    KlyDVec3 top;             /* centre of its surface (world metres) */
    float half_x, half_z;     /* the surface's half size */
    float depth;              /* metres below the surface */
    float cos_yaw, sin_yaw;   /* its local +X in world xz */
    float density;
    KlyWaterLook look;
} RtWaterVolume;

struct RtWaterWorld {
    bool has_wind;            /* the world has a `wind` node (foliage and hair follow it) */
    KlyWindDesc wind;
    KlyOceanDesc ocean;
    KlyWaveSet waves;
    bool has_celestial;       /* environment > celestial is on: the tide comes from it */
    KlyCelestialDesc celestial;
    uint64_t level_tick;      /* tick + 1 the level was measured at (0: never) */
    double level;             /* the sea level (world Y) this tick: mean plus tide */
    uint64_t volumes_tick;    /* tick + 1 the volumes were collected at */
    KlyVec(RtWaterVolume) volumes; /* sorted by GUID */
};

/* Reads a world's wind, ocean and celestial settings (at its creation and
 * when set live). */
void rt_water_world_load(KlyRuntime *rt, RtWorld *rw);
void rt_water_world_free(RtWorld *rw);
/* After register_start: KlyWater and KlyBuoyancy, the queries and the
 * buoyancy system. */
void rt_water_init(KlyRuntime *rt);
void rt_water_fini(KlyRuntime *rt);

/* The sea level of a world this tick (measured once a tick). */
double rt_water_level(KlyRuntime *rt, RtWorld *rw);
/* What a world point is in (world metres; NONE without water). */
void rt_water_at(KlyRuntime *rt, RtWorld *rw, KlyDVec3 p, KlyWaterInfo *out);

#endif
