/* Klytotech — threads, locks and atomics (thin platform layer). */
#ifndef KLY_THREAD_H
#define KLY_THREAD_H

#include "base.h"

#include <stdatomic.h>

#if defined(_WIN32)
typedef struct { void *p; } KlyMutex;   /* SRWLOCK */
typedef struct { void *p; } KlyCond;    /* CONDITION_VARIABLE */
#define KLY_MUTEX_INIT { 0 }
#define KLY_COND_INIT { 0 }
typedef void *KlyThreadHandle;
#else
#include <pthread.h>
typedef struct { pthread_mutex_t m; } KlyMutex;
typedef struct { pthread_cond_t c; } KlyCond;
#define KLY_MUTEX_INIT { PTHREAD_MUTEX_INITIALIZER }
#define KLY_COND_INIT { PTHREAD_COND_INITIALIZER }
typedef pthread_t KlyThreadHandle;
#endif

KLY_EXTERN_C_BEGIN

void kly_mutex_init(KlyMutex *m);
void kly_mutex_destroy(KlyMutex *m);
void kly_mutex_lock(KlyMutex *m);
void kly_mutex_unlock(KlyMutex *m);

void kly_cond_init(KlyCond *c);
void kly_cond_destroy(KlyCond *c);
void kly_cond_wait(KlyCond *c, KlyMutex *m);
/* Returns false on timeout. */
bool kly_cond_wait_ms(KlyCond *c, KlyMutex *m, uint32_t ms);
void kly_cond_signal(KlyCond *c);
void kly_cond_broadcast(KlyCond *c);

typedef void (*KlyThreadFn)(void *arg);

typedef enum KlyThreadPriority {
    KLY_THREAD_PRIORITY_NORMAL,
    KLY_THREAD_PRIORITY_LOW,
    KLY_THREAD_PRIORITY_LOWEST,
} KlyThreadPriority;

typedef struct KlyThread {
    KlyThreadHandle handle;
    KlyThreadFn fn;
    void *arg;
    KlyThreadPriority priority;
    char name[32];
} KlyThread;

/* The KlyThread must stay at a stable address until joined. */
bool kly_thread_start(KlyThread *t, const char *name, KlyThreadFn fn, void *arg,
                      KlyThreadPriority priority);
void kly_thread_join(KlyThread *t);
void kly_thread_yield(void);
void kly_thread_sleep_ms(uint32_t ms);
uint32_t kly_cpu_count(void);

/* Monotonic clock for profiling and presentation only. Simulation code must
 * never make decisions based on this (see docs/determinism.md). */
uint64_t kly_time_ns(void);

KLY_EXTERN_C_END

#endif
