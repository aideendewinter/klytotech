// Klytotech physics — virtual character controllers (Jolt CharacterVirtual),
// updated once per step, before the simulation, in creation order.
#include "jolt_internal.h"

#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Collision/ShapeFilter.h>

#include <math.h>

using namespace kly_jolt;

namespace {

KlyGroundState to_kly_ground(JPH::CharacterBase::EGroundState s) {
    switch (s) {
    case JPH::CharacterBase::EGroundState::OnGround: return KLY_GROUND_ON_GROUND;
    case JPH::CharacterBase::EGroundState::OnSteepGround: return KLY_GROUND_ON_STEEP_GROUND;
    case JPH::CharacterBase::EGroundState::NotSupported: return KLY_GROUND_NOT_SUPPORTED;
    default: return KLY_GROUND_IN_AIR;
    }
}

float or_default(float v, float dflt) { return v != 0.0f ? v : dflt; }

}  // namespace

extern "C" KlyCharacter *kly_physics_character_create(KlyPhysicsWorld *w, const KlyCharacterDesc *d) {
    if (!d || !d->shape) return nullptr;
    JPH::Ref<JPH::CharacterVirtualSettings> s = new JPH::CharacterVirtualSettings();
    s->mShape = shape_of(d->shape);
    s->mUp = JPH::Vec3::sAxisY();
    // Jolt's angle helpers (not libm) keep this identical on every platform.
    s->mMaxSlopeAngle = JPH::DegreesToRadians(or_default(d->max_slope_deg, 50.0f));
    s->mMass = or_default(d->mass, 70.0f);
    s->mMaxStrength = or_default(d->max_strength, 100.0f);
    s->mCharacterPadding = or_default(d->padding, 0.02f);
    // Character ids order character-vs-character contacts; Jolt's default
    // comes from a process-wide counter, so assign per-world ids instead. A
    // restore gives a saved character its id (and inner body id) back.
    JPH::CharacterID saved_id;
    JPH::BodyID saved_inner;
    uint32_t entry = 0;
    bool claimed = w->restore && d->key &&
                   restore_claim_character(w, d->key, d->inner_body, &saved_id, &saved_inner, &entry);
    s->mID = claimed ? saved_id : JPH::CharacterID(w->next_character_id++);
    if (claimed && d->inner_body && !saved_inner.IsInvalid()) s->mInnerBodyIDOverride = saved_inner;
    // Supporting volume: the bottom sphere of a capsule (anything below the
    // shape's centre by more than the padding counts as ground contact).
    JPH::AABox bounds = s->mShape->GetLocalBounds();
    s->mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -(bounds.mMin.GetY() + bounds.GetExtent().GetX()));
    if (d->inner_body) {
        s->mInnerBodyShape = s->mShape;
        s->mInnerBodyLayer = KLY_LAYER_CHARACTER;
    }

    void *mem = kly_alloc(sizeof(KlyCharacter));
    KlyCharacter *ch = new (mem) KlyCharacter();
    ch->world = w;
    ch->step_height = d->step_height < 0.0f ? 0.0f : or_default(d->step_height, 0.4f);
    ch->stick_down = d->stick_down < 0.0f ? 0.0f : or_default(d->stick_down, 0.5f);
    ch->key = d->key;
    ch->cv = new JPH::CharacterVirtual(s, JPH::RVec3(to_jph(d->position)), to_jph(d->rotation).Normalized(),
                                       d->user_data, &w->system);
    ch->cv->SetCharacterVsCharacterCollision(&w->character_vs_character);
    w->character_vs_character.Add(ch->cv);
    w->characters.push_back(ch);
    if (d->inner_body && !ch->cv->GetInnerBodyID().IsInvalid())
        world_note_body(w, ch->cv->GetInnerBodyID(), d->user_data, 0);
    if (claimed) restore_bind_character(w, entry, ch);
    return ch;
}

extern "C" void kly_physics_character_destroy(KlyCharacter *ch) {
    if (!ch) return;
    KlyPhysicsWorld *w = ch->world;
    if (w->restore) restore_forget_character(w, ch);
    if (!ch->cv->GetInnerBodyID().IsInvalid()) constraints_drop_body(w, ch->cv->GetInnerBodyID());
    w->character_vs_character.Remove(ch->cv);
    for (size_t i = 0; i < w->characters.size(); ++i)
        if (w->characters[i] == ch) {
            w->characters.erase(w->characters.begin() + i);  // keep creation order
            break;
        }
    ch->~KlyCharacter();  // drops the CharacterVirtual (and its inner body)
    kly_free(ch);
}

void kly_jolt::characters_update(KlyPhysicsWorld *w, float dt) {
    JPH::Vec3 gravity = to_jph(w->gravity);
    JPH::Vec3 up = JPH::Vec3::sAxisY();
    for (KlyCharacter *ch : w->characters) {
        JPH::CharacterVirtual &cv = *ch->cv;
        JPH::Vec3 desired = to_jph(ch->desired);
        JPH::Vec3 horizontal(desired.GetX(), 0.0f, desired.GetZ());
        cv.UpdateGroundVelocity();
        JPH::Vec3 ground_v = cv.GetGroundVelocity();
        JPH::Vec3 current_vertical = up * up.Dot(cv.GetLinearVelocity());
        bool moving_towards_ground = (current_vertical.GetY() - ground_v.GetY()) < 0.1f;
        JPH::Vec3 v;
        if (cv.GetGroundState() == JPH::CharacterBase::EGroundState::OnGround && moving_towards_ground) {
            v = ground_v;
            if (desired.GetY() > 0.0f) v += up * desired.GetY();  // jump
        } else {
            v = current_vertical;
        }
        v += gravity * dt;
        v += horizontal;
        cv.SetLinearVelocity(v);

        JPH::CharacterVirtual::ExtendedUpdateSettings settings;
        settings.mWalkStairsStepUp = up * ch->step_height;
        settings.mStickToFloorStepDown = up * -ch->stick_down;
        JPH::IgnoreSingleBodyFilter body_filter(cv.GetInnerBodyID());
        JPH::ShapeFilter shape_filter;
        cv.ExtendedUpdate(dt, gravity, settings, w->system.GetDefaultBroadPhaseLayerFilter(KLY_LAYER_CHARACTER),
                          w->system.GetDefaultLayerFilter(KLY_LAYER_CHARACTER), body_filter, shape_filter, *w->temp);
    }
}

void kly_jolt::character_rebase(KlyCharacter *ch, JPH::Vec3Arg offset) {
    // Same single rounding as bodies: offsets are exactly representable.
    ch->cv->SetPosition(ch->cv->GetPosition() + JPH::RVec3(offset));
}

extern "C" void kly_physics_character_move(KlyCharacter *ch, KlyVec3 v) { ch->desired = v; }
extern "C" void kly_physics_character_set_position(KlyCharacter *ch, KlyVec3 p) { ch->cv->SetPosition(JPH::RVec3(to_jph(p))); }
extern "C" void kly_physics_character_set_rotation(KlyCharacter *ch, KlyQuat q) { ch->cv->SetRotation(to_jph(q).Normalized()); }
extern "C" KlyVec3 kly_physics_character_position(const KlyCharacter *ch) { return to_kly(JPH::Vec3(ch->cv->GetPosition())); }
extern "C" KlyQuat kly_physics_character_rotation(const KlyCharacter *ch) { return to_kly(ch->cv->GetRotation()); }
extern "C" KlyVec3 kly_physics_character_velocity(const KlyCharacter *ch) { return to_kly(ch->cv->GetLinearVelocity()); }
extern "C" void kly_physics_character_set_velocity(KlyCharacter *ch, KlyVec3 v) { ch->cv->SetLinearVelocity(to_jph(v)); }
extern "C" KlyGroundState kly_physics_character_ground(const KlyCharacter *ch) { return to_kly_ground(ch->cv->GetGroundState()); }
extern "C" KlyVec3 kly_physics_character_ground_normal(const KlyCharacter *ch) { return to_kly(ch->cv->GetGroundNormal()); }
extern "C" KlyBodyId kly_physics_character_ground_body(const KlyCharacter *ch) { return to_kly_id(ch->cv->GetGroundBodyID()); }
extern "C" KlyBodyId kly_physics_character_inner_body(const KlyCharacter *ch) { return to_kly_id(ch->cv->GetInnerBodyID()); }
extern "C" uint64_t kly_physics_character_user_data(const KlyCharacter *ch) { return ch->cv->GetUserData(); }
extern "C" void kly_physics_character_set_user_data(KlyCharacter *ch, uint64_t user_data) {
    ch->cv->SetUserData(user_data);
    JPH::BodyID inner = ch->cv->GetInnerBodyID();
    if (inner.IsInvalid()) return;
    ch->world->system.GetBodyInterface().SetUserData(inner, user_data);
    world_note_body(ch->world, inner, user_data, 0);
}
