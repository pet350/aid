#include "memory_protocol.h"
#include <openssl/evp.h>
#include <ctype.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static char *encode(const char *prefix, const char *context, const char *request)
{
    size_t length = strlen(context), request_length = strlen(request);
    if (length > AID_MEMORY_CONTEXT_MAX || request_length > 16U * 1024U * 1024U) return NULL;
    size_t encoded_length = length ? 4 * ((length + 2) / 3) : 1;
    size_t total = strlen(prefix) + encoded_length + 1 + request_length + 1;
    char *packet = malloc(total);
    if (!packet) return NULL;
    char *encoded = packet + strlen(prefix);
    memcpy(packet, prefix, strlen(prefix));
    if (length) EVP_EncodeBlock((unsigned char *)encoded, (const unsigned char *)context, (int)length);
    else *encoded = '-';
    encoded[encoded_length] = ' ';
    memcpy(encoded + encoded_length + 1, request, request_length + 1);
    return packet;
}

static int decode(const char *prefix, const char *packet, char **context, char **request)
{
    *context = NULL;
    *request = NULL;
    if (strncmp(packet, prefix, strlen(prefix))) return -1;
    const char *encoded = packet + strlen(prefix);
    const char *separator = strchr(encoded, ' ');
    if (!separator) return -1;
    size_t length = (size_t)(separator - encoded);
    const char *query = separator + 1;
    while (isspace((unsigned char)*query)) ++query;
    if (!*query || *query == '/' || strpbrk(query, "\r\n")) return -1;
    if (length == 1 && *encoded == '-') {
        *context = strdup("");
    } else {
        if (!length || length % 4 || length > 4 * ((AID_MEMORY_CONTEXT_MAX + 2) / 3)) return -1;
        size_t padding = 0;
        for (size_t index = 0; index < length; ++index) {
            unsigned char character = (unsigned char)encoded[index];
            if (character == '=') {
                if (index < length - 2 || ++padding > 2) return -1;
            } else if (padding || !((character >= 'A' && character <= 'Z') ||
                (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') ||
                character == '+' || character == '/')) return -1;
        }
        size_t decoded_length = 3 * (length / 4) - padding;
        if (decoded_length > AID_MEMORY_CONTEXT_MAX) return -1;
        *context = malloc(3 * (length / 4) + 1);
        if (!*context) return -1;
        int count = EVP_DecodeBlock((unsigned char *)*context, (const unsigned char *)encoded, (int)length);
        if (count < 0 || (size_t)count != decoded_length + padding || memchr(*context, 0, decoded_length)) {
            free(*context); *context = NULL; return -1;
        }
        (*context)[decoded_length] = 0;
    }
    if (!*context) return -1;
    *request = strdup(query);
    if (!*request) { free(*context); *context = NULL; return -1; }
    return 0;
}

char *aid_memory_encode(const char *context, const char *request)
{
    return encode(AID_MEMORY_PREFIX, context, request);
}
int aid_memory_decode(const char *packet, char **context, char **request)
{
    return decode(AID_MEMORY_PREFIX, packet, context, request);
}
char *aid_summary_encode(const char *context)
{
    return encode(AID_SUMMARY_PREFIX, context, "summarize");
}
int aid_summary_decode(const char *packet, char **context)
{
    char *command = NULL;
    if (decode(AID_SUMMARY_PREFIX, packet, context, &command)) return -1;
    bool valid = **context && !strcmp(command, "summarize");
    free(command);
    if (!valid) { free(*context); *context = NULL; return -1; }
    return 0;
}
