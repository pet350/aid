// Part of AID the Artificial Intelligence Daemon
// plugin_manager.h
// Header file for handling AID plugins
// By: Peter Talbott
// Assisted by: OpenAI

#ifndef AID_PLUGIN_MANAGER_H
#define AID_PLUGIN_MANAGER_H

#include "daemon_context.h"

// Function Prototypes
int aid_plugins_start(DaemonContext *dc);
void aid_plugins_shutdown(DaemonContext *dc);
gboolean aid_plugins_is_command(DaemonContext *dc, const char *payload);

char *aid_plugins_manage(DaemonContext *dc, AidSession *session, const char *command);
char *aid_plugins_help(DaemonContext *dc, gboolean privileged);

char *aid_plugins_execute(DaemonContext *dc, AidSession *session,
                          const char *payload, gboolean privileged_at_enqueue,
                          guint64 auth_generation, gboolean *success);

/* Internal dispatch: operation must be a registered, currently enabled AI
 * operation. The caller must validate the JSON against the advertised schema. */
gboolean aid_plugins_ai_read_allowed(DaemonContext *dc, AidSession *session,
                                     const AIDPluginOperation *operation,
                                     gboolean privileged_at_enqueue,
                                     guint64 auth_generation);

char *aid_plugins_execute_ai(DaemonContext *dc, AidSession *session,
                             const AIDPluginOperation *operation,
                             const char *json_input, gboolean privileged_at_enqueue,
                             guint64 auth_generation, gboolean *success);

#endif
