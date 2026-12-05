/* Shared by the celestial module's sources (kly/celestial.h). */
#ifndef KLY_CELESTIAL_INTERNAL_H
#define KLY_CELESTIAL_INTERNAL_H

#include "kly/celestial.h"

#include <stdio.h>

/* A stable 64-bit hash of a seed, a purpose tag and an index (splitmix64
 * finalisers): the per-year, per-cycle and per-sun variation. Its output
 * must never change (saved games and tests depend on it). */
static inline uint64_t celestial_hash(uint64_t seed, uint64_t tag, uint64_t index) {
    uint64_t z = seed * 0x9e3779b97f4a7c15ull ^ (tag + 0x632be59bd9b4e019ull) * 0xbf58476d1ce4e5b9ull ^ index * 0x94d049bb133111ebull;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    z ^= z >> 31;
    z = (z ^ (z >> 29)) * 0xff51afd7ed558ccdull;
    return z ^ (z >> 32);
}

/* A double in [0, 1) from a hash. */
static inline double celestial_unit(uint64_t h) { return (double)(h >> 11) * (1.0 / 9007199254740992.0); }

#endif
