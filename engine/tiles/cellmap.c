/* KlyCellMap: KlyMap's layout and iteration order (dense arrays in
 * insertion order, removal swaps the last entry into the hole) with full
 * 32-bit cell coordinates as the key, so intent layers cover the whole cell
 * range the tile grid does. */
#include "kly/tilebuild.h"

#define CELL_TOMB UINT32_MAX

static inline uint64_t cell_hash(KlyIVec3 c) {
    uint64_t a = (uint64_t)(uint32_t)c.x | ((uint64_t)(uint32_t)c.y << 32);
    return kly_hash_combine(kly_hash_u64(a), (uint64_t)(uint32_t)c.z);
}
static inline bool cell_eq(KlyIVec3 a, KlyIVec3 b) { return a.x == b.x && a.y == b.y && a.z == b.z; }

void kly_cell_map_free(KlyCellMap *m) {
    kly_free(m->keys);
    kly_free(m->values);
    kly_free(m->index);
    memset(m, 0, sizeof *m);
}

void kly_cell_map_clear(KlyCellMap *m) {
    m->count = 0;
    m->tombstones = 0;
    if (m->index) memset(m->index, 0, sizeof(uint32_t) * m->index_cap);
}

static void rehash(KlyCellMap *m, uint32_t new_cap) {
    kly_free(m->index);
    m->index = kly_calloc(new_cap, sizeof(uint32_t));
    m->index_cap = new_cap;
    m->tombstones = 0;
    uint32_t mask = new_cap - 1;
    for (uint32_t d = 0; d < m->count; ++d) {
        uint32_t s = (uint32_t)cell_hash(m->keys[d]) & mask;
        while (m->index[s]) s = (s + 1) & mask;
        m->index[s] = d + 1;
    }
}

static uint32_t find_slot(const KlyCellMap *m, KlyIVec3 key) {
    if (!m->index_cap) return UINT32_MAX;
    uint32_t mask = m->index_cap - 1;
    uint32_t s = (uint32_t)cell_hash(key) & mask;
    for (;;) {
        uint32_t e = m->index[s];
        if (e == 0) return UINT32_MAX;
        if (e != CELL_TOMB && cell_eq(m->keys[e - 1], key)) return s;
        s = (s + 1) & mask;
    }
}

bool kly_cell_map_set(KlyCellMap *m, KlyIVec3 key, uint64_t value) {
    uint32_t s = find_slot(m, key);
    if (s != UINT32_MAX) {
        m->values[m->index[s] - 1] = value;
        return false;
    }
    if ((m->count + m->tombstones + 1) * 4 >= m->index_cap * 3) {
        uint32_t nc = m->index_cap ? m->index_cap : 16;
        while ((m->count + 1) * 2 >= nc) nc *= 2;
        rehash(m, nc);
    }
    if (m->count == m->dense_cap) {
        uint32_t nc = m->dense_cap ? m->dense_cap * 2 : 8;
        m->keys = kly_realloc(m->keys, sizeof(KlyIVec3) * nc);
        m->values = kly_realloc(m->values, sizeof(uint64_t) * nc);
        m->dense_cap = nc;
    }
    uint32_t d = m->count++;
    m->keys[d] = key;
    m->values[d] = value;
    uint32_t mask = m->index_cap - 1;
    s = (uint32_t)cell_hash(key) & mask;
    while (m->index[s] && m->index[s] != CELL_TOMB) s = (s + 1) & mask;
    if (m->index[s] == CELL_TOMB) m->tombstones--;
    m->index[s] = d + 1;
    return true;
}

bool kly_cell_map_get(const KlyCellMap *m, KlyIVec3 key, uint64_t *out_value) {
    uint32_t s = find_slot(m, key);
    if (s == UINT32_MAX) return false;
    if (out_value) *out_value = m->values[m->index[s] - 1];
    return true;
}

uint64_t *kly_cell_map_get_ptr(const KlyCellMap *m, KlyIVec3 key) {
    uint32_t s = find_slot(m, key);
    return s == UINT32_MAX ? NULL : &m->values[m->index[s] - 1];
}

bool kly_cell_map_has(const KlyCellMap *m, KlyIVec3 key) { return find_slot(m, key) != UINT32_MAX; }

bool kly_cell_map_remove(KlyCellMap *m, KlyIVec3 key) {
    uint32_t s = find_slot(m, key);
    if (s == UINT32_MAX) return false;
    uint32_t d = m->index[s] - 1;
    m->index[s] = CELL_TOMB;
    m->tombstones++;
    uint32_t last = --m->count;
    if (d != last) {
        uint32_t ls = find_slot(m, m->keys[last]);
        m->keys[d] = m->keys[last];
        m->values[d] = m->values[last];
        m->index[ls] = d + 1;
    }
    return true;
}
