/* Confirmed server-side downloads. No executable file handling or caller paths.
 * Approval and metadata are bounded; file data streams to a private directory. */
#define _POSIX_C_SOURCE 200809L
#include "web.h"
#include <curl/curl.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool valid_epoch(const AIDPluginIO *io)
{
    return io->struct_size >= AID_PLUGIN_IO_AUTH_SIZE && io->privileged && io->auth_generation;
}

static void hex_string(const unsigned char *bytes, size_t count, char *output)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t index = 0; index < count; ++index) {
        output[index * 2] = digits[bytes[index] >> 4];
        output[index * 2 + 1] = digits[bytes[index] & 15];
    }
    output[count * 2] = 0;
}

/* Resolve each directory component without following symlinks. Keep a
 * directory descriptor for all filesystem operations rather than rebuilding
 * a pathname from a web response. The administrator creates the directory. */
bool web_download_initialize(WebPluginContext *context)
{
    context->state.downloads.directory_fd = -1;
    if (!context->config.download_enabled) return true;
    char path[WEB_DOWNLOAD_DIR_MAX + 1];
    memcpy(path, context->config.download_directory, sizeof(path));
    int directory = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directory < 0) return false;
    char *cursor = path + 1;
    while (*cursor) {
        char *separator = strchr(cursor, '/');
        if (separator) *separator = 0;
        if (!*cursor || !strcmp(cursor, ".") || !strcmp(cursor, "..")) {
            close(directory);
            return false;
        }
        int next = openat(directory, cursor, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(directory);
        if (next < 0) return false;
        directory = next;
        if (!separator) break;
        cursor = separator + 1;
    }
    struct stat info;
    if (fstat(directory, &info) || !S_ISDIR(info.st_mode) ||
        info.st_uid != geteuid() || (info.st_mode & 07777) != 0700) {
        close(directory);
        return false;
    }
    context->state.downloads.directory_fd = directory;
    return true;
}

void web_download_shutdown(WebPluginContext *context)
{
    if (context->state.downloads.directory_fd >= 0)
        close(context->state.downloads.directory_fd);
    memset(&context->state.downloads, 0, sizeof(context->state.downloads));
    context->state.downloads.directory_fd = -1;
}

/* Called under the state lock before admitting a transfer. Existing partial
 * files and all in-flight maximum-sized reservations count conservatively.
 * The scan is bounded even if the administrator adds unrelated entries. */
bool web_download_quota(WebRequestContext *request)
{
    WebDownloadState *state = &request->plugin->state.downloads;
    const WebConfig *config = &request->plugin->config;
    uint64_t reserved = (uint64_t)(state->active + 1) * config->download_max_bytes;
    unsigned file_count = state->active + 1;
    int descriptor = openat(state->directory_fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (descriptor < 0) return false;
    DIR *directory = fdopendir(descriptor);
    if (!directory) { close(descriptor); return false; }
    bool allowed = false;
    struct dirent *entry;
    for (;;) {
        if (reserved > config->download_total_bytes || file_count > config->download_max_files) break;
        errno = 0;
        entry = readdir(directory);
        if (!entry) { allowed = errno == 0; break; }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        struct stat info;
        if (fstatat(state->directory_fd, entry->d_name, &info, AT_SYMLINK_NOFOLLOW)) {
            /* An active transfer may have just removed its partial file. */
            if (errno == ENOENT) { ++file_count; continue; }
            break;
        }
        if (!S_ISREG(info.st_mode) || info.st_size < 0) break;
        if ((uint64_t)info.st_size > config->download_total_bytes) break;
        reserved += (uint64_t)info.st_size;
        ++file_count;
    }
    closedir(directory);
    return allowed;
}

static bool make_filename(const char *url, const char *id, char *filename)
{
    CURLU *parsed = curl_url();
    if (!parsed) return false;
    char *path = NULL;
    bool success = !curl_url_set(parsed, CURLUPART_URL, url, 0) &&
                   !curl_url_get(parsed, CURLUPART_PATH, &path, 0);
    if (success) {
        const char *name = strrchr(path, '/');
        name = name ? name + 1 : path;
        if (!*name || !strcmp(name, ".") || !strcmp(name, "..")) name = "download.bin";
        size_t used = (size_t)snprintf(filename, WEB_DOWNLOAD_NAME_MAX + 1, "%s-", id);
        for (; *name && used < WEB_DOWNLOAD_NAME_MAX; ++name) {
            unsigned char character = (unsigned char)*name;
            filename[used++] = ((character >= 'a' && character <= 'z') ||
                                (character >= 'A' && character <= 'Z') ||
                                (character >= '0' && character <= '9') ||
                                character == '.' || character == '-' || character == '_') ?
                               (char)character : '_';
        }
        filename[used] = 0;
    }
    curl_free(path);
    curl_url_cleanup(parsed);
    return success;
}

static bool choose_url(WebRequestContext *request, const char *input, bool ai,
                       char *url)
{
    unsigned result = 0;
    if (ai) {
        /* AI may propose only a selected result or explicit HTTPS URL.
         * It cannot call the privileged/manual approval operation. */
        struct json_object *args = web_json_parse(input, strlen(input));
        if (!args) return false;
        bool valid = true;
        json_object_object_foreach(args, key, value) {
            if (!strcmp(key, "result") && json_object_is_type(value, json_type_int)) {
                int64_t number = json_object_get_int64(value);
                if (number < 1 || number > WEB_RESULT_MAX) valid = false;
                else result = (unsigned)number;
            } else if (!strcmp(key, "url") && json_object_is_type(value, json_type_string)) {
                const char *text = json_object_get_string(value);
                size_t length = (size_t)json_object_get_string_len(value);
                if (!text || !length || length > WEB_PAGE_URL_MAX || strlen(text) != length) valid = false;
                else memcpy(url, text, length + 1);
            } else valid = false;
        }
        json_object_put(args);
        if (!valid || (!!result == !!*url)) return false;
    } else if (input[0] >= '1' && input[0] <= '8' && !input[1])
        result = (unsigned)(input[0] - '0');
    else if (strlen(input) <= WEB_PAGE_URL_MAX)
        memcpy(url, input, strlen(input) + 1);
    else return false;
    if (result) {
        if (!web_load_results(request) || result > request->results.count) return false;
        memcpy(url, request->results.entries[result - 1].url,
               strlen(request->results.entries[result - 1].url) + 1);
    }
    return *url != 0;
}

static WebDownloadApproval *find_pending(WebDownloadState *state, const AIDPluginIO *io, time_t now)
{
    for (size_t index = 0; index < WEB_CACHE_MAX; ++index) {
        WebDownloadApproval *entry = &state->pending[index];
        if (entry->session_id && now - entry->created >= WEB_DOWNLOAD_PENDING_TTL)
            memset(entry, 0, sizeof(*entry));
        if (entry->session_id == io->session_id) {
            if (entry->auth_generation != io->auth_generation) {
                memset(entry, 0, sizeof(*entry));
                return NULL;
            }
            return entry;
        }
    }
    return NULL;
}

static bool show_preview(WebRequestContext *request, const WebDownloadApproval *approval, bool ai)
{
    const WebConfig *config = &request->plugin->config;
    if (ai) return web_append(request, "Download proposed only (no network or disk write). "
                                       "User must review /webdownload pending and manually confirm within %u seconds. "
                                       "Do not claim a download occurred.", WEB_DOWNLOAD_PENDING_TTL);
    return web_append(request, "Download preview (untrusted file; no transfer yet)\n"
                               "URL: %s\nServer destination: %s/%s\n"
                               "Limit: %u bytes; timeout: %u seconds\n"
                               "Confirm: /webdownload confirm %s\n"
                               "For client transfer, append client to the confirm command (when enabled).\n"
                               "Cancel: /webdownload cancel\nApproval expires after %u seconds.",
                      approval->url, config->download_directory, approval->filename,
                      config->download_max_bytes, config->download_timeout, approval->id,
                      WEB_DOWNLOAD_PENDING_TTL);
}

int web_download_propose(WebRequestContext *request, const char *input, bool ai)
{
    const WebConfig *config = &request->plugin->config;
    if (!config->download_enabled) return web_fail(request, "Web: downloads disabled.");
    if (ai && !config->download_ai) return web_fail(request, "Web: AI download proposals disabled.");
    if (request->io->struct_size < AID_PLUGIN_IO_AUTH_SIZE || !request->io->auth_generation ||
        (!ai && !valid_epoch(request->io)))
        return web_fail(request, "Web: enter privileged mode before proposing a download.");
    WebDownloadApproval proposal = {.session_id = request->io->session_id,
                                     .auth_generation = request->io->auth_generation};
    if (!choose_url(request, input, ai, proposal.url))
        return web_fail(request, "Web: select a recent result number or an explicit public HTTPS URL.");
    if (!web_page_url_allowed(proposal.url))
        return web_fail(request, "Web: download URL blocked (public HTTPS on port 443 only).");
    unsigned char random_id[WEB_DOWNLOAD_ID_LEN / 2];
    if (!web_monotonic_seconds(&proposal.created) || RAND_bytes(random_id, sizeof(random_id)) != 1)
        return web_fail(request, "Web: cannot create download approval.");
    hex_string(random_id, sizeof(random_id), proposal.id);
    if (!make_filename(proposal.url, proposal.id, proposal.filename))
        return web_fail(request, "Web: cannot derive a safe filename.");
    WebState *state = &request->plugin->state;
    pthread_mutex_lock(&state->mutex);
    WebDownloadApproval *slot = find_pending(&state->downloads, request->io, proposal.created);
    if (!slot) {
        for (size_t index = 0; index < WEB_CACHE_MAX; ++index) {
            WebDownloadApproval *candidate = &state->downloads.pending[index];
            if (!candidate->session_id || proposal.created - candidate->created >= WEB_DOWNLOAD_PENDING_TTL) {
                slot = candidate;
                break;
            }
        }
    }
    bool success = slot && show_preview(request, &proposal, ai);
    if (success) *slot = proposal;
    pthread_mutex_unlock(&state->mutex);
    return success ? 0 : web_fail(request, "Web: approval slots full or response too small.");
}

typedef struct {
    int fd;
    EVP_MD_CTX *digest;
    size_t received;
    size_t next_progress;
    uint64_t session_id;
    bool debug;
} WebFileSink;

static bool reset_file(void *sink)
{
    WebFileSink *file = sink;
    file->received = 0;
    file->next_progress = 8u * 1024u * 1024u;
    return !ftruncate(file->fd, 0) && lseek(file->fd, 0, SEEK_SET) == 0 &&
           (!file->digest || EVP_DigestInit_ex(file->digest, EVP_sha256(), NULL) == 1);
}

static bool write_file(void *sink, const char *data, size_t bytes)
{
    WebFileSink *file = sink;
    size_t written = 0;
    while (written < bytes) {
        ssize_t count = write(file->fd, data + written, bytes - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        written += (size_t)count;
    }
    if (file->digest && EVP_DigestUpdate(file->digest, data, bytes) != 1) return false;
    file->received += bytes;
    if (file->debug && file->received >= file->next_progress) {
        fprintf(stderr, "[WEB] session=%llu download progress bytes=%zu\n",
                (unsigned long long)file->session_id, file->received);
        file->next_progress = file->received + 8u * 1024u * 1024u;
    }
    return true;
}

static int perform_download(WebRequestContext *request, const WebDownloadApproval *approval, bool send_to_client)
{
    const WebConfig *config = &request->plugin->config;
    WebState *state = &request->plugin->state;
    /* Reserve reply space before any persistent side effect. */
    if (request->io->output_capacity < WEB_DOWNLOAD_DIR_MAX + WEB_DOWNLOAD_NAME_MAX + 200)
        return web_fail(request, "Web: response buffer too small for download receipt.");
    if (!web_reserve_request(request, true)) return web_fail(request, request->error);
    const int directory = state->downloads.directory_fd;
    char partial[WEB_DOWNLOAD_ID_LEN + 8];
    snprintf(partial, sizeof(partial), ".%s.part", approval->id);
    WebFileSink file = {.fd = openat(directory, partial, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600),
                        .session_id = request->io->session_id, .debug = config->debug};
    bool created = file.fd >= 0, published = false, cleanup_warning = false;
    WebTransferResult result = {0};
    char checksum[65] = {0};
    if (!created) {
        snprintf(request->error, sizeof(request->error), "Web: cannot create exclusive partial file.");
        goto done;
    }
    if ((config->download_sha256 || send_to_client) && !(file.digest = EVP_MD_CTX_new())) {
        snprintf(request->error, sizeof(request->error), "Web: cannot initialize SHA-256.");
        goto done;
    }
    if (!web_https_transfer(request, approval->url, config->download_timeout,
                            config->download_max_bytes, reset_file, write_file, &file, &result))
        goto done;
    if (file.digest) {
        unsigned char digest[EVP_MAX_MD_SIZE];
        unsigned length = 0;
        if (EVP_DigestFinal_ex(file.digest, digest, &length) != 1 || length != 32) {
            snprintf(request->error, sizeof(request->error), "Web: SHA-256 failed.");
            goto done;
        }
        hex_string(digest, length, checksum);
    }
    if (fsync(file.fd)) {
        snprintf(request->error, sizeof(request->error), "Web: cannot sync downloaded file.");
        goto done;
    }
    int close_status = close(file.fd);
    file.fd = -1;
    if (close_status || linkat(directory, partial, directory, approval->filename, 0)) {
        snprintf(request->error, sizeof(request->error), "Web: cannot publish file (no overwrite).");
        goto done;
    }
    published = true;
done:
    if (file.fd >= 0) close(file.fd);
    EVP_MD_CTX_free(file.digest);
    if (created && unlinkat(directory, partial, 0)) cleanup_warning = true;
    if (published && fsync(directory)) cleanup_warning = true;
    if (published) {
        pthread_mutex_lock(&state->mutex);
        WebDownloadRecord record = {.session_id = request->io->session_id,
                                    .auth_generation = request->io->auth_generation,
                                    .bytes = result.bytes};
        memcpy(record.filename, approval->filename, sizeof(record.filename));
        memcpy(record.sha256, checksum, sizeof(record.sha256));
        unsigned index = state->downloads.next_record % WEB_DOWNLOAD_RECORDS;
        state->downloads.records[index] = record;
        state->downloads.next_record = (index + 1) % WEB_DOWNLOAD_RECORDS;
        pthread_mutex_unlock(&state->mutex);
    }
    web_release_request(request, true);
    fprintf(stderr, "[WEB] session=%llu download id=%s outcome=%s bytes=%zu cleanup_warning=%s\n",
            (unsigned long long)request->io->session_id, approval->id,
            published ? "saved" : "failed", published ? result.bytes : file.received,
            cleanup_warning ? "yes" : "no");
    if (!published) return web_fail(request, request->error[0] ? request->error : "Web: download failed.");
    if (send_to_client) {
        int descriptor = openat(directory, approval->filename, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        int offered = -1;
        if (descriptor >= 0) {
            offered = request->io->offer_file(request->io->file_context, descriptor, approval->filename,
                                              result.bytes, checksum, request->io->output,
                                              request->io->output_capacity);
            close(descriptor);
        }
        if (offered == 0) {
            request->io->output_length = strlen(request->io->output);
            return 0;
        }
        return web_fail(request, "Web: saved on server, but TCP/TLS offer failed; see /webdownload list.");
    }
    return web_append(request, "Download saved on server: %s/%s\nBytes: %zu\nSHA-256: %s\n"
                               "Untrusted file; inspect before using.%s",
                      config->download_directory, approval->filename, result.bytes,
                      checksum[0] ? checksum : "(disabled)",
                      cleanup_warning ? "\nWarning: partial cleanup or directory sync failed; inspect server storage." : "") ? 0 : -1;
}

int web_download_command(WebRequestContext *request, const char *input)
{
    const WebConfig *config = &request->plugin->config;
    if (!valid_epoch(request->io)) return web_fail(request, "Web: privileged authorization required.");
    if (!*input || !strcmp(input, "--help") || !strcmp(input, "help"))
        return web_append(request, "Usage: /webdownload N|HTTPS_URL | pending | confirm ID [client] | cancel | list | status\n"
                                   "Exact preview and manual confirmation required; client needs enabled TCP/TLS transfer.") ? 0 : -1;
    bool client_available = request->io->struct_size >= sizeof(AIDPluginIO) && request->io->offer_file;
    if (!strcmp(input, "status"))
        return web_append(request, "Server downloads: %s\nDirectory: %s\nPer file: %u bytes; total: %u bytes; files: %u\n"
                                   "Timeout: %u seconds; concurrent: %u; SHA-256: %s\n"
                                   "AI proposals: %s; encrypted UDP opt-in: %s\nClient TCP/TLS: %s",
                          config->download_enabled ? "enabled" : "disabled", config->download_directory,
                          config->download_max_bytes, config->download_total_bytes, config->download_max_files,
                          config->download_timeout, config->download_max_active,
                          config->download_sha256 ? "enabled" : "disabled",
                          config->download_ai ? "enabled" : "disabled",
                          config->download_udp ? "enabled" : "disabled",
                          client_available ? "available" : "unavailable for this session") ? 0 : -1;
    if (!config->download_enabled) return web_fail(request, "Web: downloads disabled.");
    time_t now;
    if (!web_monotonic_seconds(&now)) return web_fail(request, "Web: monotonic clock unavailable.");
    WebState *state = &request->plugin->state;
    if (!strcmp(input, "list")) {
        pthread_mutex_lock(&state->mutex);
        bool displayed = web_append(request, "Recent downloads for this authorization session (server files):\n");
        unsigned count = 0;
        for (size_t index = 0; displayed && index < WEB_DOWNLOAD_RECORDS; ++index) {
            const WebDownloadRecord *record = &state->downloads.records[index];
            if (record->session_id != request->io->session_id ||
                record->auth_generation != request->io->auth_generation) continue;
            displayed = web_append(request, "%s | %zu bytes | SHA-256 %s\n", record->filename,
                                   record->bytes, record->sha256[0] ? record->sha256 : "(disabled)");
            ++count;
        }
        if (!count) displayed = displayed && web_append(request, "(none)");
        pthread_mutex_unlock(&state->mutex);
        return displayed ? 0 : web_fail(request, "Web: download list response too small.");
    }
    bool pending = !strcmp(input, "pending"), cancel = !strcmp(input, "cancel");
    bool confirm = !strncmp(input, "confirm ", 8);
    if (!pending && !cancel && !confirm)
        return web_download_propose(request, input, false);

    bool send_to_client = confirm && strlen(input + 8) == WEB_DOWNLOAD_ID_LEN + 7 &&
                          !strcmp(input + 8 + WEB_DOWNLOAD_ID_LEN, " client");
    if (send_to_client && !client_available)
        return web_fail(request, "Web: client transfer unavailable; enable TCP/TLS on encrypted UDP or confirm for server storage.");
    pthread_mutex_lock(&state->mutex);
    WebDownloadApproval *entry = find_pending(&state->downloads, request->io, now);
    if (!entry || (confirm && (send_to_client ? strncmp(input + 8, entry->id, WEB_DOWNLOAD_ID_LEN) : strcmp(input + 8, entry->id)))) {
        pthread_mutex_unlock(&state->mutex);
        return web_fail(request, "Web: no matching unexpired approval for this session.");
    }
    if (pending) {
        bool displayed = show_preview(request, entry, false);
        pthread_mutex_unlock(&state->mutex);
        return displayed ? 0 : web_fail(request, "Web: approval response too small.");
    }
    WebDownloadApproval approval = *entry;
    memset(entry, 0, sizeof(*entry)); /* consume before releasing mutex */
    pthread_mutex_unlock(&state->mutex);
    if (cancel) return web_append(request, "Download cancelled.") ? 0 : -1;
    return perform_download(request, &approval, send_to_client);
}
