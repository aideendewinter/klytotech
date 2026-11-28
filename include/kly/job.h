/* Klytotech — job system.
 *
 * Work can run on any thread, so callers must merge results in a fixed order
 * (by index, never by completion order). kly_job_parallel_for splits ranges
 * into chunks whose boundaries depend only on the count and grain size. */
#ifndef KLY_JOB_H
#define KLY_JOB_H

#include "base.h"
#include "thread.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyJobSystem KlyJobSystem;

typedef enum KlyJobPriority {
    KLY_JOB_HIGH,
    KLY_JOB_NORMAL,
    KLY_JOB_LOW,
    KLY_JOB_PRIORITY_COUNT,
} KlyJobPriority;

typedef void (*KlyJobFn)(void *arg);

/* Counts outstanding jobs; wait until it reaches zero. Zero-initialise. */
typedef struct KlyJobCounter {
    _Atomic int32_t pending;
    const void *group; /* the job tree its jobs belong to (set by kly_job_submit) */
} KlyJobCounter;

typedef struct KlyJobSystemDesc {
    uint32_t worker_count; /* 0 = cpu count - 1 (at least 1) */
    const char *name;
    KlyThreadPriority thread_priority;
} KlyJobSystemDesc;

KlyJobSystem *kly_jobs_create(const KlyJobSystemDesc *desc);
/* Finishes queued jobs, then stops the workers. */
void kly_jobs_destroy(KlyJobSystem *js);
uint32_t kly_jobs_worker_count(const KlyJobSystem *js);

void kly_job_submit(KlyJobSystem *js, KlyJobFn fn, void *arg, KlyJobPriority prio,
                    KlyJobCounter *counter);
/* Waits for the counter, running queued jobs of its own tree on this
 * thread meanwhile: jobs submitted from outside a job start a tree (their
 * counter's), and jobs submitted by a running job (a parallel_for inside
 * it) join that job's. Other trees' jobs are left to the workers, so a
 * wait never runs an unrelated long job inline (one character's
 * background refinement while another's bake waits for its stages). */
void kly_job_wait(KlyJobSystem *js, KlyJobCounter *counter);

typedef void (*KlyParallelForFn)(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk_index);
/* Splits [0, count) into ceil(count/grain) chunks and waits for all of them. */
void kly_job_parallel_for(KlyJobSystem *js, uint32_t count, uint32_t grain, KlyParallelForFn fn,
                          void *ctx);
static inline uint32_t kly_job_chunk_count(uint32_t count, uint32_t grain) {
    return grain ? (count + grain - 1) / grain : 0;
}

KLY_EXTERN_C_END

#endif
