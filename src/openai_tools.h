// Part of AID the Artificial Intelligence Daemon
// openai_tools.h
// Header file for the OpenAI-compatible Chat Completions tool protocol
// By: Peter Talbott
// Assisted by: OpenAI

#ifndef AID_OPENAI_TOOLS_H
#define AID_OPENAI_TOOLS_H

#include "ai_tools.h"

char *aid_openai_tools_send(DaemonContext *provider_context, AidToolContext *tools,
                            const char *prompt);

#endif
