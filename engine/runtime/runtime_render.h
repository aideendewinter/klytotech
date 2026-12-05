/* Klytotech runtime — the bridge to the renderer.
 *
 * The GPU side (runtime_render.c) stays apart from the simulation: it
 * never sees the ECS. Everything crosses this header as plain data: static
 * mesh instances in zone space, cooked batches and HLOD meshes (CPU, any
 * thread), GPU zones and frames (main thread). Geometry, materials and
 * textures come from the renderer's asset library (kly/render_assets.h),
 * which the editor uses too. */
#ifndef KLY_RUNTIME_RENDER_H
#define KLY_RUNTIME_RENDER_H

#include "kly/assets.h"
#include "kly/math.h"
#include "kly/render_assets.h"
#include "kly/platform.h"
#include "kly/portal_types.h"
#include "kly/settings.h"
#include "kly/shift_fx.h"
#include "kly/water_types.h"

typedef struct KlyRhi KlyRhi;
typedef struct KlyRenderer KlyRenderer;
typedef struct KlyRenderGraph KlyRenderGraph;
typedef struct KlyTerrain KlyTerrain;
typedef struct KlyUiRenderer KlyUiRenderer;
typedef struct KlyUiDraw KlyUiDraw;

typedef struct RtRender RtRender;
typedef KlySceneBatch RtBatch;     /* cooked zone (or HLOD) geometry and materials */
typedef KlySceneHlod RtHlodMesh;   /* one baked HLOD level of a node */
typedef struct RtGpuZone RtGpuZone; /* an uploaded batch */

/* Mesh `mesh` of the model asset `model`, placed in zone (or node) space. */
typedef KlySceneInstance RtStaticInstance;
typedef KlyVec(RtStaticInstance) RtInstanceVec;

/* Cooked models are mapped from `assets` (may be NULL) at creation; with a
 * window, frames can also be presented to it. NULL (logged) when there is
 * no Vulkan device. */
RtRender *rt_render_create(KlyAssetDb *assets, KlyWindow *window);
void rt_render_destroy(RtRender *r);
KlyRhi *rt_render_rhi(const RtRender *r);
KlyRenderer *rt_render_renderer(const RtRender *r);
/* Main thread: re-reads cooked shader graphs and materials and swaps the
 * pipelines of graphs whose code changed (hot reload). Material parameter
 * changes reach zones uploaded afterwards. */
void rt_render_materials_reload(RtRender *r);
/* The asset library (materials for skinned meshes and characters). */
KlySceneAssets *rt_render_scene(const RtRender *r);
/* Rebuilds an uploaded zone's shader-graph materials (parameter blocks)
 * from the library, after rt_render_materials_reload. */
void rt_render_zone_refresh(RtRender *r, RtGpuZone *z);
/* Whether an uploaded zone's geometry is on the GPU yet (async uploads). */
bool rt_render_zone_resident(const RtGpuZone *z);
/* Blocks until every zone uploaded so far is on the GPU. */
void rt_render_wait_resident(RtRender *r);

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
/* Raw geometry baked alongside the instances (terrain, foliage): node
 * space, one colour each. */
typedef KlySceneMeshPart RtMeshPart;
RtHlodMesh *rt_render_hlod_bake_parts(const RtRender *r, const RtStaticInstance *inst, uint32_t count,
                                      const RtMeshPart *parts, uint32_t part_count);
RtHlodMesh *rt_render_hlod_bake_parent(const RtRender *r, RtHlodMesh *const *children, const KlyVec3 *offsets,
                                       uint32_t count);
RtBatch *rt_render_hlod_batch(const RtRender *r, const RtHlodMesh *m);
float rt_render_hlod_error(const RtHlodMesh *m);
/* Shader-graph triangles still to bake on the GPU (kly_scene_hlod_gpu_pending). */
bool rt_render_hlod_gpu_pending(const RtHlodMesh *m);
uint64_t rt_render_hlod_hash(const RtHlodMesh *m);
/* [main thread] The baked copy (kly_scene_hlod_bake_gpu). */
RtHlodMesh *rt_render_hlod_bake_gpu(RtRender *r, const RtHlodMesh *m);
void rt_render_hlod_free(RtHlodMesh *m);

/* ---- main thread ---- */

RtGpuZone *rt_render_upload(RtRender *r, const RtBatch *b);
/* Moves every instance of an uploaded zone to `xf` (zone space) for this
 * frame (a zone cooked from one instance at the identity). */
void rt_render_zone_move(RtGpuZone *z, KlyMat4 xf);
/* One instance of an uploaded zone: its transform (zone space) for this
 * frame and whether it is drawn. */
void rt_render_zone_set_instance(RtGpuZone *z, uint32_t instance, KlyMat4 xf, bool hidden);
/* An instance drawing nothing (its transform kept). */
void rt_render_zone_hide(RtGpuZone *z, uint32_t instance);
/* No motion for an instance this frame (kly_renderer_zone_cut_motion). */
void rt_render_zone_cut_motion(RtGpuZone *z, uint32_t instance);
/* The instances cooked with an entity's GUID (kly_renderer_zone_instances_of). */
uint32_t rt_render_zone_instances_of(const RtGpuZone *z, uint64_t guid, uint32_t *out, uint32_t cap);
void rt_render_gpu_free(RtRender *r, RtGpuZone *z);

typedef struct RtDrawZone {
    KlyWorld *world;
    RtGpuZone *zone;
    KlyIVec3 origin_cell;    /* cell whose minimum corner is the batch's origin */
    /* Cross-fade coverage (KlyViewZone.fade): 0 = fully drawn. The LOD side
     * of a fade sets fade_complement. */
    float fade;
    bool fade_complement;
    /* portal ghosts: a rigid transform before the zone's placement at
     * origin_cell (KlyViewZone.placement), and a clip plane local to that
     * zone (kept where dot(xyz, p) + w >= 0) */
    bool placed, clip;
    KlyMat4 placement;
    KlyVec4 plane;
    /* Which placed copy this is, for previous placements: the portal it is
     * seen through (two copies of one zone in one world are told apart). */
    uint64_t place_slot;
    bool has_prev;           /* prev_placement: last frame's placement (motion vectors) */
    KlyMat4 prev_placement;
    /* A first-person view's own body (runtime_anim.c): how the main view
     * and the portal views of the frame draw it (RT_OWN_*). */
    uint8_t own;
} RtDrawZone;

enum {
    RT_OWN_NONE,
    RT_OWN_SHADOW,   /* the whole body: the main view only casts it, portals see it */
    RT_OWN_PORTAL,   /* the whole body: portal views only */
    RT_OWN_HEADLESS, /* the headless body: the main view only */
    RT_OWN_HEADLESS_LIT, /* the headless body, casting nothing (the whole body casts) */
};

typedef KlyVec(RtDrawZone) RtDrawZoneVec;

/* The GPU skinning pass (anim_gpu.h): instances are updated while a frame
 * is collected; their skinning runs at the start of the frame's GPU work. */
typedef struct KlySkinGpu KlySkinGpu;
KlySkinGpu *rt_render_skin(RtRender *r);

typedef void (*RtViewsHook)(void *user, KlyRenderGraph *g);

/* The lighting environment of a world this frame (world file + components):
 * fog, exposure, sky and grade as authored, and the sky's model. */
typedef struct RtEnvironment {
    KlyWorld *world;
    KlyEnvironmentDesc desc;
    KlySkyModel sky;
} RtEnvironment;

/* A KlyLight this frame: absolute position in its world (metres), the
 * light with a world-space direction (position filled per view). */
typedef struct RtLight {
    KlyWorld *world;
    uint64_t guid;
    KlyDVec3 pos;
    KlyRenderLight light;
} RtLight;

typedef struct RtProbe {
    KlyWorld *world;
    uint64_t guid;
    KlyDVec3 pos;
    uint32_t type;           /* KlyLightProbe: 0 grid, 1 reflection */
    KlyVec3 size;
    float spacing;
} RtProbe;

typedef struct RtFrame {
    KlyWorld *world;         /* the camera's world; zones of other worlds are for portal views */
    KlyQuat rot;             /* camera orientation */
    float near_m;
    KlyMat4 view, proj;      /* camera-relative */
    KlyIVec3 camera_cell;
    KlyVec3 camera_local;
    KlyDVec3 cell_size;
    const RtDrawZone *zones;
    uint32_t zone_count;
    uint32_t width, height;
    KlyVec4 clear_color;
    RtViewsHook hook;        /* extra views, added before the main view */
    void *hook_user;
    const KlyPortalSurface *portals; /* linked portal surfaces (any world) */
    uint32_t portal_count;
    const KlySettings *settings;     /* portal quality, recursion and budget */
    bool shifting;                   /* a world shift is blending: also draw blend.from */
    KlyShiftBlend blend;
    float time_s;                    /* seconds of presentation, animates film grain */
    double tick;                     /* the presented tick (fractional: between two), celestial skies */
    double tick_seconds;             /* seconds a tick */
    KlyTerrain *terrain;             /* the camera world's terrain (may be NULL) */
    KlyDVec3 camera_world;           /* camera position in that world, metres */
    const KlyWaterView *water;       /* the camera world's ocean and water volumes (NULL: none) */
    bool has_wind;                   /* the world has a wind: foliage sways with `wind` */
    KlyVec3 wind;                    /* the wind at the camera now (m/s) */
    /* The game UI, drawn by the GPU after post-processing (and after the
     * portal and world-shift composites): called while the frame is built,
     * it brings the UI's atlas pages up to date in `u` and fills `out` with
     * the frame's draw data (valid until the frame is built). False: no UI. */
    bool (*ui)(void *user, KlyUiRenderer *u, KlyUiDraw *out);
    void *ui_user;
    /* Fog and exposure of every world drawn (the camera's, portal and shift
     * destinations); a world without one has no fog. */
    const RtEnvironment *environments;
    uint32_t environment_count;
    const RtLight *lights;   /* every world's, by GUID */
    uint32_t light_count;
    const RtProbe *probes;   /* every world's light probes, by GUID */
    uint32_t probe_count;
    uint32_t probe_budget;   /* render.probes.budget: captures per frame */
    KlyRenderFocus focus;            /* the camera's depth of field (distance 0 = none) */
    float foliage_density;           /* render.foliage.density: fraction of foliage drawn */
    bool shift_simplified;           /* render.shift.quality = simplified */
} RtFrame;

/* Renders into an offscreen RGBA8 target and copies the pixels to rgba. */
bool rt_render_offscreen(RtRender *r, const RtFrame *f, uint8_t *rgba);
/* Renders into `target` (the renderer's colour format, sized like the
 * frame; see kly_runtime_render_to_texture). Blocks until the GPU is done. */
bool rt_render_to_texture(RtRender *r, const RtFrame *f, KlyTexture target, bool external, bool first_use);
bool rt_render_attach_window(RtRender *r, KlyWindow *window);
/* Destroys the swapchain (waits for the GPU): the window can go after it. */
void rt_render_detach_window(RtRender *r);
bool rt_render_present(RtRender *r, const RtFrame *f);
/* Swapchain state for kly_runtime_render_stats (false without one). */
bool rt_render_present_info(const RtRender *r, bool *vsync, bool *vsync_optional, uint32_t *width, uint32_t *height,
                            uint32_t *presented);
/* Drops the GPU copies of a terrain before it is destroyed. */
void rt_render_terrain_release(RtRender *r, const KlyTerrain *t);
/* Custom shift composites (render.h): the kly_shift module source, and
 * registering compiled SPIR-V under a name. */
const char *rt_render_shift_module(void);
bool rt_render_shift_shader(RtRender *r, const char *name, const void *spirv, size_t size);
bool rt_render_has_shift_shader(const RtRender *r, const char *name);

#endif
