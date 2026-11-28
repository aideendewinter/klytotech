/* Klytotech ECS — systems and the phase scheduler.
 *
 * Within a phase, systems run in levels. A system's level is one more than
 * the highest level of any earlier system it conflicts with (one writes what
 * the other reads or writes). Systems in the same level run in parallel on
 * the job system. Structural changes go to per-system command buffers that
 * are flushed at the end of the phase, in system order: ascending
 * KlySystemDesc.order, then registration order. */
#include "ecs_internal.h"

static KlyId access_key(KlyId id) { return kly_id_is_pair(id) ? kly_pair_rel(id) : id; }

static bool set_has(const KlyId *ids, uint32_t n, KlyId id) {
    for (uint32_t i = 0; i < n; ++i)
        if (ids[i] == id) return true;
    return false;
}

static void set_add(KlyEcs *ecs, System *s, KlyId id, bool write) {
    KLY_UNUSED(ecs);
    KlyId k = access_key(id);
    if (write) {
        if (!set_has(s->writes.data, s->writes.len, k)) kly_vec_push(&s->writes, k);
    } else if (!set_has(s->reads.data, s->reads.len, k)) {
        kly_vec_push(&s->reads, k);
    }
}

static bool is_exclusive(const System *s) { return s->reads.len == 0 && s->writes.len == 0; }

static bool conflicts(const System *a, const System *b) {
    if (is_exclusive(a) || is_exclusive(b)) return true;
    for (uint32_t i = 0; i < a->writes.len; ++i) {
        KlyId w = a->writes.data[i];
        if (set_has(b->writes.data, b->writes.len, w) || set_has(b->reads.data, b->reads.len, w)) return true;
    }
    for (uint32_t i = 0; i < b->writes.len; ++i)
        if (set_has(a->reads.data, a->reads.len, b->writes.data[i])) return true;
    return false;
}

KlySystemId kly_system_register(KlyEcs *ecs, const KlySystemDesc *desc) {
    KLY_CHECK(desc && desc->fn && desc->phase < KLY_PHASE_COUNT);
    System s = { 0 };
    s.desc = *desc;
    s.enabled = true;
    if (desc->query.terms[0].id) {
        s.query = kly_query_new(ecs, &desc->query);
        for (uint32_t i = 0; i < s.query->term_count; ++i) {
            const KlyTerm *t = &desc->query.terms[i];
            if (t->oper == KLY_OPER_NOT || t->access == KLY_ACCESS_NONE) continue;
            set_add(ecs, &s, t->id, t->access == KLY_ACCESS_WRITE);
        }
        /* Filter terms still read the table layout: record them as reads so
         * a structural writer never runs alongside. */
        for (uint32_t i = 0; i < s.query->term_count; ++i)
            if (desc->query.terms[i].access == KLY_ACCESS_NONE || desc->query.terms[i].oper == KLY_OPER_NOT)
                set_add(ecs, &s, desc->query.terms[i].id, false);
    }
    for (int i = 0; i < 8; ++i) {
        if (desc->extra_reads[i]) set_add(ecs, &s, desc->extra_reads[i], false);
        if (desc->extra_writes[i]) set_add(ecs, &s, desc->extra_writes[i], true);
    }
    KlySystemId id = ecs->systems.len;
    kly_vec_push(&ecs->systems, s);
    /* After every system of the same or a lower order. */
    U32Vec *list = &ecs->phase_systems[desc->phase];
    uint32_t at = list->len;
    while (at > 0 && ecs->systems.data[list->data[at - 1]].desc.order > desc->order) at--;
    kly_vec_insert_at(list, at, id);
    ecs->levels_dirty[desc->phase] = true;
    return id;
}

void kly_system_set_enabled(KlyEcs *ecs, KlySystemId id, bool enabled) {
    if (id < ecs->systems.len) ecs->systems.data[id].enabled = enabled;
}

static void system_release(KlyEcs *ecs, System *s) {
    if (s->query) kly_query_free(ecs, s->query);
    s->query = NULL;
    kly_vec_free(&s->reads);
    kly_vec_free(&s->writes);
    for (uint32_t i = 0; i < s->bufs.len; ++i) ecs_buf_release(ecs, s->bufs.data[i]);
    kly_vec_free(&s->bufs);
}

void kly_systems_remove_module(KlyEcs *ecs, uint32_t module) {
    for (uint32_t i = 0; i < ecs->systems.len; ++i) {
        System *s = &ecs->systems.data[i];
        if (s->removed || s->desc.module != module) continue;
        system_release(ecs, s);
        s->removed = true;
        U32Vec *list = &ecs->phase_systems[s->desc.phase];
        for (uint32_t k = 0; k < list->len; ++k)
            if (list->data[k] == i) {
                kly_vec_remove_at(list, k);
                break;
            }
        ecs->levels_dirty[s->desc.phase] = true;
    }
}

void ecs_systems_free(KlyEcs *ecs) {
    for (uint32_t i = 0; i < ecs->systems.len; ++i)
        if (!ecs->systems.data[i].removed) system_release(ecs, &ecs->systems.data[i]);
    kly_vec_free(&ecs->systems);
    for (int p = 0; p < KLY_PHASE_COUNT; ++p) {
        kly_vec_free(&ecs->phase_systems[p]);
        kly_vec_free(&ecs->phase_levels[p]);
    }
}

static void compute_levels(KlyEcs *ecs, KlyPhase phase) {
    U32Vec *list = &ecs->phase_systems[phase];
    U32Vec *levels = &ecs->phase_levels[phase];
    kly_vec_resize(levels, list->len);
    for (uint32_t i = 0; i < list->len; ++i) {
        uint32_t lvl = 0;
        const System *si = &ecs->systems.data[list->data[i]];
        for (uint32_t j = 0; j < i; ++j)
            if (levels->data[j] + 1 > lvl && conflicts(si, &ecs->systems.data[list->data[j]])) lvl = levels->data[j] + 1;
        levels->data[i] = lvl;
    }
    ecs->levels_dirty[phase] = false;
}

uint32_t kly_ecs_phase_levels(KlyEcs *ecs, KlyPhase phase, uint32_t *out, uint32_t cap) {
    if (ecs->levels_dirty[phase]) compute_levels(ecs, phase);
    uint32_t n = ecs->phase_levels[phase].len;
    for (uint32_t i = 0; i < n && i < cap; ++i) out[i] = ecs->phase_levels[phase].data[i];
    return n;
}

uint32_t kly_ecs_phase_modules(const KlyEcs *ecs, KlyPhase phase, uint32_t *out, uint32_t cap) {
    const U32Vec *list = &ecs->phase_systems[phase];
    for (uint32_t i = 0; i < list->len && i < cap; ++i) out[i] = ecs->systems.data[list->data[i]].desc.module;
    return list->len;
}

/* ---- running ---- */

typedef struct RunCtx {
    KlyEcs *ecs;
    System *sys;
    float dt;
} RunCtx;

typedef struct ChunkRef {
    uint32_t matched;
    uint32_t chunk;
} ChunkRef;

typedef struct BatchCtx {
    RunCtx *run;
    const ChunkRef *chunks;
} BatchCtx;

static CmdBuf *sys_buf(KlyEcs *ecs, System *s, uint32_t i) {
    while (s->bufs.len <= i) kly_vec_push(&s->bufs, ecs_buf_acquire(ecs));
    return s->bufs.data[i];
}

static void run_chunk(RunCtx *rc, uint32_t matched, uint32_t chunk) {
    KlyIter it = kly_query_iter(rc->ecs, rc->sys->query);
    it.table_cursor = matched;
    it.chunk_cursor = chunk;
    it.table_end = matched + 1;
    it.dt = rc->dt;
    it.ctx = rc->sys->desc.ctx;
    /* kly_query_next fills exactly this chunk. */
    if (kly_query_next(&it) && it.count) rc->sys->desc.fn(&it);
}

static void batch_run(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk_index) {
    BatchCtx *bc = ctx;
    /* Buffers were created before the parallel section; no allocation races. */
    ThreadBuf prev = ecs_set_thread_buffer(bc->run->ecs, bc->run->sys->bufs.data[chunk_index]);
    for (uint32_t i = begin; i < end; ++i) run_chunk(bc->run, bc->chunks[i].matched, bc->chunks[i].chunk);
    ecs_restore_thread_buffer(prev);
}

static void run_system(KlyEcs *ecs, System *s, float dt) {
    RunCtx rc = { ecs, s, dt };
    if (!s->query) {
        ThreadBuf prev = ecs_set_thread_buffer(ecs, s->bufs.data[0]);
        KlyIter it = { .ecs = ecs, .dt = dt, .ctx = s->desc.ctx };
        s->desc.fn(&it);
        ecs_restore_thread_buffer(prev);
        return;
    }
    if (s->desc.multi_threaded && ecs->jobs && s->bufs.len > 1) {
        /* Multi-threaded systems run one at a time on the calling thread
         * (they fan out themselves), so one scratch list serves them all. */
        KlyVec(ChunkRef) chunks;
        memcpy(&chunks, &ecs->chunk_scratch, sizeof chunks);
        kly_vec_clear(&chunks);
        const KlyQuery *q = s->query;
        for (uint32_t m = 0; m < q->matched.len; ++m) {
            const Table *t = &ecs->tables.data[q->matched.data[m].table];
            uint32_t n = t->count ? (t->count + t->chunk_cap - 1) / t->chunk_cap : 0;
            for (uint32_t c = 0; c < n; ++c) kly_vec_push(&chunks, (ChunkRef){ m, c });
        }
        uint32_t batches = s->bufs.len;
        uint32_t grain = chunks.len ? (chunks.len + batches - 1) / batches : 1;
        BatchCtx bc = { &rc, chunks.data };
        kly_job_parallel_for(ecs->jobs, chunks.len, grain, batch_run, &bc);
        memcpy(&ecs->chunk_scratch, &chunks, sizeof chunks);
        return;
    }
    ThreadBuf prev = ecs_set_thread_buffer(ecs, s->bufs.data[0]);
    KlyIter it = kly_query_iter(ecs, s->query);
    it.dt = dt;
    it.ctx = s->desc.ctx;
    while (kly_query_next(&it))
        if (it.count) s->desc.fn(&it);
    ecs_restore_thread_buffer(prev);
}

static void run_system_job(void *arg) {
    RunCtx *rc = arg;
    run_system(rc->ecs, rc->sys, rc->dt);
}

void kly_ecs_run_phase(KlyEcs *ecs, KlyPhase phase, float dt) {
    if (ecs->levels_dirty[phase]) compute_levels(ecs, phase);
    U32Vec *list = &ecs->phase_systems[phase];
    U32Vec *levels = &ecs->phase_levels[phase];
    if (!list->len) return;
    uint32_t max_level = 0;
    for (uint32_t i = 0; i < list->len; ++i) max_level = KLY_MAX(max_level, levels->data[i]);

    /* Prepare buffers up front so the parallel section never touches the pool. */
    uint32_t batch_count = ecs->jobs ? kly_jobs_worker_count(ecs->jobs) + 1 : 1;
    for (uint32_t i = 0; i < list->len; ++i) {
        System *s = &ecs->systems.data[list->data[i]];
        if (!s->enabled) continue;
        uint32_t want = s->desc.multi_threaded && ecs->jobs ? batch_count : 1;
        sys_buf(ecs, s, want - 1);
    }

    kly_vec_grow_raw(&ecs->run_scratch, list->len, sizeof(RunCtx));
    RunCtx *ctxs = ecs->run_scratch.data;
    for (uint32_t lvl = 0; lvl <= max_level; ++lvl) {
        KlyJobCounter counter = { 0 };
        for (uint32_t i = 0; i < list->len; ++i) {
            System *s = &ecs->systems.data[list->data[i]];
            if (levels->data[i] != lvl || !s->enabled) continue;
            ctxs[i] = (RunCtx){ ecs, s, dt };
            /* Multi-threaded systems fan out themselves; run them inline. */
            if (ecs->jobs && !s->desc.main_thread && !s->desc.multi_threaded)
                kly_job_submit(ecs->jobs, run_system_job, &ctxs[i], KLY_JOB_HIGH, &counter);
        }
        for (uint32_t i = 0; i < list->len; ++i) {
            System *s = &ecs->systems.data[list->data[i]];
            if (levels->data[i] != lvl || !s->enabled) continue;
            if (!ecs->jobs || s->desc.main_thread || s->desc.multi_threaded) run_system(ecs, s, dt);
        }
        if (ecs->jobs) kly_job_wait(ecs->jobs, &counter);
    }

    for (uint32_t i = 0; i < list->len; ++i) {
        System *s = &ecs->systems.data[list->data[i]];
        if (s->bufs.len) ecs_flush_buffers(ecs, s->bufs.data, s->bufs.len);
    }
}

void kly_ecs_progress(KlyEcs *ecs, float dt) {
    for (int p = 0; p < KLY_PHASE_EDITOR_UPDATE; ++p) kly_ecs_run_phase(ecs, (KlyPhase)p, dt);
    if (ecs->editor) kly_ecs_run_phase(ecs, KLY_PHASE_EDITOR_UPDATE, dt);
    ecs->tick++;
    /* Between ticks nothing iterates: free tables empty for a while. */
    if (ecs->tick % KLY_ECS_TABLE_IDLE_TICKS == 0) ecs_collect_tables(ecs, KLY_ECS_TABLE_IDLE_TICKS);
}

uint64_t kly_ecs_tick(const KlyEcs *ecs) { return ecs->tick; }
