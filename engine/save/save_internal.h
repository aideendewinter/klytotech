/* Klytotech save — internal structures shared by the save_*.c files.
 *
 * Entity records are op lists, the same encoding for baselines, zone deltas,
 * runtime spawns and global entities:
 *
 *   u32 op_count, then per op:
 *     u8 code, str component_name,
 *     [u64 target_guid]            PAIR / UNPAIR
 *     [u8 has_value]               PAIR
 *     [u32 len, reflected binary]  SET, PAIR with a value
 *
 * Values are length-prefixed so a record can be walked (and unknown
 * components skipped) without the component's type. A full record lists ops
 * sorted by (name, target); a delta lists removals first, then changes.
 *
 * Zone chunk payload (the canonical bytes kept in memory and in files):
 *   varu tombstone_count, u64 guid...                (ascending)
 *   varu record_count, { u64 guid, u8 flags, u32 len, ops }  (ascending guid)
 *
 * Global chunk payload:
 *   varu tombstone_count, u64 guid...
 *   varu record_count, { u64 guid, u64 zone_key, u32 len, ops } */
#ifndef KLY_SAVE_INTERNAL_H
#define KLY_SAVE_INTERNAL_H

#include "kly/log.h"
#include "kly/mem.h"
#include "kly/save.h"

enum {
    OP_SET = 1,    /* component value (full or delta) */
    OP_REMOVE = 2, /* component removed since the baseline */
    OP_TAG = 3,    /* zero-size component present */
    OP_PAIR = 4,   /* relationship pair present (optionally with a value) */
    OP_UNPAIR = 5, /* relationship pair removed since the baseline */
};

enum { REC_SPAWN = 1 };

typedef KlyVec(uint8_t) ByteVec;
typedef KlyVec(KlyEntity) EntityVec;
typedef KlyVec(uint64_t) U64Vec;

typedef struct SaveOp {
    uint8_t code;
    KlyStr name;
    uint64_t target;
    const uint8_t *val;
    uint32_t val_len;
    bool has_val;
} SaveOp;
typedef KlyVec(SaveOp) SaveOpVec;

/* A record inside a payload (points into its bytes). */
typedef struct SaveRec {
    uint64_t guid;
    uint64_t zone;           /* global records */
    uint8_t flags;
    const uint8_t *ops;
    uint32_t ops_len;
} SaveRec;
typedef KlyVec(SaveRec) SaveRecVec;

typedef struct SavePayload {
    U64Vec tombs;
    SaveRecVec recs;
} SavePayload;

/* Baseline entry: offset/length into SaveZone.base_bytes. */
typedef struct SaveBase {
    uint64_t guid;
    uint32_t off, len;
} SaveBase;

typedef struct SaveZone {
    uint64_t key;
    bool loaded;
    ByteVec chunk;           /* canonical payload; while loaded: prior tombstones + orphans */
    /* Baseline (loaded zones only). */
    KlyVec(SaveBase) base;
    KlyBinWriter base_bytes;
    KlyMap base_index;       /* guid -> index in base */
    KlyMap displaced;        /* guid -> entity that held the GUID before this zone loaded */
    KlyMap authored_globals; /* guid -> 1: global entities the zone file itself provides */
} SaveZone;

typedef struct SaveParked {
    uint64_t guid, zone;
    ByteVec ops;
} SaveParked;

typedef struct SaveRngTrack {
    char *name;
    KlyRng *rng;
} SaveRngTrack;

typedef struct SaveRngPending {
    char *name;
    KlyRng state;
} SaveRngPending;

/* An op whose entity reference (relation target or entity field) named an
 * entity that wasn't loaded when it was applied: one op record, retried
 * when further zones load (kly_save_drop_unresolved ends that). */
typedef struct SavePending {
    uint64_t guid, zone; /* the entity the op applies to, its zone */
    ByteVec op;
} SavePending;

typedef struct SaveUnknownChunk {
    uint32_t id;
    uint64_t key;
    ByteVec bytes;
} SaveUnknownChunk;

struct KlySave {
    KlyEcs *ecs;
    KlyId profile_id;
    KlyQuery *profile_query;     /* every entity with a SaveProfile */
    KlyVec(SaveZone *) zones;
    KlyMap zone_index;           /* key -> index in zones */
    KlyVec(SaveParked) parked;   /* offline global entities */
    KlyMap parked_index;         /* guid -> index in parked */
    KlyMap global_tombs;         /* guid -> 1: destroyed global entities */
    KlyMap known_globals;        /* guid -> entity: globals seen live this session */
    KlyMap live_guid;            /* guid -> entity: zone-local entities the save placed or saw */
    KlyMap excluded;             /* component id -> 1 */
    KlyVec(SaveRngTrack) rngs;
    KlyVec(SaveRngPending) pending_rngs;
    KlyVec(KlySaveChunkDesc) chunks;
    KlyVec(SaveUnknownChunk) unknown;
    KlyBinWriter scratch;
    /* guid -> entity handle of every saved entity before a load that is
     * being rolled back: entities the rollback recreates take their old
     * handles back (save_new_entity). Empty otherwise. */
    KlyMap restore_handles;
    KlyMap restore_index; /* entity index -> handle, the same entities */
    KlyVec(SavePending) pending; /* ops with references not resolved yet */
    bool unresolved;             /* set by the read context: a GUID named no live entity */
    bool retrying;               /* applying pending ops (don't queue them again) */
};

/* ---- save_record.c ---- */

KlySerialCtx save_write_ctx(KlySave *s);
KlySerialCtx save_read_ctx(KlySave *s, KlyStrBuf *warnings);
KlySaveProfileKind save_entity_profile(const KlySave *s, KlyEntity e, bool *agent);
/* Assigns a deterministic GUID (kly_guid_next) if the entity has none. */
uint64_t save_ensure_guid(KlySave *s, KlyEntity e);
/* Full record of the entity. Returns the op count. */
uint32_t save_write_full(KlySave *s, KlyEntity e, KlyBinWriter *w);
/* Delta against a baseline record; returns the op count (0 = unchanged, and
 * nothing is left in w). `fields` accumulates top-level fields written. */
uint32_t save_write_delta(KlySave *s, KlyEntity e, const uint8_t *base, uint32_t base_len,
                          KlyBinWriter *w, uint32_t *fields);
bool save_ops_parse(const uint8_t *ops, size_t len, SaveOpVec *out);
/* Applies ops onto a live entity. Warnings go to `warnings` (may be NULL). */
void save_ops_apply(KlySave *s, KlyEntity e, const uint8_t *ops, uint32_t len, KlyStrBuf *warnings);
/* Applies the pending ops whose references resolve now (the rest stay). */
void save_retry_pending(KlySave *s);
/* Drops the pending ops of entities of one zone (it unloads). */
void save_pending_drop_zone(KlySave *s, uint64_t zone);
/* Removes every saveable id the record doesn't list (reverting to it). */
void save_strip_to(KlySave *s, KlyEntity e, const uint8_t *ops, uint32_t len);
/* Decodes every value with the current types without touching the ECS:
 * returns false on structural corruption, appends migration warnings. */
bool save_ops_validate(KlySave *s, const uint8_t *ops, uint32_t len, KlyStrBuf *warnings);
/* Calls fn for each component name used in ops. */
void save_ops_names(const uint8_t *ops, uint32_t len, void (*fn)(KlyStr name, void *u), void *u);

/* ---- save.c ---- */

SaveZone *save_zone_get(KlySave *s, uint64_t key, bool create);
bool save_payload_parse_zone(const uint8_t *p, size_t n, SavePayload *out);
bool save_payload_parse_global(const uint8_t *p, size_t n, SavePayload *out);
void save_payload_free(SavePayload *pl);
/* Writes the zone's chunk payload as it would be saved now. */
void save_zone_snapshot(KlySave *s, SaveZone *z, KlyBinWriter *w, KlySaveZoneInfo *info);
/* Writes the global chunk payload. */
void save_globals_snapshot(KlySave *s, KlyBinWriter *w);
/* Applies the zone's stored payload onto its live (baseline) state. */
void save_zone_apply(KlySave *s, SaveZone *z, KlyStrBuf *warnings);
/* Materializes parked globals of `zone_key` (or, with at_load, of every
 * loaded zone and of no zone) and applies those zones' chunks. */
void save_materialize_and_apply(KlySave *s, uint64_t zone_key, bool at_load, KlyStrBuf *warnings);
void save_revert_loaded_zones(KlySave *s);
/* New entity carrying `guid`: during a rollback, the handle it had before
 * the failed load when that index is free. */
KlyEntity save_new_entity(KlySave *s, uint64_t guid);
void save_parked_clear(KlySave *s);
void save_parked_add(KlySave *s, uint64_t guid, uint64_t zone, const uint8_t *ops, uint32_t len);
uint64_t save_zone_of(const KlySave *s, KlyEntity e);
void save_gather_zone(KlySave *s, KlyEntity zone_ent, EntityVec *out);
void save_gather_profiled(KlySave *s, EntityVec *out);
/* Profiled entities, then the static content of loaded zones that has a
 * baseline (every entity a save can recreate). */
void save_gather_saved(KlySave *s, EntityVec *out);
bool save_is_global(const KlySave *s, KlyEntity e);

/* Sorted helpers. */
void save_sort_u64(uint64_t *v, uint32_t n);

#endif
