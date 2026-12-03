/* Klytotech agents — agent table, event-driven offscreen simulation, the
 * background thread, frame exchange and handoff. Saving is in agents_save.c,
 * routes in routes.c. */
#include "agents_internal.h"

#include <stdio.h>
#include <stdlib.h>

KlyTypeId KlyAgent__kly_type;

/* ---- event queue: binary heap on (time, guid) ---- */

static bool ev_less(const SimEvent *x, const SimEvent *y) {
    return x->time != y->time ? x->time < y->time : x->guid < y->guid;
}

static void queue_push(KlyAgents *a, SimEvent ev) {
    kly_vec_push(&a->queue, ev);
    uint32_t i = a->queue.len - 1;
    while (i) {
        uint32_t p = (i - 1) / 2;
        if (!ev_less(&a->queue.data[i], &a->queue.data[p])) break;
        SimEvent t = a->queue.data[i];
        a->queue.data[i] = a->queue.data[p];
        a->queue.data[p] = t;
        i = p;
    }
}

static SimEvent queue_pop(KlyAgents *a) {
    SimEvent top = a->queue.data[0];
    a->queue.data[0] = a->queue.data[--a->queue.len];
    uint32_t i = 0, n = a->queue.len;
    for (;;) {
        uint32_t l = 2 * i + 1, r = l + 1, m = i;
        if (l < n && ev_less(&a->queue.data[l], &a->queue.data[m])) m = l;
        if (r < n && ev_less(&a->queue.data[r], &a->queue.data[m])) m = r;
        if (m == i) break;
        SimEvent t = a->queue.data[i];
        a->queue.data[i] = a->queue.data[m];
        a->queue.data[m] = t;
        i = m;
    }
    return top;
}

/* ---- agent records ---- */

Agent *agents_get(KlyAgents *a, uint64_t guid) {
    uint64_t idx;
    return kly_map_get(&a->agent_index, guid, &idx) ? a->agents.data[idx] : NULL;
}

int agents_cmp_u64(const void *x, const void *y) {
    uint64_t p = *(const uint64_t *)x, q = *(const uint64_t *)y;
    return p < q ? -1 : p > q;
}

int agents_cmp_guid(const void *x, const void *y) {
    const Agent *p = *(Agent *const *)x, *q = *(Agent *const *)y;
    return p->guid < q->guid ? -1 : p->guid > q->guid;
}

void agents_free_agent(KlyAgents *a, Agent *ag) {
    if (ag->state) {
        kly_value_fini(a->types, a->atypes.data[ag->type].state, ag->state, 1);
        kly_free(ag->state);
    }
    kly_vec_free(&ag->route);
    kly_free(ag);
}

static void remove_agent(KlyAgents *a, uint64_t guid) {
    uint64_t idx;
    if (!kly_map_get(&a->agent_index, guid, &idx)) return;
    agents_free_agent(a, a->agents.data[idx]);
    kly_map_remove(&a->agent_index, guid);
    uint32_t last = a->agents.len - 1;
    if ((uint32_t)idx != last) {
        a->agents.data[idx] = a->agents.data[last];
        kly_map_set(&a->agent_index, a->agents.data[idx]->guid, idx);
    }
    a->agents.len--;
}

void agents_clear_table(KlyAgents *a) {
    for (uint32_t i = 0; i < a->agents.len; ++i) agents_free_agent(a, a->agents.data[i]);
    kly_vec_clear(&a->agents);
    kly_map_clear(&a->agent_index);
    kly_vec_clear(&a->queue);
    kly_map_clear(&a->facts);
}

static uint64_t node_zone(const KlyAgents *a, uint32_t node) {
    return node < a->routes->nodes.len ? a->routes->nodes.data[node].zone_key : 0;
}

void agents_schedule(KlyAgents *a, Agent *ag) {
    ag->sched++;
    if (ag->mode != MODE_ABSTRACT) return;
    uint64_t t = ag->next_update_us;
    if (ag->edge != KLY_ROUTE_NONE && ag->arrive_us < t) t = ag->arrive_us;
    queue_push(a, (SimEvent){ t, ag->guid, ag->sched });
}

static void post(KlyAgents *a, uint32_t kind, uint64_t guid, uint64_t x, uint64_t y, uint64_t time) {
    kly_mutex_lock(&a->io_lock);
    kly_vec_push(&a->outbox, ((OutMsg){ kind, guid, x, y, time, a->cur.index, a->cur.index + a->latency }));
    kly_mutex_unlock(&a->io_lock);
}

/* ---- travel ---- */

static bool plan(KlyAgents *a, Agent *ag, uint32_t from, uint32_t to) {
    if (!route_find_path(a->routes, from, to, &a->scratch, &a->path)) return false;
    kly_vec_clear(&ag->route);
    for (uint32_t i = 0; i < a->path.edges.len; ++i) kly_vec_push(&ag->route, a->path.edges.data[i]);
    ag->route_pos = 0;
    ag->replan = false;
    ag->plan_version = a->graph_version;
    return true;
}

static void clear_route(Agent *ag) {
    kly_vec_clear(&ag->route);
    ag->route_pos = 0;
    ag->dest = KLY_ROUTE_NONE;
}

/* At `node`, time `t`: start the next edge of the route, replanning if the
 * graph changed since the route was made. */
static void start_next_edge(KlyAgents *a, Agent *ag, uint64_t t) {
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (ag->dest == KLY_ROUTE_NONE) return;
        if (ag->replan || ag->plan_version != a->graph_version) {
            if (!plan(a, ag, ag->node, ag->dest)) {
                ag->blocked = true;
                clear_route(ag);
                return;
            }
        }
        if (ag->route_pos >= ag->route.len) {
            ag->arrived = true;
            clear_route(ag);
            return;
        }
        uint32_t ei = ag->route.data[ag->route_pos];
        const KlyRouteEdge *e = &a->routes->edges.data[ei];
        if (!e->enabled || e->from != ag->node) {
            ag->replan = true;
            continue;
        }
        ag->route_pos++;
        ag->edge = ei;
        ag->depart_us = t;
        ag->arrive_us = route_add_us(t, e->cost_us);
        return;
    }
    ag->blocked = true;
    clear_route(ag);
}

static KlyAgentPlacement placement(const KlyAgents *a, const Agent *ag, uint64_t t) {
    KlyAgentPlacement p = { .guid = ag->guid, .type = ag->type + 1, .node = ag->node,
                            .next_node = KLY_ROUTE_NONE, .dest_node = ag->dest };
    p.zone_key = node_zone(a, ag->node);
    if (ag->node < a->routes->nodes.len) p.pos = a->routes->nodes.data[ag->node].pos;
    if (ag->edge != KLY_ROUTE_NONE) {
        const KlyRouteEdge *e = &a->routes->edges.data[ag->edge];
        p.next_node = e->to;
        double prog = ag->arrive_us > ag->depart_us
                          ? (double)(t - ag->depart_us) / (double)(ag->arrive_us - ag->depart_us) : 1.0;
        prog = KLY_CLAMP(prog, 0.0, 1.0);
        p.edge_progress = (float)prog;
        if (!(e->flags & KLY_ROUTE_PORTAL)) {
            KlyDVec3 f = a->routes->nodes.data[e->from].pos, to = a->routes->nodes.data[e->to].pos;
            p.pos = kly_dv3(f.x + (to.x - f.x) * prog, f.y + (to.y - f.y) * prog, f.z + (to.z - f.z) * prog);
        }
    }
    p.now_s = (double)t / 1e6;
    p.since_update_s = (double)(t - KLY_MIN(t, ag->last_update_us)) / 1e6;
    return p;
}

/* ---- offline updates ---- */

typedef struct UpdateScope {
    KlyAgents *a;
    Agent *ag;
    uint64_t now;
    int64_t sleep_us;  /* -1 = type's tick */
} UpdateScope;

static void run_update(KlyAgents *a, Agent *ag, uint64_t t, const KlyAgentEvent *ev) {
    const AgentType *ty = &a->atypes.data[ag->type];
    UpdateScope scope = { a, ag, t, -1 };
    KlyAgentCtx ctx = {
        .guid = ag->guid, .type = ag->type + 1, .state = ag->state, .rng = &ag->rng,
        .now_s = (double)t / 1e6, .elapsed_s = (double)(t - KLY_MIN(t, ag->last_update_us)) / 1e6,
        .routes = a->routes, .arrived = ag->arrived, .blocked = ag->blocked, .event = ev, .user = ty->user,
        .priv_ = &scope,
    };
    ag->arrived = ag->blocked = false;
    ty->offline(&ctx);
    ag->last_update_us = t;
    uint64_t step = scope.sleep_us >= 0 ? (uint64_t)scope.sleep_us : ty->tick_us;
    ag->next_update_us = route_add_us(t, step ? step : 1);
    ag->updates++;
}

/* Processes one due event for an abstract agent at time t. */
static void agent_event(KlyAgents *a, Agent *ag, uint64_t t, const KlyAgentEvent *ev) {
    while (ag->edge != KLY_ROUTE_NONE && ag->arrive_us <= t) {
        uint64_t at = ag->arrive_us;
        ag->node = a->routes->edges.data[ag->edge].to;
        ag->edge = KLY_ROUTE_NONE;
        if (kly_map_has(&a->full_zones, node_zone(a, ag->node))) {
            /* Walked into a zone that is simulated in full: hand it over. */
            ag->mode = MODE_PENDING;
            ag->sched++;
            post(a, OUT_MATERIALIZE, ag->guid, node_zone(a, ag->node), 0, at);
            return;
        }
        start_next_edge(a, ag, at);
    }
    if (ev || ag->arrived || ag->blocked || ag->next_update_us <= t) run_update(a, ag, t, ev);
    agents_schedule(a, ag);
}

uint32_t kly_agent_node(const KlyAgentCtx *ctx) { return ((UpdateScope *)ctx->priv_)->ag->node; }

uint64_t kly_agent_zone(const KlyAgentCtx *ctx) {
    const UpdateScope *s = ctx->priv_;
    return node_zone(s->a, s->ag->node);
}

bool kly_agent_travelling(const KlyAgentCtx *ctx) { return ((UpdateScope *)ctx->priv_)->ag->edge != KLY_ROUTE_NONE; }

bool kly_agent_travel_to(KlyAgentCtx *ctx, uint32_t node) {
    UpdateScope *s = ctx->priv_;
    Agent *ag = s->ag;
    uint32_t from = ag->edge != KLY_ROUTE_NONE ? s->a->routes->edges.data[ag->edge].to : ag->node;
    if (!plan(s->a, ag, from, node)) return false;
    ag->dest = node;
    if (ag->edge == KLY_ROUTE_NONE) {
        start_next_edge(s->a, ag, s->now);
        ag->arrived = false; /* already there: nothing to report */
    }
    return true;
}

void kly_agent_stop(KlyAgentCtx *ctx) { clear_route(((UpdateScope *)ctx->priv_)->ag); }

void kly_agent_sleep(KlyAgentCtx *ctx, double seconds) {
    ((UpdateScope *)ctx->priv_)->sleep_us = (int64_t)route_seconds_to_us(seconds);
}

void kly_agent_post(KlyAgentCtx *ctx, uint32_t kind, uint64_t x, uint64_t y) {
    UpdateScope *s = ctx->priv_;
    /* The designer's kind rides above the internal kind (kinds < 2^24). */
    post(s->a, OUT_USER | (kind << 8), s->ag->guid, x, y, s->now);
}

int64_t kly_agent_fact(const KlyAgentCtx *ctx, uint64_t key, int64_t dflt) {
    uint64_t v;
    return kly_map_get(&((UpdateScope *)ctx->priv_)->a->facts, key, &v) ? (int64_t)v : dflt;
}

/* ---- frame processing (sim_lock held) ---- */

static void apply_msg(KlyAgents *a, InMsg *m, uint64_t t) {
    switch (m->kind) {
    case IN_ADD: {
        if (agents_get(a, m->guid)) {
            kly_log_warn("agents: agent %016llx already exists", (unsigned long long)m->guid);
            kly_value_fini(a->types, a->atypes.data[m->u].state, m->state, 1);
            kly_free(m->state);
            break;
        }
        Agent *ag = KLY_NEW(Agent);
        ag->guid = m->guid;
        ag->type = m->u;
        ag->state = m->state;
        ag->rng = kly_rng_seed(kly_hash_combine(a->world_seed, m->guid), m->guid);
        ag->node = (uint32_t)m->a;
        ag->edge = KLY_ROUTE_NONE;
        ag->dest = KLY_ROUTE_NONE;
        ag->last_update_us = t;
        ag->next_update_us = t;
        kly_map_set(&a->agent_index, ag->guid, a->agents.len);
        kly_vec_push(&a->agents, ag);
        if (kly_map_has(&a->full_zones, node_zone(a, ag->node))) {
            ag->mode = MODE_PENDING;
            post(a, OUT_MATERIALIZE, ag->guid, node_zone(a, ag->node), 0, t);
        } else {
            agents_schedule(a, ag);
        }
        break;
    }
    case IN_REMOVE: remove_agent(a, m->guid); break;
    case IN_NOTIFY: {
        Agent *ag = agents_get(a, m->guid);
        if (!ag || ag->mode != MODE_ABSTRACT) break; /* materialized agents get events through the ECS */
        KlyAgentEvent ev = { m->u, m->a, m->b };
        agent_event(a, ag, t, &ev);
        break;
    }
    case IN_FACT: kly_map_set(&a->facts, m->a, m->b); break;
    case IN_EDGE_ENABLED:
        if (m->a < a->routes->edges.len) a->routes->edges.data[m->a].enabled = m->b != 0;
        a->graph_version++;
        break;
    case IN_EDGE_COST:
        if (m->a < a->routes->edges.len) a->routes->edges.data[m->a].cost_us = m->b;
        a->graph_version++;
        break;
    default: break;
    }
}

/* Processes up to `budget` due events (0 = all). True when none remain. */
static bool process_until(KlyAgents *a, uint64_t t_end, uint32_t budget) {
    uint32_t n = 0;
    while (a->queue.len && a->queue.data[0].time <= t_end) {
        if (budget && n >= budget) return false;
        SimEvent ev = queue_pop(a);
        Agent *ag = agents_get(a, ev.guid);
        if (!ag || ag->sched != ev.sched || ag->mode != MODE_ABSTRACT) continue;
        agent_event(a, ag, ev.time, NULL);
        n++;
    }
    return true;
}

/* One slice of work. Returns false when there is nothing to do. */
static bool sim_step(KlyAgents *a, uint32_t budget) {
    if (!a->cur_valid) {
        kly_mutex_lock(&a->io_lock);
        bool have = a->inbox_head < a->inbox.len;
        if (have) {
            a->cur = a->inbox.data[a->inbox_head++];
            if (a->inbox_head == a->inbox.len) a->inbox_head = a->inbox.len = 0;
        }
        kly_mutex_unlock(&a->io_lock);
        if (!have) return false;
        a->cur_valid = true;
        a->cur_applied = false;
    }
    if (!a->cur_applied) {
        /* Messages first, at the frame's start time: every event up to that
         * time was processed with the previous frame. */
        for (uint32_t i = 0; i < a->cur.msgs.len; ++i) apply_msg(a, &a->cur.msgs.data[i], a->cur.t_start);
        kly_vec_free(&a->cur.msgs);
        a->cur_applied = true;
    }
    if (!process_until(a, a->cur.t_end, budget)) return true;
    a->sim_time = a->cur.t_end;
    a->cur_valid = false;
    atomic_store(&a->done_frame, a->cur.index);
    return true;
}

void agents_run_until(KlyAgents *a, uint64_t frame) {
    while (atomic_load(&a->done_frame) < frame)
        if (!sim_step(a, 0)) break;
}

static void thread_main(void *arg) {
    KlyAgents *a = arg;
    for (;;) {
        kly_mutex_lock(&a->io_lock);
        while (!a->quit && (a->paused || atomic_load(&a->done_frame) >= atomic_load(&a->submitted)))
            kly_cond_wait(&a->work_cond, &a->io_lock);
        bool quit = a->quit;
        kly_mutex_unlock(&a->io_lock);
        if (quit) break;
        kly_mutex_lock(&a->sim_lock);
        sim_step(a, a->batch);
        kly_mutex_unlock(&a->sim_lock);
        kly_thread_yield();
    }
}

/* ---- lifecycle ---- */

KlyId kly_agents_register_components(KlyEcs *ecs) {
    KlyId id = kly_component_lookup(ecs, "KlyAgent");
    if (!id) {
        static const KlyFieldDesc f[] = {
            { .name = "guid", .type = KLY_TYPE_U64, .offset = offsetof(KlyAgent, guid), .read_only = true },
            { .name = "type", .type = KLY_TYPE_U32, .offset = offsetof(KlyAgent, type), .read_only = true },
        };
        static const KlyTypeDesc d = { .name = "KlyAgent", .kind = KLY_KIND_STRUCT, .size = sizeof(KlyAgent),
                                       .align = _Alignof(KlyAgent), .fields = f, .field_count = 2 };
        id = kly_component_register(ecs, &(KlyComponentDesc){ .type = &d });
    }
    return id;
}

static void register_ecs_types(KlyAgents *a) {
    KlyId id = kly_agents_register_components(a->ecs);
    KlyAgent__kly_type = (KlyTypeId)id;
    a->profile_id = kly_component_lookup(a->ecs, "SaveProfile");
}

KlyAgents *kly_agents_create(const KlyAgentsDesc *desc) {
    KlyAgents *a = KLY_NEW(KlyAgents);
    a->ecs = desc->ecs;
    a->world_seed = desc->world_seed ? desc->world_seed : kly_rng_world_seed();
    a->synchronous = desc->synchronous;
    a->latency = desc->latency_frames;
    a->batch = desc->batch_events ? desc->batch_events : 256;
    a->snap = desc->snap;
    a->user = desc->user;
    a->types = kly_types_create();
    a->base_routes = kly_route_graph_clone(desc->routes);
    a->routes = kly_route_graph_clone(desc->routes);
    kly_mutex_init(&a->sim_lock);
    kly_mutex_init(&a->io_lock);
    kly_cond_init(&a->work_cond);
    if (a->ecs) register_ecs_types(a);
    if (!a->synchronous) {
        a->thread_running = kly_thread_start(&a->thread, "kly-agents", thread_main, a, KLY_THREAD_PRIORITY_LOWEST);
        if (!a->thread_running) {
            kly_log_warn("agents: no background thread; running synchronously");
            a->synchronous = true;
        }
    }
    return a;
}

void agents_free_msgs(KlyAgents *a, InMsgVec *v) {
    for (uint32_t i = 0; i < v->len; ++i)
        if (v->data[i].state) {
            kly_value_fini(a->types, a->atypes.data[v->data[i].u].state, v->data[i].state, 1);
            kly_free(v->data[i].state);
        }
    kly_vec_free(v);
}

void kly_agents_destroy(KlyAgents *a) {
    if (!a) return;
    if (a->thread_running) {
        kly_mutex_lock(&a->io_lock);
        a->quit = true;
        kly_cond_broadcast(&a->work_cond);
        kly_mutex_unlock(&a->io_lock);
        kly_thread_join(&a->thread);
    }
    if (a->save) kly_save_unregister_chunk(a->save, KLY_SAVE_CHUNK_AGENTS);
    for (uint32_t i = a->inbox_head; i < a->inbox.len; ++i) agents_free_msgs(a, &a->inbox.data[i].msgs);
    kly_vec_free(&a->inbox);
    if (a->cur_valid && !a->cur_applied) agents_free_msgs(a, &a->cur.msgs);
    agents_free_msgs(a, &a->back);
    agents_clear_table(a);
    kly_vec_free(&a->agents);
    kly_map_free(&a->agent_index);
    kly_vec_free(&a->queue);
    kly_map_free(&a->facts);
    kly_map_free(&a->full_zones);
    kly_vec_free(&a->outbox);
    kly_vec_free(&a->delivered);
    kly_map_free(&a->online);
    kly_map_free(&a->removing);
    route_scratch_free(&a->scratch);
    kly_route_path_free(&a->path);
    kly_route_graph_destroy(a->routes);
    kly_route_graph_destroy(a->base_routes);
    for (uint32_t i = 0; i < a->atypes.len; ++i) kly_free(a->atypes.data[i].name);
    kly_vec_free(&a->atypes);
    kly_types_destroy(a->types);
    kly_cond_destroy(&a->work_cond);
    kly_mutex_destroy(&a->io_lock);
    kly_mutex_destroy(&a->sim_lock);
    kly_free(a);
}

KlyTypeRegistry *kly_agents_types(KlyAgents *a) { return a->types; }

uint32_t kly_agent_type_find(const KlyAgents *a, const char *name) {
    for (uint32_t i = 0; i < a->atypes.len; ++i)
        if (strcmp(a->atypes.data[i].name, name) == 0) return i + 1;
    return 0;
}

uint32_t kly_agent_type_register(KlyAgents *a, const KlyAgentTypeDesc *d) {
    if (!d || !d->name || !d->state_type || d->state_type->kind != KLY_KIND_STRUCT || !d->offline_update ||
        !d->materialize) {
        kly_log_error("agents: invalid agent type");
        return 0;
    }
    if (kly_agent_type_find(a, d->name)) {
        kly_log_error("agents: agent type '%s' already registered", d->name);
        return 0;
    }
    KlyTypeId st = kly_types_register(a->types, d->state_type);
    if (!st) return 0;
    AgentType t = { .name = kly_strdup(d->name), .state = st, .offline = d->offline_update,
                    .materialize = d->materialize, .dematerialize = d->dematerialize, .user = d->user };
    t.tick_us = route_seconds_to_us(d->offline_tick > 0 ? d->offline_tick : 1.0);
    if (!t.tick_us) t.tick_us = 1;
    if (a->ecs) {
        char tag_name[160];
        snprintf(tag_name, sizeof tag_name, "Agent.%s", d->name);
        KlyTypeDesc tag = { .name = tag_name, .kind = KLY_KIND_STRUCT, .size = 0, .align = 1 };
        t.tag = kly_component_lookup(a->ecs, tag_name);
        if (!t.tag) t.tag = kly_component_register(a->ecs, &(KlyComponentDesc){ .type = &tag });
        if (d->online_system) {
            KlySystemDesc sd = { .name = t.name, .phase = KLY_PHASE_UPDATE, .fn = d->online_system, .ctx = d->user };
            sd.query.terms[0] = (KlyTerm){ KLY_ID(KlyAgent), KLY_ACCESS_READ };
            sd.query.terms[1] = (KlyTerm){ t.tag, KLY_ACCESS_NONE };
            kly_system_register(a->ecs, &sd);
        }
    }
    kly_vec_push(&a->atypes, t);
    return a->atypes.len;
}

/* ---- main -> agents ---- */

bool kly_agents_add(KlyAgents *a, uint32_t type, uint64_t guid, const void *state, uint32_t node) {
    if (!type || type > a->atypes.len || !guid || node >= a->base_routes->nodes.len) {
        kly_log_error("agents: invalid agent %016llx", (unsigned long long)guid);
        return false;
    }
    KlyTypeId st = a->atypes.data[type - 1].state;
    const KlyTypeDesc *d = kly_types_get(a->types, st);
    void *v = kly_calloc(1, d->size ? d->size : 1);
    kly_value_init(a->types, st, v, 1);
    if (state) kly_value_copy(a->types, st, v, state, 1);
    kly_vec_push(&a->back, ((InMsg){ .kind = IN_ADD, .guid = guid, .a = node, .u = type - 1, .state = v }));
    return true;
}

void kly_agents_remove(KlyAgents *a, uint64_t guid) {
    uint64_t e;
    if (kly_map_get(&a->online, guid, &e)) {
        if (a->ecs && kly_entity_alive(a->ecs, e)) kly_entity_delete(a->ecs, e);
        kly_map_remove(&a->online, guid);
        kly_mutex_lock(&a->sim_lock);
        Agent *ag = agents_get(a, guid);
        if (ag) ag->mode = MODE_ABSTRACT, ag->entity = 0;
        kly_mutex_unlock(&a->sim_lock);
    }
    kly_map_set(&a->removing, guid, 1);
    kly_vec_push(&a->back, ((InMsg){ .kind = IN_REMOVE, .guid = guid }));
}

void kly_agents_notify(KlyAgents *a, uint64_t guid, uint32_t kind, uint64_t arg0, uint64_t arg1) {
    kly_vec_push(&a->back, ((InMsg){ .kind = IN_NOTIFY, .guid = guid, .a = arg0, .b = arg1, .u = kind }));
}

void kly_agents_set_fact(KlyAgents *a, uint64_t key, int64_t value) {
    kly_vec_push(&a->back, ((InMsg){ .kind = IN_FACT, .a = key, .b = (uint64_t)value }));
}

void kly_agents_set_edge_enabled(KlyAgents *a, uint32_t edge, bool enabled) {
    kly_vec_push(&a->back, ((InMsg){ .kind = IN_EDGE_ENABLED, .a = edge, .b = enabled }));
}

void kly_agents_set_edge_cost(KlyAgents *a, uint32_t edge, double cost_s) {
    kly_vec_push(&a->back, ((InMsg){ .kind = IN_EDGE_COST, .a = edge, .b = route_seconds_to_us(cost_s) }));
}

/* ---- handoff ---- */

bool agents_materialize(KlyAgents *a, Agent *ag) {
    if (!a->ecs || kly_map_has(&a->removing, ag->guid)) return false;
    const AgentType *ty = &a->atypes.data[ag->type];
    KlyAgentPlacement p = placement(a, ag, a->sim_time);
    if (a->snap) a->snap(a->user, p.zone_key, &p.pos);
    KlyEntity e = ty->materialize(a->ecs, &p, ag->state, ty->user);
    if (!e) return false;
    kly_entity_set_guid(a->ecs, e, ag->guid);
    kly_set_id(a->ecs, e, KLY_ID(KlyAgent), &(KlyAgent){ ag->guid, ag->type + 1 });
    if (ty->tag) kly_add_id(a->ecs, e, ty->tag);
    if (a->profile_id) {
        KlySaveProfile *sp = kly_ensure_id(a->ecs, e, a->profile_id);
        sp->kind = KLY_SAVE_GLOBAL;
        sp->agent = true;
    }
    if (!kly_target(a->ecs, e, KLY_ID(InZone), 0)) {
        KlyEntity z = kly_entity_by_guid(a->ecs, p.zone_key);
        if (z) kly_add_id(a->ecs, e, kly_pair(KLY_ID(InZone), z));
    }
    ag->mode = MODE_ONLINE;
    ag->entity = e;
    ag->sched++;
    kly_map_set(&a->online, ag->guid, e);
    return true;
}

/* Reads a materialized agent back into its record. With `release`, the
 * agent returns to the abstract simulation and its entity is deleted. */
void agents_capture(KlyAgents *a, Agent *ag, bool release) {
    const AgentType *ty = &a->atypes.data[ag->type];
    uint64_t t = a->sim_time;
    KlyAgentPlacement p = placement(a, ag, t);
    p.node = KLY_ROUTE_NONE;
    p.next_node = KLY_ROUTE_NONE;
    p.dest_node = KLY_ROUTE_NONE;
    bool alive = a->ecs && ag->entity && kly_entity_alive(a->ecs, ag->entity);
    if (alive) {
        KlyEntity z = kly_target(a->ecs, ag->entity, KLY_ID(InZone), 0);
        if (z) p.zone_key = kly_entity_guid(a->ecs, z);
        if (ty->dematerialize) ty->dematerialize(a->ecs, ag->entity, ag->state, &p, ty->user);
        uint32_t node = p.node < a->routes->nodes.len ? p.node : kly_route_nearest_node(a->routes, p.zone_key, p.pos);
        if (node != KLY_ROUTE_NONE) ag->node = node;
    }
    if (!release) return;
    if (alive) kly_entity_delete(a->ecs, ag->entity);
    kly_map_remove(&a->online, ag->guid);
    ag->entity = 0;
    ag->mode = MODE_ABSTRACT;
    ag->edge = KLY_ROUTE_NONE;
    clear_route(ag);
    ag->last_update_us = t; /* the online systems ran it until now */
    ag->next_update_us = t;
    if (p.dest_node < a->routes->nodes.len && plan(a, ag, ag->node, p.dest_node)) {
        ag->dest = p.dest_node;
        start_next_edge(a, ag, t);
    }
    agents_schedule(a, ag);
}

static uint32_t collect_sorted(KlyAgents *a, Agent ***out) {
    *out = kly_alloc(sizeof(Agent *) * (a->agents.len ? a->agents.len : 1));
    if (a->agents.len) memcpy(*out, a->agents.data, sizeof(Agent *) * a->agents.len);
    if (a->agents.len > 1) qsort(*out, a->agents.len, sizeof(Agent *), agents_cmp_guid);
    return a->agents.len;
}

uint32_t kly_agents_zone_full(KlyAgents *a, uint64_t zone_key) {
    kly_mutex_lock(&a->sim_lock);
    agents_run_until(a, a->frame_index);
    kly_map_set(&a->full_zones, zone_key, 1);
    Agent **list;
    uint32_t n = collect_sorted(a, &list), count = 0;
    for (uint32_t i = 0; i < n; ++i) {
        Agent *ag = list[i];
        if (ag->mode == MODE_ONLINE || node_zone(a, ag->node) != zone_key) continue;
        if (agents_materialize(a, ag)) count++;
        else if (ag->mode == MODE_PENDING) ag->mode = MODE_ABSTRACT, agents_schedule(a, ag);
    }
    kly_free(list);
    kly_mutex_unlock(&a->sim_lock);
    return count;
}

uint32_t kly_agents_zone_unfull(KlyAgents *a, uint64_t zone_key) {
    kly_mutex_lock(&a->sim_lock);
    agents_run_until(a, a->frame_index);
    kly_map_remove(&a->full_zones, zone_key);
    Agent **list;
    uint32_t n = collect_sorted(a, &list), count = 0;
    for (uint32_t i = 0; i < n; ++i) {
        Agent *ag = list[i];
        if (ag->mode != MODE_ONLINE) continue;
        uint64_t zk = node_zone(a, ag->node);
        if (a->ecs && kly_entity_alive(a->ecs, ag->entity)) {
            KlyEntity z = kly_target(a->ecs, ag->entity, KLY_ID(InZone), 0);
            if (z) zk = kly_entity_guid(a->ecs, z);
        }
        if (zk != zone_key) continue;
        agents_capture(a, ag, true);
        count++;
    }
    kly_free(list);
    kly_mutex_unlock(&a->sim_lock);
    return count;
}

/* ---- frames ---- */

static void deliver(KlyAgents *a) {
    if (a->frame_index < (uint64_t)a->latency + 1) return;
    uint64_t due = a->frame_index - a->latency;
    if (atomic_load(&a->done_frame) < due) {
        /* The thread is further behind than the latency allows: finish the
         * work here rather than let delivery depend on its timing. */
        kly_mutex_lock(&a->sim_lock);
        agents_run_until(a, due);
        kly_mutex_unlock(&a->sim_lock);
    }
    KlyVec(OutMsg) take = { 0 };
    kly_mutex_lock(&a->io_lock);
    uint32_t n = 0;
    while (n < a->outbox.len && a->outbox.data[n].deliver_at <= a->frame_index) n++;
    if (n) {
        kly_vec_reserve(&take, n);
        memcpy(take.data, a->outbox.data, sizeof(OutMsg) * n);
        take.len = n;
        memmove(a->outbox.data, a->outbox.data + n, sizeof(OutMsg) * (a->outbox.len - n));
        a->outbox.len -= n;
    }
    kly_mutex_unlock(&a->io_lock);
    bool any_materialize = false;
    for (uint32_t i = 0; i < take.len; ++i) {
        const OutMsg *m = &take.data[i];
        if ((m->kind & 0xff) == OUT_USER)
            kly_vec_push(&a->delivered, ((KlyAgentMsg){ m->kind >> 8, m->guid, m->a, m->b, (double)m->time_us / 1e6,
                                                         m->frame }));
        else if (m->kind == OUT_MATERIALIZE) any_materialize = true;
    }
    if (any_materialize) {
        /* Catch up fully, so materialization happens at a defined point. */
        kly_mutex_lock(&a->sim_lock);
        agents_run_until(a, a->frame_index);
        for (uint32_t i = 0; i < take.len; ++i) {
            const OutMsg *m = &take.data[i];
            if (m->kind != OUT_MATERIALIZE) continue;
            Agent *ag = agents_get(a, m->guid);
            if (!ag || ag->mode != MODE_PENDING) continue;
            if (kly_map_has(&a->full_zones, node_zone(a, ag->node)) && agents_materialize(a, ag)) continue;
            ag->mode = MODE_ABSTRACT;
            ag->next_update_us = KLY_MAX(ag->next_update_us, a->sim_time);
            agents_schedule(a, ag);
        }
        kly_mutex_unlock(&a->sim_lock);
    }
    kly_vec_free(&take);
}

void kly_agents_frame(KlyAgents *a, float dt) {
    uint64_t dt_us = route_seconds_to_us(dt);
    kly_mutex_lock(&a->io_lock);
    a->frame_index++;
    kly_vec_push(&a->inbox, ((Frame){ a->frame_index, a->main_time, a->main_time + dt_us, a->back }));
    atomic_store(&a->submitted, a->frame_index);
    kly_cond_signal(&a->work_cond);
    kly_mutex_unlock(&a->io_lock);
    a->back = (InMsgVec){ 0 };
    a->main_time += dt_us;
    kly_map_clear(&a->removing);
    if (a->synchronous) {
        kly_mutex_lock(&a->sim_lock);
        agents_run_until(a, a->frame_index);
        kly_mutex_unlock(&a->sim_lock);
    }
    deliver(a);
}

void kly_agents_sync(KlyAgents *a) {
    kly_mutex_lock(&a->sim_lock);
    agents_run_until(a, a->frame_index);
    kly_mutex_unlock(&a->sim_lock);
}

double kly_agents_time(const KlyAgents *a) { return (double)a->main_time / 1e6; }
uint64_t kly_agents_frame_index(const KlyAgents *a) { return a->frame_index; }

void kly_agents_pause_thread(KlyAgents *a, bool paused) {
    kly_mutex_lock(&a->io_lock);
    a->paused = paused;
    kly_cond_broadcast(&a->work_cond);
    kly_mutex_unlock(&a->io_lock);
}

bool kly_agents_poll(KlyAgents *a, KlyAgentMsg *out) {
    if (a->delivered_head >= a->delivered.len) {
        a->delivered.len = a->delivered_head = 0;
        return false;
    }
    *out = a->delivered.data[a->delivered_head++];
    return true;
}

/* ---- inspection ---- */

uint32_t kly_agents_count(KlyAgents *a) {
    kly_agents_sync(a);
    return a->agents.len;
}

bool kly_agents_info(KlyAgents *a, uint64_t guid, KlyAgentInfo *out) {
    kly_mutex_lock(&a->sim_lock);
    agents_run_until(a, a->frame_index);
    Agent *ag = agents_get(a, guid);
    if (ag) {
        out->guid = guid;
        out->type = ag->type + 1;
        out->materialized = ag->mode == MODE_ONLINE;
        out->entity = ag->entity;
        out->place = placement(a, ag, a->sim_time);
        uint64_t t = ag->next_update_us;
        if (ag->edge != KLY_ROUTE_NONE && ag->arrive_us < t) t = ag->arrive_us;
        out->next_event_s = (double)t / 1e6;
        out->updates = ag->updates;
    }
    kly_mutex_unlock(&a->sim_lock);
    return ag != NULL;
}

bool kly_agents_read_state(KlyAgents *a, uint64_t guid, void *out) {
    kly_mutex_lock(&a->sim_lock);
    agents_run_until(a, a->frame_index);
    Agent *ag = agents_get(a, guid);
    if (ag) kly_value_copy(a->types, a->atypes.data[ag->type].state, out, ag->state, 1);
    kly_mutex_unlock(&a->sim_lock);
    return ag != NULL;
}

uint64_t kly_agents_state_hash(KlyAgents *a) {
    kly_mutex_lock(&a->sim_lock);
    agents_run_until(a, a->frame_index);
    Agent **list;
    uint32_t n = collect_sorted(a, &list);
    uint64_t h = kly_hash_combine(0xa6e7, a->sim_time);
    for (uint32_t i = 0; i < n; ++i) {
        const Agent *ag = list[i];
        h = kly_hash_combine(h, ag->guid);
        h = kly_hash_combine(h, ag->type);
        h = kly_value_hash(a->types, a->atypes.data[ag->type].state, ag->state, h);
        h = kly_hash_combine(kly_hash_combine(h, ag->rng.state), ag->rng.inc);
        h = kly_hash_combine(h, ((uint64_t)ag->node << 32) | ag->edge);
        h = kly_hash_combine(kly_hash_combine(h, ag->depart_us), ag->arrive_us);
        for (uint32_t k = ag->route_pos; k < ag->route.len; ++k) h = kly_hash_combine(h, ag->route.data[k]);
        h = kly_hash_combine(h, ag->dest);
        h = kly_hash_combine(kly_hash_combine(h, ag->last_update_us), ag->next_update_us);
        h = kly_hash_combine(h, ((uint64_t)ag->mode << 8) | ((uint64_t)ag->arrived << 1) | ag->blocked);
        h = kly_hash_combine(h, ag->updates);
    }
    /* Facts in key order. */
    KlyVec(uint64_t) keys = { 0 };
    for (uint32_t i = 0; i < a->facts.count; ++i) kly_vec_push(&keys, a->facts.keys[i]);
    if (keys.len > 1) qsort(keys.data, keys.len, sizeof(uint64_t), agents_cmp_u64);
    for (uint32_t i = 0; i < keys.len; ++i)
        h = kly_hash_combine(kly_hash_combine(h, keys.data[i]), kly_map_get_or(&a->facts, keys.data[i], 0));
    for (uint32_t i = 0; i < a->routes->edges.len; ++i)
        h = kly_hash_combine(h, a->routes->edges.data[i].cost_us * 2 + a->routes->edges.data[i].enabled);
    kly_vec_free(&keys);
    kly_free(list);
    kly_mutex_unlock(&a->sim_lock);
    return h;
}
