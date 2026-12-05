/* Klytotech editor — the Foliage panel: a world's foliage types (the scatter
 * rules of its `terrain` node), Scatter, and a brush that plants or erases
 * single instances.
 *
 * Planted instances are pinned (KlyFoliageInstance.pinned): Scatter keeps
 * them, and keeps scattered instances of types with a clearance away from
 * them. They are stored with the zone whose cell holds them, which must be
 * the active zone or one of its Full neighbours (like any edit). Placing a
 * plant puts it on the ground with a yaw and scale picked from its
 * position (within the type's scale range), so the same click gives the
 * same plant; the panel can fix both instead. Erasing removes the
 * instances (pinned or scattered) within the brush radius; a drag is one
 * undo step. Scattering runs the columns on a small job system: the result
 * is the same whatever the worker count (kly_terrain_scatter_zones). */
#include "ed_imgui.h"
#include "ed_terrain.h"
#include "kly/editor_undo.h"
#include "kly/job.h"
#include "kly/world.h"

#include <math.h>
#include <stdio.h>

/* ---- scattering ---- */

uint32_t ed_foliage_scatter(KlyEditor *ed, bool undo, const char *label) {
    EdTerrain *et = ed->terrain;
    KlyTerrain *t = ed_terrain_current(ed);
    if (!et || !t || !kly_terrain_settings(t)->foliage_count) return 0;
    ed_terrain_update(ed);
    ed_terrain_offsets_refresh(et, t);
    ed_terrain_ensure_section(et);
    KlyZoneKey zones[256];
    uint32_t n = KLY_MIN(ed_terrain_editable_zones(ed, zones, 256), 256u);
    EdZoneFoliageVec before = { 0 };
    if (undo)
        for (uint32_t i = 0; i < n; ++i) ed_zone_foliage_take(t, zones[i], &before);
    if (!et->jobs) et->jobs = kly_jobs_create(&(KlyJobSystemDesc){ .name = "editor-scatter" });
    uint32_t total = kly_terrain_scatter_zones(t, zones, n, et->jobs);
    uint32_t pinned = 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t c;
        const KlyFoliageInstance *inst = kly_terrain_foliage(t, zones[i], &c);
        for (uint32_t k = 0; k < c; ++k) pinned += inst[k].pinned;
        ed_zones_mark_dirty(ed, zones[i]);
    }
    if (undo) ed_terrain_push_foliage(ed, ed->zones.world, &before, label);
    if (pinned) snprintf(et->status, sizeof et->status, "Scattered %u foliage instances (%u planted by hand kept)", total, pinned);
    else snprintf(et->status, sizeof et->status, "Scattered %u foliage instances", total);
    return total;
}

/* ---- single instances ---- */

void kly_editor_foliage_set_tool(KlyEditor *ed, int tool) {
    EdTerrain *et = ed->terrain;
    if (!et) return;
    et->foliage_tool = tool == ED_FOLIAGE_TOOL_PLACE || tool == ED_FOLIAGE_TOOL_ERASE ? tool : ED_FOLIAGE_TOOL_NONE;
    if (et->foliage_tool) et->tool = -1;
}

static bool zone_editable(KlyEditor *ed, KlyZoneKey z) {
    KlyZoneKey zones[256];
    uint32_t n = KLY_MIN(ed_terrain_editable_zones(ed, zones, 256), 256u);
    for (uint32_t i = 0; i < n; ++i)
        if (zones[i] == z) return true;
    return false;
}

/* A plant's yaw and scale from its position: the same click, the same plant. */
static void pick_from_position(const KlyFoliageType *f, uint32_t type, double x, double z, float *yaw, float *scale) {
    uint64_t h = kly_hash_combine(kly_hash_combine((uint64_t)llround(x * 100.0), (uint64_t)llround(z * 100.0)), type + 1);
    float r1 = (float)(h >> 40) * (1.0f / 16777216.0f), r2 = (float)((h >> 8) & 0xffffffu) * (1.0f / 16777216.0f);
    *yaw = r1 * 2.0f * KLY_PI;
    float u = kly_foliage_shape_is_tree((KlyFoliageShape)f->shape) && !f->mesh ? 1.0f - (1.0f - r2) * (1.0f - r2) : r2;
    *scale = f->min_scale + (f->max_scale - f->min_scale) * u;
}

/* Places at a world position; *zone receives the zone. False (with the
 * status) when the spot isn't editable. */
static bool place_at(KlyEditor *ed, uint32_t type, KlyDVec3 p, float yaw, float scale, bool on_ground, KlyZoneKey *zone) {
    EdTerrain *et = ed->terrain;
    KlyTerrain *t = ed_terrain_current(ed);
    KlyWorld *w = ed->zones.world;
    if (!t || !w) return false;
    const KlyTerrainSettings *s = kly_terrain_settings(t);
    if (type >= s->foliage_count) {
        snprintf(et->status, sizeof et->status, "Can't plant: the world has no foliage type %u", type);
        return false;
    }
    if (on_ground) {
        float h;
        if (!kly_terrain_height_at(t, p.x, p.z, &h)) {
            if (!kly_terrain_column_editable(t, kly_terrain_column_at(t, p.x, p.z)))
                snprintf(et->status, sizeof et->status, "Outside the active zone and its Full neighbours: nothing planted");
            else snprintf(et->status, sizeof et->status, "Can't plant there: there is no terrain");
            return false;
        }
        p.y = h;
    }
    KlyIVec3 cs = kly_world_cell_size(w);
    KlyIVec3 cell = kly_iv3((int32_t)floor(p.x / cs.x), (int32_t)floor(p.y / cs.y), (int32_t)floor(p.z / cs.z));
    KlyZoneKey z = kly_world_zone_at_cell(w, cell);
    if (!z) z = kly_terrain_column_hlod_zone(w, kly_terrain_column(cell.x, cell.z), p.y);
    if (!z || !zone_editable(ed, z)) {
        snprintf(et->status, sizeof et->status, "Outside the active zone and its Full neighbours: nothing planted");
        return false;
    }
    if (scale <= 0) pick_from_position(&s->foliage[type], type, p.x, p.z, &yaw, &scale);
    KlyDVec3 zo = kly_world_cell_origin(w, kly_world_zone_anchor(w, z));
    KlyFoliageInstance fi = { kly_v3((float)(p.x - zo.x), (float)(p.y - zo.y), (float)(p.z - zo.z)), yaw, scale, type, true };
    uint32_t n;
    const KlyFoliageInstance *inst = kly_terrain_foliage(t, z, &n);
    KlyFoliageVec v = { 0 };
    for (uint32_t i = 0; i < n; ++i) kly_vec_push(&v, inst[i]);
    kly_vec_push(&v, fi);
    kly_terrain_set_foliage(t, z, v.data, v.len);
    kly_vec_free(&v);
    ed_terrain_ensure_section(et);
    *zone = z;
    return true;
}

bool kly_editor_foliage_place(KlyEditor *ed, uint32_t type, KlyVec3 pos, float yaw, float scale) {
    EdTerrain *et = ed->terrain;
    KlyTerrain *t = ed_terrain_current(ed);
    if (!et || !t) return false;
    ed_terrain_update(ed);
    KlyDVec3 o = ed_active_origin(ed);
    KlyDVec3 p = kly_dv3(o.x + pos.x, o.y + (isnan(pos.y) ? 0.0 : pos.y), o.z + pos.z);
    EdZoneFoliageVec before = { 0 };
    KlyZoneKey zones[256];
    uint32_t n = KLY_MIN(ed_terrain_editable_zones(ed, zones, 256), 256u);
    for (uint32_t i = 0; i < n; ++i) ed_zone_foliage_take(t, zones[i], &before);
    KlyZoneKey z;
    bool ok = place_at(ed, type, p, yaw, scale, isnan(pos.y), &z);
    if (ok) {
        snprintf(et->status, sizeof et->status, "Planted a %s", kly_terrain_settings(t)->foliage[type].name);
        ed_terrain_push_foliage(ed, ed->zones.world, &before, "Plant foliage");
    } else {
        ed_zone_foliage_free(&before);
    }
    return ok;
}

/* Removes instances within r of a world (x, z) from the editable zones. */
static uint32_t erase_at(KlyEditor *ed, double x, double z, float r, int32_t type, EdZoneFoliageVec *before) {
    KlyTerrain *t = ed_terrain_current(ed);
    KlyWorld *w = ed->zones.world;
    if (!t || !w) return 0;
    KlyZoneKey zones[256];
    uint32_t nz = KLY_MIN(ed_terrain_editable_zones(ed, zones, 256), 256u), gone = 0;
    KlyFoliageVec keep = { 0 };
    for (uint32_t k = 0; k < nz; ++k) {
        uint32_t n;
        const KlyFoliageInstance *inst = kly_terrain_foliage(t, zones[k], &n);
        KlyDVec3 zo = kly_world_cell_origin(w, kly_world_zone_anchor(w, zones[k]));
        kly_vec_clear(&keep);
        for (uint32_t i = 0; i < n; ++i) {
            double dx = zo.x + inst[i].pos.x - x, dz = zo.z + inst[i].pos.z - z;
            bool hit = dx * dx + dz * dz <= (double)r * r && (type < 0 || inst[i].type == (uint32_t)type);
            if (!hit) kly_vec_push(&keep, inst[i]);
        }
        if (keep.len == n) continue;
        ed_zone_foliage_take(t, zones[k], before);
        gone += n - keep.len;
        kly_terrain_set_foliage(t, zones[k], keep.data, keep.len);
    }
    kly_vec_free(&keep);
    return gone;
}

uint32_t kly_editor_foliage_erase(KlyEditor *ed, KlyVec2 xz, float radius, int32_t type) {
    EdTerrain *et = ed->terrain;
    if (!et || !ed_terrain_current(ed)) return 0;
    ed_terrain_update(ed);
    KlyDVec3 o = ed_active_origin(ed);
    EdZoneFoliageVec before = { 0 };
    uint32_t n = erase_at(ed, o.x + xz.x, o.z + xz.y, radius, type, &before);
    snprintf(et->status, sizeof et->status, "Erased %u foliage instance%s", n, n == 1 ? "" : "s");
    ed_terrain_push_foliage(ed, ed->zones.world, &before, "Erase foliage");
    return n;
}

/* ---- viewport ---- */

bool ed_foliage_viewport_input(KlyEditor *ed, KlyVec3 origin, KlyVec3 dir, bool pressed, bool down, bool released) {
    EdTerrain *et = ed->terrain;
    KlyTerrain *t = ed_terrain_current(ed);
    if (!et || !t) return false;
    ed_terrain_update(ed);
    KlyDVec3 o = ed_active_origin(ed);
    KlyTerrainHit hit;
    et->hover = kly_terrain_raycast(t, kly_dv3(o.x + origin.x, o.y + origin.y, o.z + origin.z), dir, 4096.0, &hit);
    if (et->hover) {
        et->hover_point = hit.point;
        et->hover_editable = kly_terrain_column_editable(t, kly_terrain_column_at(t, hit.point.x, hit.point.z));
    }
    int32_t type = (int32_t)et->foliage_sel;
    if (et->foliage_tool == ED_FOLIAGE_TOOL_PLACE) {
        if (pressed && et->hover) {
            EdZoneFoliageVec before = { 0 };
            KlyZoneKey zones[256];
            uint32_t n = KLY_MIN(ed_terrain_editable_zones(ed, zones, 256), 256u);
            for (uint32_t i = 0; i < n; ++i) ed_zone_foliage_take(t, zones[i], &before);
            KlyZoneKey z;
            float yaw = et->place_yaw_deg * KLY_DEG2RAD, scale = et->place_random ? 0.0f : et->place_scale;
            if (place_at(ed, (uint32_t)type, hit.point, yaw, scale, false, &z)) {
                snprintf(et->status, sizeof et->status, "Planted a %s", kly_terrain_settings(t)->foliage[type].name);
                ed_terrain_push_foliage(ed, ed->zones.world, &before, "Plant foliage");
            } else {
                ed_zone_foliage_free(&before);
            }
        }
        return true;
    }
    /* erase: a drag is one step */
    if (pressed) {
        ed_zone_foliage_free(&et->erase_before);
        et->erasing = true;
        et->erase_count = 0;
    }
    if (et->erasing && down && et->hover)
        et->erase_count += erase_at(ed, hit.point.x, hit.point.z, et->erase_radius, et->erase_any ? -1 : type, &et->erase_before);
    if (et->erasing && (released || !down)) {
        et->erasing = false;
        snprintf(et->status, sizeof et->status, "Erased %u foliage instance%s", et->erase_count, et->erase_count == 1 ? "" : "s");
        ed_terrain_push_foliage(ed, ed->zones.world, &et->erase_before, "Erase foliage");
    }
    return true;
}

static bool project_world(KlyEditor *ed, KlyDVec3 p, ImVec2 *out) {
    KlyDVec3 o = ed_active_origin(ed);
    float x, y;
    if (!ed_viewport_project(ed, kly_v3((float)(p.x - o.x), (float)(p.y - o.y), (float)(p.z - o.z)), &x, &y)) return false;
    *out = ed_v2(x, y);
    return true;
}

/* Pins over planted instances while the panel is open; the brush ring. */
void ed_foliage_overlay(KlyEditor *ed, void *draw_list) {
    EdTerrain *et = ed->terrain;
    KlyTerrain *t = ed_terrain_current(ed);
    KlyWorld *w = ed->zones.world;
    if (!et || !t || !w || (!et->foliage_tool && !kly_editor_panel_open(ed, "Foliage"))) return;
    ImDrawList *dl = draw_list;
    const EdTheme *th = ed->light ? &ed->theme_light : &ed->theme_dark;
    ImU32 accent = ed_rgba(th->colors[ED_COL_ACCENT]), err = ed_rgba(th->colors[ED_COL_ERROR]);
    KlyZoneKey zones[256];
    uint32_t nz = KLY_MIN(ed_terrain_editable_zones(ed, zones, 256), 256u);
    for (uint32_t k = 0; k < nz; ++k) {
        uint32_t n;
        const KlyFoliageInstance *inst = kly_terrain_foliage(t, zones[k], &n);
        KlyDVec3 zo = kly_world_cell_origin(w, kly_world_zone_anchor(w, zones[k]));
        for (uint32_t i = 0; i < n; ++i) {
            if (!inst[i].pinned) continue;
            ImVec2 a, b;
            KlyDVec3 foot = kly_dv3(zo.x + inst[i].pos.x, zo.y + inst[i].pos.y, zo.z + inst[i].pos.z);
            if (!project_world(ed, foot, &a) || !project_world(ed, kly_dv3(foot.x, foot.y + 1.5, foot.z), &b)) continue;
            bool sel = inst[i].type == et->foliage_sel;
            ImDrawList_AddLine(dl, a, b, ed_alpha(accent, sel ? 0.9f : 0.5f), 1.5f);
            ImDrawList_AddCircleFilled(dl, b, sel ? 4.0f : 3.0f, ed_alpha(accent, sel ? 1.0f : 0.6f), 10);
        }
    }
    if (!et->foliage_tool || !et->hover) return;
    ImU32 col = et->hover_editable ? accent : err;
    float r = et->foliage_tool == ED_FOLIAGE_TOOL_ERASE ? et->erase_radius : 0.5f;
    const int seg = 32;
    ImVec2 prev;
    bool have = false;
    for (int i = 0; i <= seg; ++i) {
        double a = (double)i / seg * 2.0 * KLY_PI;
        double x = et->hover_point.x + cos(a) * r, z = et->hover_point.z + sin(a) * r;
        float h = (float)et->hover_point.y;
        kly_terrain_height_at(t, x, z, &h);
        ImVec2 s;
        bool ok = project_world(ed, kly_dv3(x, h + 0.05, z), &s);
        if (ok && have) ImDrawList_AddLine(dl, prev, s, col, 2.0f);
        prev = s;
        have = ok;
    }
}

/* ---- the panel ---- */

static const char *const k_shapes[KLY_FOLIAGE_SHAPE_COUNT] = { "Grass", "Bush", "Tree (broadleaf)", "Rock", "Flower",
                                                               "Pine", "Birch", "Round tree", "Spruce", "Dead tree", "Reed" };
static const int64_t k_shape_vals[KLY_FOLIAGE_SHAPE_COUNT] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };

static bool f32(const char *label, float *v, double speed, double lo, double hi, const char *units) {
    double d = *v;
    bool ch = kui_prop_float(label, &d, speed, lo, hi, units);
    if (ch) *v = (float)d;
    char a[64];
    snprintf(a, sizeof a, "foliage.%s", label);
    ed_kui_anchor(a);
    return ch;
}

static bool color(const char *label, KlyVec4 *c) {
    float v[4] = { c->x, c->y, c->z, c->w > 0 ? c->w : 1.0f };
    if (!kui_prop_color(label, v, false)) return false;
    *c = kly_v4(v[0], v[1], v[2], 1.0f);
    return true;
}

bool ed_foliage_type_props(KlyEditor *ed, KlyFoliageType *f, const KlyTerrainSettings *s) {
    bool ch = false;
    int64_t shape = f->shape;
    if (kui_prop_enum("Shape", &shape, k_shapes, k_shape_vals, KLY_FOLIAGE_SHAPE_COUNT)) f->shape = (uint32_t)shape, ch = true;
    ed_kui_anchor("foliage.shape");
    static const char *const models[] = { "gltf", "glb" };
    if (ed_settings_asset_field(ed, "Model", &f->mesh, models, 2)) ch = true;
    ed_kui_anchor("foliage.model");
    static const char *const kmat[] = { "kmat" };
    if (ed_settings_asset_field(ed, "Material", &f->material, kmat, 1)) ch = true;
    ed_kui_anchor("foliage.material");
    const char *names[KLY_TERRAIN_MAX_LAYERS];
    int64_t vals[KLY_TERRAIN_MAX_LAYERS];
    for (uint32_t l = 0; l < s->layer_count; ++l) names[l] = s->layers[l].name, vals[l] = l;
    int64_t layer = f->layer;
    if (kui_prop_enum("Grows on layer", &layer, names, vals, s->layer_count)) f->layer = (uint32_t)layer, ch = true;
    ed_kui_anchor("foliage.layer");
    ch |= f32("Density", &f->density, 0.0001, 0.0, 100.0, "/m2");
    ch |= f32("Lowest slope", &f->min_slope_deg, 0.5, 0.0, 90.0, "deg");
    ch |= f32("Steepest slope", &f->max_slope_deg, 0.5, 0.0, 90.0, "deg");
    ch |= f32("Lowest ground", &f->min_height, 0.1, -1e9, 1e9, "m");
    ch |= f32("Highest ground", &f->max_height, 0.1, -1e9, 1e9, "m");
    ch |= f32("Clearance", &f->clearance, 0.1, 0.0, 1000.0, "m");
    kui_tooltip("Scattered plants of this type keep this far from plants placed by hand");
    ch |= f32("Smallest scale", &f->min_scale, 0.01, 0.01, 100.0, NULL);
    ch |= f32("Largest scale", &f->max_scale, 0.01, 0.01, 100.0, NULL);
    if (f->max_scale < f->min_scale) f->max_scale = f->min_scale;
    ch |= f32("Size", &f->size, 0.01, 0.01, 1000.0, "m");
    ch |= color("Colour", &f->color);
    ed_kui_anchor("foliage.color");
    bool own_stem = f->stem_color.w > 0;
    if (kui_prop_bool("Own stem colour", &own_stem)) {
        f->stem_color = own_stem ? kly_foliage_type_stem_color(f) : kly_v4(0, 0, 0, 0);
        if (own_stem && f->stem_color.w <= 0) f->stem_color = kly_v4(0.3f, 0.25f, 0.15f, 1.0f);
        ch = true;
    }
    if (own_stem) ch |= color("Stem colour", &f->stem_color);
    ch |= kui_prop_bool("In HLODs", &f->hlod);
    ed_kui_anchor("foliage.hlod");
    ch |= f32("Wind", &f->wind, 0.01, -1.0, 10.0, NULL);
    kui_tooltip("0 = the shape's own sway, negative = rigid");
    ch |= f32("Detail 1 from", &f->lod_distance[0], 0.5, 0.0, 10000.0, "m");
    ch |= f32("Detail 2 from", &f->lod_distance[1], 0.5, 0.0, 10000.0, "m");
    ch |= f32("Fades out at", &f->max_distance, 1.0, 0.0, 10000.0, "m");
    kui_tooltip("0 = the shape's defaults for its size");
    return ch;
}

void ed_foliage_panel(KlyEditor *ed, void *user) {
    (void)user;
    EdTerrain *et = ed->terrain;
    KlyTerrain *t = ed_terrain_current(ed);
    KlyWorld *w = ed->zones.world;
    if (!et) return;
    if (!t) {
        kui_text_error(KUI_ICON_ERROR " This world's terrain settings are invalid (see the console)");
        return;
    }
    ed_terrain_update(ed);
    const KlyTerrainSettings *s = kly_terrain_settings(t);
    if (et->foliage_sel >= s->foliage_count) et->foliage_sel = s->foliage_count ? s->foliage_count - 1 : 0;
    /* tools */
    if (kui_icon_button(KUI_ICON_HAND, "Select (no tool)", !et->foliage_tool)) kly_editor_foliage_set_tool(ed, 0);
    ed_kui_anchor("foliage.tool.none");
    igSameLine(0, 3);
    if (kui_icon_button(KUI_ICON_PIN, "Plant: click to place one of the selected type (kept by Scatter)",
                        et->foliage_tool == ED_FOLIAGE_TOOL_PLACE))
        kly_editor_foliage_set_tool(ed, ED_FOLIAGE_TOOL_PLACE);
    ed_kui_anchor("foliage.tool.place");
    igSameLine(0, 3);
    if (kui_icon_button(KUI_ICON_ERASER, "Erase: click or drag to remove plants", et->foliage_tool == ED_FOLIAGE_TOOL_ERASE))
        kly_editor_foliage_set_tool(ed, ED_FOLIAGE_TOOL_ERASE);
    ed_kui_anchor("foliage.tool.erase");
    if (et->foliage_tool && kui_props_begin("foliage.brush")) {
        if (et->foliage_tool == ED_FOLIAGE_TOOL_PLACE) {
            kui_prop_bool("Random yaw and scale", &et->place_random);
            ed_kui_anchor("foliage.random");
            if (!et->place_random) {
                f32("Yaw", &et->place_yaw_deg, 1.0, 0.0, 360.0, "deg");
                f32("Scale", &et->place_scale, 0.01, 0.01, 100.0, NULL);
            }
        } else {
            f32("Erase radius", &et->erase_radius, 0.1, 0.1, 64.0, "m");
            kui_prop_bool("Every type", &et->erase_any);
            ed_kui_anchor("foliage.erase_any");
        }
        kui_props_end();
    }
    kui_separator();
    /* the types */
    if (kui_component_header("Foliage types", KUI_ICON_LAYERS, NULL)) {
        if (!s->foliage_count) kui_text_dim("No foliage types: add one, then Scatter or plant it.");
        for (uint32_t f = 0; f < s->foliage_count; ++f) {
            char lab[80];
            snprintf(lab, sizeof lab, "%s  (%s)##ftype%u", s->foliage[f].name, k_shapes[s->foliage[f].shape % KLY_FOLIAGE_SHAPE_COUNT], f);
            ImVec2 p = igGetCursorScreenPos();
            const KlyVec4 c = s->foliage[f].color;
            ImDrawList_AddCircleFilled(igGetWindowDrawList(), ed_v2(p.x + 7, p.y + 7), 6.0f, ed_rgba(ed_v4_rgba(ed_v4(c.x, c.y, c.z, 1))), 12);
            igDummy(ed_v2(16, 14));
            igSameLine(0, 4);
            if (kui_selectable(lab, et->foliage_sel == f)) et->foliage_sel = f;
            char anchor[48];
            snprintf(anchor, sizeof anchor, "foliage.type.%u", f);
            ed_kui_anchor(anchor);
        }
        uint32_t sel = et->foliage_sel;
        if (kui_button(KUI_ICON_PLUS " Add type")) {
            KlyFoliageType nf = { .density = 0.1f, .max_slope_deg = 30, .min_height = s->height_min, .max_height = s->height_max,
                                  .min_scale = 0.75f, .max_scale = 1.3f, .size = 0.6f, .shape = KLY_FOLIAGE_GRASS,
                                  .color = { 0.3f, 0.5f, 0.2f, 1.0f } };
            for (uint32_t k = 1;; ++k) {
                snprintf(nf.name, sizeof nf.name, "plant %u", k);
                bool used = false;
                for (uint32_t f = 0; f < s->foliage_count; ++f) used |= !strcmp(s->foliage[f].name, nf.name);
                if (!used) break;
            }
            kly_editor_foliage_add_type(ed, NULL, &nf);
        }
        ed_kui_anchor("foliage.type.add");
        kui_same_line();
        if (kui_icon_button(KUI_ICON_TRASH, "Remove the selected type (and its plants)", false) && s->foliage_count)
            kly_editor_foliage_remove_type(ed, NULL, sel);
        ed_kui_anchor("foliage.type.remove");
        kui_same_line();
        if (kui_icon_button("\xef\x81\xa2", "Move the selected type up", false) && sel > 0) kly_editor_foliage_move_type(ed, NULL, sel, sel - 1);
        ed_kui_anchor("foliage.type.up");
        kui_same_line();
        if (kui_icon_button("\xef\x81\xa3", "Move the selected type down", false) && sel + 1 < kly_terrain_settings(t)->foliage_count)
            kly_editor_foliage_move_type(ed, NULL, sel, sel + 1);
        ed_kui_anchor("foliage.type.down");
        s = kly_terrain_settings(t);
        if (et->foliage_sel < s->foliage_count) {
            static char name_buf[KLY_TERRAIN_NAME_MAX];
            static uint32_t name_type = UINT32_MAX;
            static const KlyTerrain *name_terrain;
            if (name_type != et->foliage_sel || name_terrain != t || !igIsAnyItemActive())
                snprintf(name_buf, sizeof name_buf, "%s", s->foliage[et->foliage_sel].name);
            name_type = et->foliage_sel;
            name_terrain = t;
            if (kui_props_begin("foliage.props")) {
                KlyTerrainSettings ns = *s;
                kui_prop_text("Name", name_buf, sizeof name_buf);
                ed_kui_anchor("foliage.name");
                bool name_done = igIsItemDeactivatedAfterEdit();
                bool ch = ed_foliage_type_props(ed, &ns.foliage[et->foliage_sel], s);
                kui_props_end();
                if (name_done && name_buf[0] && strcmp(name_buf, s->foliage[et->foliage_sel].name)) {
                    snprintf(ns.foliage[et->foliage_sel].name, sizeof ns.foliage[et->foliage_sel].name, "%s", name_buf);
                    kly_editor_set_terrain_settings(ed, NULL, &ns);
                } else if (ch) {
                    if (!et->editing) ed_terrain_edit_begin(ed, w);
                    ed_terrain_edit_live(ed, &ns);
                }
            }
        }
        if (et->editing && et->edit_world == w && !igIsAnyItemActive()) ed_terrain_edit_end(ed, "Foliage type");
    }
    kui_separator();
    kui_checkbox("Rescatter when a rule changes", &et->auto_scatter);
    ed_kui_anchor("foliage.auto_scatter");
    s = kly_terrain_settings(t);
    if (s->foliage_count) {
        if (kui_button(KUI_ICON_DICE " Scatter foliage")) kly_editor_terrain_scatter(ed);
        ed_kui_anchor("foliage.scatter");
        kui_tooltip("Rescatters the active zone and its Full neighbours; plants placed by hand stay");
    }
    /* counts in the editable zones */
    KlyZoneKey zones[256];
    uint32_t nz = KLY_MIN(ed_terrain_editable_zones(ed, zones, 256), 256u), all = 0, pinned = 0;
    for (uint32_t k = 0; k < nz; ++k) {
        uint32_t n;
        const KlyFoliageInstance *inst = kly_terrain_foliage(t, zones[k], &n);
        all += n;
        for (uint32_t i = 0; i < n; ++i) pinned += inst[i].pinned;
    }
    if (kui_props_begin("foliage.status")) {
        kui_prop_readonly("Plants", "%u in %u editable zone%s", all, nz, nz == 1 ? "" : "s");
        kui_prop_readonly("Planted by hand", "%u", pinned);
        kui_props_end();
    }
    if (et->status[0]) {
        if (strstr(et->status, "Outside") || strstr(et->status, "Can't")) kui_text_error(KUI_ICON_WARNING " %s", et->status);
        else kui_text_dim("%s", et->status);
    }
}
