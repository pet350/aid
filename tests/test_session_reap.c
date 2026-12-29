// Exercise the real worker lifecycle without requiring a live UNIX socket.
#include "daemon_context.h"
#include "session_manager.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const AID_VERSION = "test-session-reap";

int main(void)
{
    DaemonContext daemon_context;
    daemon_context_init(&daemon_context);
    daemon_context.runtime.max_sessions = 1;
    daemon_context.runtime.session_idle_timeout = 0;

    for (int cycle = 0; cycle < 64; ++cycle) {
        AidSession *session = aid_session_create(&daemon_context, AID_IO_UNIX, -1, NULL, 0, 0);
        assert(session);
        pthread_mutex_lock(&session->mutex);
        session->input_capacity = 8192;
        session->input_buffer = malloc(session->input_capacity);
        assert(session->input_buffer);
        memset(session->input_buffer, 'x', session->input_capacity);
        session->input_length = session->input_capacity - 1;
        session->privilege_level = AID_PRIVILEGE_ENABLE;
        session->memory.summary.text = strdup("test conversation");
        assert(session->memory.summary.text);
        assert(aid_conversation_append(&session->memory.history, "old", "reply", 1024, 4));
        // Signal the worker as the I/O loop does after EOF. No queued work.
        session->input_closed = TRUE;
        pthread_cond_signal(&session->condition);
        pthread_mutex_unlock(&session->mutex);

        gboolean reaped = FALSE;
        struct timespec pause = { .tv_sec = 0, .tv_nsec = 10000000 };
        for (int attempt = 0; attempt < 200; ++attempt) {
            aid_session_manager_service(&daemon_context);
            pthread_mutex_lock(&session->mutex);
            reaped = !session->active && !session->thread_started;
            if (reaped) {
                assert(!session->input_buffer && !session->input_capacity && !session->input_length);
                assert(!session->memory.history.count && !session->memory.history.bytes);
                assert(!session->memory.summary.text);
                assert(session->privilege_level == AID_PRIVILEGE_USER);
            }
            pthread_mutex_unlock(&session->mutex);
            if (reaped) break;
            nanosleep(&pause, NULL);
        }
        assert(reaped);
        pthread_mutex_lock(&daemon_context.stats.mutex);
        assert(daemon_context.stats.active_sessions == 0);
        pthread_mutex_unlock(&daemon_context.stats.mutex);
    }

    daemon_context_free(&daemon_context);
    puts("64 EOF worker exits: join, stream buffer/history/summary release and slot reuse: PASS");
    return 0;
}
