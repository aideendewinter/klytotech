/* Render graph execution on the Vulkan backend.
 *
 * Transient resources live in per-frame-slot heaps (one VMA allocation per
 * compiled heap) and are created as aliasing images/buffers at the compiled
 * offsets. Heaps and resources are cached across frames by key, so a stable
 * graph allocates nothing after its first frames-in-flight frames. */
#include "vk_internal.h"

#include "rhi/rg_internal.h"

#define RG_MAX_HEAPS 8u
#define RG_EVICT_FRAMES 8u

typedef struct RgCached {
    uint64_t key;
    bool is_texture;
    KlyTexture tex;
    KlyBuffer buf;
    uint64_t last_used;
} RgCached;

typedef struct RgSlotHeap {
    VmaAllocation mem;
    uint64_t size;
    uint32_t type_bits;
    uint64_t alignment; /* alignment the allocation was made with */
    uint64_t generation;
} RgSlotHeap;

typedef struct RgSlot {
    RgSlotHeap heaps[RG_MAX_HEAPS];
    KlyVec(RgCached) cache;
} RgSlot;

struct RgBackend {
    RgSlot slots[KLY_MAX_FRAMES_IN_FLIGHT];
    uint64_t heap_generation;
};

struct KlyRgContext {
    KlyRenderGraph *g;
    KlyTexture *tex;
    KlyBuffer *buf;
};

static void slot_clear(KlyRhi *rhi, RgSlot *s) {
    kly_vec_foreach(RgCached, c, &s->cache) {
        if (c->is_texture) kly_rhi_texture_destroy(rhi, c->tex);
        else kly_rhi_buffer_destroy(rhi, c->buf);
    }
    kly_vec_clear(&s->cache);
}

void rg_backend_destroy(KlyRenderGraph *g) {
    RgBackend *b = g->backend;
    KlyRhi *rhi = g->rhi;
    for (uint32_t i = 0; i < KLY_MAX_FRAMES_IN_FLIGHT; i++) {
        slot_clear(rhi, &b->slots[i]);
        kly_vec_free(&b->slots[i].cache);
        for (uint32_t h = 0; h < RG_MAX_HEAPS; h++) vk_memory_free_deferred(rhi, b->slots[i].heaps[h].mem);
    }
    kly_free(b);
    g->backend = NULL;
}

static KlyTextureDesc texture_desc(const KlyRgTextureDesc *d, uint32_t usage, const char *name) {
    return (KlyTextureDesc){
        .type = d->type,
        .format = d->format,
        .width = d->width,
        .height = d->height,
        .depth_or_layers = d->depth_or_layers,
        .mip_levels = d->mip_levels,
        .usage = usage | KLY_TEXTURE_TRANSFER_SRC,
        .name = name,
    };
}

static KlyRgMemoryReq memory_query(void *user, const KlyRgTextureDesc *tex, const KlyRgBufferDesc *buf, uint32_t usage) {
    KlyRhi *rhi = user;
    VkMemoryRequirements req = { 0 };
    if (tex) {
        KlyTextureDesc td = texture_desc(tex, usage, NULL);
        vk_texture_requirements(rhi, &td, &req);
    } else {
        KlyBufferDesc bd = { .size = buf->size, .usage = usage };
        vk_buffer_requirements(rhi, &bd, &req);
    }
    return (KlyRgMemoryReq){ req.size, req.alignment, req.memoryTypeBits };
}

/* A cached heap is reused only when it is big enough, its memory type
 * suits the new heap and its allocation is at least as aligned (placements
 * are computed from the new heap's alignment). */
static bool heap_fits(const RgSlotHeap *have, const RgHeap *need) {
    if (!have->mem || have->size < need->size || (have->type_bits & need->type_bits) != have->type_bits) return false;
    uint64_t a = need->alignment ? need->alignment : 1;
    return have->alignment >= a && have->alignment % a == 0;
}

/* Makes sure the slot's heaps can hold this graph's heaps; a heap that has
 * to grow invalidates every cached resource in the slot. */
static bool ensure_heaps(KlyRenderGraph *g, RgBackend *b, RgSlot *s) {
    KlyRhi *rhi = g->rhi;
    if (g->heaps.len > RG_MAX_HEAPS) {
        kly_log_error("rg: %u transient heaps exceed the limit of %u", g->heaps.len, RG_MAX_HEAPS);
        return false;
    }
    bool rebuild = false;
    for (uint32_t h = 0; h < g->heaps.len; h++) {
        const RgHeap *need = &g->heaps.data[h];
        RgSlotHeap *have = &s->heaps[h];
        if (!heap_fits(have, need)) rebuild = true;
    }
    if (!rebuild) return true;
    slot_clear(rhi, s);
    for (uint32_t h = 0; h < g->heaps.len; h++) {
        const RgHeap *need = &g->heaps.data[h];
        RgSlotHeap *have = &s->heaps[h];
        if (heap_fits(have, need)) continue;
        vk_memory_free_deferred(rhi, have->mem);
        /* Grow with headroom so small changes don't reallocate every frame. */
        uint64_t size = need->size + need->size / 4;
        VkMemoryRequirements req = { size, need->alignment, need->type_bits };
        have->mem = vk_memory_alloc(rhi, &req);
        have->size = have->mem ? size : 0;
        have->type_bits = need->type_bits;
        have->alignment = need->alignment;
        have->generation = ++b->heap_generation;
        if (!have->mem) {
            kly_log_error("rg: transient heap of %llu bytes failed", (unsigned long long)size);
            return false;
        }
    }
    return true;
}

static uint64_t resource_key(const RgResource *r, const RgSlotHeap *heap) {
    uint64_t k = kly_hash_combine(heap->generation, r->placement.offset);
    k = kly_hash_combine(k, r->placement.usage);
    k = kly_hash_combine(k, r->is_texture);
    if (r->is_texture) k = kly_hash_bytes(&r->tex, sizeof r->tex, k);
    else k = kly_hash_combine(k, r->size);
    return k;
}

static bool resolve(KlyRenderGraph *g, RgBackend *b, RgSlot *s, KlyRgContext *ctx) {
    KlyRhi *rhi = g->rhi;
    uint64_t frame = kly_rhi_frame_index(rhi);
    for (uint32_t i = 0; i < g->resources.len; i++) {
        RgResource *r = &g->resources.data[i];
        if (r->imported) {
            ctx->tex[i] = r->ext_tex;
            ctx->buf[i] = r->ext_buf;
            continue;
        }
        if (!r->used) continue;
        RgSlotHeap *heap = &s->heaps[r->placement.heap];
        uint64_t key = resource_key(r, heap);
        RgCached *hit = NULL;
        kly_vec_foreach(RgCached, c, &s->cache) {
            if (c->key == key && c->last_used != frame) {
                hit = c;
                break;
            }
        }
        if (!hit) {
            RgCached c = { .key = key, .is_texture = r->is_texture };
            if (r->is_texture) {
                KlyTextureDesc td = texture_desc(&r->tex, r->placement.usage, r->name);
                c.tex = vk_texture_create_aliased(rhi, &td, heap->mem, r->placement.offset);
                if (!c.tex.id) return false;
            } else {
                KlyBufferDesc bd = { .size = r->size, .usage = r->placement.usage, .name = r->name };
                c.buf = vk_buffer_create_aliased(rhi, &bd, heap->mem, r->placement.offset);
                if (!c.buf.id) return false;
            }
            kly_vec_push(&s->cache, c);
            hit = &kly_vec_last(&s->cache);
        }
        hit->last_used = frame;
        ctx->tex[i] = hit->tex;
        ctx->buf[i] = hit->buf;
    }
    /* Evict resources this graph stopped using. */
    uint32_t keep = 0;
    for (uint32_t i = 0; i < s->cache.len; i++) {
        RgCached *c = &s->cache.data[i];
        if (frame - c->last_used > RG_EVICT_FRAMES) {
            if (c->is_texture) kly_rhi_texture_destroy(rhi, c->tex);
            else kly_rhi_buffer_destroy(rhi, c->buf);
        } else {
            s->cache.data[keep++] = *c;
        }
    }
    s->cache.len = keep;
    return true;
}

static void record_barriers(KlyCmd *cmd, const KlyRgContext *ctx, const KlyRgBarrier *bs, uint32_t n) {
    KlyBarrier tmp[32];
    KlyLayout ol[32], nl[32];
    for (uint32_t i = 0; i < n; i += 32) {
        uint32_t m = KLY_MIN(n - i, 32u);
        for (uint32_t k = 0; k < m; k++) {
            const KlyRgBarrier *b = &bs[i + k];
            tmp[k] = (KlyBarrier){
                .texture = b->is_texture ? ctx->tex[b->resource - 1] : (KlyTexture){ 0 },
                .buffer = b->is_texture ? (KlyBuffer){ 0 } : ctx->buf[b->resource - 1],
                .before = b->before,
                .after = b->after,
                .discard = b->discard,
            };
            ol[k] = b->old_layout;
            nl[k] = b->new_layout;
        }
        vk_cmd_barriers_layouts(cmd, tmp, ol, nl, m);
    }
}

static void begin_attachments(KlyCmd *cmd, const KlyRgContext *ctx, const RgPass *p) {
    KlyRenderingDesc rd = { .color_count = p->color_count };
    for (uint32_t i = 0; i < p->color_count; i++) {
        const RgAttachment *a = &p->colors[i];
        rd.colors[i] = (KlyColorAttachment){
            .texture = a->res ? ctx->tex[a->res - 1] : (KlyTexture){ 0 },
            .load = a->load,
            .store = KLY_STORE_STORE,
        };
        memcpy(rd.colors[i].clear, a->clear, sizeof a->clear);
    }
    if (p->depth.res) {
        rd.depth = (KlyDepthAttachment){
            .texture = ctx->tex[p->depth.res - 1],
            .load = p->depth.load,
            .store = KLY_STORE_STORE,
            .clear_depth = p->depth.clear[0],
            .read_only = !p->depth.write,
        };
    }
    kly_cmd_begin_rendering(cmd, &rd);
}

KlySyncPoint kly_rg_execute(KlyRenderGraph *g) {
    KlyRhi *rhi = g->rhi;
    KlySyncPoint none = { KLY_QUEUE_GRAPHICS, 0 };
    if (!rhi) return none;
    /* Always recompile: placement must use the device's real memory requirements. */
    {
        KlyRgCompileDesc cd = { .async_compute = kly_rhi_info(rhi)->async_compute, .memory = memory_query, .memory_user = rhi };
        if (!kly_rg_compile(g, &cd)) return none;
    }
    if (!g->backend) g->backend = KLY_NEW(RgBackend);
    RgBackend *b = g->backend;
    RgSlot *slot = &b->slots[kly_rhi_frame_slot(rhi)];
    if (!ensure_heaps(g, b, slot)) return none;
    uint32_t nres = g->resources.len;
    KlyRgContext ctx = {
        .g = g,
        .tex = KLY_NEW_ARRAY(KlyTexture, nres ? nres : 1),
        .buf = KLY_NEW_ARRAY(KlyBuffer, nres ? nres : 1),
    };
    if (!resolve(g, b, slot, &ctx)) {
        kly_free(ctx.tex);
        kly_free(ctx.buf);
        return none;
    }

    uint32_t np = g->order.len;
    KlySyncPoint *pass_sync = KLY_NEW_ARRAY(KlySyncPoint, np ? np : 1);
    KlySyncPoint last[KLY_QUEUE_COUNT] = { { 0, 0 }, { 1, 0 }, { 2, 0 } };
    KlyCmd *cmd = NULL;
    KlyQueue cur = KLY_QUEUE_GRAPHICS;
    uint32_t batch_first = 0;
    /* A batch waits for the latest pass it depends on per queue (timeline
     * values only grow), so the list never exceeds KLY_QUEUE_COUNT + the
     * graph's external waits, however many dependencies the passes have. */
    KlySyncPoint waits[KLY_QUEUE_COUNT * 2];
    uint32_t nwaits = 0;

    for (uint32_t ci = 0; ci <= np; ci++) {
        const RgCompiledPass *cp = ci < np ? &g->order.data[ci] : NULL;
        bool split = cmd && (!cp || cp->pub.queue != cur || cp->pub.wait_count > 0);
        if (split) {
            KlySyncPoint sp = kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1, .waits = waits, .wait_count = nwaits });
            for (uint32_t k = batch_first; k < ci; k++) pass_sync[k] = sp;
            last[cur] = sp;
            cmd = NULL;
        }
        if (!cp) break;
        if (!cmd) {
            cur = cp->pub.queue;
            cmd = kly_rhi_cmd_begin(rhi, cur);
            batch_first = ci;
            nwaits = 0;
            KlySyncPoint best[KLY_QUEUE_COUNT] = { { 0, 0 }, { 1, 0 }, { 2, 0 } };
            for (uint32_t w = 0; w < cp->pub.wait_count; w++) {
                KlySyncPoint sp = pass_sync[cp->pub.waits[w]];
                if (sp.queue < KLY_QUEUE_COUNT && sp.value > best[sp.queue].value) best[sp.queue] = sp;
            }
            /* external work the graph reads (texture streaming uploads) */
            for (uint32_t q = 0; q < KLY_QUEUE_COUNT; q++)
                if (g->external_waits[q].value > best[q].value) best[q] = g->external_waits[q];
            for (uint32_t q = 0; q < KLY_QUEUE_COUNT; q++)
                if (best[q].value) waits[nwaits++] = best[q];
        }
        const RgPass *p = &g->passes.data[cp->pub.pass.id - 1];
        kly_cmd_profile_begin(cmd, p->name);
        record_barriers(cmd, &ctx, cp->pub.barriers, cp->pub.barrier_count);
        bool raster = p->color_count || p->depth.res;
        if (raster) begin_attachments(cmd, &ctx, p);
        if (p->fn) p->fn(cmd, &ctx, p->data);
        if (raster) kly_cmd_end_rendering(cmd);
        kly_cmd_profile_end(cmd);
    }

    /* Final transitions on graphics, after every queue's work. */
    KlyCmd *fin = kly_rhi_cmd_begin(rhi, KLY_QUEUE_GRAPHICS);
    uint32_t nfin = 0;
    const KlyRgBarrier *fb = kly_rg_final_barriers(g, &nfin);
    record_barriers(fin, &ctx, fb, nfin);
    KlySyncPoint fw[KLY_QUEUE_COUNT * 2];
    uint32_t nfw = 0;
    for (uint32_t q = 1; q < KLY_QUEUE_COUNT; q++) {
        if (last[q].value) fw[nfw++] = last[q];
    }
    for (uint32_t q = 0; q < KLY_QUEUE_COUNT; q++)
        if (g->external_waits[q].value) fw[nfw++] = g->external_waits[q];
    KlySyncPoint out = kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &fin, .cmd_count = 1, .waits = fw, .wait_count = nfw });
    kly_free(pass_sync);
    kly_free(ctx.tex);
    kly_free(ctx.buf);
    return out;
}

KlyTexture kly_rg_get_texture(const KlyRgContext *ctx, KlyRgTexture t) {
    return t.id && t.id <= ctx->g->resources.len ? ctx->tex[t.id - 1] : (KlyTexture){ 0 };
}

KlyBuffer kly_rg_get_buffer(const KlyRgContext *ctx, KlyRgBuffer b) {
    return b.id && b.id <= ctx->g->resources.len ? ctx->buf[b.id - 1] : (KlyBuffer){ 0 };
}

KlyRhi *kly_rg_rhi(const KlyRgContext *ctx) { return ctx->g->rhi; }
