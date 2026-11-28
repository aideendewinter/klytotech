// Klytotech physics — saving and restoring a world's simulation state.
//
// Blob (little-endian, version 1):
//   u32 'KPHY', u32 version
//   f32 fixed_dt, u32 collision_steps, u64 steps, f64 accumulator
//   f64x3 origin_offset, u8 rebase_pending, f64x3 rebase_offset
//   f32x3 gravity, u16 x 16 layer table rows
//   u32 next_character_id, u32 next_constraint_priority
//   u32 slot_count, per slot: u8 kind (0 free, 1 body, 2 a character's
//     inner body), u8 sequence number; bodies: u64 key, u64 shape hash,
//     u8 motion type, u16 layer, f32 friction, f32 restitution,
//     blob Jolt body state (SaveBodyState: activity, pose, velocities,
//     forces, sleep test)
//   u32 free_count, u32 slot... (free list, head first)
//   u32 character_count, per character (update order): u64 key, u32 id,
//     u32 inner body (KlyBodyId, 0 = none), u64 shape hash, f32x3 desired
//     velocity, blob CharacterVirtual::SaveState
//   u32 constraint_count, per constraint (priority order): u64 key, u32
//     priority, u8 type, u32 body a, u32 body b (KlyBodyId), blob
//     Constraint::SaveState
//   blob Jolt global state (previous step's dt, gravity)
//   blob Jolt contact cache (body pairs, manifolds, accumulated impulses)
// where blob = u32 length + bytes.
//
// Jolt's body state stream doesn't name the body, so restoring needs the
// same ids: the slot table reproduces Jolt's body allocator (per slot the
// sequence number, and the free list order), and keys tell which body made
// again takes which slot.
#include "jolt_internal.h"

#include <Jolt/Core/QuickSort.h>
#include <Jolt/Physics/Body/BodyManager.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/StateRecorder.h>

#include <string.h>

using namespace kly_jolt;

namespace {

constexpr uint32_t kMagic = 0x5948504bu;  // "KPHY"
constexpr uint32_t kVersion = 1;

enum : uint8_t { SLOT_FREE = 0, SLOT_BODY = 1, SLOT_INNER = 2 };

// ---- byte streams ----

class Out {
public:
    JPH::Array<uint8_t> b;
    void bytes(const void *p, size_t n) {
        size_t at = b.size();
        b.resize(at + n);
        if (n) memcpy(b.data() + at, p, n);
    }
    void u8(uint8_t v) { bytes(&v, 1); }
    void u16(uint16_t v) { bytes(&v, 2); }
    void u32(uint32_t v) { bytes(&v, 4); }
    void u64(uint64_t v) { bytes(&v, 8); }
    void f32(float v) { bytes(&v, 4); }
    void f64(double v) { bytes(&v, 8); }
    void blob(const JPH::Array<uint8_t> &v) {
        u32((uint32_t)v.size());
        bytes(v.data(), v.size());
    }
};

class In {
public:
    const uint8_t *base, *p, *end;
    bool failed = false;
    In(const uint8_t *data, size_t n) : base(data), p(data), end(data + n) {}
    bool take(void *out, size_t n) {
        if (failed || (size_t)(end - p) < n) {
            failed = true;
            memset(out, 0, n);
            return false;
        }
        memcpy(out, p, n);
        p += n;
        return true;
    }
    uint8_t u8() { uint8_t v; take(&v, 1); return v; }
    uint16_t u16() { uint16_t v; take(&v, 2); return v; }
    uint32_t u32() { uint32_t v; take(&v, 4); return v; }
    uint64_t u64() { uint64_t v; take(&v, 8); return v; }
    float f32() { float v; take(&v, 4); return v; }
    double f64() { double v; take(&v, 8); return v; }
    // A length-prefixed blob: its offset from the start and its length.
    void blob(uint32_t *off, uint32_t *len) {
        *len = u32();
        if (failed || (size_t)(end - p) < *len) {
            failed = true;
            *off = *len = 0;
            return;
        }
        *off = (uint32_t)(p - base);
        p += *len;
    }
};

// Jolt state streams over memory.
class Recorder final : public JPH::StateRecorder {
public:
    JPH::Array<uint8_t> out;
    const uint8_t *src = nullptr;
    size_t len = 0, pos = 0;
    bool failed = false;

    Recorder() = default;
    Recorder(const uint8_t *data, size_t n) : src(data), len(n) {}
    void WriteBytes(const void *d, size_t n) override {
        size_t at = out.size();
        out.resize(at + n);
        if (n) memcpy(out.data() + at, d, n);
    }
    void ReadBytes(void *d, size_t n) override {
        if (failed || len - pos < n) {
            failed = true;
            memset(d, 0, n);
            return;
        }
        memcpy(d, src + pos, n);
        pos += n;
    }
    bool IsEOF() const override { return pos >= len; }
    bool IsFailed() const override { return failed; }
    bool consumed() const { return !failed && pos == len; }
};

// The body manager behind a system's lock interface (its body list holds
// the free list Jolt allocates ids from).
struct BodyManagerAccess : JPH::BodyLockInterface {
    static const JPH::BodyManager &of(const JPH::PhysicsSystem &s) {
        const JPH::BodyLockInterface &li = s.GetBodyLockInterfaceNoLock();
        return static_cast<const BodyManagerAccess &>(li).mBodyManager;
    }
};

// Freed entries of the body list link to the next free index (shifted by
// one, low bit set); the list ends with all bits set.
uint32_t free_next(const JPH::Body *b) { return (uint32_t)KLY_MIN((uintptr_t)b >> 1, (uintptr_t)UINT32_MAX); }

// The free list, head first. False if it isn't one chain over every freed slot.
bool free_list(const JPH::BodyVector &bodies, JPH::Array<uint32_t> &out) {
    uint32_t n = (uint32_t)bodies.size(), count = 0;
    JPH::Array<uint8_t> referenced(n, 0);
    for (uint32_t i = 0; i < n; ++i)
        if (!JPH::BodyManager::sIsValidBodyPointer(bodies[i])) {
            count++;
            uint32_t next = free_next(bodies[i]);
            if (next < n) referenced[next] = 1;
        }
    out.clear();
    if (!count) return true;
    uint32_t cur = n;
    for (uint32_t i = 0; i < n && cur == n; ++i)
        if (!JPH::BodyManager::sIsValidBodyPointer(bodies[i]) && !referenced[i]) cur = i;
    while (cur < n && !JPH::BodyManager::sIsValidBodyPointer(bodies[cur]) && out.size() < count) {
        out.push_back(cur);
        cur = free_next(bodies[cur]);
    }
    return out.size() == count;
}

uint64_t shape_hash(const JPH::Shape *s) { return s ? s->GetUserData() : 0; }

class ContactsBetweenLive final : public JPH::StateRecorderFilter {
public:
    const JPH::BodyLockInterface *li = nullptr;
    const KlyMap *restored = nullptr;  // restore: full ids of bodies whose state was restored
    bool live(const JPH::BodyID &id) const {
        const JPH::Body *b = li->TryGetBody(id);
        return b && b->IsInBroadPhase();
    }
    bool ShouldSaveContact(const JPH::BodyID &a, const JPH::BodyID &b) const override { return live(a) && live(b); }
    bool ShouldRestoreContact(const JPH::BodyID &a, const JPH::BodyID &b) const override {
        return kly_map_has(restored, a.GetIndexAndSequenceNumber()) && kly_map_has(restored, b.GetIndexAndSequenceNumber());
    }
};

}  // namespace

// ---- the plan of a pending restore ----

namespace kly_jolt {

struct PlanSlot {
    uint32_t id;       // the saved body id (index and sequence number)
    uint8_t kind;
    uint8_t motion;
    uint16_t layer;
    float friction, restitution;
    uint64_t key, shape;
    uint32_t off, len; // body state
    bool dummy;        // a placeholder holds the slot
    bool claimed;      // a body was made again in it
};

struct PlanCharacter {
    uint64_t key, shape;
    uint32_t id;
    KlyBodyId inner;
    KlyVec3 desired;
    uint32_t off, len;
    KlyCharacter *ch;
    bool claimed;
};

struct PlanConstraint {
    uint64_t key;
    uint32_t priority;
    uint8_t type;
    KlyBodyId a, b;
    uint32_t off, len;
    uint32_t slot;     // constraint slot + 1 once made again
    bool claimed;
};

struct Scalars {
    float fixed_dt;
    uint32_t collision_steps;
    uint64_t steps;
    double accumulator;
    KlyDVec3 origin_offset, rebase_offset;
    bool rebase_pending;
    KlyVec3 gravity;
    uint16_t layers[KLY_LAYER_COUNT];
    uint32_t next_character_id, next_constraint_priority;
};

struct RestorePlan {
    JPH_OVERRIDE_NEW_DELETE
    JPH::Array<uint8_t> blob;
    Scalars sc = {};
    JPH::Array<PlanSlot> slots;
    JPH::Array<uint32_t> free_order;
    JPH::Array<PlanCharacter> chars;
    JPH::Array<PlanConstraint> cons;
    uint32_t global_off = 0, global_len = 0, contacts_off = 0, contacts_len = 0;
    KlyMap body_keys = {}, char_keys = {}, cons_keys = {};  // key -> index
    JPH::Ref<JPH::Shape> placeholder;
    ~RestorePlan() {
        kly_map_free(&body_keys);
        kly_map_free(&char_keys);
        kly_map_free(&cons_keys);
    }
};

}  // namespace kly_jolt

// Parses a blob. With plan, fills it (offsets into the blob).
static bool parse(const uint8_t *data, size_t size, RestorePlan *plan) {
    In in(data, size);
    if (in.u32() != kMagic) return false;
    uint32_t version = in.u32();
    if (version < 1 || version > kVersion) {
        kly_log_warn("physics: saved state version %u is not supported", version);
        return false;
    }
    Scalars sc = {};
    sc.fixed_dt = in.f32();
    sc.collision_steps = in.u32();
    sc.steps = in.u64();
    sc.accumulator = in.f64();
    sc.origin_offset = kly_dv3(in.f64(), in.f64(), in.f64());
    sc.rebase_pending = in.u8() != 0;
    sc.rebase_offset = kly_dv3(in.f64(), in.f64(), in.f64());
    sc.gravity = KlyVec3{ in.f32(), in.f32(), in.f32() };
    for (uint32_t i = 0; i < KLY_LAYER_COUNT; ++i) sc.layers[i] = in.u16();
    sc.next_character_id = in.u32();
    sc.next_constraint_priority = in.u32();
    uint32_t nslots = in.u32();
    if (in.failed || nslots > JPH::BodyID::cMaxBodyIndex + 1 || nslots > (size_t)(in.end - in.p) / 2) return false;
    if (plan) {
        plan->sc = sc;
        plan->slots.resize(nslots);
    }
    uint32_t free_slots = 0;
    for (uint32_t i = 0; i < nslots && !in.failed; ++i) {
        PlanSlot s = {};
        s.kind = in.u8();
        uint8_t seq = in.u8();
        s.id = JPH::BodyID(i, seq).GetIndexAndSequenceNumber();
        if (s.kind > SLOT_INNER) return false;
        if (s.kind == SLOT_FREE) free_slots++;
        else {
            s.key = in.u64();
            s.shape = in.u64();
            s.motion = in.u8();
            s.layer = in.u16();
            s.friction = in.f32();
            s.restitution = in.f32();
            in.blob(&s.off, &s.len);
            if (s.motion > (uint8_t)JPH::EMotionType::Dynamic || s.layer >= KLY_LAYER_COUNT) return false;
        }
        if (plan) plan->slots[i] = s;
    }
    uint32_t nfree = in.u32();
    if (in.failed || nfree != free_slots) return false;
    JPH::Array<uint8_t> seen(nslots, 0);
    for (uint32_t i = 0; i < nfree && !in.failed; ++i) {
        uint32_t slot = in.u32();
        if (slot >= nslots || seen[slot] || (plan ? plan->slots[slot].kind : SLOT_FREE) != SLOT_FREE) return false;
        seen[slot] = 1;
        if (plan) plan->free_order.push_back(slot);
    }
    uint32_t nchars = in.u32();
    if (in.failed || nchars > (size_t)(in.end - in.p) / 32) return false;
    for (uint32_t i = 0; i < nchars && !in.failed; ++i) {
        PlanCharacter c = {};
        c.key = in.u64();
        c.id = in.u32();
        c.inner = in.u32();
        c.shape = in.u64();
        c.desired = KlyVec3{ in.f32(), in.f32(), in.f32() };
        in.blob(&c.off, &c.len);
        if (c.inner) {
            uint32_t idx = JPH::BodyID(c.inner - 1).GetIndex();
            if (idx >= nslots || (plan && plan->slots[idx].kind != SLOT_INNER)) return false;
        }
        if (plan) plan->chars.push_back(c);
    }
    uint32_t ncons = in.u32();
    if (in.failed || ncons > (size_t)(in.end - in.p) / 25) return false;
    for (uint32_t i = 0; i < ncons && !in.failed; ++i) {
        PlanConstraint c = {};
        c.key = in.u64();
        c.priority = in.u32();
        c.type = in.u8();
        c.a = in.u32();
        c.b = in.u32();
        in.blob(&c.off, &c.len);
        if (c.type > KLY_JOINT_DISTANCE) return false;
        if (plan) plan->cons.push_back(c);
    }
    uint32_t goff, glen, coff, clen;
    in.blob(&goff, &glen);
    in.blob(&coff, &clen);
    if (in.failed || in.p != in.end) return false;
    if (plan) {
        plan->global_off = goff;
        plan->global_len = glen;
        plan->contacts_off = coff;
        plan->contacts_len = clen;
    }
    return true;
}

// ---- saving ----

extern "C" void *kly_physics_world_save(const KlyPhysicsWorld *cw, size_t *size) {
    KlyPhysicsWorld *w = const_cast<KlyPhysicsWorld *>(cw);
    if (w->restore) {
        // Nothing has stepped since the state was loaded: it still holds.
        void *copy = kly_alloc(w->restore->blob.size());
        memcpy(copy, w->restore->blob.data(), w->restore->blob.size());
        if (size) *size = w->restore->blob.size();
        return copy;
    }
    Out o;
    o.u32(kMagic);
    o.u32(kVersion);
    o.f32(w->fixed_dt);
    o.u32((uint32_t)w->collision_steps);
    o.u64(w->steps);
    o.f64(w->accumulator);
    o.f64(w->origin_offset.x), o.f64(w->origin_offset.y), o.f64(w->origin_offset.z);
    o.u8(w->rebase_pending);
    o.f64(w->rebase_offset.x), o.f64(w->rebase_offset.y), o.f64(w->rebase_offset.z);
    o.f32(w->gravity.x), o.f32(w->gravity.y), o.f32(w->gravity.z);
    for (uint32_t a = 0; a < KLY_LAYER_COUNT; ++a) {
        uint16_t row = 0;
        for (uint32_t b = 0; b < KLY_LAYER_COUNT; ++b) row |= (uint16_t)((w->layers->get(a, b) ? 1u : 0u) << b);
        o.u16(row);
    }
    o.u32(w->next_character_id);
    o.u32(w->next_constraint_priority);

    KlyMap inner = {};
    for (const KlyCharacter *ch : w->characters)
        if (!ch->cv->GetInnerBodyID().IsInvalid()) kly_map_set(&inner, ch->cv->GetInnerBodyID().GetIndex(), 1);
    const JPH::BodyVector &bodies = BodyManagerAccess::of(w->system).GetBodies();
    uint32_t n = (uint32_t)bodies.size();
    o.u32(n);
    for (uint32_t i = 0; i < n; ++i) {
        const JPH::Body *b = bodies[i];
        if (!JPH::BodyManager::sIsValidBodyPointer(b)) {
            uint32_t last = i < w->id_by_index.size() ? w->id_by_index[i] : 0xffffffffu;
            o.u8(SLOT_FREE);
            o.u8(last == 0xffffffffu ? 0 : JPH::BodyID(last).GetSequenceNumber());
            continue;
        }
        JPH::BodyID id = b->GetID();
        o.u8(kly_map_has(&inner, i) ? SLOT_INNER : SLOT_BODY);
        o.u8(id.GetSequenceNumber());
        bool noted = i < w->key_by_index.size() && w->id_by_index[i] == id.GetIndexAndSequenceNumber();
        o.u64(noted ? w->key_by_index[i] : 0);
        o.u64(shape_hash(b->GetShape()));
        o.u8((uint8_t)b->GetMotionType());
        o.u16((uint16_t)b->GetObjectLayer());
        o.f32(b->GetFriction());
        o.f32(b->GetRestitution());
        Recorder r;
        w->system.SaveBodyState(*b, r);
        o.blob(r.out);
    }
    kly_map_free(&inner);
    JPH::Array<uint32_t> order;
    if (!free_list(bodies, order)) {
        // Not expected; ids made after a restore would differ from here on.
        kly_log_warn("physics: body free list is not a single chain; saving it by index");
        order.clear();
        for (uint32_t i = n; i-- > 0;)
            if (!JPH::BodyManager::sIsValidBodyPointer(bodies[i])) order.push_back(i);
    }
    o.u32((uint32_t)order.size());
    for (uint32_t i : order) o.u32(i);

    o.u32((uint32_t)w->characters.size());
    for (const KlyCharacter *ch : w->characters) {
        o.u64(ch->key);
        o.u32(ch->cv->GetID().GetValue());
        o.u32(to_kly_id(ch->cv->GetInnerBodyID()));
        o.u64(shape_hash(ch->cv->GetShape()));
        o.f32(ch->desired.x), o.f32(ch->desired.y), o.f32(ch->desired.z);
        Recorder r;
        ch->cv->SaveState(r);
        o.blob(r.out);
    }

    // In priority order (unique per constraint): independent of which slot
    // each one happens to take.
    JPH::Array<const ConstraintSlot *> cons;
    for (const ConstraintSlot &s : w->constraints)
        if (s.c) cons.push_back(&s);
    JPH::QuickSort(cons.begin(), cons.end(), [](const ConstraintSlot *a, const ConstraintSlot *b) {
        return a->c->GetConstraintPriority() < b->c->GetConstraintPriority();
    });
    o.u32((uint32_t)cons.size());
    for (const ConstraintSlot *sp : cons) {
        const ConstraintSlot &s = *sp;
        o.u64(s.key);
        o.u32(s.c->GetConstraintPriority());
        o.u8(s.type);
        o.u32(to_kly_id(s.a));
        o.u32(to_kly_id(s.b));
        Recorder r;
        s.c->SaveState(r);
        o.blob(r.out);
    }

    Recorder global;
    w->system.SaveState(global, JPH::EStateRecorderState::Global);
    o.blob(global.out);
    ContactsBetweenLive filter;
    filter.li = &w->system.GetBodyLockInterfaceNoLock();
    Recorder contacts;
    w->system.SaveState(contacts, JPH::EStateRecorderState::Contacts, &filter);
    o.blob(contacts.out);

    void *out = kly_alloc(o.b.size() ? o.b.size() : 1);
    if (o.b.size()) memcpy(out, o.b.data(), o.b.size());
    if (size) *size = o.b.size();
    return out;
}

extern "C" bool kly_physics_world_save_valid(const void *data, size_t size) {
    if (!data || size < 8) return false;
    RestorePlan plan;  // the slot kinds are needed to check the free list
    return parse((const uint8_t *)data, size, &plan);
}

// ---- restoring ----

static void destroy_placeholder(KlyPhysicsWorld *w, PlanSlot &s) {
    if (!s.dummy) return;
    w->system.GetBodyInterfaceNoLock().DestroyBody(JPH::BodyID(s.id));
    s.dummy = false;
}

void kly_jolt::restore_discard(KlyPhysicsWorld *w) {
    RestorePlan *plan = w->restore;
    if (!plan) return;
    for (PlanSlot &s : plan->slots) destroy_placeholder(w, s);
    w->restore = nullptr;
    delete plan;
}

extern "C" bool kly_physics_world_restore_begin(KlyPhysicsWorld *w, const void *data, size_t size) {
    restore_discard(w);
    if (w->system.GetNumBodies() || !w->characters.empty() || w->constraint_count) {
        kly_log_error("physics: a restore needs a world without bodies, characters or joints");
        return false;
    }
    RestorePlan *plan = new RestorePlan();
    plan->blob.resize(size);
    if (size) memcpy(plan->blob.data(), data, size);
    if (size < 8 || !parse(plan->blob.data(), size, plan)) {
        kly_log_error("physics: saved state is corrupt");
        delete plan;
        return false;
    }
    if (plan->slots.size() > w->max_bodies) {
        kly_log_error("physics: saved state has %u body slots, the world holds %u", (uint32_t)plan->slots.size(),
                      w->max_bodies);
        delete plan;
        return false;
    }
    const Scalars &sc = plan->sc;
    if (sc.fixed_dt != w->fixed_dt || (int)sc.collision_steps != w->collision_steps)
        kly_log_warn("physics: saved state was stepped at another rate; it won't continue exactly");

    // Fresh allocator, then the saved world's settings and counters.
    w->gravity = sc.gravity;
    world_reset_system(w);
    w->steps = sc.steps;
    w->accumulator = sc.accumulator;
    w->origin_offset = sc.origin_offset;
    w->rebase_pending = false;  // set again when the restore finishes
    w->rebase_offset = kly_dv3(0, 0, 0);
    for (uint32_t a = 0; a < KLY_LAYER_COUNT; ++a)
        for (uint32_t b = a; b < KLY_LAYER_COUNT; ++b) w->layers->set(a, b, ((sc.layers[a] >> b) & 1u) != 0);
    w->next_character_id = sc.next_character_id;
    w->next_constraint_priority = sc.next_constraint_priority;

    // Every slot gets a placeholder with its saved id, in index order (which
    // sets each slot's sequence number); freeing the free ones from the tail
    // of the saved free list to its head rebuilds that list exactly.
    plan->placeholder = new JPH::SphereShape(0.5f);
    JPH::BodyCreationSettings ps(plan->placeholder, JPH::RVec3::sZero(), JPH::Quat::sIdentity(),
                                 JPH::EMotionType::Static, (JPH::ObjectLayer)KLY_LAYER_STATIC);
    JPH::BodyInterface &bi = w->system.GetBodyInterfaceNoLock();
    for (uint32_t i = 0; i < plan->slots.size(); ++i) {
        PlanSlot &s = plan->slots[i];
        JPH::Body *b = bi.CreateBodyWithID(JPH::BodyID(s.id), ps);
        if (!b) {
            kly_log_error("physics: could not reserve body slot %u", i);
            w->restore = plan;
            restore_discard(w);
            return false;
        }
        s.dummy = true;
        world_note_body(w, b->GetID(), 0, 0);
    }
    for (uint32_t k = (uint32_t)plan->free_order.size(); k-- > 0;) destroy_placeholder(w, plan->slots[plan->free_order[k]]);

    for (uint32_t i = 0; i < plan->slots.size(); ++i) {
        const PlanSlot &s = plan->slots[i];
        if (s.kind != SLOT_BODY || !s.key) continue;
        if (!kly_map_set(&plan->body_keys, s.key, i))
            kly_log_warn("physics: saved state has two bodies with key %016llx", (unsigned long long)s.key);
    }
    for (uint32_t i = 0; i < plan->chars.size(); ++i)
        if (plan->chars[i].key && !kly_map_set(&plan->char_keys, plan->chars[i].key, i))
            kly_log_warn("physics: saved state has two characters with key %016llx", (unsigned long long)plan->chars[i].key);
    for (uint32_t i = 0; i < plan->cons.size(); ++i)
        if (plan->cons[i].key && !kly_map_set(&plan->cons_keys, plan->cons[i].key, i))
            kly_log_warn("physics: saved state has two joints with key %016llx", (unsigned long long)plan->cons[i].key);
    w->restore = plan;
    return true;
}

extern "C" bool kly_physics_world_restoring(const KlyPhysicsWorld *w) { return w->restore != nullptr; }

extern "C" bool kly_physics_world_restore_expects(const KlyPhysicsWorld *w, uint64_t key) {
    uint64_t i;
    return w->restore && key && kly_map_get(&w->restore->body_keys, key, &i) && !w->restore->slots[i].claimed;
}

extern "C" bool kly_physics_world_restore_expects_character(const KlyPhysicsWorld *w, uint64_t key) {
    uint64_t i;
    return w->restore && key && kly_map_get(&w->restore->char_keys, key, &i) && !w->restore->chars[i].claimed;
}

JPH::Body *kly_jolt::restore_claim_body(KlyPhysicsWorld *w, const JPH::BodyCreationSettings &s, uint64_t key) {
    RestorePlan *plan = w->restore;
    uint64_t i;
    if (!kly_map_get(&plan->body_keys, key, &i) || plan->slots[i].claimed) return nullptr;
    PlanSlot &slot = plan->slots[i];
    // Freeing the placeholder puts its slot at the head of the free list,
    // where taking it back by id is cheap and leaves the list as it was.
    destroy_placeholder(w, slot);
    JPH::Body *b = w->system.GetBodyInterfaceNoLock().CreateBodyWithID(JPH::BodyID(slot.id), s);
    if (b) slot.claimed = true;
    return b;
}

bool kly_jolt::restore_claim_character(KlyPhysicsWorld *w, uint64_t key, bool inner, JPH::CharacterID *id,
                                       JPH::BodyID *inner_id, uint32_t *entry) {
    RestorePlan *plan = w->restore;
    uint64_t i;
    if (!kly_map_get(&plan->char_keys, key, &i) || plan->chars[i].claimed) return false;
    PlanCharacter &c = plan->chars[i];
    c.claimed = true;
    *id = JPH::CharacterID(c.id);
    *inner_id = JPH::BodyID();
    if (inner && c.inner) {
        PlanSlot &slot = plan->slots[JPH::BodyID(c.inner - 1).GetIndex()];
        destroy_placeholder(w, slot);
        slot.claimed = true;
        *inner_id = JPH::BodyID(slot.id);
    }
    *entry = (uint32_t)i;
    return true;
}

void kly_jolt::restore_bind_character(KlyPhysicsWorld *w, uint32_t entry, KlyCharacter *ch) { w->restore->chars[entry].ch = ch; }

void kly_jolt::restore_forget_character(KlyPhysicsWorld *w, KlyCharacter *ch) {
    for (PlanCharacter &c : w->restore->chars)
        if (c.ch == ch) c.ch = nullptr;
}

bool kly_jolt::restore_claim_constraint(KlyPhysicsWorld *w, uint64_t key, uint32_t *priority, uint32_t *entry) {
    RestorePlan *plan = w->restore;
    uint64_t i;
    if (!kly_map_get(&plan->cons_keys, key, &i) || plan->cons[i].claimed) return false;
    plan->cons[i].claimed = true;
    *priority = plan->cons[i].priority;
    *entry = (uint32_t)i;
    return true;
}

void kly_jolt::restore_bind_constraint(KlyPhysicsWorld *w, uint32_t entry, uint32_t slot) { w->restore->cons[entry].slot = slot + 1; }

extern "C" KlyPhysicsRestoreStats kly_physics_world_restore_finish(KlyPhysicsWorld *w) {
    KlyPhysicsRestoreStats st = {};
    RestorePlan *plan = w->restore;
    if (!plan) return st;
    const uint8_t *blob = plan->blob.data();
    JPH::BodyInterface &bi = w->system.GetBodyInterfaceNoLock();
    const JPH::BodyLockInterface &li = w->system.GetBodyLockInterfaceNoLock();

    // Saved bodies nobody made again give their slots back (in index order).
    for (PlanSlot &s : plan->slots) {
        if (!s.dummy) continue;
        destroy_placeholder(w, s);
        st.missing_bodies++;
    }

    Recorder global(blob + plan->global_off, plan->global_len);
    if (!w->system.RestoreState(global)) kly_log_warn("physics: saved global state did not restore");

    KlyMap restored = {};
    for (PlanSlot &s : plan->slots) {
        if (!s.claimed) continue;
        JPH::BodyID id(s.id);
        JPH::Body *b = li.TryGetBody(id);
        if (!b || !b->IsInBroadPhase()) {
            st.missing_bodies++;
            continue;
        }
        JPH::EMotionType motion = (JPH::EMotionType)s.motion;
        bool was_static = motion == JPH::EMotionType::Static;
        if (shape_hash(b->GetShape()) != s.shape || was_static != b->IsStatic() ||
            (!was_static && motion != b->GetMotionType() && !b->CanBeKinematicOrDynamic())) {
            st.changed++;
            continue;
        }
        // Run-time changes Jolt's state doesn't cover.
        if (motion != b->GetMotionType()) bi.SetMotionType(id, motion, JPH::EActivation::DontActivate);
        if (b->GetObjectLayer() != s.layer) bi.SetObjectLayer(id, (JPH::ObjectLayer)s.layer);
        b->SetFriction(s.friction);
        b->SetRestitution(s.restitution);
        Recorder r(blob + s.off, s.len);
        w->system.RestoreBodyState(*b, r);
        if (!r.consumed()) kly_log_warn("physics: saved state of body %u did not match", to_kly_id(id));
        kly_map_set(&restored, s.id, 1);
        st.bodies++;
    }

    for (PlanConstraint &c : plan->cons) {
        if (!c.slot) {
            st.missing_joints++;
            continue;
        }
        ConstraintSlot &cs = w->constraints[c.slot - 1];
        if (!cs.c || cs.type != c.type || to_kly_id(cs.a) != c.a || to_kly_id(cs.b) != c.b) {
            st.changed++;
            continue;
        }
        Recorder r(blob + c.off, c.len);
        cs.c->RestoreState(r);
        st.joints++;
    }

    // Characters update in creation order: the saved ones first, as they
    // were, then any made since.
    JPH::Array<KlyCharacter *> order;
    for (PlanCharacter &c : plan->chars) {
        if (!c.ch) {
            st.missing_characters++;
            continue;
        }
        order.push_back(c.ch);
        if (shape_hash(c.ch->cv->GetShape()) != c.shape) {
            st.changed++;
            continue;
        }
        Recorder r(blob + c.off, c.len);
        c.ch->cv->RestoreState(r);
        c.ch->desired = c.desired;
        st.characters++;
    }
    for (KlyCharacter *ch : w->characters) {
        bool saved = false;
        for (KlyCharacter *o : order) saved = saved || o == ch;
        if (!saved) order.push_back(ch);
    }
    for (KlyCharacter *ch : w->characters) w->character_vs_character.Remove(ch->cv);
    w->characters = order;
    for (KlyCharacter *ch : w->characters) w->character_vs_character.Add(ch->cv);
    // What Jolt's character state leaves out (user data, materials, the
    // other character) as the bodies and characters are now.
    for (KlyCharacter *ch : w->characters) character_refresh_contacts(w, ch);

    // Contacts between bodies that took their saved state.
    ContactsBetweenLive filter;
    filter.li = &li;
    filter.restored = &restored;
    Recorder contacts(blob + plan->contacts_off, plan->contacts_len);
    if (!w->system.RestoreState(contacts, &filter)) kly_log_warn("physics: saved contacts did not restore");
    kly_map_free(&restored);

    w->rebase_pending = plan->sc.rebase_pending;
    w->rebase_offset = plan->sc.rebase_offset;
    w->restore = nullptr;
    delete plan;
    if (st.missing_bodies || st.missing_characters || st.missing_joints || st.changed)
        kly_log_info("physics: restore left %u bodies, %u characters and %u joints out, %u changed",
                     st.missing_bodies, st.missing_characters, st.missing_joints, st.changed);
    return st;
}
