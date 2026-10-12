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

static char *trim(char *s)
{
    while (*s && isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

static gboolean boolean_value(const char *v)
{
    return !strcasecmp(v,"1") || !strcasecmp(v,"yes") ||
           !strcasecmp(v,"true") || !strcasecmp(v,"on");
}

static gchar parity_value(const char *v)
{
    if (!strcasecmp(v,"even")) return 'E';
    if (!strcasecmp(v,"odd")) return 'O';
    return 'N';
}

static void set_string(gchar **dst, const char *v)
{
    free(*dst);
    *dst = strdup(v);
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
    for (int listener_index = 0; listener_index < daemon_context->listener_count; listener_index++) {
        AidListener *listener = &daemon_context->listeners[listener_index];
        if (listener->name && !strcmp(listener->name, name)) return listener;
    }
    if (daemon_context->listener_count >= AID_MAX_LISTENERS) return NULL;

    AidListener *listener = &daemon_context->listeners[daemon_context->listener_count++];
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

int aid_config_load(DaemonContext *d, const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        daemon_context_error(d,"cannot open config %s: %s",path,strerror(errno));
        return -1;
    }

    set_string(&d->files.config_file,path);
    char line[8192];
    int lineno=0;
    AidListener *current_listener = NULL;

    while (fgets(line,sizeof(line),f)) {
        lineno++;
        char *p=trim(line);
        if (!*p || *p=='#' || *p==';') continue;

        if (*p == '[') {
            char *close_bracket = strchr(p, ']');
            if (!close_bracket) {
                AID_WARN(d, "CONFIG", "config:%d: malformed section header", lineno);
                current_listener = NULL;
                continue;
            }
            *close_bracket = '\0';
            char *section = trim(p + 1);
            current_listener = NULL;
            const char *listener_name = NULL;
            if (!strncasecmp(section, "listener:", 9)) listener_name = trim(section + 9);
            else if (!strncasecmp(section, "listener ", 9)) listener_name = trim(section + 9);
            else if (!strncasecmp(section, "listener.", 9)) listener_name = trim(section + 9);
            if (listener_name && *listener_name) {
                if (!valid_listener_name(listener_name)) {
                    daemon_context_error(d, "config:%d: invalid listener name '%s' (use lowercase letters, digits, and hyphens; max 64 characters)", lineno, listener_name);
                    fclose(f);
                    return -1;
                }
                current_listener = config_listener(d, listener_name);
                if (!current_listener) {
                    daemon_context_error(d, "config:%d: too many listeners or allocation failure", lineno);
                    fclose(f);
                    return -1;
                }
            } else if (strcasecmp(section, "global") && *section) {
                AID_DEBUG(d, "CONFIG", "config:%d: ignoring unknown section [%s]", lineno, section);
            }
            continue;
        }

        char *eq=strchr(p,'=');
        if (!eq) { AID_WARN(d,"CONFIG","config:%d: ignoring malformed line",lineno); continue; }
        *eq=0;
        char *k=trim(p), *v=trim(eq+1);

        if (current_listener) {
            if (config_listener_value(d, current_listener, k, v) != 0) { fclose(f); return -1; }
            continue;
        }

        if (!strcasecmp(k,"foreground")) d->runtime.foreground=boolean_value(v);
        else if (!strcasecmp(k,"verbose")) d->runtime.verbose=boolean_value(v);
        else if (!strcasecmp(k,"debug")) d->runtime.debug=boolean_value(v);
        else if (!strcasecmp(k,"max_sessions")) d->runtime.max_sessions=atoi(v);
        else if (!strcasecmp(k,"max_ai_workers")) { d->runtime.max_ai_workers=atoi(v); d->runtime.max_ai_workers_explicit=TRUE; }
        else if (!strcasecmp(k,"max_queued_requests")) d->runtime.max_queued_requests=atoi(v);
        else if (!strcasecmp(k,"max_listeners")) d->runtime.max_listeners=atoi(v);
        else if (!strcasecmp(k,"session_history_max")) d->runtime.session_history_max=(size_t)strtoull(v,NULL,10);
        else if (!strcasecmp(k,"pid_file")) set_string(&d->files.pid_file,v);
        else if (!strcasecmp(k,"log_file")) set_string(&d->files.log_file,v);
        else if (!strcasecmp(k,"io_type")) {
            if (!strcasecmp(v,"unix")) d->io.type=AID_IO_UNIX;
            else if (!strcasecmp(v,"serial")) d->io.type=AID_IO_SERIAL;
            else if (!strcasecmp(v,"udp")) d->io.type=AID_IO_UDP;
            else { daemon_context_error(d,"unknown io_type '%s'",v); fclose(f); return -1; }
        }
        else if (!strcasecmp(k,"unix_socket")) set_string(&d->io.unix_path,v);
        else if (!strcasecmp(k,"udp_bind_address")) set_string(&d->io.bind_address,v);
        else if (!strcasecmp(k,"udp_port")) d->io.udp_port=atoi(v);
        else if (!strcasecmp(k,"serial_device")) set_string(&d->io.serial_device,v);
        else if (!strcasecmp(k,"serial_baud")) d->io.baud=atoi(v);
        else if (!strcasecmp(k,"serial_data_bits")) d->io.data_bits=atoi(v);
        else if (!strcasecmp(k,"serial_stop_bits")) d->io.stop_bits=atoi(v);
        else if (!strcasecmp(k,"serial_parity")) d->io.parity=parity_value(v);
        else if (!strcasecmp(k,"serial_terminator")) set_string(&d->io.terminator,v);
        else if (!strcasecmp(k,"serial_response_terminator") || !strcasecmp(k,"response_terminator")) set_string(&d->io.response_terminator,v);
        else if (!strcasecmp(k,"provider")) set_string(&d->provider.provider,v);
        else if (!strcasecmp(k,"model")) set_string(&d->provider.model,v);
        else if (!strcasecmp(k,"provider_base_url")) set_string(&d->provider.base_url,v);
        else if (!strcasecmp(k,"provider_endpoint")) set_string(&d->provider.endpoint,v);
        else if (!strcasecmp(k,"provider_auth_header")) set_string(&d->provider.auth_header,v);
        else if (!strcasecmp(k,"provider_auth_scheme")) set_string(&d->provider.auth_scheme,v);
        else if (!strcasecmp(k,"provider_query_key")) set_string(&d->provider.query_key_name,v);
        else if (!strcasecmp(k,"provider_api_key_in_query")) d->provider.api_key_in_query=boolean_value(v);
        else if (!strcasecmp(k,"master_key")) set_string(&d->security.master_key,v);
        else if (!strcasecmp(k,"enable_password_hash")) set_string(&d->security.enable_password_hash,v);
        else if (!strcasecmp(k,"api_key")) set_string(&d->provider.api_key,v);
        else if (!strcasecmp(k,"api_key_encrypted")) set_string(&d->security.encrypted_api_key,v);
        else if (!strcasecmp(k,"encryption_enabled")) d->security.enabled=boolean_value(v);
        else if (!strcasecmp(k,"auto_chunk_enabled")) d->chunk.enabled=boolean_value(v);
        else if (!strcasecmp(k,"auto_chunk_max")) d->chunk.max_chunk=(size_t)strtoull(v,NULL,10);
        else if (!strcasecmp(k,"auto_chunk_overlap")) d->chunk.overlap=(size_t)strtoull(v,NULL,10);
        else if (!strcasecmp(k,"ai_retry_enabled")) d->retry.enabled=boolean_value(v);
        else if (!strcasecmp(k,"ai_retry_max_retries")) d->retry.max_retries=atoi(v);
        else if (!strcasecmp(k,"ai_retry_delay_sec")) d->retry.delay_sec=atoi(v);
        else AID_DEBUG(d,"CONFIG","config:%d: unknown key '%s'",lineno,k);
    }

    fclose(f);
    return 0;
}

int aid_config_finalize(DaemonContext *d)
{
    if (d->runtime.max_sessions < 1 || d->runtime.max_sessions > AID_MAX_SESSIONS) {
        daemon_context_error(d, "max_sessions must be between 1 and %d", AID_MAX_SESSIONS);
        return -1;
    }
    if (d->runtime.max_ai_workers > d->runtime.max_sessions && !d->runtime.max_ai_workers_explicit)
        d->runtime.max_ai_workers = d->runtime.max_sessions;
    if (d->runtime.max_ai_workers < 1 || d->runtime.max_ai_workers > d->runtime.max_sessions) {
        daemon_context_error(d, "max_ai_workers must be between 1 and max_sessions (%d)", d->runtime.max_sessions);
        return -1;
    }
    if (d->runtime.max_queued_requests < 1 || d->runtime.max_queued_requests > 1024) {
        daemon_context_error(d, "max_queued_requests must be between 1 and 1024");
        return -1;
    }
    if (d->runtime.max_listeners < 1 || d->runtime.max_listeners > AID_MAX_LISTENERS) {
        daemon_context_error(d, "max_listeners must be between 1 and %d", AID_MAX_LISTENERS);
        return -1;
    }
    if (d->listener_count > d->runtime.max_listeners) {
        daemon_context_error(d, "configured listeners (%d) exceeds max_listeners (%d)",
                             d->listener_count, d->runtime.max_listeners);
        return -1;
    }
    const char *api_key_env=getenv("AID_API_KEY");
    if (api_key_env && *api_key_env) set_string(&d->provider.api_key,api_key_env);

    const char *encrypted_env=getenv("AID_API_KEY_ENCRYPTED");
    if (encrypted_env && *encrypted_env) set_string(&d->security.encrypted_api_key,encrypted_env);

    if (d->security.encrypted_api_key && *d->security.encrypted_api_key) {
        char *plain=aid_hex_to_decrypt(d->security.encrypted_api_key,d->security.master_key ? d->security.master_key : "");
        if (!plain) {
            daemon_context_error(d,"could not decrypt api_key_encrypted");
            return -1;
        }
        free(d->provider.api_key);
        d->provider.api_key=plain;
    }
    return 0;
}

void aid_config_dump(const DaemonContext *d)
{
    const char *io = d->io.type==AID_IO_UNIX ? "unix" : d->io.type==AID_IO_SERIAL ? "serial" : "udp";
    printf("runtime.foreground=%s\n",d->runtime.foreground?"true":"false");
    printf("runtime.verbose=%s\n",d->runtime.verbose?"true":"false");
    printf("runtime.debug=%s\n",d->runtime.debug?"true":"false");
    printf("runtime.max_sessions=%d\n",d->runtime.max_sessions);
    printf("runtime.max_ai_workers=%d\n",d->runtime.max_ai_workers);
    printf("runtime.max_queued_requests=%d\n",d->runtime.max_queued_requests);
    printf("runtime.max_listeners=%d\n",d->runtime.max_listeners);
    printf("runtime.session_history_max=%zu\n",d->runtime.session_history_max);
    printf("io.type=%s\n",io);
    printf("io.unix_socket=%s\n",d->io.unix_path?d->io.unix_path:"");
    printf("io.udp_bind=%s\n",d->io.bind_address?d->io.bind_address:"");
    printf("io.udp_port=%d\n",d->io.udp_port);
    printf("io.serial_device=%s\n",d->io.serial_device?d->io.serial_device:"");
    printf("io.serial_baud=%d\n",d->io.baud);
    printf("io.serial_data_bits=%d\n",d->io.data_bits);
    printf("io.serial_stop_bits=%d\n",d->io.stop_bits);
    printf("io.serial_parity=%c\n",d->io.parity);
    printf("io.encryption=%s\n",d->security.enabled?"enabled":"disabled");
    printf("listeners.count=%d\n", d->listener_count);
    for (int listener_index = 0; listener_index < d->listener_count; listener_index++) {
        const AidListener *listener = &d->listeners[listener_index];
        const char *listener_type = listener->type == AID_IO_UNIX ? "unix" : listener->type == AID_IO_SERIAL ? "serial" : "udp";
        printf("listener.%s.type=%s\n", listener->name ? listener->name : "", listener_type);
        printf("listener.%s.enabled=%s\n", listener->name ? listener->name : "", listener->enabled ? "true" : "false");
        printf("listener.%s.encryption=%s\n", listener->name ? listener->name : "", listener->encryption_enabled ? "enabled" : "disabled");
        if (listener->type == AID_IO_UDP) printf("listener.%s.endpoint=%s:%d\n", listener->name ? listener->name : "", listener->bind_address ? listener->bind_address : "0.0.0.0", listener->udp_port);
        else if (listener->type == AID_IO_UNIX) printf("listener.%s.endpoint=%s\n", listener->name ? listener->name : "", listener->unix_path ? listener->unix_path : "");
        else printf("listener.%s.endpoint=%s baud=%d\n", listener->name ? listener->name : "", listener->serial_device ? listener->serial_device : "", listener->baud);
    }
    printf("security.enable_password_configured=%s\n",d->security.enable_password_hash && *d->security.enable_password_hash ? "yes" : "no");
    printf("provider=%s\n",d->provider.provider?d->provider.provider:"");
    printf("model=%s\n",d->provider.model?d->provider.model:"");
    printf("base_url=%s\n",d->provider.base_url?d->provider.base_url:"");
    printf("chunk.enabled=%s\n",d->chunk.enabled?"true":"false");
    printf("chunk.max=%zu\n",d->chunk.max_chunk);
    printf("chunk.overlap=%zu\n",d->chunk.overlap);
    printf("retry.enabled=%s\n",d->retry.enabled?"true":"false");
    printf("retry.max=%d\n",d->retry.max_retries);
    printf("retry.delay=%d\n",d->retry.delay_sec);
}
