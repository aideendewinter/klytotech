#include "kly/rng.h"
#include "kly/mem.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#else
#include <stdio.h>
#endif

static uint64_t g_world_seed = 0x6b6c79746f746563ull; /* "klytotec" */

KlyRng kly_rng_seed(uint64_t seed, uint64_t sequence) {
    KlyRng r = { 0, (sequence << 1u) | 1u };
    kly_rng_u32(&r);
    r.state += seed;
    kly_rng_u32(&r);
    return r;
}

uint32_t kly_rng_u32(KlyRng *r) {
    uint64_t old = r->state;
    r->state = old * 6364136223846793005ull + r->inc;
    uint32_t xorshifted = (uint32_t)(((old >> 18u) ^ old) >> 27u);
    uint32_t rot = (uint32_t)(old >> 59u);
    return (xorshifted >> rot) | (xorshifted << ((-rot) & 31));
}

uint64_t kly_rng_u64(KlyRng *r) {
    uint64_t hi = kly_rng_u32(r);
    return (hi << 32) | kly_rng_u32(r);
}

uint32_t kly_rng_below(KlyRng *r, uint32_t bound) {
    KLY_ASSERT(bound > 0);
    /* Lemire's nearly-divisionless method. */
    uint64_t m = (uint64_t)kly_rng_u32(r) * bound;
    uint32_t l = (uint32_t)m;
    if (l < bound) {
        uint32_t t = (0u - bound) % bound;
        while (l < t) {
            m = (uint64_t)kly_rng_u32(r) * bound;
            l = (uint32_t)m;
        }
    }
    return (uint32_t)(m >> 32);
}

int32_t kly_rng_range_i32(KlyRng *r, int32_t lo, int32_t hi) {
    KLY_ASSERT(hi >= lo);
    uint64_t span = (uint64_t)((int64_t)hi - lo) + 1;
    if (span > UINT32_MAX) return (int32_t)((int64_t)lo + (int64_t)(kly_rng_u64(r) % span));
    return (int32_t)((int64_t)lo + kly_rng_below(r, (uint32_t)span));
}

float kly_rng_f32(KlyRng *r) { return (float)(kly_rng_u32(r) >> 8) * (1.0f / 16777216.0f); }

double kly_rng_f64(KlyRng *r) {
    return (double)(kly_rng_u64(r) >> 11) * (1.0 / 9007199254740992.0);
}

uint32_t kly_rng_weighted(KlyRng *r, const uint32_t *w, uint32_t count) {
    uint64_t total = 0;
    for (uint32_t i = 0; i < count; ++i) total += w[i];
    KLY_ASSERT(total > 0);
    uint64_t pick = total <= UINT32_MAX ? kly_rng_below(r, (uint32_t)total) : kly_rng_u64(r) % total;
    for (uint32_t i = 0; i < count; ++i) {
        if (pick < w[i]) return i;
        pick -= w[i];
    }
    return count - 1;
}

void kly_rng_set_world_seed(uint64_t seed) { g_world_seed = seed; }
uint64_t kly_rng_world_seed(void) { return g_world_seed; }

KlyRng kly_rng_stream_from(uint64_t base, const char *name) {
    uint64_t h = kly_hash_bytes(name, strlen(name), base);
    return kly_rng_seed(kly_hash_u64(h ^ base), h);
}

KlyRng kly_rng_stream(const char *name) { return kly_rng_stream_from(g_world_seed, name); }

KlyRng kly_rng_entropy(void) {
    uint64_t buf[2] = { 0, 0 };
#if defined(_WIN32)
    BCryptGenRandom(NULL, (PUCHAR)buf, sizeof buf, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
#else
    FILE *f = fopen("/dev/urandom", "rb");
    if (f) {
        if (fread(buf, sizeof buf, 1, f) != 1) buf[0] = (uint64_t)(uintptr_t)&buf;
        fclose(f);
    }
#endif
    return kly_rng_seed(buf[0], buf[1]);
}
