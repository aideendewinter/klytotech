// Klytotech physics — worlds: lifetime, fixed stepping, rebasing, contact
// events and the state hash.
#include "jolt_internal.h"

#include <Jolt/Core/QuickSort.h>
#include <Jolt/Physics/Collision/ContactListener.h>

#include <mutex>
#include <new>

using namespace kly_jolt;

// ---- contact collection (runs on Jolt worker threads: record only) ----

void ContactCollector::record(KlyContactType type, const JPH::Body &b1, const JPH::Body &b2,
                              const JPH::ContactManifold &m) {
    KlyContactEvent e = {};
    e.type = type;
    e.body_a = to_kly_id(b1.GetID());
    e.body_b = to_kly_id(b2.GetID());
    e.user_a = b1.GetUserData();
    e.user_b = b2.GetUserData();
    e.sub_a = m.mSubShapeID1.GetValue();
    e.sub_b = m.mSubShapeID2.GetValue();
    JPH::Vec3 sum = JPH::Vec3::sZero();
    JPH::uint n = (JPH::uint)m.mRelativeContactPointsOn1.size();
    for (JPH::uint i = 0; i < n; ++i) sum += JPH::Vec3(m.GetWorldSpaceContactPointOn1(i));
    e.point = to_kly(n ? sum / (float)n : JPH::Vec3(m.mBaseOffset));
    e.normal = to_kly(m.mWorldSpaceNormal);
    e.penetration = m.mPenetrationDepth;
    e.sensor = b1.IsSensor() || b2.IsSensor();
    if (e.body_a > e.body_b) {
        KlyBodyId tb = e.body_a; e.body_a = e.body_b; e.body_b = tb;
        uint64_t tu = e.user_a; e.user_a = e.user_b; e.user_b = tu;
        uint32_t ts = e.sub_a; e.sub_a = e.sub_b; e.sub_b = ts;
        e.normal = KlyVec3{ -e.normal.x, -e.normal.y, -e.normal.z };
    }
    std::lock_guard<JPH::Mutex> guard(lock);
    pending.push_back(e);
}

void ContactCollector::OnContactAdded(const JPH::Body &b1, const JPH::Body &b2, const JPH::ContactManifold &m,
                                      JPH::ContactSettings &) {
    record(KLY_CONTACT_BEGIN, b1, b2, m);
}

void ContactCollector::OnContactPersisted(const JPH::Body &b1, const JPH::Body &b2, const JPH::ContactManifold &m,
                                          JPH::ContactSettings &) {
    if (report_persisted) record(KLY_CONTACT_PERSIST, b1, b2, m);
}

void ContactCollector::OnContactRemoved(const JPH::SubShapeIDPair &pair) {
    KlyContactEvent e = {};
    e.type = KLY_CONTACT_END;
    e.body_a = to_kly_id(pair.GetBody1ID());
    e.body_b = to_kly_id(pair.GetBody2ID());
    e.sub_a = pair.GetSubShapeID1().GetValue();
    e.sub_b = pair.GetSubShapeID2().GetValue();
    if (e.body_a > e.body_b) {
        KlyBodyId tb = e.body_a; e.body_a = e.body_b; e.body_b = tb;
        uint32_t ts = e.sub_a; e.sub_a = e.sub_b; e.sub_b = ts;
    }
    std::lock_guard<JPH::Mutex> guard(lock);
    pending.push_back(e);
}

static bool event_less(const KlyContactEvent &a, const KlyContactEvent &b) {
    if (a.body_a != b.body_a) return a.body_a < b.body_a;
    if (a.body_b != b.body_b) return a.body_b < b.body_b;
    if (a.sub_a != b.sub_a) return a.sub_a < b.sub_a;
    if (a.sub_b != b.sub_b) return a.sub_b < b.sub_b;
    return a.type < b.type;
}

static uint64_t known_user(const KlyPhysicsWorld *w, KlyBodyId id) {
    JPH::BodyID jid = to_jph_id(id);
    uint32_t idx = jid.GetIndex();
    if (idx < w->id_by_index.size() && w->id_by_index[idx] == jid.GetIndexAndSequenceNumber())
        return w->user_by_index[idx];
    return 0;
}

static void publish_contacts(KlyPhysicsWorld *w) {
    w->events.clear();
    w->events.swap(w->contacts.pending);  // both keep their capacity
    for (KlyContactEvent &e : w->events)
        if (e.type == KLY_CONTACT_END) {
            e.user_a = known_user(w, e.body_a);
            e.user_b = known_user(w, e.body_b);
            const JPH::BodyLockInterface &li = w->system.GetBodyLockInterfaceNoLock();
            const JPH::Body *a = li.TryGetBody(to_jph_id(e.body_a));
            const JPH::Body *b = li.TryGetBody(to_jph_id(e.body_b));
            e.sensor = (a && a->IsSensor()) || (b && b->IsSensor());
        }
    // The collector saw events in thread-timing order; sorting by a total
    // order makes the published list deterministic.
    if (!w->events.empty()) JPH::QuickSort(w->events.begin(), w->events.end(), event_less);
}

// ---- world lifetime ----

void kly_jolt::world_note_body(KlyPhysicsWorld *w, JPH::BodyID id, uint64_t user_data, uint64_t key) {
    uint32_t idx = id.GetIndex();
    if (idx >= w->id_by_index.size()) {
        w->id_by_index.resize(idx + 1, 0xffffffffu);
        w->user_by_index.resize(idx + 1, 0);
        w->key_by_index.resize(idx + 1, 0);
    }
    w->id_by_index[idx] = id.GetIndexAndSequenceNumber();
    w->user_by_index[idx] = user_data;
    w->key_by_index[idx] = key;
}

void kly_jolt::world_reset_system(KlyPhysicsWorld *w) {
    w->system.~PhysicsSystem();
    new (&w->system) JPH::PhysicsSystem();
    w->system.Init(w->max_bodies, 0, w->max_pairs, w->max_contacts, *w->layers, *w->layers, *w->layers);
    w->system.SetContactListener(&w->contacts);
    w->system.SetGravity(to_jph(w->gravity));
    w->id_by_index.clear();
    w->user_by_index.clear();
    w->key_by_index.clear();
    w->contacts.pending.clear();
    w->events.clear();
}

extern "C" KlyPhysicsWorld *kly_physics_world_create(KlyPhysics *phys, const KlyPhysicsWorldDesc *desc) {
    KlyPhysicsWorldDesc d = desc ? *desc : KlyPhysicsWorldDesc{};
    uint32_t max_bodies = d.max_bodies ? d.max_bodies : 65536;
    uint32_t max_pairs = d.max_body_pairs ? d.max_body_pairs : 65536;
    uint32_t max_contacts = d.max_contact_constraints ? d.max_contact_constraints : 16384;
    uint32_t temp_bytes = d.temp_allocator_bytes ? d.temp_allocator_bytes : 16u << 20;

    void *mem = kly_alloc_aligned(sizeof(KlyPhysicsWorld), alignof(KlyPhysicsWorld));
    KlyPhysicsWorld *w = new (mem) KlyPhysicsWorld();
    w->phys = phys;
    w->layers = new LayerTable(d.static_user_layers);
    w->temp = new JPH::TempAllocatorImpl(temp_bytes);
    w->max_bodies = max_bodies;
    w->max_pairs = max_pairs;
    w->max_contacts = max_contacts;
    w->next_constraint_priority = 1;
    w->system.Init(max_bodies, 0, max_pairs, max_contacts, *w->layers, *w->layers, *w->layers);
    w->system.SetContactListener(&w->contacts);
    w->contacts.report_persisted = d.report_persisted_contacts;
    w->gravity = d.has_gravity ? d.gravity : KlyVec3{ 0.0f, -9.81f, 0.0f };
    w->system.SetGravity(to_jph(w->gravity));
    w->fixed_dt = d.fixed_dt > 0.0f ? d.fixed_dt : 1.0f / 60.0f;
    w->collision_steps = d.collision_steps ? (int)d.collision_steps : 1;
    w->next_character_id = 1;
    phys->world_count++;
    return w;
}

extern "C" void kly_physics_world_destroy(KlyPhysicsWorld *w) {
    if (!w) return;
    restore_discard(w);
    constraints_destroy_all(w);
    while (!w->characters.empty()) kly_physics_character_destroy(w->characters.back());
    JPH::BodyInterface &bi = w->system.GetBodyInterfaceNoLock();
    w->system.GetBodies(w->scratch_ids);
    if (!w->scratch_ids.empty()) {
        bi.RemoveBodies(w->scratch_ids.data(), (int)w->scratch_ids.size());
        bi.DestroyBodies(w->scratch_ids.data(), (int)w->scratch_ids.size());
    }
    w->phys->world_count--;
    JPH::TempAllocator *temp = w->temp;
    LayerTable *layers = w->layers;
    w->~KlyPhysicsWorld();
    delete temp;
    delete layers;
    kly_free_aligned(w);
}

extern "C" KlyPhysics *kly_physics_world_context(const KlyPhysicsWorld *w) { return w->phys; }

extern "C" void kly_physics_world_set_gravity(KlyPhysicsWorld *w, KlyVec3 g) {
    w->gravity = g;
    w->system.SetGravity(to_jph(g));
}

extern "C" KlyVec3 kly_physics_world_gravity(const KlyPhysicsWorld *w) { return w->gravity; }
extern "C" float kly_physics_world_fixed_dt(const KlyPhysicsWorld *w) { return w->fixed_dt; }

extern "C" void kly_physics_world_set_layers_collide(KlyPhysicsWorld *w, uint32_t a, uint32_t b, bool collide) {
    w->layers->set(a, b, collide);
}

extern "C" bool kly_physics_world_layers_collide(const KlyPhysicsWorld *w, uint32_t a, uint32_t b) {
    return a < KLY_LAYER_COUNT && b < KLY_LAYER_COUNT && w->layers->get(a, b);
}

// ---- stepping ----

extern "C" void kly_physics_world_step(KlyPhysicsWorld *w) {
    // A restore nobody finished: whatever was recreated takes its state now.
    if (w->restore) kly_physics_world_restore_finish(w);
    world_apply_rebase(w);
    characters_update(w, w->fixed_dt);
    JPH::EPhysicsUpdateError err = w->system.Update(w->fixed_dt, w->collision_steps, w->temp, w->phys->jobs);
    // Stale queue entries still hold job references; release them before
    // the step returns so nothing outlives it.
    w->phys->jobs->drain();
    if (err != JPH::EPhysicsUpdateError::None)
        kly_log_warn("physics: step %llu overflowed (error mask 0x%x)", (unsigned long long)w->steps, (unsigned)err);
    publish_contacts(w);
    w->steps++;
}

extern "C" uint32_t kly_physics_world_advance(KlyPhysicsWorld *w, double dt) {
    w->accumulator += dt;
    uint32_t n = 0;
    // Tolerate rounding so dt == fixed_dt always runs exactly one step.
    double step = w->fixed_dt, eps = step * 1e-6;
    while (w->accumulator + eps >= step) {
        kly_physics_world_step(w);
        w->accumulator -= step;
        n++;
    }
    if (w->accumulator < 0.0) w->accumulator = 0.0;
    return n;
}

extern "C" uint64_t kly_physics_world_step_count(const KlyPhysicsWorld *w) { return w->steps; }
extern "C" uint32_t kly_physics_world_body_count(const KlyPhysicsWorld *w) {
    if (!w->restore) return w->system.GetNumBodies();
    // Slots a pending restore holds for bodies not made yet don't count.
    uint32_t n = 0;
    const JPH::BodyLockInterface &li = w->system.GetBodyLockInterfaceNoLock();
    JPH::BodyIDVector ids;
    w->system.GetBodies(ids);
    for (JPH::BodyID id : ids) {
        const JPH::Body *b = li.TryGetBody(id);
        n += b && b->IsInBroadPhase();
    }
    return n;
}
extern "C" void kly_physics_world_optimize(KlyPhysicsWorld *w) { w->system.OptimizeBroadPhase(); }

extern "C" const KlyContactEvent *kly_physics_world_contacts(const KlyPhysicsWorld *w, uint32_t *count) {
    if (count) *count = (uint32_t)w->events.size();
    return w->events.empty() ? nullptr : w->events.data();
}

// ---- rebasing ----

extern "C" void kly_physics_rebase(KlyPhysicsWorld *w, KlyDVec3 offset) {
    w->rebase_offset = kly_dv3_add(w->rebase_offset, offset);
    w->rebase_pending = true;
}

extern "C" void kly_physics_world_apply_rebase(KlyPhysicsWorld *w) { world_apply_rebase(w); }
extern "C" bool kly_physics_rebase_pending(const KlyPhysicsWorld *w) { return w->rebase_pending; }
extern "C" KlyDVec3 kly_physics_world_origin_offset(const KlyPhysicsWorld *w) { return w->origin_offset; }

static float shift(float p, double off) { return (float)((double)p + off); }

void kly_jolt::world_apply_rebase(KlyPhysicsWorld *w) {
    if (!w->rebase_pending) return;
    KlyDVec3 off = w->rebase_offset;
    w->rebase_pending = false;
    w->rebase_offset = kly_dv3(0, 0, 0);
    w->origin_offset = kly_dv3_add(w->origin_offset, off);
    if (off.x == 0.0 && off.y == 0.0 && off.z == 0.0) return;

    // Shift the internal centre-of-mass position directly: going through
    // SetPosition would round twice (origin <-> COM) and reset sleep timers.
    // Contact caches are body-relative, so they stay valid.
    w->system.GetBodies(w->scratch_ids);
    const JPH::BodyLockInterface &li = w->system.GetBodyLockInterfaceNoLock();
    uint32_t moved = 0;
    for (JPH::BodyID id : w->scratch_ids) {
        JPH::Body *b = li.TryGetBody(id);
        if (!b || !b->IsInBroadPhase()) continue;  // a pending restore's placeholder
        w->scratch_ids[moved++] = id;
        JPH::RVec3 com = b->GetCenterOfMassPosition();
        JPH::Vec3 target(shift(com.GetX(), off.x), shift(com.GetY(), off.y), shift(com.GetZ(), off.z));
        if (b->IsStatic()) {
            // Statics have no motion properties. Their COM offset is zero for
            // every primitive, mesh and heightfield, which makes this exact
            // too; offset compounds get one extra rounding.
            JPH::Vec3 com_local = b->GetShape()->GetCenterOfMass();
            b->SetPositionAndRotationInternal(target - b->GetRotation() * com_local, b->GetRotation(), false);
        } else {
            b->AddPositionStep(target - com);
        }
        b->CalculateWorldSpaceBoundsInternal();
    }
    if (moved) broadphase_of(w).NotifyBodiesAABBChanged(w->scratch_ids.data(), (int)moved);
    JPH::Vec3 offf((float)off.x, (float)off.y, (float)off.z);
    for (KlyCharacter *ch : w->characters) character_rebase(ch, offf);
}

// ---- state hash ----

namespace {
struct StateHash {
    uint64_t h = 0x9e3779b97f4a7c15ull;
    void u(uint64_t v) { h = kly_hash_combine(h, v); }
    void f(float v) {
        uint32_t bits;
        memcpy(&bits, &v, sizeof bits);
        u(bits);
    }
    void v3(JPH::Vec3Arg v) { f(v.GetX()), f(v.GetY()), f(v.GetZ()); }
    void q(JPH::QuatArg v) { f(v.GetX()), f(v.GetY()), f(v.GetZ()), f(v.GetW()); }
};
}  // namespace

extern "C" uint64_t kly_physics_world_state_hash(const KlyPhysicsWorld *w) {
    JPH::BodyIDVector ids;
    w->system.GetBodies(ids);
    JPH::QuickSort(ids.begin(), ids.end());
    const JPH::BodyLockInterface &li = w->system.GetBodyLockInterfaceNoLock();
    StateHash h;
    for (JPH::BodyID id : ids) {
        const JPH::Body *b = li.TryGetBody(id);
        if (!b || !b->IsInBroadPhase()) continue;
        h.u(id.GetIndexAndSequenceNumber());
        h.v3(JPH::Vec3(b->GetCenterOfMassPosition()));
        h.q(b->GetRotation());
        h.v3(b->GetLinearVelocity());
        h.v3(b->GetAngularVelocity());
        h.u(b->IsActive());
    }
    for (const KlyCharacter *ch : w->characters) {
        h.v3(JPH::Vec3(ch->cv->GetPosition()));
        h.v3(ch->cv->GetLinearVelocity());
        h.u((uint64_t)ch->cv->GetGroundState());
    }
    return h.h;
}
