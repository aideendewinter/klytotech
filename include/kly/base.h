/* Klytotech — base definitions shared by every module. */
#ifndef KLY_BASE_H
#define KLY_BASE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
#define KLY_EXTERN_C_BEGIN extern "C" {
#define KLY_EXTERN_C_END }
#else
#define KLY_EXTERN_C_BEGIN
#define KLY_EXTERN_C_END
#endif

#if defined(_WIN32)
#define KLY_PLATFORM_WINDOWS 1
#define KLY_EXPORT __declspec(dllexport)
#elif defined(__APPLE__)
#define KLY_PLATFORM_MACOS 1
#define KLY_EXPORT __attribute__((visibility("default")))
#else
#define KLY_PLATFORM_LINUX 1
#define KLY_EXPORT __attribute__((visibility("default")))
#endif

#if defined(__GNUC__) || defined(__clang__)
#define KLY_LIKELY(x) __builtin_expect(!!(x), 1)
#define KLY_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define KLY_PRINTF(fmt, args) __attribute__((format(printf, fmt, args)))
#define KLY_NORETURN __attribute__((noreturn))
#define KLY_INLINE static inline __attribute__((always_inline))
#else
#define KLY_LIKELY(x) (x)
#define KLY_UNLIKELY(x) (x)
#define KLY_PRINTF(fmt, args)
#define KLY_NORETURN __declspec(noreturn)
#define KLY_INLINE static __forceinline
#endif

#define KLY_ARRAY_COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define KLY_MIN(a, b) ((a) < (b) ? (a) : (b))
#define KLY_MAX(a, b) ((a) > (b) ? (a) : (b))
#define KLY_CLAMP(x, lo, hi) KLY_MIN(KLY_MAX(x, lo), hi)
#define KLY_ALIGN_UP(x, a) (((x) + ((a)-1)) & ~((a)-1))
#define KLY_UNUSED(x) ((void)(x))
#define KLY_CONCAT_(a, b) a##b
#define KLY_CONCAT(a, b) KLY_CONCAT_(a, b)

KLY_EXTERN_C_BEGIN

/* The engine's version, "MAJOR.MINOR.PATCH" (build.zig.zon's .version: one
 * number for the engine, the editor, the player and klyto-build). */
const char *kly_version(void);

KLY_NORETURN void kly_panic_impl(const char *file, int line, const char *fmt, ...) KLY_PRINTF(3, 4);

#define kly_panic(...) kly_panic_impl(__FILE__, __LINE__, __VA_ARGS__)

/* Always-on assertion: engine invariants that must hold in release too. */
#define KLY_CHECK(cond)                                                     \
    do {                                                                    \
        if (KLY_UNLIKELY(!(cond))) kly_panic("check failed: %s", #cond);   \
    } while (0)

#ifdef NDEBUG
#define KLY_ASSERT(cond) ((void)0)
#else
#define KLY_ASSERT(cond) KLY_CHECK(cond)
#endif

/* Non-owning string slice. Not necessarily NUL-terminated. */
typedef struct KlyStr {
    const char *ptr;
    size_t len;
} KlyStr;

#define KLY_STR(lit) ((KlyStr){ (lit), sizeof(lit) - 1 })
#define KLY_STR_FMT "%.*s"
#define KLY_STR_ARG(s) (int)(s).len, (s).ptr

static inline KlyStr kly_str(const char *cstr) {
    return (KlyStr){ cstr, cstr ? strlen(cstr) : 0 };
}
static inline bool kly_str_eq(KlyStr a, KlyStr b) {
    return a.len == b.len && (a.len == 0 || memcmp(a.ptr, b.ptr, a.len) == 0);
}
static inline bool kly_str_eq_c(KlyStr a, const char *b) { return kly_str_eq(a, kly_str(b)); }

KLY_EXTERN_C_END

#endif
