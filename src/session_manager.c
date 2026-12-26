// Part of aid the Artificial intelligence Daemon
// session_manager..c
// Functions for creating and maintaining one 
//   worker thread per independent client session
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#include "session_manager.h"
#include "plugin_manager.h"
#include "ai_provider.h"
#include "io.h"
#include "logging.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/socket.h>

static char *build_session_prompt(AidSession *session, const char *request, size_t history_limit)
{
    pthread_mutex_lock(&session->mutex);

    size_t request_length = strlen(request);
    size_t history_length = session->conversation_length;
    size_t history_offset = 0;

    if (history_length > history_limit) {
        history_offset = history_length - history_limit;
        while (history_offset < history_length && session->conversation[history_offset] != '\n') {
            history_offset++;
        }
        if (history_offset < history_length) history_offset++;
    }

    size_t selected_history_length = history_length - history_offset;
    size_t total_length = selected_history_length + request_length + 128;
    char *prompt = malloc(total_length);

    if (prompt) {
        size_t written = 0;
        if (selected_history_length > 0) {
            written += (size_t)snprintf(prompt + written, total_length - written,
                                        "Conversation history:\n%.*s\n",
                                        (int)selected_history_length,
                                        session->conversation + history_offset);
        }
        snprintf(prompt + written, total_length - written,
                 "User request:\n%s", request);
    }

    pthread_mutex_unlock(&session->mutex);
    return prompt;
}

static void append_conversation(AidSession *session,
                                const char *request,
                                const char *response,
                                size_t maximum_history)
{
    size_t request_length = strlen(request);
    size_t response_length = strlen(response);
    size_t addition_length = request_length + response_length + 32;

    pthread_mutex_lock(&session->mutex);

    size_t required_length = session->conversation_length + addition_length + 1;
    if (required_length > session->conversation_capacity) {
        size_t new_capacity = session->conversation_capacity ? session->conversation_capacity : 1024;
        while (new_capacity < required_length) new_capacity *= 2;
        if (new_capacity > maximum_history + 1) new_capacity = maximum_history + 1;

        if (new_capacity > session->conversation_capacity) {
            char *new_conversation = realloc(session->conversation, new_capacity);
            if (new_conversation) {
                session->conversation = new_conversation;
                session->conversation_capacity = new_capacity;
            }
        }
    }

    if (session->conversation && session->conversation_capacity > session->conversation_length + 1) {
        size_t available = session->conversation_capacity - session->conversation_length;
        int written = snprintf(session->conversation + session->conversation_length,
                               available,
                               "USER:\n%s\nASSISTANT:\n%s\n",
                               request, response);
        if (written > 0) {
            size_t stored_length = (size_t)written;
            if (stored_length >= available) stored_length = available - 1;
            session->conversation_length += stored_length;
        }
    }

    if (session->conversation_length > maximum_history) {
        size_t discard_length = session->conversation_length - maximum_history;
        size_t newline_offset = 0;
        while (discard_length + newline_offset < session->conversation_length &&
               session->conversation[discard_length + newline_offset] != '\n') {
            newline_offset++;
        }
        discard_length += newline_offset < session->conversation_length ? newline_offset + 1 : 0;
        if (discard_length >= session->conversation_length) {
            session->conversation_length = 0;
            session->conversation[0] = '\0';
        } else {
            memmove(session->conversation,
                    session->conversation + discard_length,
                    session->conversation_length - discard_length + 1);
            session->conversation_length -= discard_length;
        }
    }

    pthread_mutex_unlock(&session->mutex);
}

static void update_global_retry_count(DaemonContext *daemon_context, guint64 retries_before, guint64 retries_after)
{
    if (retries_after <= retries_before) return;
    pthread_mutex_lock(&daemon_context->stats.mutex);
    daemon_context->retry.total_retries += retries_after - retries_before;
    pthread_mutex_unlock(&daemon_context->stats.mutex);
}

static gboolean acquire_ai_worker_slot(DaemonContext *daemon_context)
{
    pthread_mutex_lock(&daemon_context->flow_control.mutex);
    while (daemon_context->flow_control.active_ai_workers >= daemon_context->runtime.max_ai_workers &&
           daemon_context->runtime.running) {
        pthread_cond_wait(&daemon_context->flow_control.condition, &daemon_context->flow_control.mutex);
    }
    if (!daemon_context->runtime.running) {
        pthread_mutex_unlock(&daemon_context->flow_control.mutex);
        return FALSE;
    }
    daemon_context->flow_control.active_ai_workers++;
    pthread_mutex_unlock(&daemon_context->flow_control.mutex);
    return TRUE;
}

static void release_ai_worker_slot(DaemonContext *daemon_context)
{
    pthread_mutex_lock(&daemon_context->flow_control.mutex);
    if (daemon_context->flow_control.active_ai_workers > 0) daemon_context->flow_control.active_ai_workers--;
    pthread_cond_signal(&daemon_context->flow_control.condition);
    pthread_mutex_unlock(&daemon_context->flow_control.mutex);
}

static void *session_worker(void *argument)
{
    AidSession *session = argument;
    DaemonContext *daemon_context = NULL;

    daemon_context = session->owner_context;

    AID_INFO(daemon_context, "SESSION", "session=%llu worker started transport=%s",
             (unsigned long long)session->session_id,
             aid_session_transport_name(session->transport_type));

    for (;;) {
        pthread_mutex_lock(&session->mutex);
        while (!session->request_head && !session->stopping && daemon_context->runtime.running) {
            pthread_cond_wait(&session->condition, &session->mutex);
        }

        if ((session->stopping || !daemon_context->runtime.running) && !session->request_head) {
            pthread_mutex_unlock(&session->mutex);
            break;
        }

        AidRequest *request = session->request_head;
        session->request_head = request->next;
        if (!session->request_head) session->request_tail = NULL;
        if (session->queued_requests > 0) session->queued_requests--;
        session->request_active = TRUE;
        size_t queued_after_dequeue = session->queued_requests;
        pthread_mutex_unlock(&session->mutex);

        guint64 request_id = request->request_id;
        size_t request_length = strlen(request->payload);

        pthread_mutex_lock(&daemon_context->stats.mutex);
        daemon_context->stats.requests++;
        guint64 global_request_id = daemon_context->stats.requests;
        daemon_context->stats.bytes_received += request_length;
        pthread_mutex_unlock(&daemon_context->stats.mutex);

        AID_INFO(daemon_context, "REQ",
                 "session=%llu request=%llu global_request=%llu bytes=%zu queued=%zu",
                 (unsigned long long)session->session_id,
                 (unsigned long long)request_id,
                 (unsigned long long)global_request_id,
                 request_length,
                 queued_after_dequeue);

        char *response = NULL;
        char *provider_prompt = NULL;
        gboolean restricted_turn = FALSE;
        if (request->plugin_request) {
            gboolean success = FALSE;
            if (acquire_ai_worker_slot(daemon_context)) {
                response = aid_plugins_execute(daemon_context, session,
                                               request->payload,
                                               request->privileged_at_enqueue,
                                               request->auth_generation, &success);
                release_ai_worker_slot(daemon_context);
            } else {
                response = strdup("AID is shutting down");
            }
            pthread_mutex_lock(&session->mutex);
            if (success) session->requests_completed++;
            else session->requests_failed++;
            pthread_mutex_unlock(&session->mutex);
            pthread_mutex_lock(&daemon_context->stats.mutex);
            if (success) daemon_context->stats.successful_requests++;
            else daemon_context->stats.failed_requests++;
            pthread_mutex_unlock(&daemon_context->stats.mutex);
        } else {
            provider_prompt = build_session_prompt(session, request->payload,
                                                    daemon_context->runtime.session_history_max);
        }
        if (request->plugin_request) {
            /* Local plugin output does not enter conversation history. */
        } else if (provider_prompt) {
            /* Build a provider-only context. Never copy pthread mutexes or live session tables. */
            DaemonContext worker_context;
            memset(&worker_context, 0, sizeof(worker_context));
            worker_context.provider = daemon_context->provider;
            worker_context.security = daemon_context->security;
            worker_context.error.last_error = NULL;
            pthread_mutex_lock(&daemon_context->stats.mutex);
            worker_context.retry = daemon_context->retry;
            pthread_mutex_unlock(&daemon_context->stats.mutex);

            pthread_mutex_lock(&session->mutex);
            worker_context.chunk = session->initialized ? session->chunk : daemon_context->chunk;
            pthread_mutex_unlock(&session->mutex);

            guint64 retries_before = worker_context.retry.total_retries;
            if (acquire_ai_worker_slot(daemon_context)) {
                response = aid_provider_send(&worker_context, session, provider_prompt,
                                             request->privileged_at_enqueue,
                                             request->auth_generation, &restricted_turn);
                release_ai_worker_slot(daemon_context);
            } else {
                worker_context.error.last_error = strdup("AID is shutting down");
            }
            guint64 retries_after = worker_context.retry.total_retries;

            pthread_mutex_lock(&session->mutex);
            session->chunk = worker_context.chunk;
            pthread_mutex_unlock(&session->mutex);
            update_global_retry_count(daemon_context, retries_before, retries_after);

            if (!response) {
                const char *error_message = worker_context.error.last_error ?
                                            worker_context.error.last_error :
                                            "AI request failed";
                AID_ERROR(daemon_context, "AI",
                          "session=%llu request=%llu failed: %s",
                          (unsigned long long)session->session_id,
                          (unsigned long long)request_id,
                          error_message);
                response = strdup(error_message);
                pthread_mutex_lock(&session->mutex);
                session->requests_failed++;
                pthread_mutex_unlock(&session->mutex);
                pthread_mutex_lock(&daemon_context->stats.mutex);
                daemon_context->stats.failed_requests++;
                pthread_mutex_unlock(&daemon_context->stats.mutex);
            } else {
                if (!restricted_turn) append_conversation(session,
                                    request->payload,
                                    response,
                                    daemon_context->runtime.session_history_max);
                pthread_mutex_lock(&session->mutex);
                session->requests_completed++;
                pthread_mutex_unlock(&session->mutex);
                pthread_mutex_lock(&daemon_context->stats.mutex);
                daemon_context->stats.successful_requests++;
                pthread_mutex_unlock(&daemon_context->stats.mutex);
            }

            free(worker_context.error.last_error);
        } else {
            response = strdup("AID: unable to build session request");
            pthread_mutex_lock(&session->mutex);
            session->requests_failed++;
            pthread_mutex_unlock(&session->mutex);
            pthread_mutex_lock(&daemon_context->stats.mutex);
            daemon_context->stats.failed_requests++;
            pthread_mutex_unlock(&daemon_context->stats.mutex);
        }
        free(provider_prompt);

        if (response) {
            int send_result = restricted_turn
                ? aid_io_send_restricted(daemon_context, session, response, request->auth_generation)
                : aid_io_send_session(daemon_context, session, response);
            if (send_result == 0) {
                pthread_mutex_lock(&daemon_context->stats.mutex);
                daemon_context->stats.bytes_sent += strlen(response);
                pthread_mutex_unlock(&daemon_context->stats.mutex);
                AID_DEBUG(daemon_context, "REQ",
                          "session=%llu request=%llu response sent bytes=%zu",
                          (unsigned long long)session->session_id,
                          (unsigned long long)request_id,
                          strlen(response));
            } else {
                AID_ERROR(daemon_context, "IO",
                          "session=%llu request=%llu response send failed",
                          (unsigned long long)session->session_id,
                          (unsigned long long)request_id);
            }
            free(response);
        }

        free(request->payload);
        free(request);

        pthread_mutex_lock(&session->mutex);
        session->request_active = FALSE;
        gboolean close_after_response = session->input_closed && !session->request_head;
        pthread_mutex_unlock(&session->mutex);
        if (close_after_response) break;
    }

    pthread_mutex_lock(&session->mutex);
    int session_client_fd = session->client_fd;
    AidIoType session_transport_type = session->transport_type;
    session->active = FALSE;
    session->connection_open = FALSE;
    session->owner_context = NULL;
    session->client_fd = -1;
    pthread_mutex_unlock(&session->mutex);

    if (session_transport_type == AID_IO_UNIX && session_client_fd >= 0) {
        close(session_client_fd);
    }

    pthread_mutex_lock(&daemon_context->stats.mutex);
    if (daemon_context->stats.active_sessions > 0) daemon_context->stats.active_sessions--;
    pthread_mutex_unlock(&daemon_context->stats.mutex);

    AID_INFO(daemon_context, "SESSION", "session=%llu worker stopped",
             (unsigned long long)session->session_id);
    return NULL;
}

const char *aid_session_transport_name(AidIoType transport_type)
{
    switch (transport_type) {
        case AID_IO_UNIX: return "unix";
        case AID_IO_SERIAL: return "serial";
        case AID_IO_UDP: return "udp";
    }
    return "unknown";
}

static AidSession *find_free_session(DaemonContext *daemon_context)
{
    for (int session_index = 0; session_index < daemon_context->runtime.max_sessions; session_index++) {
        AidSession *session = &daemon_context->sessions.entries[session_index];
        gboolean session_is_active;
        gboolean worker_thread_started;
        pthread_t worker_thread;

        pthread_mutex_lock(&session->mutex);
        session_is_active = session->active;
        worker_thread_started = session->thread_started;
        worker_thread = session->thread;
        pthread_mutex_unlock(&session->mutex);

        if (session_is_active) continue;
        if (worker_thread_started) {
            pthread_join(worker_thread, NULL);
            pthread_mutex_lock(&session->mutex);
            session->thread_started = FALSE;
            pthread_mutex_unlock(&session->mutex);
        }
        return session;
    }
    return NULL;
}

AidSession *aid_session_find_udp(DaemonContext *daemon_context,
                                 const struct sockaddr_storage *peer,
                                 socklen_t peer_length,
                                 int listener_index)
{
    AidSession *found_session = NULL;
    pthread_mutex_lock(&daemon_context->sessions.mutex);
    for (int session_index = 0; session_index < daemon_context->runtime.max_sessions; session_index++) {
        AidSession *session = &daemon_context->sessions.entries[session_index];
        pthread_mutex_lock(&session->mutex);
        gboolean matches = session->active && session->transport_type == AID_IO_UDP &&
                           session->listener_index == listener_index && session->udp_peer_len == peer_length &&
                           memcmp(&session->udp_peer, peer, peer_length) == 0;
        pthread_mutex_unlock(&session->mutex);
        if (matches) { found_session = session; break; }
    }
    pthread_mutex_unlock(&daemon_context->sessions.mutex);
    return found_session;
}

AidSession *aid_session_create(DaemonContext *daemon_context,
                               AidIoType transport_type,
                               int client_fd,
                               const struct sockaddr_storage *peer,
                               socklen_t peer_length,
                               int listener_index)
{
    pthread_mutex_lock(&daemon_context->sessions.mutex);
    AidSession *session = find_free_session(daemon_context);
    if (!session) {
        pthread_mutex_unlock(&daemon_context->sessions.mutex);
        AID_WARN(daemon_context, "SESSION", "maximum sessions reached (%d)", daemon_context->runtime.max_sessions);
        return NULL;
    }

    pthread_mutex_lock(&session->mutex);
    session->initialized = TRUE;
    session->active = TRUE;
    session->stopping = FALSE;
    session->thread_started = FALSE;
    session->connection_open = TRUE;
    session->input_closed = FALSE;
    session->session_id = ++daemon_context->sessions.next_session_id;
    session->next_request_id = 0;
    session->transport_type = transport_type;
    session->listener_index = listener_index;
    session->client_fd = client_fd;
    session->udp_peer_len = peer_length;
    if (peer && peer_length > 0) memcpy(&session->udp_peer, peer, peer_length);
    session->request_head = NULL;
    session->request_tail = NULL;
    session->queued_requests = 0;
    session->conversation_length = 0;
    if (session->conversation) session->conversation[0] = '\0';
    session->requests_received = 0;
    session->requests_completed = 0;
    session->requests_failed = 0;
    session->privilege_level = AID_PRIVILEGE_USER;
    memset(&session->auth, 0, sizeof(session->auth));
    session->request_active = FALSE;
    session->chunk = daemon_context->chunk;
    pthread_mutex_unlock(&session->mutex);

    pthread_mutex_lock(&daemon_context->stats.mutex);
    daemon_context->stats.active_sessions++;
    pthread_mutex_unlock(&daemon_context->stats.mutex);

    pthread_mutex_lock(&session->mutex);
    session->owner_context = daemon_context;
    int thread_result = pthread_create(&session->thread, NULL, session_worker, session);
    if (thread_result != 0) {
        session->owner_context = NULL;
        session->active = FALSE;
        session->initialized = FALSE;
        session->client_fd = -1;
        pthread_mutex_unlock(&session->mutex);
        pthread_mutex_lock(&daemon_context->stats.mutex);
        if (daemon_context->stats.active_sessions > 0) daemon_context->stats.active_sessions--;
        pthread_mutex_unlock(&daemon_context->stats.mutex);
        pthread_mutex_unlock(&daemon_context->sessions.mutex);
        return NULL;
    }
    session->thread_started = TRUE;
    pthread_mutex_unlock(&session->mutex);

    pthread_mutex_unlock(&daemon_context->sessions.mutex);

    AID_INFO(daemon_context, "SESSION", "created session=%llu transport=%s",
             (unsigned long long)session->session_id,
             aid_session_transport_name(transport_type));
    return session;
}

int aid_session_manager_enqueue(DaemonContext *daemon_context,
                                AidSession *session,
                                const char *payload)
{
    if (!daemon_context || !session || !payload) return -1;

    AidRequest *request = calloc(1, sizeof(*request));
    if (!request) return -1;
    request->plugin_request = aid_plugins_is_command(daemon_context, payload);
    request->payload = strdup(payload);
    if (!request->payload) {
        free(request);
        return -1;
    }

    pthread_mutex_lock(&session->mutex);
    if (!session->active || session->stopping) {
        pthread_mutex_unlock(&session->mutex);
        free(request->payload);
        free(request);
        return -1;
    }

    if (session->queued_requests >= (size_t)daemon_context->runtime.max_queued_requests) {
        pthread_mutex_unlock(&session->mutex);
        free(request->payload);
        free(request);
        return -2;
    }

    request->privileged_at_enqueue = session->privilege_level == AID_PRIVILEGE_ENABLE;
    request->auth_generation = session->auth.generation;
    request->request_id = ++session->next_request_id;
    if (session->request_tail) session->request_tail->next = request;
    else session->request_head = request;
    session->request_tail = request;
    session->queued_requests++;
    session->requests_received++;
    pthread_cond_signal(&session->condition);
    pthread_mutex_unlock(&session->mutex);

    return 0;
}

void aid_session_close(DaemonContext *daemon_context, AidSession *session)
{
    if (!daemon_context || !session) return;

    pthread_mutex_lock(&session->mutex);
    if (!session->active) {
        pthread_mutex_unlock(&session->mutex);
        return;
    }
    session->connection_open = FALSE;
    session->stopping = TRUE;
    if (session->client_fd >= 0 && session->transport_type == AID_IO_UNIX) {
        close(session->client_fd);
        session->client_fd = -1;
    }
    pthread_cond_signal(&session->condition);
    pthread_mutex_unlock(&session->mutex);
}

void aid_session_manager_start(DaemonContext *daemon_context)
{
    AID_INFO(daemon_context, "SESSION", "session manager ready max_sessions=%d history_max=%zu",
             daemon_context->runtime.max_sessions,
             daemon_context->runtime.session_history_max);
}

void aid_session_manager_wait(DaemonContext *daemon_context)
{
    for (int session_index = 0; session_index < daemon_context->runtime.max_sessions; session_index++) {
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
}

void aid_session_manager_stop(DaemonContext *daemon_context)
{
    pthread_mutex_lock(&daemon_context->flow_control.mutex);
    pthread_cond_broadcast(&daemon_context->flow_control.condition);
    pthread_mutex_unlock(&daemon_context->flow_control.mutex);
    for (int session_index = 0; session_index < daemon_context->runtime.max_sessions; session_index++) {
        AidSession *session = &daemon_context->sessions.entries[session_index];
        pthread_mutex_lock(&session->mutex);
        session->stopping = TRUE;
        pthread_cond_signal(&session->condition);
        pthread_mutex_unlock(&session->mutex);
    }
}
