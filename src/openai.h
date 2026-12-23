// Part of aid the Artificial intelligence Daemon
// openai.h
// header file for handling OpenAI
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#ifndef AID_OPENAI_H
#define AID_OPENAI_H

#include "daemon_context.h"
#include <json-c/json.h>

char *aid_openai_send(DaemonContext *daemon_context,const char *prompt,long *http_code);

struct json_object *aid_openai_prompt_json(DaemonContext *dc, const char *prompt);
char *aid_openai_request_json(DaemonContext *dc, struct json_object *request, long *http_code);

#endif
