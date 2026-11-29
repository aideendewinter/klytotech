/* Klytotech streaming — internal structures shared by the stream_*.c files.
 *
 * Per tick: stream_drain_completions -> stream_compute_desired ->
 * stream_apply_budgets -> stream_select_hlod -> stream_apply_residency ->
 * stream_schedule. Everything that decides is driven by maps and vectors
 * whose order depends only on the call sequence; anything that calls back
 * into the loader walks records sorted by key. */
#ifndef KLY_STREAM_INTERNAL_H
#define KLY_STREAM_INTERNAL_H

#include "kly/log.h"
#include "kly/mem.h"
#include "kly/stream.h"
#include "kly/thread.h"

#include <stdlib.h>

enum { CONTENT_UNKNOWN = -1 };

typedef enum BlobState {
    BLOB_NONE,
    BLOB_READING,
    BLOB_READ,                /* file in memory (enough for Full unless generated) */
    BLOB_GENERATING,
    BLOB_GENERATED,
    BLOB_FAILED,
} BlobState;

/* Scheduling classes, in priority order. */
typedef enum Klass {
    CLASS_ACTIVE,
    CLASS_FULL_NEIGHBOUR,
    CLASS_PORTAL,
    CLASS_HINT,
    CLASS_PREDICTION,         /* also paired-world mirrors */
    CLASS_LOD,
    CLASS_BAKE,
    CLASS_NONE,
} Klass;

typedef struct ZoneRec {
    KlyZoneRef ref;
    int8_t content;           /* CONTENT_UNKNOWN, 0, 1 */
    bool generated;
    uint8_t blob_state;       /* BlobState */
    KlyZoneBlob blob;
    size_t known_size;        /* last blob size seen (kept for budgeting) */
    bool inst;
    /* desired, valid when want_tick == streamer tick */
    uint32_t want_tick;
    uint8_t desired;          /* KlyTier */
    uint8_t klass;
    int64_t sub;              /* sub-priority within the class (lower first) */
    bool want_file;           /* some wish needs the zone file (Prefetch, Full, Active) */
    bool denied;              /* cut back by a budget this tick */
    double dist;              /* metres from the nearest focus in its world */
    /* presentation */
    float full_alpha;
    bool full_rendered;
} ZoneRec;
typedef KlyVec(ZoneRec *) ZoneRecVec;

typedef enum NodeState {
    NODE_NONE,
    NODE_LOADING,
    NODE_RESIDENT,
    NODE_FAILED,
} NodeState;

typedef struct NodeRec {
    KlyHlodKey key;
    uint64_t id;
    uint8_t state;            /* NodeState */
    void *handle;
    size_t size, known_size;
    uint32_t want_tick;       /* wanted (selected, not denied) this tick */
    bool selected;
    bool baking;
    bool restale;             /* its zone changed while baking: bake again */
    bool reload;              /* re-baked while loading: reload when done */
    double dist;
    float alpha;
    bool rendered;
} NodeRec;
typedef KlyVec(NodeRec *) NodeRecVec;

typedef struct HintZone {
    KlyZoneRef ref;
    int64_t sub;              /* deadline-derived priority */
} HintZone;
typedef KlyVec(HintZone) HintZoneVec;

typedef struct Hint {
    KlyStreamHint id;
    KlyTier tier;
    HintZoneVec zones;
    bool unsaved;             /* kly_stream_hint_set_saved: its owner makes it again after a load */
} Hint;
typedef KlyVec(Hint) HintVec;

typedef struct ViewSlot {
    bool used;
    KlyStreamView view;
} ViewSlot;

typedef enum ReqKind {
    REQ_READ,
    REQ_GENERATE,
    REQ_HLOD,
    REQ_BAKE,
} ReqKind;

/* One loader request; owned by the job while in flight, then queued as
 * its own completion. */
typedef struct Request {
    KlyStreamer *s;
    uint8_t kind;             /* ReqKind */
    uint8_t klass;
    int64_t sub;
    uint64_t id;              /* zone key or HLOD id: completion sort key */
    KlyZoneRef zone;
    KlyHlodKey node;
    KlyZoneBlob blob;
    void *handle;
    size_t size;
    uint64_t seed;
    bool ok;
} Request;
typedef KlyVec(Request *) RequestVec;

typedef struct StaleNode {
    KlyHlodKey key;
    uint64_t id;
} StaleNode;

/* Per-tick working sets, kept between ticks so steady state doesn't
 * allocate (contents are rebuilt from scratch every time). */
typedef struct Pair {
    uint64_t parent, child;
} Pair;
typedef KlyVec(Pair) PairVec;
typedef KlyVec(KlyHlodKey) KeyVec;
typedef struct Ranked {
    ZoneRec *z;
    uint64_t hops;
} Ranked;
typedef KlyVec(Ranked) RankedVec;
typedef struct Want {
    uint8_t kind, klass;
    int64_t sub;
    uint64_t id;
    ZoneRec *zone;
    NodeRec *node;
} Want;
typedef KlyVec(Want) WantVec;

typedef struct StreamScratch {
    ZoneRecVec zones;
    NodeRecVec nodes, ranked;
    RankedVec full, prefetch;
    KlyMap hops, cut_nodes, cut_full, unready, unready_below;
    KeyVec cut_keys, cut_out, cut_stack;
    PairVec cut_pairs;
    WantVec wants;
    RequestVec done;
} StreamScratch;

struct KlyStreamer {
    KlyStreamDesc desc;
    KlyProject *project;
    uint32_t tick;
    double now;

    KlyVec(ViewSlot) views;
    KlyVec(KlyZoneKey) portal_zones;
    HintVec hints;
    KlyStreamHint next_hint;

    ZoneRecVec zones;         /* records, any order */
    KlyMap zone_by_key;       /* zone key -> ZoneRec* */
    ZoneRecVec wants;         /* records wanted this tick, in want order */
    NodeRecVec nodes;
    KlyMap node_by_id;        /* HLOD id -> NodeRec* */
    KlyVec(KlyHlodKey) selected; /* sorted */
    KlyVec(StaleNode) stale;  /* insertion order; sorted when read */
    KlyMap stale_by_id;       /* HLOD id -> 1 */

    /* completions */
    KlyMutex lock;
    RequestVec done;          /* guarded by lock */
    KlyJobCounter counter;
    uint32_t inflight;
    uint32_t zone_inflight;   /* of which zone reads and generates */

    KlyStreamStats stats;
    KlyZoneEdgeVec edges;     /* scratch */
    StreamScratch scratch;
};

/* ---- shared helpers ---- */

ZoneRec *stream_zone(const KlyStreamer *s, KlyZoneKey key);
ZoneRec *stream_zone_ensure(KlyStreamer *s, KlyZoneRef ref);
/* Records sorted by zone key, in out (cleared first). */
void stream_zones_sorted(const KlyStreamer *s, ZoneRecVec *out);
bool stream_zone_has_content(KlyStreamer *s, ZoneRec *z);
bool stream_blob_ready_for_full(const ZoneRec *z);
bool stream_blob_resident(const ZoneRec *z);
KlyTier stream_resident_tier(const KlyStreamer *s, const ZoneRec *z);

NodeRec *stream_node(const KlyStreamer *s, KlyHlodKey key);
NodeRec *stream_node_ensure(KlyStreamer *s, KlyHlodKey key);
bool stream_node_ready(const KlyStreamer *s, const NodeRec *n);
void stream_sort_selected(KlyStreamer *s);

/* Distance from a world point to a zone's core bounds (metres). */
double stream_zone_distance(KlyWorld *w, KlyZoneKey zone, KlyDVec3 p);
KlyDVec3 stream_view_camera(const KlyStreamView *v, KlyWorld *w);

/* ---- tick stages ---- */

void stream_drain_completions(KlyStreamer *s);
void stream_compute_desired(KlyStreamer *s);
void stream_apply_budgets(KlyStreamer *s);
void stream_select_hlod(KlyStreamer *s);
void stream_apply_residency(KlyStreamer *s);
void stream_schedule(KlyStreamer *s);
void stream_release_all(KlyStreamer *s);

static inline bool stream_wanted(const KlyStreamer *s, const ZoneRec *z) { return z->want_tick == s->tick; }

#endif
