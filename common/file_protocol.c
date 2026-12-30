// AID file transfer: bounded TLS I/O and ASCII wire metadata.
#include "file_protocol.h"
#include <errno.h>
#include <inttypes.h>
#include <poll.h>
#include <openssl/err.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

uint64_t aid_file_now(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

bool aid_file_hex(const char *value, size_t length)
{
    if (!value || strlen(value) != length) return false;
    for (size_t index = 0; index < length; ++index)
        if (!strchr("0123456789abcdef", value[index])) return false;
    return true;
}

bool aid_file_name(const char *value)
{
    if (!value || !*value || *value == '.' || strlen(value) > AID_FILE_NAME_MAX) return false;
    for (const char *character = value; *character; ++character)
        if (!strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-", *character))
            return false;
    return true;
}

int aid_file_format_offer(char *buffer, size_t capacity, const AidFileMetadata *metadata)
{
    if (!aid_file_hex(metadata->token, AID_FILE_TOKEN_LEN) ||
        !aid_file_hex(metadata->sha256, AID_FILE_HASH_LEN) ||
        !aid_file_name(metadata->filename) || metadata->size > AID_FILE_MAX_BYTES) return -1;
    int length = snprintf(buffer, capacity, "AID-FILE1 %s %" PRIu64 " %s %s",
                          metadata->token, metadata->size, metadata->sha256, metadata->filename);
    return length >= 0 && (size_t)length < capacity ? length : -1;
}

bool aid_file_parse_offer(const char *line, AidFileMetadata *metadata)
{
    if (!line || strlen(line) >= AID_FILE_LINE_MAX) return false;
    char size_text[21], extra;
    memset(metadata, 0, sizeof(*metadata));
    if (sscanf(line, "AID-FILE1 %64s %20s %64s %160s %c", metadata->token,
               size_text, metadata->sha256, metadata->filename, &extra) != 4) return false;
    uint64_t size = 0;
    for (const char *digit = size_text; *digit; ++digit) {
        if (*digit < '0' || *digit > '9' || size > AID_FILE_MAX_BYTES / 10) return false;
        size = size * 10 + (unsigned)(*digit - '0');
    }
    metadata->size = size;
    char canonical[AID_FILE_LINE_MAX];
    return aid_file_format_offer(canonical, sizeof(canonical), metadata) >= 0 &&
           !strcmp(canonical, line);
}

static bool stream_alive(AidFileStream *stream)
{
    return aid_file_now() < stream->deadline_ms &&
           (!stream->keep_running || stream->keep_running(stream->context));
}

int aid_file_wait(AidFileStream *stream, int socket_fd, short events)
{
    while (stream_alive(stream)) {
        struct pollfd descriptor = {.fd = socket_fd, .events = events};
        int result = poll(&descriptor, 1, 100);
        if (result > 0) return descriptor.revents & events ? 0 : -1;
        if (result < 0 && errno != EINTR) return -1;
    }
    return -1;
}

static int wait_tls(AidFileStream *stream, int result)
{
    int error = SSL_get_error(stream->tls, result);
    if (error != SSL_ERROR_WANT_READ && error != SSL_ERROR_WANT_WRITE) return -1;
    return aid_file_wait(stream, SSL_get_fd(stream->tls),
                         error == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT);
}

int aid_file_handshake(AidFileStream *stream, bool server)
{
    while (stream_alive(stream)) {
        ERR_clear_error();
        int result = server ? SSL_accept(stream->tls) : SSL_connect(stream->tls);
        if (result == 1) return 0;
        if (wait_tls(stream, result)) return -1;
    }
    return -1;
}

static int transfer_bytes(AidFileStream *stream, void *buffer, size_t length, bool writing)
{
    unsigned char *cursor = buffer;
    while (length && stream_alive(stream)) {
        int chunk = (int)(length > 16384 ? 16384 : length);
        ERR_clear_error();
        int result = writing ? SSL_write(stream->tls, cursor, chunk) : SSL_read(stream->tls, cursor, chunk);
        if (result <= 0) {
            if (wait_tls(stream, result)) return -1;
            continue;
        }
        cursor += result;
        length -= (size_t)result;
    }
    return length ? -1 : 0;
}

int aid_file_write(AidFileStream *stream, const void *buffer, size_t length)
{
    return transfer_bytes(stream, (void *)buffer, length, true);
}

int aid_file_read(AidFileStream *stream, void *buffer, size_t length)
{
    return transfer_bytes(stream, buffer, length, false);
}

int aid_file_read_line(AidFileStream *stream, char *buffer, size_t capacity)
{
    for (size_t index = 0; index + 1 < capacity; ++index) {
        if (aid_file_read(stream, &buffer[index], 1)) return -1;
        if (buffer[index] == '\n') {
            buffer[index] = 0;
            return 0;
        }
        if ((unsigned char)buffer[index] < 32 || (unsigned char)buffer[index] > 126) return -1;
    }
    return -1;
}
