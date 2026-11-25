/* Klytotech editor — the Build panel: tilemap tools on the active zone.
 *
 * Wraps kly/tilebuild.h: tools Paint / Erase / Room / Line / Pin / Reroll
 * and manual placement (Place / Remove / Eyedrop, plus an Auto / Manual
 * switch where Manual never runs the solver). Every tool use records its
 * KlyTileChanges (with the solve it triggered) as one undo step. Solves are
 * stored, never recomputed: zones save their tiles (with authoring states)
 * in the "tiles" zone-file section (the runtime reads the same section) and loading never runs the solver; an
 * edit re-solves only what it invalidated (the tracker's dirty cells and
 * neighbour checks), which the status area reports.
 *
 * The overlay draws on the active zone's grid: painted intent, tile states
 * (auto, pinned, manual), queued dirty regions, conflicts (override-caused
 * in the override colour, solver ones in red) and failed cells. Tools only
 * edit cells inside the active zone. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/assets.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/thread.h"
#include "kly/tilebuild.h"
#include "kly/tiles.h"

#include <float.h>
#include <stdio.h>

typedef enum Tool { TOOL_NONE = -1 } Tool;

struct EdBuild {
    KlyEditor *ed;
    KlyTileset ts;
    KlyTileGrid *grid;
    KlyTileBuild *build;
    int tool;                 /* KlyEditorBuildTool or TOOL_NONE */
    uint32_t layer;
    int32_t tile;             /* index into ts.tiles */
    uint32_t rotation;
    bool mirror;
    int32_t level;            /* tile row (y) the tools work on */
    int32_t room_height;
    uint64_t seed;
    double solve_ms;
    uint32_t resolved;
    bool dragging;
    KlyIVec3 drag_start, hover;
    bool hover_valid;
    void *section_glue;
    KlyVec(KlyCellBox) dirty_boxes;
    /* The last zone section read: what it overwrote, for discard. */
    KlyZoneKey read_zone;
    KlyVec(KlyTileChange) read_undo;
};

const char *kly_editor_build_tool_name(KlyEditorBuildTool t) {
    static const char *n[] = { "Paint", "Erase", "Room", "Line", "Place", "Remove", "Eyedrop", "Pin", "Reroll" };
    return t < KLY_BUILD_TOOL_COUNT ? n[t] : "?";
}

static KlyVec3 unit3(const EdBuild *b) {
    return kly_v3((float)b->ts.grid[0], (float)b->ts.grid[1], (float)b->ts.grid[2]);
}

/* ---- zone sections ---- */

typedef struct OwnerCtx {
    EdBuild *b;
} OwnerCtx;

static uint64_t owner_of(void *user, int32_t x, int32_t y, int32_t z) {
    EdBuild *b = user;
    KlyVec3 u = unit3(b);
    KlyDVec3 c = kly_dv3(((double)x + 0.5) * u.x, ((double)y + 0.5) * u.y, ((double)z + 0.5) * u.z);
    return ed_zone_at_point(b->ed, c);
}

static KlyCellBox zone_cells(EdBuild *b, KlyZoneKey zone) {
    KlyAabb core = ed_zone_core_local(b->ed, zone);
    KlyDVec3 o = ed_zone_origin(b->ed, zone);
    KlyVec3 u = unit3(b);
    KlyCellBox box;
    box.min[0] = (int32_t)floor((o.x + core.min.x) / u.x);
    box.min[1] = (int32_t)floor((o.y + core.min.y) / u.y);
    box.min[2] = (int32_t)floor((o.z + core.min.z) / u.z);
    box.max[0] = (int32_t)ceil((o.x + core.max.x) / u.x);
    box.max[1] = (int32_t)ceil((o.y + core.max.y) / u.y);
    box.max[2] = (int32_t)ceil((o.z + core.max.z) / u.z);
    return box;
}

static void section_write(void *user, KlyZoneKey zone, KlyKdlDoc *doc, KlyKdlNode *node) {
    EdBuild *b = user;
    KlyTileSection s = { .box = zone_cells(b, zone), .owner = owner_of, .owner_user = b, .owner_key = zone };
    kly_tile_section_write_kdl(b->grid, &b->ts, &s, doc, node);
}

static void merge_read_tile(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    EdBuild *b = user;
    KlyTileCell before = kly_tile_grid_get(b->grid, x, y, z, layer);
    kly_vec_push(&b->read_undo, ((KlyTileChange){ kly_iv3(x, y, z), layer, before, c }));
    kly_tile_grid_set(b->grid, x, y, z, layer, c);
}

/* Reads into a scratch grid, then merges it, remembering what each tile
 * replaced so a discard can put it back. */
static bool section_read(void *user, KlyZoneKey zone, const KlyKdlNode *node, KlyStrBuf *err) {
    EdBuild *b = user;
    kly_vec_clear(&b->read_undo);
    b->read_zone = 0;
    const KlyKdlNode *t = kly_kdl_child(node, "tiles");
    if (!t) return true;
    KlyTilesetError e = { 0 };
    KlyTileGrid *tmp = kly_tile_grid_create();
    if (!kly_tile_section_read_kdl(tmp, &b->ts, t, &e)) {
        if (err) kly_sb_appendf(err, "tiles: %s", e.msg);
        kly_tile_grid_destroy(tmp);
        return false;
    }
    KlyCellBox box;
    if (kly_tile_grid_bounds(tmp, &box)) kly_tile_grid_visit(tmp, box, merge_read_tile, b);
    kly_tile_grid_destroy(tmp);
    b->read_zone = zone;
    return true;
}

static void section_discard(void *user, KlyZoneKey zone) {
    EdBuild *b = user;
    if (zone != b->read_zone) return;
    for (uint32_t i = b->read_undo.len; i-- > 0;) {
        const KlyTileChange *c = &b->read_undo.data[i];
        kly_tile_grid_set(b->grid, c->cell.x, c->cell.y, c->cell.z, c->layer, c->before);
    }
    kly_vec_clear(&b->read_undo);
    b->read_zone = 0;
}

/* ---- lifetime ---- */

static bool list_ktiles(const char *dir, KlyPathList *out);

EdBuild *ed_build_create(KlyEditor *ed) {
    EdBuild *b = KLY_NEW(EdBuild);
    b->ed = ed;
    b->tool = TOOL_NONE;
    b->room_height = 3;
    b->seed = 0x6b6c79746f;
    /* The project's first tileset, else the built-in interior kit. */
    bool loaded = false;
    KlyStrBuf p = { 0 };
    kly_sb_appendf(&p, "%s/tilesets", ed->root);
    KlyPathList list = { 0 };
    if (list_ktiles(kly_sb_cstr(&p), &list)) {
        KlyStrBuf f = { 0 };
        kly_sb_appendf(&f, "%s/%s", kly_sb_cstr(&p), list.data[0]);
        KlyTilesetError err;
        loaded = kly_tileset_load(&b->ts, kly_sb_cstr(&f), &err);
        if (!loaded) {
            kly_log_warn("editor: tileset %s: %s", kly_sb_cstr(&f), err.msg);
            kly_tileset_free(&b->ts);
        }
        kly_sb_free(&f);
    }
    kly_fs_list_free(&list);
    kly_sb_free(&p);
    if (!loaded) kly_tileset_load_example(&b->ts);
    b->grid = kly_tile_grid_create();
    b->build = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &b->ts, .grid = b->grid, .seed = b->seed });
    b->tile = 0;
    b->section_glue = ed_register_zone_section(ed, "tiles", section_write, section_read, section_discard, b);
    return b;
}

void ed_build_destroy(EdBuild *b) {
    if (!b) return;
    kly_tile_build_destroy(b->build);
    kly_tile_grid_destroy(b->grid);
    kly_tileset_free(&b->ts);
    kly_free(b->section_glue);
    kly_vec_free(&b->dirty_boxes);
    kly_vec_free(&b->read_undo);
    kly_free(b);
}

bool ed_build_tool_active(const KlyEditor *ed) { return ed->build && ed->build->tool != TOOL_NONE; }

/* ---- undo ---- */

typedef struct BuildCmd {
    EdBuild *b;
    KlyTileChanges ch;
} BuildCmd;
static void cmd_undo(void *d) { BuildCmd *c = d; kly_tile_changes_undo(c->b->build, &c->ch); }
static void cmd_redo(void *d) { BuildCmd *c = d; kly_tile_changes_redo(c->b->build, &c->ch); }
static void cmd_free(void *d) {
    BuildCmd *c = d;
    kly_tile_changes_free(&c->ch);
    kly_free(c);
}

/* ---- tools ---- */

static bool in_active(EdBuild *b, KlyIVec3 c) {
    KlyZoneKey z = owner_of(b, c.x, c.y, c.z);
    KlyEditor *ed = b->ed;
    if (ed->zones.implicit) return z == 0 && kly_cell_box_contains(zone_cells(b, ed->zones.active), c.x, c.y, c.z);
    return z == ed->zones.active;
}

static KlyTileCell selected_variant(EdBuild *b) {
    if (b->tile < 0 || (uint32_t)b->tile >= b->ts.tiles.len) return KLY_TILE_CELL_NONE;
    return kly_tile_cell((uint16_t)b->tile, kly_xform(b->rotation, b->mirror));
}

static void mark_touched(EdBuild *b, const KlyTileChanges *ch) {
    KlyEditor *ed = b->ed;
    ed_zones_mark_dirty(ed, ed->zones.active);
    kly_vec_foreach(KlyTileChange, t, &ch->tiles) {
        KlyZoneKey z = owner_of(b, t->cell.x, t->cell.y, t->cell.z);
        if (z && z != ed->zones.active) ed_zones_mark_dirty(ed, z);
    }
}

bool kly_editor_build_apply(KlyEditor *ed, KlyEditorBuildTool tool, KlyIVec3 a, KlyIVec3 c) {
    EdBuild *b = ed->build;
    if (!b || !ed->project) return false;
    if (!in_active(b, a) || ((tool == KLY_BUILD_ROOM || tool == KLY_BUILD_LINE || tool == KLY_BUILD_REROLL) && !in_active(b, c))) {
        ed_toast(ed, "Tiles are edited in the active zone only");
        return false;
    }
    if (ed->zones.implicit && tool != KLY_BUILD_EYEDROP) ed_zones_materialize_active(ed);
    KlyTileChanges ch = { 0 };
    bool ok = true;
    KlyCellBox box = kly_cell_box(KLY_MIN(a.x, c.x), KLY_MIN(a.y, c.y), KLY_MIN(a.z, c.z), KLY_MAX(a.x, c.x) + 1,
                                  KLY_MAX(a.y, c.y) + 1, KLY_MAX(a.z, c.z) + 1);
    switch (tool) {
    case KLY_BUILD_PAINT: kly_tile_paint(b->build, box, 1, &ch); break;
    case KLY_BUILD_ERASE: kly_tile_paint(b->build, box, 0, &ch); break;
    case KLY_BUILD_ROOM: {
        KlyCellBox r = box;
        r.max[1] = KLY_MAX(r.max[1], r.min[1] + b->room_height);
        ok = kly_tile_room_add(b->build, r, &ch) != 0;
        break;
    }
    case KLY_BUILD_LINE: {
        int32_t pts[2][2] = { { a.x, a.z }, { c.x, c.z } };
        ok = kly_tile_line(b->build, (const int32_t(*)[2])pts, 2, a.y, &ch);
        break;
    }
    case KLY_BUILD_PLACE: ok = kly_tile_place(b->build, a.x, a.y, a.z, b->layer, selected_variant(b), &ch); break;
    case KLY_BUILD_REMOVE: ok = kly_tile_remove(b->build, a.x, a.y, a.z, b->layer, &ch); break;
    case KLY_BUILD_EYEDROP: {
        KlyTileCell v;
        KlyTileState st;
        ok = kly_tile_eyedrop(b->build, a.x, a.y, a.z, b->layer, &v, &st);
        if (ok) {
            b->tile = v.tile;
            b->rotation = v.xform & KLY_XFORM_ROT_MASK;
            b->mirror = (v.xform & KLY_XFORM_MIRROR) != 0;
            ed_toast(ed, "Picked %s (%s)", b->ts.tiles.data[v.tile].name, kly_tile_state_name(st));
        }
        return ok;
    }
    case KLY_BUILD_PIN: ok = kly_tile_pin(b->build, a.x, a.y, a.z, b->layer, NULL, &ch); break;
    case KLY_BUILD_REROLL: kly_tile_reroll(b->build, box, ++b->seed, &ch); break;
    default: return false;
    }
    /* Auto mode: re-solve what the edit invalidated (manual never solves). */
    uint64_t t0 = kly_time_ns(); // determinism: solve timing shown in the status (presentation only)
    uint32_t before = ch.tiles.len;
    if (kly_tile_build_mode(b->build) == KLY_TILE_MODE_AUTO) kly_tile_build_solve(b->build, &ch);
    b->solve_ms = (double)(kly_time_ns() - t0) / 1e6; // determinism: presentation timing
    b->resolved = ch.tiles.len - before;
    if (kly_tile_changes_empty(&ch)) {
        kly_tile_changes_free(&ch);
        return ok;
    }
    mark_touched(b, &ch);
    BuildCmd *cmd = KLY_NEW(BuildCmd);
    cmd->b = b;
    cmd->ch = ch;
    char label[64];
    snprintf(label, sizeof label, "Build: %s", kly_editor_build_tool_name(tool));
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = label, .redo = cmd_redo, .undo = cmd_undo, .free = cmd_free, .data = cmd });
    return ok;
}

bool kly_editor_build_select_tile(KlyEditor *ed, const char *tile, uint32_t layer, uint32_t rotation, bool mirror) {
    EdBuild *b = ed->build;
    if (!b) return false;
    int32_t t = kly_tileset_find_tile(&b->ts, tile);
    if (t < 0) return false;
    b->tile = t;
    b->layer = layer < KLY_TILE_LAYER_COUNT ? layer : b->ts.tiles.data[t].layer;
    b->rotation = rotation & 3;
    b->mirror = mirror;
    return true;
}

void kly_editor_build_set_manual(KlyEditor *ed, bool manual) {
    if (ed->build) kly_tile_build_set_mode(ed->build->build, manual ? KLY_TILE_MODE_MANUAL : KLY_TILE_MODE_AUTO);
}

typedef struct Counts {
    uint32_t a, p, m;
} Counts;
static void count_states(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    (void)x, (void)y, (void)z, (void)layer;
    Counts *k = user;
    switch (kly_tile_cell_state(c)) {
    case KLY_TILE_STATE_PINNED: k->p++; break;
    case KLY_TILE_STATE_MANUAL: k->m++; break;
    default: k->a++; break;
    }
}

KlyEditorBuildStatus kly_editor_build_status(const KlyEditor *ed) {
    KlyEditorBuildStatus s = { 0 };
    EdBuild *b = ed->build;
    if (!b) return s;
    s.tiles = kly_tile_grid_count(b->grid);
    KlyCellBox all;
    if (kly_tile_grid_bounds(b->grid, &all)) {
        Counts k = { 0 };
        kly_tile_grid_visit(b->grid, all, count_states, &k);
        s.auto_tiles = k.a;
        s.pinned_tiles = k.p;
        s.manual_tiles = k.m;
    }
    s.dirty_cells = kly_tile_build_dirty(b->build)->cells.count;
    s.resolved_cells = b->resolved;
    uint32_t nc = 0, nf = 0;
    const KlyTileConflict *cs = kly_tile_build_conflicts(b->build, &nc);
    kly_tile_build_failures(b->build, &nf);
    s.conflicts = nc;
    for (uint32_t i = 0; i < nc; i++) s.override_conflicts += cs[i].cause == KLY_CAUSE_OVERRIDE;
    s.failures = nf;
    s.solve_ms = b->solve_ms;
    s.seed = kly_tile_build_stats(b->build).seed ? kly_tile_build_stats(b->build).seed : b->seed;
    s.manual_mode = kly_tile_build_mode(b->build) == KLY_TILE_MODE_MANUAL;
    snprintf(s.tileset, sizeof s.tileset, "%s", b->ts.name ? b->ts.name : "");
    return s;
}

/* ---- scene and overlay ---- */

typedef struct SceneCtx {
    EdBuild *b;
    EdScene *s;
    KlyVec3 origin; /* active origin (metres, global) */
} SceneCtx;

/* A solved tile: its kit mesh (placed like the runtime places it: on the
 * cell's floor, centred in X and Z, rotated and mirrored by the cell's
 * transform), with the old coloured box as the proxy when the mesh isn't
 * cooked. */
static void add_tile_box(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    SceneCtx *sc = user;
    KlyVec3 u = unit3(sc->b);
    KlyVec3 p = kly_v3(((float)x + 0.5f) * u.x - sc->origin.x, ((float)y + 0.5f) * u.y - sc->origin.y,
                       ((float)z + 0.5f) * u.z - sc->origin.z);
    const KlyTileDef *d = &sc->b->ts.tiles.data[c.tile];
    if (!d->mesh) return; /* air / outside markers: nothing to show */
    float shrink = layer == 0 ? 0.94f : 0.55f;
    KlyVec3 s = kly_v3_scale(u, shrink);
    if (d->tags & kly_tileset_tag_bit(&sc->b->ts, "floor")) s.y = u.y * 0.1f, p.y -= u.y * 0.45f;
    if (d->tags & kly_tileset_tag_bit(&sc->b->ts, "ceiling")) s.y = u.y * 0.1f, p.y += u.y * 0.45f;
    uint32_t col = 0x9aa4b4ff ^ ((uint32_t)kly_hash_u64(c.tile * 0x9e37ull) & 0x3f3f3f00);
    switch (kly_tile_cell_state(c)) {
    case KLY_TILE_STATE_PINNED: col = 0x6fa8dcff; break;
    case KLY_TILE_STATE_MANUAL: col = 0xc678ddff; break;
    default: break;
    }
    KlyQuat rot = kly_quat_axis_angle(kly_v3(0, 1, 0), (float)(c.xform & KLY_XFORM_ROT_MASK) * KLY_PI * 0.5f);
    KlyMat4 m = kly_mat4_trs(p, rot, s);
    KlyVec3 floor = kly_v3(((float)x + 0.5f) * u.x - sc->origin.x, (float)y * u.y - sc->origin.y,
                           ((float)z + 0.5f) * u.z - sc->origin.z);
    KlyVec3 mirror = kly_v3((c.xform & KLY_XFORM_MIRROR) ? -1.0f : 1.0f, 1, 1);
    kly_vec_push(&sc->s->meshes, ((EdSceneMesh){ .path = d->mesh, .transform = kly_mat4_trs(floor, rot, mirror), .proxy = m,
                                                .proxy_color = col, .zone = sc->s->zones.len,
                                                .material = d->material ? kly_asset(d->material) : 0 }));
}

void ed_build_scene(KlyEditor *ed, EdScene *scene) {
    EdBuild *b = ed->build;
    if (!b || !kly_tile_grid_count(b->grid)) return;
    KlyDVec3 o = ed_active_origin(ed);
    SceneCtx sc = { b, scene, kly_v3((float)o.x, (float)o.y, (float)o.z) };
    KlyCellBox box = kly_cell_box_expand(zone_cells(b, ed->zones.active), 8);
    EdSceneZone z = { .key = ed->zones.active ^ 0x7113ed17ull, .tier = KLY_EDITOR_TIER_ACTIVE, .first_box = scene->boxes.len,
                      .first_mesh = scene->meshes.len };
    kly_tile_grid_visit(b->grid, box, add_tile_box, &sc);
    z.box_count = scene->boxes.len - z.first_box;
    z.mesh_count = scene->meshes.len - z.first_mesh;
    if (z.box_count || z.mesh_count) kly_vec_push(&scene->zones, z);
}

static KlyVec3 cell_local(EdBuild *b, KlyIVec3 c) {
    KlyDVec3 o = ed_active_origin(b->ed);
    KlyVec3 u = unit3(b);
    return kly_v3((float)((double)c.x * u.x - o.x), (float)((double)c.y * u.y - o.y), (float)((double)c.z * u.z - o.z));
}

static void cell_outline(EdBuild *b, ImDrawList *dl, KlyIVec3 c, ImU32 col, float thick) {
    KlyVec3 u = unit3(b), p = cell_local(b, c);
    KlyVec3 q[4] = { p, kly_v3(p.x + u.x, p.y, p.z), kly_v3(p.x + u.x, p.y, p.z + u.z), kly_v3(p.x, p.y, p.z + u.z) };
    ImVec2 s[4];
    for (int i = 0; i < 4; i++) {
        float x, y;
        if (!ed_viewport_project(b->ed, q[i], &x, &y)) return;
        s[i] = ed_v2(x, y);
    }
    for (int i = 0; i < 4; i++) ImDrawList_AddLine(dl, s[i], s[(i + 1) % 4], col, thick);
}

typedef struct OvCtx {
    EdBuild *b;
    ImDrawList *dl;
    ImU32 pinned, manual;
} OvCtx;
static void ov_tile(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    OvCtx *o = user;
    (void)layer;
    KlyTileState st = kly_tile_cell_state(c);
    if (st == KLY_TILE_STATE_PINNED) cell_outline(o->b, o->dl, kly_iv3(x, y, z), o->pinned, 2.0f);
    else if (st == KLY_TILE_STATE_MANUAL) cell_outline(o->b, o->dl, kly_iv3(x, y, z), o->manual, 2.0f);
}

void ed_build_overlay(KlyEditor *ed, void *draw_list) {
    EdBuild *b = ed->build;
    if (!b) return;
    ImDrawList *dl = draw_list;
    const EdTheme *t = ed->light ? &ed->theme_light : &ed->theme_dark;
    bool panel_open = kly_editor_panel_open(ed, "Build");
    if (!panel_open && b->tool == TOOL_NONE) return;
    /* Tile states (pinned / manual) on the active zone's grid. */
    OvCtx oc = { b, dl, ed_rgba(0x6fa8dcff), ed_rgba(t->colors[ED_COL_EDGE_OVERRIDE]) };
    kly_tile_grid_visit(b->grid, zone_cells(b, ed->zones.active), ov_tile, &oc);
    /* Dirty regions queued for the next solve. */
    kly_vec_clear(&b->dirty_boxes);
    kly_tile_dirty_regions(kly_tile_build_dirty(b->build), 0, (void *)&b->dirty_boxes);
    kly_vec_foreach(KlyCellBox, r, &b->dirty_boxes)
        for (int x = r->min[0]; x < r->max[0] && x < r->min[0] + 64; x++)
            for (int z = r->min[2]; z < r->max[2] && z < r->min[2] + 64; z++)
                cell_outline(b, dl, kly_iv3(x, r->min[1], z), ed_alpha(ed_rgba(t->colors[ED_COL_WARNING]), 0.7f), 1.0f);
    /* Conflicts and failures. */
    uint32_t nc = 0, nf = 0;
    const KlyTileConflict *cs = kly_tile_build_conflicts(b->build, &nc);
    for (uint32_t i = 0; i < nc; i++)
        cell_outline(b, dl, cs[i].cell, ed_rgba(cs[i].cause == KLY_CAUSE_OVERRIDE ? t->colors[ED_COL_EDGE_OVERRIDE] : t->colors[ED_COL_ERROR]), 3.0f);
    const KlyWfcFailure *fs = kly_tile_build_failures(b->build, &nf);
    for (uint32_t i = 0; i < nf; i++) cell_outline(b, dl, fs[i].cell, ed_rgba(t->colors[ED_COL_ERROR]), 3.0f);
    /* Hovered cell and drag preview. */
    if (b->hover_valid && b->tool != TOOL_NONE) {
        ImU32 acc = ed_rgba(t->colors[ED_COL_ACCENT]);
        if (b->dragging) {
            for (int x = KLY_MIN(b->drag_start.x, b->hover.x); x <= KLY_MAX(b->drag_start.x, b->hover.x); x++)
                for (int z = KLY_MIN(b->drag_start.z, b->hover.z); z <= KLY_MAX(b->drag_start.z, b->hover.z); z++)
                    cell_outline(b, dl, kly_iv3(x, b->level, z), acc, 1.5f);
        } else {
            cell_outline(b, dl, b->hover, acc, 2.0f);
        }
    }
}

bool ed_build_viewport_input(KlyEditor *ed, KlyVec3 origin, KlyVec3 dir, bool pressed, bool down, bool released) {
    EdBuild *b = ed->build;
    if (!b || b->tool == TOOL_NONE) return false;
    KlyVec3 u = unit3(b);
    KlyDVec3 o = ed_active_origin(ed);
    float plane_y = (float)((double)b->level * u.y - o.y);
    b->hover_valid = false;
    if (fabsf(dir.y) < 1e-6f) return false;
    float t = (plane_y - origin.y) / dir.y;
    if (t < 0) return false;
    KlyVec3 hit = kly_v3_add(origin, kly_v3_scale(dir, t));
    b->hover = kly_iv3((int32_t)floor((hit.x + o.x) / u.x), b->level, (int32_t)floor((hit.z + o.z) / u.z));
    b->hover_valid = true;
    bool box_tool = b->tool == KLY_BUILD_ROOM || b->tool == KLY_BUILD_LINE || b->tool == KLY_BUILD_REROLL ||
                    b->tool == KLY_BUILD_PAINT || b->tool == KLY_BUILD_ERASE;
    if (pressed) {
        b->drag_start = b->hover;
        b->dragging = box_tool;
        if (!box_tool) kly_editor_build_apply(ed, (KlyEditorBuildTool)b->tool, b->hover, b->hover);
    }
    if (released && b->dragging) {
        b->dragging = false;
        kly_editor_build_apply(ed, (KlyEditorBuildTool)b->tool, b->drag_start, b->hover);
    }
    (void)down;
    return true;
}

/* ---- panel ---- */

void ed_build_panel(KlyEditor *ed, void *user) {
    (void)user;
    EdBuild *b = ed->build;
    if (!b) return;
    /* Tileset picker (one active at a time). */
    kui_text_dim(KUI_ICON_LAYERS " Tileset");
    igSameLine(0, -1);
    igSetNextItemWidth(160);
    if (igBeginCombo("##tileset", b->ts.name ? b->ts.name : "(none)", 0)) {
        igSelectable_Bool(b->ts.name ? b->ts.name : "(none)", true, 0, ed_v2(0, 0));
        igEndCombo();
    }
    ed_kui_anchor("build.tileset");
    igSameLine(0, 16);
    bool manual = kly_tile_build_mode(b->build) == KLY_TILE_MODE_MANUAL;
    if (kui_radio("Auto", !manual)) kly_editor_build_set_manual(ed, false);
    igSameLine(0, -1);
    if (kui_radio("Manual", manual)) kly_editor_build_set_manual(ed, true);
    kui_tooltip("Manual mode never runs the solver");
    /* Tools. */
    static const char *icons[KLY_BUILD_TOOL_COUNT] = { KUI_ICON_BRUSH, KUI_ICON_ERASER, KUI_ICON_ROOM, KUI_ICON_LINE,
                                                       KUI_ICON_PLUS, KUI_ICON_TRASH, KUI_ICON_EYEDROPPER, KUI_ICON_PIN,
                                                       KUI_ICON_DICE };
    if (kui_icon_button(KUI_ICON_HAND, "Select (no tool)", b->tool == TOOL_NONE)) b->tool = TOOL_NONE;
    for (int i = 0; i < KLY_BUILD_TOOL_COUNT; i++) {
        igSameLine(0, 3);
        if (kui_icon_button(icons[i], kly_editor_build_tool_name((KlyEditorBuildTool)i), b->tool == i)) b->tool = i;
    }
    igSameLine(0, 16);
    igSetNextItemWidth(90);
    igDragInt("Level", &b->level, 0.1f, -64, 64, "y %d", 0);
    igSameLine(0, 8);
    igSetNextItemWidth(70);
    igDragInt("Room height", &b->room_height, 0.1f, 1, 8, "%d", 0);
    /* Tile palette for placement. */
    igBeginChild_Str("##palette", ed_v2(igGetContentRegionAvail().x * 0.45f, 0), ImGuiChildFlags_Borders, 0);
    static const char *layers[] = { "Structure", "Opening", "Trim", "Decor" };
    for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; l++) {
        bool any = false;
        kly_vec_foreach(KlyTileDef, d, &b->ts.tiles) any |= d->layer == l;
        if (!any) continue;
        kui_text_dim("%s", layers[l]);
        for (uint32_t i = 0; i < b->ts.tiles.len; i++) {
            KlyTileDef *d = &b->ts.tiles.data[i];
            if (d->layer != l) continue;
            char lab[96];
            snprintf(lab, sizeof lab, "%s##tile%u", d->name, i);
            if (kui_selectable(lab, b->tile == (int32_t)i)) {
                b->tile = (int32_t)i;
                b->layer = l;
                if (b->tool == TOOL_NONE || b->tool == KLY_BUILD_REMOVE) b->tool = KLY_BUILD_PLACE;
            }
        }
    }
    igEndChild();
    igSameLine(0, -1);
    /* Solve status. */
    igBeginChild_Str("##status", ed_v2(0, 0), 0, 0);
    KlyEditorBuildStatus s = kly_editor_build_status(ed);
    if (kui_props_begin("solve")) {
        int64_t rot = b->rotation;
        static const char *rn[] = { "0", "90", "180", "270" };
        static const int64_t rv[] = { 0, 1, 2, 3 };
        if (kui_prop_enum("Rotation", &rot, rn, rv, 4)) b->rotation = (uint32_t)rot;
        kui_prop_bool("Mirror", &b->mirror);
        kui_prop_readonly("Tiles", "%llu (%u auto, %u pinned, %u manual)", (unsigned long long)s.tiles, s.auto_tiles,
                          s.pinned_tiles, s.manual_tiles);
        kui_prop_readonly("Dirty cells", "%u", s.dirty_cells);
        kui_prop_readonly("Last re-solve", "%u cells in %.2f ms", s.resolved_cells, s.solve_ms);
        kui_prop_readonly("Seed", "0x%llx", (unsigned long long)s.seed);
        kui_prop_readonly("Conflicts", "%u (%u from overrides)", s.conflicts, s.override_conflicts);
        kui_prop_readonly("Failed cells", "%u", s.failures);
        kui_props_end();
    }
    if (s.manual_mode && s.dirty_cells && kui_button("Solve queued changes")) {
        kly_editor_build_set_manual(ed, false);
        KlyTileChanges ch = { 0 };
        kly_tile_build_solve(b->build, &ch);
        kly_tile_changes_free(&ch);
        kly_editor_build_set_manual(ed, true);
    }
    igEndChild();
}

/* kly_fs_list filtered to .ktiles (sorted). */
static bool list_ktiles(const char *dir, KlyPathList *out) {
    KlyPathList all = { 0 };
    if (!kly_fs_is_dir(dir) || !kly_fs_list(dir, &all)) return false;
    kly_vec_foreach(char *, n, &all) {
        if (kly_str_eq_c(kly_path_extension(kly_str(*n)), "ktiles")) kly_vec_push(out, kly_strdup(*n));
    }
    kly_fs_list_free(&all);
    return out->len > 0;
}
