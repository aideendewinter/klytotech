/* Celestial descs (kly/celestial.h): defaults, the Earth and lattice
 * presets, and the `celestial` node (environment blocks and .ksky files):
 *
 *   celestial world="plane" seed=1 heading=0 noon=0.5 moonlight=0.02 home_x=0 home_z=0 {
 *       sphere earth=#true latitude=51.48 longitude=0 axial_tilt=23.44 year_days=0
 *       clock rate=1 year=2024 month=6 day=21 hour=12   // Gregorian (UTC)
 *       clock rate=1 year=1 day=100 at=0.5               // custom: day of the year, fraction of the day
 *       calendar kind="custom" day_seconds=88573.5 utc_offset=0 first_year=1 leap_every=0 leap_days=0 \
 *                intercalary_min=4 intercalary_max=32 intercalary="Intercalary day" {
 *           unit "watch" 3
 *           month "First" 33
 *           year 12 days=329 intercalary=32   // authored years override the rule
 *       }
 *       sun "Sun" temperature=5778 intensity=1 diameter=0.53 limb=0.6 corona=0.3 spots=0 shadows=#true \
 *           tide=0.46 along=0 across=0 orbit=0 { tint 1 1 1; }
 *       lattice spacing=3.9e7 row_spacing=3.9e7 height=4e5 speed=0 size_variation=0.12 temperature_min=3200 \
 *               temperature_max=9500 companion_chance=0.002 companion_offset=3 visible=5 tide=0.3 {
 *           look temperature=5778 intensity=1 diameter=0.6 limb=0.6 corona=0.4 spots=0.2 { tint 1 1 1; }
 *           companion temperature=0 intensity=0.6 diameter=0.35 { tint 0.75 0.55 1; }
 *       }
 *       season at=0 elevation=81 yaw=10 day_length=1
 *       moon "Moon" earth=#true orbit="path" radius=0 heading=0 period=29.53 period_max=0 phase=0 inclination=5.1 node_period=0 retrograde=0 \
 *            vanish=0 hide_from=0 hide_to=0 diameter=0.52 albedo=0.12 tide=1 tide_max=0 texture=0x.. \
 *            mesh=0x.. lumps=0 maria=6 seed=1 spin=0 {
 *           tint 1 1 1
 *           shape 1 1 1
 *           center 0 900000 0    // plane orbits ("through", "above")
 *           color 0.6 0.7 1      // repeated: the colour cycle
 *       }
 *       stars kind="catalogue" brightness=1 limit=6.5 density=0.2 twinkle=0.3 seed=1 axis_azimuth=0 \
 *             axis_elevation=0 rotation_period=-1 drift=0
 *       tides amplitude=0.5 mean=0
 *   }
 */
#include "celestial_internal.h"

#include "kly/kdl.h"
#include "kly/log.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static void set_name(char *dst, const char *src) {
    size_t n = src ? strlen(src) : 0;
    if (n >= KLY_CELESTIAL_NAME) n = KLY_CELESTIAL_NAME - 1;
    if (n) memcpy(dst, src, n);
    dst[n] = 0;
}

static KlyCelestialLook sun_look_default(void) {
    return (KlyCelestialLook){ .temperature = 5778.0f, .tint = { 1, 1, 1 }, .intensity = 1.0f, .angular_diameter = 0.53f,
                               .limb_darkening = 0.6f, .corona = 0.3f, .spots = 0.0f };
}

void kly_celestial_sun_default(KlyCelestialSun *s) {
    memset(s, 0, sizeof *s);
    set_name(s->name, "Sun");
    s->look = sun_look_default();
    s->shadows = true;
    s->tide = 0.46f;
}

void kly_celestial_moon_default(KlyCelestialMoon *m) {
    memset(m, 0, sizeof *m);
    set_name(m->name, "Moon");
    m->period = 29.53f;
    m->inclination = 5.1f;
    m->angular_diameter = 0.52f;
    m->albedo = 0.12f;
    m->tint = kly_v3(1, 1, 1);
    m->shape = kly_v3(1, 1, 1);
    m->tide = 1.0f;
    m->maria = 6;
    m->seed = 1;
}

void kly_celestial_default(KlyCelestialDesc *d) {
    memset(d, 0, sizeof *d);
    d->world = KLY_CELESTIAL_SPHERE;
    d->seed = 1;
    d->latitude = 45.0;
    d->axial_tilt = 23.44f;
    kly_calendar_default(&d->calendar, KLY_CALENDAR_GREGORIAN);
    d->rate = 1.0f;
    d->noon = 0.5f;
    d->moonlight = 0.02f;
    d->lattice.look = sun_look_default();
    d->lattice.spacing = 3.9e7;
    d->lattice.height = 4.0e5;
    d->lattice.visible = 5;
    d->lattice.companion.tint = kly_v3(1, 1, 1);
    d->lattice.companion.intensity = 0.6f;
    d->lattice.companion.angular_diameter = 0.35f;
    d->stars.kind = KLY_STARS_CATALOGUE;
    d->stars.brightness = 1.0f;
    d->stars.magnitude_limit = 6.5f;
    d->stars.density = 0.2f;
    d->stars.twinkle = 0.3f;
    d->stars.seed = 1;
    d->stars.rotation_period = -1.0f;
    d->tides.amplitude = 0.5f;
}

void kly_celestial_earth(KlyCelestialDesc *d, double latitude, double longitude, int32_t year, uint32_t month, uint32_t day,
                         double hours) {
    kly_celestial_default(d);
    d->enabled = true;
    d->earth = true;
    d->latitude = latitude;
    d->longitude = longitude;
    d->start = kly_calendar_gregorian_time(year, month, day, hours);
    d->sun_count = 1;
    kly_celestial_sun_default(&d->suns[0]);
    d->moon_count = 1;
    kly_celestial_moon_default(&d->moons[0]);
    d->moons[0].earth = true;
}

void kly_celestial_lattice_example(KlyCelestialDesc *d) {
    kly_celestial_default(d);
    d->enabled = true;
    d->world = KLY_CELESTIAL_PLANE;
    d->seed = 7;
    KlyCalendarDesc *c = &d->calendar;
    kly_calendar_default(c, KLY_CALENDAR_CUSTOM);
    c->day_seconds = 59049.0 * 1.5; /* 3 x 9 x 9 x 3 x 81 counts of 1.5 s */
    static const char *const units[5] = { "watch", "bell", "glass", "pace", "breath" };
    static const uint32_t counts[5] = { 3, 9, 9, 3, 81 };
    c->unit_count = 5;
    for (uint32_t i = 0; i < 5; ++i) {
        set_name(c->units[i].name, units[i]);
        c->units[i].count = counts[i];
    }
    static const char *const months[9] = { "First", "Second", "Third", "Fourth", "Fifth", "Sixth", "Seventh", "Eighth", "Ninth" };
    c->month_count = 9;
    for (uint32_t i = 0; i < 9; ++i) {
        set_name(c->months[i].name, months[i]);
        c->months[i].days = 33;
    }
    c->intercalary_min = 4;
    c->intercalary_max = 32;
    c->first_year = 1;
    d->start = kly_calendar_time(c, d->seed, 1, 99, 0.5 * c->day_seconds);
    /* hot, mild and cold seasons: the arc high and turned one way, middling, low and turned the other */
    d->season_count = 3;
    d->seasons[0] = (KlyCelestialSeason){ 0.0f, 81.0f, 10.0f, 1.0005f };
    d->seasons[1] = (KlyCelestialSeason){ 0.34f, 55.0f, 0.0f, 1.0f };
    d->seasons[2] = (KlyCelestialSeason){ 0.67f, 32.0f, -12.0f, 0.9995f };
    KlyCelestialLattice *l = &d->lattice;
    l->enabled = true;
    l->spacing = 3.9e7;
    l->row_spacing = 3.9e7;
    l->height = 4.0e5;
    l->look = sun_look_default();
    l->look.angular_diameter = 0.6f;
    l->look.corona = 0.4f;
    l->look.spots = 0.2f;
    l->size_variation = 0.12f;
    l->temperature_min = 3200.0f;
    l->temperature_max = 9500.0f;
    l->companion_chance = 0.002f;
    l->companion_offset = 3.0f;
    l->companion = (KlyCelestialLook){ .temperature = 0.0f, .tint = { 0.75f, 0.55f, 1.0f }, .intensity = 0.6f,
                                       .angular_diameter = 0.35f, .limb_darkening = 0.5f, .corona = 0.5f };
    l->visible = 5;
    l->tide = 0.3f;
    d->moon_count = 3;
    KlyCelestialMoon *m = &d->moons[0];
    kly_celestial_moon_default(m);
    set_name(m->name, "Great moon");
    m->orbit = KLY_ORBIT_ABOVE;
    m->center = (KlyDVec3){ 0, 9.0e5, 0 };
    m->radius = 2.0e6;
    m->period = 28.0f;
    m->inclination = 3.0f;
    m->angular_diameter = 1.6f;
    m->albedo = 0.2f;
    m->tint = kly_v3(1.0f, 0.96f, 0.86f);
    m->maria = 3;
    m->tide = 4.5f;
    m->seed = 11;
    m = &d->moons[1];
    kly_celestial_moon_default(m);
    set_name(m->name, "Dark moon");
    m->orbit = KLY_ORBIT_THROUGH;
    m->center = (KlyDVec3){ 0, 0, 0 };
    m->radius = 1.5e6;
    m->heading = 20.0f;
    m->period = 35.0f;
    m->phase_offset = 0.3f;
    m->inclination = 6.0f;
    m->angular_diameter = 0.5f;
    m->albedo = 0.07f;
    m->tint = kly_v3(0.9f, 0.5f, 0.32f);
    m->hide_from = 0.92f;
    m->hide_to = 0.08f;
    m->maria = 1;
    m->tide = 2.0f;
    m->seed = 23;
    m = &d->moons[2];
    kly_celestial_moon_default(m);
    set_name(m->name, "Wandering moon");
    m->period = 30.0f;
    m->period_max = 42.0f;
    m->phase_offset = 0.6f;
    m->inclination = 9.0f;
    m->node_period = 400.0f;
    m->retrograde_chance = 0.15f;
    m->vanish_chance = 0.05f;
    m->angular_diameter = 0.42f;
    m->albedo = 0.16f;
    m->color_count = 3;
    m->colors[0] = kly_v3(0.6f, 0.75f, 1.0f);
    m->colors[1] = kly_v3(0.6f, 1.0f, 0.65f);
    m->colors[2] = kly_v3(1.0f, 0.75f, 0.4f);
    m->shape = kly_v3(1.0f, 0.7f, 0.58f);
    m->lumps = 0.5f;
    m->maria = 2;
    m->tide = 0.8f;
    m->tide_max = 4.0f;
    m->seed = 37;
    m->spin_period = 3.0f;
    d->stars.kind = KLY_STARS_PROCEDURAL;
    d->stars.density = 0.15f;
    d->stars.seed = 7;
    d->stars.rotation_period = -1.0f;
    d->stars.axis_elevation = 10.0f;
    d->stars.drift = 1.0f;
    d->tides.amplitude = 0.4f;
}

/* ---- reading ---- */

static float pf(const KlyKdlNode *n, const char *k, float dflt) { return (float)kly_kdl_as_float(kly_kdl_get_prop(n, k), dflt); }
static double pd(const KlyKdlNode *n, const char *k, double dflt) { return kly_kdl_as_float(kly_kdl_get_prop(n, k), dflt); }
static uint32_t pu(const KlyKdlNode *n, const char *k, uint32_t dflt) { return (uint32_t)kly_kdl_as_uint(kly_kdl_get_prop(n, k), dflt); }
static bool pb(const KlyKdlNode *n, const char *k, bool dflt) { return kly_kdl_as_bool(kly_kdl_get_prop(n, k), dflt); }
static const char *ps(const KlyKdlNode *n, const char *k, const char *dflt) { return kly_kdl_as_str(kly_kdl_get_prop(n, k), dflt); }

static KlyVec3 cv3(const KlyKdlNode *n, KlyVec3 dflt) {
    return kly_v3((float)kly_kdl_as_float(kly_kdl_get_arg(n, 0), dflt.x), (float)kly_kdl_as_float(kly_kdl_get_arg(n, 1), dflt.y),
                  (float)kly_kdl_as_float(kly_kdl_get_arg(n, 2), dflt.z));
}

static KlyVec3 child_v3(const KlyKdlNode *n, const char *name, KlyVec3 dflt) {
    const KlyKdlNode *c = n ? kly_kdl_child(n, name) : NULL;
    return c ? cv3(c, dflt) : dflt;
}

static void read_look(const KlyKdlNode *n, KlyCelestialLook *l) {
    if (!n) return;
    l->temperature = pf(n, "temperature", l->temperature);
    l->intensity = pf(n, "intensity", l->intensity);
    l->angular_diameter = pf(n, "diameter", l->angular_diameter);
    l->limb_darkening = pf(n, "limb", l->limb_darkening);
    l->corona = pf(n, "corona", l->corona);
    l->spots = pf(n, "spots", l->spots);
    l->tint = child_v3(n, "tint", l->tint);
}

static void read_calendar(const KlyKdlNode *n, KlyCalendarDesc *c) {
    const char *kind = ps(n, "kind", "gregorian");
    kly_calendar_default(c, strcmp(kind, "custom") == 0 ? KLY_CALENDAR_CUSTOM : KLY_CALENDAR_GREGORIAN);
    c->day_seconds = pd(n, "day_seconds", c->day_seconds);
    c->utc_offset = pf(n, "utc_offset", c->utc_offset);
    c->first_year = (int32_t)kly_kdl_as_int(kly_kdl_get_prop(n, "first_year"), c->first_year);
    c->leap_every = pu(n, "leap_every", c->leap_every);
    c->leap_days = pu(n, "leap_days", c->leap_days);
    c->intercalary_min = pu(n, "intercalary_min", c->intercalary_min);
    c->intercalary_max = pu(n, "intercalary_max", c->intercalary_max);
    set_name(c->intercalary_name, ps(n, "intercalary", c->intercalary_name));
    bool units = false, months = false;
    kly_kdl_foreach_child(n, ch) {
        if (strcmp(ch->name, "year") == 0) {
            if (c->year_count < KLY_CALENDAR_MAX_YEARS)
                c->years[c->year_count++] = (KlyCalendarYear){ (int32_t)kly_kdl_as_int(kly_kdl_get_arg(ch, 0), 0), pu(ch, "days", 0),
                                                               pu(ch, "intercalary", 0) };
            continue;
        }
        bool u = strcmp(ch->name, "unit") == 0, m = strcmp(ch->name, "month") == 0;
        if (!u && !m) continue;
        const char *name = kly_kdl_as_str(kly_kdl_get_arg(ch, 0), "");
        uint32_t count = (uint32_t)kly_kdl_as_uint(kly_kdl_get_arg(ch, 1), 1);
        if (u) {
            if (!units) c->unit_count = 0, units = true;
            if (c->unit_count < KLY_CALENDAR_MAX_UNITS) {
                set_name(c->units[c->unit_count].name, name);
                c->units[c->unit_count++].count = KLY_MAX(count, 1u);
            }
        } else {
            if (!months) c->month_count = 0, months = true;
            if (c->month_count < KLY_CALENDAR_MAX_MONTHS) {
                set_name(c->months[c->month_count].name, name);
                c->months[c->month_count++].days = KLY_MAX(count, 1u);
            }
        }
    }
}

static void read_moon(const KlyKdlNode *n, KlyCelestialMoon *m) {
    kly_celestial_moon_default(m);
    set_name(m->name, kly_kdl_as_str(kly_kdl_get_arg(n, 0), m->name));
    m->earth = pb(n, "earth", m->earth);
    const char *orbit = ps(n, "orbit", "path");
    m->orbit = strcmp(orbit, "through") == 0 ? KLY_ORBIT_THROUGH : strcmp(orbit, "above") == 0 ? KLY_ORBIT_ABOVE : KLY_ORBIT_PATH;
    m->radius = pd(n, "radius", m->radius);
    m->heading = pf(n, "heading", m->heading);
    const KlyKdlNode *cn = kly_kdl_child(n, "center");
    if (cn)
        m->center = (KlyDVec3){ kly_kdl_as_float(kly_kdl_get_arg(cn, 0), 0), kly_kdl_as_float(kly_kdl_get_arg(cn, 1), 0),
                                kly_kdl_as_float(kly_kdl_get_arg(cn, 2), 0) };
    m->period = pf(n, "period", m->period);
    m->period_max = pf(n, "period_max", m->period_max);
    m->phase_offset = pf(n, "phase", m->phase_offset);
    m->inclination = pf(n, "inclination", m->inclination);
    m->node_period = pf(n, "node_period", m->node_period);
    m->retrograde_chance = pf(n, "retrograde", m->retrograde_chance);
    m->vanish_chance = pf(n, "vanish", m->vanish_chance);
    m->hide_from = pf(n, "hide_from", m->hide_from);
    m->hide_to = pf(n, "hide_to", m->hide_to);
    m->angular_diameter = pf(n, "diameter", m->angular_diameter);
    m->albedo = pf(n, "albedo", m->albedo);
    m->tide = pf(n, "tide", m->tide);
    m->tide_max = pf(n, "tide_max", m->tide_max);
    m->texture = kly_kdl_as_uint(kly_kdl_get_prop(n, "texture"), 0);
    m->mesh = kly_kdl_as_uint(kly_kdl_get_prop(n, "mesh"), 0);
    m->lumps = pf(n, "lumps", m->lumps);
    m->maria = pu(n, "maria", m->maria);
    m->seed = pu(n, "seed", m->seed);
    m->spin_period = pf(n, "spin", m->spin_period);
    m->tint = child_v3(n, "tint", m->tint);
    m->shape = child_v3(n, "shape", m->shape);
    kly_kdl_foreach_child(n, ch) {
        if (strcmp(ch->name, "color") == 0 && m->color_count < KLY_CELESTIAL_MAX_COLORS)
            m->colors[m->color_count++] = cv3(ch, kly_v3(1, 1, 1));
    }
}

void kly_celestial_read(const KlyKdlNode *n, KlyCelestialDesc *d) {
    kly_celestial_default(d);
    if (!n) return;
    d->enabled = !pb(n, "off", false);
    d->world = strcmp(ps(n, "world", "sphere"), "plane") == 0 ? KLY_CELESTIAL_PLANE : KLY_CELESTIAL_SPHERE;
    d->seed = kly_kdl_as_uint(kly_kdl_get_prop(n, "seed"), d->seed);
    d->heading = pf(n, "heading", d->heading);
    d->noon = pf(n, "noon", d->noon);
    d->moonlight = pf(n, "moonlight", d->moonlight);
    d->home_x = pd(n, "home_x", d->home_x);
    d->home_z = pd(n, "home_z", d->home_z);
    const KlyKdlNode *sp = kly_kdl_child(n, "sphere");
    if (sp) {
        d->earth = pb(sp, "earth", d->earth);
        d->latitude = pd(sp, "latitude", d->latitude);
        d->longitude = pd(sp, "longitude", d->longitude);
        d->axial_tilt = pf(sp, "axial_tilt", d->axial_tilt);
        d->year_days = pf(sp, "year_days", d->year_days);
    }
    const KlyKdlNode *cal = kly_kdl_child(n, "calendar");
    if (cal) read_calendar(cal, &d->calendar);
    if (d->earth && d->world == KLY_CELESTIAL_SPHERE) d->calendar.kind = KLY_CALENDAR_GREGORIAN;
    const KlyKdlNode *clk = kly_kdl_child(n, "clock");
    if (clk) {
        d->rate = pf(clk, "rate", d->rate);
        int32_t year = (int32_t)kly_kdl_as_int(kly_kdl_get_prop(clk, "year"), d->calendar.kind == KLY_CALENDAR_GREGORIAN ? 2000 : d->calendar.first_year);
        if (d->calendar.kind == KLY_CALENDAR_GREGORIAN) {
            d->start = kly_calendar_gregorian_time(year, pu(clk, "month", 1), pu(clk, "day", 1), pd(clk, "hour", 0));
        } else {
            uint32_t day = pu(clk, "day", 1);
            d->start = kly_calendar_time(&d->calendar, d->seed, year, day ? day - 1 : 0,
                                         pd(clk, "at", 0) * kly_calendar_day_seconds(&d->calendar));
        }
    }
    d->sun_count = 0;
    d->moon_count = 0;
    d->season_count = 0;
    kly_kdl_foreach_child(n, ch) {
        if (strcmp(ch->name, "sun") == 0 && d->sun_count < KLY_CELESTIAL_MAX_SUNS) {
            KlyCelestialSun *s = &d->suns[d->sun_count++];
            kly_celestial_sun_default(s);
            set_name(s->name, kly_kdl_as_str(kly_kdl_get_arg(ch, 0), s->name));
            read_look(ch, &s->look);
            s->shadows = pb(ch, "shadows", s->shadows);
            s->tide = pf(ch, "tide", s->tide);
            s->offset_along = pf(ch, "along", s->offset_along);
            s->offset_across = pf(ch, "across", s->offset_across);
            s->orbit_period = pf(ch, "orbit", s->orbit_period);
        } else if (strcmp(ch->name, "moon") == 0 && d->moon_count < KLY_CELESTIAL_MAX_MOONS) {
            read_moon(ch, &d->moons[d->moon_count++]);
        } else if (strcmp(ch->name, "season") == 0 && d->season_count < KLY_CELESTIAL_MAX_SEASONS) {
            d->seasons[d->season_count++] =
                (KlyCelestialSeason){ pf(ch, "at", 0), pf(ch, "elevation", 60), pf(ch, "yaw", 0), pf(ch, "day_length", 1) };
        }
    }
    /* seasons by `at` (the arc interpolates in order) */
    for (uint32_t a = 1; a < d->season_count; ++a) {
        KlyCelestialSeason t = d->seasons[a];
        uint32_t b = a;
        while (b > 0 && d->seasons[b - 1].at > t.at) {
            d->seasons[b] = d->seasons[b - 1];
            --b;
        }
        d->seasons[b] = t;
    }
    const KlyKdlNode *lat = kly_kdl_child(n, "lattice");
    if (lat) {
        KlyCelestialLattice *l = &d->lattice;
        l->enabled = !pb(lat, "off", false);
        l->spacing = pd(lat, "spacing", l->spacing);
        l->row_spacing = pd(lat, "row_spacing", l->row_spacing);
        l->height = pd(lat, "height", l->height);
        l->speed = pd(lat, "speed", l->speed);
        l->size_variation = pf(lat, "size_variation", l->size_variation);
        l->temperature_min = pf(lat, "temperature_min", l->temperature_min);
        l->temperature_max = pf(lat, "temperature_max", l->temperature_max);
        l->companion_chance = pf(lat, "companion_chance", l->companion_chance);
        l->companion_offset = pf(lat, "companion_offset", l->companion_offset);
        l->visible = pu(lat, "visible", l->visible);
        l->tide = pf(lat, "tide", l->tide);
        read_look(kly_kdl_child(lat, "look"), &l->look);
        read_look(kly_kdl_child(lat, "companion"), &l->companion);
    }
    const KlyKdlNode *st = kly_kdl_child(n, "stars");
    if (st) {
        const char *k = ps(st, "kind", "catalogue");
        d->stars.kind = strcmp(k, "none") == 0 ? KLY_STARS_NONE : strcmp(k, "procedural") == 0 ? KLY_STARS_PROCEDURAL : KLY_STARS_CATALOGUE;
        d->stars.brightness = pf(st, "brightness", d->stars.brightness);
        d->stars.magnitude_limit = pf(st, "limit", d->stars.magnitude_limit);
        d->stars.density = pf(st, "density", d->stars.density);
        d->stars.twinkle = pf(st, "twinkle", d->stars.twinkle);
        d->stars.seed = pu(st, "seed", d->stars.seed);
        d->stars.rotation_period = pf(st, "rotation_period", d->stars.rotation_period);
        d->stars.axis_azimuth = pf(st, "axis_azimuth", d->stars.axis_azimuth);
        d->stars.axis_elevation = pf(st, "axis_elevation", d->stars.axis_elevation);
        d->stars.drift = pf(st, "drift", d->stars.drift);
    }
    const KlyKdlNode *td = kly_kdl_child(n, "tides");
    if (td) {
        d->tides.amplitude = pf(td, "amplitude", d->tides.amplitude);
        d->tides.mean = pf(td, "mean", d->tides.mean);
    }
}

/* ---- writing ---- */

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

static void write_look(KlyKdlDoc *doc, KlyKdlNode *n, const KlyCelestialLook *l) {
    wf(doc, n, "temperature", l->temperature);
    wf(doc, n, "intensity", l->intensity);
    wf(doc, n, "diameter", l->angular_diameter);
    wf(doc, n, "limb", l->limb_darkening);
    wf(doc, n, "corona", l->corona);
    wf(doc, n, "spots", l->spots);
    wv3(doc, n, "tint", l->tint);
}

KlyKdlNode *kly_celestial_write(const KlyCelestialDesc *d, KlyKdlDoc *doc, KlyKdlNode *parent) {
    KlyKdlNode *n = kly_kdl_add(doc, parent, "celestial");
    kly_kdl_prop(doc, n, "world", kly_kdl_str(doc, d->world == KLY_CELESTIAL_PLANE ? "plane" : "sphere"));
    if (!d->enabled) kly_kdl_prop(doc, n, "off", kly_kdl_bool(true));
    wu(doc, n, "seed", d->seed);
    wf(doc, n, "heading", d->heading);
    wf(doc, n, "noon", d->noon);
    wf(doc, n, "moonlight", d->moonlight);
    wd(doc, n, "home_x", d->home_x);
    wd(doc, n, "home_z", d->home_z);
    KlyKdlNode *sp = kly_kdl_add(doc, n, "sphere");
    kly_kdl_prop(doc, sp, "earth", kly_kdl_bool(d->earth));
    wd(doc, sp, "latitude", d->latitude);
    wd(doc, sp, "longitude", d->longitude);
    wf(doc, sp, "axial_tilt", d->axial_tilt);
    wf(doc, sp, "year_days", d->year_days);
    const KlyCalendarDesc *c = &d->calendar;
    KlyKdlNode *cal = kly_kdl_add(doc, n, "calendar");
    kly_kdl_prop(doc, cal, "kind", kly_kdl_str(doc, c->kind == KLY_CALENDAR_CUSTOM ? "custom" : "gregorian"));
    wd(doc, cal, "day_seconds", c->day_seconds);
    wf(doc, cal, "utc_offset", c->utc_offset);
    kly_kdl_prop(doc, cal, "first_year", kly_kdl_int(c->first_year));
    wu(doc, cal, "leap_every", c->leap_every);
    wu(doc, cal, "leap_days", c->leap_days);
    wu(doc, cal, "intercalary_min", c->intercalary_min);
    wu(doc, cal, "intercalary_max", c->intercalary_max);
    kly_kdl_prop(doc, cal, "intercalary", kly_kdl_str(doc, c->intercalary_name));
    for (uint32_t i = 0; i < c->unit_count && i < KLY_CALENDAR_MAX_UNITS; ++i) {
        KlyKdlNode *u = kly_kdl_add(doc, cal, "unit");
        kly_kdl_arg(doc, u, kly_kdl_str(doc, c->units[i].name));
        kly_kdl_arg(doc, u, kly_kdl_uint(c->units[i].count));
    }
    for (uint32_t i = 0; i < c->month_count && i < KLY_CALENDAR_MAX_MONTHS; ++i) {
        KlyKdlNode *m = kly_kdl_add(doc, cal, "month");
        kly_kdl_arg(doc, m, kly_kdl_str(doc, c->months[i].name));
        kly_kdl_arg(doc, m, kly_kdl_uint(c->months[i].days));
    }
    for (uint32_t i = 0; i < c->year_count && i < KLY_CALENDAR_MAX_YEARS; ++i) {
        KlyKdlNode *y = kly_kdl_add(doc, cal, "year");
        kly_kdl_arg(doc, y, kly_kdl_int(c->years[i].year));
        wu(doc, y, "days", c->years[i].days);
        wu(doc, y, "intercalary", c->years[i].intercalary);
    }
    /* the clock: the start as a date of the calendar */
    KlyKdlNode *clk = kly_kdl_add(doc, n, "clock");
    wf(doc, clk, "rate", d->rate);
    KlyCalendarDesc utc = *c;
    utc.utc_offset = 0;
    KlyCalendarDate dt;
    kly_calendar_date(&utc, d->seed, d->start, &dt);
    kly_kdl_prop(doc, clk, "year", kly_kdl_int(dt.year));
    if (c->kind == KLY_CALENDAR_GREGORIAN) {
        wu(doc, clk, "month", dt.month + 1);
        wu(doc, clk, "day", dt.day_of_month + 1);
        wd(doc, clk, "hour", (d->start - (double)dt.day * 86400.0) / 3600.0);
    } else {
        wu(doc, clk, "day", dt.day_of_year + 1);
        double ds = kly_calendar_day_seconds(c);
        wd(doc, clk, "at", (d->start - (double)dt.day * ds) / ds);
    }
    for (uint32_t i = 0; i < d->sun_count && i < KLY_CELESTIAL_MAX_SUNS; ++i) {
        const KlyCelestialSun *s = &d->suns[i];
        KlyKdlNode *sn = kly_kdl_add(doc, n, "sun");
        kly_kdl_arg(doc, sn, kly_kdl_str(doc, s->name));
        write_look(doc, sn, &s->look);
        kly_kdl_prop(doc, sn, "shadows", kly_kdl_bool(s->shadows));
        wf(doc, sn, "tide", s->tide);
        wf(doc, sn, "along", s->offset_along);
        wf(doc, sn, "across", s->offset_across);
        wf(doc, sn, "orbit", s->orbit_period);
    }
    const KlyCelestialLattice *l = &d->lattice;
    KlyKdlNode *ln = kly_kdl_add(doc, n, "lattice");
    if (!l->enabled) kly_kdl_prop(doc, ln, "off", kly_kdl_bool(true));
    wd(doc, ln, "spacing", l->spacing);
    wd(doc, ln, "row_spacing", l->row_spacing);
    wd(doc, ln, "height", l->height);
    wd(doc, ln, "speed", l->speed);
    wf(doc, ln, "size_variation", l->size_variation);
    wf(doc, ln, "temperature_min", l->temperature_min);
    wf(doc, ln, "temperature_max", l->temperature_max);
    wf(doc, ln, "companion_chance", l->companion_chance);
    wf(doc, ln, "companion_offset", l->companion_offset);
    wu(doc, ln, "visible", l->visible);
    wf(doc, ln, "tide", l->tide);
    write_look(doc, kly_kdl_add(doc, ln, "look"), &l->look);
    write_look(doc, kly_kdl_add(doc, ln, "companion"), &l->companion);
    for (uint32_t i = 0; i < d->season_count && i < KLY_CELESTIAL_MAX_SEASONS; ++i) {
        KlyKdlNode *s = kly_kdl_add(doc, n, "season");
        wf(doc, s, "at", d->seasons[i].at);
        wf(doc, s, "elevation", d->seasons[i].elevation);
        wf(doc, s, "yaw", d->seasons[i].yaw);
        wf(doc, s, "day_length", d->seasons[i].day_length);
    }
    for (uint32_t i = 0; i < d->moon_count && i < KLY_CELESTIAL_MAX_MOONS; ++i) {
        const KlyCelestialMoon *m = &d->moons[i];
        KlyKdlNode *mn = kly_kdl_add(doc, n, "moon");
        kly_kdl_arg(doc, mn, kly_kdl_str(doc, m->name));
        kly_kdl_prop(doc, mn, "earth", kly_kdl_bool(m->earth));
        static const char *const orbits[3] = { "path", "through", "above" };
        kly_kdl_prop(doc, mn, "orbit", kly_kdl_str(doc, orbits[m->orbit < 3 ? m->orbit : 0]));
        wd(doc, mn, "radius", m->radius);
        wf(doc, mn, "heading", m->heading);
        wf(doc, mn, "period", m->period);
        wf(doc, mn, "period_max", m->period_max);
        wf(doc, mn, "phase", m->phase_offset);
        wf(doc, mn, "inclination", m->inclination);
        wf(doc, mn, "node_period", m->node_period);
        wf(doc, mn, "retrograde", m->retrograde_chance);
        wf(doc, mn, "vanish", m->vanish_chance);
        wf(doc, mn, "hide_from", m->hide_from);
        wf(doc, mn, "hide_to", m->hide_to);
        wf(doc, mn, "diameter", m->angular_diameter);
        wf(doc, mn, "albedo", m->albedo);
        wf(doc, mn, "tide", m->tide);
        wf(doc, mn, "tide_max", m->tide_max);
        if (m->texture) wu(doc, mn, "texture", m->texture);
        if (m->mesh) wu(doc, mn, "mesh", m->mesh);
        wf(doc, mn, "lumps", m->lumps);
        wu(doc, mn, "maria", m->maria);
        wu(doc, mn, "seed", m->seed);
        wf(doc, mn, "spin", m->spin_period);
        wv3(doc, mn, "tint", m->tint);
        wv3(doc, mn, "shape", m->shape);
        KlyKdlNode *cn = kly_kdl_add(doc, mn, "center");
        kly_kdl_arg(doc, cn, kly_kdl_float(m->center.x));
        kly_kdl_arg(doc, cn, kly_kdl_float(m->center.y));
        kly_kdl_arg(doc, cn, kly_kdl_float(m->center.z));
        for (uint32_t k = 0; k < m->color_count && k < KLY_CELESTIAL_MAX_COLORS; ++k) wv3(doc, mn, "color", m->colors[k]);
    }
    KlyKdlNode *st = kly_kdl_add(doc, n, "stars");
    static const char *const kinds[3] = { "none", "catalogue", "procedural" };
    kly_kdl_prop(doc, st, "kind", kly_kdl_str(doc, kinds[d->stars.kind < 3 ? d->stars.kind : 1]));
    wf(doc, st, "brightness", d->stars.brightness);
    wf(doc, st, "limit", d->stars.magnitude_limit);
    wf(doc, st, "density", d->stars.density);
    wf(doc, st, "twinkle", d->stars.twinkle);
    wu(doc, st, "seed", d->stars.seed);
    wf(doc, st, "rotation_period", d->stars.rotation_period);
    wf(doc, st, "axis_azimuth", d->stars.axis_azimuth);
    wf(doc, st, "axis_elevation", d->stars.axis_elevation);
    wf(doc, st, "drift", d->stars.drift);
    KlyKdlNode *td = kly_kdl_add(doc, n, "tides");
    wf(doc, td, "amplitude", d->tides.amplitude);
    wf(doc, td, "mean", d->tides.mean);
    return n;
}

bool kly_celestial_load(const char *path, KlyCelestialDesc *out) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    bool ok = kly_kdl_parse_file(&doc, path);
    const KlyKdlNode *n = ok ? kly_kdl_child(&doc.root, "celestial") : NULL;
    if (!n) {
        kly_log_error("celestial: %s: %s", path, ok ? "no celestial node" : doc.error);
        kly_celestial_default(out);
        kly_kdl_free(&doc);
        return false;
    }
    kly_celestial_read(n, out);
    kly_kdl_free(&doc);
    return true;
}

bool kly_celestial_save(const KlyCelestialDesc *d, const char *path) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    kly_celestial_write(d, &doc, NULL);
    bool ok = kly_kdl_write_file(&doc, path);
    kly_kdl_free(&doc);
    return ok;
}
