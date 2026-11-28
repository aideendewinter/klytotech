/* Klytotech — save games and save profiles.
 *
 * Every entity has a save profile (the SaveProfile component; absent = None)
 * that decides what a save stores about it:
 *
 *   None       nothing while untouched (rebuilt from the zone file or its
 *              generator); an authored one that game code changes (a
 *              component added or removed, a field set, a relation, the
 *              entity destroyed) is saved like a ZoneLocal one; entities
 *              made at run time without a profile are never saved
 *   ZoneLocal  field-level deltas from the zone's baseline, tombstones for
 *              destroyed authored entities, full records for runtime spawns;
 *              stored in that zone's chunk
 *   Global     full reflected state (player, NPCs, quest items), kept while
 *              the entity's zone is unloaded; stored in the global chunk
 *
 * Zone lifecycle contract with streaming (the save never loads zones itself):
 *
 *   1. The loader instantiates a zone's authored/generated entities, each
 *      with its stable GUID and an (InZone, zone_entity) pair, where the zone
 *      entity's GUID is the zone key. It instantiates *everything*, including
 *      entities a save destroyed: their authored state is the baseline.
 *   2. kly_save_zone_loaded(save, zone_key) captures that state as the
 *      baseline, then applies the zone's pending chunk (tombstones delete,
 *      deltas patch, spawns are recreated) and materializes the zone's
 *      offline global entities.
 *   3. Before unloading, kly_save_zone_unloading(save, zone_key) folds the
 *      zone's live changes into its in-memory chunk and parks its global
 *      entities. The streamer then destroys the zone's entities.
 *
 * Chunks of unloaded zones stay in memory (they are small) and are written
 * to every save. An entity whose (InZone, z) changes is written as a spawn
 * in its new zone's chunk and a tombstone in its baseline zone's chunk.
 *
 * Saving is canonical: the same state always gives the same bytes (zones by
 * key, records by GUID, components by name). Loading migrates component data
 * by field name, so saves survive component layout changes; warnings are
 * collected and returned. Corrupt or truncated files fail without touching
 * any state.
 *
 * Main thread only. Other modules (agents) add chunks through
 * kly_save_register_chunk. */
#ifndef KLY_SAVE_H
#define KLY_SAVE_H

#include "ecs.h"
#include "rng.h"
#include "serial.h"

KLY_EXTERN_C_BEGIN

/* ---- the SaveProfile component ---- */

typedef enum KlySaveProfileKind {
    KLY_SAVE_NONE = 0,
    KLY_SAVE_ZONE_LOCAL = 1,
    KLY_SAVE_GLOBAL = 2,
} KlySaveProfileKind;

/* Reflected as "SaveProfile" with an enum field "kind" ("SaveProfileKind":
 * None / ZoneLocal / Global). `agent` marks a global entity owned by the
 * offscreen agent simulation: the save module skips it and the agent
 * module's chunk carries its state instead. */
typedef struct KlySaveProfile {
    KlySaveProfileKind kind;
    bool agent;
} KlySaveProfile;
extern KlyTypeId KlySaveProfile__kly_type;

/* Registers SaveProfileKind and SaveProfile (idempotent). kly_save_create
 * calls it; call it earlier to set profiles before the save exists. */
void kly_save_register_types(KlyEcs *ecs);
void kly_save_set_profile(KlyEcs *ecs, KlyEntity e, KlySaveProfileKind kind);
KlySaveProfileKind kly_save_profile(const KlyEcs *ecs, KlyEntity e);

/* ---- context ---- */

typedef struct KlySave KlySave;

KlySave *kly_save_create(KlyEcs *ecs);
void kly_save_destroy(KlySave *save);
KlyEcs *kly_save_ecs(const KlySave *save);

/* Component types that are never saved (render caches, physics handles).
 * Individual fields are excluded with the reflection `transient` flag.
 * KlyGuid and (InZone, *) are always handled by the save itself. */
void kly_save_exclude_component(KlySave *save, KlyId component);
bool kly_save_component_excluded(const KlySave *save, KlyId component);

/* Designer RNG streams saved by name, so loading continues the sequences.
 * The pointer must stay valid until untracked or the save is destroyed. A
 * stream loaded from a save before it was tracked is restored on tracking. */
void kly_save_track_rng(KlySave *save, const char *name, KlyRng *rng);
void kly_save_untrack_rng(KlySave *save, const char *name);

/* ---- extension chunks ----
 * Modules add their own chunks (the agent table, quest logs) by id. `write`
 * appends the payload; `read` gets exactly that payload back on load, after
 * the save's own chunks are applied. `clear` (optional) runs instead of
 * `read` when a loaded file has no such chunk.
 *
 * Loads are atomic: `validate` runs on the payload with every other chunk's
 * validation, before any state changes, and a false return fails the load
 * untouched. A `read` that fails anyway (a chunk without `validate`, or one
 * that disagrees with it) fails the load after the commit; the save then
 * loads back a snapshot it took of the state before the commit, so the
 * saved state (and every chunk, read again from its snapshot payload) is
 * as it was. Entities come back with their identity: each saved entity the
 * rollback recreates takes back the handle (index and generation) it had
 * before the load, so handles game code kept stay valid (a non-saved entity
 * that took such an index meanwhile keeps it, and the saved one gets a new
 * handle). `validate` is still the cheaper path for payloads that can be
 * malformed. */
#define KLY_SAVE_FOURCC(a, b, c, d) \
    ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define KLY_SAVE_CHUNK_STATE KLY_SAVE_FOURCC('S', 'T', 'A', 'T')  /* reserved */
#define KLY_SAVE_CHUNK_GLOBAL KLY_SAVE_FOURCC('G', 'L', 'O', 'B') /* reserved */
#define KLY_SAVE_CHUNK_ZONE KLY_SAVE_FOURCC('Z', 'O', 'N', 'E')   /* reserved */
#define KLY_SAVE_CHUNK_AGENTS KLY_SAVE_FOURCC('A', 'G', 'N', 'T') /* agents module */

typedef struct KlySaveChunkDesc {
    uint32_t id;
    const char *name;
    void (*write)(void *user, KlyBinWriter *w);
    /* Return false (with a message in `warnings`) to fail the load. */
    bool (*read)(void *user, KlyBinReader *r, KlyStrBuf *warnings);
    void (*clear)(void *user);
    void *user;
    /* Checks the payload without touching any state (optional, see above). */
    bool (*validate)(void *user, KlyBinReader *r, KlyStrBuf *warnings);
} KlySaveChunkDesc;

bool kly_save_register_chunk(KlySave *save, const KlySaveChunkDesc *desc);
void kly_save_unregister_chunk(KlySave *save, uint32_t id);

/* ---- zone lifecycle (called by streaming) ---- */

/* Baseline capture alone: records the current state of the zone's
 * zone-local and static (no profile, with a GUID) entities as the
 * reference for deltas. kly_save_zone_loaded
 * calls it; use it directly for zones that have no saved chunk to apply. */
void kly_save_capture_baseline(KlySave *save, uint64_t zone_key);
/* Baseline capture, then apply the zone's chunk and materialize its offline
 * global entities. The zone entity (GUID = zone_key) must exist. */
bool kly_save_zone_loaded(KlySave *save, uint64_t zone_key);
/* Folds the zone's live state into its chunk and parks its global entities.
 * Does not destroy entities: the caller does, right after. */
void kly_save_zone_unloading(KlySave *save, uint64_t zone_key);
bool kly_save_zone_is_loaded(const KlySave *save, uint64_t zone_key);

/* What the zone's chunk would contain if written now. */
typedef struct KlySaveZoneInfo {
    bool loaded;
    uint32_t tombstones;
    uint32_t deltas;      /* records patching a baseline entity */
    uint32_t spawns;      /* full records of entities not in the baseline */
    uint32_t orphans;     /* deltas whose entity the zone no longer has (kept) */
    uint32_t fields;      /* top-level fields written in delta records */
    uint32_t bytes;       /* payload size */
} KlySaveZoneInfo;
bool kly_save_zone_info(KlySave *save, uint64_t zone_key, KlySaveZoneInfo *out);
/* Zones that have a chunk or are loaded, sorted by key. Returns the total. */
uint32_t kly_save_zones(const KlySave *save, uint64_t *keys, uint32_t cap);
/* Global entities currently parked (their zone is unloaded). */
uint32_t kly_save_offline_global_count(const KlySave *save);
/* Saved references (relation targets, entity fields) to entities that
 * weren't loaded when their record was applied, usually of a zone that
 * loads right after: retried each time a zone loads, applied once their
 * entity is there. The runtime drops those still unresolved after each
 * residency pass (a tick's, a settle's), so a reference never lands ticks
 * after its record was applied. */
void kly_save_drop_unresolved(KlySave *save);
uint32_t kly_save_unresolved_count(const KlySave *save);

/* ---- files ---- */

typedef struct KlySaveReport {
    KlyStrBuf warnings;   /* one per line: migrations, unknown components, ... */
    uint32_t warning_count;
    char error[256];      /* set when the load fails */
} KlySaveReport;
void kly_save_report_free(KlySaveReport *report);

#define KLY_SAVE_VERSION 1u

/* Serialises the whole save (canonical bytes). */
void kly_save_write_mem(KlySave *save, KlyBinWriter *out);
/* Writes atomically (temp file + rename). */
bool kly_save_write_file(KlySave *save, const char *path);
/* Replaces the save's state with the file's. Loaded zones are reverted to
 * their baselines and the file's chunks applied; global entities are
 * recreated. On failure nothing changes. `report` may be NULL. */
bool kly_save_read_mem(KlySave *save, const void *data, size_t size, KlySaveReport *report);
bool kly_save_read_file(KlySave *save, const char *path, KlySaveReport *report);

/* ---- verification ---- */

/* Hash of everything a save would capture about live entities and parked
 * data, independent of entity indices and component ids (entities by GUID,
 * components by name, references by GUID). Two worlds with equal hashes
 * produce identical saves. Assigns GUIDs to saveable entities lacking one. */
uint64_t kly_save_state_hash(KlySave *save);
/* The same for one entity (full record + zone key). */
uint64_t kly_save_entity_hash(KlySave *save, KlyEntity e);

KLY_EXTERN_C_END

#endif
