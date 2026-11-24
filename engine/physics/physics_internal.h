/* Klytotech physics — internals shared between the C side and the Jolt
 * backend (engine/physics/jolt/). Plain C so both languages include it. */
#ifndef KLY_PHYSICS_INTERNAL_H
#define KLY_PHYSICS_INTERNAL_H

#include "kly/physics.h"

KLY_EXTERN_C_BEGIN

/* Job queue bridge: the backend submits Jolt jobs through this instead of
 * touching kly/job.h (whose _Atomic members are C-only). A NULL job system
 * means "no worker threads". */
typedef struct PhysicsJobQueue PhysicsJobQueue;

PhysicsJobQueue *physics_jobs_create(KlyJobSystem *js);
void physics_jobs_destroy(PhysicsJobQueue *q);
uint32_t physics_jobs_worker_count(const PhysicsJobQueue *q);
void physics_jobs_submit(PhysicsJobQueue *q, void (*fn)(void *arg), void *arg);
/* Waits for (and helps run) every job submitted so far. */
void physics_jobs_wait(PhysicsJobQueue *q);

/* Rotation and translation helpers in double precision (transfer, ECS). */
static inline KlyDVec3 physics_dquat_rotate(KlyQuat q, KlyDVec3 v) {
    double qx = q.x, qy = q.y, qz = q.z, qw = q.w;
    /* t = 2 * cross(q.xyz, v); v' = v + w t + cross(q.xyz, t) */
    double tx = 2.0 * (qy * v.z - qz * v.y);
    double ty = 2.0 * (qz * v.x - qx * v.z);
    double tz = 2.0 * (qx * v.y - qy * v.x);
    return kly_dv3(v.x + qw * tx + (qy * tz - qz * ty), v.y + qw * ty + (qz * tx - qx * tz),
                   v.z + qw * tz + (qx * ty - qy * tx));
}

KLY_EXTERN_C_END

#endif
