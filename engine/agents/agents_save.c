/* Klytotech agents — agent table serialization (the save's AGNT chunk).
 *
 *   u32 version, u64 sim_time_us, u64 base_route_graph_hash
 *   varu n { u32 edge, u8 enabled, u64 cost_us }          edges changed by world events
 *   varu n { u64 key, u64 value }                          facts, ascending key
 *   varu n { agent }                                       ascending GUID
 *   varu n { u32 frames_left, u32 kind, u64 guid, a, b, time_us }   undelivered messages
 *
 * agent: u64 guid, str type, u32 len + reflected state, u64 rng state, inc,
 *        u32 node, edge, u64 depart, arrive, varu route_len { u32 edge },
 *        u32 dest, u8 replan, u64 last_update, next_update, u8 flags, u64 updates
 *
 * Agents are stored in strictly ascending GUID order; a table with repeated
 * or unsorted GUIDs is rejected (GUIDs key the agent index).
 *
 * Materialized agents are read back through their type's dematerialize
 * first, so the file always holds current state. After loading every agent
 * is abstract; those in zones that are currently Full materialize again. */
#include "agents_internal.h"

#include <stdio.h>
#include <stdlib.h>

#define AGENTS_SAVE_VERSION 1u

typedef KlyVec(Agent *) AgentPtrVec;

static void write_agent(KlyAgents *a, const Agent *ag, KlyBinWriter *w) {
    const AgentType *ty = &a->atypes.data[ag->type];
    kly_bin_u64(w, ag->guid);
    kly_bin_str(w, ty->name);
    KlySerialCtx ctx = kly_serial_ctx(a->types);
    uint32_t at = kly_bin_reserve_u32(w);
    uint32_t start = w->bytes.len;
    kly_serial_write_bin(&ctx, ty->state, ag->state, NULL, w);
    kly_bin_patch_u32(w, at, w->bytes.len - start);
    kly_bin_u64(w, ag->rng.state);
    kly_bin_u64(w, ag->rng.inc);
    kly_bin_u32(w, ag->node);
    kly_bin_u32(w, ag->edge);
    kly_bin_u64(w, ag->depart_us);
    kly_bin_u64(w, ag->arrive_us);
    kly_bin_varu(w, ag->route.len - ag->route_pos);
    for (uint32_t k = ag->route_pos; k < ag->route.len; ++k) kly_bin_u32(w, ag->route.data[k]);
    kly_bin_u32(w, ag->dest);
    kly_bin_u8(w, ag->replan || ag->plan_version != a->graph_version);
    kly_bin_u64(w, ag->last_update_us);
    kly_bin_u64(w, ag->next_update_us);
    kly_bin_u8(w, (uint8_t)((ag->arrived ? 1 : 0) | (ag->blocked ? 2 : 0)));
    kly_bin_u64(w, ag->updates);
}

void kly_agents_write(KlyAgents *a, KlyBinWriter *w) {
    kly_mutex_lock(&a->sim_lock);
    agents_run_until(a, a->frame_index);
    AgentPtrVec list = { 0 };
    for (uint32_t i = 0; i < a->agents.len; ++i) kly_vec_push(&list, a->agents.data[i]);
    if (list.len > 1) qsort(list.data, list.len, sizeof(Agent *), agents_cmp_guid);
    for (uint32_t i = 0; i < list.len; ++i)
        if (list.data[i]->mode == MODE_ONLINE) agents_capture(a, list.data[i], false);

    kly_bin_u32(w, AGENTS_SAVE_VERSION);
    kly_bin_u64(w, a->sim_time);
    kly_bin_u64(w, kly_route_graph_hash(a->base_routes));
    uint32_t n = 0;
    for (uint32_t i = 0; i < a->routes->edges.len && i < a->base_routes->edges.len; ++i) {
        const KlyRouteEdge *e = &a->routes->edges.data[i], *b = &a->base_routes->edges.data[i];
        n += e->enabled != b->enabled || e->cost_us != b->cost_us;
    }
    kly_bin_varu(w, n);
    for (uint32_t i = 0; i < a->routes->edges.len && i < a->base_routes->edges.len; ++i) {
        const KlyRouteEdge *e = &a->routes->edges.data[i], *b = &a->base_routes->edges.data[i];
        if (e->enabled == b->enabled && e->cost_us == b->cost_us) continue;
        kly_bin_u32(w, i);
        kly_bin_u8(w, e->enabled);
        kly_bin_u64(w, e->cost_us);
    }
    KlyVec(uint64_t) keys = { 0 };
    for (uint32_t i = 0; i < a->facts.count; ++i) kly_vec_push(&keys, a->facts.keys[i]);
    if (keys.len > 1) qsort(keys.data, keys.len, sizeof(uint64_t), agents_cmp_u64);
    kly_bin_varu(w, keys.len);
    for (uint32_t i = 0; i < keys.len; ++i) {
        kly_bin_u64(w, keys.data[i]);
        kly_bin_u64(w, kly_map_get_or(&a->facts, keys.data[i], 0));
    }
    kly_vec_free(&keys);
    kly_bin_varu(w, list.len);
    for (uint32_t i = 0; i < list.len; ++i) write_agent(a, list.data[i], w);
    kly_vec_free(&list);

    /* Messages produced but not yet delivered (materialize requests are
     * dropped: loading re-materializes from residency). */
    kly_mutex_lock(&a->io_lock);
    uint32_t pending = a->delivered.len - a->delivered_head;
    for (uint32_t i = 0; i < a->outbox.len; ++i) pending += a->outbox.data[i].kind != OUT_MATERIALIZE;
    kly_bin_varu(w, pending);
    for (uint32_t i = a->delivered_head; i < a->delivered.len; ++i) {
        const KlyAgentMsg *m = &a->delivered.data[i];
        kly_bin_u32(w, 0);
        kly_bin_u32(w, OUT_USER | (m->kind << 8));
        kly_bin_u64(w, m->guid);
        kly_bin_u64(w, m->a);
        kly_bin_u64(w, m->b);
        kly_bin_u64(w, (uint64_t)llround(m->time_s * 1e6));
    }
    for (uint32_t i = 0; i < a->outbox.len; ++i) {
        const OutMsg *m = &a->outbox.data[i];
        if (m->kind == OUT_MATERIALIZE) continue;
        kly_bin_u32(w, (uint32_t)(m->deliver_at > a->frame_index ? m->deliver_at - a->frame_index : 0));
        kly_bin_u32(w, m->kind);
        kly_bin_u64(w, m->guid);
        kly_bin_u64(w, m->a);
        kly_bin_u64(w, m->b);
        kly_bin_u64(w, m->time_us);
    }
    kly_mutex_unlock(&a->io_lock);
    kly_mutex_unlock(&a->sim_lock);
}

typedef struct Override { uint32_t edge; bool enabled; uint64_t cost; } Override;
typedef struct LoadedMsg { uint32_t frames_left; OutMsg m; } LoadedMsg;

typedef struct Loaded {
    uint64_t time, graph_hash;
    KlyVec(Override) overrides;
    KlyVec(uint64_t) fact_keys, fact_vals;
    AgentPtrVec agents;
    KlyVec(LoadedMsg) msgs;
} Loaded;

static void loaded_free(KlyAgents *a, Loaded *L) {
    kly_vec_free(&L->overrides);
    kly_vec_free(&L->fact_keys);
    kly_vec_free(&L->fact_vals);
    for (uint32_t i = 0; i < L->agents.len; ++i) agents_free_agent(a, L->agents.data[i]);
    kly_vec_free(&L->agents);
    kly_vec_free(&L->msgs);
}

static bool parse(KlyAgents *a, KlyBinReader *r, Loaded *L, KlyStrBuf *warnings) {
    if (kly_bin_read_u32(r) != AGENTS_SAVE_VERSION) {
        kly_sb_append_c(warnings, "agent table version is not supported");
        return false;
    }
    L->time = kly_bin_read_u64(r);
    L->graph_hash = kly_bin_read_u64(r);
    uint64_t n = kly_bin_read_varu(r);
    if (r->failed || n > kly_bin_remaining(r)) return false;
    for (uint64_t i = 0; i < n && !r->failed; ++i) {
        Override o;
        o.edge = kly_bin_read_u32(r);
        o.enabled = kly_bin_read_u8(r) != 0;
        o.cost = kly_bin_read_u64(r);
        kly_vec_push(&L->overrides, o);
    }
    n = kly_bin_read_varu(r);
    if (r->failed || n > kly_bin_remaining(r)) return false;
    for (uint64_t i = 0; i < n && !r->failed; ++i) {
        kly_vec_push(&L->fact_keys, kly_bin_read_u64(r));
        kly_vec_push(&L->fact_vals, kly_bin_read_u64(r));
    }
    n = kly_bin_read_varu(r);
    if (r->failed || n > kly_bin_remaining(r)) return false;
    KlySerialCtx ctx = kly_serial_ctx(a->types);
    ctx.warnings = warnings;
    uint32_t nodes = a->base_routes->nodes.len, edges = a->base_routes->edges.len;
    uint64_t prev_guid = 0;
    for (uint64_t i = 0; i < n && !r->failed; ++i) {
        uint64_t guid = kly_bin_read_u64(r);
        if (!r->failed && i > 0 && guid <= prev_guid) {
            kly_sb_appendf(warnings, "agent %016llx is %s; ", (unsigned long long)guid,
                           guid == prev_guid ? "listed twice" : "out of GUID order");
            return false;
        }
        prev_guid = guid;
        KlyStr tname = kly_bin_read_str(r);
        uint32_t slen = kly_bin_read_u32(r);
        const void *sbytes = kly_bin_read_bytes(r, slen);
        if (r->failed) return false;
        char name[160];
        snprintf(name, sizeof name, "%.*s", KLY_STR_ARG(tname));
        uint32_t type = kly_agent_type_find(a, name);
        Agent *ag = KLY_NEW(Agent);
        ag->guid = guid;
        ag->type = type ? type - 1 : 0;
        if (type) {
            KlyTypeId st = a->atypes.data[ag->type].state;
            const KlyTypeDesc *d = kly_types_get(a->types, st);
            ag->state = kly_calloc(1, d->size ? d->size : 1);
            kly_value_init(a->types, st, ag->state, 1);
            KlyBinReader sr = kly_bin_reader(sbytes, slen);
            if (!kly_serial_read_bin(&ctx, st, ag->state, &sr)) r->failed = true;
        }
        ag->rng.state = kly_bin_read_u64(r);
        ag->rng.inc = kly_bin_read_u64(r);
        ag->node = kly_bin_read_u32(r);
        ag->edge = kly_bin_read_u32(r);
        ag->depart_us = kly_bin_read_u64(r);
        ag->arrive_us = kly_bin_read_u64(r);
        uint64_t rl = kly_bin_read_varu(r);
        if (r->failed || rl > kly_bin_remaining(r)) r->failed = true;
        for (uint64_t k = 0; k < rl && !r->failed; ++k) {
            uint32_t e = kly_bin_read_u32(r);
            if (e >= edges) r->failed = true;
            kly_vec_push(&ag->route, e);
        }
        ag->dest = kly_bin_read_u32(r);
        ag->replan = kly_bin_read_u8(r) != 0;
        ag->last_update_us = kly_bin_read_u64(r);
        ag->next_update_us = kly_bin_read_u64(r);
        uint8_t flags = kly_bin_read_u8(r);
        ag->arrived = flags & 1;
        ag->blocked = (flags & 2) != 0;
        ag->updates = kly_bin_read_u64(r);
        bool bad = ag->node >= nodes || (ag->edge != KLY_ROUTE_NONE && ag->edge >= edges) ||
                   (ag->dest != KLY_ROUTE_NONE && ag->dest >= nodes);
        if (!type) {
            kly_sb_appendf(warnings, "agent type '%s' is not registered; agent %016llx dropped\n", name,
                           (unsigned long long)guid);
            kly_vec_free(&ag->route);
            kly_free(ag);
            continue;
        }
        kly_vec_push(&L->agents, ag);
        if (bad) r->failed = true;
    }
    n = kly_bin_read_varu(r);
    if (r->failed || n > kly_bin_remaining(r)) return false;
    for (uint64_t i = 0; i < n && !r->failed; ++i) {
        LoadedMsg lm = { 0 };
        lm.frames_left = kly_bin_read_u32(r);
        lm.m.kind = kly_bin_read_u32(r);
        lm.m.guid = kly_bin_read_u64(r);
        lm.m.a = kly_bin_read_u64(r);
        lm.m.b = kly_bin_read_u64(r);
        lm.m.time_us = kly_bin_read_u64(r);
        kly_vec_push(&L->msgs, lm);
    }
    return !r->failed && r->p == r->end;
}

/* Replaces the table with L's contents (L is emptied). sim_lock held. */
static void commit(KlyAgents *a, Loaded *L, KlyStrBuf *warnings) {
    agents_run_until(a, a->frame_index);
    for (uint32_t i = 0; i < a->online.count; ++i) {
        KlyEntity e = a->online.values[i];
        if (a->ecs && kly_entity_alive(a->ecs, e)) kly_entity_delete(a->ecs, e);
    }
    kly_map_clear(&a->online);
    agents_clear_table(a);
    agents_free_msgs(a, &a->back);
    a->back = (InMsgVec){ 0 };
    kly_route_graph_destroy(a->routes);
    a->routes = kly_route_graph_clone(a->base_routes);
    a->graph_version = 0;
    if (L->overrides.len && L->graph_hash != kly_route_graph_hash(a->base_routes)) {
        if (warnings) kly_sb_append_c(warnings, "route graph changed since the save; route changes dropped\n");
    } else {
        for (uint32_t i = 0; i < L->overrides.len; ++i) {
            const Override *o = &L->overrides.data[i];
            if (o->edge >= a->routes->edges.len) continue;
            a->routes->edges.data[o->edge].enabled = o->enabled;
            a->routes->edges.data[o->edge].cost_us = o->cost;
        }
    }
    for (uint32_t i = 0; i < L->fact_keys.len; ++i) kly_map_set(&a->facts, L->fact_keys.data[i], L->fact_vals.data[i]);
    a->sim_time = a->main_time = L->time;
    for (uint32_t i = 0; i < L->agents.len; ++i) {
        Agent *ag = L->agents.data[i];
        ag->plan_version = 0;
        ag->mode = MODE_ABSTRACT;
        kly_map_set(&a->agent_index, ag->guid, a->agents.len);
        kly_vec_push(&a->agents, ag);
        agents_schedule(a, ag);
    }
    kly_vec_clear(&L->agents);
    kly_mutex_lock(&a->io_lock);
    kly_vec_clear(&a->outbox);
    a->delivered.len = a->delivered_head = 0;
    for (uint32_t i = 0; i < L->msgs.len; ++i) {
        OutMsg m = L->msgs.data[i].m;
        if (L->msgs.data[i].frames_left == 0 && (m.kind & 0xff) == OUT_USER) {
            kly_vec_push(&a->delivered, ((KlyAgentMsg){ m.kind >> 8, m.guid, m.a, m.b, (double)m.time_us / 1e6, 0 }));
            continue;
        }
        m.frame = a->frame_index;
        m.deliver_at = a->frame_index + L->msgs.data[i].frames_left;
        kly_vec_push(&a->outbox, m);
    }
    kly_mutex_unlock(&a->io_lock);
    /* Agents standing in zones that are Full right now come back as entities. */
    AgentPtrVec list = { 0 };
    for (uint32_t i = 0; i < a->agents.len; ++i) kly_vec_push(&list, a->agents.data[i]);
    if (list.len > 1) qsort(list.data, list.len, sizeof(Agent *), agents_cmp_guid);
    for (uint32_t i = 0; i < list.len; ++i) {
        Agent *ag = list.data[i];
        uint64_t zk = ag->node < a->routes->nodes.len ? a->routes->nodes.data[ag->node].zone_key : 0;
        if (kly_map_has(&a->full_zones, zk)) agents_materialize(a, ag);
    }
    kly_vec_free(&list);
}

bool kly_agents_read(KlyAgents *a, KlyBinReader *r, KlyStrBuf *warnings) {
    Loaded L = { 0 };
    KlyStrBuf local = { 0 };
    KlyStrBuf *wb = warnings ? warnings : &local;
    kly_mutex_lock(&a->sim_lock);
    bool ok = parse(a, r, &L, wb);
    if (ok) commit(a, &L, wb);
    else kly_sb_append_c(wb, "agent table is corrupt");
    kly_mutex_unlock(&a->sim_lock);
    loaded_free(a, &L);
    kly_sb_free(&local);
    return ok;
}

static void chunk_write(void *user, KlyBinWriter *w) { kly_agents_write(user, w); }
static bool chunk_validate(void *user, KlyBinReader *r, KlyStrBuf *warnings) {
    KlyAgents *a = user;
    Loaded L = { 0 };
    KlyStrBuf local = { 0 };
    kly_mutex_lock(&a->sim_lock);
    bool ok = parse(a, r, &L, &local); /* migration notes are reported by read */
    kly_mutex_unlock(&a->sim_lock);
    if (!ok) {
        kly_sb_append(warnings, kly_sb_str(&local));
        kly_sb_append_c(warnings, "agent table is corrupt");
    }
    loaded_free(a, &L);
    kly_sb_free(&local);
    return ok;
}
static bool chunk_read(void *user, KlyBinReader *r, KlyStrBuf *warnings) { return kly_agents_read(user, r, warnings); }
static void chunk_clear(void *user) {
    KlyAgents *a = user;
    Loaded L = { 0 };
    L.time = a->main_time;
    kly_mutex_lock(&a->sim_lock);
    commit(a, &L, NULL);
    kly_mutex_unlock(&a->sim_lock);
    loaded_free(a, &L);
}

bool kly_agents_attach_save(KlyAgents *a, KlySave *save) {
    if (a->save) kly_save_unregister_chunk(a->save, KLY_SAVE_CHUNK_AGENTS);
    a->save = NULL;
    bool ok = kly_save_register_chunk(save, &(KlySaveChunkDesc){ KLY_SAVE_CHUNK_AGENTS, "agents", chunk_write,
                                                                  chunk_read, chunk_clear, a, chunk_validate });
    if (ok) a->save = save;
    return ok;
}
