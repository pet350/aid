// Part of aid the Artificial intelligence Daemon
// commands.h
// Header file for handling command line options
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#ifndef AID_COMMANDS_H
#define AID_COMMANDS_H

#include "daemon_context.h"

int aid_commands_find_config(int argc, char **argv, gchar **path_out);
int aid_commands_handle_immediate(int argc, char **argv);
int aid_commands_parse(DaemonContext *dc, int argc, char **argv);
void aid_commands_usage(const char *program);
void aid_commands_version(void);
char *aid_commands_handle_session(DaemonContext *daemon_context, AidSession *session, const char *payload);

#endif
