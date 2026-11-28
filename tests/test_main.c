#include "kly_test.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/thread.h"

#include <stdarg.h>
#include <stdlib.h>

static KlyTestCase *g_head, *g_tail;
static int g_failures_in_test;
static bool g_allow_leaks;
static char g_tmpdir[512];

void kly_test_register(KlyTestCase *tc) {
    if (g_tail) g_tail->next = tc;
    else g_head = tc;
    g_tail = tc;
}

void kly_test_fail(const char *file, int line, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "    FAIL %s:%d: ", file, line);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    g_failures_in_test++;
}

void kly_test_allow_leaks(void) { g_allow_leaks = true; }

const char *kly_test_tmpdir(void) {
    if (!g_tmpdir[0]) {
        const char *base = getenv("KLY_TEST_TMP");
#if defined(_WIN32)
        if (!base) base = getenv("TEMP");
#endif
        if (!base) base = "/tmp";
        snprintf(g_tmpdir, sizeof g_tmpdir, "%s/klytest-%llu", base,
                 (unsigned long long)(kly_time_ns() % 1000000007ull));
        kly_fs_mkdirs(g_tmpdir);
    }
    return g_tmpdir;
}

/* Streaming that doesn't settle is a bug (residency is a frame input:
 * a wait that gives up leaves the run depending on how far it got). */
static void unsettled_sink(KlyLogLevel level, const char *file, int line, const char *msg, void *user) {
    KLY_UNUSED(user);
    if (level >= KLY_LOG_WARN && strstr(msg, "did not settle")) kly_test_fail(file, line, "%s", msg);
}

int main(int argc, char **argv) {
    const char *filter = NULL;
    for (int i = 1; i < argc; i++) {
        /* the build's slangc, for suites that compile shaders at runtime */
        if (strncmp(argv[i], "--slangc=", 9) == 0) {
#if defined(_WIN32)
            _putenv_s("KLY_SLANGC", argv[i] + 9);
#else
            setenv("KLY_SLANGC", argv[i] + 9, 1);
#endif
        } else if (!filter) {
            filter = argv[i];
        }
    }
    int run = 0, failed = 0;
    kly_log_set_level(KLY_LOG_WARN);
    kly_log_add_sink(unsettled_sink, NULL);
    /* Warm process-lifetime caches so they don't show up as leaks. */
    kly_intern_c("");
    for (KlyTestCase *tc = g_head; tc; tc = tc->next) {
        if (filter && !strstr(tc->name, filter)) continue;
        g_failures_in_test = 0;
        g_allow_leaks = false;
        int64_t before = kly_mem_live_allocations();
        uint64_t t0 = kly_time_ns();
        tc->fn();
        double ms = (double)(kly_time_ns() - t0) / 1e6;
        int64_t leaked = kly_mem_live_allocations() - before;
        if (leaked != 0 && !g_allow_leaks) {
            fprintf(stderr, "    FAIL %s: %lld allocation(s) leaked\n", tc->name, (long long)leaked);
            g_failures_in_test++;
        }
        run++;
        if (g_failures_in_test) {
            failed++;
            fprintf(stderr, "[FAIL] %s (%.2f ms)\n", tc->name, ms);
        } else if (getenv("KLY_TEST_VERBOSE")) {
            fprintf(stderr, "[ ok ] %s (%.2f ms)\n", tc->name, ms);
        }
    }
    if (g_tmpdir[0]) kly_fs_remove_tree(g_tmpdir);
    fprintf(stderr, "%d test(s), %d failed\n", run, failed);
    return failed ? 1 : 0;
}
