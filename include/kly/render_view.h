/* Klytotech — view math: camera-relative offsets, portal virtual cameras,
 * oblique near planes, portal view budgets and pooled portal targets.
 *
 * Conventions follow math.h: right-handed, column vectors, projection with
 * depth [0, 1] and Y flipped for Vulkan. A "view" matrix maps world (or
 * camera-relative) space to view space, where the camera looks down -Z.
 *
 * The portal module drives these; the renderer only consumes the resulting
 * view/projection pairs (one render_add_view per portal view). */
#ifndef KLY_RENDER_VIEW_H
#define KLY_RENDER_VIEW_H

#include "math.h"
#include "mem.h"

KLY_EXTERN_C_BEGIN

/* ---- Camera-relative rendering ---------------------------------------------
 * Positions are a cell coordinate plus a float offset inside the cell. The
 * offset of a zone's origin (its anchor cell's minimum corner) from the
 * camera is computed in integers and doubles and only then rounded to
 * float, so it is exact for nearby zones however far from the world origin
 * the camera is. */
KlyVec3 kly_render_zone_offset(KlyIVec3 zone_anchor, KlyIVec3 camera_cell, KlyVec3 camera_local,
                               KlyDVec3 cell_size);

/* ---- Portals --------------------------------------------------------------- */

/* Maps the source portal's frame to the destination's, turned 180 degrees
 * about the portal's up axis (local +Y): entering A's front exits B's front.
 * Portal frames are world matrices whose local -Z is the outward normal. */
KlyMat4 kly_portal_link_transform(KlyMat4 src_portal, KlyMat4 dst_portal);
/* View matrix of the virtual camera: the main camera moved by the link. */
KlyMat4 kly_portal_virtual_view(KlyMat4 view, KlyMat4 link);
/* A world-space plane in view space, as (n.x, n.y, n.z, d) with dot(n,p)+d = 0. */
KlyVec4 kly_plane_to_view(KlyPlane world_plane, KlyMat4 view);
/* Lengyel's oblique near plane for depth [0, 1]: replaces the near plane of
 * `proj` with `clip_plane` (view space, normal pointing into the visible
 * half-space, i.e. away from the camera). The far plane becomes the one
 * through the frustum corner opposite the plane, so depth stays in [0, 1]. */
KlyMat4 kly_projection_oblique(KlyMat4 proj, KlyVec4 clip_plane);
/* Virtual view + oblique projection for looking through a portal: the near
 * plane is the destination portal's plane (outward normal = dst -Z axis),
 * pushed `offset` metres away to avoid z-fighting with the surface. */
void kly_portal_view(KlyMat4 view, KlyMat4 proj, KlyMat4 src_portal, KlyMat4 dst_portal, float offset,
                     KlyMat4 *out_view, KlyMat4 *out_proj);

typedef struct KlyScreenRect { float x0, y0, x1, y1; } KlyScreenRect;

/* Screen rectangle (pixels) covered by a planar polygon. Conservatively the
 * whole screen when the polygon crosses the camera plane; false when it is
 * entirely behind the camera or off screen. */
bool kly_portal_screen_rect(KlyMat4 view_proj, const KlyVec3 *corners, uint32_t count, uint32_t width,
                            uint32_t height, KlyScreenRect *out);

/* ---- Portal view budget --------------------------------------------------------
 * Limits recursion (depth: 1 = portals seen directly) and views per frame.
 * Past the limit a portal reuses its previous frame's image if it rendered
 * then, otherwise it shows its fallback material. Requests are made in
 * priority order (largest screen area first), so results are deterministic. */

typedef enum KlyPortalDecision {
    KLY_PORTAL_RENDER,
    KLY_PORTAL_PREVIOUS_FRAME,
    KLY_PORTAL_FALLBACK,
} KlyPortalDecision;

typedef struct KlyPortalBudget {
    uint32_t max_depth;  /* default 2 */
    uint32_t max_views;  /* default 6 */
    uint32_t views_used;
    uint64_t frame;
    KlyMap rendered;     /* view key -> last frame it rendered */
} KlyPortalBudget;

void kly_portal_budget_init(KlyPortalBudget *b, uint32_t max_depth, uint32_t max_views);
void kly_portal_budget_free(KlyPortalBudget *b);
void kly_portal_budget_begin_frame(KlyPortalBudget *b);
KlyPortalDecision kly_portal_budget_request(KlyPortalBudget *b, uint64_t view_key, uint32_t depth);
/* Key of a view reached through `portal_guid` from the view `parent_key`
 * (0 for the main camera): distinct for every recursion path. */
uint64_t kly_portal_view_key(uint64_t parent_key, uint64_t portal_guid);

/* ---- Pooled portal targets ---------------------------------------------------------
 * Render targets sized to the portal's screen rectangle, bucketed to 64 px
 * so small size changes reuse targets. A view key keeps its slot while it
 * keeps rendering, so last frame's image is there for PREVIOUS_FRAME. The
 * pool tracks slots only; the renderer owns one texture per slot. */

typedef struct KlyPortalSlot {
    uint64_t key;
    uint32_t width, height; /* bucketed */
    uint64_t last_frame;
    bool alive;
} KlyPortalSlot;

typedef struct KlyPortalPool {
    KlyVec(KlyPortalSlot) slots;
    uint64_t frame;
} KlyPortalPool;

void kly_portal_pool_free(KlyPortalPool *p);
void kly_portal_pool_begin_frame(KlyPortalPool *p);
/* Slot for this view this frame. *out_new = the slot needs a (new) texture
 * of slots[i].width x height; *out_has_previous = it holds this key's image
 * from the previous frame. */
uint32_t kly_portal_pool_acquire(KlyPortalPool *p, uint64_t key, uint32_t width, uint32_t height,
                                 bool *out_new, bool *out_has_previous);
/* Slot holding the key's previous image, or UINT32_MAX. */
uint32_t kly_portal_pool_find(const KlyPortalPool *p, uint64_t key);

KLY_EXTERN_C_END

#endif
