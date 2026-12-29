// Part of AID — session memory. Lock order: memory configuration, then session.
#include "session_memory.h"
#include "logging.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

char *aid_session_memory_snapshot(DaemonContext *dc, AidSession *session, uint64_t *generation)
{
    pthread_mutex_lock(&dc->memory.mutex);
    pthread_mutex_lock(&session->mutex);
    *generation = session->memory.generation;
    char *context = aid_conversation_context(&session->memory.history,
                                              dc->memory.enabled ? dc->memory.max_bytes : 0);
    pthread_mutex_unlock(&session->mutex);
    pthread_mutex_unlock(&dc->memory.mutex);
    return context;
}

void aid_session_memory_append(DaemonContext *dc, AidSession *session, const AidRequest *request,
                               const char *response, uint64_t generation)
{
    pthread_mutex_lock(&dc->memory.mutex);
    pthread_mutex_lock(&session->mutex);
    if (dc->memory.enabled && generation == session->memory.generation) {
        bool retained = aid_conversation_append(&session->memory.history, request->payload, response,
                                                dc->memory.max_bytes, dc->memory.max_turns);
        AID_DEBUG(dc, "MEMORY", "session=%llu retained=%d turns=%zu bytes=%zu evicted=%llu skipped=%llu",
                  (unsigned long long)session->session_id, retained, session->memory.history.count,
                  session->memory.history.bytes, (unsigned long long)session->memory.history.evicted,
                  (unsigned long long)session->memory.history.skipped);
    }
    pthread_mutex_unlock(&session->mutex);
    pthread_mutex_unlock(&dc->memory.mutex);
}

void aid_session_memory_clear(AidSession *session)
{
    pthread_mutex_lock(&session->mutex);
    aid_conversation_clear(&session->memory.history);
    ++session->memory.generation;
    pthread_mutex_unlock(&session->mutex);
}

char *aid_session_memory_status(DaemonContext *dc, AidSession *session)
{
    char *response = NULL;
    pthread_mutex_lock(&dc->memory.mutex);
    pthread_mutex_lock(&session->mutex);
    if (asprintf(&response, "Session memory: %s\nTurns: %zu/%zu\nBytes: %zu/%zu\n"
                 "Evicted: %llu\nSkipped: %llu\n%s",
                 dc->memory.enabled ? "enabled" : "disabled",
                 session->memory.history.count, dc->memory.max_turns,
                 session->memory.history.bytes, dc->memory.max_bytes,
                 (unsigned long long)session->memory.history.evicted,
                 (unsigned long long)session->memory.history.skipped,
                 session->privilege_level == AID_PRIVILEGE_ENABLE ? "AID#" : "AID>") < 0)
        response = NULL;
    pthread_mutex_unlock(&session->mutex);
    pthread_mutex_unlock(&dc->memory.mutex);
    return response;
}

/* Also used for startup settings. Runtime changes trim all sessions immediately.
 * All session mutexes are initialized before config parsing. */
int aid_session_memory_setting(DaemonContext *dc, const char *setting, const char *value)
{
    size_t number = 0;
    bool enabled = false;
    if (!strcmp(setting, "enabled")) {
        if (!strcasecmp(value, "true") || !strcasecmp(value, "yes") ||
            !strcasecmp(value, "on") || !strcmp(value, "1")) enabled = true;
        else if (strcasecmp(value, "false") && strcasecmp(value, "no") &&
                 strcasecmp(value, "off") && strcmp(value, "0")) return -1;
    } else if (!strcmp(setting, "bytes")) {
        if (aid_memory_parse_size(value, 1024, AID_SESSION_BUFFER_MAX, &number)) return -1;
    } else if (!strcmp(setting, "turns")) {
        if (aid_memory_parse_size(value, 1, AID_MAX_HISTORY_TURNS, &number)) return -1;
    } else return -1;

    pthread_mutex_lock(&dc->memory.mutex);
    if (!strcmp(setting, "enabled")) dc->memory.enabled = enabled;
    else if (!strcmp(setting, "bytes")) dc->memory.max_bytes = number;
    else dc->memory.max_turns = number;
    for (size_t index = 0; index < AID_MAX_SESSIONS; ++index) {
        AidSession *session = &dc->sessions.entries[index];
        pthread_mutex_lock(&session->mutex);
        if (!dc->memory.enabled) ++session->memory.generation;
        aid_conversation_trim(&session->memory.history, dc->memory.enabled ? dc->memory.max_bytes : 0,
                              dc->memory.enabled ? dc->memory.max_turns : 0);
        pthread_mutex_unlock(&session->mutex);
    }
    pthread_mutex_unlock(&dc->memory.mutex);
    return 0;
}
