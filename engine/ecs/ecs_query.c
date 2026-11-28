/* Klytotech ECS — cached queries.
 *
 * A query keeps the list of tables that match its terms. New tables are
 * tested once when they are created, so iteration never searches. Tables are
 * visited in table creation order (KlyEcs.table_order; a table recreated
 * after collection is a new one, last) and rows in storage order, both of
 * which depend only on the sequence of operations (collection at fixed ticks
 * included, see ecs_collect_tables). */
#include "ecs_internal.h"

static bool id_matches(KlyId term, KlyId id) {
    if (term == id) return true;
    if (kly_id_is_pair(term) && kly_id_is_pair(id) && kly_pair_target_index(term) == KLY_WILDCARD_INDEX)
        return kly_pair_rel(term) == kly_pair_rel(id);
    return false;
}

/* Finds the first id in t matching term; returns its index or -1. */
static int32_t table_match(const Table *t, KlyId term) {
    if (!kly_id_is_pair(term) || kly_pair_target_index(term) != KLY_WILDCARD_INDEX) return table_id_index(t, term);
    for (uint32_t i = 0; i < t->id_count; ++i)
        if (id_matches(term, t->ids[i])) return (int32_t)i;
    return -1;
}

void ecs_query_match_table(KlyEcs *ecs, KlyQuery *q, uint32_t ti) {
    const Table *t = &ecs->tables.data[ti];
    MatchedTable m = { .table = ti };
    for (uint32_t i = 0; i < q->term_count; ++i) {
        const KlyTerm *term = &q->desc.terms[i];
        int32_t idx = table_match(t, term->id);
        m.cols[i] = -1;
        m.ids[i] = term->id;
        switch (term->oper) {
        case KLY_OPER_AND:
            if (idx < 0) return;
            break;
        case KLY_OPER_NOT:
            if (idx >= 0) return;
            continue;
        case KLY_OPER_OPTIONAL:
            break;
        }
        if (idx >= 0) {
            m.ids[i] = t->ids[idx];
            m.cols[i] = term->access == KLY_ACCESS_NONE ? -1 : t->col_of[idx];
        }
    }
    /* Sorted by sequence (a new table's is the highest, so it goes last;
     * a query made later matches the live tables in table_order). */
    uint32_t pos = q->matched.len;
    while (pos > 0 && ecs->tables.data[q->matched.data[pos - 1].table].seq > t->seq) pos--;
    kly_vec_insert_at(&q->matched, pos, m);
}

void ecs_queries_on_new_table(KlyEcs *ecs, uint32_t table) {
    for (uint32_t i = 0; i < ecs->queries.len; ++i) ecs_query_match_table(ecs, ecs->queries.data[i], table);
}

void ecs_queries_rematch_all(KlyEcs *ecs) {
    for (uint32_t i = 0; i < ecs->queries.len; ++i) {
        KlyQuery *q = ecs->queries.data[i];
        kly_vec_clear(&q->matched);
        for (uint32_t t = 0; t < ecs->table_order.len; ++t) ecs_query_match_table(ecs, q, ecs->table_order.data[t]);
    }
}

void ecs_queries_drop_tables(KlyEcs *ecs, const uint8_t *freed) {
    for (uint32_t i = 0; i < ecs->queries.len; ++i) {
        KlyQuery *q = ecs->queries.data[i];
        uint32_t out = 0;
        for (uint32_t m = 0; m < q->matched.len; ++m)
            if (!freed[q->matched.data[m].table]) q->matched.data[out++] = q->matched.data[m];
        q->matched.len = out;
    }
}

KlyQuery *kly_query_new(KlyEcs *ecs, const KlyQueryDesc *desc) {
    KlyQuery *q = KLY_NEW(KlyQuery);
    q->desc = *desc;
    for (uint32_t i = 0; i < KLY_QUERY_MAX_TERMS && desc->terms[i].id; ++i) {
        const ComponentInfo *ci = ecs_component_c(ecs, desc->terms[i].id);
        if (!ci) kly_panic("query term %u uses an unregistered component", i);
        if (ci->sparse && !kly_id_is_pair(desc->terms[i].id))
            kly_panic("query term %u uses sparse component '%s'; iterate it with kly_sparse_*", i, ci->type->name);
        q->term_count = i + 1;
    }
    q->slot = ecs->queries.len;
    kly_vec_push(&ecs->queries, q);
    for (uint32_t t = 0; t < ecs->table_order.len; ++t) ecs_query_match_table(ecs, q, ecs->table_order.data[t]);
    return q;
}

void kly_query_free(KlyEcs *ecs, KlyQuery *q) {
    if (!q) return;
    /* Order-preserving removal keeps query notification order stable. */
    kly_vec_remove_at(&ecs->queries, q->slot);
    for (uint32_t i = q->slot; i < ecs->queries.len; ++i) ecs->queries.data[i]->slot = i;
    kly_vec_free(&q->matched);
    kly_free(q);
}

const KlyQueryDesc *kly_query_desc(const KlyQuery *q) { return &q->desc; }

KlyIter kly_query_iter(KlyEcs *ecs, const KlyQuery *q) {
    KlyIter it = { 0 };
    it.ecs = ecs;
    it.query = q;
    it.table_end = q->matched.len;
    return it;
}

/* Positions the iterator on (matched[mi], chunk ci). */
static void iter_fill(KlyIter *it, const MatchedTable *m, uint32_t ci) {
    const Table *t = &it->ecs->tables.data[m->table];
    unsigned char *chunk = t->chunks.data[ci];
    it->count = table_chunk_rows(t, ci);
    it->entities = (const KlyEntity *)chunk;
    for (uint32_t i = 0; i < it->query->term_count; ++i) {
        it->ids[i] = m->ids[i];
        it->fields[i] = m->cols[i] >= 0 ? chunk + t->cols[m->cols[i]].offset : NULL;
    }
}

bool kly_query_next(KlyIter *it) {
    const KlyQuery *q = it->query;
    while (it->table_cursor < it->table_end) {
        const MatchedTable *m = &q->matched.data[it->table_cursor];
        const Table *t = &it->ecs->tables.data[m->table];
        uint32_t chunks = t->count ? (t->count + t->chunk_cap - 1) / t->chunk_cap : 0;
        if (it->chunk_cursor < chunks) {
            iter_fill(it, m, it->chunk_cursor++);
            return true;
        }
        it->table_cursor++;
        it->chunk_cursor = 0;
    }
    it->count = 0;
    return false;
}

uint32_t kly_query_count(KlyEcs *ecs, const KlyQuery *q) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < q->matched.len; ++i) n += ecs->tables.data[q->matched.data[i].table].count;
    return n;
}
