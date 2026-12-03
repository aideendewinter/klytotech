/* apps/librarian/main.c: a headless host for the example project with one
 * offscreen agent, a librarian who spends the first half of every
 * two-minute day in the Library and then walks to the Entrance Hall
 * (docs/manual/gameplay/agents.md).
 *
 *   librarian [PROJECT] [--ticks N] [--save FILE] [--load FILE]
 *
 * This is host code: it links the engine (kly_runtime_*, kly_agents_*), the
 * way apps/player does, rather than being a hot-reloaded game module. */
// [head]
#include "kly/runtime.h"
#include "kly/world.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
// [/head]

// [state]
/* The agent's abstract state: a reflected struct, saved with the agent. */
#define LIBRARIAN_FIELDS(F)          \
    F(uint32_t, goal, KLY_NONE)      \
    F(uint32_t, trips, KLY_NONE)     \
    F(uint32_t, books, KLY_NONE)
KLY_COMPONENT(Librarian, LIBRARIAN_FIELDS)
KLY_COMPONENT_IMPL(Librarian, LIBRARIAN_FIELDS)

#define LIBRARIAN_GUID 0x6c69627261720001ull
#define DAY_S 120.0
enum { NODE_HALL, NODE_GALLERY, NODE_LIBRARY };
enum { MSG_SET_OFF = 1, MSG_ARRIVED = 2 };
// [/state]

// [routes]
/* One route node in the middle of each zone of the Main world (cells are
 * 32 m wide along x, so the zones start at x = 0, 32 and 64), linked in a
 * row. Positions are global, in metres. */
static KlyRouteGraph *make_routes(void) {
    KlyRouteGraph *g = kly_route_graph_create();
    kly_route_add_node(g, kly_zone_key("Main", kly_iv3(0, 0, 0)), kly_dv3(16.0, 0.2, 16.0), 0); /* Entrance Hall */
    kly_route_add_node(g, kly_zone_key("Main", kly_iv3(1, 0, 0)), kly_dv3(48.0, 0.2, 16.0), 0); /* Gallery */
    kly_route_add_node(g, kly_zone_key("Main", kly_iv3(2, 0, 0)), kly_dv3(80.0, 0.2, 16.0), 0); /* Library */
    kly_route_add_link(g, NODE_HALL, NODE_GALLERY, 20.0, 0);    /* 20 s each way */
    kly_route_add_link(g, NODE_GALLERY, NODE_LIBRARY, 20.0, 0);
    return g;
}
// [/routes]

// [schedule]
/* Offscreen: runs on the agent thread in simulation time. Only the
 * KlyAgentCtx helpers may be used here, never the ECS. */
static void librarian_offline(KlyAgentCtx *ctx) {
    Librarian *l = ctx->state;
    if (ctx->arrived) {
        l->trips++;
        if (kly_agent_node(ctx) == NODE_LIBRARY) l->books += 1 + kly_rng_below(ctx->rng, 3);
        kly_agent_post(ctx, MSG_ARRIVED, kly_agent_node(ctx), l->books);
    }
    double t = fmod(ctx->now_s, DAY_S);
    uint32_t want = t < DAY_S / 2 ? NODE_LIBRARY : NODE_HALL;
    bool heading_there = kly_agent_travelling(ctx) && l->goal == want;
    if (kly_agent_node(ctx) != want && !heading_there && kly_agent_travel_to(ctx, want)) {
        l->goal = want;
        kly_agent_post(ctx, MSG_SET_OFF, kly_agent_node(ctx), want);
    }
}
// [/schedule]

// [handoff]
/* Abstract state -> an entity, when its zone reaches the Full tier. */
static KlyEntity librarian_materialize(KlyEcs *ecs, const KlyAgentPlacement *at, const void *state, void *user) {
    KlyWorld *w = user;
    KlyEntity e = kly_entity_new(ecs);
    KlyIVec3 anchor = kly_world_zone_anchor(w, at->zone_key);
    kly_ensure(ecs, e, KlyTransform)->pos = kly_world_global_to_zone(w, anchor, kly_world_pos_from_d(w, at->pos));
    kly_set_id(ecs, e, KLY_ID(Librarian), state);
    kly_entity_set_name(ecs, e, "librarian");
    kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), kly_world_zone_entity(w, at->zone_key)));
    kly_add(ecs, e, KlyDynamic); /* its zone follows its position */
    return e;
}

/* The entity -> abstract state, when its zone drops below Full (and when
 * the game is saved while it is materialized). */
static void librarian_dematerialize(KlyEcs *ecs, KlyEntity e, void *state, KlyAgentPlacement *at, void *user) {
    KlyWorld *w = user;
    *(Librarian *)state = *kly_get(ecs, e, Librarian);
    const KlyTransform *tr = kly_get(ecs, e, KlyTransform);
    KlyIVec3 anchor = kly_world_zone_anchor(w, at->zone_key);
    at->pos = kly_world_pos_to_d(w, kly_world_zone_to_global(w, anchor, tr->pos));
}
// [/handoff]

// [report]
static void report(KlyRuntime *rt, KlyAgents *agents) {
    KlyAgentInfo info;
    if (!kly_agents_info(agents, LIBRARIAN_GUID, &info)) return;
    const char *zone = kly_world_zone_display_name(kly_runtime_world(rt, "Main"), info.place.zone_key);
    printf("t=%6.1f s  librarian %-12s in %-14s at x=%5.1f\n", kly_runtime_time(rt),
           info.materialized ? "materialized" : "offscreen", zone ? zone : "?", info.place.pos.x);
}
// [/report]

// [main]
int main(int argc, char **argv) {
    const char *project = "examples/jac", *save = NULL, *load = NULL;
    uint64_t ticks = 60 * 240; /* two in-game days */
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--ticks") == 0 && i + 1 < argc) ticks = strtoull(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--save") == 0 && i + 1 < argc) save = argv[++i];
        else if (strcmp(argv[i], "--load") == 0 && i + 1 < argc) load = argv[++i];
        else project = argv[i];
    }

    KlyRouteGraph *routes = make_routes();
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = project, .routes = routes, .settings_path = "" });
    kly_route_graph_destroy(routes); /* the runtime keeps a copy */
    if (!rt) return 1;

    /* Types first: the agent type before any load reads the agent table. */
    kly_register(kly_runtime_ecs(rt), Librarian);
    KlyAgents *agents = kly_runtime_agents(rt);
    uint32_t type = kly_agent_type_register(agents, &(KlyAgentTypeDesc){
        .name = "Librarian", .state_type = KLY_TYPE(Librarian),
        .offline_update = librarian_offline, .offline_tick = 5.0f,
        .materialize = librarian_materialize, .dematerialize = librarian_dematerialize,
        .user = kly_runtime_world(rt, "Main") });

    bool started;
    if (load) {
        started = kly_runtime_load(rt, load, NULL); /* the save carries the agent */
    } else {
        kly_agents_add(agents, type, LIBRARIAN_GUID, &(Librarian){ .goal = NODE_LIBRARY }, NODE_LIBRARY);
        started = kly_runtime_new_game(rt) != KLY_ENTITY_NULL;
    }
    if (!type || !started) {
        kly_runtime_destroy(rt);
        return 1;
    }

    for (uint64_t t = 0; t < ticks; ++t) {
        kly_runtime_tick(rt);
        KlyAgentMsg m;
        while (kly_agents_poll(agents, &m)) {
            if (m.kind == MSG_SET_OFF)
                printf("t=%6.1f s  librarian sets off from node %llu to node %llu\n", m.time_s,
                       (unsigned long long)m.a, (unsigned long long)m.b);
            else if (m.kind == MSG_ARRIVED)
                printf("t=%6.1f s  librarian arrives at node %llu, %llu books\n", m.time_s,
                       (unsigned long long)m.a, (unsigned long long)m.b);
        }
        if (t % 600 == 0) report(rt, agents);
    }
    bool ok = !save || kly_runtime_save(rt, save);
    kly_runtime_destroy(rt);
    return ok ? 0 : 1;
}
// [/main]
