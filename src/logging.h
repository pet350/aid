// Part of aid the Artificial intelligence Daemon
// logging.h
// Header file for handling log output
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#ifndef AID_LOGGING_H
#define AID_LOGGING_H

#include "daemon_context.h"

typedef enum {
    AID_LOG_ERROR = 0,
    AID_LOG_WARN,
    AID_LOG_INFO,
    AID_LOG_DEBUG,
    AID_LOG_TRACE
} AidLogLevel;

const char *aid_log_level_name(AidLogLevel level);
gboolean aid_log_parse_level(const char *name, AidLogLevel *level);
void aid_log_configure(DaemonContext *dc);
void aid_log_set_level(DaemonContext *dc, AidLogLevel level);
void aid_log_reset_level(DaemonContext *dc);
void aid_log_level(DaemonContext *d, AidLogLevel level, const char *component, const char *fmt, ...);
void aid_log(DaemonContext *d, const char *fmt, ...);

#define AID_ERROR(d,c,...) aid_log_level((d),AID_LOG_ERROR,(c),__VA_ARGS__)
#define AID_WARN(d,c,...)  aid_log_level((d),AID_LOG_WARN,(c),__VA_ARGS__)
#define AID_INFO(d,c,...)  aid_log_level((d),AID_LOG_INFO,(c),__VA_ARGS__)
#define AID_DEBUG(d,c,...) aid_log_level((d),AID_LOG_DEBUG,(c),__VA_ARGS__)
#define AID_TRACE(d,c,...) aid_log_level((d),AID_LOG_TRACE,(c),__VA_ARGS__)

#endif
