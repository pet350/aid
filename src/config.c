// Part of aid the Artificial intelligence Daemon
// config.c
// functions for handling configuration file 
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <errno.h>

#include "config.h"
#include "crypto.h"
#include "logging.h"
#include "ldap_auth.h"
#include "ai_retry.h"
#include "session_memory.h"
#include <openssl/crypto.h>

static char *trim(char *text)
{
    while (*text && isspace((unsigned char)*text)) text++;
    char *end_of_text = text + strlen(text);
    while (end_of_text > text && isspace((unsigned char)end_of_text[-1])) *--end_of_text = 0;
    return text;
}

static gboolean boolean_value(const char *value)
{
    return !strcasecmp(value,"1") || !strcasecmp(value,"yes") ||
           !strcasecmp(value,"true") || !strcasecmp(value,"on");
}

static gchar parity_value(const char *value)
{
    if (!strcasecmp(value,"even")) return 'E';
    if (!strcasecmp(value,"odd")) return 'O';
    return 'N';
}

static void set_string(gchar **destination, const char *value)
{
    free(*destination);
    *destination = strdup(value);
}

static int ldap_scope_value(const char *value)
{
    if (!strcasecmp(value, "base")) return 0;
    if (!strcasecmp(value, "one") || !strcasecmp(value, "onelevel")) return 1;
    if (!strcasecmp(value, "sub") || !strcasecmp(value, "subtree")) return 2;
    return -1;
}

static int config_ldap_value(DaemonContext *dc, const char *key, const char *value)
{
    AidLdapConfig *config = &dc->ldap.config;
    if (!strcasecmp(key, "enabled") || !strcasecmp(key, "allow_legacy_encrypted")) {
        gboolean enabled = boolean_value(value);
        if (!enabled && strcasecmp(value, "false") && strcasecmp(value, "no") &&
            strcasecmp(value, "off") && strcmp(value, "0")) return -1;
        if (!strcasecmp(key, "enabled")) dc->ldap.enabled = enabled;
        else config->allow_legacy_encrypted = enabled;
    } else if (!strcasecmp(key, "server_uri")) set_string(&config->server_uri, value);
    else if (!strcasecmp(key, "base_dn")) set_string(&config->base_dn, value);
    else if (!strcasecmp(key, "user_ou")) set_string(&config->user_ou, value);
    else if (!strcasecmp(key, "group_ou")) set_string(&config->group_ou, value);
    else if (!strcasecmp(key, "username_attribute")) set_string(&config->username_attribute, value);
    else if (!strcasecmp(key, "required_group")) set_string(&config->required_group, value);
    else if (!strcasecmp(key, "lookup_bind_dn")) set_string(&config->lookup_bind_dn, value);
    else if (!strcasecmp(key, "lookup_password")) {
        if (config->lookup_password)
            OPENSSL_cleanse(config->lookup_password, strlen(config->lookup_password));
        set_string(&config->lookup_password, value);
    } else if (!strcasecmp(key, "ca_file")) set_string(&config->ca_file, value);
    else if (!strcasecmp(key, "user_scope")) {
        config->user_scope = ldap_scope_value(value);
        if (config->user_scope < 0) return -1;
    } else if (!strcasecmp(key, "group_scope")) {
        config->group_scope = ldap_scope_value(value);
        if (config->group_scope < 0) return -1;
    } else if (!strcasecmp(key, "timeout_seconds")) {
        char *end = NULL;
        long timeout = strtol(value, &end, 10);
        if (end == value || *end || timeout < 1 || timeout > 15) return -1;
        config->timeout_seconds = (int)timeout;
    } else return -1;
    return 0;
}

static gboolean valid_listener_name(const char *name)
{
    if (!name || !*name || strlen(name) > 64) return FALSE;
    for (const unsigned char *character = (const unsigned char *)name; *character; character++) {
        if (!( (*character >= 'a' && *character <= 'z') ||
               (*character >= '0' && *character <= '9') || *character == '-')) return FALSE;
    }
    return TRUE;
}

static AidListener *config_listener(DaemonContext *daemon_context, const char *name)
{
    for (int listener_index = 0; listener_index < daemon_context->listeners.count; listener_index++) {
        AidListener *listener = &daemon_context->listeners.entries[listener_index];
        if (listener->name && !strcmp(listener->name, name)) return listener;
    }
    if (daemon_context->listeners.count >= AID_MAX_LISTENERS) return NULL;

    AidListener *listener = &daemon_context->listeners.entries[daemon_context->listeners.count++];
    memset(listener, 0, sizeof(*listener));
    listener->initialized = TRUE;
    listener->enabled = TRUE;
    listener->type = AID_IO_UDP;
    listener->udp_port = 5555;
    listener->baud = 115200;
    listener->data_bits = 8;
    listener->stop_bits = 1;
    listener->parity = 'N';
    listener->fd = -1;
    listener->name = strdup(name);
    listener->terminator = strdup("\\n");
    listener->response_terminator = strdup("\\n");
    if (!listener->name || !listener->terminator || !listener->response_terminator) return NULL;
    return listener;
}

static int config_listener_value(DaemonContext *daemon_context, AidListener *listener,
                                 const char *key, const char *value)
{
    if (!strcasecmp(key, "type")) {
        if (!strcasecmp(value, "udp")) listener->type = AID_IO_UDP;
        else if (!strcasecmp(value, "unix") || !strcasecmp(value, "socket")) listener->type = AID_IO_UNIX;
        else if (!strcasecmp(value, "serial") || !strcasecmp(value, "com")) listener->type = AID_IO_SERIAL;
        else { daemon_context_error(daemon_context, "listener '%s': unknown type '%s'", listener->name, value); return -1; }
    } else if (!strcasecmp(key, "enabled")) listener->enabled = boolean_value(value);
    else if (!strcasecmp(key, "bind") || !strcasecmp(key, "address") || !strcasecmp(key, "bind_address")) set_string(&listener->bind_address, value);
    else if (!strcasecmp(key, "port") || !strcasecmp(key, "udp_port")) listener->udp_port = atoi(value);
    else if (!strcasecmp(key, "path") || !strcasecmp(key, "socket") || !strcasecmp(key, "unix_socket")) set_string(&listener->unix_path, value);
    else if (!strcasecmp(key, "device") || !strcasecmp(key, "serial_device")) set_string(&listener->serial_device, value);
    else if (!strcasecmp(key, "baud") || !strcasecmp(key, "serial_baud")) listener->baud = atoi(value);
    else if (!strcasecmp(key, "data_bits") || !strcasecmp(key, "serial_data_bits")) listener->data_bits = atoi(value);
    else if (!strcasecmp(key, "stop_bits") || !strcasecmp(key, "serial_stop_bits")) listener->stop_bits = atoi(value);
    else if (!strcasecmp(key, "parity") || !strcasecmp(key, "serial_parity")) {
        if (!strcasecmp(value, "none")) listener->parity = 'N';
        else if (!strcasecmp(value, "even")) listener->parity = 'E';
        else if (!strcasecmp(value, "odd")) listener->parity = 'O';
        else { daemon_context_error(daemon_context, "listener '%s': invalid parity '%s'", listener->name, value); return -1; }
    }
    else if (!strcasecmp(key, "terminator") || !strcasecmp(key, "serial_terminator")) set_string(&listener->terminator, value);
    else if (!strcasecmp(key, "response_terminator") || !strcasecmp(key, "serial_response_terminator")) set_string(&listener->response_terminator, value);
    else if (!strcasecmp(key, "encryption") || !strcasecmp(key, "encryption_enabled")) {
        listener->encryption_enabled = boolean_value(value);
        listener->encryption_override_set = TRUE;
    } else {
        AID_WARN(daemon_context, "CONFIG", "unknown listener key '%s' for '%s'", key, listener->name);
    }
    return 0;
}

int aid_config_load(DaemonContext *dc, const char *path)
{
    FILE *config_file = fopen(path, "r");
    if (!config_file) {
        daemon_context_error(dc,"cannot open config %s: %s",path,strerror(errno));
        return -1;
    }

    set_string(&dc->files.config_file,path);
    char line[8192];
    int line_number=0;
    AidListener *current_listener = NULL;
    gboolean ldap_section = FALSE;

    while (fgets(line,sizeof(line),config_file)) {
        line_number++;
        char *line_text=trim(line);
        if (!*line_text || *line_text=='#' || *line_text==';') continue;

        if (*line_text == '[') {
            char *close_bracket = strchr(line_text, ']');
            if (!close_bracket) {
                AID_WARN(dc, "CONFIG", "config:%d: malformed section header", line_number);
                current_listener = NULL;
                continue;
            }
            *close_bracket = '\0';
            char *section = trim(line_text + 1);
            current_listener = NULL;
            ldap_section = !strcasecmp(section, "ldap");
            if (ldap_section) continue;
            const char *listener_name = NULL;
            if (!strncasecmp(section, "listener:", 9)) listener_name = trim(section + 9);
            else if (!strncasecmp(section, "listener ", 9)) listener_name = trim(section + 9);
            else if (!strncasecmp(section, "listener.", 9)) listener_name = trim(section + 9);
            if (listener_name && *listener_name) {
                if (!valid_listener_name(listener_name)) {
                    daemon_context_error(dc, "config:%d: invalid listener name '%s' (use lowercase letters, digits, and hyphens; max 64 characters)", line_number, listener_name);
                    fclose(config_file);
                    return -1;
                }
                current_listener = config_listener(dc, listener_name);
                if (!current_listener) {
                    daemon_context_error(dc, "config:%d: too many listeners or allocation failure", line_number);
                    fclose(config_file);
                    return -1;
                }
            } else if (strcasecmp(section, "global") && *section) {
                AID_DEBUG(dc, "CONFIG", "config:%d: ignoring unknown section [%s]", line_number, section);
            }
            continue;
        }

        char *equals_sign = strchr(line_text, '=');
        if (!equals_sign) {
            AID_WARN(dc, "CONFIG", "config:%d: ignoring malformed line", line_number);
            continue;
        }
        *equals_sign = '\0';
        char *config_key = trim(line_text);
        char *config_value = trim(equals_sign + 1);
        if (ldap_section) {
            if (config_ldap_value(dc, config_key, config_value)) {
                daemon_context_error(dc, "config:%d: invalid LDAP setting '%s'", line_number, config_key);
                fclose(config_file);
                return -1;
            }
            continue;
        }
        if (current_listener) {
            if (config_listener_value(dc, current_listener, config_key, config_value) != 0) { fclose(config_file); return -1; }
            continue;
        }

        if (!strcasecmp(config_key,"foreground")) dc->runtime.foreground=boolean_value(config_value);
        else if (!strcasecmp(config_key,"verbose")) dc->runtime.verbose=boolean_value(config_value);
        else if (!strcasecmp(config_key,"debug")) dc->runtime.debug=boolean_value(config_value);
        else if (!strcasecmp(config_key,"plugins_enabled")) dc->plugins.enabled=boolean_value(config_value);
        else if (!strcasecmp(config_key,"ai_tools_enabled")) dc->plugins.ai_tools_enabled=boolean_value(config_value);
        else if (!strcasecmp(config_key,"plugin_directory")) set_string(&dc->plugins.directory,config_value);
        else if (!strcasecmp(config_key,"max_sessions")) dc->runtime.max_sessions=atoi(config_value);
        else if (!strcasecmp(config_key,"session_idle_timeout")) {
            if (aid_memory_parse_size(config_value, 0, AID_MAX_SESSION_IDLE_TIMEOUT, &dc->runtime.session_idle_timeout)) {
                daemon_context_error(dc, "config:%d: invalid session_idle_timeout", line_number);
                fclose(config_file);
                return -1;
            }
        }
        else if (!strcasecmp(config_key,"max_ai_workers")) { dc->runtime.max_ai_workers=atoi(config_value); dc->runtime.max_ai_workers_explicit=TRUE; }
        else if (!strcasecmp(config_key,"max_queued_requests")) dc->runtime.max_queued_requests=atoi(config_value);
        else if (!strcasecmp(config_key,"max_listeners")) dc->runtime.max_listeners=atoi(config_value);
        else if (!strcasecmp(config_key,"session_history_max") ||
                 !strcasecmp(config_key,"session_history_turns") ||
                 !strcasecmp(config_key,"session_history_enabled") ||
                 !strcasecmp(config_key,"memory_summary_enabled") ||
                 !strcasecmp(config_key,"memory_summary_threshold") ||
                 !strcasecmp(config_key,"memory_summary_max")) {
            const char *setting = !strcasecmp(config_key,"session_history_max") ? "bytes" :
                !strcasecmp(config_key,"session_history_turns") ? "turns" :
                !strcasecmp(config_key,"session_history_enabled") ? "enabled" :
                !strcasecmp(config_key,"memory_summary_enabled") ? "summary-enabled" :
                !strcasecmp(config_key,"memory_summary_threshold") ? "summary-threshold" : "summary-bytes";
            if (aid_session_memory_setting(dc, setting, config_value)) {
                daemon_context_error(dc, "config:%d: invalid %s", line_number, config_key);
                fclose(config_file);
                return -1;
            }
        }
        else if (!strcasecmp(config_key,"pid_file")) set_string(&dc->files.pid_file,config_value);
        else if (!strcasecmp(config_key,"log_file")) set_string(&dc->files.log_file,config_value);
        else if (!strcasecmp(config_key,"io_type")) {
            if (!strcasecmp(config_value,"unix")) dc->io.type=AID_IO_UNIX;
            else if (!strcasecmp(config_value,"serial")) dc->io.type=AID_IO_SERIAL;
            else if (!strcasecmp(config_value,"udp")) dc->io.type=AID_IO_UDP;
            else { daemon_context_error(dc,"unknown io_type '%s'",config_value); fclose(config_file); return -1; }
        }
        else if (!strcasecmp(config_key,"unix_socket")) set_string(&dc->io.unix_path,config_value);
        else if (!strcasecmp(config_key,"udp_bind_address")) set_string(&dc->io.bind_address,config_value);
        else if (!strcasecmp(config_key,"udp_port")) dc->io.udp_port=atoi(config_value);
        else if (!strcasecmp(config_key,"serial_device")) set_string(&dc->io.serial_device,config_value);
        else if (!strcasecmp(config_key,"serial_baud")) dc->io.baud=atoi(config_value);
        else if (!strcasecmp(config_key,"serial_data_bits")) dc->io.data_bits=atoi(config_value);
        else if (!strcasecmp(config_key,"serial_stop_bits")) dc->io.stop_bits=atoi(config_value);
        else if (!strcasecmp(config_key,"serial_parity")) dc->io.parity=parity_value(config_value);
        else if (!strcasecmp(config_key,"serial_terminator")) set_string(&dc->io.terminator,config_value);
        else if (!strcasecmp(config_key,"serial_response_terminator") || !strcasecmp(config_key,"response_terminator")) set_string(&dc->io.response_terminator,config_value);
        else if (!strcasecmp(config_key,"provider")) set_string(&dc->provider.provider,config_value);
        else if (!strcasecmp(config_key,"model")) set_string(&dc->provider.model,config_value);
        else if (!strcasecmp(config_key,"provider_base_url")) set_string(&dc->provider.base_url,config_value);
        else if (!strcasecmp(config_key,"provider_endpoint")) set_string(&dc->provider.endpoint,config_value);
        else if (!strcasecmp(config_key,"provider_auth_header")) set_string(&dc->provider.auth_header,config_value);
        else if (!strcasecmp(config_key,"provider_auth_scheme")) set_string(&dc->provider.auth_scheme,config_value);
        else if (!strcasecmp(config_key,"provider_query_key")) set_string(&dc->provider.query_key_name,config_value);
        else if (!strcasecmp(config_key,"provider_api_key_in_query")) dc->provider.api_key_in_query=boolean_value(config_value);
        else if (!strcasecmp(config_key,"master_key")) set_string(&dc->security.master_key,config_value);
        else if (!strcasecmp(config_key,"enable_password_hash")) set_string(&dc->security.enable_password_hash,config_value);
        else if (!strcasecmp(config_key,"api_key")) set_string(&dc->provider.api_key,config_value);
        else if (!strcasecmp(config_key,"api_key_encrypted")) set_string(&dc->security.encrypted_api_key,config_value);
        else if (!strcasecmp(config_key,"encryption_enabled")) dc->security.enabled=boolean_value(config_value);
        else if (!strcasecmp(config_key,"auto_chunk_enabled")) dc->chunk.enabled=boolean_value(config_value);
        else if (!strcasecmp(config_key,"auto_chunk_max")) dc->chunk.max_chunk=(size_t)strtoull(config_value,NULL,10);
        else if (!strcasecmp(config_key,"auto_chunk_overlap")) dc->chunk.overlap=(size_t)strtoull(config_value,NULL,10);
        else if (!strcasecmp(config_key,"ai_retry_enabled")) dc->retry.enabled=boolean_value(config_value);
        else if (!strcasecmp(config_key, "ai_retry_max_retries") ||
                 !strcasecmp(config_key, "ai_retry_delay_sec")) {
            gboolean is_count = !strcasecmp(config_key, "ai_retry_max_retries");
            int maximum = is_count ? AID_RETRY_MAX_RETRIES : AID_RETRY_MAX_BASE_DELAY;
            gint *destination = is_count ? &dc->retry.max_retries : &dc->retry.delay_sec;
            if (aid_retry_parse_value(config_value, maximum, destination) != 0) {
                daemon_context_error(dc, "config:%d: %s must be an integer in range 0-%d",
                                     line_number, config_key, maximum);
                fclose(config_file);
                return -1;
            }
        }
        else AID_DEBUG(dc,"CONFIG","config:%d: unknown key '%s'",line_number,config_key);
    }

    fclose(config_file);
    return 0;
}

int aid_config_finalize(DaemonContext *dc)
{
    if (dc->runtime.max_sessions < 1 || dc->runtime.max_sessions > AID_MAX_SESSIONS) {
        daemon_context_error(dc, "max_sessions must be between 1 and %d", AID_MAX_SESSIONS);
        return -1;
    }
    if (dc->runtime.max_ai_workers > dc->runtime.max_sessions && !dc->runtime.max_ai_workers_explicit)
        dc->runtime.max_ai_workers = dc->runtime.max_sessions;
    if (dc->runtime.max_ai_workers < 1 || dc->runtime.max_ai_workers > dc->runtime.max_sessions) {
        daemon_context_error(dc, "max_ai_workers must be between 1 and max_sessions (%d)", dc->runtime.max_sessions);
        return -1;
    }
    if (dc->runtime.max_queued_requests < 1 || dc->runtime.max_queued_requests > 1024) {
        daemon_context_error(dc, "max_queued_requests must be between 1 and 1024");
        return -1;
    }
    if (dc->runtime.max_listeners < 1 || dc->runtime.max_listeners > AID_MAX_LISTENERS) {
        daemon_context_error(dc, "max_listeners must be between 1 and %d", AID_MAX_LISTENERS);
        return -1;
    }
    if (dc->listeners.count > dc->runtime.max_listeners) {
        daemon_context_error(dc, "configured listeners (%d) exceeds max_listeners (%d)",
                             dc->listeners.count, dc->runtime.max_listeners);
        return -1;
    }
    if (dc->retry.max_retries < 0 || dc->retry.max_retries > AID_RETRY_MAX_RETRIES) {
        daemon_context_error(dc, "ai_retry_max_retries must be between 0 and %d", AID_RETRY_MAX_RETRIES);
        return -1;
    }
    if (dc->retry.delay_sec < 0 || dc->retry.delay_sec > AID_RETRY_MAX_BASE_DELAY) {
        daemon_context_error(dc, "ai_retry_delay_sec must be between 0 and %d", AID_RETRY_MAX_BASE_DELAY);
        return -1;
    }
    if (aid_ldap_validate(dc) < 0) return -1;
    const char *api_key_env=getenv("AID_API_KEY");
    if (api_key_env && *api_key_env) set_string(&dc->provider.api_key,api_key_env);

    const char *encrypted_env=getenv("AID_API_KEY_ENCRYPTED");
    if (encrypted_env && *encrypted_env) set_string(&dc->security.encrypted_api_key,encrypted_env);

    if (dc->security.encrypted_api_key && *dc->security.encrypted_api_key) {
        char *plaintext_key=aid_hex_to_decrypt(dc->security.encrypted_api_key,dc->security.master_key ? dc->security.master_key : "");
        if (!plaintext_key) {
            daemon_context_error(dc,"could not decrypt api_key_encrypted");
            return -1;
        }
        free(dc->provider.api_key);
        dc->provider.api_key=plaintext_key;
    }
    return 0;
}

void aid_config_dump(const DaemonContext *dc)
{
    const char *io = dc->io.type==AID_IO_UNIX ? "unix" : dc->io.type==AID_IO_SERIAL ? "serial" : "udp";
    printf("ldap.enabled=%s\n", dc->ldap.enabled ? "true" : "false");
#ifdef WITH_LDAP
    printf("ldap.compiled=true\n");
#else
    printf("ldap.compiled=false\n");
#endif
    printf("ldap.lookup_password_configured=%s\n", dc->ldap.config.lookup_password && *dc->ldap.config.lookup_password ? "yes" : "no");
    printf("ldap.allow_legacy_encrypted=%s\n", dc->ldap.config.allow_legacy_encrypted ? "true" : "false");
    printf("plugins.enabled=%s\n", dc->plugins.enabled ? "true" : "false");
    printf("plugins.ai_tools_enabled=%s\n", dc->plugins.ai_tools_enabled ? "true" : "false");
    printf("plugins.directory=%s\n", dc->plugins.directory ? dc->plugins.directory : "");
    printf("runtime.foreground=%s\n",dc->runtime.foreground?"true":"false");
    printf("runtime.verbose=%s\n",dc->runtime.verbose?"true":"false");
    printf("runtime.debug=%s\n",dc->runtime.debug?"true":"false");
    printf("runtime.max_sessions=%d\n",dc->runtime.max_sessions);
    printf("runtime.session_idle_timeout=%zu\n",dc->runtime.session_idle_timeout);
    printf("runtime.max_ai_workers=%d\n",dc->runtime.max_ai_workers);
    printf("runtime.max_queued_requests=%d\n",dc->runtime.max_queued_requests);
    printf("runtime.max_listeners=%d\n",dc->runtime.max_listeners);
    printf("runtime.session_history_max=%zu\n",dc->memory.max_bytes);
    printf("memory.enabled=%s\nmemory.max_turns=%zu\n", dc->memory.enabled ? "true" : "false", dc->memory.max_turns);
    printf("memory.summary.enabled=%s\nmemory.summary.threshold=%zu\nmemory.summary.max_bytes=%zu\n",
           dc->memory.summary.enabled ? "true" : "false", dc->memory.summary.threshold, dc->memory.summary.max_bytes);
    printf("io.type=%s\n",io);
    printf("io.unix_socket=%s\n",dc->io.unix_path?dc->io.unix_path:"");
    printf("io.udp_bind=%s\n",dc->io.bind_address?dc->io.bind_address:"");
    printf("io.udp_port=%d\n",dc->io.udp_port);
    printf("io.serial_device=%s\n",dc->io.serial_device?dc->io.serial_device:"");
    printf("io.serial_baud=%d\n",dc->io.baud);
    printf("io.serial_data_bits=%d\n",dc->io.data_bits);
    printf("io.serial_stop_bits=%d\n",dc->io.stop_bits);
    printf("io.serial_parity=%c\n",dc->io.parity);
    printf("io.encryption=%s\n",dc->security.enabled?"enabled":"disabled");
    printf("listeners.count=%d\n", dc->listeners.count);
    for (int listener_index = 0; listener_index < dc->listeners.count; listener_index++) {
        const AidListener *listener = &dc->listeners.entries[listener_index];
        const char *listener_type = listener->type == AID_IO_UNIX ? "unix" : listener->type == AID_IO_SERIAL ? "serial" : "udp";
        printf("listener.%s.type=%s\n", listener->name ? listener->name : "", listener_type);
        printf("listener.%s.enabled=%s\n", listener->name ? listener->name : "", listener->enabled ? "true" : "false");
        printf("listener.%s.encryption=%s\n", listener->name ? listener->name : "", listener->encryption_enabled ? "enabled" : "disabled");
        if (listener->type == AID_IO_UDP) printf("listener.%s.endpoint=%s:%d\n", listener->name ? listener->name : "", listener->bind_address ? listener->bind_address : "0.0.0.0", listener->udp_port);
        else if (listener->type == AID_IO_UNIX) printf("listener.%s.endpoint=%s\n", listener->name ? listener->name : "", listener->unix_path ? listener->unix_path : "");
        else printf("listener.%s.endpoint=%s baud=%d\n", listener->name ? listener->name : "", listener->serial_device ? listener->serial_device : "", listener->baud);
    }
    printf("security.enable_password_configured=%s\n",dc->security.enable_password_hash && *dc->security.enable_password_hash ? "yes" : "no");
    printf("provider=%s\n",dc->provider.provider?dc->provider.provider:"");
    printf("model=%s\n",dc->provider.model?dc->provider.model:"");
    printf("base_url=%s\n",dc->provider.base_url?dc->provider.base_url:"");
    printf("chunk.enabled=%s\n",dc->chunk.enabled?"true":"false");
    printf("chunk.max=%zu\n",dc->chunk.max_chunk);
    printf("chunk.overlap=%zu\n",dc->chunk.overlap);
    printf("retry.enabled=%s\n",dc->retry.enabled?"true":"false");
    printf("retry.max=%d\n",dc->retry.max_retries);
    printf("retry.delay=%d\n",dc->retry.delay_sec);
}
