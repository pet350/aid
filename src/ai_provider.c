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
#include "gemini.h"
#include "auto_chunk.h"
#include "logging.h"

static char *extract_openai(struct json_object *response_json) {
    struct json_object *choices_array=NULL;
    struct json_object *current_object=NULL;
    struct json_object *message_object=NULL;

    if (!json_object_object_get_ex(response_json, "choices", &choices_array) || json_object_array_length(choices_array)<1) {
        return NULL;
    }

    current_object=json_object_array_get_idx(choices_array,0);
    if (!json_object_object_get_ex(current_object, "message" ,&message_object) || !json_object_object_get_ex(message_object,"content",&current_object)) {
        return NULL;
    }

    return strdup(json_object_get_string(current_object));
}

static char *extract_gemini(struct json_object *response_json) {
    struct json_object *candidates_array=NULL;
    struct json_object *current_object=NULL;
    struct json_object *parts_array=NULL;
    struct json_object *text_object=NULL;

    if (!json_object_object_get_ex(response_json, "candidates", &candidates_array) || json_object_array_length(candidates_array)<1 ) {
        return NULL;
    }

    current_object=json_object_array_get_idx(candidates_array,0);
    if (!json_object_object_get_ex(current_object,"content",&current_object) || !json_object_object_get_ex(current_object,"parts",&parts_array) || json_object_array_length(parts_array)<1) {
        return NULL;
    }

    text_object=json_object_array_get_idx(parts_array,0);
    if (!json_object_object_get_ex(text_object,"text",&text_object)) {
        return NULL;
    }

    return strdup(json_object_get_string(text_object));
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

char *aid_provider_send(DaemonContext *daemon_context, const char *prompt) {
    if (!prompt) {
        return NULL;
    }

    AidChunks *chunks = aid_auto_chunk(daemon_context, prompt);
    if (!chunks || chunks->len == 0) {
        aid_auto_chunks_free(chunks);
        return NULL;
    }

    if (chunks->len == 1) {
        char *response_text = provider_request_once(daemon_context, chunks->items[0]);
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
    if (combined_length + 1 > combined_capacity) {
        combined_capacity = combined_length + 1;
        combined_analysis = realloc(combined_analysis, combined_capacity);
    }
    memcpy(combined_analysis,prefix,combined_length + 1);
    for (size_t chunk_index = 0; chunk_index < chunks->len; chunk_index++) {
        char *instruction = NULL;
        asprintf(&instruction, "Analyze chunk %zu of %zu. Preserve important facts and details.\n\n%s",
                 chunk_index + 1, chunks->len, chunks->items[chunk_index]);
        char *chunk_response = provider_request_once(daemon_context, instruction);
        free(instruction);

        if (!chunk_response) {
            free(combined_analysis);
            aid_auto_chunks_free(chunks);
            return NULL;
        }

        size_t response_capacity_needed = strlen(chunk_response) + 64;
        if (combined_length + response_capacity_needed + 1 > combined_capacity) {
            while (combined_length + response_capacity_needed + 1 > combined_capacity) {
                combined_capacity *= 2;
            }
            combined_analysis = realloc(combined_analysis, combined_capacity);
        }

        combined_length += (size_t)snprintf(combined_analysis + combined_length, combined_capacity - combined_length, "--- CHUNK %zu ---\n%s\n\n",
                                 chunk_index + 1, chunk_response);
        free(chunk_response);
    }
    char *final_response = provider_request_once(daemon_context, combined_analysis);
    free(combined_analysis);
    aid_auto_chunks_free(chunks);
    return final_response;
}
