/* Bounded UDP/TCP DNS transport. The resolver list is local configuration,
 * not client input. No shell, external process, global resolver or new thread. */
#define _GNU_SOURCE
#include "dns.h"
#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    struct sockaddr_storage address;
    socklen_t length;
    char display[80];
} DnsServer;

static int64_t now_ms(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now))
        return -1;
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static bool server_address(DnsServer *server, const char *address, uint16_t port)
{
    if (!address || strlen(address) >= sizeof(server->display))
        return false;
    memset(server, 0, sizeof(*server));
    struct sockaddr_in *ipv4 = (struct sockaddr_in *)&server->address;
    struct sockaddr_in6 *ipv6 = (struct sockaddr_in6 *)&server->address;
    char literal[80];
    snprintf(literal, sizeof(literal), "%s", address);
    char *scope = strchr(literal, '%');
    if (scope)
        *scope++ = '\0';
    if (!scope && inet_pton(AF_INET, literal, &ipv4->sin_addr) == 1) {
        ipv4->sin_family = AF_INET;
        ipv4->sin_port = htons(port);
        server->length = sizeof(*ipv4);
    } else if (inet_pton(AF_INET6, literal, &ipv6->sin6_addr) == 1) {
        ipv6->sin6_family = AF_INET6;
        ipv6->sin6_port = htons(port);
        if (scope) {
            ipv6->sin6_scope_id = if_nametoindex(scope);
            if (!ipv6->sin6_scope_id)
                return false;
        }
        server->length = sizeof(*ipv6);
    } else
        return false;
    snprintf(server->display, sizeof(server->display), "%s", address);
    return true;
}

static size_t resolver_list(DnsServer servers[DNS_SERVERS_MAX])
{
#ifdef AID_DNS_TEST
    /* Only the separately compiled test module honors a loopback port. */
    const char *test_port = getenv("AID_DNS_TEST_PORT");
    if (test_port && *test_port) {
        char *end;
        long port = strtol(test_port, &end, 10);
        return !*end && port > 0 && port <= 65535 &&
               server_address(&servers[0], "127.0.0.1", (uint16_t)port) ? 1 : 0;
    }
#endif
    const char *override = getenv("AID_DNS_SERVER");
    if (override && *override)
        return server_address(&servers[0], override, 53) ? 1 : 0;
    FILE *file = fopen("/etc/resolv.conf", "r");
    if (!file)
        return 0;
    size_t count = 0;
    char line[512], keyword[32], address[80];
    for (unsigned int index = 0; index < 128 && count < DNS_SERVERS_MAX &&
         fgets(line, sizeof(line), file); ++index) {
        if (!strchr(line, '\n') && !feof(file))
            break; /* Refuse an unexpectedly long configuration line. */
        char *comment = strpbrk(line, "#;");
        if (comment)
            *comment = '\0';
        if (sscanf(line, "%31s %79s", keyword, address) == 2 &&
            !strcmp(keyword, "nameserver") && server_address(&servers[count], address, 53))
            ++count;
    }
    fclose(file);
    return count;
}

static bool wait_socket(int descriptor, short events, int64_t deadline)
{
    struct pollfd poll_data = {.fd = descriptor, .events = events};
    for (;;) {
        int64_t now = now_ms();
        if (now < 0 || now >= deadline)
            return false;
        int result = poll(&poll_data, 1, (int)(deadline - now));
        if (result < 0 && errno == EINTR)
            continue;
        return result > 0 && (poll_data.revents & (events | POLLERR | POLLHUP));
    }
}

static int connect_server(const DnsServer *server, int type, int64_t deadline)
{
    int descriptor = socket(server->address.ss_family, type | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (descriptor < 0)
        return -1;
    if (connect(descriptor, (const struct sockaddr *)&server->address, server->length) == 0)
        return descriptor;
    int error = 0;
    socklen_t size = sizeof(error);
    if (errno == EINPROGRESS && wait_socket(descriptor, POLLOUT, deadline) &&
        getsockopt(descriptor, SOL_SOCKET, SO_ERROR, &error, &size) == 0 && !error)
        return descriptor;
    close(descriptor);
    return -1;
}

static bool stream_io(int descriptor, unsigned char *data, size_t length,
                      bool sending, int64_t deadline)
{
    size_t offset = 0;
    while (offset < length) {
        if (!wait_socket(descriptor, sending ? POLLOUT : POLLIN, deadline))
            return false;
        ssize_t count = sending ? send(descriptor, data + offset, length - offset, MSG_NOSIGNAL) :
                                   recv(descriptor, data + offset, length - offset, 0);
        if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
            continue;
        if (count <= 0)
            return false;
        offset += (size_t)count;
    }
    return true;
}

static bool tcp_query(DnsContext *context, const DnsServer *server, int64_t deadline)
{
    int descriptor = connect_server(server, SOCK_STREAM, deadline);
    if (descriptor < 0)
        return false;
    unsigned char prefix[2] = {(unsigned char)(context->query_length >> 8),
                              (unsigned char)context->query_length};
    bool success = stream_io(descriptor, prefix, sizeof(prefix), true, deadline) &&
                   stream_io(descriptor, context->query, context->query_length, true, deadline) &&
                   stream_io(descriptor, prefix, sizeof(prefix), false, deadline);
    if (success) {
        context->response_length = ((size_t)prefix[0] << 8) | prefix[1];
        success = context->response_length >= 12 && context->response_length <= sizeof(context->response) &&
                  stream_io(descriptor, context->response, context->response_length, false, deadline) &&
                  dns_response_matches(context) && !(context->response[2] & 2);
    }
    close(descriptor);
    if (success)
        context->tcp = true;
    return success;
}

static bool udp_query(DnsContext *context, const DnsServer *server, int64_t deadline)
{
    int descriptor = connect_server(server, SOCK_DGRAM, deadline);
    if (descriptor < 0)
        return false;
    bool sent = false;
    while (wait_socket(descriptor, POLLOUT, deadline)) {
        ssize_t count = send(descriptor, context->query, context->query_length, MSG_NOSIGNAL);
        if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
            continue;
        sent = count == (ssize_t)context->query_length;
        break;
    }
    bool success = false;
    /* Connected socket checks the sender; also match random ID and question.
     * Ignore unrelated packets until the deadline, but cap packet work. */
    for (unsigned int attempt = 0; sent && attempt < 32 &&
         wait_socket(descriptor, POLLIN, deadline); ++attempt) {
        ssize_t count = recv(descriptor, context->response, sizeof(context->response), MSG_TRUNC);
        if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
            continue;
        if (count <= 0)
            break;
        if ((size_t)count > sizeof(context->response))
            continue;
        context->response_length = (size_t)count;
        if (dns_response_matches(context)) {
            success = true;
            break;
        }
    }
    close(descriptor);
    if (success && (context->response[2] & 2))
        return tcp_query(context, server, deadline);
    return success;
}

bool dns_query(DnsContext *context)
{
    DnsServer servers[DNS_SERVERS_MAX];
    size_t count = resolver_list(servers);
    if (!count) {
        context->error = "no usable resolver; check /etc/resolv.conf or AID_DNS_SERVER";
        return false;
    }
    int64_t start = now_ms();
    if (start < 0) {
        context->error = "monotonic clock unavailable";
        return false;
    }
    int64_t deadline = start + DNS_TIMEOUT_MS;
    for (size_t index = 0; index < count; ++index) {
        int64_t now = now_ms();
        if (now < 0 || now >= deadline)
            break;
        /* Divide remaining time between configured resolvers; no unbounded retry.
         * UDP and TCP fallback share this same absolute deadline. */
        int64_t attempt_deadline = now + (deadline - now) / (int64_t)(count - index);
        context->tcp = false;
        if (udp_query(context, &servers[index], attempt_deadline)) {
            snprintf(context->resolver, sizeof(context->resolver), "%s", servers[index].display);
            return true;
        }
    }
    context->error = "resolver timeout, transport failure or invalid DNS response";
    return false;
}
