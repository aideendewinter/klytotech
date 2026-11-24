/* Klytotech — allocation, arenas, dynamic arrays, hashing and maps.
 *
 * Containers here are deterministic: iteration order depends only on the
 * sequence of operations performed, never on memory addresses. */
#ifndef KLY_MEM_H
#define KLY_MEM_H

#include "base.h"

KLY_EXTERN_C_BEGIN

/* ---- Heap ------------------------------------------------------------- */

void *kly_alloc(size_t size);                 /* panics on OOM */
void *kly_calloc(size_t count, size_t size);  /* zeroed, panics on OOM */
void *kly_realloc(void *ptr, size_t size);
void kly_free(void *ptr);
void *kly_alloc_aligned(size_t size, size_t align);
void kly_free_aligned(void *ptr);
char *kly_strdup(const char *s);
char *kly_strndup(const char *s, size_t n);
/* Number of live allocations made through kly_alloc*; used by leak tests. */
int64_t kly_mem_live_allocations(void);
/* Allocations (and growing reallocations) made since startup, on every
 * thread; tests use it to check that steady-state loops don't allocate. */
uint64_t kly_mem_total_allocations(void);

#define KLY_NEW(T) ((T *)kly_calloc(1, sizeof(T)))
#define KLY_NEW_ARRAY(T, n) ((T *)kly_calloc((n), sizeof(T)))

/* ---- Arena (linear allocator) ------------------------------------------ */

typedef struct KlyArenaBlock KlyArenaBlock;
typedef struct KlyArena {
    KlyArenaBlock *head;
    size_t block_size;
} KlyArena;

typedef struct KlyArenaMark {
    KlyArenaBlock *block;
    size_t used;
} KlyArenaMark;

void kly_arena_init(KlyArena *a, size_t block_size);
void kly_arena_free(KlyArena *a);
void *kly_arena_alloc(KlyArena *a, size_t size, size_t align); /* zeroed */
char *kly_arena_strdup(KlyArena *a, KlyStr s);
void kly_arena_reset(KlyArena *a);
KlyArenaMark kly_arena_mark(KlyArena *a);
void kly_arena_rewind(KlyArena *a, KlyArenaMark m);

#define KLY_ARENA_NEW(a, T) ((T *)kly_arena_alloc((a), sizeof(T), _Alignof(T)))
#define KLY_ARENA_ARRAY(a, T, n) ((T *)kly_arena_alloc((a), sizeof(T) * (n), _Alignof(T)))

/* ---- Dynamic array ----------------------------------------------------
 * Every KlyVec shares the same layout, so reflection can treat any vector
 * generically through KlyVecRaw. */

typedef struct KlyVecRaw {
    void *data;
    uint32_t len;
    uint32_t cap;
} KlyVecRaw;

#define KlyVec(T) struct { T *data; uint32_t len; uint32_t cap; }

void kly_vec_grow_raw(KlyVecRaw *v, uint32_t min_cap, size_t elem_size);
void kly_vec_free_raw(KlyVecRaw *v);

#define kly_vec_raw(v) ((KlyVecRaw *)(void *)(v))
#define kly_vec_reserve(v, n)                                                       \
    do {                                                                            \
        if ((uint32_t)(n) > (v)->cap)                                               \
            kly_vec_grow_raw(kly_vec_raw(v), (uint32_t)(n), sizeof(*(v)->data));    \
    } while (0)
#define kly_vec_push(v, ...)                                                        \
    do {                                                                            \
        if ((v)->len == (v)->cap)                                                   \
            kly_vec_grow_raw(kly_vec_raw(v), (v)->len + 1, sizeof(*(v)->data));     \
        (v)->data[(v)->len++] = (__VA_ARGS__);                                      \
    } while (0)
/* Appends a zeroed slot and evaluates to its address. */
#define kly_vec_push_zero(v)                                                        \
    ((v)->len == (v)->cap                                                           \
         ? kly_vec_grow_raw(kly_vec_raw(v), (v)->len + 1, sizeof(*(v)->data))       \
         : (void)0,                                                                 \
     memset(&(v)->data[(v)->len], 0, sizeof(*(v)->data)), &(v)->data[(v)->len++])
#define kly_vec_resize(v, n)                                                        \
    do {                                                                            \
        uint32_t kly_n_ = (uint32_t)(n);                                            \
        kly_vec_reserve(v, kly_n_);                                                 \
        if (kly_n_ > (v)->len)                                                      \
            memset(&(v)->data[(v)->len], 0, sizeof(*(v)->data) * (kly_n_ - (v)->len)); \
        (v)->len = kly_n_;                                                          \
    } while (0)
#define kly_vec_pop(v) ((v)->data[--(v)->len])
#define kly_vec_last(v) ((v)->data[(v)->len - 1])
#define kly_vec_clear(v) ((v)->len = 0)
#define kly_vec_free(v) kly_vec_free_raw(kly_vec_raw(v))
/* Order-preserving removal. */
#define kly_vec_remove_at(v, i)                                                     \
    do {                                                                            \
        uint32_t kly_i_ = (uint32_t)(i);                                            \
        memmove(&(v)->data[kly_i_], &(v)->data[kly_i_ + 1],                         \
                sizeof(*(v)->data) * ((v)->len - kly_i_ - 1));                      \
        (v)->len--;                                                                 \
    } while (0)
#define kly_vec_swap_remove(v, i) ((v)->data[(i)] = (v)->data[--(v)->len])
#define kly_vec_insert_at(v, i, ...)                                                \
    do {                                                                            \
        uint32_t kly_i_ = (uint32_t)(i);                                            \
        if ((v)->len == (v)->cap)                                                   \
            kly_vec_grow_raw(kly_vec_raw(v), (v)->len + 1, sizeof(*(v)->data));     \
        memmove(&(v)->data[kly_i_ + 1], &(v)->data[kly_i_],                         \
                sizeof(*(v)->data) * ((v)->len - kly_i_));                          \
        (v)->data[kly_i_] = (__VA_ARGS__);                                          \
        (v)->len++;                                                                 \
    } while (0)
#define kly_vec_foreach(T, it, v) for (T *it = (v)->data; it && it < (v)->data + (v)->len; ++it)

/* ---- Hashing ------------------------------------------------------------ */

uint64_t kly_hash_bytes(const void *data, size_t len, uint64_t seed);
static inline uint64_t kly_hash_str(KlyStr s) { return kly_hash_bytes(s.ptr, s.len, 0); }
static inline uint64_t kly_hash_cstr(const char *s) { return kly_hash_bytes(s, strlen(s), 0); }
/* Strong 64-bit mixer (splitmix64 finaliser). */
static inline uint64_t kly_hash_u64(uint64_t x) {
    x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ull;
    x ^= x >> 27; x *= 0x94d049bb133111ebull;
    x ^= x >> 31;
    return x;
}
static inline uint64_t kly_hash_combine(uint64_t a, uint64_t b) {
    return kly_hash_u64(a ^ (b + 0x9e3779b97f4a7c15ull + (a << 6) + (a >> 2)));
}

/* ---- Map: u64 key -> u64 value ------------------------------------------
 * Open addressing index over dense key/value arrays. Iteration walks the
 * dense arrays, so order is insertion order (removal swaps the last entry
 * into the hole, which is still a pure function of the operation sequence). */

typedef struct KlyMap {
    uint64_t *keys;
    uint64_t *values;
    uint32_t *index;     /* slot -> dense index + 1, 0 = empty, UINT32_MAX = tombstone */
    uint32_t count;
    uint32_t dense_cap;
    uint32_t index_cap;  /* power of two */
    uint32_t tombstones;
} KlyMap;

void kly_map_free(KlyMap *m);
void kly_map_clear(KlyMap *m);
/* Returns true if the key was newly inserted. */
bool kly_map_set(KlyMap *m, uint64_t key, uint64_t value);
bool kly_map_get(const KlyMap *m, uint64_t key, uint64_t *out_value);
uint64_t *kly_map_get_ptr(const KlyMap *m, uint64_t key);
bool kly_map_has(const KlyMap *m, uint64_t key);
bool kly_map_remove(KlyMap *m, uint64_t key);
/* Lookup with a default. */
static inline uint64_t kly_map_get_or(const KlyMap *m, uint64_t key, uint64_t dflt) {
    uint64_t v;
    return kly_map_get(m, key, &v) ? v : dflt;
}

/* ---- String builder ------------------------------------------------------ */

typedef struct KlyStrBuf {
    char *data;  /* always NUL-terminated once anything is written */
    size_t len;
    size_t cap;
} KlyStrBuf;

void kly_sb_append(KlyStrBuf *sb, KlyStr s);
void kly_sb_append_c(KlyStrBuf *sb, const char *s);
void kly_sb_append_char(KlyStrBuf *sb, char c);
void kly_sb_appendf(KlyStrBuf *sb, const char *fmt, ...) KLY_PRINTF(2, 3);
void kly_sb_free(KlyStrBuf *sb);
static inline void kly_sb_clear(KlyStrBuf *sb) { sb->len = 0; if (sb->data) sb->data[0] = 0; }
static inline KlyStr kly_sb_str(const KlyStrBuf *sb) { return (KlyStr){ sb->data ? sb->data : "", sb->len }; }
static inline const char *kly_sb_cstr(const KlyStrBuf *sb) { return sb->data ? sb->data : ""; }

/* ---- String interning ---------------------------------------------------
 * Interned strings live for the process lifetime; equal strings share a
 * pointer, so interned names can be compared by address. Thread-safe. */
const char *kly_intern(KlyStr s);
static inline const char *kly_intern_c(const char *s) { return kly_intern(kly_str(s)); }

KLY_EXTERN_C_END

#endif
