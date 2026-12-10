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
 * calendar and tides, with a preview time the viewport shows.
 * The world's wind and ocean follow (ed_water.c). */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/editor_undo.h"
#include "kly/render.h"
#include "kly/runtime.h"
#include "kly/world.h"

#include <float.h>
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

/* The fog's light when automatic (zero): the sky's average horizon
 * (KlySkyModel.fog), from the suns at the preview time when the world has
 * suns, moons and stars, as the viewport lights it. */
static KlyVec3 auto_fog_light(KlyEditor *ed, const KlyEnvironmentDesc *e) {
    KlySkyModel m;
    if (e->celestial.enabled) {
        KlyDVec3 o = ed_active_origin(ed);
        KlyDVec3 cam = kly_dv3(o.x + ed->vp.cam.pos.x, o.y + ed->vp.cam.pos.y, o.z + ed->vp.cam.pos.z);
        KlyCelestialState *st = kly_alloc(sizeof *st);
        KlySkyCelestial *cel = kly_alloc(sizeof *cel);
        KlyRenderSun suns[KLY_RENDER_MAX_SUNS];
        KlyVec3 sun_dir, sun_col;
        kly_celestial_eval(&e->celestial, e->celestial.start + ed->vp.sky_preview, cam, st);
        kly_sky_celestial(&e->sky, &e->celestial, st, &m, cel, &sun_dir, &sun_col, suns);
        kly_free(cel);
        kly_free(st);
    } else {
        kly_sky_model(&e->sky, &m);
    }
    return m.fog;
}

/* A colour that is automatic while zero (the fog's albedo and light): the
 * picker shows the automatic value, editing it stores the colour, and the
 * "Automatic ..." switch goes back (or keeps the shown value). */
static bool auto_color3(const char *label, const char *auto_label, KlyVec3 *v, KlyVec3 automatic) {
    bool is_auto = !(kly_v3_len2(*v) > 0);
    bool ch = false;
    if (kui_prop_bool(auto_label, &is_auto)) {
        *v = is_auto ? kly_v3(0, 0, 0) : automatic;
        ch = true;
    }
    KlyVec3 shown = is_auto ? automatic : *v;
    float c[4] = { shown.x, shown.y, shown.z, 1 };
    if (kui_prop_color(label, c, false)) {
        /* black is stored as a near black: zero means automatic */
        *v = kly_v3(fmaxf(c[0], 1e-4f), fmaxf(c[1], 1e-4f), fmaxf(c[2], 1e-4f));
        ch = true;
    }
    return ch;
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
    if (kui_button(KUI_ICON_PLUS " Add room probes")) kly_editor_add_room_probes(ed, ed->vp.cam.pos);
    ed_kui_anchor("env.add_room_probes");
    if (igIsItemHovered(0)) igSetTooltip("Fill the room the camera is in with light probes and a reflection probe");
    igSameLine(0, 4);
    if (kui_button(KUI_ICON_ROTATE " Bake probes")) kly_editor_bake_probes(ed);
    ed_kui_anchor("env.bake_probes");
    {
        KlyProbeStats st = kly_editor_probe_stats(ed);
        if (st.grids || st.reflections)
            kui_text_dim("Light probes: %u in %u grids, %u reflection probes%s", st.probes, st.grids, st.reflections,
                         st.pending ? " (updating)" : "");
    }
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
            /* automatic while zero (KlyRenderFog): the renderer's 0.9 grey, the sky's horizon */
            ch |= auto_color3("Fog albedo", "Automatic fog albedo", &e.fog.albedo, kly_v3(0.9f, 0.9f, 0.9f));
            ch |= auto_color3("Fog light", "Automatic fog light", &e.fog.color, auto_fog_light(ed, &e));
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
    ed_water_sections(ed, w); /* wind and ocean (ed_water.c) */
    if (ed_world_edit_active(ed) && !igIsAnyItemActive()) ed_world_edit_end(ed, "Environment");
    if (has) {
        if (kui_button("Use defaults")) kly_editor_set_environment(ed, kly_world_key(w), NULL);
        ed_kui_anchor("Use defaults");
    }
}

/* ---- light probes --------------------------------------------------------------------------- */

/* Distance along a ray to the first surface out of `o`: objects' bounds
 * (leaving a box the ray starts in: a room modelled as one object), the
 * terrain, the active zone's floor. FLT_MAX = nothing within 200 m. */
static float room_ray(KlyEditor *ed, KlyVec3 o, KlyVec3 d) {
    float best = FLT_MAX;
    kly_vec_foreach(EdPickable, p, &ed->vp.pick) {
        KlyMat4 inv = kly_mat4_inverse(p->model);
        KlyVec3 lo = kly_mat4_mul_point(inv, o), ld = kly_mat4_mul_dir(inv, d);
        const float *op = &lo.x, *dp = &ld.x;
        float tmin = -FLT_MAX, tmax = FLT_MAX;
        bool miss = false;
        for (int i = 0; i < 3 && !miss; i++) {
            if (fabsf(dp[i]) < 1e-12f) {
                miss = op[i] < -0.5f || op[i] > 0.5f;
                continue;
            }
            float t0 = (-0.5f - op[i]) / dp[i], t1 = (0.5f - op[i]) / dp[i];
            if (t0 > t1) {
                float t = t0;
                t0 = t1;
                t1 = t;
            }
            tmin = fmaxf(tmin, t0);
            tmax = fminf(tmax, t1);
            miss = tmin > tmax;
        }
        if (miss || tmax <= 0.01f) continue;
        float t = tmin > 0.01f ? tmin : tmax;
        if (t < best) best = t;
    }
    float t;
    if (ed_terrain_current(ed) && ed_terrain_ray(ed, o, d, &t) && t > 0.01f && t < best) best = t;
    if (d.y < 0 && !ed->zones.implicit && ed->zones.world) {
        KlyAabb core = kly_world_zone_bounds(ed->zones.world, ed->zones.active, KLY_REGION_CORE);
        t = (core.min.y - o.y) / d.y;
        if (t > 0.01f && t < best) best = t;
    }
    return best > 200.0f ? FLT_MAX : best;
}

/* The room's box around `p` (zone-local): along each axis the farthest of
 * five parallel rays (furniture and lamps stand closer than the walls),
 * twice (the second time from the first box's centre). */
static bool room_box(KlyEditor *ed, KlyVec3 p, KlyVec3 *lo, KlyVec3 *hi) {
    KlyVec3 c = p;
    for (int round = 0; round < 2; round++) {
        float ext[6];
        for (int a = 0; a < 6; a++) {
            int axis = a / 2;
            float sgn = (a & 1) ? -1.0f : 1.0f;
            KlyVec3 d = kly_v3(0, 0, 0);
            (&d.x)[axis] = sgn;
            int u = (axis + 1) % 3, v = (axis + 2) % 3;
            float far = 0;
            bool any = false;
            static const float offs[5][2] = { { 0, 0 }, { 0.4f, 0 }, { -0.4f, 0 }, { 0, 0.4f }, { 0, -0.4f } };
            for (int k = 0; k < 5; k++) {
                KlyVec3 o = c;
                (&o.x)[u] += offs[k][0];
                (&o.x)[v] += offs[k][1];
                float t = room_ray(ed, o, d);
                if (t == FLT_MAX) continue;
                far = fmaxf(far, t);
                any = true;
            }
            if (!any) return false; /* open on this side: not a room */
            ext[a] = far;
        }
        *lo = kly_v3(c.x - ext[1], c.y - ext[3], c.z - ext[5]);
        *hi = kly_v3(c.x + ext[0], c.y + ext[2], c.z + ext[4]);
        c = kly_v3_scale(kly_v3_add(*lo, *hi), 0.5f);
    }
    return hi->x - lo->x > 0.5f && hi->y - lo->y > 0.5f && hi->z - lo->z > 0.5f;
}

/* Sets a probe entity's box (and position) to a room's, inside its walls. */
static void probe_set_box(KlyEditor *ed, KlyEntity e, KlyVec3 lo, KlyVec3 hi) {
    const float margin = 0.05f;
    KlyVec3 c = kly_v3_scale(kly_v3_add(lo, hi), 0.5f);
    KlyVec3 size = kly_v3(fmaxf(hi.x - lo.x - 2 * margin, 0.1f), fmaxf(hi.y - lo.y - 2 * margin, 0.1f),
                          fmaxf(hi.z - lo.z - 2 * margin, 0.1f));
    kly_undo_capture(ed->undo, e, KLY_ID(KlyTransform));
    kly_ensure(ed->ecs, e, KlyTransform)->pos = c;
    kly_undo_commit(ed->undo, e, KLY_ID(KlyTransform), "Move");
    kly_undo_capture(ed->undo, e, KLY_ID(KlyLightProbe));
    kly_get_mut(ed->ecs, e, KlyLightProbe)->size = size;
    kly_undo_commit(ed->undo, e, KLY_ID(KlyLightProbe), "Edit Light Probe");
}

bool kly_editor_fit_probe_to_room(KlyEditor *ed, KlyEntity e) {
    if (!ed->project || !e || !kly_get(ed->ecs, e, KlyLightProbe) || kly_target(ed->ecs, e, KLY_ID(ChildOf), 0)) return false;
    const KlyTransform *t = kly_get(ed->ecs, e, KlyTransform);
    KlyVec3 lo, hi;
    if (!room_box(ed, t ? t->pos : kly_v3(0, 0, 0), &lo, &hi)) {
        ed_toast(ed, "No closed room around the probe");
        return false;
    }
    kly_undo_begin(ed->undo, "Fit Probes to Room");
    probe_set_box(ed, e, lo, hi);
    kly_undo_end(ed->undo);
    ed_zones_mark_dirty(ed, ed_entity_zone(ed, e));
    return true;
}

KlyEntity kly_editor_add_room_probes(KlyEditor *ed, KlyVec3 local_pos) {
    KlyVec3 lo, hi;
    if (!ed->project || !room_box(ed, local_pos, &lo, &hi)) {
        ed_toast(ed, "Not inside a closed room");
        return 0;
    }
    kly_undo_begin(ed->undo, "Add Room Probes");
    KlyEntity grid = kly_editor_create_entity(ed, "light_probes", local_pos);
    KlyEntity refl = grid ? kly_editor_create_entity(ed, "reflection_probe", local_pos) : 0;
    if (refl) {
        KlyLightProbe g = { .type = 0, .size = kly_v3(1, 1, 1), .spacing = 0 };
        KlyLightProbe r = { .type = 1, .size = kly_v3(1, 1, 1), .spacing = 0 };
        kly_undo_add_component(ed->undo, grid, KLY_ID(KlyLightProbe), &g);
        kly_undo_add_component(ed->undo, refl, KLY_ID(KlyLightProbe), &r);
        probe_set_box(ed, grid, lo, hi);
        probe_set_box(ed, refl, lo, hi);
        /* the reflection's capture point: head height in the room */
        kly_undo_capture(ed->undo, refl, KLY_ID(KlyTransform));
        kly_ensure(ed->ecs, refl, KlyTransform)->pos.y = fminf(lo.y + 1.6f, 0.5f * (lo.y + hi.y));
        kly_undo_commit(ed->undo, refl, KLY_ID(KlyTransform), "Move");
    }
    kly_undo_end(ed->undo);
    if (!refl) return 0;
    ed_zones_mark_dirty(ed, ed_entity_zone(ed, grid));
    ed->selected = grid;
    return grid;
}

/* three frames: light bounces three times */
void kly_editor_bake_probes(KlyEditor *ed) { ed->vp.bake_probes = 3; }

KlyProbeStats kly_editor_probe_stats(const KlyEditor *ed) {
    return ed->gpu ? ed_scene_gpu_stats(ed_gpu_scene(ed->gpu)).probes : (KlyProbeStats){ 0 };
}

/* The Inspector's buttons under a Light Probe (ed_inspector.c). */
void ed_probe_inspector(KlyEditor *ed, KlyEntity e, bool locked) {
    if (locked) return;
    igPushID_Str("light_probe");
    if (kui_button(KUI_ICON_MOVE " Fit to room")) kly_editor_fit_probe_to_room(ed, e);
    ed_kui_anchor("inspector.probe.fit");
    if (igIsItemHovered(0)) igSetTooltip("Resize the box to the walls, floor and ceiling around the probe");
    igSameLine(0, 4);
    if (kui_button(KUI_ICON_ROTATE " Bake probes")) kly_editor_bake_probes(ed);
    ed_kui_anchor("inspector.probe.bake");
    KlyProbeStats st = kly_editor_probe_stats(ed);
    if (st.pending) kui_text_dim("%u probes updating", st.pending);
    igPopID();
}
