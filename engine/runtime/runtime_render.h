/* Klytotech runtime — the bridge to the renderer.
 *
 * rhi.h and ecs.h both define KlyAccess, so the files that talk to the GPU
 * (runtime_render.c) never include the ECS. Everything crosses this header
 * as plain data: static mesh instances in zone space, cooked batches and
 * HLOD meshes (CPU, any thread), GPU zones and frames (main thread). */
#ifndef KLY_RUNTIME_RENDER_H
#define KLY_RUNTIME_RENDER_H

#include "kly/assets.h"
#include "kly/math.h"
#include "kly/platform.h"

typedef struct KlyRhi KlyRhi;
typedef struct KlyRenderer KlyRenderer;
typedef struct KlyRenderGraph KlyRenderGraph;

typedef struct RtRender RtRender;
typedef struct RtBatch RtBatch;      /* cooked zone (or HLOD) geometry and materials */
typedef struct RtHlodMesh RtHlodMesh; /* one baked HLOD level of a node */
typedef struct RtGpuZone RtGpuZone;  /* an uploaded batch */

/* Mesh `mesh` of the model asset `model`, placed in zone (or node) space. */
typedef struct RtStaticInstance {
    uint64_t model;
    uint32_t mesh;
    KlyMat4 transform;
    uint64_t entity_guid;    /* 0 for tiles */
} RtStaticInstance;
typedef KlyVec(RtStaticInstance) RtInstanceVec;

/* Cooked models are mapped from `assets` (may be NULL) at creation; with a
 * window, frames can also be presented to it. NULL (logged) when there is
 * no Vulkan device. */
RtRender *rt_render_create(KlyAssetDb *assets, KlyWindow *window);
void rt_render_destroy(RtRender *r);
KlyRhi *rt_render_rhi(const RtRender *r);
KlyRenderer *rt_render_renderer(const RtRender *r);

/* ---- any thread (the model library is immutable after creation) ---- */

bool rt_render_has_model(const RtRender *r, uint64_t model);
/* NULL when nothing in the list has geometry. */
RtBatch *rt_render_cook(const RtRender *r, const RtStaticInstance *inst, uint32_t count);
size_t rt_render_batch_bytes(const RtBatch *b);
void rt_render_batch_free(RtBatch *b);

/* Level 0 from instances (node space), or a parent from its children's
 * meshes moved by offsets[i] into the parent's space. seed is the stream's
 * bake seed (simplification is deterministic either way). NULL = empty. */
RtHlodMesh *rt_render_hlod_bake(const RtRender *r, const RtStaticInstance *inst, uint32_t count);
RtHlodMesh *rt_render_hlod_bake_parent(const RtRender *r, RtHlodMesh *const *children, const KlyVec3 *offsets,
                                       uint32_t count);
RtBatch *rt_render_hlod_batch(const RtRender *r, const RtHlodMesh *m);
float rt_render_hlod_error(const RtHlodMesh *m);
void rt_render_hlod_free(RtHlodMesh *m);

/* ---- main thread ---- */

RtGpuZone *rt_render_upload(RtRender *r, const RtBatch *b);
void rt_render_gpu_free(RtRender *r, RtGpuZone *z);

typedef struct RtDrawZone {
    RtGpuZone *zone;
    KlyIVec3 origin_cell;    /* cell whose minimum corner is the batch's origin */
} RtDrawZone;

typedef void (*RtViewsHook)(void *user, KlyRenderGraph *g);

typedef struct RtFrame {
    KlyMat4 view, proj;      /* camera-relative */
    KlyIVec3 camera_cell;
    KlyVec3 camera_local;
    KlyDVec3 cell_size;
    const RtDrawZone *zones;
    uint32_t zone_count;
    uint32_t width, height;
    KlyVec4 clear_color;
    RtViewsHook hook;        /* portal / shift views, added before the main view */
    void *hook_user;
} RtFrame;

/* Renders into an offscreen RGBA8 target and copies the pixels to rgba. */
bool rt_render_offscreen(RtRender *r, const RtFrame *f, uint8_t *rgba);
bool rt_render_attach_window(RtRender *r, KlyWindow *window);
bool rt_render_present(RtRender *r, const RtFrame *f);

#endif
