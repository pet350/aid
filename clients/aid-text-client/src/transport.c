// AID1 and plaintext connected UDP; local UNIX stream transport.
#include "transport.h"
#include "colors.h"
#include "crypto.h"

#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static int open_udp(AppContext *app)
{
    struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_DGRAM };
    struct addrinfo *addresses = NULL;
    int result = getaddrinfo(app->connection.host, app->connection.port, &hints, &addresses);
    if (result) {
        aid_color_error(app, gai_strerror(result));
        return -1;
    }
    int socket_fd = -1;
    for (struct addrinfo *address = addresses; address; address = address->ai_next) {
        socket_fd = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (socket_fd >= 0) {
            if (connect(socket_fd, address->ai_addr, address->ai_addrlen) == 0) break;
            close(socket_fd);
            socket_fd = -1;
        }
    }
    freeaddrinfo(addresses);
    return socket_fd;
}

static int open_unix(AppContext *app)
{
    struct sockaddr_un address = { .sun_family = AF_UNIX };
    if (strlen(app->connection.unix_path) >= sizeof(address.sun_path)) {
        aid_color_error(app, "UNIX socket path is too long.");
        return -1;
    }
    snprintf(address.sun_path, sizeof(address.sun_path), "%s", app->connection.unix_path);
    int socket_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (socket_fd < 0) return -1;
    if (connect(socket_fd, (struct sockaddr *)&address, sizeof(address))) {
        close(socket_fd);
        return -1;
    }
    return socket_fd;
}

int aid_connection_open(AppContext *app)
{
    ClientConnection *connection = &app->connection;
    connection->socket_fd = connection->unix_path ? open_unix(app) : open_udp(app);
    if (connection->socket_fd < 0) {
        aid_color_error(app, "Unable to open the AID connection.");
        return -1;
    }
    struct timeval timeout = { .tv_sec = connection->timeout_seconds };
    if (setsockopt(connection->socket_fd, SOL_SOCKET, SO_SNDTIMEO,
                   &timeout, sizeof(timeout))) {
        aid_color_error(app, "Unable to set socket timeout.");
        aid_connection_close(app);
        return -1;
    }
    return 0;
}

void aid_connection_close(AppContext *app)
{
    if (app->connection.socket_fd >= 0) close(app->connection.socket_fd);
    app->connection.socket_fd = -1;
    app->session.disconnected = true;
    app->session.privileged = false;
}

static int send_stream(int socket_fd, const char *payload, size_t length)
{
    while (length) {
        ssize_t count = send(socket_fd, payload, length, MSG_NOSIGNAL);
        if (count <= 0) return -1;
        payload += count;
        length -= (size_t)count;
    }
    return 0;
}

int aid_connection_send(AppContext *app, const char *request)
{
    ClientConnection *connection = &app->connection;
    if (strpbrk(request, "\r\n")) {
        aid_color_error(app, "Request contains a newline; not sent.");
        return -1;
    }
    char *encrypted_request = NULL;
    if (connection->encrypted) {
        encrypted_request = aid_transport_encrypt(request, connection->master_key);
        if (!encrypted_request) {
            aid_color_error(app, "Could not encrypt request.");
            return -1;
        }
    }
    const char *payload = encrypted_request ? encrypted_request : request;
    size_t length = strlen(payload);
    int result = 0;
    if (connection->unix_path) {
        result = send_stream(connection->socket_fd, payload, length) ||
                 send_stream(connection->socket_fd, "\n", 1) ? -1 : 0;
    } else if (length > MAX_UDP_PAYLOAD) {
        aid_color_error(app, "Request is too large for one UDP datagram.");
        free(encrypted_request);
        return -1;
    } else {
        ssize_t count = send(connection->socket_fd, payload, length, MSG_NOSIGNAL);
        result = count < 0 || (size_t)count != length ? -1 : 0;
    }
    free(encrypted_request);
    if (result) aid_color_error(app, "Unable to send AID request.");
    return result;
}

static long long milliseconds(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int wait_readable(int socket_fd, int timeout_ms)
{
    struct pollfd socket_poll = { .fd = socket_fd, .events = POLLIN };
    if (aid_stop_requested) return -1;
    return poll(&socket_poll, 1, timeout_ms);
}

char *aid_receive_response(AppContext *app)
{
    ClientConnection *connection = &app->connection;
    size_t limit = connection->unix_path ? MAX_STREAM_RESPONSE : MAX_UDP_PAYLOAD;
    char *response = malloc(limit + 2);
    if (!response) return NULL;
    size_t length = 0;
    long long deadline = milliseconds() + (long long)connection->timeout_seconds * 1000;

    for (;;) {
        long long remaining = deadline - milliseconds();
        if (remaining <= 0) goto timeout;
        // The existing UNIX protocol does not have a length prefix.
        // As in AID's Python console, delimit a reply by a short quiet period.
        int delay = (int)remaining;
        if (connection->unix_path && length && delay > 250) delay = 250;
        int ready = wait_readable(connection->socket_fd, delay);
        if (ready == 0 && connection->unix_path && length && delay == 250) break;
        if (ready == 0) goto timeout;
        if (ready < 0) goto fail;
        ssize_t count = recv(connection->socket_fd, response + length, limit + 1 - length, 0);
        if (count <= 0) {
            if (!count && connection->unix_path && length) break;
            aid_color_error(app, "AID connection closed or receive failed.");
            goto fail;
        }
        length += (size_t)count;
        if (length > limit) {
            aid_color_error(app, "AID response exceeds client limit.");
            goto fail;
        }
        if (!connection->unix_path) break;
    }
    if (memchr(response, '\0', length)) {
        aid_color_error(app, "Received an invalid response containing NUL.");
        goto fail;
    }
    response[length] = '\0';
    if (connection->encrypted) {
        char *plain = aid_transport_decrypt(response, connection->master_key);
        free(response);
        if (!plain) aid_color_error(app, "Received response was not a valid AID1 payload.");
        return plain;
    }
    return response;

timeout:
    aid_color_error(app, "Timed out waiting for AID response.");
fail:
    free(response);
    return NULL;
}

char *aid_exchange(AppContext *app, const char *request)
{
    if (aid_connection_send(app, request)) return NULL;
    return aid_receive_response(app);
}
