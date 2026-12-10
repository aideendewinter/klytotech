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

/* The suite's name, from the executable's: test_<suite>[.exe]. */
static void suite_name(const char *argv0, char *out, size_t cap) {
    const char *base = argv0;
    for (const char *p = argv0; *p; p++)
        if (*p == '/' || *p == '\\') base = p + 1;
    snprintf(out, cap, "%s", base);
    size_t n = strlen(out);
    if (n > 4 && strcmp(out + n - 4, ".exe") == 0) out[n - 4] = 0;
}

typedef struct CaseTime {
    const char *name;
    double ms;
    bool failed;
} CaseTime;

/* KLY_TEST_REPORT=<dir>: <dir>/<suite>.tsv, a summary line then one line
 * per case run (name, ms, ok|FAIL), for tools/test.sh's timing table. */
static void write_report(const char *suite, const CaseTime *times, int n, int skipped, double total_ms) {
    const char *dir = getenv("KLY_TEST_REPORT");
    if (!dir || !dir[0]) return;
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.tsv", dir, suite);
    FILE *f = fopen(path, "w");
    if (!f) return;
    int failed = 0;
    for (int i = 0; i < n; i++) failed += times[i].failed;
    fprintf(f, "#suite\t%s\t%.1f\t%d\t%d\t%d\n", suite, total_ms, n, failed, skipped);
    for (int i = 0; i < n; i++) fprintf(f, "%s\t%.1f\t%s\n", times[i].name, times[i].ms, times[i].failed ? "FAIL" : "ok");
    fclose(f);
}

int main(int argc, char **argv) {
    const char *filter = NULL;
    int shard = 0, shards = 1;
    bool log_to_report = false;
    char suite[256];
    suite_name(argc > 0 ? argv[0] : "test", suite, sizeof suite);
    /* Quick runs skip the cases marked KLY_TEST_SLOW (tools/test.sh --quick). */
    const char *quick_env = getenv("KLY_TEST_QUICK");
    bool quick = quick_env && quick_env[0] && strcmp(quick_env, "0") != 0;
    for (int i = 1; i < argc; i++) {
        /* the build's slangc, for suites that compile shaders at runtime */
        if (strncmp(argv[i], "--slangc=", 9) == 0) {
#if defined(_WIN32)
            _putenv_s("KLY_SLANGC", argv[i] + 9);
#else
            setenv("KLY_SLANGC", argv[i] + 9, 1);
#endif
        } else if (strncmp(argv[i], "--char-base=", 12) == 0) {
            /* the build's generated character base (tests/char_base.h) */
#if defined(_WIN32)
            _putenv_s("KLY_TEST_CHAR_BASE", argv[i] + 12);
#else
            setenv("KLY_TEST_CHAR_BASE", argv[i] + 12, 1);
#endif
        } else if (strncmp(argv[i], "--mh=", 5) == 0 || strncmp(argv[i], "--faceunits=", 12) == 0 ||
                   strncmp(argv[i], "--system=", 9) == 0) {
            /* test_charbase: the MakeHuman packages klyto-charbase reads */
            const char *eq = strchr(argv[i], '=');
            const char *var = argv[i][2] == 'm' ? "KLY_TEST_MH" : argv[i][2] == 'f' ? "KLY_TEST_MH_FACEUNITS" : "KLY_TEST_MH_SYSTEM";
#if defined(_WIN32)
            _putenv_s(var, eq + 1);
#else
            setenv(var, eq + 1, 1);
#endif
        } else if (strncmp(argv[i], "--players=", 10) == 0 || strncmp(argv[i], "--licenses=", 11) == 0) {
            /* game build suites: a player per target, the licence files (kly/gamebuild.h) */
            bool players = argv[i][2] == 'p';
            const char *v = argv[i] + (players ? 10 : 11);
#if defined(_WIN32)
            _putenv_s(players ? "KLY_PLAYERS_DIR" : "KLY_LICENSES_DIR", v);
#else
            setenv(players ? "KLY_PLAYERS_DIR" : "KLY_LICENSES_DIR", v, 1);
#endif
        } else if (strcmp(argv[i], "--log-to-report") == 0) {
            log_to_report = true;
        } else if (strcmp(argv[i], "--quick") == 0) {
            quick = true;
        } else if (strncmp(argv[i], "--shard=", 8) == 0) {
            /* --shard=K/N: this process runs every Nth case from the Kth,
             * slow and other cases dealt out separately so the slow ones
             * spread over the shards (build.zig runs long suites as several
             * processes at once) */
            if (sscanf(argv[i] + 8, "%d/%d", &shard, &shards) != 2 || shards < 1 || shard < 0 || shard >= shards) {
                fprintf(stderr, "bad %s (want --shard=K/N, 0 <= K < N)\n", argv[i]);
                return 2;
            }
        } else if (!filter) {
            filter = argv[i];
        }
    }
    if (shards > 1) {
        size_t n = strlen(suite);
        snprintf(suite + n, sizeof suite - n, "#%d", shard + 1);
    }
    /* --log-to-report (zig build test): with a report directory the suite's
     * output goes to <dir>/<suite>.log (tools/test-times.sh prints the logs
     * of suites that failed), so passing suites stay quiet under zig build,
     * which shows a suite's captured output as a "failed command". */
    const char *report = getenv("KLY_TEST_REPORT");
    if (log_to_report && report && report[0]) {
        char log_path[1024];
        snprintf(log_path, sizeof log_path, "%s/%s.log", report, suite);
        if (!freopen(log_path, "w", stderr)) return 2;
        setvbuf(stderr, NULL, _IONBF, 0);
    }
    int run = 0, failed = 0, skipped = 0, ncases = 0, dealt[2] = { 0, 0 };
    for (KlyTestCase *tc = g_head; tc; tc = tc->next) ncases++;
    /* plain calloc: the harness's own memory stays out of the leak counts */
    CaseTime *times = (CaseTime *)calloc((size_t)(ncases > 0 ? ncases : 1), sizeof *times);
    uint64_t suite_t0 = kly_time_ns();
    kly_log_set_level(KLY_LOG_WARN);
    kly_log_add_sink(unsettled_sink, NULL);
    /* Warm process-lifetime caches so they don't show up as leaks. */
    kly_intern_c("");
    for (KlyTestCase *tc = g_head; tc; tc = tc->next) {
        if (filter && !strstr(tc->name, filter)) continue;
        int slow = (tc->flags & KLY_TEST_FLAG_SLOW) != 0;
        if (dealt[slow]++ % shards != shard) continue;
        if (quick && (tc->flags & KLY_TEST_FLAG_SLOW)) {
            skipped++;
            continue;
        }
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
        if (times) times[run] = (CaseTime){ tc->name, ms, g_failures_in_test != 0 };
        run++;
        if (g_failures_in_test) {
            failed++;
            fprintf(stderr, "[FAIL] %s (%.2f ms)\n", tc->name, ms);
        } else if (getenv("KLY_TEST_VERBOSE")) {
            fprintf(stderr, "[ ok ] %s (%.2f ms)\n", tc->name, ms);
        }
    }
    if (g_tmpdir[0]) kly_fs_remove_tree(g_tmpdir);
    double total_ms = (double)(kly_time_ns() - suite_t0) / 1e6;
    if (times) write_report(suite, times, run, skipped, total_ms);
    free(times);
    if (skipped)
        fprintf(stderr, "%s: %d test(s), %d failed, %d slow skipped (%.1f s)\n", suite, run, failed, skipped,
                total_ms / 1e3);
    else
        fprintf(stderr, "%s: %d test(s), %d failed (%.1f s)\n", suite, run, failed, total_ms / 1e3);
    return failed ? 1 : 0;
}
