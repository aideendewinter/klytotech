/* Klytotech editor — a world's wind and ocean (the `wind` and `ocean` nodes
 * of its .kworld, kly/water.h), edited in the Environment panel under the
 * sky and fog.
 *
 * Like the environment, every change writes the whole node back (the
 * viewport draws the ocean from it every frame) and a drag is one undo
 * step (the world's settings before it, ed_settings.c). The sky section's
 * preview time (ed->vp.sky_preview, ed_celestial.c) moves the viewport's
 * waves and tide along with the sky, without playing. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/celestial.h"
#include "kly/render.h"
#include "kly/water.h"
#include "kly/world.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static const char *const k_water_after[] = { "environment", "tileset" };

void ed_world_put_wind(KlyWorld *w, const KlyWindDesc *wind) {
    if (!wind) {
        kly_world_extras_set(w, "wind", NULL, NULL, 0);
        return;
    }
    KlyKdlDoc d;
    kly_kdl_init(&d);
    KlyKdlNode *n = kly_wind_write(wind, &d, NULL);
    kly_world_extras_set(w, "wind", n, k_water_after, KLY_ARRAY_COUNT(k_water_after));
    kly_kdl_free(&d);
}

void ed_world_put_ocean(KlyWorld *w, const KlyOceanDesc *ocean) {
    if (!ocean) {
        kly_world_extras_set(w, "ocean", NULL, NULL, 0);
        return;
    }
    static const char *const after[] = { "wind", "environment", "tileset" };
    KlyKdlDoc d;
    kly_kdl_init(&d);
    KlyKdlNode *n = kly_ocean_write(ocean, &d, NULL);
    kly_world_extras_set(w, "ocean", n, after, KLY_ARRAY_COUNT(after));
    kly_kdl_free(&d);
}

static bool v3_same(KlyVec3 a, KlyVec3 b) { return a.x == b.x && a.y == b.y && a.z == b.z; }

static bool look_same(const KlyWaterLook *a, const KlyWaterLook *b) {
    return v3_same(a->shallow_color, b->shallow_color) && v3_same(a->deep_color, b->deep_color) &&
           a->clarity == b->clarity && a->foam == b->foam && a->shore_foam == b->shore_foam &&
           a->refraction == b->refraction && a->ripples == b->ripples;
}

bool ed_wind_same(const KlyWindDesc *a, const KlyWindDesc *b) {
    return a->speed == b->speed && a->direction == b->direction && a->gusts == b->gusts && a->gust_size == b->gust_size &&
           a->variation == b->variation && a->veer == b->veer && a->period == b->period && a->seed == b->seed;
}

bool ed_ocean_same(const KlyOceanDesc *a, const KlyOceanDesc *b) {
    return a->enabled == b->enabled && a->level == b->level && a->tides == b->tides && a->tide_x == b->tide_x &&
           a->tide_z == b->tide_z && a->wave_scale == b->wave_scale && a->wave_length == b->wave_length &&
           a->choppiness == b->choppiness && a->spread == b->spread && a->wave_count == b->wave_count &&
           a->seed == b->seed && a->density == b->density && look_same(&a->look, &b->look);
}

void ed_world_read_water(KlyWorld *w, bool *has_wind, KlyWindDesc *wind, bool *has_ocean, KlyOceanDesc *ocean) {
    kly_world_read_lock(w);
    const KlyKdlNode *root = &kly_world_extras(w)->root;
    const KlyKdlNode *wn = kly_kdl_child(root, "wind"), *on = kly_kdl_child(root, "ocean");
    *has_wind = wn != NULL;
    *has_ocean = on != NULL;
    kly_wind_read(wn, wind);
    kly_ocean_read(on, ocean);
    kly_world_read_unlock(w);
}

/* ---- the public calls (kly/editor.h) ---- */

static KlyWorld *named_world(KlyEditor *ed, const char *world) {
    KlyWorld *w = ed->project && world ? kly_project_world(ed->project, world) : NULL;
    if (!w) ed_settings_fail(ed, "No world \"%s\"", world ? world : "");
    return w;
}

bool kly_editor_wind(KlyEditor *ed, const char *world, KlyWindDesc *out) {
    KlyWorld *w = ed->project && world ? kly_project_world(ed->project, world) : NULL;
    bool has_wind = false, has_ocean;
    KlyOceanDesc ocean;
    if (w) ed_world_read_water(w, &has_wind, out, &has_ocean, &ocean);
    else kly_wind_read(NULL, out);
    return has_wind;
}

bool kly_editor_ocean(KlyEditor *ed, const char *world, KlyOceanDesc *out) {
    KlyWorld *w = ed->project && world ? kly_project_world(ed->project, world) : NULL;
    bool has_wind, has_ocean = false;
    KlyWindDesc wind;
    if (w) ed_world_read_water(w, &has_wind, &wind, &has_ocean, out);
    else kly_ocean_read(NULL, out);
    return has_ocean;
}

bool kly_editor_set_wind(KlyEditor *ed, const char *world, const KlyWindDesc *wind) {
    KlyWorld *w = named_world(ed, world);
    if (!w) return false;
    bool nested = ed_world_edit_active(ed);
    if (!nested) ed_world_edit_begin(ed, w);
    ed_world_put_wind(w, wind);
    if (!nested) ed_world_edit_end(ed, wind ? "Wind" : "Remove wind");
    return true;
}

bool kly_editor_set_ocean(KlyEditor *ed, const char *world, const KlyOceanDesc *ocean) {
    KlyWorld *w = named_world(ed, world);
    if (!w) return false;
    bool nested = ed_world_edit_active(ed);
    if (!nested) ed_world_edit_begin(ed, w);
    ed_world_put_ocean(w, ocean);
    if (!nested) ed_world_edit_end(ed, ocean ? "Ocean" : "Remove ocean");
    return true;
}

/* The tide at the ocean's measuring point, `seconds` (celestial) after the
 * celestial system's start (0 without one, or with tides off). */
double ed_water_tide(KlyWorld *w, const KlyOceanDesc *ocean, double seconds) {
    if (!ocean->tides) return 0;
    kly_world_read_lock(w);
    const KlyKdlNode *env = kly_kdl_child(&kly_world_extras(w)->root, "environment");
    const KlyKdlNode *cn = env ? kly_kdl_child(env, "celestial") : NULL;
    KlyCelestialDesc cel;
    if (cn) kly_celestial_read(cn, &cel);
    kly_world_read_unlock(w);
    if (!cn || !cel.enabled) return 0;
    KlyTide tide;
    kly_celestial_tide(&cel, cel.start + seconds, kly_dv3(ocean->tide_x, 0, ocean->tide_z), &tide);
    return tide.height;
}

/* ---- the viewport's water (ed_viewport.c) ---- */

/* Game seconds the sky's preview time is after the start (the waves' and
 * the wind's clock): celestial seconds over the system's rate. */
static double preview_game_seconds(const KlyEditor *ed, KlyWorld *w) {
    double rate = 1.0;
    kly_world_read_lock(w);
    const KlyKdlNode *env = kly_kdl_child(&kly_world_extras(w)->root, "environment");
    const KlyKdlNode *cn = env ? kly_kdl_child(env, "celestial") : NULL;
    if (cn) {
        KlyCelestialDesc cel;
        kly_celestial_read(cn, &cel);
        if (cel.rate > 0) rate = (double)cel.rate;
    }
    kly_world_read_unlock(w);
    return ed->vp.sky_preview / rate;
}

bool ed_water_view(KlyEditor *ed, KlyWorld *w, KlyDVec3 camera, KlyWaterView *out, bool *has_wind_out, KlyVec3 *wind_out) {
    memset(out, 0, sizeof *out);
    if (wind_out) *wind_out = kly_v3(0, 0, 0);
    if (has_wind_out) *has_wind_out = false;
    if (!w) return false;
    bool has_wind, has_ocean;
    KlyWindDesc wind;
    KlyOceanDesc ocean;
    ed_world_read_water(w, &has_wind, &wind, &has_ocean, &ocean);
    double t = preview_game_seconds(ed, w);
    if (wind_out && has_wind) *wind_out = kly_wind_at(&wind, t, camera.x, camera.z);
    if (has_wind_out) *has_wind_out = has_wind;
    out->camera = camera;
    out->time = t;
    out->ocean = ocean.enabled;
    out->wind = kly_wind_mean(&wind);
    if (ocean.enabled) {
        kly_ocean_waves(&ocean, &wind, &out->waves);
        out->ocean_look = ocean.look;
        out->ocean_level = ocean.level + ed_water_tide(w, &ocean, ed->vp.sky_preview);
    }
    return out->ocean;
}

/* ---- the panel ---- */

static bool f32(const char *label, float *v, double speed, double lo, double hi, const char *units) {
    double d = *v;
    if (!kui_prop_float(label, &d, speed, lo, hi, units)) return false;
    *v = (float)d;
    return true;
}

static bool f64(const char *label, double *v, double speed, double lo, double hi, const char *units) {
    return kui_prop_float(label, v, speed, lo, hi, units);
}

static bool u32(const char *label, uint32_t *v, int64_t lo, int64_t hi) {
    int64_t i = *v;
    if (!kui_prop_int(label, &i, lo, hi, NULL)) return false;
    *v = (uint32_t)i;
    return true;
}

static bool color3(const char *label, KlyVec3 *v) {
    float c[4] = { v->x, v->y, v->z, 1 };
    if (!kui_prop_color(label, c, false)) return false;
    *v = kly_v3(c[0], c[1], c[2]);
    return true;
}

static bool look_props(KlyWaterLook *l) {
    bool ch = false;
    ch |= color3("Shallow colour", &l->shallow_color);
    ch |= color3("Deep colour", &l->deep_color);
    ch |= f32("Clarity", &l->clarity, 0.05, 0.1, 1000.0, "m");
    ch |= f32("Crest foam", &l->foam, 0.01, 0.0, 1.0, NULL);
    ch |= f32("Shore foam", &l->shore_foam, 0.01, 0.0, 10.0, "m");
    ch |= f32("Refraction", &l->refraction, 0.01, 0.0, 1.0, NULL);
    ch |= f32("Ripples", &l->ripples, 0.01, 0.0, 1.0, NULL);
    return ch;
}

void ed_water_sections(KlyEditor *ed, KlyWorld *w) {
    bool has_wind, has_ocean;
    KlyWindDesc wind;
    KlyOceanDesc ocean;
    ed_world_read_water(w, &has_wind, &wind, &has_ocean, &ocean);
    bool wind_ch = false, ocean_ch = false;
    if (kui_component_header("Wind", KUI_ICON_GLOBE, NULL) && kui_props_begin("env.wind")) {
        if (!has_wind)
            kui_text_dim("No wind: foliage sways by World Settings > Terrain (Foliage sway, Wind direction). Any change gives the "
                         "world a wind, which then drives foliage too.");
        else kui_text_dim("The world's one wind: waves, hair and foliage (World Settings > Terrain > Foliage sway scales how much).");
        wind_ch |= f32("Speed", &wind.speed, 0.05, 0.0, 60.0, "m/s");
        wind_ch |= f32("Direction", &wind.direction, 1.0, -360.0, 360.0, "deg");
        wind_ch |= f32("Gusts", &wind.gusts, 0.01, 0.0, 1.0, NULL);
        wind_ch |= f32("Gust size", &wind.gust_size, 0.5, 1.0, 1000.0, "m");
        wind_ch |= f32("Variation", &wind.variation, 0.01, 0.0, 1.0, NULL);
        wind_ch |= f32("Veer", &wind.veer, 0.5, 0.0, 180.0, "deg");
        wind_ch |= f32("Weather period", &wind.period, 1.0, 1.0, 86400.0, "s");
        wind_ch |= u32("Wind seed", &wind.seed, 0, 0xffffffffll);
        if (has_wind && kui_button("Remove wind")) {
            if (!ed_world_edit_active(ed)) ed_world_edit_begin(ed, w);
            ed_world_put_wind(w, NULL);
            ed_world_edit_end(ed, "Remove wind");
            has_wind = false;
            wind_ch = false;
        }
        ed_kui_anchor("Remove wind");
        kui_props_end();
    }
    if (kui_component_header("Ocean", KUI_ICON_GLOBE, NULL) && kui_props_begin("env.ocean")) {
        bool on = has_ocean && ocean.enabled;
        if (kui_prop_bool("Ocean", &on)) {
            ocean.enabled = on;
            ocean_ch = true;
        }
        ed_kui_anchor("Ocean");
        if (has_ocean) {
            ocean_ch |= f64("Sea level", &ocean.level, 0.05, -100000.0, 100000.0, "m");
            ocean_ch |= kui_prop_bool("Tides", &ocean.tides);
            if (ocean.tides) {
                ocean_ch |= f64("Tide measured at X", &ocean.tide_x, 1.0, -1e9, 1e9, "m");
                ocean_ch |= f64("Tide measured at Z", &ocean.tide_z, 1.0, -1e9, 1e9, "m");
            }
            ocean_ch |= f32("Wave height", &ocean.wave_scale, 0.01, 0.0, 10.0, NULL);
            ocean_ch |= f32("Longest wave", &ocean.wave_length, 0.5, 0.0, 600.0, "m");
            ocean_ch |= f32("Choppiness", &ocean.choppiness, 0.01, 0.0, 1.0, NULL);
            ocean_ch |= f32("Spread", &ocean.spread, 0.5, 0.0, 180.0, "deg");
            ocean_ch |= u32("Waves", &ocean.wave_count, 1, KLY_OCEAN_MAX_WAVES);
            ocean_ch |= u32("Wave seed", &ocean.seed, 0, 0xffffffffll);
            ocean_ch |= f32("Density", &ocean.density, 1.0, 1.0, 20000.0, "kg/m3");
            ocean_ch |= look_props(&ocean.look);
            /* what the sea does: wave height from the wind, the tide now */
            KlyWaveSet ws;
            kly_ocean_waves(&ocean, &wind, &ws);
            char line[160];
            double tide = ed_water_tide(w, &ocean, ed->vp.sky_preview);
            snprintf(line, sizeof line, "Waves %.2f m high (significant), crests up to %.2f m; tide %+.2f m at the preview time",
                     ws.height, ws.max_height, tide);
            kui_text_dim("%s", line);
            if (kui_button("Remove ocean")) {
                if (!ed_world_edit_active(ed)) ed_world_edit_begin(ed, w);
                ed_world_put_ocean(w, NULL);
                ed_world_edit_end(ed, "Remove ocean");
                ocean_ch = false;
            }
            ed_kui_anchor("Remove ocean");
        }
        kui_props_end();
    }
    if (wind_ch || ocean_ch) {
        if (!ed_world_edit_active(ed)) ed_world_edit_begin(ed, w);
        if (wind_ch) ed_world_put_wind(w, &wind);
        if (ocean_ch) ed_world_put_ocean(w, &ocean);
    }
}
