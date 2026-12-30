// Part of AID the Artificial Intelligence Daemon
// help.h
// Header file for the interactive command reference
// By: Peter Talbott
// Assisted by: OpenAI

#ifndef AID_HELP_H
#define AID_HELP_H

#include "daemon_context.h"

/* Returns a heap-allocated help response. Caller must free it. */
char *aid_help_response(DaemonContext *dc, gboolean privileged);

#endif
