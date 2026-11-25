/* Render graph internals shared by render_graph.c (build + compile) and the
 * backend executor (vulkan/vk_graph.c). */
#ifndef KLY_RG_INTERNAL_H
#define KLY_RG_INTERNAL_H

#include "kly/mem.h"
#include "kly/render_graph.h"

#define RG_MAX_SCOPE_DEPTH 8u
#define RG_NO_PASS UINT32_MAX

typedef struct RgUse {
    uint32_t pass;
    uint32_t res;
    uint32_t access;
} RgUse;

typedef struct RgAttachment {
    uint32_t res; /* 0 = unused */
    KlyLoadOp load;
    float clear[4];
    bool write; /* depth only */
} RgAttachment;

typedef struct RgPass {
    const char *name;
    KlyQueue queue;     /* as declared */
    KlyQueue run_queue; /* after compile (compute may fall back to graphics) */
    KlyRgExecFn fn;
    void *data;
    RgAttachment colors[KLY_MAX_COLOR_TARGETS];
    uint32_t color_count;
    RgAttachment depth;
    bool side_effect;
    bool culled;
    uint32_t compiled; /* compiled index, RG_NO_PASS if culled */
} RgPass;

typedef struct RgResource {
    const char *name;
    bool is_texture;
    bool imported;
    KlyRgTextureDesc tex;
    uint64_t size; /* buffers */
    KlyTexture ext_tex;
    KlyBuffer ext_buf;
    uint32_t initial, final;
    /* compile results */
    KlyRgPlacement placement;
    KlyRgMemoryReq req;
    bool used;
    KlyVec(uint32_t) alias_preds; /* resources whose memory this one reuses */
} RgResource;

typedef struct RgCompiledPass {
    KlyRgCompiledPass pub;
    uint32_t barrier_first, wait_first;
} RgCompiledPass;

typedef struct RgHeap {
    uint64_t size;
    uint64_t alignment;
    uint32_t type_bits;
    bool textures;
} RgHeap;

/* Backend execution cache (owned by the executor; freed through this hook). */
typedef struct RgBackend RgBackend;

struct KlyRenderGraph {
    KlyRhi *rhi;
    KlyArena arena; /* pass data, reset per frame */
    KlyVec(RgPass) passes;
    KlyVec(RgResource) resources; /* index = id - 1 */
    KlyVec(RgUse) uses;
    const char *scopes[RG_MAX_SCOPE_DEPTH];
    uint32_t scope_depth;
    /* compile output */
    bool compiled;
    KlyVec(RgCompiledPass) order;
    KlyVec(KlyRgBarrier) barriers;
    KlyVec(uint32_t) waits;
    KlyVec(KlyRgBarrier) final_barriers;
    KlyVec(RgHeap) heaps;
    uint64_t unaliased;
    KlySyncPoint external_waits[KLY_QUEUE_COUNT]; /* kly_rg_wait, per queue */
    RgBackend *backend;
};

static inline RgResource *rg_res(KlyRenderGraph *g, uint32_t id) {
    return (id && id <= g->resources.len) ? &g->resources.data[id - 1] : NULL;
}

/* Implemented by the backend. */
void rg_backend_destroy(KlyRenderGraph *g);

#endif
