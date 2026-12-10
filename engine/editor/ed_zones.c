/* Klytotech editor — the active zone and what is resident around it.
 *
 * In the editor the active zone is chosen explicitly (never from the
 * camera). Choosing one computes residency from the neighbour graph: the
 * active zone and the targets of its Full edges are loaded in full (their
 * zone files instantiated into the ECS), LOD-edge targets and other zones
 * within view distance are shown as LOD (no entities). Zones with unsaved
 * edits stay loaded until saved, whatever their tier, so switching zones
 * never loses work and never writes files behind the designer's back.
 *
 * An empty cell can be active as an implicit zone; the first edit creates
 * the real zone (ed_zones_materialize_active), as an undo step of its own. */
#include "ed_internal.h"
#include "kly/ecs.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/world.h"

#include <stdio.h>
#include <stdlib.h>

/* LOD view distance in cells around the active zone's anchor. */
#define ED_LOD_RADIUS 6

void ed_hlod_bake_boxes(const KlyMat4 *boxes, uint32_t count, uint32_t *out_triangles, float *out_error);

void ed_zones_init(KlyEditor *ed) { memset(&ed->zones, 0, sizeof ed->zones); }

void ed_zones_fini(KlyEditor *ed) {
    kly_vec_foreach(EdResident, r, &ed->zones.resident) {
        if (r->loaded) {
            KlyWorld *w = NULL;
            if (kly_project_zone_resolve(ed->project, r->key, &w) && w) kly_zone_despawn(w, r->key);
        }
    }
    kly_vec_free(&ed->zones.resident);
    kly_vec_free(&ed->zones.marked);
    kly_vec_free(&ed->zones.gone);
    memset(&ed->zones, 0, sizeof ed->zones);
}

EdResident *ed_zones_find(KlyEditor *ed, KlyZoneKey key) {
    kly_vec_foreach(EdResident, r, &ed->zones.resident) if (r->key == key) return r;
    return NULL;
}

KlyEditorTier kly_editor_zone_tier(const KlyEditor *ed, KlyZoneKey zone) {
    KlyZoneKey k = zone;
    if (ed->project) {
        KlyZoneKey res = kly_project_zone_resolve(ed->project, zone, NULL);
        if (res) k = res;
    }
    kly_vec_foreach(EdResident, r, &ed->zones.resident) if (r->key == k) return (KlyEditorTier)r->tier;
    return KLY_EDITOR_TIER_NONE;
}

uint32_t kly_editor_resident_count(const KlyEditor *ed) {
    uint32_t n = 0;
    kly_vec_foreach(EdResident, r, &ed->zones.resident) if (r->tier != KLY_EDITOR_TIER_NONE) n++;
    return n;
}

static bool load_zone(KlyEditor *ed, KlyWorld *w, EdResident *r) {
    KlyStrBuf path = { 0 }, err = { 0 };
    kly_project_zone_path(w, r->anchor, ed->root, &path);
    bool ok = true;
    if (kly_fs_exists(kly_sb_cstr(&path))) {
        size_t n;
        char *text = kly_fs_read(kly_sb_cstr(&path), &n);
        ok = text && kly_zone_read(w, r->key, (KlyStr){ text, n }, kly_sb_cstr(&path), &err);
        if (!ok) kly_log_error("editor: %s", kly_sb_cstr(&err));
        kly_free(text);
    }
    r->loaded = true;
    /* What the editor would write for it now: unsaved once that changes. */
    KlyStrBuf gen = { 0 };
    if (ok && kly_zone_write(w, r->key, &gen)) /* no file yet: an empty zone is what it means */
        ed_files_set_gen(ed, kly_sb_cstr(&path), ed_files_text_hash(&gen));
    kly_sb_free(&gen);
    kly_sb_free(&path);
    kly_sb_free(&err);
    if (ok) ed_prefab_zone_loaded(ed, r->key); /* unsaved when a prefab changed meanwhile */
    return ok;
}

/* Writes the zone's file if its content changed (ed_files_write skips
 * identical bytes and refuses files changed on disk). */
static bool save_zone(KlyEditor *ed, KlyWorld *w, EdResident *r) {
    KlyStrBuf text = { 0 }, path = { 0 };
    bool ok = kly_zone_write(w, r->key, &text);
    if (ok) {
        kly_project_zone_path(w, r->anchor, ed->root, &path);
        uint64_t h = ed_files_text_hash(&text);
        ok = ed_files_write(ed, kly_sb_cstr(&path), text.data ? text.data : "", text.len, NULL);
        if (ok) ed_files_set_gen(ed, kly_sb_cstr(&path), h);
    }
    if (ok && r->dirty) {
        r->dirty = false;
        r->hlod_stale = true; /* baked in the background after a save */
    }
    kly_sb_free(&text);
    kly_sb_free(&path);
    return ok;
}

static void add_resident(KlyVec(EdResident) *v, KlyZoneKey key, KlyIVec3 anchor, uint8_t tier) {
    kly_vec_foreach(EdResident, r, v) {
        if (r->key == key) {
            if (tier > r->tier) r->tier = tier;
            return;
        }
    }
    kly_vec_push(v, (EdResident){ .key = key, .anchor = anchor, .tier = tier });
}

static void refresh_once(KlyEditor *ed) {
    EdZoneState *zs = &ed->zones;
    KlyWorld *w = zs->world;
    if (!w) return;
    KlyVec(EdResident) want = { 0 };
    add_resident((void *)&want, zs->active, zs->anchor, KLY_EDITOR_TIER_ACTIVE);
    KlyZoneEdgeVec edges = { 0 };
    if (zs->implicit) kly_zone_ref_edges(kly_world_zone_ref_at_cell(w, zs->anchor), &edges);
    else kly_project_zone_edges(ed->project, zs->active, &edges);
    kly_vec_foreach(KlyZoneEdge, e, &edges) {
        if (e->level == KLY_EDGE_NONE) continue;
        KlyIVec3 a = kly_world_zone_anchor(e->to_world, e->to);
        add_resident((void *)&want, e->to, a, e->level == KLY_EDGE_FULL ? KLY_EDITOR_TIER_FULL : KLY_EDITOR_TIER_LOD);
    }
    kly_vec_free(&edges);
    /* Everything else in view distance shows as LOD, except zones the graph
     * explicitly cut off (None edges to spatial neighbours). */
    for (uint32_t i = 0; i < kly_world_zone_count(w); i++) {
        KlyZoneKey k = kly_world_zone_at(w, i);
        KlyIVec3 a = kly_world_zone_anchor(w, k);
        if (abs(a.x - zs->anchor.x) > ED_LOD_RADIUS || abs(a.y - zs->anchor.y) > ED_LOD_RADIUS ||
            abs(a.z - zs->anchor.z) > ED_LOD_RADIUS)
            continue;
        if (!zs->implicit && kly_project_zones_adjacent(ed->project, zs->active, k) &&
            kly_project_edge_level(ed->project, zs->active, k) == KLY_EDGE_NONE)
            continue;
        add_resident((void *)&want, k, a, KLY_EDITOR_TIER_LOD);
    }
    /* Zones of other worlds the active world's portals open onto: loaded
     * read-only for their views (the game streams them in through the
     * portal the same way). */
    EdZoneKeyVec foreign = { 0 };
    ed_portal_foreign_zones(ed, &foreign);
    kly_vec_foreach(KlyZoneKey, k, &foreign) {
        KlyWorld *fw = NULL;
        if (!kly_project_zone_resolve(ed->project, *k, &fw) || !fw || fw == w) continue;
        bool have = false;
        kly_vec_foreach(EdResident, x, &want) have |= x->key == *k;
        if (have) continue;
        kly_vec_push(&want, ((EdResident){ .key = *k, .anchor = kly_world_zone_anchor(fw, *k), .tier = KLY_EDITOR_TIER_FULL,
                                           .foreign = true }));
    }
    zs->foreign_seen = kly_hash_bytes(foreign.data, foreign.len * sizeof(KlyZoneKey), 0x666f72u);
    kly_vec_free(&foreign);
    /* Carry over load state; keep dirty zones loaded. */
    kly_vec_foreach(EdResident, old, &zs->resident) {
        EdResident *n = NULL;
        kly_vec_foreach(EdResident, x, &want) if (x->key == old->key) n = x;
        if (n) {
            n->loaded = old->loaded;
            n->dirty = old->dirty;
            n->revision = old->revision;
            n->hlod_stale = old->hlod_stale;
        } else if (old->loaded && old->dirty) {
            EdResident keep = *old;
            keep.tier = KLY_EDITOR_TIER_NONE;
            kly_vec_push(&want, keep);
        } else if (old->loaded) {
            KlyWorld *ow = NULL;
            if (kly_project_zone_resolve(ed->project, old->key, &ow) && ow) kly_zone_despawn(ow, old->key);
        }
    }
    kly_vec_free(&zs->resident);
    zs->resident.data = want.data;
    zs->resident.len = want.len;
    zs->resident.cap = want.cap;
    /* Load what became Active / Full. */
    kly_vec_foreach(EdResident, r, &zs->resident) {
        bool real = !(r->key == zs->active && zs->implicit);
        if (real && !r->loaded && r->tier >= KLY_EDITOR_TIER_FULL) {
            KlyWorld *rw = NULL;
            if (kly_project_zone_resolve(ed->project, r->key, &rw) && rw) {
                load_zone(ed, rw, r);
                r->revision++;
            }
        } else if (real && r->loaded && r->tier < KLY_EDITOR_TIER_FULL && !r->dirty) {
            KlyWorld *rw = NULL;
            if (kly_project_zone_resolve(ed->project, r->key, &rw) && rw) kly_zone_despawn(rw, r->key);
            r->loaded = false;
            r->revision++;
        }
    }
}

/* The foreign zones follow the portals of the zones just loaded: a second
 * pass when loading the active world's zones opened new ones. */
void ed_zones_refresh(KlyEditor *ed) {
    refresh_once(ed);
    if (!ed->zones.world) return;
    EdZoneKeyVec foreign = { 0 };
    ed_portal_foreign_zones(ed, &foreign);
    uint64_t h = kly_hash_bytes(foreign.data, foreign.len * sizeof(KlyZoneKey), 0x666f72u);
    kly_vec_free(&foreign);
    if (h != ed->zones.foreign_seen) refresh_once(ed);
}

bool kly_editor_set_active_zone(KlyEditor *ed, const char *world_key, KlyIVec3 cell) {
    if (!ed->project) return false;
    KlyWorld *w = kly_project_world(ed->project, world_key);
    if (!w) return false;
    EdZoneState *zs = &ed->zones;
    KlyZoneRef ref = kly_world_zone_ref_at_cell(w, cell);
    if (!ref.world) return false;
    /* Keep the camera where it is: rebase it into the new zone's space. */
    if (zs->world == w) {
        KlyDVec3 off = kly_world_rebase_offset(w, zs->anchor, ref.anchor);
        ed->vp.cam.pos = kly_v3_add(ed->vp.cam.pos, kly_dv3_to_v3(off));
    } else {
        KlyIVec3 cs = kly_world_cell_size(w);
        ed->vp.cam.pos = kly_v3((float)cs.x * 0.5f, (float)cs.y * 1.3f, (float)cs.z * 1.45f);
        ed->vp.snap.grid_unit = 1.0f;
    }
    bool changed = zs->world != w || zs->active != ref.key;
    zs->world = w;
    zs->active = ref.key;
    zs->anchor = ref.anchor;
    zs->implicit = ref.implicit;
    ed->zone_map_layer = ref.anchor.y;
    ed_zones_refresh(ed);
    if (changed) {
        char id[KLY_ZONE_FQID_MAX];
        kly_zone_fqid_format(kly_world_key(w), ref.anchor, id, sizeof id);
        ed_console_add(ed, KLY_LOG_INFO, id);
        /* Selections in other zones are locked now. */
        if (ed->selected && ed_entity_zone(ed, ed->selected) != zs->active) ed->selected = 0;
    }
    return true;
}

KlyWorld *kly_editor_world(const KlyEditor *ed) { return ed->zones.world; }
KlyZoneKey kly_editor_active_zone(const KlyEditor *ed) { return ed->zones.active; }
KlyIVec3 kly_editor_active_anchor(const KlyEditor *ed) { return ed->zones.anchor; }
bool kly_editor_active_is_implicit(const KlyEditor *ed) { return ed->zones.implicit; }

/* ---- creating a zone: an undo step of its own ----
 * Undo removes the zone again (what was made in it was undone before) and
 * the active zone goes back to being the empty cell; redo puts the zone
 * back from a snapshot taken when it was made. */
typedef struct ZoneMadeCmd {
    KlyEditor *ed;
    char world[KLY_WORLD_KEY_MAX + 1];
    KlyIVec3 anchor;
    KlyZoneKey key;
    KlyZoneSnapshot *made;
} ZoneMadeCmd;

static void zone_made_undo(void *d) {
    ZoneMadeCmd *c = d;
    KlyEditor *ed = c->ed;
    KlyWorld *w = ed->project ? kly_project_world(ed->project, c->world) : NULL;
    if (!w || !kly_world_zone_exists(w, c->key)) return;
    kly_zone_despawn(w, c->key);
    kly_world_zone_destroy(w, c->key);
    for (uint32_t i = 0; i < ed->zones.resident.len; i++)
        if (ed->zones.resident.data[i].key == c->key) {
            kly_vec_remove_at(&ed->zones.resident, i);
            break;
        }
    /* a file saved since is deleted at the next save */
    bool listed = false;
    kly_vec_foreach(EdGoneZone, g, &ed->zones.gone) listed |= !strcmp(g->world, c->world) && kly_iv3_eq(g->anchor, c->anchor);
    if (!listed) {
        EdGoneZone g = { .anchor = c->anchor };
        snprintf(g.world, sizeof g.world, "%s", c->world);
        kly_vec_push(&ed->zones.gone, g);
    }
    if (ed->zones.world == w && ed->zones.active == c->key) {
        KlyZoneRef ref = kly_world_zone_ref_at_cell(w, c->anchor);
        ed->zones.active = ref.key;
        ed->zones.anchor = ref.anchor;
        ed->zones.implicit = ref.implicit;
    }
    ed_zones_refresh(ed);
}

static void zone_made_redo(void *d) {
    ZoneMadeCmd *c = d;
    KlyEditor *ed = c->ed;
    KlyWorld *w = ed->project ? kly_project_world(ed->project, c->world) : NULL;
    if (!w || kly_world_zone_exists(w, c->key)) return;
    kly_world_zones_restore(w, c->made, NULL, 0);
    EdResident *r = ed_zones_find(ed, c->key);
    if (!r) {
        kly_vec_push(&ed->zones.resident, (EdResident){ .key = c->key, .anchor = c->anchor, .tier = KLY_EDITOR_TIER_NONE });
        r = &kly_vec_last(&ed->zones.resident);
    }
    r->loaded = true;
    r->dirty = true;
    r->revision++;
    if (ed->zones.world == w && ed->zones.implicit && kly_iv3_eq(ed->zones.anchor, c->anchor)) {
        ed->zones.implicit = false;
        ed->zones.active = c->key;
    }
    ed_zones_refresh(ed);
}

static void zone_made_free(void *d) {
    ZoneMadeCmd *c = d;
    kly_zone_snapshot_free(c->made);
    kly_free(c);
}

static void zone_made_record(KlyEditor *ed, KlyWorld *w, KlyZoneKey key) {
    if (!ed->undo) return;
    ZoneMadeCmd *c = KLY_NEW(ZoneMadeCmd);
    c->ed = ed;
    snprintf(c->world, sizeof c->world, "%s", kly_world_key(w));
    c->anchor = kly_world_zone_anchor(w, key);
    c->key = key;
    c->made = kly_world_zones_snapshot(w, &key, 1);
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = "Create zone", .redo = zone_made_redo, .undo = zone_made_undo,
                                                   .free = zone_made_free, .data = c });
}

KlyZoneKey ed_zones_materialize_active(KlyEditor *ed) {
    EdZoneState *zs = &ed->zones;
    if (!zs->world) return 0;
    if (!zs->implicit) return zs->active;
    KlyZoneKey key = 0;
    if (!kly_world_zone_create(zs->world, &zs->anchor, 1, NULL, &key)) return 0;
    zs->implicit = false;
    zs->active = key;
    EdResident *r = ed_zones_find(ed, key);
    if (r) {
        r->loaded = true; /* nothing on disk yet */
        r->dirty = true;
        r->revision++;
    }
    ed_zones_refresh(ed);
    zone_made_record(ed, zs->world, key);
    ed_toast(ed, "Created zone on first edit");
    ed_gen_zone_created(ed, key);
    return key;
}

bool ed_zones_reload(KlyEditor *ed, KlyZoneKey key) {
    EdResident *r = ed_zones_find(ed, key);
    KlyWorld *w = NULL;
    if (!r || !r->loaded || !kly_project_zone_resolve(ed->project, key, &w) || !w) return false;
    uint64_t sel = ed->selected && ed_entity_zone(ed, ed->selected) == key ? kly_entity_guid(ed->ecs, ed->selected) : 0;
    kly_zone_despawn(w, key);
    r->loaded = false;
    r->dirty = false;
    bool ok = load_zone(ed, w, r);
    r->revision++;
    r->hlod_stale = true;
    if (ed->selected && !kly_entity_alive(ed->ecs, ed->selected)) ed->selected = 0;
    if (sel) {
        KlyEntity e = kly_entity_by_guid(ed->ecs, sel);
        if (e) ed->selected = e;
    }
    /* Undo steps may point at entities that are gone: start a new history. */
    if (ed->undo) kly_undo_clear(ed->undo);
    ed->zones.undo_seen = ed->undo ? kly_undo_revision(ed->undo) : 0;
    return ok;
}

bool ed_zones_hold(KlyEditor *ed, KlyZoneKey key) {
    EdResident *r = ed_zones_find(ed, key);
    KlyWorld *w = NULL;
    if (!kly_project_zone_resolve(ed->project, key, &w) || !w) return false;
    bool ok = true;
    if (!r) {
        kly_vec_push(&ed->zones.resident, (EdResident){ .key = key, .anchor = kly_world_zone_anchor(w, key), .tier = KLY_EDITOR_TIER_NONE });
        r = &kly_vec_last(&ed->zones.resident);
    }
    if (!r->loaded) ok = load_zone(ed, w, r);
    r->dirty = true;
    r->revision++;
    return ok;
}

void ed_zones_mark_dirty(KlyEditor *ed, KlyZoneKey key) {
    EdResident *r = ed_zones_find(ed, key);
    if (r) {
        r->dirty = true;
        r->revision++;
    }
}

uint32_t ed_zones_adopt_raw(KlyEditor *ed) {
    if (!ed->ecs) return 0;
    uint32_t n = (uint32_t)ed->zones.resident.len;
    bool *clean = n ? kly_calloc(n, sizeof *clean) : NULL;
    for (uint32_t i = 0; i < n; i++) clean[i] = !ed_zone_unsaved(ed, &ed->zones.resident.data[i], true);
    uint32_t adopted = kly_zone_raw_resolve(ed->ecs);
    for (uint32_t i = 0; adopted && i < n; i++) {
        EdResident *r = &ed->zones.resident.data[i];
        KlyWorld *w = NULL;
        if (!clean[i] || !r->loaded || !kly_project_zone_resolve(ed->project, r->key, &w) || !w) continue;
        KlyStrBuf path = { 0 }, gen = { 0 };
        kly_project_zone_path(w, r->anchor, ed->root, &path);
        if (kly_zone_write(w, r->key, &gen)) ed_files_set_gen(ed, kly_sb_cstr(&path), ed_files_text_hash(&gen));
        kly_sb_free(&gen);
        kly_sb_free(&path);
    }
    kly_free(clean);
    return adopted;
}

bool ed_zones_save_all(KlyEditor *ed) {
    bool ok = true;
    ed_zonecells_flush(ed); /* files of zones merged or split away */
    kly_vec_foreach(EdResident, r, &ed->zones.resident) {
        if (!r->loaded) continue;
        KlyWorld *w = NULL;
        if (!kly_project_zone_resolve(ed->project, r->key, &w) || !w) continue;
        /* Only zones with changes: edited (dirty), or whose serialization
         * moved away from what was loaded (an edit that missed the flag). */
        if (ed_zone_unsaved(ed, r, true)) ok &= save_zone(ed, w, r);
    }
    ed_zones_refresh(ed); /* unloads saved zones that are no longer resident */
    uint32_t q = 0;
    kly_vec_foreach(EdResident, r, &ed->zones.resident) q += r->hlod_stale;
    ed->zones.hlod_queue = q;
    return ok;
}

KlyZoneKey ed_entity_zone(KlyEditor *ed, KlyEntity e) {
    if (!ed->ecs || !kly_entity_alive(ed->ecs, e)) return 0;
    KlyEntity z = kly_target(ed->ecs, e, KLY_ID(InZone), 0);
    return z ? kly_entity_guid(ed->ecs, z) : 0;
}

void ed_zones_rebake(KlyEditor *ed, KlyZoneKey key) {
    EdResident *r = ed_zones_find(ed, key);
    if (r) r->hlod_stale = true;
}

/* One HLOD bake per frame from the queue (background work, never blocks
 * editing): the zone's content is merged and simplified. */
void ed_zones_update(KlyEditor *ed) {
    /* links made, removed or moved since: the foreign zones follow */
    if (ed->zones.world && !(ed->frame_index % 30)) {
        EdZoneKeyVec foreign = { 0 };
        ed_portal_foreign_zones(ed, &foreign);
        uint64_t h = kly_hash_bytes(foreign.data, foreign.len * sizeof(KlyZoneKey), 0x666f72u);
        kly_vec_free(&foreign);
        if (h != ed->zones.foreign_seen) ed_zones_refresh(ed);
    }
    uint32_t q = 0;
    EdResident *next = NULL;
    kly_vec_foreach(EdResident, r, &ed->zones.resident) {
        if (r->hlod_stale) {
            q++;
            if (!next) next = r;
        }
    }
    /* Field edits since last frame mark their zones dirty. */
    if (ed->undo && kly_undo_revision(ed->undo) != ed->zones.undo_seen) {
        ed->zones.undo_seen = kly_undo_revision(ed->undo);
        const KlyEntity *ents;
        uint32_t n = kly_undo_last_entities(ed->undo, &ents);
        for (uint32_t i = 0; i < n; i++) {
            KlyZoneKey z = ed_entity_zone(ed, ents[i]);
            if (z) ed_zones_mark_dirty(ed, z);
        }
    }
    if (next && next->loaded) {
        KlyVec(KlyMat4) boxes = { 0 };
        KlyEntity zent = kly_world_zone_entity(ed->zones.world, next->key);
        KlyQuery *qq = kly_query_new(ed->ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyTransform), KLY_ACCESS_READ },
                                                                         { kly_pair(KLY_ID(InZone), zent), KLY_ACCESS_NONE } } });
        for (KlyIter it = kly_query_iter(ed->ecs, qq); kly_query_next(&it);) {
            const KlyTransform *t = kly_field(&it, KlyTransform, 0);
            for (uint32_t i = 0; i < it.count; i++) kly_vec_push(&boxes, kly_transform_matrix(t[i]));
        }
        kly_query_free(ed->ecs, qq);
        uint32_t tris = 0;
        float err = 0;
        ed_hlod_bake_boxes(boxes.data, boxes.len, &tris, &err);
        kly_vec_free(&boxes);
        next->hlod_triangles = tris;
        next->hlod_error = err;
        next->hlod_stale = false;
        ed->zones.hlod_baked++;
        q--;
    } else if (next) {
        next->hlod_stale = false; /* nothing loaded: nothing to bake */
        q--;
    }
    ed->zones.hlod_queue = q;
}

void kly_editor_breadcrumb(const KlyEditor *ed, KlyStrBuf *out) {
    if (!ed->project || !ed->zones.world) return;
    char id[KLY_ZONE_ID_MAX];
    kly_zone_id_format(ed->zones.anchor, id, sizeof id);
    const char *dn = ed->zones.implicit ? NULL : kly_world_zone_display_name(ed->zones.world, ed->zones.active);
    kly_sb_appendf(out, "%s \xe2\x80\xba %s \xe2\x80\xba %s (%s)", kly_project_name(ed->project),
                   kly_world_display_name(ed->zones.world), dn && dn[0] ? dn : (ed->zones.implicit ? "Empty cell" : "Unnamed zone"), id);
}

/* ---- selection and editing ---- */

void kly_editor_select(KlyEditor *ed, KlyEntity e) { ed->selected = e; }
KlyEntity kly_editor_selected(const KlyEditor *ed) { return ed->selected; }

KlyEntity kly_editor_create_entity(KlyEditor *ed, const char *name, KlyVec3 local_pos) {
    if (!ed->project) return 0;
    KlyZoneKey z = ed_zones_materialize_active(ed);
    if (!z) return 0;
    KlyEntity zent = kly_world_zone_entity(ed->zones.world, z);
    KlyEntity e = kly_entity_new(ed->ecs);
    kly_entity_set_guid(ed->ecs, e, kly_guid_random()); // determinism: editor authoring GUID
    kly_entity_set_name(ed->ecs, e, name);
    KlyTransform *t = kly_ensure(ed->ecs, e, KlyTransform);
    t->pos = local_pos;
    kly_add_id(ed->ecs, e, kly_pair(KLY_ID(InZone), zent));
    kly_undo_record_created(ed->undo, e);
    ed_zones_mark_dirty(ed, z);
    ed->selected = e;
    return e;
}

bool kly_editor_undo(KlyEditor *ed) {
    if (!ed->undo || !kly_undo_undo(ed->undo)) return false;
    ed_zones_refresh(ed); /* graph edits may change residency */
    if (ed->selected && !kly_entity_alive(ed->ecs, ed->selected)) ed->selected = 0;
    return true;
}

bool kly_editor_redo(KlyEditor *ed) {
    if (!ed->undo || !kly_undo_redo(ed->undo)) return false;
    ed_zones_refresh(ed);
    if (ed->selected && !kly_entity_alive(ed->ecs, ed->selected)) ed->selected = 0;
    return true;
}

/* ---- world queries for tile code (kly/world.h and kly/tiles.h clash) ---- */

KlyDVec3 ed_zone_origin(KlyEditor *ed, KlyZoneKey zone) {
    KlyWorld *w = ed->zones.world;
    if (!w) return kly_dv3(0, 0, 0);
    KlyIVec3 a = zone == ed->zones.active ? ed->zones.anchor : kly_world_zone_anchor(w, zone);
    return kly_world_cell_origin(w, a);
}

KlyDVec3 ed_active_origin(KlyEditor *ed) {
    return ed->zones.world ? kly_world_cell_origin(ed->zones.world, ed->zones.anchor) : kly_dv3(0, 0, 0);
}

KlyZoneKey ed_zone_at_point(KlyEditor *ed, KlyDVec3 p) {
    KlyWorld *w = ed->zones.world;
    return w ? kly_world_zone_at_cell(w, kly_world_cell_of(w, p)) : 0;
}

KlyAabb ed_zone_core_local(KlyEditor *ed, KlyZoneKey zone) {
    KlyWorld *w = ed->zones.world;
    if (!w) return kly_aabb_empty();
    if (zone == ed->zones.active && ed->zones.implicit) {
        KlyIVec3 cs = kly_world_cell_size(w);
        return (KlyAabb){ kly_v3(0, 0, 0), kly_v3((float)cs.x, (float)cs.y, (float)cs.z) };
    }
    return kly_world_zone_bounds(w, zone, KLY_REGION_CORE);
}

typedef struct SectionGlue {
    EdSectionWriteFn write;
    EdSectionReadFn read;
    void *user;
    EdSectionDiscardFn discard;
} SectionGlue;

static void glue_write(void *user, KlyWorld *w, KlyZoneKey zone, KlyKdlDoc *doc, KlyKdlNode *node) {
    (void)w;
    SectionGlue *g = user;
    g->write(g->user, zone, doc, node);
}
static bool glue_read(void *user, KlyWorld *w, KlyZoneKey zone, const KlyKdlNode *node, KlyStrBuf *err) {
    (void)w;
    SectionGlue *g = user;
    return g->read(g->user, zone, node, err);
}

static void glue_discard(void *user, KlyWorld *w, KlyZoneKey zone) {
    (void)w;
    SectionGlue *g = user;
    g->discard(g->user, zone);
}

void *ed_register_zone_section(KlyEditor *ed, const char *name, EdSectionWriteFn wfn, EdSectionReadFn rfn,
                               EdSectionDiscardFn dfn, void *user) {
    /* The returned record must outlive the project (the caller frees it). */
    SectionGlue *g = KLY_NEW(SectionGlue);
    *g = (SectionGlue){ wfn, rfn, user, dfn };
    kly_project_register_zone_section(ed->project, &(KlyZoneSectionDesc){ .name = name, .write = glue_write, .read = glue_read,
                                                                          .user = g, .discard = dfn ? glue_discard : NULL });
    return g;
}

/* ---- worlds and zones for the tile tools (ed_build.c can't include world.h) ---- */

KlyWorld *ed_zone_world(KlyEditor *ed, KlyZoneKey zone) {
    if (ed->zones.world && zone == ed->zones.active) return ed->zones.world;
    KlyWorld *w = NULL;
    if (!ed->project || !kly_project_zone_resolve(ed->project, zone, &w)) return NULL;
    return w;
}

const char *ed_world_key_of(const KlyWorld *w) { return w ? kly_world_key(w) : ""; }
uint64_t ed_world_seed_of(const KlyWorld *w) { return w ? kly_world_seed(w) : 0; }

const char *ed_world_tileset_of(KlyWorld *w) {
    if (!w) return NULL;
    const KlyKdlNode *tn = kly_kdl_child(&kly_world_extras(w)->root, "tileset");
    const char *name = tn ? kly_kdl_as_str(kly_kdl_get_arg(tn, 0), NULL) : NULL;
    return name && name[0] ? name : NULL;
}

void ed_world_cell_size_of(const KlyWorld *w, double out[3]) {
    KlyIVec3 c = w ? kly_world_cell_size(w) : kly_iv3(1, 1, 1);
    out[0] = c.x, out[1] = c.y, out[2] = c.z;
}

KlyZoneKey ed_world_zone_at_point(const KlyWorld *w, KlyDVec3 p) {
    return w ? kly_world_zone_at_cell(w, kly_world_cell_of(w, p)) : 0;
}

/* World-space core bounds of a zone in its own world (the implicit active
 * zone: its empty cell). */
bool ed_zone_world_bounds(KlyEditor *ed, KlyZoneKey zone, KlyDVec3 *min, KlyDVec3 *max) {
    KlyWorld *w = ed_zone_world(ed, zone);
    if (!w) return false;
    KlyAabb core;
    KlyDVec3 o;
    if (zone == ed->zones.active && ed->zones.implicit) {
        KlyIVec3 cs = kly_world_cell_size(w);
        core = (KlyAabb){ kly_v3(0, 0, 0), kly_v3((float)cs.x, (float)cs.y, (float)cs.z) };
        o = kly_world_cell_origin(w, ed->zones.anchor);
    } else {
        core = kly_world_zone_bounds(w, zone, KLY_REGION_CORE);
        o = kly_world_cell_origin(w, kly_world_zone_anchor(w, zone));
    }
    *min = kly_dv3(o.x + core.min.x, o.y + core.min.y, o.z + core.min.z);
    *max = kly_dv3(o.x + core.max.x, o.y + core.max.y, o.z + core.max.z);
    return true;
}

/* The zone a tile tool may edit at a point of the active world: the active
 * zone, a loaded zone, or another zone loaded now and held until saved (a
 * stroke that reaches past the active zone's loaded neighbours). An empty
 * cell becomes a zone when create is set (the implicit active one too).
 * 0 when there is nothing to edit there. */
KlyZoneKey ed_zones_edit_at(KlyEditor *ed, KlyDVec3 p, bool create) {
    KlyWorld *w = ed->zones.world;
    if (!w) return 0;
    KlyIVec3 cell = kly_world_cell_of(w, p);
    if (ed->zones.implicit && kly_iv3_eq(cell, ed->zones.anchor)) return create ? ed_zones_materialize_active(ed) : 0;
    KlyZoneKey z = kly_world_zone_at_cell(w, cell);
    if (z) {
        EdResident *r = ed_zones_find(ed, z);
        if (r && r->loaded) return z;
        return ed_zones_hold(ed, z) ? z : 0;
    }
    if (!create || !kly_world_zone_create(w, &cell, 1, NULL, &z)) return 0;
    kly_vec_push(&ed->zones.resident, (EdResident){ .key = z, .anchor = cell, .tier = KLY_EDITOR_TIER_NONE, .loaded = true,
                                                    .dirty = true, .revision = 1 });
    ed_zones_refresh(ed); /* a neighbour of the active zone becomes Full */
    zone_made_record(ed, w, z);
    char id[KLY_ZONE_ID_MAX];
    kly_zone_id_format(cell, id, sizeof id);
    ed_toast(ed, "Created zone %s for the tiles reaching into it", id);
    ed_gen_zone_created(ed, z);
    return z;
}

KlyWorld *ed_project_world(KlyEditor *ed, const char *key) { return ed->project && key ? kly_project_world(ed->project, key) : NULL; }
