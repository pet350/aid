// Part of aid the Artificial intelligence Daemon
// session_manager..c
// Functions for creating and maintaining one 
//   worker thread per independent client session
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#include "session_manager.h"
#include "session_memory.h"
#include "../common/memory_protocol.h"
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
#include <openssl/crypto.h>

static uint64_t monotonic_milliseconds(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return 0;
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

void aid_session_touch(AidSession *session)
{
    pthread_mutex_lock(&session->mutex);
    session->last_activity_ms = monotonic_milliseconds();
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
        while (!session->request_head && !session->stopping && !session->input_closed && daemon_context->runtime.running) {
            pthread_cond_wait(&session->condition, &session->mutex);
        }

        if ((session->stopping || session->input_closed || !daemon_context->runtime.running) && !session->request_head) {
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
        uint64_t memory_generation = 0;
        gboolean restricted_turn = FALSE;
        gboolean memory_response = FALSE;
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
            if (request->client_context || request->summary_request) {
                pthread_mutex_lock(&session->mutex);
                memory_generation = session->memory.generation;
                pthread_mutex_unlock(&session->mutex);
                provider_prompt = strdup(request->client_context ? request->client_context : "");
            } else provider_prompt = aid_session_memory_snapshot(daemon_context, session, &memory_generation, !request->privileged_at_enqueue);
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
                if (request->summary_request) {
                    response = aid_session_memory_client_summary(daemon_context, session, &worker_context, request);
                } else {
                    if (aid_session_memory_compact(daemon_context, session, &worker_context, request)) {
                        uint64_t refreshed_generation;
                        char *refreshed = aid_session_memory_snapshot(daemon_context, session, &refreshed_generation, true);
                        free(provider_prompt);
                        provider_prompt = refreshed;
                    }
                    if (provider_prompt)
                        response = aid_provider_send(&worker_context, session, request->payload, provider_prompt,
                                                     request->privileged_at_enqueue,
                                                     request->auth_generation, &restricted_turn);
                }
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
                if (!restricted_turn && !request->summary_request)
                    aid_session_memory_append(daemon_context, session, request, response, memory_generation);
                memory_response = request->client_context && !restricted_turn;
                bool success = !request->summary_request || !strncmp(response, AID_SUMMARY_OK, strlen(AID_SUMMARY_OK));
                pthread_mutex_lock(&session->mutex);
                if (success) session->requests_completed++; else session->requests_failed++;
                pthread_mutex_unlock(&session->mutex);
                pthread_mutex_lock(&daemon_context->stats.mutex);
                if (success) daemon_context->stats.successful_requests++; else daemon_context->stats.failed_requests++;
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

        if (response && memory_response) {
            char *framed = NULL;
            if (asprintf(&framed, "%s%s", AID_MEMORY_OK, response) >= 0) {
                free(response);
                response = framed;
            }
        }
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

        free(request->client_context);
        free(request->payload);
        free(request);

        pthread_mutex_lock(&session->mutex);
        session->last_activity_ms = monotonic_milliseconds();
        session->request_active = FALSE;
        gboolean close_after_response = session->input_closed && !session->request_head;
        pthread_mutex_unlock(&session->mutex);
        if (close_after_response) break;
    }

    pthread_mutex_lock(&session->mutex);
    int session_client_fd = session->client_fd;
    AidIoType session_transport_type = session->transport_type;
    aid_conversation_clear(&session->memory.history);
    free(session->memory.summary.text);
    session->memory.summary.text = NULL;
    session->privilege_level = AID_PRIVILEGE_USER;
    memset(&session->auth, 0, sizeof(session->auth));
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

/* Only the main loop allocates or reaps slots; the registry lock is held.
 * A worker marked stopping here has no pending work, never sends again, and
 * does not acquire the registry lock on exit. A completed worker is also
 * safe to join. Never join a live request while holding the registry lock. */
static void reap_session_worker(AidSession *session)
{
    pthread_mutex_lock(&session->mutex);
    gboolean worker_thread_started = session->thread_started;
    pthread_t worker_thread = session->thread;
    pthread_mutex_unlock(&session->mutex);

    if (worker_thread_started) pthread_join(worker_thread, NULL);

    pthread_mutex_lock(&session->mutex);
    session->thread_started = FALSE;
    if (session->input_buffer) {
        OPENSSL_cleanse(session->input_buffer, session->input_capacity);
        free(session->input_buffer);
    }
    session->input_buffer = NULL;
    session->input_length = 0;
    session->input_capacity = 0;
    pthread_mutex_unlock(&session->mutex);
}

void aid_session_manager_service(DaemonContext *daemon_context)
{
    uint64_t now = monotonic_milliseconds();
    uint64_t timeout_ms = (uint64_t)daemon_context->runtime.session_idle_timeout * 1000;

    pthread_mutex_lock(&daemon_context->sessions.mutex);
    for (int session_index = 0; session_index < daemon_context->runtime.max_sessions; session_index++) {
        AidSession *session = &daemon_context->sessions.entries[session_index];
        pthread_mutex_lock(&session->mutex);
        gboolean expired = timeout_ms && now && session->last_activity_ms &&
            session->active && !session->stopping &&
            session->transport_type == AID_IO_UDP &&
            !session->request_active && !session->request_head &&
            session->auth.stage != AID_AUTH_PENDING &&
            now >= session->last_activity_ms &&
            now - session->last_activity_ms >= timeout_ms;
        gboolean reap = (!session->active && session->thread_started) || expired;
        guint64 session_id = session->session_id;
        if (expired) {
            session->stopping = TRUE;
            pthread_cond_signal(&session->condition);
        }
        pthread_mutex_unlock(&session->mutex);

        if (reap) reap_session_worker(session);
        if (expired) {
            pthread_mutex_lock(&daemon_context->stats.mutex);
            daemon_context->stats.expired_udp_sessions++;
            pthread_mutex_unlock(&daemon_context->stats.mutex);
            AID_INFO(daemon_context, "SESSION", "session=%llu expired after %zu idle seconds",
                     (unsigned long long)session_id, daemon_context->runtime.session_idle_timeout);
        }
    }
    pthread_mutex_unlock(&daemon_context->sessions.mutex);
}

static AidSession *find_free_session(DaemonContext *daemon_context)
{
    for (int session_index = 0; session_index < daemon_context->runtime.max_sessions; session_index++) {
        AidSession *session = &daemon_context->sessions.entries[session_index];
        pthread_mutex_lock(&session->mutex);
        gboolean session_is_active = session->active;
        pthread_mutex_unlock(&session->mutex);

        if (session_is_active) continue;
        reap_session_worker(session);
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
        gboolean matches = session->active && !session->stopping && session->transport_type == AID_IO_UDP &&
                           session->listener_index == listener_index && session->udp_peer_len == peer_length &&
                           memcmp(&session->udp_peer, peer, peer_length) == 0;
        if (matches) session->last_activity_ms = monotonic_milliseconds();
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
    session->last_activity_ms = monotonic_milliseconds();
    session->transport_type = transport_type;
    session->listener_index = listener_index;
    session->client_fd = client_fd;
    session->udp_peer_len = peer_length;
    if (peer && peer_length > 0) memcpy(&session->udp_peer, peer, peer_length);
    session->request_head = NULL;
    session->request_tail = NULL;
    session->queued_requests = 0;
    aid_conversation_clear(&session->memory.history);
    free(session->memory.summary.text);
    session->memory.summary.text = NULL;
    memset(&session->memory, 0, sizeof(session->memory));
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
    if (!strncmp(payload, AID_SUMMARY_PREFIX, strlen(AID_SUMMARY_PREFIX))) {
        // This entry point is called by the I/O loop. No plaintext UDP or serial.
        bool allowed = session->transport_type == AID_IO_UNIX ||
            (session->transport_type == AID_IO_UDP && session->listener_index >= 0 &&
             session->listener_index < daemon_context->listeners.count &&
             daemon_context->listeners.entries[session->listener_index].encryption_enabled);
        if (!allowed || aid_summary_decode(payload, &request->payload)) {
            free(request);
            return -3;
        }
        request->summary_request = TRUE;
    } else if (!strncmp(payload, AID_MEMORY_PREFIX, strlen(AID_MEMORY_PREFIX))) {
        if (aid_memory_decode(payload, &request->client_context, &request->payload)) {
            free(request);
            return -3;
        }
    } else {
        request->plugin_request = aid_plugins_is_command(daemon_context, payload);
        request->payload = strdup(payload);
    }
    if (!request->payload) {
        free(request);
        return -1;
    }

    pthread_mutex_lock(&session->mutex);
    if (!session->active || session->stopping) {
        pthread_mutex_unlock(&session->mutex);
        free(request->client_context);
        free(request->payload);
        free(request);
        return -1;
    }

    if (session->queued_requests >= (size_t)daemon_context->runtime.max_queued_requests) {
        pthread_mutex_unlock(&session->mutex);
        free(request->client_context);
        free(request->payload);
        free(request);
        return -2;
    }

    if ((request->client_context || request->summary_request) && session->privilege_level != AID_PRIVILEGE_USER) {
        pthread_mutex_unlock(&session->mutex);
        free(request->client_context);
        free(request->payload);
        free(request);
        return -3;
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
    AID_INFO(daemon_context, "SESSION", "session manager ready max_sessions=%d history_max=%zu history_turns=%zu udp_idle_timeout=%zu",
             daemon_context->runtime.max_sessions,
             daemon_context->memory.max_bytes, daemon_context->memory.max_turns,
             daemon_context->runtime.session_idle_timeout);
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
