/* Klytotech — water and wind: the wind of a world, its ocean (waves on a
 * tide-driven sea level), still water volumes (ponds, lakes) and bodies
 * that float in them.
 *
 *   wind         one field per world (the `wind` node of its .kworld): a
 *                mean speed and direction, gusts rolling along it (seeded
 *                noise of position and time) and the weather turning and
 *                strengthening it over minutes (seeded noise of time).
 *                kly_wind_at is a pure function of (desc, time, x, z):
 *                foliage sway, hair and scripts read it; waves follow the
 *                mean wind only (so they never jump).
 *   ocean        an endless sea (the `ocean` node): its mean level, the
 *                tide (kly_celestial_tide, measured once per tick at one
 *                place of the world) and a sum of Gerstner waves built from
 *                the mean wind and a seed (kly_ocean_waves). The surface at
 *                a point is kly_waves_sample of (time, x, z) plus the level:
 *                rendering, buoyancy, swimming and scripts all read it.
 *   volumes      KlyWater: a box whose top is a still water surface with
 *                its own level (ponds, pools, lakes; no tide, no waves,
 *                only rendered ripples). Inside the box is water.
 *   buoyancy     KlyBuoyancy on a dynamic rigid body: a grid of sample
 *                cells over its collider (kly_buoyancy_compute) gets the
 *                weight of the water each displaces, drag against the
 *                water's motion and an angular drag, so bodies float at
 *                the draft their density gives, pitch and roll on waves
 *                and sink when denser than the water.
 *
 * Key rules:
 * - Deterministic: wind, waves and buoyancy are pure functions of their
 *   inputs, evaluated in a fixed order in double (positions, time, phases)
 *   and float; noise comes from integer hashes of the seed and lattice
 *   cells, never from a generator's state.
 * - Time is simulated seconds (tick x dt). Positions are world metres
 *   (+Y up); the wind is horizontal.
 * - No allocation: descs and wave sets are plain values. */
#ifndef KLY_WATER_H
#define KLY_WATER_H

#include "base.h"
#include "ecs.h"
#include "math.h"
#include "water_types.h"

KLY_EXTERN_C_BEGIN

struct KlyKdlDoc;
struct KlyKdlNode;

#define KLY_WATER_GRAVITY 9.81f

/* ---- wind ---------------------------------------------------------------------------- */

typedef struct KlyWindDesc {
    float speed;      /* m/s, the mean wind (default 5) */
    float direction;  /* degrees about +Y the wind blows towards: 0 = +X, 90 = +Z (default 30) */
    float gusts;      /* 0..1: gusts add up to this fraction of the speed (default 0.35) */
    float gust_size;  /* metres across a gust (default 40) */
    float variation;  /* 0..1: the weather raises and lowers the speed by up to this fraction (default 0.3) */
    float veer;       /* degrees the weather turns the direction either way (default 20) */
    float period;     /* seconds over which the weather changes (default 600) */
    uint32_t seed;
} KlyWindDesc;

void kly_wind_default(KlyWindDesc *out);
/* The wind at (x, z) (world metres) at `time` (simulated seconds):
 * horizontal velocity in m/s (y = 0). */
KlyVec3 kly_wind_at(const KlyWindDesc *w, double time, double x, double z);
/* The weather alone (no gusts): the same everywhere. */
KlyVec3 kly_wind_weather(const KlyWindDesc *w, double time);
/* The mean wind (speed along the direction), what waves are built from. */
KlyVec3 kly_wind_mean(const KlyWindDesc *w);

/* The `wind` node of a world (.kworld extras):
 *   wind speed=5 direction=30 gusts=0.35 gust_size=40 variation=0.3 veer=20 period=600 seed=1
 * Reading starts from the defaults (NULL node: the defaults); writing
 * appends a node that reads back as the same desc. */
void kly_wind_read(const struct KlyKdlNode *n, KlyWindDesc *out);
struct KlyKdlNode *kly_wind_write(const KlyWindDesc *w, struct KlyKdlDoc *doc, struct KlyKdlNode *parent);

void kly_water_look_default(KlyWaterLook *out);

/* ---- the ocean ---------------------------------------------------------------------------- */

typedef struct KlyOceanDesc {
    bool enabled;
    double level;         /* metres: the mean sea level (world Y) */
    bool tides;           /* the sea level follows the celestial tide (default on) */
    double tide_x, tide_z; /* where the tide is measured (world metres) */
    float wave_scale;     /* multiplies the wind's wave height (default 1; 0 = a flat sea) */
    float wave_length;    /* metres of the longest wave (0 = from the wind) */
    float choppiness;     /* 0..1: sharp crests and flat troughs (default 0.6) */
    float spread;         /* degrees waves fan out from the wind (default 45) */
    uint32_t wave_count;  /* 1..KLY_OCEAN_MAX_WAVES (default 8) */
    uint32_t seed;
    float density;        /* kg/m3 (default 1025, sea water) */
    KlyWaterLook look;
} KlyOceanDesc;

void kly_ocean_default(KlyOceanDesc *out);

/* The `ocean` node of a world (.kworld extras):
 *   ocean level=0 tides=#true wave_scale=1 wave_length=0 choppiness=0.6 spread=45 waves=8 seed=1 density=1025 {
 *       tide_at 0 0
 *       look clarity=6 foam=0.6 shore_foam=1.2 refraction=0.5 ripples=0.5 {
 *           shallow 0.1 0.42 0.42
 *           deep 0.01 0.07 0.1
 *       }
 *   }
 * `off=#true` keeps the settings with the ocean turned off. Reading starts
 * from the defaults and enables the ocean (NULL node: disabled defaults). */
void kly_ocean_read(const struct KlyKdlNode *n, KlyOceanDesc *out);
struct KlyKdlNode *kly_ocean_write(const KlyOceanDesc *o, struct KlyKdlDoc *doc, struct KlyKdlNode *parent);

/* The waves of an ocean under a wind (its mean: speed and direction): the
 * longest from the wind speed (or wave_length), the rest shorter in a
 * fixed ratio, directions fanned by `spread` around the wind's, heights
 * from a Pierson-Moskowitz-like spectrum scaled by wave_scale, phases from
 * the seed. A pure function. */
void kly_ocean_waves(const KlyOceanDesc *o, const KlyWindDesc *w, KlyWaveSet *out);

/* ---- water at a point ---------------------------------------------------------------------- */

typedef enum KlyWaterKind {
    KLY_WATER_NONE,
    KLY_WATER_OCEAN,
    KLY_WATER_VOLUME,
} KlyWaterKind;

/* What a point is in (kly_runtime_water_at, scripts' kly_water_at). */
typedef struct KlyWaterInfo {
    uint32_t kind;        /* KlyWaterKind; NONE: no water above or around the point */
    bool in_water;        /* below the surface */
    float depth;          /* metres below the surface (negative: above it) */
    double surface;       /* the surface's height (world Y) over the point */
    KlyVec3 normal;       /* the surface's normal there */
    KlyVec3 velocity;     /* the water's velocity there (m/s) */
    float density;        /* kg/m3 */
    uint64_t volume;      /* VOLUME: the KlyWater entity's GUID */
} KlyWaterInfo;

/* ---- components --------------------------------------------------------------------------- */

/* A water volume: the box `half_extents` round the entity (turned by its
 * yaw; pitch and roll are ignored) is water up to its top, a still surface
 * at the entity's height plus half_extents.y. Inside the box, bodies float
 * and characters wade and swim; outside it, nothing. The look's colours
 * and clarity shade it like the ocean (0 = the defaults). */
#define KLY_WATER_FIELDS(F)                                          \
    F(KlyVec3, half_extents, KLY_UNITS("m") KLY_HALF_EXTENTS)        \
    F(KlyVec3, shallow_color, KLY_COLOR)                             \
    F(KlyVec3, deep_color, KLY_COLOR)                                \
    F(float, clarity, KLY_RANGE(0.0, 1000.0) KLY_UNITS("m"))         \
    F(float, foam, KLY_RANGE(0.0, 1.0))                              \
    F(float, shore_foam, KLY_RANGE(0.0, 10.0) KLY_UNITS("m"))        \
    F(float, refraction, KLY_RANGE(0.0, 1.0))                        \
    F(float, ripples, KLY_RANGE(0.0, 1.0))                           \
    F(float, density, KLY_RANGE(0.0, 20000.0) KLY_UNITS("kg/m3"))
KLY_COMPONENT(KlyWater, KLY_WATER_FIELDS)

/* Floating: on an entity with a dynamic KlyRigidBody and a KlyCollider.
 * The collider's bounds are cut into sample cells (`resolution` along the
 * longest side, 0 = 4; spheres, capsules and cylinders keep the cells
 * inside their shape); each pushes up with the weight of the water it
 * displaces, so a body floats when it is lighter than the water it could
 * displace (its mass against volume x the water's density) and sinks when
 * it is heavier. `volume` overrides the collider's (m3, 0 = the collider's;
 * a hollow hull floats higher with a larger one). `drag` slows the body
 * against the water (per second, 0 = 1) and `angular_drag` its turning
 * (0 = 0.5). `submerged` is written every tick: the fraction under water. */
#define KLY_BUOYANCY_FIELDS(F)                                       \
    F(float, volume, KLY_RANGE(0.0, 1e9) KLY_UNITS("m3"))            \
    F(float, drag, KLY_RANGE(0.0, 100.0) KLY_UNITS("1/s"))           \
    F(float, angular_drag, KLY_RANGE(0.0, 100.0) KLY_UNITS("1/s"))   \
    F(uint32_t, resolution, KLY_RANGE(0, 8))                         \
    F(float, submerged, KLY_READ_ONLY)
KLY_COMPONENT(KlyBuoyancy, KLY_BUOYANCY_FIELDS)

/* Registers KlyWater and KlyBuoyancy (if needed). */
void kly_water_register(KlyEcs *ecs);

/* A KlyWater's look with its zero fields defaulted. */
void kly_water_volume_look(const KlyWater *w, KlyWaterLook *out);
float kly_water_volume_density(const KlyWater *w);

/* ---- buoyancy (pure) ---------------------------------------------------------------------- */

/* Where the water is for a sample point (the space the body is in):
 * false = no water there; otherwise its surface height over the point,
 * the water's velocity and density. */
typedef bool (*KlyWaterQueryFn)(void *user, KlyVec3 p, float *surface, KlyVec3 *velocity, float *density);

typedef enum KlyBuoyancyShape {
    KLY_BUOYANCY_BOX,     /* every cell of the bounds (boxes, hulls, meshes) */
    KLY_BUOYANCY_SPHERE,
    KLY_BUOYANCY_CAPSULE, /* along Y */
    KLY_BUOYANCY_CYLINDER,/* along Y */
} KlyBuoyancyShape;

typedef struct KlyBuoyancyBody {
    KlyVec3 position;          /* the body's origin */
    KlyQuat rotation;
    KlyVec3 linear_velocity, angular_velocity;
    KlyVec3 center, half;      /* the sample box in the body's frame */
    uint32_t shape;            /* KlyBuoyancyShape: which cells of the box count */
    float radius, half_height; /* SPHERE / CAPSULE / CYLINDER */
    float volume;              /* m3 */
    float mass;                /* kg (angular drag) */
    float drag, angular_drag;  /* per second */
    uint32_t resolution;       /* cells along the longest side (0 = 4) */
} KlyBuoyancyBody;

typedef struct KlyBuoyancyResult {
    KlyVec3 force;             /* total (buoyancy and drag) */
    KlyVec3 torque;            /* about the body's origin */
    float submerged;           /* fraction of the volume under water */
    float displaced;           /* kg of water displaced */
} KlyBuoyancyResult;

/* The forces water puts on a body this step, cell by cell in a fixed
 * order. `gravity` is the world's (buoyancy pushes against it). */
void kly_buoyancy_compute(const KlyBuoyancyBody *b, KlyVec3 gravity, KlyWaterQueryFn water, void *user,
                          KlyBuoyancyResult *out);

KLY_EXTERN_C_END

#endif
