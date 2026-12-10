/* Klytotech — minimal test harness.
 *
 *   KLY_TEST(name) { KLY_EXPECT(x == 1); KLY_EXPECT_EQ_INT(a, b); }
 *   KLY_TEST_SLOW(name) { ... }   skipped by quick runs (KLY_TEST_QUICK=1)
 *
 * Tests self-register. Each test file links with tests/test_main.c, which
 * runs everything (or tests whose names contain argv[1]) and checks for
 * leaked allocations per test.
 *
 * Slow cases are the inherently expensive ones (long simulations, timing
 * runs, exhaustive sweeps) whose ground the quick cases of the suite cover
 * in part; full runs (the default, and every CI tier before merging) still
 * run them. Don't mark a case slow to hide a slow fixture: make the fixture
 * cheaper or share it across the suite. */
#ifndef KLY_TEST_H
#define KLY_TEST_H

#include "kly/base.h"

#include <math.h>
#include <stdio.h>

typedef void (*KlyTestFn)(void);

typedef struct KlyTestCase {
    const char *name;
    const char *file;
    KlyTestFn fn;
    struct KlyTestCase *next;
    unsigned flags; /* KLY_TEST_FLAG_* */
} KlyTestCase;

#define KLY_TEST_FLAG_SLOW 1u

void kly_test_register(KlyTestCase *tc);
void kly_test_fail(const char *file, int line, const char *fmt, ...) KLY_PRINTF(3, 4);
/* Allocations a test may legitimately leave behind (process-lifetime caches). */
void kly_test_allow_leaks(void);
/* Directory for temporary files, unique per test run. */
const char *kly_test_tmpdir(void);

#if defined(_MSC_VER)
#pragma section(".CRT$XCU", read)
#define KLY_TEST_CTOR(fn)                                                              \
    static void fn(void);                                                              \
    __declspec(allocate(".CRT$XCU")) void (*fn##_ptr)(void) = fn;                      \
    static void fn(void)
#else
#define KLY_TEST_CTOR(fn) __attribute__((constructor)) static void fn(void)
#endif

#define KLY_TEST(name)                                                                        \
    static void kly_test_fn_##name(void);                                                     \
    static KlyTestCase kly_test_case_##name = { #name, __FILE__, kly_test_fn_##name, 0, 0u }; \
    KLY_TEST_CTOR(kly_test_reg_##name) { kly_test_register(&kly_test_case_##name); }          \
    static void kly_test_fn_##name(void)

/* (Separate bodies, not one macro calling another: a name passed on would be
 * macro-expanded before pasting.) */
#define KLY_TEST_SLOW(name)                                                                                   \
    static void kly_test_fn_##name(void);                                                                     \
    static KlyTestCase kly_test_case_##name = { #name, __FILE__, kly_test_fn_##name, 0, KLY_TEST_FLAG_SLOW }; \
    KLY_TEST_CTOR(kly_test_reg_##name) { kly_test_register(&kly_test_case_##name); }                          \
    static void kly_test_fn_##name(void)

#define KLY_EXPECT(cond)                                                               \
    do {                                                                               \
        if (!(cond)) kly_test_fail(__FILE__, __LINE__, "expected: %s", #cond);          \
    } while (0)

#define KLY_REQUIRE(cond)                                                              \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            kly_test_fail(__FILE__, __LINE__, "required: %s", #cond);                  \
            return;                                                                    \
        }                                                                              \
    } while (0)

/* KLY_REQUIRE that jumps to `label` (the test's cleanup) instead of
 * returning, so a failed requirement does not also leak. */
#define KLY_REQUIRE_OR_GOTO(cond, label)                                               \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            kly_test_fail(__FILE__, __LINE__, "required: %s", #cond);                  \
            goto label;                                                                \
        }                                                                              \
    } while (0)

#define KLY_EXPECT_EQ_INT(a, b)                                                        \
    do {                                                                               \
        long long kly_a_ = (long long)(a), kly_b_ = (long long)(b);                    \
        if (kly_a_ != kly_b_)                                                          \
            kly_test_fail(__FILE__, __LINE__, "%s == %s (%lld vs %lld)", #a, #b,        \
                          kly_a_, kly_b_);                                             \
    } while (0)

#define KLY_EXPECT_EQ_U64(a, b)                                                        \
    do {                                                                               \
        unsigned long long kly_a_ = (unsigned long long)(a), kly_b_ = (unsigned long long)(b); \
        if (kly_a_ != kly_b_)                                                          \
            kly_test_fail(__FILE__, __LINE__, "%s == %s (%llu vs %llu)", #a, #b,        \
                          kly_a_, kly_b_);                                             \
    } while (0)

#define KLY_EXPECT_NEAR(a, b, eps)                                                     \
    do {                                                                               \
        double kly_a_ = (double)(a), kly_b_ = (double)(b);                             \
        if (!(fabs(kly_a_ - kly_b_) <= (eps)))                                         \
            kly_test_fail(__FILE__, __LINE__, "%s ~= %s (%g vs %g)", #a, #b, kly_a_,    \
                          kly_b_);                                                     \
    } while (0)

#define KLY_EXPECT_STR(a, b)                                                           \
    do {                                                                               \
        const char *kly_a_ = (a), *kly_b_ = (b);                                       \
        if (!kly_a_ || !kly_b_ || strcmp(kly_a_, kly_b_) != 0)                         \
            kly_test_fail(__FILE__, __LINE__, "%s == %s (\"%s\" vs \"%s\")", #a, #b,    \
                          kly_a_ ? kly_a_ : "(null)", kly_b_ ? kly_b_ : "(null)");     \
    } while (0)

#endif
