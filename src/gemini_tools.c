// Part of AID. Gemini generateContent tool protocol adapter.
#include "gemini_tools.h"
#include "gemini.h"
#include "logging.h"
#include <stdlib.h>
#include <string.h>

static struct json_object *field(struct json_object *object, const char *name)
{
    struct json_object *value = NULL;
    if (json_object_is_type(object, json_type_object))
        json_object_object_get_ex(object, name, &value);
    return value;
}

static const char *string_field(struct json_object *object, const char *name)
{
    struct json_object *value = field(object, name);
    if (!json_object_is_type(value, json_type_string))
        return NULL;
    const char *text = json_object_get_string(value);
    return text && strlen(text) == (size_t)json_object_get_string_len(value) ? text : NULL;
}

char *aid_gemini_content_text(struct json_object *content)
{
    struct json_object *parts = field(content, "parts");
    if (!json_object_is_type(parts, json_type_array))
        return NULL;
    size_t total_length = 0;
    char *text = NULL;
    /* Calculate the exact visible text size before allocating. The provider
     * body cap also bounds the assembled text for ordinary chat. */
    for (int pass = 0; pass < 2; ++pass) {
        size_t used = 0;
        for (size_t index = 0; index < json_object_array_length(parts); ++index) {
            struct json_object *part = json_object_array_get_idx(parts, index);
            struct json_object *thought = field(part, "thought");
            if (json_object_is_type(thought, json_type_boolean) && json_object_get_boolean(thought))
                continue;
            const char *segment = string_field(part, "text");
            if (!segment)
                continue;
            size_t length = strlen(segment);
            if (length > AID_MAX_PROVIDER_BODY - used) {
                free(text);
                return NULL;
            }
            if (text)
                memcpy(text + used, segment, length);
            used += length;
        }
        if (!pass) {
            total_length = used;
            if (!total_length)
                return NULL;
            text = malloc(total_length + 1);
            if (!text)
                return NULL;
        }
    }
    text[total_length] = '\0';
    return text;
}

static gboolean add_tools(struct json_object *request, AidToolContext *tools)
{
    struct json_object *tool_array = json_object_new_array();
    struct json_object *tool = json_object_new_object();
    struct json_object *declarations = json_object_new_array();
    if (!tool_array || !tool || !declarations) {
        json_object_put(tool_array);
        json_object_put(tool);
        json_object_put(declarations);
        return FALSE;
    }
    json_object_object_add(tool, "functionDeclarations", declarations);
    json_object_array_add(tool_array, tool);
    json_object_object_add(request, "tools", tool_array);
    for (size_t index = 0; index < tools->count; ++index) {
        const AidToolEntry *entry = &tools->entries[index];
        struct json_object *declaration = json_object_new_object();
        if (!declaration)
            return FALSE;
        json_object_object_add(declaration, "name",
                               json_object_new_string(entry->operation->command + 1));
        json_object_object_add(declaration, "description",
                               json_object_new_string(entry->operation->description));
        json_object_object_add(declaration, "parametersJsonSchema", json_object_get(entry->schema));
        json_object_array_add(declarations, declaration);
    }
    return TRUE;
}

/* Return function responses in the same order, including optional call IDs.
 * Unknown tools and invalid parameters return structured errors, not callbacks. */
static struct json_object *make_response_part(AidToolContext *tools, struct json_object *call)
{
    const char *name = string_field(call, "name");
    const char *id = string_field(call, "id");
    struct json_object *arguments = field(call, "args");
    struct json_object *empty = NULL;
    if (!arguments && !json_object_object_get_ex(call, "args", &arguments)) {
        empty = json_object_new_object();
        arguments = empty;
    }

    gboolean success = FALSE;
    char *output = aid_tools_call(tools, name, arguments, &success);
    json_object_put(empty);
    struct json_object *part = json_object_new_object();
    struct json_object *response = json_object_new_object();
    struct json_object *result = json_object_new_object();
    if (!part || !response || !result) {
        json_object_put(part);
        json_object_put(response);
        json_object_put(result);
        free(output);
        return NULL;
    }
    json_object_object_add(result, success ? "output" : "error",
                           json_object_new_string(output ? output : "Tool response allocation failed."));
    free(output);
    json_object_object_add(response, "name", json_object_new_string(name));
    if (id)
        json_object_object_add(response, "id", json_object_new_string(id));
    json_object_object_add(response, "response", result);
    json_object_object_add(part, "functionResponse", response);
    return part;
}

static gboolean stop_tool_calls(struct json_object *request)
{
    struct json_object *config = json_object_new_object();
    struct json_object *calling = json_object_new_object();
    struct json_object *mode = json_object_new_string("NONE");
    if (!config || !calling || !mode) {
        json_object_put(config);
        json_object_put(calling);
        json_object_put(mode);
        return FALSE;
    }
    json_object_object_add(calling, "mode", mode);
    json_object_object_add(config, "functionCallingConfig", calling);
    json_object_object_add(request, "toolConfig", config);
    return TRUE;
}

char *aid_gemini_tools_send(DaemonContext *provider_context, AidToolContext *tools,
                            const char *prompt)
{
    struct json_object *request = aid_gemini_prompt_json(prompt);
    char *answer = NULL;
    if (!request || !add_tools(request, tools)) {
        daemon_context_error(provider_context, "Cannot construct Gemini tool request");
        json_object_put(request);
        return NULL;
    }
    struct json_object *contents = field(request, "contents");
    /* At most four call rounds plus a final model response. Each call consumes
     * budget, including rejected/invalid ones. HTTP retries remain independent. */
    for (size_t round = 0; round <= AID_MAX_TOOL_CALLS; ++round) {
        if (!atomic_load(&tools->session->owner_context->runtime.running)) {
            daemon_context_error(provider_context, "AID is shutting down");
            break;
        }
        long http_code = 0;
        char *raw = aid_gemini_request_json(provider_context, request, &http_code);
        if (!raw || http_code < 200 || http_code >= 300) {
            free(raw);
            daemon_context_error(provider_context, "Gemini tool request failed (HTTP %ld)", http_code);
            break;
        }
        struct json_object *document = aid_tools_parse_json(raw, AID_MAX_PROVIDER_BODY);
        free(raw);
        struct json_object *candidates = field(document, "candidates");
        struct json_object *candidate = json_object_is_type(candidates, json_type_array) ?
                                        json_object_array_get_idx(candidates, 0) : NULL;
        struct json_object *content = field(candidate, "content");
        struct json_object *parts = field(content, "parts");
        if (!json_object_is_type(parts, json_type_array)) {
            daemon_context_error(provider_context, "Gemini returned no usable content");
            json_object_put(document);
            break;
        }
        size_t call_count = 0;
        gboolean invalid_call = FALSE;
        for (size_t index = 0; index < json_object_array_length(parts); ++index) {
            struct json_object *part = json_object_array_get_idx(parts, index);
            struct json_object *call = NULL;
            if (!json_object_is_type(part, json_type_object) ||
                !json_object_object_get_ex(part, "functionCall", &call))
                continue;
            const char *name = string_field(call, "name");
            struct json_object *id_object = NULL;
            gboolean has_id = json_object_object_get_ex(call, "id", &id_object);
            const char *id = string_field(call, "id");
            if (!name || !*name || strlen(name) > 48 ||
                (has_id && (!id || !*id || strlen(id) > 256)))
                invalid_call = TRUE;
            ++call_count;
        }
        AID_DEBUG(tools->session->owner_context, "TOOL",
                  "session=%llu Gemini round=%zu HTTP=%ld calls=%zu remaining=%zu",
                  (unsigned long long)tools->session->session_id, round + 1, http_code,
                  call_count, AID_MAX_TOOL_CALLS - tools->calls);
        if (!call_count) {
            answer = aid_gemini_content_text(content);
            if (!answer)
                daemon_context_error(provider_context, "Gemini returned no assistant text or exceeded the reply limit");
            json_object_put(document);
            break;
        }
        if (invalid_call || call_count > AID_MAX_TOOL_CALLS - tools->calls ||
            round == AID_MAX_TOOL_CALLS) {
            daemon_context_error(provider_context, "Gemini tool call limit exceeded or malformed call");
            json_object_put(document);
            break;
        }

        /* Preserve the entire model turn, including thought signatures and all
         * parallel calls. Responses are one following user turn, not interleaved. */
        const char *role = string_field(content, "role");
        if (!role || strcmp(role, "model")) {
            daemon_context_error(provider_context, "Gemini tool message lacks model role");
            json_object_put(document);
            break;
        }
        struct json_object *tool_content = json_object_new_object();
        struct json_object *tool_parts = json_object_new_array();
        if (!tool_content || !tool_parts) {
            json_object_put(tool_content);
            json_object_put(tool_parts);
            json_object_put(document);
            daemon_context_error(provider_context, "Cannot allocate Gemini tool response");
            break;
        }
        json_object_object_add(tool_content, "role", json_object_new_string("user"));
        json_object_object_add(tool_content, "parts", tool_parts);
        gboolean complete = TRUE;
        for (size_t index = 0; index < json_object_array_length(parts); ++index) {
            struct json_object *call = field(json_object_array_get_idx(parts, index), "functionCall");
            if (!call)
                continue;
            struct json_object *response_part = make_response_part(tools, call);
            if (!response_part) {
                complete = FALSE;
                break;
            }
            json_object_array_add(tool_parts, response_part);
        }
        if (!complete) {
            json_object_put(tool_content);
            json_object_put(document);
            daemon_context_error(provider_context, "Cannot allocate Gemini tool response");
            break;
        }
        json_object_array_add(contents, json_object_get(content));
        json_object_array_add(contents, tool_content);
        json_object_put(document);
        if (tools->calls == AID_MAX_TOOL_CALLS && !stop_tool_calls(request)) {
            daemon_context_error(provider_context, "Cannot finalize Gemini tool request");
            break;
        }
    }
    json_object_put(request);
    return answer;
}
