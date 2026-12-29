// Part of aid the Artificial intelligence Daemon
// ai_provider.h
// header file for AI Provider selection
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#ifndef AID_AI_PROVIDER_H
#define AID_AI_PROVIDER_H

#include "daemon_context.h"

// Function prototypes
char *aid_provider_extract_text(DaemonContext*d,const char*raw);
char *provider_request_once(DaemonContext *daemon_context, const char *prompt);
char *aid_provider_send(DaemonContext *daemon_context, AidSession *session, const char *prompt, const char *history,
                        gboolean privileged_at_enqueue, guint64 auth_generation,
                        gboolean *restricted_turn);

#endif
