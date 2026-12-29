// Part of AID — session memory configuration and lifecycle.
#ifndef AID_SESSION_MEMORY_H
#define AID_SESSION_MEMORY_H
#include "daemon_context.h"

char *aid_session_memory_snapshot(DaemonContext *dc, AidSession *session, uint64_t *generation);
void aid_session_memory_append(DaemonContext *dc, AidSession *session, const AidRequest *request,
                               const char *response, uint64_t generation);
void aid_session_memory_clear(AidSession *session);
char *aid_session_memory_status(DaemonContext *dc, AidSession *session);
int aid_session_memory_setting(DaemonContext *dc, const char *setting, const char *value);
#endif
