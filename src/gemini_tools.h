// Part of AID the Artificial Intelligence Daemon
// gemini_tools.h
// Header file for Gemini tool protocol handling
// By: Peter Talbott
// Assisted by: OpenAI

#ifndef AID_GEMINI_TOOLS_H
#define AID_GEMINI_TOOLS_H

#include "ai_tools.h"

/* Only Gemini protocol details live here; callback authorization and argument
 * validation are provider-independent. */
char *aid_gemini_tools_send(DaemonContext *provider_context, AidToolContext *tools,
                            const char *prompt);
char *aid_gemini_content_text(struct json_object *content);

#endif
