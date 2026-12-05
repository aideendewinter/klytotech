/* Klytotech world — internal structures shared by the world_*.c files. */
#ifndef KLY_WORLD_INTERNAL_H
#define KLY_WORLD_INTERNAL_H

#include "kly/log.h"
#include "kly/serial.h"
#include "kly/thread.h"
#include "kly/world.h"

#include <stdlib.h>

typedef KlyVec(KlyIVec3) CellVec;
typedef KlyVec(KlyZoneKey) KeyVec;

/* Authored edge (override of a spatial edge, or an explicit edge). The
 * target's world and anchor are kept so files can name it even if it is
 * later merged away (it then resolves through its alias). */
typedef struct AuthoredEdge {
    KlyZoneKey to;
    const char *to_world;     /* interned */
    KlyIVec3 to_anchor;
    uint8_t level;
} AuthoredEdge;
typedef KlyVec(AuthoredEdge) AuthoredEdgeVec;

typedef struct PortalEdge {
    KlyZoneKey to;
    uint32_t refs[3];         /* per KlyEdgeLevel */
} PortalEdge;
typedef KlyVec(PortalEdge) PortalEdgeVec;

typedef struct SectionText {
    char *name;
    char *text;               /* KDL of the whole section node */
} SectionText;
typedef KlyVec(SectionText) SectionTextVec;

typedef struct Zone {
    KlyZoneKey key;
    KlyIVec3 anchor;
    char *display_name;
    CellVec cells;            /* sorted (x, y, z) */
    CellVec aliases;          /* alias anchors, sorted */
    float overlap[KLY_FACE_COUNT];
    uint8_t overlap_set;      /* KLY_FACE_BIT mask of overrides */
    AuthoredEdgeVec edges;
    PortalEdgeVec portal_edges;
    KlyZoneGenerator generator;
    SectionTextVec unknown_sections;
    KlyEntity entity;
    /* Spatial neighbour cache, valid while adj_gen == world->topo_gen. */
    KeyVec adj;
    uint32_t adj_gen;
} Zone;
typedef KlyVec(Zone *) ZoneVec;

struct KlyWorld {
    KlyProject *project;
    char key[KLY_WORLD_KEY_MAX + 1];
    char *display_name;
    KlyIVec3 cell_size;
    float overlap;
    uint64_t seed;
    uint32_t hlod_levels;
    ZoneVec zones;            /* creation order */
    KlyMap by_key;            /* zone key -> Zone* */
    KlyMap by_alias;          /* alias key -> Zone* */
    KlyMap cells;             /* packed cell -> Zone* */
    KlyMap implicit;          /* implicit zone key -> packed cell (zone entities made on demand) */
    uint32_t topo_gen;        /* bumped on every cell ownership change */
    KlyKdlDoc extras;
    KlyEntity entity;
};

typedef KlyVec(KlyWorld *) WorldVec;
typedef KlyVec(char *) StrVec;
typedef KlyVec(KlyZoneSectionDesc) SectionDescVec;

typedef struct PairRec {
    const char *a, *b;
    bool mirror_lod;
} PairRec;

/* Reader/writer lock over the project's zone data (kly_world_read_lock).
 * Readers share it; a writer excludes them. The writing thread may nest
 * writes and read under its own write. */
typedef struct WorldLock {
    KlyMutex m;
    KlyCond c;
    uint32_t readers;
    bool writer;
} WorldLock;

struct KlyProject {
    WorldLock lock;
    char *name;
    char *version;
    KlyEcs *ecs;
    WorldVec worlds;
    StrVec modules;
    KlyProjectContent content;
    KlyProjectStreaming streaming;
    KlyVec(PairRec) pairs;
    KlyZoneKey start_zone;
    uint64_t player_character;  /* .kchar asset GUID, 0 = none */
    KlyKdlDoc extras;           /* project.kproj nodes kept verbatim */
    KlyZoneMergeFn merge_fn;
    void *merge_user;
    SectionDescVec sections;
    KlyKdlDoc link_extras;
};

/* ---- cells ---- */

#define CELL_BITS 21
static inline bool cell_in_range(KlyIVec3 c) {
    return c.x >= -KLY_CELL_COORD_MAX && c.x <= KLY_CELL_COORD_MAX && c.y >= -KLY_CELL_COORD_MAX &&
           c.y <= KLY_CELL_COORD_MAX && c.z >= -KLY_CELL_COORD_MAX && c.z <= KLY_CELL_COORD_MAX;
}
static inline uint64_t cell_pack(KlyIVec3 c) {
    const uint64_t m = (1ull << CELL_BITS) - 1;
    return ((uint64_t)(uint32_t)c.x & m) | (((uint64_t)(uint32_t)c.y & m) << CELL_BITS) |
           (((uint64_t)(uint32_t)c.z & m) << (2 * CELL_BITS));
}
static inline int32_t cell_sext(uint64_t v) {
    v &= (1ull << CELL_BITS) - 1;
    return (int32_t)(v ^ (1ull << (CELL_BITS - 1))) - (1 << (CELL_BITS - 1));
}
static inline KlyIVec3 cell_unpack(uint64_t p) {
    return kly_iv3(cell_sext(p), cell_sext(p >> CELL_BITS), cell_sext(p >> (2 * CELL_BITS)));
}
/* Anchor order: lowest X, then Y, then Z. */
static inline int cell_cmp(KlyIVec3 a, KlyIVec3 b) {
    if (a.x != b.x) return a.x < b.x ? -1 : 1;
    if (a.y != b.y) return a.y < b.y ? -1 : 1;
    if (a.z != b.z) return a.z < b.z ? -1 : 1;
    return 0;
}
int world_cell_qsort_cmp(const void *a, const void *b);
void world_write_begin(KlyProject *p);
void world_write_end(KlyProject *p);
/* qsort that accepts empty (NULL) arrays. */
static inline void world_sort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *)) {
    if (n > 1) qsort(base, n, size, cmp);
}
/* Index of c in sorted cells, or -1. */
int32_t world_cells_find(const CellVec *cells, KlyIVec3 c);
void world_cells_insert(CellVec *cells, KlyIVec3 c);

/* ---- lookups ---- */

Zone *world_zone(const KlyWorld *w, KlyZoneKey key_or_alias);
Zone *world_zone_at_cell(const KlyWorld *w, KlyIVec3 c);
Zone *project_zone(const KlyProject *p, KlyZoneKey key_or_alias, KlyWorld **out_world);
const KeyVec *world_zone_adjacency(KlyWorld *w, Zone *z);
/* Creates the zone record (validation done by the caller). */
Zone *world_zone_new(KlyWorld *w, KlyIVec3 anchor, const KlyIVec3 *cells, uint32_t count, const char *name);
/* Cells to claim: in range, unique, unowned. Fills set (packed cell -> 1). */
bool world_claim_check(const KlyWorld *w, const KlyIVec3 *cells, uint32_t count, KlyMap *set);
bool world_cells_connected(const KlyMap *set);
bool world_key_reserved(const KlyWorld *w, KlyZoneKey key);

/* ---- ecs ---- */

KlyEntity world_make_zone_entity(KlyWorld *w, KlyZoneKey key);

/* ---- graph ---- */

void graph_zone_free(Zone *z);
/* Moves absorbed's authored and portal edges into survivor. */
void graph_merge_edges(Zone *survivor, Zone *absorbed);

/* ---- KDL helpers ---- */

/* Deep-copies src (entries, annotations, children) under dst_parent. */
KlyKdlNode *kdl_copy_node(KlyKdlDoc *dst, KlyKdlNode *dst_parent, const KlyKdlNode *src);
void kdl_err(KlyStrBuf *err, const char *file, uint32_t line, const char *fmt, ...) KLY_PRINTF(4, 5);
/* Reads three integer arguments starting at index first. */
bool kdl_ivec3_args(const KlyKdlNode *n, uint32_t first, KlyIVec3 *out);
bool kdl_str_arg(const KlyKdlNode *n, uint32_t i, const char **out);
/* Replaces a doc's top-level node `name` by a copy of node (NULL removes
 * it), in its old place, else after the last of `after`, else first. */
void kdl_set_top_node(KlyKdlDoc *doc, const char *name, const KlyKdlNode *node, const char *const *after, uint32_t after_count);

#endif
