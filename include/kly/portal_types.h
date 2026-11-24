/* Klytotech — portal data shared by simulation (portal.h) and rendering
 * (portal_render.h): rigid transforms, portal frames and the per-frame
 * surface snapshot. Math types only, so it can be included next to the
 * RHI and renderer headers (which cannot be mixed with ecs.h: both define
 * KlyAccess).
 *
 * Frame convention (as in render_view.h): a portal frame is a rigid pose in
 * its zone's local space whose local -Z is the outward normal (the front)
 * and +Y the rectangle's up axis, centred on the rectangle. */
#ifndef KLY_PORTAL_TYPES_H
#define KLY_PORTAL_TYPES_H

#include "math.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyWorld KlyWorld;

typedef enum KlyPortalQuality {
    KLY_PORTAL_QUALITY_DEFAULT, /* follow render.portal.quality */
    KLY_PORTAL_QUALITY_FULL,    /* always full (a story moment) */
    KLY_PORTAL_QUALITY_REDUCED, /* always reduced */
} KlyPortalQuality;

/* Portal flags (KlyPortal.link_flags, KlyPortalInfo.flags, KlyPortalSurface.flags). */
enum {
    KLY_PORTAL_LINKED = 1u << 0,
    KLY_PORTAL_ONE_WAY = 1u << 1, /* link flag and portal flag: the link is one-way */
    KLY_PORTAL_SOURCE = 1u << 2,  /* this portal shows its partner (both ends of a two-way link) */
};

/* Rigid transform p' = rot * p + pos. */
typedef struct KlyPortalXf {
    KlyQuat rot;
    KlyVec3 pos;
} KlyPortalXf;

static inline KlyPortalXf kly_portal_xf_identity(void) { return (KlyPortalXf){ kly_quat_identity(), { 0, 0, 0 } }; }
static inline KlyVec3 kly_portal_xf_point(KlyPortalXf x, KlyVec3 p) {
    return kly_v3_add(kly_quat_rotate(x.rot, p), x.pos);
}
static inline KlyVec3 kly_portal_xf_dir(KlyPortalXf x, KlyVec3 d) { return kly_quat_rotate(x.rot, d); }
/* a after b: (a * b)(p) = a(b(p)). */
KlyPortalXf kly_portal_xf_mul(KlyPortalXf a, KlyPortalXf b);
KlyPortalXf kly_portal_xf_inverse(KlyPortalXf x);
KlyMat4 kly_portal_xf_matrix(KlyPortalXf x);

/* A portal frame: rigid pose and the rectangle's half extents. */
typedef struct KlyPortalFrame {
    KlyPortalXf pose;
    KlyVec2 half_extents;
} KlyPortalFrame;

/* Source frame to destination frame turned 180 degrees about +Y: entering
 * the source's front exits the destination's front. */
KlyPortalXf kly_portal_link_xf(KlyPortalXf src, KlyPortalXf dst);

/* One end of an active link (both portals loaded with faces), as rendering
 * sees it. `world` is opaque here (world.h). */
typedef struct KlyPortalSurface {
    uint64_t guid, partner;
    KlyWorld *world;
    KlyIVec3 anchor;              /* zone anchor the frame is local to */
    KlyIVec3 cell_size;           /* the world's cell size (for rebasing) */
    KlyPortalFrame frame;
    KlyPortalXf link;             /* this zone -> partner's zone */
    uint32_t flags;               /* KLY_PORTAL_* */
    uint32_t quality;             /* KlyPortalQuality */
} KlyPortalSurface;

/* Offset to add to a position local to the zone anchored at `from` to make
 * it local to `to` (same world), computed in integers and doubles, rounded
 * once to float. */
static inline KlyVec3 kly_portal_rebase(KlyIVec3 cell_size, KlyIVec3 from, KlyIVec3 to) {
    return kly_v3((float)((double)((int64_t)from.x - to.x) * cell_size.x),
                  (float)((double)((int64_t)from.y - to.y) * cell_size.y),
                  (float)((double)((int64_t)from.z - to.z) * cell_size.z));
}

KLY_EXTERN_C_END

#endif
