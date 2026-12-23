// Part of aid the Artificial intelligence Daemon
// OpenAI-compatible Chat Completions HTTP transport.
// By: Peter Talbott
// Assisted by: OpenAI

#include <stdio.h>
#include <stdlib.h>
#include <curl/curl.h>
#include <string.h>

#include "openai.h"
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
    if (bytes_received > AID_MAX_PROVIDER_BODY - response_buffer->len ||
        memchr(data, '\0', bytes_received))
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

static char *attempt(const char *payload, long *http_code, void *userdata)
{
    Req *request = userdata;
    DaemonContext *dc = request->d;
    *http_code = 0;
    CURL *curl = curl_easy_init();
    if (!curl)
        return NULL;

    Mem response_buffer = { calloc(1, 1), 0 };
    const char *header_name = dc->provider.auth_header && *dc->provider.auth_header ?
                              dc->provider.auth_header : "Authorization";
    const char *auth_scheme = dc->provider.auth_header && *dc->provider.auth_header &&
                              dc->provider.auth_scheme && *dc->provider.auth_scheme ?
                              dc->provider.auth_scheme : "Bearer";
    char *authorization_header = NULL;
    if (!response_buffer.mem ||
        asprintf(&authorization_header, "%s: %s %s", header_name, auth_scheme,
                 dc->provider.api_key) < 0) {
        free(response_buffer.mem);
        curl_easy_cleanup(curl);
        return NULL;
    }
    struct curl_slist *headers = curl_slist_append(NULL, authorization_header);
    struct curl_slist *updated_headers = headers ?
        curl_slist_append(headers, "Content-Type: application/json") : NULL;
    if (!updated_headers) {
        free(response_buffer.mem);
        curl_slist_free_all(headers);
        free(authorization_header);
        curl_easy_cleanup(curl);
        return NULL;
    }
    headers = updated_headers;
    curl_easy_setopt(curl, CURLOPT_URL, request->url);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, payload);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_response_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response_buffer);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 120L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    CURLcode curl_result = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, http_code);
    if (curl_result != CURLE_OK) {
        *http_code = 0;
        aid_log(dc, "curl: %s", curl_easy_strerror(curl_result));
        free(response_buffer.mem);
        response_buffer.mem = NULL;
    }
    curl_slist_free_all(headers);
    free(authorization_header);
    curl_easy_cleanup(curl);
    return response_buffer.mem;
}

char *aid_openai_request_json(DaemonContext *dc, struct json_object *request_object,
                              long *http_code)
{
    if (http_code)
        *http_code = 0;
    if (!dc->provider.api_key || !*dc->provider.api_key) {
        daemon_context_error(dc, "provider API key is empty");
        return NULL;
    }
    if (!request_object)
        return NULL;
    const char *payload = json_object_to_json_string_ext(request_object, JSON_C_TO_STRING_PLAIN);
    if (!payload || strlen(payload) > AID_MAX_PROVIDER_BODY) {
        daemon_context_error(dc, "OpenAI-compatible request exceeded the size limit");
        return NULL;
    }
    char *request_url = NULL;
    if (asprintf(&request_url, "%s/%s", dc->provider.base_url, dc->provider.endpoint) < 0)
        return NULL;
    Req request = { dc, request_url };
    long response_code = 0;
    char *response = aid_retry_execute(dc, attempt, payload, &request, &response_code);
    if (http_code)
        *http_code = response_code;
    free(request_url);
    return response;
}

static struct json_object *text_message(const char *role, const char *text)
{
    struct json_object *message = json_object_new_object();
    struct json_object *role_object = json_object_new_string(role);
    struct json_object *text_object = json_object_new_string(text);
    if (!message || !role_object || !text_object) {
        json_object_put(message);
        json_object_put(role_object);
        json_object_put(text_object);
        return NULL;
    }
    json_object_object_add(message, "role", role_object);
    json_object_object_add(message, "content", text_object);
    return message;
}

struct json_object *aid_openai_prompt_json(DaemonContext *dc, const char *prompt)
{
    struct json_object *request = json_object_new_object();
    struct json_object *messages = json_object_new_array();
    struct json_object *model = json_object_new_string(dc->provider.model);
    struct json_object *system_message = text_message("system", "You are a helpful AI assistant.");
    struct json_object *user_message = text_message("user", prompt);
    if (!request || !messages || !model || !system_message || !user_message) {
        json_object_put(request);
        json_object_put(messages);
        json_object_put(model);
        json_object_put(system_message);
        json_object_put(user_message);
        return NULL;
    }
    json_object_array_add(messages, system_message);
    json_object_array_add(messages, user_message);
    json_object_object_add(request, "messages", messages);
    json_object_object_add(request, "model", model);
    return request;
}

char *aid_openai_send(DaemonContext *dc, const char *prompt, long *http_code)
{
    struct json_object *request = aid_openai_prompt_json(dc, prompt);
    if (!request)
        return NULL;
    char *response = aid_openai_request_json(dc, request, http_code);
    json_object_put(request);
    return response;
}
