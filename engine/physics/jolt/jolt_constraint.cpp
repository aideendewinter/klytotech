// Klytotech physics — constraints between bodies: fixed, point, hinge and
// distance joints, removed with either of their bodies. Each takes the next
// per-world priority, which orders it in the solver independently of where
// Jolt's constraint manager keeps it.
#include "jolt_internal.h"

#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>

using namespace kly_jolt;

static constexpr uint32_t kIndexBits = 20;
static constexpr uint32_t kIndexMask = (1u << kIndexBits) - 1;

static ConstraintSlot *slot_of(const KlyPhysicsWorld *w, KlyJointId id) {
    uint32_t index = (id & kIndexMask);
    if (!index || index > w->constraints.size()) return nullptr;
    const ConstraintSlot &s = w->constraints[index - 1];
    if (!s.c || (s.gen & (0xffffffffu >> kIndexBits)) != id >> kIndexBits) return nullptr;
    return const_cast<ConstraintSlot *>(&s);
}

static JPH::TwoBodyConstraintSettings *settings_for(const KlyJointDesc &d, JPH::Vec3Arg pa, JPH::Vec3Arg pb) {
    switch (d.type) {
    case KLY_JOINT_FIXED: {
        auto *s = new JPH::FixedConstraintSettings();
        s->mAutoDetectPoint = true;
        return s;
    }
    case KLY_JOINT_POINT: {
        auto *s = new JPH::PointConstraintSettings();
        s->mPoint1 = s->mPoint2 = JPH::RVec3(pa);
        return s;
    }
    case KLY_JOINT_HINGE: {
        auto *s = new JPH::HingeConstraintSettings();
        JPH::Vec3 axis = to_jph(d.axis);
        axis = axis.IsNearZero() ? JPH::Vec3::sAxisY() : axis.Normalized();
        JPH::Vec3 normal = axis.GetNormalizedPerpendicular();
        s->mPoint1 = s->mPoint2 = JPH::RVec3(pa);
        s->mHingeAxis1 = s->mHingeAxis2 = axis;
        s->mNormalAxis1 = s->mNormalAxis2 = normal;
        return s;
    }
    case KLY_JOINT_DISTANCE: {
        auto *s = new JPH::DistanceConstraintSettings();
        s->mPoint1 = JPH::RVec3(pa);
        s->mPoint2 = JPH::RVec3(pb);
        s->mMinDistance = d.min_distance;
        s->mMaxDistance = d.max_distance;
        return s;
    }
    }
    return nullptr;
}

extern "C" KlyJointId kly_physics_joint_create(KlyPhysicsWorld *w, const KlyJointDesc *d) {
    if (!d || d->type > KLY_JOINT_DISTANCE) return KLY_JOINT_NONE;
    const JPH::BodyLockInterface &li = w->system.GetBodyLockInterfaceNoLock();
    JPH::Body *a = li.TryGetBody(to_jph_id(d->body_a));
    JPH::Body *b = d->body_b ? li.TryGetBody(to_jph_id(d->body_b)) : &JPH::Body::sFixedToWorld;
    if (!a || !b || a == b || !a->IsInBroadPhase() || (d->body_b && !b->IsInBroadPhase())) {
        kly_log_error("physics: constraint between invalid bodies");
        return KLY_JOINT_NONE;
    }
    uint32_t priority = 0, entry = 0;
    bool claimed = w->restore && d->key && restore_claim_constraint(w, d->key, &priority, &entry);
    if (!claimed) priority = w->next_constraint_priority++;
    JPH::Ref<JPH::TwoBodyConstraintSettings> s = settings_for(*d, to_jph(d->point_a), to_jph(d->point_b));
    s->mConstraintPriority = priority;
    JPH::Ref<JPH::TwoBodyConstraint> c = s->Create(*a, *b);
    if (!c) return KLY_JOINT_NONE;

    uint32_t index;
    if (w->constraint_free) {
        index = w->constraint_free - 1;
        w->constraint_free = w->constraints[index].next_free;
    } else {
        if (w->constraints.size() >= kIndexMask) {
            kly_log_error("physics: too many constraints");
            return KLY_JOINT_NONE;
        }
        index = (uint32_t)w->constraints.size();
        w->constraints.push_back(ConstraintSlot{});
    }
    ConstraintSlot &slot = w->constraints[index];
    slot.c = c;
    slot.key = d->key;
    slot.a = a->GetID();
    slot.b = d->body_b ? b->GetID() : JPH::BodyID();
    slot.type = (uint8_t)d->type;
    slot.next_free = 0;
    w->constraint_count++;
    w->system.AddConstraint(c);
    if (claimed) restore_bind_constraint(w, entry, index);
    return ((slot.gen & (0xffffffffu >> kIndexBits)) << kIndexBits) | (index + 1);
}

static void destroy_slot(KlyPhysicsWorld *w, uint32_t index) {
    ConstraintSlot &s = w->constraints[index];
    w->system.RemoveConstraint(s.c);
    s.c = nullptr;
    s.key = 0;
    s.gen++;
    s.next_free = w->constraint_free;
    w->constraint_free = index + 1;
    w->constraint_count--;
}

extern "C" void kly_physics_joint_destroy(KlyPhysicsWorld *w, KlyJointId id) {
    ConstraintSlot *s = slot_of(w, id);
    if (s) destroy_slot(w, (uint32_t)(s - w->constraints.data()));
}

extern "C" bool kly_physics_joint_valid(const KlyPhysicsWorld *w, KlyJointId id) {
    return slot_of(w, id) != nullptr;
}

extern "C" uint32_t kly_physics_world_joint_count(const KlyPhysicsWorld *w) { return w->constraint_count; }

void kly_jolt::constraints_drop_body(KlyPhysicsWorld *w, JPH::BodyID body) {
    if (!w->constraint_count) return;
    for (uint32_t i = 0; i < w->constraints.size(); ++i) {
        const ConstraintSlot &s = w->constraints[i];
        if (s.c && (s.a == body || s.b == body)) destroy_slot(w, i);
    }
}

void kly_jolt::constraints_destroy_all(KlyPhysicsWorld *w) {
    for (uint32_t i = 0; i < w->constraints.size(); ++i)
        if (w->constraints[i].c) destroy_slot(w, i);
}
