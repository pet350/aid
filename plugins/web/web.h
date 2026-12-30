/* AID web search plugin. By Peter Talbott, assisted by OpenAI. */
#ifndef AID_WEB_H
#define AID_WEB_H
#include "aid_plugin.h"
#include <json-c/json.h>
#include <pthread.h>
#include <stdbool.h>
#include <time.h>
#include <sys/socket.h>

#define WEB_VERSION "0.4.0"
#define WEB_QUERY_MAX 512
#define WEB_ENDPOINT_MAX 1024
#define WEB_TITLE_MAX 160
#define WEB_URL_MAX 512
#define WEB_SNIPPET_MAX 320
#define WEB_RESULT_MAX 8
#define WEB_CACHE_MAX 32
#define WEB_CACHE_TTL 300
#define WEB_BODY_MAX (512u * 1024u)
#define WEB_MAX_ACTIVE 4
#define WEB_PAGE_URL_MAX 2048
#define WEB_FETCH_MAX_REDIRECTS 3
#define WEB_FETCH_BODY_MAX (2u * 1024u * 1024u)
#define WEB_FETCH_TEXT_MAX 65536u
#define WEB_DOWNLOAD_DIR_MAX 512
#define WEB_DOWNLOAD_NAME_MAX 160
#define WEB_DOWNLOAD_ID_LEN 32
#define WEB_DOWNLOAD_PENDING_TTL 120
#define WEB_DOWNLOAD_RECORDS 32

typedef enum { WEB_PROVIDER_NONE, WEB_PROVIDER_SEARXNG } WebProvider;
typedef struct {
    WebProvider provider;
    char endpoint[WEB_ENDPOINT_MAX + 1];
    unsigned max_results;
    unsigned requests_per_minute;
    unsigned timeout_seconds;
    bool allow_http;
    bool debug;
    bool fetch_enabled;
    unsigned fetch_timeout_seconds;
    unsigned fetch_max_bytes;
    unsigned fetch_max_text;
    bool download_enabled;
    bool download_ai;
    bool download_udp;
    bool download_sha256;
    unsigned download_max_bytes;
    unsigned download_total_bytes;
    unsigned download_max_files;
    unsigned download_timeout;
    unsigned download_max_active;
    char download_directory[WEB_DOWNLOAD_DIR_MAX + 1];
} WebConfig;

typedef struct {
    char title[WEB_TITLE_MAX + 1];
    char url[WEB_URL_MAX + 1];
    char snippet[WEB_SNIPPET_MAX + 1];
} WebResult;

typedef struct {
    uint64_t session_id;
    time_t updated;
    size_t count;
    WebResult entries[WEB_RESULT_MAX];
} WebResultSet;

typedef struct {
    uint64_t session_id;
    uint64_t auth_generation;
    time_t created;
    char id[WEB_DOWNLOAD_ID_LEN + 1];
    char url[WEB_PAGE_URL_MAX + 1];
    char filename[WEB_DOWNLOAD_NAME_MAX + 1];
} WebDownloadApproval;

typedef struct {
    uint64_t session_id;
    uint64_t auth_generation;
    char filename[WEB_DOWNLOAD_NAME_MAX + 1];
    size_t bytes;
    char sha256[65];
} WebDownloadRecord;

typedef struct {
    int directory_fd;
    unsigned active;
    unsigned next_record;
    WebDownloadApproval pending[WEB_CACHE_MAX];
    WebDownloadRecord records[WEB_DOWNLOAD_RECORDS];
} WebDownloadState;

typedef struct {
    pthread_mutex_t mutex;
    unsigned active;
    unsigned window_requests;
    time_t window_started;
    WebResultSet sessions[WEB_CACHE_MAX];
    WebDownloadState downloads;
} WebState;

typedef struct {
    WebConfig config;
    WebState state;
} WebPluginContext;

typedef struct {
    WebPluginContext *plugin;
    AIDPluginIO *io;
    char query[WEB_QUERY_MAX + 1];
    char error[192];
    WebResultSet results;
    bool business;
} WebRequestContext;

bool web_reserve_request(WebRequestContext *request, bool download);
void web_release_request(WebRequestContext *request, bool download);
bool web_load_results(WebRequestContext *request);
bool web_monotonic_seconds(time_t *output);
int web_fail(WebRequestContext *request, const char *message);
bool web_download_initialize(WebPluginContext *context);
void web_download_shutdown(WebPluginContext *context);
bool web_download_quota(WebRequestContext *request);
int web_download_propose(WebRequestContext *request, const char *input, bool ai);
int web_download_command(WebRequestContext *request, const char *input);
typedef bool (*WebTransferReset)(void *sink);
typedef bool (*WebTransferWrite)(void *sink, const char *data, size_t bytes);
typedef struct {
    char final_url[WEB_PAGE_URL_MAX + 1];
    char content_type[128];
    size_t bytes;
} WebTransferResult;
bool web_https_transfer(WebRequestContext *request, const char *url,
                        unsigned timeout, size_t limit, WebTransferReset reset,
                        WebTransferWrite write, void *sink, WebTransferResult *result);
bool web_append(WebRequestContext *request, const char *format, ...);
bool web_config_load(WebConfig *config);
struct json_object *web_json_parse(const char *text, size_t length);
struct json_object *web_search_http(WebRequestContext *request);
bool web_collect(WebRequestContext *request, struct json_object *response);
bool web_clean_text(const char *source, size_t length, char *output, size_t capacity);
bool web_safe_url(const char *url, size_t length);
size_t web_decode_utf8(const unsigned char *source, size_t remaining, uint32_t *codepoint);
bool web_unsafe_character(uint32_t codepoint);
bool web_page_url_allowed(const char *url);
bool web_public_address(const struct sockaddr *address, size_t length);
bool web_extract_page(const char *body, size_t length, bool html,
                      char *output, size_t capacity, bool *truncated);
bool web_fetch_page(WebRequestContext *request, const char *url,
                    char *text, size_t capacity, char *final_url, bool *truncated);
#endif
