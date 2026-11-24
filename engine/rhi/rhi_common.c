/* Backend-neutral RHI pieces: formats, access layouts, handle pools. */
#include "rhi_internal.h"

#include "kly/mem.h"

/* ---- Formats ------------------------------------------------------------ */

static const KlyFormatInfo g_formats[KLY_FORMAT_COUNT] = {
    [KLY_FORMAT_UNDEFINED] = { 0, 1, 1, false, false, false, false },
    [KLY_FORMAT_R8_UNORM] = { 1, 1, 1, false, false, false, false },
    [KLY_FORMAT_RG8_UNORM] = { 2, 1, 1, false, false, false, false },
    [KLY_FORMAT_RGBA8_UNORM] = { 4, 1, 1, false, false, false, false },
    [KLY_FORMAT_RGBA8_SRGB] = { 4, 1, 1, false, false, true, false },
    [KLY_FORMAT_BGRA8_UNORM] = { 4, 1, 1, false, false, false, false },
    [KLY_FORMAT_BGRA8_SRGB] = { 4, 1, 1, false, false, true, false },
    [KLY_FORMAT_RGB10A2_UNORM] = { 4, 1, 1, false, false, false, false },
    [KLY_FORMAT_R11G11B10_FLOAT] = { 4, 1, 1, false, false, false, false },
    [KLY_FORMAT_R16_FLOAT] = { 2, 1, 1, false, false, false, false },
    [KLY_FORMAT_RG16_FLOAT] = { 4, 1, 1, false, false, false, false },
    [KLY_FORMAT_RGBA16_FLOAT] = { 8, 1, 1, false, false, false, false },
    [KLY_FORMAT_R32_FLOAT] = { 4, 1, 1, false, false, false, false },
    [KLY_FORMAT_RG32_FLOAT] = { 8, 1, 1, false, false, false, false },
    [KLY_FORMAT_RGB32_FLOAT] = { 12, 1, 1, false, false, false, false },
    [KLY_FORMAT_RGBA32_FLOAT] = { 16, 1, 1, false, false, false, false },
    [KLY_FORMAT_R32_UINT] = { 4, 1, 1, false, false, false, false },
    [KLY_FORMAT_RG32_UINT] = { 8, 1, 1, false, false, false, false },
    [KLY_FORMAT_RGBA32_UINT] = { 16, 1, 1, false, false, false, false },
    [KLY_FORMAT_D32_FLOAT] = { 4, 1, 1, true, false, false, false },
    [KLY_FORMAT_D24_UNORM_S8_UINT] = { 4, 1, 1, true, true, false, false },
    [KLY_FORMAT_D32_FLOAT_S8_UINT] = { 8, 1, 1, true, true, false, false },
    [KLY_FORMAT_BC1_RGBA_UNORM] = { 8, 4, 4, false, false, false, true },
    [KLY_FORMAT_BC1_RGBA_SRGB] = { 8, 4, 4, false, false, true, true },
    [KLY_FORMAT_BC3_UNORM] = { 16, 4, 4, false, false, false, true },
    [KLY_FORMAT_BC3_SRGB] = { 16, 4, 4, false, false, true, true },
    [KLY_FORMAT_BC5_UNORM] = { 16, 4, 4, false, false, false, true },
    [KLY_FORMAT_BC7_UNORM] = { 16, 4, 4, false, false, false, true },
    [KLY_FORMAT_BC7_SRGB] = { 16, 4, 4, false, false, true, true },
    [KLY_FORMAT_BC4_UNORM] = { 8, 4, 4, false, false, false, true },
    [KLY_FORMAT_BC6H_UFLOAT] = { 16, 4, 4, false, false, false, true },
};

KlyFormatInfo kly_format_info(KlyFormat format) {
    if ((unsigned)format >= KLY_FORMAT_COUNT) return g_formats[KLY_FORMAT_UNDEFINED];
    return g_formats[format];
}

uint64_t kly_format_mip_bytes(KlyFormat format, uint32_t width, uint32_t height, uint32_t mip) {
    KlyFormatInfo fi = kly_format_info(format);
    uint32_t w = KLY_MAX(width >> mip, 1u), h = KLY_MAX(height >> mip, 1u);
    uint64_t bw = (w + fi.block_w - 1) / fi.block_w, bh = (h + fi.block_h - 1) / fi.block_h;
    return bw * bh * fi.block_bytes;
}

/* ---- Access -> layout ---------------------------------------------------- */

KlyLayout kly_access_layout(uint32_t a) {
    if (a == KLY_RHI_ACCESS_NONE) return KLY_LAYOUT_UNDEFINED;
    if (a & KLY_RHI_ACCESS_PRESENT) return KLY_LAYOUT_PRESENT;
    if (a & KLY_RHI_ACCESS_COLOR_TARGET) return KLY_LAYOUT_COLOR_TARGET;
    if (a & KLY_RHI_ACCESS_DEPTH_WRITE) return KLY_LAYOUT_DEPTH_TARGET;
    if (a & (KLY_RHI_ACCESS_SHADER_WRITE | KLY_RHI_ACCESS_COMPUTE_WRITE)) return KLY_LAYOUT_GENERAL;
    if (a & KLY_RHI_ACCESS_DEPTH_READ) return KLY_LAYOUT_DEPTH_READ_ONLY;
    if (a & KLY_RHI_ACCESS_TRANSFER_WRITE) {
        return (a & KLY_RHI_ACCESS_TRANSFER_READ) ? KLY_LAYOUT_GENERAL : KLY_LAYOUT_TRANSFER_DST;
    }
    if (a & KLY_RHI_ACCESS_TRANSFER_READ) {
        return (a & (KLY_RHI_ACCESS_SHADER_READ | KLY_RHI_ACCESS_COMPUTE_READ)) ? KLY_LAYOUT_GENERAL
                                                                         : KLY_LAYOUT_TRANSFER_SRC;
    }
    if (a & (KLY_RHI_ACCESS_SHADER_READ | KLY_RHI_ACCESS_COMPUTE_READ)) return KLY_LAYOUT_SHADER_READ_ONLY;
    return KLY_LAYOUT_GENERAL;
}

/* ---- Handle pool ------------------------------------------------------------ */

void rhi_pool_init(RhiPool *p, uint32_t item_size) {
    memset(p, 0, sizeof *p);
    p->item_size = item_size;
}

void rhi_pool_free_all(RhiPool *p) {
    for (uint32_t i = 0; i < RHI_POOL_MAX_PAGES; i++) {
        kly_free(p->pages[i]);
        kly_free(p->gens[i]);
        kly_free(p->next_gen[i]);
    }
    kly_vec_free(&p->free_slots);
    uint32_t item_size = p->item_size;
    memset(p, 0, sizeof *p);
    p->item_size = item_size;
}

static void *slot_ptr(const RhiPool *p, uint32_t slot) {
    return p->pages[slot >> RHI_POOL_PAGE_BITS] + (size_t)(slot & (RHI_POOL_PAGE_SIZE - 1)) * p->item_size;
}

uint32_t rhi_pool_alloc(RhiPool *p, void **out_item) {
    uint32_t slot;
    if (p->free_slots.len) {
        slot = kly_vec_pop(&p->free_slots);
    } else {
        slot = p->count;
        KLY_CHECK(slot <= KLY_HANDLE_INDEX_MASK);
        uint32_t page = slot >> RHI_POOL_PAGE_BITS;
        if (!p->pages[page]) {
            p->pages[page] = kly_calloc(RHI_POOL_PAGE_SIZE, p->item_size);
            p->gens[page] = kly_calloc(RHI_POOL_PAGE_SIZE, sizeof(uint32_t));
            p->next_gen[page] = kly_calloc(RHI_POOL_PAGE_SIZE, sizeof(uint32_t));
        }
        p->count++;
    }
    uint32_t page = slot >> RHI_POOL_PAGE_BITS, off = slot & (RHI_POOL_PAGE_SIZE - 1);
    uint32_t gen = p->next_gen[page][off];
    if (gen == 0 || gen > KLY_HANDLE_MAX_GENERATION) gen = 1;
    p->gens[page][off] = gen;
    p->next_gen[page][off] = gen + 1;
    p->live++;
    void *item = slot_ptr(p, slot);
    memset(item, 0, p->item_size);
    if (out_item) *out_item = item;
    return (gen << KLY_HANDLE_INDEX_BITS) | slot;
}

void *rhi_pool_get(const RhiPool *p, uint32_t id) {
    if (id == 0) return NULL;
    uint32_t slot = kly_handle_index(id);
    if (slot >= p->count) return NULL;
    uint32_t page = slot >> RHI_POOL_PAGE_BITS, off = slot & (RHI_POOL_PAGE_SIZE - 1);
    if (p->gens[page][off] != kly_handle_generation(id)) return NULL;
    return slot_ptr(p, slot);
}

bool rhi_pool_release(RhiPool *p, uint32_t id) {
    void *item = rhi_pool_get(p, id);
    if (!item) return false;
    uint32_t slot = kly_handle_index(id);
    p->gens[slot >> RHI_POOL_PAGE_BITS][slot & (RHI_POOL_PAGE_SIZE - 1)] = 0;
    memset(item, 0, p->item_size);
    kly_vec_push(&p->free_slots, slot);
    p->live--;
    return true;
}

void *rhi_pool_next(const RhiPool *p, uint32_t *cursor, uint32_t *out_id) {
    while (*cursor < p->count) {
        uint32_t slot = (*cursor)++;
        uint32_t gen = p->gens[slot >> RHI_POOL_PAGE_BITS][slot & (RHI_POOL_PAGE_SIZE - 1)];
        if (gen) {
            if (out_id) *out_id = (gen << KLY_HANDLE_INDEX_BITS) | slot;
            return slot_ptr(p, slot);
        }
    }
    return NULL;
}

/* ---- Bindless slots ---------------------------------------------------------- */

void rhi_slots_init(RhiSlotAlloc *s, uint32_t capacity) {
    memset(s, 0, sizeof *s);
    s->capacity = capacity;
}

void rhi_slots_free_all(RhiSlotAlloc *s) { kly_vec_free(&s->free_list); }

uint32_t rhi_slots_alloc(RhiSlotAlloc *s) {
    if (s->free_list.len) return kly_vec_pop(&s->free_list);
    if (s->next >= s->capacity) return KLY_BINDLESS_NONE;
    return s->next++;
}

void rhi_slots_release(RhiSlotAlloc *s, uint32_t slot) {
    if (slot == KLY_BINDLESS_NONE) return;
    kly_vec_push(&s->free_list, slot);
}
