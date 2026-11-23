#include "kly/log.h"
#include "kly/thread.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#define MAX_SINKS 8

static struct {
    KlyMutex lock;
    KlyLogLevel level;
    bool no_stderr;
    struct { KlyLogSink fn; void *user; } sinks[MAX_SINKS];
} g_log = { KLY_MUTEX_INIT, KLY_LOG_INFO, false, { { 0 } } };

static const char *level_name(KlyLogLevel l) {
    static const char *names[] = { "trace", "debug", "info", "warn", "error" };
    return (unsigned)l < KLY_ARRAY_COUNT(names) ? names[l] : "?";
}

void kly_log_set_level(KlyLogLevel l) { g_log.level = l; }
KlyLogLevel kly_log_get_level(void) { return g_log.level; }
void kly_log_set_stderr(bool enabled) { g_log.no_stderr = !enabled; }

int kly_log_add_sink(KlyLogSink sink, void *user) {
    kly_mutex_lock(&g_log.lock);
    for (int i = 0; i < MAX_SINKS; ++i) {
        if (!g_log.sinks[i].fn) {
            g_log.sinks[i].fn = sink;
            g_log.sinks[i].user = user;
            kly_mutex_unlock(&g_log.lock);
            return i;
        }
    }
    kly_mutex_unlock(&g_log.lock);
    return -1;
}

void kly_log_remove_sink(int h) {
    if (h < 0 || h >= MAX_SINKS) return;
    kly_mutex_lock(&g_log.lock);
    g_log.sinks[h].fn = NULL;
    kly_mutex_unlock(&g_log.lock);
}

static const char *basename_of(const char *path) {
    const char *b = path;
    for (const char *p = path; *p; ++p)
        if (*p == '/' || *p == '\\') b = p + 1;
    return b;
}

void kly_log_impl(KlyLogLevel level, const char *file, int line, const char *fmt, ...) {
    if (level < g_log.level) return;
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    kly_mutex_lock(&g_log.lock);
    if (!g_log.no_stderr)
        fprintf(stderr, "[%s] %s:%d: %s\n", level_name(level), basename_of(file), line, buf);
    for (int i = 0; i < MAX_SINKS; ++i)
        if (g_log.sinks[i].fn) g_log.sinks[i].fn(level, file, line, buf, g_log.sinks[i].user);
    kly_mutex_unlock(&g_log.lock);
}

void kly_panic_impl(const char *file, int line, const char *fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    fprintf(stderr, "[panic] %s:%d: %s\n", basename_of(file), line, buf);
    fflush(stderr);
    abort();
}
