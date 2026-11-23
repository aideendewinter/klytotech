#include "kly/thread.h"

#include <stdio.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>

void kly_mutex_init(KlyMutex *m) { InitializeSRWLock((PSRWLOCK)m); }
void kly_mutex_destroy(KlyMutex *m) { KLY_UNUSED(m); }
void kly_mutex_lock(KlyMutex *m) { AcquireSRWLockExclusive((PSRWLOCK)m); }
void kly_mutex_unlock(KlyMutex *m) { ReleaseSRWLockExclusive((PSRWLOCK)m); }
void kly_cond_init(KlyCond *c) { InitializeConditionVariable((PCONDITION_VARIABLE)c); }
void kly_cond_destroy(KlyCond *c) { KLY_UNUSED(c); }
void kly_cond_wait(KlyCond *c, KlyMutex *m) {
    SleepConditionVariableSRW((PCONDITION_VARIABLE)c, (PSRWLOCK)m, INFINITE, 0);
}
bool kly_cond_wait_ms(KlyCond *c, KlyMutex *m, uint32_t ms) {
    return SleepConditionVariableSRW((PCONDITION_VARIABLE)c, (PSRWLOCK)m, ms, 0) != 0;
}
void kly_cond_signal(KlyCond *c) { WakeConditionVariable((PCONDITION_VARIABLE)c); }
void kly_cond_broadcast(KlyCond *c) { WakeAllConditionVariable((PCONDITION_VARIABLE)c); }

static unsigned __stdcall thread_entry(void *arg) {
    KlyThread *t = arg;
    if (t->priority == KLY_THREAD_PRIORITY_LOW)
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    else if (t->priority == KLY_THREAD_PRIORITY_LOWEST)
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    t->fn(t->arg);
    return 0;
}

bool kly_thread_start(KlyThread *t, const char *name, KlyThreadFn fn, void *arg,
                      KlyThreadPriority priority) {
    t->fn = fn;
    t->arg = arg;
    t->priority = priority;
    snprintf(t->name, sizeof t->name, "%s", name ? name : "kly");
    t->handle = (void *)_beginthreadex(NULL, 0, thread_entry, t, 0, NULL);
    return t->handle != NULL;
}

void kly_thread_join(KlyThread *t) {
    WaitForSingleObject(t->handle, INFINITE);
    CloseHandle(t->handle);
}
void kly_thread_yield(void) { SwitchToThread(); }
void kly_thread_sleep_ms(uint32_t ms) { Sleep(ms); }
uint32_t kly_cpu_count(void) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors ? si.dwNumberOfProcessors : 1;
}
uint64_t kly_time_ns(void) {
    static LARGE_INTEGER freq;
    LARGE_INTEGER c;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&c);
    return (uint64_t)((double)c.QuadPart * 1e9 / (double)freq.QuadPart);
}

#else
#include <errno.h>
#include <sched.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif

void kly_mutex_init(KlyMutex *m) { pthread_mutex_init(&m->m, NULL); }
void kly_mutex_destroy(KlyMutex *m) { pthread_mutex_destroy(&m->m); }
void kly_mutex_lock(KlyMutex *m) { pthread_mutex_lock(&m->m); }
void kly_mutex_unlock(KlyMutex *m) { pthread_mutex_unlock(&m->m); }
void kly_cond_init(KlyCond *c) { pthread_cond_init(&c->c, NULL); }
void kly_cond_destroy(KlyCond *c) { pthread_cond_destroy(&c->c); }
void kly_cond_wait(KlyCond *c, KlyMutex *m) { pthread_cond_wait(&c->c, &m->m); }
bool kly_cond_wait_ms(KlyCond *c, KlyMutex *m, uint32_t ms) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    return pthread_cond_timedwait(&c->c, &m->m, &ts) != ETIMEDOUT;
}
void kly_cond_signal(KlyCond *c) { pthread_cond_signal(&c->c); }
void kly_cond_broadcast(KlyCond *c) { pthread_cond_broadcast(&c->c); }

static void *thread_entry(void *arg) {
    KlyThread *t = arg;
#if defined(__linux__)
    /* On Linux, nice values are per-thread. */
    if (t->priority != KLY_THREAD_PRIORITY_NORMAL)
        setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid),
                    t->priority == KLY_THREAD_PRIORITY_LOWEST ? 19 : 10);
    pthread_setname_np(pthread_self(), t->name);
#elif defined(__APPLE__)
    pthread_setname_np(t->name);
#endif
    t->fn(t->arg);
    return NULL;
}

bool kly_thread_start(KlyThread *t, const char *name, KlyThreadFn fn, void *arg,
                      KlyThreadPriority priority) {
    t->fn = fn;
    t->arg = arg;
    t->priority = priority;
    snprintf(t->name, sizeof t->name, "%.15s", name ? name : "kly");
    return pthread_create(&t->handle, NULL, thread_entry, t) == 0;
}

void kly_thread_join(KlyThread *t) { pthread_join(t->handle, NULL); }
void kly_thread_yield(void) { sched_yield(); }
void kly_thread_sleep_ms(uint32_t ms) {
    struct timespec ts = { (time_t)(ms / 1000), (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}
uint32_t kly_cpu_count(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (uint32_t)n : 1;
}
uint64_t kly_time_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
#endif
