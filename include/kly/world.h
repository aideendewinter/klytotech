/* Klytotech — worlds, zones, the neighbour graph and project files.
 *
 * A project holds any number of worlds. A world is a 3D grid of cells
 * (power-of-two size per axis, default 128 x 64 x 128 m, Y up); a zone is a
 * set of face-connected cells. Key rules:
 *
 * - Identity. A world has an immutable key ("Main") and a display name. A
 *   zone's location ID names its anchor cell, the lowest X, then Y, then Z
 *   cell at creation: "x+0003.y-0001.z+0000", fully qualified
 *   "w:Main/x+0003.y-0001.z+0000". The anchor never changes: adding cells
 *   below it, or removing the anchor cell itself, keeps the ID (and the zone
 *   origin, the anchor cell's minimum corner). A released anchor cell stays
 *   reserved: no new zone can be anchored there. Merging keeps the absorbed
 *   zone's ID as an alias of the survivor. KlyZoneKey is kly_hash_str of the
 *   fully-qualified ID and never changes; zone entities carry it as GUID.
 * - Cells that were never edited have no zone, no file and cost nothing.
 *   Such a cell still acts as an "implicit" single-cell zone for the active
 *   zone and entity membership (KlyZoneRef.implicit), so climbing through
 *   empty sky is free.
 * - Cell coordinates are limited to +/- KLY_CELL_COORD_MAX so a cell packs
 *   into 64 bits (O(1) cell -> zone lookup through a hash map). Location ID
 *   text itself accepts any int32.
 * - The neighbour graph is directed. Effective edges of a zone are its
 *   spatial neighbours (26 directions, Full) with authored edges applied on
 *   top (an authored edge to a spatial neighbour is an override, to anything
 *   else an explicit edge, in any world), plus portal edges, which always
 *   apply (the effective level is the higher of the two). Only authored edges
 *   are saved. Queries return edges sorted by target key.
 * - Every function that takes a KlyZoneKey also accepts an alias.
 * - Files are KDL, written deterministically (sorted by location ID), read
 *   with "file:line: message" errors.
 *
 * Coordinates: entity transforms are zone-local floats relative to the zone
 * origin. A KlyGlobalPos is an int32 cell plus a float offset inside it,
 * converted to double only when needed. Because cell sizes are powers of
 * two, offsets between zone origins are exact in float. */
#ifndef KLY_WORLD_H
#define KLY_WORLD_H

#include "base.h"
#include "ecs.h"
#include "fs.h"
#include "kdl.h"
#include "math.h"
#include "mem.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyProject KlyProject;
typedef struct KlyWorld KlyWorld;
typedef uint64_t KlyZoneKey;

#define KLY_WORLD_KEY_MAX 32            /* characters, [A-Za-z][A-Za-z0-9_-]* */
#define KLY_ZONE_ID_MAX 40              /* buffer for "x+...y+...z+..." + NUL */
#define KLY_ZONE_FQID_MAX (KLY_ZONE_ID_MAX + KLY_WORLD_KEY_MAX + 4)
#define KLY_CELL_COORD_MAX ((1 << 20) - 1)
#define KLY_ZONE_HYSTERESIS_M 2.0f

/* ---- reading from job threads -------------------------------------------
 * World and zone data belong to the main thread, which may edit them while
 * the game runs (the editor's zone tools, implicit zone entities made on
 * demand). Another thread reading zone tables, cells, anchors or generator
 * state brackets the reads with the project's reader lock; the mutators
 * below (zone create/destroy, cell edits, merges, names, overlaps,
 * generators, implicit zone entities) take it exclusively, so they wait for
 * readers to leave and readers wait for an edit in progress. Hold it only
 * around the reads, never across long work, and copy out what is needed
 * (kly_world_zone_cells returns internal storage, valid only while held).
 * The main thread needs no lock to read; readers may nest.
 *
 * Authored and portal edges are covered the same way (their mutators take
 * the lock). World extras and the project's link extras are edited
 * directly by their owners: an edit of them brackets itself with
 * kly_project_write_lock / unlock (exclusive; nests, and the writing thread
 * may read under it), so job threads (zone generators read their
 * parameters there) never see a half-edited document. */
void kly_world_read_lock(KlyWorld *w);
void kly_world_read_unlock(KlyWorld *w);
void kly_project_write_lock(KlyProject *p);
void kly_project_write_unlock(KlyProject *p);

/* ---- location IDs ------------------------------------------------------ */

/* Formats "x+0003.y-0001.z+0000": sign always, at least 4 digits. */
void kly_zone_id_format(KlyIVec3 anchor, char *buf, size_t cap);
/* Parses the canonical form only (rejects missing signs, "-0000", fewer
 * than 4 digits, needless leading zeros, overflow and trailing text), so
 * every ID has exactly one spelling and one key. */
bool kly_zone_id_parse(KlyStr s, KlyIVec3 *out);
void kly_zone_fqid_format(const char *world_key, KlyIVec3 anchor, char *buf, size_t cap);
/* "w:<key>/<id>". world_key points into s. */
bool kly_zone_fqid_parse(KlyStr s, KlyStr *world_key, KlyIVec3 *anchor);
bool kly_world_key_valid(KlyStr key);
KlyZoneKey kly_zone_key(const char *world_key, KlyIVec3 anchor);
/* Key of a fully-qualified ID string; 0 if malformed. */
KlyZoneKey kly_zone_key_parse(KlyStr fqid);
/* GUID of a world's entity: kly_hash_str("w:<key>"). */
uint64_t kly_world_guid(const char *world_key);

/* ---- project ----------------------------------------------------------- */

typedef struct KlyProjectDesc {
    const char *name;
    const char *version;      /* default "0.1.0" */
    /* Optional. When set, worlds and zones get entities (GUID = world guid /
     * zone key, zones carry (InWorld, world)) and merges move (InZone, z). */
    KlyEcs *ecs;
} KlyProjectDesc;

KlyProject *kly_project_create(const KlyProjectDesc *desc);
void kly_project_destroy(KlyProject *p);
const char *kly_project_name(const KlyProject *p);
/* The project's title (`project "<title>"` in project.kproj; the folder
 * name stays). Empty or NULL = "Untitled". */
void kly_project_set_name(KlyProject *p, const char *name);
const char *kly_project_version(const KlyProject *p);
void kly_project_set_version(KlyProject *p, const char *version);
KlyEcs *kly_project_ecs(const KlyProject *p);

/* Game module names listed in the project file, in order. */
void kly_project_add_module(KlyProject *p, const char *name);
uint32_t kly_project_module_count(const KlyProject *p);
const char *kly_project_module(const KlyProject *p, uint32_t i);
bool kly_project_remove_module(KlyProject *p, uint32_t i);
/* Renames module i (false: out of range, empty, or another module's name). */
bool kly_project_set_module(KlyProject *p, uint32_t i, const char *name);
bool kly_project_move_module(KlyProject *p, uint32_t from, uint32_t to);

/* Project-level content permissions (`content nudity=#true young-ages=#true
 * underwear=#true` in project.kproj, written only when one is set). All
 * default to off: nudity is never available unless the project allows it,
 * character ages below the adult range exist only when the project
 * enables them, and bodies without anatomy are a smooth surface unless
 * the project dresses them in underwear (briefs, and a top for characters
 * with KlyCharacter.cover_top; kly/character.h, KlyCharGates.cover). */
typedef struct KlyProjectContent {
    bool nudity;
    bool young_ages;
    bool underwear;
} KlyProjectContent;
void kly_project_set_content(KlyProject *p, KlyProjectContent c);
KlyProjectContent kly_project_content(const KlyProject *p);

/* How the game streams its zones (`streaming prediction=1.5 ...` in
 * project.kproj, written only with values that differ from the engine's
 * defaults). Zero means the engine's default for each field
 * (KlyStreamDesc): 2 s of look-ahead, 2048 m of LOD distance, 1 m of HLOD
 * error at level 0, 2 px of screen error, a 0.25 s cross-fade, 4 loads in
 * flight, no byte budgets. A negative prediction turns look-ahead off and a
 * negative fade makes transitions instant. */
typedef struct KlyProjectStreaming {
    float prediction_s;
    float view_distance_m;
    float hlod_error_m;
    float sse_threshold_px;
    float fade_s;
    uint32_t max_inflight;
    uint32_t budget_full_mb, budget_prefetch_mb, budget_lod_mb; /* MiB per tier, 0 = unlimited */
} KlyProjectStreaming;
/* False (nothing changed) when a value is out of range: prediction up to
 * 30 s, distances up to 1e6 m, error 0.01..1000 m, 0.1..100 px, fade up to
 * 10 s, up to 64 loads, budgets up to 1 TiB. */
bool kly_project_set_streaming(KlyProject *p, const KlyProjectStreaming *s);
KlyProjectStreaming kly_project_streaming(const KlyProject *p);

/* Start zone (the editor's initial active zone). 0 = none. */
void kly_project_set_start_zone(KlyProject *p, KlyZoneKey zone);
KlyZoneKey kly_project_start_zone(const KlyProject *p);

/* The player's character: a .kchar asset GUID (`player character=<guid>`
 * in project.kproj), which the runtime puts on the player it spawns
 * (KlyCharacterAsset); 0 = none. */
void kly_project_set_player_character(KlyProject *p, uint64_t guid);
uint64_t kly_project_player_character(const KlyProject *p);

/* Top-level project.kproj nodes this module doesn't use, kept as read and
 * written back after its own (other modules' and tools' settings). */
KlyKdlDoc *kly_project_extras(KlyProject *p);
/* Replaces the extras node `name` by a copy of node (NULL removes it). */
void kly_project_extras_set(KlyProject *p, const char *name, const KlyKdlNode *node);

/* ---- worlds ------------------------------------------------------------ */

typedef struct KlyWorldDesc {
    const char *key;          /* required, immutable */
    const char *display_name; /* default = key */
    KlyIVec3 cell_size;       /* metres, powers of two; 0 = default 128 x 64 x 128 */
    float overlap_m;          /* 0 = default 16 m, < 0 = none; at most half the smallest cell side */
    uint64_t seed;
    uint32_t hlod_levels;     /* highest HLOD level (levels 0..n); 0 = default 4, max 16 */
} KlyWorldDesc;

/* Returns NULL (and logs) on an invalid desc or duplicate key. */
KlyWorld *kly_project_world_create(KlyProject *p, const KlyWorldDesc *desc);
KlyWorld *kly_project_world(const KlyProject *p, const char *key);
uint32_t kly_project_world_count(const KlyProject *p);
KlyWorld *kly_project_world_at(const KlyProject *p, uint32_t i); /* creation order */
/* Removes a world from the project: its zones (and their entities), its
 * pair, edges and portal edges of other worlds' zones into it, and the
 * start zone when it is in it. Files are the caller's business. */
bool kly_project_world_remove(KlyProject *p, const char *key);
/* The same, keeping the world (zones, settings, extras) for a later attach
 * (an editor's undo): it is out of the project's lists and its entities
 * are gone until then. Attach puts it back at position index (entities
 * made again); destroy frees one that stayed detached. */
KlyWorld *kly_project_world_detach(KlyProject *p, const char *key);
bool kly_project_world_attach(KlyProject *p, KlyWorld *w, uint32_t index);
void kly_world_destroy_detached(KlyWorld *w);
/* Moves a world to position index of the list (project.kproj order). */
bool kly_project_world_move(KlyProject *p, const char *key, uint32_t index);

KlyProject *kly_world_project(const KlyWorld *w);
const char *kly_world_key(const KlyWorld *w);
const char *kly_world_display_name(const KlyWorld *w);
void kly_world_set_display_name(KlyWorld *w, const char *name);
KlyIVec3 kly_world_cell_size(const KlyWorld *w);
float kly_world_overlap(const KlyWorld *w);
uint64_t kly_world_seed(const KlyWorld *w);
uint32_t kly_world_hlod_levels(const KlyWorld *w);
KlyEntity kly_world_entity(const KlyWorld *w);
bool kly_world_cell_size_valid(KlyIVec3 size);
/* World settings (under the write lock). False on an invalid value: cell
 * sides powers of two that keep the overlap at most half the smallest one,
 * the overlap within [0, half the smallest side], 1..16 HLOD levels. A new
 * cell size keeps every zone's cells (their metres change); paired worlds
 * must be given the same size by the caller. */
bool kly_world_set_seed(KlyWorld *w, uint64_t seed);
bool kly_world_set_cell_size(KlyWorld *w, KlyIVec3 size);
bool kly_world_set_overlap(KlyWorld *w, float overlap_m);
bool kly_world_set_hlod_levels(KlyWorld *w, uint32_t levels);

/* Free-form top-level nodes written verbatim into the .kworld file, in
 * insertion order: generator regions ("generator"), the environment
 * ("environment"), in-world portal links ("portal"), and any node the world
 * module does not understand when reading. Owners edit this doc directly,
 * under kly_project_write_lock; job threads read it under the reader lock. */
KlyKdlDoc *kly_world_extras(KlyWorld *w);
/* Replaces the extras node `name` by a copy of node (NULL removes it),
 * under the write lock: in its old place, else after the last node named
 * in `after`, else first. */
void kly_world_extras_set(KlyWorld *w, const char *name, const KlyKdlNode *node, const char *const *after, uint32_t after_count);

/* Worlds paired for shifts (same cell size). mirror = tier the partner's
 * zone is kept at while the zone is Full: false = Prefetch, true = LOD. */
typedef struct KlyWorldPair {
    const char *a, *b;        /* interned world keys */
    bool mirror_lod;
} KlyWorldPair;
bool kly_project_pair_worlds(KlyProject *p, const char *a, const char *b, bool mirror_lod);
/* Removes the pair a world is in (false if it has none). */
bool kly_project_unpair_world(KlyProject *p, const char *key);
uint32_t kly_project_pair_count(const KlyProject *p);
KlyWorldPair kly_project_pair(const KlyProject *p, uint32_t i);
/* The world paired with w, or NULL. */
KlyWorld *kly_project_world_partner(const KlyProject *p, const KlyWorld *w, bool *mirror_lod);

/* ---- zones ------------------------------------------------------------- */

typedef enum KlyFace {
    KLY_FACE_NEG_X, KLY_FACE_POS_X,
    KLY_FACE_NEG_Y, KLY_FACE_POS_Y,
    KLY_FACE_NEG_Z, KLY_FACE_POS_Z,
    KLY_FACE_COUNT,
} KlyFace;
#define KLY_FACE_BIT(f) (1u << (f))

/* Creates a zone owning the given face-connected, unowned cells. The anchor
 * is the lowest cell. Fails if the anchor's location ID is reserved (used
 * or an alias). */
bool kly_world_zone_create(KlyWorld *w, const KlyIVec3 *cells, uint32_t count,
                           const char *display_name, KlyZoneKey *out_key);
/* Removes the zone, its cells, aliases and edges from it. With an ECS the
 * zone entity is deleted (despawn its members first). */
bool kly_world_zone_destroy(KlyWorld *w, KlyZoneKey zone);
bool kly_world_zone_add_cells(KlyWorld *w, KlyZoneKey zone, const KlyIVec3 *cells, uint32_t count);
/* The remaining cells must stay non-empty and face-connected. */
bool kly_world_zone_remove_cells(KlyWorld *w, KlyZoneKey zone, const KlyIVec3 *cells, uint32_t count);

/* Called by kly_world_zone_merge before the absorbed zone disappears, so
 * owners of zone-local data (transforms, tiles) can move it. offset_m is
 * what to add to an absorbed-local position to make it survivor-local. With
 * an ECS bound the world then moves every (InZone, absorbed) entity to
 * (InZone, survivor) and deletes the absorbed zone entity. */
typedef void (*KlyZoneMergeFn)(void *user, KlyWorld *w, KlyZoneKey survivor, KlyZoneKey absorbed,
                               KlyDVec3 offset_m);
void kly_project_set_merge_hook(KlyProject *p, KlyZoneMergeFn fn, void *user);
/* The zones must share a face. The absorbed ID (and its aliases) become
 * aliases of the survivor; its authored and portal edges move over, with
 * the survivor's own taking precedence. */
bool kly_world_zone_merge(KlyWorld *w, KlyZoneKey survivor, KlyZoneKey absorbed);
/* Moves `cells` out of the zone into a new zone (both parts non-empty and
 * face-connected). The new zone's anchor is its lowest cell, so the cell
 * that names the zone's own ID can't move; when that location ID is an
 * alias of the zone (a zone merged into it), the alias is released and
 * the new zone takes the ID back. Zone-local data (entities, foliage) is
 * the caller's to move. */
bool kly_world_zone_split(KlyWorld *w, KlyZoneKey zone, const KlyIVec3 *cells, uint32_t count, const char *display_name,
                          KlyZoneKey *out_key);

/* Copies of zone records (cells, aliases, name, overlaps, edges, generator
 * state, kept sections, place in the creation order) to put back with
 * kly_world_zones_restore: the undo of cell edits, merges and splits. */
typedef struct KlyZoneSnapshot KlyZoneSnapshot;
KlyZoneSnapshot *kly_world_zones_snapshot(KlyWorld *w, const KlyZoneKey *zones, uint32_t count);
/* Destroys the zones in `drop` (made since the snapshot; move their
 * entities out first: their zone entities are deleted), then puts every
 * zone of the snapshot back as it was, making again the ones that no
 * longer exist (with their zone entity when an ECS is bound). */
void kly_world_zones_restore(KlyWorld *w, const KlyZoneSnapshot *s, const KlyZoneKey *drop, uint32_t drop_count);
void kly_zone_snapshot_free(KlyZoneSnapshot *s);

uint32_t kly_world_zone_count(const KlyWorld *w);
KlyZoneKey kly_world_zone_at(const KlyWorld *w, uint32_t i); /* creation order */
bool kly_world_zone_exists(const KlyWorld *w, KlyZoneKey zone);  /* accepts aliases */
/* Primary key for a key or alias; 0 if unknown. */
KlyZoneKey kly_world_zone_resolve(const KlyWorld *w, KlyZoneKey key_or_alias);
/* Across every world in the project. */
KlyZoneKey kly_project_zone_resolve(const KlyProject *p, KlyZoneKey key_or_alias, KlyWorld **out_world);
/* Parses a fully-qualified ID and resolves it (aliases included). */
KlyZoneKey kly_project_zone_find(const KlyProject *p, KlyStr fqid, KlyWorld **out_world);
/* Zone owning the cell, or 0. O(1). */
KlyZoneKey kly_world_zone_at_cell(const KlyWorld *w, KlyIVec3 cell);

KlyIVec3 kly_world_zone_anchor(const KlyWorld *w, KlyZoneKey zone);
/* The zone whose anchor (location ID) is `anchor`, or 0. Unlike
 * kly_world_zone_at_cell this finds a zone whose anchor cell has since been
 * removed from it (zones keep their ID). */
KlyZoneKey kly_world_zone_at_anchor(const KlyWorld *w, KlyIVec3 anchor);
const char *kly_world_zone_display_name(const KlyWorld *w, KlyZoneKey zone);
/* Metadata only: renaming never changes the ID, key or file name. */
bool kly_world_zone_set_display_name(KlyWorld *w, KlyZoneKey zone, const char *name);
/* Cells sorted by (x, y, z). The pointer is valid until the next edit. */
const KlyIVec3 *kly_world_zone_cells(const KlyWorld *w, KlyZoneKey zone, uint32_t *count);
/* Alias anchors sorted by (x, y, z). */
const KlyIVec3 *kly_world_zone_aliases(const KlyWorld *w, KlyZoneKey zone, uint32_t *count);
void kly_world_zone_fqid(const KlyWorld *w, KlyZoneKey zone, char *buf, size_t cap);
KlyEntity kly_world_zone_entity(const KlyWorld *w, KlyZoneKey zone);

/* Overlap per face: the override if set, else the world default. */
float kly_world_zone_overlap(const KlyWorld *w, KlyZoneKey zone, KlyFace face);
/* Negative clears the override. Validated like the world default. */
bool kly_world_zone_set_overlap(KlyWorld *w, KlyZoneKey zone, KlyFace face, float overlap_m);
/* Whether the face has an override (else it uses the world default). */
bool kly_world_zone_overlap_overridden(const KlyWorld *w, KlyZoneKey zone, KlyFace face);

/* Generated zones store only their generator seed and version. */
typedef struct KlyZoneGenerator {
    bool generated;
    uint64_t seed;
    uint32_t version;
} KlyZoneGenerator;
KlyZoneGenerator kly_world_zone_generator(const KlyWorld *w, KlyZoneKey zone);
void kly_world_zone_set_generator(KlyWorld *w, KlyZoneKey zone, KlyZoneGenerator gen);
/* Seed for a zone's generator: the world seed hashed with the zone key. */
uint64_t kly_world_zone_seed(const KlyWorld *w, KlyZoneKey zone);

/* ---- zone references (real or implicit) --------------------------------- */

typedef struct KlyZoneRef {
    KlyWorld *world;
    KlyIVec3 anchor;
    KlyZoneKey key;
    bool implicit;            /* an empty cell with no zone record */
} KlyZoneRef;

/* The zone owning the cell, or the implicit zone of that empty cell. */
KlyZoneRef kly_world_zone_ref_at_cell(KlyWorld *w, KlyIVec3 cell);
/* Real zone by key or alias; ref.world is NULL if unknown. */
KlyZoneRef kly_world_zone_ref(KlyWorld *w, KlyZoneKey zone);
static inline bool kly_zone_ref_eq(KlyZoneRef a, KlyZoneRef b) { return a.key == b.key; }

/* ---- neighbour graph ----------------------------------------------------- */

typedef enum KlyEdgeLevel {
    KLY_EDGE_NONE,
    KLY_EDGE_LOD,
    KLY_EDGE_FULL,
} KlyEdgeLevel;

typedef enum KlyEdgeSource {
    KLY_EDGE_SPATIAL = 1 << 0,
    KLY_EDGE_OVERRIDE = 1 << 1,   /* authored edge replacing a spatial one */
    KLY_EDGE_EXPLICIT = 1 << 2,   /* authored edge to a non-adjacent zone */
    KLY_EDGE_PORTAL = 1 << 3,
} KlyEdgeSource;

typedef struct KlyZoneEdge {
    KlyZoneKey to;
    KlyWorld *to_world;
    uint8_t level;            /* KlyEdgeLevel */
    uint8_t sources;          /* KlyEdgeSource bits that produced it */
} KlyZoneEdge;
typedef KlyVec(KlyZoneEdge) KlyZoneEdgeVec;

/* Effective outgoing edges, level None omitted, sorted by target key.
 * Clears out first. Returns false if the zone is unknown. */
bool kly_project_zone_edges(KlyProject *p, KlyZoneKey from, KlyZoneEdgeVec *out);
/* Same for a reference; implicit zones have only spatial edges. */
void kly_zone_ref_edges(KlyZoneRef from, KlyZoneEdgeVec *out);
/* Effective level of one edge (None if absent). */
KlyEdgeLevel kly_project_edge_level(KlyProject *p, KlyZoneKey from, KlyZoneKey to);
bool kly_project_zones_adjacent(KlyProject *p, KlyZoneKey a, KlyZoneKey b);

/* Authored edge from -> to (zones in any worlds). Setting a spatial
 * neighbour back to Full removes the override. */
bool kly_project_edge_set(KlyProject *p, KlyZoneKey from, KlyZoneKey to, KlyEdgeLevel level);
/* Both directions (the editor's default). */
bool kly_project_edge_set_symmetric(KlyProject *p, KlyZoneKey a, KlyZoneKey b, KlyEdgeLevel level);
/* Drops the authored edge, restoring the spatial default (if any). */
bool kly_project_edge_clear(KlyProject *p, KlyZoneKey from, KlyZoneKey to);

/* Portal edges (called by the portal module when portals are linked).
 * Reference counted per (from, to, level): each add needs a matching remove
 * with the same level; the edge's level is the highest one still held.
 * Portal edges are runtime state (links are what gets saved).
 * bidirectional adds/removes both directions. */
bool kly_project_portal_edge_add(KlyProject *p, KlyZoneKey from, KlyZoneKey to, KlyEdgeLevel level,
                                 bool bidirectional);
bool kly_project_portal_edge_remove(KlyProject *p, KlyZoneKey from, KlyZoneKey to, KlyEdgeLevel level,
                                    bool bidirectional);

/* ---- coordinates ----------------------------------------------------------- */

/* A cell plus an offset from that cell's minimum corner. Normalised form
 * keeps 0 <= local < cell size per axis. */
typedef struct KlyGlobalPos {
    KlyIVec3 cell;
    KlyVec3 local;
} KlyGlobalPos;

KlyDVec3 kly_world_pos_to_d(const KlyWorld *w, KlyGlobalPos p);
KlyGlobalPos kly_world_pos_from_d(const KlyWorld *w, KlyDVec3 p);
KlyGlobalPos kly_world_pos_normalize(const KlyWorld *w, KlyGlobalPos p);
/* Minimum corner of a cell in metres. */
KlyDVec3 kly_world_cell_origin(const KlyWorld *w, KlyIVec3 cell);
KlyIVec3 kly_world_cell_of(const KlyWorld *w, KlyDVec3 p);
/* Zone-local (relative to anchor's minimum corner) <-> global. */
KlyGlobalPos kly_world_zone_to_global(const KlyWorld *w, KlyIVec3 anchor, KlyVec3 local);
KlyVec3 kly_world_global_to_zone(const KlyWorld *w, KlyIVec3 anchor, KlyGlobalPos p);
/* Offset of a zone origin from the camera's zone origin, computed in
 * integers then rounded once to float (for rendering). */
KlyVec3 kly_world_camera_offset(const KlyWorld *w, KlyIVec3 zone_anchor, KlyIVec3 camera_anchor);
/* Physics rebase: add this to a from-local position to make it to-local.
 * Exact (every component is an integer multiple of a power of two). */
KlyDVec3 kly_world_rebase_offset(const KlyWorld *w, KlyIVec3 from_anchor, KlyIVec3 to_anchor);

/* ---- boundaries ------------------------------------------------------------ */

typedef enum KlyZoneRegion {
    KLY_REGION_CORE,          /* the zone's cells */
    KLY_REGION_LIMIT,         /* cells grown by the overlap = placement limit */
} KlyZoneRegion;

/* Zone-local bounding box of a region. */
KlyAabb kly_world_zone_bounds(const KlyWorld *w, KlyZoneKey zone, KlyZoneRegion region);
/* Is a zone-local point inside the core grown by margin_m (0 = core)? */
bool kly_world_zone_contains(const KlyWorld *w, KlyZoneKey zone, KlyVec3 local, float margin_m);

typedef struct KlyPlacementResult {
    bool inside;              /* the input box was already inside the limit */
    KlyAabb box;              /* the clamped box (same size where it fits) */
    uint32_t blocked;         /* KLY_FACE_BIT of each limit face that blocked */
} KlyPlacementResult;
/* Tests a zone-local AABB against the zone's placement limit (the union of
 * its cells, each grown by the overlap on faces facing out of the zone) and
 * clamps it back inside: per axis against the run of zone cells through the
 * box's centre cell, falling back to that single grown cell. */
KlyPlacementResult kly_world_zone_place(const KlyWorld *w, KlyZoneKey zone, KlyAabb local_box);

/* ---- active zone ------------------------------------------------------------ */

typedef enum KlyZoneEventType {
    KLY_ZONE_EXITED,
    KLY_ZONE_ENTERED,
} KlyZoneEventType;

typedef struct KlyZoneEvent {
    KlyZoneEventType type;
    KlyZoneRef zone;
} KlyZoneEvent;
typedef KlyVec(KlyZoneEvent) KlyZoneEventVec;

/* One per world view (one per player in split screen). In game mode the
 * active zone follows the focus point and changes only once the focus is
 * KLY_ZONE_HYSTERESIS_M past the core; in editor mode it is set explicitly.
 * Changes append Exited then Entered to `events`, which the caller drains
 * (kly_zone_tracker_drain or reading and clearing the vector). */
typedef struct KlyZoneTracker {
    KlyWorld *world;
    KlyZoneRef active;
    bool has_active;
    bool explicit_mode;
    float hysteresis_m;
    KlyZoneEventVec events;
} KlyZoneTracker;

void kly_zone_tracker_init(KlyZoneTracker *t, KlyWorld *w);
void kly_zone_tracker_fini(KlyZoneTracker *t);
/* Game mode: follow the focus. Returns true if the active zone changed. */
bool kly_zone_tracker_update(KlyZoneTracker *t, KlyGlobalPos focus);
/* Editor mode: pins the active zone (accepts an implicit ref). */
void kly_zone_tracker_set(KlyZoneTracker *t, KlyZoneRef zone);
/* Back to following the focus. */
void kly_zone_tracker_release(KlyZoneTracker *t);
/* Copies up to cap events, removes them, returns the count copied. */
uint32_t kly_zone_tracker_drain(KlyZoneTracker *t, KlyZoneEvent *out, uint32_t cap);

/* ---- dynamic entity membership --------------------------------------------- */

/* Pure rule shared by the tracker and entities: given the current zone and a
 * zone-local position, returns the zone the position belongs to (the current
 * one while within hysteresis_m of its core) and the position rebased to it.
 * Returns true if the zone changed. */
bool kly_world_zone_follow(KlyWorld *w, KlyZoneRef current, KlyVec3 local, float hysteresis_m,
                           KlyZoneRef *out_zone, KlyVec3 *out_local);

/* Entity of a zone, creating one for an implicit zone on demand (GUID = its
 * key, (InWorld, world)). Requires a bound ECS. */
KlyEntity kly_world_zone_ensure_entity(KlyWorld *w, KlyZoneRef zone);
/* Reference of a zone entity (by its GUID), or ref.world == NULL. */
KlyZoneRef kly_world_zone_ref_of_entity(KlyWorld *w, KlyEntity zone_entity);

/* Updates (InZone, zone) for dynamic entities of this world. The game loop
 * calls it once per tick after movement (the transform owner passes each
 * entity's zone-local position, which is rebased in place when the entity
 * changes zone). Entities without (InZone, z) are placed by their position
 * relative to `fallback_anchor`'s origin. Returns how many changed zone. */
uint32_t kly_world_update_membership(KlyWorld *w, const KlyEntity *entities,
                                     KlyVec3 *local_positions, uint32_t count,
                                     KlyIVec3 fallback_anchor);

/* ---- files ---------------------------------------------------------------- */

/* Text of each file. Writers are deterministic; readers report errors as
 * "<file>:<line>: message" into err (which may be NULL). */
void kly_project_write_kproj(const KlyProject *p, KlyStrBuf *out);
/* Reads project settings into p (worlds listed are created empty with their
 * key; their .kworld fills them in). */
bool kly_project_read_kproj(KlyProject *p, KlyStr text, const char *file, KlyStrBuf *err);
void kly_world_write_kworld(const KlyWorld *w, KlyStrBuf *out);
/* Fills an existing world whose key matches the file's (zones must be empty). */
bool kly_world_read_kworld(KlyWorld *w, KlyStr text, const char *file, KlyStrBuf *err);
/* Cross-world explicit edges and cross-world portal links. */
void kly_project_write_links(const KlyProject *p, KlyStrBuf *out);
bool kly_project_read_links(KlyProject *p, KlyStr text, const char *file, KlyStrBuf *err);
/* Cross-world portal link nodes ("portal"), owned by the portal module. */
KlyKdlDoc *kly_project_link_extras(KlyProject *p);

/* Paths inside a project directory. */
void kly_project_world_path(const KlyWorld *w, const char *root, KlyStrBuf *out);
void kly_project_zone_path(const KlyWorld *w, KlyIVec3 anchor, const char *root, KlyStrBuf *out);

/* Writes project.kproj, links.klinks and every world's .kworld. */
bool kly_project_save(const KlyProject *p, const char *root);
/* Loads a project directory. Returns NULL with err filled on failure. */
KlyProject *kly_project_load(const char *root, KlyEcs *ecs, KlyStrBuf *err);
/* New project: world "Main" with zone x+0000.y+0000.z+0000 as start zone.
 * With root != NULL the files are written there as well. */
KlyProject *kly_project_scaffold(const char *name, const char *root, KlyEcs *ecs);

/* ---- zone files (.kzone) ----------------------------------------------------
 * These use the project's ECS (KlyProjectDesc.ecs), which must be set. */

/* Named sections another module (tiles, terrain) stores in zone files
 * without the world module knowing their content. write adds children to
 * `node`; read gets the node back. Sections a project has no handler for
 * are kept verbatim per zone and written back unchanged.
 *
 * A zone read that fails leaves nothing behind: registered sections are
 * read last, after the entities, generator and unknown sections have been
 * read (and only then committed); if a section's read fails, the sections
 * read before it in the same file are discarded. `read` itself should
 * change nothing when it fails. */
typedef struct KlyZoneSectionDesc {
    const char *name;
    void (*write)(void *user, KlyWorld *w, KlyZoneKey zone, KlyKdlDoc *doc, KlyKdlNode *node);
    bool (*read)(void *user, KlyWorld *w, KlyZoneKey zone, const KlyKdlNode *node, KlyStrBuf *err);
    void *user;
    /* Optional: drops what a successful read stored for the zone, when a
     * later section of the same zone read fails. */
    void (*discard)(void *user, KlyWorld *w, KlyZoneKey zone);
} KlyZoneSectionDesc;
bool kly_project_register_zone_section(KlyProject *p, const KlyZoneSectionDesc *desc);

/* Writes every entity with (InZone, zone entity): sorted by GUID (entities
 * without one get kly_guid_next), with their components through reflection
 * (transient fields skipped), entity references stored as GUIDs, tags as
 * bare nodes, other relationships as `pair` nodes. InZone, InWorld and the
 * GUID itself are implied. Then the generator and registered sections. */
bool kly_zone_write(KlyWorld *w, KlyZoneKey zone, KlyStrBuf *out);
/* Instantiates a zone file: entities (GUIDs restored, references resolved
 * to entities in the file or already loaded), components by name, then
 * (InZone, zone) on each. What this ECS can't read is kept (KlyZoneRaw). */
bool kly_zone_read(KlyWorld *w, KlyZoneKey zone, KlyStr text, const char *file, KlyStrBuf *err);

/* Data kept from a zone file: an entity's components of unregistered types
 * (a game module that isn't loaded, a type removed for now) and pairs whose
 * relation is unknown or whose target isn't loaded, as the KDL nodes they
 * were read from (with a warning). kly_zone_write writes them back where
 * the writer would have put them, so a file read and written back keeps
 * them byte for byte; one the entity holds for real by then (a component
 * of that name, an exclusive relationship) wins over the kept node.
 * Registered on first use under "KlyZoneRaw"; never written as itself. */
typedef struct KlyZoneRaw {
    char *kdl;        /* top-level nodes, as kly_kdl_write writes them */
} KlyZoneRaw;
/* The component's id; 0 if it isn't registered (create = false). */
KlyId kly_zone_raw_component(KlyEcs *ecs, bool create);
/* Reads kept nodes whose types are registered (and pairs whose targets are
 * loaded) now into real components, e.g. once a game module has loaded.
 * Returns the number of nodes adopted; ones that still don't read stay. */
uint32_t kly_zone_raw_resolve(KlyEcs *ecs);
/* Names of e's kept nodes ("JacDoor", "pair ChildOf"), appended to out
 * (strings owned by out). Returns the count. */
uint32_t kly_zone_raw_names(KlyEcs *ecs, KlyEntity e, KlyPathList *out);
/* Deletes every entity with (InZone, zone). Returns the count. */
uint32_t kly_zone_despawn(KlyWorld *w, KlyZoneKey zone);

KLY_EXTERN_C_END

#endif
