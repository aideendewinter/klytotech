#include "kly_test.h"
#include "kly/agents.h"
#include "kly/log.h"
#include "kly/save.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- a small world: home and market zones, a portal to a shrine world ---- */

enum { Z_HOME = 0x100, Z_MARKET = 0x200, Z_SPIRIT = 0x300 };
enum { N_HOME, N_GATE1, N_GATE2, N_MARKET, N_PORTAL_A, N_PORTAL_B, N_SHRINE, N_COUNT };
static uint32_t E_HOME_GATE1, E_GATE1_GATE2, E_HOME_MARKET;
#define FACT_FESTIVAL kly_agents_fact_key("festival")

static KlyRouteGraph *make_routes(void) {
    KlyRouteGraph *g = kly_route_graph_create();
    kly_route_add_node(g, Z_HOME, kly_dv3(0, 0, 0), 0);
    kly_route_add_node(g, Z_HOME, kly_dv3(100, 0, 0), 0);
    kly_route_add_node(g, Z_MARKET, kly_dv3(110, 0, 0), 0);
    kly_route_add_node(g, Z_MARKET, kly_dv3(200, 0, 0), 0);
    kly_route_add_node(g, Z_MARKET, kly_dv3(210, 0, 0), 0);
    kly_route_add_node(g, Z_SPIRIT, kly_dv3(5000, 0, 0), 0);
    kly_route_add_node(g, Z_SPIRIT, kly_dv3(5050, 0, 0), 0);
    E_HOME_GATE1 = kly_route_add_link(g, N_HOME, N_GATE1, 10, 0);
    E_GATE1_GATE2 = kly_route_add_link(g, N_GATE1, N_GATE2, 2, 0);
    kly_route_add_link(g, N_GATE2, N_MARKET, 10, 0);
    kly_route_add_link(g, N_MARKET, N_PORTAL_A, 2, 0);
    kly_route_add_link(g, N_PORTAL_A, N_PORTAL_B, 1, KLY_ROUTE_PORTAL);
    kly_route_add_link(g, N_PORTAL_B, N_SHRINE, 5, 0);
    E_HOME_MARKET = kly_route_add_link(g, N_HOME, N_MARKET, 60, 0);
    return g;
}

/* ---- the villager agent type ---- */

#define MIND_FIELDS(F)                  \
    F(uint32_t, target, KLY_NONE)       \
    F(uint32_t, rolls, KLY_NONE)        \
    F(uint64_t, sum, KLY_NONE)          \
    F(int32_t, visits, KLY_NONE)        \
    F(int32_t, blocked, KLY_NONE)       \
    F(int64_t, events, KLY_NONE)        \
    F(float, hunger, KLY_NONE)          \
    F(double, offset, KLY_NONE)
KLY_COMPONENT(VillagerMind, MIND_FIELDS)
KLY_COMPONENT_IMPL(VillagerMind, MIND_FIELDS)

#define BODY_FIELDS(F) F(KlyVec3, pos, KLY_NONE) F(uint32_t, home_zone, KLY_NONE)
KLY_COMPONENT(Body, BODY_FIELDS)
KLY_COMPONENT_IMPL(Body, BODY_FIELDS)

static void villager_offline(KlyAgentCtx *c) {
    VillagerMind *m = c->state;
    m->rolls++;
    m->sum += kly_rng_below(c->rng, 1000);
    m->hunger += (float)c->elapsed_s;
    if (c->arrived) {
        m->visits++;
        if (kly_agent_node(c) == N_SHRINE) kly_agent_post(c, 1, (uint64_t)m->visits, 0);
    }
    if (c->blocked) m->blocked++;
    if (c->event) m->events += (int64_t)c->event->a;
    double phase = fmod(c->now_s + m->offset, 120.0);
    uint32_t want = phase < 40 ? N_HOME : phase < 80 ? N_MARKET : N_SHRINE;
    if (kly_agent_fact(c, FACT_FESTIVAL, 0)) want = N_MARKET;
    bool heading = kly_agent_travelling(c) && m->target == want;
    if (kly_agent_node(c) != want && !heading && kly_agent_travel_to(c, want)) m->target = want;
}

typedef struct Counters { int materialized, dematerialized, snapped, online; } Counters;
static Counters g_count;

static KlyEntity villager_materialize(KlyEcs *ecs, const KlyAgentPlacement *at, const void *state, void *user) {
    KlyEntity e = kly_entity_new(ecs);
    kly_set_id(ecs, e, KLY_ID(VillagerMind), state);
    kly_set(ecs, e, Body, { .pos = kly_dv3_to_v3(at->pos) });
    g_count.materialized++;
    return e;
}

static void villager_dematerialize(KlyEcs *ecs, KlyEntity e, void *state, KlyAgentPlacement *at, void *user) {
    *(VillagerMind *)state = *kly_get(ecs, e, VillagerMind);
    const Body *b = kly_get(ecs, e, Body);
    at->pos = kly_dv3(b->pos.x, b->pos.y, b->pos.z);
    g_count.dematerialized++;
}

static void villager_online(KlyIter *it) {
    g_count.online += (int)it->count;
}

static void snap(void *user, uint64_t zone, KlyDVec3 *pos) {
    pos->y = 1.0; /* "onto the navmesh" */
    g_count.snapped++;
}

typedef struct Sim {
    KlyEcs *ecs;
    KlyRouteGraph *routes;
    KlyAgents *agents;
    KlySave *save;
    uint32_t villager;
} Sim;

static Sim sim_make(KlyAgentsDesc desc, bool with_ecs) {
    Sim s = { 0 };
    if (with_ecs) {
        s.ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
        kly_register(s.ecs, VillagerMind);
        kly_register(s.ecs, Body);
        kly_save_register_types(s.ecs);
        for (uint64_t z = Z_HOME; z <= Z_SPIRIT; z += 0x100) kly_entity_set_guid(s.ecs, kly_entity_new(s.ecs), z);
    }
    s.routes = make_routes();
    desc.ecs = s.ecs;
    desc.routes = s.routes;
    desc.world_seed = 42;
    desc.snap = snap;
    s.agents = kly_agents_create(&desc);
    s.villager = kly_agent_type_register(s.agents, &(KlyAgentTypeDesc){
        .name = "Villager", .state_type = KLY_TYPE(VillagerMind), .online_system = with_ecs ? villager_online : NULL,
        .offline_update = villager_offline, .offline_tick = 5.0f, .materialize = villager_materialize,
        .dematerialize = villager_dematerialize });
    return s;
}

static void sim_free(Sim *s) {
    kly_agents_destroy(s->agents);
    kly_save_destroy(s->save);
    kly_route_graph_destroy(s->routes);
    if (s->ecs) kly_ecs_destroy(s->ecs);
}

static void add_villagers(Sim *s, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        VillagerMind m = { .offset = (double)(i * 7 % 120) };
        kly_agents_add(s->agents, s->villager, 0x1000 + i, &m, i % 2 ? N_HOME : N_MARKET);
    }
}

/* ---- routes ---- */

KLY_TEST(agents_routes_shortest_path_is_deterministic) {
    KlyRouteGraph *g = make_routes();
    KlyRoutePath p = { 0 };
    KLY_REQUIRE(kly_route_find_path(g, N_HOME, N_SHRINE, &p));
    KLY_EXPECT_EQ_INT(p.edges.len, 6);
    KLY_EXPECT_EQ_U64(p.cost_us, 30000000ull);
    KLY_EXPECT_EQ_INT(kly_route_edge(g, p.edges.data[0])->to, N_GATE1);
    KLY_EXPECT(kly_route_edge(g, p.edges.data[4])->flags & KLY_ROUTE_PORTAL);
    /* Same start and end: empty path. */
    KLY_EXPECT(kly_route_find_path(g, N_MARKET, N_MARKET, &p));
    KLY_EXPECT_EQ_INT(p.edges.len, 0);
    /* Equal-cost alternatives: the lower node index wins, every time. */
    kly_route_set_edge_cost(g, E_HOME_MARKET, 22);
    KLY_REQUIRE(kly_route_find_path(g, N_HOME, N_MARKET, &p));
    uint32_t first = p.edges.data[0];
    for (int i = 0; i < 10; ++i) {
        KLY_REQUIRE(kly_route_find_path(g, N_HOME, N_MARKET, &p));
        KLY_EXPECT_EQ_INT(p.edges.data[0], first);
    }
    KLY_EXPECT_EQ_INT(p.edges.len, 1); /* the direct road relaxes market first */
    KLY_EXPECT_EQ_INT(first, E_HOME_MARKET);
    /* A closed bridge forces the long road; closing that too isolates home. */
    kly_route_set_edge_enabled(g, E_GATE1_GATE2, false);
    KLY_REQUIRE(kly_route_find_path(g, N_HOME, N_MARKET, &p));
    KLY_EXPECT_EQ_INT(p.edges.len, 1);
    KLY_EXPECT_EQ_INT(p.edges.data[0], E_HOME_MARKET);
    kly_route_set_edge_enabled(g, E_HOME_MARKET, false);
    KLY_EXPECT(!kly_route_find_path(g, N_HOME, N_MARKET, &p));
    /* Nearest node, optionally restricted to a zone. */
    KLY_EXPECT_EQ_INT(kly_route_nearest_node(g, 0, kly_dv3(105, 0, 0)), N_GATE1);
    KLY_EXPECT_EQ_INT(kly_route_nearest_node(g, Z_MARKET, kly_dv3(0, 0, 0)), N_GATE2);
    KLY_EXPECT_EQ_INT(kly_route_nearest_node(g, 0xdead, kly_dv3(0, 0, 0)), KLY_ROUTE_NONE);
    KlyRouteGraph *c = kly_route_graph_clone(g);
    KLY_EXPECT_EQ_U64(kly_route_graph_hash(c), kly_route_graph_hash(g));
    kly_route_set_edge_cost(c, 0, 99);
    KLY_EXPECT(kly_route_graph_hash(c) != kly_route_graph_hash(g));
    kly_route_graph_destroy(c);
    kly_route_path_free(&p);
    kly_route_graph_destroy(g);
}

/* ---- offscreen schedules ---- */

KLY_TEST(agents_schedules_continue_offscreen) {
    Sim s = sim_make((KlyAgentsDesc){ .synchronous = true }, false);
    VillagerMind m = { 0 };
    KLY_REQUIRE(kly_agents_add(s.agents, s.villager, 0xA1, &m, N_HOME));
    KlyAgentInfo info;
    int at_market = -1, at_shrine = -1;
    for (int f = 1; f <= 130; ++f) {
        kly_agents_frame(s.agents, 1.0f);
        KLY_REQUIRE(kly_agents_info(s.agents, 0xA1, &info));
        if (at_market < 0 && info.place.node == N_MARKET) at_market = f;
        if (at_shrine < 0 && info.place.node == N_SHRINE) at_shrine = f;
        if (f == 45) {
            /* Halfway along home -> gate1: interpolated position. */
            KLY_EXPECT_EQ_INT(info.place.node, N_HOME);
            KLY_EXPECT_EQ_INT(info.place.next_node, N_GATE1);
            KLY_EXPECT_NEAR(info.place.edge_progress, 0.5, 1e-6);
            KLY_EXPECT_NEAR(info.place.pos.x, 50, 1e-9);
            KLY_EXPECT_EQ_INT(info.place.dest_node, N_MARKET);
        }
    }
    /* Leaves at t=40 (first update at or after 40 is t=40), 22 s to market. */
    KLY_EXPECT_EQ_INT(at_market, 62);
    /* Leaves at t=80, 8 s to the shrine, across the portal. */
    KLY_EXPECT_EQ_INT(at_shrine, 90);
    KLY_EXPECT_EQ_INT(info.place.zone_key, Z_MARKET); /* left the shrine at 120, back through the portal */
    VillagerMind out = { 0 };
    KLY_REQUIRE(kly_agents_read_state(s.agents, 0xA1, &out));
    KLY_EXPECT_EQ_INT(out.visits, 2);
    /* Event-driven: 130 s with a 5 s tick plus arrivals, not one call per frame. */
    KLY_EXPECT(info.updates >= 26 && info.updates <= 32);
    KLY_EXPECT_NEAR(out.hunger, 130, 1e-3);
    KlyAgentMsg msg;
    KLY_REQUIRE(kly_agents_poll(s.agents, &msg));
    KLY_EXPECT_EQ_INT(msg.kind, 1);
    KLY_EXPECT_EQ_U64(msg.guid, 0xA1);
    KLY_EXPECT_NEAR(msg.time_s, 90, 1e-9); /* left the market at its first update after 80 */
    KLY_EXPECT(!kly_agents_poll(s.agents, &msg));
    sim_free(&s);
}

KLY_TEST(agents_rng_streams_per_agent) {
    Sim s = sim_make((KlyAgentsDesc){ .synchronous = true }, false);
    add_villagers(&s, 3);
    for (int f = 0; f < 20; ++f) kly_agents_frame(s.agents, 1.0f);
    VillagerMind a = { 0 }, b = { 0 };
    kly_agents_read_state(s.agents, 0x1000, &a);
    kly_agents_read_state(s.agents, 0x1002, &b);
    KLY_EXPECT_EQ_INT(a.rolls, b.rolls);
    KLY_EXPECT(a.sum != b.sum); /* independent streams */
    /* Removing one agent doesn't shift another's stream. */
    Sim t = sim_make((KlyAgentsDesc){ .synchronous = true }, false);
    add_villagers(&t, 3);
    kly_agents_remove(t.agents, 0x1001);
    for (int f = 0; f < 20; ++f) kly_agents_frame(t.agents, 1.0f);
    VillagerMind c = { 0 };
    kly_agents_read_state(t.agents, 0x1002, &c);
    KLY_EXPECT_EQ_U64(c.sum, b.sum);
    KLY_EXPECT_EQ_INT(kly_agents_count(t.agents), 2);
    sim_free(&t);
    sim_free(&s);
}

/* ---- determinism across thread timing ---- */

typedef struct RunResult {
    uint64_t hash;
    uint64_t msgs;       /* hash of delivered messages incl. delivery frame */
    uint64_t content;    /* hash of delivered messages without delivery frame */
    uint32_t count;
} RunResult;

enum { MODE_SYNC, MODE_THREAD, MODE_THREAD_STARVED, MODE_THREAD_TINY_BATCH };

static RunResult run_scenario(int mode, uint32_t latency) {
    KlyAgentsDesc d = { .synchronous = mode == MODE_SYNC, .latency_frames = latency,
                        .batch_events = mode == MODE_THREAD_TINY_BATCH ? 1 : 0 };
    Sim s = sim_make(d, false);
    add_villagers(&s, 300);
    if (mode == MODE_THREAD_STARVED) kly_agents_pause_thread(s.agents, true);
    RunResult r = { 0x51, 0x52, 0, 0 };
    for (uint32_t f = 1; f <= 400; ++f) {
        if (f == 50) kly_agents_set_edge_enabled(s.agents, E_GATE1_GATE2, false);
        if (f == 51) kly_agents_set_edge_enabled(s.agents, E_GATE1_GATE2 + 1, false);
        if (f == 120) kly_agents_set_fact(s.agents, FACT_FESTIVAL, 1);
        if (f == 150) kly_agents_set_fact(s.agents, FACT_FESTIVAL, 0);
        if (f == 200) kly_agents_set_edge_enabled(s.agents, E_GATE1_GATE2, true);
        if (f % 37 == 0) kly_agents_notify(s.agents, 0x1000 + f % 300, 0, f, 0);
        if (f == 300) kly_agents_remove(s.agents, 0x1005);
        if (mode == MODE_THREAD_STARVED && f == 390) kly_agents_pause_thread(s.agents, false);
        kly_agents_frame(s.agents, 0.5f);
        KlyAgentMsg m;
        while (kly_agents_poll(s.agents, &m)) {
            uint64_t c = kly_hash_combine(kly_hash_combine(m.guid, m.a), (uint64_t)llround(m.time_s * 1e6));
            r.content = kly_hash_combine(r.content, c);
            r.msgs = kly_hash_combine(kly_hash_combine(r.msgs, c), f);
            r.count++;
        }
    }
    r.hash = kly_agents_state_hash(s.agents);
    sim_free(&s);
    return r;
}

KLY_TEST(agents_deterministic_across_thread_timing) {
    for (uint32_t latency = 0; latency <= 4; latency += 4) {
        RunResult ref = run_scenario(MODE_SYNC, latency);
        KLY_EXPECT(ref.count > 0);
        for (int mode = MODE_THREAD; mode <= MODE_THREAD_TINY_BATCH; ++mode) {
            RunResult r = run_scenario(mode, latency);
            KLY_EXPECT_EQ_U64(r.hash, ref.hash);
            KLY_EXPECT_EQ_U64(r.msgs, ref.msgs); /* delivered on the same frames, too */
            KLY_EXPECT_EQ_INT(r.count, ref.count);
        }
    }
    /* Latency only shifts delivery, never content or the table. */
    RunResult a = run_scenario(MODE_SYNC, 0), b = run_scenario(MODE_THREAD, 3);
    KLY_EXPECT_EQ_U64(a.hash, b.hash);
    KLY_EXPECT_EQ_U64(a.content, b.content);
}

/* ---- world events ---- */

KLY_TEST(agents_world_events_reroute_travellers) {
    Sim s = sim_make((KlyAgentsDesc){ .synchronous = true }, false);
    kly_agents_set_fact(s.agents, FACT_FESTIVAL, 1); /* everyone wants the market */
    kly_agents_add(s.agents, s.villager, 0xB1, &(VillagerMind){ 0 }, N_HOME);
    kly_agents_frame(s.agents, 1.0f); /* t=0 update: sets off via gate1 */
    KlyAgentInfo info;
    kly_agents_info(s.agents, 0xB1, &info);
    KLY_EXPECT_EQ_INT(info.place.next_node, N_GATE1);
    /* The bridge collapses while it walks to gate1. */
    kly_agents_set_edge_enabled(s.agents, E_GATE1_GATE2, false);
    int arrived = -1;
    for (int f = 2; f <= 120 && arrived < 0; ++f) {
        kly_agents_frame(s.agents, 1.0f);
        kly_agents_info(s.agents, 0xB1, &info);
        if (info.place.node == N_MARKET) arrived = f;
    }
    /* gate1 at t=10, back home at t=20, long road 60 s: market at t=80. */
    KLY_EXPECT_EQ_INT(arrived, 80);
    VillagerMind out = { 0 };
    kly_agents_read_state(s.agents, 0xB1, &out);
    KLY_EXPECT_EQ_INT(out.visits, 1);
    KLY_EXPECT_EQ_INT(out.blocked, 0);
    /* Notify delivers an event to one agent. */
    kly_agents_notify(s.agents, 0xB1, 7, 5, 0);
    kly_agents_frame(s.agents, 1.0f);
    kly_agents_read_state(s.agents, 0xB1, &out);
    KLY_EXPECT_EQ_INT(out.events, 5);
    sim_free(&s);
}

KLY_TEST(agents_impassable_route_reports_blocked) {
    Sim s = sim_make((KlyAgentsDesc){ .synchronous = true }, false);
    kly_agents_set_fact(s.agents, FACT_FESTIVAL, 1);
    kly_agents_add(s.agents, s.villager, 0xB2, &(VillagerMind){ 0 }, N_HOME);
    kly_agents_frame(s.agents, 1.0f);
    /* Cut every way out of gate1 while it walks there. */
    kly_agents_set_edge_enabled(s.agents, E_GATE1_GATE2, false);
    kly_agents_set_edge_enabled(s.agents, E_HOME_GATE1 + 1, false);
    kly_agents_set_edge_enabled(s.agents, E_HOME_MARKET, false);
    for (int f = 0; f < 30; ++f) kly_agents_frame(s.agents, 1.0f);
    VillagerMind out = { 0 };
    kly_agents_read_state(s.agents, 0xB2, &out);
    KLY_EXPECT_EQ_INT(out.blocked, 1);
    KlyAgentInfo info;
    kly_agents_info(s.agents, 0xB2, &info);
    KLY_EXPECT_EQ_INT(info.place.node, N_GATE1);
    KLY_EXPECT_EQ_INT(info.place.next_node, KLY_ROUTE_NONE);
    /* The bridge is repaired: it goes on. */
    kly_agents_set_edge_enabled(s.agents, E_GATE1_GATE2, true);
    for (int f = 0; f < 30; ++f) kly_agents_frame(s.agents, 1.0f);
    kly_agents_info(s.agents, 0xB2, &info);
    KLY_EXPECT_EQ_INT(info.place.node, N_MARKET);
    sim_free(&s);
}

/* ---- handoff ---- */

KLY_TEST(agents_handoff_in_and_out_preserves_state) {
    memset(&g_count, 0, sizeof g_count);
    Sim s = sim_make((KlyAgentsDesc){ .synchronous = true }, true);
    VillagerMind m = { 0 };
    kly_agents_add(s.agents, s.villager, 0xC1, &m, N_HOME);
    for (int f = 0; f < 45; ++f) kly_agents_frame(s.agents, 1.0f); /* t=45: halfway home -> gate1 */
    /* Home zone becomes Full: the villager appears mid-walk, snapped. */
    KLY_EXPECT_EQ_INT(kly_agents_zone_full(s.agents, Z_HOME), 1);
    KlyEntity e = kly_entity_by_guid(s.ecs, 0xC1);
    KLY_REQUIRE(e);
    KLY_EXPECT_EQ_INT(g_count.snapped, 1);
    const Body *b = kly_get(s.ecs, e, Body);
    KLY_EXPECT_NEAR(b->pos.x, 50, 1e-4);
    KLY_EXPECT_NEAR(b->pos.y, 1, 0);
    KLY_EXPECT_EQ_U64(kly_get(s.ecs, e, KlyAgent)->guid, 0xC1);
    KLY_EXPECT_EQ_U64(kly_target(s.ecs, e, KLY_ID(InZone), 0), kly_entity_by_guid(s.ecs, Z_HOME));
    const KlySaveProfile *sp = kly_get(s.ecs, e, KlySaveProfile);
    KLY_EXPECT(sp && sp->kind == KLY_SAVE_GLOBAL && sp->agent);
    KlyAgentInfo info;
    kly_agents_info(s.agents, 0xC1, &info);
    KLY_EXPECT(info.materialized);
    uint32_t updates = (uint32_t)info.updates;
    /* Online: the ECS runs it, the table doesn't. */
    kly_ecs_progress(s.ecs, 1.0f / 60);
    KLY_EXPECT_EQ_INT(g_count.online, 1);
    for (int f = 0; f < 20; ++f) kly_agents_frame(s.agents, 1.0f);
    kly_agents_info(s.agents, 0xC1, &info);
    KLY_EXPECT_EQ_INT(info.updates, updates);
    /* Gameplay changes it, walks it to gate1, then the zone unloads. */
    kly_get_mut(s.ecs, e, VillagerMind)->hunger = 999;
    kly_get_mut(s.ecs, e, Body)->pos = kly_v3(99, 0, 0);
    KLY_EXPECT_EQ_INT(kly_agents_zone_unfull(s.agents, Z_HOME), 1);
    KLY_EXPECT(!kly_entity_alive(s.ecs, e));
    KLY_EXPECT(!kly_entity_by_guid(s.ecs, 0xC1));
    kly_agents_info(s.agents, 0xC1, &info);
    KLY_EXPECT(!info.materialized);
    KLY_EXPECT_EQ_INT(info.place.node, N_GATE1); /* nearest waypoint to where it stood */
    VillagerMind out = { 0 };
    kly_agents_read_state(s.agents, 0xC1, &out);
    KLY_EXPECT_NEAR(out.hunger, 999, 0);
    /* It carries on offscreen from there (t=65: market phase). */
    for (int f = 0; f < 15; ++f) kly_agents_frame(s.agents, 1.0f);
    kly_agents_info(s.agents, 0xC1, &info);
    KLY_EXPECT_EQ_INT(info.place.node, N_MARKET);
    KLY_EXPECT(info.updates > updates);
    sim_free(&s);
}

KLY_TEST(agents_walking_into_full_zone_materializes) {
    memset(&g_count, 0, sizeof g_count);
    Sim s = sim_make((KlyAgentsDesc){ .synchronous = false, .latency_frames = 2 }, true);
    kly_agents_zone_full(s.agents, Z_MARKET);
    VillagerMind m = { .offset = 40 };
    kly_agents_add(s.agents, s.villager, 0xD1, &m, N_HOME);
    int appeared = -1;
    for (int f = 1; f <= 40 && appeared < 0; ++f) {
        kly_agents_frame(s.agents, 1.0f);
        if (kly_entity_by_guid(s.ecs, 0xD1)) appeared = f;
    }
    /* Reaches gate2 (Market zone) at t=12, inside frame 12; delivered 2 frames later. */
    KLY_EXPECT_EQ_INT(appeared, 14);
    KlyEntity e = kly_entity_by_guid(s.ecs, 0xD1);
    KLY_REQUIRE(e);
    KLY_EXPECT_NEAR(kly_get(s.ecs, e, Body)->pos.x, 110, 1e-4);
    /* Removing a materialized agent deletes its entity. */
    kly_agents_remove(s.agents, 0xD1);
    KLY_EXPECT(!kly_entity_alive(s.ecs, e));
    kly_agents_frame(s.agents, 1.0f);
    KLY_EXPECT_EQ_INT(kly_agents_count(s.agents), 0);
    sim_free(&s);
}

/* ---- saving ---- */

KLY_TEST(agents_table_save_and_load) {
    memset(&g_count, 0, sizeof g_count);
    Sim s = sim_make((KlyAgentsDesc){ .synchronous = false, .latency_frames = 3 }, true);
    KlySave *save = s.save = kly_save_create(s.ecs);
    KLY_REQUIRE(kly_agents_attach_save(s.agents, save));
    add_villagers(&s, 50);
    for (int f = 0; f < 70; ++f) {
        if (f == 10) kly_agents_set_edge_enabled(s.agents, E_GATE1_GATE2, false);
        if (f == 20) kly_agents_set_fact(s.agents, FACT_FESTIVAL, 1);
        kly_agents_frame(s.agents, 1.0f);
    }
    kly_agents_zone_full(s.agents, Z_SPIRIT);
    KlyBinWriter w = { 0 };
    kly_save_write_mem(save, &w);
    uint64_t at_save = kly_agents_state_hash(s.agents);
    for (int f = 0; f < 100; ++f) kly_agents_frame(s.agents, 1.0f);
    uint64_t continued = kly_agents_state_hash(s.agents);

    /* Same content in a fresh session, Spirit zone Full again. */
    Sim t = sim_make((KlyAgentsDesc){ .synchronous = true, .latency_frames = 3 }, true);
    KlySave *save2 = t.save = kly_save_create(t.ecs);
    kly_agents_attach_save(t.agents, save2);
    kly_agents_zone_full(t.agents, Z_SPIRIT);
    for (int f = 0; f < 5; ++f) kly_agents_frame(t.agents, 1.0f); /* frames before loading don't matter */
    KlySaveReport rep = { 0 };
    KLY_REQUIRE(kly_save_read_mem(save2, w.bytes.data, w.bytes.len, &rep));
    KLY_EXPECT_EQ_INT(rep.warning_count, 0);
    KLY_EXPECT_EQ_U64(kly_agents_state_hash(t.agents), at_save);
    for (int f = 0; f < 100; ++f) kly_agents_frame(t.agents, 1.0f);
    KLY_EXPECT_EQ_U64(kly_agents_state_hash(t.agents), continued);
    KLY_EXPECT_NEAR(kly_agents_time(t.agents), 170, 1e-9);

    /* A corrupt agent chunk fails the load. */
    KlyBinWriter bad = { 0 };
    kly_bin_u32(&bad, 1);
    kly_bin_u64(&bad, 0);
    KlyBinReader r = kly_bin_reader(bad.bytes.data, bad.bytes.len);
    KlyStrBuf warn = { 0 };
    KLY_EXPECT(!kly_agents_read(t.agents, &r, &warn));
    KLY_EXPECT_EQ_U64(kly_agents_state_hash(t.agents), continued);
    kly_sb_free(&warn);
    kly_bin_free(&bad);
    kly_save_report_free(&rep);
    kly_bin_free(&w);
    sim_free(&t);
    sim_free(&s);
}

/* Offset of the n-th occurrence of an 8-byte little-endian value. */
static int64_t find_u64(const KlyBinWriter *w, uint64_t v, int nth) {
    for (uint32_t i = 0; i + 8 <= w->bytes.len; ++i) {
        uint64_t x = 0;
        for (int k = 0; k < 8; ++k) x |= (uint64_t)w->bytes.data[i + k] << (8 * k);
        if (x == v && nth-- == 0) return i;
    }
    return -1;
}
static void put_u64(KlyBinWriter *w, int64_t at, uint64_t v) {
    for (int k = 0; k < 8; ++k) w->bytes.data[at + k] = (uint8_t)(v >> (8 * k));
}

/* The table is keyed by GUID: repeated or unsorted GUIDs are rejected, and
 * through the save, before anything is replaced. */
KLY_TEST(agents_rejects_duplicate_and_unsorted_guids) {
    Sim s = sim_make((KlyAgentsDesc){ .synchronous = true }, true);
    KlySave *save = s.save = kly_save_create(s.ecs);
    KLY_REQUIRE(kly_agents_attach_save(s.agents, save));
    const uint64_t g1 = 0x5a5a5a5a00000001ull, g2 = 0x5a5a5a5a00000002ull;
    VillagerMind m = { 0 };
    KLY_REQUIRE(kly_agents_add(s.agents, s.villager, g1, &m, N_HOME));
    KLY_REQUIRE(kly_agents_add(s.agents, s.villager, g2, &m, N_MARKET));
    kly_agents_frame(s.agents, 1.0f);
    KlyBinWriter table = { 0 };
    kly_agents_write(s.agents, &table);
    int64_t a1 = find_u64(&table, g1, 0), a2 = find_u64(&table, g2, 0);
    KLY_REQUIRE(a1 >= 0 && a2 > a1);
    uint64_t h = kly_agents_state_hash(s.agents);
    for (int variant = 0; variant < 2; ++variant) {
        KlyBinWriter bad = { 0 };
        kly_bin_bytes(&bad, table.bytes.data, table.bytes.len);
        if (variant == 0) put_u64(&bad, a2, g1); /* listed twice */
        else put_u64(&bad, a1, g2 + 1);          /* out of order */
        KlyBinReader r = kly_bin_reader(bad.bytes.data, bad.bytes.len);
        KlyStrBuf warn = { 0 };
        KLY_EXPECT(!kly_agents_read(s.agents, &r, &warn));
        KLY_EXPECT(strstr(kly_sb_cstr(&warn), variant == 0 ? "listed twice" : "out of GUID order") != NULL);
        KLY_EXPECT_EQ_U64(kly_agents_state_hash(s.agents), h);
        kly_sb_free(&warn);
        kly_bin_free(&bad);
    }
    /* Inside a save file the bad table fails the load without changes. */
    KlyBinWriter file = { 0 };
    kly_save_write_mem(save, &file);
    int64_t f2 = find_u64(&file, g2, 0);
    KLY_REQUIRE(f2 >= 0);
    put_u64(&file, f2, g1);
    uint64_t sum = kly_hash_bytes(file.bytes.data, file.bytes.len - 8, 0x6b736176652d6331ull); /* KSAVE_CHECK_SEED */
    put_u64(&file, (int64_t)file.bytes.len - 8, sum);
    KlyEntity marker = kly_entity_new(s.ecs);
    kly_entity_set_guid(s.ecs, marker, 0x77);
    kly_save_set_profile(s.ecs, marker, KLY_SAVE_GLOBAL); /* a commit would delete it */
    KlySaveReport rep = { 0 };
    KLY_EXPECT(!kly_save_read_mem(save, file.bytes.data, file.bytes.len, &rep));
    KLY_EXPECT(strstr(rep.error, "listed twice") != NULL);
    KLY_EXPECT(kly_entity_alive(s.ecs, marker));
    KLY_EXPECT_EQ_U64(kly_agents_state_hash(s.agents), h);
    kly_save_report_free(&rep);
    kly_bin_free(&file);
    kly_bin_free(&table);
    sim_free(&s);
}

KLY_TEST(agents_rejects_bad_input) {
    Sim s = sim_make((KlyAgentsDesc){ .synchronous = true }, false);
    kly_log_set_stderr(false);
    KLY_EXPECT(!kly_agents_add(s.agents, 0, 1, NULL, 0));
    KLY_EXPECT(!kly_agents_add(s.agents, s.villager, 1, NULL, 999));
    KLY_EXPECT(!kly_agents_add(s.agents, s.villager, 0, NULL, 0));
    KLY_EXPECT_EQ_INT(kly_agent_type_register(s.agents, &(KlyAgentTypeDesc){ .name = "Villager",
        .state_type = KLY_TYPE(VillagerMind), .offline_update = villager_offline, .materialize = villager_materialize }), 0);
    KLY_EXPECT_EQ_INT(kly_agent_type_find(s.agents, "Villager"), s.villager);
    /* Duplicate GUIDs keep the first. */
    VillagerMind m = { .hunger = 1 };
    kly_agents_add(s.agents, s.villager, 5, &m, 0);
    m.hunger = 2;
    kly_agents_add(s.agents, s.villager, 5, &m, 0);
    kly_agents_frame(s.agents, 0.1f);
    KLY_EXPECT_EQ_INT(kly_agents_count(s.agents), 1);
    kly_log_set_stderr(true);
    sim_free(&s);
}

/* ---- long durations ---- */

#define TICKER_FIELDS(F) F(uint32_t, updates, KLY_NONE) F(double, last_s, KLY_NONE)
KLY_COMPONENT(Ticker, TICKER_FIELDS)
KLY_COMPONENT_IMPL(Ticker, TICKER_FIELDS)

static double g_ticker_sleep = -1;

static void ticker_offline(KlyAgentCtx *c) {
    Ticker *t = c->state;
    t->updates++;
    t->last_s = c->now_s;
    if (g_ticker_sleep >= 0) kly_agent_sleep(c, g_ticker_sleep);
}

static KlyEntity ticker_materialize(KlyEcs *ecs, const KlyAgentPlacement *at, const void *state, void *user) {
    return 0;
}

static KlyAgents *ticker_agents(KlyRouteGraph *g, uint32_t *type) {
    KlyAgents *a = kly_agents_create(&(KlyAgentsDesc){ .routes = g, .world_seed = 1, .synchronous = true });
    *type = kly_agent_type_register(a, &(KlyAgentTypeDesc){ .name = "Ticker", .state_type = KLY_TYPE(Ticker),
        .offline_update = ticker_offline, .offline_tick = 1.0f, .materialize = ticker_materialize });
    return a;
}

/* "Infinite" durations (an impassable edge's cost, sleeping until woken) must
 * not wrap around when added to times or other costs. */
KLY_TEST(agents_infinite_durations_do_not_wrap) {
    KlyRouteGraph *g = make_routes();
    kly_route_set_edge_cost(g, E_HOME_GATE1, INFINITY);
    kly_route_set_edge_cost(g, E_GATE1_GATE2, 1e300);
    KlyRoutePath p = { 0 };
    KLY_REQUIRE(kly_route_find_path(g, N_HOME, N_MARKET, &p));
    KLY_EXPECT_EQ_INT(p.edges.len, 1);
    KLY_EXPECT_EQ_INT(p.edges.data[0], E_HOME_MARKET);
    KLY_EXPECT_EQ_U64(p.cost_us, 60000000ull);
    /* Through two "infinite" edges only: reachable, at a huge cost. */
    kly_route_set_edge_enabled(g, E_HOME_MARKET, false);
    KLY_REQUIRE(kly_route_find_path(g, N_HOME, N_MARKET, &p));
    KLY_EXPECT(p.cost_us > 1000000000000000000ull);
    kly_route_set_edge_enabled(g, E_HOME_MARKET, true);
    kly_route_path_free(&p);

    uint32_t type;
    KlyAgents *a = ticker_agents(g, &type);
    g_ticker_sleep = INFINITY;
    kly_agents_add(a, type, 5, NULL, N_HOME);
    for (int i = 0; i < 8; ++i) kly_agents_frame(a, 0.5f);
    Ticker t = { 0 };
    KLY_REQUIRE(kly_agents_read_state(a, 5, &t));
    KLY_EXPECT_EQ_INT(t.updates, 1);
    KlyAgentInfo info;
    KLY_REQUIRE(kly_agents_info(a, 5, &info));
    KLY_EXPECT(info.next_event_s > 1e12);
    kly_agents_notify(a, 5, 1, 0, 0); /* events still wake it */
    kly_agents_frame(a, 0.5f);
    KLY_REQUIRE(kly_agents_read_state(a, 5, &t));
    KLY_EXPECT_EQ_INT(t.updates, 2);
    g_ticker_sleep = -1;
    kly_agents_destroy(a);
    kly_route_graph_destroy(g);
}
