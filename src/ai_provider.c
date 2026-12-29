// Part of aid the Artificial intelligence Daemon
// ai_provider.c
// functions handling the AI Provider selection
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#include <json-c/json.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <strings.h>

#include "ai_provider.h"
#include "openai.h"
#include "openai_tools.h"
#include "gemini.h"
#include "gemini_tools.h"
#include "auto_chunk.h"
#include "logging.h"

static char *extract_openai(struct json_object *response_json) {
    struct json_object *choices_array=NULL;
    struct json_object *current_object=NULL;
    struct json_object *message_object=NULL;

    if (!json_object_object_get_ex(response_json, "choices", &choices_array) || !json_object_is_type(choices_array, json_type_array) || json_object_array_length(choices_array)<1) {
        return NULL;
    }

    current_object=json_object_array_get_idx(choices_array,0);
    if (!json_object_object_get_ex(current_object, "message" ,&message_object) || !json_object_object_get_ex(message_object,"content",&current_object)) {
        return NULL;
    }

    if (!json_object_is_type(current_object, json_type_string))
        return NULL;
    const char *text = json_object_get_string(current_object);
    return text && *text && strlen(text) == (size_t)json_object_get_string_len(current_object)
        ? strdup(text) : NULL;
}

static char *extract_gemini(struct json_object *response_json) {
    struct json_object *candidates = NULL;
    struct json_object *content = NULL;
    if (!json_object_object_get_ex(response_json, "candidates", &candidates) ||
        !json_object_is_type(candidates, json_type_array) ||
        !json_object_array_length(candidates))
        return NULL;
    struct json_object *candidate = json_object_array_get_idx(candidates, 0);
    if (!json_object_object_get_ex(candidate, "content", &content))
        return NULL;
    return aid_gemini_content_text(content);
}

char *aid_provider_extract_text(DaemonContext *daemon_context, const char *raw_response) {
    if (!raw_response) {
        return NULL;
    }

    struct json_object *response_json=json_tokener_parse(raw_response);
    if (!response_json) {
        return NULL;
    }

    char *assistant_text = !strcasecmp(daemon_context->provider.provider, "gemini")
                         ? extract_gemini(response_json)
                         : extract_openai(response_json);
    json_object_put(response_json);
    return assistant_text;
}

char *provider_request_once(DaemonContext *daemon_context, const char *prompt) {
    long http_code = 0;
    char *raw_response = !strcasecmp(daemon_context->provider.provider, "gemini")
                       ? aid_gemini_send(daemon_context, prompt, &http_code)
                       : aid_openai_send(daemon_context, prompt, &http_code);

    if (!raw_response) {
        daemon_context_error(daemon_context, "provider request failed (HTTP %ld)", http_code);
        return NULL;
    }

    char *assistant_text = aid_provider_extract_text(daemon_context, raw_response);
    if (!assistant_text) {
        daemon_context_error(daemon_context, "provider returned no assistant text (HTTP %ld): %.300s", http_code, raw_response);
        free(raw_response);
        return NULL;
    }

    free(raw_response);
    if (http_code < 200 || http_code >= 300) {
        daemon_context_error(daemon_context, "provider HTTP %ld", http_code);
        free(assistant_text);
        return NULL;
    }

    return assistant_text;
}

static char *provider_request_for_session(DaemonContext *dc, AidSession *session,
                                          const char *prompt, gboolean privileged_at_enqueue,
                                          guint64 auth_generation, gboolean *restricted_turn)
{
    if (session) {
        AidToolContext tools;
        aid_tools_init(&tools, session, privileged_at_enqueue, auth_generation);
        *restricted_turn = tools.restricted_turn;
        if (tools.count) {
            char *response = !strcasecmp(dc->provider.provider, "gemini")
                ? aid_gemini_tools_send(dc, &tools, prompt)
                : aid_openai_tools_send(dc, &tools, prompt);
            aid_tools_free(&tools);
            return response;
        }
        aid_tools_free(&tools);
    }
    return provider_request_once(dc, prompt);
}

char *aid_provider_send(DaemonContext *daemon_context, AidSession *session,
                        const char *prompt, const char *history, gboolean privileged_at_enqueue,
                        guint64 auth_generation, gboolean *restricted_turn) {
    *restricted_turn = FALSE;
    if (!prompt) {
        return NULL;
    }

    AidChunks *chunks = aid_auto_chunk(daemon_context, prompt);
    if (!chunks || chunks->len == 0) {
        aid_auto_chunks_free(chunks);
        return NULL;
    }

    if (chunks->len == 1) {
        char *contextual_prompt = NULL;
        int formatted = history && *history
            ? asprintf(&contextual_prompt, "Conversation history:\n%s\nUser request:\n%s", history, chunks->items[0])
            : asprintf(&contextual_prompt, "User request:\n%s", chunks->items[0]);
        char *response_text = formatted < 0 ? NULL : provider_request_for_session(
            daemon_context, session, contextual_prompt, privileged_at_enqueue, auth_generation, restricted_turn);
        if (formatted >= 0) free(contextual_prompt);
        aid_auto_chunks_free(chunks);
        return response_text;
    }
    aid_log(daemon_context,"AutoChunk split request into %zu chunks",chunks->len);
    size_t combined_capacity = 4096;
    size_t combined_length = 0;
    char *combined_analysis = malloc(combined_capacity);
    if (!combined_analysis) {
        aid_auto_chunks_free(chunks);
        return NULL;
    }

    combined_analysis[0] = 0;
    const char *prefix = "The following are analyses of separate chunks of one user request. Synthesize them into one accurate answer.\n\n";
    combined_length = strlen(prefix);
    memcpy(combined_analysis,prefix,combined_length + 1);
    for (size_t chunk_index = 0; chunk_index < chunks->len; chunk_index++) {
        char *instruction = NULL;
        if (asprintf(&instruction, "Analyze chunk %zu of %zu. Preserve important facts and details.\n\n%s",
                     chunk_index + 1, chunks->len, chunks->items[chunk_index]) < 0) {
            free(combined_analysis);
            aid_auto_chunks_free(chunks);
            return NULL;
        }
        char *chunk_response = provider_request_once(daemon_context, instruction);
        free(instruction);
        if (!chunk_response) {
            free(combined_analysis);
            aid_auto_chunks_free(chunks);
            return NULL;
        }

        size_t response_length = strlen(chunk_response);
        const size_t analysis_limit = AID_SESSION_BUFFER_MAX;
        if (combined_length > analysis_limit - 64 ||
            response_length > analysis_limit - 64 - combined_length) {
            daemon_context_error(daemon_context, "Combined chunk analysis exceeds memory limit");
            free(chunk_response);
            free(combined_analysis);
            aid_auto_chunks_free(chunks);
            return NULL;
        }
        size_t required = combined_length + response_length + 64;
        if (required > combined_capacity) {
            char *expanded = realloc(combined_analysis, required);
            if (!expanded) {
                free(chunk_response);
                free(combined_analysis);
                aid_auto_chunks_free(chunks);
                return NULL;
            }
            combined_analysis = expanded;
            combined_capacity = required;
        }
        combined_length += (size_t)snprintf(combined_analysis + combined_length,
            combined_capacity - combined_length, "--- CHUNK %zu ---\n%s\n\n",
            chunk_index + 1, chunk_response);
        free(chunk_response);
    }
    char *final_prompt = NULL;
    int formatted = history && *history
        ? asprintf(&final_prompt, "Conversation history:\n%s\nUser request analysis:\n%s", history, combined_analysis)
        : asprintf(&final_prompt, "%s", combined_analysis);
    char *final_response = formatted < 0 ? NULL : provider_request_for_session(
        daemon_context, session, final_prompt, privileged_at_enqueue, auth_generation, restricted_turn);
    if (formatted >= 0) free(final_prompt);
    free(combined_analysis);
    aid_auto_chunks_free(chunks);
    return final_response;
}
