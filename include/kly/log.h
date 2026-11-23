/* Klytotech — logging. */
#ifndef KLY_LOG_H
#define KLY_LOG_H

#include "base.h"

KLY_EXTERN_C_BEGIN

typedef enum KlyLogLevel {
    KLY_LOG_TRACE,
    KLY_LOG_DEBUG,
    KLY_LOG_INFO,
    KLY_LOG_WARN,
    KLY_LOG_ERROR,
} KlyLogLevel;

typedef void (*KlyLogSink)(KlyLogLevel level, const char *file, int line, const char *msg,
                           void *user);

void kly_log_impl(KlyLogLevel level, const char *file, int line, const char *fmt, ...)
    KLY_PRINTF(4, 5);
void kly_log_set_level(KlyLogLevel min_level);
KlyLogLevel kly_log_get_level(void);
/* Adds a sink; the default stderr sink can be disabled with kly_log_set_stderr. */
int kly_log_add_sink(KlyLogSink sink, void *user);
void kly_log_remove_sink(int handle);
void kly_log_set_stderr(bool enabled);

#define kly_log_trace(...) kly_log_impl(KLY_LOG_TRACE, __FILE__, __LINE__, __VA_ARGS__)
#define kly_log_debug(...) kly_log_impl(KLY_LOG_DEBUG, __FILE__, __LINE__, __VA_ARGS__)
#define kly_log_info(...) kly_log_impl(KLY_LOG_INFO, __FILE__, __LINE__, __VA_ARGS__)
#define kly_log_warn(...) kly_log_impl(KLY_LOG_WARN, __FILE__, __LINE__, __VA_ARGS__)
#define kly_log_error(...) kly_log_impl(KLY_LOG_ERROR, __FILE__, __LINE__, __VA_ARGS__)

KLY_EXTERN_C_END

#endif
