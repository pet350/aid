/* AID DNS plugin. Per-request context; no shared mutable resolver state. */
#ifndef AID_DNS_H
#define AID_DNS_H
#include "aid_plugin.h"
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define DNS_VERSION "0.1.0"
#define DNS_NAME_MAX 253u
#define DNS_PACKET_MAX 16384u
#define DNS_QUERY_MAX 512u
#define DNS_RECORD_MAX 32u
#define DNS_TIMEOUT_MS 6000
#define DNS_SERVERS_MAX 3u

typedef enum {
    DNS_A = 1, DNS_NS = 2, DNS_CNAME = 5, DNS_SOA = 6, DNS_PTR = 12,
    DNS_MX = 15, DNS_TXT = 16, DNS_AAAA = 28, DNS_SRV = 33, DNS_CAA = 257
} DnsRecordType;

typedef struct {
    AIDPluginIO *io;
    char name[DNS_NAME_MAX + 1];
    DnsRecordType type;
    const char *error;
    unsigned char query[DNS_QUERY_MAX];
    size_t query_length;
    unsigned char response[DNS_PACKET_MAX];
    size_t response_length;
    char resolver[80];
    bool tcp;
} DnsContext;

bool dns_append(DnsContext *context, const char *format, ...);
const char *dns_type_name(unsigned int type);
bool dns_build_query(DnsContext *context);
bool dns_response_matches(DnsContext *context);
bool dns_format_response(DnsContext *context);
bool dns_query(DnsContext *context);
#endif
