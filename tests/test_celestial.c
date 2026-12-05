/* Celestial systems: calendars (Gregorian dates, a designed calendar's
 * subdivisions, intercalary days, authored years and their JSON import),
 * Earth's sky against known values (the Sun's altitude, the Moon's phases,
 * a star), the lattice of a plane world (its suns about the observer, the
 * season table at home, the dark between suns, two-sun days, travel),
 * moons (orbits through and above the plane, irregular and retrograde
 * cycles, colour cycles), tides, shapes, the file format, and determinism
 * across worker counts. */
#include "kly_test.h"
#include "kly/celestial.h"
#include "kly/fs.h"
#include "kly/job.h"
#include "kly/kdl.h"
#include "kly/mem.h"

#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static const KlyCelestialBody *first_moon(const KlyCelestialState *s, uint32_t index) {
    for (uint32_t i = 0; i < s->body_count; ++i)
        if (s->bodies[i].kind == KLY_BODY_MOON && s->bodies[i].index == index) return &s->bodies[i];
    return NULL;
}

/* ---- calendars ---- */

KLY_TEST(celestial_gregorian_dates) {
    KlyCalendarDesc c;
    kly_calendar_default(&c, KLY_CALENDAR_GREGORIAN);
    KlyCalendarDate d;
    kly_calendar_date(&c, 0, 0.0, &d);
    KLY_EXPECT_EQ_INT(d.year, 2000);
    KLY_EXPECT_EQ_INT(d.month, 0);
    KLY_EXPECT_EQ_INT(d.day_of_month, 0);
    /* 2024-02-29 13:45:30: a leap day */
    double t = kly_calendar_gregorian_time(2024, 2, 29, 13.0 + 45.0 / 60.0 + 30.0 / 3600.0);
    kly_calendar_date(&c, 0, t, &d);
    KLY_EXPECT_EQ_INT(d.year, 2024);
    KLY_EXPECT_EQ_INT(d.month, 1);
    KLY_EXPECT_EQ_INT(d.day_of_month, 28);
    KLY_EXPECT_EQ_INT(d.day_of_year, 59);
    KLY_EXPECT_EQ_INT(d.year_days, 366);
    KLY_EXPECT_EQ_INT(d.units[0], 13);
    KLY_EXPECT_EQ_INT(d.units[1], 45);
    KLY_EXPECT_EQ_INT(d.units[2], 30);
    /* before the epoch, and the local offset */
    kly_calendar_date(&c, 0, kly_calendar_gregorian_time(1969, 7, 20, 20.3), &d);
    KLY_EXPECT_EQ_INT(d.year, 1969);
    KLY_EXPECT_EQ_INT(d.month, 6);
    KLY_EXPECT_EQ_INT(d.day_of_month, 19);
    c.utc_offset = 5.0f;
    kly_calendar_date(&c, 0, kly_calendar_gregorian_time(1969, 7, 20, 20.3), &d);
    KLY_EXPECT_EQ_INT(d.day_of_month, 20);
    KLY_EXPECT_EQ_INT(d.units[0], 1);
    KLY_EXPECT_NEAR(kly_calendar_time(&c, 0, 2024, 59, 0) + 5 * 3600.0, kly_calendar_gregorian_time(2024, 2, 29, 0), 1e-6);
}

static void nonary(KlyCalendarDesc *c) {
    KlyCelestialDesc d;
    kly_celestial_lattice_example(&d);
    *c = d.calendar;
}

/* A day of 3 x 9 x 9 x 3 x 81, nine 33-day months, 4 to 32 intercalary
 * days a year spread through it; authored years win over the rule. */
KLY_TEST(celestial_custom_calendar) {
    KlyCalendarDesc c;
    nonary(&c);
    KLY_EXPECT_NEAR(c.day_seconds, 59049 * 1.5, 1e-9);
    KlyCalendarDate d;
    /* the last moment of the day: every unit at its top */
    kly_calendar_date(&c, 7, c.day_seconds * 10.0 - 0.75, &d);
    KLY_EXPECT_EQ_INT(d.unit_count, 5);
    KLY_EXPECT_EQ_INT(d.units[0], 2);
    KLY_EXPECT_EQ_INT(d.units[1], 8);
    KLY_EXPECT_EQ_INT(d.units[2], 8);
    KLY_EXPECT_EQ_INT(d.units[3], 2);
    KLY_EXPECT_EQ_INT(d.units[4], 80);
    /* the middle of the day: the second watch */
    kly_calendar_date(&c, 7, c.day_seconds * 10.5, &d);
    KLY_EXPECT_EQ_INT(d.units[0], 1);
    KLY_EXPECT_EQ_INT(d.units[1], 4);
    /* years: 297 regular days plus 4..32, varying, intercalary days spread out */
    uint32_t lo = 1000, hi = 0;
    for (int32_t y = 1; y < 60; ++y) {
        uint32_t n = kly_calendar_year_days(&c, 7, y);
        lo = KLY_MIN(lo, n);
        hi = KLY_MAX(hi, n);
        KLY_EXPECT(n >= 297 + 4 && n <= 297 + 32);
    }
    KLY_EXPECT(hi - lo > 10);
    int32_t year = 3;
    uint32_t days = kly_calendar_year_days(&c, 7, year), seen = 0, regular = 0, last_ic = 0, gaps_max = 0;
    double t0 = kly_calendar_time(&c, 7, year, 0, 1.0);
    for (uint32_t k = 0; k < days; ++k) {
        kly_calendar_date(&c, 7, t0 + k * c.day_seconds, &d);
        KLY_EXPECT_EQ_INT(d.year, year);
        KLY_EXPECT_EQ_INT(d.day_of_year, k);
        if (d.intercalary) {
            KLY_EXPECT_EQ_INT(d.month, KLY_CALENDAR_INTERCALARY);
            KLY_EXPECT_EQ_INT(d.day_of_month, seen);
            if (seen) gaps_max = KLY_MAX(gaps_max, k - last_ic);
            last_ic = k;
            seen++;
        } else {
            KLY_EXPECT_EQ_INT(d.month * 33 + d.day_of_month, regular);
            regular++;
        }
    }
    KLY_EXPECT_EQ_INT(seen, days - 297);
    KLY_EXPECT_EQ_INT(regular, 297);
    KLY_EXPECT(gaps_max < 297 / (days - 297) + 3); /* spread evenly */
    kly_calendar_date(&c, 7, t0 + days * c.day_seconds, &d);
    KLY_EXPECT_EQ_INT(d.year, year + 1);
    KLY_EXPECT_EQ_INT(d.day_of_year, 0);
    /* years before the epoch */
    kly_calendar_date(&c, 7, -1.0, &d);
    KLY_EXPECT_EQ_INT(d.year, 0);
    KLY_EXPECT_EQ_INT(d.day_of_year, kly_calendar_year_days(&c, 7, 0) - 1);

    /* authored years from JSON override the rule */
    char err[128];
    KLY_EXPECT(!kly_calendar_import_years(&c, "[{\"year\": 4}]", err, sizeof err));
    KLY_EXPECT(!kly_calendar_import_years(&c, "{}", err, sizeof err));
    KLY_REQUIRE(kly_calendar_import_years(&c, " [ {\"year\": 5, \"days\": 312, \"intercalary\": 15, \"note\": \"mild\"},\n"
                                              "   {\"days\": 301, \"year\": 4} ]",
                                          err, sizeof err));
    KLY_EXPECT_EQ_INT(c.year_count, 2);
    KLY_EXPECT_EQ_INT(c.years[0].year, 4); /* sorted */
    KLY_EXPECT_EQ_INT(c.years[0].intercalary, 4);
    KLY_EXPECT_EQ_INT(kly_calendar_year_days(&c, 7, 4), 301);
    KLY_EXPECT_EQ_INT(kly_calendar_year_days(&c, 7, 5), 312);
    t0 = kly_calendar_time(&c, 7, 5, 0, 1.0);
    seen = 0;
    for (uint32_t k = 0; k < 312; ++k) {
        kly_calendar_date(&c, 7, t0 + k * c.day_seconds, &d);
        seen += d.intercalary;
    }
    KLY_EXPECT_EQ_INT(seen, 15);
}

/* ---- Earth ---- */

static float angle_deg(KlyVec3 a, KlyVec3 b) { return acosf(KLY_CLAMP(kly_v3_dot(a, b), -1.0f, 1.0f)) * (180.0f / KLY_PI); }

KLY_TEST(celestial_earth_sun_moon_and_stars) {
    KlyCelestialDesc d;
    /* Greenwich, the June solstice of 2024, noon UTC: the Sun 61.96 degrees
     * up, a little east of south (solar noon there is at 12:02) */
    kly_celestial_earth(&d, 51.4769, -0.0005, 2024, 6, 20, 12.0);
    KlyCelestialState s;
    kly_celestial_eval(&d, d.start, (KlyDVec3){ 0, 0, 0 }, &s);
    KLY_REQUIRE(s.sun_count == 1);
    const KlyCelestialBody *sun = &s.bodies[0];
    fprintf(stderr, "    sun at Greenwich, 2024-06-20 12:00 UTC: %.3f deg\n", sun->elevation);
    KLY_EXPECT_NEAR(sun->elevation, 61.95, 0.5);
    KLY_EXPECT(sun->direction.z > 0.4f);       /* south is +Z */
    KLY_EXPECT(fabsf(sun->direction.x) < 0.05f); /* close to the meridian */
    /* sunrise side at 04:00 UTC: north-east and low */
    kly_celestial_eval(&d, kly_calendar_gregorian_time(2024, 6, 20, 4.0), (KlyDVec3){ 0, 0, 0 }, &s);
    KLY_EXPECT(s.bodies[0].direction.x > 0.3f && s.bodies[0].direction.z < 0.0f);
    KLY_EXPECT_NEAR(s.bodies[0].elevation, 0.0, 4.0);
    /* midnight: below the horizon */
    kly_celestial_eval(&d, kly_calendar_gregorian_time(2024, 6, 21, 0.0), (KlyDVec3){ 0, 0, 0 }, &s);
    KLY_EXPECT(s.bodies[0].elevation < -10.0f);
    /* New York, the December solstice 2023 at 17:00 UTC (noon local):
     * 90 - 40.71 - 23.44 = 25.85 */
    kly_celestial_earth(&d, 40.7128, -74.0060, 2023, 12, 22, 16.95);
    kly_celestial_eval(&d, d.start, (KlyDVec3){ 0, 0, 0 }, &s);
    fprintf(stderr, "    sun at New York, 2023-12-22 noon: %.3f deg\n", s.bodies[0].elevation);
    KLY_EXPECT_NEAR(s.bodies[0].elevation, 25.85, 0.5);

    /* the Moon: full on 2024-01-25 17:54 UTC, new on 2024-01-11 11:57 UTC */
    double full = kly_calendar_gregorian_time(2024, 1, 25, 17.9), fresh = kly_calendar_gregorian_time(2024, 1, 11, 11.95);
    kly_celestial_eval(&d, full, (KlyDVec3){ 0, 0, 0 }, &s);
    const KlyCelestialBody *moon = first_moon(&s, 0);
    KLY_REQUIRE(moon != NULL);
    fprintf(stderr, "    moon phase at full: %.4f (lit %.3f), at new: ", moon->phase, moon->illuminated);
    KLY_EXPECT_NEAR(moon->phase, 0.5, 0.01);
    KLY_EXPECT(moon->illuminated > 0.99f);
    /* full: opposite the Sun */
    KLY_EXPECT(angle_deg(moon->direction, s.bodies[0].direction) > 170.0f);
    kly_celestial_eval(&d, fresh, (KlyDVec3){ 0, 0, 0 }, &s);
    moon = first_moon(&s, 0);
    float ph = moon->phase > 0.5f ? moon->phase - 1.0f : moon->phase;
    fprintf(stderr, "%.4f (lit %.3f)\n", moon->phase, moon->illuminated);
    KLY_EXPECT_NEAR(ph, 0.0, 0.01);
    KLY_EXPECT(moon->illuminated < 0.01f);
    /* the Moon's position: on 2024-01-25 17:54 UTC it stood near RA 8h28m,
     * Dec +19.6 (a rounded geocentric value; the low-precision ephemeris
     * and the topocentric parallax at New York, up to a degree, add to it) */
    kly_celestial_eval(&d, full, (KlyDVec3){ 0, 0, 0 }, &s);
    moon = first_moon(&s, 0);
    {
        double ra = (8.0 + 28.0 / 60.0) * 15.0 * KLY_PI / 180.0, dec = 19.6 * KLY_PI / 180.0;
        KlyVec3 q = kly_v3((float)(cos(dec) * cos(ra)), (float)(cos(dec) * sin(ra)), (float)sin(dec));
        KlyVec3 w = kly_v3(kly_v3_dot(s.star_rotation[0], q), kly_v3_dot(s.star_rotation[1], q), kly_v3_dot(s.star_rotation[2], q));
        fprintf(stderr, "    moon vs its ephemeris position: %.2f deg\n", angle_deg(w, moon->direction));
        KLY_EXPECT(angle_deg(w, moon->direction) < 5.0f);
    }
    /* Sirius (RA 6h45m09s, Dec -16.716) through the star rotation: it
     * culminates at New York (40.71 N) 32.6 degrees up; on 2024-01-01 that
     * is about 00:02 local (05:02 UTC) */
    kly_celestial_earth(&d, 40.7128, -74.0060, 2024, 1, 1, 5.03);
    kly_celestial_eval(&d, d.start, (KlyDVec3){ 0, 0, 0 }, &s);
    const KlyCatalogueStar *stars;
    uint32_t n = kly_celestial_catalogue(&stars);
    KLY_EXPECT(n > 9000);
    const KlyCatalogueStar *sirius = NULL;
    for (uint32_t i = 0; i < n; ++i)
        if (!sirius || stars[i].magnitude < sirius->magnitude) sirius = &stars[i];
    KLY_EXPECT_NEAR(sirius->magnitude, -1.46, 0.01);
    KlyVec3 q = kly_v3(sirius->x, sirius->y, sirius->z);
    KlyVec3 w = kly_v3(kly_v3_dot(s.star_rotation[0], q), kly_v3_dot(s.star_rotation[1], q), kly_v3_dot(s.star_rotation[2], q));
    float alt = asinf(w.y) * (180.0f / KLY_PI);
    fprintf(stderr, "    Sirius at New York culmination: %.2f deg\n", alt);
    KLY_EXPECT_NEAR(alt, 32.57, 0.6);
    KLY_EXPECT(w.z > 0.8f); /* due south */
}

/* ---- plane worlds ---- */

/* The example's lattice without moons, every day as long (so the suns
 * culminate at the calendar's noon). */
static void lattice_only(KlyCelestialDesc *d) {
    kly_celestial_lattice_example(d);
    d->moon_count = 0;
    for (uint32_t i = 0; i < d->season_count; ++i) d->seasons[i].day_length = 1.0f;
}

/* The highest the brightest sun climbs within half a day of t. */
static float culmination(const KlyCelestialDesc *d, double t) {
    double D = kly_calendar_day_seconds(&d->calendar);
    float best = -90;
    for (int k = -96; k <= 96; ++k) {
        KlyCelestialState s;
        kly_celestial_eval(d, t + k * D / 192.0, (KlyDVec3){ 0, 0, 0 }, &s);
        if (s.sun_count) best = KLY_MAX(best, s.bodies[0].elevation);
    }
    return best;
}

static float max_light(const KlyCelestialState *s) {
    float m = 0;
    for (uint32_t i = 0; i < s->sun_count; ++i) m = KLY_MAX(m, s->bodies[i].light);
    return m;
}

/* The season table holds at home: at noon the brightest sun stands at the
 * table's elevation, turned by its yaw; the night between two suns is
 * dark; elsewhere the arc differs (nearer the track it is higher). */
KLY_TEST(celestial_lattice_seasons_and_night) {
    KlyCelestialDesc d;
    lattice_only(&d);
    d.lattice.companion_chance = 0;
    double D = d.calendar.day_seconds;
    KlyCelestialState s;
    for (int k = 0; k < 3; ++k) {
        float at = d.seasons[k].at;
        /* noon on a day whose year fraction is the key's */
        int32_t year = 2;
        uint32_t days = kly_calendar_year_days(&d.calendar, d.seed, year);
        uint32_t doy = (uint32_t)floor(at * days);
        double t = kly_calendar_time(&d.calendar, d.seed, year, doy, 0.5 * D);
        kly_celestial_eval(&d, t, (KlyDVec3){ 0, 0, 0 }, &s);
        KLY_REQUIRE(s.sun_count >= 3);
        const KlyCelestialBody *b = &s.bodies[0];
        fprintf(stderr, "    season %d: noon sun %.2f deg (table %.1f), light %.3f, %u suns\n", k, b->elevation,
                d.seasons[k].elevation, b->light, s.sun_count);
        KLY_EXPECT_NEAR(b->elevation, d.seasons[k].elevation, 1.5);
        KLY_EXPECT(b->distance > d.lattice.height * 0.9);
        /* the next suns, rising and setting, are low and dim */
        KLY_EXPECT(s.bodies[1].elevation < 3.0f);
        KLY_EXPECT(s.bodies[1].light < 0.01f * b->light);
        /* midnight: only far suns, near the horizon: dark */
        kly_celestial_eval(&d, t + 0.5 * D, (KlyDVec3){ 0, 0, 0 }, &s);
        fprintf(stderr, "             midnight: brightest %.5f at %.2f deg\n", max_light(&s), s.bodies[0].elevation);
        KLY_EXPECT(max_light(&s) < 0.002f);
        KLY_EXPECT(s.bodies[0].elevation < 2.0f);
    }
    /* unequal days (the example's, like Earth's equation of time): noon
     * wanders through the calendar day, the culmination still holds */
    {
        KlyCelestialDesc u;
        kly_celestial_lattice_example(&u);
        u.moon_count = 0;
        u.lattice.companion_chance = 0;
        uint32_t days = kly_calendar_year_days(&u.calendar, u.seed, 2);
        double tu = kly_calendar_time(&u.calendar, u.seed, 2, (uint32_t)floor(0.34 * days), 0.5 * D);
        float c = culmination(&u, tu);
        fprintf(stderr, "    unequal days: culmination %.2f deg (table %.1f)\n", c, u.seasons[1].elevation);
        KLY_EXPECT_NEAR(c, u.seasons[1].elevation, 1.5);
    }
    /* the arc rises where the table says: yaw 10 in the hot season, towards +Z */
    double t = kly_calendar_time(&d.calendar, d.seed, 2, 0, 0.5 * D);
    kly_celestial_eval(&d, t, (KlyDVec3){ 0, 0, 0 }, &s);
    KlyVec3 noon = s.bodies[0].direction;
    kly_celestial_eval(&d, t - 0.2 * D, (KlyDVec3){ 0, 0, 0 }, &s);
    KlyVec3 morning = s.bodies[0].direction; /* the same sun, earlier */
    KlyVec3 track = kly_v3_norm(kly_v3_sub(kly_v3_scale(morning, 1.0f / morning.y), kly_v3_scale(noon, 1.0f / noon.y)));
    float yaw = atan2f(track.z, track.x) * (180.0f / KLY_PI);
    fprintf(stderr, "    the track runs towards %.2f deg\n", yaw);
    KLY_EXPECT_NEAR(yaw, 10.0, 1.5);
    /* far from home the same noon looks different: towards the side the
     * arc leans to, the sun is higher */
    kly_celestial_eval(&d, t, (KlyDVec3){ 0, 0, 0 }, &s);
    float home_el = s.bodies[0].elevation;
    kly_celestial_eval(&d, t, (KlyDVec3){ 0, 0, 60000.0 }, &s);
    fprintf(stderr, "    60 km towards +Z: %.2f deg (home %.2f)\n", s.bodies[0].elevation, home_el);
    KLY_EXPECT(s.bodies[0].elevation > home_el + 0.5f);
}

/* Keeping pace with a sun keeps it overhead: travelling with the lattice
 * at its speed, the same sun (by id) stays at the same place in the sky. */
KLY_TEST(celestial_lattice_travel) {
    KlyCelestialDesc d;
    lattice_only(&d);
    d.season_count = 1;
    d.seasons[0] = (KlyCelestialSeason){ 0, 80, 0, 1 };
    double D = d.calendar.day_seconds, speed = d.lattice.spacing / D;
    KlyCelestialState s;
    double t = kly_calendar_time(&d.calendar, d.seed, 2, 10, 0.5 * D);
    kly_celestial_eval(&d, t, (KlyDVec3){ 0, 0, 0 }, &s);
    uint64_t id = s.bodies[0].id;
    KlyVec3 dir = s.bodies[0].direction;
    /* a twelfth of a day later, having sailed west (-X) with the suns */
    double dt = D / 12.0;
    kly_celestial_eval(&d, t + dt, (KlyDVec3){ -speed * dt, 0, 0 }, &s);
    KLY_EXPECT(s.bodies[0].id == id);
    KLY_EXPECT(angle_deg(s.bodies[0].direction, dir) < 0.05f);
    /* staying put, it has moved on */
    kly_celestial_eval(&d, t + dt, (KlyDVec3){ 0, 0, 0 }, &s);
    KLY_EXPECT(angle_deg(s.bodies[0].direction, dir) > 10.0f);
    /* every sun is its own: sizes and colours differ */
    kly_celestial_eval(&d, t, (KlyDVec3){ 0, 0, 0 }, &s);
    bool differ = false;
    for (int k = 1; k < 4; ++k) {
        KlyCelestialState o;
        kly_celestial_eval(&d, t + k * D, (KlyDVec3){ 0, 0, 0 }, &o);
        KLY_EXPECT(o.bodies[0].id != s.bodies[0].id);
        differ |= fabsf(o.bodies[0].color.z - s.bodies[0].color.z) > 0.02f;
        KLY_EXPECT(o.bodies[0].angular_radius > 0.87f * s.bodies[0].angular_radius / 1.13f);
    }
    KLY_EXPECT(differ);
}

/* Two-sun days: a sun's companion travels beside it a few degrees off its
 * path, smaller and violet: two bright suns at noon. Rare (seeded). */
KLY_TEST(celestial_two_sun_days) {
    KlyCelestialDesc d;
    lattice_only(&d);
    double D = d.calendar.day_seconds;
    KlyCelestialState s;
    int found = -1, count = 0;
    for (int day = 0; day < 4000; ++day) {
        kly_celestial_eval(&d, (day + 0.5) * D, (KlyDVec3){ 0, 0, 0 }, &s);
        if (s.sun_count >= 2 && s.bodies[1].light > 0.2f * s.bodies[0].light) {
            if (found < 0) found = day;
            count++;
        }
    }
    fprintf(stderr, "    two-sun days in 4000: %d (first: day %d)\n", count, found);
    KLY_REQUIRE(found >= 0);
    KLY_EXPECT(count < 40);
    kly_celestial_eval(&d, (found + 0.5) * D, (KlyDVec3){ 0, 0, 0 }, &s);
    const KlyCelestialBody *a = &s.bodies[0], *b = &s.bodies[1];
    float sep = angle_deg(a->direction, b->direction);
    fprintf(stderr, "    separation %.2f deg, sizes %.4f / %.4f\n", sep, a->angular_radius, b->angular_radius);
    KLY_EXPECT(sep > 1.0f && sep < 8.0f);
    KLY_EXPECT(b->angular_radius < a->angular_radius);
    KLY_EXPECT(b->color.z > b->color.y); /* violet */
    KLY_EXPECT(a->shadows && b->shadows);
}

/* Moons: an orbit through the plane hides it underneath; one above the
 * plane is lit from its suns' side; a wandering one's cycles differ in
 * length and some run backwards; colour cycles. */
KLY_TEST(celestial_moons) {
    KlyCelestialDesc d;
    kly_celestial_lattice_example(&d);
    double D = d.calendar.day_seconds;
    KlyCelestialState s;
    /* through the plane: hidden for about half the cycle */
    uint32_t hidden = 0, total = 0, under = 0;
    for (int i = 0; i < 70; ++i) {
        kly_celestial_eval(&d, d.start + i * 0.5 * D, (KlyDVec3){ 0, 0, 0 }, &s);
        const KlyCelestialBody *m = first_moon(&s, 1);
        KLY_REQUIRE(m != NULL);
        total++;
        hidden += !m->visible;
        under += m->position.y < 0;
        if (m->position.y < 0) KLY_EXPECT(!m->visible && m->light == 0);
    }
    fprintf(stderr, "    through-orbit moon hidden %u / %u (under the plane %u)\n", hidden, total, under);
    KLY_EXPECT(under > total / 3 && under < 2 * total / 3);
    /* above: always above the plane, its distance and size change */
    float rmin = 1e9f, rmax = 0;
    for (int i = 0; i < 28; ++i) { /* seen from off the circle's centre */
        kly_celestial_eval(&d, d.start + i * D, (KlyDVec3){ 1.5e6, 0, 0 }, &s);
        const KlyCelestialBody *m = first_moon(&s, 0);
        KLY_EXPECT(m->position.y > 0);
        rmin = KLY_MIN(rmin, m->angular_radius);
        rmax = KLY_MAX(rmax, m->angular_radius);
        /* lit from the side its strongest light is on */
        KLY_EXPECT(kly_v3_len2(m->light_direction) > 0.99f);
    }
    KLY_EXPECT(rmax > rmin * 1.2f);
    /* the wanderer: cycle lengths vary, some cycles are retrograde */
    double prev = -1;
    float lens_min = 1e9f, lens_max = 0;
    uint32_t retro = 0, cycles = 0;
    double last_start = 0;
    for (int i = 0; i < 4000; ++i) {
        kly_celestial_eval(&d, d.start + i * 0.25 * D, (KlyDVec3){ 0, 0, 0 }, &s);
        const KlyCelestialBody *m = first_moon(&s, 2);
        if (prev >= 0 && m->phase < prev - 0.5) { /* a new cycle */
            double start = i * 0.25;
            if (last_start > 0) {
                lens_min = KLY_MIN(lens_min, (float)(start - last_start));
                lens_max = KLY_MAX(lens_max, (float)(start - last_start));
            }
            last_start = start;
            cycles++;
            retro += m->retrograde;
        }
        prev = m->phase;
    }
    fprintf(stderr, "    wanderer: %u cycles, %.1f..%.1f days, %u retrograde\n", cycles, lens_min, lens_max, retro);
    KLY_EXPECT(lens_min >= 29.7f && lens_max <= 42.3f && lens_max - lens_min > 4.0f);
    KLY_EXPECT(retro > 0 && retro < cycles);
    /* its colour moves through the cycle: blue, green, amber */
    KlyCelestialMoon w = d.moons[2];
    w.period_max = 0;
    d.moons[2] = w;
    kly_celestial_eval(&d, (0.0 - w.phase_offset) * w.period * D, (KlyDVec3){ 0, 0, 0 }, &s);
    KlyVec3 c0 = first_moon(&s, 2)->color;
    kly_celestial_eval(&d, (2.0 / 3.0 - w.phase_offset) * w.period * D, (KlyDVec3){ 0, 0, 0 }, &s);
    KlyVec3 c2 = first_moon(&s, 2)->color;
    KLY_EXPECT(c0.z > c0.x && c2.x > c2.z);
}

/* Tides: the sum of each body's pull; bodies lined up raise more than
 * bodies at right angles; the rate follows the height. */
KLY_TEST(celestial_tides) {
    KlyCelestialDesc d;
    kly_celestial_earth(&d, 0.0, 0.0, 2024, 3, 20, 12.0);
    KlyTide t;
    /* the spring tide range (new moon) is larger than the neap range (first quarter) */
    double fresh = kly_calendar_gregorian_time(2024, 1, 11, 0.0), quarter = kly_calendar_gregorian_time(2024, 1, 18, 0.0);
    float range[2];
    for (int k = 0; k < 2; ++k) {
        float lo = 1e9f, hi = -1e9f;
        for (int h = 0; h < 48; ++h) {
            kly_celestial_tide(&d, (k ? quarter : fresh) + h * 1800.0, (KlyDVec3){ 0, 0, 0 }, &t);
            lo = KLY_MIN(lo, t.height);
            hi = KLY_MAX(hi, t.height);
        }
        range[k] = hi - lo;
    }
    fprintf(stderr, "    spring range %.3f m, neap %.3f m\n", range[0], range[1]);
    KLY_EXPECT(range[0] > 1.5f * range[1]);
    /* the rate is the height's slope */
    KlyTide a, b;
    kly_celestial_tide(&d, fresh, (KlyDVec3){ 0, 0, 0 }, &a);
    kly_celestial_tide(&d, fresh + 600.0, (KlyDVec3){ 0, 0, 0 }, &b);
    KLY_EXPECT_NEAR((b.height - a.height) / 600.0f, 0.5f * (a.rate + b.rate), 2e-5);
    /* the mean level carries through; no moons, no sun: flat */
    d.tides.mean = 3.0f;
    d.moon_count = 0;
    d.suns[0].tide = 0;
    kly_celestial_tide(&d, fresh, (KlyDVec3){ 0, 0, 0 }, &t);
    KLY_EXPECT_NEAR(t.height, 3.0, 1e-6);
    KLY_EXPECT_NEAR(t.rate, 0.0, 1e-9);
}

/* Shapes: an ellipsoid's radii, a box mesh's (each ray from the centre to
 * its farthest crossing), lumps make a lumpy shape. */
KLY_TEST(celestial_shapes) {
    float *r = kly_alloc(sizeof(float) * KLY_CELESTIAL_SHAPE_W * KLY_CELESTIAL_SHAPE_H);
    KlyCelestialMoon m;
    kly_celestial_moon_default(&m);
    m.shape = kly_v3(1.0f, 0.5f, 1.0f);
    kly_celestial_shape_procedural(&m, r);
    KLY_EXPECT_NEAR(kly_celestial_shape_radius(r, kly_v3(1, 0, 0)), 1.0, 0.02);
    KLY_EXPECT_NEAR(kly_celestial_shape_radius(r, kly_v3(0, 1, 0)), 0.5, 0.03);
    /* a 2 x 1 x 1 box */
    KlyVec3 v[8];
    for (int i = 0; i < 8; ++i) v[i] = kly_v3(i & 1 ? 1.0f : -1.0f, i & 2 ? 0.5f : -0.5f, i & 4 ? 0.5f : -0.5f);
    static const uint32_t idx[36] = { 0, 1, 3, 0, 3, 2, 4, 6, 7, 4, 7, 5, 0, 4, 5, 0, 5, 1,
                                      2, 3, 7, 2, 7, 6, 0, 2, 6, 0, 6, 4, 1, 5, 7, 1, 7, 3 };
    kly_celestial_shape_mesh(v, 8, idx, 36, r);
    /* normalised to the farthest sample (near a corner, sqrt(1.5) from the centre) */
    double corner = sqrt(1.0 + 0.25 + 0.25);
    KLY_EXPECT_NEAR(kly_celestial_shape_radius(r, kly_v3(1, 0, 0)), 1.0 / corner, 0.06);
    KLY_EXPECT_NEAR(kly_celestial_shape_radius(r, kly_v3(0, 1, 0)), 0.5 / corner, 0.04);
    KLY_EXPECT_NEAR(kly_celestial_shape_radius(r, kly_v3(0, 0, 1)), 0.5 / corner, 0.04);
    m.shape = kly_v3(1, 1, 1);
    m.lumps = 1.0f;
    kly_celestial_shape_procedural(&m, r);
    float lo = 2, hi = 0;
    for (uint32_t i = 0; i < KLY_CELESTIAL_SHAPE_W * KLY_CELESTIAL_SHAPE_H; ++i) lo = KLY_MIN(lo, r[i]), hi = KLY_MAX(hi, r[i]);
    KLY_EXPECT(hi == 1.0f && lo < 0.9f);
    kly_free(r);
}

/* The file format: written and read back gives the same desc. */
KLY_TEST(celestial_round_trip) {
    KlyCelestialDesc a, b;
    for (int k = 0; k < 2; ++k) {
        if (k == 0) kly_celestial_lattice_example(&a);
        else kly_celestial_earth(&a, 51.5, -0.12, 2024, 6, 21, 12.5);
        if (k == 0) {
            a.calendar.year_count = 1;
            a.calendar.years[0] = (KlyCalendarYear){ 3, 329, 32 };
        }
        KlyKdlDoc doc;
        kly_kdl_init(&doc);
        kly_celestial_write(&a, &doc, NULL);
        KlyStrBuf sb = { 0 };
        kly_kdl_write(&doc.root, &sb);
        KlyKdlDoc back;
        kly_kdl_init(&back);
        KLY_REQUIRE(kly_kdl_parse(&back, (KlyStr){ sb.data, sb.len }));
        kly_celestial_read(kly_kdl_child(&back.root, "celestial"), &b);
        KLY_EXPECT_NEAR(b.start, a.start, 1e-6);
        b.start = a.start;
        KLY_EXPECT(memcmp(&a, &b, sizeof a) == 0);
        if (memcmp(&a, &b, sizeof a) != 0) fprintf(stderr, "%.*s\n", (int)sb.len, sb.data);
        kly_sb_free(&sb);
        kly_kdl_free(&doc);
        kly_kdl_free(&back);
    }
}

static const char *repo_root(void) {
    static char root[1024];
    if (root[0]) return root;
    snprintf(root, sizeof root, "%s", __FILE__);
    for (int k = 0; k < 2; ++k) {
        char *slash = strrchr(root, '/');
        if (!slash) slash = strrchr(root, '\\');
        if (slash) *slash = 0;
        else snprintf(root, sizeof root, ".");
    }
    return root;
}

/* The sky fixtures (tests/fixtures/sky/<name>.ksky) are the presets as
 * saved: they load back to them (KLY_UPDATE_GOLDEN=1 writes them again). */
KLY_TEST(celestial_fixtures) {
    const char *names[] = { "lattice_plane", "earth_greenwich" };
    for (uint32_t k = 0; k < KLY_ARRAY_COUNT(names); ++k) {
        KlyCelestialDesc want, got;
        if (k == 0) kly_celestial_lattice_example(&want);
        else kly_celestial_earth(&want, 51.4769, 0.0, 2024, 6, 21, 12.0);
        char path[1200];
        snprintf(path, sizeof path, "%s/tests/fixtures/sky/%s.ksky", repo_root(), names[k]);
        const char *upd = getenv("KLY_UPDATE_GOLDEN");
        if (upd && *upd == '1') KLY_EXPECT(kly_celestial_save(&want, path));
        KLY_REQUIRE(kly_celestial_load(path, &got));
        KLY_EXPECT_NEAR(got.start, want.start, 1e-6);
        got.start = want.start;
        KLY_EXPECT(memcmp(&want, &got, sizeof want) == 0);
    }
}

/* Determinism: the same states (hashes) from 1 and 4 workers evaluating
 * many times in any order, and twice in a row. */
typedef struct EvalJob {
    const KlyCelestialDesc *d;
    uint64_t *hashes;
} EvalJob;

static void eval_one(EvalJob *j, uint32_t i) {
    KlyCelestialState s;
    double t = j->d->start + (double)i * 3517.25;
    kly_celestial_eval(j->d, t, (KlyDVec3){ (double)i * 13.0, 2.0, -(double)i * 7.0 }, &s);
    j->hashes[i] = kly_celestial_state_hash(&s);
}

static void eval_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    (void)chunk;
    for (uint32_t i = begin; i < end; ++i) eval_one(ctx, i);
}

KLY_TEST(celestial_deterministic_across_workers) {
    enum { N = 512 };
    KlyCelestialDesc d[2];
    kly_celestial_lattice_example(&d[0]);
    kly_celestial_earth(&d[1], 35.0, 139.0, 2030, 3, 1, 0.0);
    for (int k = 0; k < 2; ++k) {
        uint64_t *h1 = kly_alloc(sizeof(uint64_t) * N), *h4 = kly_alloc(sizeof(uint64_t) * N);
        for (uint32_t i = 0; i < N; ++i) eval_one(&(EvalJob){ &d[k], h1 }, i);
        KlyJobSystem *js = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 4, .name = "celestial" });
        EvalJob j = { &d[k], h4 };
        kly_job_parallel_for(js, N, 8, eval_chunk, &j);
        kly_jobs_destroy(js);
        KLY_EXPECT(memcmp(h1, h4, sizeof(uint64_t) * N) == 0);
        uint32_t distinct = 0;
        for (uint32_t i = 1; i < N; ++i) distinct += h1[i] != h1[i - 1];
        KLY_EXPECT(distinct > N - 4);
        kly_free(h1);
        kly_free(h4);
    }
}

/* The black body: hot is blue, cool is amber, the Sun white. */
KLY_TEST(celestial_blackbody) {
    KlyVec3 sun = kly_celestial_blackbody(5778), hot = kly_celestial_blackbody(10000), cool = kly_celestial_blackbody(3000);
    KLY_EXPECT_NEAR(sun.x, 1.0, 1e-4);
    KLY_EXPECT_NEAR(sun.z, 1.0, 1e-4);
    KLY_EXPECT(hot.z > hot.x * 1.3f);
    KLY_EXPECT(cool.x > cool.z * 2.0f);
}
