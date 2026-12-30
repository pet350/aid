#ifndef AID_FILE_PROTOCOL_H
#define AID_FILE_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <openssl/ssl.h>

#define AID_FILE_TOKEN_LEN 64
#define AID_FILE_HASH_LEN 64
#define AID_FILE_NAME_MAX 160
#define AID_FILE_LINE_MAX 512
#define AID_FILE_MAX_BYTES UINT64_C(1073741824)

typedef struct {
    char token[AID_FILE_TOKEN_LEN + 1];
    char sha256[AID_FILE_HASH_LEN + 1];
    char filename[AID_FILE_NAME_MAX + 1];
    uint64_t size;
} AidFileMetadata;

typedef struct {
    SSL *tls;
    uint64_t deadline_ms;
    bool (*keep_running)(void *);
    void *context;
} AidFileStream;

uint64_t aid_file_now(void);
bool aid_file_hex(const char *value, size_t length);
bool aid_file_name(const char *value);
bool aid_file_parse_offer(const char *line, AidFileMetadata *metadata);
int aid_file_format_offer(char *buffer, size_t capacity, const AidFileMetadata *metadata);
int aid_file_wait(AidFileStream *stream, int socket_fd, short events);
int aid_file_handshake(AidFileStream *stream, bool server);
int aid_file_write(AidFileStream *stream, const void *buffer, size_t length);
int aid_file_read(AidFileStream *stream, void *buffer, size_t length);
int aid_file_read_line(AidFileStream *stream, char *buffer, size_t capacity);
#endif
