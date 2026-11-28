/* Portal module internals shared by its .c files. */
#ifndef KLY_PORTAL_INTERNAL_H
#define KLY_PORTAL_INTERNAL_H

#include "kly/assets.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/portal.h"

/* A loaded portal that takes part in a link. `info` is what queries return;
 * `prev` is the frame at the previous step (moving portals). */
typedef struct PortalRec {
    KlyPortalInfo info;
    KlyPortalFrame prev;
    bool has_prev;
    bool has_face;
    uint32_t link;            /* index into links */
} PortalRec;

typedef KlyVec(PortalRec) PortalRecVec;
typedef KlyVec(KlyPortalLink) PortalLinkVec;
typedef KlyVec(KlyPortalCrossing) CrossingVec;
typedef KlyVec(KlyZoneKey) ZoneKeyVec;
typedef KlyVec(KlyPortalSurface) SurfaceVec;

/* A crossing found during the sweep, applied after iteration. */
typedef struct Candidate {
    KlyEntity entity;
    uint64_t sort_guid;
    uint32_t rec;
    float t;
    KlyPortalXf xf;           /* entity-zone-local -> destination-zone-local */
} Candidate;
typedef KlyVec(Candidate) CandidateVec;

/* An entity being moved along with its root (attachment tree). */
typedef struct Carried {
    KlyEntity entity;
    KlyPortalXf xf;           /* its zone-local -> destination-zone-local */
    KlyEntity from_zone;      /* its zone entity */
} Carried;
typedef KlyVec(Carried) CarriedVec;

/* A ghost body on the far side of a portal the entity straddles. */
typedef struct Ghost {
    KlyEntity entity;
    uint64_t portal;          /* entrance portal GUID */
    KlyWorld *world;          /* exit world */
    KlyPhysicsWorld *pw;      /* its physics world when the ghost was made */
    KlyBodyId body;
    uint32_t saved_layer;     /* the real body's layer before it started passing */
    /* drawing the far-side copy (kly_portal_ghost_view) */
    KlyZoneRef exit_zone;
    KlyPortalXf xf;           /* entity-zone-local -> exit-zone-local */
    KlyVec4 plane;            /* entity-zone-local: the near part is where dot(xyz, p) + w >= 0 */
} Ghost;
typedef KlyVec(Ghost) GhostVec;

typedef struct Straddle {
    KlyEntity entity;
    uint64_t guid;
    uint32_t rec;
    KlyPortalXf xf;           /* entity-zone-local -> exit-zone-local */
    KlyVec3 pos;
    KlyQuat rot;
} Straddle;
typedef KlyVec(Straddle) StraddleVec;

typedef struct ZoneCache {
    uint32_t zone_index;      /* zone entity index */
    KlyWorld *world;
    KlyZoneRef ref;
} ZoneCache;
typedef KlyVec(ZoneCache) ZoneCacheVec;

struct KlyPortalSystem {
    KlyPortalSystemDesc desc;
    KlyProject *project;
    KlyEcs *ecs;
    PortalLinkVec links;      /* sorted by (a, b) */
    KlyMap link_of;           /* portal guid -> link index */
    PortalRecVec recs, scratch; /* sorted by guid; scratch is the next table */
    KlyMap rec_of;            /* portal guid -> rec index */
    KlyQuery *portals, *travellers, *attached;
    CandidateVec candidates;
    CrossingVec crossings;
    CarriedVec carried;
    ZoneKeyVec promoted;
    SurfaceVec surfaces;      /* active portals for rendering, by GUID */
    ZoneCacheVec zone_cache;
    KlyMap zone_slot;         /* zone entity index -> zone_cache slot */
    bool links_dirty;         /* link extras need rewriting */
    GhostVec ghosts;          /* in creation (entity GUID) order */
    StraddleVec straddles;    /* scratch */
    KlyVec(KlyPhysicsWorld *) ghost_layered; /* worlds whose layer table we set (membership only) */
    /* kly_portal_restore_prev_frames: what the next sync carries over */
    bool prev_restored;
    KlyVec(KlyPortalPrevFrame) prev_frames;
};

/* portal.c */
void portal_links_write(KlyPortalSystem *sys);
bool portal_zone_of(KlyPortalSystem *sys, KlyEntity zone_entity, KlyWorld **world, KlyZoneRef *ref);
void portal_zone_cache_reset(KlyPortalSystem *sys);
/* Offset to add to a position local to `from` to make it local to `to`
 * (same world), rounded once to float. */
KlyVec3 portal_rebase(KlyWorld *w, KlyIVec3 from_anchor, KlyIVec3 to_anchor);
KlyPortalXf portal_xf_translate(KlyVec3 t);

/* portal_ghost.c: ghosts of straddling travellers, after the crossings. */
void portal_ghosts_update(KlyPortalSystem *sys);

/* portal_traverse.c */
bool portal_move(KlyPortalSystem *sys, KlyEntity e, KlyWorld *from_world, KlyZoneRef from_zone, KlyWorld *to_world,
                 KlyZoneRef to_zone, KlyPortalXf xf, bool carry, KlyPortalCrossing *report);

#endif
