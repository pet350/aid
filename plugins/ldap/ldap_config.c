#define _POSIX_C_SOURCE 200809L
#include "ldap_plugin.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static void clear_password(char *password)
{
    if (password) {
        volatile char *bytes = password;
        size_t length = strlen(password);
        while (length--) *bytes++ = 0;
        free(password);
    }
}

void ldap_plugin_config_free(LdapPluginContext *context)
{
    LdapPluginConfig *config = &context->config;
    free(config->server_uri);
    free(config->base_dn);
    free(config->lookup_bind_dn);
    clear_password(config->lookup_password);
    free(config->ca_file);
    free(config->write_base_dn);
    free(config->write_bind_dn);
    clear_password(config->write_password);
    free(config->schema.base_dn);
    free(config->schema.bind_dn);
    clear_password(config->schema.password);
    free(config->schema.oid_prefix);
    free(config->schema.name_prefix);
    memset(config, 0, sizeof(*config));
}

static char *trim(char *text)
{
    while (isspace((unsigned char)*text)) ++text;
    char *end = text + strlen(text);
    while (end > text && isspace((unsigned char)end[-1])) --end;
    *end = 0;
    return text;
}

static int copy_value(char **destination, const char *value)
{
    if (*destination || !value || !*value || strlen(value) > LDAP_PLUGIN_MAX_DN)
        return -1;
    *destination = strdup(value);
    return *destination ? 0 : -1;
}

static int parse_integer(const char *value, int minimum, int maximum, int *destination)
{
    char *end = NULL;
    errno = 0;
    long parsed = strtol(value, &end, 10);
    if (errno || end == value || *end || parsed < minimum || parsed > maximum)
        return -1;
    *destination = (int)parsed;
    return 0;
}

static int parse_scope(const char *value, int *scope)
{
    if (!strcasecmp(value, "base")) *scope = LDAP_SCOPE_BASE;
    else if (!strcasecmp(value, "one")) *scope = LDAP_SCOPE_ONELEVEL;
    else if (!strcasecmp(value, "sub")) *scope = LDAP_SCOPE_SUBTREE;
    else return -1;
    return 0;
}

static int set_option(LdapPluginConfig *config, const char *key, const char *value,
                      unsigned *seen, size_t line_number)
{
    static const char *keys[] = {"USE_SYSTEM_LDAP", "server_uri", "base_dn",
        "lookup_bind_dn", "lookup_password", "ca_file", "timeout_seconds",
        "search_scope", "max_search_results", "ALLOW_ENCRYPTED_UDP", "ALLOW_AI_READ",
        "ALLOW_WRITE", "write_base_dn", "write_bind_dn", "write_password",
        "ALLOW_AI_WRITE", "ALLOW_SCHEMA_WRITE", "REQUIRE_WRITE_CONFIRMATION",
        "ALLOW_DELETE", "ALLOW_RENAME", "schema_format", "schema_base_dn",
        "schema_bind_dn", "schema_password", "schema_oid_prefix", "schema_name_prefix"};
    size_t index;
    for (index = 0; index < sizeof(keys)/sizeof(keys[0]); ++index)
        if (!strcasecmp(key, keys[index])) break;
    if (index == sizeof(keys)/sizeof(keys[0])) {
        /* Unknown names are untrusted input; never echo them or values. */
        fprintf(stderr, "[LDAP-PLUGIN] config line=%zu: unknown option\n", line_number);
        return -1;
    }
    if (*seen & (1u << index)) {
        fprintf(stderr, "[LDAP-PLUGIN] config line=%zu: duplicate option %s\n",
                line_number, keys[index]);
        return -1;
    }
    *seen |= 1u << index;
    int result = -1;
    switch (index) {
    case 0:
        if (!strcasecmp(value, "yes") || !strcasecmp(value, "true"))
            config->use_system_ldap = true;
        else if (!strcasecmp(value, "no") || !strcasecmp(value, "false"))
            config->use_system_ldap = false;
        else break;
        result = 0;
        break;
    case 1: result = copy_value(&config->server_uri, value); break;
    case 2: result = copy_value(&config->base_dn, value); break;
    case 3: result = copy_value(&config->lookup_bind_dn, value); break;
    case 4: result = copy_value(&config->lookup_password, value); break;
    case 5: result = copy_value(&config->ca_file, value); break;
    case 6: result = parse_integer(value, 1, 15, &config->timeout_seconds); break;
    case 7: result = parse_scope(value, &config->search_scope); break;
    case 8: result = parse_integer(value, 1, LDAP_PLUGIN_MAX_ENTRIES, &config->max_search_results); break;
    case 9:
        if (!strcasecmp(value, "yes") || !strcasecmp(value, "true"))
            config->allow_encrypted_udp = true;
        else if (!strcasecmp(value, "no") || !strcasecmp(value, "false"))
            config->allow_encrypted_udp = false;
        else break;
        result = 0;
        break;
    case 10:
        if (!strcasecmp(value, "yes") || !strcasecmp(value, "true"))
            config->allow_ai_read = true;
        else if (!strcasecmp(value, "no") || !strcasecmp(value, "false"))
            config->allow_ai_read = false;
        else break;
        result = 0;
        break;
    case 11:
        if (!strcasecmp(value, "yes") || !strcasecmp(value, "true"))
            config->allow_write = true;
        else if (!strcasecmp(value, "no") || !strcasecmp(value, "false"))
            config->allow_write = false;
        else break;
        result = 0;
        break;
    case 12: result = copy_value(&config->write_base_dn, value); break;
    case 13: result = copy_value(&config->write_bind_dn, value); break;
    case 14: result = copy_value(&config->write_password, value); break;
    case 15: /* AI writes are not supported; fail closed. */
        result = strcasecmp(value, "no") && strcasecmp(value, "false") ? -1 : 0;
        break;
    case 16: case 18: case 19: {
        bool *option = index == 16 ? &config->schema.enabled :
                       index == 18 ? &config->allow_delete : &config->allow_rename;
        if (!strcasecmp(value, "yes") || !strcasecmp(value, "true")) *option = true;
        else if (!strcasecmp(value, "no") || !strcasecmp(value, "false")) *option = false;
        else break;
        result = 0;
        break;
    }
    case 20:
        if (!strcasecmp(value, "ad")) config->schema.format = LDAP_SCHEMA_AD;
        else if (!strcasecmp(value, "openldap")) config->schema.format = LDAP_SCHEMA_OPENLDAP;
        else break;
        result = 0;
        break;
    case 21: result = copy_value(&config->schema.base_dn, value); break;
    case 22: result = copy_value(&config->schema.bind_dn, value); break;
    case 23: result = copy_value(&config->schema.password, value); break;
    case 24: result = copy_value(&config->schema.oid_prefix, value); break;
    case 25: result = copy_value(&config->schema.name_prefix, value); break;
    case 17: /* Confirmation cannot be disabled. */
        result = strcasecmp(value, "yes") && strcasecmp(value, "true") ? -1 : 0;
        break;
    default: break;
    }
    if (result)
        fprintf(stderr, "[LDAP-PLUGIN] config line=%zu: invalid or unsupported value for %s\n",
                line_number, keys[index]);
    return result;
}

/* An explicitly selected config must exist. A missing default means system
 * mode; no fallback from invalid/inaccessible config. Never echo its values. */
static int read_config(LdapPluginConfig *config, unsigned *seen)
{
    const char *selected = getenv("AID_LDAP_PLUGIN_CONFIG");
    const char *path = selected ? selected : "/etc/aid/plugins/ldap.conf";
    if (path[0] != '/') {
        fprintf(stderr, "[LDAP-PLUGIN] config path must be absolute\n");
        return -1;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        if (!selected && errno == ENOENT) return 0;
        fprintf(stderr, "[LDAP-PLUGIN] cannot open config (errno=%d)\n", errno);
        return -1;
    }
    struct stat metadata;
    if (fstat(fd, &metadata) || !S_ISREG(metadata.st_mode) ||
        (metadata.st_uid != 0 && metadata.st_uid != geteuid()) ||
        (metadata.st_mode & 0077) || metadata.st_size > LDAP_PLUGIN_MAX_CONFIG) {
        fprintf(stderr, "[LDAP-PLUGIN] config rejected: requires a regular owner-only file within size limit\n");
        close(fd);
        return -1;
    }
    char buffer[LDAP_PLUGIN_MAX_CONFIG + 1];
    size_t used = 0;
    int result = -1;
    while (used < sizeof(buffer)) {
        ssize_t count = read(fd, buffer + used, sizeof(buffer) - used);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) {
            fprintf(stderr, "[LDAP-PLUGIN] config read failed (errno=%d)\n", errno);
            goto cleanup;
        }
        if (!count) break;
        used += (size_t)count;
    }
    if (used >= sizeof(buffer) || memchr(buffer, 0, used)) {
        fprintf(stderr, "[LDAP-PLUGIN] config exceeds size limit or contains NUL bytes\n");
        goto cleanup;
    }
    buffer[used] = 0;
    size_t line_number = 0;
    for (char *next = buffer; next;) {
        char *line = next;
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        ++line_number;
        line = trim(line);
        if (!*line || *line == '#' || *line == ';') continue;
        char *separator = strchr(line, '=');
        if (!separator) {
            fprintf(stderr, "[LDAP-PLUGIN] config line=%zu: expected name=value\n", line_number);
            goto cleanup;
        }
        *separator = 0;
        if (set_option(config, trim(line), trim(separator + 1), seen, line_number))
            goto cleanup;
    }
    result = 0;
cleanup:
    close(fd);
    volatile char *wipe = buffer;
    for (size_t index = 0; index < sizeof(buffer); ++index) wipe[index] = 0;
    return result;
}

static int valid_dn(const char *value)
{
    LDAPDN parsed = NULL;
    bool valid = value && *value && ldap_str2dn(value, &parsed, LDAP_DN_FORMAT_LDAPV3) == LDAP_SUCCESS;
    if (parsed) ldap_dnfree(parsed);
    return valid;
}

static int validate(const LdapPluginConfig *config)
{
    LDAPURLDesc *url = NULL;
    int result = -1;
    if (!config->server_uri || strpbrk(config->server_uri, "@ \t\r\n") ||
        ldap_url_parse(config->server_uri, &url) != LDAP_URL_SUCCESS || !url)
        goto done;
    if (!url->lud_host || !*url->lud_host ||
        (strcmp(url->lud_scheme, "ldap") && strcmp(url->lud_scheme, "ldaps")) ||
        (url->lud_dn && *url->lud_dn) || url->lud_attrs || url->lud_filter || url->lud_exts ||
        !valid_dn(config->base_dn) || !valid_dn(config->lookup_bind_dn) ||
        !config->lookup_password || !*config->lookup_password ||
        (config->ca_file && config->ca_file[0] != '/') ||
        config->timeout_seconds < 1 || config->timeout_seconds > 15 ||
        config->search_scope < LDAP_SCOPE_BASE || config->search_scope > LDAP_SCOPE_SUBTREE)
        goto done;
    result = 0;
done:
    if (url) ldap_free_urldesc(url);
    return result;
}

int ldap_plugin_config_load(LdapPluginContext *context, const AIDPluginHost *host)
{
    LdapPluginConfig *config = &context->config;
    config->use_system_ldap = true;
    config->allow_encrypted_udp = false;
    config->allow_ai_read = false;
    config->timeout_seconds = 5;
    config->search_scope = LDAP_SCOPE_SUBTREE;
    config->max_search_results = 25;
    unsigned seen = 0;
    if (read_config(config, &seen)) {
        fprintf(stderr, "[LDAP-PLUGIN] initialization refused: see configuration diagnostic above\n");
        return -1;
    }
    const char *password = getenv("AID_LDAP_PLUGIN_PASSWORD");
    if (config->use_system_ldap) {
        if ((seen & 0xfeu) || password) {
            fprintf(stderr, "[LDAP-PLUGIN] system mode cannot mix independent connection settings\n");
            return -1;
        }
        if (!host || host->struct_size < sizeof(*host) || !host->system_ldap) {
            fprintf(stderr, "[LDAP-PLUGIN] system LDAP unavailable; configure USE_SYSTEM_LDAP=No explicitly\n");
            return -1;
        }
        const AIDPluginSystemLdap *system = host->system_ldap;
        if (copy_value(&config->server_uri, system->server_uri) ||
            copy_value(&config->base_dn, system->base_dn) ||
            copy_value(&config->lookup_bind_dn, system->lookup_bind_dn) ||
            copy_value(&config->lookup_password, system->lookup_password) ||
            (system->ca_file && *system->ca_file && copy_value(&config->ca_file, system->ca_file)))
            return -1;
        config->timeout_seconds = system->timeout_seconds;
        config->search_scope = system->user_scope;
    } else if (password) {
        clear_password(config->lookup_password);
        config->lookup_password = NULL;
        if (copy_value(&config->lookup_password, password)) return -1;
    }
    const char *write_password = getenv("AID_LDAP_WRITE_PASSWORD");
    if (write_password) {
        clear_password(config->write_password);
        config->write_password = NULL;
        if (copy_value(&config->write_password, write_password)) return -1;
    }
    const char *schema_password = getenv("AID_LDAP_SCHEMA_PASSWORD");
    if (schema_password) {
        clear_password(config->schema.password);
        config->schema.password = NULL;
        if (copy_value(&config->schema.password, schema_password)) return -1;
    }
    if (validate(config)) {
        fprintf(stderr, "[LDAP-PLUGIN] invalid LDAP URI, DN, credentials or connection options\n");
        return -1;
    }
    if (config->allow_write &&
        (!valid_dn(config->write_base_dn) ||
         !ldap_plugin_dn_is_descendant(config->write_base_dn, config->base_dn) ||
         !valid_dn(config->write_bind_dn) ||
         !strcasecmp(config->write_bind_dn, config->lookup_bind_dn) ||
         !config->write_password || !*config->write_password)) {
        fprintf(stderr, "[LDAP-PLUGIN] writes require a separate delegated bind and a strict descendant write_base_dn\n");
        return -1;
    }
    if ((config->allow_delete || config->allow_rename) && !config->allow_write) {
        fprintf(stderr, "[LDAP-PLUGIN] delete/rename require ALLOW_WRITE=Yes\n");
        return -1;
    }
    if (config->schema.enabled && !ldap_plugin_schema_config_valid(config)) {
        fprintf(stderr, "[LDAP-PLUGIN] schema writes require separate credentials, format, schema base and owned OID/name prefixes\n");
        return -1;
    }
    return 0;
}
