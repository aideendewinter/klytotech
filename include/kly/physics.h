/* Klytotech — physics.
 *
 * Rigid-body simulation, collision queries and character controllers, one
 * KlyPhysicsWorld per loaded world. The backend is Jolt Physics (built with
 * its cross-platform determinism option), but nothing here exposes it.
 *
 * Key rules:
 * - One KlyPhysics per process owns the backend, the job-system binding and
 *   the shape cache. Worlds and shapes are created from it and must be
 *   destroyed before it.
 * - Worlds advance in fixed steps (60 Hz by default). Everything that changes
 *   the world between steps (body creation, rebasing, character moves) takes
 *   effect at the next step boundary or immediately, never mid-step.
 * - Determinism: the same calls in the same order give the same results,
 *   whatever the thread count. Batch creation sorts bodies by sort_key (use
 *   the entity GUID); queries and contact events come back sorted.
 * - Positions are physics-space floats relative to the world's current origin
 *   (the active zone's anchor). kly_physics_rebase moves that origin by an
 *   exact offset at the next step boundary.
 * - Body ids are dense, recycled handles: valid until the body is destroyed
 *   or transferred, never 0. They depend only on the creation order.
 * - Saves: kly_physics_world_save captures what the simulation changes
 *   (body and character state, contact caches, constraint impulses, body
 *   id allocation); a restore gives every body, character and constraint
 *   made again with the same key its saved id and state, so the restored
 *   world steps exactly like the one that saved. */
#ifndef KLY_PHYSICS_H
#define KLY_PHYSICS_H

#include "base.h"
#include "math.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyJobSystem KlyJobSystem;
typedef struct KlyPhysics KlyPhysics;
typedef struct KlyPhysicsWorld KlyPhysicsWorld;
typedef struct KlyShape KlyShape;
typedef struct KlyCharacter KlyCharacter;
typedef uint32_t KlyBodyId;

#define KLY_BODY_NONE ((KlyBodyId)0)

/* ---- context ---------------------------------------------------------- */

typedef struct KlyPhysicsDesc {
    /* Jolt jobs run on this job system; NULL steps on the calling thread.
     * Results are identical either way. */
    KlyJobSystem *jobs;
} KlyPhysicsDesc;

/* Only one KlyPhysics may exist at a time (the backend has global state). */
KlyPhysics *kly_physics_create(const KlyPhysicsDesc *desc);
void kly_physics_destroy(KlyPhysics *phys);

/* ---- layers ------------------------------------------------------------
 * Every body has an object layer. A per-world table says which layer pairs
 * collide. Layers 6..15 are free for games (they behave like DYNAMIC unless
 * listed in KlyPhysicsWorldDesc.static_user_layers). */

typedef enum KlyPhysicsLayer {
    KLY_LAYER_AUTO = 0,     /* pick from motion type / sensor flag */
    KLY_LAYER_STATIC = 1,
    KLY_LAYER_DYNAMIC = 2,
    KLY_LAYER_KINEMATIC = 3,
    KLY_LAYER_SENSOR = 4,
    KLY_LAYER_CHARACTER = 5,
    KLY_LAYER_USER = 6,
    KLY_LAYER_COUNT = 16,
} KlyPhysicsLayer;

#define KLY_LAYER_BIT(l) (1u << (l))
/* Their names (KLY_ENUM), for the editor. */
#define KLY_PHYSICS_LAYER_NAMES \
    "Auto Static Dynamic Kinematic Sensor Character User6 User7 User8 User9 User10 User11 User12 User13 User14 User15"

/* A project's layers (project.kproj's `physics-layers` node, edited in
 * Project Settings > Physics Layers): names for the game layers (6..15)
 * and the pairs of layers that don't collide on top of the world's
 * default table, applied to every world the runtime makes.
 *
 *   physics-layers {
 *       name 6 "Enemies"
 *       name 7 "Pickups"
 *       ignore "Enemies" "Pickups"     // these two layers never collide
 *   }
 *
 * The built-in layers keep their names (Static, Dynamic ...). */
#define KLY_PHYSICS_LAYER_NAME_MAX 32
typedef struct KlyPhysicsLayers {
    char names[KLY_LAYER_COUNT][KLY_PHYSICS_LAYER_NAME_MAX];
    uint16_t ignore[KLY_LAYER_COUNT];  /* bit b of ignore[a] (and a of ignore[b]): a and b never collide */
} KlyPhysicsLayers;
/* The defaults: built-in names, "User6" ... for the rest, nothing ignored. */
void kly_physics_layers_default(KlyPhysicsLayers *out);
/* Reads the node over the defaults (NULL: just the defaults); false (and
 * what it could read) when something in it is wrong. */
struct KlyKdlNode;
struct KlyKdlDoc;
bool kly_physics_layers_read(KlyPhysicsLayers *out, const struct KlyKdlNode *node);
/* Adds a `physics-layers` node under parent holding what differs from the
 * defaults; false (nothing added) when nothing does. */
bool kly_physics_layers_write(const KlyPhysicsLayers *l, struct KlyKdlDoc *doc, struct KlyKdlNode *parent);
/* A layer by name (case-sensitive; built-in and game layers), -1 if none. */
int32_t kly_physics_layers_find(const KlyPhysicsLayers *l, const char *name);
/* Whether the default table lets a and b collide (before `ignore`). */
bool kly_physics_layers_default_collide(uint32_t a, uint32_t b);

/* ---- worlds ------------------------------------------------------------ */

typedef struct KlyPhysicsWorldDesc {
    uint32_t max_bodies;              /* 0 = 65536 */
    uint32_t max_body_pairs;          /* 0 = 65536 */
    uint32_t max_contact_constraints; /* 0 = 16384 */
    uint32_t temp_allocator_bytes;    /* 0 = 16 MB, preallocated per world */
    float fixed_dt;                   /* 0 = 1/60 s */
    uint32_t collision_steps;         /* sub-steps per fixed step; 0 = 1 */
    KlyVec3 gravity;                  /* used when has_gravity, else (0, -9.81, 0) */
    bool has_gravity;
    bool report_persisted_contacts;   /* also emit KLY_CONTACT_PERSIST every step */
    uint16_t static_user_layers;      /* bit mask of user layers that never move */
} KlyPhysicsWorldDesc;

KlyPhysicsWorld *kly_physics_world_create(KlyPhysics *phys, const KlyPhysicsWorldDesc *desc);
/* Destroys every body and character still in the world. */
void kly_physics_world_destroy(KlyPhysicsWorld *world);
KlyPhysics *kly_physics_world_context(const KlyPhysicsWorld *world);

void kly_physics_world_set_gravity(KlyPhysicsWorld *world, KlyVec3 gravity);
KlyVec3 kly_physics_world_gravity(const KlyPhysicsWorld *world);
float kly_physics_world_fixed_dt(const KlyPhysicsWorld *world);

/* Collision table. Defaults: everything collides except static/static,
 * sensor/sensor, sensor/static and character/character (characters collide
 * with each other through the controller, not their inner bodies). */
void kly_physics_world_set_layers_collide(KlyPhysicsWorld *world, uint32_t a, uint32_t b, bool collide);
bool kly_physics_world_layers_collide(const KlyPhysicsWorld *world, uint32_t a, uint32_t b);

/* One fixed step: applies a pending rebase, moves characters (in creation
 * order), simulates, then publishes the step's contact events. */
void kly_physics_world_step(KlyPhysicsWorld *world);
/* Accumulates dt and runs as many fixed steps as fit; returns how many. */
uint32_t kly_physics_world_advance(KlyPhysicsWorld *world, double dt);
uint64_t kly_physics_world_step_count(const KlyPhysicsWorld *world);
uint32_t kly_physics_world_body_count(const KlyPhysicsWorld *world);
/* Rebuilds the broadphase tree; worth it after loading many bodies. */
void kly_physics_world_optimize(KlyPhysicsWorld *world);

/* Hash of every body's id, position, rotation, velocities and activity, and
 * every character's position and velocity (bit patterns, in id order). */
uint64_t kly_physics_world_state_hash(const KlyPhysicsWorld *world);

/* ---- rebasing -----------------------------------------------------------
 * Adds offset to every body and character position at the next step boundary
 * (calls accumulate). The world module passes old_anchor - new_anchor when
 * the active zone changes. With power-of-two cell sizes the offset is exactly
 * representable, so each coordinate becomes (float)((double)p + offset): one
 * correctly rounded addition, exact whenever the result is representable.
 * Rotations, velocities and contact caches are unchanged. */
void kly_physics_rebase(KlyPhysicsWorld *world, KlyDVec3 offset);
bool kly_physics_rebase_pending(const KlyPhysicsWorld *world);
/* Applies a pending rebase now. Only call it between steps; the step does it
 * itself. Positions passed in (teleports, kinematic targets) are in the new
 * frame afterwards, so the ECS push applies it before reading transforms. */
void kly_physics_world_apply_rebase(KlyPhysicsWorld *world);
/* Sum of every applied rebase offset (physics space = caller space + this). */
KlyDVec3 kly_physics_world_origin_offset(const KlyPhysicsWorld *world);

/* ---- shapes -------------------------------------------------------------
 * Shapes are immutable, reference counted and cached by content hash, so
 * creating the same shape twice returns the same object. Every create call
 * returns a new reference; release it when done (bodies keep their own). */

typedef enum KlyShapeType {
    KLY_SHAPE_SPHERE,
    KLY_SHAPE_BOX,
    KLY_SHAPE_CAPSULE,
    KLY_SHAPE_CYLINDER,
    KLY_SHAPE_CONVEX_HULL,
    KLY_SHAPE_MESH,
    KLY_SHAPE_HEIGHTFIELD,
    KLY_SHAPE_COMPOUND,
    KLY_SHAPE_TYPE_COUNT,
} KlyShapeType;

/* Heightfield sample value that leaves a hole (terrain holes). */
#define KLY_HEIGHTFIELD_HOLE 3.402823466e+38f

typedef struct KlyMeshShapeDesc {
    const KlyVec3 *vertices;
    uint32_t vertex_count;
    const uint32_t *indices; /* 3 per triangle, counter-clockwise front faces */
    uint32_t triangle_count;
} KlyMeshShapeDesc;

typedef struct KlyHeightfieldDesc {
    const float *heights;  /* samples x samples, row-major (z rows, x columns) */
    uint32_t samples;      /* per side, >= 4 (powers of two and 2^n + 1 are cheapest) */
    KlyVec3 offset;        /* local position of sample (0, 0) */
    KlyVec3 scale;         /* sample spacing in x/z, height scale in y */
} KlyHeightfieldDesc;

typedef struct KlyCompoundChild {
    const KlyShape *shape;
    KlyVec3 position;
    KlyQuat rotation;
} KlyCompoundChild;

/* Convex radius rounds box/cylinder/hull corners for robust collision; the
 * plain constructors use 0.05 m (clamped to fit small shapes). */
KlyShape *kly_physics_shape_sphere(KlyPhysics *phys, float radius);
KlyShape *kly_physics_shape_box(KlyPhysics *phys, KlyVec3 half_extents);
/* Capsules and cylinders run along Y. */
KlyShape *kly_physics_shape_capsule(KlyPhysics *phys, float half_height, float radius);
KlyShape *kly_physics_shape_cylinder(KlyPhysics *phys, float half_height, float radius);
/* A sphere, box or capsule for a query, outside the cache (so a query of
 * any size leaves nothing behind): release it when done. A capsule with no
 * height is a sphere. NULL for another type or a size that isn't > 0. */
KlyShape *kly_physics_shape_query(KlyShapeType type, KlyVec3 half_extents, float radius, float half_height);
KlyShape *kly_physics_shape_convex_hull(KlyPhysics *phys, const KlyVec3 *points, uint32_t count);
KlyShape *kly_physics_shape_mesh(KlyPhysics *phys, const KlyMeshShapeDesc *desc);
KlyShape *kly_physics_shape_heightfield(KlyPhysics *phys, const KlyHeightfieldDesc *desc);
KlyShape *kly_physics_shape_compound(KlyPhysics *phys, const KlyCompoundChild *children, uint32_t count);
/* A shape scaled per axis (cached, a new reference; NULL for a NULL shape).
 * A scale of 1 returns shape itself, retained. Every component must be > 0
 * (no mirroring). A scale the shape can't take (non-uniform on a sphere or
 * capsule, or on a compound with rotated children) becomes the closest one it
 * can. kly_physics_shape_type reports the type of the shape inside. */
KlyShape *kly_physics_shape_scaled(KlyPhysics *phys, const KlyShape *shape, KlyVec3 scale);

KlyShape *kly_physics_shape_retain(KlyShape *shape);
void kly_physics_shape_release(KlyShape *shape);
KlyShapeType kly_physics_shape_type(const KlyShape *shape);
uint64_t kly_physics_shape_hash(const KlyShape *shape);
KlyAabb kly_physics_shape_bounds(const KlyShape *shape);
float kly_physics_shape_volume(const KlyShape *shape);
/* Shapes currently held by the cache (for tests and stats). */
uint32_t kly_physics_shape_cache_count(const KlyPhysics *phys);

/* ---- bodies ------------------------------------------------------------- */

typedef enum KlyMotionType {
    KLY_MOTION_STATIC,
    KLY_MOTION_KINEMATIC,
    KLY_MOTION_DYNAMIC,
} KlyMotionType;

typedef struct KlyBodyDesc {
    const KlyShape *shape;
    KlyVec3 position;
    KlyQuat rotation;          /* all zero = identity */
    KlyVec3 linear_velocity;
    KlyVec3 angular_velocity;
    KlyMotionType motion;
    uint32_t layer;            /* KlyPhysicsLayer; AUTO by default */
    float mass;                /* 0 = from shape volume and density 1000 kg/m3 */
    float friction;
    float restitution;
    float linear_damping;
    float angular_damping;
    float gravity_factor;
    bool sensor;               /* reports contacts, never collides */
    bool allow_sleeping;
    bool continuous;           /* swept collision for fast bodies */
    bool start_asleep;
    uint64_t user_data;        /* the entity */
    uint64_t sort_key;         /* batch creation order (entity GUID) */
    uint64_t key;              /* identity across saves (0 = none), unique per world */
    /* KLY_LAYER_BIT()s of the layers this body collides with, on top of
     * the world's layer table (0 = all): a pair collides only when each
     * one's mask has the other's layer. Between bodies only; character
     * controllers and queries don't look at it. */
    uint32_t collide_mask;
} KlyBodyDesc;

/* Defaults: identity rotation, friction 0.2, damping 0.05, gravity 1,
 * sleeping allowed. */
KlyBodyDesc kly_physics_body_desc(const KlyShape *shape, KlyMotionType motion);

/* Creates and adds one body. Returns KLY_BODY_NONE when the world is full. */
KlyBodyId kly_physics_body_create(KlyPhysicsWorld *world, const KlyBodyDesc *desc);
/* Creates bodies in ascending (sort_key, input index) order and adds them in
 * one broadphase batch. out[i] receives the id for descs[i]. Returns the
 * number created (all or, if the world fills up, the first ones in order). */
uint32_t kly_physics_body_create_batch(KlyPhysicsWorld *world, const KlyBodyDesc *descs, uint32_t count,
                                       KlyBodyId *out);
void kly_physics_body_destroy(KlyPhysicsWorld *world, KlyBodyId body);
void kly_physics_body_destroy_batch(KlyPhysicsWorld *world, const KlyBodyId *bodies, uint32_t count);
bool kly_physics_body_valid(const KlyPhysicsWorld *world, KlyBodyId body);

KlyVec3 kly_physics_body_position(const KlyPhysicsWorld *world, KlyBodyId body);
KlyQuat kly_physics_body_rotation(const KlyPhysicsWorld *world, KlyBodyId body);
/* Teleports (wakes the body unless it is static). */
void kly_physics_body_set_transform(KlyPhysicsWorld *world, KlyBodyId body, KlyVec3 pos, KlyQuat rot);
/* Kinematic bodies: reach pos/rot by the end of the next step (sets velocity). */
void kly_physics_body_move_kinematic(KlyPhysicsWorld *world, KlyBodyId body, KlyVec3 pos, KlyQuat rot);

KlyVec3 kly_physics_body_linear_velocity(const KlyPhysicsWorld *world, KlyBodyId body);
KlyVec3 kly_physics_body_angular_velocity(const KlyPhysicsWorld *world, KlyBodyId body);
void kly_physics_body_set_linear_velocity(KlyPhysicsWorld *world, KlyBodyId body, KlyVec3 v);
void kly_physics_body_set_angular_velocity(KlyPhysicsWorld *world, KlyBodyId body, KlyVec3 w);
/* Forces and torques apply during the next step only. */
void kly_physics_body_add_force(KlyPhysicsWorld *world, KlyBodyId body, KlyVec3 force);
void kly_physics_body_add_force_at(KlyPhysicsWorld *world, KlyBodyId body, KlyVec3 force, KlyVec3 point);
void kly_physics_body_add_torque(KlyPhysicsWorld *world, KlyBodyId body, KlyVec3 torque);
void kly_physics_body_add_impulse(KlyPhysicsWorld *world, KlyBodyId body, KlyVec3 impulse);
void kly_physics_body_add_impulse_at(KlyPhysicsWorld *world, KlyBodyId body, KlyVec3 impulse, KlyVec3 point);
void kly_physics_body_add_angular_impulse(KlyPhysicsWorld *world, KlyBodyId body, KlyVec3 impulse);

KlyMotionType kly_physics_body_motion(const KlyPhysicsWorld *world, KlyBodyId body);
void kly_physics_body_set_motion(KlyPhysicsWorld *world, KlyBodyId body, KlyMotionType motion);
uint32_t kly_physics_body_layer(const KlyPhysicsWorld *world, KlyBodyId body);
void kly_physics_body_set_layer(KlyPhysicsWorld *world, KlyBodyId body, uint32_t layer);
float kly_physics_body_mass(const KlyPhysicsWorld *world, KlyBodyId body); /* 0 for static */
void kly_physics_body_set_friction(KlyPhysicsWorld *world, KlyBodyId body, float friction);
void kly_physics_body_set_restitution(KlyPhysicsWorld *world, KlyBodyId body, float restitution);
float kly_physics_body_friction(const KlyPhysicsWorld *world, KlyBodyId body);
float kly_physics_body_restitution(const KlyPhysicsWorld *world, KlyBodyId body);
uint64_t kly_physics_body_user_data(const KlyPhysicsWorld *world, KlyBodyId body);
/* Character contacts with the body (and a character standing on it) take
 * the new user data too. */
void kly_physics_body_set_user_data(KlyPhysicsWorld *world, KlyBodyId body, uint64_t user_data);
/* KlyBodyDesc.key of a live body (0 = none). */
uint64_t kly_physics_body_key(const KlyPhysicsWorld *world, KlyBodyId body);
const KlyShape *kly_physics_body_shape(const KlyPhysicsWorld *world, KlyBodyId body);

bool kly_physics_body_active(const KlyPhysicsWorld *world, KlyBodyId body);
void kly_physics_body_wake(KlyPhysicsWorld *world, KlyBodyId body);
void kly_physics_body_sleep(KlyPhysicsWorld *world, KlyBodyId body);

/* ---- transfer between worlds -------------------------------------------
 * Moves a body from src to dst (the portal module calls this when an entity
 * crosses a link). xf maps src physics space to dst physics space and is
 * applied to position, rotation, linear and angular velocity; translation is
 * in double so zone offsets can be folded in exactly. The src id becomes
 * invalid; returns the id in dst (KLY_BODY_NONE if dst is full, in which
 * case the body stays in src). Everything else (shape, mass, material,
 * layer, user data) is preserved. src may equal dst (teleport). */
typedef struct KlyRigidTransform {
    KlyQuat rotation;
    KlyDVec3 translation;
} KlyRigidTransform;

KlyBodyId kly_physics_body_transfer(KlyPhysicsWorld *src, KlyBodyId body, KlyPhysicsWorld *dst,
                                    KlyRigidTransform xf);

/* ---- queries -------------------------------------------------------------
 * Queries see the world as of the last step boundary plus any changes made
 * since (bodies added, teleports), never a half-simulated state. Results are
 * sorted: by fraction, then body id, then sub-shape (overlaps: by body id).
 *
 * Character controllers aren't bodies (unless made with inner_body), so
 * queries pass through them unless the filter has KLY_QUERY_CHARACTERS:
 * then each character's shape (on the CHARACTER layer, so the mask must
 * include it; 0 does) is tested too, at its position as of its last
 * update. A character's hit has body KLY_BODY_NONE, its user data and its
 * id (`character`); at the same fraction bodies come first, then
 * characters by id (overlaps: bodies by id, then characters by id). */

enum { KLY_QUERY_CHARACTERS = 1u << 0 };

typedef struct KlyQueryFilter {
    uint32_t layer_mask;   /* KLY_LAYER_BIT() set; 0 = every layer but SENSOR */
    KlyBodyId ignore_body;
    uint32_t flags;        /* KLY_QUERY_* */
    const KlyCharacter *ignore_character;
} KlyQueryFilter;

typedef struct KlyRayHit {
    KlyBodyId body;
    uint64_t user_data;
    float fraction;        /* along origin + fraction * direction */
    KlyVec3 point;
    KlyVec3 normal;
    uint32_t sub_shape;
    uint32_t character;    /* a character controller's id (KLY_QUERY_CHARACTERS), 0 for a body */
} KlyRayHit;

/* direction is not normalised: its length is the ray length. */
bool kly_physics_raycast(const KlyPhysicsWorld *world, KlyVec3 origin, KlyVec3 direction,
                         const KlyQueryFilter *filter, KlyRayHit *hit);
/* Writes up to cap hits; returns the total number of hits. */
uint32_t kly_physics_raycast_all(const KlyPhysicsWorld *world, KlyVec3 origin, KlyVec3 direction,
                                 const KlyQueryFilter *filter, KlyRayHit *hits, uint32_t cap);

typedef struct KlyShapeCastHit {
    KlyBodyId body;
    uint64_t user_data;
    float fraction;
    KlyVec3 point;         /* contact point on the hit body */
    KlyVec3 normal;        /* surface normal of the hit body, towards the cast shape */
    float penetration;     /* > 0 when the shape already overlaps at fraction 0 */
    uint32_t sub_shape;
    uint32_t character;    /* a character controller's id (KLY_QUERY_CHARACTERS), 0 for a body */
} KlyShapeCastHit;

uint32_t kly_physics_shape_cast(const KlyPhysicsWorld *world, const KlyShape *shape, KlyVec3 pos, KlyQuat rot,
                                KlyVec3 direction, const KlyQueryFilter *filter, KlyShapeCastHit *hits,
                                uint32_t cap);

typedef struct KlyOverlapHit {
    KlyBodyId body;
    uint64_t user_data;
    uint32_t character;    /* a character controller's id (KLY_QUERY_CHARACTERS), 0 for a body */
} KlyOverlapHit;

/* Bodies overlapping the shape, one entry per body. Returns the total count. */
uint32_t kly_physics_overlap_shape(const KlyPhysicsWorld *world, const KlyShape *shape, KlyVec3 pos, KlyQuat rot,
                                   const KlyQueryFilter *filter, KlyOverlapHit *hits, uint32_t cap);
uint32_t kly_physics_overlap_sphere(const KlyPhysicsWorld *world, KlyVec3 center, float radius,
                                    const KlyQueryFilter *filter, KlyOverlapHit *hits, uint32_t cap);

/* ---- contact events -------------------------------------------------------
 * Collected while a step runs and published when it ends, sorted by
 * (body_a, body_b, sub_a, sub_b, type) with body_a < body_b. Valid until the
 * next step. END events may name bodies that have since been destroyed;
 * their user data is still reported unless the id was reused meanwhile. */

typedef enum KlyContactType {
    KLY_CONTACT_BEGIN,
    KLY_CONTACT_PERSIST,
    KLY_CONTACT_END,
} KlyContactType;

typedef struct KlyContactEvent {
    KlyContactType type;
    KlyBodyId body_a, body_b;
    uint64_t user_a, user_b;
    uint32_t sub_a, sub_b;
    KlyVec3 point;         /* average contact point (BEGIN/PERSIST) */
    KlyVec3 normal;        /* from a towards b (BEGIN/PERSIST) */
    float penetration;
    bool sensor;           /* one of the bodies is a sensor */
} KlyContactEvent;

const KlyContactEvent *kly_physics_world_contacts(const KlyPhysicsWorld *world, uint32_t *count);

/* ---- character controller ------------------------------------------------
 * A virtual (sweep-based) character, moved once per step before the
 * simulation. Each step: on the ground, the character moves with the desired
 * velocity plus the ground's velocity (a positive desired y jumps); in the
 * air, desired x/z steer and gravity accumulates in y. It steps up ledges up
 * to step_height, sticks to the floor going down, and slides on slopes
 * steeper than max_slope. */

typedef enum KlyGroundState {
    KLY_GROUND_ON_GROUND,
    KLY_GROUND_ON_STEEP_GROUND,
    KLY_GROUND_NOT_SUPPORTED,  /* touching something, but not standing on it */
    KLY_GROUND_IN_AIR,
} KlyGroundState;

typedef struct KlyCharacterDesc {
    const KlyShape *shape;    /* usually a capsule; the position is its origin */
    KlyVec3 position;
    KlyQuat rotation;         /* all zero = identity */
    float max_slope_deg;      /* 0 = 50 */
    float step_height;        /* 0 = 0.4 m; negative disables stepping */
    float stick_down;         /* 0 = 0.5 m; negative disables */
    float mass;               /* 0 = 70 kg */
    float max_strength;       /* push force, 0 = 100 N */
    float padding;            /* 0 = 0.02 m */
    bool inner_body;          /* add a kinematic body (CHARACTER layer) so rays and bodies see it */
    uint64_t user_data;
    uint64_t key;             /* identity across saves (0 = none), unique per world */
} KlyCharacterDesc;

KlyCharacter *kly_physics_character_create(KlyPhysicsWorld *world, const KlyCharacterDesc *desc);
void kly_physics_character_destroy(KlyCharacter *ch);
/* Desired velocity for the following steps. */
void kly_physics_character_move(KlyCharacter *ch, KlyVec3 velocity);
/* Swimming: the velocity kly_physics_character_move gives is followed in
 * all three axes, with no gravity and no sticking to the floor (set every
 * step by the caller; not part of saved state). */
void kly_physics_character_set_swimming(KlyCharacter *ch, bool swimming);
bool kly_physics_character_swimming(const KlyCharacter *ch);
void kly_physics_character_set_position(KlyCharacter *ch, KlyVec3 pos);
void kly_physics_character_set_rotation(KlyCharacter *ch, KlyQuat rot);
KlyVec3 kly_physics_character_position(const KlyCharacter *ch);
KlyQuat kly_physics_character_rotation(const KlyCharacter *ch);
KlyVec3 kly_physics_character_velocity(const KlyCharacter *ch);
/* Overrides the current velocity (restoring a saved character: the vertical
 * part carries a fall or a jump into the next step). */
void kly_physics_character_set_velocity(KlyCharacter *ch, KlyVec3 velocity);
KlyGroundState kly_physics_character_ground(const KlyCharacter *ch);
KlyVec3 kly_physics_character_ground_normal(const KlyCharacter *ch);
KlyBodyId kly_physics_character_ground_body(const KlyCharacter *ch);
KlyBodyId kly_physics_character_inner_body(const KlyCharacter *ch);
/* The id queries report for it (KlyRayHit.character ...): unique in its
 * world, from creation order (a restore gives it back). */
uint32_t kly_physics_character_id(const KlyCharacter *ch);
uint64_t kly_physics_character_user_data(const KlyCharacter *ch);
/* Re-points a character and its inner body at another entity (one that
 * kly_entity_relocate moved); other characters' contacts with it follow. */
void kly_physics_character_set_user_data(KlyCharacter *ch, uint64_t user_data);
/* The user data of what the character stands on (a body's or another
 * character's), as of its last update. */
uint64_t kly_physics_character_ground_user_data(const KlyCharacter *ch);
/* The character's contacts from its last update, in Jolt's order. Their
 * user data is the other side's as it is now: a restore fills it in (Jolt's
 * saved state leaves it out), and kly_physics_body_set_user_data /
 * kly_physics_character_set_user_data update it. Returns the count; writes
 * up to cap. */
typedef struct KlyCharacterContact {
    KlyBodyId body;           /* KLY_BODY_NONE for another character */
    uint32_t character;       /* the other character's id, 0 for a body */
    uint64_t user_data;
    bool had_collision;
    bool has_character;       /* the other character is known (character contacts) */
} KlyCharacterContact;
uint32_t kly_physics_character_contacts(const KlyCharacter *ch, KlyCharacterContact *out, uint32_t cap);

/* ---- joints ------------------------------------------------------------------
 * Constraints between two bodies (or a body and the world). Anchors and
 * axes are given in physics space at creation. A joint goes away with
 * either of its bodies (destroyed or transferred). Each gets a unique solver
 * priority from a per-world counter, so the solve order doesn't depend on
 * where Jolt keeps it (saves restore each joint's priority and the counter). */

typedef uint32_t KlyJointId;
#define KLY_JOINT_NONE ((KlyJointId)0)

typedef enum KlyJointType {
    KLY_JOINT_FIXED,     /* no relative motion */
    KLY_JOINT_POINT,     /* ball joint at point_a */
    KLY_JOINT_HINGE,     /* turns about axis through point_a */
    KLY_JOINT_DISTANCE,  /* point_a on a and point_b on b stay within [min, max] apart */
} KlyJointType;

typedef struct KlyJointDesc {
    KlyJointType type;
    KlyBodyId body_a;
    KlyBodyId body_b;          /* KLY_BODY_NONE = the world */
    KlyVec3 point_a, point_b;  /* physics space; point_b is used by DISTANCE only */
    KlyVec3 axis;              /* HINGE, physics space (normalised here) */
    float min_distance;        /* DISTANCE limits; negative = the distance at creation */
    float max_distance;
    uint64_t key;              /* identity across saves (0 = none), unique per world */
} KlyJointDesc;

KlyJointId kly_physics_joint_create(KlyPhysicsWorld *world, const KlyJointDesc *desc);
void kly_physics_joint_destroy(KlyPhysicsWorld *world, KlyJointId joint);
bool kly_physics_joint_valid(const KlyPhysicsWorld *world, KlyJointId joint);
uint32_t kly_physics_world_joint_count(const KlyPhysicsWorld *world);

/* ---- saving and restoring ---------------------------------------------------
 * kly_physics_world_save returns a versioned blob (free it with kly_free)
 * holding everything stepping changes: per body its pose, velocities,
 * forces, sleep timers and activity (plus motion type, layer, friction and
 * restitution, which game code may change at run time), the contact cache
 * with its accumulated impulses, joint state, character controllers,
 * the step counter, accumulator and rebase state, gravity, the layer table,
 * and the body id allocator (each slot's sequence number and the free list
 * in order). It does not hold what bodies are made of: their owners make
 * them again (from saved ECS state, zone content).
 *
 * Restoring is two-phase, because bodies are made by many owners:
 *   1. kly_physics_world_restore_begin, on a world with no bodies,
 *      characters or joints, resets body id allocation to the saved one,
 *      holding the slot of every saved body with a placeholder.
 *   2. Owners make their bodies, characters and joints with the keys
 *      they had (in any order): each takes its saved id. Others made now
 *      get ids exactly as they would have after the save.
 *   3. kly_physics_world_restore_finish applies the saved state to every
 *      one made again (with an unchanged shape), restores contacts between
 *      them, puts characters back in their saved update order, and frees
 *      the slots of saved bodies nobody made. A step with a restore still
 *      pending finishes it first.
 * Jolt's rule for exact continuation is the same bodies with the same ids
 * and settings at the start of a step; creation order doesn't matter once
 * ids match, and joints solve in priority order. */
void *kly_physics_world_save(const KlyPhysicsWorld *world, size_t *size);
/* Checks a blob's structure without touching any world. */
bool kly_physics_world_save_valid(const void *data, size_t size);
bool kly_physics_world_restore_begin(KlyPhysicsWorld *world, const void *data, size_t size);
bool kly_physics_world_restoring(const KlyPhysicsWorld *world);
/* A key the pending restore still waits for (bodies; characters). */
bool kly_physics_world_restore_expects(const KlyPhysicsWorld *world, uint64_t body_key);
bool kly_physics_world_restore_expects_character(const KlyPhysicsWorld *world, uint64_t character_key);

typedef struct KlyPhysicsRestoreStats {
    uint32_t bodies, characters, joints;                /* restored */
    uint32_t missing_bodies, missing_characters, missing_joints; /* saved, not made again */
    uint32_t changed;                                   /* made again with another shape: kept as made */
} KlyPhysicsRestoreStats;
KlyPhysicsRestoreStats kly_physics_world_restore_finish(KlyPhysicsWorld *world);

/* ---- ECS integration (C only) -------------------------------------------- */
#ifndef __cplusplus
KLY_EXTERN_C_END
#include "ecs.h"
KLY_EXTERN_C_BEGIN

/* Authored rigid body. motion is a KlyMotionType, layer a KlyPhysicsLayer,
 * mask the layers it collides with (KlyBodyDesc.collide_mask; 0 = all).
 * The velocities are the initial ones; for dynamic bodies the binding keeps
 * them and `asleep` up to date, so a saved body resumes where it was (an
 * asleep body is recreated asleep). */
#define KLY_RIGID_BODY_FIELDS(F)                                    \
    F(uint32_t, motion, KLY_ENUM("Static Kinematic Dynamic"))       \
    F(uint32_t, layer, KLY_ENUM(KLY_PHYSICS_LAYER_NAMES) KLY_PHYSICS_LAYER) \
    F(float, mass, KLY_RANGE(0.0, 1e9) KLY_UNITS("kg"))             \
    F(float, friction, KLY_RANGE(0.0, 10.0))                        \
    F(float, restitution, KLY_RANGE(0.0, 1.0))                      \
    F(float, linear_damping, KLY_RANGE(0.0, 100.0))                 \
    F(float, angular_damping, KLY_RANGE(0.0, 100.0))                \
    F(float, gravity_factor, KLY_RANGE(-100.0, 100.0))              \
    F(KlyVec3, linear_velocity, KLY_UNITS("m/s"))                   \
    F(KlyVec3, angular_velocity, KLY_UNITS("rad/s"))                \
    F(bool, sensor, KLY_NONE)                                       \
    F(bool, allow_sleeping, KLY_NONE)                               \
    F(bool, continuous, KLY_NONE)                                   \
    F(bool, asleep, KLY_NONE)                                       \
    F(uint32_t, mask, KLY_LAYER_MASK KLY_DISPLAY("Collides With"))
KLY_COMPONENT(KlyRigidBody, KLY_RIGID_BODY_FIELDS)

/* Authored collider. type is a KlyShapeType. Primitive shapes use the size
 * fields; CONVEX_HULL / MESH / HEIGHTFIELD / COMPOUND come from `asset`
 * through KlyPhysicsEcsDesc.resolve_shape (the runtime builds each from the
 * cooked model's meshes: hull, triangles, top-surface heightfield, one hull
 * per mesh node). Sizes are in the entity's local units: the transform's
 * scale applies (see physics_ecs.c; a scale change makes the body again). */
#define KLY_COLLIDER_FIELDS(F)                                      \
    F(uint32_t, type, KLY_ENUM("Sphere Box Capsule Cylinder ConvexHull Mesh Heightfield Compound")) \
    F(KlyVec3, half_extents, KLY_UNITS("m") KLY_HALF_EXTENTS)       \
    F(float, radius, KLY_RANGE(0.0, 1e6) KLY_UNITS("m"))            \
    F(float, half_height, KLY_RANGE(0.0, 1e6) KLY_UNITS("m"))       \
    F(uint64_t, asset, KLY_ASSET_REF_OF("model"))
KLY_COMPONENT(KlyCollider, KLY_COLLIDER_FIELDS)

/* Runtime link from an entity to its body. Never saved: every field is
 * transient, and bodies are recreated from KlyRigidBody/KlyCollider (with
 * a world's saved physics state, each then takes its saved id and state).
 * made_from keys what the body was made from (the rigid body's settings
 * and the collider): when game code changes either, the body is made again
 * from them (keeping its velocities and sleep), as a loaded save makes it,
 * and an entity whose collider is removed loses its body. */
#define KLY_PHYSICS_HANDLE_FIELDS(F)                                \
    F(uint32_t, body, KLY_TRANSIENT)                                \
    F(uint64_t, world, KLY_TRANSIENT)                               \
    F(KlyVec3, synced_pos, KLY_TRANSIENT)                           \
    F(KlyQuat, synced_rot, KLY_TRANSIENT)                           \
    F(bool, pull_next, KLY_TRANSIENT)                               \
    F(bool, awake, KLY_TRANSIENT)                                   \
    F(uint64_t, made_from, KLY_TRANSIENT)
KLY_COMPONENT(KlyPhysicsHandle, KLY_PHYSICS_HANDLE_FIELDS)

static inline KlyRigidBody kly_rigid_body_default(KlyMotionType motion) {
    return (KlyRigidBody){ .motion = (uint32_t)motion, .friction = 0.2f, .linear_damping = 0.05f,
                           .angular_damping = 0.05f, .gravity_factor = 1.0f, .allow_sleeping = true };
}

typedef struct KlyPhysicsEcs KlyPhysicsEcs;

typedef struct KlyPhysicsEcsDesc {
    KlyPhysicsWorld *world;
    /* Only entities with (InWorld, world_entity); NULL entity = all entities. */
    KlyEntity world_entity;
    /* Transform component: any reflected struct with a KlyVec3 "pos" and a
     * KlyQuat "rot" field (zone-local), and optionally a KlyVec3 "scale"
     * colliders follow. */
    KlyId transform;
    /* Shapes for asset-backed colliders (borrowed reference). */
    KlyShape *(*resolve_shape)(void *user, uint64_t asset);
    /* Preferred over resolve_shape when set: sees the whole collider (its
     * type picks a hull or a triangle mesh) and the body's KlyMotionType
     * (moving bodies need convex shapes). Borrowed reference, unscaled:
     * the binding scales it. */
    KlyShape *(*resolve_collider)(void *user, const KlyCollider *collider, uint32_t motion);
    void *user;
    uint32_t module;          /* system owner tag, see kly_systems_remove_module */
    /* KlySystemDesc.order of its systems: worlds bound in an order that
     * depends on the session (as they become resident) step in an order
     * that doesn't (the runtime uses the world's GUID). */
    uint64_t order;
} KlyPhysicsEcsDesc;

/* Registers the physics components (if needed) and three PhysicsSync systems
 * for one world: push (kinematic targets and teleports into the world,
 * gathers new bodies), step (creates gathered bodies sorted by GUID, then one
 * fixed step) and pull (simulated transforms back into the ECS). */
KlyPhysicsEcs *kly_physics_ecs_bind(KlyEcs *ecs, const KlyPhysicsEcsDesc *desc);
/* Removes the systems and forgets the world; bodies are left to the world. */
void kly_physics_ecs_unbind(KlyPhysicsEcs *b);
/* Registers the components only (for loading and inspecting without a world). */
void kly_physics_ecs_register(KlyEcs *ecs);

/* Saves: a body's key (KlyBodyDesc.key) comes from its entity's GUID. While
 * the world restores a saved state, restore_bodies makes now (not at the
 * next step) the bodies of entities it expects, linking their handles;
 * returns how many. Call it outside systems, before finishing the restore.
 * After the finish, kly_physics_ecs_restored syncs the handles' transient
 * state (activity, a dynamic body's last pulled pose) to the restored
 * bodies, as the last pull before the save left it. */
uint32_t kly_physics_ecs_restore_bodies(KlyPhysicsEcs *b);
void kly_physics_ecs_restored(KlyPhysicsEcs *b);

/* Zone-local <-> physics space: physics = local + offset(zone). The world
 * module sets one offset per zone (anchor - physics origin) and updates them
 * when it rebases. Entities without (InZone, z) use the default (zero). */
void kly_physics_ecs_set_zone_offset(KlyPhysicsEcs *b, KlyEntity zone, KlyDVec3 offset);
void kly_physics_ecs_set_default_offset(KlyPhysicsEcs *b, KlyDVec3 offset);
/* The offset used for entities in `zone` (the default when it has none). */
KlyDVec3 kly_physics_ecs_zone_offset(const KlyPhysicsEcs *b, KlyEntity zone);
KlyPhysicsWorld *kly_physics_ecs_world(const KlyPhysicsEcs *b);

/* Moves an entity's body to dst (kly_physics_body_transfer) and repoints its
 * handle. The body is authoritative for the next sync: its transform is
 * pulled back into the ECS instead of being treated as a teleport, so the
 * caller only has to update (InWorld, w) / (InZone, z). */
bool kly_physics_ecs_transfer(KlyEcs *ecs, KlyEntity e, KlyPhysicsWorld *dst, KlyRigidTransform xf);
#endif /* __cplusplus */

KLY_EXTERN_C_END

#endif
