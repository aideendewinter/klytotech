// Klytotech physics — shapes and the content-hash shape cache.
//
// A KlyShape is a Jolt Shape (reference counted by Jolt). Its user data holds
// the content hash. The cache keeps one reference per shape until the
// KlyPhysics is destroyed, so identical shapes are built once and shared by
// every body and world.
#include "jolt_internal.h"

#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>

#include <mutex>

using namespace kly_jolt;

namespace {

constexpr float kDefaultConvexRadius = 0.05f;

struct Hasher {
    uint64_t h;
    explicit Hasher(KlyShapeType type) : h(kly_hash_u64(0x6b6c7973686170ull ^ (uint64_t)type)) {}
    void bytes(const void *p, size_t n) { h = kly_hash_bytes(p, n, h); }
    void f(float v) { bytes(&v, sizeof v); }
    void u(uint64_t v) { h = kly_hash_combine(h, v); }
    void v3(KlyVec3 v) { f(v.x), f(v.y), f(v.z); }
    void q(KlyQuat v) { f(v.x), f(v.y), f(v.z), f(v.w); }
};

// Looks up hash; on a miss calls build() and inserts the result.
template <typename Build>
KlyShape *cached(KlyPhysics *phys, uint64_t hash, Build build) {
    if (hash == 0) hash = 1;  // 0 marks "not from the cache"
    {
        std::lock_guard<JPH::Mutex> lock(phys->cache_lock);
        uint64_t found;
        if (kly_map_get(&phys->cache, hash, &found)) {
            JPH::Shape *s = reinterpret_cast<JPH::Shape *>((uintptr_t)found);
            s->AddRef();
            return kly_shape_of(s);
        }
    }
    // Build outside the lock (meshes can take a while); a racing builder of
    // the same shape loses and its copy is dropped.
    JPH::Ref<JPH::Shape> built = build();
    if (!built) return nullptr;
    JPH::Shape *s = built.GetPtr();
    s->SetUserData(hash);
    s->AddRef();  // caller's reference (`built` drops its own on return)
    std::lock_guard<JPH::Mutex> lock(phys->cache_lock);
    uint64_t found;
    if (kly_map_get(&phys->cache, hash, &found)) {
        s->Release();
        JPH::Shape *existing = reinterpret_cast<JPH::Shape *>((uintptr_t)found);
        existing->AddRef();
        return kly_shape_of(existing);
    }
    s->AddRef();  // cache's reference
    kly_map_set(&phys->cache, hash, (uint64_t)(uintptr_t)s);
    return kly_shape_of(s);
}

using ShapeRef = JPH::Ref<JPH::Shape>;

ShapeRef from_settings(const JPH::ShapeSettings &settings, const char *what) {
    JPH::ShapeSettings::ShapeResult r = settings.Create();
    if (r.HasError()) {
        kly_log_error("physics: %s shape: %s", what, r.GetError().c_str());
        return nullptr;
    }
    return ShapeRef(const_cast<JPH::Shape *>(r.Get().GetPtr()));
}

bool finite_pos(float v) { return v > 0.0f && v < 1e30f; }

}  // namespace

void kly_jolt::shape_cache_release_all(KlyPhysics *phys) {
    for (uint32_t i = 0; i < phys->cache.count; ++i)
        reinterpret_cast<JPH::Shape *>((uintptr_t)phys->cache.values[i])->Release();
    kly_map_clear(&phys->cache);
}

extern "C" KlyShape *kly_physics_shape_sphere(KlyPhysics *phys, float radius) {
    if (!finite_pos(radius)) return nullptr;
    Hasher h(KLY_SHAPE_SPHERE);
    h.f(radius);
    return cached(phys, h.h, [&]() -> ShapeRef { return ShapeRef(new JPH::SphereShape(radius)); });
}

extern "C" KlyShape *kly_physics_shape_box(KlyPhysics *phys, KlyVec3 half) {
    if (!finite_pos(half.x) || !finite_pos(half.y) || !finite_pos(half.z)) return nullptr;
    Hasher h(KLY_SHAPE_BOX);
    h.v3(half);
    float r = KLY_MIN(kDefaultConvexRadius, KLY_MIN(half.x, KLY_MIN(half.y, half.z)));
    return cached(phys, h.h, [&]() -> ShapeRef { return ShapeRef(new JPH::BoxShape(to_jph(half), r)); });
}

extern "C" KlyShape *kly_physics_shape_capsule(KlyPhysics *phys, float half_height, float radius) {
    if (!finite_pos(half_height) || !finite_pos(radius)) return nullptr;
    Hasher h(KLY_SHAPE_CAPSULE);
    h.f(half_height), h.f(radius);
    return cached(phys, h.h, [&]() -> ShapeRef { return ShapeRef(new JPH::CapsuleShape(half_height, radius)); });
}

extern "C" KlyShape *kly_physics_shape_query(KlyShapeType type, KlyVec3 half, float radius, float half_height) {
    JPH::Shape *s = nullptr;
    switch (type) {
    case KLY_SHAPE_SPHERE:
        if (finite_pos(radius)) s = new JPH::SphereShape(radius);
        break;
    case KLY_SHAPE_BOX:
        if (finite_pos(half.x) && finite_pos(half.y) && finite_pos(half.z))
            s = new JPH::BoxShape(to_jph(half), KLY_MIN(kDefaultConvexRadius, KLY_MIN(half.x, KLY_MIN(half.y, half.z))));
        break;
    case KLY_SHAPE_CAPSULE:
        if (finite_pos(radius) && finite_pos(half_height)) s = new JPH::CapsuleShape(half_height, radius);
        else if (finite_pos(radius)) s = new JPH::SphereShape(radius);
        break;
    default: break;
    }
    if (s) s->AddRef();
    return s ? kly_shape_of(s) : nullptr;
}

extern "C" KlyShape *kly_physics_shape_cylinder(KlyPhysics *phys, float half_height, float radius) {
    if (!finite_pos(half_height) || !finite_pos(radius)) return nullptr;
    Hasher h(KLY_SHAPE_CYLINDER);
    h.f(half_height), h.f(radius);
    float r = KLY_MIN(kDefaultConvexRadius, KLY_MIN(half_height, radius));
    return cached(phys, h.h, [&]() -> ShapeRef { return ShapeRef(new JPH::CylinderShape(half_height, radius, r)); });
}

extern "C" KlyShape *kly_physics_shape_convex_hull(KlyPhysics *phys, const KlyVec3 *points, uint32_t count) {
    if (!points || count < 4) return nullptr;
    Hasher h(KLY_SHAPE_CONVEX_HULL);
    h.u(count);
    h.bytes(points, sizeof(KlyVec3) * count);
    return cached(phys, h.h, [&]() -> ShapeRef {
        JPH::Array<JPH::Vec3> pts;
        pts.reserve(count);
        for (uint32_t i = 0; i < count; ++i) pts.push_back(to_jph(points[i]));
        JPH::ConvexHullShapeSettings settings(pts.data(), (int)count, kDefaultConvexRadius);
        return from_settings(settings, "convex hull");
    });
}

extern "C" KlyShape *kly_physics_shape_mesh(KlyPhysics *phys, const KlyMeshShapeDesc *d) {
    if (!d || !d->vertices || !d->indices || d->triangle_count == 0) return nullptr;
    for (uint32_t i = 0; i < d->triangle_count * 3; ++i)
        if (d->indices[i] >= d->vertex_count) {
            kly_log_error("physics: mesh index %u out of range", d->indices[i]);
            return nullptr;
        }
    Hasher h(KLY_SHAPE_MESH);
    h.u(d->vertex_count), h.u(d->triangle_count);
    h.bytes(d->vertices, sizeof(KlyVec3) * d->vertex_count);
    h.bytes(d->indices, sizeof(uint32_t) * 3 * d->triangle_count);
    return cached(phys, h.h, [&]() -> ShapeRef {
        JPH::VertexList verts;
        verts.reserve(d->vertex_count);
        for (uint32_t i = 0; i < d->vertex_count; ++i)
            verts.push_back(JPH::Float3(d->vertices[i].x, d->vertices[i].y, d->vertices[i].z));
        JPH::IndexedTriangleList tris;
        tris.reserve(d->triangle_count);
        for (uint32_t t = 0; t < d->triangle_count; ++t)
            tris.push_back(JPH::IndexedTriangle(d->indices[t * 3], d->indices[t * 3 + 1], d->indices[t * 3 + 2], 0));
        JPH::MeshShapeSettings settings(std::move(verts), std::move(tris));
        return from_settings(settings, "mesh");
    });
}

extern "C" KlyShape *kly_physics_shape_heightfield(KlyPhysics *phys, const KlyHeightfieldDesc *d) {
    /* Jolt pads other counts up to its block size with holes, so terrain
     * tiles of 2^n + 1 samples work as they are. */
    if (!d || !d->heights || d->samples < 4 || d->samples > 8192) return nullptr;
    Hasher h(KLY_SHAPE_HEIGHTFIELD);
    h.u(d->samples);
    h.v3(d->offset), h.v3(d->scale);
    h.bytes(d->heights, sizeof(float) * d->samples * d->samples);
    return cached(phys, h.h, [&]() -> ShapeRef {
        JPH::HeightFieldShapeSettings settings(d->heights, to_jph(d->offset), to_jph(d->scale), d->samples);
        return from_settings(settings, "heightfield");
    });
}

extern "C" KlyShape *kly_physics_shape_compound(KlyPhysics *phys, const KlyCompoundChild *children, uint32_t count) {
    if (!children || count == 0) return nullptr;
    Hasher h(KLY_SHAPE_COMPOUND);
    h.u(count);
    for (uint32_t i = 0; i < count; ++i) {
        if (!children[i].shape) return nullptr;
        h.u(shape_of(children[i].shape)->GetUserData());
        h.v3(children[i].position);
        h.q(children[i].rotation);
    }
    return cached(phys, h.h, [&]() -> ShapeRef {
        JPH::StaticCompoundShapeSettings settings;
        for (uint32_t i = 0; i < count; ++i)
            settings.AddShape(to_jph(children[i].position), to_jph(children[i].rotation), shape_of(children[i].shape));
        return from_settings(settings, "compound");
    });
}

extern "C" KlyShape *kly_physics_shape_scaled(KlyPhysics *phys, const KlyShape *shape, KlyVec3 scale) {
    if (!shape) return nullptr;
    const JPH::Shape *inner = shape_of(shape);
    if (!finite_pos(scale.x) || !finite_pos(scale.y) || !finite_pos(scale.z)) return nullptr;
    JPH::Vec3 s = to_jph(scale);
    if (!inner->IsValidScale(s)) s = inner->MakeScaleValid(s);
    if (s == JPH::Vec3::sReplicate(1.0f)) return kly_physics_shape_retain(const_cast<KlyShape *>(shape));
    Hasher h(KLY_SHAPE_TYPE_COUNT); /* no type of its own */
    h.u(inner->GetUserData());
    h.v3(to_kly(s));
    return cached(phys, h.h, [&]() -> ShapeRef { return ShapeRef(new JPH::ScaledShape(inner, s)); });
}

extern "C" KlyShape *kly_physics_shape_retain(KlyShape *shape) {
    if (shape) const_cast<JPH::Shape *>(shape_of(shape))->AddRef();
    return shape;
}

extern "C" void kly_physics_shape_release(KlyShape *shape) {
    if (shape) const_cast<JPH::Shape *>(shape_of(shape))->Release();
}

extern "C" KlyShapeType kly_physics_shape_type(const KlyShape *shape) {
    const JPH::Shape *s = shape_of(shape);
    if (s->GetSubType() == JPH::EShapeSubType::Scaled) s = static_cast<const JPH::ScaledShape *>(s)->GetInnerShape();
    switch (s->GetSubType()) {
    case JPH::EShapeSubType::Sphere: return KLY_SHAPE_SPHERE;
    case JPH::EShapeSubType::Box: return KLY_SHAPE_BOX;
    case JPH::EShapeSubType::Capsule: return KLY_SHAPE_CAPSULE;
    case JPH::EShapeSubType::Cylinder: return KLY_SHAPE_CYLINDER;
    case JPH::EShapeSubType::ConvexHull: return KLY_SHAPE_CONVEX_HULL;
    case JPH::EShapeSubType::Mesh: return KLY_SHAPE_MESH;
    case JPH::EShapeSubType::HeightField: return KLY_SHAPE_HEIGHTFIELD;
    case JPH::EShapeSubType::StaticCompound: return KLY_SHAPE_COMPOUND;
    default: return KLY_SHAPE_TYPE_COUNT;
    }
}

extern "C" uint64_t kly_physics_shape_hash(const KlyShape *shape) { return shape_of(shape)->GetUserData(); }

extern "C" KlyAabb kly_physics_shape_bounds(const KlyShape *shape) {
    // Jolt keeps bounds relative to the centre of mass; report them relative
    // to the shape origin (where the body position is).
    const JPH::Shape *s = shape_of(shape);
    JPH::AABox b = s->GetLocalBounds();
    JPH::Vec3 com = s->GetCenterOfMass();
    return KlyAabb{ to_kly(b.mMin + com), to_kly(b.mMax + com) };
}

extern "C" float kly_physics_shape_volume(const KlyShape *shape) { return shape_of(shape)->GetVolume(); }

extern "C" uint32_t kly_physics_shape_cache_count(const KlyPhysics *phys) {
    std::lock_guard<JPH::Mutex> lock(const_cast<KlyPhysics *>(phys)->cache_lock);
    return phys->cache.count;
}
