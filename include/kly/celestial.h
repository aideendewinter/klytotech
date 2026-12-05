/* Klytotech — celestial systems: the calendar, suns, moons, stars and
 * tides of a world, as pure functions of its time.
 *
 * A world's sky is either Earth-accurate or designed. A celestial system
 * (KlyCelestialDesc, the `celestial` node of a world's environment or a
 * .ksky file) says what kind of world it is, how its time is counted and
 * what is in its sky:
 *
 *   world model  `sphere`: a round world at a latitude and longitude. With
 *                `earth` the Sun, the Moon and the stars stand where they
 *                stand on Earth on that date (low-precision ephemerides,
 *                better than a few tenths of a degree from 1900 to 2100);
 *                otherwise the world turns once a day, circles its sun once
 *                a year and leans by its axial tilt.
 *                `plane`: a flat, endless world without a horizon dip, with
 *                real geometry: its suns and moons are bodies at positions
 *                over the plane, so what is seen depends on where one
 *                stands (travel shifts the arcs; keeping pace with a sun
 *                keeps it overhead). Suns travel in a lattice, a 2D grid
 *                of them high above the plane drifting together from the
 *                east analogue (where they rise) to the west; distance and
 *                the air between make the night. Explicit suns may follow
 *                a daily arc instead (far away, directions only).
 *   seasons      plane: a table of the arc at a home location (culmination
 *                height, rising-point offset, day length) round the year;
 *                the grid shifts sideways, turns its track and changes
 *                pace so that home sees exactly that, and other places
 *                differ naturally.
 *   calendar     Gregorian, or designed: the day's length, its named
 *                subdivisions (24 x 60 x 60, or 3 x 9 x 9 x 3 x 81), named
 *                months, and years that grow by intercalary days (a leap
 *                rule, a seeded number each year spread evenly through it,
 *                and authored years that override both).
 *   suns         spectrum (black-body temperature and/or a tint), size,
 *                limb darkening, corona and spots; lattice suns each their
 *                own (seeded), with rare companions on an offset path.
 *   moons        an orbit each: through the plane (hidden under it), above
 *                it, or a path across the sky (phase cycle, tilt, irregular
 *                cycle lengths, retrograde cycles, hidden phases; spheres
 *                use their ecliptic); size, albedo and colour (also a
 *                colour cycle), texture or procedural maria, and a shape
 *                that need not be a sphere (an ellipsoid with lumps, or a
 *                mesh asset).
 *   stars        the Yale Bright Star Catalogue (Earth's sky, placed by
 *                sidereal time), a seeded star field turning about an axis
 *                with a period and a yearly drift, or none.
 *   tides        the sea level (kly_celestial_tide): each body pulls with a
 *                coefficient, scaled by the cube of its nearness on a
 *                plane; the height is the sum of the equilibrium tides
 *                (Legendre P2 of each body's zenith angle), so bodies that
 *                line up add. The one source of the sea level: oceans,
 *                buoyancy and flooding read it (kly_runtime_tide).
 *
 * Key rules:
 * - Deterministic. Everything a game can read (calendar, positions,
 *   phases, tides) is a pure function of the desc and a time; the time is
 *   a pure function of the simulation tick (kly_celestial_time). Calendar
 *   arithmetic is integer; positions use double maths in a fixed order
 *   (identical on a platform and build, like the rest of the simulation).
 *   Per-sun, per-cycle and per-year variation comes from hashes of the
 *   seed and an index, never from a generator's state.
 * - Coordinates are the world's (+Y up). On a sphere east is +X and north
 *   -Z, turned by `heading` degrees about +Y (so a northern noon sun stands
 *   towards +Z, as KlySkyDesc's day arc does); on a plane the suns rise in
 *   the east analogue (+X turned by heading) and the arc leans towards +Z.
 * - No allocation: descs and states are plain values (copy, compare). */
#ifndef KLY_CELESTIAL_H
#define KLY_CELESTIAL_H

#include "base.h"
#include "math.h"

KLY_EXTERN_C_BEGIN

#define KLY_CELESTIAL_NAME 24u
#define KLY_CELESTIAL_MAX_SUNS 8u
#define KLY_CELESTIAL_MAX_MOONS 8u
#define KLY_CELESTIAL_MAX_SEASONS 8u
#define KLY_CELESTIAL_MAX_COLORS 4u
#define KLY_CALENDAR_MAX_UNITS 8u
#define KLY_CALENDAR_MAX_MONTHS 24u
/* Bodies of one evaluation: suns (explicit, lattice and companions) and moons. */
#define KLY_CELESTIAL_MAX_BODIES 32u

/* ---- calendar ------------------------------------------------------------------- */

typedef enum KlyCalendarKind {
    KLY_CALENDAR_GREGORIAN, /* 86400 s days, hours/minutes/seconds, Gregorian years; the epoch 2000-01-01 00:00 UTC */
    KLY_CALENDAR_CUSTOM,    /* the epoch is the first moment of first_year */
} KlyCalendarKind;

typedef struct KlyCalendarUnit {
    char name[KLY_CELESTIAL_NAME];
    uint32_t count; /* how many of it make one of the unit before it (the first: per day) */
} KlyCalendarUnit;

typedef struct KlyCalendarMonth {
    char name[KLY_CELESTIAL_NAME];
    uint32_t days;
} KlyCalendarMonth;

#define KLY_CALENDAR_MAX_YEARS 64u
typedef struct KlyCalendarYear {
    int32_t year;
    uint32_t days, intercalary;
} KlyCalendarYear;

typedef struct KlyCalendarDesc {
    uint32_t kind;          /* KlyCalendarKind */
    double day_seconds;     /* custom: length of a day in seconds (> 0) */
    float utc_offset;       /* Gregorian: hours added for local dates and times */
    uint32_t unit_count;    /* custom: subdivisions of the day, largest first */
    KlyCalendarUnit units[KLY_CALENDAR_MAX_UNITS];
    uint32_t month_count;   /* custom: the regular days of a year, in months */
    KlyCalendarMonth months[KLY_CALENDAR_MAX_MONTHS];
    /* Custom intercalary days: each year gets leap_days when its number is a
     * multiple of leap_every (0 = never), plus a count drawn from
     * [intercalary_min, intercalary_max] by a hash of the seed and the year
     * (max 0 = none); they are spread evenly through the year, outside the
     * months. */
    uint32_t leap_every, leap_days;
    uint32_t intercalary_min, intercalary_max;
    char intercalary_name[KLY_CELESTIAL_NAME];
    int32_t first_year;     /* custom: the number of the epoch's year */
    /* Authored years (custom): each listed year has exactly `days` days, of
     * which `intercalary` are intercalary (the rest of the rule ignored for
     * it); kly_calendar_import_years reads them from JSON. */
    uint32_t year_count;
    KlyCalendarYear years[KLY_CALENDAR_MAX_YEARS];
} KlyCalendarDesc;

/* KLY_CALENDAR_INTERCALARY in KlyCalendarDate.month: a day outside the months. */
#define KLY_CALENDAR_INTERCALARY 0xffffffffu

typedef struct KlyCalendarDate {
    int64_t day;             /* whole days since the epoch (floor) */
    int32_t year;
    uint32_t day_of_year;    /* 0-based, intercalary days included */
    uint32_t year_days;      /* days in this year */
    uint32_t month;          /* 0-based, or KLY_CALENDAR_INTERCALARY */
    uint32_t day_of_month;   /* 0-based; on an intercalary day, which one in the year (0-based) */
    bool intercalary;
    double day_fraction;     /* 0..1 through the day */
    float year_fraction;     /* 0..1 through the year (the season) */
    uint32_t unit_count;
    uint32_t units[KLY_CALENDAR_MAX_UNITS]; /* each subdivision's value (hour, minute, second, ...) */
} KlyCalendarDate;

/* The defaults: Gregorian, or a custom 24 x 60 x 60 day with twelve
 * 30-day months. */
void kly_calendar_default(KlyCalendarDesc *out, KlyCalendarKind kind);
/* Days in a year (custom: the months plus its intercalary days). */
uint32_t kly_calendar_year_days(const KlyCalendarDesc *c, uint64_t seed, int32_t year);
/* The date at `time` seconds since the epoch (any sign). */
void kly_calendar_date(const KlyCalendarDesc *c, uint64_t seed, double time, KlyCalendarDate *out);
/* Seconds since the epoch at the start of a day of a year (day_of_year
 * 0-based, intercalary days counted) plus `seconds` into it. */
double kly_calendar_time(const KlyCalendarDesc *c, uint64_t seed, int32_t year, uint32_t day_of_year, double seconds);
/* Gregorian: seconds since 2000-01-01 00:00 UTC of a UTC date and time. */
double kly_calendar_gregorian_time(int32_t year, uint32_t month, uint32_t day, double hours);
/* The length of a day in seconds. */
double kly_calendar_day_seconds(const KlyCalendarDesc *c);
/* Reads authored years from JSON, a list of objects
 *   [ { "year": 649, "days": 312, "intercalary": 15 }, ... ]
 * ("intercalary" may be left out: days minus the months' days). Replaces
 * c->years (sorted by year, the first KLY_CALENDAR_MAX_YEARS kept); false
 * with a message in err (if given) on malformed input. */
bool kly_calendar_import_years(KlyCalendarDesc *c, const char *json, char *err, size_t err_size);

/* ---- the system --------------------------------------------------------------------- */

typedef enum KlyCelestialWorld { KLY_CELESTIAL_SPHERE, KLY_CELESTIAL_PLANE } KlyCelestialWorld;
typedef enum KlyCelestialStarKind { KLY_STARS_NONE, KLY_STARS_CATALOGUE, KLY_STARS_PROCEDURAL } KlyCelestialStarKind;
typedef enum KlyCelestialOrbit {
    KLY_ORBIT_PATH,    /* a path across the sky, lit by its phase (spheres: along the ecliptic) */
    KLY_ORBIT_THROUGH, /* plane: a vertical circle through the plane, hidden while under it */
    KLY_ORBIT_ABOVE,   /* plane: a circle above the plane (tilted by `inclination`) */
} KlyCelestialOrbit;

/* What a sun looks like (explicit suns, the lattice's suns and companions). */
typedef struct KlyCelestialLook {
    float temperature;      /* kelvin of the black-body colour, relative to the Sun's (5778 K is white; 0 = white) */
    KlyVec3 tint;           /* multiplies it (and the light) */
    float intensity;        /* light multiplier (1 = the default sun) */
    float angular_diameter; /* degrees (the Sun: 0.53; lattice: seen from straight below) */
    float limb_darkening;   /* 0..1 */
    float corona;           /* glow around the disc, 0.. */
    float spots;            /* 0..1, dark spots on the disc */
} KlyCelestialLook;

/* A sun far away (directions only). On a sphere it stands offset_along
 * degrees along and offset_across off the ecliptic from the world's sun
 * (the first sun is it, with 0 0); orbit_period (days, 0 = fixed) turns the
 * along offset round, a binary companion. On a plane it follows the daily
 * arc, offset_along degrees later (360 = a day) and offset_across across. */
typedef struct KlyCelestialSun {
    char name[KLY_CELESTIAL_NAME];
    KlyCelestialLook look;
    bool shadows;           /* may cast shadows (the brightest few that may do) */
    float tide;             /* tidal coefficient */
    float offset_along, offset_across;
    float orbit_period;
} KlyCelestialSun;

/* The lattice (plane worlds): a grid of suns `spacing` metres apart along
 * their track and `row_spacing` across it (0 = one row) at `height` over
 * the plane, all moving along the track at `speed` m/s (0 = one spacing a
 * day). Every sun differs: its size by up to size_variation, its
 * temperature between temperature_min and _max, its spots; companion_chance
 * of them travel with a companion `companion_offset` degrees across the arc
 * (as seen from below; two suns, double shadows). Light falls off with
 * distance squared (a sun straight above gives look.intensity) and discs
 * shrink with distance; the air between dims and reddens the far ones. */
typedef struct KlyCelestialLattice {
    bool enabled;
    double spacing, row_spacing, height, speed;
    KlyCelestialLook look;  /* the mean sun */
    float size_variation;   /* fraction, 0.12 = +-12% */
    float temperature_min, temperature_max;
    float companion_chance; /* per sun */
    float companion_offset; /* degrees */
    KlyCelestialLook companion;
    uint32_t visible;       /* most suns evaluated, brightest first (0 = 5) */
    float tide;             /* coefficient of a sun straight above */
} KlyCelestialLattice;

/* The season table (plane worlds), as seen from the home location: at
 * year_fraction `at` the suns culminate `elevation` degrees up (above 90:
 * past the zenith), rise `yaw` degrees off the east analogue (towards +Z),
 * and a day (sun to sun) lasts `day_length` times the calendar's (0 = 1;
 * unequal days let solar noon wander through the calendar day, like
 * Earth's equation of time). Keys are interpolated smoothly round the
 * year. */
typedef struct KlyCelestialSeason {
    float at, elevation, yaw, day_length;
} KlyCelestialSeason;

typedef struct KlyCelestialMoon {
    char name[KLY_CELESTIAL_NAME];
    bool earth;              /* sphere worlds: Earth's Moon from its ephemeris (the rest is its look) */
    uint32_t orbit;          /* KlyCelestialOrbit */
    float period;            /* days of a cycle (an orbit; on a path, new to new) */
    float period_max;        /* > period: each cycle's length drawn between the two */
    float phase_offset;      /* 0..1: where it is in its cycle at the epoch */
    float inclination;       /* degrees its path or orbit leans */
    float node_period;       /* days for the lean to turn round (0 = fixed) */
    float retrograde_chance; /* per cycle: it runs the other way round */
    float vanish_chance;     /* per cycle: it is not seen at all */
    float hide_from, hide_to;/* cycle range it is not seen in (wrapping; equal = always seen) */
    /* plane orbits: the circle's centre (x, z on the plane, y its height),
     * radius and direction (degrees about +Y: the vertical circle's plane,
     * through orbits) */
    KlyDVec3 center;
    double radius;
    float heading;
    float angular_diameter;  /* degrees (the Moon: 0.52; plane orbits: seen from the circle's centre) */
    float albedo;            /* the Moon: 0.12 */
    KlyVec3 tint;
    uint32_t color_count;    /* > 0: its colour through a cycle (keys spread evenly, wrapping) */
    KlyVec3 colors[KLY_CELESTIAL_MAX_COLORS];
    float tide, tide_max;    /* tidal coefficient (tide_max > tide: drawn per cycle) */
    uint64_t texture;        /* image asset GUID: equirectangular albedo (0 = procedural maria) */
    uint64_t mesh;           /* model asset GUID: its shape (0 = the ellipsoid below) */
    KlyVec3 shape;           /* ellipsoid radii (largest 1; 1 1 1 = a sphere) */
    float lumps;             /* 0..1: procedural lumps on the shape */
    uint32_t maria;          /* procedural dark seas */
    uint32_t seed;
    float spin_period;       /* days per turn (0 = tidally locked: one face towards the world) */
} KlyCelestialMoon;

/* Stars. A catalogue on an Earth sphere turns with sidereal time; on
 * other worlds (and the procedural field everywhere) the field turns about
 * an axis (azimuth degrees from the east analogue towards +Z, elevation
 * above the horizon; spheres: their pole) once per rotation_period days
 * (0 = never, -1 = once a day; spheres: their sidereal day) and drifts
 * `drift` turns a year about the same axis (spheres: 1, their orbit). */
typedef struct KlyCelestialStars {
    uint32_t kind;           /* KlyCelestialStarKind */
    float brightness;        /* multiplier (1 = natural) */
    float magnitude_limit;   /* catalogue: faintest drawn (6.5 = the naked eye) */
    float density;           /* procedural: stars per square degree (0.2 ~ the naked eye) */
    float twinkle;           /* 0..1 */
    uint32_t seed;
    float axis_azimuth, axis_elevation;
    float rotation_period;
    float drift;
} KlyCelestialStars;

typedef struct KlyCelestialTides {
    float amplitude;         /* metres per unit of summed coefficient */
    float mean;              /* metres: the sea level without tides */
} KlyCelestialTides;

typedef struct KlyCelestialDesc {
    bool enabled;
    uint32_t world;          /* KlyCelestialWorld */
    uint64_t seed;
    float heading;           /* degrees the compass turns about +Y */
    /* sphere */
    bool earth;              /* Earth's Sun, Moon and stars (Gregorian calendar) */
    double latitude, longitude; /* degrees (north, east positive) */
    float axial_tilt;        /* degrees (not earth) */
    float year_days;         /* days per orbit (not earth; 0 = the calendar's mean year) */
    /* plane: where the season table holds (x, z; metres) */
    double home_x, home_z;
    /* time */
    KlyCalendarDesc calendar;
    double start;            /* seconds since the epoch at tick 0 */
    float rate;              /* celestial seconds per simulated second (0 = 1) */
    float noon;              /* custom calendars and planes: the day fraction the suns culminate at, at home (0 = 0.5) */
    /* bodies */
    uint32_t sun_count;
    KlyCelestialSun suns[KLY_CELESTIAL_MAX_SUNS];
    KlyCelestialLattice lattice;
    uint32_t season_count;   /* plane: the season table (0 = 60 degrees, no yaw, even days) */
    KlyCelestialSeason seasons[KLY_CELESTIAL_MAX_SEASONS];
    uint32_t moon_count;
    KlyCelestialMoon moons[KLY_CELESTIAL_MAX_MOONS];
    float moonlight;         /* light of a full, Moon-sized, Moon-bright moon (0 = 0.02 of the sun) */
    KlyCelestialStars stars;
    KlyCelestialTides tides;
} KlyCelestialDesc;

/* Presets: Earth (sphere, the Sun, the Moon, the catalogue's stars, tides)
 * at a latitude and longitude and a UTC date; and a generic designed sky
 * (a plane world, a lattice of suns with two-sun days, a season table,
 * three moons: one through the plane, one above it and a lumpy one that
 * wanders on a path, a nonary calendar with intercalary days, tides). Both
 * enabled. */
void kly_celestial_earth(KlyCelestialDesc *out, double latitude, double longitude, int32_t year, uint32_t month,
                         uint32_t day, double hours);
void kly_celestial_lattice_example(KlyCelestialDesc *out);
/* Disabled, everything at its default (a desc to fill in). */
void kly_celestial_default(KlyCelestialDesc *out);
/* A sun's or moon's defaults. */
void kly_celestial_sun_default(KlyCelestialSun *out);
void kly_celestial_moon_default(KlyCelestialMoon *out);

/* The `celestial` node (in a world's `environment`, and .ksky files).
 * Reading starts from kly_celestial_default and enables the system; a
 * missing value keeps the default. Writing appends a node that reads back
 * as the same desc. */
struct KlyKdlDoc;
struct KlyKdlNode;
void kly_celestial_read(const struct KlyKdlNode *node, KlyCelestialDesc *out);
struct KlyKdlNode *kly_celestial_write(const KlyCelestialDesc *d, struct KlyKdlDoc *doc, struct KlyKdlNode *parent);
/* A .ksky file: its `celestial` node. */
bool kly_celestial_load(const char *path, KlyCelestialDesc *out);
bool kly_celestial_save(const KlyCelestialDesc *d, const char *path);

/* ---- tides: the sea level ------------------------------------------------------------- */

/* The sea level at a place and time: metres above the plane / datum
 * (tides.mean plus the tides) and how fast it rises (m per celestial
 * second; negative while it falls). A pure function: oceans, buoyancy,
 * flooding and scripts all read the same number. */
typedef struct KlyTide {
    float height;
    float rate;
} KlyTide;
void kly_celestial_tide(const KlyCelestialDesc *d, double time, KlyDVec3 at, KlyTide *out);

/* ---- evaluation ------------------------------------------------------------------------ */

typedef enum KlyCelestialBodyKind { KLY_BODY_SUN, KLY_BODY_MOON } KlyCelestialBodyKind;

typedef struct KlyCelestialBody {
    uint32_t kind;           /* KlyCelestialBodyKind */
    uint32_t index;          /* the desc's sun or moon; lattice suns: KLY_CELESTIAL_LATTICE */
    uint64_t id;             /* stable: desc index, or the lattice cell (and companion) */
    KlyVec3 direction;       /* towards it, unit */
    double distance;         /* metres (bodies over a plane), 0 = far away */
    KlyDVec3 position;       /* bodies over a plane: where it is (world metres) */
    float elevation;         /* degrees above the horizon */
    float angular_radius;    /* radians, as seen */
    KlyVec3 color;           /* suns: the spectrum (luminance 1) x tint; moons: albedo colour */
    float light;             /* the light it gives, before the atmosphere (1 = the default sun overhead) */
    bool visible;            /* above the horizon and not hidden */
    bool shadows;
    /* suns */
    float limb_darkening, corona, spots;
    uint32_t seed;
    /* moons */
    float phase;             /* 0 new, 0.5 full */
    float illuminated;       /* lit fraction of the disc */
    KlyVec3 light_direction; /* from it towards what lights it most */
    KlyVec3 light_color;     /* and that light (colour x light) */
    KlyVec3 light2_direction;/* the next light (plane orbits; 0 = none) */
    KlyVec3 light2_color;
    bool retrograde;
    float tide;              /* its coefficient now */
    KlyVec3 axis_x, axis_y, axis_z; /* its body frame in the world (texture, shape) */
} KlyCelestialBody;

#define KLY_CELESTIAL_LATTICE 0xffffffffu

typedef struct KlyCelestialState {
    double time;             /* seconds since the epoch */
    KlyCalendarDate date;
    uint32_t body_count, sun_count; /* suns first, brightest first; then moons in desc order */
    KlyCelestialBody bodies[KLY_CELESTIAL_MAX_BODIES];
    /* Rows of the rotation from the star frame (catalogue: J2000 equatorial,
     * x towards RA 0, z the north pole; procedural: its own) to the world. */
    KlyVec3 star_rotation[3];
    KlyTide tide;            /* the sea level at the observer */
    float sun_elevation;     /* degrees: the brightest sun's (or the arc's) */
} KlyCelestialState;

/* Seconds since the epoch at a simulation tick: start + tick * dt * rate. */
double kly_celestial_time(const KlyCelestialDesc *d, uint64_t tick, double dt);
/* Everything in the sky at `time`, seen from `observer` (world metres;
 * only plane worlds' lattice suns depend on it, and the altitude above
 * the plane). */
void kly_celestial_eval(const KlyCelestialDesc *d, double time, KlyDVec3 observer, KlyCelestialState *out);
/* A digest of a state (determinism tests). */
uint64_t kly_celestial_state_hash(const KlyCelestialState *s);

/* The black-body colour of a temperature (kelvin), linear, luminance 1. */
KlyVec3 kly_celestial_blackbody(float kelvin);

/* ---- star catalogue --------------------------------------------------------------------- */

/* The Yale Bright Star Catalogue (5th revised edition, J2000), stars with
 * a position: direction in the star frame, visual magnitude, B-V colour. */
typedef struct KlyCatalogueStar {
    float x, y, z;
    float magnitude, color_index;
} KlyCatalogueStar;
uint32_t kly_celestial_catalogue(const KlyCatalogueStar **out);

/* ---- moon shapes ------------------------------------------------------------------------ */

/* A non-spheroidal body as its radius towards each direction from its
 * centre: w x h cells over longitude (x, round +Y from +Z towards +X) and
 * latitude (y, south to north), radius at most 1. Bodies whose every ray
 * from the centre leaves the surface once (potatoes, rocks, ellipsoids) are
 * exact; others keep their outer hull. */
#define KLY_CELESTIAL_SHAPE_W 64u
#define KLY_CELESTIAL_SHAPE_H 32u
/* The ellipsoid with lumps of a moon. */
void kly_celestial_shape_procedural(const KlyCelestialMoon *m, float *radii);
/* A triangle mesh (positions, indices; centred on its bounds' middle). */
void kly_celestial_shape_mesh(const KlyVec3 *verts, uint32_t vert_count, const uint32_t *indices, uint32_t index_count,
                              float *radii);
/* The direction of a cell's centre, and a direction's radius (bilinear). */
KlyVec3 kly_celestial_shape_dir(uint32_t x, uint32_t y);
float kly_celestial_shape_radius(const float *radii, KlyVec3 dir);

KLY_EXTERN_C_END

#endif
