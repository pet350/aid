// Part of AID the Artificial Intelligence Daemon
// main.h
// Header file for the main application
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#ifndef AID_MAIN_H
#define AID_MAIN_H

#include "daemon_context.h"

extern const char *const AID_VERSION;

void on_signal(int signal_number);
int fail(DaemonContext *daemon_context, const char *fallback_message);

#endif
