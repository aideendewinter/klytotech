/* Klytotech agents — internal structures shared by the agents_*.c files.
 *
 * Locks: `sim_lock` guards the agent table (everything under "simulation
 * side"); whoever holds it may advance the simulation. `io_lock` guards the
 * frame inbox and the outbox. Lock order is sim_lock, then io_lock. The main
 * thread never takes sim_lock while holding io_lock. */
#ifndef KLY_AGENTS_INTERNAL_H
#define KLY_AGENTS_INTERNAL_H

#include "kly/agents.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/thread.h"

struct KlyRouteGraph {
    KlyVec(KlyRouteNode) nodes;
    KlyVec(KlyRouteEdge) edges;
    /* Outgoing edges per node (CSR cache), rebuilt when the shape changes. */
    KlyVec(uint32_t) adj_start;
    KlyVec(uint32_t) adj;
    bool adj_dirty;
};

typedef struct RouteHeapItem {
    uint64_t dist;
    uint32_t node;
} RouteHeapItem;

typedef struct RouteScratch {
    KlyVec(uint64_t) dist;
    KlyVec(uint32_t) prev;
    KlyVec(RouteHeapItem) heap;
    KlyVec(uint8_t) done;
} RouteScratch;

/* Durations are capped at ROUTE_MAX_US (~146,000 years); sums saturate. */
#define ROUTE_MAX_US (1ull << 62)
uint64_t route_seconds_to_us(double s);
uint64_t route_add_us(uint64_t a, uint64_t b);
bool route_find_path(KlyRouteGraph *g, uint32_t from, uint32_t to, RouteScratch *s, KlyRoutePath *out);
void route_scratch_free(RouteScratch *s);

typedef struct AgentType {
    char *name;
    KlyTypeId state;          /* in KlyAgents.types */
    uint64_t tick_us;
    KlyAgentOfflineFn offline;
    KlyAgentMaterializeFn materialize;
    KlyAgentDematerializeFn dematerialize;
    void *user;
    KlyId tag;                /* ECS tag on this type's materialized agents */
} AgentType;

enum { MODE_ABSTRACT = 0, MODE_PENDING = 1, MODE_ONLINE = 2 };

typedef struct Agent {
    uint64_t guid;
    uint32_t type;            /* index into types (0-based) */
    void *state;
    KlyRng rng;
    uint32_t node;            /* last node reached */
    uint32_t edge;            /* edge being travelled, KLY_ROUTE_NONE if none */
    uint64_t depart_us, arrive_us;
    KlyRouteEdgeList route;   /* planned edges after the current one */
    uint32_t route_pos;
    uint32_t dest;
    bool replan;              /* the graph changed since the route was planned */
    uint64_t plan_version;
    uint64_t last_update_us, next_update_us;
    uint8_t mode;
    bool arrived, blocked;    /* reported at the next offline update */
    uint32_t sched;           /* invalidates stale queue entries */
    uint64_t updates;
    KlyEntity entity;         /* MODE_ONLINE */
} Agent;

typedef struct SimEvent {
    uint64_t time, guid;
    uint32_t sched;
} SimEvent;

enum { IN_ADD = 1, IN_REMOVE, IN_NOTIFY, IN_FACT, IN_EDGE_ENABLED, IN_EDGE_COST };
typedef struct InMsg {
    uint32_t kind;
    uint64_t guid;
    uint64_t a, b;
    uint32_t u;
    void *state;              /* IN_ADD: owned state value */
} InMsg;
typedef KlyVec(InMsg) InMsgVec;

typedef struct Frame {
    uint64_t index;           /* frames count from 1 */
    uint64_t t_start, t_end;
    InMsgVec msgs;
} Frame;

enum { OUT_MATERIALIZE = 1, OUT_USER = 2 };
typedef struct OutMsg {
    uint32_t kind;
    uint64_t guid, a, b;
    uint64_t time_us;
    uint64_t frame;           /* frame that produced it */
    uint64_t deliver_at;      /* main frame index at which it is delivered */
} OutMsg;

struct KlyAgents {
    KlyEcs *ecs;
    uint64_t world_seed;
    bool synchronous;
    uint32_t latency;
    uint32_t batch;
    void (*snap)(void *user, uint64_t zone_key, KlyDVec3 *pos);
    void *user;
    KlyTypeRegistry *types;
    KlyVec(AgentType) atypes;
    KlyRouteGraph *base_routes;  /* as given at creation (saves store overrides against it) */
    KlyId profile_id;            /* SaveProfile, if registered */

    /* ---- simulation side (sim_lock) ---- */
    KlyMutex sim_lock;
    KlyRouteGraph *routes;
    RouteScratch scratch;
    KlyRoutePath path;
    uint64_t graph_version;
    KlyVec(Agent *) agents;
    KlyMap agent_index;          /* guid -> index in agents */
    KlyVec(SimEvent) queue;      /* binary heap on (time, guid) */
    KlyMap facts;
    KlyMap full_zones;
    uint64_t sim_time;
    Frame cur;
    bool cur_valid, cur_applied;

    /* ---- shared (io_lock) ---- */
    KlyMutex io_lock;
    KlyCond work_cond;
    KlyVec(Frame) inbox;
    uint32_t inbox_head;
    KlyVec(OutMsg) outbox;
    _Atomic uint64_t done_frame;
    _Atomic uint64_t submitted;
    bool quit, paused;
    KlyThread thread;
    bool thread_running;

    /* ---- main side ---- */
    uint64_t frame_index;
    uint64_t main_time;
    InMsgVec back;
    KlyVec(KlyAgentMsg) delivered;
    uint32_t delivered_head;
    KlyMap online;               /* guid -> entity */
    KlyMap removing;             /* guid -> 1: removed this frame, not yet submitted */
    KlySave *save;
};

/* agents.c */
Agent *agents_get(KlyAgents *a, uint64_t guid);
void agents_run_until(KlyAgents *a, uint64_t frame);  /* sim_lock held */
void agents_schedule(KlyAgents *a, Agent *ag);
void agents_free_agent(KlyAgents *a, Agent *ag);
void agents_clear_table(KlyAgents *a);
bool agents_materialize(KlyAgents *a, Agent *ag);
void agents_capture(KlyAgents *a, Agent *ag, bool release);
int agents_cmp_guid(const void *x, const void *y);
int agents_cmp_u64(const void *x, const void *y);
void agents_free_msgs(KlyAgents *a, InMsgVec *v);

#endif
