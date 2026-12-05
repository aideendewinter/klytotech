// Klytotech physics — Jolt backend internals. Only the .cpp files in this
// directory include Jolt; everything else sees include/kly/physics.h.
#pragma once

#include <Jolt/Jolt.h>

#include <Jolt/Core/FixedSizeFreeList.h>
#include <Jolt/Core/JobSystemWithBarrier.h>
#include <Jolt/Core/Mutex.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhase.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>
#include <Jolt/Physics/Constraints/TwoBodyConstraint.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include "../physics_internal.h"
#include "kly/log.h"
#include "kly/mem.h"

namespace kly_jolt {

constexpr uint32_t kBroadPhaseNonMoving = 0;
constexpr uint32_t kBroadPhaseMoving = 1;
constexpr uint32_t kBroadPhaseSensor = 2;
constexpr uint32_t kBroadPhaseCount = 3;

// ---- conversions ----

inline JPH::Vec3 to_jph(KlyVec3 v) { return JPH::Vec3(v.x, v.y, v.z); }
inline KlyVec3 to_kly(JPH::Vec3Arg v) { return KlyVec3{ v.GetX(), v.GetY(), v.GetZ() }; }
inline JPH::Quat to_jph(KlyQuat q) {
    if (q.x == 0.0f && q.y == 0.0f && q.z == 0.0f && q.w == 0.0f) return JPH::Quat::sIdentity();
    return JPH::Quat(q.x, q.y, q.z, q.w);
}
inline KlyQuat to_kly(JPH::QuatArg q) { return KlyQuat{ q.GetX(), q.GetY(), q.GetZ(), q.GetW() }; }

// KlyBodyId is the Jolt BodyID plus one, so 0 can mean "none".
inline JPH::BodyID to_jph_id(KlyBodyId id) {
    return id == KLY_BODY_NONE ? JPH::BodyID() : JPH::BodyID(id - 1);
}
inline KlyBodyId to_kly_id(JPH::BodyID id) {
    return id.IsInvalid() ? KLY_BODY_NONE : id.GetIndexAndSequenceNumber() + 1;
}

// ---- job system ----

// Runs Jolt's job graph on the engine job system (or inline when there is
// none). Jolt's simulation results do not depend on which thread runs a job.
class JobSystem final : public JPH::JobSystemWithBarrier {
public:
    JPH_OVERRIDE_NEW_DELETE

    explicit JobSystem(PhysicsJobQueue *queue);
    ~JobSystem() override;

    int GetMaxConcurrency() const override;
    JobHandle CreateJob(const char *name, JPH::ColorArg color, const JobFunction &fn,
                        JPH::uint32 deps) override;
    void CreateJobs(const char *name, JPH::ColorArg color, const JobFunction &fn, JobHandle *out,
                    JPH::uint32 count, JPH::uint32 deps) override;
    // Waits until every job queued so far has finished and been released.
    void drain();

protected:
    void QueueJob(Job *job) override;
    void QueueJobs(Job **jobs, JPH::uint count) override;
    void FreeJob(Job *job) override;

private:
    class Node : public Job {
    public:
        Node(const char *name, JPH::ColorArg color, JPH::JobSystem *js, const JobFunction &fn,
             JPH::uint32 deps)
            : Job(name, color, js, fn, deps) {}
    };
    Job *allocate(const char *name, JPH::ColorArg color, const JobFunction &fn, JPH::uint32 deps);
    static void run(void *arg);

    PhysicsJobQueue *queue_;
    JPH::FixedSizeFreeList<Node> jobs_;
};

// ---- layers ----

class LayerTable final : public JPH::BroadPhaseLayerInterface,
                         public JPH::ObjectVsBroadPhaseLayerFilter,
                         public JPH::ObjectLayerPairFilter {
public:
    JPH_OVERRIDE_NEW_DELETE

    explicit LayerTable(uint16_t static_user_layers);
    void set(uint32_t a, uint32_t b, bool collide);
    bool get(uint32_t a, uint32_t b) const { return (pairs_[a] >> b) & 1u; }

    JPH::uint GetNumBroadPhaseLayers() const override { return kBroadPhaseCount; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override {
        return JPH::BroadPhaseLayer((JPH::uint8)broadphase_[layer < KLY_LAYER_COUNT ? (uint32_t)layer : (uint32_t)KLY_LAYER_DYNAMIC]);
    }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char *GetBroadPhaseLayerName(JPH::BroadPhaseLayer) const override { return "kly"; }
#endif
    bool ShouldCollide(JPH::ObjectLayer layer, JPH::BroadPhaseLayer bp) const override {
        return layer < KLY_LAYER_COUNT && ((bp_mask_[layer] >> (JPH::BroadPhaseLayer::Type)bp) & 1u);
    }
    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
        return a < KLY_LAYER_COUNT && b < KLY_LAYER_COUNT && get(a, b);
    }

private:
    void rebuild_bp_masks();
    uint16_t pairs_[KLY_LAYER_COUNT];
    uint8_t broadphase_[KLY_LAYER_COUNT];
    uint8_t bp_mask_[KLY_LAYER_COUNT];
};

// ---- contacts ----

class ContactCollector final : public JPH::ContactListener {
public:
    void OnContactAdded(const JPH::Body &b1, const JPH::Body &b2, const JPH::ContactManifold &m,
                        JPH::ContactSettings &settings) override;
    void OnContactPersisted(const JPH::Body &b1, const JPH::Body &b2, const JPH::ContactManifold &m,
                            JPH::ContactSettings &settings) override;
    void OnContactRemoved(const JPH::SubShapeIDPair &pair) override;

    bool report_persisted = false;
    JPH::Mutex lock;
    JPH::Array<KlyContactEvent> pending;  // filled during the step, any order

private:
    void record(KlyContactType type, const JPH::Body &b1, const JPH::Body &b2, const JPH::ContactManifold &m);
};

}  // namespace kly_jolt

// ---- public opaque types ----

struct KlyPhysics {
    PhysicsJobQueue *queue;
    kly_jolt::JobSystem *jobs;
    JPH::Mutex cache_lock;
    KlyMap cache;            // content hash -> JPH::Shape* (holds one reference)
    uint32_t world_count;
};

struct KlyCharacter {
    KlyPhysicsWorld *world;
    JPH::Ref<JPH::CharacterVirtual> cv;
    KlyVec3 desired;
    float step_height;
    float stick_down;
    uint64_t key;            // KlyCharacterDesc.key (saves)
    bool swimming;           // kly_physics_character_set_swimming: no gravity, desired is 3D
};

namespace kly_jolt {

// A constraint slot; ids are (generation << 20) | (index + 1).
struct ConstraintSlot {
    JPH::Ref<JPH::TwoBodyConstraint> c;  // null while free
    uint64_t key;
    JPH::BodyID a, b;                    // b is invalid when attached to the world
    uint32_t gen;
    uint32_t next_free;                  // index + 1 of the next free slot, 0 = none
    uint8_t type;
};

// A saved state being restored (jolt_save.cpp).
struct RestorePlan;

}  // namespace kly_jolt

struct KlyPhysicsWorld {
    KlyPhysics *phys;
    JPH::PhysicsSystem system;
    kly_jolt::LayerTable *layers;
    JPH::TempAllocator *temp;
    kly_jolt::ContactCollector contacts;
    JPH::Array<KlyContactEvent> events;  // published, sorted
    // Last known user data per body index (contact END events can name
    // bodies that were destroyed since).
    JPH::Array<uint64_t> user_by_index;
    JPH::Array<uint32_t> id_by_index;
    JPH::Array<uint64_t> key_by_index;      // KlyBodyDesc.key of the live body
    uint32_t max_bodies, max_pairs, max_contacts;
    JPH::Array<kly_jolt::ConstraintSlot> constraints;
    uint32_t constraint_free;               // index + 1 of the first free slot
    uint32_t constraint_count;
    uint32_t next_constraint_priority;
    kly_jolt::RestorePlan *restore;          // pending restore, see kly_physics_world_restore_begin
    JPH::Array<KlyCharacter *> characters;  // creation order
    JPH::CharacterVsCharacterCollisionSimple character_vs_character;
    uint32_t next_character_id;
    KlyVec3 gravity;
    float fixed_dt;
    int collision_steps;
    double accumulator;
    uint64_t steps;
    bool rebase_pending;
    KlyDVec3 rebase_offset;
    KlyDVec3 origin_offset;
    JPH::BodyIDVector scratch_ids;
};

namespace kly_jolt {

// Shape helpers (jolt_shape.cpp).
inline const JPH::Shape *shape_of(const KlyShape *s) { return reinterpret_cast<const JPH::Shape *>(s); }
inline KlyShape *kly_shape_of(const JPH::Shape *s) { return reinterpret_cast<KlyShape *>(const_cast<JPH::Shape *>(s)); }
void shape_cache_release_all(KlyPhysics *phys);

// World helpers (jolt_world.cpp).
void world_note_body(KlyPhysicsWorld *w, JPH::BodyID id, uint64_t user_data, uint64_t key);
void world_apply_rebase(KlyPhysicsWorld *w);
// Destroys and re-initialises the Jolt system of a world without bodies,
// characters or constraints (body id allocation starts over).
void world_reset_system(KlyPhysicsWorld *w);

// Bodies (jolt_body.cpp): creates (not adds) a body, with its saved id when
// a pending restore expects `key`.
JPH::Body *create_body(KlyPhysicsWorld *w, const JPH::BodyCreationSettings &s, uint64_t key);

// Constraints (jolt_constraint.cpp).
void constraints_drop_body(KlyPhysicsWorld *w, JPH::BodyID body);
void constraints_destroy_all(KlyPhysicsWorld *w);

// Restoring (jolt_save.cpp). The claim functions return what the saved
// state had for a key (and take it out of the plan); false = not expected.
JPH::Body *restore_claim_body(KlyPhysicsWorld *w, const JPH::BodyCreationSettings &s, uint64_t key);
bool restore_claim_character(KlyPhysicsWorld *w, uint64_t key, bool inner, JPH::CharacterID *id,
                             JPH::BodyID *inner_id, uint32_t *entry);
void restore_bind_character(KlyPhysicsWorld *w, uint32_t entry, KlyCharacter *ch);
bool restore_claim_constraint(KlyPhysicsWorld *w, uint64_t key, uint32_t *priority, uint32_t *entry);
void restore_bind_constraint(KlyPhysicsWorld *w, uint32_t entry, uint32_t slot);
void restore_forget_character(KlyPhysicsWorld *w, KlyCharacter *ch);
void restore_discard(KlyPhysicsWorld *w);

// Characters (jolt_character.cpp).
void characters_update(KlyPhysicsWorld *w, float dt);
void character_rebase(KlyCharacter *ch, JPH::Vec3Arg offset);
// Fills what Jolt's saved state leaves out of a character's contacts (the
// other side's user data, material and character) from the world as it is.
void character_refresh_contacts(KlyPhysicsWorld *w, KlyCharacter *ch);
// Contacts with `body` (or, with an invalid body, with `character`) take
// the new user data.
void characters_user_data_changed(KlyPhysicsWorld *w, JPH::BodyID body, JPH::CharacterID character, uint64_t user_data);

// The broadphase behind the world's query interface (the system owns it).
inline JPH::BroadPhase &broadphase_of(KlyPhysicsWorld *w) {
    return const_cast<JPH::BroadPhase &>(static_cast<const JPH::BroadPhase &>(w->system.GetBroadPhaseQuery()));
}

}  // namespace kly_jolt
