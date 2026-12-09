/* Klytotech ECS — entities, archetype tables, components, sparse sets. */
#include "ecs_internal.h"

#include "kly/rng.h"

#include <stdlib.h>

KlyTypeId ChildOf__kly_type;
KlyTypeId InWorld__kly_type;
KlyTypeId InZone__kly_type;
KlyTypeId KlyName__kly_type;
KlyTypeId KlySibling__kly_type;
KlyTypeId KlyGuid__kly_type;
KlyTypeId KlyTransform__kly_type;

static void transform_ctor(void *ptr, uint32_t count, const KlyTypeDesc *type) {
    KLY_UNUSED(type);
    KlyTransform *t = ptr;
    for (uint32_t i = 0; i < count; ++i) t[i] = kly_transform_identity();
}

/* ---- component info ---- */

ComponentInfo *ecs_component(KlyEcs *ecs, KlyId id) {
    KlyId c = kly_id_is_pair(id) ? kly_pair_rel(id) : id;
    if (c >= ecs->components.len || !ecs->components.data[c].registered) return NULL;
    return &ecs->components.data[c];
}

const ComponentInfo *ecs_component_c(const KlyEcs *ecs, KlyId id) {
    return ecs_component((KlyEcs *)ecs, id);
}

const KlyTypeDesc *ecs_id_type(const KlyEcs *ecs, KlyId id) {
    const ComponentInfo *ci = ecs_component_c(ecs, id);
    if (!ci || !ci->type->size) return NULL;
    return ci->type;
}

const KlyTypeDesc *kly_component_type(const KlyEcs *ecs, KlyId id) {
    const ComponentInfo *ci = ecs_component_c(ecs, id);
    return ci ? ci->type : NULL;
}

uint32_t kly_component_flags(const KlyEcs *ecs, KlyId id) {
    const ComponentInfo *ci = ecs_component_c(ecs, id);
    return ci ? ci->flags : 0;
}

KlyId kly_component_lookup(const KlyEcs *ecs, const char *name) {
    KlyTypeId t = kly_types_find(ecs->types, name);
    return t && t < ecs->components.len && ecs->components.data[t].registered ? t : 0;
}

KlyTypeRegistry *kly_ecs_types(KlyEcs *ecs) { return ecs->types; }

/* ---- tables ---- */

static uint64_t hash_ids(const KlyId *ids, uint32_t n) {
    return kly_hash_bytes(ids, sizeof(KlyId) * n, 0x7ab1e);
}

int32_t table_id_index(const Table *t, KlyId id) {
    uint32_t lo = 0, hi = t->id_count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (t->ids[mid] < id) lo = mid + 1;
        else hi = mid;
    }
    return lo < t->id_count && t->ids[lo] == id ? (int32_t)lo : -1;
}

uint32_t table_chunk_rows(const Table *t, uint32_t chunk) {
    uint32_t start = chunk * t->chunk_cap;
    return t->count - start < t->chunk_cap ? t->count - start : t->chunk_cap;
}

/* Computes column offsets and rows-per-chunk for the table's current columns. */
static void table_layout(Table *t) {
    uint32_t row_bytes = sizeof(KlyEntity);
    uint32_t max_align = 8;
    for (uint32_t i = 0; i < t->col_count; ++i) {
        row_bytes += t->cols[i].size;
        if (t->cols[i].type->align > max_align) max_align = t->cols[i].type->align;
    }
    uint32_t cap = KLY_CHUNK_BYTES / (row_bytes + max_align);
    /* Tables without columns (tags and pairs only) hold just entity ids;
     * small chunks keep many one-row tables (a ChildOf chain makes one per
     * link) from costing 8 KiB each. */
    if (!t->col_count) cap = 128;
    if (cap < 1) cap = 1;
    for (;;) {
        uint32_t off = sizeof(KlyEntity) * cap;
        for (uint32_t i = 0; i < t->col_count; ++i) {
            off = KLY_ALIGN_UP(off, KLY_MAX(t->cols[i].type->align, 1u));
            t->cols[i].offset = off;
            off += t->cols[i].size * cap;
        }
        if (off <= KLY_CHUNK_BYTES || cap == 1) {
            t->chunk_cap = cap;
            t->chunk_bytes = KLY_ALIGN_UP(KLY_MAX(off, 64u), 64u);
            return;
        }
        cap--;
    }
}

/* Links table idx into target_uses for each pair with a real target. */
static void table_link_targets(KlyEcs *ecs, uint32_t idx) {
    const Table *t = &ecs->tables.data[idx];
    for (uint32_t i = 0; i < t->id_count; ++i) {
        if (!kly_id_is_pair(t->ids[i])) continue;
        uint32_t target = kly_pair_target_index(t->ids[i]);
        if (target == KLY_WILDCARD_INDEX) continue;
        uint64_t head = 0;
        kly_map_get(&ecs->target_tables, target, &head);
        kly_vec_push(&ecs->target_uses, ((TargetTable){ idx, (uint32_t)head, t->ids[i] }));
        kly_map_set(&ecs->target_tables, target, ecs->target_uses.len);
    }
}

static uint32_t table_create(KlyEcs *ecs, const KlyId *ids, uint32_t n, uint64_t hash) {
    Table t = { 0 };
    t.id_count = n;
    t.empty_since = ecs->tick;
    t.hash = hash;
    t.next_same_hash = UINT32_MAX;
    t.ids = kly_alloc(sizeof(KlyId) * (n ? n : 1));
    t.col_of = kly_alloc(sizeof(int32_t) * (n ? n : 1));
    if (n) memcpy(t.ids, ids, sizeof(KlyId) * n);
    t.cols = kly_alloc(sizeof(Column) * (n ? n : 1));
    /* A freed slot is reused (last freed first): queries match tables in
     * creation order (table_order), not by index, so slot reuse doesn't
     * change iteration order. A table recreated after its archetype's was
     * collected is a new table: it takes the next sequence number and goes
     * last; nothing is kept for archetypes without a table (see
     * ecs_collect_tables for why the order stays deterministic). */
    t.seq = ecs->next_table_seq++;
    uint32_t idx = ecs->free_tables.len ? kly_vec_pop(&ecs->free_tables) : ecs->tables.len;
    for (uint32_t i = 0; i < n; ++i) {
        if (kly_id_is_pair(ids[i])) t.has_pairs = true;
        const KlyTypeDesc *type = ecs_id_type(ecs, ids[i]);
        if (type) {
            t.col_of[i] = (int32_t)t.col_count;
            t.cols[t.col_count++] = (Column){ ids[i], type, type->size, 0 };
        } else {
            t.col_of[i] = -1;
        }
    }
    table_layout(&t);
    if (idx == ecs->tables.len) kly_vec_push(&ecs->tables, t);
    else ecs->tables.data[idx] = t;
    kly_vec_push(&ecs->table_order, idx);
    table_link_targets(ecs, idx);
    uint64_t first;
    if (kly_map_get(&ecs->table_by_hash, hash, &first)) {
        uint32_t cur = (uint32_t)first;
        while (ecs->tables.data[cur].next_same_hash != UINT32_MAX) cur = ecs->tables.data[cur].next_same_hash;
        ecs->tables.data[cur].next_same_hash = idx;
    } else {
        kly_map_set(&ecs->table_by_hash, hash, idx);
    }
    ecs_queries_on_new_table(ecs, idx);
    return idx;
}

static uint32_t table_find_or_create(KlyEcs *ecs, const KlyId *ids, uint32_t n) {
    uint64_t h = hash_ids(ids, n);
    uint64_t first;
    if (kly_map_get(&ecs->table_by_hash, h, &first)) {
        for (uint32_t cur = (uint32_t)first; cur != UINT32_MAX; cur = ecs->tables.data[cur].next_same_hash) {
            Table *t = &ecs->tables.data[cur];
            if (t->id_count == n && (n == 0 || memcmp(t->ids, ids, sizeof(KlyId) * n) == 0)) return cur;
        }
    }
    return table_create(ecs, ids, n, h);
}

static void table_free(Table *t) {
    for (uint32_t i = 0; i < t->chunks.len; ++i) kly_free_aligned(t->chunks.data[i]);
    kly_vec_free(&t->chunks);
    kly_free(t->ids);
    kly_free(t->col_of);
    kly_free(t->cols);
    kly_map_free(&t->add_edges);
    kly_map_free(&t->remove_edges);
    *t = (Table){ .freed = true, .next_same_hash = UINT32_MAX };
}

/* Drops every cached edge that leads to a freed table. */
static void edges_drop(KlyMap *edges, const uint8_t *freed) {
    U32Vec gone = { 0 };
    for (uint32_t i = 0; i < edges->count; ++i)
        if (freed[edges->values[i]]) kly_vec_push(&gone, i);
    if (!gone.len) return;
    KlyVec(uint64_t) keys = { 0 };
    for (uint32_t i = 0; i < gone.len; ++i) kly_vec_push(&keys, edges->keys[gone.data[i]]);
    for (uint32_t i = 0; i < keys.len; ++i) kly_map_remove(edges, keys.data[i]);
    kly_vec_free(&keys);
    kly_vec_free(&gone);
}

static void hash_chain_unlink(KlyEcs *ecs, uint32_t idx) {
    Table *t = &ecs->tables.data[idx];
    uint64_t first;
    if (!kly_map_get(&ecs->table_by_hash, t->hash, &first)) return;
    if ((uint32_t)first == idx) {
        if (t->next_same_hash != UINT32_MAX) kly_map_set(&ecs->table_by_hash, t->hash, t->next_same_hash);
        else kly_map_remove(&ecs->table_by_hash, t->hash);
        return;
    }
    for (uint32_t cur = (uint32_t)first; cur != UINT32_MAX; cur = ecs->tables.data[cur].next_same_hash)
        if (ecs->tables.data[cur].next_same_hash == idx) {
            ecs->tables.data[cur].next_same_hash = t->next_same_hash;
            return;
        }
}

/* Empty tables are freed once they have been empty for a while (a deleted
 * ChildOf chain leaves one per link): their slots go to new tables, and
 * every structure naming them (hash chains, other tables' edges, the target
 * lists, query match lists) forgets them, and nothing is kept for their
 * archetypes: a session's bookkeeping is bounded by its live tables, not by
 * every archetype it ever made.
 *
 * Iteration order stays a function of the sequence of operations alone:
 * - collecting removes only empty tables, which yield no rows, and keeps
 *   the relative order of the rest (table_order and every match list are
 *   compacted in place), so what any query visits right after a collection
 *   is what it visited right before;
 * - a table is made only by an operation (an add, a remove, a new entity),
 *   gets the next sequence number and goes after every live table, so its
 *   place depends only on which tables are live when it is made;
 * - which tables are live is itself a function of the operations: tables
 *   are collected by kly_ecs_progress at fixed ticks (every
 *   KLY_ECS_TABLE_IDLE_TICKS, those empty for as many ticks), never by
 *   time, memory pressure or thread count, or explicitly by
 *   kly_ecs_collect_tables (an operation like any other).
 * So two runs of the same operations iterate alike on any number of
 * workers. A run that collects differently (another idle period, an extra
 * explicit collection) may visit a recreated archetype's rows later than one
 * that doesn't: collection is part of the simulation's inputs. */
uint32_t ecs_collect_tables(KlyEcs *ecs, uint64_t min_idle) {
    if (ecs->defer_depth || ecs->flushing) return 0;
    uint8_t *freed = NULL;
    uint32_t count = 0;
    for (uint32_t k = 0; k < ecs->table_order.len; ++k) {
        uint32_t ti = ecs->table_order.data[k];
        const Table *t = &ecs->tables.data[ti];
        if (ti == 0 || t->count || ecs->tick - t->empty_since < min_idle) continue;
        if (!freed) freed = kly_calloc(ecs->tables.len, 1);
        freed[ti] = 1;
        count++;
    }
    if (!count) return 0;
    for (uint32_t k = 0; k < ecs->table_order.len; ++k) {
        uint32_t ti = ecs->table_order.data[k];
        if (freed[ti]) hash_chain_unlink(ecs, ti);
    }
    for (uint32_t k = 0; k < ecs->table_order.len; ++k) {
        uint32_t ti = ecs->table_order.data[k];
        if (freed[ti]) continue;
        edges_drop(&ecs->tables.data[ti].add_edges, freed);
        edges_drop(&ecs->tables.data[ti].remove_edges, freed);
    }
    /* Freed in reverse creation order, so new tables take the slots of the
     * oldest freed ones first (the free list pops from the end). */
    for (uint32_t k = ecs->table_order.len; k-- > 0;) {
        uint32_t ti = ecs->table_order.data[k];
        if (!freed[ti]) continue;
        table_free(&ecs->tables.data[ti]);
        kly_vec_push(&ecs->free_tables, ti);
    }
    uint32_t out = 0;
    for (uint32_t k = 0; k < ecs->table_order.len; ++k)
        if (!freed[ecs->table_order.data[k]]) ecs->table_order.data[out++] = ecs->table_order.data[k];
    ecs->table_order.len = out;
    /* Target lists: rebuilt in creation order, as if the freed tables had
     * never existed. */
    kly_map_clear(&ecs->target_tables);
    kly_vec_clear(&ecs->target_uses);
    for (uint32_t k = 0; k < ecs->table_order.len; ++k) table_link_targets(ecs, ecs->table_order.data[k]);
    ecs_queries_drop_tables(ecs, freed);
    kly_free(freed);
    return count;
}

uint32_t kly_ecs_table_count(const KlyEcs *ecs) { return ecs->table_order.len; }

uint32_t kly_ecs_collect_tables(KlyEcs *ecs) { return ecs_collect_tables(ecs, 0); }

/* Destination table when adding id to src (handles exclusive relations). */
static uint32_t table_with(KlyEcs *ecs, uint32_t src, KlyId id) {
    uint64_t cached;
    if (kly_map_get(&ecs->tables.data[src].add_edges, id, &cached)) return (uint32_t)cached;
    Table *t = &ecs->tables.data[src];
    KlyId stack_ids[64];
    KlyId *ids = t->id_count + 1 <= 64 ? stack_ids : kly_alloc(sizeof(KlyId) * (t->id_count + 1));
    uint32_t n = 0;
    bool exclusive = false;
    if (kly_id_is_pair(id)) {
        const ComponentInfo *ci = ecs_component(ecs, id);
        exclusive = ci && (ci->flags & KLY_COMPONENT_EXCLUSIVE);
    }
    for (uint32_t i = 0; i < t->id_count; ++i) {
        KlyId x = t->ids[i];
        if (exclusive && kly_id_is_pair(x) && kly_pair_rel(x) == kly_pair_rel(id)) continue;
        ids[n++] = x;
    }
    uint32_t pos = 0;
    while (pos < n && ids[pos] < id) pos++;
    memmove(&ids[pos + 1], &ids[pos], sizeof(KlyId) * (n - pos));
    ids[pos] = id;
    n++;
    uint32_t dst = table_find_or_create(ecs, ids, n);
    if (ids != stack_ids) kly_free(ids);
    kly_map_set(&ecs->tables.data[src].add_edges, id, dst);
    return dst;
}

static uint32_t table_without(KlyEcs *ecs, uint32_t src, KlyId id) {
    uint64_t cached;
    if (kly_map_get(&ecs->tables.data[src].remove_edges, id, &cached)) return (uint32_t)cached;
    Table *t = &ecs->tables.data[src];
    KlyId stack_ids[64];
    KlyId *ids = t->id_count <= 64 ? stack_ids : kly_alloc(sizeof(KlyId) * t->id_count);
    uint32_t n = 0;
    for (uint32_t i = 0; i < t->id_count; ++i)
        if (t->ids[i] != id) ids[n++] = t->ids[i];
    uint32_t dst = table_find_or_create(ecs, ids, n);
    if (ids != stack_ids) kly_free(ids);
    kly_map_set(&ecs->tables.data[src].remove_edges, id, dst);
    return dst;
}

static uint32_t table_append(Table *t, KlyEntity e) {
    if (t->count == t->chunks.len * t->chunk_cap) {
        unsigned char *c = kly_alloc_aligned(t->chunk_bytes, 64);
        kly_vec_push(&t->chunks, c);
    }
    uint32_t row = t->count++;
    *table_entity_ptr(t, row) = e;
    return row;
}

/* Removes a row whose column values were already moved out or destroyed.
 * The last row is moved into the hole. */
static void table_remove_row(KlyEcs *ecs, Table *t, uint32_t row) {
    uint32_t last = t->count - 1;
    if (row != last) {
        KlyEntity moved = *table_entity_ptr(t, last);
        *table_entity_ptr(t, row) = moved;
        for (uint32_t c = 0; c < t->col_count; ++c)
            memcpy(table_cell(t, c, row), table_cell(t, c, last), t->cols[c].size);
        ecs->records.data[kly_entity_index(moved)].row = row;
    }
    t->count--;
    if (!t->count) t->empty_since = ecs->tick;
    if (t->chunks.len > 1 && t->count + t->chunk_cap <= (t->chunks.len - 1) * t->chunk_cap) {
        /* Keep one spare chunk to avoid thrashing at a boundary. */
        kly_free_aligned(kly_vec_pop(&t->chunks));
    }
}

/* ---- records ---- */

Record *ecs_record(const KlyEcs *ecs, KlyEntity e) {
    if (e & KLY_ENTITY_PROVISIONAL) return NULL;
    uint32_t idx = kly_entity_index(e);
    if (idx == 0 || idx >= ecs->records.len) return NULL;
    Record *r = &ecs->records.data[idx];
    return r->alive && r->generation == kly_entity_generation(e) ? r : NULL;
}

bool kly_entity_alive(const KlyEcs *ecs, KlyEntity e) { return ecs_record(ecs, e) != NULL; }

KlyEntity kly_entity_from_index(const KlyEcs *ecs, uint32_t index) {
    if (index == 0 || index >= ecs->records.len || !ecs->records.data[index].alive) return 0;
    return ((uint64_t)ecs->records.data[index].generation << 32) | index;
}

uint32_t kly_entity_count(const KlyEcs *ecs) { return ecs->alive_count; }

bool ecs_id_valid_target(const KlyEcs *ecs, KlyId id) {
    if (!kly_id_is_pair(id)) return true;
    uint32_t ti = kly_pair_target_index(id);
    return ti != KLY_WILDCARD_INDEX && ti < ecs->records.len && ecs->records.data[ti].alive;
}

static void place_in_root(KlyEcs *ecs, uint32_t idx) {
    Record *r = &ecs->records.data[idx];
    r->alive = true;
    r->table = 0;
    r->row = table_append(&ecs->tables.data[0], ((uint64_t)r->generation << 32) | idx);
    ecs->alive_count++;
}

KlyEntity ecs_new_now(KlyEcs *ecs) {
    uint32_t idx = 0;
    while (ecs->free_list.len) {
        uint32_t cand = kly_vec_pop(&ecs->free_list);
        if (!ecs->records.data[cand].alive) {
            idx = cand;
            break;
        }
    }
    if (!idx) {
        idx = ecs->records.len;
        KLY_CHECK(idx < KLY_WILDCARD_INDEX);
        kly_vec_push(&ecs->records, (Record){ .generation = 1, .gen_high = 1 });
    }
    place_in_root(ecs, idx);
    return ((uint64_t)ecs->records.data[idx].generation << 32) | idx;
}

bool kly_entity_new_at(KlyEcs *ecs, KlyEntity e) {
    uint32_t idx = kly_entity_index(e);
    if (idx == 0 || idx >= KLY_WILDCARD_INDEX || (e & KLY_ENTITY_PROVISIONAL)) return false;
    CmdBuf *b = ecs_current_buffer(ecs);
    if (b) {
        /* Growing the record table here would move records under callers
         * (an observer runs inside an operation holding a Record*). */
        if (idx < ecs->records.len && ecs->records.data[idx].alive) return false;
        cmd_push(b, CMD_NEW_AT, e, 0, NULL);
        return true;
    }
    return ecs_new_at_now(ecs, e);
}

bool ecs_new_at_now(KlyEcs *ecs, KlyEntity e) {
    uint32_t idx = kly_entity_index(e);
    if (idx == 0 || idx >= KLY_WILDCARD_INDEX || (e & KLY_ENTITY_PROVISIONAL)) return false;
    while (ecs->records.len <= idx) {
        uint32_t fresh = ecs->records.len;
        kly_vec_push(&ecs->records, (Record){ .generation = 1, .gen_high = 1 });
        if (fresh != idx) kly_vec_push(&ecs->free_list, fresh);
    }
    Record *r = &ecs->records.data[idx];
    if (r->alive) return false;
    r->generation = kly_entity_generation(e) ? kly_entity_generation(e) : 1;
    if (r->generation > r->gen_high) r->gen_high = r->generation;
    place_in_root(ecs, idx);
    return true;
}

/* ---- sparse sets ---- */

static void *sparse_get(const Sparse *s, KlyEntity e) {
    uint64_t slot;
    if (!kly_map_get(&s->index, kly_entity_index(e), &slot)) return NULL;
    return s->type->size ? s->data + slot * s->type->size : (void *)s;
}

static void *sparse_add(Sparse *s, KlyEntity e, bool *added) {
    void *existing = sparse_get(s, e);
    if (existing) {
        *added = false;
        return existing;
    }
    *added = true;
    uint32_t slot = s->entities.len;
    kly_vec_push(&s->entities, e);
    kly_map_set(&s->index, kly_entity_index(e), slot);
    if (!s->type->size) return s;
    if (slot >= s->data_cap) {
        uint32_t nc = s->data_cap ? s->data_cap * 2 : 16;
        s->data = kly_realloc(s->data, (size_t)nc * s->type->size);
        s->data_cap = nc;
    }
    return s->data + (size_t)slot * s->type->size;
}

static void sparse_rekey(Sparse *s, KlyEntity from, KlyEntity to) {
    uint64_t slot;
    if (!kly_map_get(&s->index, kly_entity_index(from), &slot)) return;
    kly_map_remove(&s->index, kly_entity_index(from));
    kly_map_set(&s->index, kly_entity_index(to), slot);
    s->entities.data[slot] = to;
}

/* Caller already destroyed the value. */
static void sparse_remove(Sparse *s, KlyEntity e) {
    uint64_t slot;
    if (!kly_map_get(&s->index, kly_entity_index(e), &slot)) return;
    uint32_t last = s->entities.len - 1;
    kly_map_remove(&s->index, kly_entity_index(e));
    if ((uint32_t)slot != last) {
        KlyEntity moved = s->entities.data[last];
        s->entities.data[slot] = moved;
        if (s->type->size)
            memcpy(s->data + slot * s->type->size, s->data + (size_t)last * s->type->size, s->type->size);
        kly_map_set(&s->index, kly_entity_index(moved), slot);
    }
    s->entities.len--;
}

static void sparse_free(KlyEcs *ecs, Sparse *s) {
    if (s->type->size)
        for (uint32_t i = 0; i < s->entities.len; ++i)
            kly_value_fini_desc(s->type, s->data + (size_t)i * s->type->size, 1);
    kly_map_free(&s->index);
    kly_vec_free(&s->entities);
    kly_free(s->data);
    kly_free(s);
}

uint32_t kly_sparse_count(const KlyEcs *ecs, KlyId id) {
    const ComponentInfo *ci = ecs_component_c(ecs, id);
    return ci && ci->sparse ? ci->sparse->entities.len : 0;
}

KlyEntity kly_sparse_entity(const KlyEcs *ecs, KlyId id, uint32_t i) {
    const ComponentInfo *ci = ecs_component_c(ecs, id);
    return ci && ci->sparse && i < ci->sparse->entities.len ? ci->sparse->entities.data[i] : 0;
}

/* ---- moving entities between tables ---- */

static void init_value(KlyEcs *ecs, const KlyTypeDesc *type, void *p) {
    KLY_UNUSED(ecs);
    if (!type->size) return;
    memset(p, 0, type->size);
    if (type->needs_ctor) kly_value_init(ecs->types, type->id, p, 1);
}

/* By descriptor, not id: during hot-reload migration the id already resolves
 * to the new layout while old values still have the old one. */
static void fini_value(KlyEcs *ecs, const KlyTypeDesc *type, void *p) {
    KLY_UNUSED(ecs);
    if (type->has_heap || type->hooks.dtor) kly_value_fini_desc(type, p, 1);
}

/* Observers run deferred: structural changes they make are queued and
 * applied once the current operation has finished. */
static void notify_remove(KlyEcs *ecs, KlyEntity e, KlyId id, void *data) {
    ComponentInfo *ci = ecs_component(ecs, id);
    if (!ci || !ci->on_remove) return;
    ecs->defer_depth++;
    ci->on_remove(ecs, e, id, data, ci->user);
    ecs->defer_depth--;
}

static void notify_add(KlyEcs *ecs, KlyEntity e, KlyId id, void *data) {
    ComponentInfo *ci = ecs_component(ecs, id);
    if (!ci || !ci->on_add) return;
    ecs->defer_depth++;
    ci->on_add(ecs, e, id, data, ci->user);
    ecs->defer_depth--;
}

/* Moves e from its table to dst. Values for ids in both tables move; ids only
 * in src are destroyed (after on_remove); ids only in dst are constructed
 * (on_add runs afterwards, once the entity is in place). */
static void move_entity(KlyEcs *ecs, KlyEntity e, Record *r, uint32_t dst_idx) {
    if (r->table == dst_idx) return;
    uint32_t src_idx = r->table;
    {
        Table *src = &ecs->tables.data[src_idx];
        Table *dst = &ecs->tables.data[dst_idx];
        for (uint32_t i = 0; i < src->id_count; ++i) {
            if (table_id_index(dst, src->ids[i]) >= 0) continue;
            void *data = src->col_of[i] >= 0 ? table_cell(src, (uint32_t)src->col_of[i], r->row) : NULL;
            notify_remove(ecs, e, src->ids[i], data);
        }
    }
    /* Observers are deferred, so table pointers stay valid. */
    Table *src = &ecs->tables.data[src_idx];
    Table *dst = &ecs->tables.data[dst_idx];
    uint32_t src_row = r->row;
    uint32_t dst_row = table_append(dst, e);
    for (uint32_t c = 0; c < dst->col_count; ++c) {
        int32_t si = table_id_index(src, dst->cols[c].id);
        void *to = table_cell(dst, c, dst_row);
        if (si >= 0 && src->col_of[si] >= 0) memcpy(to, table_cell(src, (uint32_t)src->col_of[si], src_row), dst->cols[c].size);
        else init_value(ecs, dst->cols[c].type, to);
    }
    for (uint32_t c = 0; c < src->col_count; ++c)
        if (table_id_index(dst, src->cols[c].id) < 0) fini_value(ecs, src->cols[c].type, table_cell(src, c, src_row));
    table_remove_row(ecs, src, src_row);
    r->table = dst_idx;
    r->row = dst_row;
    for (uint32_t i = 0; i < dst->id_count; ++i) {
        if (table_id_index(&ecs->tables.data[src_idx], dst->ids[i]) >= 0) continue;
        Table *d = &ecs->tables.data[r->table];
        int32_t ii = table_id_index(d, dst->ids[i]);
        if (ii < 0) continue;
        void *data = d->col_of[ii] >= 0 ? table_cell(d, (uint32_t)d->col_of[ii], r->row) : NULL;
        notify_add(ecs, e, dst->ids[i], data);
    }
}

static void check_id(const KlyEcs *ecs, KlyId id) {
    if (!ecs_component_c(ecs, id)) kly_panic("unregistered component id %llu", (unsigned long long)id);
}

void ecs_add_now(KlyEcs *ecs, KlyEntity e, KlyId id) {
    Record *r = ecs_record(ecs, e);
    if (!r) return;
    check_id(ecs, id);
    ComponentInfo *ci = ecs_component(ecs, id);
    if (ci->sparse && !kly_id_is_pair(id)) {
        bool added;
        void *p = sparse_add(ci->sparse, e, &added);
        if (added) {
            if (ci->type->size) init_value(ecs, ci->type, p);
            notify_add(ecs, e, id, ci->type->size ? p : NULL);
        }
        return;
    }
    if (kly_id_is_pair(id)) {
        if (kly_pair_target_index(id) & KLY_PAIR_PROVISIONAL) {
            kly_log_error("pair targets a provisional entity outside the deferred scope that created it; ignored");
            return;
        }
        if (!ecs_id_valid_target(ecs, id)) {
            kly_log_warn("add of pair with dead or wildcard target ignored");
            return;
        }
        ecs->records.data[kly_pair_target_index(id)].is_target = true;
    }
    if (table_id_index(&ecs->tables.data[r->table], id) >= 0) return;
    move_entity(ecs, e, r, table_with(ecs, r->table, id));
}

void ecs_remove_now(KlyEcs *ecs, KlyEntity e, KlyId id) {
    Record *r = ecs_record(ecs, e);
    if (!r) return;
    ComponentInfo *ci = ecs_component(ecs, id);
    if (!ci) return;
    if (ci->sparse && !kly_id_is_pair(id)) {
        void *p = sparse_get(ci->sparse, e);
        if (!p) return;
        notify_remove(ecs, e, id, ci->type->size ? p : NULL);
        if (ci->type->size) fini_value(ecs, ci->type, p);
        sparse_remove(ci->sparse, e);
        return;
    }
    if (kly_id_is_pair(id) && kly_pair_target_index(id) == KLY_WILDCARD_INDEX) {
        /* Remove every pair with this relation. */
        for (;;) {
            Table *t = &ecs->tables.data[r->table];
            KlyId found = 0;
            for (uint32_t i = 0; i < t->id_count; ++i)
                if (kly_id_is_pair(t->ids[i]) && kly_pair_rel(t->ids[i]) == kly_pair_rel(id)) found = t->ids[i];
            if (!found) return;
            move_entity(ecs, e, r, table_without(ecs, r->table, found));
        }
    }
    if (table_id_index(&ecs->tables.data[r->table], id) < 0) return;
    move_entity(ecs, e, r, table_without(ecs, r->table, id));
}

static void guid_index_set(KlyEcs *ecs, KlyEntity e, uint64_t old, uint64_t guid);

void ecs_set_move_now(KlyEcs *ecs, KlyEntity e, KlyId id, void *staged) {
    const KlyTypeDesc *type = ecs_id_type(ecs, id);
    if (!ecs_record(ecs, e) || !type) {
        if (type) fini_value(ecs, type, staged);
        if (ecs_record(ecs, e)) ecs_add_now(ecs, e, id); /* tag */
        return;
    }
    void *dst = kly_ensure_id(ecs, e, id);
    if (!dst) {
        fini_value(ecs, type, staged);
        return;
    }
    uint64_t old_guid = id == KLY_ID(KlyGuid) ? ((const KlyGuid *)dst)->value : 0;
    fini_value(ecs, type, dst);
    memcpy(dst, staged, type->size);
    if (id == KLY_ID(KlyGuid)) guid_index_set(ecs, e, old_guid, ((const KlyGuid *)dst)->value);
}

/* Collects entities holding a pair whose target index is `target`. */
typedef struct TargetUse {
    KlyEntity holder;
    KlyId pair;
} TargetUse;
typedef KlyVec(TargetUse) TargetUseVec;

static void collect_target_uses(KlyEcs *ecs, uint32_t target, TargetUseVec *out) {
    uint64_t node = 0;
    kly_map_get(&ecs->target_tables, target, &node);
    for (; node; node = ecs->target_uses.data[node - 1].next) {
        const TargetTable *tt = &ecs->target_uses.data[node - 1];
        Table *t = &ecs->tables.data[tt->table];
        for (uint32_t row = 0; row < t->count; ++row) kly_vec_push(out, (TargetUse){ *table_entity_ptr(t, row), tt->pair });
    }
}

static int cmp_target_use(const void *a, const void *b) {
    const TargetUse *x = a, *y = b;
    uint32_t ix = kly_entity_index(x->holder), iy = kly_entity_index(y->holder);
    if (ix != iy) return ix < iy ? -1 : 1;
    return x->pair < y->pair ? -1 : x->pair > y->pair;
}

/* One entity of a cascade: the pairs that name it, and how many of them
 * were handled. */
typedef struct DeleteFrame {
    KlyEntity e;
    TargetUseVec uses;
    uint32_t next;
} DeleteFrame;

static bool delete_begin(KlyEcs *ecs, KlyEntity e, DeleteFrame *f) {
    Record *r = ecs_record(ecs, e);
    /* A cascade that comes back to an entity being deleted (a ChildOf cycle)
     * stops there: the outer frame finishes the job. */
    if (!r || r->deleting) return false;
    r->deleting = true;
    *f = (DeleteFrame){ .e = e };
    if (r->is_target) {
        collect_target_uses(ecs, kly_entity_index(e), &f->uses);
        if (f->uses.len > 1) qsort(f->uses.data, f->uses.len, sizeof(TargetUse), cmp_target_use);
    }
    return true;
}

static void delete_finish(KlyEcs *ecs, KlyEntity e) {
    uint32_t idx = kly_entity_index(e);
    for (uint32_t i = 0; i < ecs->sparse_ids.len; ++i) {
        uint32_t c = ecs->sparse_ids.data[i];
        if (sparse_get(ecs->components.data[c].sparse, e)) ecs_remove_now(ecs, e, c);
    }
    Record *r = &ecs->records.data[idx];
    Table *t = &ecs->tables.data[r->table];
    for (uint32_t i = 0; i < t->id_count; ++i)
        notify_remove(ecs, e, t->ids[i], t->col_of[i] >= 0 ? table_cell(t, (uint32_t)t->col_of[i], r->row) : NULL);
    r = &ecs->records.data[idx];
    t = &ecs->tables.data[r->table];
    for (uint32_t c = 0; c < t->col_count; ++c) fini_value(ecs, t->cols[c].type, table_cell(t, c, r->row));
    table_remove_row(ecs, t, r->row);
    r->alive = false;
    r->is_target = false;
    r->deleting = false;
    r->generation = KLY_MAX(r->generation, r->gen_high) + 1;
    if (r->generation == 0) r->generation = 1;
    r->gen_high = r->generation;
    ecs->alive_count--;
    kly_vec_push(&ecs->free_list, idx);
}

/* Depth-first like a recursive walk (holders before their targets, in
 * holder order), but with an explicit stack: a ChildOf chain can be as long
 * as the entity count. */
void ecs_delete_now(KlyEcs *ecs, KlyEntity e) {
    KlyVec(DeleteFrame) stack = { 0 };
    DeleteFrame f;
    if (!delete_begin(ecs, e, &f)) return;
    kly_vec_push(&stack, f);
    while (stack.len) {
        DeleteFrame *top = &stack.data[stack.len - 1];
        if (top->next == top->uses.len) {
            KlyEntity done = top->e;
            kly_vec_free(&top->uses);
            stack.len--;
            delete_finish(ecs, done);
            continue;
        }
        TargetUse u = top->uses.data[top->next++];
        const ComponentInfo *ci = ecs_component(ecs, u.pair);
        if (ci && (ci->flags & KLY_COMPONENT_CASCADE_DELETE)) {
            if (delete_begin(ecs, u.holder, &f)) kly_vec_push(&stack, f);
        } else {
            ecs_remove_now(ecs, u.holder, u.pair);
        }
    }
    kly_vec_free(&stack);
}

/* ---- relocation ---- */

/* The table src with pair from_id replaced by to_id (same relation). */
static uint32_t table_retarget(KlyEcs *ecs, uint32_t src, KlyId from_id, KlyId to_id) {
    const Table *t = &ecs->tables.data[src];
    KlyId stack_ids[64];
    KlyId *ids = t->id_count <= 64 ? stack_ids : kly_alloc(sizeof(KlyId) * t->id_count);
    uint32_t n = 0;
    for (uint32_t i = 0; i < t->id_count; ++i)
        if (t->ids[i] != from_id) ids[n++] = t->ids[i];
    uint32_t pos = 0;
    while (pos < n && ids[pos] < to_id) pos++;
    memmove(&ids[pos + 1], &ids[pos], sizeof(KlyId) * (n - pos));
    ids[pos] = to_id;
    n++;
    uint32_t dst = table_find_or_create(ecs, ids, n);
    if (ids != stack_ids) kly_free(ids);
    return dst;
}

/* Moves e's row to dst, whose ids are src's with from_id renamed to_id:
 * every value moves over (the pair's data too), and no observer runs (the
 * entity keeps every component; only a pair's target index changed). */
static void move_entity_renamed(KlyEcs *ecs, KlyEntity e, Record *r, uint32_t dst_idx, KlyId from_id, KlyId to_id) {
    Table *src = &ecs->tables.data[r->table];
    Table *dst = &ecs->tables.data[dst_idx];
    uint32_t src_row = r->row;
    uint32_t dst_row = table_append(dst, e);
    for (uint32_t c = 0; c < dst->col_count; ++c) {
        KlyId id = dst->cols[c].id == to_id ? from_id : dst->cols[c].id;
        int32_t si = table_id_index(src, id);
        KLY_CHECK(si >= 0 && src->col_of[si] >= 0);
        memcpy(table_cell(dst, c, dst_row), table_cell(src, (uint32_t)src->col_of[si], src_row), dst->cols[c].size);
    }
    table_remove_row(ecs, src, src_row);
    r->table = dst_idx;
    r->row = dst_row;
}

static bool type_has_entity(const KlyTypeDesc *t, uint32_t depth) {
    if (!t || depth > 32) return false;
    switch (t->kind) {
    case KLY_KIND_PRIMITIVE: return t->id == KLY_TYPE_ENTITY;
    case KLY_KIND_VECTOR: return type_has_entity(t->elem_desc, depth + 1);
    case KLY_KIND_STRUCT:
        for (uint32_t i = 0; i < t->field_count; ++i)
            if (type_has_entity(t->fields[i].type_desc, depth + 1)) return true;
        return false;
    default: return false;
    }
}

/* Rewrites every KlyEntity field of the value at p that holds `from`. */
static void rewrite_entity_refs(const KlyTypeDesc *t, void *p, KlyEntity from, KlyEntity to, uint32_t depth) {
    if (!t || depth > 32) return;
    switch (t->kind) {
    case KLY_KIND_PRIMITIVE:
        if (t->id == KLY_TYPE_ENTITY && *(KlyEntity *)p == from) *(KlyEntity *)p = to;
        return;
    case KLY_KIND_VECTOR: {
        KlyVecRaw *v = p;
        const KlyTypeDesc *el = t->elem_desc;
        if (!el || !type_has_entity(el, depth + 1)) return;
        for (uint32_t i = 0; i < v->len; ++i)
            rewrite_entity_refs(el, (unsigned char *)v->data + (size_t)i * el->size, from, to, depth + 1);
        return;
    }
    case KLY_KIND_STRUCT:
        for (uint32_t i = 0; i < t->field_count; ++i) {
            const KlyFieldDesc *f = &t->fields[i];
            if (!type_has_entity(f->type_desc, depth + 1)) continue;
            uint32_t n = f->count ? f->count : 1;
            for (uint32_t k = 0; k < n; ++k)
                rewrite_entity_refs(f->type_desc, (unsigned char *)p + f->offset + (size_t)k * f->type_desc->size, from,
                                    to, depth + 1);
        }
        return;
    default: return;
    }
}

static void rewrite_all_entity_refs(KlyEcs *ecs, KlyEntity from, KlyEntity to) {
    for (uint32_t k = 0; k < ecs->table_order.len; ++k) {
        Table *t = &ecs->tables.data[ecs->table_order.data[k]];
        if (!t->count) continue;
        for (uint32_t c = 0; c < t->col_count; ++c) {
            if (!type_has_entity(t->cols[c].type, 0)) continue;
            for (uint32_t row = 0; row < t->count; ++row)
                rewrite_entity_refs(t->cols[c].type, table_cell(t, c, row), from, to, 0);
        }
    }
    for (uint32_t i = 0; i < ecs->sparse_ids.len; ++i) {
        Sparse *s = ecs->components.data[ecs->sparse_ids.data[i]].sparse;
        if (!s->type->size || !type_has_entity(s->type, 0)) continue;
        for (uint32_t k = 0; k < s->entities.len; ++k)
            rewrite_entity_refs(s->type, s->data + (size_t)k * s->type->size, from, to, 0);
    }
}

KlyEntity kly_entity_relocate(KlyEcs *ecs, KlyEntity e) {
    if (ecs_current_buffer(ecs) || ecs->flushing) return KLY_ENTITY_NULL;
    Record *r = ecs_record(ecs, e);
    if (!r || r->deleting) return KLY_ENTITY_NULL;
    uint32_t old = kly_entity_index(e);
    /* The pairs that name e, in holder order (like a delete cascade). */
    TargetUseVec uses = { 0 };
    if (r->is_target) {
        collect_target_uses(ecs, old, &uses);
        if (uses.len > 1) qsort(uses.data, uses.len, sizeof(TargetUse), cmp_target_use);
    }
    uint32_t idx = 0;
    while (ecs->free_list.len) {
        uint32_t cand = kly_vec_pop(&ecs->free_list);
        if (!ecs->records.data[cand].alive) {
            idx = cand;
            break;
        }
    }
    if (!idx) {
        idx = ecs->records.len;
        KLY_CHECK(idx < KLY_WILDCARD_INDEX);
        kly_vec_push(&ecs->records, (Record){ .generation = 1, .gen_high = 1 });
    }
    Record *from = &ecs->records.data[old], *to = &ecs->records.data[idx];
    to->alive = true;
    to->table = from->table;
    to->row = from->row;
    to->is_target = uses.len > 0;
    to->deleting = false;
    KlyEntity moved = ((uint64_t)to->generation << 32) | idx;
    *table_entity_ptr(&ecs->tables.data[to->table], to->row) = moved;
    for (uint32_t i = 0; i < ecs->sparse_ids.len; ++i)
        sparse_rekey(ecs->components.data[ecs->sparse_ids.data[i]].sparse, e, moved);
    const KlyGuid *g = kly_get_id(ecs, moved, KLY_ID(KlyGuid));
    uint64_t cur;
    if (g && g->value && kly_map_get(&ecs->guid_index, g->value, &cur) && cur == e)
        kly_map_set(&ecs->guid_index, g->value, moved);
    from = &ecs->records.data[old];
    from->alive = false;
    from->is_target = false;
    from->generation = KLY_MAX(from->generation, from->gen_high) + 1;
    if (from->generation == 0) from->generation = 1;
    from->gen_high = from->generation;
    kly_vec_push(&ecs->free_list, old);
    /* Pairs naming e now name the new index: each holder moves (quietly,
     * values and all) to the archetype with the pair renamed. */
    for (uint32_t i = 0; i < uses.len; ++i) {
        KlyEntity holder = uses.data[i].holder == e ? moved : uses.data[i].holder;
        Record *hr = ecs_record(ecs, holder);
        KlyId pair = uses.data[i].pair, renamed = kly_pair_make(kly_pair_rel(pair), moved);
        if (!hr || table_id_index(&ecs->tables.data[hr->table], pair) < 0) continue;
        uint32_t dst = table_retarget(ecs, hr->table, pair, renamed);
        hr = ecs_record(ecs, holder); /* table_retarget may grow the tables, not records */
        move_entity_renamed(ecs, holder, hr, dst, pair, renamed);
    }
    kly_vec_free(&uses);
    /* Component fields holding the handle (KlyEntity fields) follow it. */
    rewrite_all_entity_refs(ecs, e, moved);
    /* Then everything outside the ECS that keys state by the handle. */
    for (uint32_t i = 0; i < ecs->relocate_hooks.len; ++i) {
        RelocateHook h = ecs->relocate_hooks.data[i];
        h.fn(ecs, e, moved, h.user);
    }
    return moved;
}

void kly_ecs_add_relocate_hook(KlyEcs *ecs, KlyRelocateHook fn, void *user) {
    if (!fn) return;
    for (uint32_t i = 0; i < ecs->relocate_hooks.len; ++i)
        if (ecs->relocate_hooks.data[i].fn == fn && ecs->relocate_hooks.data[i].user == user) return;
    kly_vec_push(&ecs->relocate_hooks, ((RelocateHook){ fn, user }));
}

void kly_ecs_remove_relocate_hook(KlyEcs *ecs, KlyRelocateHook fn, void *user) {
    for (uint32_t i = 0; i < ecs->relocate_hooks.len; ++i)
        if (ecs->relocate_hooks.data[i].fn == fn && ecs->relocate_hooks.data[i].user == user) {
            kly_vec_remove_at(&ecs->relocate_hooks, i);
            return;
        }
}

/* ---- public entity API (defers when needed) ---- */

KlyEntity kly_entity_new(KlyEcs *ecs) {
    CmdBuf *b = ecs_current_buffer(ecs);
    return b ? cmd_new(ecs, b) : ecs_new_now(ecs);
}

void kly_entity_delete(KlyEcs *ecs, KlyEntity e) {
    CmdBuf *b = ecs_current_buffer(ecs);
    if (b) cmd_push(b, CMD_DELETE, e, 0, NULL);
    else {
        ecs_delete_now(ecs, e);
        ecs_flush_pending(ecs);
    }
}

void kly_add_id(KlyEcs *ecs, KlyEntity e, KlyId id) {
    CmdBuf *b = ecs_current_buffer(ecs);
    if (b) cmd_push(b, CMD_ADD, e, id, NULL);
    else {
        ecs_add_now(ecs, e, id);
        ecs_flush_pending(ecs);
    }
}

void kly_remove_id(KlyEcs *ecs, KlyEntity e, KlyId id) {
    CmdBuf *b = ecs_current_buffer(ecs);
    if (b) cmd_push(b, CMD_REMOVE, e, id, NULL);
    else {
        ecs_remove_now(ecs, e, id);
        ecs_flush_pending(ecs);
    }
}

bool kly_has_id(const KlyEcs *ecs, KlyEntity e, KlyId id) {
    Record *r = ecs_record(ecs, e);
    if (!r) return false;
    const ComponentInfo *ci = ecs_component_c(ecs, id);
    if (!ci) return false;
    if (ci->sparse && !kly_id_is_pair(id)) return sparse_get(ci->sparse, e) != NULL;
    const Table *t = &ecs->tables.data[r->table];
    if (kly_id_is_pair(id) && kly_pair_target_index(id) == KLY_WILDCARD_INDEX) {
        for (uint32_t i = 0; i < t->id_count; ++i)
            if (kly_id_is_pair(t->ids[i]) && kly_pair_rel(t->ids[i]) == kly_pair_rel(id)) return true;
        return false;
    }
    return table_id_index(t, id) >= 0;
}

void *kly_get_mut_id(KlyEcs *ecs, KlyEntity e, KlyId id) {
    Record *r = ecs_record(ecs, e);
    if (!r) return NULL;
    const ComponentInfo *ci = ecs_component_c(ecs, id);
    if (!ci || !ci->type->size) return NULL;
    if (ci->sparse && !kly_id_is_pair(id)) return sparse_get(ci->sparse, e);
    const Table *t = &ecs->tables.data[r->table];
    int32_t i = table_id_index(t, id);
    if (i < 0 || t->col_of[i] < 0) return NULL;
    return table_cell(t, (uint32_t)t->col_of[i], r->row);
}

const void *kly_get_id(const KlyEcs *ecs, KlyEntity e, KlyId id) {
    return kly_get_mut_id((KlyEcs *)ecs, e, id);
}

void *kly_ensure_id(KlyEcs *ecs, KlyEntity e, KlyId id) {
    void *p = kly_get_mut_id(ecs, e, id);
    if (p) return p;
    CmdBuf *b = ecs_current_buffer(ecs);
    if (b) {
        if (!ecs_id_type(ecs, id)) {
            cmd_push(b, CMD_ADD, e, id, NULL);
            return NULL;
        }
        void *staged = cmd_stage(ecs, b, id);
        cmd_push(b, CMD_SET, e, id, staged);
        return staged;
    }
    ecs_add_now(ecs, e, id);
    ecs_flush_pending(ecs);
    return kly_get_mut_id(ecs, e, id);
}

void kly_set_id(KlyEcs *ecs, KlyEntity e, KlyId id, const void *value) {
    const KlyTypeDesc *type = ecs_id_type(ecs, id);
    if (!type) {
        kly_add_id(ecs, e, id);
        return;
    }
    CmdBuf *b = ecs_current_buffer(ecs);
    if (b) {
        void *staged = cmd_stage(ecs, b, id);
        kly_value_copy(ecs->types, type->id, staged, value, 1);
        cmd_push(b, CMD_SET, e, id, staged);
        return;
    }
    void *dst = kly_get_mut_id(ecs, e, id);
    if (dst) {
        uint64_t old_guid = id == KLY_ID(KlyGuid) ? ((const KlyGuid *)dst)->value : 0;
        kly_value_copy(ecs->types, type->id, dst, value, 1);
        if (id == KLY_ID(KlyGuid)) guid_index_set(ecs, e, old_guid, ((const KlyGuid *)dst)->value);
        return;
    }
    if (!ecs_record(ecs, e)) return;
    /* Adding moves storage (sparse sets grow, table rows shuffle), and value
     * may point into it (copying another entity's component): copy first. */
    void *staged = kly_alloc_aligned(type->size, KLY_MAX(type->align, 1u));
    init_value(ecs, type, staged);
    kly_value_copy(ecs->types, type->id, staged, value, 1);
    ecs_set_move_now(ecs, e, id, staged);
    kly_free_aligned(staged);
}

KlyEntity kly_target(const KlyEcs *ecs, KlyEntity e, KlyId rel, uint32_t n) {
    Record *r = ecs_record(ecs, e);
    if (!r) return 0;
    const Table *t = &ecs->tables.data[r->table];
    for (uint32_t i = 0; i < t->id_count; ++i) {
        KlyId id = t->ids[i];
        if (kly_id_is_pair(id) && kly_pair_rel(id) == rel) {
            if (n == 0) return kly_entity_from_index(ecs, kly_pair_target_index(id));
            n--;
        }
    }
    return 0;
}

/* ---- GUIDs ---- */

static void guid_on_remove(KlyEcs *ecs, KlyEntity e, KlyId id, void *data, void *user) {
    const KlyGuid *g = data;
    uint64_t cur;
    if (g->value && kly_map_get(&ecs->guid_index, g->value, &cur) && cur == e) kly_map_remove(&ecs->guid_index, g->value);
}

/* A KlyGuid value set through kly_set (deferred too: spawning code gives
 * new entities their GUID that way) keeps the index up to date. */
static void guid_index_set(KlyEcs *ecs, KlyEntity e, uint64_t old, uint64_t guid) {
    uint64_t cur;
    if (old == guid) return;
    if (old && kly_map_get(&ecs->guid_index, old, &cur) && cur == e) kly_map_remove(&ecs->guid_index, old);
    if (guid) kly_map_set(&ecs->guid_index, guid, e);
}

void kly_entity_set_guid(KlyEcs *ecs, KlyEntity e, uint64_t guid) {
    KLY_CHECK(!kly_ecs_is_deferred(ecs));
    if (!ecs_record(ecs, e)) return;
    KlyGuid *g = kly_ensure_id(ecs, e, KLY_ID(KlyGuid));
    if (g->value) kly_map_remove(&ecs->guid_index, g->value);
    g->value = guid;
    if (guid) kly_map_set(&ecs->guid_index, guid, e);
}

uint64_t kly_entity_guid(const KlyEcs *ecs, KlyEntity e) {
    if (e & KLY_ENTITY_PROVISIONAL) {
        /* made in this deferred scope: the GUID it was given here, if any */
        CmdBuf *b = ecs_current_buffer((KlyEcs *)ecs);
        for (uint32_t i = b ? b->cmds.len : 0; i-- > 0;) {
            const Cmd *c = &b->cmds.data[i];
            if (c->e == e && c->kind == CMD_SET && c->id == KLY_ID(KlyGuid) && c->data) return ((const KlyGuid *)c->data)->value;
        }
        return 0;
    }
    const KlyGuid *g = kly_get_id(ecs, e, KLY_ID(KlyGuid));
    return g ? g->value : 0;
}

KlyEntity kly_entity_by_guid(const KlyEcs *ecs, uint64_t guid) {
    uint64_t e;
    if (!guid || !kly_map_get(&ecs->guid_index, guid, &e)) return KLY_ENTITY_NULL;
    return kly_entity_alive(ecs, e) ? e : KLY_ENTITY_NULL;
}

uint64_t kly_guid_next(KlyEcs *ecs) {
    for (;;) {
        uint64_t g = kly_hash_combine(ecs->guid_seed, ++ecs->guid_counter);
        if (g && !kly_map_has(&ecs->guid_index, g)) return g;
    }
}

void kly_guid_set_seed(KlyEcs *ecs, uint64_t seed, uint64_t counter) {
    ecs->guid_seed = seed;
    ecs->guid_counter = counter;
}

void kly_guid_get_seed(const KlyEcs *ecs, uint64_t *seed, uint64_t *counter) {
    if (seed) *seed = ecs->guid_seed;
    if (counter) *counter = ecs->guid_counter;
}

uint64_t kly_guid_random(void) {
    KlyRng r = kly_rng_entropy(); // determinism: editor authoring GUIDs only
    uint64_t g;
    do g = kly_rng_u64(&r);
    while (!g);
    return g;
}

void kly_entity_set_name(KlyEcs *ecs, KlyEntity e, const char *name) {
    KlyName n = { (char *)name };
    kly_set_id(ecs, e, KLY_ID(KlyName), &n);
}

const char *kly_entity_name(const KlyEcs *ecs, KlyEntity e) {
    const KlyName *n = kly_get_id(ecs, e, KLY_ID(KlyName));
    return n ? n->name : NULL;
}

void kly_entity_each_id(const KlyEcs *ecs, KlyEntity e, KlyIdVisitor fn, void *user) {
    Record *r = ecs_record(ecs, e);
    if (!r) return;
    const Table *t = &ecs->tables.data[r->table];
    for (uint32_t i = 0; i < t->id_count; ++i) fn(t->ids[i], user);
    for (uint32_t i = 0; i < ecs->sparse_ids.len; ++i) {
        uint32_t c = ecs->sparse_ids.data[i];
        if (sparse_get(ecs->components.data[c].sparse, e)) fn(c, user);
    }
}

/* ---- registration & hot-reload migration ---- */

/* Rebuilds every table and sparse set holding `id` (or pairs of it) after
 * its type changed, migrating each value by field name. */
static void migrate_component(KlyEcs *ecs, KlyId id, const KlyTypeDesc *new_type) {
    KlyStrBuf log = { 0 };
    ComponentInfo *ci = ecs_component(ecs, id);
    if (ci->sparse) {
        Sparse *s = ci->sparse;
        const KlyTypeDesc *old_type = s->type;
        /* A tag never had storage (data_cap 0): size the new one for every
         * entity holding the component. */
        uint32_t cap = KLY_MAX(KLY_MAX(s->data_cap, s->entities.len), 1u);
        unsigned char *nd = new_type->size ? kly_alloc((size_t)cap * new_type->size) : NULL;
        for (uint32_t i = 0; i < s->entities.len; ++i) {
            void *to = new_type->size ? nd + (size_t)i * new_type->size : NULL;
            if (to) init_value(ecs, new_type, to);
            if (old_type->size) {
                void *from = s->data + (size_t)i * old_type->size;
                if (to) kly_value_migrate(ecs->types, old_type, from, new_type, to, &log);
                fini_value(ecs, old_type, from);
            }
        }
        kly_free(s->data);
        s->data = nd;
        s->data_cap = new_type->size ? cap : 0;
        s->type = new_type;
    }
    for (uint32_t ti = 0; ti < ecs->tables.len; ++ti) {
        Table *t = &ecs->tables.data[ti];
        bool affected = false;
        for (uint32_t i = 0; i < t->id_count; ++i) {
            KlyId x = t->ids[i];
            if (x == id || (kly_id_is_pair(x) && kly_pair_rel(x) == id)) affected = true;
        }
        if (!affected) continue;
        Table old = *t;
        Column *old_cols = kly_alloc(sizeof(Column) * (old.col_count ? old.col_count : 1));
        memcpy(old_cols, old.cols, sizeof(Column) * old.col_count);
        old.cols = old_cols;
        /* Rebuild the column list from current types. */
        t->col_count = 0;
        for (uint32_t i = 0; i < t->id_count; ++i) {
            const KlyTypeDesc *type = ecs_id_type(ecs, t->ids[i]);
            if (type) {
                t->col_of[i] = (int32_t)t->col_count;
                t->cols[t->col_count++] = (Column){ t->ids[i], type, type->size, 0 };
            } else {
                t->col_of[i] = -1;
            }
        }
        table_layout(t);
        t->chunks.data = NULL;
        t->chunks.len = t->chunks.cap = 0;
        uint32_t rows = t->count;
        t->count = 0;
        for (uint32_t row = 0; row < rows; ++row) {
            KlyEntity e = ((KlyEntity *)old.chunks.data[row / old.chunk_cap])[row % old.chunk_cap];
            uint32_t nr = table_append(t, e);
            for (uint32_t c = 0; c < t->col_count; ++c) {
                void *to = table_cell(t, c, nr);
                int32_t oc = -1;
                for (uint32_t k = 0; k < old.col_count; ++k)
                    if (old.cols[k].id == t->cols[c].id) oc = (int32_t)k;
                if (oc < 0) {
                    init_value(ecs, t->cols[c].type, to);
                    continue;
                }
                void *from = table_cell(&old, (uint32_t)oc, row);
                if (old.cols[oc].type == t->cols[c].type) {
                    memcpy(to, from, t->cols[c].size);
                } else {
                    init_value(ecs, t->cols[c].type, to);
                    kly_value_migrate(ecs->types, old.cols[oc].type, from, t->cols[c].type, to, &log);
                    fini_value(ecs, old.cols[oc].type, from);
                }
            }
            /* Columns that became tags: destroy their old values. */
            for (uint32_t k = 0; k < old.col_count; ++k) {
                bool kept = false;
                for (uint32_t c = 0; c < t->col_count; ++c) kept |= t->cols[c].id == old.cols[k].id;
                if (!kept) fini_value(ecs, old.cols[k].type, table_cell(&old, k, row));
            }
            ecs->records.data[kly_entity_index(e)].row = nr;
        }
        for (uint32_t i = 0; i < old.chunks.len; ++i) kly_free_aligned(old.chunks.data[i]);
        kly_vec_free(&old.chunks);
        kly_free(old_cols);
    }
    if (log.len) kly_log_warn("migrating %s:\n%s", new_type->name, kly_sb_cstr(&log));
    kly_sb_free(&log);
    ecs_queries_rematch_all(ecs);
}

/* Moves live data of component id from old_type's layout to new_type's. */
static void retype_component(KlyEcs *ecs, KlyId id, const KlyTypeDesc *old_type, const KlyTypeDesc *new_type) {
    ComponentInfo *ci = ecs_component(ecs, id);
    if (old_type->layout_hash != new_type->layout_hash) {
        migrate_component(ecs, id, new_type);
        return;
    }
    /* Same layout: just point columns at the new snapshot. */
    for (uint32_t ti = 0; ti < ecs->tables.len; ++ti) {
        Table *t = &ecs->tables.data[ti];
        for (uint32_t c = 0; c < t->col_count; ++c) {
            KlyId x = t->cols[c].id;
            if (x == id || (kly_id_is_pair(x) && kly_pair_rel(x) == id)) t->cols[c].type = new_type;
        }
    }
    if (ci->sparse) ci->sparse->type = new_type;
}

KlyId kly_component_register(KlyEcs *ecs, const KlyComponentDesc *desc) {
    KLY_CHECK(desc && desc->type);
    KlyTypeId existing = kly_types_find(ecs->types, desc->type->name);
    bool was_component = existing && existing < ecs->components.len && ecs->components.data[existing].registered;
    const KlyTypeDesc *old_type = was_component ? ecs->components.data[existing].type : NULL;
    KlyTypeId id = kly_types_register(ecs->types, desc->type);
    if (!id) kly_panic("failed to register component type '%s'", desc->type->name);
    while (ecs->components.len <= id) kly_vec_push(&ecs->components, (ComponentInfo){ 0 });
    ComponentInfo *ci = &ecs->components.data[id];
    const KlyTypeDesc *new_type = kly_types_get(ecs->types, id);
    if (was_component && ((ci->flags ^ desc->flags) & KLY_COMPONENT_SPARSE))
        kly_panic("component '%s' changed storage kind across a reload", new_type->name);
    ci->registered = true;
    ci->flags = desc->flags;
    ci->on_add = desc->on_add;
    ci->on_remove = desc->on_remove;
    ci->user = desc->user;
    ci->type = new_type;
    if ((desc->flags & KLY_COMPONENT_SPARSE) && !ci->sparse) {
        ci->sparse = KLY_NEW(Sparse);
        ci->sparse->type = new_type;
        kly_vec_push(&ecs->sparse_ids, id);
    }
    if (was_component) retype_component(ecs, id, old_type, new_type);
    return id;
}

void kly_ecs_refresh_types(KlyEcs *ecs) {
    if (!kly_types_refresh(ecs->types)) return;
    for (uint32_t id = 0; id < ecs->components.len; ++id) {
        ComponentInfo *ci = &ecs->components.data[id];
        if (!ci->registered) continue;
        const KlyTypeDesc *cur = kly_types_get(ecs->types, id);
        if (ci->type == cur) continue;
        const KlyTypeDesc *old = ci->type;
        ci->type = cur;
        retype_component(ecs, id, old, cur);
    }
}

/* ---- sibling order ---- */

typedef struct SibEnt {
    uint64_t order, guid;
    KlyEntity e;
} SibEnt;

static int sib_cmp(const void *a, const void *b) {
    const SibEnt *x = a, *y = b;
    if (x->order != y->order) return x->order < y->order ? -1 : 1;
    if (x->guid != y->guid) return x->guid < y->guid ? -1 : 1;
    return x->e < y->e ? -1 : x->e > y->e;
}

static uint32_t sorted_children(KlyEcs *ecs, KlyEntity parent, SibEnt **out) {
    *out = NULL;
    if (!parent || !kly_entity_alive(ecs, parent)) return 0;
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { kly_pair(KLY_ID(ChildOf), parent), KLY_ACCESS_NONE, KLY_OPER_AND } } });
    KlyVec(SibEnt) kids = { 0 };
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; i++) {
            const KlySibling *s = kly_get_id(ecs, it.entities[i], KLY_ID(KlySibling));
            kly_vec_push(&kids, ((SibEnt){ s ? s->order : UINT64_MAX, kly_entity_guid(ecs, it.entities[i]), it.entities[i] }));
        }
    kly_query_free(ecs, q);
    if (kids.len > 1) qsort(kids.data, kids.len, sizeof(SibEnt), sib_cmp);
    *out = kids.data;
    return kids.len;
}

uint32_t kly_children_of(KlyEcs *ecs, KlyEntity parent, KlyEntity *out, uint32_t cap) {
    SibEnt *kids;
    uint32_t n = sorted_children(ecs, parent, &kids);
    for (uint32_t i = 0; i < n && i < cap; i++) out[i] = kids[i].e;
    kly_free(kids);
    return n;
}

void ecs_sibling_fill(KlyEcs *ecs, const KlyEntity *children, uint32_t count) {
    typedef struct { KlyEntity parent; uint32_t next; } Next;
    KlyVec(Next) nexts = { 0 };
    for (uint32_t i = 0; i < count; i++) {
        KlyEntity e = children[i];
        if (!kly_entity_alive(ecs, e) || kly_has_id(ecs, e, KLY_ID(KlySibling))) continue;
        KlyEntity parent = kly_target(ecs, e, KLY_ID(ChildOf), 0);
        if (!parent) continue;
        Next *at = NULL;
        kly_vec_foreach(Next, x, &nexts) if (x->parent == parent) at = x;
        if (!at) {
            SibEnt *kids;
            uint32_t n = sorted_children(ecs, parent, &kids), next = 0;
            for (uint32_t k = 0; k < n; k++)
                if (kids[k].order != UINT64_MAX && (uint32_t)kids[k].order + 1 > next) next = (uint32_t)kids[k].order + 1;
            kly_free(kids);
            kly_vec_push(&nexts, ((Next){ parent, next }));
            at = &nexts.data[nexts.len - 1];
        }
        kly_set_id(ecs, e, KLY_ID(KlySibling), &(KlySibling){ at->next++ });
    }
    kly_vec_free(&nexts);
}

void kly_sibling_append(KlyEcs *ecs, KlyEntity child) {
    KlyEntity parent = kly_target(ecs, child, KLY_ID(ChildOf), 0);
    SibEnt *kids;
    uint32_t n = sorted_children(ecs, parent, &kids);
    uint32_t next = 0;
    for (uint32_t i = 0; i < n; i++)
        if (kids[i].e != child && kids[i].order != UINT64_MAX && (uint32_t)kids[i].order + 1 > next) next = (uint32_t)kids[i].order + 1;
    kly_free(kids);
    kly_set_id(ecs, child, KLY_ID(KlySibling), &(KlySibling){ next });
}

/* ---- lifecycle ---- */

static const KlyTypeDesc *tag_desc(const char *name) {
    static KlyTypeDesc descs[3];
    static const char *names[3] = { "ChildOf", "InWorld", "InZone" };
    for (int i = 0; i < 3; ++i)
        if (strcmp(names[i], name) == 0) {
            descs[i] = (KlyTypeDesc){ .name = names[i], .kind = KLY_KIND_STRUCT, .size = 0, .align = 1 };
            return &descs[i];
        }
    return NULL;
}

KlyEcs *kly_ecs_create(const KlyEcsDesc *desc) {
    KlyEcs *ecs = KLY_NEW(KlyEcs);
    ecs->types = kly_types_create();
    ecs->jobs = desc ? desc->jobs : NULL;
    ecs->editor = desc ? desc->editor : false;
    kly_vec_push(&ecs->records, (Record){ 0 }); /* index 0 = null entity */
    kly_arena_init(&ecs->main_buf.data, 16 * 1024);
    ecs->main_buf.buffer_id = ecs->next_buffer_id++;
    for (int p = 0; p < KLY_PHASE_COUNT; ++p) ecs->levels_dirty[p] = true;
    table_find_or_create(ecs, NULL, 0); /* root table */
    ChildOf__kly_type = (KlyTypeId)kly_component_register(
        ecs, &(KlyComponentDesc){ tag_desc("ChildOf"), KLY_COMPONENT_EXCLUSIVE | KLY_COMPONENT_CASCADE_DELETE });
    InWorld__kly_type = (KlyTypeId)kly_component_register(ecs, &(KlyComponentDesc){ tag_desc("InWorld"), KLY_COMPONENT_EXCLUSIVE });
    InZone__kly_type = (KlyTypeId)kly_component_register(ecs, &(KlyComponentDesc){ tag_desc("InZone"), KLY_COMPONENT_EXCLUSIVE });
    static const KlyFieldDesc name_fields[] = { { .name = "name", .type = KLY_TYPE_STRING, .offset = 0 } };
    static const KlyTypeDesc name_desc = { .name = "KlyName", .kind = KLY_KIND_STRUCT, .size = sizeof(KlyName),
                                           .align = _Alignof(KlyName), .fields = name_fields, .field_count = 1 };
    KlyName__kly_type = (KlyTypeId)kly_component_register(ecs, &(KlyComponentDesc){ .type = &name_desc });
    static const KlyFieldDesc sib_fields[] = { { .name = "order", .type = KLY_TYPE_U32, .offset = 0, .hidden = true } };
    static const KlyTypeDesc sib_desc = { .name = "KlySibling", .kind = KLY_KIND_STRUCT, .size = sizeof(KlySibling),
                                          .align = _Alignof(KlySibling), .fields = sib_fields, .field_count = 1 };
    KlySibling__kly_type = (KlyTypeId)kly_component_register(ecs, &(KlyComponentDesc){ .type = &sib_desc });
    static const KlyFieldDesc guid_fields[] = { { .name = "value", .type = KLY_TYPE_U64, .offset = 0, .read_only = true } };
    static const KlyTypeDesc guid_desc = { .name = "KlyGuid", .kind = KLY_KIND_STRUCT, .size = sizeof(KlyGuid),
                                           .align = _Alignof(KlyGuid), .fields = guid_fields, .field_count = 1 };
    KlyGuid__kly_type = (KlyTypeId)kly_component_register(
        ecs, &(KlyComponentDesc){ .type = &guid_desc, .on_remove = guid_on_remove });
    static const KlyFieldDesc xf_fields[] = {
        { .name = "pos", .type = KLY_TYPE_VEC3, .offset = offsetof(KlyTransform, pos), .units = "m" },
        { .name = "rot", .type = KLY_TYPE_QUAT, .offset = offsetof(KlyTransform, rot) },
        { .name = "scale", .type = KLY_TYPE_VEC3, .offset = offsetof(KlyTransform, scale) },
    };
    static const KlyTypeDesc xf_desc = { .name = "KlyTransform", .kind = KLY_KIND_STRUCT, .size = sizeof(KlyTransform),
                                         .align = _Alignof(KlyTransform), .fields = xf_fields, .field_count = 3,
                                         .hooks = { .ctor = transform_ctor } };
    KlyTransform__kly_type = (KlyTypeId)kly_component_register(ecs, &(KlyComponentDesc){ .type = &xf_desc });
    /* script timers (kly/script.h): the type every script's `timers` field holds */
    static const KlyFieldDesc timer_fields[] = {
        { .name = "id", .type = KLY_TYPE_U64, .offset = offsetof(KlyScriptTimer, id) },
        { .name = "due", .type = KLY_TYPE_U64, .offset = offsetof(KlyScriptTimer, due) },
        { .name = "period", .type = KLY_TYPE_U64, .offset = offsetof(KlyScriptTimer, period) },
        { .name = "fired_tick", .type = KLY_TYPE_U64, .offset = offsetof(KlyScriptTimer, fired_tick) },
        { .name = "count", .type = KLY_TYPE_U32, .offset = offsetof(KlyScriptTimer, count) },
        { .name = "state", .type = KLY_TYPE_U32, .offset = offsetof(KlyScriptTimer, state) },
        { .name = "name", .type = KLY_TYPE_STRING, .offset = offsetof(KlyScriptTimer, name) },
    };
    static const KlyTypeDesc timer_desc = { .name = "KlyScriptTimer", .kind = KLY_KIND_STRUCT,
                                            .size = sizeof(KlyScriptTimer), .align = _Alignof(KlyScriptTimer),
                                            .fields = timer_fields, .field_count = KLY_ARRAY_COUNT(timer_fields) };
    kly_types_register(ecs->types, &timer_desc);
    ecs->guid_seed = 0x6775696473656564ull;
    return ecs;
}

void kly_ecs_destroy(KlyEcs *ecs) {
    if (!ecs) return;
    /* Release staged values first: that needs component type info. */
    ecs_buf_reset(ecs, &ecs->main_buf);
    ecs_systems_free(ecs);
    /* Destroy component values (no observers: the world is going away). */
    for (uint32_t ti = 0; ti < ecs->tables.len; ++ti) {
        Table *t = &ecs->tables.data[ti];
        for (uint32_t row = 0; row < t->count; ++row)
            for (uint32_t c = 0; c < t->col_count; ++c) fini_value(ecs, t->cols[c].type, table_cell(t, c, row));
        table_free(t);
    }
    kly_vec_free(&ecs->tables);
    kly_vec_free(&ecs->table_order);
    kly_vec_free(&ecs->free_tables);
    for (uint32_t c = 0; c < ecs->components.len; ++c)
        if (ecs->components.data[c].sparse) sparse_free(ecs, ecs->components.data[c].sparse);
    kly_vec_free(&ecs->components);
    kly_vec_free(&ecs->sparse_ids);
    for (uint32_t i = 0; i < ecs->queries.len; ++i) {
        kly_vec_free(&ecs->queries.data[i]->matched);
        kly_free(ecs->queries.data[i]);
    }
    kly_vec_free(&ecs->queries);
    kly_vec_free(&ecs->main_buf.cmds);
    kly_arena_free(&ecs->main_buf.data);
    for (uint32_t i = 0; i < ecs->buf_pool.len; ++i) {
        CmdBuf *b = ecs->buf_pool.data[i];
        kly_vec_free(&b->cmds);
        kly_arena_free(&b->data);
        kly_free(b);
    }
    kly_vec_free(&ecs->buf_pool);
    kly_vec_free_raw(&ecs->run_scratch);
    kly_vec_free_raw(&ecs->chunk_scratch);
    kly_map_free(&ecs->table_by_hash);
    kly_map_free(&ecs->target_tables);
    kly_vec_free(&ecs->target_uses);
    kly_map_free(&ecs->guid_index);
    kly_vec_free(&ecs->relocate_hooks);
    kly_vec_free(&ecs->records);
    kly_vec_free(&ecs->free_list);
    kly_types_destroy(ecs->types);
    kly_free(ecs);
}

/* ---- state hash ---- */

static uint64_t hash_component(const KlyEcs *ecs, const KlyTypeDesc *type, const void *p, uint64_t h) {
    if (type->kind != KLY_KIND_STRUCT) return kly_value_hash(ecs->types, type->id, p, h);
    for (uint32_t i = 0; i < type->field_count; ++i) {
        const KlyFieldDesc *f = &type->fields[i];
        if (f->transient) continue;
        for (uint32_t k = 0; k < f->count; ++k)
            h = kly_value_hash(ecs->types, f->type, (const unsigned char *)p + f->offset + (size_t)k * f->type_desc->size, h);
    }
    return h;
}

uint64_t kly_ecs_state_hash(KlyEcs *ecs) {
    uint64_t h = 0x57a7e;
    for (uint32_t idx = 1; idx < ecs->records.len; ++idx) {
        const Record *r = &ecs->records.data[idx];
        if (!r->alive) continue;
        h = kly_hash_combine(h, ((uint64_t)r->generation << 32) | idx);
        const Table *t = &ecs->tables.data[r->table];
        for (uint32_t i = 0; i < t->id_count; ++i) {
            h = kly_hash_combine(h, t->ids[i]);
            if (t->col_of[i] >= 0) {
                const Column *c = &t->cols[t->col_of[i]];
                h = hash_component(ecs, c->type, table_cell(t, (uint32_t)t->col_of[i], r->row), h);
            }
        }
        KlyEntity e = ((uint64_t)r->generation << 32) | idx;
        for (uint32_t si = 0; si < ecs->sparse_ids.len; ++si) {
            uint32_t c = ecs->sparse_ids.data[si];
            const ComponentInfo *ci = &ecs->components.data[c];
            void *p = sparse_get(ci->sparse, e);
            if (!p) continue;
            h = kly_hash_combine(h, c);
            if (ci->type->size) h = hash_component(ecs, ci->type, p, h);
        }
    }
    return h;
}
