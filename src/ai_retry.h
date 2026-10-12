// Part of aid the Artificial intelligence Daemon
// ai_retry.h
// header file for AI retry handling
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#ifndef AID_AI_RETRY_H
#define AID_AI_RETRY_H

#include "daemon_context.h"

// Function Prototypes
typedef char *(*AidHttpAttempt)(const char *payload, long *http_code, void *user_data);
char *aid_retry_execute(DaemonContext *d,AidHttpAttempt fn,const char *payload,void *user_data,long *http_code);
int aid_retry_transient(long code,const char *body);
double aid_retry_delay(const char *body,double fallback);

#endif
