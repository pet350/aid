// AID temporary TCP/TLS file transfer service. No plugin owns TCP sockets.
#include "file_transfer.h"
#include "logging.h"
#include <errno.h>
#include <fcntl.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define OFFER_LIFETIME_MS 60000
#define HANDSHAKE_TIMEOUT_MS 5000
#define TRANSFER_TIMEOUT_MS 120000

static bool enabled_env(const char *name)
{
    const char *value = getenv(name);
    return value && (!strcmp(value, "1") || !strcasecmp(value, "yes") || !strcasecmp(value, "true"));
}

static bool daemon_running(void *opaque)
{
    DaemonContext *daemon_context = opaque;
    return atomic_load(&daemon_context->transfers.running) &&
           atomic_load(&daemon_context->runtime.running);
}

static bool session_authorized(DaemonContext *daemon_context, const AidFileOffer *offer)
{
    bool authorized = false;
    pthread_mutex_lock(&daemon_context->sessions.mutex);
    for (size_t index = 0; index < AID_MAX_SESSIONS; ++index) {
        AidSession *session = &daemon_context->sessions.entries[index];
        pthread_mutex_lock(&session->mutex);
        if (session->active && !session->stopping && session->session_id == offer->session_id &&
            session->auth.generation == offer->auth_generation &&
            session->privilege_level == AID_PRIVILEGE_ENABLE &&
            session->listener_index == offer->listener_index)
            authorized = true;
        pthread_mutex_unlock(&session->mutex);
        if (authorized) break;
    }
    pthread_mutex_unlock(&daemon_context->sessions.mutex);
    return authorized && daemon_running(daemon_context);
}

static bool listener_address(DaemonContext *daemon_context, int listener_index,
                             struct sockaddr_in *address)
{
    bool valid = false;
    pthread_mutex_lock(&daemon_context->listeners.mutex);
    if (listener_index >= 0 && listener_index < daemon_context->listeners.count) {
        const AidListener *listener = &daemon_context->listeners.entries[listener_index];
        socklen_t length = sizeof(*address);
        valid = listener->type == AID_IO_UDP && listener->enabled && listener->opened &&
                listener->encryption_enabled && listener->fd >= 0 &&
                !getsockname(listener->fd, (struct sockaddr *)address, &length) &&
                address->sin_family == AF_INET && address->sin_port;
    }
    pthread_mutex_unlock(&daemon_context->listeners.mutex);
    return valid;
}

static bool snapshot_offer(AidFileOfferContext *context, AidFileOffer *offer,
                           struct sockaddr_in *address)
{
    if (!context || !context->session || !daemon_running(context->daemon_context)) return false;
    AidSession *session = context->session;
    pthread_mutex_lock(&session->mutex);
    bool valid = session->active && !session->stopping && session->transport_type == AID_IO_UDP &&
                 session->privilege_level == AID_PRIVILEGE_ENABLE &&
                 context->auth_generation && session->auth.generation == context->auth_generation &&
                 session->udp_peer.ss_family == AF_INET;
    if (valid) {
        offer->session_id = session->session_id;
        offer->auth_generation = session->auth.generation;
        offer->listener_index = session->listener_index;
        struct sockaddr_in peer;
        memcpy(&peer, &session->udp_peer, sizeof(peer));
        offer->peer_address = peer.sin_addr;
    }
    pthread_mutex_unlock(&session->mutex);
    return valid && listener_address(context->daemon_context, offer->listener_index, address);
}

bool aid_file_transfer_available(AidFileOfferContext *context)
{
    AidFileOffer offer = {0};
    struct sockaddr_in address;
    return snapshot_offer(context, &offer, &address);
}

/* All registry access here is protected by transfers.mutex. No TLS, disk I/O,
 * session locks or listener locks are taken while this mutex is held. */
static void remove_offer(AidFileOffer *offer)
{
    close(offer->file_fd);
    OPENSSL_cleanse(offer, sizeof(*offer));
}

static bool pending_on_listener(AidFileTransferContext *transfers, size_t listener_index)
{
    for (size_t offer_index = 0; offer_index < AID_FILE_TRANSFER_OFFERS; ++offer_index)
        if (transfers->offers[offer_index].pending &&
            transfers->offers[offer_index].listener_index == (int)listener_index) return true;
    return false;
}

static void reap_locked(AidFileTransferContext *transfers)
{
    uint64_t now = aid_file_now();
    for (size_t index = 0; index < AID_FILE_TRANSFER_OFFERS; ++index)
        if (transfers->offers[index].pending && now >= transfers->offers[index].expires_ms)
            remove_offer(&transfers->offers[index]);
    for (size_t index = 0; index < AID_MAX_LISTENERS; ++index) {
        AidFileListener *listener = &transfers->listeners[index];
        if (listener->socket_fd >= 0 && !listener->active_connections &&
            !pending_on_listener(transfers, index)) {
            close(listener->socket_fd);
            listener->socket_fd = -1;
        }
    }
}

static int open_listener(const struct sockaddr_in *address)
{
    int socket_fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (socket_fd < 0) return -1;
    int reuse = 1;
    if (setsockopt(socket_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) ||
        bind(socket_fd, (const struct sockaddr *)address, sizeof(*address)) ||
        listen(socket_fd, AID_FILE_TRANSFER_WORKERS)) {
        close(socket_fd);
        return -1;
    }
    return socket_fd;
}

int aid_file_transfer_offer(void *opaque, int file_fd, const char *filename, uint64_t size,
                            const char *sha256, char *response, size_t capacity)
{
    AidFileOfferContext *context = opaque;
    AidFileOffer offer = {0};
    struct sockaddr_in address;
    struct stat status;
    int descriptor_flags = fcntl(file_fd, F_GETFL);
    if (!snapshot_offer(context, &offer, &address) || !aid_file_name(filename) ||
        !aid_file_hex(sha256, AID_FILE_HASH_LEN) || size > AID_FILE_MAX_BYTES ||
        fstat(file_fd, &status) || !S_ISREG(status.st_mode) || status.st_uid != geteuid() ||
        (status.st_mode & 077) || status.st_size < 0 || (uint64_t)status.st_size != size ||
        descriptor_flags < 0 || (descriptor_flags & O_ACCMODE) != O_RDONLY) return -1;
    unsigned char random_token[32];
    if (RAND_bytes(random_token, sizeof(random_token)) != 1) return -1;
    for (size_t index = 0; index < sizeof(random_token); ++index)
        snprintf(offer.metadata.token + index * 2, 3, "%02x", random_token[index]);
    OPENSSL_cleanse(random_token, sizeof(random_token));
    memcpy(offer.metadata.sha256, sha256, AID_FILE_HASH_LEN + 1);
    strcpy(offer.metadata.filename, filename);
    offer.metadata.size = size;
    char offer_line[AID_FILE_LINE_MAX];
    int line_length = aid_file_format_offer(offer_line, sizeof(offer_line), &offer.metadata);
    if (line_length < 0 || (size_t)line_length >= capacity) return -1;
    offer.file_fd = fcntl(file_fd, F_DUPFD_CLOEXEC, 0);
    if (offer.file_fd < 0) return -1;
    offer.expires_ms = aid_file_now() + OFFER_LIFETIME_MS;
    offer.pending = true;

    AidFileTransferContext *transfers = &context->daemon_context->transfers;
    pthread_mutex_lock(&transfers->mutex);
    reap_locked(transfers);
    AidFileOffer *slot = NULL;
    for (size_t index = 0; index < AID_FILE_TRANSFER_OFFERS; ++index) {
        if (!transfers->offers[index].pending && !slot) slot = &transfers->offers[index];
        if (transfers->offers[index].pending &&
            transfers->offers[index].session_id == offer.session_id) {
            slot = NULL; // One outstanding offer per session.
            break;
        }
    }
    AidFileListener *listener = &transfers->listeners[offer.listener_index];
    bool accepted = false;
    if (slot && atomic_load(&transfers->running)) {
        if (listener->socket_fd < 0) {
            listener->socket_fd = open_listener(&address);
            listener->address = address;
        }
        if (listener->socket_fd >= 0 && listener->address.sin_port == address.sin_port &&
            listener->address.sin_addr.s_addr == address.sin_addr.s_addr) {
            *slot = offer;
            accepted = true;
        }
    }
    pthread_mutex_unlock(&transfers->mutex);
    if (!accepted) {
        close(offer.file_fd);
    } else {
        memcpy(response, offer_line, (size_t)line_length + 1);
        AID_INFO(context->daemon_context, "FILE", "session=%llu offer ready TCP port=%u bytes=%llu",
                 (unsigned long long)offer.session_id, ntohs(address.sin_port), (unsigned long long)size);
    }
    OPENSSL_cleanse(offer_line, sizeof(offer_line));
    OPENSSL_cleanse(&offer, sizeof(offer));
    return accepted ? 0 : -1;
}

typedef struct {
    DaemonContext *daemon_context;
    int socket_fd, listener_index;
    struct in_addr peer_address;
    AidFileOffer offer;
} AidFileConnection;

static bool claim_offer(AidFileConnection *connection, const char *token)
{
    AidFileTransferContext *transfers = &connection->daemon_context->transfers;
    bool found = false;
    pthread_mutex_lock(&transfers->mutex);
    reap_locked(transfers);
    for (size_t index = 0; index < AID_FILE_TRANSFER_OFFERS; ++index) {
        AidFileOffer *offer = &transfers->offers[index];
        if (offer->pending && offer->listener_index == connection->listener_index &&
            offer->peer_address.s_addr == connection->peer_address.s_addr &&
            !CRYPTO_memcmp(offer->metadata.token, token, AID_FILE_TOKEN_LEN)) {
            connection->offer = *offer;
            OPENSSL_cleanse(offer, sizeof(*offer)); // Move descriptor; token is now spent.
            found = true;
            break;
        }
    }
    pthread_mutex_unlock(&transfers->mutex);
    return found;
}

static bool connection_authorized(void *opaque)
{
    AidFileConnection *connection = opaque;
    struct sockaddr_in address;
    return session_authorized(connection->daemon_context, &connection->offer) &&
           listener_address(connection->daemon_context, connection->listener_index, &address);
}

static bool send_file(AidFileConnection *connection, AidFileStream *stream)
{
    char header[AID_FILE_LINE_MAX];
    int length = aid_file_format_offer(header, sizeof(header), &connection->offer.metadata);
    if (length < 0 || aid_file_write(stream, header, (size_t)length) ||
        aid_file_write(stream, "\n", 1)) return false;
    unsigned char buffer[16384];
    uint64_t remaining = connection->offer.metadata.size;
    off_t offset = 0;
    while (remaining) {
        size_t count = remaining < sizeof(buffer) ? (size_t)remaining : sizeof(buffer);
        ssize_t received = pread(connection->offer.file_fd, buffer, count, offset);
        if (received < 0 && errno == EINTR) continue;
        if (received <= 0 || aid_file_write(stream, buffer, (size_t)received)) return false;
        offset += received;
        remaining -= (size_t)received;
    }
    char acknowledgement[8];
    return !aid_file_read_line(stream, acknowledgement, sizeof(acknowledgement)) &&
           !strcmp(acknowledgement, "OK");
}

static void serve_connection(AidFileConnection *connection)
{
    DaemonContext *daemon_context = connection->daemon_context;
    AidFileStream stream = {.tls = SSL_new(daemon_context->transfers.tls_context),
                            .deadline_ms = aid_file_now() + HANDSHAKE_TIMEOUT_MS,
                            .keep_running = daemon_running, .context = daemon_context};
    char token[AID_FILE_TOKEN_LEN + 2] = {0};
    if (stream.tls && SSL_set_fd(stream.tls, connection->socket_fd) &&
        !aid_file_handshake(&stream, true) && !aid_file_read_line(&stream, token, sizeof(token)) &&
        aid_file_hex(token, AID_FILE_TOKEN_LEN) && claim_offer(connection, token)) {
        stream.deadline_ms = aid_file_now() + TRANSFER_TIMEOUT_MS;
        stream.keep_running = connection_authorized;
        stream.context = connection;
        bool sent = connection_authorized(connection) && send_file(connection, &stream);
        AID_INFO(daemon_context, "FILE", "session=%llu transfer=%s bytes=%llu",
                 (unsigned long long)connection->offer.session_id, sent ? "acknowledged" : "failed",
                 (unsigned long long)connection->offer.metadata.size);
        remove_offer(&connection->offer);
    }
    OPENSSL_cleanse(token, sizeof(token));
    if (stream.tls) { SSL_shutdown(stream.tls); SSL_free(stream.tls); }
    close(connection->socket_fd);
    pthread_mutex_lock(&daemon_context->transfers.mutex);
    daemon_context->transfers.listeners[connection->listener_index].active_connections--;
    reap_locked(&daemon_context->transfers);
    pthread_mutex_unlock(&daemon_context->transfers.mutex);
}

static bool accept_connection(DaemonContext *daemon_context, AidFileConnection *connection)
{
    AidFileTransferContext *transfers = &daemon_context->transfers;
    bool accepted = false;
    pthread_mutex_lock(&transfers->mutex);
    reap_locked(transfers);
    for (size_t index = 0; index < AID_MAX_LISTENERS; ++index) {
        AidFileListener *listener = &transfers->listeners[index];
        if (listener->socket_fd < 0 || !pending_on_listener(transfers, index)) continue;
        struct sockaddr_in peer;
        socklen_t length = sizeof(peer);
        int client = accept4(listener->socket_fd, (struct sockaddr *)&peer, &length,
                             SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (client < 0) continue;
        bool expected_peer = false;
        for (size_t offer_index = 0; offer_index < AID_FILE_TRANSFER_OFFERS; ++offer_index) {
            AidFileOffer *offer = &transfers->offers[offer_index];
            if (offer->pending && offer->listener_index == (int)index &&
                offer->peer_address.s_addr == peer.sin_addr.s_addr) expected_peer = true;
        }
        if (!expected_peer) { close(client); continue; }
        listener->active_connections++;
        connection->daemon_context = daemon_context;
        connection->listener_index = (int)index;
        connection->socket_fd = client;
        connection->peer_address = peer.sin_addr;
        accepted = true;
        break;
    }
    pthread_mutex_unlock(&transfers->mutex);
    return accepted;
}

static void *transfer_worker(void *opaque)
{
    DaemonContext *daemon_context = opaque;
    while (daemon_running(daemon_context)) {
        AidFileConnection connection = {0};
        if (accept_connection(daemon_context, &connection)) serve_connection(&connection);
        else {
            struct timespec delay = {.tv_nsec = 100000000};
            nanosleep(&delay, NULL);
        }
    }
    return NULL;
}

/* A service cannot ask an interactive terminal for a PEM passphrase.
 * Reject encrypted keys rather than blocking daemon startup. */
static int reject_key_password(char *buffer, int size, int writing, void *context)
{
    (void)buffer;
    (void)size;
    (void)writing;
    (void)context;
    return 0;
}

static int transfer_start_failed(DaemonContext *daemon_context, const char *reason)
{
    aid_file_transfer_stop(daemon_context);
    ERR_clear_error();
    /* Do not populate the daemon's fatal error slot or log key material. */
    AID_ERROR(daemon_context, "FILE", "%s", reason);
    return -1;
}

int aid_file_transfer_start(DaemonContext *daemon_context)
{
    if (!enabled_env("AID_FILE_TRANSFER_ENABLED")) return 0;
    if (!enabled_env("AID_FILE_TRANSFER_ALLOW_LEGACY_UDP"))
        return transfer_start_failed(daemon_context,
            "file transfer requires explicit AID_FILE_TRANSFER_ALLOW_LEGACY_UDP opt-in");
    AidFileTransferContext *transfers = &daemon_context->transfers;
    const char *certificate = getenv("AID_FILE_TRANSFER_CERT");
    const char *private_key = getenv("AID_FILE_TRANSFER_KEY");
    if (!certificate || !*certificate || !private_key || !*private_key)
        return transfer_start_failed(daemon_context,
            "set both AID_FILE_TRANSFER_CERT and AID_FILE_TRANSFER_KEY");
    transfers->tls_context = SSL_CTX_new(TLS_server_method());
    if (!transfers->tls_context ||
        !SSL_CTX_set_min_proto_version(transfers->tls_context, TLS1_2_VERSION))
        return transfer_start_failed(daemon_context, "cannot initialize TLS 1.2+ context");
    SSL_CTX_set_default_passwd_cb(transfers->tls_context, reject_key_password);
    if (SSL_CTX_use_certificate_chain_file(transfers->tls_context, certificate) != 1)
        return transfer_start_failed(daemon_context,
            "cannot load TLS certificate chain (check AID_FILE_TRANSFER_CERT)");
    if (SSL_CTX_use_PrivateKey_file(transfers->tls_context, private_key, SSL_FILETYPE_PEM) != 1)
        return transfer_start_failed(daemon_context,
            "cannot load TLS private key (check AID_FILE_TRANSFER_KEY; key must be unencrypted and match certificate)");
    if (SSL_CTX_check_private_key(transfers->tls_context) != 1)
        return transfer_start_failed(daemon_context, "TLS private key does not match certificate");
    SSL_CTX_set_session_cache_mode(transfers->tls_context, SSL_SESS_CACHE_OFF);
    SSL_CTX_set_options(transfers->tls_context, SSL_OP_NO_TICKET);
    atomic_store(&transfers->running, true);
    for (size_t index = 0; index < AID_FILE_TRANSFER_WORKERS; ++index) {
        if (pthread_create(&transfers->workers[index], NULL, transfer_worker, daemon_context))
            return transfer_start_failed(daemon_context, "cannot start file transfer worker");
        transfers->worker_count++;
    }
    AID_WARN(daemon_context, "FILE", "temporary TLS transfer enabled; legacy AID1 control requires an independently protected network");
    return 0;
}

void aid_file_transfer_stop(DaemonContext *daemon_context)
{
    AidFileTransferContext *transfers = &daemon_context->transfers;
    atomic_store(&transfers->running, false);
    for (size_t index = 0; index < transfers->worker_count; ++index)
        pthread_join(transfers->workers[index], NULL);
    transfers->worker_count = 0;
    pthread_mutex_lock(&transfers->mutex);
    for (size_t index = 0; index < AID_FILE_TRANSFER_OFFERS; ++index)
        if (transfers->offers[index].pending) remove_offer(&transfers->offers[index]);
    for (size_t index = 0; index < AID_MAX_LISTENERS; ++index) {
        if (transfers->listeners[index].socket_fd >= 0)
            close(transfers->listeners[index].socket_fd);
        transfers->listeners[index].socket_fd = -1;
    }
    pthread_mutex_unlock(&transfers->mutex);
    SSL_CTX_free(transfers->tls_context);
    transfers->tls_context = NULL;
}
