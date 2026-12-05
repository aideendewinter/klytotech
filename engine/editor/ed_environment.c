/* Klytotech editor — the Environment panel: a world's sky, fog, exposure
 * and colour grade (the `environment` node of its .kworld, kly/render.h).
 *
 * The panel edits a KlyEnvironmentDesc read from the node and writes the
 * whole node back on every change (kly_environment_write), so the viewport,
 * which lights the scene from the active world's node every frame, shows a
 * drag as it happens. A drag is one undo step (the world's settings before
 * it, ed_settings.c). A world without the node uses the defaults; the
 * first edit adds it, "Use defaults" removes it. The grade's LUT is an
 * image asset, shown as a thumbnail and applied in the viewport like in
 * the game, as are KlyEnvironment components over the node and KlyLights.
 * Its sky section (ed_celestial.c) edits the world's suns, moons, stars,
 * calendar and tides, with a preview time the viewport shows. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/assets.h"
#include "kly/render.h"
#include "kly/world.h"

#include <math.h>
#include <stdio.h>

bool kly_editor_environment(KlyEditor *ed, const char *world, KlyEnvironmentDesc *out) {
    KlyWorld *w = ed->project && world ? kly_project_world(ed->project, world) : NULL;
    if (!w) {
        kly_environment_default(out);
        return false;
    }
    kly_world_read_lock(w);
    const KlyKdlNode *n = kly_kdl_child(&kly_world_extras(w)->root, "environment");
    kly_environment_read(n, out);
    kly_world_read_unlock(w);
    return n != NULL;
}

bool kly_editor_set_environment(KlyEditor *ed, const char *world, const KlyEnvironmentDesc *env) {
    KlyWorld *w = ed->project && world ? kly_project_world(ed->project, world) : NULL;
    if (!w) {
        ed_settings_fail(ed, "No world \"%s\"", world ? world : "");
        return false;
    }
    bool nested = ed_world_edit_active(ed);
    if (!nested) ed_world_edit_begin(ed, w);
    ed_world_put_environment(w, env);
    if (!nested) ed_world_edit_end(ed, env ? "Environment" : "Environment defaults");
    return true;
}

/* The LUT: an image asset. */
static bool lut_field(KlyEditor *ed, uint64_t *guid) { return ed_settings_asset_field(ed, "LUT", guid, NULL, 0); }

/* The LUT's thumbnail (a 2D strip: cells side by side). */
static void lut_preview(KlyEditor *ed, uint64_t guid) {
    KlyAssetDb *db = kly_editor_assets(ed);
    KlyAssetInfo info;
    if (!guid || !db || !kly_assets_info(db, guid, &info)) return;
    uint64_t tex = info.cook_key ? ed_gpu_thumbnail(ed->gpu, guid, info.cook_key, 2) : 0;
    kui_prop_label("LUT preview", "The look-up table image (the viewport and the game apply it)");
    if (tex) {
        ImTextureRef_c ref = { NULL, tex };
        float wdt = fminf(igGetContentRegionAvail().x, 256.0f);
        igImage(ref, ed_v2(wdt, wdt * 0.25f), ed_v2(0, 0), ed_v2(1, 1));
    } else {
        kui_text_dim(info.cook_state == KLY_COOK_FAILED ? "(cook failed)" : "(cooking)");
    }
    ed_kui_anchor("LUT preview");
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

static bool f32(const char *label, float *v, double speed, double lo, double hi, const char *units) {
    double d = *v;
    if (!kui_prop_float(label, &d, speed, lo, hi, units)) return false;
    *v = (float)d;
    return true;
}

void ed_environment_panel(KlyEditor *ed, void *user) {
    (void)user;
    if (!ed->project) return;
    ed_settings_world_picker(ed);
    KlyWorld *w = ed_settings_world(ed);
    if (!w) return;
    const char *err = kly_editor_settings_error(ed);
    if (err[0]) kui_text_error(KUI_ICON_ERROR " %s", err);
    KlyEnvironmentDesc e;
    bool has = kly_editor_environment(ed, kly_world_key(w), &e);
    if (!has) kui_text_dim("This world uses the default environment; any change here gives it its own.");
    if (w != ed->zones.world) kui_text_dim("Not the active world: the viewport shows %s.", ed->zones.world ? kly_world_key(ed->zones.world) : "-");
    if (kui_checkbox("Show the sky in the viewport", &ed->vp.show_sky)) {
    }
    ed_kui_anchor("Show the sky in the viewport");
    kui_checkbox("Light the viewport with the scene's lights", &ed->vp.show_lights);
    ed_kui_anchor("Light the viewport with the scene's lights");
    bool ch = false;
    if (kui_component_header("Sky", KUI_ICON_GLOBE, NULL) && kui_props_begin("env.sky")) {
        bool manual = !(e.sky.time_of_day >= 0.0f);
        if (kui_prop_bool("Sun by direction", &manual)) {
            e.sky.time_of_day = manual ? -1.0f : 15.5f;
            ch = true;
        }
        if (!manual) {
            ch |= f32("Time of day", &e.sky.time_of_day, 0.05, 0.0, 24.0, "h");
            ch |= f32("Sun azimuth", &e.sky.sun_azimuth, 0.5, -180.0, 360.0, "deg");
            ch |= f32("Sun elevation", &e.sky.sun_elevation, 0.5, 0.0, 90.0, "deg");
        }
        ch |= vec3("Sun direction", &e.sky.sun_direction, 0.01f, -1.0f, 1.0f);
        ch |= f32("Haze (turbidity)", &e.sky.turbidity, 0.05, 1.0, 10.0, NULL);
        ch |= f32("Sun intensity", &e.sky.sun_intensity, 0.01, 0.0, 10.0, NULL);
        ch |= f32("Ambient", &e.sky.ambient, 0.01, 0.0, 10.0, NULL);
        ch |= color3("Sun tint", &e.sky.sun_tint);
        ch |= color3("Zenith tint", &e.sky.zenith_tint);
        ch |= color3("Horizon tint", &e.sky.horizon_tint);
        ch |= color3("Ground", &e.sky.ground_albedo);
        kui_props_end();
    }
    if (kui_component_header("Suns, moons and stars", KUI_ICON_GLOBE, NULL) && kui_props_begin("env.celestial")) {
        ch |= ed_celestial_props(ed, &e.celestial);
        kui_props_end();
    }
    if (kui_component_header("Clouds", KUI_ICON_GLOBE, NULL) && kui_props_begin("env.clouds")) {
        ch |= f32("Cloud coverage", &e.sky.cloud_coverage, 0.01, 0.0, 1.0, NULL);
        ch |= f32("Cloud scale", &e.sky.cloud_scale, 0.01, 0.05, 10.0, NULL);
        ch |= f32("Cloud speed", &e.sky.cloud_speed, 0.1, 0.0, 100.0, "m/s");
        ch |= f32("Cloud direction", &e.sky.cloud_direction, 1.0, -360.0, 360.0, "deg");
        ch |= f32("Cloud shadows", &e.sky.cloud_shadows, 0.01, 0.0, 1.0, NULL);
        kui_props_end();
    }
    if (kui_component_header("Fog and exposure", KUI_ICON_EYE, NULL) && kui_props_begin("env.fog")) {
        double ex = e.exposure > 0 ? e.exposure : 1.0;
        if (kui_prop_float("Exposure", &ex, 0.01, 0.05, 16.0, NULL)) e.exposure = (float)ex, ch = true;
        bool fog = e.fog.density > 0;
        if (kui_prop_bool("Fog", &fog)) {
            e.fog.density = fog ? 0.004f : 0.0f;
            if (fog && e.fog.distance <= 0) e.fog.distance = 120.0f;
            if (fog && e.fog.anisotropy == 0) e.fog.anisotropy = 0.6f;
            ch = true;
        }
        if (fog) {
            ch |= f32("Fog density", &e.fog.density, 0.0001, 0.00001, 1.0, "/m");
            ch |= f32("Fog height falloff", &e.fog.height_falloff, 0.001, 0.0, 10.0, "/m");
            ch |= f32("Fog base height", &e.fog.base_height, 0.1, -10000.0, 10000.0, "m");
            ch |= f32("Fog anisotropy", &e.fog.anisotropy, 0.01, -0.9, 0.9, NULL);
            ch |= f32("Fog distance", &e.fog.distance, 1.0, 0.0, 4096.0, "m");
            ch |= color3("Fog albedo", &e.fog.albedo);
            ch |= color3("Fog light", &e.fog.color);
        }
        kui_props_end();
    }
    if (kui_component_header("Colour grade", KUI_ICON_BRUSH, NULL) && kui_props_begin("env.grade")) {
        ch |= kui_prop_bool("Grade", &e.grading);
        if (e.grading) {
            ch |= f32("Saturation", &e.grade.saturation, 0.01, 0.0, 4.0, NULL);
            ch |= f32("Contrast", &e.grade.contrast, 0.01, 0.0, 4.0, NULL);
            ch |= f32("Temperature", &e.grade.temperature, 0.01, -1.0, 1.0, NULL);
            ch |= f32("Tint", &e.grade.tint, 0.01, -1.0, 1.0, NULL);
            ch |= vec3("Lift", &e.grade.lift, 0.001f, -1.0f, 1.0f);
            ch |= vec3("Gamma", &e.grade.gamma, 0.01f, 0.05f, 8.0f);
            ch |= vec3("Gain", &e.grade.gain, 0.01f, 0.0f, 8.0f);
            ch |= lut_field(ed, &e.grade_lut);
            ch |= f32("LUT strength", &e.grade.lut_strength, 0.01, 0.0, 1.0, NULL);
            lut_preview(ed, e.grade_lut);
        }
        kui_props_end();
    }
    if (ch) {
        if (!ed_world_edit_active(ed)) ed_world_edit_begin(ed, w);
        ed_world_put_environment(w, &e);
    }
    if (ed_world_edit_active(ed) && !igIsAnyItemActive()) ed_world_edit_end(ed, "Environment");
    if (has) {
        if (kui_button("Use defaults")) kly_editor_set_environment(ed, kly_world_key(w), NULL);
        ed_kui_anchor("Use defaults");
    }
}
