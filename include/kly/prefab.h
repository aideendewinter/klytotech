/* Klytotech — prefabs (.kprefab): an entity and its children saved as an
 * asset, made again by the editor (placed instances) and by scripts
 * (kly_spawn_prefab).
 *
 * A .kprefab is KDL in the zone file's entity syntax, with ids of its own
 * (1, 2, ... in file order) instead of GUIDs; the first entity is the root
 * and the others are its children and their children, linked by ChildOf
 * pairs to those ids:
 *
 *   kprefab version=1 name="lamp"
 *   entity 1 {
 *       KlyName name="lamp"
 *       KlyTransform { pos 0.0 0.0 0.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }
 *       KlyStaticMesh asset=0x5c1e3a0f9b2d4e71
 *   }
 *   entity 2 {
 *       KlyName name="bulb"
 *       KlyTransform { pos 0.0 1.6 0.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }
 *       KlyLight intensity=4.0
 *       pair "ChildOf" 1
 *   }
 *
 * Entity references (KLY_ENTITY_REF fields, pairs) hold those ids and are
 * made to point at the new entities; references to entities outside the
 * prefab are not kept. The root is written at the origin (its position is
 * where it is placed). Components are matched by name: one whose type
 * isn't registered is skipped with a warning when the prefab is made.
 *
 * Instances the editor places carry a KlyPrefabLink (the prefab, which of
 * its entities this one is, and the fields the instance overrides) and are
 * saved in their zone whole, like any entity: a zone never needs the prefab
 * to load, in the editor or in a game. The editor brings non-overridden
 * fields up to date when the prefab changes. Instances a game makes
 * (kly_spawn_prefab) have no link and are saved whole too, like any entity
 * made while playing. */
#ifndef KLY_PREFAB_H
#define KLY_PREFAB_H

#include "ecs.h"
#include "kdl.h"
#include "serial.h"

KLY_EXTERN_C_BEGIN

#define KLY_PREFAB_EXTENSION "kprefab"
#define KLY_PREFAB_VERSION 1u
#define KLY_COOKED_PREFAB 0x42465250u /* 'PRFB' */

/* One level of a nested prefab link (below). */
typedef struct KlyPrefabLevel {
    uint64_t prefab;         /* the prefab asset */
    uint32_t node;           /* which of its entities */
    char *overrides;         /* KlyString: what the level above changed */
    uint64_t hash;           /* the prefab's source hash when the file holding this was written (0: unknown) */
} KlyPrefabLevel;

/* On an entity the editor placed from a prefab: `prefab` is the asset,
 * `node` which of its entities this one is (0 = the root), `overrides`
 * the fields set on this instance rather than taken from the prefab, one
 * per line ("Component.field"; "+Component" / "-Component" for one added
 * or removed; on the root "-#n" for a child n removed).
 *
 * Nested prefabs: when the prefab itself holds an instance of another
 * prefab, `levels` continues the stack inward (innermost last): each
 * level names the inner prefab, the entity of it this one is, and what
 * the level above (the prefab holding it) overrides of it. In a .kprefab
 * file, the links of a nested instance's entities are kept this way, the
 * first level being the nested prefab; `hash` (and each level's) is that
 * prefab's source hash when the file was written, so a change made since
 * is noticed (the editor re-syncs and rewrites the file; a game re-syncs
 * it when loading, with a warning). Files with one level read as before. */
#define KLY_PREFAB_LINK_FIELDS(F)                                       \
    F(uint64_t, prefab, KLY_ASSET_REF_OF("kprefab") KLY_READ_ONLY)      \
    F(uint32_t, node, KLY_READ_ONLY)                                    \
    F(KlyString, overrides, KLY_HIDDEN)                                 \
    F(uint64_t, hash, KLY_HIDDEN)                                       \
    F(KlyVec(KlyPrefabLevel), levels, KLY_HIDDEN)
KLY_COMPONENT(KlyPrefabLink, KLY_PREFAB_LINK_FIELDS)

/* The link as a stack, outermost first (the link's own fields, then its
 * levels): up to cap into out (pointers into the link); returns the depth. */
uint32_t kly_prefab_link_stack(const KlyPrefabLink *l, KlyPrefabLevel *out, uint32_t cap);
/* Sets the link from a stack (outermost first; strings copied). */
void kly_prefab_link_set_stack(KlyPrefabLink *l, const KlyPrefabLevel *stack, uint32_t n);

/* Registers KlyPrefabLink (idempotent). */
void kly_prefab_register(KlyEcs *ecs);

/* ---- a parsed prefab ---- */

typedef struct KlyPrefab KlyPrefab;

/* NULL (the reason in err, may be NULL) when the text isn't a prefab. */
KlyPrefab *kly_prefab_parse(KlyStr text, KlyStrBuf *err);
/* From a cooked file's bytes (kind KLY_COOKED_PREFAB). */
KlyPrefab *kly_prefab_parse_cooked(const void *data, size_t size, KlyStrBuf *err);
void kly_prefab_free(KlyPrefab *p);
/* Its entities, the root first (index 0). */
uint32_t kly_prefab_count(const KlyPrefab *p);
/* The root's name (the header's name, "" none). */
const char *kly_prefab_name(const KlyPrefab *p);
/* The parent of entity i (-1: the root). */
int32_t kly_prefab_parent(const KlyPrefab *p, uint32_t i);
/* Entity i's KDL node (its components and pairs as children). */
const KlyKdlNode *kly_prefab_node(const KlyPrefab *p, uint32_t i);
/* Entity i's component `name` as its KDL node, NULL if it has none. */
const KlyKdlNode *kly_prefab_component_node(const KlyPrefab *p, uint32_t i, const char *name);
/* Reads entity i's component `id` into value (initialised for its type;
 * the prefab's ids in entity fields go through remap, NULL: 0). False if
 * entity i has no such component or it doesn't read. */
bool kly_prefab_read_component(const KlyPrefab *p, KlyEcs *ecs, uint32_t i, KlyId id, void *value,
                               KlyEntityRemapFn remap, void *remap_user);
/* Entity i's nesting in the file (its KlyPrefabLink, outermost first:
 * the nested prefab it belongs to, then deeper ones); 0 when it is the
 * prefab's own. Strings point into an internal copy kept until the next
 * call for this prefab. */
uint32_t kly_prefab_levels(const KlyPrefab *p, KlyEcs *ecs, uint32_t i, KlyPrefabLevel *out, uint32_t cap);

/* ---- nested prefabs ---- */

/* A prefab source's hash, as the asset database has it (content_hash). */
uint64_t kly_prefab_hash(KlyStr text);
/* Finds a nested prefab for kly_prefab_resync: NULL when it isn't there
 * (or would make a loop); *hash its source hash. */
typedef const KlyPrefab *(*KlyPrefabSourceFn)(void *user, uint64_t prefab, uint64_t *hash);
typedef struct KlyPrefabResyncDesc {
    KlyPrefabSourceFn source;
    void *user;
    uint64_t only;           /* the nested prefab to re-sync (0: every one whose hash changed) */
    /* only's entities were renumbered (old index -> new, -1 gone) */
    const int32_t *remap;
    uint32_t remap_count;
    const char *name;        /* this prefab's name, for messages */
    int32_t *out_remap;      /* optional, kly_prefab_count(p) of them: p's index -> the new text's (-1 dropped) */
} KlyPrefabResyncDesc;
/* Brings p's nested instances (their first level) up to date with their
 * prefabs: values the level overrides are kept, the rest taken (entity
 * references mapped into p), entities the nested prefab gained added and
 * ones it lost removed, the recorded hash updated. Writes the new text to
 * out and returns true when anything changed; a line per nested prefab
 * re-synced goes to log. */
bool kly_prefab_resync(const KlyPrefab *p, KlyEcs *ecs, const KlyPrefabResyncDesc *d, KlyStrBuf *out, KlyStrBuf *log);
/* The prefab GUIDs p nests directly (first levels), sorted, each once;
 * returns how many (up to cap into out). */
uint32_t kly_prefab_nested(const KlyPrefab *p, KlyEcs *ecs, uint64_t *out, uint32_t cap);

/* ---- making instances ---- */

typedef struct KlyPrefabSpawnDesc {
    KlyEntity zone;          /* the zone entity: (InZone, zone) on each (0: none) */
    KlyEntity world;         /* the world entity: (InWorld, world) on each (0: none) */
    KlyVec3 pos;             /* the root's position (zone-local, or in parent) */
    KlyEntity parent;        /* the root goes under it (ChildOf; 0: top level) */
    /* GUIDs: random authoring ones (the editor) instead of the ECS's
     * deterministic sequence (kly_guid_next, a game). */
    bool authoring;
    uint64_t link;           /* non-zero: a KlyPrefabLink { link, i } on each */
    KlyEntity *out;          /* optional: the entities, in the prefab's order */
    uint32_t out_cap;
} KlyPrefabSpawnDesc;
/* Makes the prefab's entities in file order, each with a new GUID, and
 * returns the root (0: none made). Works deferred (inside a system): the
 * handles are provisional until the flush, and fields pointing between
 * the new entities resolve then. Script components start as the file has
 * them (their callbacks run as for any new component). */
KlyEntity kly_prefab_spawn(KlyEcs *ecs, const KlyPrefab *p, const KlyPrefabSpawnDesc *d);

/* ---- writing ---- */

/* Writes root and its ChildOf descendants (children in GUID order, depth
 * first) as a .kprefab: GUIDs, zone and world pairs, KlyPrefabLink and
 * kept data are left out, the root at the origin. False if root is dead. */
bool kly_prefab_write(KlyEcs *ecs, KlyEntity root, KlyStrBuf *out);
/* kly_prefab_write for prefab `self` (0: a new one): links are kept as
 * nesting, each stack without its levels down to and including `self`'s;
 * hash_of gives a nested prefab's source hash to record (NULL: 0). */
typedef uint64_t (*KlyPrefabHashFn)(void *user, uint64_t prefab);
bool kly_prefab_write_as(KlyEcs *ecs, KlyEntity root, uint64_t self, KlyPrefabHashFn hash_of, void *user, KlyStrBuf *out);
/* The entities kly_prefab_write would write, in its order (up to cap;
 * returns how many there are). */
uint32_t kly_prefab_members(KlyEcs *ecs, KlyEntity root, KlyEntity *out, uint32_t cap);

/* ---- the asset importer ----
 * .kprefab files cook to their canonical text (parsed and written again,
 * so byte-identical inputs give byte-identical output). Register before
 * opening an asset database; returns the asset type. */
int kly_prefab_register_importer(void);

KLY_EXTERN_C_END

#endif
