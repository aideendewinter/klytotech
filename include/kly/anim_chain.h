/* Klytotech — physics-free secondary motion: verlet chains.
 *
 * A chain is a list of points hanging from a root that something else
 * animates (a hair strand from the head, a tail, a cloth strip): each step
 * integrates the points with verlet (inertia, damping, gravity), pulls them
 * a little towards a target pose (where they would be riding rigidly with
 * the root), keeps each segment at its rest length and pushes the points
 * out of collision capsules. Fixed iteration counts and only +, -, *, /
 * and sqrt, so the same inputs give the same bits on every platform; run
 * it in simulation ticks (fixed dt) and the result is part of a session's
 * replay.
 *
 * Space: whatever space the caller works in (usually world space, so the
 * chain lags behind the entity's own motion); gravity, the root, targets
 * and colliders must all be in it. */
#ifndef KLY_ANIM_CHAIN_H
#define KLY_ANIM_CHAIN_H

#include "base.h"
#include "math.h"

KLY_EXTERN_C_BEGIN

/* A capsule between a and b with radius ra at a and rb at b (a round cone;
 * a == b is a sphere). */
typedef struct KlyChainCollider {
    KlyVec3 a, b;
    float ra, rb;
} KlyChainCollider;

typedef struct KlyChainParams {
    float damping;    /* share of the velocity lost per step, 0..1 (0 = 0.08) */
    float stiffness;  /* pull towards the target pose per step, 0..1 (0 = none) */
    float radius;     /* the chain's own thickness against colliders */
    uint32_t iterations; /* constraint passes per step (0 = 4) */
    /* the stiffness's share at each point (count of them; NULL: all 1):
     * a chain held by its root more than by its tip */
    const float *stiffness_along;
} KlyChainParams;

/* Signed distance from p to a collider's surface (< 0 inside), and the
 * outward direction at the closest point. */
float kly_chain_collider_distance(const KlyChainCollider *c, KlyVec3 p, KlyVec3 *normal);

/* One step of a chain of `count` points. p and prev hold this and the last
 * step's positions (p[0] is the root: set to `root`); `length` holds the
 * count - 1 segment rest lengths; `target` (optional) the target pose.
 * `gravity` is the acceleration times dt squared (a displacement). */
void kly_chain_step(KlyVec3 *p, KlyVec3 *prev, const float *length, uint32_t count, KlyVec3 root, const KlyVec3 *target,
                    KlyVec3 gravity, const KlyChainParams *params, const KlyChainCollider *colliders, uint32_t collider_count);

/* Puts a chain at rest on its target pose (p = prev = target), then pushes
 * it out of the colliders without changing segment lengths. */
void kly_chain_reset(KlyVec3 *p, KlyVec3 *prev, const float *length, uint32_t count, const KlyVec3 *target,
                     const KlyChainParams *params, const KlyChainCollider *colliders, uint32_t collider_count);

KLY_EXTERN_C_END

#endif
