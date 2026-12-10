/* Klytotech editor — the Build panel: tilemap tools on the active world.
 *
 * Wraps kly/tilebuild.h: tools Paint / Erase / Room / Line / Pin / Reroll
 * and manual placement (Place / Remove / Eyedrop, plus an Auto / Manual
 * switch where Manual never runs the solver). Every tool use records its
 * KlyTileChanges (with the solve it triggered) as one undo step. Solves are
 * stored, never recomputed: zones save their tiles (with authoring states)
 * and the intent behind them (rooms, painted voxels, lines; kly/tilebuild.h)
 * in the "tiles" zone-file section (the runtime reads the tiles and skips
 * the intent) and loading never runs the solver; an edit re-solves only what
 * it invalidated (the tracker's dirty cells and neighbour checks), which the
 * status area reports.
 *
 * Tilesets. Every .ktiles of the project's tilesets/ folder is loaded (the
 * Tileset panel edits them, ed_tileset.c). Each world solves with its own
 * tileset, the one its .kworld names (World Settings or the panel's Tileset
 * combo), else the first in name order (as the runtime does), else a
 * built-in interior kit. Each world has its own grid and build; switching a
 * world's tileset carries its tiles over by name, keeping the ones the new
 * tileset lacks aside so switching back (or undoing) brings them back. A
 * build solves with its world's seed, as the runtime's zone generators do,
 * so the editor reproduces content solved in code with that seed.
 *
 * Zones. The grid is continuous across zones and each tile is saved in the
 * zone that owns its cell. A tool use may span zones: every zone it reaches
 * is loaded (a zone that isn't resident is held until saved), an empty cell
 * becomes a zone, rooms in different zones share their walls, and the use
 * is one undo step that marks each zone it touched.
 *
 * The overlay draws on the active zone's grid: tile states (auto, pinned,
 * manual), queued dirty regions, conflicts (override-caused in the override
 * colour, solver ones in red), failed cells, and the outline of what tile
 * spawns bring (a door tile's collision box). */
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

/* A tileset of the project (or the built-in kit: rel == ""). Entries live
 * as long as the build, so worlds and undo steps may point at them. */
typedef struct EdTileset {
    KlyTileset ts;          /* compiled */
    char rel[256];          /* "tilesets/interior.ktiles"; "" = built in */
    KlyStrBuf saved;        /* canonical text of the file as last read or written */
} EdTileset;

/* A tile its world's tileset has no tile for (kept for a switch back). */
typedef struct Orphan {
    KlyIVec3 cell;
    uint32_t layer;
    uint8_t xform;          /* with the state bits */
    char *name;
    int32_t index;          /* index in the tileset it came from */
} Orphan;
typedef KlyVec(Orphan) OrphanVec;

typedef struct EdBuildWorld {
    char key[64];
    EdTileset *ets;
    KlyTileGrid *grid;
    KlyTileBuild *build;
    OrphanVec orphans;
    char *orphan_intent;    /* intent text the tileset couldn't read (unknown tags) */
} EdBuildWorld;

struct EdBuild {
    KlyEditor *ed;
    KlyVec(EdTileset *) tilesets;  /* the project's, sorted by file name */
    EdTileset *builtin;
    KlyVec(EdBuildWorld *) worlds;
    int tool;                 /* KlyEditorBuildTool or TOOL_NONE */
    uint32_t layer;
    int32_t tile;             /* index into the active world's tiles */
    uint32_t rotation;
    bool mirror;
    bool manual;
    int32_t level;            /* tile row (y) the tools work on */
    int32_t room_height;
    uint64_t rerolls;         /* Reroll uses: their seeds */
    double solve_ms;
    uint32_t resolved;
    bool dragging;
    KlyIVec3 drag_start, hover;
    bool hover_valid;
    void *section_glue;
    KlyVec(KlyCellBox) dirty_boxes;
    uint32_t spawns_drawn;
    /* The last zone section read: what it overwrote, for discard. */
    KlyZoneKey read_zone;
    EdBuildWorld *read_world;
    KlyVec(KlyTileChange) read_undo;
};

const char *kly_editor_build_tool_name(KlyEditorBuildTool t) {
    static const char *n[] = { "Paint", "Erase", "Room", "Line", "Place", "Remove", "Eyedrop", "Pin", "Unpin", "Reroll" };
    return t < KLY_BUILD_TOOL_COUNT ? n[t] : "?";
}

static KlyVec3 unit_of(const KlyTileset *ts) { return kly_v3((float)ts->grid[0], (float)ts->grid[1], (float)ts->grid[2]); }

/* ---- tilesets ---- */

static void canonical(const KlyTileset *ts, KlyStrBuf *out) {
    kly_sb_clear(out);
    kly_tileset_write(ts, out);
}

static EdTileset *tileset_find(EdBuild *b, const char *name) {
    if (!name) return NULL;
    kly_vec_foreach(EdTileset *, t, &b->tilesets) if ((*t)->ts.name && strcmp((*t)->ts.name, name) == 0) return *t;
    return NULL;
}

static EdTileset *builtin(EdBuild *b) {
    if (!b->builtin) {
        b->builtin = KLY_NEW(EdTileset);
        kly_tileset_load_example(&b->builtin->ts);
    }
    return b->builtin;
}

/* Reads one file into a new entry (NULL with err when it doesn't parse). */
static EdTileset *tileset_read(EdBuild *b, const char *rel, KlyStrBuf *err) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, b->ed->root, rel);
    KlyTilesetError e = { 0 };
    EdTileset *t = KLY_NEW(EdTileset);
    if (!kly_tileset_load(&t->ts, kly_sb_cstr(&p), &e)) {
        if (err) kly_sb_appendf(err, "%s:%u: %s", rel, e.line, e.msg);
        kly_tileset_free(&t->ts);
        kly_free(t);
        t = NULL;
    } else {
        snprintf(t->rel, sizeof t->rel, "%s", rel);
        canonical(&t->ts, &t->saved);
    }
    kly_sb_free(&p);
    return t;
}

static void tileset_free(EdTileset *t) {
    if (!t) return;
    kly_tileset_free(&t->ts);
    kly_sb_free(&t->saved);
    kly_free(t);
}

static void tileset_insert(EdBuild *b, EdTileset *t) {
    uint32_t at = 0;
    while (at < b->tilesets.len && strcmp(b->tilesets.data[at]->rel, t->rel) < 0) at++;
    kly_vec_insert_at(&b->tilesets, at, t);
}

static void load_tilesets(EdBuild *b) {
    KlyStrBuf dir = { 0 };
    kly_path_join(&dir, b->ed->root, "tilesets");
    KlyPathList all = { 0 };
    if (kly_fs_is_dir(kly_sb_cstr(&dir)) && kly_fs_list(kly_sb_cstr(&dir), &all)) {
        kly_vec_foreach(char *, n, &all) {
            if (!kly_str_eq_c(kly_path_extension(kly_str(*n)), "ktiles")) continue;
            char rel[256];
            snprintf(rel, sizeof rel, "tilesets/%s", *n);
            KlyStrBuf err = { 0 };
            EdTileset *t = tileset_read(b, rel, &err);
            if (!t) {
                kly_log_warn("editor: tileset %s", kly_sb_cstr(&err));
            } else if (tileset_find(b, t->ts.name)) {
                kly_log_warn("editor: tileset %s: the name \"%s\" is taken by another file; skipped", rel, t->ts.name);
                tileset_free(t);
            } else {
                tileset_insert(b, t);
            }
            kly_sb_free(&err);
        }
    }
    kly_fs_list_free(&all);
    kly_sb_free(&dir);
}

/* The tileset a world solves with: the one it names, else the project's
 * first (the runtime's fallback too), else the built-in kit. */
static EdTileset *tileset_for(EdBuild *b, KlyWorld *w) {
    EdTileset *t = tileset_find(b, ed_world_tileset_of(w));
    if (!t && b->tilesets.len) t = b->tilesets.data[0];
    return t ? t : builtin(b);
}

/* ---- world states: tiles and intent carried across tileset changes ---- */

typedef struct Snap {
    OrphanVec tiles;
    char *intent;             /* a tiles node with only its intent, as text */
    KlyVec(char *) names;     /* tile names of the tileset it came from */
} Snap;

static void snap_free(Snap *s) {
    kly_vec_foreach(Orphan, o, &s->tiles) kly_free(o->name);
    kly_vec_free(&s->tiles);
    kly_free(s->intent);
    kly_vec_foreach(char *, n, &s->names) kly_free(*n);
    kly_vec_free(&s->names);
}

static void orphans_clear(OrphanVec *v) {
    kly_vec_foreach(Orphan, o, v) kly_free(o->name);
    kly_vec_clear(v);
}

static KlyCellBox everything(void) { return kly_cell_box(-(1 << 29), -(1 << 29), -(1 << 29), 1 << 29, 1 << 29, 1 << 29); }

typedef struct SnapCtx {
    Snap *s;
    const KlyTileset *ts;
} SnapCtx;
static void snap_tile(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    SnapCtx *sc = user;
    kly_vec_push(&sc->s->tiles, ((Orphan){ kly_iv3(x, y, z), layer, c.xform, kly_strdup(sc->ts->tiles.data[c.tile].name),
                                           (int32_t)c.tile }));
}

/* The intent of the whole build (NULL when it holds none), as the text of
 * a tiles node. */
static char *intent_text(const KlyTileBuild *build) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    KlyTileSection sec = { .box = everything() };
    KlyKdlNode *t = kly_tile_build_section_write_kdl(build, &sec, &d, NULL);
    const KlyKdlNode *in = kly_kdl_child(t, "intent");
    char *out = NULL;
    if (in && in->first_child) {
        KlyKdlDoc o;
        kly_kdl_init(&o);
        KlyKdlNode *n = kly_kdl_add(&o, NULL, "tiles"); /* no tileset: rooms and intent carry over */
        kly_kdl_copy_node(&o, n, in);
        KlyStrBuf sb = { 0 };
        kly_kdl_write(&o.root, &sb);
        out = kly_strdup(kly_sb_cstr(&sb));
        kly_sb_free(&sb);
        kly_kdl_free(&o);
    }
    kly_kdl_free(&d);
    return out;
}

static void snap_take(EdBuildWorld *s, Snap *out) {
    memset(out, 0, sizeof *out);
    const KlyTileset *ts = &s->ets->ts;
    SnapCtx sc = { out, ts };
    kly_tile_grid_visit(s->grid, everything(), snap_tile, &sc);
    kly_vec_foreach(Orphan, o, &s->orphans) {
        Orphan c = *o;
        c.name = kly_strdup(o->name);
        c.index = -1;
        kly_vec_push(&out->tiles, c);
    }
    out->intent = intent_text(s->build);
    if (!out->intent && s->orphan_intent) out->intent = kly_strdup(s->orphan_intent);
    kly_vec_foreach(const KlyTileDef, d, &ts->tiles) kly_vec_push(&out->names, kly_strdup(d->name));
}

static bool names_have(const Snap *s, const char *name) {
    kly_vec_foreach(char *, n, &s->names) if (strcmp(*n, name) == 0) return true;
    return false;
}

static KlyTileBuild *make_build(EdBuild *b, EdTileset *ets, KlyTileGrid *grid, uint64_t seed) {
    KlyTileBuild *tb = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ets->ts, .grid = grid, .seed = seed });
    kly_tile_build_set_mode(tb, b->manual ? KLY_TILE_MODE_MANUAL : KLY_TILE_MODE_AUTO);
    return tb;
}

/* Rebuilds s on ets from a snapshot: tiles by name (a renamed tile, whose
 * old name the new definition lacks, keeps its place when same_file and the
 * tile now at that place is new), the rest kept aside; intent by tag name. */
static void snap_restore(EdBuild *b, EdBuildWorld *s, EdTileset *ets, Snap *sn, bool same_file) {
    const KlyTileset *ts = &ets->ts;
    uint64_t seed = s->build ? kly_tile_build_seed(s->build) : 0;
    kly_tile_build_destroy(s->build);
    kly_tile_grid_destroy(s->grid);
    orphans_clear(&s->orphans);
    kly_free(s->orphan_intent);
    s->orphan_intent = NULL;
    s->ets = ets;
    s->grid = kly_tile_grid_create();
    kly_vec_foreach(Orphan, o, &sn->tiles) {
        int32_t t = kly_tileset_find_tile(ts, o->name);
        if (t < 0 && same_file && o->index >= 0 && (uint32_t)o->index < ts->tiles.len &&
            !names_have(sn, ts->tiles.data[o->index].name))
            t = o->index;
        bool fits = t >= 0 && ts->tiles.data[t].layer == o->layer;
        if (fits && kly_tile_grid_get(s->grid, o->cell.x, o->cell.y, o->cell.z, o->layer).tile == KLY_TILE_NONE) {
            kly_tile_grid_set(s->grid, o->cell.x, o->cell.y, o->cell.z, o->layer, kly_tile_cell((uint16_t)t, o->xform));
        } else if (!fits) {
            Orphan c = *o;
            c.name = kly_strdup(o->name);
            c.index = -1;
            kly_vec_push(&s->orphans, c);
        }
    }
    s->build = make_build(b, ets, s->grid, seed);
    if (sn->intent) {
        KlyKdlDoc d;
        kly_kdl_init(&d);
        KlyTilesetError e = { 0 };
        bool ok = kly_kdl_parse(&d, kly_str(sn->intent)) && d.root.first_child &&
                  kly_tile_build_section_read_kdl(s->build, d.root.first_child, &e);
        if (!ok) {
            kly_log_warn("editor: world %s: tileset %s can't hold its rooms and painted intent (%s); kept aside", s->key,
                         ts->name, e.msg);
            s->orphan_intent = kly_strdup(sn->intent);
        }
        kly_kdl_free(&d);
        kly_tile_build_set_seed(s->build, seed);
        kly_tile_build_set_mode(s->build, b->manual ? KLY_TILE_MODE_MANUAL : KLY_TILE_MODE_AUTO);
    }
}

static EdBuildWorld *world_find(EdBuild *b, const char *key) {
    kly_vec_foreach(EdBuildWorld *, s, &b->worlds) if (strcmp((*s)->key, key) == 0) return *s;
    return NULL;
}

/* A world's state, following its tileset and seed. */
static EdBuildWorld *world_state(EdBuild *b, KlyWorld *w) {
    if (!w) return NULL;
    const char *key = ed_world_key_of(w);
    EdBuildWorld *s = world_find(b, key);
    EdTileset *ets = tileset_for(b, w);
    if (!s) {
        s = KLY_NEW(EdBuildWorld);
        snprintf(s->key, sizeof s->key, "%s", key);
        s->ets = ets;
        s->grid = kly_tile_grid_create();
        s->build = make_build(b, ets, s->grid, ed_world_seed_of(w));
        kly_vec_push(&b->worlds, s);
    } else if (s->ets != ets) {
        Snap sn;
        snap_take(s, &sn);
        snap_restore(b, s, ets, &sn, false);
        snap_free(&sn);
    }
    if (kly_tile_build_seed(s->build) != ed_world_seed_of(w)) kly_tile_build_set_seed(s->build, ed_world_seed_of(w));
    return s;
}

/* The first tile on a layer, -1 when it has none. */
static int32_t first_on_layer(const KlyTileset *ts, uint32_t layer) {
    for (uint32_t i = 0; i < ts->tiles.len; i++)
        if (ts->tiles.data[i].layer == layer) return (int32_t)i;
    return -1;
}

/* The active world's state (a picked tile the tileset lacks gives way to
 * the active layer's first). */
static EdBuildWorld *cur(EdBuild *b) {
    EdBuildWorld *s = world_state(b, b->ed->zones.world);
    if (s && (b->tile < 0 || (uint32_t)b->tile >= s->ets->ts.tiles.len)) b->tile = first_on_layer(&s->ets->ts, b->layer);
    return s;
}

static KlyWorld *world_by_key(EdBuild *b, const char *key) {
    KlyEditor *ed = b->ed;
    if (ed->zones.world && strcmp(ed_world_key_of(ed->zones.world), key) == 0) return ed->zones.world;
    return ed_project_world(ed, key);
}

/* ---- zone sections ---- */

typedef struct OwnerCtx {
    KlyWorld *w;
    KlyVec3 unit;
} OwnerCtx;

static uint64_t owner_of(void *user, int32_t x, int32_t y, int32_t z) {
    OwnerCtx *o = user;
    KlyDVec3 c = kly_dv3(((double)x + 0.5) * o->unit.x, ((double)y + 0.5) * o->unit.y, ((double)z + 0.5) * o->unit.z);
    return ed_world_zone_at_point(o->w, c);
}

static KlyCellBox zone_cells(EdBuild *b, KlyZoneKey zone, KlyVec3 u) {
    KlyDVec3 mn, mx;
    if (!ed_zone_world_bounds(b->ed, zone, &mn, &mx)) return kly_cell_box(0, 0, 0, 0, 0, 0);
    KlyCellBox box;
    box.min[0] = (int32_t)floor(mn.x / u.x);
    box.min[1] = (int32_t)floor(mn.y / u.y);
    box.min[2] = (int32_t)floor(mn.z / u.z);
    box.max[0] = (int32_t)ceil(mx.x / u.x);
    box.max[1] = (int32_t)ceil(mx.y / u.y);
    box.max[2] = (int32_t)ceil(mx.z / u.z);
    return box;
}

typedef struct CellCount {
    KlyVec3 unit;
    double lo[3], hi[3];   /* the world cell in metres */
    uint32_t n;
} CellCount;

static void count_in_cell(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    CellCount *k = user;
    (void)layer;
    if (c.tile == KLY_TILE_NONE) return;
    double p[3] = { ((double)x + 0.5) * k->unit.x, ((double)y + 0.5) * k->unit.y, ((double)z + 0.5) * k->unit.z };
    for (int a = 0; a < 3; a++)
        if (p[a] < k->lo[a] || p[a] >= k->hi[a]) return;
    k->n++;
}

uint32_t ed_build_tiles_in_cell(KlyEditor *ed, KlyWorld *w, KlyIVec3 cell) {
    EdBuildWorld *s = ed->build ? world_state(ed->build, w) : NULL;
    if (!s) return 0;
    CellCount k = { .unit = unit_of(&s->ets->ts) };
    double cs[3];
    ed_world_cell_size_of(w, cs);
    int32_t c[3] = { cell.x, cell.y, cell.z };
    float u[3] = { k.unit.x, k.unit.y, k.unit.z };
    KlyCellBox box;
    for (int a = 0; a < 3; a++) {
        k.lo[a] = (double)c[a] * cs[a];
        k.hi[a] = ((double)c[a] + 1.0) * cs[a];
        box.min[a] = (int32_t)floor(k.lo[a] / u[a]) - 1;
        box.max[a] = (int32_t)ceil(k.hi[a] / u[a]) + 1;
    }
    kly_tile_grid_visit(s->grid, box, count_in_cell, &k);
    return k.n;
}

/* Tiles and intent of a zone; the intent node only when the zone holds some. */
static void section_write(void *user, KlyZoneKey zone, KlyKdlDoc *doc, KlyKdlNode *node) {
    EdBuild *b = user;
    KlyWorld *w = ed_zone_world(b->ed, zone);
    EdBuildWorld *s = world_state(b, w);
    if (!s) return;
    OwnerCtx oc = { w, unit_of(&s->ets->ts) };
    KlyTileSection sec = { .box = zone_cells(b, zone, oc.unit), .owner = owner_of, .owner_user = &oc, .owner_key = zone };
    KlyKdlDoc tmp;
    kly_kdl_init(&tmp);
    KlyKdlNode *t = kly_tile_build_section_write_kdl(s->build, &sec, &tmp, NULL);
    /* an intent with nothing in it (seed and mode only) is left out */
    for (KlyKdlNode *prev = NULL, *c = t->first_child; c; prev = c, c = c->next) {
        if (strcmp(c->name, "intent") != 0 || c->first_child) continue;
        if (prev) prev->next = c->next;
        else t->first_child = c->next;
        if (t->last_child == c) t->last_child = prev;
        t->child_count--;
        break;
    }
    kly_kdl_copy_node(doc, node, t);
    kly_kdl_free(&tmp);
}

typedef struct MergeCtx {
    EdBuild *b;
    EdBuildWorld *s;
    const KlyTileset *from;
} MergeCtx;

static void merge_read_tile(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    MergeCtx *m = user;
    EdBuildWorld *s = m->s;
    if (m->from != &s->ets->ts) { /* another tileset's section: by name */
        const char *name = m->from->tiles.data[c.tile].name;
        int32_t t = kly_tileset_find_tile(&s->ets->ts, name);
        if (t < 0 || s->ets->ts.tiles.data[t].layer != layer) {
            kly_vec_push(&s->orphans, ((Orphan){ kly_iv3(x, y, z), layer, c.xform, kly_strdup(name), -1 }));
            return;
        }
        c.tile = (uint16_t)t;
    }
    KlyTileCell before = kly_tile_grid_get(s->grid, x, y, z, layer);
    kly_vec_push(&m->b->read_undo, ((KlyTileChange){ kly_iv3(x, y, z), layer, before, c }));
    kly_tile_grid_set(s->grid, x, y, z, layer, c);
}

/* Reads into a scratch grid with the tileset the section names, then merges
 * it (by tile name when that isn't the world's), remembering what each tile
 * replaced so a discard can put it back; then the intent. */
static bool section_read(void *user, KlyZoneKey zone, const KlyKdlNode *node, KlyStrBuf *err) {
    EdBuild *b = user;
    kly_vec_clear(&b->read_undo);
    b->read_zone = 0;
    b->read_world = NULL;
    const KlyKdlNode *t = kly_kdl_child(node, "tiles");
    if (!t) return true;
    KlyWorld *w = ed_zone_world(b->ed, zone);
    EdBuildWorld *s = world_state(b, w);
    if (!s) return true;
    EdTileset *from = tileset_find(b, kly_kdl_as_str(kly_kdl_get_prop(t, "tileset"), NULL));
    if (!from) from = s->ets;
    KlyTilesetError e = { 0 };
    KlyTileGrid *tmp = kly_tile_grid_create();
    if (!kly_tile_section_read_kdl(tmp, &from->ts, t, &e)) {
        if (err) kly_sb_appendf(err, "tiles: %s", e.msg);
        kly_tile_grid_destroy(tmp);
        return false;
    }
    MergeCtx m = { b, s, &from->ts };
    KlyCellBox box;
    if (kly_tile_grid_bounds(tmp, &box)) kly_tile_grid_visit(tmp, box, merge_read_tile, &m);
    kly_tile_grid_destroy(tmp);
    b->read_zone = zone;
    b->read_world = s;
    const KlyKdlNode *in = kly_kdl_child(t, "intent");
    if (in) {
        KlyKdlDoc d;
        kly_kdl_init(&d);
        KlyKdlNode *n = kly_kdl_add(&d, NULL, "tiles");
        kly_kdl_prop(&d, n, "tileset", kly_kdl_str(&d, s->ets->ts.name));
        kly_kdl_copy_node(&d, n, in);
        if (!kly_tile_build_section_read_kdl(s->build, n, &e))
            kly_log_warn("editor: a zone's rooms and painted intent were not read: %s", e.msg);
        kly_kdl_free(&d);
        /* the world's seed and the panel's mode, not the file's */
        kly_tile_build_set_seed(s->build, ed_world_seed_of(w));
        kly_tile_build_set_mode(s->build, b->manual ? KLY_TILE_MODE_MANUAL : KLY_TILE_MODE_AUTO);
    }
    return true;
}

static void section_discard(void *user, KlyZoneKey zone) {
    EdBuild *b = user;
    if (zone != b->read_zone || !b->read_world) return;
    for (uint32_t i = b->read_undo.len; i-- > 0;) {
        const KlyTileChange *c = &b->read_undo.data[i];
        kly_tile_grid_set(b->read_world->grid, c->cell.x, c->cell.y, c->cell.z, c->layer, c->before);
    }
    kly_vec_clear(&b->read_undo);
    b->read_zone = 0;
    b->read_world = NULL;
}

/* ---- lifetime ---- */

EdBuild *ed_build_create(KlyEditor *ed) {
    EdBuild *b = KLY_NEW(EdBuild);
    b->ed = ed;
    b->tool = TOOL_NONE;
    b->room_height = 3;
    load_tilesets(b);
    b->section_glue = ed_register_zone_section(ed, "tiles", section_write, section_read, section_discard, b);
    return b;
}

static void world_free(EdBuildWorld *s) {
    kly_tile_build_destroy(s->build);
    kly_tile_grid_destroy(s->grid);
    orphans_clear(&s->orphans);
    kly_vec_free(&s->orphans);
    kly_free(s->orphan_intent);
    kly_free(s);
}

void ed_build_destroy(EdBuild *b) {
    if (!b) return;
    kly_vec_foreach(EdBuildWorld *, s, &b->worlds) world_free(*s);
    kly_vec_free(&b->worlds);
    kly_vec_foreach(EdTileset *, t, &b->tilesets) tileset_free(*t);
    kly_vec_free(&b->tilesets);
    tileset_free(b->builtin);
    kly_free(b->section_glue);
    kly_vec_free(&b->dirty_boxes);
    kly_vec_free(&b->read_undo);
    kly_free(b);
}

bool ed_build_tool_active(const KlyEditor *ed) { return ed->build && ed->build->tool != TOOL_NONE; }

/* ---- zones a change touches ---- */

typedef KlyVec(KlyZoneKey) ZoneList;

static void zones_add(ZoneList *z, KlyZoneKey k) {
    if (!k) return;
    kly_vec_foreach(KlyZoneKey, x, z) if (*x == k) return;
    kly_vec_push(z, k);
}

static void mark_zones(EdBuild *b, const ZoneList *z) {
    kly_vec_foreach(KlyZoneKey, k, z) ed_zones_mark_dirty(b->ed, *k);
}

static void changed_zones(KlyWorld *w, const KlyTileset *ts, const KlyTileChanges *ch, ZoneList *out) {
    OwnerCtx oc = { w, unit_of(ts) };
    kly_vec_foreach(KlyTileChange, t, &ch->tiles) zones_add(out, owner_of(&oc, t->cell.x, t->cell.y, t->cell.z));
    kly_vec_foreach(KlyVoxelChange, t, &ch->voxels) zones_add(out, owner_of(&oc, t->cell.x, t->cell.y, t->cell.z));
    kly_vec_foreach(KlyIntentChange, t, &ch->intents) zones_add(out, owner_of(&oc, t->cell.x, t->cell.y, t->cell.z));
    kly_vec_foreach(KlyRoomChange, r, &ch->rooms) zones_add(out, owner_of(&oc, r->box.min[0], r->box.min[1], r->box.min[2]));
}

/* ---- undo ---- */

typedef struct BuildCmd {
    EdBuild *b;
    char world[64];
    KlyTileChanges ch;
    ZoneList zones;
} BuildCmd;

static EdBuildWorld *cmd_world(EdBuild *b, const char *key) { return world_state(b, world_by_key(b, key)); }

static void cmd_undo(void *d) {
    BuildCmd *c = d;
    EdBuildWorld *s = cmd_world(c->b, c->world);
    if (!s) return;
    kly_tile_changes_undo(s->build, &c->ch);
    mark_zones(c->b, &c->zones);
}
static void cmd_redo(void *d) {
    BuildCmd *c = d;
    EdBuildWorld *s = cmd_world(c->b, c->world);
    if (!s) return;
    kly_tile_changes_redo(s->build, &c->ch);
    mark_zones(c->b, &c->zones);
}
static void cmd_free(void *d) {
    BuildCmd *c = d;
    kly_tile_changes_free(&c->ch);
    kly_vec_free(&c->zones);
    kly_free(c);
}

/* Solve queued changes: the tiles it changed plus the queue it used up
 * (and what it left), so undo queues the changes again. */
typedef struct SolveCmd {
    BuildCmd base;
    KlyTileQueue before, after;
} SolveCmd;

static void solve_undo(void *d) {
    SolveCmd *c = d;
    EdBuildWorld *s = cmd_world(c->base.b, c->base.world);
    if (!s) return;
    kly_tile_changes_undo(s->build, &c->base.ch);
    kly_tile_build_queue_set(s->build, &c->before, true);
    mark_zones(c->base.b, &c->base.zones);
}
static void solve_redo(void *d) {
    SolveCmd *c = d;
    EdBuildWorld *s = cmd_world(c->base.b, c->base.world);
    if (!s) return;
    kly_tile_changes_redo(s->build, &c->base.ch);
    kly_tile_build_queue_set(s->build, &c->after, true);
    mark_zones(c->base.b, &c->base.zones);
}
static void solve_free(void *d) {
    SolveCmd *c = d;
    kly_tile_changes_free(&c->base.ch);
    kly_vec_free(&c->base.zones);
    kly_tile_queue_free(&c->before);
    kly_tile_queue_free(&c->after);
    kly_free(c);
}

/* ---- tools ---- */

static KlyTileCell selected_variant(EdBuild *b, const KlyTileset *ts) {
    if (b->tile < 0 || (uint32_t)b->tile >= ts->tiles.len) return KLY_TILE_CELL_NONE;
    return kly_tile_cell((uint16_t)b->tile, kly_xform(b->rotation, b->mirror));
}

/* Loads (or creates) every zone the tile box reaches, so the tool edits
 * them all; false (with a toast) when one can't be edited. */
static bool reach_zones(EdBuild *b, const KlyTileset *ts, KlyCellBox box, ZoneList *out) {
    KlyEditor *ed = b->ed;
    KlyWorld *w = ed->zones.world;
    double cs[3];
    ed_world_cell_size_of(w, cs);
    KlyVec3 u = unit_of(ts);
    int32_t lo[3], hi[3];
    for (int a = 0; a < 3; a++) {
        double ua = a == 0 ? u.x : a == 1 ? u.y : u.z;
        lo[a] = (int32_t)floor((double)box.min[a] * ua / cs[a]);
        hi[a] = (int32_t)floor(((double)box.max[a] * ua - 1e-6) / cs[a]);
    }
    if ((int64_t)(hi[0] - lo[0] + 1) * (hi[1] - lo[1] + 1) * (hi[2] - lo[2] + 1) > 64) {
        ed_toast(ed, "A tool use reaches at most 64 cells of the world");
        return false;
    }
    for (int32_t y = lo[1]; y <= hi[1]; y++)
        for (int32_t z = lo[2]; z <= hi[2]; z++)
            for (int32_t x = lo[0]; x <= hi[0]; x++) {
                KlyDVec3 p = kly_dv3((x + 0.5) * cs[0], (y + 0.5) * cs[1], (z + 0.5) * cs[2]);
                KlyZoneKey k = ed_zones_edit_at(ed, p, true);
                if (!k) {
                    ed_toast(ed, "Tiles can't be edited in the cell (%d, %d, %d)", x, y, z);
                    return false;
                }
                zones_add(out, k);
            }
    return true;
}

const KlyTileset *ed_build_tileset(KlyEditor *ed, KlyWorld *w) {
    EdBuildWorld *s = ed->build ? world_state(ed->build, w) : NULL;
    return s ? &s->ets->ts : NULL;
}

typedef struct PlaceCtx {
    KlyTileBuild *build;
    KlyTileChanges *ch;
} PlaceCtx;

static void place_one(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    PlaceCtx *p = user;
    if (c.tile != KLY_TILE_NONE) kly_tile_place(p->build, x, y, z, layer, c, p->ch);
}

bool ed_build_place_grid(KlyEditor *ed, KlyWorld *w, const KlyTileGrid *grid) {
    EdBuild *b = ed->build;
    EdBuildWorld *s = b ? world_state(b, w) : NULL;
    KlyCellBox box;
    if (!s || !kly_tile_grid_bounds(grid, &box)) return false;
    KlyTileChanges ch = { 0 };
    PlaceCtx pc = { s->build, &ch };
    kly_tile_grid_visit(grid, box, place_one, &pc);
    if (kly_tile_changes_empty(&ch)) {
        kly_tile_changes_free(&ch);
        return true;
    }
    ZoneList zones = { 0 };
    changed_zones(w, &s->ets->ts, &ch, &zones);
    mark_zones(b, &zones);
    BuildCmd *cmd = KLY_NEW(BuildCmd);
    cmd->b = b;
    snprintf(cmd->world, sizeof cmd->world, "%s", s->key);
    cmd->ch = ch;
    cmd->zones = zones;
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = "Build: Generated tiles", .redo = cmd_redo, .undo = cmd_undo,
                                                   .free = cmd_free, .data = cmd });
    return true;
}

bool kly_editor_build_apply(KlyEditor *ed, KlyEditorBuildTool tool, KlyIVec3 a, KlyIVec3 c) {
    EdBuild *b = ed->build;
    if (!b || !ed->project) return false;
    EdBuildWorld *s = cur(b);
    if (!s) return false;
    const KlyTileset *ts = &s->ets->ts;
    bool box_tool = tool == KLY_BUILD_ROOM || tool == KLY_BUILD_LINE || tool == KLY_BUILD_REROLL || tool == KLY_BUILD_PAINT ||
                    tool == KLY_BUILD_ERASE;
    if (!box_tool) c = a;
    KlyCellBox box = kly_cell_box(KLY_MIN(a.x, c.x), KLY_MIN(a.y, c.y), KLY_MIN(a.z, c.z), KLY_MAX(a.x, c.x) + 1,
                                  KLY_MAX(a.y, c.y) + 1, KLY_MAX(a.z, c.z) + 1);
    if (tool == KLY_BUILD_ROOM) box.max[1] = KLY_MAX(box.max[1], box.min[1] + b->room_height);
    if (tool == KLY_BUILD_EYEDROP) {
        KlyTileCell v;
        KlyTileState st;
        bool ok = kly_tile_eyedrop(s->build, a.x, a.y, a.z, b->layer, &v, &st);
        if (ok) {
            b->tile = v.tile;
            b->rotation = v.xform & KLY_XFORM_ROT_MASK;
            b->mirror = (v.xform & KLY_XFORM_MIRROR) != 0;
            ed_toast(ed, "Picked %s (%s)", ts->tiles.data[v.tile].name, kly_tile_state_name(st));
        }
        return ok;
    }
    /* A room's ring of outside cells is saved too: its zones are reached. */
    KlyCellBox reach = box;
    if (tool == KLY_BUILD_ROOM) reach = kly_cell_box(box.min[0] - 1, box.min[1], box.min[2] - 1, box.max[0] + 1, box.max[1], box.max[2] + 1);
    ZoneList zones = { 0 };
    if (!reach_zones(b, ts, reach, &zones)) {
        kly_vec_free(&zones);
        return false;
    }
    s = cur(b); /* loading zones may have read sections into it */
    ts = &s->ets->ts;
    KlyTileChanges ch = { 0 };
    bool ok = true;
    switch (tool) {
    case KLY_BUILD_PAINT: kly_tile_paint(s->build, box, 1, &ch); break;
    case KLY_BUILD_ERASE: kly_tile_paint(s->build, box, 0, &ch); break;
    case KLY_BUILD_ROOM: ok = kly_tile_room_add(s->build, box, &ch) != 0; break;
    case KLY_BUILD_LINE: {
        int32_t pts[2][2] = { { a.x, a.z }, { c.x, c.z } };
        ok = kly_tile_line(s->build, (const int32_t(*)[2])pts, 2, a.y, &ch);
        break;
    }
    case KLY_BUILD_PLACE: ok = kly_tile_place(s->build, a.x, a.y, a.z, b->layer, selected_variant(b, ts), &ch); break;
    case KLY_BUILD_REMOVE: ok = kly_tile_remove(s->build, a.x, a.y, a.z, b->layer, &ch); break;
    case KLY_BUILD_PIN: ok = kly_tile_pin(s->build, a.x, a.y, a.z, b->layer, NULL, &ch); break;
    case KLY_BUILD_UNPIN: ok = kly_tile_unpin(s->build, a.x, a.y, a.z, b->layer, &ch); break;
    case KLY_BUILD_REROLL: kly_tile_reroll(s->build, box, kly_hash_combine(kly_tile_build_seed(s->build), ++b->rerolls), &ch); break;
    default: kly_vec_free(&zones); return false;
    }
    /* Auto mode: re-solve what the edit invalidated (manual never solves). */
    uint64_t t0 = kly_time_ns(); // determinism: solve timing shown in the status (presentation only)
    uint32_t before = ch.tiles.len;
    if (kly_tile_build_mode(s->build) == KLY_TILE_MODE_AUTO) kly_tile_build_solve(s->build, &ch);
    b->solve_ms = (double)(kly_time_ns() - t0) / 1e6; // determinism: presentation timing
    b->resolved = ch.tiles.len - before;
    if (kly_tile_changes_empty(&ch)) {
        kly_tile_changes_free(&ch);
        kly_vec_free(&zones);
        return ok;
    }
    /* Every zone the use reached or changed: one step marks them all. */
    changed_zones(ed->zones.world, ts, &ch, &zones);
    mark_zones(b, &zones);
    BuildCmd *cmd = KLY_NEW(BuildCmd);
    cmd->b = b;
    snprintf(cmd->world, sizeof cmd->world, "%s", s->key);
    cmd->ch = ch;
    cmd->zones = zones;
    char label[64];
    snprintf(label, sizeof label, "Build: %s", kly_editor_build_tool_name(tool));
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = label, .redo = cmd_redo, .undo = cmd_undo, .free = cmd_free, .data = cmd });
    return ok;
}

bool kly_editor_build_solve_queued(KlyEditor *ed) {
    EdBuild *b = ed->build;
    EdBuildWorld *w = b && ed->project ? cur(b) : NULL;
    if (!w || kly_tile_dirty_empty(kly_tile_build_dirty(w->build))) return false;
    KlyTileBuildMode mode = kly_tile_build_mode(w->build);
    SolveCmd *cmd = KLY_NEW(SolveCmd);
    kly_tile_build_queue_get(w->build, &cmd->before);
    kly_tile_build_set_mode(w->build, KLY_TILE_MODE_AUTO);
    uint64_t t0 = kly_time_ns(); // determinism: solve timing shown in the status (presentation only)
    bool ok = kly_tile_build_solve(w->build, &cmd->base.ch);
    b->solve_ms = (double)(kly_time_ns() - t0) / 1e6; // determinism: presentation timing
    b->resolved = cmd->base.ch.tiles.len;
    kly_tile_build_set_mode(w->build, mode);
    kly_tile_build_queue_get(w->build, &cmd->after);
    cmd->base.b = b;
    snprintf(cmd->base.world, sizeof cmd->base.world, "%s", w->key);
    changed_zones(ed->zones.world, &w->ets->ts, &cmd->base.ch, &cmd->base.zones);
    mark_zones(b, &cmd->base.zones);
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = "Build: Solve queued changes", .redo = solve_redo,
                                                   .undo = solve_undo, .free = solve_free, .data = cmd });
    return ok;
}

bool kly_editor_build_select_tile(KlyEditor *ed, const char *tile, uint32_t layer, uint32_t rotation, bool mirror) {
    EdBuild *b = ed->build;
    EdBuildWorld *s = b ? cur(b) : NULL;
    if (!s) return false;
    int32_t t = kly_tileset_find_tile(&s->ets->ts, tile);
    if (t < 0) return false;
    b->tile = t;
    b->layer = layer < KLY_TILE_LAYER_COUNT ? layer : s->ets->ts.tiles.data[t].layer;
    b->rotation = rotation & 3;
    b->mirror = mirror;
    return true;
}

/* The layer Place, Remove, Eyedrop, Pin and Unpin work on (the panel's
 * Layer). A picked tile on another layer gives way to the layer's first. */
bool kly_editor_build_set_layer(KlyEditor *ed, uint32_t layer) {
    EdBuild *b = ed->build;
    EdBuildWorld *s = b ? cur(b) : NULL;
    if (!s || layer >= KLY_TILE_LAYER_COUNT) return false;
    b->layer = layer;
    const KlyTileset *ts = &s->ets->ts;
    if (b->tile < 0 || (uint32_t)b->tile >= ts->tiles.len || ts->tiles.data[b->tile].layer != layer)
        b->tile = first_on_layer(ts, layer);
    return true;
}

void kly_editor_build_set_manual(KlyEditor *ed, bool manual) {
    EdBuild *b = ed->build;
    if (!b) return;
    b->manual = manual;
    kly_vec_foreach(EdBuildWorld *, s, &b->worlds)
        kly_tile_build_set_mode((*s)->build, manual ? KLY_TILE_MODE_MANUAL : KLY_TILE_MODE_AUTO);
}

void kly_editor_build_set_room_height(KlyEditor *ed, int32_t tiles) {
    if (ed->build) ed->build->room_height = KLY_CLAMP(tiles, 1, 8);
}

void kly_editor_build_set_level(KlyEditor *ed, int32_t y) {
    if (ed->build) ed->build->level = y;
}

bool kly_editor_build_set_tileset(KlyEditor *ed, const char *name) {
    EdBuild *b = ed->build;
    if (!b || !ed->zones.world) return false;
    if (name && name[0] && !tileset_find(b, name)) {
        ed_toast(ed, "No tileset \"%s\" in tilesets/", name);
        return false;
    }
    KlyEditorWorldDesc d;
    if (!kly_editor_world_desc(ed, ed_world_key_of(ed->zones.world), &d)) return false;
    char key[64], nm[128];
    snprintf(key, sizeof key, "%s", d.key);
    snprintf(nm, sizeof nm, "%s", d.name ? d.name : "");
    d.key = key;
    d.name = nm;
    if (strcmp(d.tileset ? d.tileset : "", name ? name : "") == 0) return true;
    d.tileset = name;
    return kly_editor_set_world(ed, key, &d);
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
    EdBuildWorld *w = b ? cur(b) : NULL;
    if (!w) return s;
    s.tiles = kly_tile_grid_count(w->grid);
    KlyCellBox all;
    if (kly_tile_grid_bounds(w->grid, &all)) {
        Counts k = { 0 };
        kly_tile_grid_visit(w->grid, all, count_states, &k);
        s.auto_tiles = k.a;
        s.pinned_tiles = k.p;
        s.manual_tiles = k.m;
    }
    s.dirty_cells = kly_tile_build_dirty(w->build)->cells.count;
    s.resolved_cells = b->resolved;
    uint32_t nc = 0, nf = 0;
    const KlyTileConflict *cs = kly_tile_build_conflicts(w->build, &nc);
    kly_tile_build_failures(w->build, &nf);
    s.conflicts = nc;
    for (uint32_t i = 0; i < nc; i++) s.override_conflicts += cs[i].cause == KLY_CAUSE_OVERRIDE;
    s.failures = nf;
    s.solve_ms = b->solve_ms;
    s.world_seed = kly_tile_build_seed(w->build);
    s.seed = kly_tile_build_stats(w->build).seed ? kly_tile_build_stats(w->build).seed : s.world_seed;
    s.rooms = kly_tile_room_count(w->build);
    s.kept_aside = w->orphans.len;
    s.spawns_drawn = b->spawns_drawn;
    s.manual_mode = kly_tile_build_mode(w->build) == KLY_TILE_MODE_MANUAL;
    snprintf(s.tileset, sizeof s.tileset, "%s", w->ets->ts.name ? w->ets->ts.name : "");
    s.layer = b->layer;
    s.builtin_tileset = w->ets->rel[0] == 0;
    return s;
}

/* ---- scene and overlay ---- */

typedef struct SceneCtx {
    EdBuild *b;
    const KlyTileset *ts;
    EdScene *s;
    KlyVec3 origin; /* active origin (metres, global) */
} SceneCtx;

/* A solved tile: its kit mesh (placed like the runtime places it: on the
 * cell's floor, centred in X and Z, rotated and mirrored by the cell's
 * transform), with the old coloured box as the proxy when the mesh isn't
 * cooked. */
static void add_tile_box(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    SceneCtx *sc = user;
    KlyVec3 u = unit_of(sc->ts);
    KlyVec3 p = kly_v3(((float)x + 0.5f) * u.x - sc->origin.x, ((float)y + 0.5f) * u.y - sc->origin.y,
                       ((float)z + 0.5f) * u.z - sc->origin.z);
    const KlyTileDef *d = &sc->ts->tiles.data[c.tile];
    if (!d->mesh) return; /* air / outside markers: nothing to show */
    float shrink = layer == 0 ? 0.94f : 0.55f;
    KlyVec3 s = kly_v3_scale(u, shrink);
    if (d->tags & kly_tileset_tag_bit(sc->ts, "floor")) s.y = u.y * 0.1f, p.y -= u.y * 0.45f;
    if (d->tags & kly_tileset_tag_bit(sc->ts, "ceiling")) s.y = u.y * 0.1f, p.y += u.y * 0.45f;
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

static KlyCellBox view_box(EdBuild *b, const KlyTileset *ts) {
    return kly_cell_box_expand(zone_cells(b, b->ed->zones.active, unit_of(ts)), 8);
}

void ed_build_scene(KlyEditor *ed, EdScene *scene) {
    EdBuild *b = ed->build;
    EdBuildWorld *w = b ? cur(b) : NULL;
    if (!w || !kly_tile_grid_count(w->grid)) return;
    KlyDVec3 o = ed_active_origin(ed);
    SceneCtx sc = { b, &w->ets->ts, scene, kly_v3((float)o.x, (float)o.y, (float)o.z) };
    EdSceneZone z = { .key = ed->zones.active ^ 0x7113ed17ull, .tier = KLY_EDITOR_TIER_ACTIVE, .first_box = scene->boxes.len,
                      .first_mesh = scene->meshes.len };
    kly_tile_grid_visit(w->grid, view_box(b, &w->ets->ts), add_tile_box, &sc);
    z.box_count = scene->boxes.len - z.first_box;
    z.mesh_count = scene->meshes.len - z.first_mesh;
    if (z.box_count || z.mesh_count) kly_vec_push(&scene->zones, z);
}

static KlyVec3 cell_local(EdBuild *b, const KlyTileset *ts, KlyIVec3 c) {
    KlyDVec3 o = ed_active_origin(b->ed);
    KlyVec3 u = unit_of(ts);
    return kly_v3((float)((double)c.x * u.x - o.x), (float)((double)c.y * u.y - o.y), (float)((double)c.z * u.z - o.z));
}

static void cell_outline(EdBuild *b, const KlyTileset *ts, ImDrawList *dl, KlyIVec3 c, ImU32 col, float thick) {
    KlyVec3 u = unit_of(ts), p = cell_local(b, ts, c);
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
    const KlyTileset *ts;
    ImDrawList *dl;
    ImU32 pinned, manual, spawn;
    uint32_t spawns;
} OvCtx;
static void ov_tile(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    OvCtx *o = user;
    (void)layer;
    KlyTileState st = kly_tile_cell_state(c);
    if (st == KLY_TILE_STATE_PINNED) cell_outline(o->b, o->ts, o->dl, kly_iv3(x, y, z), o->pinned, 2.0f);
    else if (st == KLY_TILE_STATE_MANUAL) cell_outline(o->b, o->ts, o->dl, kly_iv3(x, y, z), o->manual, 2.0f);
}

/* What a tile's spawn brings, placed as the runtime places it
 * (runtime_loader.c, spawn_tile): the box of its collider (a small cube
 * without one), turned and mirrored with the tile; world metres. */
static bool spawn_box(const KlyTileset *ts, int32_t x, int32_t y, int32_t z, KlyTileCell c, KlyVec3 *center, KlyQuat *rot,
                      KlyVec3 *half) {
    if (c.tile >= ts->tiles.len || !ts->tiles.data[c.tile].spawn) return false;
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (!kly_kdl_parse(&doc, kly_str(ts->tiles.data[c.tile].spawn)) || !doc.root.first_child) {
        kly_kdl_free(&doc);
        return false;
    }
    const KlyKdlNode *n = doc.root.first_child;
    float off[3] = { 0, 0, 0 };
    const KlyKdlNode *on = kly_kdl_child(n, "offset");
    for (uint32_t i = 0; on && i < 3; i++) off[i] = (float)kly_kdl_as_float(kly_kdl_get_arg(on, i), 0);
    *half = kly_v3(0.25f, 0.25f, 0.25f);
    const KlyKdlNode *col = kly_kdl_child(n, "KlyCollider");
    const KlyKdlNode *he = col ? kly_kdl_child(col, "half_extents") : NULL;
    if (he)
        *half = kly_v3((float)kly_kdl_as_float(kly_kdl_get_arg(he, 0), 0.25), (float)kly_kdl_as_float(kly_kdl_get_arg(he, 1), 0.25),
                       (float)kly_kdl_as_float(kly_kdl_get_arg(he, 2), 0.25));
    kly_kdl_free(&doc);
    const double *g = ts->grid;
    uint8_t xf = c.xform & KLY_XFORM_MASK;
    *rot = kly_quat_axis_angle(kly_v3(0, 1, 0), (float)(xf & KLY_XFORM_ROT_MASK) * (KLY_PI * 0.5f));
    if (xf & KLY_XFORM_MIRROR) off[0] = -off[0];
    KlyVec3 base = kly_v3((float)((x + 0.5) * g[0]), (float)(y * g[1]), (float)((z + 0.5) * g[2]));
    *center = kly_v3_add(base, kly_quat_rotate(*rot, kly_v3(off[0], off[1], off[2])));
    return true;
}

static void ov_spawn(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    OvCtx *o = user;
    (void)layer;
    KlyVec3 ctr, h;
    KlyQuat q;
    if (!spawn_box(o->ts, x, y, z, c, &ctr, &q, &h)) return;
    KlyDVec3 org = ed_active_origin(o->b->ed);
    ctr = kly_v3((float)(ctr.x - org.x), (float)(ctr.y - org.y), (float)(ctr.z - org.z));
    ImVec2 s[8];
    for (int i = 0; i < 8; i++) {
        KlyVec3 corner = kly_v3(i & 1 ? h.x : -h.x, i & 2 ? h.y : -h.y, i & 4 ? h.z : -h.z);
        float sx, sy;
        if (!ed_viewport_project(o->b->ed, kly_v3_add(ctr, kly_quat_rotate(q, corner)), &sx, &sy)) return;
        s[i] = ed_v2(sx, sy);
    }
    static const int e[12][2] = { { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 }, { 0, 2 }, { 1, 3 },
                                  { 4, 6 }, { 5, 7 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } };
    for (int i = 0; i < 12; i++) ImDrawList_AddLine(o->dl, s[e[i][0]], s[e[i][1]], o->spawn, 2.0f);
    o->spawns++;
}

void ed_build_overlay(KlyEditor *ed, void *draw_list) {
    EdBuild *b = ed->build;
    EdBuildWorld *w = b ? cur(b) : NULL;
    if (!w) return;
    const KlyTileset *ts = &w->ets->ts;
    ImDrawList *dl = draw_list;
    const EdTheme *t = ed->light ? &ed->theme_light : &ed->theme_dark;
    OvCtx oc = { b, ts, dl, ed_rgba(0x6fa8dcff), ed_rgba(t->colors[ED_COL_EDGE_OVERRIDE]), ed_rgba(t->colors[ED_COL_SUCCESS]), 0 };
    /* What tile spawns bring (door boxes): always drawn, so doors are never invisible. */
    bool any_spawn = false;
    kly_vec_foreach(const KlyTileDef, d, &ts->tiles) any_spawn |= d->spawn != NULL;
    if (any_spawn) kly_tile_grid_visit(w->grid, view_box(b, ts), ov_spawn, &oc);
    b->spawns_drawn = oc.spawns;
    bool panel_open = kly_editor_panel_open(ed, "Build");
    if (!panel_open && b->tool == TOOL_NONE) return;
    /* Tile states (pinned / manual) on the active zone's grid. */
    kly_tile_grid_visit(w->grid, zone_cells(b, ed->zones.active, unit_of(ts)), ov_tile, &oc);
    /* Dirty regions queued for the next solve. */
    kly_vec_clear(&b->dirty_boxes);
    kly_tile_dirty_regions(kly_tile_build_dirty(w->build), 0, (void *)&b->dirty_boxes);
    kly_vec_foreach(KlyCellBox, r, &b->dirty_boxes)
        for (int x = r->min[0]; x < r->max[0] && x < r->min[0] + 64; x++)
            for (int z = r->min[2]; z < r->max[2] && z < r->min[2] + 64; z++)
                cell_outline(b, ts, dl, kly_iv3(x, r->min[1], z), ed_alpha(ed_rgba(t->colors[ED_COL_WARNING]), 0.7f), 1.0f);
    /* Conflicts and failures. */
    uint32_t nc = 0, nf = 0;
    const KlyTileConflict *cs = kly_tile_build_conflicts(w->build, &nc);
    for (uint32_t i = 0; i < nc; i++)
        cell_outline(b, ts, dl, cs[i].cell,
                     ed_rgba(cs[i].cause == KLY_CAUSE_OVERRIDE ? t->colors[ED_COL_EDGE_OVERRIDE] : t->colors[ED_COL_ERROR]), 3.0f);
    const KlyWfcFailure *fs = kly_tile_build_failures(w->build, &nf);
    for (uint32_t i = 0; i < nf; i++) cell_outline(b, ts, dl, fs[i].cell, ed_rgba(t->colors[ED_COL_ERROR]), 3.0f);
    /* Hovered cell and drag preview. */
    if (b->hover_valid && b->tool != TOOL_NONE) {
        ImU32 acc = ed_rgba(t->colors[ED_COL_ACCENT]);
        if (b->dragging) {
            for (int x = KLY_MIN(b->drag_start.x, b->hover.x); x <= KLY_MAX(b->drag_start.x, b->hover.x); x++)
                for (int z = KLY_MIN(b->drag_start.z, b->hover.z); z <= KLY_MAX(b->drag_start.z, b->hover.z); z++)
                    cell_outline(b, ts, dl, kly_iv3(x, b->level, z), acc, 1.5f);
        } else {
            cell_outline(b, ts, dl, b->hover, acc, 2.0f);
        }
    }
}

bool ed_build_viewport_input(KlyEditor *ed, KlyVec3 origin, KlyVec3 dir, bool pressed, bool down, bool released) {
    EdBuild *b = ed->build;
    if (!b || b->tool == TOOL_NONE) return false;
    EdBuildWorld *w = cur(b);
    if (!w) return false;
    KlyVec3 u = unit_of(&w->ets->ts);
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
    EdBuildWorld *w = b ? cur(b) : NULL;
    if (!w) {
        kui_text_dim("Open a project and a world to build with tiles.");
        return;
    }
    const KlyTileset *ts = &w->ets->ts;
    /* The world's tileset (World Settings' too; undoable). */
    kui_text_dim(KUI_ICON_LAYERS " Tileset");
    igSameLine(0, -1);
    igSetNextItemWidth(170);
    const char *named = ed_world_tileset_of(ed->zones.world);
    char shown[160];
    snprintf(shown, sizeof shown, "%s%s", ts->name ? ts->name : "(none)",
             named && tileset_find(b, named) ? "" : w->ets->rel[0] ? " (first)" : " (built in)");
    if (igBeginCombo("##tileset", shown, 0)) {
        kly_vec_foreach(EdTileset *, e, &b->tilesets) {
            char lab[300];
            snprintf(lab, sizeof lab, "%s##%s", (*e)->ts.name, (*e)->rel);
            if (igSelectable_Bool(lab, *e == w->ets, 0, ed_v2(0, 0))) kly_editor_build_set_tileset(ed, (*e)->ts.name);
            char an[160];
            snprintf(an, sizeof an, "build.tileset.%s", (*e)->ts.name);
            ed_kui_anchor(an);
        }
        if (!b->tilesets.len) kui_text_dim("No .ktiles in tilesets/ (the built-in kit is used)");
        igEndCombo();
    }
    ed_kui_anchor("build.tileset");
    igSameLine(0, 4);
    if (w->ets->rel[0]) {
        if (kui_icon_button(KUI_ICON_PEN, "Edit this tileset (Tileset panel)", false)) {
            kly_editor_open_tileset(ed, ts->name);
            kly_editor_show_panel(ed, "Tileset", true);
        }
    } else { /* the built-in kit has no file to edit */
        igBeginDisabled(true);
        kui_icon_button(KUI_ICON_PEN, "The built-in kit can't be edited: Tileset > New with Interior kit makes an editable copy "
                                      "in tilesets/",
                        false);
        igEndDisabled();
    }
    ed_kui_anchor("build.edit_tileset");
    igSameLine(0, 16);
    bool manual = kly_tile_build_mode(w->build) == KLY_TILE_MODE_MANUAL;
    if (kui_radio("Auto", !manual)) kly_editor_build_set_manual(ed, false);
    igSameLine(0, -1);
    if (kui_radio("Manual", manual)) kly_editor_build_set_manual(ed, true);
    kui_tooltip("Manual mode never runs the solver");
    /* Tools. */
    static const char *icons[KLY_BUILD_TOOL_COUNT] = { KUI_ICON_BRUSH, KUI_ICON_ERASER, KUI_ICON_ROOM, KUI_ICON_LINE,
                                                       KUI_ICON_PLUS, KUI_ICON_TRASH, KUI_ICON_EYEDROPPER, KUI_ICON_PIN,
                                                       KUI_ICON_UNLOCK, KUI_ICON_DICE };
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
    /* The layer the cell tools act on (Place, Remove, Eyedrop, Pin, Unpin). */
    static const char *layers[] = { "Structure", "Opening", "Trim", "Decor" };
    igSameLine(0, 8);
    igSetNextItemWidth(100);
    if (igBeginCombo("Layer", layers[b->layer < KLY_TILE_LAYER_COUNT ? b->layer : 0], 0)) {
        for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; l++) {
            if (igSelectable_Bool(layers[l], b->layer == l, 0, ed_v2(0, 0))) kly_editor_build_set_layer(ed, l);
            char an[48];
            snprintf(an, sizeof an, "build.layer.%s", layers[l]);
            ed_kui_anchor(an);
        }
        igEndCombo();
    }
    ed_kui_anchor("build.layer");
    kui_tooltip("The layer Place, Remove, Eyedrop, Pin and Unpin work on; picking a tile in the palette picks its layer");
    /* Tile palette for placement. */
    igBeginChild_Str("##palette", ed_v2(igGetContentRegionAvail().x * 0.45f, 0), ImGuiChildFlags_Borders, 0);
    for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; l++) {
        bool any = false;
        kly_vec_foreach(KlyTileDef, d, &ts->tiles) any |= d->layer == l;
        if (!any) continue;
        kui_text_dim("%s", layers[l]);
        for (uint32_t i = 0; i < ts->tiles.len; i++) {
            const KlyTileDef *d = &ts->tiles.data[i];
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
        kui_prop_readonly("Rooms", "%u", s.rooms);
        kui_prop_readonly("Dirty cells", "%u", s.dirty_cells);
        kui_prop_readonly("Last re-solve", "%u cells in %.2f ms", s.resolved_cells, s.solve_ms);
        kui_prop_readonly("World seed", "%llu", (unsigned long long)s.world_seed);
        kui_tooltip("Solves use the world's seed (World Settings), like the runtime's generators");
        kui_prop_readonly("Last solve seed", "%llu", (unsigned long long)s.seed);
        kui_prop_readonly("Conflicts", "%u (%u from overrides)", s.conflicts, s.override_conflicts);
        kui_prop_readonly("Failed cells", "%u", s.failures);
        if (s.kept_aside) kui_prop_readonly("Kept aside", "%u tiles this tileset lacks", s.kept_aside);
        kui_props_end();
    }
    if (s.manual_mode && s.dirty_cells && kui_button("Solve queued changes")) kly_editor_build_solve_queued(ed);
    kui_tooltip("Solves what manual mode queued, as one step you can undo");
    igEndChild();
}

/* ---- tilesets for the Tileset panel and World Settings ---- */

uint32_t ed_build_tileset_count(KlyEditor *ed) { return ed->build ? ed->build->tilesets.len : 0; }

const KlyTileset *ed_build_tileset_at(KlyEditor *ed, uint32_t i, const char **rel) {
    EdBuild *b = ed->build;
    if (!b || i >= b->tilesets.len) return NULL;
    if (rel) *rel = b->tilesets.data[i]->rel;
    return &b->tilesets.data[i]->ts;
}

const KlyTileset *ed_build_tileset_named(KlyEditor *ed, const char *name, const char **rel) {
    EdTileset *t = ed->build ? tileset_find(ed->build, name) : NULL;
    if (t && rel) *rel = t->rel;
    return t ? &t->ts : NULL;
}

static bool tileset_unsaved(EdTileset *t) {
    KlyStrBuf now = { 0 };
    canonical(&t->ts, &now);
    bool d = now.len != t->saved.len || memcmp(now.data, t->saved.data, now.len) != 0;
    kly_sb_free(&now);
    return d;
}

bool ed_build_tileset_unsaved(KlyEditor *ed, const char *name) {
    EdTileset *t = ed->build ? tileset_find(ed->build, name) : NULL;
    return t && tileset_unsaved(t);
}

uint32_t ed_build_tilesets_unsaved(KlyEditor *ed, KlyStrBuf *names) {
    uint32_t n = 0;
    if (!ed->build) return 0;
    kly_vec_foreach(EdTileset *, t, &ed->build->tilesets) {
        if (!tileset_unsaved(*t)) continue;
        if (names) {
            if (names->len) kly_sb_append_char(names, '\n');
            kly_sb_append_c(names, (*t)->rel);
        }
        n++;
    }
    return n;
}

bool ed_build_tilesets_save(KlyEditor *ed) {
    bool ok = true;
    if (!ed->build) return true;
    kly_vec_foreach(EdTileset *, t, &ed->build->tilesets) {
        if (!tileset_unsaved(*t)) continue;
        KlyStrBuf now = { 0 }, abs = { 0 };
        canonical(&(*t)->ts, &now);
        kly_path_join(&abs, ed->root, (*t)->rel);
        if (ed_files_write(ed, kly_sb_cstr(&abs), now.data, now.len, NULL)) {
            kly_sb_clear(&(*t)->saved);
            kly_sb_append(&(*t)->saved, kly_sb_str(&now));
        } else {
            ok = false;
        }
        kly_sb_free(&now);
        kly_sb_free(&abs);
    }
    return ok;
}

/* A tileset file added to tilesets/ (New Tileset, import): loaded now. */
bool ed_build_tileset_added(KlyEditor *ed, const char *rel, char *err, size_t cap) {
    EdBuild *b = ed->build;
    if (!b) return false;
    KlyStrBuf e = { 0 };
    EdTileset *t = tileset_read(b, rel, &e);
    bool ok = t != NULL;
    if (!t) {
        snprintf(err, cap, "%s", kly_sb_cstr(&e));
    } else if (tileset_find(b, t->ts.name)) {
        snprintf(err, cap, "a tileset named \"%s\" is already loaded", t->ts.name);
        tileset_free(t);
        ok = false;
    } else {
        tileset_insert(b, t);
    }
    kly_sb_free(&e);
    return ok;
}

/* Replaces a definition: the worlds solving with it follow (snapshots by
 * name, so a renamed tile keeps its place). */
static void tileset_apply(EdBuild *b, EdTileset *ets, KlyTileset *def) {
    KlyVec(Snap) snaps = { 0 };
    kly_vec_foreach(EdBuildWorld *, s, &b->worlds) {
        Snap sn = { 0 };
        if ((*s)->ets == ets) snap_take(*s, &sn);
        kly_vec_push(&snaps, sn);
    }
    kly_tileset_free(&ets->ts);
    ets->ts = *def;
    for (uint32_t i = 0; i < b->worlds.len; i++) {
        if (b->worlds.data[i]->ets == ets) snap_restore(b, b->worlds.data[i], ets, &snaps.data[i], true);
        snap_free(&snaps.data[i]);
    }
    kly_vec_free(&snaps);
    if (b->tile >= 0 && (uint32_t)b->tile >= ets->ts.tiles.len) b->tile = first_on_layer(&ets->ts, b->layer);
}

typedef struct WorldChanges {
    char world[64];
    KlyTileChanges ch;
    ZoneList zones;
} WorldChanges;

typedef struct TsCmd {
    EdBuild *b;
    char name[128];
    char *before, *after;
    KlyVec(WorldChanges) worlds;
} TsCmd;

static bool tileset_apply_text(EdBuild *b, const char *name, const char *text) {
    EdTileset *ets = tileset_find(b, name);
    if (!ets) return false;
    KlyTileset def;
    KlyTilesetError e = { 0 };
    if (!kly_tileset_parse(&def, kly_str(text), &e)) {
        kly_tileset_free(&def);
        return false;
    }
    tileset_apply(b, ets, &def);
    return true;
}

static void ts_undo(void *d) {
    TsCmd *c = d;
    for (uint32_t i = c->worlds.len; i-- > 0;) {
        WorldChanges *w = &c->worlds.data[i];
        EdBuildWorld *s = cmd_world(c->b, w->world);
        if (s) kly_tile_changes_undo(s->build, &w->ch);
        mark_zones(c->b, &w->zones);
    }
    tileset_apply_text(c->b, c->name, c->before);
}
static void ts_redo(void *d) {
    TsCmd *c = d;
    tileset_apply_text(c->b, c->name, c->after);
    kly_vec_foreach(WorldChanges, w, &c->worlds) {
        EdBuildWorld *s = cmd_world(c->b, w->world);
        if (s) kly_tile_changes_redo(s->build, &w->ch);
        mark_zones(c->b, &w->zones);
    }
}
static void ts_free(void *d) {
    TsCmd *c = d;
    kly_free(c->before);
    kly_free(c->after);
    kly_vec_foreach(WorldChanges, w, &c->worlds) {
        kly_tile_changes_free(&w->ch);
        kly_vec_free(&w->zones);
    }
    kly_vec_free(&c->worlds);
    kly_free(c);
}

bool ed_build_tileset_commit(KlyEditor *ed, const char *name, const KlyTileset *def, const char *label, char *err, size_t cap) {
    EdBuild *b = ed->build;
    EdTileset *ets = b ? tileset_find(b, name) : NULL;
    if (!ets) {
        snprintf(err, cap, "no tileset \"%s\"", name ? name : "");
        return false;
    }
    /* Through the text, which is what the file will hold. */
    KlyStrBuf before = { 0 }, after = { 0 };
    canonical(&ets->ts, &before);
    kly_tileset_write(def, &after);
    KlyTileset nts;
    KlyTilesetError e = { 0 };
    bool ok = kly_tileset_parse(&nts, kly_sb_str(&after), &e);
    if (!ok) {
        if (e.line) snprintf(err, cap, "line %u: %s", e.line, e.msg);
        else snprintf(err, cap, "%s", e.msg);
    } else if (!nts.name || strcmp(nts.name, name) != 0) {
        snprintf(err, cap, "a tileset keeps its name (worlds and zones name it)");
        ok = false;
    }
    if (ok) canonical(&nts, &after);
    if (!ok || (after.len == before.len && memcmp(after.data, before.data, after.len) == 0)) {
        kly_tileset_free(&nts);
        kly_sb_free(&before);
        kly_sb_free(&after);
        return ok;
    }
    tileset_apply(b, ets, &nts);
    /* Live: in Auto mode the tiles the new rules break are solved again. */
    TsCmd *c = KLY_NEW(TsCmd);
    c->b = b;
    snprintf(c->name, sizeof c->name, "%s", name);
    c->before = kly_strdup(kly_sb_cstr(&before));
    c->after = kly_strdup(kly_sb_cstr(&after));
    kly_vec_foreach(EdBuildWorld *, s, &b->worlds) {
        if ((*s)->ets != ets) continue;
        KlyWorld *w = world_by_key(b, (*s)->key);
        WorldChanges wc = { 0 };
        snprintf(wc.world, sizeof wc.world, "%s", (*s)->key);
        KlyCellBox all;
        if (kly_tile_build_mode((*s)->build) == KLY_TILE_MODE_AUTO && kly_tile_grid_bounds((*s)->grid, &all)) {
            kly_tile_build_recheck((*s)->build, all);
            kly_tile_build_solve((*s)->build, &wc.ch);
        }
        if (w) changed_zones(w, &ets->ts, &wc.ch, &wc.zones);
        mark_zones(b, &wc.zones);
        kly_vec_push(&c->worlds, wc);
    }
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = label ? label : "Edit tileset", .redo = ts_redo, .undo = ts_undo,
                                                   .free = ts_free, .data = c });
    kly_sb_free(&before);
    kly_sb_free(&after);
    return true;
}
