// Part of aid the Artificial intelligence Daemon
// ai_retry.h
// header file for AI retry handling
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#ifndef AID_AI_RETRY_H
#define AID_AI_RETRY_H

#include "daemon_context.h"

#define AID_RETRY_MAX_RETRIES 100
#define AID_RETRY_MAX_BASE_DELAY 3600
#define AID_RETRY_MAX_SLEEP 60

/* Parse a complete decimal integer in [0, maximum]; leave destination
 * unchanged on failure. Shared by config, CLI, environment and EXEC. */
int aid_retry_parse_value(const char *text, int maximum, gint *destination);

// Function Prototypes
typedef char *(*AidHttpAttempt)(const char *payload, long *http_code, void *user_data);
char *aid_retry_execute(DaemonContext *daemon_context, AidHttpAttempt http_attempt,
                        const char *payload, void *user_data, long *status_code);
int aid_retry_transient(long http_status_code, const char *response_body);
double aid_retry_delay(const char *response_body, double fallback_delay);

#endif
