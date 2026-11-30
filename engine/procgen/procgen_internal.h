/* Shared helpers of the procgen module's files. */
#ifndef KLY_PROCGEN_INTERNAL_H
#define KLY_PROCGEN_INTERNAL_H

#include "kly/mem.h"
#include "kly/procgen.h"

#include <math.h>
#include <string.h>

static inline float pg_clamp01(float x) { return x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x; }
static inline float pg_lerp(float a, float b, float t) { return a + (b - a) * t; }
static inline float pg_smooth(float e0, float e1, float x) {
    float t = pg_clamp01((x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}
/* A deterministic float in [lo, hi) from a running hash state. */
static inline float pg_rand(uint32_t *state, float lo, float hi) {
    *state = kly_procgen_hash((int32_t)*state, 0x51ed27, 0x2c1b, 0x68e31da4u);
    return lo + (hi - lo) * kly_procgen_unit(*state);
}

#endif
