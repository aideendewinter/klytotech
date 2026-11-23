/* Klytotech — deterministic random numbers.
 *
 * Engine systems never use randomness of their own. Designers draw from
 * named streams seeded from the world seed, so adding a roll to one stream
 * never shifts another. Entropy is an explicit opt-in. */
#ifndef KLY_RNG_H
#define KLY_RNG_H

#include "base.h"

KLY_EXTERN_C_BEGIN

/* PCG32 (XSH-RR). 16 bytes of state, fully reflectable. */
typedef struct KlyRng {
    uint64_t state;
    uint64_t inc;
} KlyRng;

KlyRng kly_rng_seed(uint64_t seed, uint64_t sequence);
uint32_t kly_rng_u32(KlyRng *r);
uint64_t kly_rng_u64(KlyRng *r);
/* Uniform integer in [0, bound) without modulo bias. bound must be > 0. */
uint32_t kly_rng_below(KlyRng *r, uint32_t bound);
/* Uniform integer in [lo, hi] inclusive. */
int32_t kly_rng_range_i32(KlyRng *r, int32_t lo, int32_t hi);
/* Uniform float in [0, 1). Built from integer bits, identical everywhere. */
float kly_rng_f32(KlyRng *r);
double kly_rng_f64(KlyRng *r);
/* Picks an index from integer weights (weights sum must be > 0). */
uint32_t kly_rng_weighted(KlyRng *r, const uint32_t *weights, uint32_t count);

/* Process-wide world seed used to derive named streams. */
void kly_rng_set_world_seed(uint64_t seed);
uint64_t kly_rng_world_seed(void);
/* Stream seeded from world seed + name (stable across runs and platforms). */
KlyRng kly_rng_stream(const char *name);
KlyRng kly_rng_stream_from(uint64_t base_seed, const char *name);
/* Explicit opt-in to OS entropy: the only nondeterministic source. */
KlyRng kly_rng_entropy(void);

KLY_EXTERN_C_END

#endif
