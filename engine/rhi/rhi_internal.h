/* RHI internals shared by the backend-neutral code and the backends. */
#ifndef KLY_RHI_INTERNAL_H
#define KLY_RHI_INTERNAL_H

#include "kly/mem.h"
#include "kly/rhi.h"

/* ---- Generational handle pool -------------------------------------------
 * Items live in fixed-size pages, so their addresses never move: a handle
 * can be resolved while another thread allocates. Allocation and freeing
 * must be serialised by the caller. */

#define RHI_POOL_PAGE_BITS 10u
#define RHI_POOL_PAGE_SIZE (1u << RHI_POOL_PAGE_BITS)
#define RHI_POOL_MAX_PAGES ((KLY_HANDLE_INDEX_MASK + 1u) / RHI_POOL_PAGE_SIZE)

typedef struct RhiPool {
    uint32_t item_size;
    uint32_t count;     /* slots ever used */
    uint32_t live;
    uint8_t *pages[RHI_POOL_MAX_PAGES];
    uint32_t *gens[RHI_POOL_MAX_PAGES]; /* generation per slot; 0 = free */
    KlyVec(uint32_t) free_slots;
    uint32_t *next_gen[RHI_POOL_MAX_PAGES]; /* generation the slot gets next */
} RhiPool;

void rhi_pool_init(RhiPool *p, uint32_t item_size);
void rhi_pool_free_all(RhiPool *p);
/* Returns the new handle id (never 0) and a zeroed item. */
uint32_t rhi_pool_alloc(RhiPool *p, void **out_item);
/* NULL if the id is null or stale. */
void *rhi_pool_get(const RhiPool *p, uint32_t id);
/* Invalidates the id; the item memory is zeroed and reused later. */
bool rhi_pool_release(RhiPool *p, uint32_t id);
/* Iterates live items: call with *cursor = 0 until it returns NULL. */
void *rhi_pool_next(const RhiPool *p, uint32_t *cursor, uint32_t *out_id);

/* ---- Index allocator for bindless heap slots -------------------------- */

typedef struct RhiSlotAlloc {
    uint32_t capacity;
    uint32_t next;
    KlyVec(uint32_t) free_list;
} RhiSlotAlloc;

void rhi_slots_init(RhiSlotAlloc *s, uint32_t capacity);
void rhi_slots_free_all(RhiSlotAlloc *s);
uint32_t rhi_slots_alloc(RhiSlotAlloc *s); /* KLY_BINDLESS_NONE when full */
void rhi_slots_release(RhiSlotAlloc *s, uint32_t slot);

#endif
