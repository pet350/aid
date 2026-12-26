/* Bounded HTTPS GET for the explicitly supported recipe APIs.
 * No URL, header, host or credential is supplied by the client. */
#include "recipes.h"
#include <curl/curl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *body;
    size_t length;
    bool oversized;
} RecipesHttpResponse;

static size_t receive_body(char *data, size_t size, size_t count, void *userdata)
{
    RecipesHttpResponse *response = userdata;
    if (size && count > SIZE_MAX / size)
        return 0;
    size_t bytes = size * count;
    if (bytes > RECIPES_HTTP_MAX - response->length) {
        response->oversized = true;
        return 0;
    }
    memcpy(response->body + response->length, data, bytes);
    response->length += bytes;
    response->body[response->length] = '\0';
    return bytes;
}

struct json_object *recipes_http_get(RecipesContext *context, const char *host,
                                     const char *path, const char *query,
                                     const char *provider)
{
    const RecipesOnlineSettings *settings = &context->library->online;
    RecipesHttpResponse response = {.body = malloc(RECIPES_HTTP_MAX + 1)};
    CURL *request = curl_easy_init();
    struct json_object *document = NULL;
    char *encoded_query = NULL;
    char url[2048];
    const char *protocol = "https";

    context->online_error[0] = '\0';
    if (!request || !response.body)
        goto allocation_error;
    encoded_query = curl_easy_escape(request, query, 0);
    if (!encoded_query)
        goto allocation_error;
    int url_length = snprintf(url, sizeof(url), "https://%s%s%s", host, path, encoded_query);
#ifdef AID_RECIPES_TEST
    if (settings->test_port) {
        protocol = "http";
        url_length = snprintf(url, sizeof(url), "http://127.0.0.1:%u%s%s",
                              settings->test_port, path, encoded_query);
    }
#endif
    if (url_length < 0 || (size_t)url_length >= sizeof(url))
        goto allocation_error;
    response.body[0] = '\0';

    curl_easy_setopt(request, CURLOPT_URL, url);
    curl_easy_setopt(request, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(request, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(request, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(request, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(request, CURLOPT_CONNECTTIMEOUT_MS, 4000L);
    curl_easy_setopt(request, CURLOPT_TIMEOUT_MS, 10000L);
    curl_easy_setopt(request, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(request, CURLOPT_USERAGENT,
                     "AID-recipes/" RECIPES_VERSION " (https://github.com/pet350/aid)");
    curl_easy_setopt(request, CURLOPT_WRITEFUNCTION, receive_body);
    curl_easy_setopt(request, CURLOPT_WRITEDATA, &response);
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(request, CURLOPT_PROTOCOLS_STR, protocol);
#else
    curl_easy_setopt(request, CURLOPT_PROTOCOLS, (long)(!strcmp(protocol, "https") ?
                     CURLPROTO_HTTPS : CURLPROTO_HTTP));
#endif
#ifdef AID_RECIPES_TEST
    if (settings->test_port) {
        curl_easy_setopt(request, CURLOPT_PROXY, "");
        curl_easy_setopt(request, CURLOPT_TIMEOUT_MS, 1000L);
    }
#endif
    CURLcode result = curl_easy_perform(request);
    long http_status = 0;
    double elapsed = 0;
    curl_easy_getinfo(request, CURLINFO_RESPONSE_CODE, &http_status);
    curl_easy_getinfo(request, CURLINFO_TOTAL_TIME, &elapsed);
    /* Never log the URL: TheMealDB embeds the API key in its path. */
    if (settings->debug)
        fprintf(stderr, "[RECIPES] session=%llu source=%s curl=%d HTTP=%ld bytes=%zu elapsed=%.3fs\n",
                (unsigned long long)context->io->session_id, provider, (int)result,
                http_status, response.length, elapsed);

    if (response.oversized)
        snprintf(context->online_error, sizeof(context->online_error),
                 "response exceeded size limit");
    else if (result != CURLE_OK)
        snprintf(context->online_error, sizeof(context->online_error),
                 "request failed: %s", curl_easy_strerror(result));
    else if (http_status != 200)
        snprintf(context->online_error, sizeof(context->online_error),
                 "HTTP %ld%s", http_status, http_status == 429 ? " (rate limit; try later)" :
                 http_status == 401 || http_status == 403 ? " (check access/key)" : "");
    else {
        document = recipes_parse_json(response.body, response.length);
        if (!document)
            snprintf(context->online_error, sizeof(context->online_error), "invalid JSON response");
    }
    goto cleanup;

allocation_error:
    snprintf(context->online_error, sizeof(context->online_error), "request allocation or URL size error");
cleanup:
    curl_free(encoded_query);
    if (request)
        curl_easy_cleanup(request);
    free(response.body);
    return document;
}
