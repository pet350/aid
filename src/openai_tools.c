// Part of AID. OpenAI-compatible Chat Completions tool protocol adapter.
// By Peter Talbott, assisted by OpenAI.

#include "openai_tools.h"
#include "openai.h"
#include "logging.h"
#include <stdlib.h>
#include <string.h>

#define AID_OPENAI_CALL_ID_MAX 256u

typedef struct {
    const char *id;
    const char *name;
    const char *arguments;
} AidOpenAICall;

static struct json_object *field(struct json_object *object, const char *name)
{
    struct json_object *value = NULL;
    if (json_object_is_type(object, json_type_object))
        json_object_object_get_ex(object, name, &value);
    return value;
}

static const char *string_value(struct json_object *value)
{
    if (!json_object_is_type(value, json_type_string))
        return NULL;
    const char *text = json_object_get_string(value);
    return text && strlen(text) == (size_t)json_object_get_string_len(value) ? text : NULL;
}

static const char *string_field(struct json_object *object, const char *name)
{
    return string_value(field(object, name));
}

static gboolean set_string(struct json_object *object, const char *key, const char *text)
{
    if (!text)
        return FALSE;
    struct json_object *value = json_object_new_string(text);
    if (!value)
        return FALSE;
    json_object_object_add(object, key, value);
    return TRUE;
}

static gboolean add_tools(struct json_object *request, AidToolContext *tools)
{
    struct json_object *declarations = json_object_new_array();
    if (!declarations)
        return FALSE;
    json_object_object_add(request, "tools", declarations);
    for (size_t index = 0; index < tools->count; ++index) {
        const AidToolEntry *entry = &tools->entries[index];
        struct json_object *declaration = json_object_new_object();
        struct json_object *function = json_object_new_object();
        if (!declaration || !function) {
            json_object_put(declaration);
            json_object_put(function);
            return FALSE;
        }
        json_object_object_add(declaration, "function", function);
        json_object_array_add(declarations, declaration);
        if (!set_string(declaration, "type", "function") ||
            !set_string(function, "name", entry->operation->command + 1) ||
            !set_string(function, "description", entry->operation->description))
            return FALSE;
        json_object_object_add(function, "parameters", json_object_get(entry->schema));
        /* Chat Completions defaults to non-strict. The daemon validates the
         * registry's schema independently, including optional properties. */
    }
    return set_string(request, "tool_choice", "auto");
}

/* Validate an entire batch before invoking any plugin. IDs are unique even
 * across rounds, so a repeated call ID can never execute a second time. */
static gboolean read_calls(struct json_object *calls, AidOpenAICall *batch,
                            char ids[][AID_OPENAI_CALL_ID_MAX + 1], size_t previous_count)
{
    size_t count = json_object_array_length(calls);
    for (size_t index = 0; index < count; ++index) {
        struct json_object *call = json_object_array_get_idx(calls, index);
        struct json_object *function = field(call, "function");
        const char *type = string_field(call, "type");
        const char *id = string_field(call, "id");
        const char *name = string_field(function, "name");
        const char *arguments = string_field(function, "arguments");
        if (!type || strcmp(type, "function") || !id || !*id ||
            strlen(id) > AID_OPENAI_CALL_ID_MAX || !name || !*name ||
            strlen(name) > 48 || !arguments)
            return FALSE;
        for (size_t earlier = 0; earlier < previous_count + index; ++earlier)
            if (!strcmp(ids[earlier], id))
                return FALSE;
        strcpy(ids[previous_count + index], id);
        batch[index] = (AidOpenAICall){ id, name, arguments };
    }
    return TRUE;
}

/* Replay only standard assistant message fields. Do not send response-only
 * fields, internal reasoning, or arbitrary model-provided roles. */
static struct json_object *assistant_message(struct json_object *message)
{
    struct json_object *answer = json_object_new_object();
    if (!answer)
        return NULL;
    if (!set_string(answer, "role", "assistant")) {
        json_object_put(answer);
        return NULL;
    }
    json_object_object_add(answer, "content", json_object_get(field(message, "content")));
    json_object_object_add(answer, "tool_calls", json_object_get(field(message, "tool_calls")));
    return answer;
}

static struct json_object *tool_result(AidToolContext *tools, const AidOpenAICall *call)
{
    struct json_object *arguments = aid_tools_parse_json(call->arguments, AID_PLUGIN_MAX_INPUT);
    gboolean success = FALSE;
    char *output = aid_tools_call(tools, call->name, arguments, &success);
    json_object_put(arguments);

    struct json_object *message = json_object_new_object();
    struct json_object *result = json_object_new_object();
    if (!message || !result ||
        !set_string(result, success ? "output" : "error",
                    output ? output : "Tool response allocation failed.") ||
        !set_string(message, "role", "tool") ||
        !set_string(message, "tool_call_id", call->id) ||
        !set_string(message, "content", json_object_to_json_string_ext(result, JSON_C_TO_STRING_PLAIN))) {
        json_object_put(message);
        message = NULL;
    }
    json_object_put(result);
    free(output);
    return message;
}

char *aid_openai_tools_send(DaemonContext *provider_context, AidToolContext *tools,
                            const char *prompt)
{
    struct json_object *request = aid_openai_prompt_json(provider_context, prompt);
    char *answer = NULL;
    if (!request || !add_tools(request, tools)) {
        daemon_context_error(provider_context, "Cannot construct OpenAI-compatible tool request");
        json_object_put(request);
        return NULL;
    }
    struct json_object *messages = field(request, "messages");
    DaemonContext *dc = tools->session->owner_context;
    char call_ids[AID_MAX_TOOL_CALLS][AID_OPENAI_CALL_ID_MAX + 1] = {{0}};

    for (size_t round = 0; round <= AID_MAX_TOOL_CALLS; ++round) {
        if (!atomic_load(&dc->runtime.running)) {
            daemon_context_error(provider_context, "AID is shutting down");
            break;
        }
        long http_code = 0;
        char *raw = aid_openai_request_json(provider_context, request, &http_code);
        if (!raw || http_code < 200 || http_code >= 300) {
            free(raw);
            daemon_context_error(provider_context, "OpenAI-compatible tool request failed (HTTP %ld)", http_code);
            break;
        }
        struct json_object *document = aid_tools_parse_json(raw, AID_MAX_PROVIDER_BODY);
        free(raw);
        struct json_object *choices = field(document, "choices");
        struct json_object *choice = json_object_is_type(choices, json_type_array) &&
            json_object_array_length(choices) ? json_object_array_get_idx(choices, 0) : NULL;
        struct json_object *message = field(choice, "message");
        struct json_object *calls = field(message, "tool_calls");
        struct json_object *content = field(message, "content");
        const char *role = string_field(message, "role");
        const char *finish_reason = string_field(choice, "finish_reason");
        if (!json_object_is_type(message, json_type_object) ||
            (calls && !json_object_is_type(calls, json_type_array))) {
            daemon_context_error(provider_context, "OpenAI-compatible provider returned malformed call or message");
            json_object_put(document);
            break;
        }
        size_t call_count = calls ? json_object_array_length(calls) : 0;
        AID_DEBUG(dc, "TOOL", "session=%llu OpenAI-compatible round=%zu HTTP=%ld calls=%zu remaining=%zu",
                  (unsigned long long)tools->session->session_id, round + 1, http_code,
                  call_count, AID_MAX_TOOL_CALLS - tools->calls);
        if (!call_count) {
            const char *text = string_value(content);
            if (text && *text && (!finish_reason || strcmp(finish_reason, "tool_calls")))
                answer = strdup(text);
            if (!answer)
                daemon_context_error(provider_context, "OpenAI-compatible provider returned no assistant text");
            json_object_put(document);
            break;
        }

        AidOpenAICall batch[AID_MAX_TOOL_CALLS];
        if (call_count > AID_MAX_TOOL_CALLS - tools->calls ||
            round == AID_MAX_TOOL_CALLS) {
            daemon_context_error(provider_context, "OpenAI-compatible tool call limit exceeded");
            json_object_put(document);
            break;
        }
        if (!role || strcmp(role, "assistant") ||
            (content && !string_value(content)) ||
            (finish_reason && (!strcmp(finish_reason, "length") ||
                               !strcmp(finish_reason, "content_filter"))) ||
            !read_calls(calls, batch, call_ids, tools->calls)) {
            daemon_context_error(provider_context, "OpenAI-compatible provider returned malformed call");
            json_object_put(document);
            break;
        }
        struct json_object *assistant = assistant_message(message);
        if (!assistant) {
            json_object_put(document);
            daemon_context_error(provider_context, "Cannot allocate OpenAI-compatible assistant message");
            break;
        }
        json_object_array_add(messages, assistant);
        gboolean complete = TRUE;
        for (size_t index = 0; index < call_count; ++index) {
            struct json_object *result = tool_result(tools, &batch[index]);
            if (!result) {
                complete = FALSE;
                break;
            }
            json_object_array_add(messages, result);
        }
        json_object_put(document);
        if (!complete) {
            daemon_context_error(provider_context, "Cannot allocate OpenAI-compatible tool response");
            break;
        }
        if (tools->calls == AID_MAX_TOOL_CALLS && !set_string(request, "tool_choice", "none")) {
            daemon_context_error(provider_context, "Cannot finalize OpenAI-compatible tool request");
            break;
        }
    }
    json_object_put(request);
    return answer;
}
