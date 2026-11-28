#include "kly/job.h"
#include "kly/mem.h"

typedef struct Job {
    KlyJobFn fn;
    void *arg;
    KlyJobCounter *counter;
    const void *group; /* the job tree it belongs to (see kly_job_wait) */
} Job;

/* The group of the job this thread runs (NULL outside jobs): what jobs it
 * submits belong to. */
static _Thread_local const void *t_group;

typedef struct JobQueue {
    Job *items;
    uint32_t head, count, cap; /* ring buffer */
} JobQueue;

struct KlyJobSystem {
    KlyMutex lock;
    KlyCond work_cv;  /* signalled when jobs are queued */
    KlyCond done_cv;  /* signalled when a counter reaches zero */
    JobQueue queues[KLY_JOB_PRIORITY_COUNT];
    KlyThread *threads;
    uint32_t thread_count;
    bool stopping;
};

static void queue_push(JobQueue *q, Job j) {
    if (q->count == q->cap) {
        uint32_t nc = q->cap ? q->cap * 2 : 64;
        Job *n = kly_alloc(sizeof(Job) * nc);
        for (uint32_t i = 0; i < q->count; ++i) n[i] = q->items[(q->head + i) % q->cap];
        kly_free(q->items);
        q->items = n;
        q->head = 0;
        q->cap = nc;
    }
    q->items[(q->head + q->count) % q->cap] = j;
    q->count++;
}

static bool pop_locked(KlyJobSystem *js, Job *out) {
    for (int p = 0; p < KLY_JOB_PRIORITY_COUNT; ++p) {
        JobQueue *q = &js->queues[p];
        if (q->count) {
            *out = q->items[q->head];
            q->head = (q->head + 1) % q->cap;
            q->count--;
            return true;
        }
    }
    return false;
}

/* The first queued job of the counter's group (highest priority first),
 * taken out of its queue: a wait helps with its own job tree only, so
 * waiting for one group of jobs never runs another group's (a long job of
 * someone else's would hold the waiter up for as long as it runs). */
static bool pop_own_locked(KlyJobSystem *js, const KlyJobCounter *counter, Job *out) {
    const void *group = counter->group;
    for (int p = 0; p < KLY_JOB_PRIORITY_COUNT; ++p) {
        JobQueue *q = &js->queues[p];
        for (uint32_t i = 0; i < q->count; ++i) {
            uint32_t at = (q->head + i) % q->cap;
            if (q->items[at].counter != counter && (!group || q->items[at].group != group)) continue;
            *out = q->items[at];
            /* close the gap: the jobs before it move up one place */
            for (uint32_t k = i; k > 0; --k) q->items[(q->head + k) % q->cap] = q->items[(q->head + k - 1) % q->cap];
            q->head = (q->head + 1) % q->cap;
            q->count--;
            return true;
        }
    }
    return false;
}

static void run_job(KlyJobSystem *js, Job j) {
    const void *outer = t_group;
    t_group = j.group;
    j.fn(j.arg);
    t_group = outer;
    if (j.counter && atomic_fetch_sub(&j.counter->pending, 1) == 1) {
        kly_mutex_lock(&js->lock);
        kly_cond_broadcast(&js->done_cv);
        kly_mutex_unlock(&js->lock);
    }
}

static void worker_main(void *arg) {
    KlyJobSystem *js = arg;
    kly_mutex_lock(&js->lock);
    for (;;) {
        Job j;
        if (pop_locked(js, &j)) {
            kly_mutex_unlock(&js->lock);
            run_job(js, j);
            kly_mutex_lock(&js->lock);
            continue;
        }
        if (js->stopping) break;
        kly_cond_wait(&js->work_cv, &js->lock);
    }
    kly_mutex_unlock(&js->lock);
}

KlyJobSystem *kly_jobs_create(const KlyJobSystemDesc *desc) {
    KlyJobSystem *js = KLY_NEW(KlyJobSystem);
    kly_mutex_init(&js->lock);
    kly_cond_init(&js->work_cv);
    kly_cond_init(&js->done_cv);
    uint32_t n = desc && desc->worker_count ? desc->worker_count : kly_cpu_count() - 1;
    if (n < 1) n = 1;
    js->thread_count = n;
    js->threads = KLY_NEW_ARRAY(KlyThread, n);
    for (uint32_t i = 0; i < n; ++i)
        kly_thread_start(&js->threads[i], desc && desc->name ? desc->name : "kly-job", worker_main,
                         js, desc ? desc->thread_priority : KLY_THREAD_PRIORITY_NORMAL);
    return js;
}

void kly_jobs_destroy(KlyJobSystem *js) {
    if (!js) return;
    kly_mutex_lock(&js->lock);
    js->stopping = true;
    kly_cond_broadcast(&js->work_cv);
    kly_mutex_unlock(&js->lock);
    for (uint32_t i = 0; i < js->thread_count; ++i) kly_thread_join(&js->threads[i]);
    for (int p = 0; p < KLY_JOB_PRIORITY_COUNT; ++p) kly_free(js->queues[p].items);
    kly_free(js->threads);
    kly_cond_destroy(&js->work_cv);
    kly_cond_destroy(&js->done_cv);
    kly_mutex_destroy(&js->lock);
    kly_free(js);
}

uint32_t kly_jobs_worker_count(const KlyJobSystem *js) { return js->thread_count; }

void kly_job_submit(KlyJobSystem *js, KlyJobFn fn, void *arg, KlyJobPriority prio,
                    KlyJobCounter *counter) {
    /* a job submitted by a job belongs to that job's tree; else the counter
     * starts a tree of its own */
    const void *group = t_group ? t_group : (const void *)counter;
    if (counter) {
        counter->group = group;
        atomic_fetch_add(&counter->pending, 1);
    }
    kly_mutex_lock(&js->lock);
    queue_push(&js->queues[prio], (Job){ fn, arg, counter, group });
    kly_cond_signal(&js->work_cv);
    kly_mutex_unlock(&js->lock);
}

void kly_job_wait(KlyJobSystem *js, KlyJobCounter *counter) {
    while (atomic_load(&counter->pending) > 0) {
        Job j;
        kly_mutex_lock(&js->lock);
        if (pop_own_locked(js, counter, &j)) {
            kly_mutex_unlock(&js->lock);
            run_job(js, j);
            continue;
        }
        if (atomic_load(&counter->pending) > 0) kly_cond_wait_ms(&js->done_cv, &js->lock, 5);
        kly_mutex_unlock(&js->lock);
    }
}

typedef struct ForChunk {
    KlyParallelForFn fn;
    void *ctx;
    uint32_t begin, end, index;
} ForChunk;

static void for_chunk_run(void *arg) {
    ForChunk *c = arg;
    c->fn(c->ctx, c->begin, c->end, c->index);
}

void kly_job_parallel_for(KlyJobSystem *js, uint32_t count, uint32_t grain, KlyParallelForFn fn,
                          void *ctx) {
    if (!count) return;
    if (!grain) grain = 1;
    uint32_t chunks = kly_job_chunk_count(count, grain);
    if (chunks == 1 || !js) {
        for (uint32_t c = 0; c < chunks; ++c)
            fn(ctx, c * grain, KLY_MIN(count, (c + 1) * grain), c);
        return;
    }
    ForChunk stack_chunks[64];
    ForChunk *cs = chunks <= 64 ? stack_chunks : kly_alloc(sizeof(ForChunk) * chunks);
    KlyJobCounter counter = { 0 };
    for (uint32_t c = 1; c < chunks; ++c) {
        cs[c] = (ForChunk){ fn, ctx, c * grain, KLY_MIN(count, (c + 1) * grain), c };
        kly_job_submit(js, for_chunk_run, &cs[c], KLY_JOB_HIGH, &counter);
    }
    fn(ctx, 0, KLY_MIN(count, grain), 0); /* first chunk on the calling thread */
    kly_job_wait(js, &counter);
    if (cs != stack_chunks) kly_free(cs);
}
