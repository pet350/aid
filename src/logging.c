// Part of aid the Artificial intelligence Daemon
// logging.c
// Functions for handling log output
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#include "logging.h"
#include <stdio.h>
#include <stdarg.h>
#include <time.h>
#include <pthread.h>
#include <strings.h>

static pthread_mutex_t logging_mutex = PTHREAD_MUTEX_INITIALIZER;

const char *aid_log_level_name(AidLogLevel level)
{
    switch (level) {
        case AID_LOG_ERROR: return "ERROR";
        case AID_LOG_WARN:  return "WARN ";
        case AID_LOG_INFO:  return "INFO ";
        case AID_LOG_DEBUG: return "DEBUG";
        case AID_LOG_TRACE: return "TRACE";
    }
    return "INFO ";
}

gboolean aid_log_parse_level(const char *name, AidLogLevel *level)
{
    static const char *names[] = {"error", "warn", "info", "debug", "trace"};
    if (!name || !level) return FALSE;
    for (int index = 0; index < 5; index++) {
        if (!strcasecmp(name, names[index])) {
            *level = (AidLogLevel)index;
            return TRUE;
        }
    }
    return FALSE;
}

void aid_log_configure(DaemonContext *dc)
{
    AidLogLevel configured_level = atomic_load(&dc->runtime.debug)
        ? AID_LOG_DEBUG : AID_LOG_INFO;
    atomic_store(&dc->logging.configured_level, configured_level);
    atomic_store(&dc->logging.active_level, configured_level);
    atomic_store(&dc->logging.runtime_override, FALSE);
}

void aid_log_set_level(DaemonContext *dc, AidLogLevel level)
{
    if (!dc || level < AID_LOG_ERROR || level > AID_LOG_TRACE) return;
    AidLogLevel previous = (AidLogLevel)atomic_exchange(&dc->logging.active_level, level);
    atomic_store(&dc->logging.runtime_override, TRUE);
    /* Audit output bypasses ordinary level filtering. */
    aid_log(dc, "[AUDIT] [LOG] level changed %s -> %s", aid_log_level_name(previous), aid_log_level_name(level));
}

void aid_log_reset_level(DaemonContext *dc)
{
    if (!dc) return;
    AidLogLevel configured = (AidLogLevel)atomic_load(&dc->logging.configured_level);
    AidLogLevel previous = (AidLogLevel)atomic_exchange(&dc->logging.active_level, configured);
    atomic_store(&dc->logging.runtime_override, FALSE);
    aid_log(dc, "[AUDIT] [LOG] level restored %s -> %s", aid_log_level_name(previous), aid_log_level_name(configured));
}

void aid_log_level(DaemonContext *d, AidLogLevel level, const char *component, const char *fmt, ...)
{
    if (!d) return;
    if ((int)level > atomic_load(&d->logging.active_level)) return;
    pthread_mutex_lock(&logging_mutex);

    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tmv;
    localtime_r(&ts.tv_sec, &tmv);

    char timestamp[32];
    strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", &tmv);

    fprintf(stderr, "[%s.%03ld] [%s] [%s] ", timestamp, ts.tv_nsec / 1000000L,
            aid_log_level_name(level), component ? component : "AID");

    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    fflush(stderr);
    pthread_mutex_unlock(&logging_mutex);
}

void aid_log(DaemonContext *d, const char *fmt, ...)
{
    if (!d) return;
    pthread_mutex_lock(&logging_mutex);
    va_list ap;
    va_start(ap, fmt);

    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tmv;
    localtime_r(&ts.tv_sec, &tmv);
    char timestamp[32];
    strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", &tmv);

    fprintf(stderr, "[%s.%03ld] [INFO ] [AID ] ", timestamp, ts.tv_nsec / 1000000L);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    fflush(stderr);
    va_end(ap);
    pthread_mutex_unlock(&logging_mutex);
}
