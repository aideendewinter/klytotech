/* glibc compatibility for builds that target an older glibc than the one
 * SDL's build assumes (build.zig pins shipped Linux binaries to glibc 2.28):
 * SDL's semaphores call sem_clockwait (glibc 2.30) with CLOCK_MONOTONIC.
 * For an older target this provides it on top of sem_timedwait, converting
 * the monotonic deadline to a real-time one. Compiled to nothing for a
 * glibc 2.30 or later target (every development build). */
#if defined(__linux__)
#include <features.h>
#endif

#if defined(__GLIBC__) && (__GLIBC__ == 2 && __GLIBC_MINOR__ < 30)
#include <errno.h>
#include <semaphore.h>
#include <time.h>

int sem_clockwait(sem_t *sem, clockid_t clock, const struct timespec *abstime);

int sem_clockwait(sem_t *sem, clockid_t clock, const struct timespec *abstime) {
    if (clock == CLOCK_REALTIME) return sem_timedwait(sem, abstime);
    struct timespec now, real;
    if (clock_gettime(clock, &now) != 0 || clock_gettime(CLOCK_REALTIME, &real) != 0) return -1; // determinism: SDL semaphore timeouts only
    long long ns = (long long)(abstime->tv_sec - now.tv_sec) * 1000000000LL + (abstime->tv_nsec - now.tv_nsec);
    if (ns < 0) ns = 0;
    ns += (long long)real.tv_sec * 1000000000LL + real.tv_nsec;
    struct timespec deadline = { (time_t)(ns / 1000000000LL), (long)(ns % 1000000000LL) };
    return sem_timedwait(sem, &deadline);
}
#else
typedef int kly_glibc_compat_unused; /* an empty translation unit isn't ISO C */
#endif
