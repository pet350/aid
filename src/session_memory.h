// Part of AID the Artificial Intelligence Daemon
// session_memory.h
// Header file for AID session memory configuration and lifecycle
// By: Peter Talbott
// Assisted by: OpenAI

#ifndef AID_SESSION_MEMORY_H
#define AID_SESSION_MEMORY_H

#include "daemon_context.h"

// Function Prototypes
char *aid_session_memory_snapshot(DaemonContext *dc, AidSession *session, uint64_t *generation, bool include_summary);
void aid_session_memory_append(DaemonContext *dc, AidSession *session, const AidRequest *request,
                               const char *response, uint64_t generation);

void aid_session_memory_clear(AidSession *session);

/* Runs on the current session worker, while holding an AI worker slot. */
bool aid_session_memory_compact(DaemonContext *dc, AidSession *session,
                                DaemonContext *provider, const AidRequest *request);

char *aid_session_memory_client_summary(DaemonContext *dc, AidSession *session,
                                       DaemonContext *provider, const AidRequest *request);

char *aid_session_memory_summary(AidSession *session);
char *aid_session_memory_status(DaemonContext *dc, AidSession *session);

int aid_session_memory_setting(DaemonContext *dc, const char *setting, const char *value);

#endif
