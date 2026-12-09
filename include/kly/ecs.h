/* Klytotech — entity component system.
 *
 * Archetype storage (structure-of-arrays in 16 KB chunks), Flecs-style
 * relationships, cached queries, and a phase scheduler that runs independent
 * systems in parallel while keeping results deterministic.
 *
 * There is one KlyEcs per running process. World and zone membership are
 * relationships ((InWorld, w), (InZone, z)), not separate registries. */
#ifndef KLY_ECS_H
#define KLY_ECS_H

#include "base.h"
#include "job.h"
#include "reflect.h"

KLY_EXTERN_C_BEGIN

/* 32-bit index + 32-bit generation. 0 is never a valid entity. */
typedef uint64_t KlyEntity;
/* A component id, or a pair (relation, target) with KLY_ID_PAIR set. */
typedef uint64_t KlyId;

#define KLY_ENTITY_NULL ((KlyEntity)0)
#define KLY_ID_PAIR (1ull << 63)
#define KLY_WILDCARD_INDEX 0x7fffffffu
#define kly_entity_index(e) ((uint32_t)(e))
#define kly_entity_generation(e) ((uint32_t)((e) >> 32))
/* Set on handles created while deferred (see "deferred mode"). */
#define KLY_ENTITY_PROVISIONAL (1ull << 62)
/* Pairs keep only the target's index (generations are checked on delete).
 * Real indices stay below KLY_WILDCARD_INDEX, so bit 31 of the target marks a
 * provisional target: the command buffer that created it resolves the pair
 * to the real entity on flush. */
#define KLY_PAIR_PROVISIONAL 0x80000000u
static inline KlyId kly_pair_make(KlyId rel, KlyEntity target) {
    uint32_t t = kly_entity_index(target);
    if (target & KLY_ENTITY_PROVISIONAL) t |= KLY_PAIR_PROVISIONAL;
    return KLY_ID_PAIR | ((uint64_t)(uint32_t)rel << 32) | (uint64_t)t;
}
#define kly_pair(rel, target) kly_pair_make((KlyId)(rel), (KlyEntity)(target))
#define kly_pair_wildcard(rel) (KLY_ID_PAIR | ((uint64_t)(uint32_t)(rel) << 32) | KLY_WILDCARD_INDEX)
#define kly_id_is_pair(id) (((id) & KLY_ID_PAIR) != 0)
#define kly_pair_rel(id) ((KlyId)(((id) >> 32) & 0x7fffffffu))
#define kly_pair_target_index(id) ((uint32_t)(id))

typedef struct KlyEcs KlyEcs;

/* ---- components ---- */

typedef enum KlyComponentFlags {
    KLY_COMPONENT_DEFAULT = 0,
    /* Stored in a sparse set instead of the archetype: adding/removing it
     * never moves the entity. For data toggled often (editor selection). */
    KLY_COMPONENT_SPARSE = 1 << 0,
    /* Relationship that allows at most one target per entity (ChildOf,
     * InZone): adding (R, b) replaces an existing (R, a). */
    KLY_COMPONENT_EXCLUSIVE = 1 << 1,
    /* Deleting a target deletes entities holding (R, target) (ChildOf). */
    KLY_COMPONENT_CASCADE_DELETE = 1 << 2,
} KlyComponentFlags;

typedef void (*KlyComponentObserver)(KlyEcs *ecs, KlyEntity e, KlyId id, void *data, void *user);

typedef struct KlyComponentDesc {
    const KlyTypeDesc *type;
    uint32_t flags;               /* KlyComponentFlags */
    KlyComponentObserver on_add;  /* after the value is constructed */
    KlyComponentObserver on_remove; /* before the value is destroyed */
    void *user;
} KlyComponentDesc;

/* Registers (or re-registers, migrating live data by field name) a component.
 * Returns its id. Ids depend only on registration order. */
KlyId kly_component_register(KlyEcs *ecs, const KlyComponentDesc *desc);
#define kly_register(ecs, T) \
    (T##__kly_type = (KlyTypeId)kly_component_register((ecs), &(KlyComponentDesc){ .type = T##__kly_desc() }))
#define kly_register_flags(ecs, T, f)                                                      \
    (T##__kly_type = (KlyTypeId)kly_component_register(                                    \
         (ecs), &(KlyComponentDesc){ .type = T##__kly_desc(), .flags = (f) }))
#define KLY_ID(T) ((KlyId)T##__kly_type)

/* Refreshes nested type descriptors (kly_types_refresh) and points every
 * component at its current descriptor, migrating live data where a nested
 * layout changed. Call after re-registering a type that components contain
 * without re-registering those components (the module host does, after
 * orphaning a module's components, so no hook into an unloaded library
 * stays reachable through a nested field). */
void kly_ecs_refresh_types(KlyEcs *ecs);
const KlyTypeDesc *kly_component_type(const KlyEcs *ecs, KlyId id);
uint32_t kly_component_flags(const KlyEcs *ecs, KlyId id);
KlyId kly_component_lookup(const KlyEcs *ecs, const char *name);
KlyTypeRegistry *kly_ecs_types(KlyEcs *ecs);

/* Built-in relationships and components (always registered first). */
extern KlyTypeId ChildOf__kly_type;  /* exclusive, cascade delete */
extern KlyTypeId InWorld__kly_type;  /* exclusive */
extern KlyTypeId InZone__kly_type;   /* exclusive */
extern KlyTypeId KlyName__kly_type;  /* char *name */
typedef struct KlyName { char *name; } KlyName;
/* A child's place among its parent's children (ChildOf): lower first,
 * ties (and children without one) by GUID. Given when a child is made
 * under its parent (zone and prefab files: file order; spawned or
 * reparented: after the others) and when the Outliner reorders. */
extern KlyTypeId KlySibling__kly_type;
typedef struct KlySibling { uint32_t order; } KlySibling;
/* parent's children in sibling order: writes up to cap, returns how many
 * there are. */
uint32_t kly_children_of(KlyEcs *ecs, KlyEntity parent, KlyEntity *out, uint32_t cap);
/* Puts child after its parent's other children (its KlySibling; works
 * deferred). */
void kly_sibling_append(KlyEcs *ecs, KlyEntity child);
/* Zone-local transform (KlyTransform from math.h: pos, rot, scale), relative
 * to the origin of the entity's zone. New values start at identity. */
extern KlyTypeId KlyTransform__kly_type;

/* A component script's timer (kly/script.h's kly_timer_*), one element of
 * the hidden `timers` field every script has. A plain type (not a
 * component), registered by every ECS after the built-in components, so
 * script modules resolve it by name wherever they load (a game, the
 * editor, a types-only host). Ticks are the game's (KlyScript.tick). */
typedef struct KlyScriptTimer {
    uint64_t id;         /* the handle: (tick it started + 1) << 12 | n */
    uint64_t due;        /* the tick it fires in */
    uint64_t period;     /* ticks between repeats; 0 = once */
    uint64_t fired_tick; /* tick + 1 of its last firing (0 = never) */
    uint32_t count;      /* times it fired */
    uint32_t state;      /* KLY_SCRIPT_TIMER_* */
    char *name;          /* "" or the name it was started with */
} KlyScriptTimer;
enum {
    KLY_SCRIPT_TIMER_RUNNING = 0,
    KLY_SCRIPT_TIMER_DONE = 1,      /* a one-shot that fired: gone at the next tick's timer pass */
    KLY_SCRIPT_TIMER_CANCELLED = 2, /* gone at the next tick's timer pass */
};

/* ---- lifecycle ---- */

typedef struct KlyEcsDesc {
    KlyJobSystem *jobs;     /* optional; systems run inline without it */
    bool editor;            /* run EditorUpdate */
} KlyEcsDesc;

KlyEcs *kly_ecs_create(const KlyEcsDesc *desc);
void kly_ecs_destroy(KlyEcs *ecs);

/* ---- entities ---- */

KlyEntity kly_entity_new(KlyEcs *ecs);
/* Creates an entity with a fixed index (used when loading saved data so that
 * entity references stay valid). Fails if the index is alive. While deferred
 * (systems, observers) the creation is queued like any structural change:
 * the call returns whether the index is free now, and if another command
 * takes the index first, the queued creation is dropped with an error. */
bool kly_entity_new_at(KlyEcs *ecs, KlyEntity e);
/* Moves a live entity to a fresh index: the same components, values and
 * GUID under a new handle, which is returned; the old handle goes stale (its
 * index is freed with an advanced generation). Everything in the ECS that
 * names the entity follows it: pairs with it as their target are renamed
 * (each holder moves, values and all, to the archetype with the new
 * target), and KlyEntity fields holding the old handle (in any component,
 * nested structs and vectors included) get the new one. No observers run
 * (no component is added or removed); modules that key state by handle
 * outside the ECS are told through relocate hooks. A save rollback uses it
 * to move entities a failed load made off the indices saved entities take
 * back. Returns 0 while deferred. */
KlyEntity kly_entity_relocate(KlyEcs *ecs, KlyEntity e);
/* Called after kly_entity_relocate moved `from` to `to` (everything in the
 * ECS already follows), in the order the hooks were added. Physics bodies,
 * animation state and other per-handle tables re-key themselves here. Adding
 * the same (fn, user) twice adds it once. */
typedef void (*KlyRelocateHook)(KlyEcs *ecs, KlyEntity from, KlyEntity to, void *user);
void kly_ecs_add_relocate_hook(KlyEcs *ecs, KlyRelocateHook fn, void *user);
void kly_ecs_remove_relocate_hook(KlyEcs *ecs, KlyRelocateHook fn, void *user);
void kly_entity_delete(KlyEcs *ecs, KlyEntity e);
bool kly_entity_alive(const KlyEcs *ecs, KlyEntity e);
/* Resolves an entity index (as stored in a pair) to the live entity. */
KlyEntity kly_entity_from_index(const KlyEcs *ecs, uint32_t index);
uint32_t kly_entity_count(const KlyEcs *ecs);

void kly_add_id(KlyEcs *ecs, KlyEntity e, KlyId id);
void kly_remove_id(KlyEcs *ecs, KlyEntity e, KlyId id);
bool kly_has_id(const KlyEcs *ecs, KlyEntity e, KlyId id);
/* NULL if absent or a tag. */
const void *kly_get_id(const KlyEcs *ecs, KlyEntity e, KlyId id);
void *kly_get_mut_id(KlyEcs *ecs, KlyEntity e, KlyId id);
/* Adds if missing; returns a writable pointer. */
void *kly_ensure_id(KlyEcs *ecs, KlyEntity e, KlyId id);
/* Copies the value in (deep copy through reflection). */
void kly_set_id(KlyEcs *ecs, KlyEntity e, KlyId id, const void *value);
/* Returns the n-th target of relation rel, or KLY_ENTITY_NULL. */
KlyEntity kly_target(const KlyEcs *ecs, KlyEntity e, KlyId rel, uint32_t n);

#define kly_add(ecs, e, T) kly_add_id((ecs), (e), KLY_ID(T))
#define kly_remove(ecs, e, T) kly_remove_id((ecs), (e), KLY_ID(T))
#define kly_has(ecs, e, T) kly_has_id((ecs), (e), KLY_ID(T))
#define kly_get(ecs, e, T) ((const T *)kly_get_id((ecs), (e), KLY_ID(T)))
#define kly_get_mut(ecs, e, T) ((T *)kly_get_mut_id((ecs), (e), KLY_ID(T)))
#define kly_ensure(ecs, e, T) ((T *)kly_ensure_id((ecs), (e), KLY_ID(T)))
#define kly_set(ecs, e, T, ...) kly_set_id((ecs), (e), KLY_ID(T), &(T)__VA_ARGS__)

/* ---- stable GUIDs ----
 * Authored and saved entities carry a 64-bit GUID that survives across
 * sessions (zone files, saves and agents refer to entities by GUID). Zone
 * entities use their zone key as GUID. Set GUIDs only through these calls,
 * which keep the GUID -> entity index up to date. */
extern KlyTypeId KlyGuid__kly_type;
typedef struct KlyGuid { uint64_t value; } KlyGuid;

void kly_entity_set_guid(KlyEcs *ecs, KlyEntity e, uint64_t guid);
/* 0 if none; for a provisional handle (made in a deferred scope), the
 * GUID set on it in that scope. */
uint64_t kly_entity_guid(const KlyEcs *ecs, KlyEntity e);
KlyEntity kly_entity_by_guid(const KlyEcs *ecs, uint64_t guid); /* NULL entity if none */
/* Deterministic GUID for entities spawned by simulation code: derived from
 * the ECS's GUID seed and a counter (both part of saved state). */
uint64_t kly_guid_next(KlyEcs *ecs);
void kly_guid_set_seed(KlyEcs *ecs, uint64_t seed, uint64_t counter);
void kly_guid_get_seed(const KlyEcs *ecs, uint64_t *seed, uint64_t *counter);
/* Random GUID from OS entropy, for editor authoring only (never simulation). */
uint64_t kly_guid_random(void);

void kly_entity_set_name(KlyEcs *ecs, KlyEntity e, const char *name);
const char *kly_entity_name(const KlyEcs *ecs, KlyEntity e);

/* Visits every id on an entity (archetype ids, then sparse ids). */
typedef void (*KlyIdVisitor)(KlyId id, void *user);
void kly_entity_each_id(const KlyEcs *ecs, KlyEntity e, KlyIdVisitor fn, void *user);

/* ---- deferred mode ----
 * While deferred, structural changes and sets are recorded into a command
 * buffer and applied on flush. Systems always run deferred. Entities created
 * while deferred get a provisional handle that is valid in later commands of
 * the same buffer, including as a pair target (kly_pair(R, provisional)), and
 * resolves to a real entity on flush.
 *
 * Commands apply in the order they were recorded, buffer by buffer, so the
 * structural result is the same as running the calls immediately: deleting
 * a parent and then adding (ChildOf, parent) to another entity leaves that
 * entity alive without the pair, while the reverse order cascades. (Reads
 * made while deferred still see the state from before the scope.) A
 * multi-threaded system's batches are contiguous slices of its chunks and
 * flush in batch order, so the order matches a single-threaded run. */
void kly_ecs_defer_begin(KlyEcs *ecs);
void kly_ecs_defer_end(KlyEcs *ecs);  /* flushes when the outermost scope ends */
bool kly_ecs_is_deferred(const KlyEcs *ecs);

/* ---- queries ---- */

typedef enum KlyAccess {
    KLY_ACCESS_READ,
    KLY_ACCESS_WRITE,
    KLY_ACCESS_NONE,   /* filter only, data not accessed */
} KlyAccess;

typedef enum KlyOper {
    KLY_OPER_AND,
    KLY_OPER_OPTIONAL,
    KLY_OPER_NOT,
} KlyOper;

#define KLY_QUERY_MAX_TERMS 16

typedef struct KlyTerm {
    KlyId id;
    KlyAccess access;
    KlyOper oper;
} KlyTerm;

typedef struct KlyQueryDesc {
    KlyTerm terms[KLY_QUERY_MAX_TERMS];
} KlyQueryDesc;

typedef struct KlyQuery KlyQuery;

typedef struct KlyIter {
    KlyEcs *ecs;
    const KlyQuery *query;
    uint32_t count;              /* rows in this batch */
    const KlyEntity *entities;
    void *fields[KLY_QUERY_MAX_TERMS];  /* NULL for tags / absent optional */
    KlyId ids[KLY_QUERY_MAX_TERMS];     /* matched id (resolves wildcards) */
    float dt;                    /* systems: fixed simulation step */
    void *ctx;                   /* systems: user context */
    /* private */
    uint32_t table_cursor, chunk_cursor, table_end;
} KlyIter;

KlyQuery *kly_query_new(KlyEcs *ecs, const KlyQueryDesc *desc);
void kly_query_free(KlyEcs *ecs, KlyQuery *q);
KlyIter kly_query_iter(KlyEcs *ecs, const KlyQuery *q);
bool kly_query_next(KlyIter *it);
uint32_t kly_query_count(KlyEcs *ecs, const KlyQuery *q);
const KlyQueryDesc *kly_query_desc(const KlyQuery *q);
#define kly_field(it, T, index) ((T *)(it)->fields[(index)])

/* Iterates every entity in a sparse component. Order = insertion order. */
uint32_t kly_sparse_count(const KlyEcs *ecs, KlyId id);
KlyEntity kly_sparse_entity(const KlyEcs *ecs, KlyId id, uint32_t i);

/* ---- systems ---- */

typedef enum KlyPhase {
    KLY_PHASE_PRE_UPDATE,
    KLY_PHASE_UPDATE,
    KLY_PHASE_POST_UPDATE,
    KLY_PHASE_PHYSICS_SYNC,
    KLY_PHASE_PRE_RENDER,
    KLY_PHASE_EDITOR_UPDATE,
    KLY_PHASE_COUNT,
} KlyPhase;

typedef void (*KlySystemFn)(KlyIter *it);

typedef struct KlySystemDesc {
    const char *name;
    KlyPhase phase;
    KlyQueryDesc query;       /* empty = run once per tick with count 0 */
    KlySystemFn fn;
    void *ctx;
    /* Extra data the system touches outside its query. */
    KlyId extra_reads[8];
    KlyId extra_writes[8];
    bool main_thread;         /* never run on a job thread */
    bool multi_threaded;      /* split the query's chunks across jobs */
    uint32_t module;          /* owner tag; kly_systems_remove_module drops them */
    /* Within a phase systems run (and flush) in ascending order, then in
     * registration order: systems registered at run time in an order that
     * depends on the session (one set per physics world) take a key that
     * doesn't. Default 0. */
    uint64_t order;
} KlySystemDesc;

typedef uint32_t KlySystemId;

KlySystemId kly_system_register(KlyEcs *ecs, const KlySystemDesc *desc);
void kly_system_set_enabled(KlyEcs *ecs, KlySystemId s, bool enabled);
void kly_systems_remove_module(KlyEcs *ecs, uint32_t module);
/* Runs one phase. Command buffers are flushed at the end, in system order,
 * each in recorded order, so results never depend on thread timing. */
void kly_ecs_run_phase(KlyEcs *ecs, KlyPhase phase, float dt);
/* One simulation tick: every phase except EditorUpdate (unless editor).
 * Every KLY_ECS_TABLE_IDLE_TICKS ticks it also frees archetype tables that
 * have been empty for that long (their slots are reused; queries visit
 * tables in creation order, and a table made again for a collected
 * archetype is a new one, visited last). */
void kly_ecs_progress(KlyEcs *ecs, float dt);
uint64_t kly_ecs_tick(const KlyEcs *ecs);
#define KLY_ECS_TABLE_IDLE_TICKS 64
/* Live archetype tables (the root table included). */
uint32_t kly_ecs_table_count(const KlyEcs *ecs);
/* Frees every empty table now (tools, tests, after a large unload); not
 * while deferred or iterating a query. Returns how many were freed. */
uint32_t kly_ecs_collect_tables(KlyEcs *ecs);

/* Execution levels the scheduler computed for a phase (for tests/tools):
 * writes the level of each system registered in that phase, in order. */
uint32_t kly_ecs_phase_levels(KlyEcs *ecs, KlyPhase phase, uint32_t *levels, uint32_t cap);
/* The module tag of each system of a phase, in the order they run. */
uint32_t kly_ecs_phase_modules(const KlyEcs *ecs, KlyPhase phase, uint32_t *modules, uint32_t cap);

/* ---- determinism ---- */

/* Hash of all simulation state: every entity's ids and reflected component
 * values, in entity order. Transient fields are skipped. */
uint64_t kly_ecs_state_hash(KlyEcs *ecs);

KLY_EXTERN_C_END

#endif
