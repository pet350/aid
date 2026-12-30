/* Immutable, administrator-selected backend. No endpoint from plugin input. */
#include "web.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool read_uint(const char *name, unsigned minimum, unsigned maximum, unsigned *output)
{
    const char *value = getenv(name);
    if (!value) return true;
    if (!*value) return false;
    for (const char *cursor = value; *cursor; ++cursor)
        if (*cursor < '0' || *cursor > '9') return false;
    errno = 0;
    char *end = NULL;
    unsigned long parsed = strtoul(value, &end, 10);
    if (errno || *end || parsed < minimum || parsed > maximum) return false;
    *output = (unsigned)parsed;
    return true;
}

static bool read_bool(const char *name, bool *output)
{
    const char *value = getenv(name);
    if (!value) return true;
    if (!strcmp(value, "1")) *output = true;
    else if (!strcmp(value, "0")) *output = false;
    else return false;
    return true;
}

bool web_config_load(WebConfig *config)
{
    config->max_results = 5;
    config->requests_per_minute = 30;
    config->timeout_seconds = 10;
    config->fetch_enabled = false;
    config->fetch_timeout_seconds = 20;
    config->fetch_max_bytes = 1048576;
    config->fetch_max_text = 32768;
    if (!read_uint("AID_WEB_MAX_RESULTS", 1, WEB_RESULT_MAX, &config->max_results) ||
        !read_uint("AID_WEB_TIMEOUT", 1, 20, &config->timeout_seconds) ||
        !read_uint("AID_WEB_REQUESTS_PER_MINUTE", 1, 120, &config->requests_per_minute) ||
        !read_bool("AID_WEB_ALLOW_HTTP", &config->allow_http) ||
        !read_bool("AID_WEB_DEBUG", &config->debug) ||
        !read_bool("AID_WEB_FETCH_ENABLED", &config->fetch_enabled) ||
        !read_uint("AID_WEB_FETCH_TIMEOUT", 1, 30, &config->fetch_timeout_seconds) ||
        !read_uint("AID_WEB_FETCH_MAX_BYTES", 4096, WEB_FETCH_BODY_MAX, &config->fetch_max_bytes) ||
        !read_uint("AID_WEB_FETCH_MAX_TEXT", 512, WEB_FETCH_TEXT_MAX, &config->fetch_max_text))
        return false;

    const char *provider = getenv("AID_WEB_PROVIDER");
    const char *endpoint = getenv("AID_WEB_SEARXNG_URL");
    if (!provider && endpoint) provider = "searxng";
    if (!provider || !strcmp(provider, "none")) {
        config->provider = WEB_PROVIDER_NONE;
        return !endpoint;
    }
    if (strcmp(provider, "searxng") || !endpoint) return false;
    size_t length = strlen(endpoint);
    if (length > WEB_ENDPOINT_MAX || !web_safe_url(endpoint, length) ||
        strchr(endpoint, '?') || strchr(endpoint, '#') ||
        (!config->allow_http && strncmp(endpoint, "https://", 8))) return false;
    memcpy(config->endpoint, endpoint, length + 1);
    config->provider = WEB_PROVIDER_SEARXNG;
    return true;
}
