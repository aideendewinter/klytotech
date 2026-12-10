/* Klytotech editor — the Terrain panel and viewport tool.
 *
 * Each world visited keeps one KlyTerrain (kly/terrain.h) for the session.
 * Editing follows the rule for objects: only columns of the active zone and
 * its Full neighbours are editable (kly_terrain_editable_columns), and their
 * tiles plus one ring around them are loaded, so seams with the ring are
 * known. A stroke is one undo step holding only the changed samples.
 *
 * Viewport: the brush ring follows the terrain under the mouse, in the
 * accent colour over editable columns and in the error colour elsewhere,
 * with the editable area outlined; Ramp drags from start to end; Flatten
 * moves towards the panel's Target height, which a Ctrl-click (or the pick
 * button, then a click) samples from the terrain without painting; Paint
 * paints the layer highlighted in the Layers list. Tiles are saved
 * (atomically) with the project; foliage is stored in the zones it stands
 * in, so scattering marks those zones dirty. */
#include "ed_imgui.h"
#include "ed_terrain.h"
#include "kly/editor_undo.h"
#include "kly/job.h"
#include "kly/log.h"
#include "kly/shader_graph.h"
#include "kly/terrain.h"
#include "kly/thread.h"
#include "kly/world.h"

#include <stdio.h>

#define MAX_EDITABLE ED_TERRAIN_MAX_EDITABLE

/* ---- terrains per world ---- */

/* The layer materials' static vertex offsets from their cooked data, the
 * graph open in the Shader Graph panel from its live (unsaved) edits, so
 * the viewport's terrain, its picking and scattered foliage follow an edit
 * at once, and match what physics has in play mode once it is saved. */
void ed_terrain_offsets_refresh(EdTerrain *et, KlyTerrain *t) {
    if (!t) return;
    uint64_t graph = 0;
    const KlyMaterialShaderData *live = ed_shader_live_data(et->ed, &graph);
    KlyTerrainOffsets *o = kly_shader_graph_terrain_offsets_live(kly_terrain_settings(t), kly_editor_assets(et->ed), graph, live);
    if (kly_terrain_offsets_key(o) != kly_terrain_offsets_key(kly_terrain_offsets(t))) kly_terrain_set_offsets(t, o);
    kly_terrain_offsets_release(o);
}

void ed_terrain_shader_changed(KlyEditor *ed) {
    if (!ed->terrain) return;
    kly_vec_foreach(EdTerrainWorld, tw, &ed->terrain->worlds) ed_terrain_offsets_refresh(ed->terrain, tw->terrain);
}

static void settings_to_world(EdTerrainWorld *tw);

KlyTerrain *ed_terrain_for(EdTerrain *et, KlyWorld *w) {
    if (!w) return NULL;
    kly_vec_foreach(EdTerrainWorld, tw, &et->worlds) if (tw->world == w) return tw->terrain;
    /* The world file gets the terrain's settings (defaults included) on
     * save; that normalization alone isn't an unsaved change. */
    bool clean = ed_files_world_clean(et->ed, w);
    KlyTerrain *t = kly_terrain_create(&(KlyTerrainDesc){ .world = w, .root = et->ed->root });
    ed_terrain_offsets_refresh(et, t);
    kly_vec_push(&et->worlds, (EdTerrainWorld){ w, t });
    settings_to_world(&kly_vec_last(&et->worlds)); /* not into a world without terrain (it keeps no terrain node) */
    if (clean) ed_files_world_rebase(et->ed, w);
    return t;
}

void ed_terrain_forget_world(KlyEditor *ed, KlyWorld *w) {
    EdTerrain *et = ed->terrain;
    if (!et) return;
    for (uint32_t i = 0; i < et->worlds.len; i++) {
        EdTerrainWorld *tw = &et->worlds.data[i];
        if (tw->world != w) continue;
        if (et->stroke && et->stroke_terrain == tw->terrain) {
            kly_terrain_undo_free(kly_terrain_stroke_end(et->stroke));
            et->stroke = NULL;
            et->stroke_terrain = NULL;
        }
        if (et->read_terrain == tw->terrain) et->read_terrain = NULL;
        if (et->area_world == w) et->area_world = NULL, et->area_zone = 0;
        ed_gpu_release_terrain(ed->gpu, tw->terrain);
        kly_terrain_destroy(tw->terrain);
        kly_vec_remove_at(&et->worlds, i);
        return;
    }
}

KlyTerrain *ed_terrain_current(KlyEditor *ed) {
    return ed->terrain ? ed_terrain_for(ed->terrain, ed->zones.world) : NULL;
}

KlyTerrain *kly_editor_terrain(KlyEditor *ed) { return ed_terrain_current(ed); }

bool ed_terrain_ray(KlyEditor *ed, KlyVec3 origin, KlyVec3 dir, float *t) {
    KlyTerrain *terr = ed_terrain_current(ed);
    if (!terr || !kly_terrain_tile_count(terr)) return false;
    KlyDVec3 o = ed_active_origin(ed);
    KlyTerrainHit hit;
    if (!kly_terrain_raycast(terr, kly_dv3(o.x + origin.x, o.y + origin.y, o.z + origin.z), dir, 4096.0, &hit)) return false;
    *t = (float)hit.distance;
    return true;
}

/* "foliage" zone section: zones written carry their world's foliage. */
static void section_write(void *user, KlyZoneKey zone, KlyKdlDoc *doc, KlyKdlNode *node) {
    EdTerrain *et = user;
    KlyWorld *w = NULL;
    if (!kly_project_zone_resolve(et->ed->project, zone, &w)) return;
    KlyTerrain *t = ed_terrain_for(et, w);
    if (!t) return;
    uint32_t n;
    const KlyFoliageInstance *inst = kly_terrain_foliage(t, zone, &n);
    kly_terrain_foliage_write(inst, n, kly_terrain_settings(t), doc, node);
}

static bool section_read(void *user, KlyZoneKey zone, const KlyKdlNode *node, KlyStrBuf *err) {
    EdTerrain *et = user;
    KlyWorld *w = NULL;
    if (!kly_project_zone_resolve(et->ed->project, zone, &w)) return true;
    KlyTerrain *t = ed_terrain_for(et, w);
    if (!t) return true;
    KlyFoliageVec v = { 0 };
    bool ok = kly_terrain_foliage_read(node, kly_terrain_settings(t), &v, err);
    if (ok) {
        uint32_t n;
        const KlyFoliageInstance *old = kly_terrain_foliage(t, zone, &n);
        kly_vec_clear(&et->read_before);
        for (uint32_t i = 0; i < n; ++i) kly_vec_push(&et->read_before, old[i]);
        et->read_zone = zone;
        et->read_terrain = t;
        kly_terrain_set_foliage(t, zone, v.data, v.len);
    }
    kly_vec_free(&v);
    return ok;
}

static void section_discard(void *user, KlyZoneKey zone) {
    EdTerrain *et = user;
    if (zone != et->read_zone || !et->read_terrain) return;
    kly_terrain_set_foliage(et->read_terrain, zone, et->read_before.data, et->read_before.len);
    kly_vec_clear(&et->read_before);
    et->read_zone = 0;
    et->read_terrain = NULL;
}

void ed_terrain_ensure_section(EdTerrain *et) {
    if (et->section) return;
    et->section_glue = ed_register_zone_section(et->ed, "foliage", section_write, section_read, section_discard, et);
    et->section = true;
}

EdTerrain *ed_terrain_create(KlyEditor *ed) {
    EdTerrain *et = KLY_NEW(EdTerrain);
    et->ed = ed;
    et->tool = -1;
    et->spacing = 0.25f;
    et->brush = (KlyTerrainBrush){ .tool = KLY_TERRAIN_RAISE, .falloff = KLY_FALLOFF_SMOOTH, .radius = 8, .strength = 0.5f,
                                   .hardness = 0.3f, .seed = 1, .iterations = 8 };
    et->place_random = true;
    et->place_scale = 1.0f;
    et->erase_radius = 1.0f;
    et->auto_scatter = true;
    et->hm_range = 32.0;
    /* Worlds with foliage rules store instances in their zones (a world
     * that gets its first type registers the section then). */
    for (uint32_t i = 0; i < kly_project_world_count(ed->project) && !et->section; ++i) {
        KlyTerrainSettings s;
        if (kly_terrain_settings_from_world(kly_project_world_at(ed->project, i), &s) && s.foliage_count) ed_terrain_ensure_section(et);
    }
    return et;
}

void ed_terrain_destroy(EdTerrain *et) {
    if (!et) return;
    if (et->stroke) kly_terrain_undo_free(kly_terrain_stroke_end(et->stroke));
    kly_vec_foreach(EdTerrainWorld, tw, &et->worlds) {
        ed_gpu_release_terrain(et->ed->gpu, tw->terrain);
        kly_terrain_destroy(tw->terrain);
    }
    kly_vec_free(&et->worlds);
    kly_free(et->section_glue);
    kly_vec_free(&et->read_before);
    ed_zone_foliage_free(&et->edit_fol);
    ed_zone_foliage_free(&et->erase_before);
    kly_jobs_destroy(et->jobs);
    kly_free(et);
}

/* ---- foliage snapshots ---- */

void ed_zone_foliage_take(KlyTerrain *t, KlyZoneKey zone, EdZoneFoliageVec *out) {
    kly_vec_foreach(EdZoneFoliage, z, out) if (z->zone == zone) return;
    EdZoneFoliage z = { .zone = zone };
    uint32_t n;
    const KlyFoliageInstance *inst = kly_terrain_foliage(t, zone, &n);
    for (uint32_t i = 0; i < n; ++i) kly_vec_push(&z.inst, inst[i]);
    kly_vec_push(out, z);
}

void ed_zone_foliage_free(EdZoneFoliageVec *v) {
    kly_vec_foreach(EdZoneFoliage, z, v) kly_vec_free(&z->inst);
    kly_vec_free(v);
}

uint32_t ed_terrain_editable_zones(KlyEditor *ed, KlyZoneKey *out, uint32_t cap) {
    uint32_t n = 0;
    kly_vec_foreach(EdResident, r, &ed->zones.resident) {
        if (r->tier < KLY_EDITOR_TIER_FULL || !r->loaded) continue;
        KlyWorld *rw = NULL;
        if (!kly_project_zone_resolve(ed->project, r->key, &rw) || rw != ed->zones.world) continue;
        if (out && n < cap) out[n] = r->key;
        n++;
    }
    return n;
}

static void settings_text(const KlyTerrainSettings *s, KlyStrBuf *out) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    kly_terrain_settings_write(s, &d, NULL);
    kly_kdl_write(&d.root, out);
    kly_kdl_free(&d);
}

/* A world without terrain keeps its file as it was: the settings go in once
 * it has a terrain node already, tiles, or settings other than the defaults
 * (the terrain object exists as soon as the world was looked at). */
static void settings_to_world(EdTerrainWorld *tw) {
    const KlyTerrainSettings *s = kly_terrain_settings(tw->terrain);
    if (!kly_kdl_child(&kly_world_extras(tw->world)->root, "terrain") && !kly_terrain_tile_count(tw->terrain)) {
        KlyTerrainSettings def = kly_terrain_settings_default();
        KlyStrBuf a = { 0 }, b = { 0 };
        settings_text(s, &a);
        settings_text(&def, &b);
        bool same = a.len == b.len && memcmp(a.data, b.data, a.len) == 0;
        kly_sb_free(&a);
        kly_sb_free(&b);
        if (same) return;
    }
    kly_terrain_settings_to_world(tw->world, s);
}

void ed_terrain_settings_to_world(EdTerrain *et, KlyWorld *w) {
    kly_vec_foreach(EdTerrainWorld, tw, &et->worlds) if (tw->world == w && tw->terrain) settings_to_world(tw);
}

bool ed_terrain_save(KlyEditor *ed) {
    EdTerrain *et = ed->terrain;
    if (!et) return true;
    bool ok = true;
    kly_vec_foreach(EdTerrainWorld, tw, &et->worlds) {
        if (!tw->terrain) continue;
        settings_to_world(tw);
        ok &= kly_terrain_save(tw->terrain);
    }
    return ok;
}

/* Play mode: terrain settings go into the world files (saved before the
 * child starts) and every unsaved tile into the snapshot, as .kterr bytes
 * in `blob` (16-byte aligned) with a node naming world, column and range. */
uint32_t ed_terrain_snapshot(KlyEditor *ed, KlyKdlDoc *doc, KlyStrBuf *blob) {
    EdTerrain *et = ed->terrain;
    uint32_t n = 0;
    if (!et) return 0;
    kly_vec_foreach(EdTerrainWorld, tw, &et->worlds) {
        if (!tw->terrain) continue;
        settings_to_world(tw);
        for (uint32_t i = 0; i < kly_terrain_tile_count(tw->terrain); i++) {
            const KlyTerrainTile *tile = kly_terrain_tile_at(tw->terrain, i);
            if (!kly_terrain_tile_dirty(tile)) continue;
            while (blob->len % 16) kly_sb_append(blob, (KlyStr){ "", 1 });
            uint64_t off = blob->len;
            kly_kterr_encode(kly_terrain_tile_data(tile), blob);
            KlyTerrainColumn c = kly_terrain_tile_column(tile);
            KlyKdlNode *node = kly_kdl_add(doc, &doc->root, "terrain");
            kly_kdl_arg(doc, node, kly_kdl_str(doc, kly_world_key(tw->world)));
            kly_kdl_prop(doc, node, "x", kly_kdl_int(c.x));
            kly_kdl_prop(doc, node, "z", kly_kdl_int(c.z));
            kly_kdl_prop(doc, node, "offset", kly_kdl_int((int64_t)off));
            kly_kdl_prop(doc, node, "size", kly_kdl_int((int64_t)(blob->len - off)));
            n++;
        }
    }
    return n;
}

/* Editable columns of the active zone and its Full neighbours; their tiles
 * and one ring around them are loaded. */
void ed_terrain_update(KlyEditor *ed) {
    EdTerrain *et = ed->terrain;
    KlyTerrain *t = ed_terrain_current(ed);
    if (!et || !t) return;
    KlyZoneKey active = ed->zones.implicit ? 0 : ed->zones.active;
    uint64_t stamp = kly_hash_combine(active, (uint64_t)ed->zones.resident.len);
    if (et->area_world == ed->zones.world && et->area_zone == active && et->area_stamp == stamp) return;
    et->area_world = ed->zones.world;
    et->area_zone = active;
    et->area_stamp = stamp;
    et->editable_count = 0;
    if (active) et->editable_count = KLY_MIN(kly_terrain_editable_columns(ed->project, ed->zones.world, active, et->editable, MAX_EDITABLE), MAX_EDITABLE);
    else et->editable[et->editable_count++] = kly_terrain_column(ed->zones.anchor.x, ed->zones.anchor.z);
    kly_terrain_set_editable(t, et->editable, et->editable_count);
    KlyVec(KlyTerrainColumn) load = { 0 };
    for (uint32_t i = 0; i < et->editable_count; ++i)
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) kly_vec_push(&load, kly_terrain_column(et->editable[i].x + dx, et->editable[i].z + dz));
    kly_terrain_load_columns(t, load.data, load.len);
    kly_vec_free(&load);
}

/* ---- undo ---- */

typedef struct TerrainCmd {
    EdTerrain *et;
    KlyWorld *world;
    KlyTerrainUndo *undo;
    KlyZoneKey zone;          /* foliage commands */
    KlyFoliageVec before, after;
    bool foliage;
} TerrainCmd;

static void cmd_apply(TerrainCmd *c, bool redo) {
    KlyTerrain *t = ed_terrain_for(c->et, c->world);
    if (!t) return;
    if (c->foliage) {
        const KlyFoliageVec *v = redo ? &c->after : &c->before;
        kly_terrain_set_foliage(t, c->zone, v->data, v->len);
        ed_zones_mark_dirty(c->et->ed, c->zone);
    } else {
        kly_terrain_undo_apply(t, c->undo, redo);
    }
}
static void cmd_redo(void *d) { cmd_apply(d, true); }
static void cmd_undo(void *d) { cmd_apply(d, false); }
static void cmd_free(void *d) {
    TerrainCmd *c = d;
    kly_terrain_undo_free(c->undo);
    kly_vec_free(&c->before);
    kly_vec_free(&c->after);
    kly_free(c);
}

static bool fol_same(const KlyFoliageInstance *a, uint32_t na, const KlyFoliageInstance *b, uint32_t nb) {
    if (na != nb) return false;
    for (uint32_t i = 0; i < na; ++i)
        if (memcmp(&a[i].pos, &b[i].pos, sizeof a[i].pos) || a[i].yaw != b[i].yaw || a[i].scale != b[i].scale ||
            a[i].type != b[i].type || a[i].pinned != b[i].pinned)
            return false;
    return true;
}

void ed_terrain_push_foliage(KlyEditor *ed, KlyWorld *w, EdZoneFoliageVec *before, const char *label) {
    KlyTerrain *t = ed->terrain ? ed_terrain_for(ed->terrain, w) : NULL;
    if (t) {
        kly_undo_begin(ed->undo, label);
        kly_vec_foreach(EdZoneFoliage, z, before) {
            uint32_t n;
            const KlyFoliageInstance *now = kly_terrain_foliage(t, z->zone, &n);
            if (fol_same(z->inst.data, z->inst.len, now, n)) continue;
            TerrainCmd *c = KLY_NEW(TerrainCmd);
            *c = (TerrainCmd){ .et = ed->terrain, .world = w, .zone = z->zone, .foliage = true, .before = z->inst };
            memset(&z->inst, 0, sizeof z->inst);
            for (uint32_t i = 0; i < n; ++i) kly_vec_push(&c->after, now[i]);
            ed_zones_mark_dirty(ed, z->zone);
            kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = label, .redo = cmd_redo, .undo = cmd_undo, .free = cmd_free, .data = c });
        }
        kly_undo_end(ed->undo);
    }
    ed_zone_foliage_free(before);
}

/* ---- strokes ---- */

static void stroke_begin(EdTerrain *et, KlyTerrain *t) {
    et->stroke = kly_terrain_stroke_begin(t);
    et->stroke_terrain = t;
    et->stroke_world = et->ed->zones.world;
    et->stroke_changed = et->stroke_blocked = 0;
    et->stroke_ms = 0;
}

static void dab(EdTerrain *et, const KlyTerrainBrush *b, double x, double z) {
    uint64_t t0 = kly_time_ns(); // determinism: editor timing display only
    KlyTerrainDabResult r = kly_terrain_stroke_dab(et->stroke, b, x, z);
    et->stroke_ms += (double)(kly_time_ns() - t0) / 1e6; // determinism: editor timing display only
    et->stroke_changed += r.changed;
    et->stroke_blocked += r.blocked;
    et->last_x = x;
    et->last_z = z;
}

static void stroke_end(EdTerrain *et) {
    if (!et->stroke) return;
    KlyTerrainUndo *u = kly_terrain_stroke_end(et->stroke);
    et->stroke = NULL;
    snprintf(et->status, sizeof et->status, "%s: %u samples changed, %u blocked, %.2f ms",
             kly_terrain_tool_name(et->brush.tool), et->stroke_changed, et->stroke_blocked, et->stroke_ms);
    if (et->stroke_blocked && !et->stroke_changed)
        snprintf(et->status, sizeof et->status, "Outside the active zone and its Full neighbours: nothing changed");
    if (!u) return;
    TerrainCmd *c = KLY_NEW(TerrainCmd);
    *c = (TerrainCmd){ .et = et, .world = et->stroke_world, .undo = u };
    char label[64];
    snprintf(label, sizeof label, "Terrain %s", kly_terrain_tool_name(et->brush.tool));
    kly_undo_push(et->ed->undo, &(KlyUndoCommandDesc){ .label = label, .redo = cmd_redo, .undo = cmd_undo, .free = cmd_free, .data = c });
}

/* Dabs along a segment, every `spacing` radii. */
static void drag_to(EdTerrain *et, const KlyTerrainBrush *b, double x, double z) {
    double dx = x - et->last_x, dz = z - et->last_z, len = sqrt(dx * dx + dz * dz);
    double step = KLY_MAX(b->radius * et->spacing, 0.05);
    if (len < step) return;
    uint32_t n = (uint32_t)floor(len / step);
    double sx = et->last_x, sz = et->last_z;
    for (uint32_t i = 1; i <= n; ++i) dab(et, b, sx + dx * (i * step / len), sz + dz * (i * step / len));
}

uint32_t kly_editor_terrain_stroke(KlyEditor *ed, const KlyTerrainBrush *b, const KlyVec2 *points, uint32_t count,
                                   uint32_t *blocked) {
    EdTerrain *et = ed->terrain;
    KlyTerrain *t = ed_terrain_current(ed);
    if (blocked) *blocked = 0;
    if (!et || !t || !count) return 0;
    if (ed->zones.implicit) ed_zones_materialize_active(ed);
    ed_terrain_update(ed);
    KlyDVec3 o = ed_active_origin(ed);
    KlyTerrainBrush brush = *b;
    et->brush = brush;
    /* one painted layer: a stroke's layer becomes the highlighted one */
    if (brush.tool == KLY_TERRAIN_PAINT && brush.layer < kly_terrain_settings(t)->layer_count) et->layer_sel = brush.layer;
    stroke_begin(et, t);
    if (brush.tool == KLY_TERRAIN_RAMP && count >= 2) {
        float h0 = 0, h1 = 0;
        double ax = o.x + points[0].x, az = o.z + points[0].y, bx = o.x + points[count - 1].x, bz = o.z + points[count - 1].y;
        /* brushes write sculpted heights (the layers' static offsets come on top) */
        kly_terrain_sculpted_height_at(t, ax, az, &h0);
        kly_terrain_sculpted_height_at(t, bx, bz, &h1);
        brush.ramp_start = kly_dv3(ax, b->ramp_start.y != 0 ? b->ramp_start.y : h0, az);
        brush.ramp_end = kly_dv3(bx, b->ramp_end.y != 0 ? b->ramp_end.y : h1, bz);
        dab(et, &brush, (ax + bx) * 0.5, (az + bz) * 0.5);
    } else {
        dab(et, &brush, o.x + points[0].x, o.z + points[0].y);
        for (uint32_t i = 1; i < count; ++i) drag_to(et, &brush, o.x + points[i].x, o.z + points[i].y);
    }
    uint32_t changed = et->stroke_changed;
    if (blocked) *blocked = et->stroke_blocked;
    stroke_end(et);
    return changed;
}

void kly_editor_terrain_set_tool(KlyEditor *ed, int tool) {
    if (!ed->terrain) return;
    ed->terrain->tool = tool >= 0 && tool < KLY_TERRAIN_TOOL_COUNT ? tool : -1;
    if (ed->terrain->tool >= 0) {
        ed->terrain->brush.tool = (KlyTerrainTool)tool;
        ed->terrain->foliage_tool = ED_FOLIAGE_TOOL_NONE;
    }
}

const char *kly_editor_terrain_status(const KlyEditor *ed) { return ed->terrain ? ed->terrain->status : ""; }

/* Rescatters foliage over every editable zone as one undo step. */
uint32_t kly_editor_terrain_scatter(KlyEditor *ed) { return ed_foliage_scatter(ed, true, "Scatter foliage"); }

/* ---- viewport ---- */

bool ed_terrain_tool_active(const KlyEditor *ed) { return ed->terrain && (ed->terrain->tool >= 0 || ed->terrain->foliage_tool); }

bool ed_terrain_viewport_input(KlyEditor *ed, KlyVec3 origin, KlyVec3 dir, bool pressed, bool down, bool released) {
    EdTerrain *et = ed->terrain;
    if (et && et->foliage_tool) return ed_foliage_viewport_input(ed, origin, dir, pressed, down, released);
    KlyTerrain *t = ed_terrain_current(ed);
    if (!et || et->tool < 0 || !t) return false;
    ed_terrain_update(ed);
    KlyDVec3 o = ed_active_origin(ed);
    KlyDVec3 wo = kly_dv3(o.x + origin.x, o.y + origin.y, o.z + origin.z);
    KlyTerrainHit hit;
    et->hover = kly_terrain_raycast(t, wo, dir, 4096.0, &hit);
    if (!et->hover) {
        /* no terrain under the mouse: the y = 0 plane, so a first tile can be started */
        if (fabsf(dir.y) > 1e-6f) {
            double s = -wo.y / dir.y;
            if (s > 0) {
                hit.point = kly_dv3(wo.x + dir.x * s, 0, wo.z + dir.z * s);
                et->hover = true;
            }
        }
    }
    if (!et->hover) return true;
    et->hover_point = hit.point;
    et->hover_editable = kly_terrain_column_editable(t, kly_terrain_column_at(t, hit.point.x, hit.point.z));
    KlyTerrainBrush b = et->brush;
    b.tool = (KlyTerrainTool)et->tool;
    b.layer = et->layer_sel; /* Paint: the highlighted layer */
    if (pressed && b.tool == KLY_TERRAIN_FLATTEN && !et->stroke) {
        ImGuiContext *ctx = igGetCurrentContext();
        if (et->pick_target || (ctx && igGetIO_Nil()->KeyCtrl)) {
            /* sample the target height; this click paints nothing */
            et->brush.target_height = (float)hit.point.y;
            et->pick_target = false;
            snprintf(et->status, sizeof et->status, "Target height %.2f m (picked)", hit.point.y);
            return true;
        }
    }
    if (pressed) {
        if (ed->zones.implicit) ed_zones_materialize_active(ed), ed_terrain_update(ed);
        stroke_begin(et, t);
        if (b.tool == KLY_TERRAIN_RAMP) {
            et->ramp_start = hit.point;
        } else {
            dab(et, &b, hit.point.x, hit.point.z);
        }
    } else if (down && et->stroke && b.tool != KLY_TERRAIN_RAMP) {
        drag_to(et, &b, hit.point.x, hit.point.z);
    }
    if (released && et->stroke) {
        if (b.tool == KLY_TERRAIN_RAMP) {
            b.ramp_start = et->ramp_start;
            b.ramp_end = hit.point;
            dab(et, &b, (b.ramp_start.x + b.ramp_end.x) * 0.5, (b.ramp_start.z + b.ramp_end.z) * 0.5);
        }
        et->brush.tool = b.tool;
        stroke_end(et);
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

/* A polyline over the terrain surface from a to b (world x, z). */
static void surface_line(KlyEditor *ed, KlyTerrain *t, ImDrawList *dl, double ax, double az, double bx, double bz, ImU32 col,
                         float thick) {
    const int n = 16;
    ImVec2 prev;
    bool have = false;
    for (int i = 0; i <= n; ++i) {
        double x = ax + (bx - ax) * i / n, z = az + (bz - az) * i / n;
        float h = 0;
        kly_terrain_height_at(t, x, z, &h);
        ImVec2 s;
        bool ok = project_world(ed, kly_dv3(x, h + 0.05, z), &s);
        if (ok && have) ImDrawList_AddLine(dl, prev, s, col, thick);
        prev = s;
        have = ok;
    }
}

void ed_terrain_overlay(KlyEditor *ed, void *draw_list) {
    EdTerrain *et = ed->terrain;
    ed_foliage_overlay(ed, draw_list);
    KlyTerrain *t = ed_terrain_current(ed);
    if (!et || !t || (et->tool < 0 && !kly_editor_panel_open(ed, "Terrain"))) return;
    ImDrawList *dl = draw_list;
    const EdTheme *th = ed->light ? &ed->theme_light : &ed->theme_dark;
    ImU32 accent = ed_rgba(th->colors[ED_COL_ACCENT]), err = ed_rgba(th->colors[ED_COL_ERROR]);
    /* The editable area: edges of editable columns that border locked ones. */
    KlyVec2 ts = kly_terrain_tile_size(t);
    for (uint32_t i = 0; i < et->editable_count; ++i) {
        KlyTerrainColumn c = et->editable[i];
        double x0 = c.x * (double)ts.x, z0 = c.z * (double)ts.y, x1 = x0 + ts.x, z1 = z0 + ts.y;
        static const int nb[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
        for (int k = 0; k < 4; ++k) {
            if (kly_terrain_column_editable(t, kly_terrain_column(c.x + nb[k][0], c.z + nb[k][1]))) continue;
            double ax = k == 1 ? x1 : x0, bx = k == 0 ? x0 : x1, az = k == 3 ? z1 : z0, bz = k == 2 ? z0 : z1;
            surface_line(ed, t, dl, ax, az, bx, bz, ed_alpha(accent, 0.6f), 1.5f);
        }
    }
    if (et->tool < 0 || !et->hover || et->foliage_tool) return;
    /* Brush gizmo: the radius ring and the hard core on the surface. */
    ImU32 col = et->hover_editable ? accent : err;
    float r = et->brush.radius;
    for (int ring = 0; ring < 2; ++ring) {
        float rr = ring ? r * KLY_CLAMP(et->brush.hardness, 0.0f, 1.0f) : r;
        if (rr <= 0.01f) continue;
        const int n = 48;
        ImVec2 prev;
        bool have = false;
        for (int i = 0; i <= n; ++i) {
            double a = (double)i / n * 2.0 * KLY_PI;
            double x = et->hover_point.x + cos(a) * rr, z = et->hover_point.z + sin(a) * rr;
            float h = (float)et->hover_point.y;
            kly_terrain_height_at(t, x, z, &h);
            ImVec2 s;
            bool ok = project_world(ed, kly_dv3(x, h + 0.05, z), &s);
            if (ok && have) ImDrawList_AddLine(dl, prev, s, ring ? ed_alpha(col, 0.5f) : col, ring ? 1.0f : 2.0f);
            prev = s;
            have = ok;
        }
    }
    ImVec2 c;
    if (project_world(ed, et->hover_point, &c)) ImDrawList_AddCircleFilled(dl, c, 3.0f, col, 8);
    if (!et->hover_editable) {
        KlyTerrainColumn hc = kly_terrain_column_at(t, et->hover_point.x, et->hover_point.z);
        char id[48];
        kly_terrain_column_format(hc, id, sizeof id);
        snprintf(ed->tooltip, sizeof ed->tooltip, "Column %s is outside the active zone and its Full neighbours", id);
    }
}

/* ---- panel ---- */

static const char *tool_icons[KLY_TERRAIN_TOOL_COUNT] = {
    KUI_ICON_PLUS, KUI_ICON_TRASH, KUI_ICON_GLOBE, KUI_ICON_GRID, KUI_ICON_LINE,
    KUI_ICON_DICE, KUI_ICON_CHART, KUI_ICON_BRUSH, KUI_ICON_ERASER,
};

void ed_terrain_panel(KlyEditor *ed, void *user) {
    (void)user;
    EdTerrain *et = ed->terrain;
    KlyTerrain *t = ed_terrain_current(ed);
    if (!et) return;
    if (!t) {
        kui_text_error(KUI_ICON_ERROR " This world's terrain settings are invalid (see the console)");
        return;
    }
    ed_terrain_update(ed);
    const KlyTerrainSettings *s = kly_terrain_settings(t);
    /* Tools */
    if (kui_icon_button(KUI_ICON_HAND, "Select (no tool)", et->tool < 0)) et->tool = -1;
    ed_kui_anchor("terrain.tool.none");
    for (int i = 0; i < KLY_TERRAIN_TOOL_COUNT; i++) {
        igSameLine(0, 3);
        if (kui_icon_button(tool_icons[i], kly_terrain_tool_name((KlyTerrainTool)i), et->tool == i)) kly_editor_terrain_set_tool(ed, i);
        char anchor[48];
        snprintf(anchor, sizeof anchor, "terrain.tool.%s", kly_terrain_tool_name((KlyTerrainTool)i));
        ed_kui_anchor(anchor);
    }
    kui_separator();
    if (kui_props_begin("terrain.brush")) {
        double radius = et->brush.radius, strength = et->brush.strength, hardness = et->brush.hardness, spacing = et->spacing;
        if (kui_prop_float("Size", &radius, 0.1, 0.5, 256.0, "m")) et->brush.radius = (float)radius;
        if (kui_prop_float("Strength", &strength, 0.01, 0.0, 1.0, NULL)) et->brush.strength = (float)strength;
        if (kui_prop_float("Hardness", &hardness, 0.01, 0.0, 1.0, NULL)) et->brush.hardness = (float)hardness;
        if (kui_prop_float("Spacing", &spacing, 0.01, 0.05, 2.0, NULL)) et->spacing = (float)spacing;
        static const char *fall[KLY_FALLOFF_COUNT] = { "Smooth", "Linear", "Sphere", "Constant" };
        static const int64_t fv[KLY_FALLOFF_COUNT] = { 0, 1, 2, 3 };
        int64_t f = et->brush.falloff;
        if (kui_prop_enum("Falloff", &f, fall, fv, KLY_FALLOFF_COUNT)) et->brush.falloff = (KlyTerrainFalloff)f;
        if (et->tool == KLY_TERRAIN_FLATTEN) {
            double target = et->brush.target_height;
            if (kui_prop_float("Target height", &target, 0.1, s->height_min, s->height_max, "m")) et->brush.target_height = (float)target;
            ed_kui_anchor("terrain.flatten.target");
            kui_tooltip("Flatten moves the terrain towards this height. Ctrl-click the terrain (or use the pick button) to take it from there");
            kui_prop_label("Pick target", NULL);
            if (kui_icon_button(KUI_ICON_EYEDROPPER, "Pick the target height: the next click on the terrain samples it", et->pick_target))
                et->pick_target = !et->pick_target;
            ed_kui_anchor("terrain.flatten.pick");
            if (et->pick_target) {
                kui_same_line();
                kui_text_dim("Click the terrain");
            }
        }
        if (et->tool == KLY_TERRAIN_NOISE) {
            double scale = et->brush.noise_scale;
            int64_t seed = (int64_t)et->brush.seed;
            if (kui_prop_float("Noise scale", &scale, 0.1, 0.0, 256.0, "m")) et->brush.noise_scale = (float)scale;
            if (kui_prop_int("Seed", &seed, 0, INT32_MAX, NULL)) et->brush.seed = (uint64_t)seed;
        }
        if (et->tool == KLY_TERRAIN_ERODE) {
            int64_t it = et->brush.iterations;
            if (kui_prop_int("Iterations", &it, 1, 64, NULL)) et->brush.iterations = (uint32_t)it;
        }
        if (et->tool == KLY_TERRAIN_HOLE) {
            kui_prop_label("Hole mode", NULL);
            if (kui_radio("Cut", !et->brush.erase)) et->brush.erase = false;
            kui_same_line();
            if (kui_radio("Fill", et->brush.erase)) et->brush.erase = true;
        }
        kui_props_end();
    }
    ed_terrain_layers_ui(ed, t);
    s = kly_terrain_settings(t); /* the layer list may have changed them */
    kui_separator();
    /* Status and feedback */
    uint32_t tiles = kly_terrain_tile_count(t);
    if (kui_props_begin("terrain.status")) {
        kui_prop_readonly("Resolution", "%u x %u per column, %.3g m spacing", s->resolution, s->resolution,
                          (double)kly_terrain_spacing(t).x);
        kui_prop_readonly("Editable columns", "%u (active zone and Full neighbours)", et->editable_count);
        kui_prop_readonly("Loaded tiles", "%u", tiles);
        kui_props_end();
    }
    if (ed->zones.implicit) kui_text_dim("The first stroke creates the active zone.");
    if (s->foliage_count) {
        if (kui_button(KUI_ICON_DICE " Scatter foliage")) kly_editor_terrain_scatter(ed);
        ed_kui_anchor("terrain.scatter");
        kui_tooltip("Rescatters the active zone and its Full neighbours; hand-placed (pinned) plants stay");
    }
    if (et->status[0]) {
        if (strstr(et->status, "Outside") || strstr(et->status, "Can't") || strstr(et->status, "can't"))
            kui_text_error(KUI_ICON_WARNING " %s", et->status);
        else kui_text_dim("%s", et->status);
    }
    ed_terrain_heightmap_ui(ed);
}

/* ---- unsaved changes (ed_files.c) ---- */

void ed_terrain_apply_settings(KlyEditor *ed) {
    EdTerrain *et = ed->terrain;
    if (!et) return;
    kly_vec_foreach(EdTerrainWorld, tw, &et->worlds) if (tw->terrain) settings_to_world(tw);
}

uint32_t ed_terrain_unsaved(KlyEditor *ed, KlyStrBuf *names) {
    EdTerrain *et = ed->terrain;
    if (!et) return 0;
    uint32_t tiles = 0;
    kly_vec_foreach(EdTerrainWorld, tw, &et->worlds) {
        if (!tw->terrain) continue;
        for (uint32_t i = 0; i < kly_terrain_tile_count(tw->terrain); i++)
            tiles += kly_terrain_tile_dirty(kly_terrain_tile_at(tw->terrain, i));
    }
    if (tiles && names) {
        if (names->len) kly_sb_append_char(names, '\n');
        kly_sb_appendf(names, "Terrain (%u tile%s)", tiles, tiles == 1 ? "" : "s");
    }
    return tiles ? 1 : 0;
}

bool ed_terrain_holds(KlyEditor *ed) { return ed->terrain && ed->terrain->worlds.len; }
