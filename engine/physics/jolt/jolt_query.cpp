// Klytotech physics — raycasts, shape casts and overlaps. Every query
// collects all hits and sorts them by a total order, so results never depend
// on broadphase traversal order or threads.
#include "jolt_internal.h"

#include <Jolt/Core/QuickSort.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionDispatch.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/ShapeCast.h>

using namespace kly_jolt;

namespace {

class LayerMaskFilter final : public JPH::ObjectLayerFilter {
public:
    explicit LayerMaskFilter(uint32_t mask) : mask_(mask ? mask : ~KLY_LAYER_BIT(KLY_LAYER_SENSOR)) {}
    bool ShouldCollide(JPH::ObjectLayer layer) const override { return layer < 32 && ((mask_ >> layer) & 1u); }

private:
    uint32_t mask_;
};

struct Filters {
    LayerMaskFilter layers;
    JPH::IgnoreSingleBodyFilter body;
    explicit Filters(const KlyQueryFilter *f)
        : layers(f ? f->layer_mask : 0), body(to_jph_id(f ? f->ignore_body : KLY_BODY_NONE)) {}
};

uint64_t user_of(const KlyPhysicsWorld *w, JPH::BodyID id) { return w->system.GetBodyInterface().GetUserData(id); }

KlyVec3 surface_normal(const KlyPhysicsWorld *w, JPH::BodyID id, const JPH::SubShapeID &sub, JPH::RVec3Arg p) {
    JPH::BodyLockRead lock(w->system.GetBodyLockInterface(), id);
    if (!lock.Succeeded()) return KlyVec3{ 0, 0, 0 };
    return to_kly(lock.GetBody().GetWorldSpaceSurfaceNormal(sub, p));
}

bool ray_less(const JPH::RayCastResult &a, const JPH::RayCastResult &b) {
    if (a.mFraction != b.mFraction) return a.mFraction < b.mFraction;
    if (a.mBodyID != b.mBodyID) return a.mBodyID < b.mBodyID;
    return a.mSubShapeID2.GetValue() < b.mSubShapeID2.GetValue();
}

KlyRayHit ray_hit(const KlyPhysicsWorld *w, const JPH::RRayCast &ray, const JPH::RayCastResult &r) {
    KlyRayHit h = {};
    h.body = to_kly_id(r.mBodyID);
    h.user_data = user_of(w, r.mBodyID);
    h.fraction = r.mFraction;
    JPH::RVec3 p = ray.GetPointOnRay(r.mFraction);
    h.point = to_kly(JPH::Vec3(p));
    h.normal = surface_normal(w, r.mBodyID, r.mSubShapeID2, p);
    h.sub_shape = r.mSubShapeID2.GetValue();
    return h;
}

// Characters a query tests (KLY_QUERY_CHARACTERS and a mask with the
// CHARACTER layer), in creation order.
bool wants_characters(const KlyQueryFilter *f) {
    if (!f || !(f->flags & KLY_QUERY_CHARACTERS)) return false;
    uint32_t mask = f->layer_mask ? f->layer_mask : ~KLY_LAYER_BIT(KLY_LAYER_SENSOR);
    return (mask & KLY_LAYER_BIT(KLY_LAYER_CHARACTER)) != 0;
}

bool skip_character(const KlyQueryFilter *f, const KlyCharacter *ch) { return f && f->ignore_character == ch; }

uint32_t character_id(const KlyCharacter *ch) { return ch->cv->GetID().GetValue() + 1; }

// Bodies first at a tie, then characters by id.
bool hit_tie_less(uint32_t char_a, uint32_t char_b) { return char_a < char_b; }

bool ray_hit_less(const KlyRayHit &a, const KlyRayHit &b) {
    if (a.fraction != b.fraction) return a.fraction < b.fraction;
    if (a.character != b.character) return hit_tie_less(a.character, b.character);
    if (a.body != b.body) return a.body < b.body;
    return a.sub_shape < b.sub_shape;
}

void character_rays(const KlyPhysicsWorld *w, const JPH::RRayCast &ray, const KlyQueryFilter *f,
                    JPH::Array<KlyRayHit> &out) {
    if (!wants_characters(f)) return;
    for (const KlyCharacter *ch : w->characters) {
        if (skip_character(f, ch)) continue;
        const JPH::CharacterVirtual &cv = *ch->cv;
        const JPH::Shape *shape = cv.GetShape();
        JPH::Mat44 com = JPH::Mat44(cv.GetCenterOfMassTransform());
        JPH::RayCast local = JPH::RayCast(ray).Transformed(com.InversedRotationTranslation());
        JPH::RayCastResult r;
        if (!shape->CastRay(local, JPH::SubShapeIDCreator(), r)) continue;
        KlyRayHit h = {};
        h.user_data = cv.GetUserData();
        h.fraction = r.mFraction;
        h.point = to_kly(JPH::Vec3(ray.GetPointOnRay(r.mFraction)));
        JPH::Vec3 n = com.Multiply3x3(shape->GetSurfaceNormal(r.mSubShapeID2, local.GetPointOnRay(r.mFraction)));
        h.normal = to_kly(n.IsNearZero() ? JPH::Vec3::sZero() : n.Normalized());
        h.sub_shape = r.mSubShapeID2.GetValue();
        h.character = character_id(ch);
        out.push_back(h);
    }
}

KlyShapeCastHit cast_hit(const JPH::ShapeCastResult &c) {
    KlyShapeCastHit h = {};
    h.fraction = c.mFraction;
    h.point = to_kly(c.mContactPointOn2);
    // The penetration axis points from the cast shape into the hit body.
    JPH::Vec3 axis = c.mPenetrationAxis;
    h.normal = to_kly(axis.IsNearZero() ? JPH::Vec3::sZero() : -axis.Normalized());
    h.penetration = c.mPenetrationDepth > 0.0f ? c.mPenetrationDepth : 0.0f;
    h.sub_shape = c.mSubShapeID2.GetValue();
    return h;
}

bool cast_hit_less(const KlyShapeCastHit &a, const KlyShapeCastHit &b) {
    if (a.fraction != b.fraction) return a.fraction < b.fraction;
    if (a.character != b.character) return hit_tie_less(a.character, b.character);
    if (a.body != b.body) return a.body < b.body;
    return a.sub_shape < b.sub_shape;
}

void character_casts(const KlyPhysicsWorld *w, const JPH::ShapeCast &cast, const JPH::ShapeCastSettings &settings,
                     const KlyQueryFilter *f, JPH::Array<KlyShapeCastHit> &out) {
    if (!wants_characters(f)) return;
    for (const KlyCharacter *ch : w->characters) {
        if (skip_character(f, ch)) continue;
        const JPH::CharacterVirtual &cv = *ch->cv;
        JPH::AllHitCollisionCollector<JPH::CastShapeCollector> collector;
        JPH::CollisionDispatch::sCastShapeVsShapeWorldSpace(cast, settings, cv.GetShape(), JPH::Vec3::sOne(), {},
                                                            JPH::Mat44(cv.GetCenterOfMassTransform()),
                                                            JPH::SubShapeIDCreator(), JPH::SubShapeIDCreator(),
                                                            collector);
        if (collector.mHits.empty()) continue;
        // its first contact (one per character)
        const JPH::ShapeCastResult *best = &collector.mHits[0];
        for (const JPH::ShapeCastResult &c : collector.mHits)
            if (c.mFraction < best->mFraction ||
                (c.mFraction == best->mFraction && c.mSubShapeID2.GetValue() < best->mSubShapeID2.GetValue()))
                best = &c;
        KlyShapeCastHit h = cast_hit(*best);
        h.user_data = cv.GetUserData();
        h.character = character_id(ch);
        out.push_back(h);
    }
}

}  // namespace

extern "C" bool kly_physics_raycast(const KlyPhysicsWorld *w, KlyVec3 origin, KlyVec3 dir, const KlyQueryFilter *f,
                                    KlyRayHit *hit) {
    // Collect all and take the first: "closest" with ties broken by body id,
    // which a closest-hit collector can't guarantee.
    KlyRayHit h;
    if (kly_physics_raycast_all(w, origin, dir, f, &h, 1) == 0) return false;
    if (hit) *hit = h;
    return true;
}

extern "C" uint32_t kly_physics_raycast_all(const KlyPhysicsWorld *w, KlyVec3 origin, KlyVec3 dir,
                                            const KlyQueryFilter *f, KlyRayHit *hits, uint32_t cap) {
    JPH::RRayCast ray(JPH::RVec3(to_jph(origin)), to_jph(dir));
    JPH::RayCastSettings settings;
    JPH::AllHitCollisionCollector<JPH::CastRayCollector> collector;
    Filters filters(f);
    w->system.GetNarrowPhaseQuery().CastRay(ray, settings, collector, {}, filters.layers, filters.body);
    JPH::Array<JPH::RayCastResult> &r = collector.mHits;
    if (!r.empty()) JPH::QuickSort(r.begin(), r.end(), ray_less);
    uint32_t n = (uint32_t)r.size();
    if (!wants_characters(f)) {
        for (uint32_t i = 0; i < n && i < cap; ++i) hits[i] = ray_hit(w, ray, r[i]);
        return n;
    }
    JPH::Array<KlyRayHit> all;
    all.reserve(n);
    for (uint32_t i = 0; i < n; ++i) all.push_back(ray_hit(w, ray, r[i]));
    character_rays(w, ray, f, all);
    if (!all.empty()) JPH::QuickSort(all.begin(), all.end(), ray_hit_less);
    n = (uint32_t)all.size();
    for (uint32_t i = 0; i < n && i < cap; ++i) hits[i] = all[i];
    return n;
}

extern "C" uint32_t kly_physics_shape_cast(const KlyPhysicsWorld *w, const KlyShape *shape, KlyVec3 pos, KlyQuat rot,
                                           KlyVec3 dir, const KlyQueryFilter *f, KlyShapeCastHit *hits, uint32_t cap) {
    JPH::RMat44 xf = JPH::RMat44::sRotationTranslation(to_jph(rot).Normalized(), JPH::RVec3(to_jph(pos)));
    JPH::RShapeCast cast = JPH::RShapeCast::sFromWorldTransform(shape_of(shape), JPH::Vec3::sOne(), xf, to_jph(dir));
    JPH::ShapeCastSettings settings;
    settings.mReturnDeepestPoint = true;
    JPH::AllHitCollisionCollector<JPH::CastShapeCollector> collector;
    Filters filters(f);
    w->system.GetNarrowPhaseQuery().CastShape(cast, settings, JPH::RVec3::sZero(), collector, {}, filters.layers,
                                              filters.body);
    JPH::Array<JPH::ShapeCastResult> &r = collector.mHits;
    JPH::Array<KlyShapeCastHit> all;
    all.reserve(r.size());
    for (const JPH::ShapeCastResult &c : r) {
        KlyShapeCastHit h = cast_hit(c);
        h.body = to_kly_id(c.mBodyID2);
        h.user_data = user_of(w, c.mBodyID2);
        all.push_back(h);
    }
    character_casts(w, JPH::ShapeCast(cast), settings, f, all);
    // Sorted on what is reported: the order then depends only on the hits.
    if (!all.empty())
        JPH::QuickSort(all.begin(), all.end(), [](const KlyShapeCastHit &a, const KlyShapeCastHit &b) {
            if (cast_hit_less(a, b)) return true;
            if (cast_hit_less(b, a)) return false;
            // same fraction, body and sub shape: the deepest first, then by point
            if (a.penetration != b.penetration) return a.penetration > b.penetration;
            if (a.point.x != b.point.x) return a.point.x < b.point.x;
            if (a.point.y != b.point.y) return a.point.y < b.point.y;
            return a.point.z < b.point.z;
        });
    uint32_t n = (uint32_t)all.size();
    for (uint32_t i = 0; i < n && i < cap; ++i) hits[i] = all[i];
    return n;
}

static uint32_t overlap(const KlyPhysicsWorld *w, const JPH::Shape *shape, JPH::RMat44Arg com_xf,
                        const KlyQueryFilter *f, KlyOverlapHit *hits, uint32_t cap) {
    JPH::CollideShapeSettings settings;
    JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
    Filters filters(f);
    w->system.GetNarrowPhaseQuery().CollideShape(shape, JPH::Vec3::sOne(), com_xf, settings, JPH::RVec3::sZero(),
                                                 collector, {}, filters.layers, filters.body);
    // One entry per body, in body id order.
    JPH::Array<JPH::BodyID> ids;
    ids.reserve(collector.mHits.size());
    for (const JPH::CollideShapeResult &c : collector.mHits) ids.push_back(c.mBodyID2);
    if (!ids.empty()) JPH::QuickSort(ids.begin(), ids.end());
    uint32_t n = 0;
    for (size_t i = 0; i < ids.size(); ++i) {
        if (i > 0 && ids[i] == ids[i - 1]) continue;
        if (n < cap) hits[n] = KlyOverlapHit{ to_kly_id(ids[i]), user_of(w, ids[i]), 0 };
        n++;
    }
    // then characters touching the shape, by id
    JPH::Array<KlyOverlapHit> chars;
    if (wants_characters(f))
        for (const KlyCharacter *ch : w->characters) {
            if (skip_character(f, ch)) continue;
            const JPH::CharacterVirtual &cv = *ch->cv;
            JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> any;
            JPH::CollisionDispatch::sCollideShapeVsShape(shape, cv.GetShape(), JPH::Vec3::sOne(), JPH::Vec3::sOne(),
                                                         JPH::Mat44(com_xf), JPH::Mat44(cv.GetCenterOfMassTransform()),
                                                         JPH::SubShapeIDCreator(), JPH::SubShapeIDCreator(), settings,
                                                         any);
            if (any.HadHit()) chars.push_back(KlyOverlapHit{ KLY_BODY_NONE, cv.GetUserData(), character_id(ch) });
        }
    if (!chars.empty())
        JPH::QuickSort(chars.begin(), chars.end(),
                       [](const KlyOverlapHit &a, const KlyOverlapHit &b) { return a.character < b.character; });
    for (const KlyOverlapHit &h : chars) {
        if (n < cap) hits[n] = h;
        n++;
    }
    return n;
}

extern "C" uint32_t kly_physics_overlap_shape(const KlyPhysicsWorld *w, const KlyShape *shape, KlyVec3 pos,
                                              KlyQuat rot, const KlyQueryFilter *f, KlyOverlapHit *hits,
                                              uint32_t cap) {
    const JPH::Shape *s = shape_of(shape);
    JPH::Quat q = to_jph(rot).Normalized();
    // CollideShape takes the centre-of-mass transform.
    JPH::RMat44 xf = JPH::RMat44::sRotationTranslation(q, JPH::RVec3(to_jph(pos))).PreTranslated(s->GetCenterOfMass());
    return overlap(w, s, xf, f, hits, cap);
}

extern "C" uint32_t kly_physics_overlap_sphere(const KlyPhysicsWorld *w, KlyVec3 center, float radius,
                                               const KlyQueryFilter *f, KlyOverlapHit *hits, uint32_t cap) {
    if (!(radius > 0.0f)) return 0;
    JPH::SphereShape sphere(radius);
    sphere.SetEmbedded();
    return overlap(w, &sphere, JPH::RMat44::sTranslation(JPH::RVec3(to_jph(center))), f, hits, cap);
}
