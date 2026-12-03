/* Klytotech — agents and offscreen simulation.
 *
 * Agents are global entities that keep living while their zone is unloaded.
 * Offscreen, each agent is a record in an agent table owned by a
 * lowest-priority background thread that never touches the ECS: a reflected
 * state value (the designer's type), its own RNG stream, a place on a coarse
 * route graph and a schedule of events. When its zone reaches the Full tier
 * the agent is materialized into a normal entity; when the zone drops below
 * Full it is dematerialized back into the table.
 *
 * Determinism. The table advances in simulation time (microseconds), never
 * wall-clock time. Only agents whose next event is due are processed, in
 * (time, agent GUID) order. The main thread hands over work at frame
 * boundaries: each frame carries the messages posted during it (applied at
 * the frame's start time) and advances the target time by dt. Whether the
 * thread keeps up, falls behind and catches up in batches, or is replaced by
 * synchronous processing, it executes exactly the same sequence, so the table
 * after N frames is identical. Outbound messages are delivered a fixed number
 * of frames after the frame that produced them (`latency_frames`); if the
 * thread is further behind than that, the main thread does the remaining
 * work itself instead of waiting. Handoff and saving catch the table up to
 * the current time first, under the same lock.
 *
 * Behavior belongs to the designer: an agent type supplies the state type
 * and the offline update, materialize and dematerialize functions. The
 * engine provides the table, thread, routes, handoff and saving.
 *
 * Threading: every function here is called from the main thread. Offline
 * updates run on the agent thread (or inside the main thread while it
 * catches up) and may only use the KlyAgentCtx helpers below. */
#ifndef KLY_AGENTS_H
#define KLY_AGENTS_H

#include "ecs.h"
#include "math.h"
#include "rng.h"
#include "save.h"

KLY_EXTERN_C_BEGIN

#define KLY_ROUTE_NONE UINT32_MAX

/* ---- route graph ----
 * Nodes are waypoints (zone entrances and exits baked from the navmesh, plus
 * points of interest) tagged with their zone key; positions are global.
 * Edges are directed with a travel time; portal edges connect zones in any
 * world and are traversed without position interpolation. */

typedef struct KlyRouteGraph KlyRouteGraph;

typedef enum KlyRouteEdgeFlags {
    KLY_ROUTE_PORTAL = 1 << 0,
} KlyRouteEdgeFlags;

typedef struct KlyRouteNode {
    uint64_t zone_key;
    KlyDVec3 pos;
    uint64_t tag;      /* designer data: "market", "bed", ... */
} KlyRouteNode;

typedef struct KlyRouteEdge {
    uint32_t from, to;
    uint64_t cost_us;  /* travel time */
    uint32_t flags;    /* KlyRouteEdgeFlags */
    bool enabled;
} KlyRouteEdge;

typedef KlyVec(uint32_t) KlyRouteEdgeList;

typedef struct KlyRoutePath {
    KlyRouteEdgeList edges; /* in travel order */
    uint64_t cost_us;
} KlyRoutePath;

KlyRouteGraph *kly_route_graph_create(void);
void kly_route_graph_destroy(KlyRouteGraph *g);
KlyRouteGraph *kly_route_graph_clone(const KlyRouteGraph *g);
uint32_t kly_route_add_node(KlyRouteGraph *g, uint64_t zone_key, KlyDVec3 pos, uint64_t tag);
/* Directed edge; returns its index. */
uint32_t kly_route_add_edge(KlyRouteGraph *g, uint32_t from, uint32_t to, double cost_s, uint32_t flags);
/* Both directions; returns the index of the from -> to edge (the reverse is +1). */
uint32_t kly_route_add_link(KlyRouteGraph *g, uint32_t a, uint32_t b, double cost_s, uint32_t flags);
uint32_t kly_route_node_count(const KlyRouteGraph *g);
uint32_t kly_route_edge_count(const KlyRouteGraph *g);
const KlyRouteNode *kly_route_node(const KlyRouteGraph *g, uint32_t node);
const KlyRouteEdge *kly_route_edge(const KlyRouteGraph *g, uint32_t edge);
void kly_route_set_edge_enabled(KlyRouteGraph *g, uint32_t edge, bool enabled);
void kly_route_set_edge_cost(KlyRouteGraph *g, uint32_t edge, double cost_s);
/* Deterministic shortest path (Dijkstra over enabled edges). On equal cost
 * the first predecessor found wins: nodes settle in (distance, node index)
 * order and their edges are scanned in edge index order, so the result
 * depends only on the graph. False if unreachable. */
bool kly_route_find_path(const KlyRouteGraph *g, uint32_t from, uint32_t to, KlyRoutePath *out);
void kly_route_path_free(KlyRoutePath *p);
/* Nearest node in a zone (any zone if zone_key is 0); ties to lower index. */
uint32_t kly_route_nearest_node(const KlyRouteGraph *g, uint64_t zone_key, KlyDVec3 pos);
/* Hash of the graph's structure and costs (saves check it). */
uint64_t kly_route_graph_hash(const KlyRouteGraph *g);

/* ---- agent types ---- */

typedef struct KlyAgents KlyAgents;
typedef struct KlyAgentCtx KlyAgentCtx;

/* Where an agent is, for materialize (estimated) and dematerialize (filled
 * in by the designer: pos, optionally node / dest_node). */
typedef struct KlyAgentPlacement {
    uint64_t guid;
    uint32_t type;
    uint64_t zone_key;
    KlyDVec3 pos;          /* interpolated along the current edge, then snapped */
    uint32_t node;         /* last node reached (KLY_ROUTE_NONE: pick nearest to pos) */
    uint32_t next_node;    /* KLY_ROUTE_NONE when not travelling */
    float edge_progress;   /* 0..1 along node -> next_node */
    uint32_t dest_node;    /* final destination or KLY_ROUTE_NONE */
    double now_s;          /* simulation time */
    double since_update_s; /* time since the last offline update: progress into the activity */
} KlyAgentPlacement;

typedef void (*KlyAgentOfflineFn)(KlyAgentCtx *ctx);
/* Creates the full entity from abstract state. The module then sets the
 * entity's GUID to the agent's, adds KlyAgent, the type's tag, (InZone, z)
 * if missing and a Global agent SaveProfile. Return 0 to refuse. */
typedef KlyEntity (*KlyAgentMaterializeFn)(KlyEcs *ecs, const KlyAgentPlacement *at, const void *state,
                                           void *user);
/* Writes the entity's state back into `state` and its position into `at`.
 * Must not delete the entity (the module does after handoff; saving calls
 * this on live agents too). */
typedef void (*KlyAgentDematerializeFn)(KlyEcs *ecs, KlyEntity e, void *state, KlyAgentPlacement *at,
                                        void *user);

typedef struct KlyAgentTypeDesc {
    const char *name;
    const KlyTypeDesc *state_type;   /* reflected struct; saved with the agent */
    KlySystemFn online_system;       /* ECS system over this type's materialized agents (optional) */
    KlyAgentOfflineFn offline_update;
    float offline_tick;              /* seconds of simulation time between offline updates */
    KlyAgentMaterializeFn materialize;
    KlyAgentDematerializeFn dematerialize;
    void *user;
} KlyAgentTypeDesc;

/* Descriptor of an X-macro component, for KlyAgentTypeDesc.state_type. */
#ifndef KLY_TYPE
#define KLY_TYPE(T) (T##__kly_desc())
#endif

/* The component on materialized agents ("KlyAgent"). */
typedef struct KlyAgent {
    uint64_t guid;
    uint32_t type;
} KlyAgent;
extern KlyTypeId KlyAgent__kly_type;

/* ---- the agent table ---- */

typedef struct KlyAgentsDesc {
    KlyEcs *ecs;                     /* for handoff and online systems */
    const KlyRouteGraph *routes;     /* copied; NULL = empty graph */
    uint64_t world_seed;             /* agent RNG streams; 0 = kly_rng_world_seed() */
    bool synchronous;                /* no thread: frames run inside kly_agents_frame */
    uint32_t latency_frames;         /* outbound delivery delay in frames (default 0) */
    uint32_t batch_events;           /* events per locked slice on the thread (default 256) */
    /* Navmesh snapping hook for materialization (optional). */
    void (*snap)(void *user, uint64_t zone_key, KlyDVec3 *pos);
    void *user;
} KlyAgentsDesc;

KlyAgents *kly_agents_create(const KlyAgentsDesc *desc);
/* Registers KlyAgent (what kly_agents_create does) without the system, for
 * an ECS that only reads and writes zones (the editor). Returns its id. */
KlyId kly_agents_register_components(KlyEcs *ecs);
void kly_agents_destroy(KlyAgents *a);
/* Registry for agent state types and the types they nest (register nested
 * types here before the agent type). */
KlyTypeRegistry *kly_agents_types(KlyAgents *a);
/* Returns the type index (>= 1), 0 on error. */
uint32_t kly_agent_type_register(KlyAgents *a, const KlyAgentTypeDesc *desc);
uint32_t kly_agent_type_find(const KlyAgents *a, const char *name);

/* ---- main -> agents (queued, applied at the next frame boundary) ---- */

/* Adds an offscreen agent at a route node. state NULL = default value. */
bool kly_agents_add(KlyAgents *a, uint32_t type, uint64_t guid, const void *state, uint32_t node);
/* Removes an agent; deletes its entity now if it is materialized. */
void kly_agents_remove(KlyAgents *a, uint64_t guid);

typedef struct KlyAgentEvent {
    uint32_t kind;
    uint64_t a, b;
} KlyAgentEvent;
/* Wakes one offscreen agent: its offline update runs with ctx->event set. */
void kly_agents_notify(KlyAgents *a, uint64_t guid, uint32_t kind, uint64_t arg0, uint64_t arg1);
/* World facts agents can read (a door locked, a shop open). */
void kly_agents_set_fact(KlyAgents *a, uint64_t key, int64_t value);
static inline uint64_t kly_agents_fact_key(const char *name) { return kly_hash_cstr(name); }
/* Route changes (a bridge destroyed). Travelling agents replan at their next node. */
void kly_agents_set_edge_enabled(KlyAgents *a, uint32_t edge, bool enabled);
void kly_agents_set_edge_cost(KlyAgents *a, uint32_t edge, double cost_s);

/* ---- frames ---- */

/* Frame boundary: submits this frame's messages, advances simulation time
 * by dt and delivers outbound messages that are due (materialize requests
 * are handled here). */
void kly_agents_frame(KlyAgents *a, float dt);
/* Completes every submitted frame now (on this thread if needed). */
void kly_agents_sync(KlyAgents *a);
double kly_agents_time(const KlyAgents *a);
uint64_t kly_agents_frame_index(const KlyAgents *a);
/* Testing aid: stops the background thread from taking work (the main
 * thread still catches up when it must). */
void kly_agents_pause_thread(KlyAgents *a, bool paused);

/* ---- agents -> main ---- */

typedef struct KlyAgentMsg {
    uint32_t kind;
    uint64_t guid;
    uint64_t a, b;
    double time_s;       /* simulation time it was posted */
    uint64_t frame;      /* frame that produced it */
} KlyAgentMsg;
/* Designer messages (kly_agent_post), in production order. */
bool kly_agents_poll(KlyAgents *a, KlyAgentMsg *out);

/* ---- handoff (called by streaming) ---- */

/* The zone reached Full: its offscreen agents are materialized at their
 * estimated positions. Returns how many. */
uint32_t kly_agents_zone_full(KlyAgents *a, uint64_t zone_key);
/* The zone dropped below Full: its materialized agents are dematerialized
 * and their entities deleted. Returns how many. */
uint32_t kly_agents_zone_unfull(KlyAgents *a, uint64_t zone_key);

/* ---- inspection (catches up first) ---- */

typedef struct KlyAgentInfo {
    uint64_t guid;
    uint32_t type;
    bool materialized;
    KlyEntity entity;
    KlyAgentPlacement place;  /* as materialize would see it now */
    double next_event_s;
    uint64_t updates;         /* offline updates run */
} KlyAgentInfo;
uint32_t kly_agents_count(KlyAgents *a);
bool kly_agents_info(KlyAgents *a, uint64_t guid, KlyAgentInfo *out);
/* Copies the agent's abstract state (stale while materialized). */
bool kly_agents_read_state(KlyAgents *a, uint64_t guid, void *out);
/* Hash of the whole table (catches up first). */
uint64_t kly_agents_state_hash(KlyAgents *a);

/* ---- saving ---- */

/* Registers the agent table as the save's KLY_SAVE_CHUNK_AGENTS chunk. */
bool kly_agents_attach_save(KlyAgents *a, KlySave *save);
void kly_agents_write(KlyAgents *a, KlyBinWriter *w);
bool kly_agents_read(KlyAgents *a, KlyBinReader *r, KlyStrBuf *warnings);

/* ---- inside offline updates ---- */

struct KlyAgentCtx {
    uint64_t guid;
    uint32_t type;
    void *state;
    KlyRng *rng;                 /* the agent's own stream, saved with it */
    double now_s;
    double elapsed_s;            /* since the previous offline update */
    const KlyRouteGraph *routes; /* read-only */
    bool arrived;                /* reached its destination at now_s */
    bool blocked;                /* its route became impassable */
    const KlyAgentEvent *event;  /* set when woken by kly_agents_notify */
    void *user;                  /* the type's user pointer */
    void *priv_;
};

uint32_t kly_agent_node(const KlyAgentCtx *ctx);
uint64_t kly_agent_zone(const KlyAgentCtx *ctx);
bool kly_agent_travelling(const KlyAgentCtx *ctx);
/* Plans a route (finishing the current edge first) and starts travelling.
 * False if unreachable. */
bool kly_agent_travel_to(KlyAgentCtx *ctx, uint32_t node);
void kly_agent_stop(KlyAgentCtx *ctx);  /* stops at the end of the current edge */
/* Next offline update in `seconds` instead of the type's offline_tick. */
void kly_agent_sleep(KlyAgentCtx *ctx, double seconds);
void kly_agent_post(KlyAgentCtx *ctx, uint32_t kind, uint64_t a, uint64_t b);
int64_t kly_agent_fact(const KlyAgentCtx *ctx, uint64_t key, int64_t dflt);

KLY_EXTERN_C_END

#endif
