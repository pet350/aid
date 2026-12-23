// Part of aid the Artificial intelligence Daemon
// gemini.h
// Header file for handling Gemini specific AI
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#ifndef AID_GEMINI_H
#define AID_GEMINI_H

#include "daemon_context.h"

char *aid_gemini_send(DaemonContext *daemon_context,const char *prompt,long *http_code);

#endif
