/* Klytotech — editor tool math: snapping, gizmo picking and drags.
 *
 * Pure functions (no editor state), shared by the viewport tools and by
 * extensions' viewport tools, and tested directly.
 *
 * Snapping modes:
 *  - grid: positions round to a unit (the world's default unit, or a
 *    per-tool override), rotations to an increment in degrees, scales to a
 *    step;
 *  - object snapping against other objects' boxes (unit cubes under a
 *    transform): vertex (nearest corner), edge (nearest point on an edge),
 *    face (nearest point on a face, with its normal), pivot (the object's
 *    origin), each within a search radius;
 *  - surface alignment: a dropped object's up axis turned to a face normal.
 *
 * Coordinates are whatever space the caller works in (the editor uses the
 * active zone's local space). */
#ifndef KLY_EDITOR_TOOLS_H
#define KLY_EDITOR_TOOLS_H

#include "base.h"
#include "math.h"

KLY_EXTERN_C_BEGIN

typedef enum KlySnapObject {
    KLY_SNAP_OBJECT_NONE,
    KLY_SNAP_OBJECT_VERTEX,
    KLY_SNAP_OBJECT_EDGE,
    KLY_SNAP_OBJECT_FACE,
    KLY_SNAP_OBJECT_PIVOT,
} KlySnapObject;
const char *kly_snap_object_name(KlySnapObject m);

float kly_snap_value(float v, float unit);          /* unit <= 0: unchanged */
KlyVec3 kly_snap_grid(KlyVec3 p, float unit);
float kly_snap_angle(float radians, float step_deg);
/* Effective grid unit: the tool's override when > 0, else the world's. */
static inline float kly_snap_unit(float world_unit, float tool_unit) { return tool_unit > 0 ? tool_unit : world_unit; }

typedef struct KlySnapHit {
    KlyVec3 point;
    KlyVec3 normal;      /* face snapping: outward face normal; else 0 */
    uint32_t target;     /* index of the target snapped to */
    float distance;
} KlySnapHit;

/* Snaps p to the nearest feature of the targets (unit cubes [-0.5, 0.5]^3
 * under each matrix) within radius. False when nothing is in range. */
bool kly_snap_object(KlySnapObject mode, KlyVec3 p, const KlyMat4 *targets, uint32_t count, float radius,
                     KlySnapHit *out);
/* Rotation that keeps `current`'s heading but turns its +Y to normal. */
KlyQuat kly_snap_align_to_normal(KlyQuat current, KlyVec3 normal);

/* ---- gizmo geometry ---- */

/* Ray against an AABB (slab test); *t = entry distance (0 if inside). */
bool kly_ray_aabb(KlyVec3 origin, KlyVec3 dir, KlyAabb box, float *t);
/* Ray against a unit cube under a transform. */
bool kly_ray_box(KlyVec3 origin, KlyVec3 dir, KlyMat4 box, float *t);
bool kly_ray_plane(KlyVec3 origin, KlyVec3 dir, KlyVec3 plane_point, KlyVec3 plane_normal, float *t);
/* Parameter s of the point on the axis line (axis_origin + s * axis_dir)
 * closest to the ray. False when the ray is parallel to the axis. */
bool kly_ray_axis_closest(KlyVec3 origin, KlyVec3 dir, KlyVec3 axis_origin, KlyVec3 axis_dir, float *s);
/* Distance from a 2D point to a segment (screen-space gizmo picking). */
float kly_point_segment_distance(KlyVec2 p, KlyVec2 a, KlyVec2 b);

KLY_EXTERN_C_END

#endif
