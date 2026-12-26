/* DNS wire encoding and bounded answer decoding (RFC 1035, 3596).
 * No untrusted record is interpreted as a command or format string. */
#define _GNU_SOURCE
#include "dns.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define DNS_HEADER 12u
#define DNS_DISPLAY_NAME 1025u

static uint16_t read16(const unsigned char *bytes)
{
    return (uint16_t)(((uint16_t)bytes[0] << 8) | bytes[1]);
}

static uint32_t read32(const unsigned char *bytes)
{
    return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
           ((uint32_t)bytes[2] << 8) | bytes[3];
}

bool dns_build_query(DnsContext *context)
{
    int random_fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (random_fd < 0) {
        context->error = "transaction ID generation failed";
        return false;
    }
    size_t received = 0;
    while (received < 2) {
        ssize_t count = read(random_fd, context->query + received, 2 - received);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            break;
        received += (size_t)count;
    }
    close(random_fd);
    if (received != 2) {
        context->error = "transaction ID generation failed";
        return false;
    }
    memset(context->query + 2, 0, DNS_HEADER - 2);
    context->query[2] = 1; /* RD */
    context->query[5] = 1; /* QDCOUNT */
    size_t offset = DNS_HEADER;
    const char *label = context->name;
    while (*label) {
        const char *end = strchr(label, '.');
        size_t length = end ? (size_t)(end - label) : strlen(label);
        if (!length || length > 63 || offset + length + 6 > DNS_QUERY_MAX)
            return false;
        context->query[offset++] = (unsigned char)length;
        memcpy(context->query + offset, label, length);
        offset += length;
        if (!end)
            break;
        label = end + 1;
    }
    context->query[offset++] = 0;
    context->query[offset++] = (unsigned char)(context->type >> 8);
    context->query[offset++] = (unsigned char)context->type;
    context->query[offset++] = 0;
    context->query[offset++] = 1; /* IN */
    context->query_length = offset;
    return true;
}

/* Names may contain arbitrary binary label octets. Escape non-host characters
 * so the returned data cannot introduce terminal controls or fake records.
 * Backwards-only compression pointers plus an expanded wire-length cap
 * prevent cycles, excessive work and invalid cross-packet reads. */
static bool decode_name(const unsigned char *packet, size_t length,
                        size_t *offset, size_t field_end, char *text, size_t capacity)
{
    size_t position = *offset, written = 0, expanded = 1, jumps = 0;
    bool jumped = false;
    while (position < length) {
        if (!jumped && position >= field_end)
            return false;
        unsigned char label = packet[position++];
        if ((label & 0xc0) == 0xc0) {
            if (position >= length || (!jumped && position >= field_end) || ++jumps > 128)
                return false;
            size_t pointer = ((size_t)(label & 0x3f) << 8) | packet[position++];
            if (pointer < DNS_HEADER || pointer >= position - 2)
                return false;
            if (!jumped)
                *offset = position;
            jumped = true;
            position = pointer;
            continue;
        }
        if (!label) {
            if (!jumped)
                *offset = position;
            if (!written)
                text[written++] = '.';
            text[written] = '\0';
            return true;
        }
        if (label > 63 || expanded + 1 + label > 255 ||
            label > length - position || (!jumped && label > field_end - position))
            return false;
        expanded += 1 + label;
        if (written) {
            if (written + 1 >= capacity)
                return false;
            text[written++] = '.';
        }
        for (size_t index = 0; index < label; ++index) {
            unsigned char character = packet[position++];
            if ((character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                (character >= '0' && character <= '9') || character == '-' || character == '_') {
                if (written + 1 >= capacity)
                    return false;
                text[written++] = (char)character;
            } else {
                if (written + 4 >= capacity)
                    return false;
                snprintf(text + written, capacity - written, "\\%03u", character);
                written += 4;
            }
        }
    }
    return false;
}

static bool check_question(DnsContext *context, size_t *offset)
{
    const unsigned char *packet = context->response;
    size_t length = context->response_length;
    if (length < DNS_HEADER || memcmp(packet, context->query, 2) ||
        !(packet[2] & 0x80) || (packet[2] & 0x78) || read16(packet + 4) != 1)
        return false;
    *offset = DNS_HEADER;
    char name[DNS_DISPLAY_NAME];
    if (!decode_name(packet, length, offset, length, name, sizeof(name)) ||
        strcasecmp(name, context->name) || length - *offset < 4 ||
        read16(packet + *offset) != context->type || read16(packet + *offset + 2) != 1)
        return false;
    *offset += 4;
    return true;
}

bool dns_response_matches(DnsContext *context)
{
    size_t offset;
    return check_question(context, &offset);
}

static const char *rcode_name(unsigned int code)
{
    static const char *const names[] = {"NOERROR", "FORMERR", "SERVFAIL", "NXDOMAIN", "NOTIMP", "REFUSED"};
    return code < sizeof(names) / sizeof(names[0]) ? names[code] : "OTHER";
}

static bool quoted_bytes(char *text, size_t capacity, size_t *used,
                         const unsigned char *bytes, size_t length)
{
    if (*used + 2 >= capacity)
        return false;
    text[(*used)++] = '"';
    for (size_t index = 0; index < length; ++index) {
        unsigned char character = bytes[index];
        if (character >= 32 && character <= 126 && character != '"' && character != '\\') {
            if (*used + 1 >= capacity)
                return false;
            text[(*used)++] = (char)character;
        } else {
            if (*used + 4 >= capacity)
                return false;
            snprintf(text + *used, capacity - *used, "\\%03u", character);
            *used += 4;
        }
    }
    if (*used + 1 >= capacity)
        return false;
    text[(*used)++] = '"';
    text[*used] = '\0';
    return true;
}

/* Returns false only for malformed supported RDATA. Overlong text is labeled
 * explicitly, with no partially decoded record presented as complete. */
static bool format_rdata(DnsContext *context, unsigned int type, size_t offset,
                         size_t end, char *text, size_t capacity)
{
    const unsigned char *packet = context->response;
    size_t length = end - offset, packet_length = context->response_length;
    char first[DNS_DISPLAY_NAME], second[DNS_DISPLAY_NAME];
    unsigned int preference = 0, weight = 0, port = 0;
    switch (type) {
    case DNS_A:
    case DNS_AAAA:
        return length == (type == DNS_A ? 4u : 16u) &&
            inet_ntop(type == DNS_A ? AF_INET : AF_INET6, packet + offset, text, (socklen_t)capacity) != NULL;
    case DNS_MX:
    case DNS_SRV:
        if (length < (type == DNS_MX ? 3u : 7u))
            return false;
        preference = read16(packet + offset);
        offset += 2;
        if (type == DNS_SRV) {
            weight = read16(packet + offset);
            port = read16(packet + offset + 2);
            offset += 4;
        }
        if (!decode_name(packet, packet_length, &offset, end, first, sizeof(first)) || offset != end)
            return false;
        if (type == DNS_MX)
            snprintf(text, capacity, "%u %s", preference, first);
        else
            snprintf(text, capacity, "%u %u %u %s", preference, weight, port, first);
        return true;
    case DNS_NS:
    case DNS_CNAME:
    case DNS_PTR:
        return decode_name(packet, packet_length, &offset, end, text, capacity) && offset == end;
    case DNS_SOA:
        if (!decode_name(packet, packet_length, &offset, end, first, sizeof(first)) ||
            !decode_name(packet, packet_length, &offset, end, second, sizeof(second)) ||
            end - offset != 20)
            return false;
        snprintf(text, capacity, "%s %s %u %u %u %u %u", first, second,
                 read32(packet + offset), read32(packet + offset + 4), read32(packet + offset + 8),
                 read32(packet + offset + 12), read32(packet + offset + 16));
        return true;
    case DNS_TXT: {
        size_t used = 0;
        bool oversized = false;
        if (!length)
            return false;
        while (offset < end) {
            size_t segment = packet[offset++];
            if (segment > end - offset)
                return false;
            if (!oversized) {
                if (used && used + 1 < capacity)
                    text[used++] = ' ';
                if (!quoted_bytes(text, capacity, &used, packet + offset, segment))
                    oversized = true;
            }
            offset += segment;
        }
        if (oversized)
            snprintf(text, capacity, "[TXT data exceeds display limit]");
        return true;
    }
    case DNS_CAA: {
        if (length < 2 || !packet[offset + 1] || packet[offset + 1] > length - 2)
            return false;
        size_t tag_length = packet[offset + 1];
        size_t used = (size_t)snprintf(text, capacity, "%u ", packet[offset]);
        if (!quoted_bytes(text, capacity, &used, packet + offset + 2, tag_length) ||
            used + 1 >= capacity) {
            snprintf(text, capacity, "[CAA data exceeds display limit]");
            return true;
        }
        text[used++] = ' ';
        if (!quoted_bytes(text, capacity, &used, packet + offset + 2 + tag_length,
                          length - 2 - tag_length))
            snprintf(text, capacity, "[CAA data exceeds display limit]");
        return true;
    }
    default:
        return false;
    }
}

bool dns_format_response(DnsContext *context)
{
    const unsigned char *packet = context->response;
    size_t offset;
    if (!check_question(context, &offset) || (packet[2] & 2)) {
        context->error = "invalid or truncated DNS response";
        return false;
    }
    unsigned int code = packet[3] & 15;
    unsigned int answer_count = read16(packet + 6);
    if (!dns_append(context, "DNS %s %s\nResolver: %s (%s)\nStatus: %s (%u) | Answers: %u | Flags:%s%s%s\n",
                    dns_type_name(context->type), context->name, context->resolver,
                    context->tcp ? "TCP" : "UDP", rcode_name(code), code, answer_count,
                    packet[2] & 4 ? " AA" : "", packet[3] & 128 ? " RA" : "",
                    packet[3] & 32 ? " AD" : ""))
        return false;
    if (code != 0)
        return dns_append(context, "DNS server returned %s.\n", rcode_name(code));
    if (!answer_count)
        return dns_append(context, "No records in answer section (NODATA or referral).\n");

    unsigned int displayed = 0;
    bool omitted = false;
    for (unsigned int index = 0; index < answer_count; ++index) {
        char owner[DNS_DISPLAY_NAME], data[3072];
        if (!decode_name(packet, context->response_length, &offset, context->response_length,
                         owner, sizeof(owner)) || context->response_length - offset < 10)
            goto malformed;
        unsigned int type = read16(packet + offset), record_class = read16(packet + offset + 2);
        uint32_t ttl = read32(packet + offset + 4);
        size_t data_length = read16(packet + offset + 8);
        offset += 10;
        if (data_length > context->response_length - offset)
            goto malformed;
        size_t end = offset + data_length;
        const char *type_name = dns_type_name(type);
        if (type_name && record_class == 1) {
            if (!format_rdata(context, type, offset, end, data, sizeof(data)))
                goto malformed;
            /* Keep room for the explicit omission notice. Never print half a row. */
            size_t needed = strlen(owner) + strlen(data) + strlen(type_name) + 32;
            if (displayed >= DNS_RECORD_MAX || needed + 90 >= context->io->output_capacity - context->io->output_length)
                omitted = true;
            else {
                if (!dns_append(context, "%s  %u  IN  %s  %s\n", owner, ttl, type_name, data))
                    return false;
                ++displayed;
            }
        } else
            omitted = true;
        offset = end;
    }
    if (omitted && !dns_append(context, "Some answer records omitted (unsupported type or display limit).\n"))
        return false;
    return true;
malformed:
    context->error = "malformed DNS answer";
    return false;
}
