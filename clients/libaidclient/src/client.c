// Part of AID the Artificial Intelligence Daemon
// libaidclient - connected UDP, UNIX and serial client transport
// By: Peter Talbott
// Assisted by: OpenAI
// 12/2026

#include "aid_client.h"
#include "crypto.h"
#include "serial.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <openssl/crypto.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#ifndef AID_CLIENT_VERSION
#define AID_CLIENT_VERSION "development"
#endif

struct AidClient {
    struct {
        AidClientTransport transport;
        char *host, *port, *unix_path, *master_key, *serial_device;
        AidSerialSettings serial;
        int timeout_seconds;
        AidClientCancelled cancelled;
        void *userdata;
    } config;
    struct {
        int socket_fd;
        struct termios saved_terminal;
        char error[256];
    } runtime;
};

static int serial_transport(AidClientTransport transport)
{
    return transport == AID_CLIENT_SERIAL_PLAIN || transport == AID_CLIENT_SERIAL_AID1;
}

static int encrypted_transport(AidClientTransport transport)
{
    return transport == AID_CLIENT_UDP_AID1 || transport == AID_CLIENT_SERIAL_AID1;
}

static int fail(AidClient *client, const char *message)
{
    if (client) snprintf(client->runtime.error, sizeof(client->runtime.error), "%s", message);
    return -1;
}

void aid_client_options_init(AidClientOptions *options)
{
    if (!options) return;
    *options = (AidClientOptions){
        .struct_size = sizeof(*options), .transport = AID_CLIENT_UDP_AID1,
        .host = "127.0.0.1", .port = "5555", .timeout_seconds = 60
    };
}

const char *aid_client_version(void)
{
    return AID_CLIENT_VERSION;
}

AidClient *aid_client_create(const AidClientOptions *options)
{
    if (!options || options->struct_size < sizeof(*options) ||
        options->timeout_seconds < 1 || options->timeout_seconds > 3600 ||
        (options->transport != AID_CLIENT_UDP_PLAIN &&
         options->transport != AID_CLIENT_UDP_AID1 &&
         options->transport != AID_CLIENT_UNIX)) return NULL;
    if (options->transport == AID_CLIENT_UNIX) {
        if (!options->unix_path || !*options->unix_path ||
            strlen(options->unix_path) >= sizeof(((struct sockaddr_un *)0)->sun_path)) return NULL;
    } else if (!options->host || !*options->host || !options->port || !*options->port ||
               (options->transport == AID_CLIENT_UDP_AID1 &&
                (!options->master_key || !*options->master_key))) return NULL;

    AidClient *client = calloc(1, sizeof(*client));
    if (!client) return NULL;
    client->runtime.socket_fd = -1;
    client->config.transport = options->transport;
    client->config.timeout_seconds = options->timeout_seconds;
    client->config.cancelled = options->cancelled;
    client->config.userdata = options->userdata;
    if (options->transport == AID_CLIENT_UNIX) {
        client->config.unix_path = strdup(options->unix_path);
        if (!client->config.unix_path) goto failure;
    } else {
        client->config.host = strdup(options->host);
        client->config.port = strdup(options->port);
        if (!client->config.host || !client->config.port) goto failure;
        if (options->transport == AID_CLIENT_UDP_AID1) {
            client->config.master_key = strdup(options->master_key);
            if (!client->config.master_key) goto failure;
        }
    }
    return client;
failure:
    aid_client_destroy(client);
    return NULL;
}

void aid_client_serial_options_init(AidClientSerialOptions *options)
{
    if (!options) return;
    *options = (AidClientSerialOptions){
        .struct_size = sizeof(*options), .transport = AID_CLIENT_SERIAL_AID1,
        .baud = 115200, .data_bits = 8, .stop_bits = 1, .parity = 'N',
        .timeout_seconds = 60
    };
}

AidClient *aid_client_create_serial(const AidClientSerialOptions *options)
{
    if (!options || options->struct_size < sizeof(*options) ||
        !serial_transport(options->transport) || !options->device || !*options->device ||
        options->timeout_seconds < 1 || options->timeout_seconds > 3600 ||
        (encrypted_transport(options->transport) &&
         (!options->master_key || !*options->master_key))) return NULL;

    AidSerialSettings settings = {
        .baud = options->baud, .data_bits = options->data_bits,
        .stop_bits = options->stop_bits, .parity = options->parity
    };
    if (!aid_serial_valid(&settings)) return NULL;

    AidClient *client = calloc(1, sizeof(*client));
    if (!client) return NULL;
    client->runtime.socket_fd = -1;
    client->config.transport = options->transport;
    client->config.timeout_seconds = options->timeout_seconds;
    client->config.cancelled = options->cancelled;
    client->config.userdata = options->userdata;
    client->config.serial = settings;
    client->config.serial_device = strdup(options->device);
    if (encrypted_transport(options->transport))
        client->config.master_key = strdup(options->master_key);
    if (!client->config.serial_device ||
        (encrypted_transport(options->transport) && !client->config.master_key)) {
        aid_client_destroy(client);
        return NULL;
    }
    return client;
}

void aid_client_disconnect(AidClient *client)
{
    if (!client) return;
    if (client->runtime.socket_fd >= 0) {
        if (serial_transport(client->config.transport))
            aid_serial_close(client->runtime.socket_fd, &client->runtime.saved_terminal);
        else close(client->runtime.socket_fd);
    }
    client->runtime.socket_fd = -1;
}

void aid_client_destroy(AidClient *client)
{
    if (!client) return;
    aid_client_disconnect(client);
    if (client->config.master_key)
        OPENSSL_cleanse(client->config.master_key, strlen(client->config.master_key));
    free(client->config.master_key);
    free(client->config.host);
    free(client->config.port);
    free(client->config.unix_path);
    free(client->config.serial_device);
    free(client);
}

const char *aid_client_last_error(const AidClient *client)
{
    return client ? client->runtime.error : "Invalid AID client.";
}

int aid_client_socket_fd(const AidClient *client)
{
    return client ? client->runtime.socket_fd : -1;
}

static int create_socket(int family, int type, int protocol)
{
    int descriptor = socket(family, type, protocol);
    if (descriptor >= 0 && fcntl(descriptor, F_SETFD, FD_CLOEXEC) < 0) {
        close(descriptor);
        return -1;
    }
    return descriptor;
}

static int open_udp(AidClient *client)
{
    struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_DGRAM };
    struct addrinfo *addresses = NULL;
    int result = getaddrinfo(client->config.host, client->config.port, &hints, &addresses);
    if (result) return fail(client, gai_strerror(result));
    int descriptor = -1;
    for (struct addrinfo *address = addresses; address; address = address->ai_next) {
        descriptor = create_socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (descriptor < 0) continue;
        if (connect(descriptor, address->ai_addr, address->ai_addrlen) == 0) break;
        close(descriptor);
        descriptor = -1;
    }
    freeaddrinfo(addresses);
    return descriptor;
}

static int open_unix(AidClient *client)
{
    struct sockaddr_un address = { .sun_family = AF_UNIX };
    snprintf(address.sun_path, sizeof(address.sun_path), "%s", client->config.unix_path);
    int descriptor = create_socket(AF_UNIX, SOCK_STREAM, 0);
    if (descriptor < 0) return -1;
    if (connect(descriptor, (struct sockaddr *)&address, sizeof(address))) {
        close(descriptor);
        return -1;
    }
    return descriptor;
}

int aid_client_connect(AidClient *client)
{
    if (!client) return -1;
    client->runtime.error[0] = '\0';
    if (client->runtime.socket_fd >= 0) return fail(client, "AID connection is already open.");
    if (serial_transport(client->config.transport)) {
        client->runtime.socket_fd = aid_serial_open(client->config.serial_device,
            &client->config.serial, &client->runtime.saved_terminal);
        return client->runtime.socket_fd >= 0 ? 0 :
            fail(client, "Unable to open/configure serial device (check permissions, settings or other users).");
    }
    client->runtime.socket_fd = client->config.transport == AID_CLIENT_UNIX
        ? open_unix(client) : open_udp(client);
    if (client->runtime.socket_fd < 0) {
        if (!client->runtime.error[0]) fail(client, "Unable to open the AID connection.");
        return -1;
    }
    struct timeval timeout = { .tv_sec = client->config.timeout_seconds };
    if (setsockopt(client->runtime.socket_fd, SOL_SOCKET, SO_SNDTIMEO,
                   &timeout, sizeof(timeout))) {
        aid_client_disconnect(client);
        return fail(client, "Unable to set socket timeout.");
    }
    return 0;
}

static int send_stream(int descriptor, const char *payload, size_t length)
{
    while (length) {
        ssize_t count = send(descriptor, payload, length, MSG_NOSIGNAL);
        if (count <= 0) return -1;
        payload += count;
        length -= (size_t)count;
    }
    return 0;
}

int aid_client_send(AidClient *client, const char *request)
{
    if (!client) return -1;
    client->runtime.error[0] = '\0';
    if (client->runtime.socket_fd < 0) return fail(client, "AID connection is not open.");
    if (!request) return fail(client, "Invalid AID request.");
    size_t length = strnlen(request, AID_CLIENT_MAX_REQUEST + 1U);
    if (length > AID_CLIENT_MAX_REQUEST) return fail(client, "Request exceeds client limit.");
    if (strpbrk(request, "\r\n")) return fail(client, "Request contains a newline; not sent.");
    int serial = serial_transport(client->config.transport);
    if (serial && (length == 0 || length > AID_CLIENT_MAX_SERIAL_REQUEST))
        return fail(client, "Empty or oversized serial request.");
    if (!serial && client->config.transport != AID_CLIENT_UNIX) {
        size_t wire_length = client->config.transport == AID_CLIENT_UDP_AID1
            ? 5 + 2 * (32 + (length / 16 + 1) * 16) : length;
        if (wire_length > AID_CLIENT_MAX_UDP_PAYLOAD)
            return fail(client, "Request is too large for one UDP datagram.");
    }
    char *encrypted_request = NULL;
    if (encrypted_transport(client->config.transport)) {
        encrypted_request = aid_transport_encrypt(request, client->config.master_key);
        if (!encrypted_request) return fail(client, "Could not encrypt request.");
    }
    const char *payload = encrypted_request ? encrypted_request : request;
    length = strlen(payload);
    int result;
    if (serial) {
        result = aid_serial_send(client->runtime.socket_fd, payload, length,
            client->config.timeout_seconds, client->config.cancelled, client->config.userdata);
    } else if (client->config.transport == AID_CLIENT_UNIX) {
        result = send_stream(client->runtime.socket_fd, payload, length) ||
                 send_stream(client->runtime.socket_fd, "\n", 1) ? -1 : 0;
    } else {
        ssize_t count = send(client->runtime.socket_fd, payload, length, MSG_NOSIGNAL);
        result = count < 0 || (size_t)count != length ? -1 : 0;
    }
    free(encrypted_request);
    if (serial && result == AID_SERIAL_CANCELLED)
        return fail(client, "AID serial send cancelled.");
    if (serial && result == AID_SERIAL_TIMEOUT)
        return fail(client, "Timed out sending AID serial request.");
    return result ? fail(client, "Unable to send AID request.") : 0;
}

static long long milliseconds(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return -1;
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* Keep the existing UNIX quiet-period framing; check cancellation at least
 * every 100 ms without treating intermediate poll timeouts as frame ends. */
char *aid_client_receive(AidClient *client)
{
    if (!client) return NULL;
    client->runtime.error[0] = '\0';
    if (client->runtime.socket_fd < 0) {
        fail(client, "AID connection is not open.");
        return NULL;
    }
    int serial = serial_transport(client->config.transport);
    int serial_aid1 = client->config.transport == AID_CLIENT_SERIAL_AID1;
    int stream = serial || client->config.transport == AID_CLIENT_UNIX;
    size_t limit = stream ? AID_CLIENT_MAX_STREAM_RESPONSE : AID_CLIENT_MAX_UDP_PAYLOAD;
    if (serial_aid1) limit = 5 + 2 * (32 + (limit / 16 + 1) * 16);
    char *response = malloc(limit + 2);
    if (!response) {
        fail(client, "Unable to allocate response buffer.");
        return NULL;
    }
    size_t length = 0;
    long long now = milliseconds();
    if (now < 0) goto clock_error;
    long long deadline = now + (long long)client->config.timeout_seconds * 1000;
    long long quiet_until = deadline;
    for (;;) {
        if (client->config.cancelled && client->config.cancelled(client->config.userdata)) {
            fail(client, "AID response wait cancelled.");
            goto failure;
        }
        now = milliseconds();
        if (now < 0) goto clock_error;
        if (stream && length && quiet_until < deadline && now >= quiet_until) break;
        if (now >= deadline) {
            fail(client, "Timed out waiting for AID response.");
            goto failure;
        }
        long long remaining = (quiet_until < deadline ? quiet_until : deadline) - now;
        int delay = remaining > 100 ? 100 : (int)remaining;
        struct pollfd socket_poll = { .fd = client->runtime.socket_fd, .events = POLLIN };
        int ready = poll(&socket_poll, 1, delay);
        if (ready == 0 || (ready < 0 && errno == EINTR)) continue;
        if (ready < 0) {
            fail(client, "Unable to wait for AID response.");
            goto failure;
        }
        if (serial && (socket_poll.revents & (POLLERR | POLLHUP | POLLNVAL))) {
            fail(client, "AID serial device disconnected.");
            goto failure;
        }
        ssize_t count = serial
            ? read(client->runtime.socket_fd, response + length, limit + 1 - length)
            : recv(client->runtime.socket_fd, response + length, limit + 1 - length, 0);
        if (count <= 0) {
            if (!count && stream && !serial && length) break;
            if (serial && count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
            if (count < 0 && errno == EINTR) continue;
            fail(client, "AID connection closed or receive failed.");
            goto failure;
        }
        length += (size_t)count;
        if (serial_aid1) {
            /* Ciphertext is hex ASCII with no embedded newline. Unlike a
             * plaintext multiline reply, a frame must end explicitly. */
            char *end = memchr(response + length - (size_t)count, '\n', (size_t)count);
            if (end) {
                if (end != response + length - 1) {
                    fail(client, "Unexpected extra data after AID1 serial frame.");
                    goto failure;
                }
                --length;
                break;
            }
        }
        if (length > limit) {
            fail(client, "AID response exceeds client limit.");
            goto failure;
        }
        if (!stream) break;
        now = milliseconds();
        if (now < 0) goto clock_error;
        if (!serial_aid1) quiet_until = now + 250;
    }
    if (serial && !serial_aid1 && (!length || response[length - 1] != '\n')) {
        fail(client, "Incomplete plaintext serial reply; reset listener before retrying.");
        goto failure;
    }
    if (memchr(response, '\0', length)) {
        fail(client, "Received an invalid response containing NUL.");
        goto failure;
    }
    response[length] = '\0';
    if (encrypted_transport(client->config.transport)) {
        char *plain = aid_transport_decrypt(response, client->config.master_key);
        free(response);
        if (!plain) fail(client, "Received response was not a valid AID1 payload.");
        else if (serial_aid1 && strlen(plain) > AID_CLIENT_MAX_STREAM_RESPONSE) {
            aid_client_free_response(plain);
            fail(client, "AID response exceeds client limit.");
            plain = NULL;
        }
        return plain;
    }
    return response;

clock_error:
    fail(client, "Unable to read monotonic clock.");
failure:
    OPENSSL_cleanse(response, length);
    free(response);
    return NULL;
}

char *aid_client_exchange(AidClient *client, const char *request)
{
    return aid_client_send(client, request) ? NULL : aid_client_receive(client);
}

void aid_client_free_response(char *response)
{
    if (response) {
        OPENSSL_cleanse(response, strlen(response));
        free(response);
    }
}
