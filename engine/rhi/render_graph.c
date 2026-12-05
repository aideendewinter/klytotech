/* Render graph: building and compiling (pure, no GPU). See render_graph.h. */
#include "rg_internal.h"

#include "kly/log.h"

#include <stdio.h>
#include <stdlib.h>

KlyRenderGraph *kly_rg_create(KlyRhi *rhi) {
    KlyRenderGraph *g = KLY_NEW(KlyRenderGraph);
    g->rhi = rhi;
    kly_arena_init(&g->arena, 16 * 1024);
    return g;
}

static void free_frame(KlyRenderGraph *g) {
    kly_vec_foreach(RgResource, r, &g->resources) kly_vec_free(&r->alias_preds);
}

void kly_rg_destroy(KlyRenderGraph *g) {
    if (!g) return;
    if (g->backend) rg_backend_destroy(g);
    free_frame(g);
    kly_vec_free(&g->passes);
    kly_vec_free(&g->resources);
    kly_vec_free(&g->uses);
    kly_vec_free(&g->order);
    kly_vec_free(&g->barriers);
    kly_vec_free(&g->waits);
    kly_vec_free(&g->final_barriers);
    kly_vec_free(&g->heaps);
    kly_arena_free(&g->arena);
    kly_free(g);
}

void kly_rg_reset(KlyRenderGraph *g) {
    free_frame(g);
    kly_vec_clear(&g->passes);
    kly_vec_clear(&g->resources);
    kly_vec_clear(&g->uses);
    kly_vec_clear(&g->order);
    kly_vec_clear(&g->barriers);
    kly_vec_clear(&g->waits);
    kly_vec_clear(&g->final_barriers);
    kly_vec_clear(&g->heaps);
    kly_arena_reset(&g->arena);
    g->scope_depth = 0;
    g->compiled = false;
    memset(g->external_waits, 0, sizeof g->external_waits);
}

void kly_rg_wait(KlyRenderGraph *g, KlySyncPoint point) {
    if (!point.value || point.queue >= KLY_QUEUE_COUNT) return;
    KlySyncPoint *w = &g->external_waits[point.queue];
    if (point.value > w->value) *w = point;
}

/* ---- Names ------------------------------------------------------------------ */

static const char *scoped_name(KlyRenderGraph *g, const char *name) {
    KlyStrBuf sb = { 0 };
    for (uint32_t i = 0; i < g->scope_depth; i++) {
        kly_sb_append_c(&sb, g->scopes[i]);
        kly_sb_append_char(&sb, '/');
    }
    kly_sb_append_c(&sb, name ? name : "?");
    const char *r = kly_intern(kly_sb_str(&sb));
    kly_sb_free(&sb);
    return r;
}

void kly_rg_push_scope(KlyRenderGraph *g, const char *name) {
    KLY_CHECK(g->scope_depth < RG_MAX_SCOPE_DEPTH);
    g->scopes[g->scope_depth++] = kly_intern_c(name);
}

void kly_rg_pop_scope(KlyRenderGraph *g) {
    KLY_CHECK(g->scope_depth > 0);
    g->scope_depth--;
}

/* ---- Resources ---------------------------------------------------------------- */

static uint32_t add_resource(KlyRenderGraph *g, const char *name, bool tex) {
    g->compiled = false;
    RgResource *r = kly_vec_push_zero(&g->resources);
    r->name = scoped_name(g, name);
    r->is_texture = tex;
    r->placement.heap = UINT32_MAX;
    return g->resources.len;
}

static KlyRgTextureDesc norm_tex(const KlyRgTextureDesc *d) {
    KlyRgTextureDesc t = *d;
    if (!t.depth_or_layers) t.depth_or_layers = 1;
    if (!t.mip_levels) t.mip_levels = 1;
    return t;
}

KlyRgTexture kly_rg_texture(KlyRenderGraph *g, const char *name, const KlyRgTextureDesc *desc) {
    uint32_t id = add_resource(g, name, true);
    g->resources.data[id - 1].tex = norm_tex(desc);
    return (KlyRgTexture){ id };
}

KlyRgBuffer kly_rg_buffer(KlyRenderGraph *g, const char *name, const KlyRgBufferDesc *desc) {
    uint32_t id = add_resource(g, name, false);
    g->resources.data[id - 1].size = desc->size;
    return (KlyRgBuffer){ id };
}

KlyRgTexture kly_rg_import_texture(KlyRenderGraph *g, const char *name, KlyTexture texture,
                                   const KlyRgTextureDesc *desc, uint32_t initial, uint32_t final) {
    uint32_t id = add_resource(g, name, true);
    RgResource *r = &g->resources.data[id - 1];
    r->imported = true;
    r->tex = norm_tex(desc);
    r->ext_tex = texture;
    r->initial = initial;
    r->final = final;
    return (KlyRgTexture){ id };
}

KlyRgBuffer kly_rg_import_buffer(KlyRenderGraph *g, const char *name, KlyBuffer buffer, uint64_t size,
                                 uint32_t initial, uint32_t final) {
    uint32_t id = add_resource(g, name, false);
    RgResource *r = &g->resources.data[id - 1];
    r->imported = true;
    r->size = size;
    r->ext_buf = buffer;
    r->initial = initial;
    r->final = final;
    return (KlyRgBuffer){ id };
}

const KlyRgTextureDesc *kly_rg_texture_desc(const KlyRenderGraph *g, KlyRgTexture t) {
    RgResource *r = rg_res((KlyRenderGraph *)g, t.id);
    return r && r->is_texture ? &r->tex : NULL;
}

const char *kly_rg_texture_name(const KlyRenderGraph *g, KlyRgTexture t) {
    RgResource *r = rg_res((KlyRenderGraph *)g, t.id);
    return r ? r->name : NULL;
}

/* ---- Passes ------------------------------------------------------------------------ */

static RgPass *pass_get(KlyRenderGraph *g, KlyRgPass p) {
    return (p.id && p.id <= g->passes.len) ? &g->passes.data[p.id - 1] : NULL;
}

KlyRgPass kly_rg_add_pass(KlyRenderGraph *g, const char *name, KlyQueue queue, KlyRgExecFn fn,
                          const void *data, size_t size) {
    g->compiled = false;
    RgPass *p = kly_vec_push_zero(&g->passes);
    p->name = scoped_name(g, name);
    p->queue = queue;
    p->fn = fn;
    if (size) {
        p->data = kly_arena_alloc(&g->arena, size, 16);
        memcpy(p->data, data, size);
    }
    p->compiled = RG_NO_PASS;
    return (KlyRgPass){ g->passes.len };
}

const char *kly_rg_pass_name(const KlyRenderGraph *g, KlyRgPass p) {
    RgPass *rp = pass_get((KlyRenderGraph *)g, p);
    return rp ? rp->name : NULL;
}

KlyRgPass kly_rg_find_pass(const KlyRenderGraph *g, const char *full_name) {
    const char *n = kly_intern_c(full_name);
    for (uint32_t i = 0; i < g->passes.len; i++) {
        if (g->passes.data[i].name == n) return (KlyRgPass){ i + 1 };
    }
    return (KlyRgPass){ 0 };
}

static void add_use(KlyRenderGraph *g, KlyRgPass p, uint32_t res, uint32_t access, bool tex) {
    RgResource *r = rg_res(g, res);
    if (!pass_get(g, p) || !r || r->is_texture != tex) {
        kly_log_error("rg: invalid %s use in pass %u", tex ? "texture" : "buffer", p.id);
        return;
    }
    g->compiled = false;
    kly_vec_push(&g->uses, ((RgUse){ p.id - 1, res, access }));
}

void kly_rg_use_texture(KlyRenderGraph *g, KlyRgPass p, KlyRgTexture t, uint32_t access) {
    add_use(g, p, t.id, access, true);
}

void kly_rg_use_buffer(KlyRenderGraph *g, KlyRgPass p, KlyRgBuffer b, uint32_t access) {
    add_use(g, p, b.id, access, false);
}

void kly_rg_color(KlyRenderGraph *g, KlyRgPass p, uint32_t slot, KlyRgTexture t, KlyLoadOp load,
                  const float clear[4]) {
    RgPass *rp = pass_get(g, p);
    if (!rp || slot >= KLY_MAX_COLOR_TARGETS) return;
    RgAttachment *a = &rp->colors[slot];
    *a = (RgAttachment){ .res = t.id, .load = load };
    if (clear) memcpy(a->clear, clear, sizeof a->clear);
    rp->color_count = KLY_MAX(rp->color_count, slot + 1);
    add_use(g, p, t.id, KLY_RHI_ACCESS_COLOR_TARGET, true);
}

void kly_rg_depth(KlyRenderGraph *g, KlyRgPass p, KlyRgTexture t, KlyLoadOp load, float clear, bool write) {
    RgPass *rp = pass_get(g, p);
    if (!rp) return;
    rp->depth = (RgAttachment){ .res = t.id, .load = load, .clear = { clear }, .write = write };
    add_use(g, p, t.id, write ? KLY_RHI_ACCESS_DEPTH_WRITE : KLY_RHI_ACCESS_DEPTH_READ, true);
}

void kly_rg_side_effect(KlyRenderGraph *g, KlyRgPass p) {
    RgPass *rp = pass_get(g, p);
    if (rp) rp->side_effect = true;
    g->compiled = false;
}

/* Whether a use consumes the resource's previous contents. Attachments
 * read them only when loaded. */
static bool use_reads(const KlyRenderGraph *g, const RgUse *u) {
    if (u->access & KLY_RHI_ACCESS_READ_MASK) return true;
    const RgPass *p = &g->passes.data[u->pass];
    if (u->access & KLY_RHI_ACCESS_COLOR_TARGET) {
        for (uint32_t i = 0; i < p->color_count; i++) {
            if (p->colors[i].res == u->res && p->colors[i].load == KLY_LOAD_LOAD) return true;
        }
        return false;
    }
    if (u->access & KLY_RHI_ACCESS_DEPTH_WRITE) return p->depth.res == u->res && p->depth.load == KLY_LOAD_LOAD;
    return false;
}

/* ---- Compile: culling ------------------------------------------------------------- */

/* The uses grouped by key (a pass, or a resource - 1): `first[k]` ..
 * `first[k + 1]` index `idx`, each group in declaration order. */
typedef struct UseIndex {
    uint32_t *first, *idx;
} UseIndex;

static UseIndex use_index(const KlyRenderGraph *g, bool by_res) {
    uint32_t nk = by_res ? g->resources.len : g->passes.len, nu = g->uses.len;
    UseIndex x = { KLY_NEW_ARRAY(uint32_t, nk + 1), KLY_NEW_ARRAY(uint32_t, nu ? nu : 1) };
    for (uint32_t i = 0; i < nu; i++) x.first[(by_res ? g->uses.data[i].res - 1 : g->uses.data[i].pass) + 1]++;
    for (uint32_t k = 0; k < nk; k++) x.first[k + 1] += x.first[k];
    uint32_t *fill = KLY_NEW_ARRAY(uint32_t, nk ? nk : 1);
    for (uint32_t i = 0; i < nu; i++) {
        uint32_t k = by_res ? g->uses.data[i].res - 1 : g->uses.data[i].pass;
        x.idx[x.first[k] + fill[k]++] = i;
    }
    kly_free(fill);
    return x;
}

static void use_index_free(UseIndex *x) {
    kly_free(x->first);
    kly_free(x->idx);
}

static void cull(KlyRenderGraph *g) {
    uint32_t np = g->passes.len;
    bool *needed = KLY_NEW_ARRAY(bool, np ? np : 1);
    for (uint32_t i = 0; i < g->uses.len; i++) {
        const RgUse *u = &g->uses.data[i];
        if (kly_rhi_access_writes(u->access) && g->resources.data[u->res - 1].imported) needed[u->pass] = true;
    }
    for (uint32_t i = 0; i < np; i++) needed[i] |= g->passes.data[i].side_effect;
    UseIndex by_pass = use_index(g, false), by_res = use_index(g, true);
    /* Walk backwards: a needed pass makes the latest earlier writer of each
     * resource it reads needed too. */
    for (uint32_t pi = np; pi-- > 0;) {
        if (!needed[pi]) continue;
        for (uint32_t i = by_pass.first[pi]; i < by_pass.first[pi + 1]; i++) {
            const RgUse *u = &g->uses.data[by_pass.idx[i]];
            if (!use_reads(g, u)) continue;
            uint32_t writer = RG_NO_PASS, r = u->res - 1;
            for (uint32_t j = by_res.first[r]; j < by_res.first[r + 1]; j++) {
                const RgUse *w = &g->uses.data[by_res.idx[j]];
                if (w->pass < pi && kly_rhi_access_writes(w->access) && (writer == RG_NO_PASS || w->pass > writer))
                    writer = w->pass;
            }
            if (writer != RG_NO_PASS) needed[writer] = true;
        }
    }
    use_index_free(&by_pass);
    use_index_free(&by_res);
    for (uint32_t i = 0; i < np; i++) g->passes.data[i].culled = !needed[i];
    kly_free(needed);
}

/* ---- Compile: lifetimes, usage, placement ------------------------------------------------ */

static uint32_t texture_usage(uint32_t a) {
    uint32_t u = 0;
    if (a & KLY_RHI_ACCESS_COLOR_TARGET) u |= KLY_TEXTURE_COLOR_TARGET;
    if (a & (KLY_RHI_ACCESS_DEPTH_WRITE | KLY_RHI_ACCESS_DEPTH_READ)) u |= KLY_TEXTURE_DEPTH_TARGET;
    if (a & (KLY_RHI_ACCESS_SHADER_READ | KLY_RHI_ACCESS_COMPUTE_READ)) u |= KLY_TEXTURE_SAMPLED;
    if (a & (KLY_RHI_ACCESS_SHADER_WRITE | KLY_RHI_ACCESS_COMPUTE_WRITE)) u |= KLY_TEXTURE_STORAGE;
    if (a & KLY_RHI_ACCESS_TRANSFER_READ) u |= KLY_TEXTURE_TRANSFER_SRC;
    if (a & KLY_RHI_ACCESS_TRANSFER_WRITE) u |= KLY_TEXTURE_TRANSFER_DST;
    return u;
}

static uint32_t buffer_usage(uint32_t a) {
    uint32_t u = KLY_BUFFER_TRANSFER_SRC | KLY_BUFFER_TRANSFER_DST;
    if (a & KLY_RHI_ACCESS_INDIRECT) u |= KLY_BUFFER_INDIRECT;
    if (a & KLY_RHI_ACCESS_INDEX) u |= KLY_BUFFER_INDEX;
    if (a & KLY_RHI_ACCESS_VERTEX) u |= KLY_BUFFER_VERTEX;
    if (a & KLY_RHI_ACCESS_UNIFORM) u |= KLY_BUFFER_UNIFORM;
    if (a & (KLY_RHI_ACCESS_SHADER_READ | KLY_RHI_ACCESS_SHADER_WRITE | KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE))
        u |= KLY_BUFFER_STORAGE;
    return u;
}

static KlyRgMemoryReq estimate(const RgResource *r) {
    uint64_t size = r->size;
    if (r->is_texture) {
        size = 0;
        uint32_t layers = r->tex.depth_or_layers;
        for (uint32_t m = 0; m < r->tex.mip_levels; m++) {
            uint64_t s = kly_format_mip_bytes(r->tex.format, r->tex.width, r->tex.height, m);
            size += s * (r->tex.type == KLY_TEXTURE_3D ? KLY_MAX(layers >> m, 1u) : layers);
        }
    }
    return (KlyRgMemoryReq){ KLY_ALIGN_UP(size, 256ull), 256, ~0u };
}

static int cmp_placement_order(const void *pa, const void *pb, void *ctx) {
    const KlyRenderGraph *g = ctx;
    const RgResource *a = &g->resources.data[*(const uint32_t *)pa];
    const RgResource *b = &g->resources.data[*(const uint32_t *)pb];
    if (a->is_texture != b->is_texture) return a->is_texture ? -1 : 1;
    if (a->req.size != b->req.size) return a->req.size > b->req.size ? -1 : 1;
    if (a->placement.first_pass != b->placement.first_pass) return a->placement.first_pass < b->placement.first_pass ? -1 : 1;
    return *(const uint32_t *)pa < *(const uint32_t *)pb ? -1 : 1;
}

/* Insertion sort with a context: deterministic, and graphs are small. */
static void sort_ctx(uint32_t *items, uint32_t n, int (*cmp)(const void *, const void *, void *), void *ctx) {
    for (uint32_t i = 1; i < n; i++) {
        uint32_t v = items[i], j = i;
        while (j > 0 && cmp(&v, &items[j - 1], ctx) < 0) {
            items[j] = items[j - 1];
            j--;
        }
        items[j] = v;
    }
}

static bool lifetimes_overlap(const KlyRgPlacement *a, const KlyRgPlacement *b) {
    return a->first_pass <= b->last_pass && b->first_pass <= a->last_pass;
}

static int cmp_offset(const void *a, const void *b, void *ctx) {
    const KlyRenderGraph *g = ctx;
    const RgResource *x = &g->resources.data[*(const uint32_t *)a], *y = &g->resources.data[*(const uint32_t *)b];
    if (x->placement.offset != y->placement.offset) return x->placement.offset < y->placement.offset ? -1 : 1;
    return *(const uint32_t *)a < *(const uint32_t *)b ? -1 : *(const uint32_t *)a > *(const uint32_t *)b;
}

static void place(KlyRenderGraph *g, const KlyRgCompileDesc *cd) {
    uint32_t nres = g->resources.len;
    uint32_t *list = KLY_NEW_ARRAY(uint32_t, nres ? nres : 1);
    uint32_t n = 0;
    g->unaliased = 0;
    for (uint32_t i = 0; i < nres; i++) {
        RgResource *r = &g->resources.data[i];
        if (!r->used || r->imported) continue;
        if (cd->memory) {
            r->req = cd->memory(cd->memory_user, r->is_texture ? &r->tex : NULL,
                                r->is_texture ? NULL : &(KlyRgBufferDesc){ r->size }, r->placement.usage);
        } else {
            r->req = estimate(r);
        }
        if (r->req.alignment == 0) r->req.alignment = 1;
        r->placement.size = r->req.size;
        g->unaliased += r->req.size;
        list[n++] = i;
    }
    sort_ctx(list, n, cmp_placement_order, g);
    uint32_t *placed = KLY_NEW_ARRAY(uint32_t, n ? n : 1), *live = KLY_NEW_ARRAY(uint32_t, n ? n : 1);
    uint32_t nplaced = 0;
    for (uint32_t k = 0; k < n; k++) {
        RgResource *r = &g->resources.data[list[k]];
        /* Pick a heap of the same class with compatible memory types. */
        uint32_t heap = UINT32_MAX;
        for (uint32_t h = 0; h < g->heaps.len && heap == UINT32_MAX; h++) {
            RgHeap *hp = &g->heaps.data[h];
            if (hp->textures == r->is_texture && (hp->type_bits & r->req.type_bits)) heap = h;
        }
        if (heap == UINT32_MAX) {
            kly_vec_push(&g->heaps, ((RgHeap){ 0, 1, r->req.type_bits, r->is_texture }));
            heap = g->heaps.len - 1;
        }
        RgHeap *hp = &g->heaps.data[heap];
        hp->type_bits &= r->req.type_bits;
        hp->alignment = KLY_MAX(hp->alignment, r->req.alignment);
        /* First fit: lowest offset not overlapping a placed resource whose
         * lifetime overlaps this one (a sweep over those, by offset: the
         * lowest fit is 0 or the end of one of them). */
        uint32_t nlive = 0;
        for (uint32_t o = 0; o < nplaced; o++) {
            const RgResource *q = &g->resources.data[placed[o]];
            if (q->placement.heap != heap) continue;
            if (cd->disable_aliasing || lifetimes_overlap(&q->placement, &r->placement)) live[nlive++] = placed[o];
        }
        sort_ctx(live, nlive, cmp_offset, g);
        uint64_t best = 0;
        for (uint32_t o = 0; o < nlive; o++) {
            const RgResource *q = &g->resources.data[live[o]];
            uint64_t end = q->placement.offset + q->placement.size;
            if (end <= best) continue;
            if (q->placement.offset >= best + r->req.size) break;
            best = KLY_ALIGN_UP(end, r->req.alignment);
        }
        r->placement.heap = heap;
        r->placement.offset = best;
        hp->size = KLY_MAX(hp->size, best + r->req.size);
        /* Occupants of the same memory at other times: a resource's first use
         * must wait for whoever used the memory before it. Placement order
         * (largest first) is not time order, so the relation goes both
         * ways: a later tenant may have been placed before this one. */
        for (uint32_t o = 0; o < nplaced; o++) {
            RgResource *q = &g->resources.data[placed[o]];
            if (q->placement.heap != heap) continue;
            bool mem = best < q->placement.offset + q->placement.size && q->placement.offset < best + r->req.size;
            if (!mem) continue;
            if (q->placement.last_pass < r->placement.first_pass) kly_vec_push(&r->alias_preds, placed[o] + 1);
            else if (r->placement.last_pass < q->placement.first_pass) kly_vec_push(&q->alias_preds, list[k] + 1);
        }
        placed[nplaced++] = list[k];
    }
    kly_free(placed);
    kly_free(live);
    kly_free(list);
}

/* ---- Compile: barriers --------------------------------------------------------------- */

typedef struct RgState {
    uint32_t last_write;     /* access of the last write (or layout transition) */
    uint32_t write_pass;     /* compiled index of that write */
    KlyQueue write_queue;
    uint32_t pending[KLY_QUEUE_COUNT];     /* reads since then, per queue */
    uint32_t reader_pass[KLY_QUEUE_COUNT]; /* latest such read pass per queue */
    uint32_t synced;         /* accesses on write_queue that already see the last write */
    uint32_t waited;         /* other queues (bit per queue) that already waited for it */
    KlyLayout layout;
    bool touched;
} RgState;

static void add_wait(KlyRenderGraph *g, uint32_t first, uint32_t pass) {
    if (pass == RG_NO_PASS) return;
    for (uint32_t i = first; i < g->waits.len; i++) {
        if (g->waits.data[i] == pass) return;
    }
    kly_vec_push(&g->waits, pass);
}

static void state_reset_reads(RgState *s) {
    for (uint32_t q = 0; q < KLY_QUEUE_COUNT; q++) {
        s->pending[q] = 0;
        s->reader_pass[q] = RG_NO_PASS;
    }
}

static void state_init(RgState *s, const RgResource *r) {
    memset(s, 0, sizeof *s);
    s->write_pass = RG_NO_PASS;
    s->write_queue = KLY_QUEUE_GRAPHICS;
    state_reset_reads(s);
    if (r->imported) {
        s->last_write = r->initial; /* whatever happened before: synchronise fully */
        s->layout = r->is_texture ? kly_access_layout(r->initial) : KLY_LAYOUT_UNDEFINED;
    }
}

static uint32_t queue_accesses(KlyQueue q) {
    return q == KLY_QUEUE_GRAPHICS ? ~0u : (uint32_t)KLY_RHI_ACCESS_COMPUTE_QUEUE_MASK;
}

/* Applies access `a` by compiled pass `ci` on queue `q`; appends a barrier
 * when needed and records cross-queue waits. */
static void access(KlyRenderGraph *g, RgState *s, const RgResource *r, uint32_t res, uint32_t a, uint32_t ci,
                   KlyQueue q, uint32_t wait_first, uint32_t alias_before) {
    bool first = !s->touched;
    s->touched = true;
    KlyLayout nl = r->is_texture ? kly_access_layout(a) : KLY_LAYOUT_UNDEFINED;
    bool transition = r->is_texture && nl != s->layout;
    bool writes = kly_rhi_access_writes(a);
    uint32_t any_pending = 0;
    for (uint32_t k = 0; k < KLY_QUEUE_COUNT; k++) any_pending |= s->pending[k];
    /* `synced` is about the writer's queue only: a read on another queue
     * needs its own semaphore wait, whatever was synchronised there. */
    bool cross = s->write_pass != RG_NO_PASS && s->write_queue != q;
    bool raw = (a & KLY_RHI_ACCESS_READ_MASK) && s->last_write &&
               (cross ? !(s->waited & (1u << q)) : (a & ~s->synced) != 0);
    bool hazard_w = (writes || transition) && (s->last_write || any_pending);
    /* Transient contents are undefined at first use; so is aliased memory. */
    bool discard = first && !r->imported;
    if (r->imported && first && r->initial == KLY_RHI_ACCESS_NONE) discard = true;

    /* Cross-queue dependencies become semaphore waits. */
    if ((raw || hazard_w) && s->write_pass != RG_NO_PASS && s->write_queue != q) add_wait(g, wait_first, s->write_pass);
    if (hazard_w) {
        for (uint32_t k = 0; k < KLY_QUEUE_COUNT; k++) {
            if (k != q) add_wait(g, wait_first, s->reader_pass[k]);
        }
    }
    uint32_t same_write = s->write_queue == q || s->write_pass == RG_NO_PASS ? s->last_write : 0;
    uint32_t mask = queue_accesses(q);
    /* Transient memory is reused by later frames once their slot's fence has
     * been waited on. Order the first write after earlier writes explicitly
     * as well, so the dependency doesn't rest on host-side waits alone
     * (synchronization validation can't always see those). */
    uint32_t prior_frames = discard && !r->imported && writes ? (KLY_RHI_ACCESS_WRITE_MASK & mask) : 0;
    alias_before |= prior_frames;
    if (transition || hazard_w || (discard && alias_before)) {
        KlyRgBarrier b = {
            .is_texture = r->is_texture,
            .resource = res,
            /* Reads since the last write already chain after it (their own
             * barrier), so a write-after-read only waits for the reads. */
            .before = ((s->pending[q] ? s->pending[q] : same_write) & mask) | (alias_before & mask),
            .after = a,
            .old_layout = discard ? KLY_LAYOUT_UNDEFINED : s->layout,
            .new_layout = nl,
            .discard = discard,
        };
        if (!r->is_texture) b.old_layout = b.new_layout = KLY_LAYOUT_UNDEFINED;
        kly_vec_push(&g->barriers, b);
        s->last_write = a;
        s->write_pass = ci;
        s->write_queue = q;
        state_reset_reads(s);
        s->synced = a;
        s->waited = 0;
        if (!writes) {
            s->pending[q] = a;
            s->reader_pass[q] = ci;
        }
    } else if (raw) {
        /* Reads after a write on another queue only need the semaphore. */
        if (same_write & mask) kly_vec_push(&g->barriers, ((KlyRgBarrier){
            .is_texture = r->is_texture,
            .resource = res,
            .before = same_write & mask,
            .after = a,
            .old_layout = r->is_texture ? s->layout : KLY_LAYOUT_UNDEFINED,
            .new_layout = r->is_texture ? nl : KLY_LAYOUT_UNDEFINED,
        }));
        if (cross) s->waited |= 1u << q;
        else s->synced |= a;
        s->pending[q] |= a;
        s->reader_pass[q] = ci;
    } else if (writes) {
        /* First write of a transient buffer: nothing to wait for. */
        s->last_write = a;
        s->write_pass = ci;
        s->write_queue = q;
        state_reset_reads(s);
        s->synced = a;
        s->waited = 0;
    } else {
        s->pending[q] |= a;
        s->reader_pass[q] = ci;
    }
    s->layout = r->is_texture ? nl : KLY_LAYOUT_UNDEFINED;
}

bool kly_rg_compile(KlyRenderGraph *g, const KlyRgCompileDesc *desc) {
    KlyRgCompileDesc cd = desc ? *desc : (KlyRgCompileDesc){ 0 };
    kly_vec_clear(&g->order);
    kly_vec_clear(&g->barriers);
    kly_vec_clear(&g->waits);
    kly_vec_clear(&g->final_barriers);
    kly_vec_clear(&g->heaps);
    kly_vec_foreach(RgResource, r, &g->resources) {
        kly_vec_clear(&r->alias_preds);
        r->used = false;
        r->placement = (KlyRgPlacement){ .heap = UINT32_MAX, .first_pass = RG_NO_PASS, .last_pass = 0 };
    }
    /* Validate queues. */
    for (uint32_t i = 0; i < g->passes.len; i++) {
        RgPass *p = &g->passes.data[i];
        p->run_queue = cd.async_compute ? p->queue : KLY_QUEUE_GRAPHICS;
        p->compiled = RG_NO_PASS;
    }
    for (uint32_t i = 0; i < g->uses.len; i++) {
        const RgUse *u = &g->uses.data[i];
        const RgPass *p = &g->passes.data[u->pass];
        if (p->queue != KLY_QUEUE_GRAPHICS && (u->access & ~(uint32_t)KLY_RHI_ACCESS_COMPUTE_QUEUE_MASK)) {
            kly_log_error("rg: pass '%s' on a non-graphics queue uses '%s' with graphics-only access",
                          p->name, g->resources.data[u->res - 1].name);
            return false;
        }
    }
    cull(g);
    /* Order: declaration order of the surviving passes. */
    for (uint32_t i = 0; i < g->passes.len; i++) {
        RgPass *p = &g->passes.data[i];
        if (p->culled) continue;
        p->compiled = g->order.len;
        RgCompiledPass *cp = kly_vec_push_zero(&g->order);
        cp->pub.pass = (KlyRgPass){ i + 1 };
        cp->pub.name = p->name;
        cp->pub.queue = p->run_queue;
    }
    /* Lifetimes and usage. */
    for (uint32_t i = 0; i < g->uses.len; i++) {
        const RgUse *u = &g->uses.data[i];
        const RgPass *p = &g->passes.data[u->pass];
        if (p->culled) continue;
        RgResource *r = &g->resources.data[u->res - 1];
        r->used = true;
        r->placement.first_pass = KLY_MIN(r->placement.first_pass, p->compiled);
        r->placement.last_pass = KLY_MAX(r->placement.last_pass, p->compiled);
        r->placement.usage |= r->is_texture ? texture_usage(u->access) : buffer_usage(u->access);
    }
    place(g, &cd);

    /* Barriers, pass by pass. Several uses of one resource in a pass merge. */
    uint32_t nres = g->resources.len;
    RgState *st = KLY_NEW_ARRAY(RgState, nres ? nres : 1);
    for (uint32_t i = 0; i < nres; i++) state_init(&st[i], &g->resources.data[i]);
    uint32_t *merged = KLY_NEW_ARRAY(uint32_t, nres ? nres : 1);
    uint32_t *touched = KLY_NEW_ARRAY(uint32_t, g->uses.len ? g->uses.len : 1);
    UseIndex by_pass = use_index(g, false);
    for (uint32_t ci = 0; ci < g->order.len; ci++) {
        RgCompiledPass *cp = &g->order.data[ci];
        uint32_t pi = cp->pub.pass.id - 1;
        cp->barrier_first = g->barriers.len;
        cp->wait_first = g->waits.len;
        /* the pass's resources, in index order */
        uint32_t nt = 0;
        for (uint32_t i = by_pass.first[pi]; i < by_pass.first[pi + 1]; i++) {
            const RgUse *u = &g->uses.data[by_pass.idx[i]];
            if (!merged[u->res - 1]) touched[nt++] = u->res - 1;
            merged[u->res - 1] |= u->access;
        }
        for (uint32_t a = 1; a < nt; a++) /* few per pass: insertion sort */
            for (uint32_t b = a; b > 0 && touched[b - 1] > touched[b]; b--) {
                uint32_t t = touched[b];
                touched[b] = touched[b - 1];
                touched[b - 1] = t;
            }
        for (uint32_t ti = 0; ti < nt; ti++) {
            uint32_t ri = touched[ti];
            RgResource *r = &g->resources.data[ri];
            uint32_t alias_before = 0;
            if (!st[ri].touched) {
                for (uint32_t k = 0; k < r->alias_preds.len; k++) {
                    uint32_t pr = r->alias_preds.data[k] - 1;
                    RgState *ps = &st[pr];
                    alias_before |= ps->last_write;
                    for (uint32_t q = 0; q < KLY_QUEUE_COUNT; q++) {
                        alias_before |= ps->pending[q];
                        if (q != cp->pub.queue) add_wait(g, cp->wait_first, ps->reader_pass[q]);
                    }
                    if (ps->write_queue != cp->pub.queue) add_wait(g, cp->wait_first, ps->write_pass);
                }
            }
            access(g, &st[ri], r, ri + 1, merged[ri], ci, cp->pub.queue, cp->wait_first, alias_before);
        }
        for (uint32_t ti = 0; ti < nt; ti++) merged[touched[ti]] = 0;
        cp->pub.barrier_count = g->barriers.len - cp->barrier_first;
        cp->pub.wait_count = g->waits.len - cp->wait_first;
    }
    /* Final transitions of imports, recorded on the graphics queue after
     * every other queue's work. */
    for (uint32_t ri = 0; ri < nres; ri++) {
        RgResource *r = &g->resources.data[ri];
        if (!r->imported || r->final == KLY_RHI_ACCESS_NONE) continue;
        RgState *s = &st[ri];
        KlyLayout nl = r->is_texture ? kly_access_layout(r->final) : KLY_LAYOUT_UNDEFINED;
        bool need = (r->is_texture && nl != s->layout) || kly_rhi_access_writes(r->final) ||
                    (s->last_write && (r->final & ~s->synced));
        if (!s->touched && !(r->is_texture && nl != s->layout)) continue;
        if (!need) continue;
        uint32_t gfx_pend = s->pending[KLY_QUEUE_GRAPHICS];
        uint32_t same = s->write_queue == KLY_QUEUE_GRAPHICS ? s->last_write : 0;
        kly_vec_push(&g->final_barriers, ((KlyRgBarrier){
            .is_texture = r->is_texture,
            .resource = ri + 1,
            .before = gfx_pend ? gfx_pend : same,
            .after = r->final,
            .old_layout = r->is_texture ? s->layout : KLY_LAYOUT_UNDEFINED,
            .new_layout = nl,
        }));
    }
    kly_free(merged);
    kly_free(touched);
    use_index_free(&by_pass);
    kly_free(st);
    /* Publish pointers (vectors are final now). */
    for (uint32_t ci = 0; ci < g->order.len; ci++) {
        RgCompiledPass *cp = &g->order.data[ci];
        cp->pub.barriers = cp->pub.barrier_count ? &g->barriers.data[cp->barrier_first] : NULL;
        cp->pub.waits = cp->pub.wait_count ? &g->waits.data[cp->wait_first] : NULL;
        for (uint32_t w = 0; w < cp->pub.wait_count; w++) g->order.data[cp->pub.waits[w]].pub.signals = true;
    }
    g->compiled = true;
    return true;
}

/* ---- Queries ----------------------------------------------------------------------------- */

uint32_t kly_rg_compiled_count(const KlyRenderGraph *g) { return g->order.len; }

const KlyRgCompiledPass *kly_rg_compiled(const KlyRenderGraph *g, uint32_t i) {
    return i < g->order.len ? &g->order.data[i].pub : NULL;
}

const KlyRgBarrier *kly_rg_final_barriers(const KlyRenderGraph *g, uint32_t *count) {
    *count = g->final_barriers.len;
    return g->final_barriers.data;
}

bool kly_rg_pass_culled(const KlyRenderGraph *g, KlyRgPass p) {
    RgPass *rp = pass_get((KlyRenderGraph *)g, p);
    return !rp || rp->culled;
}

KlyRgPlacement kly_rg_texture_placement(const KlyRenderGraph *g, KlyRgTexture t) {
    RgResource *r = rg_res((KlyRenderGraph *)g, t.id);
    return r ? r->placement : (KlyRgPlacement){ .heap = UINT32_MAX };
}

KlyRgPlacement kly_rg_buffer_placement(const KlyRenderGraph *g, KlyRgBuffer b) {
    RgResource *r = rg_res((KlyRenderGraph *)g, b.id);
    return r ? r->placement : (KlyRgPlacement){ .heap = UINT32_MAX };
}

uint32_t kly_rg_heap_count(const KlyRenderGraph *g) { return g->heaps.len; }
uint64_t kly_rg_heap_size(const KlyRenderGraph *g, uint32_t h) { return h < g->heaps.len ? g->heaps.data[h].size : 0; }
uint64_t kly_rg_unaliased_size(const KlyRenderGraph *g) { return g->unaliased; }
