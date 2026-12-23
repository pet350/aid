/* Bounded HTTP and JSON handling for the optional weather module. */
#include "weather.h"
#include <curl/curl.h>
#include <json-c/json_c_version.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *data;
    size_t length;
    bool limit_exceeded;
} WeatherResponse;

static size_t receive_body(char *data, size_t size, size_t count, void *userdata)
{
    WeatherResponse *response = userdata;
    if (size && count > SIZE_MAX / size)
        return 0;
    size_t bytes = size * count;

    if (bytes > WEATHER_BODY_MAX - response->length) {
        response->limit_exceeded = true;
        return 0;
    }
    memcpy(response->data + response->length, data, bytes);
    response->length += bytes;
    response->data[response->length] = '\0';
    return bytes;
}

struct json_object *weather_get_json(WeatherContext *context,
                                     const char *stage, const char *url)
{
    struct json_object *document = NULL;
    WeatherResponse response = { .data = malloc(WEATHER_BODY_MAX + 1) };
    CURL *request = curl_easy_init();
    long http_status = 0;
    double elapsed = 0.0;

    if (!request || !response.data) {
        snprintf(context->error, sizeof(context->error), "Weather: out of memory.");
        goto cleanup;
    }
    response.data[0] = '\0';

    /* No redirects, no arbitrary client-supplied URLs, and verified TLS. */
    curl_easy_setopt(request, CURLOPT_URL, url);
    curl_easy_setopt(request, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(request, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(request, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(request, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(request, CURLOPT_CONNECTTIMEOUT_MS, 4000L);
    curl_easy_setopt(request, CURLOPT_TIMEOUT_MS, 10000L);
    curl_easy_setopt(request, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(request, CURLOPT_USERAGENT, "AID-weather/" WEATHER_VERSION);
    curl_easy_setopt(request, CURLOPT_WRITEFUNCTION, receive_body);
    curl_easy_setopt(request, CURLOPT_WRITEDATA, &response);
#ifdef AID_WEATHER_TEST
    if (context->settings->test_port) {
        curl_easy_setopt(request, CURLOPT_TIMEOUT_MS, 1000L);
        curl_easy_setopt(request, CURLOPT_PROXY, "");
    }
#endif
#if LIBCURL_VERSION_NUM >= 0x075500
#ifdef AID_WEATHER_TEST
    curl_easy_setopt(request, CURLOPT_PROTOCOLS_STR,
                     context->settings->test_port ? "http" : "https");
#else
    curl_easy_setopt(request, CURLOPT_PROTOCOLS_STR, "https");
#endif
#else
#ifdef AID_WEATHER_TEST
    curl_easy_setopt(request, CURLOPT_PROTOCOLS,
                     context->settings->test_port ? (long)CURLPROTO_HTTP : (long)CURLPROTO_HTTPS);
#else
    curl_easy_setopt(request, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
#endif
#endif

    CURLcode result = curl_easy_perform(request);
    curl_easy_getinfo(request, CURLINFO_RESPONSE_CODE, &http_status);
    curl_easy_getinfo(request, CURLINFO_TOTAL_TIME, &elapsed);
    if (context->settings->debug) {
        /* Never log the URL, location, response contents or credentials. */
        fprintf(stderr, "[WEATHER] session=%llu stage=%s curl=%d HTTP=%ld bytes=%zu elapsed=%.3fs\n",
                (unsigned long long)context->io->session_id, stage,
                (int)result, http_status, response.length, elapsed);
    }
    if (response.limit_exceeded) {
        snprintf(context->error, sizeof(context->error),
                 "Weather: %s response exceeded the size limit.", stage);
        goto cleanup;
    }
    if (result != CURLE_OK) {
        snprintf(context->error, sizeof(context->error),
                 "Weather: %s request failed: %s.", stage, curl_easy_strerror(result));
        goto cleanup;
    }
    if (http_status != 200) {
        snprintf(context->error, sizeof(context->error),
                 "Weather: %s returned HTTP %ld%s.", stage, http_status,
                 http_status == 429 ? " (rate limit; try later)" : "");
        goto cleanup;
    }

    struct json_tokener *parser = json_tokener_new_ex(16);
    if (!parser) {
        snprintf(context->error, sizeof(context->error), "Weather: out of memory.");
        goto cleanup;
    }
    document = json_tokener_parse_ex(parser, response.data, (int)response.length);
    /* json-c 0.14 introduced the accessor. Earlier releases expose
     * the equivalent offset in the public tokener structure. */
#if JSON_C_VERSION_NUM >= 0x000e00
    size_t consumed = json_tokener_get_parse_end(parser);
#else
    size_t consumed = (size_t)parser->char_offset;
#endif
    while (consumed < response.length && isspace((unsigned char)response.data[consumed]))
        ++consumed;
    if (json_tokener_get_error(parser) != json_tokener_success ||
        consumed != response.length ||
        !json_object_is_type(document, json_type_object)) {
        if (document)
            json_object_put(document);
        document = NULL;
        snprintf(context->error, sizeof(context->error),
                 "Weather: invalid JSON in %s response.", stage);
    }
    json_tokener_free(parser);

cleanup:
    if (request)
        curl_easy_cleanup(request);
    free(response.data);
    return document;
}
