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
 * A prefab can hold instances of other prefabs, each as a reference
 * after its entities: the prefab's GUID, the entity it goes under, its
 * place there, and the holder's own overrides of the nested prefab's
 * entities (by their index in it: the lines, then the values they name).
 * Nothing else of the other prefab's contents is copied:
 *
 *   nested prefab=3134751390720324262 parent=1 {
 *       KlyTransform { pos 0.0 1.6 0.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }
 *       node 1 overrides="KlyLight.range\n" {
 *           KlyLight color=... intensity=4.0 range=7.0
 *       }
 *   }
 *
 * Every entity belongs to one prefab, the one whose file defines it. A
 * nested instance is made from its prefab's current file, then takes the
 * holder's overrides, so the nested prefab's changes reach it everywhere
 * except in the fields the holder overrides.
 *
 * Instances carry a KlyPrefabLink (the prefab, which of its entities this
 * one is, and the fields the instance overrides) and are saved in their
 * zone whole, like any entity: a zone never needs the prefab to load, in
 * the editor or in a game. The editor brings non-overridden fields up to
 * date when the prefab changes. Instances a game makes (kly_spawn_prefab)
 * are linked the same way (nothing keeps them up to date) and are saved
 * whole too, like any entity made while playing. */
#ifndef KLY_PREFAB_H
#define KLY_PREFAB_H

#include "ecs.h"
#include "kdl.h"
#include "serial.h"

KLY_EXTERN_C_BEGIN

#define KLY_PREFAB_EXTENSION "kprefab"
#define KLY_PREFAB_VERSION 1u
#define KLY_COOKED_PREFAB 0x42465250u /* 'PRFB' */

/* On an instance's entities: `prefab` is the asset, `node` which of its
 * entities this one is (0 = the root), `overrides` the fields set on this
 * instance rather than taken from the prefab, one per line
 * ("Component.field"; "+Component" / "-Component" for one added or
 * removed; on the root "-#n" for a child n removed, "-~n" for nested
 * instance n removed, "~n" for nested instance n moved). `nest`, on the
 * root of a nested instance: 1 + which of its holder prefab's nested
 * references it is (0: placed on its own). `held`, on a nested instance's
 * entities: the lines of `overrides` its holder prefab sets (the rest are
 * the instance's own). */
#define KLY_PREFAB_LINK_FIELDS(F)                                       \
    F(uint64_t, prefab, KLY_ASSET_REF_OF("kprefab") KLY_READ_ONLY)      \
    F(uint32_t, node, KLY_READ_ONLY)                                    \
    F(KlyString, overrides, KLY_HIDDEN)                                 \
    F(uint32_t, nest, KLY_HIDDEN)                                       \
    F(KlyString, held, KLY_HIDDEN)
KLY_COMPONENT(KlyPrefabLink, KLY_PREFAB_LINK_FIELDS)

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

/* ---- nested prefabs ---- */

typedef struct KlyPrefabNested {
    uint64_t prefab;         /* the nested prefab asset */
    uint32_t parent;         /* the entity of this prefab it goes under */
    KlyTransform local;      /* its root's place there */
} KlyPrefabNested;
/* How many nested references p has, and the i-th (file order). */
uint32_t kly_prefab_nested_count(const KlyPrefab *p);
bool kly_prefab_nested_at(const KlyPrefab *p, uint32_t i, KlyPrefabNested *out);
/* The prefab GUIDs p nests, sorted, each once; returns how many (up to
 * cap into out). */
uint32_t kly_prefab_nested(const KlyPrefab *p, uint64_t *out, uint32_t cap);
/* The lines p's nested reference k overrides on its prefab's entity
 * `node` ("" none). */
const char *kly_prefab_nested_overrides(const KlyPrefab *p, uint32_t k, uint32_t node);
/* Puts holder's overrides from nested reference k (a reference to q) on
 * e, an entity of q's instance (its `node`), now (not deferred): values,
 * components added and removed, but the lines in `keep` (the instance's
 * own). q_by_node: the instance's entities by q's index, for entity
 * fields. Returns whether e changed. */
/* Puts holder's overrides from nested reference k on `value`, component
 * `id` of q's entity `node` (the fields they name); false if none. */
bool kly_prefab_nested_value(const KlyPrefab *holder, uint32_t k, uint32_t node, KlyEcs *ecs, KlyId id, void *value,
                             const KlyPrefab *q, const KlyEntity *q_by_node);
/* p's text without the override lines `lines` (one per line) on nested
 * reference k's entity `node`; false (out untouched) if it had none of
 * them. */
bool kly_prefab_drop_nested_overrides(const KlyPrefab *p, uint32_t k, uint32_t node, const char *lines, KlyStrBuf *out);
bool kly_prefab_apply_nested(const KlyPrefab *holder, uint32_t k, const KlyPrefab *q, KlyEcs *ecs, uint32_t node, KlyEntity e,
                             const KlyEntity *q_by_node, const char *keep);

/* ---- making instances ---- */

/* Finds a nested prefab while spawning (NULL: missing; skipped). */
typedef const KlyPrefab *(*KlyPrefabSourceFn)(void *user, uint64_t prefab);

typedef struct KlyPrefabSpawnDesc {
    KlyEntity zone;          /* the zone entity: (InZone, zone) on each (0: none) */
    KlyEntity world;         /* the world entity: (InWorld, world) on each (0: none) */
    KlyVec3 pos;             /* the root's position (zone-local, or in parent) */
    KlyEntity parent;        /* the root goes under it (ChildOf; 0: top level) */
    /* GUIDs: random authoring ones (the editor) instead of the ECS's
     * deterministic sequence (kly_guid_next, a game). */
    bool authoring;
    uint64_t link;           /* non-zero: a KlyPrefabLink { link, i } on each */
    KlyEntity *out;          /* optional: the prefab's own entities, in its order */
    uint32_t out_cap;
    /* nested prefabs: found through source (NULL: not made), each under its
     * parent entity with its local place, depth first after the prefab's
     * own entities; a prefab that would hold itself is skipped (logged) */
    KlyPrefabSourceFn source;
    void *source_user;
    const KlyTransform *root_local; /* optional: the root's rotation and scale too (pos still from `pos`) */
    uint32_t nest;           /* nested instances: the root link's `nest` (1 + the holder's reference) */
    const KlyPrefab *holder; /* ... and the holder, whose overrides for it are applied */
    uint32_t sibling;        /* ... and its root's sibling order there */
} KlyPrefabSpawnDesc;
/* Makes the prefab's entities in file order, each with a new GUID, then
 * its nested instances, and returns the root (0: none made). Works
 * deferred (inside a system): the handles are provisional until the
 * flush, and fields pointing between the new entities resolve then.
 * Script components start as the file has them (their callbacks run as
 * for any new component). */
KlyEntity kly_prefab_spawn(KlyEcs *ecs, const KlyPrefab *p, const KlyPrefabSpawnDesc *d);

/* ---- writing ---- */

/* Writes root and its ChildOf descendants (children in sibling order, depth
 * first) as a .kprefab: GUIDs, zone and world pairs, KlyPrefabLink and
 * kept data are left out, the root at the origin. False if root is dead. */
bool kly_prefab_write(KlyEcs *ecs, KlyEntity root, KlyStrBuf *out);
/* kly_prefab_write for prefab `self` (0: a new one): a descendant that is
 * the root of another prefab's instance (its link's node 0, a prefab
 * other than self) is written as a nested reference: its place and, as
 * the holder's overrides, the overrides its entities' links list. */
bool kly_prefab_write_as(KlyEcs *ecs, KlyEntity root, uint64_t self, KlyStrBuf *out);
/* The entities kly_prefab_write would write, in its order (up to cap;
 * returns how many there are). */
uint32_t kly_prefab_members(KlyEcs *ecs, KlyEntity root, KlyEntity *out, uint32_t cap);
/* kly_prefab_write_as's split: the entities it writes (owned) and the
 * nested instance roots it writes as references, each in its order. */
uint32_t kly_prefab_owned(KlyEcs *ecs, KlyEntity root, uint64_t self, KlyEntity *out, uint32_t cap);
uint32_t kly_prefab_nested_roots(KlyEcs *ecs, KlyEntity root, uint64_t self, KlyEntity *out, uint32_t cap);

/* ---- the asset importer ----
 * .kprefab files cook to their canonical text (parsed and written again,
 * so byte-identical inputs give byte-identical output); a nested prefab
 * that isn't in the asset database is reported when cooking. Register
 * before opening an asset database; returns the asset type. */
int kly_prefab_register_importer(void);

KLY_EXTERN_C_END

#endif
