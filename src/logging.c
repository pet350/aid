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

static pthread_mutex_t logging_mutex = PTHREAD_MUTEX_INITIALIZER;

static const char *level_name(AidLogLevel level)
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

void aid_log_level(DaemonContext *d, AidLogLevel level, const char *component, const char *fmt, ...)
{
    if (!d) return;
    pthread_mutex_lock(&logging_mutex);
    if (level == AID_LOG_DEBUG && !d->runtime.debug && !d->runtime.verbose) { pthread_mutex_unlock(&logging_mutex); return; }
    if (level == AID_LOG_TRACE && !d->runtime.debug) { pthread_mutex_unlock(&logging_mutex); return; }

    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tmv;
    localtime_r(&ts.tv_sec, &tmv);

    char timestamp[32];
    strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", &tmv);

    fprintf(stderr, "[%s.%03ld] [%s] [%s] ", timestamp, ts.tv_nsec / 1000000L,
            level_name(level), component ? component : "AID");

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
