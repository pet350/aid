// Part of aid the Artificial intelligence Daemon
// gemini.c
// functions for handling Gemini specific AI
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#include <stdio.h>
#include <stdlib.h>
#include <curl/curl.h>
#include <json-c/json.h>
#include <string.h>

#include "gemini.h"
#include "ai_retry.h"
#include "ai_tools.h"
#include "logging.h"

static size_t write_response_callback(void *data, size_t size, size_t count,
                                      void *userdata)
{
    Mem *response_buffer = userdata;
    if (size && count > SIZE_MAX / size)
        return 0;
    size_t bytes_received = size * count;
    if (bytes_received > AID_MAX_PROVIDER_BODY - response_buffer->len)
        return 0;
    char *resized_buffer = realloc(response_buffer->mem,
                                   response_buffer->len + bytes_received + 1);
    if (!resized_buffer)
        return 0;
    response_buffer->mem = resized_buffer;
    memcpy(response_buffer->mem + response_buffer->len, data, bytes_received);
    response_buffer->len += bytes_received;
    response_buffer->mem[response_buffer->len] = '\0';
    return bytes_received;
}

static char *attempt(const char *payload, long *code, void *userdata)
{
    Req *request = userdata;
    *code = 0;
    CURL *curl = curl_easy_init();
    if (!curl)
        return NULL;
    Mem response_buffer = { calloc(1, 1), 0 };
    struct curl_slist *headers = curl_slist_append(NULL, "Content-Type: application/json");
    if (!response_buffer.mem || !headers) {
        free(response_buffer.mem);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        return NULL;
    }
    curl_easy_setopt(curl, CURLOPT_URL, request->url);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, payload);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_response_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response_buffer);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 120L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    CURLcode curl_result = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, code);
    if (curl_result != CURLE_OK) {
        *code = 0;
        aid_log(request->d, "curl: %s", curl_easy_strerror(curl_result));
        /* A truncated response must never reach the tool parser. */
        free(response_buffer.mem);
        response_buffer.mem = NULL;
    }
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return response_buffer.mem;
}

char *aid_gemini_request_json(DaemonContext *dc, struct json_object *request_object,
                              long *http_code)
{
    if (http_code)
        *http_code = 0;
    if (!dc->provider.api_key || !*dc->provider.api_key) {
        daemon_context_error(dc, "Gemini API key is empty");
        return NULL;
    }
    if (!request_object)
        return NULL;
    const char *base_url = dc->provider.base_url && *dc->provider.base_url ?
                           dc->provider.base_url : "https://generativelanguage.googleapis.com/v1beta";
    char *request_url = NULL;
    if (asprintf(&request_url, "%s/models/%s:generateContent?key=%s",
                 base_url, dc->provider.model, dc->provider.api_key) < 0)
        return NULL;
    const char *payload = json_object_to_json_string_ext(request_object, JSON_C_TO_STRING_PLAIN);
    if (!payload || strlen(payload) > AID_MAX_PROVIDER_BODY) {
        free(request_url);
        daemon_context_error(dc, "Gemini request exceeded the size limit");
        return NULL;
    }
    Req request = { dc, request_url };
    long response_code = 0;
    char *response_text = aid_retry_execute(dc, attempt, payload, &request, &response_code);
    if (http_code)
        *http_code = response_code;
    free(request_url);
    return response_text;
}

struct json_object *aid_gemini_prompt_json(const char *prompt)
{
    struct json_object *request = json_object_new_object();
    struct json_object *contents = json_object_new_array();
    struct json_object *content = json_object_new_object();
    struct json_object *parts = json_object_new_array();
    struct json_object *part = json_object_new_object();
    struct json_object *role = json_object_new_string("user");
    struct json_object *text = json_object_new_string(prompt);
    if (!request || !contents || !content || !parts || !part || !role || !text) {
        json_object_put(request);
        json_object_put(contents);
        json_object_put(content);
        json_object_put(parts);
        json_object_put(part);
        json_object_put(role);
        json_object_put(text);
        return NULL;
    }
    json_object_object_add(part, "text", text);
    json_object_array_add(parts, part);
    json_object_object_add(content, "role", role);
    json_object_object_add(content, "parts", parts);
    json_object_array_add(contents, content);
    json_object_object_add(request, "contents", contents);
    return request;
}

char *aid_gemini_send(DaemonContext *dc, const char *prompt, long *http_code)
{
    struct json_object *request = aid_gemini_prompt_json(prompt);
    if (!request)
        return NULL;
    char *response = aid_gemini_request_json(dc, request, http_code);
    json_object_put(request);
    return response;
}
