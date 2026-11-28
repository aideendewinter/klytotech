/* Klytotech — portals: linking, traversal and streaming inputs.
 *
 * A portal is a mesh with one face marked as the portal surface (the
 * importer stores the face's plane, outward normal and an oriented
 * rectangle; see KlyCookedPortal in assets.h). Linking two portals shows
 * each one's view through the other and lets entities pass through, across
 * zones and worlds alike. Rendering lives in portal_render.h and only sees
 * the KlyPortalSurface snapshot (portal_types.h), so this header stays free
 * of GPU types. Key rules:
 *
 * - Frames. A portal frame is a rigid transform in its zone's local space
 *   whose local -Z is the outward normal (the "front") and +Y the
 *   rectangle's up axis, centred on the rectangle (the convention of
 *   render_view.h). The link transform maps the source frame to the
 *   destination frame turned 180 degrees about +Y, so entering A's front
 *   exits B's front. It maps source-zone-local space to destination-zone-
 *   local space and is recomputed whenever either portal moves.
 * - Links. Bidirectional by default; a one-way link (window, security
 *   camera) renders on the source only and never allows traversal. Each
 *   portal takes part in at most one link. Links within one world are
 *   stored as "portal" nodes in that world's extras (the .kworld file),
 *   links between worlds in the project's link extras (links.klinks). Each
 *   link holds a LOD portal edge between the two portals' zones (source to
 *   destination only for one-way links), so the graph knows about it while
 *   the portals themselves are unloaded.
 * - Ghost bodies. While a traveller with a physics body is partly through
 *   a portal (its bounds straddle the plane inside the rectangle), a
 *   kinematic ghost of its body follows it on the far side at the link
 *   transform, so the part poking through collides there (one way: the
 *   ghost pushes, nothing pushes back). Meanwhile body and ghost are on
 *   KLY_LAYER_PORTAL_PASSING, which doesn't collide with
 *   KLY_LAYER_PORTAL_FRAME, the layer the system puts portal entities'
 *   own bodies (the wall around each portal) on, in every world it uses.
 *   The ghost changes sides when the centre crosses and goes when the
 *   object leaves the plane, restoring the body's layer. The runtime also
 *   draws it (kly_portal_ghost_view): the object cut at the plane, and the
 *   part through drawn at the link transform on the far side. Ghosts are
 *   updated in entity GUID order at the end of kly_portal_step.
 * - Traversal (centre crossing). Once per physics step an entity's
 *   centre is swept from its previous to its current position and tested,
 *   in the portal's frame at the start and end of the step (so moving
 *   portals work), against the plane: crossing from front to back inside
 *   the rectangle moves it through. Grazing the plane, crossing outside the
 *   rectangle or from back to front does nothing. Position, rotation,
 *   linear and angular velocity are transformed; a cross-world crossing
 *   updates (InWorld, w) / (InZone, z) and moves the physics body to the
 *   destination world; entities attached with (KlyAttachedTo, e) (cameras,
 *   held items) move in the same step. Crossings are applied in entity GUID
 *   order (then entity id); an entity crosses at most one portal per step,
 *   the earliest along its sweep (ties by portal GUID).
 * - Streaming. A destination zone is promoted to Full while its source
 *   portal is within 32 m of a focus, or faces the camera with a projected
 *   size above a threshold; otherwise the portal edge keeps it at LOD.
 * - Determinism. Everything here is a function of ECS state, link state and
 *   the call sequence: portals and links are processed in GUID order, never
 *   by pointer or in hash order. No wall clock, no allocation in steady
 *   state (buffers are reused).
 *
 * Requirements: the project must have an ECS (KlyProjectDesc.ecs). Portals
 * and travellers carry KlyTransform (zone-local) and (InZone, zone). */
#ifndef KLY_PORTAL_H
#define KLY_PORTAL_H

#include "ecs.h"
#include "math.h"
#include "physics.h"
#include "portal_types.h"
#include "stream.h"
#include "world.h"

KLY_EXTERN_C_BEGIN

/* Physics layers the portal system uses (game user layers 14 and 15). */
#define KLY_LAYER_PORTAL_FRAME (KLY_LAYER_USER + 8)
#define KLY_LAYER_PORTAL_PASSING (KLY_LAYER_USER + 9)

/* ---- components ------------------------------------------------------------ */

/* The portal surface. `guid` is the stable portal GUID used by links (0 =
 * use the entity's GUID). The face rectangle (portal-local, i.e. mesh space
 * scaled by the entity's transform) is a cache resolved from mesh + face
 * (KlyPortalSystemDesc.resolve_face) or set with kly_portal_set_face; the
 * link fields mirror the link registry. Both are transient. */
#define KLY_PORTAL_FIELDS(F)                                       \
    F(uint64_t, mesh, KLY_ASSET_REF)                               \
    F(uint32_t, face, KLY_NONE)                                    \
    F(uint64_t, guid, KLY_READ_ONLY)                               \
    F(uint32_t, quality, KLY_NONE)                                 \
    F(KlyVec4, plane, KLY_TRANSIENT KLY_HIDDEN)                    \
    F(KlyVec3, center, KLY_TRANSIENT KLY_HIDDEN)                   \
    F(KlyVec3, right, KLY_TRANSIENT KLY_HIDDEN)                    \
    F(KlyVec3, up, KLY_TRANSIENT KLY_HIDDEN)                       \
    F(KlyVec2, half_extents, KLY_TRANSIENT KLY_HIDDEN)             \
    F(bool, face_ready, KLY_TRANSIENT KLY_HIDDEN)                  \
    F(uint64_t, link, KLY_TRANSIENT KLY_READ_ONLY)                 \
    F(uint32_t, link_flags, KLY_TRANSIENT KLY_READ_ONLY)
KLY_COMPONENT(KlyPortal, KLY_PORTAL_FIELDS)

/* Makes an entity able to pass through portals. Velocities are for movers
 * without a physics body (bodies carry their own and are transformed by the
 * transfer). The previous position (local to the zone anchored at
 * prev_anchor in the world whose GUID is prev_world; 0 = not yet seen) is
 * simulation state used by the sweep. */
#define KLY_PORTAL_TRAVELLER_FIELDS(F)                             \
    F(KlyVec3, linear_velocity, KLY_UNITS("m/s"))                  \
    F(KlyVec3, angular_velocity, KLY_UNITS("rad/s"))               \
    F(KlyVec3, prev_pos, KLY_HIDDEN)                               \
    F(KlyIVec3, prev_anchor, KLY_HIDDEN)                           \
    F(uint64_t, prev_world, KLY_HIDDEN)                            \
    F(uint64_t, last_portal, KLY_READ_ONLY)                        \
    F(uint32_t, crossings, KLY_READ_ONLY)
KLY_COMPONENT(KlyPortalTraveller, KLY_PORTAL_TRAVELLER_FIELDS)

/* (KlyAttachedTo, parent): exclusive relationship. Attached entities
 * (cameras, held items, followers) are carried when the parent goes through
 * a portal or a world shift, in the same step. Attachment chains are
 * followed up to KLY_PORTAL_MAX_ATTACH_DEPTH levels. */
KLY_TAG(KlyAttachedTo)
#define KLY_PORTAL_MAX_ATTACH_DEPTH 4u

/* Forgets a traveller's previous position: code that teleports an entity
 * calls it so the sweep does not treat the jump as motion. */
void kly_portal_traveller_reset(KlyEcs *ecs, KlyEntity e);

/* Registers KlyPortal, KlyPortalTraveller and KlyAttachedTo (idempotent). */
void kly_portal_register(KlyEcs *ecs);

/* ---- faces and rigid transforms ---------------------------------------------- */

/* A portal face in portal-local space: right x up = normal. */
typedef struct KlyPortalFace {
    KlyVec3 center, right, up, normal;
    KlyVec2 half_extents;
} KlyPortalFace;

/* From the importer's record (assets.h; not included here because its
 * material flags clash with render.h's in files that need both). */
struct KlyCookedPortal;
KlyPortalFace kly_portal_face_from_cooked(const struct KlyCookedPortal *p);
/* Stores the face cache directly (procedural portals, tests). */
void kly_portal_set_face(KlyEcs *ecs, KlyEntity e, const KlyPortalFace *face);
/* Resolver for KlyPortalSystemDesc.resolve_face that maps the model's
 * cooked file from an asset database (user = KlyAssetDb *). */
bool kly_portal_resolve_face_assets(void *user, KlyAssetRef mesh, uint32_t face, KlyPortalFace *out);

/* Frame of a face on an entity with the given zone-local transform (scale
 * is folded into the extents; the pose stays rigid). */
KlyPortalFrame kly_portal_frame_from(KlyTransform entity, const KlyPortalFace *face);
/* Swept centre test of the segment p0 -> p1, both in the portal zone's local
 * space, against the portal at the start (f0) and end (f1) of the step.
 * True when the point goes from in front of the plane (or on it) to
 * strictly behind it, inside the rectangle at the crossing; *t is the
 * fraction along the step. */
bool kly_portal_sweep(const KlyPortalFrame *f0, const KlyPortalFrame *f1, KlyVec3 p0, KlyVec3 p1, float *t);

/* ---- the portal system ------------------------------------------------------------ */

typedef struct KlyPortalSystem KlyPortalSystem;

/* One crossing (reported after it was applied). */
typedef struct KlyPortalCrossing {
    KlyEntity entity;
    uint64_t portal, exit;            /* source and destination portal GUIDs */
    KlyWorld *from_world, *to_world;
    KlyZoneKey from_zone, to_zone;
    KlyPortalXf xf;                   /* from-zone-local -> to-zone-local */
    float t;                          /* fraction of the step at the crossing */
} KlyPortalCrossing;

typedef struct KlyPortalSystemDesc {
    KlyProject *project;              /* required, with an ECS */
    /* Physics binding of a world (NULL = none: entities move without bodies). */
    KlyPhysicsEcs *(*physics)(void *user, KlyWorld *w);
    /* Face of a mesh asset, for portals whose cache is empty. */
    bool (*resolve_face)(void *user, KlyAssetRef mesh, uint32_t face, KlyPortalFace *out);
    /* Called after each crossing (and each relocation), in application
     * order, so game code can transform state of its own (character
     * controllers, AI targets). */
    void (*on_cross)(void *user, const KlyPortalCrossing *c);
    void *user;
    float promote_distance_m;         /* streaming: 0 = 32 m */
    float promote_screen_fraction;    /* projected height / screen height; 0 = 0.1 */
} KlyPortalSystemDesc;

/* Reads every link from the project's and worlds' extras and adds their
 * portal edges. Returns NULL (logged) without a project ECS. */
KlyPortalSystem *kly_portal_system_create(const KlyPortalSystemDesc *desc);
/* Removes the portal edges this system added. */
void kly_portal_system_destroy(KlyPortalSystem *sys);
KlyProject *kly_portal_system_project(const KlyPortalSystem *sys);

/* ---- links ---- */

typedef struct KlyPortalLink {
    uint64_t a, b;                    /* portal GUIDs; a is the source of a one-way link */
    KlyZoneKey zone_a, zone_b;        /* zones holding the portals (keep edges while unloaded) */
    uint32_t flags;                   /* KLY_PORTAL_ONE_WAY */
} KlyPortalLink;

/* Links two loaded portals (any zones, any worlds). Fails if either is
 * already linked, they are the same portal, or a portal has no GUID/zone. */
bool kly_portal_link(KlyPortalSystem *sys, KlyEntity a, KlyEntity b, uint32_t flags);
/* Same by GUIDs and zone keys (portals need not be loaded). */
bool kly_portal_link_guids(KlyPortalSystem *sys, const KlyPortalLink *link);
/* Removes the link holding this portal. */
bool kly_portal_unlink(KlyPortalSystem *sys, uint64_t portal_guid);
/* Links sorted by (a, b). */
uint32_t kly_portal_link_count(const KlyPortalSystem *sys);
KlyPortalLink kly_portal_link_at(const KlyPortalSystem *sys, uint32_t i);
bool kly_portal_find_link(const KlyPortalSystem *sys, uint64_t portal_guid, KlyPortalLink *out);
/* Drops every link and re-reads them from the files' extras (after a
 * project reload). */
void kly_portal_reload_links(KlyPortalSystem *sys);
/* The stable GUID of a portal entity (KlyPortal.guid, else entity GUID). */
uint64_t kly_portal_guid(const KlyEcs *ecs, KlyEntity e);

/* ---- per tick ---- */

/* Refreshes the portal table from the ECS: entity lookup by GUID, faces,
 * frames and link transforms, and moves a link's edges when a portal
 * changed zone. kly_portal_step calls it; call it directly where portals
 * must be current without a physics step (editor, rendering). */
void kly_portal_sync(KlyPortalSystem *sys);

/* Once per physics step, after the step has moved bodies (PhysicsSync) and
 * before zone membership updates: sync, swept traversal of every
 * KlyPortalTraveller, then the current frames become next step's previous
 * frames. Returns the number of crossings. */
uint32_t kly_portal_step(KlyPortalSystem *sys);
/* Crossings of the last step in application order (valid until the next). */
const KlyPortalCrossing *kly_portal_crossings(const KlyPortalSystem *sys, uint32_t *count);

/* A focus for streaming (one per world view): the focus position and,
 * optionally, a camera for the screen-size test. Positions are zone-local. */
typedef struct KlyPortalFocus {
    KlyWorld *world;
    KlyZoneRef zone;                  /* zone the positions are relative to */
    KlyVec3 focus;
    bool has_camera;
    KlyVec3 camera;
    KlyQuat camera_rot;               /* looks down -Z */
    float fov_y_rad;                  /* 0 = 60 degrees */
} KlyPortalFocus;

/* Destination zones to promote (sorted by key, unique); returns the total
 * and copies up to cap. Pure function of the portal table and the foci. */
uint32_t kly_portal_promoted_zones(KlyPortalSystem *sys, const KlyPortalFocus *foci, uint32_t count,
                                   KlyZoneKey *out, uint32_t cap);
/* Computes the promoted zones and feeds them to the streamer
 * (kly_stream_set_portal_zones). Call once per tick before kly_stream_tick. */
uint32_t kly_portal_update_streaming(KlyPortalSystem *sys, KlyStreamer *s, const KlyPortalFocus *foci,
                                     uint32_t count);

/* ---- queries ---- */

/* State of a loaded, linked portal after the last sync. */
typedef struct KlyPortalInfo {
    KlyEntity entity;
    uint64_t guid, partner;
    KlyWorld *world;
    KlyZoneRef zone;
    KlyPortalFrame frame;             /* zone-local, current */
    uint32_t flags;                   /* KLY_PORTAL_ONE_WAY / KLY_PORTAL_SOURCE */
    uint32_t quality;                 /* KlyPortalQuality */
    bool active;                      /* both ends loaded with a face: renders */
    KlyPortalXf link;                 /* this zone -> partner's zone (valid when active) */
} KlyPortalInfo;

/* Active portals (both ends loaded with a face) as the renderer needs them,
 * sorted by GUID; rebuilt by every sync. Pass to kly_portal_render. */
const KlyPortalSurface *kly_portal_surfaces(const KlyPortalSystem *sys, uint32_t *count);

/* Loaded portals that are part of a link, sorted by GUID. */
uint32_t kly_portal_count(const KlyPortalSystem *sys);
const KlyPortalInfo *kly_portal_at(const KlyPortalSystem *sys, uint32_t i);
const KlyPortalInfo *kly_portal_find(const KlyPortalSystem *sys, uint64_t guid);

/* Moves an entity to another zone (of any world) applying xf (current-
 * zone-local -> to_zone-local) to its transform, traveller velocities and
 * physics body, updating (InZone) / (InWorld), and, with carry, every
 * entity attached to it. World shifts use this. Reported to on_cross with
 * portal = exit = 0. */
bool kly_portal_relocate(KlyPortalSystem *sys, KlyEntity e, KlyWorld *to_world, KlyZoneRef to_zone,
                         KlyPortalXf xf, bool carry);

/* Zone and world of an entity through (InZone, z): false if it has none. */
bool kly_portal_entity_zone(const KlyPortalSystem *sys, KlyEntity e, KlyWorld **world, KlyZoneRef *zone);

/* Ghost bodies of travellers partly through a portal (see the top). */
uint32_t kly_portal_ghost_count(const KlyPortalSystem *sys);
/* The ghost of e, if it has one: the world and body it lives in. */
bool kly_portal_ghost(const KlyPortalSystem *sys, KlyEntity e, KlyWorld **world, KlyBodyId *body);
/* Drawing a ghost (the part of a traveller poking through, shown on the
 * far side): its exit world and zone, the link from the entity's zone to
 * the exit zone, and the clip planes (zone-local, kept where
 * dot(xyz, p) + w >= 0) of the original (near_plane, in the entity's zone:
 * the part still on the entrance's front) and of the copy (far_plane, in
 * the exit zone: the part already through), and the portal it pokes
 * through. False when e has no ghost. */
typedef struct KlyPortalGhostView {
    uint64_t portal; /* the entrance portal's GUID */
    KlyWorld *world;
    KlyZoneRef zone;
    KlyPortalXf xf;
    KlyVec4 near_plane, far_plane;
} KlyPortalGhostView;
bool kly_portal_ghost_view(const KlyPortalSystem *sys, KlyEntity e, KlyPortalGhostView *out);
/* Destroys every ghost and restores the bodies' layers. Call before the
 * physics worlds go away (kly_portal_system_destroy leaves ghost bodies to
 * their worlds). */
void kly_portal_ghosts_clear(KlyPortalSystem *sys);

/* Saves. A ghost body's key (KlyBodyDesc.key) is its traveller's body key
 * combined with the entrance portal's GUID, so the exit world's saved
 * physics state names it; what the portal system knows of each ghost is a
 * record, saved by the caller (the runtime's chunk). Records come in ghost
 * order (the order ghosts go when several stop straddling at once), only
 * for travellers with a GUID and a keyed body. */
typedef struct KlyPortalGhostRecord {
    uint64_t entity_guid;     /* the traveller */
    uint64_t portal;          /* entrance portal GUID */
    KlyWorld *world;          /* exit world: its physics holds the ghost body */
    uint32_t saved_layer;     /* the traveller's body layer before it started passing */
    KlyZoneRef exit_zone;     /* drawing (kly_portal_ghost_view) */
    KlyPortalXf xf;
    KlyVec4 plane;
} KlyPortalGhostRecord;
uint32_t kly_portal_ghost_records(const KlyPortalSystem *sys, KlyPortalGhostRecord *out, uint32_t cap);
/* A load restoring the exit worlds' physics states, once the travellers'
 * bodies are made again and before the restores finish: makes each saved
 * ghost again (it takes its saved id; the finish gives it its state), so
 * the next portal step moves it on exactly as the run that saved would
 * have. Ghosts whose traveller, body or exit world isn't there, or whose
 * world doesn't expect them, are left to that step (made fresh). Existing
 * ghosts are dropped first. Returns how many were made. */
uint32_t kly_portal_ghosts_restore(KlyPortalSystem *sys, const KlyPortalGhostRecord *records, uint32_t count);
/* Each portal's frame at the last step (what the next step sweeps a moving
 * portal from), in its zone of then: saved with the game, so a load (fresh,
 * or over a running game whose portals were elsewhere) sweeps from the
 * same frames. kly_portal_restore_prev_frames replaces what the next step
 * carries over: portals not listed start without a previous frame. */
typedef struct KlyPortalPrevFrame {
    uint64_t portal;
    KlyWorld *world;
    KlyIVec3 anchor;          /* its zone's anchor */
    KlyPortalFrame frame;
} KlyPortalPrevFrame;
uint32_t kly_portal_prev_frames(const KlyPortalSystem *sys, KlyPortalPrevFrame *out, uint32_t cap);
void kly_portal_restore_prev_frames(KlyPortalSystem *sys, const KlyPortalPrevFrame *frames, uint32_t count);

KLY_EXTERN_C_END

#endif
