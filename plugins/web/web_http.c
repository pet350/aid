/* Bounded search HTTP transport. No redirects, proxies or result URL fetches. */
#include "web.h"
#include <curl/curl.h>
#include <json-c/json_c_version.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *data;
    size_t used;
    bool too_large;
} WebResponse;

static size_t receive_body(char *data, size_t size, size_t count, void *userdata)
{
    WebResponse *response = userdata;
    if (size && count > SIZE_MAX / size) return 0;
    size_t bytes = size * count;
    if (bytes > WEB_BODY_MAX - response->used) {
        response->too_large = true;
        return 0;
    }
    memcpy(response->data + response->used, data, bytes);
    response->used += bytes;
    response->data[response->used] = 0;
    return bytes;
}

/* Compatible with json-c on older SUSE systems. Reject trailing data. */
struct json_object *web_json_parse(const char *text, size_t length)
{
    struct json_tokener *parser = json_tokener_new_ex(16);
    if (!parser) return NULL;
    json_tokener_set_flags(parser, JSON_TOKENER_STRICT);
    struct json_object *document = json_tokener_parse_ex(parser, text, (int)length);
#if JSON_C_VERSION_NUM >= 0x000e00
    size_t consumed = json_tokener_get_parse_end(parser);
#else
    size_t consumed = (size_t)parser->char_offset;
#endif
    while (consumed < length && isspace((unsigned char)text[consumed])) ++consumed;
    if (json_tokener_get_error(parser) != json_tokener_success || consumed != length ||
        !json_object_is_type(document, json_type_object)) {
        json_object_put(document);
        document = NULL;
    }
    json_tokener_free(parser);
    return document;
}

struct json_object *web_search_http(WebRequestContext *context)
{
    const WebConfig *config = &context->plugin->config;
    struct json_object *document = NULL;
    CURL *request = curl_easy_init();
    WebResponse response = {.data = malloc(WEB_BODY_MAX + 1)};
    char *escaped = NULL;
    char url[WEB_ENDPOINT_MAX + WEB_QUERY_MAX * 3 + 100];
    long http_status = 0;
    double elapsed = 0.0;
    if (!request || !response.data) {
        snprintf(context->error, sizeof(context->error), "Web: out of memory.");
        goto done;
    }
    escaped = curl_easy_escape(request, context->query, (int)strlen(context->query));
    if (!escaped) {
        snprintf(context->error, sizeof(context->error), "Web: cannot encode query.");
        goto done;
    }
    int written = snprintf(url, sizeof(url), "%s?q=%s&format=json&categories=general&safesearch=1",
                           config->endpoint, escaped);
    if (written < 0 || (size_t)written >= sizeof(url)) {
        snprintf(context->error, sizeof(context->error), "Web: query too long.");
        goto done;
    }
    response.data[0] = 0;
    /* The only target is the administrator's trusted search endpoint.
     * No automatic redirect, environment proxy, cookies or credentials. */
#define SET_OPTION(option, value) do { if (curl_easy_setopt(request, option, value) != CURLE_OK) { \
    snprintf(context->error, sizeof(context->error), "Web: HTTP configuration failed."); goto done; } } while (0)
    SET_OPTION(CURLOPT_URL, url);
    SET_OPTION(CURLOPT_NOSIGNAL, 1L);
    SET_OPTION(CURLOPT_FOLLOWLOCATION, 0L);
    SET_OPTION(CURLOPT_PROXY, "");
    SET_OPTION(CURLOPT_SSL_VERIFYPEER, 1L);
    SET_OPTION(CURLOPT_SSL_VERIFYHOST, 2L);
    SET_OPTION(CURLOPT_CONNECTTIMEOUT_MS, (long)config->timeout_seconds * 1000L);
    SET_OPTION(CURLOPT_TIMEOUT_MS, (long)config->timeout_seconds * 1000L);
    SET_OPTION(CURLOPT_ACCEPT_ENCODING, "");
    SET_OPTION(CURLOPT_USERAGENT, "AID-web/" WEB_VERSION " (https://github.com/pet350/aid)");
    SET_OPTION(CURLOPT_WRITEFUNCTION, receive_body);
    SET_OPTION(CURLOPT_WRITEDATA, &response);
#if LIBCURL_VERSION_NUM >= 0x075500
    SET_OPTION(CURLOPT_PROTOCOLS_STR, config->allow_http ? "http,https" : "https");
#else
    SET_OPTION(CURLOPT_PROTOCOLS, config->allow_http ?
               (long)(CURLPROTO_HTTP | CURLPROTO_HTTPS) : (long)CURLPROTO_HTTPS);
#endif
#undef SET_OPTION
    CURLcode status = curl_easy_perform(request);
    curl_easy_getinfo(request, CURLINFO_RESPONSE_CODE, &http_status);
    curl_easy_getinfo(request, CURLINFO_TOTAL_TIME, &elapsed);
    if (config->debug)
        fprintf(stderr, "[WEB] session=%llu curl=%d HTTP=%ld bytes=%zu elapsed=%.3fs\n",
                (unsigned long long)context->io->session_id, (int)status,
                http_status, response.used, elapsed);
    if (response.too_large)
        snprintf(context->error, sizeof(context->error), "Web: response exceeded 512 KiB limit.");
    else if (status != CURLE_OK)
        snprintf(context->error, sizeof(context->error), "Web: request failed: %s.", curl_easy_strerror(status));
    else if (http_status != 200)
        snprintf(context->error, sizeof(context->error), "Web: search returned HTTP %ld%s.", http_status,
                 http_status == 403 ? " (check SearXNG JSON format/access)" :
                 http_status == 429 ? " (rate limited)" : "");
    else {
        document = web_json_parse(response.data, response.used);
        if (!document) snprintf(context->error, sizeof(context->error), "Web: invalid JSON response.");
    }
done:
    curl_free(escaped);
    if (request) curl_easy_cleanup(request);
    free(response.data);
    return document;
}
