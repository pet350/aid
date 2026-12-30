// Part of AID the Artificial Intelligence Daemon
// ldap_auth.h
// Header file for handling LDAP authentication
// By: Peter Talbott
// Assisted by: OpenAI

#ifndef AID_LDAP_AUTH_H
#define AID_LDAP_AUTH_H

#include "daemon_context.h"

int aid_ldap_validate(DaemonContext *dc);
int aid_ldap_worker_start(DaemonContext *dc);

void aid_ldap_worker_stop(DaemonContext *dc);
void aid_ldap_service(DaemonContext *dc);

/* Returns TRUE for all authentication frames, even when no immediate reply
 * is available. Credentials must never fall through to the AI queue. */
gboolean aid_ldap_handle_input(DaemonContext *dc, AidSession *session,
                               const char *payload, char **response);

void aid_ldap_config_free(DaemonContext *dc);

#endif
