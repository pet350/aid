/* Bounded HTTPS transfers; callback data belongs only to this invocation. */
#include "maps.h"
#include <curl/curl.h>
#include <json-c/json_tokener.h>
#include <json-c/json_c_version.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *data;
    size_t length;
    bool oversized;
} MapsResponse;

static size_t receive_body(char *data, size_t size, size_t count, void *userdata)
{
    MapsResponse *response = userdata;
    if (size && count > SIZE_MAX / size)
        return 0;
    size_t bytes = size * count;
    if (bytes > MAPS_BODY_MAX - response->length) {
        response->oversized = true;
        return 0;
    }
    memcpy(response->data + response->length, data, bytes);
    response->length += bytes;
    response->data[response->length] = '\0';
    return bytes;
}

struct json_object *maps_parse_json(const char *input, size_t length)
{
    if (length > MAPS_BODY_MAX)
        return NULL;
    struct json_tokener *parser = json_tokener_new_ex(24);
    if (!parser)
        return NULL;
    json_tokener_set_flags(parser, JSON_TOKENER_STRICT);
    struct json_object *document = json_tokener_parse_ex(parser, input, (int)length);
#if JSON_C_VERSION_NUM >= 0x000e00
    size_t consumed = json_tokener_get_parse_end(parser);
#else
    size_t consumed = (size_t)parser->char_offset;
#endif
    while (consumed < length && isspace((unsigned char)input[consumed]))
        ++consumed;
    if (json_tokener_get_error(parser) != json_tokener_success ||
        consumed != length || !json_object_is_type(document, json_type_object)) {
        json_object_put(document);
        document = NULL;
    }
    json_tokener_free(parser);
    return document;
}

struct json_object *maps_request(MapsContext *context, const char *stage,
                                 const char *path, const char *body)
{
    MapsResponse response = { .data = malloc(MAPS_BODY_MAX + 1) };
    struct json_object *document = NULL;
    struct curl_slist *headers = NULL;
    CURL *request = curl_easy_init();
    char url[2048];
    char authorization[MAPS_KEY_MAX + 32];
    const char *scheme = "https";
    int url_length = snprintf(url, sizeof(url), "https://api.heigit.org%s", path);
#ifdef AID_MAPS_TEST
    if (context->settings->test_port) {
        scheme = "http";
        url_length = snprintf(url, sizeof(url), "http://127.0.0.1:%u%s",
                              context->settings->test_port, path);
    }
#endif
    if (url_length < 0 || (size_t)url_length >= sizeof(url) || !request || !response.data)
        goto allocation_error;
    snprintf(authorization, sizeof(authorization), "Authorization: %s",
             context->settings->api_key);
    headers = curl_slist_append(NULL, authorization);
    if (!headers)
        goto allocation_error;
    struct curl_slist *next = curl_slist_append(headers, "Content-Type: application/json");
    if (!next)
        goto allocation_error;
    headers = next;
    response.data[0] = '\0';

    curl_easy_setopt(request, CURLOPT_URL, url);
    curl_easy_setopt(request, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(request, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(request, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(request, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(request, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(request, CURLOPT_CONNECTTIMEOUT_MS, 4000L);
    curl_easy_setopt(request, CURLOPT_TIMEOUT_MS, 10000L);
    curl_easy_setopt(request, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(request, CURLOPT_USERAGENT, "AID-maps/" MAPS_VERSION);
    curl_easy_setopt(request, CURLOPT_WRITEFUNCTION, receive_body);
    curl_easy_setopt(request, CURLOPT_WRITEDATA, &response);
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(request, CURLOPT_PROTOCOLS_STR, scheme);
#else
    curl_easy_setopt(request, CURLOPT_PROTOCOLS, (long)(!strcmp(scheme, "https") ?
                     CURLPROTO_HTTPS : CURLPROTO_HTTP));
#endif
#ifdef AID_MAPS_TEST
    if (context->settings->test_port) {
        curl_easy_setopt(request, CURLOPT_TIMEOUT_MS, 1000L);
        curl_easy_setopt(request, CURLOPT_PROXY, "");
    }
#endif
    if (body) {
        curl_easy_setopt(request, CURLOPT_POSTFIELDS, body);
        curl_easy_setopt(request, CURLOPT_POSTFIELDSIZE, (long)strlen(body));
    }

    CURLcode result = curl_easy_perform(request);
    long http_status = 0;
    double elapsed = 0;
    curl_easy_getinfo(request, CURLINFO_RESPONSE_CODE, &http_status);
    curl_easy_getinfo(request, CURLINFO_TOTAL_TIME, &elapsed);
    if (context->settings->debug)
        fprintf(stderr, "[MAPS] session=%llu stage=%s curl=%d HTTP=%ld bytes=%zu elapsed=%.3fs\n",
                (unsigned long long)context->io->session_id, stage, (int)result,
                http_status, response.length, elapsed);
    if (response.oversized)
        snprintf(context->error, sizeof(context->error), "Maps: %s response exceeded size limit.", stage);
    else if (result != CURLE_OK)
        snprintf(context->error, sizeof(context->error), "Maps: %s request failed: %s.", stage,
                 curl_easy_strerror(result));
    else if (http_status != 200)
        snprintf(context->error, sizeof(context->error), "Maps: %s returned HTTP %ld%s.", stage,
                 http_status, http_status == 429 ? " (rate limit; try later)" :
                 http_status == 401 || http_status == 403 ? " (check API key or quota)" : "");
    else {
        document = maps_parse_json(response.data, response.length);
        if (!document)
            snprintf(context->error, sizeof(context->error), "Maps: invalid JSON in %s response.", stage);
    }
    goto cleanup;

allocation_error:
    snprintf(context->error, sizeof(context->error), "Maps: request allocation or URL size error.");
cleanup:
    curl_easy_cleanup(request);
    curl_slist_free_all(headers);
    free(response.data);
    return document;
}
