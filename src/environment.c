// Part of aid the Artificial intelligence Daemon
// environment.c
// functions for handling environment variables
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#include "environment.h"
#include "ai_retry.h"
#include "session_memory.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <openssl/crypto.h>

static const char *environment_value_for(const char *name)
{
    const char *environment_value = getenv(name);
    return (environment_value && *environment_value) ? environment_value : NULL;
}

static gboolean boolean_env(const char *name, gboolean current)
{
    const char *environment_value = environment_value_for(name);
    if (!environment_value) return current;
    if (!strcasecmp(environment_value,"1") || !strcasecmp(environment_value,"true") ||
        !strcasecmp(environment_value,"yes") || !strcasecmp(environment_value,"on")) return TRUE;
    if (!strcasecmp(environment_value,"0") || !strcasecmp(environment_value,"false") ||
        !strcasecmp(environment_value,"no") || !strcasecmp(environment_value,"off")) return FALSE;
    return current;
}

static void replace_string_environment(gchar **destination, const char *name)
{
    const char *environment_value = environment_value_for(name);
    if (environment_value) { free(*destination); *destination = strdup(environment_value); }
}

static void replace_integer_environment(gint *destination, const char *name)
{
    const char *environment_value = environment_value_for(name);
    if (environment_value) *destination = (gint)strtoll(environment_value,NULL,10);
}

static void replace_size_environment(size_t *destination, const char *name)
{
    const char *environment_value = environment_value_for(name);
    if (environment_value) *destination = (size_t)strtoull(environment_value,NULL,10);
}

int aid_environment_apply(DaemonContext *daemon_context)
{
    const char *ldap_password = environment_value_for("AID_LDAP_LOOKUP_PASSWORD");
    if (ldap_password) {
        if (daemon_context->ldap.config.lookup_password)
            OPENSSL_cleanse(daemon_context->ldap.config.lookup_password,
                            strlen(daemon_context->ldap.config.lookup_password));
        replace_string_environment(&daemon_context->ldap.config.lookup_password, "AID_LDAP_LOOKUP_PASSWORD");
    }
    daemon_context->runtime.help_requested = boolean_env("AID_HELP", daemon_context->runtime.help_requested);
    daemon_context->runtime.version_requested = boolean_env("AID_VERSION", daemon_context->runtime.version_requested);
    daemon_context->runtime.dump_config = boolean_env("AID_DUMP_CONFIG", daemon_context->runtime.dump_config);

    daemon_context->plugins.enabled = boolean_env("AID_PLUGINS_ENABLED", daemon_context->plugins.enabled);
    daemon_context->plugins.ai_tools_enabled = boolean_env("AID_AI_TOOLS_ENABLED", daemon_context->plugins.ai_tools_enabled);
    replace_string_environment(&daemon_context->plugins.directory, "AID_PLUGIN_DIRECTORY");
    daemon_context->runtime.foreground = boolean_env("AID_FOREGROUND", daemon_context->runtime.foreground);
    daemon_context->runtime.verbose = boolean_env("AID_VERBOSE", daemon_context->runtime.verbose);
    daemon_context->runtime.debug = boolean_env("AID_DEBUG", daemon_context->runtime.debug);
    replace_integer_environment(&daemon_context->runtime.max_sessions,"AID_MAX_SESSIONS");
    const char *idle_timeout = getenv("AID_SESSION_IDLE_TIMEOUT");
    if (idle_timeout && aid_memory_parse_size(idle_timeout, 0, AID_MAX_SESSION_IDLE_TIMEOUT,
                                               &daemon_context->runtime.session_idle_timeout)) {
        daemon_context_error(daemon_context, "invalid AID_SESSION_IDLE_TIMEOUT");
        return -1;
    }
    if (environment_value_for("AID_MAX_AI_WORKERS")) daemon_context->runtime.max_ai_workers_explicit = TRUE;
    replace_integer_environment(&daemon_context->runtime.max_ai_workers,"AID_MAX_AI_WORKERS");
    replace_integer_environment(&daemon_context->runtime.max_queued_requests,"AID_MAX_QUEUED_REQUESTS");
    replace_integer_environment(&daemon_context->runtime.max_listeners,"AID_MAX_LISTENERS");
    const char *memory_env_names[] = {"AID_SESSION_HISTORY", "AID_SESSION_HISTORY_TURNS", "AID_SESSION_HISTORY_ENABLED", "AID_MEMORY_SUMMARY_ENABLED", "AID_MEMORY_SUMMARY_THRESHOLD", "AID_MEMORY_SUMMARY_MAX"};
    const char *memory_settings[] = {"bytes", "turns", "enabled", "summary-enabled", "summary-threshold", "summary-bytes"};
    for (size_t index = 0; index < sizeof(memory_env_names)/sizeof(memory_env_names[0]); ++index) {
        const char *value = getenv(memory_env_names[index]);
        if (value && aid_session_memory_setting(daemon_context, memory_settings[index], value)) {
            daemon_context_error(daemon_context, "invalid %s", memory_env_names[index]);
            return -1;
        }
    }
    if (daemon_context->runtime.max_sessions < 1 || daemon_context->runtime.max_sessions > AID_MAX_SESSIONS) {
        daemon_context_error(daemon_context,"AID_MAX_SESSIONS must be between 1 and %d",AID_MAX_SESSIONS);
        return -1;
    }
    if (daemon_context->runtime.max_ai_workers > daemon_context->runtime.max_sessions && !daemon_context->runtime.max_ai_workers_explicit)
        daemon_context->runtime.max_ai_workers = daemon_context->runtime.max_sessions;
    if (daemon_context->runtime.max_ai_workers < 1 || daemon_context->runtime.max_ai_workers > daemon_context->runtime.max_sessions) {
        daemon_context_error(daemon_context,"AID_MAX_AI_WORKERS must be between 1 and max sessions (%d)",daemon_context->runtime.max_sessions);
        return -1;
    }
    if (daemon_context->runtime.max_queued_requests < 1 || daemon_context->runtime.max_queued_requests > 1024) {
        daemon_context_error(daemon_context,"AID_MAX_QUEUED_REQUESTS must be between 1 and 1024");
        return -1;
    }
    if (daemon_context->runtime.max_listeners < 1 || daemon_context->runtime.max_listeners > AID_MAX_LISTENERS) {
        daemon_context_error(daemon_context,"AID_MAX_LISTENERS must be between 1 and %d",AID_MAX_LISTENERS);
        return -1;
    }
    if (daemon_context->listeners.count > daemon_context->runtime.max_listeners) {
        daemon_context_error(daemon_context,"configured listeners (%d) exceeds AID_MAX_LISTENERS (%d)",daemon_context->listeners.count,daemon_context->runtime.max_listeners);
        return -1;
    }

    const char *environment_value = environment_value_for("AID_IO");
    if (environment_value) {
        if (!strcasecmp(environment_value,"unix")) daemon_context->io.type=AID_IO_UNIX;
        else if (!strcasecmp(environment_value,"serial")) daemon_context->io.type=AID_IO_SERIAL;
        else if (!strcasecmp(environment_value,"udp")) daemon_context->io.type=AID_IO_UDP;
        else { daemon_context_error(daemon_context,"invalid AID_IO value '%s'",environment_value); return -1; }
    }

    replace_string_environment(&daemon_context->io.unix_path,"AID_UNIX_SOCKET");
    replace_string_environment(&daemon_context->io.bind_address,"AID_UDP_BIND");
    replace_integer_environment(&daemon_context->io.udp_port,"AID_UDP_PORT");
    replace_string_environment(&daemon_context->io.serial_device,"AID_SERIAL_DEVICE");
    replace_integer_environment(&daemon_context->io.baud,"AID_SERIAL_BAUD");
    replace_integer_environment(&daemon_context->io.data_bits,"AID_SERIAL_DATA_BITS");
    replace_integer_environment(&daemon_context->io.stop_bits,"AID_SERIAL_STOP_BITS");

    environment_value=environment_value_for("AID_SERIAL_PARITY");
    if (environment_value) {
        if (!strcasecmp(environment_value,"none")) daemon_context->io.parity='N';
        else if (!strcasecmp(environment_value,"even")) daemon_context->io.parity='E';
        else if (!strcasecmp(environment_value,"odd")) daemon_context->io.parity='O';
        else { daemon_context_error(daemon_context,"invalid AID_SERIAL_PARITY value '%s'",environment_value); return -1; }
    }

    replace_string_environment(&daemon_context->io.terminator,"AID_SERIAL_TERMINATOR");
    replace_string_environment(&daemon_context->io.response_terminator,"AID_RESPONSE_TERMINATOR");

    replace_string_environment(&daemon_context->provider.provider,"AID_PROVIDER");
    replace_string_environment(&daemon_context->provider.model,"AID_MODEL");
    replace_string_environment(&daemon_context->provider.base_url,"AID_BASE_URL");
    replace_string_environment(&daemon_context->provider.endpoint,"AID_ENDPOINT");

    daemon_context->security.enabled = boolean_env("AID_ENCRYPT", daemon_context->security.enabled);
    replace_string_environment(&daemon_context->security.master_key,"AID_MASTER_KEY");
    replace_string_environment(&daemon_context->security.enable_password_hash,"AID_ENABLE_PASSWORD_HASH");

    replace_size_environment(&daemon_context->chunk.max_chunk,"AID_MAX_CHUNK");
    replace_size_environment(&daemon_context->chunk.overlap,"AID_CHUNK_OVERLAP");
    daemon_context->chunk.enabled = boolean_env("AID_AUTO_CHUNK", daemon_context->chunk.enabled);

    /* Explicitly set empty strings are invalid, not absent. */
    const char *retry_count = getenv("AID_RETRIES");
    if (retry_count && aid_retry_parse_value(retry_count, AID_RETRY_MAX_RETRIES,
                                            &daemon_context->retry.max_retries) != 0) {
        daemon_context_error(daemon_context, "AID_RETRIES must be an integer in range 0-%d",
                             AID_RETRY_MAX_RETRIES);
        return -1;
    }
    const char *retry_delay = getenv("AID_RETRY_DELAY");
    if (retry_delay && aid_retry_parse_value(retry_delay, AID_RETRY_MAX_BASE_DELAY,
                                            &daemon_context->retry.delay_sec) != 0) {
        daemon_context_error(daemon_context, "AID_RETRY_DELAY must be an integer in range 0-%d",
                             AID_RETRY_MAX_BASE_DELAY);
        return -1;
    }
    daemon_context->retry.enabled = boolean_env("AID_RETRY_ENABLED", daemon_context->retry.enabled);

    replace_string_environment(&daemon_context->files.pid_file,"AID_PID_FILE");
    replace_string_environment(&daemon_context->files.log_file,"AID_LOG_FILE");

    for (int listener_index = 0; listener_index < daemon_context->listeners.count; listener_index++) {
        AidListener *listener = &daemon_context->listeners.entries[listener_index];
        char prefix[160];
        size_t prefix_length = 0;
        prefix_length += (size_t)snprintf(prefix + prefix_length, sizeof(prefix) - prefix_length, "AID_LISTENER_");
        for (const unsigned char *character = (const unsigned char *)(listener->name ? listener->name : "");
             *character && prefix_length + 2 < sizeof(prefix); character++) {
            char normalized = ((*character >= 'a' && *character <= 'z') ? (char)(*character - 'a' + 'A') :
                              ((*character >= 'A' && *character <= 'Z') || (*character >= '0' && *character <= '9') ? (char)*character : '_'));
            prefix[prefix_length++] = normalized;
        }
        prefix[prefix_length] = '\0';
        struct ListenerEnv { const char *suffix; const char *field; } fields[] = {
            {"_TYPE", "type"}, {"_ENABLED", "enabled"}, {"_BIND", "bind"}, {"_PORT", "port"},
            {"_PATH", "path"}, {"_DEVICE", "device"}, {"_BAUD", "baud"},
            {"_DATA_BITS", "data_bits"}, {"_STOP_BITS", "stop_bits"}, {"_PARITY", "parity"},
            {"_TERMINATOR", "terminator"}, {"_RESPONSE_TERMINATOR", "response_terminator"},
            {"_ENCRYPTION", "encryption"}
        };
        for (size_t field_index = 0; field_index < sizeof(fields)/sizeof(fields[0]); field_index++) {
            char variable_name[220];
            snprintf(variable_name, sizeof(variable_name), "%s%s", prefix, fields[field_index].suffix);
            const char *value = environment_value_for(variable_name);
            if (!value) continue;
            if (!strcmp(fields[field_index].field, "type")) {
                if (!strcasecmp(value, "udp")) listener->type = AID_IO_UDP;
                else if (!strcasecmp(value, "unix") || !strcasecmp(value, "socket")) listener->type = AID_IO_UNIX;
                else if (!strcasecmp(value, "serial") || !strcasecmp(value, "com")) listener->type = AID_IO_SERIAL;
                else { daemon_context_error(daemon_context, "invalid %s value '%s'", variable_name, value); return -1; }
            } else if (!strcmp(fields[field_index].field, "enabled")) listener->enabled = boolean_env(variable_name, listener->enabled);
            else if (!strcmp(fields[field_index].field, "bind")) replace_string_environment(&listener->bind_address, variable_name);
            else if (!strcmp(fields[field_index].field, "port")) replace_integer_environment(&listener->udp_port, variable_name);
            else if (!strcmp(fields[field_index].field, "path")) replace_string_environment(&listener->unix_path, variable_name);
            else if (!strcmp(fields[field_index].field, "device")) replace_string_environment(&listener->serial_device, variable_name);
            else if (!strcmp(fields[field_index].field, "baud")) replace_integer_environment(&listener->baud, variable_name);
            else if (!strcmp(fields[field_index].field, "data_bits")) replace_integer_environment(&listener->data_bits, variable_name);
            else if (!strcmp(fields[field_index].field, "stop_bits")) replace_integer_environment(&listener->stop_bits, variable_name);
            else if (!strcmp(fields[field_index].field, "parity")) {
                if (!strcasecmp(value, "none")) listener->parity = 'N';
                else if (!strcasecmp(value, "even")) listener->parity = 'E';
                else if (!strcasecmp(value, "odd")) listener->parity = 'O';
                else { daemon_context_error(daemon_context, "invalid %s value '%s'", variable_name, value); return -1; }
            } else if (!strcmp(fields[field_index].field, "terminator")) replace_string_environment(&listener->terminator, variable_name);
            else if (!strcmp(fields[field_index].field, "response_terminator")) replace_string_environment(&listener->response_terminator, variable_name);
            else if (!strcmp(fields[field_index].field, "encryption")) {
                listener->encryption_enabled = boolean_env(variable_name, listener->encryption_enabled);
                listener->encryption_override_set = TRUE;
            }
        }
    }
    return 0;
}
