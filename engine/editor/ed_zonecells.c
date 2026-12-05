/* Klytotech editor — zone cells: adding and taking out cells, merging two
 * zones and splitting cells off into a new zone.
 *
 * Each is one undo step. The world's records come back from a snapshot
 * (kly_world_zones_snapshot); what lives in zone-local coordinates moves
 * with the cells: entities change zone (and their position by the
 * difference of the two zones' origins), and so does the terrain's
 * foliage. Tiles are in world tile coordinates and belong to whichever
 * zone owns their cell, so they follow by themselves. Zones being changed
 * are loaded first and saved with the next save; the file of a zone that
 * went away (merged into another, or a split undone) is deleted then.
 *
 * Zone Map: with Edit cells on, a click on a free cell next to the active
 * zone adds it, a click on one of its cells takes it out, and Shift+click
 * on a neighbouring zone merges it into the active zone. With Split on,
 * clicks mark the active zone's cells; Zone Settings splits them off. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "ed_terrain.h"
#include "kly/ecs.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/terrain.h"
#include "kly/world.h"

#include <math.h>
#include <stdio.h>

typedef enum CellOp { OP_ADD, OP_REMOVE, OP_MERGE, OP_SPLIT } CellOp;

/* An entity the operation moved to another zone. */
typedef struct Moved {
    uint64_t guid;
    KlyVec3 before, after;
    bool has_pos;
} Moved;

typedef struct CellCmd {
    KlyEditor *ed;
    char world[KLY_WORLD_KEY_MAX + 1];
    CellOp op;
    KlyZoneKey a;              /* the zone; the survivor of a merge */
    KlyZoneKey b;              /* the absorbed zone; the zone a split made */
    KlyVec(KlyIVec3) cells;    /* added, removed or split off */
    KlyZoneSnapshot *before;
    KlyVec(Moved) moved;
    EdZoneFoliageVec foliage;  /* the zones' foliage before */
} CellCmd;

static KlyTerrain *terrain_of(KlyEditor *ed, KlyWorld *w) { return ed->terrain ? ed_terrain_for(ed->terrain, w) : NULL; }

static void gone_add(KlyEditor *ed, KlyWorld *w, KlyIVec3 anchor) {
    kly_vec_foreach(EdGoneZone, g, &ed->zones.gone) if (!strcmp(g->world, kly_world_key(w)) && kly_iv3_eq(g->anchor, anchor)) return;
    EdGoneZone g = { .anchor = anchor };
    snprintf(g.world, sizeof g.world, "%s", kly_world_key(w));
    kly_vec_push(&ed->zones.gone, g);
}

/* Residents: a zone that went away is forgotten (its entities moved on); a
 * zone that appeared holds entities already: loaded, unsaved. */
static void resident_forget(KlyEditor *ed, KlyZoneKey key) {
    for (uint32_t i = 0; i < ed->zones.resident.len; i++)
        if (ed->zones.resident.data[i].key == key) {
            kly_vec_remove_at(&ed->zones.resident, i);
            return;
        }
}

static void resident_adopt(KlyEditor *ed, KlyWorld *w, KlyZoneKey key) {
    EdResident *r = ed_zones_find(ed, key);
    if (!r) {
        kly_vec_push(&ed->zones.resident, (EdResident){ .key = key, .anchor = kly_world_zone_anchor(w, key), .tier = KLY_EDITOR_TIER_NONE });
        r = &kly_vec_last(&ed->zones.resident);
    }
    r->loaded = true;
    r->dirty = true;
    r->revision++;
    r->hlod_stale = true;
}

static void touched(KlyEditor *ed, KlyZoneKey key) {
    ed_zones_mark_dirty(ed, key);
    EdResident *r = ed_zones_find(ed, key);
    if (r) r->hlod_stale = true;
}

/* The entity whose transform places e in the world (e itself, or its top
 * ancestor). */
static KlyEntity root_of(KlyEcs *ecs, KlyEntity e) {
    for (uint32_t guard = 0; guard < 64; guard++) {
        KlyEntity p = kly_target(ecs, e, KLY_ID(ChildOf), 0);
        if (!p) break;
        e = p;
    }
    return e;
}

typedef KlyVec(KlyEntity) EntVec;

static void members_of(KlyEcs *ecs, KlyEntity zone_e, EntVec *out) {
    if (!zone_e) return;
    KlyQueryDesc qd = { 0 };
    qd.terms[0] = (KlyTerm){ kly_pair(KLY_ID(InZone), zone_e), KLY_ACCESS_NONE, KLY_OPER_AND };
    KlyQuery *q = kly_query_new(ecs, &qd);
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; ++i) kly_vec_push(out, it.entities[i]);
    kly_query_free(ecs, q);
}

/* The world cell a zone-local point of the zone anchored at `anchor` is in. */
static KlyIVec3 cell_of(KlyWorld *w, KlyIVec3 anchor, KlyVec3 local) {
    KlyDVec3 o = kly_world_cell_origin(w, anchor);
    KlyIVec3 cs = kly_world_cell_size(w);
    return kly_iv3((int32_t)floor((o.x + (double)local.x) / cs.x), (int32_t)floor((o.y + (double)local.y) / cs.y),
                   (int32_t)floor((o.z + (double)local.z) / cs.z));
}

static bool cell_listed(const KlyIVec3 *cells, uint32_t n, KlyIVec3 c) {
    for (uint32_t i = 0; i < n; i++)
        if (kly_iv3_eq(cells[i], c)) return true;
    return false;
}

/* Entities of `zone` standing in one of the cells (their top ancestor
 * does). */
static uint32_t entities_in_cells(KlyEditor *ed, KlyWorld *w, KlyZoneKey zone, const KlyIVec3 *cells, uint32_t n, EntVec *out) {
    KlyEcs *ecs = ed->ecs;
    EntVec all = { 0 };
    members_of(ecs, kly_world_zone_entity(w, zone), &all);
    KlyIVec3 anchor = kly_world_zone_anchor(w, zone);
    uint32_t count = 0;
    kly_vec_foreach(KlyEntity, e, &all) {
        const KlyTransform *t = kly_get(ecs, root_of(ecs, *e), KlyTransform);
        if (!t || !cell_listed(cells, n, cell_of(w, anchor, t->pos))) continue;
        count++;
        if (out) kly_vec_push(out, *e);
    }
    kly_vec_free(&all);
    return count;
}

/* Moves entities into zone `to`, shifting the ones without a parent by
 * offset, and records them. */
static void move_entities(CellCmd *c, KlyWorld *w, const EntVec *ents, KlyZoneKey to, KlyDVec3 offset) {
    KlyEcs *ecs = c->ed->ecs;
    KlyEntity to_e = kly_world_zone_entity(w, to);
    kly_vec_foreach(const KlyEntity, e, ents) {
        Moved m = { .guid = kly_entity_guid(ecs, *e) };
        KlyTransform *t = kly_get_mut(ecs, *e, KlyTransform);
        if (t && !kly_target(ecs, *e, KLY_ID(ChildOf), 0)) {
            m.has_pos = true;
            m.before = t->pos;
            t->pos = kly_v3((float)((double)t->pos.x + offset.x), (float)((double)t->pos.y + offset.y),
                            (float)((double)t->pos.z + offset.z));
            m.after = t->pos;
        }
        kly_add_id(ecs, *e, kly_pair(KLY_ID(InZone), to_e));
        kly_vec_push(&c->moved, m);
    }
}

/* Puts the moved entities back into zone `to`, where they were. */
static void move_back(CellCmd *c, KlyWorld *w, KlyZoneKey to) {
    KlyEcs *ecs = c->ed->ecs;
    KlyEntity to_e = kly_world_zone_entity(w, to);
    for (uint32_t i = c->moved.len; i-- > 0;) {
        const Moved *m = &c->moved.data[i];
        KlyEntity e = kly_entity_by_guid(ecs, m->guid);
        if (!e) continue;
        if (m->has_pos) {
            KlyTransform *t = kly_get_mut(ecs, e, KlyTransform);
            if (t) t->pos = m->before;
        }
        kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), to_e));
    }
}

static void foliage_restore(CellCmd *c, KlyWorld *w) {
    KlyTerrain *t = terrain_of(c->ed, w);
    if (!t) return;
    kly_vec_foreach(EdZoneFoliage, z, &c->foliage) kly_terrain_set_foliage(t, z->zone, z->inst.data, z->inst.len);
}

static void foliage_take(CellCmd *c, KlyWorld *w, KlyZoneKey a, KlyZoneKey b) {
    ed_zone_foliage_free(&c->foliage);
    KlyTerrain *t = terrain_of(c->ed, w);
    if (!t) return;
    ed_zone_foliage_take(t, a, &c->foliage);
    if (b) ed_zone_foliage_take(t, b, &c->foliage);
}

static KlyVec3 shifted(KlyVec3 p, KlyDVec3 o) {
    return kly_v3((float)((double)p.x + o.x), (float)((double)p.y + o.y), (float)((double)p.z + o.z));
}

/* ---- the operations (the first run and redo) ---- */

static bool run_merge(CellCmd *c, KlyWorld *w) {
    KlyEditor *ed = c->ed;
    KlyIVec3 sa = kly_world_zone_anchor(w, c->a), ba = kly_world_zone_anchor(w, c->b);
    KlyDVec3 off = kly_world_rebase_offset(w, ba, sa);
    foliage_take(c, w, c->a, c->b);
    kly_vec_clear(&c->moved);
    EntVec ents = { 0 };
    members_of(ed->ecs, kly_world_zone_entity(w, c->b), &ents);
    move_entities(c, w, &ents, c->a, off);
    kly_vec_free(&ents);
    if (!kly_world_zone_merge(w, c->a, c->b)) {
        move_back(c, w, c->b);
        return false;
    }
    KlyTerrain *t = terrain_of(ed, w);
    if (t) {
        KlyFoliageVec all = { 0 };
        kly_vec_foreach(EdZoneFoliage, z, &c->foliage) {
            kly_vec_foreach(KlyFoliageInstance, fi, &z->inst) {
                KlyFoliageInstance q = *fi;
                if (z->zone == c->b) q.pos = shifted(q.pos, off);
                kly_vec_push(&all, q);
            }
        }
        kly_terrain_set_foliage(t, c->b, NULL, 0);
        kly_terrain_set_foliage(t, c->a, all.data, all.len);
        kly_vec_free(&all);
    }
    resident_forget(ed, c->b);
    gone_add(ed, w, ba);
    if (ed->zones.world == w && ed->zones.active == c->b) {
        ed->zones.active = c->a;
        ed->zones.anchor = sa;
    }
    touched(ed, c->a);
    return true;
}

static bool run_split(CellCmd *c, KlyWorld *w) {
    KlyEditor *ed = c->ed;
    KlyIVec3 sa = kly_world_zone_anchor(w, c->a);
    EntVec ents = { 0 };
    entities_in_cells(ed, w, c->a, c->cells.data, c->cells.len, &ents);
    foliage_take(c, w, c->a, 0);
    KlyZoneKey nk = 0;
    if (!kly_world_zone_split(w, c->a, c->cells.data, c->cells.len, NULL, &nk)) {
        kly_vec_free(&ents);
        return false;
    }
    c->b = nk;
    KlyDVec3 off = kly_world_rebase_offset(w, sa, kly_world_zone_anchor(w, nk));
    kly_vec_clear(&c->moved);
    move_entities(c, w, &ents, nk, off);
    kly_vec_free(&ents);
    KlyTerrain *t = terrain_of(ed, w);
    if (t && c->foliage.len) {
        KlyFoliageVec keep = { 0 }, out = { 0 };
        kly_vec_foreach(KlyFoliageInstance, fi, &c->foliage.data[0].inst) {
            if (cell_listed(c->cells.data, c->cells.len, cell_of(w, sa, fi->pos))) {
                KlyFoliageInstance q = *fi;
                q.pos = shifted(q.pos, off);
                kly_vec_push(&out, q);
            } else {
                kly_vec_push(&keep, *fi);
            }
        }
        kly_terrain_set_foliage(t, c->a, keep.data, keep.len);
        kly_terrain_set_foliage(t, nk, out.data, out.len);
        kly_vec_free(&keep);
        kly_vec_free(&out);
    }
    resident_adopt(ed, w, nk);
    touched(ed, c->a);
    return true;
}

static bool run(CellCmd *c) {
    KlyWorld *w = c->ed->project ? kly_project_world(c->ed->project, c->world) : NULL;
    if (!w) return false;
    bool ok = false;
    switch (c->op) {
    case OP_ADD: ok = kly_world_zone_add_cells(w, c->a, c->cells.data, c->cells.len); break;
    case OP_REMOVE: ok = kly_world_zone_remove_cells(w, c->a, c->cells.data, c->cells.len); break;
    case OP_MERGE: ok = run_merge(c, w); break;
    case OP_SPLIT: ok = run_split(c, w); break;
    }
    if (ok && (c->op == OP_ADD || c->op == OP_REMOVE)) touched(c->ed, c->a);
    return ok;
}

static void cmd_redo(void *d) {
    CellCmd *c = d;
    if (!run(c)) kly_log_warn("editor: redoing a zone cell edit failed");
    ed_zones_refresh(c->ed);
}

static void cmd_undo(void *d) {
    CellCmd *c = d;
    KlyEditor *ed = c->ed;
    KlyWorld *w = ed->project ? kly_project_world(ed->project, c->world) : NULL;
    if (!w) return;
    switch (c->op) {
    case OP_ADD:
    case OP_REMOVE: kly_world_zones_restore(w, c->before, NULL, 0); break;
    case OP_MERGE:
        kly_world_zones_restore(w, c->before, NULL, 0); /* the absorbed zone is back, with a new zone entity */
        move_back(c, w, c->b);
        foliage_restore(c, w);
        resident_adopt(ed, w, c->b);
        break;
    case OP_SPLIT: {
        KlyIVec3 nb = kly_world_zone_anchor(w, c->b);
        move_back(c, w, c->a);
        foliage_restore(c, w);
        KlyTerrain *t = terrain_of(ed, w);
        if (t) kly_terrain_set_foliage(t, c->b, NULL, 0);
        resident_forget(ed, c->b);
        kly_world_zones_restore(w, c->before, &c->b, 1);
        gone_add(ed, w, nb);
        if (ed->zones.world == w && ed->zones.active == c->b) {
            ed->zones.active = c->a;
            ed->zones.anchor = kly_world_zone_anchor(w, c->a);
        }
        break;
    }
    }
    touched(ed, c->a);
    ed_zones_refresh(ed);
}

static void cmd_free(void *d) {
    CellCmd *c = d;
    kly_vec_free(&c->cells);
    kly_vec_free(&c->moved);
    ed_zone_foliage_free(&c->foliage);
    kly_zone_snapshot_free(c->before);
    kly_free(c);
}

static const char *op_label(CellOp op) {
    static const char *n[] = { "Add zone cell", "Remove zone cell", "Merge zones", "Split zone" };
    return n[op];
}

/* Runs a new command and pushes it, or drops it when it fails. */
static bool commit(KlyEditor *ed, CellCmd *c) {
    if (!run(c)) {
        cmd_free(c);
        return false;
    }
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = op_label(c->op), .redo = cmd_redo, .undo = cmd_undo,
                                                   .free = cmd_free, .data = c });
    ed_zones_refresh(ed);
    return true;
}

static CellCmd *cmd_new(KlyEditor *ed, KlyWorld *w, CellOp op, KlyZoneKey a, KlyZoneKey b) {
    CellCmd *c = KLY_NEW(CellCmd);
    c->ed = ed;
    snprintf(c->world, sizeof c->world, "%s", kly_world_key(w));
    c->op = op;
    c->a = a;
    c->b = b;
    KlyZoneKey keys[2] = { a, b };
    c->before = kly_world_zones_snapshot(w, keys, b ? 2 : 1);
    return c;
}

/* The zone of the active world, loaded (its entities are what moves). */
static KlyWorld *zone_ready(KlyEditor *ed, KlyZoneKey *zone) {
    KlyWorld *w = ed->zones.world;
    if (!ed->project || !w || !ed->undo) return NULL;
    KlyZoneKey k = kly_world_zone_resolve(w, *zone);
    if (!k) {
        ed_toast(ed, "That zone isn't in this world (create it first)");
        return NULL;
    }
    *zone = k;
    ed_zones_hold(ed, k);
    return w;
}

static bool next_to(KlyWorld *w, KlyZoneKey zone, KlyIVec3 cell) {
    static const int d[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    for (int f = 0; f < 6; f++)
        if (kly_world_zone_at_cell(w, kly_iv3(cell.x + d[f][0], cell.y + d[f][1], cell.z + d[f][2])) == zone) return true;
    return false;
}

bool kly_editor_zone_add_cell(KlyEditor *ed, KlyZoneKey zone, KlyIVec3 cell) {
    KlyWorld *w = zone_ready(ed, &zone);
    if (!w) return false;
    if (kly_world_zone_at_cell(w, cell)) {
        ed_toast(ed, "That cell already belongs to a zone");
        return false;
    }
    if (!next_to(w, zone, cell)) {
        ed_toast(ed, "A zone's cells must touch face to face: pick a cell next to the zone");
        return false;
    }
    CellCmd *c = cmd_new(ed, w, OP_ADD, zone, 0);
    kly_vec_push(&c->cells, cell);
    return commit(ed, c);
}

bool kly_editor_zone_remove_cell(KlyEditor *ed, KlyZoneKey zone, KlyIVec3 cell) {
    KlyWorld *w = zone_ready(ed, &zone);
    if (!w) return false;
    uint32_t n = 0;
    kly_world_zone_cells(w, zone, &n);
    if (kly_world_zone_at_cell(w, cell) != zone) {
        ed_toast(ed, "That cell isn't one of the zone's");
        return false;
    }
    if (n < 2) {
        ed_toast(ed, "A zone keeps at least one cell");
        return false;
    }
    uint32_t ents = entities_in_cells(ed, w, zone, &cell, 1, NULL), tiles = ed_build_tiles_in_cell(ed, w, cell);
    if (ents || tiles) {
        ed_toast(ed, "The cell holds %u entities and %u tiles: move or delete them first, or split the cell off", ents, tiles);
        return false;
    }
    CellCmd *c = cmd_new(ed, w, OP_REMOVE, zone, 0);
    kly_vec_push(&c->cells, cell);
    if (commit(ed, c)) return true;
    ed_toast(ed, "Taking that cell out would leave the zone in two pieces");
    return false;
}

static bool zones_touch(KlyWorld *w, KlyZoneKey a, KlyZoneKey b) {
    uint32_t n = 0;
    const KlyIVec3 *cells = kly_world_zone_cells(w, a, &n);
    for (uint32_t i = 0; i < n; i++)
        if (next_to(w, b, cells[i])) return true;
    return false;
}

bool kly_editor_zone_merge(KlyEditor *ed, KlyZoneKey survivor, KlyZoneKey absorbed) {
    KlyWorld *w = zone_ready(ed, &survivor);
    if (!w || !zone_ready(ed, &absorbed)) return false;
    if (survivor == absorbed) {
        ed_toast(ed, "Pick another zone to merge");
        return false;
    }
    if (!zones_touch(w, survivor, absorbed)) {
        ed_toast(ed, "Zones that merge must share a face");
        return false;
    }
    return commit(ed, cmd_new(ed, w, OP_MERGE, survivor, absorbed));
}

KlyZoneKey kly_editor_zone_split(KlyEditor *ed, KlyZoneKey zone, const KlyIVec3 *cells, uint32_t count) {
    KlyWorld *w = zone_ready(ed, &zone);
    if (!w || !count) return 0;
    uint32_t n = 0;
    kly_world_zone_cells(w, zone, &n);
    for (uint32_t i = 0; i < count; i++)
        if (kly_world_zone_at_cell(w, cells[i]) != zone) {
            ed_toast(ed, "Only the zone's own cells can be split off");
            return 0;
        }
    if (count >= n) {
        ed_toast(ed, "Leave the zone at least one cell");
        return 0;
    }
    KlyIVec3 anchor = kly_world_zone_anchor(w, zone);
    if (cell_listed(cells, count, anchor)) {
        ed_toast(ed, "The zone's ID names its cell %d %d %d: it stays; split the others off", anchor.x, anchor.y, anchor.z);
        return 0;
    }
    CellCmd *c = cmd_new(ed, w, OP_SPLIT, zone, 0);
    for (uint32_t i = 0; i < count; i++) kly_vec_push(&c->cells, cells[i]);
    if (!commit(ed, c)) {
        ed_toast(ed, "Those cells can't make a zone: both parts must stay in one piece");
        return 0;
    }
    return c->b;
}

/* ---- deleting the files of zones that went away ---- */

void ed_zonecells_flush(KlyEditor *ed) {
    if (!ed->project) return;
    kly_vec_foreach(EdGoneZone, g, &ed->zones.gone) {
        KlyWorld *w = kly_project_world(ed->project, g->world);
        if (!w || kly_world_zone_at_anchor(w, g->anchor)) continue;
        KlyStrBuf path = { 0 };
        kly_project_zone_path(w, g->anchor, ed->root, &path);
        if (kly_fs_exists(kly_sb_cstr(&path))) {
            if (kly_fs_remove(kly_sb_cstr(&path))) kly_log_info("editor: deleted %s (its zone is gone)", ed_files_rel(ed, kly_sb_cstr(&path)));
            ed_files_synced(ed, kly_sb_cstr(&path));
        }
        kly_sb_free(&path);
    }
    kly_vec_clear(&ed->zones.gone);
}

/* ---- Zone Map and Zone Settings ---- */

bool ed_zonecells_marked(const KlyEditor *ed, KlyIVec3 cell) {
    return ed->zones.cell_tool == ED_CELL_TOOL_SPLIT && cell_listed(ed->zones.marked.data, ed->zones.marked.len, cell);
}

void ed_zonecells_map_click(KlyEditor *ed, KlyIVec3 cell) {
    KlyWorld *w = ed->zones.world;
    if (!w || ed->zones.implicit) {
        ed_toast(ed, "Create the active zone first (Zone Settings)");
        return;
    }
    KlyZoneKey active = ed->zones.active, at = kly_world_zone_at_cell(w, cell);
    if (ed->zones.cell_tool == ED_CELL_TOOL_SPLIT) {
        if (at != active) return;
        for (uint32_t i = 0; i < ed->zones.marked.len; i++)
            if (kly_iv3_eq(ed->zones.marked.data[i], cell)) {
                kly_vec_remove_at(&ed->zones.marked, i);
                return;
            }
        kly_vec_push(&ed->zones.marked, cell);
        return;
    }
    if (!at) kly_editor_zone_add_cell(ed, active, cell);
    else if (at == active) kly_editor_zone_remove_cell(ed, active, cell);
    else if (igGetIO_Nil()->KeyShift) kly_editor_zone_merge(ed, active, at);
    else ed_toast(ed, "Shift+click merges that zone into the active one");
}

void ed_zonecells_toolbar(KlyEditor *ed) {
    EdZoneState *zs = &ed->zones;
    if (kui_icon_button(KUI_ICON_GRID, "Edit cells: click a free cell next to the active zone to add it, one of its cells to take "
                                       "it out; Shift+click a neighbouring zone to merge it in",
                        zs->cell_tool == ED_CELL_TOOL_EDIT))
        zs->cell_tool = zs->cell_tool == ED_CELL_TOOL_EDIT ? ED_CELL_TOOL_NONE : ED_CELL_TOOL_EDIT;
    ed_kui_anchor("zonemap.edit_cells");
    igSameLine(0, 4);
    if (kui_icon_button(KUI_ICON_SCISSORS, "Split: click the active zone's cells to mark them, then Split off in Zone Settings",
                        zs->cell_tool == ED_CELL_TOOL_SPLIT)) {
        zs->cell_tool = zs->cell_tool == ED_CELL_TOOL_SPLIT ? ED_CELL_TOOL_NONE : ED_CELL_TOOL_SPLIT;
        kly_vec_clear(&zs->marked);
    }
    ed_kui_anchor("zonemap.split");
}

void ed_zonecells_settings(KlyEditor *ed) {
    KlyWorld *w = ed->zones.world;
    KlyZoneKey z = ed->zones.active;
    if (!w || ed->zones.implicit) return;
    /* merge: the zones sharing a face with this one */
    KlyVec(KlyZoneKey) nb = { 0 };
    for (uint32_t i = 0; i < kly_world_zone_count(w); i++) {
        KlyZoneKey k = kly_world_zone_at(w, i);
        if (k != z && zones_touch(w, z, k)) kly_vec_push(&nb, k);
    }
    static KlyZoneKey pick;
    bool listed = false;
    kly_vec_foreach(KlyZoneKey, k, &nb) listed = listed || *k == pick;
    if (!listed) pick = nb.len ? nb.data[0] : 0;
    igSetNextItemWidth(200);
    const char *pn = pick ? kly_world_zone_display_name(w, pick) : "(no neighbouring zone)";
    if (igBeginCombo("##mergewith", pn ? pn : "?", 0)) {
        kly_vec_foreach(KlyZoneKey, k, &nb) {
            char lab[200];
            snprintf(lab, sizeof lab, "%s##%llu", kly_world_zone_display_name(w, *k), (unsigned long long)*k);
            if (igSelectable_Bool(lab, *k == pick, 0, ed_v2(0, 0))) pick = *k;
        }
        igEndCombo();
    }
    ed_kui_anchor("zone.merge_with");
    igSameLine(0, 4);
    if (kui_button(KUI_ICON_PLUS " Merge into this zone") && pick) kly_editor_zone_merge(ed, z, pick);
    ed_kui_anchor("zone.merge");
    kly_vec_free(&nb);
    /* split: the cells marked on the Zone Map */
    uint32_t marked = 0;
    kly_vec_foreach(KlyIVec3, c, &ed->zones.marked) marked += kly_world_zone_at_cell(w, *c) == z;
    if (ed->zones.cell_tool != ED_CELL_TOOL_SPLIT) {
        kui_text_dim("Split: turn on Split on the Zone Map and click the cells to split off.");
    } else {
        char lab[64];
        snprintf(lab, sizeof lab, KUI_ICON_SCISSORS " Split off %u cell%s", marked, marked == 1 ? "" : "s");
        if (kui_button(lab) && marked) {
            KlyVec(KlyIVec3) cells = { 0 };
            kly_vec_foreach(KlyIVec3, c, &ed->zones.marked) if (kly_world_zone_at_cell(w, *c) == z) kly_vec_push(&cells, *c);
            if (kly_editor_zone_split(ed, z, cells.data, cells.len)) kly_vec_clear(&ed->zones.marked);
            kly_vec_free(&cells);
        }
        ed_kui_anchor("zone.split");
    }
}
