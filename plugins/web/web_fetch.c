/* Shared public HTTPS transfer for text pages and confirmed downloads.
 * Redirects are processed explicitly, with fresh connections and actual
 * socket address checks at every hop. No proxy, cookies, auth or scripts. */
#define _POSIX_C_SOURCE 200809L
#include "web.h"
#include <arpa/inet.h>
#include <curl/curl.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

typedef struct {
    WebTransferWrite write;
    void *sink;
    size_t used;
    size_t limit;
    bool oversized;
    bool denied;
    bool sink_failed;
#ifdef AID_WEB_TEST
    unsigned test_port;
#endif
} WebPageTransfer;

static size_t receive_page(char *data, size_t size, size_t count, void *userdata)
{
    WebPageTransfer *transfer = userdata;
    if (size && count > SIZE_MAX / size) return 0;
    size_t bytes = size * count;
    if (bytes > transfer->limit - transfer->used) {
        transfer->oversized = true;
        return 0;
    }
    if (!transfer->write(transfer->sink, data, bytes)) {
        transfer->sink_failed = true;
        return 0;
    }
    transfer->used += bytes;
    return bytes;
}

/* Validate the destination libcurl is just about to connect to. This
 * also covers DNS results changing between calls and alternate IP forms. */
static curl_socket_t public_socket(void *userdata, curlsocktype purpose, struct curl_sockaddr *address)
{
    WebPageTransfer *transfer = userdata;
    struct sockaddr_storage destination = {0};
    bool allowed = false;
    if (address && purpose == CURLSOCKTYPE_IPCXN && address->socktype == SOCK_STREAM &&
        address->addrlen <= sizeof(destination)) {
        memcpy(&destination, &address->addr, address->addrlen);
        allowed = web_public_address((const struct sockaddr *)&destination, address->addrlen);
#ifdef AID_WEB_TEST
        /* Only the separately built test DSO can connect to its local TLS
         * fixture. The production DSO has no environment-controlled bypass. */
        if (transfer->test_port && destination.ss_family == AF_INET &&
            address->addrlen >= sizeof(struct sockaddr_in)) {
            const struct sockaddr_in *ipv4 = (const struct sockaddr_in *)&destination;
            allowed = ntohl(ipv4->sin_addr.s_addr) == INADDR_LOOPBACK &&
                      ntohs(ipv4->sin_port) == transfer->test_port;
        }
#endif
    }
    if (!allowed) { transfer->denied = true; return CURL_SOCKET_BAD; }
    return socket(address->family, address->socktype, address->protocol);
}

static int64_t monotonic_ms(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return -1;
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static bool content_type_allowed(const char *type, bool *html)
{
    if (!type) return false;
    size_t length = strcspn(type, "; \t");
    while (*type == ' ' || *type == '\t') { ++type; length = strcspn(type, "; \t"); }
    *html = (length == 9 && !strncasecmp(type, "text/html", 9)) ||
            (length == 21 && !strncasecmp(type, "application/xhtml+xml", 21));
    return *html || (length == 10 && !strncasecmp(type, "text/plain", 10));
}

static bool is_redirect(long status)
{
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

bool web_https_transfer(WebRequestContext *request, const char *url,
                        unsigned timeout, size_t limit, WebTransferReset reset,
                        WebTransferWrite write, void *sink, WebTransferResult *result)
{
    const WebConfig *config = &request->plugin->config;
    char *final_url = result->final_url;
    bool success = false;
    if (!web_page_url_allowed(url)) {
        snprintf(request->error, sizeof(request->error), "Web: page URL blocked (public HTTPS on port 443 only).");
        return false;
    }
    /* NOSIGNAL with a synchronous resolver cannot enforce a DNS deadline. */
    const curl_version_info_data *version = curl_version_info(CURLVERSION_NOW);
    if (!version || !(version->features & CURL_VERSION_ASYNCHDNS)) {
        snprintf(request->error, sizeof(request->error), "Web: page retrieval requires libcurl AsynchDNS.");
        return false;
    }
    int64_t started = monotonic_ms();
    if (started < 0) {
        snprintf(request->error, sizeof(request->error), "Web: monotonic clock unavailable.");
        return false;
    }
    int64_t deadline = started + (int64_t)timeout * 1000;
    WebPageTransfer transfer = {.write = write, .sink = sink, .limit = limit};
    memset(result, 0, sizeof(*result));
    memcpy(final_url, url, strlen(url) + 1);
    for (unsigned hop = 0; hop <= WEB_FETCH_MAX_REDIRECTS; ++hop) {
        int64_t now = monotonic_ms();
        if (now < 0 || now >= deadline) {
            snprintf(request->error, sizeof(request->error), "Web: page retrieval timed out.");
            break;
        }
        long remaining = (long)(deadline - now);
        if (!web_page_url_allowed(final_url)) {
            snprintf(request->error, sizeof(request->error), "Web: redirect URL blocked (public HTTPS on port 443 only).");
            break;
        }
        if (!reset(sink)) {
            snprintf(request->error, sizeof(request->error), "Web: cannot reset transfer output.");
            break;
        }
        CURL *handle = curl_easy_init();
        if (!handle) {
            snprintf(request->error, sizeof(request->error), "Web: cannot initialize page request.");
            break;
        }
        struct curl_slist *test_mapping = NULL;
        transfer.used = 0;
        transfer.oversized = false;
        transfer.denied = false;
        transfer.sink_failed = false;
        bool follow = false;
#define OPTION(option, value) do { if (curl_easy_setopt(handle, option, value) != CURLE_OK) { \
    snprintf(request->error, sizeof(request->error), "Web: page HTTP configuration failed."); goto hop_done; } } while (0)
        OPTION(CURLOPT_URL, final_url);
        OPTION(CURLOPT_NOSIGNAL, 1L);
        OPTION(CURLOPT_FOLLOWLOCATION, 0L);
        OPTION(CURLOPT_PROXY, "");
        OPTION(CURLOPT_SSL_VERIFYPEER, 1L);
        OPTION(CURLOPT_SSL_VERIFYHOST, 2L);
        OPTION(CURLOPT_CONNECTTIMEOUT_MS, remaining);
        OPTION(CURLOPT_TIMEOUT_MS, remaining);
        OPTION(CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_1_1);
        OPTION(CURLOPT_FRESH_CONNECT, 1L);
        OPTION(CURLOPT_FORBID_REUSE, 1L);
        OPTION(CURLOPT_NETRC, (long)CURL_NETRC_IGNORED);
        OPTION(CURLOPT_ACCEPT_ENCODING, "");
        OPTION(CURLOPT_USERAGENT, "AID-web/" WEB_VERSION " (https://github.com/pet350/aid)");
        OPTION(CURLOPT_WRITEFUNCTION, receive_page);
        OPTION(CURLOPT_WRITEDATA, &transfer);
        OPTION(CURLOPT_OPENSOCKETFUNCTION, public_socket);
        OPTION(CURLOPT_OPENSOCKETDATA, &transfer);
#if LIBCURL_VERSION_NUM >= 0x075500
        OPTION(CURLOPT_PROTOCOLS_STR, "https");
#else
        OPTION(CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
#endif
#ifdef AID_WEB_TEST
        transfer.test_port = 0;
        bool fixture = !strncmp(final_url, "https://fixture.example/", 24);
        bool blocked_fixture = !strncmp(final_url, "https://blocked.example/", 24);
        if (fixture || blocked_fixture) {
            const char *port = getenv("AID_WEB_TEST_PORT"), *ca = getenv("AID_WEB_TEST_CA");
            if (port && ca) {
                char *end = NULL;
                unsigned long number = strtoul(port, &end, 10);
                if (*port && !*end && number > 0 && number <= 65535) {
                    char mapping[96];
                    snprintf(mapping, sizeof(mapping), "%s:443:127.0.0.1:%lu",
                             fixture ? "fixture.example" : "blocked.example", number);
                    test_mapping = curl_slist_append(NULL, mapping);
                    if (!test_mapping) goto hop_done;
                    transfer.test_port = fixture ? (unsigned)number : 0;
                    OPTION(CURLOPT_CONNECT_TO, test_mapping);
                    OPTION(CURLOPT_CAINFO, ca);
                }
            }
        }
#endif
#undef OPTION
        CURLcode status = curl_easy_perform(handle);
        long http = 0;
        double elapsed = 0.0;
        curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &http);
        curl_easy_getinfo(handle, CURLINFO_TOTAL_TIME, &elapsed);
        if (config->debug)
            fprintf(stderr, "[WEB] session=%llu page hop=%u curl=%d HTTP=%ld bytes=%zu elapsed=%.3fs\n",
                    (unsigned long long)request->io->session_id, hop, (int)status, http, transfer.used, elapsed);
        if (transfer.oversized)
            snprintf(request->error, sizeof(request->error), "Web: page exceeded configured download limit.");
        else if (transfer.sink_failed)
            snprintf(request->error, sizeof(request->error), "Web: transfer output write failed.");
        else if (status != CURLE_OK) {
            if (transfer.denied)
                snprintf(request->error, sizeof(request->error), "Web: page destination blocked (non-public network address).");
            else
                snprintf(request->error, sizeof(request->error), "Web: page request failed: %s.", curl_easy_strerror(status));
        }
        else if (is_redirect(http)) {
            char *redirect = NULL;
            if (hop == WEB_FETCH_MAX_REDIRECTS) {
                snprintf(request->error, sizeof(request->error), "Web: page redirect limit exceeded.");
            } else if (curl_easy_getinfo(handle, CURLINFO_REDIRECT_URL, &redirect) != CURLE_OK ||
                       !web_page_url_allowed(redirect)) {
                snprintf(request->error, sizeof(request->error), "Web: redirect URL blocked (public HTTPS on port 443 only).");
            } else {
                memcpy(final_url, redirect, strlen(redirect) + 1);
                follow = true;
            }
        } else if (http != 200)
            snprintf(request->error, sizeof(request->error), "Web: page returned HTTP %ld.", http);
        else {
            char *type = NULL;
            curl_easy_getinfo(handle, CURLINFO_CONTENT_TYPE, &type);
            if (type) snprintf(result->content_type, sizeof(result->content_type), "%s", type);
            result->bytes = transfer.used;
            success = true;
        }
hop_done:
        curl_easy_cleanup(handle);
        curl_slist_free_all(test_mapping);
        if (!follow) break;
    }
    return success;
}

typedef struct {
    char *data;
    size_t used;
} WebPageBuffer;

static bool reset_page(void *sink)
{
    WebPageBuffer *page = sink;
    page->used = 0;
    return true;
}

static bool write_page(void *sink, const char *data, size_t bytes)
{
    WebPageBuffer *page = sink;
    memcpy(page->data + page->used, data, bytes);
    page->used += bytes;
    return true;
}

bool web_fetch_page(WebRequestContext *request, const char *url,
                    char *text, size_t capacity, char *final_url, bool *truncated)
{
    const WebConfig *config = &request->plugin->config;
    WebPageBuffer page = {.data = malloc(config->fetch_max_bytes)};
    if (!page.data) {
        snprintf(request->error, sizeof(request->error), "Web: out of memory.");
        return false;
    }
    WebTransferResult result;
    bool success = web_https_transfer(request, url, config->fetch_timeout_seconds,
                                      config->fetch_max_bytes, reset_page, write_page, &page, &result);
    if (success) {
        bool html = false;
        if (!content_type_allowed(result.content_type, &html)) {
            snprintf(request->error, sizeof(request->error), "Web: unsupported page content type (HTML or plain text only).");
            success = false;
        } else if (!web_extract_page(page.data, page.used, html, text, capacity, truncated)) {
            snprintf(request->error, sizeof(request->error), "Web: no usable page text.");
            success = false;
        } else memcpy(final_url, result.final_url, strlen(result.final_url) + 1);
    }
    free(page.data);
    return success;
}
