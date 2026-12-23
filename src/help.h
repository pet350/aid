// Part of AID the Artificial Intelligence Daemon
// help.h - interactive command reference

#ifndef AID_HELP_H
#define AID_HELP_H

#include "daemon_context.h"

/* Returns a heap-allocated help response. Caller must free it. */
char *aid_help_response(DaemonContext *dc, gboolean privileged);

#endif
