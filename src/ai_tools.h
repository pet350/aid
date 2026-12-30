// Part of AID the Artificial Intelligence Daemon
// ai_tools.h
// Header file for provider-independent automatic tool catalog and dispatch
// By: Peter Talbott
// Assisted by: OpenAI

#ifndef AID_AI_TOOLS_H
#define AID_AI_TOOLS_H

#include "daemon_context.h"
#include <json-c/json.h>

#define AID_MAX_AI_TOOLS 32u
#define AID_MAX_TOOL_CALLS 4u
#define AID_MAX_PROVIDER_BODY (1024u * 1024u)

typedef struct {
    const AIDPluginOperation *operation;
    struct json_object *schema;
} AidToolEntry;

/* Request-local catalog. The session owns its daemon; registry entries are
 * immutable until workers have joined. No live locks are copied. */
typedef struct {
    AidSession *session;
    AidToolEntry entries[AID_MAX_AI_TOOLS];
    size_t count;
    size_t calls;
    gboolean privileged_at_enqueue;
    guint64 auth_generation;
    gboolean restricted_turn;
} AidToolContext;

void aid_tools_init(AidToolContext *tools, AidSession *session,
                    gboolean privileged_at_enqueue, guint64 auth_generation);
void aid_tools_free(AidToolContext *tools);
char *aid_tools_call(AidToolContext *tools, const char *name,
                    struct json_object *arguments, gboolean *success);
struct json_object *aid_tools_parse_json(const char *text, size_t limit);

#endif
