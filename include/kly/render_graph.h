/* Klytotech — render graph.
 *
 * A frame is described as passes that declare how they use resources; the
 * graph then works out everything implicit:
 *
 *   build    kly_rg_texture / kly_rg_import_texture, kly_rg_add_pass,
 *            kly_rg_use_* / kly_rg_color / kly_rg_depth
 *   compile  kly_rg_compile: culls passes whose results nobody consumes,
 *            computes barriers (access + layout transitions), cross-queue
 *            waits for async compute, and places transient resources in
 *            shared memory by lifetime (aliasing).
 *   execute  kly_rg_execute (RHI backend): allocates transient memory,
 *            records and submits the passes.
 *
 * Compilation is pure (no GPU), so barriers, culling and aliasing are
 * unit-tested directly. Passes keep their declaration order; a pass may only
 * consume what earlier passes produced, so declaration order is a valid
 * topological order and the compiled order is deterministic.
 *
 * Culling roots: passes marked with kly_rg_side_effect, and passes that write
 * an imported resource (imports are visible outside the graph).
 *
 * Subgraphs: kly_rg_push_scope / kly_rg_pop_scope prefix names ("portal0/
 * depth"), so one view-building function can be instantiated per view
 * (portal views, world-shift sources) without name clashes. Unused views are
 * culled like any other pass.
 *
 * The graph is rebuilt every frame (kly_rg_reset keeps its allocations).
 * Execution caches transient memory and resources per frame slot. */
#ifndef KLY_RENDER_GRAPH_H
#define KLY_RENDER_GRAPH_H

#include "rhi.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyRenderGraph KlyRenderGraph;
typedef struct KlyRgContext KlyRgContext;

typedef struct KlyRgTexture { uint32_t id; } KlyRgTexture; /* 0 = none */
typedef struct KlyRgBuffer { uint32_t id; } KlyRgBuffer;
typedef struct KlyRgPass { uint32_t id; } KlyRgPass;

typedef struct KlyRgTextureDesc {
    KlyTextureType type;
    KlyFormat format;
    uint32_t width, height;
    uint32_t depth_or_layers; /* 0 = 1 */
    uint32_t mip_levels;      /* 0 = 1 */
} KlyRgTextureDesc;

typedef struct KlyRgBufferDesc {
    uint64_t size;
} KlyRgBufferDesc;

/* Records the pass's commands. Attachments declared with kly_rg_color /
 * kly_rg_depth are already bound (rendering begun, viewport set). */
typedef void (*KlyRgExecFn)(KlyCmd *cmd, const KlyRgContext *ctx, const void *data);

/* rhi may be NULL for graphs that are only compiled (tests, tools). */
KlyRenderGraph *kly_rg_create(KlyRhi *rhi);
void kly_rg_destroy(KlyRenderGraph *g);
void kly_rg_reset(KlyRenderGraph *g);
/* Work outside the graph that its passes read (texture uploads on the
 * transfer queue): every submission of the graph waits for it. Cleared by
 * kly_rg_reset. */
void kly_rg_wait(KlyRenderGraph *g, KlySyncPoint point);

/* ---- Build -------------------------------------------------------------- */

KlyRgTexture kly_rg_texture(KlyRenderGraph *g, const char *name, const KlyRgTextureDesc *desc);
KlyRgBuffer kly_rg_buffer(KlyRenderGraph *g, const char *name, const KlyRgBufferDesc *desc);
/* External resources. `initial` is their access when the graph starts;
 * `final` is the access they are left in (NONE = whatever the last use was). */
KlyRgTexture kly_rg_import_texture(KlyRenderGraph *g, const char *name, KlyTexture texture,
                                   const KlyRgTextureDesc *desc, uint32_t initial, uint32_t final);
KlyRgBuffer kly_rg_import_buffer(KlyRenderGraph *g, const char *name, KlyBuffer buffer,
                                 uint64_t size, uint32_t initial, uint32_t final);
/* Valid until the next resource is added to the graph: copy what you need. */
const KlyRgTextureDesc *kly_rg_texture_desc(const KlyRenderGraph *g, KlyRgTexture t);

/* `data` (size bytes) is copied into the graph and handed to `fn`. */
KlyRgPass kly_rg_add_pass(KlyRenderGraph *g, const char *name, KlyQueue queue, KlyRgExecFn fn,
                          const void *data, size_t size);
void kly_rg_use_texture(KlyRenderGraph *g, KlyRgPass p, KlyRgTexture t, uint32_t access);
void kly_rg_use_buffer(KlyRenderGraph *g, KlyRgPass p, KlyRgBuffer b, uint32_t access);
/* Colour attachment `slot`. LOAD reads the previous contents. */
void kly_rg_color(KlyRenderGraph *g, KlyRgPass p, uint32_t slot, KlyRgTexture t, KlyLoadOp load,
                  const float clear[4]);
/* Depth attachment; write = false makes it read-only (depth test only). */
void kly_rg_depth(KlyRenderGraph *g, KlyRgPass p, KlyRgTexture t, KlyLoadOp load, float clear,
                  bool write);
/* Never culled (readbacks, presents, debug captures). */
void kly_rg_side_effect(KlyRenderGraph *g, KlyRgPass p);

void kly_rg_push_scope(KlyRenderGraph *g, const char *name);
void kly_rg_pop_scope(KlyRenderGraph *g);
/* Interned "scope/name" of a resource or pass, for tests and debugging. */
const char *kly_rg_texture_name(const KlyRenderGraph *g, KlyRgTexture t);
const char *kly_rg_pass_name(const KlyRenderGraph *g, KlyRgPass p);
KlyRgPass kly_rg_find_pass(const KlyRenderGraph *g, const char *full_name);

/* ---- Compile --------------------------------------------------------------- */

typedef struct KlyRgMemoryReq {
    uint64_t size, alignment;
    uint32_t type_bits; /* resources only share a heap when their bits intersect */
} KlyRgMemoryReq;

/* Memory requirements of a transient resource with the given usage
 * (KlyTextureUsage / KlyBufferUsage); exactly one of tex / buf is set. */
typedef KlyRgMemoryReq (*KlyRgMemoryFn)(void *user, const KlyRgTextureDesc *tex,
                                        const KlyRgBufferDesc *buf, uint32_t usage);

typedef struct KlyRgCompileDesc {
    bool async_compute;    /* false: compute passes run on the graphics queue */
    bool disable_aliasing; /* every transient gets its own memory */
    KlyRgMemoryFn memory;  /* NULL = tightly packed estimate */
    void *memory_user;
} KlyRgCompileDesc;

/* NULL desc = defaults. Returns false (logged) for invalid graphs. */
bool kly_rg_compile(KlyRenderGraph *g, const KlyRgCompileDesc *desc);

typedef struct KlyRgBarrier {
    bool is_texture;
    uint32_t resource; /* KlyRgTexture.id or KlyRgBuffer.id */
    uint32_t before, after; /* KlyRhiAccess; before is limited to what this queue can wait on */
    KlyLayout old_layout, new_layout;
    bool discard; /* contents undefined: first use of a transient or of aliased memory */
} KlyRgBarrier;

typedef struct KlyRgCompiledPass {
    KlyRgPass pass;
    const char *name;
    KlyQueue queue;
    const KlyRgBarrier *barriers; /* before the pass */
    uint32_t barrier_count;
    const uint32_t *waits;        /* compiled indices of passes on other queues */
    uint32_t wait_count;
    bool signals;                 /* another queue waits for this pass */
} KlyRgCompiledPass;

uint32_t kly_rg_compiled_count(const KlyRenderGraph *g);
const KlyRgCompiledPass *kly_rg_compiled(const KlyRenderGraph *g, uint32_t index);
/* Barriers after the last pass (imports to their final access). */
const KlyRgBarrier *kly_rg_final_barriers(const KlyRenderGraph *g, uint32_t *count);
bool kly_rg_pass_culled(const KlyRenderGraph *g, KlyRgPass p);

typedef struct KlyRgPlacement {
    uint32_t heap;   /* index into the heap list; UINT32_MAX for imports / unused */
    uint64_t offset, size;
    uint32_t first_pass, last_pass; /* lifetime in compiled indices */
    uint32_t usage;  /* KlyTextureUsage / KlyBufferUsage gathered from accesses */
} KlyRgPlacement;

KlyRgPlacement kly_rg_texture_placement(const KlyRenderGraph *g, KlyRgTexture t);
KlyRgPlacement kly_rg_buffer_placement(const KlyRenderGraph *g, KlyRgBuffer b);
uint32_t kly_rg_heap_count(const KlyRenderGraph *g);
uint64_t kly_rg_heap_size(const KlyRenderGraph *g, uint32_t heap);
/* Sum of all transient sizes: what memory would cost without aliasing. */
uint64_t kly_rg_unaliased_size(const KlyRenderGraph *g);

/* ---- Execute ----------------------------------------------------------------- */

/* Compiles if needed, then records and submits every pass inside the current
 * frame (between kly_rhi_frame_begin/end). Returns the graphics-queue sync
 * point of the last submission. */
KlySyncPoint kly_rg_execute(KlyRenderGraph *g);

KlyTexture kly_rg_get_texture(const KlyRgContext *ctx, KlyRgTexture t);
KlyBuffer kly_rg_get_buffer(const KlyRgContext *ctx, KlyRgBuffer b);
KlyRhi *kly_rg_rhi(const KlyRgContext *ctx);

KLY_EXTERN_C_END

#endif
