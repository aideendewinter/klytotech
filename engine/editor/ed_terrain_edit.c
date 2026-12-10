/* Klytotech editor — terrain settings as undoable edits.
 *
 * A world's terrain settings (kly/terrain.h: resolution, height range,
 * splat layers, foliage types, wind) live in its KlyTerrain while the
 * editor runs and go into the world file's `terrain` node when it is
 * written. Every edit here is one undo step (SetCmd) holding the settings
 * before and after, plus what else had to move with them:
 *
 * - Layers added, removed or reordered: every tile's weights move with
 *   their layers (kly_terrain_remap_layers), after every tile file of the
 *   world is loaded, so all of them are rewritten in the new layout. Undo
 *   remaps back and restores the weights exactly from a snapshot; foliage
 *   types follow their layer's new index.
 * - Foliage types added, removed, reordered or renamed: the instances of
 *   every zone move with their type (instances are stored under the type's
 *   name, in type order). Zones whose files name a removed or renamed type
 *   are loaded and kept until saved, so their files are rewritten too.
 * - A placement rule changed (layer, density, slopes, heights, scales,
 *   shape, model, clearance) with Auto scatter on: the active zone and its
 *   Full neighbours are rescattered in the same step (pinned instances
 *   stay), live while a slider is dragged.
 * - Resolution and height range: only while the world has no tiles (the
 *   tiles' samples depend on them).
 *
 * Property edits in the panels are gestures: they apply live and become
 * one step when no widget is active any more (ed_terrain_edit_begin /
 * _live / _end). Heightmap import is a stroke (kly_terrain_stroke_heights)
 * over the active zone's columns, undone like a brush stroke. */
#include "ed_imgui.h"
#include "ed_terrain.h"
#include "kly/assets.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/world.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define STBI_NO_STDIO
#include <stb_image.h>

static void status(EdTerrain *et, const char *fmt, ...) KLY_PRINTF(2, 3);
static void status(EdTerrain *et, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(et->status, sizeof et->status, fmt, ap);
    va_end(ap);
}

static KlyWorld *world_of(KlyEditor *ed, const char *key) {
    if (!ed->project) return NULL;
    return key && key[0] ? kly_project_world(ed->project, key) : ed->zones.world;
}

/* ---- the undo step ---- */

typedef struct TileSplat {
    KlyTerrainColumn col;
    uint8_t *splat;
} TileSplat;

typedef struct SetCmd {
    EdTerrain *et;
    KlyWorld *world;
    KlyTerrainSettings before, after;
    bool remap;                                  /* layers added, removed or moved */
    int32_t from_after[KLY_TERRAIN_MAX_LAYERS];  /* after layer k <- before layer */
    int32_t from_before[KLY_TERRAIN_MAX_LAYERS]; /* before layer k <- after layer (then the snapshot) */
    KlyVec(TileSplat) splat;                     /* weights before a remap */
    EdZoneFoliageVec fol_before, fol_after;
    KlyVec(KlyZoneKey) hold;                     /* zones rewritten for renamed / removed types */
} SetCmd;

static void set_fol(KlyEditor *ed, KlyTerrain *t, const EdZoneFoliageVec *v) {
    kly_vec_foreach(const EdZoneFoliage, z, v) {
        kly_terrain_set_foliage(t, z->zone, z->inst.data, z->inst.len);
        ed_zones_mark_dirty(ed, z->zone);
    }
}

static void settings_changed(EdTerrain *et, KlyWorld *w, KlyTerrain *t) {
    if (kly_terrain_settings(t)->foliage_count) ed_terrain_ensure_section(et);
    ed_terrain_settings_to_world(et, w);
    ed_terrain_offsets_refresh(et, t);
}

static void set_apply(SetCmd *c, bool redo) {
    EdTerrain *et = c->et;
    KlyEditor *ed = et->ed;
    KlyTerrain *t = ed_terrain_for(et, c->world);
    if (!t) return;
    /* files naming renamed types: read (with the settings they were
     * written with) before the names change */
    kly_vec_foreach(KlyZoneKey, z, &c->hold) ed_zones_hold(ed, *z);
    const KlyTerrainSettings *to = redo ? &c->after : &c->before;
    if (c->remap) {
        kly_terrain_remap_layers(t, to, redo ? c->from_after : c->from_before);
        if (!redo) kly_vec_foreach(TileSplat, ts, &c->splat) kly_terrain_tile_set_splat(t, ts->col, ts->splat);
    } else {
        kly_terrain_set_settings(t, to);
    }
    set_fol(ed, t, redo ? &c->fol_after : &c->fol_before);
    settings_changed(et, c->world, t);
    if (et->layer_sel >= to->layer_count) et->layer_sel = to->layer_count - 1;
    if (et->foliage_sel >= to->foliage_count) et->foliage_sel = to->foliage_count ? to->foliage_count - 1 : 0;
}
static void set_undo(void *d) { set_apply(d, false); }
static void set_redo(void *d) { set_apply(d, true); }
static void set_free(void *d) {
    SetCmd *c = d;
    kly_vec_foreach(TileSplat, ts, &c->splat) kly_free(ts->splat);
    kly_vec_free(&c->splat);
    ed_zone_foliage_free(&c->fol_before);
    ed_zone_foliage_free(&c->fol_after);
    kly_vec_free(&c->hold);
    kly_free(c);
}

static void settings_text(const KlyTerrainSettings *s, KlyStrBuf *out) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    kly_terrain_settings_write(s, &d, NULL);
    kly_kdl_write(&d.root, out);
    kly_kdl_free(&d);
}

static bool settings_same(const KlyTerrainSettings *a, const KlyTerrainSettings *b) {
    KlyStrBuf ta = { 0 }, tb = { 0 };
    settings_text(a, &ta);
    settings_text(b, &tb);
    bool same = ta.len == tb.len && memcmp(ta.data, tb.data, ta.len) == 0;
    kly_sb_free(&ta);
    kly_sb_free(&tb);
    return same;
}

bool ed_foliage_rules_differ(const KlyFoliageType *a, const KlyFoliageType *b) {
    return a->layer != b->layer || a->density != b->density || a->min_slope_deg != b->min_slope_deg ||
           a->max_slope_deg != b->max_slope_deg || a->min_height != b->min_height || a->max_height != b->max_height ||
           a->min_scale != b->min_scale || a->max_scale != b->max_scale || a->shape != b->shape || (a->mesh != 0) != (b->mesh != 0) ||
           a->clearance != b->clearance;
}

/* Does `after` scatter differently from `before` (types matched by ffrom)? */
static bool rules_changed(const KlyTerrainSettings *before, const KlyTerrainSettings *after, const int32_t *ffrom) {
    for (uint32_t k = 0; k < after->foliage_count; ++k) {
        int32_t j = ffrom ? ffrom[k] : (int32_t)k;
        if (j < 0 || j >= (int32_t)before->foliage_count) return true; /* a new type */
        if (ed_foliage_rules_differ(&before->foliage[j], &after->foliage[k])) return true;
    }
    return false;
}

/* Zones of the world whose files store instances of one of the names (and
 * that aren't loaded): appended to out. False when they are in another
 * world than the active one (the editor loads zones of the active world). */
static bool zones_naming(KlyEditor *ed, KlyWorld *w, const char *const *names, uint32_t n, KlyVec(KlyZoneKey) *out) {
    if (!n) return true;
    KlyStrBuf path = { 0 }, needle = { 0 };
    bool ok = true;
    for (uint32_t i = 0; i < kly_world_zone_count(w); ++i) {
        KlyZoneKey z = kly_world_zone_at(w, i);
        EdResident *r = ed_zones_find(ed, z);
        if (r && r->loaded) continue;
        kly_sb_clear(&path);
        kly_project_zone_path(w, kly_world_zone_anchor(w, z), ed->root, &path);
        size_t len = 0;
        char *text = kly_fs_exists(kly_sb_cstr(&path)) ? kly_fs_read(kly_sb_cstr(&path), &len) : NULL;
        bool names_it = false;
        for (uint32_t k = 0; text && k < n && !names_it; ++k) {
            kly_sb_clear(&needle);
            kly_sb_appendf(&needle, "type \"%s\"", names[k]);
            names_it = strstr(text, kly_sb_cstr(&needle)) != NULL;
        }
        kly_free(text);
        if (!names_it) continue;
        if (w != ed->zones.world) ok = false;
        else kly_vec_push(out, z);
    }
    kly_sb_free(&path);
    kly_sb_free(&needle);
    return ok;
}

/* One undo step from the terrain's settings to `after`. from: after layer k
 * <- before layer (NULL: the same layers); ffrom: after type k <- before
 * type (NULL: the same types). fol_start (taken): the zones' foliage when a
 * live gesture began (its changes are part of this step). */
static bool settings_commit(KlyEditor *ed, KlyWorld *w, const KlyTerrainSettings *after_in, const int32_t *from,
                            const int32_t *ffrom, const KlyTerrainSettings *before_in, EdZoneFoliageVec *fol_start,
                            const char *label) {
    EdTerrain *et = ed->terrain;
    KlyTerrain *t = et && w ? ed_terrain_for(et, w) : NULL;
    if (!t) {
        if (et) status(et, "Can't edit: this world's terrain settings are invalid (see the console)");
        if (fol_start) ed_zone_foliage_free(fol_start);
        return false;
    }
    KlyTerrainSettings after = *after_in;
    const KlyTerrainSettings before = before_in ? *before_in : *kly_terrain_settings(t);
    KlyStrBuf err = { 0 };
    bool ok = kly_terrain_settings_valid(&after, &err);
    if (!ok) status(et, "Can't apply: %s", kly_sb_cstr(&err));
    kly_sb_free(&err);
    for (uint32_t k = 0; ok && k < after.foliage_count; ++k)
        for (uint32_t j = 0; j < k; ++j)
            if (!strcmp(after.foliage[j].name, after.foliage[k].name)) {
                status(et, "Can't apply: two foliage types are called \"%s\"", after.foliage[k].name);
                ok = false;
            }
    if (ok && (after.resolution != before.resolution || after.height_min != before.height_min || after.height_max != before.height_max) &&
        (kly_terrain_tile_count(t) || kly_terrain_file_columns(w, ed->root, NULL, 0))) {
        status(et, "Can't change the resolution or height range: %s has terrain tiles", kly_world_key(w));
        ok = false;
    }
    bool remap = ok && (from || after.layer_count != before.layer_count);
    /* types removed or renamed: their names in zone files */
    const char *gone[KLY_TERRAIN_MAX_FOLIAGE];
    uint32_t ngone = 0;
    bool moved = ffrom || after.foliage_count != before.foliage_count;
    for (uint32_t j = 0; ok && j < before.foliage_count; ++j) {
        int32_t k = -1;
        for (uint32_t m = 0; m < after.foliage_count; ++m)
            if ((ffrom ? ffrom[m] : (int32_t)m) == (int32_t)j) k = (int32_t)m;
        if (k < 0 || strcmp(after.foliage[k].name, before.foliage[j].name)) gone[ngone++] = before.foliage[j].name;
    }
    KlyVec(KlyZoneKey) hold = { 0 };
    if (ok && !zones_naming(ed, w, gone, ngone, (void *)&hold)) {
        status(et, "Can't rename or remove foliage types of %s while another world is open: open it first", kly_world_key(w));
        ok = false;
    }
    if (!ok) {
        kly_vec_free(&hold);
        if (fol_start) ed_zone_foliage_free(fol_start);
        if (before_in) kly_terrain_set_settings(t, before_in); /* the gesture's live changes */
        return false;
    }
    SetCmd *c = KLY_NEW(SetCmd);
    c->et = et;
    c->world = w;
    c->before = before;
    c->after = after;
    c->remap = remap;
    c->hold.data = hold.data, c->hold.len = hold.len, c->hold.cap = hold.cap;
    kly_vec_foreach(KlyZoneKey, z, &c->hold) ed_zones_hold(ed, *z);
    /* foliage before: the gesture's start, or every zone the terrain holds
     * (and the editable ones, which a rescatter changes) */
    if (fol_start) {
        c->fol_before = *fol_start;
        memset(fol_start, 0, sizeof *fol_start);
    }
    bool scatter = et->auto_scatter && w == ed->zones.world && kly_terrain_tile_count(t) && after.foliage_count &&
                   rules_changed(&before, &after, ffrom);
    if (moved || ngone || scatter) {
        uint32_t nz = kly_terrain_foliage_zones(t, NULL, 0);
        KlyZoneKey *zs = KLY_NEW_ARRAY(KlyZoneKey, nz ? nz : 1);
        kly_terrain_foliage_zones(t, zs, nz);
        for (uint32_t i = 0; i < nz; ++i) ed_zone_foliage_take(t, zs[i], &c->fol_before);
        kly_free(zs);
        KlyZoneKey ez[256];
        uint32_t ne = KLY_MIN(ed_terrain_editable_zones(ed, ez, 256), 256u);
        for (uint32_t i = 0; i < ne; ++i) ed_zone_foliage_take(t, ez[i], &c->fol_before);
    }
    if (remap) {
        /* every tile of the world, so all of them are rewritten */
        uint32_t nf = kly_terrain_file_columns(w, ed->root, NULL, 0);
        KlyTerrainColumn *cols = KLY_NEW_ARRAY(KlyTerrainColumn, nf ? nf : 1);
        kly_terrain_file_columns(w, ed->root, cols, nf);
        kly_terrain_load_columns(t, cols, nf);
        kly_free(cols);
        for (uint32_t k = 0; k < KLY_TERRAIN_MAX_LAYERS; ++k) c->from_after[k] = c->from_before[k] = -1;
        for (uint32_t k = 0; k < after.layer_count; ++k)
            c->from_after[k] = from ? from[k] : (k < before.layer_count ? (int32_t)k : -1);
        for (uint32_t k = 0; k < after.layer_count; ++k)
            if (c->from_after[k] >= 0) c->from_before[c->from_after[k]] = (int32_t)k;
        size_t bytes = (size_t)before.resolution * before.resolution * before.layer_count;
        for (uint32_t i = 0; i < kly_terrain_tile_count(t); ++i) {
            const KlyTerrainTile *tile = kly_terrain_tile_at(t, i);
            TileSplat ts = { kly_terrain_tile_column(tile), KLY_NEW_ARRAY(uint8_t, bytes) };
            memcpy(ts.splat, kly_terrain_tile_data(tile)->splat, bytes);
            kly_vec_push(&c->splat, ts);
        }
    }
    /* the instances follow their types */
    if (moved || ngone) {
        int32_t to[KLY_TERRAIN_MAX_FOLIAGE];
        for (uint32_t j = 0; j < KLY_TERRAIN_MAX_FOLIAGE; ++j) to[j] = -1;
        for (uint32_t k = 0; k < after.foliage_count; ++k) {
            int32_t j = ffrom ? ffrom[k] : (k < before.foliage_count ? (int32_t)k : -1);
            if (j >= 0) to[j] = (int32_t)k;
        }
        KlyFoliageVec v = { 0 };
        kly_vec_foreach(EdZoneFoliage, z, &c->fol_before) {
            uint32_t n;
            const KlyFoliageInstance *inst = kly_terrain_foliage(t, z->zone, &n);
            kly_vec_clear(&v);
            for (uint32_t i = 0; i < n; ++i) {
                if (inst[i].type >= KLY_TERRAIN_MAX_FOLIAGE || to[inst[i].type] < 0) continue;
                KlyFoliageInstance fi = inst[i];
                fi.type = (uint32_t)to[inst[i].type];
                kly_vec_push(&v, fi);
            }
            kly_terrain_set_foliage(t, z->zone, v.data, v.len);
        }
        kly_vec_free(&v);
    }
    if (remap) kly_terrain_remap_layers(t, &after, c->from_after);
    else kly_terrain_set_settings(t, &after);
    settings_changed(et, w, t);
    if (scatter) ed_foliage_scatter(ed, false, NULL);
    kly_vec_foreach(EdZoneFoliage, z, &c->fol_before) ed_zone_foliage_take(t, z->zone, &c->fol_after);
    kly_vec_foreach(EdZoneFoliage, z, &c->fol_after) ed_zones_mark_dirty(ed, z->zone);
    if (et->layer_sel >= after.layer_count) et->layer_sel = after.layer_count - 1;
    if (et->foliage_sel >= after.foliage_count) et->foliage_sel = after.foliage_count ? after.foliage_count - 1 : 0;
    if (!remap && !c->fol_before.len && !c->hold.len && settings_same(&before, &after)) {
        set_free(c);
        return true;
    }
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = label, .redo = set_redo, .undo = set_undo, .free = set_free, .data = c });
    if (scatter) status(et, "Rescattered the active zone and its Full neighbours");
    else if (!strstr(et->status, "Can't")) et->status[0] = 0;
    else et->status[0] = 0;
    return true;
}

/* ---- gestures ---- */

void ed_terrain_edit_begin(KlyEditor *ed, KlyWorld *w) {
    EdTerrain *et = ed->terrain;
    KlyTerrain *t = et ? ed_terrain_for(et, w) : NULL;
    if (!t || et->editing) return;
    et->editing = true;
    et->edit_world = w;
    et->edit_before = *kly_terrain_settings(t);
    et->edit_scattered = false;
    ed_zone_foliage_free(&et->edit_fol);
    KlyZoneKey ez[256];
    uint32_t ne = w == ed->zones.world ? KLY_MIN(ed_terrain_editable_zones(ed, ez, 256), 256u) : 0;
    for (uint32_t i = 0; i < ne; ++i) ed_zone_foliage_take(t, ez[i], &et->edit_fol);
}

void ed_terrain_edit_live(KlyEditor *ed, const KlyTerrainSettings *s) {
    EdTerrain *et = ed->terrain;
    KlyTerrain *t = et && et->editing ? ed_terrain_for(et, et->edit_world) : NULL;
    if (!t) return;
    KlyTerrainSettings prev = *kly_terrain_settings(t);
    if (s->layer_count != prev.layer_count || s->foliage_count != prev.foliage_count) return; /* not a property edit */
    if (!kly_terrain_set_settings(t, s)) return;
    ed_terrain_offsets_refresh(et, t);
    /* live rescatter (the step records it when the gesture ends) */
    if (et->auto_scatter && et->edit_world == ed->zones.world && kly_terrain_tile_count(t) && rules_changed(&prev, s, NULL)) {
        ed_foliage_scatter(ed, false, NULL);
        et->edit_scattered = true;
    }
}

void ed_terrain_edit_end(KlyEditor *ed, const char *label) {
    EdTerrain *et = ed->terrain;
    if (!et || !et->editing) return;
    et->editing = false;
    KlyTerrain *t = ed_terrain_for(et, et->edit_world);
    if (!t) return;
    KlyTerrainSettings after = *kly_terrain_settings(t);
    bool scattered = et->edit_scattered;
    /* the step goes from the gesture's start (the live changes are in it) */
    kly_terrain_set_settings(t, &et->edit_before);
    bool auto_was = et->auto_scatter;
    et->auto_scatter = false; /* already rescattered live */
    settings_commit(ed, et->edit_world, &after, NULL, NULL, &et->edit_before, scattered ? &et->edit_fol : NULL, label);
    et->auto_scatter = auto_was;
    ed_zone_foliage_free(&et->edit_fol);
}

/* ---- the API ---- */

bool kly_editor_terrain_settings(KlyEditor *ed, const char *world, KlyTerrainSettings *out) {
    KlyWorld *w = world_of(ed, world);
    KlyTerrain *t = w && ed->terrain ? ed_terrain_for(ed->terrain, w) : NULL;
    if (!t) return false;
    *out = *kly_terrain_settings(t);
    return true;
}

static KlyTerrain *edit_target(KlyEditor *ed, const char *world, KlyWorld **w) {
    *w = world_of(ed, world);
    KlyTerrain *t = *w && ed->terrain ? ed_terrain_for(ed->terrain, *w) : NULL;
    if (!t && ed->terrain) status(ed->terrain, "Can't edit: no world \"%s\" with valid terrain settings", world ? world : "");
    return t;
}

bool kly_editor_set_terrain_settings(KlyEditor *ed, const char *world, const KlyTerrainSettings *s) {
    KlyWorld *w;
    KlyTerrain *t = edit_target(ed, world, &w);
    if (!t) return false;
    const KlyTerrainSettings *cur = kly_terrain_settings(t);
    if (s->layer_count != cur->layer_count || s->foliage_count != cur->foliage_count) {
        status(ed->terrain, "Can't apply: add, remove and move layers and foliage types one at a time");
        return false;
    }
    return settings_commit(ed, w, s, NULL, NULL, NULL, NULL, "Terrain settings");
}

uint32_t kly_editor_terrain_add_layer(KlyEditor *ed, const char *world, const KlyTerrainLayer *layer) {
    KlyWorld *w;
    KlyTerrain *t = edit_target(ed, world, &w);
    if (!t) return UINT32_MAX;
    KlyTerrainSettings s = *kly_terrain_settings(t);
    if (s.layer_count >= KLY_TERRAIN_MAX_LAYERS) {
        status(ed->terrain, "Can't add a layer: a world has at most %u", KLY_TERRAIN_MAX_LAYERS);
        return UINT32_MAX;
    }
    int32_t from[KLY_TERRAIN_MAX_LAYERS];
    for (uint32_t k = 0; k < s.layer_count; ++k) from[k] = (int32_t)k;
    from[s.layer_count] = -1;
    s.layers[s.layer_count++] = *layer;
    if (!settings_commit(ed, w, &s, from, NULL, NULL, NULL, "Add layer")) return UINT32_MAX;
    ed->terrain->layer_sel = s.layer_count - 1;
    return s.layer_count - 1;
}

bool kly_editor_terrain_remove_layer(KlyEditor *ed, const char *world, uint32_t index) {
    KlyWorld *w;
    KlyTerrain *t = edit_target(ed, world, &w);
    if (!t) return false;
    KlyTerrainSettings s = *kly_terrain_settings(t);
    if (index >= s.layer_count) return false;
    if (s.layer_count == 1) {
        status(ed->terrain, "Can't remove the only layer");
        return false;
    }
    KlyStrBuf users = { 0 };
    for (uint32_t f = 0; f < s.foliage_count; ++f)
        if (s.foliage[f].layer == index) kly_sb_appendf(&users, "%s\"%s\"", users.len ? ", " : "", s.foliage[f].name);
    if (users.len) {
        status(ed->terrain, "Can't remove layer \"%s\": foliage grows on it (%s)", s.layers[index].name, kly_sb_cstr(&users));
        kly_sb_free(&users);
        return false;
    }
    kly_sb_free(&users);
    int32_t from[KLY_TERRAIN_MAX_LAYERS];
    uint32_t n = 0;
    for (uint32_t k = 0; k < s.layer_count; ++k)
        if (k != index) {
            from[n] = (int32_t)k;
            s.layers[n++] = s.layers[k];
        }
    s.layer_count = n;
    for (uint32_t f = 0; f < s.foliage_count; ++f)
        if (s.foliage[f].layer > index) s.foliage[f].layer--;
    return settings_commit(ed, w, &s, from, NULL, NULL, NULL, "Remove layer");
}

bool kly_editor_terrain_move_layer(KlyEditor *ed, const char *world, uint32_t a, uint32_t b) {
    KlyWorld *w;
    KlyTerrain *t = edit_target(ed, world, &w);
    if (!t) return false;
    KlyTerrainSettings s = *kly_terrain_settings(t), old = s;
    if (a >= s.layer_count || b >= s.layer_count) return false;
    if (a == b) return true;
    int32_t order[KLY_TERRAIN_MAX_LAYERS], to[KLY_TERRAIN_MAX_LAYERS];
    uint32_t n = 0;
    for (uint32_t k = 0; k < s.layer_count; ++k)
        if (k != a) order[n++] = (int32_t)k;
    memmove(&order[b + 1], &order[b], sizeof *order * (n - b));
    order[b] = (int32_t)a;
    for (uint32_t k = 0; k < s.layer_count; ++k) {
        s.layers[k] = old.layers[order[k]];
        to[order[k]] = (int32_t)k;
    }
    for (uint32_t f = 0; f < s.foliage_count; ++f) s.foliage[f].layer = (uint32_t)to[old.foliage[f].layer];
    if (!settings_commit(ed, w, &s, order, NULL, NULL, NULL, "Move layer")) return false;
    ed->terrain->layer_sel = b;
    return true;
}

uint32_t kly_editor_foliage_add_type(KlyEditor *ed, const char *world, const KlyFoliageType *type) {
    KlyWorld *w;
    KlyTerrain *t = edit_target(ed, world, &w);
    if (!t) return UINT32_MAX;
    KlyTerrainSettings s = *kly_terrain_settings(t);
    if (s.foliage_count >= KLY_TERRAIN_MAX_FOLIAGE) {
        status(ed->terrain, "Can't add a foliage type: a world has at most %u", KLY_TERRAIN_MAX_FOLIAGE);
        return UINT32_MAX;
    }
    int32_t ffrom[KLY_TERRAIN_MAX_FOLIAGE];
    for (uint32_t k = 0; k < s.foliage_count; ++k) ffrom[k] = (int32_t)k;
    ffrom[s.foliage_count] = -1;
    s.foliage[s.foliage_count++] = *type;
    if (!settings_commit(ed, w, &s, NULL, ffrom, NULL, NULL, "Add foliage type")) return UINT32_MAX;
    ed->terrain->foliage_sel = s.foliage_count - 1;
    return s.foliage_count - 1;
}

bool kly_editor_foliage_remove_type(KlyEditor *ed, const char *world, uint32_t index) {
    KlyWorld *w;
    KlyTerrain *t = edit_target(ed, world, &w);
    if (!t) return false;
    KlyTerrainSettings s = *kly_terrain_settings(t);
    if (index >= s.foliage_count) return false;
    int32_t ffrom[KLY_TERRAIN_MAX_FOLIAGE];
    uint32_t n = 0;
    for (uint32_t k = 0; k < s.foliage_count; ++k)
        if (k != index) {
            ffrom[n] = (int32_t)k;
            s.foliage[n++] = s.foliage[k];
        }
    s.foliage_count = n;
    return settings_commit(ed, w, &s, NULL, ffrom, NULL, NULL, "Remove foliage type");
}

bool kly_editor_foliage_move_type(KlyEditor *ed, const char *world, uint32_t a, uint32_t b) {
    KlyWorld *w;
    KlyTerrain *t = edit_target(ed, world, &w);
    if (!t) return false;
    KlyTerrainSettings s = *kly_terrain_settings(t), old = s;
    if (a >= s.foliage_count || b >= s.foliage_count) return false;
    if (a == b) return true;
    int32_t order[KLY_TERRAIN_MAX_FOLIAGE];
    uint32_t n = 0;
    for (uint32_t k = 0; k < s.foliage_count; ++k)
        if (k != a) order[n++] = (int32_t)k;
    memmove(&order[b + 1], &order[b], sizeof *order * (n - b));
    order[b] = (int32_t)a;
    for (uint32_t k = 0; k < s.foliage_count; ++k) s.foliage[k] = old.foliage[order[k]];
    if (!settings_commit(ed, w, &s, NULL, order, NULL, NULL, "Move foliage type")) return false;
    ed->terrain->foliage_sel = b;
    return true;
}

void kly_editor_foliage_set_auto_scatter(KlyEditor *ed, bool on) {
    if (ed->terrain) ed->terrain->auto_scatter = on;
}

/* ---- the Terrain panel's layers ---- */

static const char *const k_styles[KLY_TERRAIN_STYLE_COUNT] = { "Plain", "Grass", "Dirt", "Rock", "Sand" };
static const int64_t k_style_vals[KLY_TERRAIN_STYLE_COUNT] = { 0, 1, 2, 3, 4 };

static bool layer_props(KlyEditor *ed, KlyTerrainLayer *l, char *name_buf, size_t name_cap, bool *name_done) {
    bool ch = false;
    kui_prop_text("Layer name", name_buf, name_cap);
    ed_kui_anchor("terrain.layer.name");
    *name_done = igIsItemDeactivatedAfterEdit();
    float c[4] = { l->color.x, l->color.y, l->color.z, l->color.w };
    if (kui_prop_color("Layer colour", c, false)) l->color = kly_v4(c[0], c[1], c[2], l->color.w), ch = true;
    ed_kui_anchor("terrain.layer.color");
    int64_t st = l->style;
    if (kui_prop_enum("Layer style", &st, k_styles, k_style_vals, KLY_TERRAIN_STYLE_COUNT)) l->style = (uint32_t)st, ch = true;
    ed_kui_anchor("terrain.layer.style");
    double det = l->detail;
    if (kui_prop_float("Layer detail", &det, 0.01, 0.0, 1.0, NULL)) l->detail = (float)det, ch = true;
    static const char *const kmat[] = { "kmat" };
    if (ed_settings_asset_field(ed, "Layer material", &l->material, kmat, 1)) ch = true;
    ed_kui_anchor("terrain.layer.material");
    return ch;
}

void ed_terrain_layers_ui(KlyEditor *ed, KlyTerrain *t) {
    EdTerrain *et = ed->terrain;
    KlyWorld *w = ed->zones.world;
    const KlyTerrainSettings *s = kly_terrain_settings(t);
    if (!kui_component_header("Layers", KUI_ICON_LAYERS, NULL)) return;
    if (et->layer_sel >= s->layer_count) et->layer_sel = 0;
    for (uint32_t l = 0; l < s->layer_count; ++l) {
        char lab[64];
        snprintf(lab, sizeof lab, "%s##layer%u", s->layers[l].name, l);
        ImVec2 p = igGetCursorScreenPos();
        uint32_t rgba = ed_v4_rgba(ed_v4(s->layers[l].color.x, s->layers[l].color.y, s->layers[l].color.z, 1.0f));
        ImDrawList_AddRectFilled(igGetWindowDrawList(), p, ed_v2(p.x + 14, p.y + 14), ed_rgba(rgba), 3.0f, 0);
        igDummy(ed_v2(16, 14));
        igSameLine(0, 4);
        if (kui_selectable(lab, et->layer_sel == l)) {
            et->layer_sel = l;
            et->brush.layer = l;
            kly_editor_terrain_set_tool(ed, KLY_TERRAIN_PAINT);
        }
        char anchor[48];
        snprintf(anchor, sizeof anchor, "terrain.layer.%u", l);
        ed_kui_anchor(anchor);
    }
    uint32_t sel = et->layer_sel;
    if (kui_button(KUI_ICON_PLUS " Add layer")) {
        KlyTerrainLayer nl = { .color = { 0.5f, 0.5f, 0.5f, 1.0f }, .detail = 0.3f };
        snprintf(nl.name, sizeof nl.name, "layer %u", s->layer_count + 1);
        kly_editor_terrain_add_layer(ed, NULL, &nl);
    }
    ed_kui_anchor("terrain.layer.add");
    kui_same_line();
    if (kui_icon_button(KUI_ICON_TRASH, "Remove the selected layer", false)) kly_editor_terrain_remove_layer(ed, NULL, sel);
    ed_kui_anchor("terrain.layer.remove");
    kui_same_line();
    if (kui_icon_button("\xef\x81\xa2", "Move the selected layer up", false) && sel > 0) kly_editor_terrain_move_layer(ed, NULL, sel, sel - 1);
    ed_kui_anchor("terrain.layer.up");
    kui_same_line();
    if (kui_icon_button("\xef\x81\xa3", "Move the selected layer down", false) && sel + 1 < kly_terrain_settings(t)->layer_count)
        kly_editor_terrain_move_layer(ed, NULL, sel, sel + 1);
    ed_kui_anchor("terrain.layer.down");
    s = kly_terrain_settings(t);
    if (et->layer_sel >= s->layer_count) return;
    /* the selected layer's properties: live, one undo step per gesture */
    static char name_buf[KLY_TERRAIN_NAME_MAX];
    static uint32_t name_layer = UINT32_MAX;
    static const KlyTerrain *name_terrain;
    if (name_layer != et->layer_sel || name_terrain != t || !igIsAnyItemActive())
        snprintf(name_buf, sizeof name_buf, "%s", s->layers[et->layer_sel].name);
    name_layer = et->layer_sel;
    name_terrain = t;
    if (kui_props_begin("terrain.layerprops")) {
        KlyTerrainSettings ns = *s;
        bool name_done = false;
        bool ch = layer_props(ed, &ns.layers[et->layer_sel], name_buf, sizeof name_buf, &name_done);
        kui_props_end();
        if (name_done && name_buf[0] && strcmp(name_buf, s->layers[et->layer_sel].name)) {
            snprintf(ns.layers[et->layer_sel].name, sizeof ns.layers[et->layer_sel].name, "%s", name_buf);
            kly_editor_set_terrain_settings(ed, NULL, &ns);
        } else if (ch) {
            if (!et->editing) ed_terrain_edit_begin(ed, w);
            ed_terrain_edit_live(ed, &ns);
        }
    }
    if (et->editing && et->edit_world == w && !igIsAnyItemActive()) ed_terrain_edit_end(ed, "Layer properties");
}

/* ---- World Settings: resolution, height range, wind ---- */

void ed_terrain_world_settings(KlyEditor *ed, KlyWorld *w) {
    EdTerrain *et = ed->terrain;
    KlyTerrain *t = et && w ? ed_terrain_for(et, w) : NULL;
    if (!kui_component_header("Terrain", KUI_ICON_GLOBE, NULL)) return;
    if (!t) {
        kui_text_error(KUI_ICON_ERROR " This world's terrain settings are invalid (see the console)");
        return;
    }
    const KlyTerrainSettings *s = kly_terrain_settings(t);
    KlyTerrainSettings ns = *s;
    bool locked = kly_terrain_tile_count(t) || kly_terrain_file_columns(w, ed->root, NULL, 0);
    bool commit = false, live = false;
    /* One wind: with an Environment > Wind, foliage sways along its
     * direction by its speed, scaled by Foliage sway (the terrain renderer);
     * the terrain's own direction is used only without one. */
    bool has_wind = false, has_ocean;
    KlyWindDesc wind;
    KlyOceanDesc ocean;
    ed_world_read_water(w, &has_wind, &wind, &has_ocean, &ocean);
    if (kui_props_begin("worldterrain")) {
        static const char *const res_names[] = { "17", "33", "65", "129", "257", "513", "1025" };
        static const int64_t res_vals[] = { 17, 33, 65, 129, 257, 513, 1025 };
        if (locked) {
            kui_prop_readonly("Terrain resolution", "%u x %u per column, %.3g m spacing", s->resolution, s->resolution,
                              (double)kly_terrain_spacing(t).x);
            kui_prop_readonly("Terrain heights", "%g to %g m", (double)s->height_min, (double)s->height_max);
        } else {
            int64_t r = s->resolution;
            if (kui_prop_enum("Terrain resolution", &r, res_names, res_vals, KLY_ARRAY_COUNT(res_vals)))
                ns.resolution = (uint32_t)r, commit = true;
            ed_kui_anchor("terrain.resolution");
            double lo = s->height_min, hi = s->height_max;
            if (kui_prop_float("Lowest terrain height", &lo, 1.0, -100000.0, hi - 0.01, "m")) ns.height_min = (float)lo, live = true;
            ed_kui_anchor("terrain.height_min");
            if (kui_prop_float("Highest terrain height", &hi, 1.0, lo + 0.01, 100000.0, "m")) ns.height_max = (float)hi, live = true;
            ed_kui_anchor("terrain.height_max");
        }
        double ws = s->wind.strength, wd = s->wind.direction_deg;
        if (kui_prop_float("Foliage sway", &ws, 0.05, 0.0, 100.0, NULL)) ns.wind.strength = (float)ws, live = true;
        ed_kui_anchor("terrain.wind_strength");
        kui_tooltip(has_wind ? "How much foliage sways in the world's wind (Environment > Wind): 1 sways a plant as a breeze at 5 m/s "
                               "does; 0 keeps foliage still"
                             : "How much foliage sways: 1 is a breeze; 0 keeps foliage still");
        if (has_wind) {
            kui_prop_readonly("Wind direction", "%g deg, %g m/s (Environment > Wind)", (double)wind.direction, (double)wind.speed);
            kui_tooltip("Driven by Environment > Wind, the world's one wind");
        } else {
            if (kui_prop_float("Wind direction", &wd, 1.0, -360.0, 360.0, "deg")) ns.wind.direction_deg = (float)wd, live = true;
            kui_tooltip("Used while the world has no Environment > Wind; giving it one drives foliage from there");
        }
        ed_kui_anchor("terrain.wind_direction");
        kui_props_end();
    }
    if (has_wind) kui_text_dim("Foliage sways in the world's wind: Environment > Wind.");
    else kui_text_dim("No Environment > Wind: foliage sways by Foliage sway and Wind direction.");
    if (locked) kui_text_dim("Resolution and heights are fixed once the world has terrain tiles.");
    if (commit) kly_editor_set_terrain_settings(ed, kly_world_key(w), &ns);
    if (live) {
        if (!et->editing) ed_terrain_edit_begin(ed, w);
        ed_terrain_edit_live(ed, &ns);
    }
    if (et->editing && et->edit_world == w && !igIsAnyItemActive()) ed_terrain_edit_end(ed, "Terrain settings");
}

/* ---- heightmap import ---- */

/* 16-bit samples of a PNG (8-bit ones scaled up) or RAW file. */
static uint16_t *heightmap_read(const char *path, uint32_t raw_width, uint32_t *w, uint32_t *h, char *err, size_t cap) {
    size_t size = 0;
    char *data = kly_fs_read(path, &size);
    if (!data) {
        snprintf(err, cap, "Can't read %s", path);
        return NULL;
    }
    uint16_t *out = NULL;
    KlyStr ext = kly_path_extension(kly_str(path));
    if (kly_str_eq_c(ext, "raw") || kly_str_eq_c(ext, "r16")) {
        size_t n = size / 2;
        uint32_t ww = raw_width ? raw_width : (uint32_t)llround(sqrt((double)n));
        if (size % 2 || !ww || n % ww || n / ww < 2 || ww < 2) {
            snprintf(err, cap, "Can't import %s: %zu bytes aren't rows of %u 16-bit samples", path, size, ww);
        } else {
            *w = ww;
            *h = (uint32_t)(n / ww);
            out = KLY_NEW_ARRAY(uint16_t, n);
            for (size_t i = 0; i < n; ++i) out[i] = (uint16_t)((uint8_t)data[2 * i] | (uint16_t)((uint8_t)data[2 * i + 1] << 8));
        }
    } else if (size <= INT32_MAX) {
        int iw = 0, ih = 0, comp = 0;
        stbi_us *px = stbi_load_16_from_memory((const stbi_uc *)data, (int)size, &iw, &ih, &comp, 1);
        if (!px || iw < 2 || ih < 2) {
            snprintf(err, cap, "Can't import %s: %s", path, px ? "the image is too small" : stbi_failure_reason());
        } else {
            *w = (uint32_t)iw;
            *h = (uint32_t)ih;
            out = KLY_NEW_ARRAY(uint16_t, (size_t)iw * ih);
            memcpy(out, px, sizeof *out * (size_t)iw * ih);
        }
        stbi_image_free(px);
    }
    kly_free(data);
    return out;
}

/* Undo of an import: a brush stroke's record (ed_terrain.c's command). */
typedef struct ImportCmd {
    EdTerrain *et;
    KlyWorld *world;
    KlyTerrainUndo *undo;
} ImportCmd;
static void import_apply(ImportCmd *c, bool redo) {
    KlyTerrain *t = ed_terrain_for(c->et, c->world);
    if (t) kly_terrain_undo_apply(t, c->undo, redo);
}
static void import_undo(void *d) { import_apply(d, false); }
static void import_redo(void *d) { import_apply(d, true); }
static void import_free(void *d) {
    ImportCmd *c = d;
    kly_terrain_undo_free(c->undo);
    kly_free(c);
}

uint32_t kly_editor_terrain_import_heightmap(KlyEditor *ed, const KlyEditorHeightmap *desc) {
    EdTerrain *et = ed->terrain;
    KlyTerrain *t = ed_terrain_current(ed);
    if (!et || !t || !desc || !desc->path) return 0;
    char err[300] = { 0 };
    uint32_t iw = 0, ih = 0;
    uint16_t *img = heightmap_read(desc->path, desc->raw_width, &iw, &ih, err, sizeof err);
    if (!img) {
        status(et, "%s", err);
        return 0;
    }
    if (ed->zones.implicit) ed_zones_materialize_active(ed);
    ed_terrain_update(ed);
    KlyWorld *w = ed->zones.world;
    KlyTerrainColumn cols[64];
    uint32_t nc = KLY_MIN(kly_terrain_zone_columns(w, ed->zones.active, cols, 64), 64u);
    if (!nc) {
        kly_free(img);
        status(et, "Can't import: no active zone");
        return 0;
    }
    int32_t x0 = cols[0].x, x1 = cols[0].x, z0 = cols[0].z, z1 = cols[0].z;
    for (uint32_t i = 1; i < nc; ++i) {
        x0 = KLY_MIN(x0, cols[i].x), x1 = KLY_MAX(x1, cols[i].x);
        z0 = KLY_MIN(z0, cols[i].z), z1 = KLY_MAX(z1, cols[i].z);
    }
    int64_t q = kly_terrain_settings(t)->resolution - 1;
    int64_t gx0 = (int64_t)x0 * q, gz0 = (int64_t)z0 * q;
    uint32_t sw = (uint32_t)((x1 - x0 + 1) * q + 1), sh = (uint32_t)((z1 - z0 + 1) * q + 1);
    float *hv = KLY_NEW_ARRAY(float, (size_t)sw * sh);
    for (uint32_t j = 0; j < sh; ++j)
        for (uint32_t i = 0; i < sw; ++i) {
            /* bilinear, corner to corner */
            double u = (double)i / (sw - 1) * (iw - 1), v = (double)j / (sh - 1) * (ih - 1);
            uint32_t a = (uint32_t)KLY_MIN(floor(u), (double)(iw - 2)), b = (uint32_t)KLY_MIN(floor(v), (double)(ih - 2));
            double fu = u - a, fv = v - b;
            double p00 = img[(size_t)b * iw + a], p10 = img[(size_t)b * iw + a + 1];
            double p01 = img[(size_t)(b + 1) * iw + a], p11 = img[(size_t)(b + 1) * iw + a + 1];
            double val = (p00 * (1 - fu) + p10 * fu) * (1 - fv) + (p01 * (1 - fu) + p11 * fu) * fv;
            /* only the zone's own columns (a zone needn't be a rectangle) */
            int32_t cx = (int32_t)(x0 + (int64_t)KLY_MIN(i, sw - 2) / q), cz = (int32_t)(z0 + (int64_t)KLY_MIN(j, sh - 2) / q);
            bool mine = false;
            for (uint32_t k = 0; k < nc && !mine; ++k) mine = cols[k].x == cx && cols[k].z == cz;
            hv[(size_t)j * sw + i] = mine ? (float)((double)desc->offset + val / 65535.0 * (double)desc->range) : NAN;
        }
    kly_free(img);
    KlyTerrainStroke *st = kly_terrain_stroke_begin(t);
    KlyTerrainDabResult r = kly_terrain_stroke_heights(st, gx0, gz0, sw, sh, hv);
    KlyTerrainUndo *u = kly_terrain_stroke_end(st);
    kly_free(hv);
    KlyStr name = kly_path_filename(kly_str(desc->path));
    status(et, "Imported %.*s (%u x %u): %u samples changed, %u blocked", KLY_STR_ARG(name), iw, ih, r.changed, r.blocked);
    if (u) {
        ImportCmd *c = KLY_NEW(ImportCmd);
        *c = (ImportCmd){ et, w, u };
        kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = "Import heightmap", .redo = import_redo, .undo = import_undo,
                                                       .free = import_free, .data = c });
    }
    return r.changed;
}

void ed_terrain_heightmap_picked(KlyEditor *ed, const char *path) {
    if (ed->terrain) snprintf(ed->terrain->hm_path, sizeof ed->terrain->hm_path, "%s", path);
}

void ed_terrain_heightmap_ui(KlyEditor *ed) {
    EdTerrain *et = ed->terrain;
    if (!kui_component_header("Import heightmap", KUI_ICON_FILE, NULL)) return;
    if (kui_props_begin("terrain.heightmap")) {
        kui_prop_text("Heightmap file", et->hm_path, sizeof et->hm_path);
        ed_kui_anchor("terrain.heightmap.file");
        kui_prop_label("", NULL);
        if (kui_button(KUI_ICON_FOLDER_OPEN " Browse...")) ed_dialog_request(ed, ED_DIALOG_HEIGHTMAP);
        ed_kui_anchor("terrain.heightmap.browse");
        kui_prop_float("Height offset", &et->hm_offset, 0.1, -100000.0, 100000.0, "m");
        ed_kui_anchor("terrain.heightmap.offset");
        kui_prop_float("Height range", &et->hm_range, 0.1, -100000.0, 100000.0, "m");
        ed_kui_anchor("terrain.heightmap.range");
        kui_prop_int("RAW width", &et->hm_width, 0, 65536, "samples");
        kui_props_end();
    }
    kui_text_dim("16-bit PNG or RAW, stretched over the active zone; height = offset + value x range.");
    if (kui_button_primary(KUI_ICON_PLUS " Import into the active zone") && et->hm_path[0])
        kly_editor_terrain_import_heightmap(ed, &(KlyEditorHeightmap){ .path = et->hm_path, .offset = (float)et->hm_offset,
                                                                       .range = (float)et->hm_range,
                                                                       .raw_width = (uint32_t)et->hm_width });
    ed_kui_anchor("terrain.heightmap.import");
}
