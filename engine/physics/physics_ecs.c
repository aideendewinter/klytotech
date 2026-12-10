/* Klytotech physics — ECS integration.
 *
 * Three PhysicsSync systems per bound world:
 *   push  reads authored transforms: kinematic targets and teleports go into
 *         the world, entities without a body (or whose rigid body settings
 *         or collider changed since it was made) are gathered for creation;
 *   step  creates the gathered bodies in GUID order (one batch), then
 *         advances the world;
 *   pull  writes simulated transforms of awake bodies back to the ECS.
 * The step system has no query, which makes it exclusive: the scheduler
 * always runs it after push and before pull. Cleanup systems drop the bodies
 * of entities that lost their rigid body or collider.
 *
 * Saves: a body's key is its entity's GUID (kly_physics_ecs_restore_bodies
 * makes the bodies a pending world restore expects right away, so the tick
 * after a load starts from the saved world).
 *
 * ECS transforms are zone-local floats; physics space is local + the zone's
 * offset (set by the caller from zone anchors), computed in double.
 *
 * Scale: collider sizes are in the entity's local units. The transform's
 * scale (when it has one; transforms aren't parented, so it's the world
 * scale) is applied when the shape is made, as its absolute value with a
 * tiny minimum (no mirroring): a box per axis, a sphere's radius by the
 * largest axis, a capsule's or cylinder's radius by the larger of X and Z and
 * its half height by Y; asset shapes are wrapped in a scaled shape. A scale
 * change makes the body again. */
#include "physics_internal.h"

#include "kly/ecs.h"
#include "kly/log.h"
#include "kly/mem.h"

KLY_COMPONENT_IMPL(KlyRigidBody, KLY_RIGID_BODY_FIELDS)
KLY_COMPONENT_IMPL(KlyCollider, KLY_COLLIDER_FIELDS)
KLY_COMPONENT_IMPL(KlyPhysicsHandle, KLY_PHYSICS_HANDLE_FIELDS)

typedef struct Pending {
    KlyEntity entity;
    KlyBodyDesc desc;  /* desc.shape holds a reference until creation */
    KlyVec3 local_pos;
    KlyQuat local_rot;
    uint64_t made_from;
} Pending;

typedef KlyVec(Pending) PendingVec;
typedef KlyVec(KlyBodyDesc) BodyDescVec;
typedef KlyVec(KlyBodyId) BodyIdVec;
typedef KlyVec(KlyDVec3) DVec3Vec;

/* A static body made for a restore, as made (before its saved state). */
typedef struct MadePose {
    KlyBodyId body;
    KlyVec3 pos;
    KlyQuat rot;
} MadePose;
typedef KlyVec(MadePose) MadePoseVec;

struct KlyPhysicsEcs {
    KlyEcs *ecs;
    KlyPhysicsWorld *world;
    KlyEntity world_entity;
    KlyId transform;
    uint32_t transform_size, pos_offset, rot_offset, scale_offset;
    bool has_scale; /* the transform has a KlyVec3 scale */
    KlyShape *(*resolve_shape)(void *user, uint64_t asset);
    KlyShape *(*resolve_collider)(void *user, const KlyCollider *collider, uint32_t motion);
    void *user;
    uint32_t module;
    KlyMap zone_slots;  /* zone entity index -> index into offsets */
    KlyMap warned;      /* entities already reported for an unusable collider */
    DVec3Vec offsets;
    KlyDVec3 default_offset;
    PendingVec pending;
    BodyDescVec descs;
    BodyIdVec ids;
    KlyQueryDesc push_query, pull_query;
    MadePoseVec made_static; /* restore_bodies -> restored */
};

/* ---- components ---- */

static void handle_on_remove(KlyEcs *ecs, KlyEntity e, KlyId id, void *data, void *user) {
    KLY_UNUSED(ecs), KLY_UNUSED(e), KLY_UNUSED(id), KLY_UNUSED(user);
    KlyPhysicsHandle *h = data;
    if (h && h->world && h->body) kly_physics_body_destroy((KlyPhysicsWorld *)(uintptr_t)h->world, h->body);
}

void kly_physics_ecs_register(KlyEcs *ecs) {
    KlyId rb = kly_component_lookup(ecs, "KlyRigidBody");
    if (rb) {
        KlyRigidBody__kly_type = (KlyTypeId)rb;
        KlyCollider__kly_type = (KlyTypeId)kly_component_lookup(ecs, "KlyCollider");
        KlyPhysicsHandle__kly_type = (KlyTypeId)kly_component_lookup(ecs, "KlyPhysicsHandle");
        return;
    }
    kly_register(ecs, KlyRigidBody);
    kly_register(ecs, KlyCollider);
    KlyPhysicsHandle__kly_type = (KlyTypeId)kly_component_register(
        ecs, &(KlyComponentDesc){ .type = KlyPhysicsHandle__kly_desc(), .on_remove = handle_on_remove });
}

/* ---- offsets ---- */

static KlyDVec3 offset_for(const KlyPhysicsEcs *b, KlyId zone_pair) {
    uint32_t target = kly_pair_target_index(zone_pair);
    if (!kly_id_is_pair(zone_pair) || target == KLY_WILDCARD_INDEX) return b->default_offset;
    uint64_t slot;
    return kly_map_get(&b->zone_slots, target, &slot) ? b->offsets.data[slot] : b->default_offset;
}

void kly_physics_ecs_set_zone_offset(KlyPhysicsEcs *b, KlyEntity zone, KlyDVec3 offset) {
    uint64_t slot;
    if (kly_map_get(&b->zone_slots, kly_entity_index(zone), &slot)) {
        b->offsets.data[slot] = offset;
        return;
    }
    kly_map_set(&b->zone_slots, kly_entity_index(zone), b->offsets.len);
    kly_vec_push(&b->offsets, offset);
}

void kly_physics_ecs_set_default_offset(KlyPhysicsEcs *b, KlyDVec3 offset) { b->default_offset = offset; }
KlyDVec3 kly_physics_ecs_zone_offset(const KlyPhysicsEcs *b, KlyEntity zone) {
    return zone ? offset_for(b, kly_pair(KLY_ID(InZone), zone)) : b->default_offset;
}
KlyPhysicsWorld *kly_physics_ecs_world(const KlyPhysicsEcs *b) { return b->world; }

static KlyVec3 to_physics(KlyVec3 local, KlyDVec3 off) {
    return kly_v3((float)((double)local.x + off.x), (float)((double)local.y + off.y), (float)((double)local.z + off.z));
}
static KlyVec3 to_local(KlyVec3 phys, KlyDVec3 off) {
    return kly_v3((float)((double)phys.x - off.x), (float)((double)phys.y - off.y), (float)((double)phys.z - off.z));
}

static bool same_bits(const void *a, const void *b, size_t n) { return memcmp(a, b, n) == 0; }

/* A NaN no transform holds: a synced pose that always reads as moved. */
static float unsynced(void) {
    uint32_t bits = 0x7fc0dead;
    float f;
    memcpy(&f, &bits, sizeof f);
    return f;
}

/* ---- shapes ---- */

/* The scale a collider follows: absolute, at least a tiny size; a scale
 * that isn't a number counts as 1. */
static float scale_axis(float v) {
    if (v != v) return 1.0f;
    v = fabsf(v);
    return v < 1e-4f ? 1e-4f : v;
}

static KlyVec3 entity_scale(const KlyPhysicsEcs *b, const char *tr, uint32_t i) {
    if (!b->has_scale) return kly_v3(1, 1, 1);
    KlyVec3 s;
    memcpy(&s, tr + (size_t)i * b->transform_size + b->scale_offset, sizeof s);
    return kly_v3(scale_axis(s.x), scale_axis(s.y), scale_axis(s.z));
}

static bool unit_scale(KlyVec3 s) { return s.x == 1.0f && s.y == 1.0f && s.z == 1.0f; }

static KlyShape *collider_shape(KlyPhysicsEcs *b, const KlyCollider *c, uint32_t motion, KlyVec3 scale) {
    KlyPhysics *phys = kly_physics_world_context(b->world);
    float radial = KLY_MAX(scale.x, scale.z);
    switch ((KlyShapeType)c->type) {
    case KLY_SHAPE_SPHERE: return kly_physics_shape_sphere(phys, c->radius * KLY_MAX(radial, scale.y));
    case KLY_SHAPE_BOX:
        return kly_physics_shape_box(phys, kly_v3(c->half_extents.x * scale.x, c->half_extents.y * scale.y,
                                                  c->half_extents.z * scale.z));
    case KLY_SHAPE_CAPSULE: return kly_physics_shape_capsule(phys, c->half_height * scale.y, c->radius * radial);
    case KLY_SHAPE_CYLINDER: return kly_physics_shape_cylinder(phys, c->half_height * scale.y, c->radius * radial);
    default: {
        KlyShape *shape = NULL; /* borrowed */
        if (b->resolve_collider) shape = b->resolve_collider(b->user, c, motion);
        else if (b->resolve_shape) shape = b->resolve_shape(b->user, c->asset);
        if (!shape) return NULL;
        if (unit_scale(scale)) return kly_physics_shape_retain(shape);
        return kly_physics_shape_scaled(phys, shape, scale);
    }
    }
}

/* ---- systems ---- */

enum { PUSH_TRANSFORM, PUSH_BODY, PUSH_COLLIDER, PUSH_HANDLE, PUSH_ZONE, PUSH_WORLD };

/* What a body is made from, apart from its motion state (pulled back each
 * tick) and its pose (teleported): the rigid body's settings and the
 * collider, field by field. */
static uint64_t made_from(const KlyRigidBody *rb, const KlyCollider *c, KlyVec3 scale) {
    const float f[] = { rb->mass, rb->friction, rb->restitution, rb->linear_damping, rb->angular_damping,
                        rb->gravity_factor, c->half_extents.x, c->half_extents.y, c->half_extents.z, c->radius,
                        c->half_height };
    uint64_t h = kly_hash_combine(kly_hash_combine(rb->motion, rb->layer), c->type);
    h = kly_hash_combine(h, (uint64_t)rb->sensor | (uint64_t)rb->allow_sleeping << 1 | (uint64_t)rb->continuous << 2);
    h = kly_hash_combine(h, c->asset);
    if (rb->mask) h = kly_hash_combine(h, rb->mask); /* (0 keeps the hash it always had) */
    if (!unit_scale(scale)) h = kly_hash_bytes(&scale, sizeof scale, h); /* (and so does a scale of 1) */
    return kly_hash_bytes(f, sizeof f, h);
}

/* A body's identity across saves: its entity's GUID (none without one). */
static uint64_t body_key(uint64_t guid) { return guid ? kly_hash_combine(0x6b6c792e72696764ull, guid) : 0; }

/* Gathers a body to create for entity e (none while its collider is unusable). */
static void gather_body(KlyPhysicsEcs *b, KlyEcs *ecs, KlyEntity e, const KlyRigidBody *rb, const KlyCollider *c,
                        KlyVec3 pos, KlyQuat rot, KlyVec3 scale, KlyDVec3 off) {
    KlyShape *shape = collider_shape(b, c, rb->motion, scale);
    if (!shape) {
        /* Retried every tick (an asset may still be cooking); say so once. */
        if (kly_map_set(&b->warned, e, 1))
            kly_log_warn("physics: entity %llu has an unusable collider", (unsigned long long)e);
        return;
    }
    KlyBodyDesc d = kly_physics_body_desc(shape, (KlyMotionType)rb->motion);
    d.position = to_physics(pos, off);
    d.rotation = rot;
    d.linear_velocity = rb->linear_velocity;
    d.angular_velocity = rb->angular_velocity;
    d.layer = rb->layer;
    d.collide_mask = rb->mask;
    d.mass = rb->mass;
    d.friction = rb->friction;
    d.restitution = rb->restitution;
    d.linear_damping = rb->linear_damping;
    d.angular_damping = rb->angular_damping;
    d.gravity_factor = rb->gravity_factor;
    d.sensor = rb->sensor;
    d.allow_sleeping = rb->allow_sleeping;
    d.continuous = rb->continuous;
    d.start_asleep = rb->asleep && rb->motion == KLY_MOTION_DYNAMIC;
    d.user_data = e;
    uint64_t guid = kly_entity_guid(ecs, e);
    /* GUID order first; entities without one after, by id. */
    d.sort_key = guid ? guid >> 1 : (1ull << 63) | e;
    d.key = body_key(guid);
    kly_vec_push(&b->pending, (Pending){ e, d, pos, rot, made_from(rb, c, scale) });
}

/* Creates the gathered bodies (in GUID order, one batch) and links their
 * handles (deferred inside systems). */
static void create_pending(KlyPhysicsEcs *b, KlyEcs *ecs) {
    uint32_t n = b->pending.len;
    if (!n) return;
    kly_vec_resize(&b->descs, n);
    kly_vec_resize(&b->ids, n);
    for (uint32_t i = 0; i < n; ++i) b->descs.data[i] = b->pending.data[i].desc;
    kly_physics_body_create_batch(b->world, b->descs.data, n, b->ids.data);
    uint64_t world_tag = (uint64_t)(uintptr_t)b->world;
    for (uint32_t i = 0; i < n; ++i) {
        Pending *p = &b->pending.data[i];
        kly_physics_shape_release((KlyShape *)p->desc.shape);
        if (!b->ids.data[i]) continue;
        kly_set(ecs, p->entity, KlyPhysicsHandle,
                { .body = b->ids.data[i], .world = world_tag, .synced_pos = p->local_pos,
                  .synced_rot = p->local_rot, .awake = true, .made_from = p->made_from });
    }
    kly_vec_clear(&b->pending);
}

static void push_system(KlyIter *it) {
    KlyPhysicsEcs *b = it->ctx;
    char *tr = it->fields[PUSH_TRANSFORM];
    const KlyRigidBody *rbs = it->fields[PUSH_BODY];
    const KlyCollider *cols = it->fields[PUSH_COLLIDER];
    KlyPhysicsHandle *handles = it->fields[PUSH_HANDLE];
    /* Zone offsets already describe the new origin when a rebase is
     * pending; shift the bodies first so targets and teleports agree. */
    kly_physics_world_apply_rebase(b->world);
    KlyDVec3 off = offset_for(b, it->ids[PUSH_ZONE]);
    uint64_t world_tag = (uint64_t)(uintptr_t)b->world;
    for (uint32_t i = 0; i < it->count; ++i) {
        const KlyVec3 *pos = (const KlyVec3 *)(tr + (size_t)i * b->transform_size + b->pos_offset);
        const KlyQuat *rot = (const KlyQuat *)(tr + (size_t)i * b->transform_size + b->rot_offset);
        KlyVec3 scale = entity_scale(b, tr, i);
        KlyPhysicsHandle *h = handles ? &handles[i] : NULL;
        if (!h || (!h->world && !h->body)) { /* none, or left by an unbound world */
            gather_body(b, it->ecs, it->entities[i], &rbs[i], &cols[i], *pos, *rot, scale, off);
            continue;
        }
        if (h->world != world_tag || !h->body) continue;
        if (h->made_from != made_from(&rbs[i], &cols[i], scale)) {
            /* Changed since the body was made: made again, like a loaded
             * save makes it (its handle is replaced at creation). */
            kly_physics_body_destroy(b->world, h->body);
            h->body = 0;
            kly_remove(it->ecs, it->entities[i], KlyPhysicsHandle); /* deferred, before the new one */
            gather_body(b, it->ecs, it->entities[i], &rbs[i], &cols[i], *pos, *rot, scale, off);
            continue;
        }
        if (h->pull_next) continue;  /* the body is authoritative this tick */
        if (rbs[i].motion == KLY_MOTION_KINEMATIC) {
            kly_physics_body_move_kinematic(b->world, h->body, to_physics(*pos, off), *rot);
            h->synced_pos = *pos;
            h->synced_rot = *rot;
        } else if (!same_bits(pos, &h->synced_pos, sizeof *pos) || !same_bits(rot, &h->synced_rot, sizeof *rot)) {
            /* Moved by something other than physics: teleport. */
            kly_physics_body_set_transform(b->world, h->body, to_physics(*pos, off), *rot);
            h->synced_pos = *pos;
            h->synced_rot = *rot;
        }
    }
}

static void step_system(KlyIter *it) {
    KlyPhysicsEcs *b = it->ctx;
    create_pending(b, it->ecs); /* handles land at the end of the phase */
    kly_physics_world_advance(b->world, it->dt);
}

enum { PULL_TRANSFORM, PULL_HANDLE, PULL_BODY, PULL_ZONE, PULL_WORLD };

static void pull_system(KlyIter *it) {
    KlyPhysicsEcs *b = it->ctx;
    char *tr = it->fields[PULL_TRANSFORM];
    KlyPhysicsHandle *handles = it->fields[PULL_HANDLE];
    KlyRigidBody *rbs = it->fields[PULL_BODY];
    KlyDVec3 off = offset_for(b, it->ids[PULL_ZONE]);
    uint64_t world_tag = (uint64_t)(uintptr_t)b->world;
    for (uint32_t i = 0; i < it->count; ++i) {
        KlyPhysicsHandle *h = &handles[i];
        if (h->world != world_tag || !h->body) continue;
        if (rbs[i].motion == KLY_MOTION_STATIC && !h->pull_next) continue;
        /* Sleeping bodies don't move, but the step that put a body to sleep
         * still moved it: pull once more after it stops being active. */
        bool active = kly_physics_body_active(b->world, h->body);
        bool was_awake = h->awake;
        h->awake = active;
        if (rbs[i].motion == KLY_MOTION_DYNAMIC && (active || was_awake)) {
            rbs[i].asleep = !active;
            rbs[i].linear_velocity = active ? kly_physics_body_linear_velocity(b->world, h->body) : kly_v3(0, 0, 0);
            rbs[i].angular_velocity = active ? kly_physics_body_angular_velocity(b->world, h->body) : kly_v3(0, 0, 0);
        }
        if (!active && !was_awake && !h->pull_next) continue;
        KlyVec3 *pos = (KlyVec3 *)(tr + (size_t)i * b->transform_size + b->pos_offset);
        KlyQuat *rot = (KlyQuat *)(tr + (size_t)i * b->transform_size + b->rot_offset);
        *pos = to_local(kly_physics_body_position(b->world, h->body), off);
        *rot = kly_physics_body_rotation(b->world, h->body);
        h->synced_pos = *pos;
        h->synced_rot = *rot;
        h->pull_next = false;
    }
}

/* Entities that lost their rigid body or their collider: drop the handle
 * (its observer destroys the body). */
static void cleanup_system(KlyIter *it) {
    KlyPhysicsEcs *b = it->ctx;
    const KlyPhysicsHandle *handles = it->fields[0];
    uint64_t world_tag = (uint64_t)(uintptr_t)b->world;
    for (uint32_t i = 0; i < it->count; ++i)
        if (handles[i].world == world_tag) kly_remove(it->ecs, it->entities[i], KlyPhysicsHandle);
}

/* ---- binding ---- */

static bool find_field(const KlyTypeDesc *t, const char *name, KlyTypeId type, uint32_t *offset) {
    for (uint32_t i = 0; i < t->field_count; ++i)
        if (strcmp(t->fields[i].name, name) == 0 && t->fields[i].type == type && t->fields[i].count <= 1) {
            *offset = t->fields[i].offset;
            return true;
        }
    return false;
}

/* kly_entity_relocate moved an entity: its body (user_data is the entity),
 * a body waiting to be created, and a zone's offset slot (keyed by the zone
 * entity's index) follow it. The KlyPhysicsHandle moved with the entity. */
static void rekey_map(KlyMap *m, uint64_t from, uint64_t to) {
    uint64_t v;
    if (!kly_map_get(m, from, &v)) return;
    kly_map_remove(m, from);
    kly_map_set(m, to, v);
}

static void on_relocate(KlyEcs *ecs, KlyEntity from, KlyEntity to, void *user) {
    KlyPhysicsEcs *b = user;
    const KlyPhysicsHandle *h = kly_get(ecs, to, KlyPhysicsHandle);
    if (h && h->body && h->world == (uint64_t)(uintptr_t)b->world &&
        kly_physics_body_user_data(b->world, h->body) == from)
        kly_physics_body_set_user_data(b->world, h->body, to);
    for (uint32_t i = 0; i < b->pending.len; ++i)
        if (b->pending.data[i].entity == from) b->pending.data[i].entity = to, b->pending.data[i].desc.user_data = to;
    rekey_map(&b->zone_slots, kly_entity_index(from), kly_entity_index(to));
    rekey_map(&b->warned, from, to);
}

KlyPhysicsEcs *kly_physics_ecs_bind(KlyEcs *ecs, const KlyPhysicsEcsDesc *desc) {
    KLY_CHECK(desc && desc->world && desc->transform);
    const KlyTypeDesc *t = kly_component_type(ecs, desc->transform);
    uint32_t pos_off, rot_off;
    if (!t || !find_field(t, "pos", KLY_TYPE_VEC3, &pos_off) || !find_field(t, "rot", KLY_TYPE_QUAT, &rot_off)) {
        kly_log_error("physics: transform component needs KlyVec3 pos and KlyQuat rot fields");
        return NULL;
    }
    kly_physics_ecs_register(ecs);
    KlyPhysicsEcs *b = KLY_NEW(KlyPhysicsEcs);
    b->ecs = ecs;
    b->world = desc->world;
    b->world_entity = desc->world_entity;
    b->transform = desc->transform;
    b->transform_size = t->size;
    b->pos_offset = pos_off;
    b->rot_offset = rot_off;
    b->has_scale = find_field(t, "scale", KLY_TYPE_VEC3, &b->scale_offset);
    b->resolve_shape = desc->resolve_shape;
    b->resolve_collider = desc->resolve_collider;
    b->user = desc->user;
    b->module = desc->module;

    KlyId in_world = b->world_entity ? kly_pair(KLY_ID(InWorld), b->world_entity) : 0;
    KlyId zone = kly_pair_wildcard(KLY_ID(InZone));

    KlySystemDesc push = { .name = "PhysicsSync.push", .phase = KLY_PHASE_PHYSICS_SYNC, .fn = push_system,
                           .ctx = b, .module = b->module, .order = desc->order, .main_thread = true };
    push.query.terms[PUSH_TRANSFORM] = (KlyTerm){ b->transform, KLY_ACCESS_READ, KLY_OPER_AND };
    push.query.terms[PUSH_BODY] = (KlyTerm){ KLY_ID(KlyRigidBody), KLY_ACCESS_READ, KLY_OPER_AND };
    push.query.terms[PUSH_COLLIDER] = (KlyTerm){ KLY_ID(KlyCollider), KLY_ACCESS_READ, KLY_OPER_AND };
    push.query.terms[PUSH_HANDLE] = (KlyTerm){ KLY_ID(KlyPhysicsHandle), KLY_ACCESS_WRITE, KLY_OPER_OPTIONAL };
    push.query.terms[PUSH_ZONE] = (KlyTerm){ zone, KLY_ACCESS_NONE, KLY_OPER_OPTIONAL };
    if (in_world) push.query.terms[PUSH_WORLD] = (KlyTerm){ in_world, KLY_ACCESS_NONE, KLY_OPER_AND };
    kly_system_register(ecs, &push);
    b->push_query = push.query;

    KlySystemDesc step = { .name = "PhysicsSync.step", .phase = KLY_PHASE_PHYSICS_SYNC, .fn = step_system,
                           .ctx = b, .module = b->module, .order = desc->order, .main_thread = true };
    kly_system_register(ecs, &step);

    KlySystemDesc pull = { .name = "PhysicsSync.pull", .phase = KLY_PHASE_PHYSICS_SYNC, .fn = pull_system,
                           .ctx = b, .module = b->module, .order = desc->order, .multi_threaded = true };
    pull.query.terms[PULL_TRANSFORM] = (KlyTerm){ b->transform, KLY_ACCESS_WRITE, KLY_OPER_AND };
    pull.query.terms[PULL_HANDLE] = (KlyTerm){ KLY_ID(KlyPhysicsHandle), KLY_ACCESS_WRITE, KLY_OPER_AND };
    pull.query.terms[PULL_BODY] = (KlyTerm){ KLY_ID(KlyRigidBody), KLY_ACCESS_WRITE, KLY_OPER_AND };
    pull.query.terms[PULL_ZONE] = (KlyTerm){ zone, KLY_ACCESS_NONE, KLY_OPER_OPTIONAL };
    if (in_world) pull.query.terms[PULL_WORLD] = (KlyTerm){ in_world, KLY_ACCESS_NONE, KLY_OPER_AND };
    kly_system_register(ecs, &pull);
    b->pull_query = pull.query;

    KlySystemDesc cleanup = { .name = "PhysicsSync.cleanup", .phase = KLY_PHASE_PHYSICS_SYNC, .fn = cleanup_system,
                              .ctx = b, .module = b->module, .order = desc->order, .main_thread = true };
    cleanup.query.terms[0] = (KlyTerm){ KLY_ID(KlyPhysicsHandle), KLY_ACCESS_READ, KLY_OPER_AND };
    cleanup.query.terms[1] = (KlyTerm){ KLY_ID(KlyRigidBody), KLY_ACCESS_NONE, KLY_OPER_NOT };
    kly_system_register(ecs, &cleanup);
    KlySystemDesc uncollided = cleanup; /* and those that lost their collider */
    uncollided.name = "PhysicsSync.cleanup_collider";
    uncollided.query.terms[1] = (KlyTerm){ KLY_ID(KlyCollider), KLY_ACCESS_NONE, KLY_OPER_NOT };
    kly_system_register(ecs, &uncollided);
    kly_ecs_add_relocate_hook(ecs, on_relocate, b);
    return b;
}

void kly_physics_ecs_unbind(KlyPhysicsEcs *b) {
    if (!b) return;
    kly_systems_remove_module(b->ecs, b->module);
    kly_ecs_remove_relocate_hook(b->ecs, on_relocate, b);
    /* Forget this world in every handle so later entity deletion never
     * touches it (the world may be destroyed next). */
    KlyQuery *q = kly_query_new(b->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(KlyPhysicsHandle), KLY_ACCESS_WRITE, KLY_OPER_AND } } });
    uint64_t world_tag = (uint64_t)(uintptr_t)b->world;
    KlyIter it = kly_query_iter(b->ecs, q);
    while (kly_query_next(&it)) {
        KlyPhysicsHandle *h = kly_field(&it, KlyPhysicsHandle, 0);
        for (uint32_t i = 0; i < it.count; ++i)
            if (h[i].world == world_tag) h[i].world = 0, h[i].body = 0;
    }
    kly_query_free(b->ecs, q);
    for (uint32_t i = 0; i < b->pending.len; ++i) kly_physics_shape_release((KlyShape *)b->pending.data[i].desc.shape);
    kly_vec_free(&b->pending);
    kly_vec_free(&b->descs);
    kly_vec_free(&b->ids);
    kly_vec_free(&b->made_static);
    kly_vec_free(&b->offsets);
    kly_map_free(&b->zone_slots);
    kly_map_free(&b->warned);
    kly_free(b);
}

/* ---- restoring a saved world ---- */

uint32_t kly_physics_ecs_restore_bodies(KlyPhysicsEcs *b) {
    if (!kly_physics_world_restoring(b->world)) return 0;
    uint64_t world_tag = (uint64_t)(uintptr_t)b->world;
    KlyQuery *q = kly_query_new(b->ecs, &b->push_query);
    for (KlyIter it = kly_query_iter(b->ecs, q); kly_query_next(&it);) {
        const char *tr = it.fields[PUSH_TRANSFORM];
        const KlyRigidBody *rbs = it.fields[PUSH_BODY];
        const KlyCollider *cols = it.fields[PUSH_COLLIDER];
        const KlyPhysicsHandle *handles = it.fields[PUSH_HANDLE];
        KlyDVec3 off = offset_for(b, it.ids[PUSH_ZONE]);
        for (uint32_t i = 0; i < it.count; ++i) {
            const KlyPhysicsHandle *h = handles ? &handles[i] : NULL;
            if (h && h->world == world_tag && h->body) continue;
            KlyEntity e = it.entities[i];
            if (!kly_physics_world_restore_expects(b->world, body_key(kly_entity_guid(b->ecs, e)))) continue;
            const KlyVec3 *pos = (const KlyVec3 *)(tr + (size_t)i * b->transform_size + b->pos_offset);
            const KlyQuat *rot = (const KlyQuat *)(tr + (size_t)i * b->transform_size + b->rot_offset);
            gather_body(b, b->ecs, e, &rbs[i], &cols[i], *pos, *rot, entity_scale(b, tr, i), off);
        }
    }
    kly_query_free(b->ecs, q);
    uint32_t n = b->pending.len;
    create_pending(b, b->ecs);
    for (uint32_t i = 0; i < n; ++i)
        if (b->descs.data[i].motion == KLY_MOTION_STATIC && b->ids.data[i])
            kly_vec_push(&b->made_static, ((MadePose){ b->ids.data[i], kly_physics_body_position(b->world, b->ids.data[i]),
                                                       kly_physics_body_rotation(b->world, b->ids.data[i]) }));
    return n;
}

void kly_physics_ecs_restored(KlyPhysicsEcs *b) {
    uint64_t world_tag = (uint64_t)(uintptr_t)b->world;
    KlyQuery *q = kly_query_new(b->ecs, &b->pull_query);
    for (KlyIter it = kly_query_iter(b->ecs, q); kly_query_next(&it);) {
        KlyPhysicsHandle *handles = it.fields[PULL_HANDLE];
        const KlyRigidBody *rbs = it.fields[PULL_BODY];
        KlyDVec3 off = offset_for(b, it.ids[PULL_ZONE]);
        for (uint32_t i = 0; i < it.count; ++i) {
            KlyPhysicsHandle *h = &handles[i];
            if (h->world != world_tag || !h->body) continue;
            h->awake = kly_physics_body_active(b->world, h->body);
            /* What the last pull left: a dynamic body's synced pose is its
             * simulated one, so a transform game code moved since still
             * reads as a teleport. */
            if (rbs[i].motion == KLY_MOTION_DYNAMIC) {
                h->synced_pos = to_local(kly_physics_body_position(b->world, h->body), off);
                h->synced_rot = kly_physics_body_rotation(b->world, h->body);
            } else if (rbs[i].motion == KLY_MOTION_STATIC) {
                /* Made at the transform but saved elsewhere: the transform
                 * moved after the last sync, which the next push teleports. */
                kly_vec_foreach(const MadePose, m, &b->made_static) if (m->body == h->body) {
                    KlyVec3 p = kly_physics_body_position(b->world, h->body);
                    KlyQuat r = kly_physics_body_rotation(b->world, h->body);
                    if (!same_bits(&p, &m->pos, sizeof p) || !same_bits(&r, &m->rot, sizeof r))
                        h->synced_pos.x = unsynced(); /* matches no transform */
                    break;
                }
            }
        }
    }
    kly_query_free(b->ecs, q);
    kly_vec_clear(&b->made_static);
}

bool kly_physics_ecs_transfer(KlyEcs *ecs, KlyEntity e, KlyPhysicsWorld *dst, KlyRigidTransform xf) {
    KlyPhysicsHandle *h = kly_get_mut(ecs, e, KlyPhysicsHandle);
    if (!h || !h->world || !h->body) return false;
    KlyBodyId id = kly_physics_body_transfer((KlyPhysicsWorld *)(uintptr_t)h->world, h->body, dst, xf);
    if (!id) return false;
    h->world = (uint64_t)(uintptr_t)dst;
    h->body = id;
    h->pull_next = true;
    return true;
}
