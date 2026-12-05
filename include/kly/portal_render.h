/* Klytotech — portal rendering.
 *
 * Each frame the renderer plans the visible portal views, then adds them to
 * the render graph as subgraphs and composites the portal surfaces into the
 * view that sees them. It reads only the KlyPortalSurface snapshot
 * (kly_portal_surfaces, portal_types.h): it sits above the renderer while
 * portal.h is simulation, and ecs.h cannot be mixed with rhi.h. Per frame:
 *
 *   1. Linked portal faces in the camera's world whose front faces the
 *      camera are frustum-culled and sorted by screen area (largest first,
 *      ties by GUID); occlusion is left to the composite's depth test.
 *   2. Each visible portal requests a view from the budget (recursion depth
 *      and views per frame, render.portal.*). Requests go breadth first, so
 *      the outermost and largest portals win. Past the budget a portal
 *      shows its previous frame's image if it rendered last frame, else the
 *      fallback colour.
 *   3. A rendered view uses a virtual camera (the camera moved by the link
 *      transform) with an oblique near plane on the exit portal, and a
 *      projection cropped to the portal's screen rectangle so it renders
 *      into a pooled target of that size (64 px buckets, half resolution in
 *      reduced quality). The scene callback supplies the destination
 *      world's zones, lighting and clear colour, so a portal into another
 *      world looks like that world. Portals seen inside a portal view are
 *      handled the same way inside that view.
 *   4. The view is copied into its pooled target (kept for previous-frame
 *      reuse), then the portal face is drawn into the parent view with depth
 *      testing, sampling the target in screen space. With the camera closer
 *      to the plane than its near distance, the face becomes a thin box open
 *      towards the camera and extruded behind the plane (inside the wall),
 *      so the near plane, now beyond the face, never cuts the portal open.
 *      The portal face submesh itself (KLY_SUBMESH_PORTAL) must not be drawn
 *      into the depth buffer by the zone geometry.
 *
 * Quality: render.portal.quality (full / reduced), recursion_depth,
 * views_per_frame and resolution_scale, with KlyPortal.quality overriding
 * per portal. Reduced views render at half resolution and set `reduced` in
 * the scene request so the caller can skip ambient occlusion, volumetrics,
 * motion blur and depth of field and reuse the main shadow cascades.
 *
 * Presentation only: nothing here changes simulation state. No allocation
 * in steady state (plan buffers, pool slots and targets are reused). */
#ifndef KLY_PORTAL_RENDER_H
#define KLY_PORTAL_RENDER_H

#include "portal_types.h"
#include "render.h"
#include "render_view.h"
#include "settings.h"

KLY_EXTERN_C_BEGIN

/* Views planned per frame (rendered, reused or fallback). */
#define KLY_PORTAL_MAX_PLAN 64u

typedef struct KlyPortalRenderer KlyPortalRenderer;

/* The camera looking at the scene: a pose relative to a zone anchor of a
 * world (looking down -Z), its projection and target size. */
typedef struct KlyPortalCamera {
    KlyWorld *world;
    KlyIVec3 anchor;
    KlyVec3 pos;
    KlyQuat rot;
    KlyMat4 proj;
    float near_m;                 /* near plane distance, for extrusion; 0 = 0.1 */
    uint32_t width, height;
    /* Temporal upscaling: the main view's motion vectors, which the portals'
     * composites overwrite with the motion seen through them (their views'
     * own depth, last frame's camera = prev_view_proj, the main view's
     * KlyViewOutputs.prev_view_proj); 0 = none. Portal views are drawn
     * linear (KLY_VIEW_LINEAR) when the main colour is linear HDR. */
    KlyRgTexture velocity;
    KlyMat4 prev_view_proj;
} KlyPortalCamera;

/* What the scene callback is asked to describe: a world seen from a camera
 * at camera_local relative to camera_cell's minimum corner (the local
 * offset may leave the cell). Fill zones (offsets from
 * kly_render_zone_offset), clear colour, lighting and cull flags; view,
 * projection and size are set by the portal renderer afterwards. Zones
 * must stay valid until the call that asked returns. */
typedef struct KlyPortalSceneRequest {
    KlyWorld *world;
    KlyIVec3 camera_cell;
    KlyVec3 camera_local;
    bool reduced;
    uint32_t depth;               /* 1 = seen through one portal */
    uint64_t portal;              /* GUID of the portal looked through */
} KlyPortalSceneRequest;

typedef bool (*KlyPortalSceneFn)(void *user, const KlyPortalSceneRequest *req, KlyRenderView *view);

typedef struct KlyPortalRendererDesc {
    KlyPortalSceneFn scene;
    void *user;
    KlyVec4 fallback_color;       /* all zero = dark grey */
    float clip_offset;            /* oblique plane pushed behind the exit; 0 = 0.01 m */
    /* Used until kly_portal_renderer_apply_settings. */
    uint32_t max_depth;           /* 0 = 2 */
    uint32_t max_views;           /* 0 = 6 */
    float resolution_scale;       /* 0 = 1 */
    bool reduced;
} KlyPortalRendererDesc;

KlyPortalRenderer *kly_portal_renderer_create(KlyRhi *rhi, KlyRenderer *r, const KlyPortalRendererDesc *desc);
/* Releases pipelines and pooled targets (deferred by the RHI). */
void kly_portal_renderer_destroy(KlyPortalRenderer *pr);
/* Reads the applied render.portal.* settings (call when they change or
 * once per frame). */
void kly_portal_renderer_apply_settings(KlyPortalRenderer *pr, const KlySettings *s);

/* ---- planning (CPU only) ---- */

typedef struct KlyPortalView {
    uint64_t key;                 /* kly_portal_view_key path */
    uint64_t portal;              /* GUID of the portal surface */
    uint32_t parent;              /* index of the view it is seen in; UINT32_MAX = the camera */
    uint32_t depth;               /* 1 = seen directly */
    KlyPortalDecision decision;
    KlyScreenRect rect;           /* in the parent's target, pixels */
    float area;
    bool extruded;                /* camera within the near distance: drawn as a box */
    bool reduced;
    float scale;                  /* target pixels per parent pixel */
    int32_t origin[2];            /* rect origin used by the target (whole pixels) */
    uint32_t width, height;       /* target size (bucketed) */
    /* The virtual camera (RENDER views): destination world and pose, view
     * and projection (oblique, cropped to the target). */
    KlyWorld *world;
    KlyIVec3 cell;
    KlyVec3 cam_local;
    KlyQuat cam_rot;
    KlyMat4 view, proj;
    KlyVec4 clip_corners[8];      /* surface in the parent's clip space */
} KlyPortalView;

/* Begins a frame (budget and pool) and plans every portal view for this
 * camera. `surfaces` must be sorted by GUID (kly_portal_surfaces is).
 * Returns the number of views; kly_portal_render calls it. */
uint32_t kly_portal_plan(KlyPortalRenderer *pr, const KlyPortalSurface *surfaces, uint32_t count,
                         const KlyPortalCamera *cam);
const KlyPortalView *kly_portal_planned(const KlyPortalRenderer *pr, uint32_t *count);

/* ---- rendering ---- */

/* Plans, renders every portal view into its target and composites the
 * portal surfaces into `color` (tested against `depth`), the camera's view
 * outputs from kly_render_add_view. Returns `color` (written in place). */
KlyRgTexture kly_portal_render(KlyRenderGraph *g, KlyPortalRenderer *pr, const KlyPortalSurface *surfaces,
                               uint32_t count, const KlyPortalCamera *cam, KlyRgTexture color, KlyRgTexture depth);

typedef struct KlyPortalRenderStats {
    uint32_t planned, rendered, previous_frame, fallback, extruded, targets;
} KlyPortalRenderStats;
KlyPortalRenderStats kly_portal_render_stats(const KlyPortalRenderer *pr);

KLY_EXTERN_C_END

#endif
