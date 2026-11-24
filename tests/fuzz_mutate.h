/* Deterministic, bounded input mutation for file-reader fuzz tests.
 *
 *   FuzzRng r = fuzz_rng(seed);
 *   fuzz_mutate(&r, valid_text, len, &out);   // out: a KlyStrBuf
 *
 * Each call applies one to four edits to a known-good input: byte flips,
 * deletions, duplicated ranges and tokens from a dictionary of values that
 * tend to break readers (range edges, non-finite numbers, structure). The
 * sequence depends only on the seed, so a failure reproduces exactly. */
#ifndef KLY_FUZZ_MUTATE_H
#define KLY_FUZZ_MUTATE_H

#include "kly/mem.h"

#include <string.h>

typedef struct FuzzRng {
    uint64_t s;
} FuzzRng;

static inline FuzzRng fuzz_rng(uint64_t seed) { return (FuzzRng){ seed * 0x9e3779b97f4a7c15ull + 1 }; }

static inline uint64_t fuzz_next(FuzzRng *r) {
    uint64_t z = (r->s += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

static inline uint32_t fuzz_below(FuzzRng *r, uint32_t n) { return n ? (uint32_t)(fuzz_next(r) % n) : 0; }

static const char *const fuzz_tokens[] = {
    "0", "-1", "1", "2147483647", "-2147483648", "2147483648", "4294967296", "-4294967297",
    "9223372036854775807", "-9223372036854775808", "18446744073709551615", "1048575", "-1048575", "1048576",
    "-1048576", "65536", "1e308", "-1e308", "1e-300", "0.5", "-0.0", "#nan", "#inf", "#-inf", "#true", "#false",
    "#null", "\"\"", "\"x\"", "{", "}", "{\n", "}\n", "\n", " ", ";", "=", "\"x+0000.y+0000.z+0000\"",
    "\"x+1048575.y-1048575.z+0000\"", "\"x-2147483648.y+0000.z+0000\"", "\"x+99999999999.y+0000.z+0000\"",
    "\"w:Main/x+0000.y+0000.z+0000\"", "\"w:Nope/x+0000.y+0000.z+0000\"", "\"none\"", "\"lod\"", "\"full\"",
    "\"structure\"", "\"-\"", "\"*70000\"", "\"wall*70000\"", "\"wall@3m!\"", "\"wall+\"", "(u8)", "/-",
};

/* out = in with 1..4 random edits. */
static inline void fuzz_mutate(FuzzRng *r, const char *in, size_t len, KlyStrBuf *out) {
    kly_sb_clear(out);
    kly_sb_append(out, (KlyStr){ in, len });
    uint32_t edits = 1 + fuzz_below(r, 4);
    for (uint32_t e = 0; e < edits; ++e) {
        size_t n = out->len;
        uint32_t at = fuzz_below(r, (uint32_t)n + 1);
        switch (fuzz_below(r, 5)) {
        case 0: /* flip a byte */
            if (n) out->data[fuzz_below(r, (uint32_t)n)] ^= (char)(1u << fuzz_below(r, 7));
            break;
        case 1: { /* delete a short range */
            uint32_t want = 1 + fuzz_below(r, 16); /* KLY_MIN evaluates twice */
            uint32_t k = KLY_MIN(want, (uint32_t)(n - at));
            memmove(out->data + at, out->data + at + k, n - at - k);
            out->len -= k;
            out->data[out->len] = 0;
            break;
        }
        case 2: { /* duplicate a range elsewhere */
            if (!n) break;
            uint32_t from = fuzz_below(r, (uint32_t)n), want = 1 + fuzz_below(r, 64);
            uint32_t k = KLY_MIN(want, (uint32_t)(n - from));
            char tmp[64];
            memcpy(tmp, out->data + from, k);
            KlyStrBuf t = { 0 };
            kly_sb_append(&t, (KlyStr){ out->data, at });
            kly_sb_append(&t, (KlyStr){ tmp, k });
            kly_sb_append(&t, (KlyStr){ out->data + at, n - at });
            kly_sb_free(out);
            *out = t;
            break;
        }
        default: { /* insert or replace with a token */
            const char *tok = fuzz_tokens[fuzz_below(r, (uint32_t)KLY_ARRAY_COUNT(fuzz_tokens))];
            uint32_t want = fuzz_below(r, 2) ? 0 : fuzz_below(r, 12);
            uint32_t drop = KLY_MIN(want, (uint32_t)(n - at));
            KlyStrBuf t = { 0 };
            kly_sb_append(&t, (KlyStr){ out->data, at });
            kly_sb_append_c(&t, tok);
            kly_sb_append(&t, (KlyStr){ out->data + at + drop, n - at - drop });
            kly_sb_free(out);
            *out = t;
            break;
        }
        }
    }
    if (!out->data) kly_sb_append_c(out, "");
}

#endif
