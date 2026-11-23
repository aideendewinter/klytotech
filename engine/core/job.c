#include "kly/job.h"
#include "kly/mem.h"

typedef struct Job {
    KlyJobFn fn;
    void *arg;
    KlyJobCounter *counter;
} Job;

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

static void run_job(KlyJobSystem *js, Job j) {
    j.fn(j.arg);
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
    if (counter) atomic_fetch_add(&counter->pending, 1);
    kly_mutex_lock(&js->lock);
    queue_push(&js->queues[prio], (Job){ fn, arg, counter });
    kly_cond_signal(&js->work_cv);
    kly_mutex_unlock(&js->lock);
}

void kly_job_wait(KlyJobSystem *js, KlyJobCounter *counter) {
    while (atomic_load(&counter->pending) > 0) {
        Job j;
        kly_mutex_lock(&js->lock);
        if (pop_locked(js, &j)) {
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
