/* Klytotech editor — the Environment panel's sky section: a world's
 * suns, moons, stars, calendar and tides (the `celestial` node of its
 * environment, kly/celestial.h). Presets (Earth at a place and date, the
 * generic plane example), lists of suns, seasons and moons, and a preview
 * time the viewport shows (not saved: ed->vp.sky_preview). */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/celestial.h"
#include "kly/fs.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* Earth preset inputs and the years file, kept between frames. */
static double earth_lat = 51.48, earth_lon = 0.0;
static int64_t earth_y = 2024, earth_m = 6, earth_d = 21;
static char years_path[260];
static char years_error[128];

static bool f32(const char *label, float *v, double speed, double lo, double hi, const char *units) {
    double d = *v;
    if (!kui_prop_float(label, &d, speed, lo, hi, units)) return false;
    *v = (float)d;
    return true;
}

static bool f64(const char *label, double *v, double speed, double lo, double hi, const char *units) {
    return kui_prop_float(label, v, speed, lo, hi, units);
}

static bool u32(const char *label, uint32_t *v, uint32_t lo, uint32_t hi) {
    int64_t x = *v;
    if (!kui_prop_int(label, &x, lo, hi, NULL)) return false;
    *v = (uint32_t)x;
    return true;
}

static bool i32(const char *label, int32_t *v, int32_t lo, int32_t hi) {
    int64_t x = *v;
    if (!kui_prop_int(label, &x, lo, hi, NULL)) return false;
    *v = (int32_t)x;
    return true;
}

static bool color3(const char *label, KlyVec3 *v) {
    float c[4] = { v->x, v->y, v->z, 1 };
    if (!kui_prop_color(label, c, false)) return false;
    *v = kly_v3(c[0], c[1], c[2]);
    return true;
}

static bool vec3(const char *label, KlyVec3 *v, float speed, float lo, float hi) {
    float c[3] = { v->x, v->y, v->z };
    if (!kui_prop_vec(label, c, 3, speed, lo, hi, NULL)) return false;
    *v = kly_v3(c[0], c[1], c[2]);
    return true;
}

static bool text(const char *label, char *buf, size_t cap) { return kui_prop_text(label, buf, cap); }

static bool enumv(const char *label, uint32_t *v, const char *const *names, uint32_t n) {
    int64_t vals[8], x = *v;
    for (uint32_t i = 0; i < n && i < 8; i++) vals[i] = i;
    if (!kui_prop_enum(label, &x, names, vals, n)) return false;
    *v = (uint32_t)x;
    return true;
}

static bool look(const char *prefix, KlyCelestialLook *l) {
    char b[64];
    bool ch = false;
#define L(name) (snprintf(b, sizeof b, "%s%s", prefix, name), b)
    ch |= f32(L("temperature"), &l->temperature, 10.0, 0.0, 60000.0, "K");
    ch |= color3(L("tint"), &l->tint);
    ch |= f32(L("intensity"), &l->intensity, 0.01, 0.0, 100.0, NULL);
    ch |= f32(L("diameter"), &l->angular_diameter, 0.01, 0.001, 60.0, "deg");
    ch |= f32(L("limb darkening"), &l->limb_darkening, 0.01, 0.0, 1.0, NULL);
    ch |= f32(L("corona"), &l->corona, 0.01, 0.0, 10.0, NULL);
    ch |= f32(L("spots"), &l->spots, 0.01, 0.0, 1.0, NULL);
#undef L
    return ch;
}

/* The date and time of day `t` shows, as text. */
static void date_text(const KlyCelestialDesc *c, double t, char *out, size_t cap) {
    KlyCalendarDate d;
    kly_calendar_date(&c->calendar, c->seed, t, &d);
    int n = snprintf(out, cap, "Year %d, ", d.year);
    if (d.intercalary) n += snprintf(out + n, cap - (size_t)KLY_MIN((size_t)n, cap), "%s %u", c->calendar.intercalary_name, d.day_of_month + 1);
    else if (c->calendar.kind == KLY_CALENDAR_GREGORIAN || d.month >= c->calendar.month_count)
        n += snprintf(out + n, cap - (size_t)KLY_MIN((size_t)n, cap), "month %u day %u", d.month + 1, d.day_of_month + 1);
    else n += snprintf(out + n, cap - (size_t)KLY_MIN((size_t)n, cap), "%s %u", c->calendar.months[d.month].name, d.day_of_month + 1);
    for (uint32_t i = 0; i < d.unit_count && (size_t)n < cap; i++)
        n += snprintf(out + n, cap - (size_t)n, i ? ":%02u" : ", %u", d.units[i]);
}

static bool calendar_props(KlyEditor *ed, KlyCelestialDesc *c) {
    (void)ed;
    KlyCalendarDesc *k = &c->calendar;
    bool ch = false;
    static const char *const kinds[] = { "Gregorian", "Custom" };
    uint32_t kind = k->kind;
    if (enumv("Calendar", &kind, kinds, 2)) {
        double keep = c->start;
        kly_calendar_default(k, (KlyCalendarKind)kind);
        c->start = keep;
        ch = true;
    }
    if (k->kind == KLY_CALENDAR_GREGORIAN) {
        ch |= f32("UTC offset", &k->utc_offset, 0.25, -14.0, 14.0, "h");
        return ch;
    }
    ch |= f64("Day length", &k->day_seconds, 10.0, 1.0, 1e7, "s");
    ch |= i32("First year", &k->first_year, -1000000, 1000000);
    kui_prop_label("Day units", "Subdivisions of the day, largest first: name and how many of it the next larger holds");
    for (uint32_t i = 0; i < k->unit_count; i++) {
        igPushID_Int((int)i);
        ch |= text("Unit name", k->units[i].name, sizeof k->units[i].name);
        ch |= u32("Unit count", &k->units[i].count, 1, 100000);
        igPopID();
    }
    if (k->unit_count < KLY_CALENDAR_MAX_UNITS && kui_button("Add unit")) {
        snprintf(k->units[k->unit_count].name, sizeof k->units[0].name, "Unit %u", k->unit_count + 1);
        k->units[k->unit_count++].count = 10;
        ch = true;
    }
    if (k->unit_count) {
        igSameLine(0, -1);
        if (kui_button("Remove unit")) k->unit_count--, ch = true;
    }
    kui_prop_label("Months", "The regular days of a year");
    for (uint32_t i = 0; i < k->month_count; i++) {
        igPushID_Int(100 + (int)i);
        ch |= text("Month name", k->months[i].name, sizeof k->months[i].name);
        ch |= u32("Month days", &k->months[i].days, 1, 10000);
        igPopID();
    }
    if (k->month_count < KLY_CALENDAR_MAX_MONTHS && kui_button("Add month")) {
        snprintf(k->months[k->month_count].name, sizeof k->months[0].name, "Month %u", k->month_count + 1);
        k->months[k->month_count++].days = 30;
        ch = true;
    }
    if (k->month_count > 1) {
        igSameLine(0, -1);
        if (kui_button("Remove month")) k->month_count--, ch = true;
    }
    ch |= u32("Leap every (years)", &k->leap_every, 0, 100000);
    ch |= u32("Leap days", &k->leap_days, 0, 1000);
    ch |= u32("Intercalary min", &k->intercalary_min, 0, 1000);
    ch |= u32("Intercalary max", &k->intercalary_max, 0, 1000);
    ch |= text("Intercalary name", k->intercalary_name, sizeof k->intercalary_name);
    char label[64];
    snprintf(label, sizeof label, "%u authored years", k->year_count);
    kui_prop_label(label, "Years with set lengths (they override the rule)");
    text("Years file (JSON)", years_path, sizeof years_path);
    ed_kui_anchor("Years file (JSON)");
    if (kui_button("Import years")) {
        size_t size = 0;
        char *json = kly_fs_read(years_path, &size);
        years_error[0] = 0;
        if (!json) snprintf(years_error, sizeof years_error, "can't read %s", years_path);
        else if (kly_calendar_import_years(k, json, years_error, sizeof years_error)) ch = true;
        kly_free(json);
    }
    ed_kui_anchor("Import years");
    if (k->year_count) {
        igSameLine(0, -1);
        if (kui_button("Clear years")) k->year_count = 0, ch = true;
    }
    if (years_error[0]) kui_text_error(KUI_ICON_ERROR " %s", years_error);
    return ch;
}

static bool suns_props(KlyCelestialDesc *c) {
    bool ch = false;
    for (uint32_t i = 0; i < c->sun_count; i++) {
        KlyCelestialSun *s = &c->suns[i];
        igPushID_Int(200 + (int)i);
        char head[64];
        snprintf(head, sizeof head, "Sun %u: %s", i + 1, s->name);
        kui_prop_label(head, NULL);
        ch |= text("Name", s->name, sizeof s->name);
        ch |= look("Sun ", &s->look);
        ch |= kui_prop_bool("Casts shadows", &s->shadows);
        ch |= f32("Tide", &s->tide, 0.01, 0.0, 100.0, NULL);
        ch |= f32("Offset along", &s->offset_along, 0.1, -360.0, 360.0, "deg");
        ch |= f32("Offset across", &s->offset_across, 0.1, -90.0, 90.0, "deg");
        ch |= f32("Orbit period", &s->orbit_period, 0.1, 0.0, 1e6, "days");
        if (kui_button("Remove sun")) {
            memmove(s, s + 1, sizeof *s * (c->sun_count - i - 1));
            c->sun_count--;
            ch = true;
        }
        igPopID();
    }
    if (c->sun_count < KLY_CELESTIAL_MAX_SUNS && kui_button("Add sun")) {
        kly_celestial_sun_default(&c->suns[c->sun_count]);
        snprintf(c->suns[c->sun_count].name, sizeof c->suns[0].name, "Sun %u", c->sun_count + 1);
        c->sun_count++;
        ch = true;
    }
    ed_kui_anchor("Add sun");
    return ch;
}

static bool lattice_props(KlyCelestialDesc *c) {
    KlyCelestialLattice *l = &c->lattice;
    bool ch = kui_prop_bool("Sun lattice", &l->enabled);
    if (!l->enabled) return ch;
    ch |= f64("Spacing", &l->spacing, 1e4, 1.0, 1e12, "m");
    ch |= f64("Row spacing", &l->row_spacing, 1e4, 0.0, 1e12, "m");
    ch |= f64("Height", &l->height, 1e3, 1.0, 1e12, "m");
    ch |= f64("Speed", &l->speed, 1.0, 0.0, 1e9, "m/s");
    ch |= look("Lattice ", &l->look);
    ch |= f32("Size variation", &l->size_variation, 0.01, 0.0, 0.9, NULL);
    ch |= f32("Temperature min", &l->temperature_min, 10.0, 0.0, 60000.0, "K");
    ch |= f32("Temperature max", &l->temperature_max, 10.0, 0.0, 60000.0, "K");
    ch |= f32("Companion chance", &l->companion_chance, 0.0001, 0.0, 1.0, NULL);
    ch |= f32("Companion offset", &l->companion_offset, 0.1, -90.0, 90.0, "deg");
    ch |= look("Companion ", &l->companion);
    ch |= u32("Suns evaluated", &l->visible, 0, 16);
    ch |= f32("Lattice tide", &l->tide, 0.01, 0.0, 100.0, NULL);
    ch |= f64("Home x", &c->home_x, 100.0, -1e12, 1e12, "m");
    ch |= f64("Home z", &c->home_z, 100.0, -1e12, 1e12, "m");
    kui_prop_label("Seasons", "As seen from home: culmination, rise offset and day length through the year");
    for (uint32_t i = 0; i < c->season_count; i++) {
        KlyCelestialSeason *s = &c->seasons[i];
        igPushID_Int(300 + (int)i);
        ch |= f32("At (year)", &s->at, 0.005, 0.0, 1.0, NULL);
        ch |= f32("Culmination", &s->elevation, 0.1, 0.0, 180.0, "deg");
        ch |= f32("Rise offset", &s->yaw, 0.1, -90.0, 90.0, "deg");
        ch |= f32("Day length", &s->day_length, 0.001, 0.5, 2.0, NULL);
        if (kui_button("Remove season")) {
            memmove(s, s + 1, sizeof *s * (c->season_count - i - 1));
            c->season_count--;
            ch = true;
        }
        igPopID();
    }
    if (c->season_count < KLY_CELESTIAL_MAX_SEASONS && kui_button("Add season")) {
        c->seasons[c->season_count++] = (KlyCelestialSeason){ c->season_count ? 0.5f : 0.0f, 60.0f, 0.0f, 1.0f };
        ch = true;
    }
    return ch;
}

static bool moons_props(KlyEditor *ed, KlyCelestialDesc *c) {
    static const char *const orbits[] = { "Path", "Through the plane", "Above the plane" };
    static const char *const mesh_exts[] = { ".glb", ".gltf", ".obj", ".fbx" };
    static const char *const image_exts[] = { ".png", ".jpg", ".jpeg", ".tga", ".exr", ".hdr" };
    bool ch = false;
    for (uint32_t i = 0; i < c->moon_count; i++) {
        KlyCelestialMoon *m = &c->moons[i];
        igPushID_Int(400 + (int)i);
        char head[64];
        snprintf(head, sizeof head, "Moon %u: %s", i + 1, m->name);
        kui_prop_label(head, NULL);
        ch |= text("Name", m->name, sizeof m->name);
        if (c->world == KLY_CELESTIAL_SPHERE) ch |= kui_prop_bool("Earth's Moon", &m->earth);
        if (!m->earth) {
            ch |= enumv("Orbit", &m->orbit, orbits, 3);
            ch |= f32("Period", &m->period, 0.01, 0.01, 1e5, "days");
            ch |= f32("Period max", &m->period_max, 0.01, 0.0, 1e5, "days");
            ch |= f32("Phase offset", &m->phase_offset, 0.005, 0.0, 1.0, NULL);
            ch |= f32("Inclination", &m->inclination, 0.1, -90.0, 90.0, "deg");
            ch |= f32("Node period", &m->node_period, 1.0, 0.0, 1e6, "days");
            ch |= f32("Retrograde chance", &m->retrograde_chance, 0.01, 0.0, 1.0, NULL);
            ch |= f32("Vanish chance", &m->vanish_chance, 0.01, 0.0, 1.0, NULL);
            ch |= f32("Hidden from", &m->hide_from, 0.005, 0.0, 1.0, NULL);
            ch |= f32("Hidden to", &m->hide_to, 0.005, 0.0, 1.0, NULL);
            if (c->world == KLY_CELESTIAL_PLANE && m->orbit != KLY_ORBIT_PATH) {
                float cc[3] = { (float)m->center.x, (float)m->center.y, (float)m->center.z };
                if (kui_prop_vec("Orbit centre", cc, 3, 1000.0f, -1e12f, 1e12f, "m")) {
                    m->center = kly_dv3(cc[0], cc[1], cc[2]);
                    ch = true;
                }
                ch |= f64("Orbit radius", &m->radius, 1000.0, 1.0, 1e12, "m");
                ch |= f32("Orbit heading", &m->heading, 0.5, -360.0, 360.0, "deg");
            }
        }
        ch |= f32("Diameter", &m->angular_diameter, 0.01, 0.001, 90.0, "deg");
        ch |= f32("Albedo", &m->albedo, 0.01, 0.0, 1.0, NULL);
        ch |= color3("Tint", &m->tint);
        ch |= u32("Colours through a cycle", &m->color_count, 0, KLY_CELESTIAL_MAX_COLORS);
        for (uint32_t k = 0; k < m->color_count; k++) {
            igPushID_Int((int)k);
            ch |= color3("Colour", &m->colors[k]);
            igPopID();
        }
        ch |= f32("Tide", &m->tide, 0.01, 0.0, 100.0, NULL);
        ch |= f32("Tide max", &m->tide_max, 0.01, 0.0, 100.0, NULL);
        ch |= ed_settings_asset_field(ed, "Texture", &m->texture, image_exts, KLY_ARRAY_COUNT(image_exts));
        ch |= ed_settings_asset_field(ed, "Mesh", &m->mesh, mesh_exts, KLY_ARRAY_COUNT(mesh_exts));
        if (!m->mesh) {
            ch |= vec3("Shape", &m->shape, 0.01f, 0.05f, 1.0f);
            ch |= f32("Lumps", &m->lumps, 0.01, 0.0, 1.0, NULL);
        }
        if (!m->texture) ch |= u32("Seas", &m->maria, 0, 12);
        ch |= u32("Seed", &m->seed, 0, 0x7fffffff);
        ch |= f32("Spin period", &m->spin_period, 0.01, 0.0, 1e5, "days");
        if (kui_button("Remove moon")) {
            memmove(m, m + 1, sizeof *m * (c->moon_count - i - 1));
            c->moon_count--;
            ch = true;
        }
        igPopID();
    }
    if (c->moon_count < KLY_CELESTIAL_MAX_MOONS && kui_button("Add moon")) {
        KlyCelestialMoon *m = &c->moons[c->moon_count];
        kly_celestial_moon_default(m);
        snprintf(m->name, sizeof m->name, "Moon %u", c->moon_count + 1);
        m->seed = 17u * (c->moon_count + 1);
        if (c->world == KLY_CELESTIAL_PLANE) {
            m->orbit = KLY_ORBIT_ABOVE;
            m->center = kly_dv3(c->home_x, 1e6, c->home_z);
            m->radius = 2e6;
        }
        c->moon_count++;
        ch = true;
    }
    ed_kui_anchor("Add moon");
    ch |= f32("Moonlight", &c->moonlight, 0.001, 0.0, 1.0, NULL);
    return ch;
}

static bool stars_props(KlyCelestialDesc *c) {
    static const char *const kinds[] = { "None", "Catalogue", "Procedural" };
    KlyCelestialStars *s = &c->stars;
    bool ch = enumv("Stars", &s->kind, kinds, 3);
    if (s->kind == KLY_STARS_NONE) return ch;
    ch |= f32("Star brightness", &s->brightness, 0.01, 0.0, 100.0, NULL);
    if (s->kind == KLY_STARS_CATALOGUE) ch |= f32("Faintest magnitude", &s->magnitude_limit, 0.05, -2.0, 8.0, NULL);
    else ch |= f32("Star density", &s->density, 0.005, 0.0, 1.0, "/deg2");
    ch |= f32("Twinkle", &s->twinkle, 0.01, 0.0, 1.0, NULL);
    if (s->kind == KLY_STARS_PROCEDURAL) ch |= u32("Star seed", &s->seed, 0, 0x7fffffff);
    if (!(c->world == KLY_CELESTIAL_SPHERE && c->earth)) {
        ch |= f32("Axis azimuth", &s->axis_azimuth, 0.5, -360.0, 360.0, "deg");
        ch |= f32("Axis elevation", &s->axis_elevation, 0.5, -90.0, 90.0, "deg");
        ch |= f32("Rotation period", &s->rotation_period, 0.01, -1.0, 1e6, "days");
        ch |= f32("Yearly drift", &s->drift, 0.01, -10.0, 10.0, "turns");
    }
    return ch;
}

bool ed_celestial_props(KlyEditor *ed, KlyCelestialDesc *c) {
    bool ch = false;
    if (kui_prop_bool("Suns, moons and stars", &c->enabled)) {
        if (c->enabled && !c->sun_count && !c->lattice.enabled)
            kly_celestial_earth(c, earth_lat, earth_lon, (int32_t)earth_y, (uint32_t)earth_m, (uint32_t)earth_d, 12.0);
        ch = true;
    }
    ed_kui_anchor("Suns, moons and stars");
    if (!c->enabled) return ch;

    /* presets */
    kui_prop_label("Presets", "Replace the whole system");
    if (kui_button("Earth")) {
        kly_celestial_earth(c, earth_lat, earth_lon, (int32_t)earth_y, (uint32_t)earth_m, (uint32_t)earth_d, 12.0);
        ed->vp.sky_preview = 0;
        ch = true;
    }
    ed_kui_anchor("Earth");
    igSameLine(0, -1);
    if (kui_button("Lattice plane, three moons")) {
        kly_celestial_lattice_example(c);
        ed->vp.sky_preview = 0;
        ch = true;
    }
    ed_kui_anchor("Lattice plane, three moons");
    kui_prop_float("Earth latitude", &earth_lat, 0.1, -90.0, 90.0, "deg");
    kui_prop_float("Earth longitude", &earth_lon, 0.1, -180.0, 180.0, "deg");
    kui_prop_int("Earth year", &earth_y, -4000, 4000, NULL);
    kui_prop_int("Earth month", &earth_m, 1, 12, NULL);
    kui_prop_int("Earth day", &earth_d, 1, 31, NULL);

    /* preview */
    double day = kly_calendar_day_seconds(&c->calendar);
    char when[160];
    date_text(c, c->start + ed->vp.sky_preview, when, sizeof when);
    kui_prop_readonly("Preview", "%s", when);
    kui_tooltip("The date and time the viewport's sky shows (not saved)");
    ed_kui_anchor("env.preview_date");
    ed_kui_anchor(when); /* found by the date it shows */
    double days = floor(ed->vp.sky_preview / day), hours = (ed->vp.sky_preview - days * day) / day * 24.0;
    bool moved = kui_prop_float("Preview day", &days, 0.25, -100000.0, 100000.0, "days");
    moved |= kui_prop_float("Preview time of day", &hours, 0.05, 0.0, 24.0, "h");
    ed_kui_anchor("Preview day");
    if (moved) ed->vp.sky_preview = floor(days) * day + hours / 24.0 * day;
    if (kui_button("Back to the start")) ed->vp.sky_preview = 0;
    igSameLine(0, -1);
    if (kui_button("Start here")) {
        c->start += ed->vp.sky_preview;
        ed->vp.sky_preview = 0;
        ch = true;
    }
    ed_kui_anchor("Start here");
    ch |= f32("Time rate", &c->rate, 1.0, 0.0, 1e6, "x");

    static const char *const worlds[] = { "Sphere (a planet)", "Plane" };
    ch |= enumv("World", &c->world, worlds, 2);
    {
        int64_t seed = (int64_t)(c->seed & 0x7fffffffffffffffull);
        if (kui_prop_int("Seed", &seed, 0, INT64_MAX, NULL)) c->seed = (uint64_t)seed, ch = true;
    }
    ch |= f32("North heading", &c->heading, 0.5, -360.0, 360.0, "deg");
    if (c->world == KLY_CELESTIAL_SPHERE) {
        ch |= kui_prop_bool("Earth", &c->earth);
        ch |= f64("Latitude", &c->latitude, 0.1, -90.0, 90.0, "deg");
        ch |= f64("Longitude", &c->longitude, 0.1, -180.0, 180.0, "deg");
        if (!c->earth) {
            ch |= f32("Axial tilt", &c->axial_tilt, 0.1, 0.0, 180.0, "deg");
            ch |= f32("Year", &c->year_days, 0.1, 0.0, 1e6, "days");
        }
    }
    if (c->world == KLY_CELESTIAL_PLANE || !c->earth || c->calendar.kind != KLY_CALENDAR_GREGORIAN)
        ch |= f32("Noon", &c->noon, 0.005, 0.0, 1.0, "of a day");
    ch |= calendar_props(ed, c);
    ch |= suns_props(c);
    if (c->world == KLY_CELESTIAL_PLANE) ch |= lattice_props(c);
    ch |= moons_props(ed, c);
    ch |= stars_props(c);
    ch |= f32("Tide amplitude", &c->tides.amplitude, 0.01, 0.0, 100.0, "m");
    ch |= f32("Mean sea level", &c->tides.mean, 0.01, -10000.0, 10000.0, "m");
    return ch;
}
