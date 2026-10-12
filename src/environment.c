// Part of aid the Artificial intelligence Daemon
// environment.c
// functions for handling environment variables
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#include "environment.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>

static const char *envv(const char *name)
{
    const char *v = getenv(name);
    return (v && *v) ? v : NULL;
}

static gboolean boolean_env(const char *name, gboolean current)
{
    const char *v = envv(name);
    if (!v) return current;
    if (!strcasecmp(v,"1") || !strcasecmp(v,"true") ||
        !strcasecmp(v,"yes") || !strcasecmp(v,"on")) return TRUE;
    if (!strcasecmp(v,"0") || !strcasecmp(v,"false") ||
        !strcasecmp(v,"no") || !strcasecmp(v,"off")) return FALSE;
    return current;
}

static void replace_str(gchar **dst, const char *name)
{
    const char *v = envv(name);
    if (v) { free(*dst); *dst = strdup(v); }
}

static void replace_int(gint *dst, const char *name)
{
    const char *v = envv(name);
    if (v) *dst = (gint)strtoll(v,NULL,10);
}

static void replace_size(size_t *dst, const char *name)
{
    const char *v = envv(name);
    if (v) *dst = (size_t)strtoull(v,NULL,10);
}

int aid_environment_apply(DaemonContext *d)
{
    d->runtime.help_requested = boolean_env("AID_HELP", d->runtime.help_requested);
    d->runtime.version_requested = boolean_env("AID_VERSION", d->runtime.version_requested);
    d->runtime.dump_config = boolean_env("AID_DUMP_CONFIG", d->runtime.dump_config);

    d->runtime.foreground = boolean_env("AID_FOREGROUND", d->runtime.foreground);
    d->runtime.verbose = boolean_env("AID_VERBOSE", d->runtime.verbose);
    d->runtime.debug = boolean_env("AID_DEBUG", d->runtime.debug);
    replace_int(&d->runtime.max_sessions,"AID_MAX_SESSIONS");
    if (envv("AID_MAX_AI_WORKERS")) d->runtime.max_ai_workers_explicit = TRUE;
    replace_int(&d->runtime.max_ai_workers,"AID_MAX_AI_WORKERS");
    replace_int(&d->runtime.max_queued_requests,"AID_MAX_QUEUED_REQUESTS");
    replace_int(&d->runtime.max_listeners,"AID_MAX_LISTENERS");
    replace_size(&d->runtime.session_history_max,"AID_SESSION_HISTORY");
    if (d->runtime.max_sessions < 1 || d->runtime.max_sessions > AID_MAX_SESSIONS) {
        daemon_context_error(d,"AID_MAX_SESSIONS must be between 1 and %d",AID_MAX_SESSIONS);
        return -1;
    }
    if (d->runtime.max_ai_workers > d->runtime.max_sessions && !d->runtime.max_ai_workers_explicit)
        d->runtime.max_ai_workers = d->runtime.max_sessions;
    if (d->runtime.max_ai_workers < 1 || d->runtime.max_ai_workers > d->runtime.max_sessions) {
        daemon_context_error(d,"AID_MAX_AI_WORKERS must be between 1 and max sessions (%d)",d->runtime.max_sessions);
        return -1;
    }
    if (d->runtime.max_queued_requests < 1 || d->runtime.max_queued_requests > 1024) {
        daemon_context_error(d,"AID_MAX_QUEUED_REQUESTS must be between 1 and 1024");
        return -1;
    }
    if (d->runtime.max_listeners < 1 || d->runtime.max_listeners > AID_MAX_LISTENERS) {
        daemon_context_error(d,"AID_MAX_LISTENERS must be between 1 and %d",AID_MAX_LISTENERS);
        return -1;
    }
    if (d->listener_count > d->runtime.max_listeners) {
        daemon_context_error(d,"configured listeners (%d) exceeds AID_MAX_LISTENERS (%d)",d->listener_count,d->runtime.max_listeners);
        return -1;
    }
    if (d->runtime.session_history_max < 1024 || d->runtime.session_history_max > AID_SESSION_BUFFER_MAX) {
        daemon_context_error(d,"AID_SESSION_HISTORY must be between 1024 and %u",AID_SESSION_BUFFER_MAX);
        return -1;
    }

    const char *v = envv("AID_IO");
    if (v) {
        if (!strcasecmp(v,"unix")) d->io.type=AID_IO_UNIX;
        else if (!strcasecmp(v,"serial")) d->io.type=AID_IO_SERIAL;
        else if (!strcasecmp(v,"udp")) d->io.type=AID_IO_UDP;
        else { daemon_context_error(d,"invalid AID_IO value '%s'",v); return -1; }
    }

    replace_str(&d->io.unix_path,"AID_UNIX_SOCKET");
    replace_str(&d->io.bind_address,"AID_UDP_BIND");
    replace_int(&d->io.udp_port,"AID_UDP_PORT");
    replace_str(&d->io.serial_device,"AID_SERIAL_DEVICE");
    replace_int(&d->io.baud,"AID_SERIAL_BAUD");
    replace_int(&d->io.data_bits,"AID_SERIAL_DATA_BITS");
    replace_int(&d->io.stop_bits,"AID_SERIAL_STOP_BITS");

    v=envv("AID_SERIAL_PARITY");
    if (v) {
        if (!strcasecmp(v,"none")) d->io.parity='N';
        else if (!strcasecmp(v,"even")) d->io.parity='E';
        else if (!strcasecmp(v,"odd")) d->io.parity='O';
        else { daemon_context_error(d,"invalid AID_SERIAL_PARITY value '%s'",v); return -1; }
    }

    replace_str(&d->io.terminator,"AID_SERIAL_TERMINATOR");
    replace_str(&d->io.response_terminator,"AID_RESPONSE_TERMINATOR");

    replace_str(&d->provider.provider,"AID_PROVIDER");
    replace_str(&d->provider.model,"AID_MODEL");
    replace_str(&d->provider.base_url,"AID_BASE_URL");
    replace_str(&d->provider.endpoint,"AID_ENDPOINT");

    d->security.enabled = boolean_env("AID_ENCRYPT", d->security.enabled);
    replace_str(&d->security.master_key,"AID_MASTER_KEY");
    replace_str(&d->security.enable_password_hash,"AID_ENABLE_PASSWORD_HASH");

    replace_size(&d->chunk.max_chunk,"AID_MAX_CHUNK");
    replace_size(&d->chunk.overlap,"AID_CHUNK_OVERLAP");
    d->chunk.enabled = boolean_env("AID_AUTO_CHUNK", d->chunk.enabled);

    replace_int(&d->retry.max_retries,"AID_RETRIES");
    replace_int(&d->retry.delay_sec,"AID_RETRY_DELAY");
    d->retry.enabled = boolean_env("AID_RETRY_ENABLED", d->retry.enabled);

    replace_str(&d->files.pid_file,"AID_PID_FILE");
    replace_str(&d->files.log_file,"AID_LOG_FILE");

    for (int listener_index = 0; listener_index < d->listener_count; listener_index++) {
        AidListener *listener = &d->listeners[listener_index];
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
            const char *value = envv(variable_name);
            if (!value) continue;
            if (!strcmp(fields[field_index].field, "type")) {
                if (!strcasecmp(value, "udp")) listener->type = AID_IO_UDP;
                else if (!strcasecmp(value, "unix") || !strcasecmp(value, "socket")) listener->type = AID_IO_UNIX;
                else if (!strcasecmp(value, "serial") || !strcasecmp(value, "com")) listener->type = AID_IO_SERIAL;
                else { daemon_context_error(d, "invalid %s value '%s'", variable_name, value); return -1; }
            } else if (!strcmp(fields[field_index].field, "enabled")) listener->enabled = boolean_env(variable_name, listener->enabled);
            else if (!strcmp(fields[field_index].field, "bind")) replace_str(&listener->bind_address, variable_name);
            else if (!strcmp(fields[field_index].field, "port")) replace_int(&listener->udp_port, variable_name);
            else if (!strcmp(fields[field_index].field, "path")) replace_str(&listener->unix_path, variable_name);
            else if (!strcmp(fields[field_index].field, "device")) replace_str(&listener->serial_device, variable_name);
            else if (!strcmp(fields[field_index].field, "baud")) replace_int(&listener->baud, variable_name);
            else if (!strcmp(fields[field_index].field, "data_bits")) replace_int(&listener->data_bits, variable_name);
            else if (!strcmp(fields[field_index].field, "stop_bits")) replace_int(&listener->stop_bits, variable_name);
            else if (!strcmp(fields[field_index].field, "parity")) {
                if (!strcasecmp(value, "none")) listener->parity = 'N';
                else if (!strcasecmp(value, "even")) listener->parity = 'E';
                else if (!strcasecmp(value, "odd")) listener->parity = 'O';
                else { daemon_context_error(d, "invalid %s value '%s'", variable_name, value); return -1; }
            } else if (!strcmp(fields[field_index].field, "terminator")) replace_str(&listener->terminator, variable_name);
            else if (!strcmp(fields[field_index].field, "response_terminator")) replace_str(&listener->response_terminator, variable_name);
            else if (!strcmp(fields[field_index].field, "encryption")) {
                listener->encryption_enabled = boolean_env(variable_name, listener->encryption_enabled);
                listener->encryption_override_set = TRUE;
            }
        }
    }
    return 0;
}
