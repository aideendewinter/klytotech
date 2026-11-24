// Klytotech physics — Jolt backend: context, allocator hooks, job system and
// collision layers.
#include "jolt_internal.h"

#include <Jolt/Core/Factory.h>
#include <Jolt/RegisterTypes.h>

#include <stdarg.h>
#include <stdio.h>

#include <new>

namespace kly_jolt {

// ---- allocation: everything Jolt allocates goes through kly_alloc, so the
// per-test leak check covers bodies, shapes and worlds too. ----

static void *jolt_alloc(size_t size) { return kly_alloc(size ? size : 1); }
static void *jolt_realloc(void *block, size_t, size_t size) { return kly_realloc(block, size ? size : 1); }
static void jolt_free(void *block) {
    if (block) kly_free(block);
}
static void *jolt_aligned_alloc(size_t size, size_t align) { return kly_alloc_aligned(size ? size : 1, align); }
static void jolt_aligned_free(void *block) {
    if (block) kly_free_aligned(block);
}

static void jolt_trace(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    kly_log_warn("jolt: %s", buf);
}

// ---- job system ----

constexpr JPH::uint kMaxJobs = 4096;
constexpr JPH::uint kMaxBarriers = 16;

JobSystem::JobSystem(PhysicsJobQueue *queue) : JobSystemWithBarrier(kMaxBarriers), queue_(queue) {
    jobs_.Init(kMaxJobs, kMaxJobs);
}

JobSystem::~JobSystem() { drain(); }

int JobSystem::GetMaxConcurrency() const { return (int)physics_jobs_worker_count(queue_) + 1; }

JPH::JobSystem::Job *JobSystem::allocate(const char *name, JPH::ColorArg color, const JobFunction &fn,
                                         JPH::uint32 deps) {
    JPH::uint32 index = jobs_.ConstructObject(name, color, this, fn, deps);
    if (index == JPH::FixedSizeFreeList<Node>::cInvalidObjectIndex) kly_panic("physics: out of Jolt jobs");
    return &jobs_.Get(index);
}

JPH::JobHandle JobSystem::CreateJob(const char *name, JPH::ColorArg color, const JobFunction &fn,
                                    JPH::uint32 deps) {
    Job *job = allocate(name, color, fn, deps);
    JobHandle handle(job);
    if (deps == 0) QueueJob(job);
    return handle;
}

void JobSystem::CreateJobs(const char *name, JPH::ColorArg color, const JobFunction &fn, JobHandle *out,
                           JPH::uint32 count, JPH::uint32 deps) {
    for (JPH::uint32 i = 0; i < count; ++i) out[i] = JobHandle(allocate(name, color, fn, deps));
    if (deps == 0)
        for (JPH::uint32 i = 0; i < count; ++i) QueueJob(out[i].GetPtr());
}

void JobSystem::run(void *arg) {
    Job *job = static_cast<Job *>(arg);
    // A barrier may already have run it on the waiting thread; Execute is a
    // no-op then.
    job->Execute();
    job->Release();
}

void JobSystem::QueueJob(Job *job) {
    // Without workers the barrier runs queued jobs itself in Wait().
    if (physics_jobs_worker_count(queue_) == 0) return;
    job->AddRef();
    physics_jobs_submit(queue_, run, job);
}

void JobSystem::QueueJobs(Job **jobs, JPH::uint count) {
    for (JPH::uint i = 0; i < count; ++i) QueueJob(jobs[i]);
}

void JobSystem::FreeJob(Job *job) { jobs_.DestructObject(static_cast<Node *>(job)); }

void JobSystem::drain() { physics_jobs_wait(queue_); }

// ---- layers ----

LayerTable::LayerTable(uint16_t static_user_layers) {
    for (uint32_t l = 0; l < KLY_LAYER_COUNT; ++l) {
        bool is_static = l == KLY_LAYER_STATIC || (l >= KLY_LAYER_USER && ((static_user_layers >> l) & 1u));
        broadphase_[l] = l == KLY_LAYER_SENSOR ? kBroadPhaseSensor : is_static ? kBroadPhaseNonMoving : kBroadPhaseMoving;
        pairs_[l] = 0;
    }
    // AUTO (0) is never assigned to a body; give it no collisions.
    for (uint32_t a = 1; a < KLY_LAYER_COUNT; ++a)
        for (uint32_t b = 1; b < KLY_LAYER_COUNT; ++b) {
            bool collide = true;
            bool as = broadphase_[a] == kBroadPhaseNonMoving, bs = broadphase_[b] == kBroadPhaseNonMoving;
            if (as && bs) collide = false;
            if (a == KLY_LAYER_SENSOR && (b == KLY_LAYER_SENSOR || bs)) collide = false;
            if (b == KLY_LAYER_SENSOR && as) collide = false;
            if (a == KLY_LAYER_CHARACTER && b == KLY_LAYER_CHARACTER) collide = false;
            if (collide) pairs_[a] |= (uint16_t)(1u << b);
        }
    rebuild_bp_masks();
}

void LayerTable::set(uint32_t a, uint32_t b, bool collide) {
    if (a == 0 || b == 0 || a >= KLY_LAYER_COUNT || b >= KLY_LAYER_COUNT) return;
    if (collide) {
        pairs_[a] |= (uint16_t)(1u << b);
        pairs_[b] |= (uint16_t)(1u << a);
    } else {
        pairs_[a] &= (uint16_t)~(1u << b);
        pairs_[b] &= (uint16_t)~(1u << a);
    }
    rebuild_bp_masks();
}

void LayerTable::rebuild_bp_masks() {
    for (uint32_t a = 0; a < KLY_LAYER_COUNT; ++a) {
        bp_mask_[a] = 0;
        for (uint32_t b = 0; b < KLY_LAYER_COUNT; ++b)
            if (get(a, b)) bp_mask_[a] |= (uint8_t)(1u << broadphase_[b]);
    }
}

}  // namespace kly_jolt

using namespace kly_jolt;

static KlyPhysics *g_physics;  // the backend has process-wide state (factory, type registry)

extern "C" KlyPhysics *kly_physics_create(const KlyPhysicsDesc *desc) {
    KLY_CHECK(!g_physics);
    JPH::Allocate = jolt_alloc;
    JPH::Reallocate = jolt_realloc;
    JPH::Free = jolt_free;
    JPH::AlignedAllocate = jolt_aligned_alloc;
    JPH::AlignedFree = jolt_aligned_free;
    JPH::Trace = jolt_trace;
    // Catches a wrapper compiled with different Jolt defines than the library.
    KLY_CHECK(JPH::VerifyJoltVersionID());
    JPH::Factory::sInstance = new JPH::Factory();
    JPH::RegisterTypes();

    KlyPhysics *phys = new (kly_calloc(1, sizeof(KlyPhysics))) KlyPhysics();
    phys->queue = physics_jobs_create(desc ? desc->jobs : nullptr);
    phys->jobs = new JobSystem(phys->queue);
    g_physics = phys;
    return phys;
}

extern "C" void kly_physics_destroy(KlyPhysics *phys) {
    if (!phys) return;
    KLY_CHECK(phys == g_physics);
    if (phys->world_count) kly_panic("physics: %u world(s) still alive", phys->world_count);
    shape_cache_release_all(phys);
    kly_map_free(&phys->cache);
    delete phys->jobs;
    physics_jobs_destroy(phys->queue);
    phys->~KlyPhysics();
    kly_free(phys);
    JPH::UnregisterTypes();
    delete JPH::Factory::sInstance;
    JPH::Factory::sInstance = nullptr;
    g_physics = nullptr;
}
