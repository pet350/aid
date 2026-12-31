// Part of aid the Artificial intelligence Daemon
// main.c
// Programs main entry point
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <curl/curl.h>

#include "daemon_context.h"
#include "main.h"
#include "config.h"
#include "commands.h"
#include "environment.h"
#include "io.h"
#include "session_manager.h"
#include "logging.h"
#include "plugin_manager.h"
#include "ldap_auth.h"
#include "file_transfer.h"

const char *const AID_VERSION = "0.5.1-web-search-dev5";
static volatile sig_atomic_t shutdown_requested = 0;

void on_signal(int signal_number)
{
    if (signal_number == SIGTERM || signal_number == SIGINT) shutdown_requested = 1;
}

int fail(DaemonContext *daemon_context, const char *fallback_message)
{
    fprintf(stderr, "AID: %s\n",
            daemon_context->error.last_error ? daemon_context->error.last_error : fallback_message);
    daemon_context_free(daemon_context);
    return 1;
}

int main(int argc, char **argv)
{
    DaemonContext daemon_context;
    daemon_context_init(&daemon_context);

    int immediate_result = aid_commands_handle_immediate(argc, argv);
    if (immediate_result == 1 || immediate_result == 2) {
        daemon_context_free(&daemon_context);
        return 0;
    }

    gchar *config_path = NULL;
    if (aid_commands_find_config(argc, argv, &config_path) < 0) {
        daemon_context_error(&daemon_context, "--config requires a path");
        return fail(&daemon_context, "invalid command line");
    }

    if (aid_config_load(&daemon_context, config_path) < 0) {
        free(config_path);
        return fail(&daemon_context, "config error");
    }

    free(config_path);

    if (aid_commands_parse(&daemon_context, argc, argv) < 0) {
        return fail(&daemon_context, "command-line error");
    }

    if (aid_environment_apply(&daemon_context) < 0) {
        return fail(&daemon_context, "environment override error");
    }

    aid_log_configure(&daemon_context);

    if (daemon_context.runtime.max_sessions < 1 || daemon_context.runtime.max_sessions > AID_MAX_SESSIONS) {
        daemon_context_error(&daemon_context, "max_sessions must be between 1 and %d", AID_MAX_SESSIONS);
        return fail(&daemon_context, "invalid max_sessions");
    }

    if (aid_config_finalize(&daemon_context) < 0) {
        return fail(&daemon_context, "configuration finalization failed");
    }
    if (aid_io_finalize_listeners(&daemon_context) < 0) {
        return fail(&daemon_context, "listener configuration finalization failed");
    }

    if (daemon_context.runtime.help_requested) {
        aid_commands_usage(argv[0]);
        daemon_context_free(&daemon_context);
        return 0;
    }

    if (daemon_context.runtime.version_requested) {
        aid_commands_version();
        daemon_context_free(&daemon_context);
        return 0;
    }

    if (daemon_context.runtime.dump_config) {
        aid_config_dump(&daemon_context);
        daemon_context_free(&daemon_context);
        return 0;
    }

    if (!daemon_context.provider.api_key || !*daemon_context.provider.api_key) {
        return fail(&daemon_context, "provider API key is not configured");
    }

    gboolean encrypted_listener_requires_key = FALSE;
    for (int listener_index = 0; listener_index < daemon_context.listeners.count; listener_index++) {
        if (daemon_context.listeners.entries[listener_index].enabled &&
            daemon_context.listeners.entries[listener_index].encryption_enabled) {
            encrypted_listener_requires_key = TRUE;
            break;
        }
    }
    if (encrypted_listener_requires_key &&
        (!daemon_context.security.master_key || !*daemon_context.security.master_key)) {
        return fail(&daemon_context, "at least one encrypted listener is enabled but no master key is configured");
    }

    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGPIPE, SIG_IGN);

    if (curl_global_init(CURL_GLOBAL_DEFAULT) != 0) {
        return fail(&daemon_context, "curl initialization failed");
    }

    AID_INFO(&daemon_context, "START",
             "%s starting provider=%s model=%s listeners=%d max_sessions=%d max_ai_workers=%d max_queued_requests=%d history_max=%zu",
             AID_VERSION,
             daemon_context.provider.provider,
             daemon_context.provider.model,
             daemon_context.listeners.count,
             daemon_context.runtime.max_sessions,
             daemon_context.runtime.max_ai_workers,
             daemon_context.runtime.max_queued_requests,
             daemon_context.memory.max_bytes);

    if (aid_io_open(&daemon_context) < 0) {
        curl_global_cleanup();
        return fail(&daemon_context, "I/O open failed");
    }

    if (aid_plugins_start(&daemon_context) < 0) {
        aid_io_close(&daemon_context);
        aid_plugins_shutdown(&daemon_context);
        curl_global_cleanup();
        return fail(&daemon_context, "plugin startup failed");
    }

    if (aid_ldap_worker_start(&daemon_context) < 0) {
        aid_io_close(&daemon_context);
        aid_plugins_shutdown(&daemon_context);
        curl_global_cleanup();
        return fail(&daemon_context, "LDAP worker startup failed");
    }
    /* Optional transfer startup unwinds its own resources on failure.
     * Keep normal daemon services running without enabling TCP delivery. */
    if (aid_file_transfer_start(&daemon_context) < 0)
        AID_WARN(&daemon_context, "FILE", "TCP/TLS client delivery disabled; continuing normal daemon operation");
    aid_session_manager_start(&daemon_context);

    while (daemon_context.runtime.running && !shutdown_requested) {
        if (aid_io_service(&daemon_context, 500) < 0) {
            if (errno == EINTR) continue;
            AID_ERROR(&daemon_context, "IO", "I/O service failed: %s",
                      daemon_context.error.last_error ? daemon_context.error.last_error : strerror(errno));
            break;
        }
        aid_ldap_service(&daemon_context);
        aid_session_manager_service(&daemon_context);
    }

    daemon_context.runtime.running = FALSE;
    aid_ldap_worker_stop(&daemon_context);
    aid_session_manager_stop(&daemon_context);
    aid_file_transfer_stop(&daemon_context);
    aid_session_manager_wait(&daemon_context);

    AID_INFO(&daemon_context, "STOP",
             "requests=%llu success=%llu failed=%llu retries=%llu active_sessions=%llu",
             (unsigned long long)daemon_context.stats.requests,
             (unsigned long long)daemon_context.stats.successful_requests,
             (unsigned long long)daemon_context.stats.failed_requests,
             (unsigned long long)daemon_context.retry.total_retries,
             (unsigned long long)daemon_context.stats.active_sessions);

    aid_io_close(&daemon_context);
    aid_plugins_shutdown(&daemon_context);
    curl_global_cleanup();
    daemon_context_free(&daemon_context);
    return 0;
}
