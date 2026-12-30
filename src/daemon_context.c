// Part of AID the Artificial Intelligence Daemon
// daemon_context.c
// Functions handling DaemonContext
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "daemon_context.h"
#include "plugin_manager.h"
#include "ldap_auth.h"
#include "file_transfer.h"

#ifndef AID_PLUGIN_DIR
#define AID_PLUGIN_DIR "/usr/local/lib/aid/plugins"
#endif

void daemon_context_init(DaemonContext *daemon_context)
{
    memset(daemon_context, 0, sizeof(*daemon_context));

    pthread_mutex_init(&daemon_context->transfers.mutex, NULL);
    atomic_init(&daemon_context->transfers.running, false);
    for (size_t index = 0; index < AID_MAX_LISTENERS; ++index)
        daemon_context->transfers.listeners[index].socket_fd = -1;
    pthread_mutex_init(&daemon_context->sessions.mutex, NULL);
    pthread_mutex_init(&daemon_context->plugins.mutex, NULL);
    daemon_context->plugins.directory = strdup(AID_PLUGIN_DIR);
    pthread_mutexattr_t listener_mutex_attributes;
    pthread_mutexattr_init(&listener_mutex_attributes);
    pthread_mutexattr_settype(&listener_mutex_attributes, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&daemon_context->listeners.mutex, &listener_mutex_attributes);
    pthread_mutexattr_destroy(&listener_mutex_attributes);
    pthread_mutex_init(&daemon_context->stats.mutex, NULL);
    pthread_mutex_init(&daemon_context->flow_control.mutex, NULL);
    pthread_cond_init(&daemon_context->flow_control.condition, NULL);

    daemon_context->runtime.initialized = TRUE;
    atomic_init(&daemon_context->runtime.running, TRUE);
    daemon_context->runtime.foreground = TRUE;
    atomic_init(&daemon_context->runtime.verbose, FALSE);
    atomic_init(&daemon_context->runtime.debug, FALSE);
    atomic_init(&daemon_context->logging.configured_level, 2); /* INFO */
    atomic_init(&daemon_context->logging.active_level, 2);
    atomic_init(&daemon_context->logging.runtime_override, FALSE);
    daemon_context->runtime.max_sessions = AID_MAX_SESSIONS;
    daemon_context->runtime.session_idle_timeout = AID_DEFAULT_SESSION_IDLE_TIMEOUT;
    daemon_context->runtime.max_ai_workers = AID_DEFAULT_AI_WORKERS;
    daemon_context->runtime.max_queued_requests = AID_DEFAULT_QUEUED_REQUESTS;
    daemon_context->runtime.max_listeners = AID_MAX_LISTENERS;
    pthread_mutex_init(&daemon_context->memory.mutex, NULL);
    daemon_context->memory.enabled = TRUE;
    daemon_context->memory.max_bytes = AID_DEFAULT_HISTORY_MAX;
    daemon_context->memory.max_turns = AID_DEFAULT_HISTORY_TURNS;
    daemon_context->memory.summary.threshold = 24;
    daemon_context->memory.summary.max_bytes = 8192;

    daemon_context->provider.provider = strdup("gemini");
    daemon_context->provider.model = strdup("gemini-2.5-flash");
    daemon_context->provider.base_url = strdup("https://api.openai.com/v1");
    daemon_context->provider.endpoint = strdup("chat/completions");

    daemon_context->ldap.config.username_attribute = strdup("uid");
    daemon_context->ldap.config.user_scope = 2; /* subtree */
    daemon_context->ldap.config.group_scope = 2;
    daemon_context->ldap.config.timeout_seconds = 5;

    daemon_context->security.enabled = FALSE;
    daemon_context->security.enable_password_hash = NULL;

    daemon_context->retry.enabled = TRUE;
    daemon_context->retry.max_retries = 3;
    daemon_context->retry.delay_sec = 2;

    daemon_context->chunk.enabled = TRUE;
    daemon_context->chunk.max_chunk = 32768;
    daemon_context->chunk.overlap = 1024;

    daemon_context->io.type = AID_IO_UNIX;
    daemon_context->io.udp_port = 5555;
    daemon_context->io.baud = 115200;
    daemon_context->io.data_bits = 8;
    daemon_context->io.stop_bits = 1;
    daemon_context->io.parity = 'N';
    daemon_context->io.terminator = strdup("\n");
    daemon_context->io.response_terminator = strdup("\n");
    daemon_context->io.fd = -1;

    for (size_t session_index = 0; session_index < AID_MAX_SESSIONS; session_index++) {
        AidSession *session = &daemon_context->sessions.entries[session_index];
        memset(session, 0, sizeof(*session));
        session->client_fd = -1;
        session->listener_index = -1;
        pthread_mutex_init(&session->mutex, NULL);
        pthread_cond_init(&session->condition, NULL);
    }
}

static void free_requests(AidSession *session)
{
    AidRequest *request = session->request_head;
    while (request) {
        AidRequest *next_request = request->next;
        free(request->client_context);
        free(request->payload);
        free(request);
        request = next_request;
    }
    session->request_head = NULL;
    session->request_tail = NULL;
}

void daemon_context_free(DaemonContext *daemon_context)
{
    if (!daemon_context) return;

    daemon_context->runtime.running = FALSE;
    aid_ldap_worker_stop(daemon_context);
    aid_file_transfer_stop(daemon_context);

    for (size_t session_index = 0; session_index < AID_MAX_SESSIONS; session_index++) {
        AidSession *session = &daemon_context->sessions.entries[session_index];
        pthread_mutex_lock(&session->mutex);
        session->stopping = TRUE;
        pthread_cond_signal(&session->condition);
        pthread_mutex_unlock(&session->mutex);
    }

    for (size_t session_index = 0; session_index < AID_MAX_SESSIONS; session_index++) {
        AidSession *session = &daemon_context->sessions.entries[session_index];
        pthread_mutex_lock(&session->mutex);
        gboolean worker_thread_started = session->thread_started;
        pthread_t worker_thread = session->thread;
        pthread_mutex_unlock(&session->mutex);
        if (worker_thread_started && !pthread_equal(worker_thread, pthread_self())) {
            pthread_join(worker_thread, NULL);
            pthread_mutex_lock(&session->mutex);
            session->thread_started = FALSE;
            pthread_mutex_unlock(&session->mutex);
        }
    }

    for (size_t session_index = 0; session_index < AID_MAX_SESSIONS; session_index++) {
        AidSession *session = &daemon_context->sessions.entries[session_index];
        free_requests(session);
        free(session->input_buffer);
        aid_conversation_clear(&session->memory.history);
        free(session->memory.summary.text);
        pthread_cond_destroy(&session->condition);
        pthread_mutex_destroy(&session->mutex);
    }

    aid_plugins_shutdown(daemon_context);
    free(daemon_context->plugins.directory);
    pthread_mutex_destroy(&daemon_context->plugins.mutex);

    free(daemon_context->files.config_file);
    free(daemon_context->files.pid_file);
    free(daemon_context->files.log_file);
    free(daemon_context->provider.provider);
    free(daemon_context->provider.model);
    free(daemon_context->provider.base_url);
    free(daemon_context->provider.endpoint);
    free(daemon_context->provider.auth_header);
    free(daemon_context->provider.auth_scheme);
    free(daemon_context->provider.query_key_name);
    free(daemon_context->provider.api_key);
    aid_ldap_config_free(daemon_context);
    free(daemon_context->security.master_key);
    free(daemon_context->security.enable_password_hash);
    free(daemon_context->security.encrypted_api_key);
    free(daemon_context->io.unix_path);
    free(daemon_context->io.bind_address);
    free(daemon_context->io.serial_device);
    free(daemon_context->io.terminator);
    free(daemon_context->io.response_terminator);
    free(daemon_context->error.last_error);

    for (int listener_index = 0; listener_index < AID_MAX_LISTENERS; listener_index++) {
        AidListener *listener = &daemon_context->listeners.entries[listener_index];
        free(listener->name);
        free(listener->unix_path);
        free(listener->bind_address);
        free(listener->serial_device);
        free(listener->terminator);
        free(listener->response_terminator);
        free(listener->last_error);
    }

    pthread_cond_destroy(&daemon_context->flow_control.condition);
    pthread_mutex_destroy(&daemon_context->flow_control.mutex);
    pthread_mutex_destroy(&daemon_context->stats.mutex);
    pthread_mutex_destroy(&daemon_context->memory.mutex);
    pthread_mutex_destroy(&daemon_context->listeners.mutex);
    pthread_mutex_destroy(&daemon_context->sessions.mutex);
    pthread_mutex_destroy(&daemon_context->transfers.mutex);
}

void daemon_context_error(DaemonContext *daemon_context, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    gchar *error_message = NULL;
    if (vasprintf(&error_message, format, arguments) < 0) error_message = NULL;
    va_end(arguments);

    free(daemon_context->error.last_error);
    daemon_context->error.last_error = error_message;
}
