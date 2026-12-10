/* Klytotech ECS — internal data structures shared by the ecs_*.c files. */
#ifndef KLY_ECS_INTERNAL_H
#define KLY_ECS_INTERNAL_H

#include "kly/ecs.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/thread.h"

#define KLY_CHUNK_BYTES (16 * 1024)

typedef KlyVec(uint32_t) U32Vec;

typedef struct Column {
    KlyId id;
    const KlyTypeDesc *type; /* snapshot the column's memory was laid out with */
    uint32_t size;
    uint32_t offset;         /* byte offset of this column inside a chunk */
} Column;

typedef struct Table {
    KlyId *ids;              /* sorted ascending */
    int32_t *col_of;         /* per id: column index, or -1 for tags */
    uint32_t id_count;
    uint64_t hash;
    uint32_t next_same_hash; /* chain for hash collisions, UINT32_MAX = end */
    Column *cols;
    uint32_t col_count;
    uint32_t chunk_cap;      /* rows per chunk */
    uint32_t chunk_bytes;
    KlyVec(unsigned char *) chunks;
    uint32_t count;          /* rows */
    KlyMap add_edges;        /* id -> table index */
    KlyMap remove_edges;
    bool has_pairs;
    bool freed;              /* slot free for reuse (ecs_collect_tables) */
    uint64_t empty_since;    /* tick the table last became empty */
    uint64_t seq;            /* creation sequence (KlyEcs.next_table_seq) */
} Table;

typedef struct Record {
    uint32_t table;
    uint32_t row;
    uint32_t generation;
    /* Highest generation the index has handed out: a delete moves past it,
     * so restoring an older handle (kly_entity_new_at) never makes a newer
     * one that was handed out valid again. */
    uint32_t gen_high;
    bool alive;
    bool is_target;          /* used as a pair target at some point */
    bool deleting;           /* ecs_delete_now in progress (cycle guard) */
} Record;

typedef struct Sparse {
    KlyMap index;            /* entity index -> dense slot */
    KlyVec(KlyEntity) entities;
    unsigned char *data;
    uint32_t data_cap;
    const KlyTypeDesc *type;
} Sparse;

typedef struct ComponentInfo {
    bool registered;
    const KlyTypeDesc *type;
    uint32_t flags;
    KlyComponentObserver on_add, on_remove;
    void *user;
    Sparse *sparse;
} ComponentInfo;

typedef enum CmdKind { CMD_NEW, CMD_NEW_AT, CMD_DELETE, CMD_ADD, CMD_REMOVE, CMD_SET } CmdKind;

typedef struct Cmd {
    uint8_t kind;
    KlyEntity e;
    KlyId id;
    void *data;     /* staged value for CMD_SET (owned until applied) */
    uint32_t seq;
} Cmd;

typedef struct CmdBuf {
    KlyVec(Cmd) cmds;
    KlyArena data;
    uint32_t provisional_count;
    uint32_t buffer_id;     /* tags provisional handles */
} CmdBuf;

typedef struct MatchedTable {
    uint32_t table;
    int32_t cols[KLY_QUERY_MAX_TERMS];  /* column index or -1 */
    KlyId ids[KLY_QUERY_MAX_TERMS];
} MatchedTable;

struct KlyQuery {
    KlyQueryDesc desc;
    uint32_t term_count;
    KlyVec(MatchedTable) matched;
    uint32_t slot;          /* index in ecs->queries */
};

typedef struct System {
    KlySystemDesc desc;
    KlyQuery *query;
    bool enabled;
    bool removed;
    KlyVec(KlyId) reads;
    KlyVec(KlyId) writes;
    KlyVec(CmdBuf *) bufs;  /* one per batch while running */
} System;

typedef struct RelocateHook {
    KlyRelocateHook fn;
    void *user;
} RelocateHook;

/* A table holding a pair with some target (a node of KlyEcs.target_tables). */
typedef struct TargetTable {
    uint32_t table;
    uint32_t next;  /* next node + 1, 0 = end */
    KlyId pair;
} TargetTable;

struct KlyEcs {
    KlyTypeRegistry *types;
    KlyJobSystem *jobs;
    bool editor;
    KlyVec(ComponentInfo) components; /* indexed by type id */
    U32Vec sparse_ids;      /* components stored in sparse sets, registration order */
    KlyVec(Table) tables;
    U32Vec table_order;     /* live tables by Table.seq (queries match in it) */
    uint64_t next_table_seq;
    U32Vec free_tables;     /* freed slots, reused by new tables */
    KlyMap table_by_hash;   /* hash -> first table index */
    /* Pair target index -> first node in target_uses + 1: the tables holding
     * a pair with that target, so deleting a target doesn't scan every table
     * (a long ChildOf chain makes one table per link). */
    KlyMap target_tables;
    KlyVec(TargetTable) target_uses;
    KlyVec(Record) records; /* indexed by entity index; [0] unused */
    U32Vec free_list;
    uint32_t alive_count;
    KlyVec(KlyQuery *) queries;
    KlyVec(System) systems;
    bool levels_dirty[KLY_PHASE_COUNT];
    U32Vec phase_systems[KLY_PHASE_COUNT];
    U32Vec phase_levels[KLY_PHASE_COUNT];
    int defer_depth;
    CmdBuf main_buf;
    KlyVec(CmdBuf *) buf_pool;
    uint32_t next_buffer_id;
    uint64_t tick;
    bool flushing;
    KlyMap guid_index;      /* guid -> entity */
    KlyVec(RelocateHook) relocate_hooks; /* kly_ecs_add_relocate_hook, in order */
    uint64_t guid_seed, guid_counter;
    /* Scheduler scratch, kept so running phases doesn't allocate. */
    KlyVecRaw run_scratch;   /* RunCtx per system of a phase */
    KlyVecRaw chunk_scratch; /* ChunkRef of a multi-threaded system */
};

/* storage (ecs.c) */
ComponentInfo *ecs_component(KlyEcs *ecs, KlyId id); /* for pairs: the relation */
const ComponentInfo *ecs_component_c(const KlyEcs *ecs, KlyId id);
const KlyTypeDesc *ecs_id_type(const KlyEcs *ecs, KlyId id);  /* NULL for tags */
Record *ecs_record(const KlyEcs *ecs, KlyEntity e);           /* NULL if not alive */
int32_t table_id_index(const Table *t, KlyId id);
static inline unsigned char *table_chunk(const Table *t, uint32_t row) {
    return t->chunks.data[row / t->chunk_cap];
}
static inline void *table_cell(const Table *t, uint32_t col, uint32_t row) {
    const Column *c = &t->cols[col];
    return table_chunk(t, row) + c->offset + (size_t)c->size * (row % t->chunk_cap);
}
static inline KlyEntity *table_entity_ptr(const Table *t, uint32_t row) {
    return (KlyEntity *)table_chunk(t, row) + (row % t->chunk_cap);
}
uint32_t table_chunk_rows(const Table *t, uint32_t chunk);

/* immediate operations (bypass deferral) */
KlyEntity ecs_new_now(KlyEcs *ecs);
bool ecs_new_at_now(KlyEcs *ecs, KlyEntity e);
void ecs_delete_now(KlyEcs *ecs, KlyEntity e);
void ecs_add_now(KlyEcs *ecs, KlyEntity e, KlyId id);
void ecs_remove_now(KlyEcs *ecs, KlyEntity e, KlyId id);
/* Moves *staged (initialised value) into the component, leaving staged dead. */
void ecs_set_move_now(KlyEcs *ecs, KlyEntity e, KlyId id, void *staged);
bool ecs_id_valid_target(const KlyEcs *ecs, KlyId id);

/* commands (ecs_cmd.c) */
CmdBuf *ecs_current_buffer(KlyEcs *ecs);
CmdBuf *ecs_buf_acquire(KlyEcs *ecs);
void ecs_buf_release(KlyEcs *ecs, CmdBuf *b);
void ecs_buf_reset(KlyEcs *ecs, CmdBuf *b);
void ecs_flush_buffers(KlyEcs *ecs, CmdBuf **bufs, uint32_t count);
/* Points this thread's commands at b and returns what was there before; a
 * thread waiting on jobs may run another system's batch in between, so
 * callers restore the previous binding rather than clearing it. */
typedef struct ThreadBuf {
    KlyEcs *ecs;
    CmdBuf *buf;
} ThreadBuf;
ThreadBuf ecs_set_thread_buffer(KlyEcs *ecs, CmdBuf *b);
void ecs_restore_thread_buffer(ThreadBuf prev);
/* Applies commands queued by observers during an immediate operation. */
void ecs_flush_pending(KlyEcs *ecs);
/* Children a flush put under a parent without a sibling order: appended
 * after their siblings, in the order given (the commands'). */
void ecs_sibling_fill(KlyEcs *ecs, const KlyEntity *children, uint32_t count);
KlyEntity cmd_new(KlyEcs *ecs, CmdBuf *b);
void cmd_push(CmdBuf *b, CmdKind kind, KlyEntity e, KlyId id, void *data);
void *cmd_stage(KlyEcs *ecs, CmdBuf *b, KlyId id);

/* Frees tables empty for at least min_idle ticks (ecs.c). Never while
 * deferred, iterating or flushing. Returns how many were freed. */
uint32_t ecs_collect_tables(KlyEcs *ecs, uint64_t min_idle);

/* queries (ecs_query.c) */
void ecs_queries_drop_tables(KlyEcs *ecs, const uint8_t *freed);
void ecs_query_match_table(KlyEcs *ecs, KlyQuery *q, uint32_t table);
void ecs_queries_on_new_table(KlyEcs *ecs, uint32_t table);
void ecs_queries_rematch_all(KlyEcs *ecs);

/* systems (ecs_system.c) */
void ecs_systems_free(KlyEcs *ecs);

#endif
