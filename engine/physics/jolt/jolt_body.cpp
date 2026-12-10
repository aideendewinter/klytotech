// Klytotech physics — bodies: creation in a stable order, state access,
// forces, and transfer between worlds.
#include "jolt_internal.h"

#include <Jolt/Core/QuickSort.h>
#include <Jolt/Physics/Collision/GroupFilter.h>

using namespace kly_jolt;

namespace {

JPH::EMotionType to_jph_motion(KlyMotionType m) {
    switch (m) {
    case KLY_MOTION_STATIC: return JPH::EMotionType::Static;
    case KLY_MOTION_KINEMATIC: return JPH::EMotionType::Kinematic;
    default: return JPH::EMotionType::Dynamic;
    }
}

KlyMotionType to_kly_motion(JPH::EMotionType m) {
    switch (m) {
    case JPH::EMotionType::Static: return KLY_MOTION_STATIC;
    case JPH::EMotionType::Kinematic: return KLY_MOTION_KINEMATIC;
    default: return KLY_MOTION_DYNAMIC;
    }
}

uint32_t auto_layer(const KlyBodyDesc &d) {
    if (d.layer != KLY_LAYER_AUTO && d.layer < KLY_LAYER_COUNT) return d.layer;
    if (d.sensor) return KLY_LAYER_SENSOR;
    switch (d.motion) {
    case KLY_MOTION_STATIC: return KLY_LAYER_STATIC;
    case KLY_MOTION_KINEMATIC: return KLY_LAYER_KINEMATIC;
    default: return KLY_LAYER_DYNAMIC;
    }
}

// KlyBodyDesc.collide_mask: every body's collision group carries its mask
// (group id) and its layer (sub group id); a pair collides only when each
// one's mask has the other's layer. A pure function of the two bodies, so
// the simulation stays deterministic; all-ones masks change nothing.
class MaskFilter final : public JPH::GroupFilter {
public:
    bool CanCollide(const JPH::CollisionGroup &a, const JPH::CollisionGroup &b) const override {
        return admits(a.GetGroupID(), b.GetSubGroupID()) && admits(b.GetGroupID(), a.GetSubGroupID());
    }

private:
    static bool admits(JPH::CollisionGroup::GroupID mask, JPH::CollisionGroup::SubGroupID layer) {
        return layer >= 32 || ((mask >> layer) & 1u) != 0;
    }
};

// One filter for every world, in static storage (embedded: bodies' refs
// never free it), so nothing is allocated for it.
const JPH::GroupFilter *mask_filter() {
    static const MaskFilter f;
    static const bool embedded = (f.SetEmbedded(), true);
    (void)embedded;
    return &f;
}

JPH::CollisionGroup mask_group(uint32_t mask, uint32_t layer) {
    return JPH::CollisionGroup(mask_filter(), mask ? mask : ~0u, layer);
}

JPH::BodyCreationSettings settings_from(const KlyBodyDesc &d) {
    JPH::BodyCreationSettings s(shape_of(d.shape), JPH::RVec3(to_jph(d.position)), to_jph(d.rotation),
                                to_jph_motion(d.motion), (JPH::ObjectLayer)auto_layer(d));
    s.mLinearVelocity = to_jph(d.linear_velocity);
    s.mAngularVelocity = to_jph(d.angular_velocity);
    s.mUserData = d.user_data;
    s.mFriction = d.friction;
    s.mRestitution = d.restitution;
    s.mLinearDamping = d.linear_damping;
    s.mAngularDamping = d.angular_damping;
    s.mGravityFactor = d.gravity_factor;
    s.mIsSensor = d.sensor;
    s.mAllowSleeping = d.allow_sleeping;
    s.mMotionQuality = d.continuous ? JPH::EMotionQuality::LinearCast : JPH::EMotionQuality::Discrete;
    s.mCollisionGroup = mask_group(d.collide_mask, auto_layer(d));
    // Dynamic and kinematic bodies may switch between the two at runtime.
    s.mAllowDynamicOrKinematic = d.motion != KLY_MOTION_STATIC;
    // Kinematic sensors (triggers carried by animation) must see statics too.
    if (d.sensor) s.mCollideKinematicVsNonDynamic = true;
    if (d.mass > 0.0f) {
        s.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        s.mMassPropertiesOverride.mMass = d.mass;
    }
    return s;
}

struct Order {
    uint64_t key;
    uint32_t index;
};

}  // namespace

extern "C" KlyBodyDesc kly_physics_body_desc(const KlyShape *shape, KlyMotionType motion) {
    KlyBodyDesc d = {};
    d.shape = shape;
    d.rotation = KlyQuat{ 0, 0, 0, 1 };
    d.motion = motion;
    d.friction = 0.2f;
    d.linear_damping = 0.05f;
    d.angular_damping = 0.05f;
    d.gravity_factor = 1.0f;
    d.allow_sleeping = true;
    return d;
}

JPH::Body *kly_jolt::create_body(KlyPhysicsWorld *w, const JPH::BodyCreationSettings &s, uint64_t key) {
    JPH::Body *b = w->restore && key ? restore_claim_body(w, s, key) : nullptr;
    if (!b) b = w->system.GetBodyInterfaceNoLock().CreateBody(s);
    if (b) world_note_body(w, b->GetID(), s.mUserData, key);
    return b;
}

static JPH::Body *create_one(KlyPhysicsWorld *w, const KlyBodyDesc &d) {
    if (!d.shape) {
        kly_log_error("physics: body without a shape");
        return nullptr;
    }
    JPH::Body *b = create_body(w, settings_from(d), d.key);
    if (!b) {
        kly_log_error("physics: world is full (%u bodies)", w->system.GetMaxBodies());
        return nullptr;
    }
    return b;
}

static JPH::EActivation activation_for(const KlyBodyDesc &d) {
    return d.start_asleep || d.motion == KLY_MOTION_STATIC ? JPH::EActivation::DontActivate : JPH::EActivation::Activate;
}

extern "C" KlyBodyId kly_physics_body_create(KlyPhysicsWorld *w, const KlyBodyDesc *desc) {
    JPH::Body *b = create_one(w, *desc);
    if (!b) return KLY_BODY_NONE;
    w->system.GetBodyInterface().AddBody(b->GetID(), activation_for(*desc));
    return to_kly_id(b->GetID());
}

extern "C" uint32_t kly_physics_body_create_batch(KlyPhysicsWorld *w, const KlyBodyDesc *descs, uint32_t count,
                                                  KlyBodyId *out) {
    if (count == 0) return 0;
    // Body ids are handed out in creation order, so sorting here makes ids
    // (and with them Jolt's internal ordering) independent of the order the
    // caller happened to gather the descriptors in.
    JPH::Array<Order> order(count);
    for (uint32_t i = 0; i < count; ++i) order[i] = Order{ descs[i].sort_key, i };
    JPH::QuickSort(order.begin(), order.end(), [](const Order &a, const Order &b) {
        return a.key != b.key ? a.key < b.key : a.index < b.index;
    });
    JPH::Array<JPH::BodyID> awake, asleep;
    awake.reserve(count);
    uint32_t created = 0;
    for (uint32_t i = 0; i < count; ++i) out[i] = KLY_BODY_NONE;
    for (const Order &o : order) {
        JPH::Body *b = create_one(w, descs[o.index]);
        if (!b) break;
        out[o.index] = to_kly_id(b->GetID());
        (activation_for(descs[o.index]) == JPH::EActivation::Activate ? awake : asleep).push_back(b->GetID());
        created++;
    }
    JPH::BodyInterface &bi = w->system.GetBodyInterface();
    // One broadphase batch per activation mode. AddBodiesPrepare may reorder
    // the arrays, but only as a function of their (deterministic) contents.
    for (int pass = 0; pass < 2; ++pass) {
        JPH::Array<JPH::BodyID> &ids = pass == 0 ? awake : asleep;
        if (ids.empty()) continue;
        JPH::BodyInterface::AddState st = bi.AddBodiesPrepare(ids.data(), (int)ids.size());
        bi.AddBodiesFinalize(ids.data(), (int)ids.size(), st,
                             pass == 0 ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
    }
    return created;
}

extern "C" void kly_physics_body_destroy(KlyPhysicsWorld *w, KlyBodyId body) {
    JPH::BodyID id = to_jph_id(body);
    JPH::BodyInterface &bi = w->system.GetBodyInterface();
    if (!kly_physics_body_valid(w, body)) return;
    constraints_drop_body(w, id);
    if (bi.IsAdded(id)) bi.RemoveBody(id);
    bi.DestroyBody(id);
}

extern "C" void kly_physics_body_destroy_batch(KlyPhysicsWorld *w, const KlyBodyId *bodies, uint32_t count) {
    JPH::Array<JPH::BodyID> ids;
    ids.reserve(count);
    for (uint32_t i = 0; i < count; ++i)
        if (kly_physics_body_valid(w, bodies[i])) ids.push_back(to_jph_id(bodies[i]));
    if (ids.empty()) return;
    for (JPH::BodyID id : ids) constraints_drop_body(w, id);
    JPH::BodyInterface &bi = w->system.GetBodyInterface();
    JPH::Array<JPH::BodyID> added;
    for (JPH::BodyID id : ids)
        if (bi.IsAdded(id)) added.push_back(id);
    if (!added.empty()) bi.RemoveBodies(added.data(), (int)added.size());
    bi.DestroyBodies(ids.data(), (int)ids.size());
}

extern "C" bool kly_physics_body_valid(const KlyPhysicsWorld *w, KlyBodyId body) {
    if (body == KLY_BODY_NONE) return false;
    return w->system.GetBodyLockInterfaceNoLock().TryGetBody(to_jph_id(body)) != nullptr;
}

// ---- state ----

#define BI(w) ((w)->system.GetBodyInterface())

extern "C" KlyVec3 kly_physics_body_position(const KlyPhysicsWorld *w, KlyBodyId b) {
    return to_kly(JPH::Vec3(BI(w).GetPosition(to_jph_id(b))));
}
extern "C" KlyQuat kly_physics_body_rotation(const KlyPhysicsWorld *w, KlyBodyId b) {
    return to_kly(BI(w).GetRotation(to_jph_id(b)));
}
extern "C" void kly_physics_body_set_transform(KlyPhysicsWorld *w, KlyBodyId b, KlyVec3 pos, KlyQuat rot) {
    BI(w).SetPositionAndRotation(to_jph_id(b), JPH::RVec3(to_jph(pos)), to_jph(rot).Normalized(),
                                 JPH::EActivation::Activate);
}
extern "C" void kly_physics_body_move_kinematic(KlyPhysicsWorld *w, KlyBodyId b, KlyVec3 pos, KlyQuat rot) {
    BI(w).MoveKinematic(to_jph_id(b), JPH::RVec3(to_jph(pos)), to_jph(rot).Normalized(), w->fixed_dt);
}
extern "C" KlyVec3 kly_physics_body_linear_velocity(const KlyPhysicsWorld *w, KlyBodyId b) {
    return to_kly(BI(w).GetLinearVelocity(to_jph_id(b)));
}
extern "C" KlyVec3 kly_physics_body_angular_velocity(const KlyPhysicsWorld *w, KlyBodyId b) {
    return to_kly(BI(w).GetAngularVelocity(to_jph_id(b)));
}
extern "C" void kly_physics_body_set_linear_velocity(KlyPhysicsWorld *w, KlyBodyId b, KlyVec3 v) {
    BI(w).SetLinearVelocity(to_jph_id(b), to_jph(v));
}
extern "C" void kly_physics_body_set_angular_velocity(KlyPhysicsWorld *w, KlyBodyId b, KlyVec3 v) {
    BI(w).SetAngularVelocity(to_jph_id(b), to_jph(v));
}
extern "C" void kly_physics_body_add_force(KlyPhysicsWorld *w, KlyBodyId b, KlyVec3 f) {
    BI(w).AddForce(to_jph_id(b), to_jph(f));
}
extern "C" void kly_physics_body_add_force_at(KlyPhysicsWorld *w, KlyBodyId b, KlyVec3 f, KlyVec3 p) {
    BI(w).AddForce(to_jph_id(b), to_jph(f), JPH::RVec3(to_jph(p)));
}
extern "C" void kly_physics_body_add_torque(KlyPhysicsWorld *w, KlyBodyId b, KlyVec3 t) {
    BI(w).AddTorque(to_jph_id(b), to_jph(t));
}
extern "C" void kly_physics_body_add_impulse(KlyPhysicsWorld *w, KlyBodyId b, KlyVec3 i) {
    BI(w).AddImpulse(to_jph_id(b), to_jph(i));
}
extern "C" void kly_physics_body_add_impulse_at(KlyPhysicsWorld *w, KlyBodyId b, KlyVec3 i, KlyVec3 p) {
    BI(w).AddImpulse(to_jph_id(b), to_jph(i), JPH::RVec3(to_jph(p)));
}
extern "C" void kly_physics_body_add_angular_impulse(KlyPhysicsWorld *w, KlyBodyId b, KlyVec3 i) {
    BI(w).AddAngularImpulse(to_jph_id(b), to_jph(i));
}
extern "C" KlyMotionType kly_physics_body_motion(const KlyPhysicsWorld *w, KlyBodyId b) {
    return to_kly_motion(BI(w).GetMotionType(to_jph_id(b)));
}
extern "C" void kly_physics_body_set_motion(KlyPhysicsWorld *w, KlyBodyId b, KlyMotionType m) {
    BI(w).SetMotionType(to_jph_id(b), to_jph_motion(m), JPH::EActivation::Activate);
}
extern "C" uint32_t kly_physics_body_layer(const KlyPhysicsWorld *w, KlyBodyId b) {
    return BI(w).GetObjectLayer(to_jph_id(b));
}
extern "C" void kly_physics_body_set_layer(KlyPhysicsWorld *w, KlyBodyId b, uint32_t layer) {
    if (layer == KLY_LAYER_AUTO || layer >= KLY_LAYER_COUNT) return;
    BI(w).SetObjectLayer(to_jph_id(b), (JPH::ObjectLayer)layer);
    JPH::BodyLockWrite lock(w->system.GetBodyLockInterface(), to_jph_id(b));
    if (lock.Succeeded() && lock.GetBody().GetCollisionGroup().GetGroupFilter() == mask_filter())
        lock.GetBody().GetCollisionGroup().SetSubGroupID(layer);
}
extern "C" float kly_physics_body_mass(const KlyPhysicsWorld *w, KlyBodyId b) {
    JPH::BodyLockRead lock(w->system.GetBodyLockInterface(), to_jph_id(b));
    if (!lock.Succeeded()) return 0.0f;
    const JPH::MotionProperties *mp = lock.GetBody().GetMotionPropertiesUnchecked();
    if (!mp || lock.GetBody().IsStatic()) return 0.0f;
    float inv = mp->GetInverseMassUnchecked();
    return inv > 0.0f ? 1.0f / inv : 0.0f;
}
extern "C" void kly_physics_body_set_friction(KlyPhysicsWorld *w, KlyBodyId b, float f) {
    BI(w).SetFriction(to_jph_id(b), f);
}
extern "C" void kly_physics_body_set_restitution(KlyPhysicsWorld *w, KlyBodyId b, float r) {
    BI(w).SetRestitution(to_jph_id(b), r);
}
extern "C" float kly_physics_body_friction(const KlyPhysicsWorld *w, KlyBodyId b) { return BI(w).GetFriction(to_jph_id(b)); }
extern "C" float kly_physics_body_restitution(const KlyPhysicsWorld *w, KlyBodyId b) {
    return BI(w).GetRestitution(to_jph_id(b));
}
extern "C" uint64_t kly_physics_body_user_data(const KlyPhysicsWorld *w, KlyBodyId b) {
    return BI(w).GetUserData(to_jph_id(b));
}
extern "C" void kly_physics_body_set_user_data(KlyPhysicsWorld *w, KlyBodyId b, uint64_t u) {
    JPH::BodyID id = to_jph_id(b);
    BI(w).SetUserData(id, u);
    uint32_t idx = id.GetIndex();
    uint64_t key = idx < w->key_by_index.size() && w->id_by_index[idx] == id.GetIndexAndSequenceNumber() ? w->key_by_index[idx] : 0;
    world_note_body(w, id, u, key);
    characters_user_data_changed(w, id, JPH::CharacterID(), u);
}
extern "C" uint64_t kly_physics_body_key(const KlyPhysicsWorld *w, KlyBodyId b) {
    JPH::BodyID id = to_jph_id(b);
    uint32_t idx = id.GetIndex();
    return idx < w->key_by_index.size() && w->id_by_index[idx] == id.GetIndexAndSequenceNumber() ? w->key_by_index[idx] : 0;
}
extern "C" const KlyShape *kly_physics_body_shape(const KlyPhysicsWorld *w, KlyBodyId b) {
    JPH::RefConst<JPH::Shape> s = BI(w).GetShape(to_jph_id(b));
    return kly_shape_of(s.GetPtr());  // the body keeps it alive
}
extern "C" bool kly_physics_body_active(const KlyPhysicsWorld *w, KlyBodyId b) { return BI(w).IsActive(to_jph_id(b)); }
extern "C" void kly_physics_body_wake(KlyPhysicsWorld *w, KlyBodyId b) { BI(w).ActivateBody(to_jph_id(b)); }
extern "C" void kly_physics_body_sleep(KlyPhysicsWorld *w, KlyBodyId b) { BI(w).DeactivateBody(to_jph_id(b)); }

// ---- transfer ----

static JPH::Vec3 rotate(KlyQuat q, JPH::Vec3Arg v) { return to_jph(q).Normalized() * v; }

extern "C" KlyBodyId kly_physics_body_transfer(KlyPhysicsWorld *src, KlyBodyId body, KlyPhysicsWorld *dst,
                                               KlyRigidTransform xf) {
    JPH::BodyID id = to_jph_id(body);
    JPH::BodyCreationSettings s;
    bool active;
    uint32_t idx = id.GetIndex();
    uint64_t key = idx < src->key_by_index.size() && src->id_by_index[idx] == id.GetIndexAndSequenceNumber()
                       ? src->key_by_index[idx] : 0;
    {
        JPH::BodyLockRead lock(src->system.GetBodyLockInterface(), id);
        if (!lock.Succeeded()) return KLY_BODY_NONE;
        const JPH::Body &b = lock.GetBody();
        s = b.GetBodyCreationSettings();
        active = b.IsActive();
    }
    // Position in double so a large zone offset folded into the translation
    // costs a single rounding.
    JPH::Vec3 p = JPH::Vec3(s.mPosition);
    KlyDVec3 dp = physics_dquat_rotate(xf.rotation, kly_dv3(p.GetX(), p.GetY(), p.GetZ()));
    dp = kly_dv3_add(dp, xf.translation);
    s.mPosition = JPH::RVec3((float)dp.x, (float)dp.y, (float)dp.z);
    s.mRotation = (to_jph(xf.rotation).Normalized() * s.mRotation).Normalized();
    s.mLinearVelocity = rotate(xf.rotation, s.mLinearVelocity);
    s.mAngularVelocity = rotate(xf.rotation, s.mAngularVelocity);
    // Keep the motion type switchable as it was at creation.
    s.mAllowDynamicOrKinematic = s.mMotionType != JPH::EMotionType::Static;

    JPH::Body *nb = create_body(dst, s, key);  // the body keeps its save identity
    if (!nb) {
        kly_log_error("physics: transfer target world is full");
        return KLY_BODY_NONE;
    }
    JPH::BodyID new_id = nb->GetID();
    // Remove from src before adding to dst: when src == dst the old body must
    // not collide with its own copy.
    kly_physics_body_destroy(src, body);
    dst->system.GetBodyInterface().AddBody(new_id, active ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
    return to_kly_id(new_id);
}
