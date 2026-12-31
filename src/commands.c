// Part of aid the Artificial intelligence Daemon
// commands.c
// functions handling command line options
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#include "commands.h"
#include "main.h"
#include "aid_types.h"
#include "logging.h"
#include "crypto.h"
#include "config.h"
#include "session_manager.h"
#include "io.h"
#include "help.h"
#include "plugin_manager.h"
#include "ai_retry.h"
#include "session_memory.h"
#include "../common/memory_protocol.h"
#include <time.h>
#include <ctype.h>
#include <stdarg.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


static gboolean set_io(DaemonContext *daemon_context, const char *io_mode)
{
    if (!strcasecmp(io_mode, "unix")) daemon_context->io.type = AID_IO_UNIX;
    else if (!strcasecmp(io_mode, "serial")) daemon_context->io.type = AID_IO_SERIAL;
    else if (!strcasecmp(io_mode, "udp")) daemon_context->io.type = AID_IO_UDP;
    else return FALSE;
    return TRUE;
}

void aid_commands_usage(const char *program)
{
    printf("AID - AI Daemon\n\n");
    printf("Usage: %s [options]\n\n", program);
    printf("Configuration:\n");
    printf("  -c, --config FILE             Configuration file\n");
    printf("      --dump-config             Print effective configuration\n");
    printf("\nRuntime/logging:\n");
    printf("  -f, --foreground              Run in foreground\n");
    printf("  -v, --verbose                 Enable verbose logging\n");
    printf("  -d, --debug                   Enable debug/trace logging\n");
    printf("      --no-debug                Disable debug logging\n");
    printf("\nI/O:\n");
    printf("      --io MODE                 unix, serial, or udp\n");
    printf("      --max-sessions N          Maximum concurrent client sessions (1-32)\n");
    printf("      --session-idle-timeout N  UDP idle expiry seconds (0 disables, max %u)\n", AID_MAX_SESSION_IDLE_TIMEOUT);
    printf("      --max-ai-workers N        Maximum simultaneous AI provider calls (1-max-sessions)\n");
    printf("      --max-queued-requests N   Waiting requests per session (1-1024)\n");
    printf("      --max-listeners N         Maximum configured listeners (1-32)\n");
    printf("      --listener-override SPEC  Override a named listener: NAME.FIELD=VALUE\n");
    printf("      --session-history BYTES   Maximum per-session conversation history\n");
    printf("      --session-history-turns N Maximum complete conversation turns\n");
    printf("      --session-history-enabled BOOL  Enable/disable session memory\n");
    printf("      --memory-summary-enabled BOOL    Allow AI memory summarization\n");
    printf("      --memory-summary-threshold N     Summarize after N complete turns\n");
    printf("      --memory-summary-max BYTES      Maximum summary bytes (256-8192)\n");
    printf("      --unix-socket PATH        UNIX socket path\n");
    printf("      --udp-bind ADDRESS        UDP bind address\n");
    printf("      --udp-port PORT           UDP port\n");
    printf("      --serial-device DEVICE    Serial device\n");
    printf("      --serial-baud BAUD        Serial baud rate\n");
    printf("      --serial-data-bits N      Serial data bits\n");
    printf("      --serial-stop-bits N      Serial stop bits\n");
    printf("      --serial-parity VALUE     none, even, odd\n");
    printf("      --serial-terminator STR   Request terminator\n");
    printf("      --response-terminator STR Response terminator\n");
    printf("\nPlugins:\n");
    printf("      --plugins                 Enable startup plugin scan\n");
    printf("      --no-plugins              Disable startup plugin scan\n");
    printf("      --plugin-directory PATH   Absolute trusted plugin directory\n");
    printf("\nAI provider:\n");
    printf("      --provider NAME           Provider name\n");
    printf("      --model NAME              Model name\n");
    printf("      --base-url URL            Provider base URL\n");
    printf("      --endpoint PATH           Provider endpoint\n");
    printf("\nSecurity:\n");
    printf("      --encrypt                 Enable encrypted I/O\n");
    printf("      --no-encrypt              Disable encrypted I/O\n");
    printf("      --master-key KEY          Transport/credential master key\n");
    printf("\nChunk/retry:\n");
    printf("      --max-chunk BYTES         Maximum AI chunk size\n");
    printf("      --chunk-overlap BYTES     Chunk overlap\n");
    printf("      --retries N               Maximum AI retries (0-%d)\n", AID_RETRY_MAX_RETRIES);
    printf("      --retry-delay SEC         Base retry delay (0-%d seconds)\n", AID_RETRY_MAX_BASE_DELAY);
    printf("\nOther:\n");
    printf("  -V, --version                 Show version\n");
    printf("  -h, --help                    Show this help\n");
    printf("\nEnvironment variables use the AID_ prefix, for example AID_VERBOSE=1.\n");
    printf("Precedence: config file < command line < environment.\n");
}

void aid_commands_version(void)
{
    printf("AID %s\n", AID_VERSION);
}

int aid_commands_handle_immediate(int argc, char **argv)
{
    gboolean help=FALSE, version=FALSE;
    for(int argument_index=1;argument_index<argc;argument_index++){
        if(!strcmp(argv[argument_index],"--help") || !strcmp(argv[argument_index],"-h")) help=TRUE;
        if(!strcmp(argv[argument_index],"--version") || !strcmp(argv[argument_index],"-V")) version=TRUE;
    }
    if(getenv("AID_HELP")) help=TRUE;
    if(getenv("AID_VERSION")) version=TRUE;
    if(help){ aid_commands_usage(argv[0]); return 1; }
    if(version){ aid_commands_version(); return 2; }
    return 0;
}

int aid_commands_find_config(int argc, char **argv, gchar **path_out)
{
    const char *config_environment = getenv("AID_CONFIG");
    if (config_environment && *config_environment) {
        *path_out = strdup(config_environment);
        return 0;
    }

    for (int argument_index = 1; argument_index < argc; argument_index++) {
        if (!strcmp(argv[argument_index], "--config") || !strcmp(argv[argument_index], "-c")) {
            if (argument_index + 1 >= argc) return -1;
            *path_out = strdup(argv[argument_index + 1]);
            return 0;
        }
        if (!strncmp(argv[argument_index], "--config=", 9)) {
            *path_out = strdup(argv[argument_index] + 9);
            return 0;
        }
    }

    *path_out = strdup("/etc/aid/aid.conf");
    return 0;
}

int aid_commands_parse(DaemonContext *daemon_context, int argc, char **argv)
{
    enum {
        OPT_NO_DEBUG = 1000, OPT_DUMP_CONFIG, OPT_IO,
        OPT_UNIX_SOCKET, OPT_UDP_BIND, OPT_UDP_PORT, OPT_SERIAL_DEVICE,
        OPT_SERIAL_BAUD, OPT_SERIAL_DATA_BITS, OPT_SERIAL_STOP_BITS,
        OPT_SERIAL_PARITY, OPT_SERIAL_TERM, OPT_RESPONSE_TERM, OPT_PROVIDER,
        OPT_MODEL, OPT_BASE_URL, OPT_ENDPOINT, OPT_ENCRYPT, OPT_NO_ENCRYPT,
        OPT_MASTER_KEY, OPT_MAX_CHUNK, OPT_CHUNK_OVERLAP, OPT_RETRIES,
        OPT_RETRY_DELAY, OPT_MAX_SESSIONS, OPT_SESSION_HISTORY,
        OPT_MAX_AI_WORKERS, OPT_MAX_QUEUED_REQUESTS, OPT_MAX_LISTENERS, OPT_LISTENER_OVERRIDE,
        OPT_PLUGINS, OPT_NO_PLUGINS, OPT_PLUGIN_DIRECTORY, OPT_MEMORY_TURNS, OPT_MEMORY_ENABLED,
        OPT_SUMMARY_ENABLED, OPT_SUMMARY_THRESHOLD, OPT_SUMMARY_BYTES, OPT_SESSION_IDLE_TIMEOUT
    };

    static const struct option long_options[] = {
        {"config", required_argument, 0, 'c'},
        {"foreground", no_argument, 0, 'f'},
        {"verbose", no_argument, 0, 'v'},
        {"debug", no_argument, 0, 'd'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 'V'},
        {"no-debug", no_argument, 0, OPT_NO_DEBUG},
        {"dump-config", no_argument, 0, OPT_DUMP_CONFIG},
        {"io", required_argument, 0, OPT_IO},
        {"unix-socket", required_argument, 0, OPT_UNIX_SOCKET},
        {"udp-bind", required_argument, 0, OPT_UDP_BIND},
        {"udp-port", required_argument, 0, OPT_UDP_PORT},
        {"serial-device", required_argument, 0, OPT_SERIAL_DEVICE},
        {"serial-baud", required_argument, 0, OPT_SERIAL_BAUD},
        {"serial-data-bits", required_argument, 0, OPT_SERIAL_DATA_BITS},
        {"serial-stop-bits", required_argument, 0, OPT_SERIAL_STOP_BITS},
        {"serial-parity", required_argument, 0, OPT_SERIAL_PARITY},
        {"serial-terminator", required_argument, 0, OPT_SERIAL_TERM},
        {"response-terminator", required_argument, 0, OPT_RESPONSE_TERM},
        {"provider", required_argument, 0, OPT_PROVIDER},
        {"model", required_argument, 0, OPT_MODEL},
        {"base-url", required_argument, 0, OPT_BASE_URL},
        {"endpoint", required_argument, 0, OPT_ENDPOINT},
        {"encrypt", no_argument, 0, OPT_ENCRYPT},
        {"no-encrypt", no_argument, 0, OPT_NO_ENCRYPT},
        {"master-key", required_argument, 0, OPT_MASTER_KEY},
        {"max-chunk", required_argument, 0, OPT_MAX_CHUNK},
        {"chunk-overlap", required_argument, 0, OPT_CHUNK_OVERLAP},
        {"retries", required_argument, 0, OPT_RETRIES},
        {"retry-delay", required_argument, 0, OPT_RETRY_DELAY},
        {"max-sessions", required_argument, 0, OPT_MAX_SESSIONS},
        {"session-idle-timeout", required_argument, 0, OPT_SESSION_IDLE_TIMEOUT},
        {"session-history", required_argument, 0, OPT_SESSION_HISTORY},
        {"session-history-turns", required_argument, 0, OPT_MEMORY_TURNS},
        {"session-history-enabled", required_argument, 0, OPT_MEMORY_ENABLED},
        {"memory-summary-enabled", required_argument, 0, OPT_SUMMARY_ENABLED},
        {"memory-summary-threshold", required_argument, 0, OPT_SUMMARY_THRESHOLD},
        {"memory-summary-max", required_argument, 0, OPT_SUMMARY_BYTES},
        {"max-ai-workers", required_argument, 0, OPT_MAX_AI_WORKERS},
        {"max-queued-requests", required_argument, 0, OPT_MAX_QUEUED_REQUESTS},
        {"max-listeners", required_argument, 0, OPT_MAX_LISTENERS},
        {"listener-override", required_argument, 0, OPT_LISTENER_OVERRIDE},
        {"plugins", no_argument, 0, OPT_PLUGINS},
        {"no-plugins", no_argument, 0, OPT_NO_PLUGINS},
        {"plugin-directory", required_argument, 0, OPT_PLUGIN_DIRECTORY},
        {0,0,0,0}
    };

    optind = 1;
    int option_code;
    while ((option_code = getopt_long(argc, argv, "c:fvdhV", long_options, NULL)) != -1) {
        switch (option_code) {
        case 'c': free(daemon_context->files.config_file); daemon_context->files.config_file = strdup(optarg); break;
        case 'f': daemon_context->runtime.foreground = TRUE; break;
        case 'v': daemon_context->runtime.verbose = TRUE; break;
        case 'd': daemon_context->runtime.debug = TRUE; break;
        case 'h': daemon_context->runtime.help_requested = TRUE; daemon_context->runtime.running = FALSE; break;
        case 'V': daemon_context->runtime.version_requested = TRUE; daemon_context->runtime.running = FALSE; break;
        case OPT_PLUGINS:
            daemon_context->plugins.enabled = TRUE;
            break;
        case OPT_NO_PLUGINS:
            daemon_context->plugins.enabled = FALSE;
            break;
        case OPT_PLUGIN_DIRECTORY:
            free(daemon_context->plugins.directory);
            daemon_context->plugins.directory = strdup(optarg);
            if (!daemon_context->plugins.directory) return -1;
            break;
        case OPT_NO_DEBUG: daemon_context->runtime.debug = FALSE; break;
        case OPT_DUMP_CONFIG: daemon_context->runtime.dump_config = TRUE; break;
        case OPT_IO: if (!set_io(daemon_context,optarg)) { daemon_context_error(daemon_context,"invalid --io value '%s'",optarg); return -1; } break;
        case OPT_UNIX_SOCKET: free(daemon_context->io.unix_path); daemon_context->io.unix_path=strdup(optarg); break;
        case OPT_UDP_BIND: free(daemon_context->io.bind_address); daemon_context->io.bind_address=strdup(optarg); break;
        case OPT_UDP_PORT: daemon_context->io.udp_port=atoi(optarg); break;
        case OPT_SERIAL_DEVICE: free(daemon_context->io.serial_device); daemon_context->io.serial_device=strdup(optarg); break;
        case OPT_SERIAL_BAUD: daemon_context->io.baud=atoi(optarg); break;
        case OPT_SERIAL_DATA_BITS: daemon_context->io.data_bits=atoi(optarg); break;
        case OPT_SERIAL_STOP_BITS: daemon_context->io.stop_bits=atoi(optarg); break;
        case OPT_SERIAL_PARITY:
            if (!strcasecmp(optarg,"none")) daemon_context->io.parity='N';
            else if (!strcasecmp(optarg,"even")) daemon_context->io.parity='E';
            else if (!strcasecmp(optarg,"odd")) daemon_context->io.parity='O';
            else { daemon_context_error(daemon_context,"invalid parity '%s'",optarg); return -1; }
            break;
        case OPT_SERIAL_TERM: free(daemon_context->io.terminator); daemon_context->io.terminator=strdup(optarg); break;
        case OPT_RESPONSE_TERM: free(daemon_context->io.response_terminator); daemon_context->io.response_terminator=strdup(optarg); break;
        case OPT_PROVIDER: free(daemon_context->provider.provider); daemon_context->provider.provider=strdup(optarg); break;
        case OPT_MODEL: free(daemon_context->provider.model); daemon_context->provider.model=strdup(optarg); break;
        case OPT_BASE_URL: free(daemon_context->provider.base_url); daemon_context->provider.base_url=strdup(optarg); break;
        case OPT_ENDPOINT: free(daemon_context->provider.endpoint); daemon_context->provider.endpoint=strdup(optarg); break;
        case OPT_ENCRYPT: daemon_context->security.enabled=TRUE; break;
        case OPT_NO_ENCRYPT: daemon_context->security.enabled=FALSE; break;
        case OPT_MASTER_KEY: free(daemon_context->security.master_key); daemon_context->security.master_key=strdup(optarg); break;
        case OPT_MAX_CHUNK: daemon_context->chunk.max_chunk=(size_t)strtoull(optarg,NULL,10); break;
        case OPT_CHUNK_OVERLAP: daemon_context->chunk.overlap=(size_t)strtoull(optarg,NULL,10); break;
        case OPT_RETRIES:
            if (aid_retry_parse_value(optarg, AID_RETRY_MAX_RETRIES,
                                      &daemon_context->retry.max_retries) != 0) {
                daemon_context_error(daemon_context, "--retries must be an integer in range 0-%d",
                                     AID_RETRY_MAX_RETRIES);
                return -1;
            }
            break;
        case OPT_RETRY_DELAY:
            if (aid_retry_parse_value(optarg, AID_RETRY_MAX_BASE_DELAY,
                                      &daemon_context->retry.delay_sec) != 0) {
                daemon_context_error(daemon_context, "--retry-delay must be an integer in range 0-%d",
                                     AID_RETRY_MAX_BASE_DELAY);
                return -1;
            }
            break;
        case OPT_SESSION_IDLE_TIMEOUT:
            if (aid_memory_parse_size(optarg, 0, AID_MAX_SESSION_IDLE_TIMEOUT,
                                       &daemon_context->runtime.session_idle_timeout)) {
                daemon_context_error(daemon_context, "--session-idle-timeout must be an integer in range 0-%u",
                                     AID_MAX_SESSION_IDLE_TIMEOUT);
                return -1;
            }
            break;
        case OPT_MAX_SESSIONS:
            daemon_context->runtime.max_sessions=atoi(optarg);
            if (daemon_context->runtime.max_sessions < 1 || daemon_context->runtime.max_sessions > AID_MAX_SESSIONS) {
                daemon_context_error(daemon_context,"--max-sessions must be between 1 and %d",AID_MAX_SESSIONS);
                return -1;
            }
            break;
        case OPT_SESSION_HISTORY: case OPT_MEMORY_TURNS: case OPT_MEMORY_ENABLED:
        case OPT_SUMMARY_ENABLED: case OPT_SUMMARY_THRESHOLD: case OPT_SUMMARY_BYTES:
            if (aid_session_memory_setting(daemon_context,
                    option_code == OPT_SESSION_HISTORY ? "bytes" :
                    option_code == OPT_MEMORY_TURNS ? "turns" : option_code == OPT_MEMORY_ENABLED ? "enabled" :
                    option_code == OPT_SUMMARY_ENABLED ? "summary-enabled" :
                    option_code == OPT_SUMMARY_THRESHOLD ? "summary-threshold" : "summary-bytes", optarg)) {
                daemon_context_error(daemon_context, "invalid session history option");
                return -1;
            }
            break;
        case OPT_MAX_AI_WORKERS:
            daemon_context->runtime.max_ai_workers = atoi(optarg);
            daemon_context->runtime.max_ai_workers_explicit = TRUE;
            if (daemon_context->runtime.max_ai_workers < 1 || daemon_context->runtime.max_ai_workers > daemon_context->runtime.max_sessions) {
                daemon_context_error(daemon_context, "--max-ai-workers must be between 1 and max-sessions (%d)", daemon_context->runtime.max_sessions);
                return -1;
            }
            break;
        case OPT_MAX_QUEUED_REQUESTS:
            daemon_context->runtime.max_queued_requests = atoi(optarg);
            if (daemon_context->runtime.max_queued_requests < 1 || daemon_context->runtime.max_queued_requests > 1024) {
                daemon_context_error(daemon_context, "--max-queued-requests must be between 1 and 1024");
                return -1;
            }
            break;
        case OPT_MAX_LISTENERS:
            daemon_context->runtime.max_listeners = atoi(optarg);
            if (daemon_context->runtime.max_listeners < 1 || daemon_context->runtime.max_listeners > AID_MAX_LISTENERS) {
                daemon_context_error(daemon_context, "--max-listeners must be between 1 and %d", AID_MAX_LISTENERS);
                return -1;
            }
            break;
        case OPT_LISTENER_OVERRIDE:
            if (aid_listener_apply_override(daemon_context, optarg) != 0) return -1;
            break;
        default:
            daemon_context_error(daemon_context, "invalid or incomplete command-line option");
            return -1;
        }
    }

    return 0;
}


static char *command_response(const char *format, ...) __attribute__((format(printf, 1, 2)));
static char *command_response(const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(NULL, 0, format, arguments);
    va_end(arguments);
    if (length < 0) return NULL;
    char *response = malloc((size_t)length + 1);
    if (!response) return NULL;
    va_start(arguments, format);
    vsnprintf(response, (size_t)length + 1, format, arguments);
    va_end(arguments);
    return response;
}

static const char *privilege_prompt(const AidSession *session)
{
    return session->privilege_level == AID_PRIVILEGE_ENABLE ? "AID#" : "AID>";
}

static char *trim_command(char *text)
{
    while (*text && isspace((unsigned char)*text)) text++;
    char *end = text + strlen(text);
    while (end > text && isspace((unsigned char)end[-1])) *--end = '\0';
    return text;
}

static gboolean privileged_command(const char *command)
{
    if (!strncmp(command, "/log level ", 11)) return TRUE;
    if (!strcmp(command, "/debug on") || !strcmp(command, "/debug off") ||
        !strcmp(command, "/verbose on") || !strcmp(command, "/verbose off") ||
        !strcmp(command, "/dump config") || !strcmp(command, "/ai retry on") ||
        !strcmp(command, "/ai retry off")) return TRUE;
    if (!strcmp(command, "/ai retry max") || !strncmp(command, "/ai retry max ", 14) ||
        !strcmp(command, "/ai retry delay") || !strncmp(command, "/ai retry delay ", 16)) return TRUE;
    if (!strncmp(command, "/listeners add", 14) && (command[14] == '\0' || isspace((unsigned char)command[14]))) return TRUE;
    if (!strncmp(command, "/listeners stop", 15) && (command[15] == '\0' || isspace((unsigned char)command[15]))) return TRUE;
    if (!strncmp(command, "/listeners reset", 16) && (command[16] == '\0' || isspace((unsigned char)command[16]))) return TRUE;
    return FALSE;
}

char *aid_commands_handle_session(DaemonContext *daemon_context, AidSession *session, const char *payload)
{
    if (!daemon_context || !session || !payload) return NULL;
    char *copy = strdup(payload);
    if (!copy) return NULL;
    char *command = trim_command(copy);
    if (*command != '/') { free(copy); return NULL; }

    char *response = NULL;

    if (!strcmp(command, AID_MEMORY_QUERY)) {
        response = strdup(AID_MEMORY_CAPABILITY);
    } else if (!strcmp(command, AID_SUMMARY_QUERY)) {
        pthread_mutex_lock(&daemon_context->memory.mutex);
        response = strdup(daemon_context->memory.summary.enabled ? AID_SUMMARY_CAPABILITY : "% Summary disabled.");
        pthread_mutex_unlock(&daemon_context->memory.mutex);
    } else if (!strncmp(payload, AID_MEMORY_PREFIX, strlen(AID_MEMORY_PREFIX)) ||
               !strncmp(payload, AID_SUMMARY_PREFIX, strlen(AID_SUMMARY_PREFIX))) {
        /* Validated and queued by the session manager, after authentication input handling. */
    } else if (!strcmp(command, "/help")) {
        pthread_mutex_lock(&session->mutex);
        gboolean is_privileged = session->privilege_level == AID_PRIVILEGE_ENABLE;
        pthread_mutex_unlock(&session->mutex);
        response = aid_help_response(daemon_context, is_privileged);
    } else if (!strncmp(command, "/plugins", 8) &&
               (!command[8] || isspace((unsigned char)command[8]))) {
        response = aid_plugins_manage(daemon_context, session, command);
    } else if (!strcmp(command, "/version")) {
        response = command_response("AID %s\n", AID_VERSION);
    } else if (daemon_context->ldap.enabled &&
               (!strcmp(command, "/enable") || !strncmp(command, "/enable ", 8))) {
        response = strdup("% LDAP requires exact /enable command and authentication prompts.");
    } else if (!strcmp(command, "/enable")) {
        if (!daemon_context->security.enable_password_hash || !*daemon_context->security.enable_password_hash) {
            response = strdup("Enable authentication is not configured.\n");
        } else {
            response = strdup("Password required. Use /enable <password>.\n");
        }
    } else if (!strncmp(command, "/enable ", 8)) {
        const char *password = command + 8;
        if (!daemon_context->security.enable_password_hash || !*daemon_context->security.enable_password_hash) {
            response = strdup("Enable authentication is not configured.\n");
        } else if (aid_password_verify(password, daemon_context->security.enable_password_hash)) {
            pthread_mutex_lock(&session->mutex);
            if (session->privilege_level != AID_PRIVILEGE_ENABLE) ++session->auth.generation;
            session->privilege_level = AID_PRIVILEGE_ENABLE;
            pthread_mutex_unlock(&session->mutex);
            response = strdup("Privileged mode enabled.\nAID#");
            AID_INFO(daemon_context, "AUTH", "session=%llu entered privileged mode", (unsigned long long)session->session_id);
        } else {
            response = strdup("% Enable authentication failed.\n");
            AID_ERROR(daemon_context, "AUTH", "session=%llu failed enable authentication", (unsigned long long)session->session_id);
        }
    } else if (!strcmp(command, "/disable")) {
        pthread_mutex_lock(&session->mutex);
        gboolean was_privileged = session->privilege_level == AID_PRIVILEGE_ENABLE;
        ++session->auth.generation;
        session->privilege_level = AID_PRIVILEGE_USER;
        pthread_mutex_unlock(&session->mutex);
        response = strdup(was_privileged ? "User mode.\nAID>" : "Already in user mode.\nAID>");
    } else if (!strcmp(command, "/log status") || !strcmp(command, "/log level")) {
        response = command_response("Logging level: %s\nConfigured default: %s\nRuntime override: %s\n%s",
            aid_log_level_name((AidLogLevel)atomic_load(&daemon_context->logging.active_level)),
            aid_log_level_name((AidLogLevel)atomic_load(&daemon_context->logging.configured_level)),
            atomic_load(&daemon_context->logging.runtime_override) ? "active" : "none",
            privilege_prompt(session));
    } else if (!strcmp(command, "/debug status")) {
        response = command_response("Debug: %s\n%s", daemon_context->runtime.debug ? "enabled" : "disabled", privilege_prompt(session));
    } else if (!strcmp(command, "/verbose status")) {
        response = command_response("Verbose: %s\n%s", daemon_context->runtime.verbose ? "enabled" : "disabled", privilege_prompt(session));
    } else if (!strcmp(command, "/ai retry status")) {
        pthread_mutex_lock(&daemon_context->stats.mutex);
        gboolean retry_enabled = daemon_context->retry.enabled;
        gint retry_maximum = daemon_context->retry.max_retries;
        gint retry_delay = daemon_context->retry.delay_sec;
        pthread_mutex_unlock(&daemon_context->stats.mutex);
        response = command_response("AI Retry: %s\nMax retries: %d\nBase delay: %d seconds\n%s",
                                    retry_enabled ? "enabled" : "disabled",
                                    retry_maximum, retry_delay, privilege_prompt(session));
    } else if (!strcmp(command, "/status")) {
        gboolean any_encrypted_listener = FALSE;
        gboolean any_plaintext_listener = FALSE;
        for (int listener_index = 0; listener_index < daemon_context->listeners.count; listener_index++) {
            AidListener *listener = &daemon_context->listeners.entries[listener_index];
            if (!listener->enabled) continue;
            if (listener->encryption_enabled) any_encrypted_listener = TRUE;
            else any_plaintext_listener = TRUE;
        }
        const char *encryption_status = any_encrypted_listener && any_plaintext_listener ? "per-listener" :
                                        any_encrypted_listener ? "enabled" : "disabled";
        pthread_mutex_lock(&daemon_context->stats.mutex);
        guint64 requests_received = daemon_context->stats.requests;
        guint64 active_sessions = daemon_context->stats.active_sessions;
        gboolean retry_enabled = daemon_context->retry.enabled;
        gint retry_maximum = daemon_context->retry.max_retries;
        gint retry_delay = daemon_context->retry.delay_sec;
        pthread_mutex_unlock(&daemon_context->stats.mutex);
        response = command_response("AID %s\nProvider: %s\nModel: %s\nEncryption: %s\nListeners: %d\nSessions: %llu/%d\nRequests: %llu\nActive sessions: %llu\nUDP idle timeout: %zu seconds (0 disables)\nRetry: %s (%d retries, %d sec)\nTCP/TLS file delivery: %s\n%s",
                                    AID_VERSION, daemon_context->provider.provider, daemon_context->provider.model,
                                    encryption_status, daemon_context->listeners.count,
                                    (unsigned long long)active_sessions,
                                    daemon_context->runtime.max_sessions,
                                    (unsigned long long)requests_received,
                                    (unsigned long long)active_sessions,
                                    daemon_context->runtime.session_idle_timeout,
                                    retry_enabled ? "enabled" : "disabled",
                                    retry_maximum, retry_delay,
                                    atomic_load(&daemon_context->transfers.running) ? "enabled" : "disabled",
                                    privilege_prompt(session));
    } else if (!strcmp(command, "/stats")) {
        pthread_mutex_lock(&daemon_context->stats.mutex);
        guint64 requests_received = daemon_context->stats.requests;
        guint64 requests_completed = daemon_context->stats.successful_requests;
        guint64 requests_failed = daemon_context->stats.failed_requests;
        guint64 total_retries = daemon_context->retry.total_retries;
        guint64 active_sessions = daemon_context->stats.active_sessions;
        guint64 expired_udp_sessions = daemon_context->stats.expired_udp_sessions;
        guint64 bytes_received = daemon_context->stats.bytes_received;
        guint64 bytes_sent = daemon_context->stats.bytes_sent;
        pthread_mutex_unlock(&daemon_context->stats.mutex);
        response = command_response("Requests received: %llu\nRequests completed: %llu\nRequests failed: %llu\nRetries: %llu\nActive sessions: %llu\nExpired UDP sessions: %llu\nBytes received: %llu\nBytes sent: %llu\n%s",
                                    (unsigned long long)requests_received,
                                    (unsigned long long)requests_completed,
                                    (unsigned long long)requests_failed,
                                    (unsigned long long)total_retries,
                                    (unsigned long long)active_sessions,
                                    (unsigned long long)expired_udp_sessions,
                                    (unsigned long long)bytes_received,
                                    (unsigned long long)bytes_sent,
                                    privilege_prompt(session));
    } else if (!strcmp(command, "/sessions timeout")) {
        response = command_response("UDP idle timeout: %zu seconds (0 disables)\n%s",
                                    daemon_context->runtime.session_idle_timeout, privilege_prompt(session));
    } else if (!strncmp(command, "/sessions timeout ", 18)) {
        pthread_mutex_lock(&session->mutex);
        gboolean privileged = session->privilege_level == AID_PRIVILEGE_ENABLE;
        pthread_mutex_unlock(&session->mutex);
        if (!privileged) response = strdup("% Insufficient privilege. Enter enable mode first.\nAID>");
        else if (aid_memory_parse_size(command + 18, 0, AID_MAX_SESSION_IDLE_TIMEOUT,
                                       &daemon_context->runtime.session_idle_timeout))
            response = command_response("%% Usage: /sessions timeout <0-%u>\nAID#", AID_MAX_SESSION_IDLE_TIMEOUT);
        else response = command_response("UDP idle timeout: %zu seconds (0 disables; runtime only)\nAID#",
                                         daemon_context->runtime.session_idle_timeout);
    } else if (!strcmp(command, "/sessions")) {
        char buffer[8192]; size_t used = 0;
        used += (size_t)snprintf(buffer + used, sizeof(buffer) - used, "AID Sessions\nID  Transport  State  Privilege\n");
        for (int index = 0; index < daemon_context->runtime.max_sessions && used + 128 < sizeof(buffer); index++) {
            AidSession *other = &daemon_context->sessions.entries[index];
            pthread_mutex_lock(&other->mutex);
            if (other->active) {
                used += (size_t)snprintf(buffer + used, sizeof(buffer) - used, "%llu  %-9s  %-5s  %s\n",
                    (unsigned long long)other->session_id, aid_session_transport_name(other->transport_type),
                    other->stopping ? "STOP" : other->request_active ? "BUSY" : other->queued_requests ? "QUEUE" : "IDLE",
                    other->privilege_level == AID_PRIVILEGE_ENABLE ? "ENABLE" : "USER");
            }
            pthread_mutex_unlock(&other->mutex);
        }
        response = strdup(buffer);
    } else if (!strcmp(command, "/listeners") || !strcmp(command, "/listener status")) {
        char buffer[8192];
        size_t used = 0;
        used += (size_t)snprintf(buffer + used, sizeof(buffer) - used,
                                "AID listeners\nID/NAME                  TYPE    ENDPOINT                         STATUS  ENCRYPTION\n");
        for (int listener_index = 0; listener_index < daemon_context->listeners.count && used + 256 < sizeof(buffer); listener_index++) {
            AidListener *listener = &daemon_context->listeners.entries[listener_index];
            char endpoint[256];
            const char *type_name = listener->type == AID_IO_UNIX ? "unix" : listener->type == AID_IO_SERIAL ? "serial" : "udp";
            if (listener->type == AID_IO_UDP)
                snprintf(endpoint, sizeof(endpoint), "%s:%d", listener->bind_address && *listener->bind_address ? listener->bind_address : "0.0.0.0", listener->udp_port);
            else if (listener->type == AID_IO_UNIX)
                snprintf(endpoint, sizeof(endpoint), "%s", listener->unix_path ? listener->unix_path : "");
            else
                snprintf(endpoint, sizeof(endpoint), "%s %d baud", listener->serial_device ? listener->serial_device : "", listener->baud);
            const char *status = !listener->enabled ? "DISABLED" : listener->opened ? "UP" : "DOWN";
            const char *encryption = listener->encryption_enabled ? "ON" : "OFF";
            used += (size_t)snprintf(buffer + used, sizeof(buffer) - used, "%-24s %-7s %-32s %-7s %s\n",
                                     listener->name ? listener->name : "(unnamed)", type_name, endpoint, status, encryption);
        }
        if (used + 16 < sizeof(buffer)) {
            used += (size_t)snprintf(buffer + used, sizeof(buffer) - used, "%s", privilege_prompt(session));
        }
        response = strdup(buffer);
    } else if (!strcmp(command, "/session memory")) {
        response = aid_session_memory_status(daemon_context, session);
    } else if (!strcmp(command, "/session memory summary")) {
        response = aid_session_memory_summary(session);
    } else if (!strcmp(command, "/session memory clear")) {
        aid_session_memory_clear(session);
        response = command_response("Session memory cleared.\n%s", privilege_prompt(session));
    } else if (!strncmp(command, "/session memory set ", 20)) {
        pthread_mutex_lock(&session->mutex);
        gboolean privileged = session->privilege_level == AID_PRIVILEGE_ENABLE;
        pthread_mutex_unlock(&session->mutex);
        char setting[32], value[32], trailing;
        if (!privileged) response = strdup("% Insufficient privilege. Enter enable mode first.\nAID>");
        else if (sscanf(command + 20, "%31s %31s %c", setting, value, &trailing) != 2 ||
                 aid_session_memory_setting(daemon_context, setting, value))
            response = strdup("% Usage: /session memory set enabled <true|false>, bytes <1024-16777216>, turns <1-4096>, summary-enabled <true|false>, summary-threshold <2-4096>, summary-bytes <256-8192>");
        else response = aid_session_memory_status(daemon_context, session);
    } else if (!strcmp(command, "/session")) {
        pthread_mutex_lock(&session->mutex);
        response = command_response("Session: %llu\nTransport: %s\nPrivilege: %s\nQueued requests: %zu\nCompleted: %llu\nFailed: %llu\n%s",
            (unsigned long long)session->session_id, aid_session_transport_name(session->transport_type),
            session->privilege_level == AID_PRIVILEGE_ENABLE ? "ENABLE" : "USER", session->queued_requests,
            (unsigned long long)session->requests_completed, (unsigned long long)session->requests_failed,
            session->privilege_level == AID_PRIVILEGE_ENABLE ? "AID#" : "AID>");
        pthread_mutex_unlock(&session->mutex);
    } else if (privileged_command(command)) {
        pthread_mutex_lock(&session->mutex);
        gboolean privileged = session->privilege_level == AID_PRIVILEGE_ENABLE;
        pthread_mutex_unlock(&session->mutex);
        if (!privileged) response = strdup("% Insufficient privilege. Enter enable mode first.\nAID>");
        else if (!strncmp(command, "/log level ", 11)) {
            const char *level_text = command + 11;
            AidLogLevel requested_level;
            if (!strcmp(level_text, "default")) {
                aid_log_reset_level(daemon_context);
                response = strdup("Logging level restored to configured default.\nAID#");
            } else if (aid_log_parse_level(level_text, &requested_level)) {
                aid_log_set_level(daemon_context, requested_level);
                response = command_response("Logging level: %s\nAID#", aid_log_level_name(requested_level));
            } else {
                response = strdup("% Invalid level. Use error, warn, info, debug, trace, or default.\nAID#");
            }
        }
        else if (!strcmp(command, "/debug on")) { daemon_context->runtime.debug = TRUE; response = strdup("Debug enabled.\nAID#"); }
        else if (!strcmp(command, "/debug off")) { daemon_context->runtime.debug = FALSE; response = strdup("Debug disabled.\nAID#"); }
        else if (!strcmp(command, "/verbose on")) { daemon_context->runtime.verbose = TRUE; response = strdup("Verbose enabled.\nAID#"); }
        else if (!strcmp(command, "/verbose off")) { daemon_context->runtime.verbose = FALSE; response = strdup("Verbose disabled.\nAID#"); }
        else if (!strcmp(command, "/dump config")) {
            /* aid_config_dump writes to stdout, so capture-free command response is deliberately concise. */
            response = command_response("Use local --dump-config for the full startup configuration.\nAID#");
        } else if (!strncmp(command, "/listeners add", 14) && (command[14] == '\0' || isspace((unsigned char)command[14]))) {
            char *arguments = command + 14;
            while (*arguments && isspace((unsigned char)*arguments)) arguments++;
            char *save_pointer = NULL;
            char *type = strtok_r(arguments, " \t", &save_pointer);
            char *name = strtok_r(NULL, " \t", &save_pointer);
            char *endpoint = strtok_r(NULL, " \t", &save_pointer);
            char *extra = strtok_r(NULL, " \t", &save_pointer);
            char *unexpected = strtok_r(NULL, " \t", &save_pointer);
            if (!type || !name || !endpoint || unexpected ||
                (!strcasecmp(type, "unix") && extra) ||
                (extra && strcasecmp(type, "udp") && strcasecmp(type, "serial"))) {
                response = strdup("% Usage: /listeners add udp <name> <port> [bind-address] | unix <name> <path> | serial <name> <device> [baud]\nAID#");
            } else {
                int add_result = aid_io_listener_add(daemon_context, type, name, endpoint, extra);
                if (add_result == 0)
                    response = command_response("Listener '%s' added and started. Use /listeners to verify status.\nAID#", name);
                else if (add_result == -2)
                    response = command_response("%% Listener '%s' could not be opened and was not added. Check the daemon log.\nAID#", name);
                else
                    response = strdup("% Invalid listener parameters, duplicate name, or listener capacity reached.\nUsage: /listeners add udp <name> <port> [bind-address] | unix <name> <path> | serial <name> <device> [baud]\nAID#");
            }
        } else if (!strncmp(command, "/listeners stop", 15) && (command[15] == '\0' || isspace((unsigned char)command[15]))) {
            char *name = command + 15;
            while (*name && isspace((unsigned char)*name)) name++;
            if (!*name || strpbrk(name, " \t")) response = strdup("% Usage: /listeners stop <name>\nAID#");
            else if (aid_io_listener_stop(daemon_context, name) == 0)
                response = command_response("Listener '%s' stopped.\nAID#", name);
            else response = command_response("%% Unknown listener '%s'. Use /listeners to list names.\nAID#", name);
        } else if (!strncmp(command, "/listeners reset", 16) && (command[16] == '\0' || isspace((unsigned char)command[16]))) {
            char *name = command + 16;
            while (*name && isspace((unsigned char)*name)) name++;
            if (!*name || strpbrk(name, " \t")) response = strdup("% Usage: /listeners reset <name>\nAID#");
            else {
                int reset_result = aid_io_listener_reset(daemon_context, name);
                if (reset_result == 0) response = command_response("Listener '%s' reset and started.\nAID#", name);
                else if (reset_result == -2) response = command_response("%% Listener '%s' failed to restart. Check the daemon log.\nAID#", name);
                else response = command_response("%% Unknown listener '%s'. Use /listeners to list names.\nAID#", name);
            }
        } else if (!strcmp(command, "/ai retry on") || !strcmp(command, "/ai retry off")) {
            gboolean enabled = !strcmp(command, "/ai retry on");
            pthread_mutex_lock(&daemon_context->stats.mutex);
            daemon_context->retry.enabled = enabled;
            pthread_mutex_unlock(&daemon_context->stats.mutex);
            response = strdup(enabled ? "AI retry enabled.\nAID#" : "AI retry disabled.\nAID#");
        } else if (!strcmp(command, "/ai retry max") || !strncmp(command, "/ai retry max ", 14) ||
                   !strcmp(command, "/ai retry delay") || !strncmp(command, "/ai retry delay ", 16)) {
            gboolean is_count = !strncmp(command, "/ai retry max", 13);
            const char *arguments = command + (is_count ? 13 : 15);
            int maximum = is_count ? AID_RETRY_MAX_RETRIES : AID_RETRY_MAX_BASE_DELAY;
            gint parsed_value;
            if (aid_retry_parse_value(arguments, maximum, &parsed_value) != 0) {
                response = command_response("%% Invalid retry %s. Use an integer 0-%d%s.\nAID#",
                                            is_count ? "count" : "delay", maximum,
                                            is_count ? "" : " seconds");
            } else {
                pthread_mutex_lock(&daemon_context->stats.mutex);
                if (is_count) daemon_context->retry.max_retries = parsed_value;
                else daemon_context->retry.delay_sec = parsed_value;
                pthread_mutex_unlock(&daemon_context->stats.mutex);
                response = command_response(is_count ? "AI retry max set to %d.\nAID#" :
                                           "AI retry delay set to %d seconds.\nAID#", parsed_value);
            }
        }
    } else if (aid_plugins_is_command(daemon_context, command)) {
        /* Do not enqueue oversized local commands or forward them to AI. */
        const char *arguments = command + strcspn(command, " \t\r\n\v\f");
        while (*arguments && isspace((unsigned char)*arguments)) arguments++;
        if (strlen(arguments) > AID_PLUGIN_MAX_INPUT ||
            strlen(payload) > AID_PLUGIN_MAX_INPUT + 128)
            response = strdup("% Plugin input exceeds maximum size.");
        /* Otherwise the session worker handles registered commands. */
    } else {
        response = strdup("% Unknown command. Use /help.\n");
    }
    free(copy);
    return response;
}
