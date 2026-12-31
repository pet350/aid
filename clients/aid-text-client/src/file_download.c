// Verified TCP/TLS download to a private client directory; never executes files.
#include "file_download.h"
#include "auth.h"
#include "colors.h"
#include "../../../common/file_protocol.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/x509v3.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

bool aid_client_download_requested(const char *command)
{
    const char prefix[] = "/webdownload confirm ";
    size_t prefix_length = sizeof(prefix) - 1;
    if (strncmp(command, prefix, prefix_length) ||
        strlen(command + prefix_length) != 39 || strcmp(command + prefix_length + 32, " client"))
        return false;
    char id[33];
    memcpy(id, command + prefix_length, 32);
    id[32] = 0;
    return aid_file_hex(id, 32);
}

/* Walk every component without symlinks. Existing directories only; do not
 * change administrator permissions or create unexpected directory trees. */
static int open_directory(const char *path)
{
    if (!path || !*path) return -1;
    int directory = open(*path == '/' ? "/" : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    char *copy = strdup(path);
    if (directory < 0 || !copy) {
        if (directory >= 0) close(directory);
        free(copy);
        return -1;
    }
    char *save_pointer = NULL;
    for (char *component = strtok_r(copy, "/", &save_pointer); component;
         component = strtok_r(NULL, "/", &save_pointer)) {
        if (!strcmp(component, ".")) continue;
        if (!strcmp(component, "..")) { close(directory); directory = -1; break; }
        int next = openat(directory, component, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(directory);
        directory = next;
        if (directory < 0) break;
    }
    free(copy);
    struct stat status;
    if (directory >= 0 && (fstat(directory, &status) || status.st_uid != geteuid() ||
                           (status.st_mode & 0777) != 0700)) {
        close(directory);
        directory = -1;
    }
    return directory;
}

bool aid_client_download_ready(AppContext *app)
{
    if (!app->connection.encrypted || app->connection.unix_path ||
        app->connection.serial.device || !app->session.privileged) {
        aid_color_error(app, "Client downloads require privileged encrypted UDP.");
        return false;
    }
    if (!app->downloads.directory) {
        aid_color_error(app, "Set --download-dir to an existing private 0700 directory before requesting a client download.");
        return false;
    }
    int directory = open_directory(app->downloads.directory);
    if (directory < 0) {
        aid_color_error(app, "Download directory must be owned by you, mode 0700, without symlinks.");
        return false;
    }
    close(directory);
    return true;
}

static bool client_running(void *opaque)
{
    (void)opaque;
    return !aid_stop_requested;
}

static int connect_to_udp_peer(AppContext *app, AidFileStream *stream)
{
    struct sockaddr_storage peer;
    socklen_t length = sizeof(peer);
    if (getpeername(aid_client_socket_fd(app->connection.client), (struct sockaddr *)&peer, &length) ||
        peer.ss_family != AF_INET) return -1;
    int descriptor = socket(peer.ss_family, SOCK_STREAM, 0);
    if (descriptor < 0) return -1;
    if (fcntl(descriptor, F_SETFD, FD_CLOEXEC) || fcntl(descriptor, F_SETFL, O_NONBLOCK)) goto fail;
    if (connect(descriptor, (struct sockaddr *)&peer, length)) {
        if (errno != EINPROGRESS || aid_file_wait(stream, descriptor, POLLOUT)) goto fail;
        int socket_error = 0;
        socklen_t error_length = sizeof(socket_error);
        if (getsockopt(descriptor, SOL_SOCKET, SO_ERROR, &socket_error, &error_length) || socket_error)
            goto fail;
    }
    return descriptor;
fail:
    close(descriptor);
    return -1;
}

static bool set_peer_identity(SSL *tls, const char *hostname)
{
    unsigned char address[16];
    X509_VERIFY_PARAM *parameters = SSL_get0_param(tls);
    if (inet_pton(AF_INET, hostname, address) == 1 || inet_pton(AF_INET6, hostname, address) == 1)
        return X509_VERIFY_PARAM_set1_ip_asc(parameters, hostname) == 1;
    X509_VERIFY_PARAM_set_hostflags(parameters, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
    return SSL_set_tlsext_host_name(tls, hostname) == 1 &&
           X509_VERIFY_PARAM_set1_host(parameters, hostname, 0) == 1;
}

static bool write_disk(int descriptor, const unsigned char *buffer, size_t length)
{
    while (length) {
        ssize_t written = write(descriptor, buffer, length);
        if (written < 0 && errno == EINTR && !aid_stop_requested) continue;
        if (written <= 0) return false;
        buffer += written;
        length -= (size_t)written;
    }
    return true;
}

static bool receive_file(AidFileStream *stream, const AidFileMetadata *metadata, int descriptor)
{
    EVP_MD_CTX *digest = EVP_MD_CTX_new();
    bool valid = digest && EVP_DigestInit_ex(digest, EVP_sha256(), NULL) == 1;
    uint64_t remaining = metadata->size;
    unsigned char buffer[16384], hash[32];
    unsigned hash_length = 0;
    while (valid && remaining) {
        size_t count = remaining < sizeof(buffer) ? (size_t)remaining : sizeof(buffer);
        valid = !aid_file_read(stream, buffer, count) && write_disk(descriptor, buffer, count) &&
                EVP_DigestUpdate(digest, buffer, count) == 1;
        remaining -= count;
    }
    valid = valid && EVP_DigestFinal_ex(digest, hash, &hash_length) == 1 && hash_length == sizeof(hash);
    char hex[65] = {0};
    if (valid) {
        for (size_t index = 0; index < sizeof(hash); ++index)
            snprintf(hex + index * 2, 3, "%02x", hash[index]);
        valid = !CRYPTO_memcmp(hex, metadata->sha256, 64) && !fsync(descriptor);
    }
    EVP_MD_CTX_free(digest);
    return valid;
}

void aid_client_download_receive(AppContext *app, const char *offer)
{
    AidFileMetadata metadata;
    if (!aid_file_parse_offer(offer, &metadata)) {
        aid_color_error(app, "Invalid file offer; no connection made.");
        return;
    }
    int directory = open_directory(app->downloads.directory);
    int socket_fd = -1, file_fd = -1;
    bool created = false, saved = false;
    char partial[96] = {0};
    const char *error = "TCP/TLS download failed; server copy remains available.";
    SSL_CTX *tls_context = SSL_CTX_new(TLS_client_method());
    AidFileStream stream = {.deadline_ms = aid_file_now() + (uint64_t)app->connection.timeout_seconds * 1000,
                            .keep_running = client_running};
    if (directory < 0 || !tls_context) goto done;
    SSL_CTX_set_verify(tls_context, SSL_VERIFY_PEER, NULL);
    if (!SSL_CTX_set_min_proto_version(tls_context, TLS1_2_VERSION) ||
        (app->downloads.ca_file ? SSL_CTX_load_verify_locations(tls_context, app->downloads.ca_file, NULL) :
                                  SSL_CTX_set_default_verify_paths(tls_context)) != 1) {
        error = "Cannot load TLS certificate trust; server copy remains available.";
        goto done;
    }
    stream.tls = SSL_new(tls_context);
    if (!stream.tls || !set_peer_identity(stream.tls, app->connection.host)) goto done;
    socket_fd = connect_to_udp_peer(app, &stream);
    if (socket_fd < 0 || !SSL_set_fd(stream.tls, socket_fd) || aid_file_handshake(&stream, false) ||
        SSL_get_verify_result(stream.tls) != X509_V_OK) {
        error = "TCP/TLS connection or certificate verification failed; server copy remains available.";
        goto done;
    }
    if (aid_file_write(&stream, metadata.token, AID_FILE_TOKEN_LEN) ||
        aid_file_write(&stream, "\n", 1)) goto done;
    char header[AID_FILE_LINE_MAX];
    if (aid_file_read_line(&stream, header, sizeof(header)) || strcmp(header, offer)) {
        error = "TLS file metadata does not match offer.";
        goto done;
    }
    OPENSSL_cleanse(header, sizeof(header));
    snprintf(partial, sizeof(partial), ".aid-download-%.*s.part", 32, metadata.token);
    file_fd = openat(directory, partial, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (file_fd < 0) { error = "Cannot create exclusive partial file."; goto done; }
    created = true;
    if (!receive_file(&stream, &metadata, file_fd)) { error = "Download incomplete or SHA-256 mismatch."; goto done; }
    int close_result = close(file_fd);
    file_fd = -1;
    if (close_result || linkat(directory, partial, directory, metadata.filename, 0)) {
        error = "Cannot publish download (existing file is never overwritten).";
        goto done;
    }
    saved = true;
    if (unlinkat(directory, partial, 0)) aid_color_error(app, "Warning: partial file cleanup failed.");
    else created = false;
    if (fsync(directory)) aid_color_error(app, "Warning: directory sync failed.");
    if (aid_file_write(&stream, "OK\n", 3)) aid_color_error(app, "File verified, but server acknowledgement failed.");
    char message[512];
    snprintf(message, sizeof(message), "Download saved locally: %s/%s\nBytes: %llu\nSHA-256: %s\nUntrusted file; inspect before using.",
             app->downloads.directory, metadata.filename, (unsigned long long)metadata.size, metadata.sha256);
    aid_display_response(app, message, false);
done:
    if (file_fd >= 0) close(file_fd);
    if (created) unlinkat(directory, partial, 0);
    if (directory >= 0) close(directory);
    if (stream.tls) { SSL_shutdown(stream.tls); SSL_free(stream.tls); }
    if (socket_fd >= 0) close(socket_fd);
    SSL_CTX_free(tls_context);
    OPENSSL_cleanse(&metadata, sizeof(metadata));
    if (!saved) aid_color_error(app, error);
}
