/* Klytotech physics — job queue bridge for the Jolt backend.
 *
 * Jolt schedules its own job graph; we only need "run this somewhere" and
 * "wait until everything submitted has run". Ordering never matters: Jolt's
 * results don't depend on which thread runs a job or when. */
#include "physics_internal.h"

#include "kly/job.h"
#include "kly/mem.h"

struct PhysicsJobQueue {
    KlyJobSystem *js;
    KlyJobCounter counter;
};

PhysicsJobQueue *physics_jobs_create(KlyJobSystem *js) {
    PhysicsJobQueue *q = KLY_NEW(PhysicsJobQueue);
    q->js = js;
    return q;
}

void physics_jobs_destroy(PhysicsJobQueue *q) {
    if (!q) return;
    physics_jobs_wait(q);
    kly_free(q);
}

uint32_t physics_jobs_worker_count(const PhysicsJobQueue *q) {
    return q && q->js ? kly_jobs_worker_count(q->js) : 0;
}

void physics_jobs_submit(PhysicsJobQueue *q, void (*fn)(void *arg), void *arg) {
    kly_job_submit(q->js, fn, arg, KLY_JOB_HIGH, &q->counter);
}

void physics_jobs_wait(PhysicsJobQueue *q) {
    if (q && q->js) kly_job_wait(q->js, &q->counter);
}
