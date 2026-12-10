#include "kly/mem.h"
#include "kly/thread.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#if defined(_MSC_VER)
#include <intrin.h>
#endif
#if defined(_WIN32)
#include <malloc.h>
#endif

/* ---- Heap ------------------------------------------------------------- */

static _Atomic int64_t g_live_allocs;
static _Atomic uint64_t g_total_allocs;

static void *check_oom(void *p, size_t size) {
    if (KLY_UNLIKELY(!p && size)) kly_panic("out of memory (%zu bytes)", size);
    return p;
}

void *kly_alloc(size_t size) {
    void *p = check_oom(malloc(size ? size : 1), size);
    g_live_allocs++;
    g_total_allocs++;
    return p;
}

void *kly_calloc(size_t count, size_t size) {
    void *p = check_oom(calloc(count ? count : 1, size ? size : 1), count * size);
    g_live_allocs++;
    g_total_allocs++;
    return p;
}

void *kly_realloc(void *ptr, size_t size) {
    if (!ptr) return kly_alloc(size);
    g_total_allocs++;
    return check_oom(realloc(ptr, size ? size : 1), size);
}

void kly_free(void *ptr) {
    if (!ptr) return;
    g_live_allocs--;
    free(ptr);
}

void *kly_alloc_aligned(size_t size, size_t align) {
    if (align < sizeof(void *)) align = sizeof(void *);
    size = KLY_ALIGN_UP(size ? size : 1, align);
#if defined(_WIN32)
    void *p = _aligned_malloc(size, align);
#else
    void *p = aligned_alloc(align, size);
#endif
    check_oom(p, size);
    g_live_allocs++;
    g_total_allocs++;
    return p;
}

void kly_free_aligned(void *ptr) {
    if (!ptr) return;
    g_live_allocs--;
#if defined(_WIN32)
    _aligned_free(ptr);
#else
    free(ptr);
#endif
}

char *kly_strndup(const char *s, size_t n) {
    char *d = kly_alloc(n + 1);
    if (n) memcpy(d, s, n);
    d[n] = 0;
    return d;
}

char *kly_strdup(const char *s) { return kly_strndup(s, strlen(s)); }

int64_t kly_mem_live_allocations(void) { return g_live_allocs; }
uint64_t kly_mem_total_allocations(void) { return g_total_allocs; }

/* ---- Arena ------------------------------------------------------------ */

struct KlyArenaBlock {
    KlyArenaBlock *next; /* older block */
    size_t size;
    size_t used;
    _Alignas(16) unsigned char data[];
};

void kly_arena_init(KlyArena *a, size_t block_size) {
    a->head = NULL;
    a->block_size = block_size ? block_size : 64 * 1024;
}

void kly_arena_free(KlyArena *a) {
    KlyArenaBlock *b = a->head;
    while (b) {
        KlyArenaBlock *next = b->next;
        kly_free(b);
        b = next;
    }
    a->head = NULL;
}

static size_t arena_offset(const KlyArenaBlock *b, size_t align) {
    uintptr_t base = (uintptr_t)b->data;
    return (size_t)(KLY_ALIGN_UP(base + b->used, (uintptr_t)align) - base);
}

void *kly_arena_alloc(KlyArena *a, size_t size, size_t align) {
    if (!a->block_size) a->block_size = 64 * 1024;
    if (align == 0) align = 1;
    KLY_ASSERT((align & (align - 1)) == 0);
    KlyArenaBlock *b = a->head;
    size_t off = b ? arena_offset(b, align) : 0;
    if (!b || off + size > b->size) {
        size_t bs = a->block_size;
        if (size + align > bs) bs = size + align;
        b = kly_alloc(sizeof(KlyArenaBlock) + bs);
        b->size = bs;
        b->used = 0;
        b->next = a->head;
        a->head = b;
        off = arena_offset(b, align);
    }
    void *p = b->data + off;
    b->used = off + size;
    memset(p, 0, size);
    return p;
}

char *kly_arena_strdup(KlyArena *a, KlyStr s) {
    char *d = kly_arena_alloc(a, s.len + 1, 1);
    if (s.len) memcpy(d, s.ptr, s.len);
    return d;
}

void kly_arena_reset(KlyArena *a) {
    /* Keep the newest block, release the rest. */
    if (!a->head) return;
    KlyArenaBlock *keep = a->head;
    KlyArenaBlock *b = keep->next;
    while (b) {
        KlyArenaBlock *next = b->next;
        kly_free(b);
        b = next;
    }
    keep->next = NULL;
    keep->used = 0;
}

KlyArenaMark kly_arena_mark(KlyArena *a) {
    return (KlyArenaMark){ a->head, a->head ? a->head->used : 0 };
}

void kly_arena_rewind(KlyArena *a, KlyArenaMark m) {
    while (a->head && a->head != m.block) {
        KlyArenaBlock *next = a->head->next;
        kly_free(a->head);
        a->head = next;
    }
    if (a->head) a->head->used = m.used;
}

/* ---- Vec -------------------------------------------------------------- */

void kly_vec_grow_raw(KlyVecRaw *v, uint32_t min_cap, size_t elem_size) {
    if (min_cap <= v->cap) return;
    uint32_t cap = v->cap ? v->cap * 2 : 8;
    if (cap < min_cap) cap = min_cap;
    v->data = v->data ? kly_realloc(v->data, (size_t)cap * elem_size)
                      : kly_alloc((size_t)cap * elem_size);
    v->cap = cap;
}

void kly_vec_free_raw(KlyVecRaw *v) {
    kly_free(v->data);
    v->data = NULL;
    v->len = v->cap = 0;
}

/* ---- Hash ------------------------------------------------------------- */

static inline uint64_t mum(uint64_t a, uint64_t b) {
#if defined(__SIZEOF_INT128__)
    __uint128_t r = (__uint128_t)a * b;
    return (uint64_t)r ^ (uint64_t)(r >> 64);
#elif defined(_MSC_VER) && defined(_M_X64)
    uint64_t hi;
    uint64_t lo = _umul128(a, b, &hi);
    return lo ^ hi;
#else
    uint64_t ha = a >> 32, la = (uint32_t)a, hb = b >> 32, lb = (uint32_t)b;
    uint64_t rh = ha * hb, rm0 = ha * lb, rm1 = hb * la, rl = la * lb;
    uint64_t t = rl + (rm0 << 32), c = t < rl;
    uint64_t lo = t + (rm1 << 32);
    c += lo < t;
    uint64_t hi = rh + (rm0 >> 32) + (rm1 >> 32) + c;
    return lo ^ hi;
#endif
}

static inline uint64_t rd64(const unsigned char *p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return v; /* little-endian targets only (all supported platforms) */
}
static inline uint64_t rd32(const unsigned char *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

uint64_t kly_hash_bytes(const void *data, size_t len, uint64_t seed) {
    static const uint64_t s0 = 0xa0761d6478bd642full, s1 = 0xe7037ed1a0b428dbull,
                          s2 = 0x8ebc6af09c88c6e3ull;
    const unsigned char *p = data;
    uint64_t h = seed ^ mum(seed ^ s0, s1) ^ (uint64_t)len;
    size_t i = len;
    while (i >= 16) {
        h = mum(rd64(p) ^ s1, rd64(p + 8) ^ h);
        p += 16;
        i -= 16;
    }
    uint64_t a = 0, b = 0;
    if (i >= 8) {
        a = rd64(p);
        b = rd64(p + i - 8);
    } else if (i >= 4) {
        a = rd32(p);
        b = rd32(p + i - 4);
    } else if (i > 0) {
        a = ((uint64_t)p[0] << 16) | ((uint64_t)p[i >> 1] << 8) | p[i - 1];
    }
    h = mum(a ^ s1 ^ h, b ^ s2);
    return mum(h ^ s0, (uint64_t)len ^ s2);
}

/* ---- Map -------------------------------------------------------------- */

#define MAP_TOMB UINT32_MAX

void kly_map_free(KlyMap *m) {
    kly_free(m->keys);
    kly_free(m->values);
    kly_free(m->index);
    memset(m, 0, sizeof *m);
}

void kly_map_clear(KlyMap *m) {
    m->count = 0;
    m->tombstones = 0;
    if (m->index) memset(m->index, 0, sizeof(uint32_t) * m->index_cap);
}

static void map_rehash(KlyMap *m, uint32_t new_cap) {
    kly_free(m->index);
    m->index = kly_calloc(new_cap, sizeof(uint32_t));
    m->index_cap = new_cap;
    m->tombstones = 0;
    uint32_t mask = new_cap - 1;
    for (uint32_t d = 0; d < m->count; ++d) {
        uint32_t s = (uint32_t)kly_hash_u64(m->keys[d]) & mask;
        while (m->index[s]) s = (s + 1) & mask;
        m->index[s] = d + 1;
    }
}

/* Returns slot index of key, or UINT32_MAX if absent. */
static uint32_t map_find_slot(const KlyMap *m, uint64_t key) {
    if (!m->index_cap) return UINT32_MAX;
    uint32_t mask = m->index_cap - 1;
    uint32_t s = (uint32_t)kly_hash_u64(key) & mask;
    for (;;) {
        uint32_t e = m->index[s];
        if (e == 0) return UINT32_MAX;
        if (e != MAP_TOMB && m->keys[e - 1] == key) return s;
        s = (s + 1) & mask;
    }
}

bool kly_map_set(KlyMap *m, uint64_t key, uint64_t value) {
    uint32_t s = map_find_slot(m, key);
    if (s != UINT32_MAX) {
        m->values[m->index[s] - 1] = value;
        return false;
    }
    if ((m->count + m->tombstones + 1) * 4 >= m->index_cap * 3) {
        uint32_t nc = m->index_cap ? m->index_cap : 16;
        while ((m->count + 1) * 2 >= nc) nc *= 2;
        map_rehash(m, nc);
    }
    if (m->count == m->dense_cap) {
        uint32_t nc = m->dense_cap ? m->dense_cap * 2 : 8;
        m->keys = kly_realloc(m->keys, sizeof(uint64_t) * nc);
        m->values = kly_realloc(m->values, sizeof(uint64_t) * nc);
        m->dense_cap = nc;
    }
    uint32_t d = m->count++;
    m->keys[d] = key;
    m->values[d] = value;
    uint32_t mask = m->index_cap - 1;
    s = (uint32_t)kly_hash_u64(key) & mask;
    while (m->index[s] && m->index[s] != MAP_TOMB) s = (s + 1) & mask;
    if (m->index[s] == MAP_TOMB) m->tombstones--;
    m->index[s] = d + 1;
    return true;
}

bool kly_map_get(const KlyMap *m, uint64_t key, uint64_t *out_value) {
    uint32_t s = map_find_slot(m, key);
    if (s == UINT32_MAX) return false;
    if (out_value) *out_value = m->values[m->index[s] - 1];
    return true;
}

uint64_t *kly_map_get_ptr(const KlyMap *m, uint64_t key) {
    uint32_t s = map_find_slot(m, key);
    return s == UINT32_MAX ? NULL : &m->values[m->index[s] - 1];
}

bool kly_map_has(const KlyMap *m, uint64_t key) { return map_find_slot(m, key) != UINT32_MAX; }

bool kly_map_remove(KlyMap *m, uint64_t key) {
    uint32_t s = map_find_slot(m, key);
    if (s == UINT32_MAX) return false;
    uint32_t d = m->index[s] - 1;
    m->index[s] = MAP_TOMB;
    m->tombstones++;
    uint32_t last = --m->count;
    if (d != last) {
        uint32_t ls = map_find_slot(m, m->keys[last]);
        m->keys[d] = m->keys[last];
        m->values[d] = m->values[last];
        m->index[ls] = d + 1;
    }
    return true;
}

/* ---- String builder --------------------------------------------------- */

static void sb_reserve(KlyStrBuf *sb, size_t extra) {
    size_t need = sb->len + extra + 1;
    if (need <= sb->cap) return;
    size_t cap = sb->cap ? sb->cap * 2 : 64;
    while (cap < need) cap *= 2;
    sb->data = sb->data ? kly_realloc(sb->data, cap) : kly_alloc(cap);
    sb->cap = cap;
}

void kly_sb_append(KlyStrBuf *sb, KlyStr s) {
    sb_reserve(sb, s.len);
    if (s.len) memcpy(sb->data + sb->len, s.ptr, s.len);
    sb->len += s.len;
    sb->data[sb->len] = 0;
}

void kly_sb_append_c(KlyStrBuf *sb, const char *s) { kly_sb_append(sb, kly_str(s)); }

void kly_sb_append_char(KlyStrBuf *sb, char c) {
    sb_reserve(sb, 1);
    sb->data[sb->len++] = c;
    sb->data[sb->len] = 0;
}

void kly_sb_appendf(KlyStrBuf *sb, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n > 0) {
        sb_reserve(sb, (size_t)n);
        vsnprintf(sb->data + sb->len, (size_t)n + 1, fmt, ap2);
        sb->len += (size_t)n;
    }
    va_end(ap2);
}

void kly_sb_free(KlyStrBuf *sb) {
    kly_free(sb->data);
    memset(sb, 0, sizeof *sb);
}

/* ---- Interning -------------------------------------------------------- */

static KlyMutex g_intern_lock = KLY_MUTEX_INIT;
static KlyMap g_intern_map;     /* hash -> chain head index */
typedef struct InternEntry {
    const char *str;
    size_t len;
    struct InternEntry *next;
} InternEntry;

/* The interned strings live as long as the process, in blocks of their
 * own taken straight from malloc: they are never freed, so they aren't
 * live allocations of whoever interned a new name (the tests' leak counts
 * would charge a block to the first case that happens to fill one). */
#define INTERN_BLOCK (64u * 1024u)
static unsigned char *g_intern_block;
static size_t g_intern_used, g_intern_size;

static void *intern_alloc(size_t size) {
    size_t off = KLY_ALIGN_UP(g_intern_used, (size_t)16);
    if (!g_intern_block || off + size > g_intern_size) {
        size_t bs = size > INTERN_BLOCK ? size : INTERN_BLOCK;
        g_intern_block = check_oom(malloc(bs), bs);
        g_intern_size = bs;
        off = 0;
    }
    void *p = g_intern_block + off;
    g_intern_used = off + size;
    memset(p, 0, size);
    return p;
}

const char *kly_intern(KlyStr s) {
    uint64_t h = kly_hash_str(s);
    kly_mutex_lock(&g_intern_lock);
    uint64_t head = 0;
    kly_map_get(&g_intern_map, h, &head);
    for (InternEntry *e = (InternEntry *)(uintptr_t)head; e; e = e->next) {
        if (e->len == s.len && memcmp(e->str, s.ptr, s.len) == 0) {
            kly_mutex_unlock(&g_intern_lock);
            return e->str;
        }
    }
    InternEntry *e = intern_alloc(sizeof(InternEntry));
    char *str = intern_alloc(s.len + 1);
    if (s.len) memcpy(str, s.ptr, s.len);
    e->str = str;
    e->len = s.len;
    e->next = (InternEntry *)(uintptr_t)head;
    kly_map_set(&g_intern_map, h, (uint64_t)(uintptr_t)e);
    kly_mutex_unlock(&g_intern_lock);
    return e->str;
}
