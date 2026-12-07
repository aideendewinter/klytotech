/* Where everything in a sky is (kly/celestial.h): Earth's Sun and Moon from
 * low-precision ephemerides (the Astronomical Almanac's), sidereal time
 * for the stars, designed spheres from an orbit and a tilt, plane worlds
 * from the daily arc and the sun lattice; moon cycles, colours, phases and
 * tides. Double maths in a fixed order, no state: the same desc, time and
 * observer give the same bodies. */
#include "celestial_internal.h"

#include "kly/mem.h"

#include <math.h>
#include <string.h>

#define DEG (3.14159265358979323846 / 180.0)
#define TAU 6.28318530717958647692

typedef struct V3 { double x, y, z; } V3;
static V3 v3(double x, double y, double z) { return (V3){ x, y, z }; }
static V3 add(V3 a, V3 b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static V3 sub(V3 a, V3 b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static V3 scl(V3 a, double s) { return v3(a.x * s, a.y * s, a.z * s); }
static double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static V3 cross(V3 a, V3 b) { return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
static double len(V3 a) { return sqrt(dot(a, a)); }
static V3 norm(V3 a) {
    double l = len(a);
    return l > 0 ? scl(a, 1.0 / l) : v3(0, 1, 0);
}
static KlyVec3 f3(V3 a) { return kly_v3((float)a.x, (float)a.y, (float)a.z); }
static V3 d3(KlyVec3 a) { return v3(a.x, a.y, a.z); }
/* Rotates v about the unit axis k by angle a (Rodrigues). */
static V3 rot(V3 v, V3 k, double a) {
    double c = kly_dcos(a), s = kly_dsin(a);
    return add(add(scl(v, c), scl(cross(k, v), s)), scl(k, dot(k, v) * (1.0 - c)));
}
static double wrap360(double a) {
    a = fmod(a, 360.0);
    return a < 0 ? a + 360.0 : a;
}
static double clampd(double x, double lo, double hi) { return x < lo ? lo : x > hi ? hi : x; }

/* ---- the compass ---- */

typedef struct Frame {
    V3 east, north, up, south;
} Frame;

static Frame frame(const KlyCelestialDesc *d) {
    double h = (double)d->heading * DEG;
    Frame f;
    f.east = v3(kly_dcos(h), 0, -kly_dsin(h));
    f.south = v3(kly_dsin(h), 0, kly_dcos(h));
    f.north = scl(f.south, -1.0);
    f.up = v3(0, 1, 0);
    return f;
}

static V3 enu(const Frame *f, double e, double n, double u) { return add(add(scl(f->east, e), scl(f->north, n)), scl(f->up, u)); }

/* An equatorial unit vector (x towards RA 0, z the pole) seen at a local
 * sidereal time and latitude, in the world. */
static V3 equatorial_to_world(const Frame *f, V3 q, double lst, double lat) {
    double sl = kly_dsin(lst), cl = kly_dcos(lst), sp = kly_dsin(lat), cp = kly_dcos(lat);
    double e = -sl * q.x + cl * q.y;
    double n = cp * q.z - sp * (cl * q.x + sl * q.y);
    double u = sp * q.z + cp * (cl * q.x + sl * q.y);
    return enu(f, e, n, u);
}

static V3 ecliptic_to_equatorial(double lambda, double beta, double eps) {
    double cb = kly_dcos(beta), x = cb * kly_dcos(lambda), y = cb * kly_dsin(lambda), z = kly_dsin(beta);
    return v3(x, y * kly_dcos(eps) - z * kly_dsin(eps), y * kly_dsin(eps) + z * kly_dcos(eps));
}

/* ---- colour ---- */

/* CIE 1931 colour matching, the multi-lobe fit of Wyman, Sloan and Shirley (2013). */
static double lobe(double x, double mu, double s1, double s2) {
    double t = (x - mu) / (x < mu ? s1 : s2);
    return kly_dexp(-0.5 * t * t);
}

static V3 blackbody_xyz(double kelvin) {
    V3 acc = v3(0, 0, 0);
    for (int i = 0; i < 48; ++i) {
        double nm = 380.0 + (double)i * (400.0 / 47.0);
        double l = nm * 1e-9;
        double planck = 1.0 / (kly_dpow(l, 5.0) * (kly_dexp(1.4387769e-2 / (l * kelvin)) - 1.0));
        double x = 1.056 * lobe(nm, 599.8, 37.9, 31.0) + 0.362 * lobe(nm, 442.0, 16.0, 26.7) - 0.065 * lobe(nm, 501.1, 20.4, 26.2);
        double y = 0.821 * lobe(nm, 568.8, 46.9, 40.5) + 0.286 * lobe(nm, 530.9, 16.3, 31.1);
        double z = 1.217 * lobe(nm, 437.0, 11.8, 36.0) + 0.681 * lobe(nm, 459.0, 26.0, 13.8);
        acc = add(acc, scl(v3(x, y, z), planck));
    }
    return acc;
}

static V3 xyz_to_linear_srgb(V3 c) {
    return v3(3.2404542 * c.x - 1.5371385 * c.y - 0.4985314 * c.z, -0.9692660 * c.x + 1.8760108 * c.y + 0.0415560 * c.z,
              0.0556434 * c.x - 0.2040259 * c.y + 1.0572252 * c.z);
}

static V3 raw_blackbody(double kelvin) {
    V3 c = xyz_to_linear_srgb(blackbody_xyz(clampd(kelvin, 1000.0, 40000.0)));
    c = v3(fmax(c.x, 0.0), fmax(c.y, 0.0), fmax(c.z, 0.0));
    return c;
}

/* Relative to the Sun's own colour (5778 K is white), luminance 1. */
KlyVec3 kly_celestial_blackbody(float kelvin) {
    if (!(kelvin > 0)) return kly_v3(1, 1, 1);
    V3 sun = raw_blackbody(5778.0);
    V3 c = raw_blackbody(kelvin);
    c = v3(c.x / sun.x, c.y / sun.y, c.z / sun.z);
    double l = 0.2126 * c.x + 0.7152 * c.y + 0.0722 * c.z;
    return f3(scl(c, l > 0 ? 1.0 / l : 1.0));
}

static KlyVec3 look_color(const KlyCelestialLook *l) {
    KlyVec3 c = kly_celestial_blackbody(l->temperature);
    KlyVec3 t = kly_v3_len2(l->tint) > 0 ? l->tint : kly_v3(1, 1, 1);
    return kly_v3_mul(c, t);
}

/* ---- time ---- */

double kly_celestial_time(const KlyCelestialDesc *d, uint64_t tick, double dt) {
    double rate = d->rate > 0 ? (double)d->rate : 1.0;
    return d->start + (double)tick * dt * rate;
}

static double noon_of(const KlyCelestialDesc *d) { return d->noon > 0 && d->noon < 1 ? (double)d->noon : 0.5; }

static double mean_year_days(const KlyCelestialDesc *d) {
    if (d->year_days > 0) return d->year_days;
    const KlyCalendarDesc *c = &d->calendar;
    if (c->kind == KLY_CALENDAR_GREGORIAN) return 365.2425;
    double n = 0;
    for (uint32_t i = 0; i < c->month_count && i < KLY_CALENDAR_MAX_MONTHS; ++i) n += c->months[i].days;
    if (c->leap_every) n += (double)c->leap_days / (double)c->leap_every;
    if (c->intercalary_max) n += 0.5 * (double)(KLY_MIN(c->intercalary_min, c->intercalary_max) + c->intercalary_max);
    return n > 0 ? n : 365.2425;
}

/* ---- moon cycles ---- */

typedef struct Cycle {
    double phase;    /* 0..1 */
    uint64_t index;  /* which cycle (offset so it is never negative for a few million cycles) */
    double length;   /* days */
} Cycle;

static double cycle_length(const KlyCelestialMoon *m, uint64_t seed, uint32_t moon, int64_t k) {
    double p = m->period > 0 ? m->period : 29.53;
    if (m->period_max > p)
        p += ((double)m->period_max - p) * celestial_unit(celestial_hash(seed ^ m->seed, 0xc7c1e0u + moon, (uint64_t)k));
    return p;
}

/* The moon's cycle at `days` since the epoch: regular cycles directly,
 * irregular ones by walking cycle by cycle from the epoch. */
static Cycle moon_cycle(const KlyCelestialMoon *m, uint64_t seed, uint32_t moon, double days) {
    Cycle c;
    double off = (double)m->phase_offset;
    if (!(m->period_max > m->period)) {
        double p = m->period > 0 ? m->period : 29.53;
        double x = days / p + off;
        double k = floor(x);
        c.phase = x - k;
        c.index = (uint64_t)((int64_t)k + (1ll << 40));
        c.length = p;
        return c;
    }
    /* the epoch sits `off` into cycle 0 */
    int64_t k = 0;
    double start = -off * cycle_length(m, seed, moon, 0);
    double len0 = cycle_length(m, seed, moon, 0);
    if (days >= start) {
        double len = len0;
        while (days >= start + len && k < 100000000) {
            start += len;
            len = cycle_length(m, seed, moon, ++k);
        }
        c.length = len;
    } else {
        while (days < start && k > -100000000) start -= cycle_length(m, seed, moon, --k);
        c.length = cycle_length(m, seed, moon, k);
    }
    c.phase = clampd((days - start) / c.length, 0.0, 1.0);
    c.index = (uint64_t)(k + (1ll << 40));
    return c;
}

static bool chance(uint64_t seed, uint64_t tag, uint64_t index, float p) {
    return p > 0 && celestial_unit(celestial_hash(seed, tag, index)) < (double)p;
}

static KlyVec3 moon_color(const KlyCelestialMoon *m, double phase) {
    KlyVec3 t = kly_v3_len2(m->tint) > 0 ? m->tint : kly_v3(1, 1, 1);
    uint32_t n = KLY_MIN(m->color_count, KLY_CELESTIAL_MAX_COLORS);
    if (!n) return t;
    double x = phase * n;
    uint32_t i = (uint32_t)floor(x) % n, j = (i + 1) % n;
    float f = (float)(x - floor(x));
    return kly_v3_mul(t, kly_v3_lerp(m->colors[i], m->colors[j], f));
}

/* Light reflected by a Lambertian sphere at phase angle alpha (0 = full), 1 at full. */
static double lambert_phase(double alpha) { return ((KLY_PI - alpha) * kly_dcos(alpha) + kly_dsin(alpha)) / KLY_PI; }

/* ---- the plane's seasons and arc ---- */

typedef struct SeasonAt {
    double elevation, yaw, pace; /* degrees, degrees, suns per calendar day (relative) */
} SeasonAt;

/* The season table at a year fraction: keys (sorted by `at`) smoothly
 * interpolated round the year; pace is 1 / day_length. */
static SeasonAt season_at(const KlyCelestialDesc *d, double yf) {
    SeasonAt r = { 60.0, 0.0, 1.0 };
    uint32_t n = KLY_MIN(d->season_count, KLY_CELESTIAL_MAX_SEASONS);
    if (!n) return r;
    const KlyCelestialSeason *a, *b;
    double s = 0;
    if (n == 1) {
        a = b = &d->seasons[0];
    } else {
        uint32_t i = 0;
        while (i < n && d->seasons[i].at <= yf) ++i;
        a = &d->seasons[(i + n - 1) % n];
        b = &d->seasons[i % n];
        double t0 = a->at, t1 = b->at;
        if (t1 <= t0) t1 += 1.0;
        double x = yf < t0 ? yf + 1.0 : yf;
        s = t1 > t0 ? clampd((x - t0) / (t1 - t0), 0.0, 1.0) : 0.0;
        s = s * s * (3.0 - 2.0 * s);
    }
    double la = a->day_length > 0 ? a->day_length : 1.0, lb = b->day_length > 0 ? b->day_length : 1.0;
    r.elevation = a->elevation + (b->elevation - a->elevation) * s;
    r.yaw = a->yaw + (b->yaw - a->yaw) * s;
    r.pace = 1.0 / (la + (lb - la) * s);
    return r;
}

static bool uneven_days(const KlyCelestialDesc *d) {
    for (uint32_t i = 0; i < d->season_count && i < KLY_CELESTIAL_MAX_SEASONS; ++i)
        if (d->seasons[i].day_length > 0 && d->seasons[i].day_length != 1.0f) return true;
    return false;
}

/* The integral of the pace over the first x of a year (Simpson, 64 steps
 * over the whole year: the same samples whatever x). */
static double pace_integral(const KlyCelestialDesc *d, double x) {
    enum { N = 64 };
    double acc = 0, h = 1.0 / N;
    for (int i = 0; i < N; ++i) {
        double a = i * h;
        if (a >= x) break;
        double b = fmin(a + h, x), m = 0.5 * (a + b);
        acc += (b - a) / 6.0 * (season_at(d, a).pace + 4.0 * season_at(d, m).pace + season_at(d, b).pace);
    }
    return acc;
}

/* Days the lattice has moved since the epoch (in suns passed at the
 * calendar's pace): the calendar's days when every day is as long, else
 * each year's share redistributed by the table's pace (normalised so a
 * year passes as many suns as it has days). */
static double lattice_days(const KlyCelestialDesc *d, double time, const KlyCalendarDate *date) {
    double D = kly_calendar_day_seconds(&d->calendar);
    if (!uneven_days(d)) return time / D;
    double total = pace_integral(d, 1.0);
    double x = date->year_fraction;
    double year_start = (double)date->day - (double)date->day_of_year; /* days */
    return year_start + (double)date->year_days * pace_integral(d, x) / (total > 0 ? total : 1.0);
}

typedef struct Arc {
    V3 rise;  /* where the suns come up (horizontal) */
    V3 side;  /* horizontal, square to it, towards the side the arc leans to */
    V3 top;   /* the culmination */
    double elevation; /* radians */
} Arc;

static Arc plane_arc(const Frame *f, const SeasonAt *sa) {
    Arc arc;
    double y = sa->yaw * DEG;
    arc.rise = add(scl(f->east, kly_dcos(y)), scl(f->south, kly_dsin(y)));
    arc.side = add(scl(f->east, -kly_dsin(y)), scl(f->south, kly_dcos(y)));
    arc.elevation = clampd(sa->elevation, 0.5, 179.5) * DEG;
    arc.top = add(scl(arc.side, kly_dcos(arc.elevation)), scl(f->up, kly_dsin(arc.elevation)));
    return arc;
}

/* A point of an arc (tilted `tilt` radians about its rising axis) at angle
 * theta from its culmination (-pi/2 rising, +pi/2 setting). */
static V3 arc_point(const Arc *a, double tilt, double theta) {
    V3 top = tilt != 0 ? rot(a->top, a->rise, tilt) : a->top;
    return norm(sub(scl(top, kly_dcos(theta)), scl(a->rise, kly_dsin(theta))));
}

/* ---- bodies ---- */

static KlyCelestialBody *push(KlyCelestialState *s) {
    if (s->body_count >= KLY_CELESTIAL_MAX_BODIES) return NULL;
    KlyCelestialBody *b = &s->bodies[s->body_count++];
    memset(b, 0, sizeof *b);
    return b;
}

static void set_dir(KlyCelestialBody *b, V3 dir) {
    dir = norm(dir);
    b->direction = f3(dir);
    b->elevation = (float)(kly_dasin(clampd(dir.y, -1.0, 1.0)) / DEG);
}

static void sun_look(KlyCelestialBody *b, const KlyCelestialLook *l, double size, double dist_scale) {
    b->kind = KLY_BODY_SUN;
    b->color = look_color(l);
    double diam = l->angular_diameter > 0 ? l->angular_diameter : 0.53;
    b->angular_radius = (float)(0.5 * diam * DEG * size * dist_scale);
    double inten = l->intensity > 0 ? l->intensity : 1.0;
    b->light = (float)(inten * size * size * dist_scale * dist_scale);
    b->limb_darkening = l->limb_darkening;
    b->corona = l->corona;
    b->spots = l->spots;
}

static int body_cmp(const KlyCelestialBody *a, const KlyCelestialBody *b) {
    if (a->light != b->light) return a->light > b->light ? -1 : 1;
    return a->id < b->id ? -1 : a->id > b->id;
}

static void sort_bodies(KlyCelestialBody *v, uint32_t n) {
    for (uint32_t a = 1; a < n; ++a) {
        KlyCelestialBody t = v[a];
        uint32_t b = a;
        while (b > 0 && body_cmp(&t, &v[b - 1]) < 0) {
            v[b] = v[b - 1];
            --b;
        }
        v[b] = t;
    }
}

static double p2(double c) { return 0.5 * (3.0 * c * c - 1.0); }

/* The lattice's suns about the observer, brightest first. The grid is laid
 * out about home: its nearest row passes home where the season table puts
 * the culmination, its track turned by the table's yaw. */
static void lattice_suns(const KlyCelestialDesc *d, const Arc *arc, double ldays, KlyDVec3 obs, KlyCelestialState *s,
                         double *tide) {
    const KlyCelestialLattice *L = &d->lattice;
    double S = L->spacing > 0 ? L->spacing : 3.9e7, H = L->height > 0 ? L->height : 4.0e5, R = L->row_spacing;
    double D = kly_calendar_day_seconds(&d->calendar);
    /* a speed other than one spacing a day scales the pace */
    double pace = L->speed > 0 ? L->speed * D / S : 1.0;
    uint32_t want = L->visible ? KLY_MIN(L->visible, 16u) : 5u;
    V3 u = scl(arc->rise, -1.0); /* the way they travel */
    V3 v = arc->side;
    double lateral = H / kly_dtan(arc->elevation);
    V3 home = v3(d->home_x, 0, d->home_z);
    V3 P = sub(v3(obs.x, 0, obs.z), home);
    double alt = obs.y;
    double shift = (ldays - noon_of(d)) * pace;
    shift -= floor(shift); /* the lattice repeats every spacing: keep the numbers small */
    int64_t i0 = (int64_t)floor(dot(P, u) / S - shift + 0.5);
    int64_t j0 = R > 0 ? (int64_t)floor((dot(P, v) - lateral) / R + 0.5) : 0;
    int64_t jr = R > 0 ? 2 : 0;
    /* the cells' identities follow the suns: whole spacings travelled so far */
    int64_t base = (int64_t)floor((ldays - noon_of(d)) * pace);
    KlyCelestialBody cand[64];
    uint32_t nc = 0;
    for (int64_t j = j0 - jr; j <= j0 + jr; ++j)
        for (int64_t i = i0 - 5; i <= i0 + 5; ++i)
            for (int comp = 0; comp < 2 && nc < 64; ++comp) {
                uint64_t cell = celestial_hash((uint64_t)j, 0x1a77u, (uint64_t)(i - base));
                double sz = 1.0 + (double)L->size_variation * (2.0 * celestial_unit(celestial_hash(d->seed, 0x51eu, cell)) - 1.0);
                double offset = 0;
                KlyCelestialLook look = L->look;
                if (comp) {
                    if (!chance(d->seed, 0xc0a1u, cell, L->companion_chance)) continue;
                    look = L->companion;
                    double cd = L->companion.angular_diameter > 0 ? L->companion.angular_diameter : 0.6 * L->look.angular_diameter;
                    sz *= L->look.angular_diameter > 0 ? cd / L->look.angular_diameter : 0.6;
                    offset = -H * kly_dtan((double)L->companion_offset * DEG);
                    if (look.limb_darkening == 0) look.limb_darkening = L->look.limb_darkening;
                } else {
                    double tlo = L->temperature_min, thi = L->temperature_max;
                    if (thi > tlo && tlo > 0)
                        look.temperature = (float)(tlo + (thi - tlo) * celestial_unit(celestial_hash(d->seed, 0x7e3u, cell)));
                }
                look.angular_diameter = L->look.angular_diameter;
                double a = ((double)i + shift) * S;
                double b = (double)j * R + lateral + offset;
                V3 p = add(add(scl(u, a), scl(v, b)), v3(0, H, 0));
                V3 rel = sub(p, v3(P.x, alt, P.z));
                double dist = len(rel);
                if (!(dist > 0)) continue;
                KlyCelestialBody *bb = &cand[nc++];
                memset(bb, 0, sizeof *bb);
                double ds = (H - alt > 1 ? H - alt : 1) / dist;
                sun_look(bb, &look, sz, ds);
                bb->index = KLY_CELESTIAL_LATTICE;
                bb->id = cell * 2 + (uint64_t)comp;
                bb->seed = (uint32_t)celestial_hash(d->seed, 0x5ee1u, bb->id);
                bb->distance = dist;
                bb->position = (KlyDVec3){ p.x + home.x, p.y, p.z + home.z };
                bb->shadows = true;
                set_dir(bb, rel);
                bb->visible = bb->elevation > 0;
                bb->tide = (float)((double)L->tide * sz * sz * sz * ds * ds * ds);
                *tide += (double)bb->tide * p2(rel.y / dist);
            }
    sort_bodies(cand, nc);
    for (uint32_t k = 0; k < nc && k < want; ++k) {
        KlyCelestialBody *o = push(s);
        if (o) *o = cand[k];
    }
}

/* Earth's Sun: ecliptic longitude, right ascension and declination (radians). */
static void earth_sun(double n, double *lambda, double *ra, double *dec, double *eps) {
    double L = wrap360(280.460 + 0.9856474 * n), g = wrap360(357.528 + 0.9856003 * n) * DEG;
    double lam = (L + 1.915 * kly_dsin(g) + 0.020 * kly_dsin(2.0 * g)) * DEG;
    double e = (23.439 - 0.0000004 * n) * DEG;
    *lambda = lam;
    *eps = e;
    *ra = atan2(cos(e) * sin(lam), cos(lam));
    *dec = asin(sin(e) * sin(lam));
}

/* Earth's Moon: geocentric ecliptic longitude, latitude and horizontal
 * parallax (radians). */
static void earth_moon(double n, double *lambda, double *beta, double *parallax) {
    double T = n / 36525.0;
    double l = 218.32 + 481267.881 * T + 6.29 * kly_dsin((135.0 + 477198.87 * T) * DEG) - 1.27 * kly_dsin((259.3 - 413335.36 * T) * DEG) +
               0.66 * kly_dsin((235.7 + 890534.22 * T) * DEG) + 0.21 * kly_dsin((269.9 + 954397.74 * T) * DEG) -
               0.19 * kly_dsin((357.5 + 35999.05 * T) * DEG) - 0.11 * kly_dsin((186.5 + 966404.03 * T) * DEG);
    double b = 5.13 * kly_dsin((93.3 + 483202.02 * T) * DEG) + 0.28 * kly_dsin((228.2 + 960400.89 * T) * DEG) -
               0.28 * kly_dsin((318.3 + 6003.15 * T) * DEG) - 0.17 * kly_dsin((217.6 - 407332.21 * T) * DEG);
    double p = 0.9508 + 0.0518 * kly_dcos((135.0 + 477198.87 * T) * DEG) + 0.0095 * kly_dcos((259.3 - 413335.36 * T) * DEG) +
               0.0078 * kly_dcos((235.7 + 890534.22 * T) * DEG) + 0.0028 * kly_dcos((269.9 + 954397.74 * T) * DEG);
    *lambda = wrap360(l) * DEG;
    *beta = b * DEG;
    *parallax = p * DEG;
}

static void moon_frame(KlyCelestialBody *b, const Frame *f, double spin) {
    V3 z = scl(d3(b->direction), -1.0);
    V3 up = fabs(dot(f->up, z)) > 0.99 ? f->north : f->up;
    V3 y = norm(sub(up, scl(z, dot(up, z))));
    V3 x = cross(y, z);
    if (spin != 0) {
        x = rot(x, y, spin);
        z = rot(z, y, spin);
    }
    b->axis_x = f3(x);
    b->axis_y = f3(y);
    b->axis_z = f3(z);
}

static void star_rows(KlyCelestialState *s, V3 cx, V3 cy, V3 cz) {
    /* rows of the matrix whose columns are the star frame's axes in the world */
    s->star_rotation[0] = kly_v3((float)cx.x, (float)cy.x, (float)cz.x);
    s->star_rotation[1] = kly_v3((float)cx.y, (float)cy.y, (float)cz.y);
    s->star_rotation[2] = kly_v3((float)cx.z, (float)cy.z, (float)cz.z);
}

/* The plane's star field: about its axis by the day's turn and the year's drift. */
static void plane_stars(const KlyCelestialDesc *d, const Frame *f, double days, double years, KlyCelestialState *s) {
    const KlyCelestialStars *st = &d->stars;
    double az = (double)st->axis_azimuth * DEG, el = (double)st->axis_elevation * DEG;
    V3 h = add(scl(f->east, kly_dcos(az)), scl(f->south, kly_dsin(az)));
    V3 axis = norm(add(scl(h, kly_dcos(el)), scl(f->up, kly_dsin(el))));
    double turns = 0;
    if (st->rotation_period < 0) turns += days;
    else if (st->rotation_period > 0) turns += days / (double)st->rotation_period;
    turns += (double)st->drift * years;
    double ang = TAU * (turns - floor(turns));
    V3 ref = fabs(dot(axis, f->up)) > 0.99 ? f->east : f->up;
    V3 cx = rot(norm(sub(ref, scl(axis, dot(ref, axis)))), axis, -ang);
    star_rows(s, cx, cross(axis, cx), axis);
}

typedef struct Light {
    V3 dir;      /* from the moon towards it */
    KlyVec3 color;
    double strength;
} Light;

/* The two strongest lights on a body at `pos` (plane orbits): lattice suns
 * by their real direction and distance, far suns by direction. */
static void lights_at(const KlyCelestialState *s, V3 pos, Light out[2]) {
    memset(out, 0, sizeof(Light) * 2);
    for (uint32_t i = 0; i < s->sun_count; ++i) {
        const KlyCelestialBody *b = &s->bodies[i];
        Light l;
        if (b->distance > 0) {
            V3 v = sub(v3(b->position.x, b->position.y, b->position.z), pos);
            double dl = len(v);
            if (!(dl > 0)) continue;
            l.dir = scl(v, 1.0 / dl);
            l.strength = (double)b->light * (b->distance / dl) * (b->distance / dl);
        } else {
            l.dir = d3(b->direction);
            l.strength = b->light;
        }
        l.color = b->color;
        if (l.strength > out[0].strength) {
            out[1] = out[0];
            out[0] = l;
        } else if (l.strength > out[1].strength) {
            out[1] = l;
        }
    }
}

void kly_celestial_eval(const KlyCelestialDesc *d, double time, KlyDVec3 observer, KlyCelestialState *s) {
    memset(s, 0, sizeof *s);
    s->time = time;
    kly_calendar_date(&d->calendar, d->seed, time, &s->date);
    Frame f = frame(d);
    bool plane = d->world == KLY_CELESTIAL_PLANE;
    bool earth = !plane && d->earth;
    double D = earth ? 86400.0 : kly_calendar_day_seconds(&d->calendar);
    double days = time / D;
    double frac = days - floor(days);
    double years = days / mean_year_days(d);
    double tide = 0;
    double lat = d->latitude * DEG;
    Arc arc = { 0 };
    V3 primary = v3(0, 1, 0); /* where the world's (virtual) sun is: lights path moons' phases */
    KlyVec3 primary_color = kly_v3(1, 1, 1);
    double lst = 0, eps = 0, lambda_sun = 0;
    double theta = 0; /* plane: the daily arc's angle from culmination */
    double ldays = days;
    V3 obs = v3(observer.x, observer.y, observer.z);

    /* ---- the primary path ---- */
    if (plane) {
        SeasonAt sa = season_at(d, s->date.year_fraction);
        arc = plane_arc(&f, &sa);
        ldays = lattice_days(d, time, &s->date);
        double lf = ldays - floor(ldays);
        theta = TAU * (lf - noon_of(d));
        primary = arc_point(&arc, 0, theta);
        if (d->stars.kind != KLY_STARS_NONE) plane_stars(d, &f, days, years, s);
    } else if (earth) {
        double n = time / 86400.0 - 0.5; /* days from J2000.0 */
        double ra, dec;
        earth_sun(n, &lambda_sun, &ra, &dec, &eps);
        double gmst = wrap360(280.46061837 + 360.98564736629 * n);
        lst = (gmst + d->longitude) * DEG;
        primary = equatorial_to_world(&f, v3(kly_dcos(dec) * kly_dcos(ra), kly_dcos(dec) * kly_dsin(ra), kly_dsin(dec)), lst, lat);
    } else {
        eps = (double)d->axial_tilt * DEG;
        lambda_sun = (280.0 + 360.0 * (years - floor(years))) * DEG;
        V3 q = ecliptic_to_equatorial(lambda_sun, 0, eps);
        double ra = kly_datan2(q.y, q.x);
        lst = ra + TAU * (frac - noon_of(d)) + d->longitude * DEG;
        primary = equatorial_to_world(&f, q, lst, lat);
    }
    if (!plane && d->stars.kind != KLY_STARS_NONE)
        star_rows(s, equatorial_to_world(&f, v3(1, 0, 0), lst, lat), equatorial_to_world(&f, v3(0, 1, 0), lst, lat),
                  equatorial_to_world(&f, v3(0, 0, 1), lst, lat));

    /* ---- suns ---- */
    uint32_t nsun = KLY_MIN(d->sun_count, KLY_CELESTIAL_MAX_SUNS);
    for (uint32_t i = 0; i < nsun; ++i) {
        const KlyCelestialSun *sd = &d->suns[i];
        KlyCelestialBody *b = push(s);
        if (!b) break;
        sun_look(b, &sd->look, 1.0, 1.0);
        b->index = i;
        b->id = i;
        b->seed = (uint32_t)celestial_hash(d->seed, 0x5ee1u, 1000000u + i);
        b->shadows = sd->shadows;
        double along = sd->offset_along;
        if (sd->orbit_period > 0) along += 360.0 * days / (double)sd->orbit_period;
        V3 dir;
        if (plane) {
            dir = arc_point(&arc, (double)sd->offset_across * DEG, theta + along * DEG);
        } else {
            V3 q = ecliptic_to_equatorial(lambda_sun + along * DEG, (double)sd->offset_across * DEG, eps);
            dir = equatorial_to_world(&f, q, lst, lat);
        }
        set_dir(b, dir);
        b->visible = b->elevation > -(float)(b->angular_radius / DEG);
        b->tide = sd->tide;
        tide += (double)sd->tide * p2(norm(dir).y);
        if (i == 0) primary = norm(dir);
    }
    if (plane && d->lattice.enabled) lattice_suns(d, &arc, ldays, observer, s, &tide);
    sort_bodies(s->bodies, s->body_count);
    s->sun_count = s->body_count;
    if (s->sun_count) primary_color = s->bodies[0].color;
    s->sun_elevation = s->sun_count ? s->bodies[0].elevation : (float)(kly_dasin(clampd(primary.y, -1, 1)) / DEG);

    /* ---- moons ---- */
    double moonlight = d->moonlight > 0 ? d->moonlight : 0.02;
    uint32_t nm = KLY_MIN(d->moon_count, KLY_CELESTIAL_MAX_MOONS);
    for (uint32_t i = 0; i < nm; ++i) {
        const KlyCelestialMoon *m = &d->moons[i];
        KlyCelestialBody *b = push(s);
        if (!b) break;
        b->kind = KLY_BODY_MOON;
        b->index = i;
        b->id = i;
        b->seed = m->seed;
        Cycle c = moon_cycle(m, d->seed, i, days);
        uint64_t cs = d->seed ^ ((uint64_t)m->seed << 20) ^ i;
        b->retrograde = chance(cs, 0x2e7u, c.index, m->retrograde_chance);
        bool vanished = chance(cs, 0x7a1u, c.index, m->vanish_chance);
        double sign = b->retrograde ? -1.0 : 1.0;
        double tilt = (double)m->inclination * DEG;
        if (m->node_period > 0) tilt *= kly_dsin(TAU * days / (double)m->node_period);
        double diam = m->angular_diameter > 0 ? m->angular_diameter : 0.52;
        double albedo = m->albedo > 0 ? m->albedo : 0.12;
        double phase = c.phase;
        double size_scale = 1.0;  /* plane orbits: nearer is larger */
        double tide_scale = 1.0;
        Light lt[2] = { { primary, primary_color, 1.0 }, { { 0, 0, 0 }, { 0, 0, 0 }, 0 } };
        V3 dir;
        bool orbit = plane && (m->orbit == KLY_ORBIT_THROUGH || m->orbit == KLY_ORBIT_ABOVE);
        if (earth && m->earth) {
            double n = time / 86400.0 - 0.5, lam, bet, par;
            earth_moon(n, &lam, &bet, &par);
            V3 q = scl(ecliptic_to_equatorial(lam, bet, eps), 1.0 / kly_dsin(par)); /* in Earth radii */
            V3 o = v3(kly_dcos(lat) * kly_dcos(lst), kly_dcos(lat) * kly_dsin(lst), kly_dsin(lat)); /* topocentric: from the surface */
            dir = equatorial_to_world(&f, norm(sub(q, o)), lst, lat);
            phase = wrap360((lam - lambda_sun) / DEG) / 360.0;
        } else if (orbit) {
            double hd = (double)m->heading * DEG;
            V3 hdir = add(scl(f.east, kly_dcos(hd)), scl(f.south, kly_dsin(hd)));
            V3 side = cross(f.up, hdir);
            double phi = sign * TAU * phase;
            double r = m->radius > 0 ? m->radius : 1.0e6;
            V3 cen = v3(m->center.x, m->center.y, m->center.z);
            V3 pos;
            if (m->orbit == KLY_ORBIT_THROUGH) {
                /* rises in the hdir side's east analogue: up at phase 0.25 */
                V3 up = rot(f.up, hdir, tilt);
                pos = add(cen, add(scl(hdir, -kly_dcos(phi) * r), scl(up, kly_dsin(phi) * r)));
            } else {
                V3 a = rot(hdir, side, 0), bb = rot(side, hdir, tilt);
                pos = add(cen, add(scl(a, kly_dcos(phi) * r), scl(bb, kly_dsin(phi) * r)));
            }
            V3 rel = sub(pos, obs);
            double dist = len(rel);
            dir = dist > 0 ? scl(rel, 1.0 / dist) : f.up;
            b->distance = dist;
            b->position = (KlyDVec3){ pos.x, pos.y, pos.z };
            size_scale = dist > 0 ? r / dist : 1.0;
            tide_scale = size_scale * size_scale * size_scale;
            lights_at(s, pos, lt);
        } else if (plane) {
            dir = arc_point(&arc, tilt, theta - sign * TAU * phase);
            lt[0].dir = arc_point(&arc, tilt, theta);
        } else {
            double lam = lambda_sun + sign * TAU * phase;
            double node = m->node_period > 0 ? TAU * days / (double)m->node_period : 0;
            double bet = (double)m->inclination * DEG * kly_dsin(lam - node);
            dir = equatorial_to_world(&f, ecliptic_to_equatorial(lam, bet, eps), lst, lat);
        }
        set_dir(b, dir);
        b->phase = (float)phase;
        b->light_direction = f3(norm(lt[0].dir));
        b->light_color = kly_v3_scale(lt[0].color, (float)fmin(lt[0].strength, 1e6));
        if (lt[1].strength > 0) {
            b->light2_direction = f3(norm(lt[1].dir));
            b->light2_color = kly_v3_scale(lt[1].color, (float)fmin(lt[1].strength, 1e6));
        }
        double cpsi = clampd(dot(norm(dir), norm(lt[0].dir)), -1.0, 1.0);
        b->illuminated = (float)(0.5 * (1.0 - cpsi));
        b->angular_radius = (float)(0.5 * diam * DEG * size_scale);
        b->color = kly_v3_scale(moon_color(m, phase), (float)albedo);
        double seen = diam * size_scale / 0.52;
        double strength = orbit ? lt[0].strength : 1.0;
        double l = moonlight * (albedo / 0.12) * seen * seen * lambert_phase(kly_dacos(-cpsi)) * strength;
        if (orbit && lt[1].strength > 0) {
            double c2 = clampd(dot(norm(dir), norm(lt[1].dir)), -1.0, 1.0);
            l += moonlight * (albedo / 0.12) * seen * seen * lambert_phase(kly_dacos(-c2)) * lt[1].strength;
        }
        b->light = (float)l;
        bool hidden = vanished;
        if (m->hide_from != m->hide_to) {
            double a = m->hide_from, z = m->hide_to;
            hidden |= a < z ? (phase >= a && phase < z) : (phase >= a || phase < z);
        }
        if (orbit && m->orbit == KLY_ORBIT_THROUGH && b->position.y < 0) hidden = true; /* under the plane */
        b->visible = !hidden && b->elevation > -(float)(b->angular_radius / DEG);
        if (!b->visible) b->light = 0;
        double tc = m->tide;
        if (m->tide_max > m->tide) tc += ((double)m->tide_max - tc) * celestial_unit(celestial_hash(cs, 0x71deu, c.index));
        b->tide = (float)(tc * tide_scale);
        tide += (double)b->tide * p2(norm(dir).y);
        double spin = m->spin_period > 0 ? TAU * days / (double)m->spin_period : 0.0;
        moon_frame(b, &f, spin);
    }
    s->tide.height = (float)((double)d->tides.mean + (double)d->tides.amplitude * tide);
}

void kly_celestial_tide(const KlyCelestialDesc *d, double time, KlyDVec3 at, KlyTide *out) {
    /* the rate from a centred difference a minute either side */
    KlyCelestialState st, *s = &st;
    kly_celestial_eval(d, time, at, s);
    float h = s->tide.height;
    kly_celestial_eval(d, time + 60.0, at, s);
    float up = s->tide.height;
    kly_celestial_eval(d, time - 60.0, at, s);
    float down = s->tide.height;
    out->height = h;
    out->rate = (up - down) / 120.0f;
}

uint64_t kly_celestial_state_hash(const KlyCelestialState *s) {
    uint64_t h = kly_hash_bytes(&s->date, sizeof s->date, 0x5c1e5u);
    h = kly_hash_bytes(&s->tide.height, sizeof s->tide.height, h);
    for (uint32_t i = 0; i < s->body_count; ++i) {
        const KlyCelestialBody *b = &s->bodies[i];
        h = kly_hash_bytes(&b->direction, sizeof b->direction, h);
        h = kly_hash_bytes(&b->light, sizeof b->light, h);
        h = kly_hash_bytes(&b->phase, sizeof b->phase, h);
        h = kly_hash_bytes(&b->id, sizeof b->id, h);
    }
    return h;
}
