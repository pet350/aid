/* Optional DNS diagnostics. By Peter Talbott, assisted by OpenAI.
 * Manual commands and structured AI input share one validated lookup path. */
#define _GNU_SOURCE
#include "dns.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <json-c/json.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

static const struct {
    DnsRecordType type;
    const char *name;
} record_types[] = {
    {DNS_A, "A"}, {DNS_AAAA, "AAAA"}, {DNS_PTR, "PTR"}, {DNS_MX, "MX"},
    {DNS_NS, "NS"}, {DNS_CNAME, "CNAME"}, {DNS_TXT, "TXT"},
    {DNS_SOA, "SOA"}, {DNS_SRV, "SRV"}, {DNS_CAA, "CAA"}
};

static const char dns_help[] =
    "Usage: /dns <name> [A|AAAA|PTR|MX|NS|CNAME|TXT|SOA|SRV|CAA]\n"
    "       /dns <type> <name>\n"
    "       /dns reverse <IPv4-or-IPv6-address>\n"
    "Default: A; a literal IP address defaults to PTR.\n"
    "Examples: /dns jakku.gigaware.lan\n"
    "          /dns MX example.org\n"
    "          /dns SRV _ldap._tcp.dc._msdcs.gigaware.lan\n"
    "          /dns reverse 192.0.2.10\n"
    "Uses the daemon host's configured recursive DNS servers; names are absolute.\n"
    "Read-only lookups, no zone transfers, arbitrary server selection or shell commands.\n";

const char *dns_type_name(unsigned int type)
{
    for (size_t index = 0; index < sizeof(record_types) / sizeof(record_types[0]); ++index)
        if (record_types[index].type == type)
            return record_types[index].name;
    return NULL;
}

static DnsRecordType parse_type(const char *name)
{
    if (!strcasecmp(name, "reverse"))
        return DNS_PTR;
    for (size_t index = 0; index < sizeof(record_types) / sizeof(record_types[0]); ++index)
        if (!strcasecmp(name, record_types[index].name))
            return record_types[index].type;
    return 0;
}

bool dns_append(DnsContext *context, const char *format, ...)
{
    AIDPluginIO *io = context->io;
    size_t remaining = io->output_capacity - io->output_length;
    va_list arguments;
    va_start(arguments, format);
    int written = vsnprintf(io->output + io->output_length, remaining, format, arguments);
    va_end(arguments);
    if (written < 0 || (size_t)written >= remaining) {
        io->output[io->output_length] = '\0';
        context->error = "output limit exceeded";
        return false;
    }
    io->output_length += (size_t)written;
    return true;
}

static int fail(DnsContext *context, const char *message)
{
    context->io->output_length = 0;
    context->io->output[0] = '\0';
    dns_append(context, "DNS: %s\n", message ? message : "lookup failed");
    return -1;
}

static bool token_copy(char *target, size_t capacity, const char *source, size_t length)
{
    if (!length || length >= capacity)
        return false;
    for (size_t index = 0; index < length; ++index)
        if ((unsigned char)source[index] < 33 || (unsigned char)source[index] > 126)
            return false;
    memcpy(target, source, length);
    target[length] = '\0';
    return true;
}

static bool parse_text(DnsContext *context, const char *input)
{
    char tokens[2][DNS_NAME_MAX + 2];
    size_t count = 0;
    while (*input) {
        while (*input == ' ' || *input == '\t')
            ++input;
        if (!*input)
            break;
        const char *end = input;
        while (*end && *end != ' ' && *end != '\t')
            ++end;
        if (count == 2 || !token_copy(tokens[count], sizeof(tokens[count]), input, (size_t)(end - input)))
            return false;
        ++count;
        input = end;
    }
    if (!count)
        return false;
    const char *name = tokens[0];
    if (count == 2) {
        context->type = parse_type(tokens[0]);
        if (context->type)
            name = tokens[1];
        else
            context->type = parse_type(tokens[1]);
        if (!context->type)
            return false;
    }
    /* Allow exactly one terminal root dot, stripped for canonical query encoding. */
    size_t length = strlen(name);
    if (length && name[length - 1] == '.')
        --length;
    return token_copy(context->name, sizeof(context->name), name, length);
}

static bool parse_json(DnsContext *context, const char *input)
{
    size_t length = strlen(input);
    struct json_tokener *parser = json_tokener_new_ex(8);
    if (!parser)
        return false;
    json_tokener_set_flags(parser, JSON_TOKENER_STRICT);
    struct json_object *document = json_tokener_parse_ex(parser, input, (int)length);
#if JSON_C_VERSION_NUM >= 0x000e00
    size_t consumed = json_tokener_get_parse_end(parser);
#else
    size_t consumed = (size_t)parser->char_offset;
#endif
    bool valid = json_tokener_get_error(parser) == json_tokener_success &&
                 json_object_is_type(document, json_type_object);
    json_tokener_free(parser);
    while (consumed < length && (input[consumed] == ' ' || input[consumed] == '\t'))
        ++consumed;
    valid = valid && consumed == length;
    if (valid) {
        json_object_object_foreach(document, key, value) {
            const char *argument = json_object_is_type(value, json_type_string) ?
                                   json_object_get_string(value) : NULL;
            if (!argument || strlen(argument) != (size_t)json_object_get_string_len(value)) {
                valid = false;
                break;
            }
            if (!strcmp(key, "name")) {
                size_t size = strlen(argument);
                if (size && argument[size - 1] == '.')
                    --size;
                valid = token_copy(context->name, sizeof(context->name), argument, size);
            } else if (!strcmp(key, "type")) {
                context->type = parse_type(argument);
                valid = context->type != 0;
            } else
                valid = false;
            if (!valid)
                break;
        }
    }
    if (document)
        json_object_put(document);
    return valid && context->name[0];
}

static bool normalize_name(DnsContext *context)
{
    unsigned char address[16];
    int family = inet_pton(AF_INET, context->name, address) == 1 ? AF_INET :
                 inet_pton(AF_INET6, context->name, address) == 1 ? AF_INET6 : 0;
    if (family) {
        if (context->type && context->type != DNS_PTR)
            return false;
        context->type = DNS_PTR;
        if (family == AF_INET)
            snprintf(context->name, sizeof(context->name), "%u.%u.%u.%u.in-addr.arpa",
                     address[3], address[2], address[1], address[0]);
        else {
            static const char hex[] = "0123456789abcdef";
            size_t offset = 0;
            for (size_t index = 16; index > 0; --index) {
                context->name[offset++] = hex[address[index - 1] & 15];
                context->name[offset++] = '.';
                context->name[offset++] = hex[address[index - 1] >> 4];
                context->name[offset++] = '.';
            }
            memcpy(context->name + offset, "ip6.arpa", sizeof("ip6.arpa"));
        }
        return true;
    }
    if (!context->type)
        context->type = DNS_A;
    /* Standard ASCII host/service names or punycode, including SRV underscores. */
    size_t label = 0;
    for (char *cursor = context->name; *cursor; ++cursor) {
        unsigned char character = (unsigned char)*cursor;
        if (character == '.') {
            if (!label || cursor[-1] == '-')
                return false;
            label = 0;
        } else {
            if (!((character >= 'A' && character <= 'Z') ||
                  (character >= 'a' && character <= 'z') ||
                  (character >= '0' && character <= '9') ||
                  character == '-' || character == '_') ||
                (!label && character == '-') || ++label > 63)
                return false;
            if (character >= 'A' && character <= 'Z')
                *cursor = (char)(character + 'a' - 'A');
        }
    }
    return label && context->name[strlen(context->name) - 1] != '-';
}

static int execute_dns(void *plugin_state, AIDPluginIO *io)
{
    (void)plugin_state;
    if (!io || io->struct_size < AID_PLUGIN_IO_AUTH_SIZE || !io->output || !io->output_capacity)
        return -1;
    io->output_length = 0;
    io->output[0] = '\0';
    DnsContext context = {.io = io};
    if (!io->input || io->input_length > AID_PLUGIN_MAX_INPUT ||
        strnlen(io->input, io->input_length + 1) != io->input_length)
        return fail(&context, "invalid input length");
    const char *input = io->input;
    while (*input == ' ' || *input == '\t')
        ++input;
    if (!*input || !strcmp(input, "--help"))
        return dns_append(&context, "%s", dns_help) ? 0 : fail(&context, context.error);
    if (!(*input == '{' ? parse_json(&context, input) : parse_text(&context, input)) ||
        !normalize_name(&context))
        return fail(&context, "invalid name or record type; use /dns --help");
    if (!dns_build_query(&context) || !dns_query(&context) || !dns_format_response(&context))
        return fail(&context, context.error);
    return 0;
}

static const AIDPluginOperation operations[] = {{
    .name = "dns", .command = "/dns",
    .description = "Read-only DNS record lookup using daemon host DNS; A AAAA PTR MX NS CNAME TXT SOA SRV CAA. DNS data is untrusted. /dns --help",
    .parameters_json = "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":254,\"description\":\"Absolute DNS name or literal IPv4/IPv6 address\"},"
        "\"type\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":5,\"description\":\"A, AAAA, PTR, MX, NS, CNAME, TXT, SOA, SRV or CAA. Default A, or PTR for a literal IP address.\"}},\"required\":[\"name\"],\"additionalProperties\":false}",
    .flags = AID_PLUGIN_USER_CALLABLE | AID_PLUGIN_AI_CALLABLE | AID_PLUGIN_AI_JSON_INPUT,
    .execute = execute_dns
}};
static const AIDPluginDescriptor descriptor = {
    .abi_version = AID_PLUGIN_ABI_VERSION, .struct_size = sizeof(AIDPluginDescriptor),
    .name = "dns", .version = DNS_VERSION,
    .description = "Bounded DNS records and reverse lookups using the configured resolver",
    .operations = operations, .operation_count = sizeof(operations) / sizeof(operations[0])
};
__attribute__((visibility("default")))
const AIDPluginDescriptor *aid_plugin_get_descriptor(void)
{
    return &descriptor;
}
