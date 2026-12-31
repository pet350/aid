// Part of AID the Artificial Intelligence Daemon
// aid-text-client, by Peter Talbott, assisted by OpenAI
#include "main.h"
#include "auth.h"
#include "colors.h"
#include "line_editor.h"
#include "transport.h"
#include "memory.h"
#include "memory_file.h"
#include "file_download.h"
#include "../../../common/memory_protocol.h"

#include <ctype.h>
#include <errno.h>
#include <getopt.h>
#include <openssl/crypto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

volatile sig_atomic_t aid_stop_requested = 0;

static void on_signal(int signal_number)
{
    (void)signal_number;
    aid_stop_requested = 1;
}

static void install_signal_handlers(void)
{
    struct sigaction handler = { .sa_handler = on_signal };
    sigemptyset(&handler.sa_mask);
    sigaction(SIGINT, &handler, NULL);
    sigaction(SIGTERM, &handler, NULL);
    sigaction(SIGHUP, &handler, NULL);
    sigaction(SIGTSTP, &handler, NULL);
    signal(SIGPIPE, SIG_IGN);
}

static const char client_help[] =
    "\nLOCAL TEXT CLIENT COMMANDS\n"
    "--------------------------\n"
    "  /color, /colors       Show current color settings\n"
    "  /colors list          List named colors and RGB syntax\n"
    "  /colors prompt COLOR  Set prompt color\n"
    "  /colors input COLOR   Set typed text color\n"
    "  /colors output COLOR  Set response color\n"
    "  /colors error COLOR   Set error color\n"
    "  /colors mode <auto|always|never>\n"
    "                        Set color mode\n"
    "  /colors --help        Show color command usage\n"
    "  /webdownload confirm ID client  Receive a confirmed file using TLS (requires --download-dir)\n"
    "  /quit, /exit           Exit the text client\n"
    "  Color values: named colors or #RRGGBB; /color is an alias for /colors.\n"
    "  Local changes apply to the current client session only.";

static void print_usage(const char *program_name)
{
    printf("AID text client %s\n\nUsage: %s [options]\n", AID_TEXT_CLIENT_VERSION, program_name);
    printf("  -h, --host HOST       AID server (default: %s)\n", DEFAULT_HOST);
    printf("  -p, --port PORT       AID UDP port (default: %s)\n", DEFAULT_PORT);
    printf("  -k, --key KEY         AID1 transport key (prefer AID_MASTER_KEY)\n");
    printf("  -t, --timeout SEC     Response timeout (default: %d)\n", DEFAULT_TIMEOUT_SECONDS);
    puts("      --encrypt         Use encrypted AID1 UDP or serial (default)");
    puts("      --no-encrypt      Plaintext UDP or serial (no password entry)");
    puts("      --socket PATH     Local plaintext UNIX socket, newline framing");
    puts("      --serial DEVICE   Serial device, newline framing");
    puts("      --baud N          Serial baud (default: 115200)");
    puts("      --data-bits 7|8   Serial data bits (default: 8)");
    puts("      --stop-bits 1|2   Serial stop bits (default: 1)");
    puts("      --parity none|even|odd  Serial parity (default: none)");
    puts("      --allow-legacy-ldap  Permit credential entry on independently protected AID1 UDP/serial");
    puts("      --prompt-color COLOR");
    puts("      --input-color COLOR");
    puts("      --output-color COLOR");
    puts("      --error-color COLOR");
    puts("      --color auto|always|never");
    puts("      --memory          Enable extended conversation memory (encrypted UDP or UNIX)");
    puts("      --memory-summary  Enable opt-in automatic AI summaries (requires server support)");
    puts("      --memory-file PATH   Load/save an AES-256-GCM encrypted conversation");
    puts("      --download-dir DIR  Existing private 0700 destination for TCP/TLS downloads");
    puts("      --download-ca FILE Trust this CA for the AID TCP/TLS server (default: system trust)");
    puts("      --memory-dir DIR     Store UUID-named encrypted conversations in a private directory");
    puts("      --conversation UUID Restore an existing conversation in --memory-dir");
    puts("      --conversation-name NAME  Title for a new saved conversation");
    puts("      --memory-list      List conversations offline (requires --memory-dir)");
    puts("      --memory-import-legacy  Explicitly migrate a trusted v1/v2 plaintext --memory-file");
    puts("      Memory passphrase: hidden prompt or AID_MEMORY_KEY; independent of UDP key.");
    puts("      --memory-turns N  Local history turn limit (1-4096)");
    puts("      --memory-bytes N  Local history byte limit (1024-16777216)");
    puts("      --context-bytes N Maximum history bytes sent (0-8192)");
    puts("      --no-color        Disable color");
    puts("      --list-colors     List named colors and RGB syntax");
    puts("  -v, --version         Show version");
    puts("      --help            Show this help");
    puts(client_help);
    puts(aid_client_memory_help);
    puts("\nInteractive server commands: /help, /enable, /disable");
    puts("LDAP usernames/passwords are prompted automatically after /enable.");
}

static int parse_timeout(const char *value, int *result)
{
    char *end_pointer = NULL;
    errno = 0;
    long parsed_value = strtol(value, &end_pointer, 10);
    if (errno || end_pointer == value || *end_pointer ||
        parsed_value < 1 || parsed_value > 3600) return -1;
    *result = (int)parsed_value;
    return 0;
}

static int parse_options(AppContext *app, int argc, char **argv)
{
    enum {
        OPT_ENCRYPT = 1000, OPT_PLAIN, OPT_HELP, OPT_SOCKET, OPT_LEGACY_LDAP,
        OPT_PROMPT_COLOR, OPT_INPUT_COLOR, OPT_OUTPUT_COLOR, OPT_ERROR_COLOR,
        OPT_COLOR_MODE, OPT_NO_COLOR, OPT_LIST_COLORS, OPT_MEMORY, OPT_NO_MEMORY, OPT_MEMORY_TURNS, OPT_MEMORY_BYTES, OPT_CONTEXT_BYTES, OPT_MEMORY_FILE, OPT_MEMORY_SUMMARY,
        OPT_MEMORY_DIR, OPT_CONVERSATION, OPT_CONVERSATION_NAME, OPT_MEMORY_LIST, OPT_MEMORY_IMPORT, OPT_DOWNLOAD_DIR, OPT_DOWNLOAD_CA,
        OPT_SERIAL, OPT_BAUD, OPT_DATA_BITS, OPT_STOP_BITS, OPT_PARITY
    };
    static const struct option options[] = {
        {"host", required_argument, NULL, 'h'},
        {"port", required_argument, NULL, 'p'},
        {"key", required_argument, NULL, 'k'},
        {"timeout", required_argument, NULL, 't'},
        {"encrypt", no_argument, NULL, OPT_ENCRYPT},
        {"no-encrypt", no_argument, NULL, OPT_PLAIN},
        {"socket", required_argument, NULL, OPT_SOCKET},
        {"serial", required_argument, NULL, OPT_SERIAL},
        {"baud", required_argument, NULL, OPT_BAUD},
        {"data-bits", required_argument, NULL, OPT_DATA_BITS},
        {"stop-bits", required_argument, NULL, OPT_STOP_BITS},
        {"parity", required_argument, NULL, OPT_PARITY},
        {"allow-legacy-ldap", no_argument, NULL, OPT_LEGACY_LDAP},
        {"prompt-color", required_argument, NULL, OPT_PROMPT_COLOR},
        {"input-color", required_argument, NULL, OPT_INPUT_COLOR},
        {"output-color", required_argument, NULL, OPT_OUTPUT_COLOR},
        {"error-color", required_argument, NULL, OPT_ERROR_COLOR},
        {"color", required_argument, NULL, OPT_COLOR_MODE},
        {"no-color", no_argument, NULL, OPT_NO_COLOR},
        {"list-colors", no_argument, NULL, OPT_LIST_COLORS},
        {"memory", no_argument, NULL, OPT_MEMORY},
        {"no-memory", no_argument, NULL, OPT_NO_MEMORY},
        {"memory-file", required_argument, NULL, OPT_MEMORY_FILE},
        {"download-dir", required_argument, NULL, OPT_DOWNLOAD_DIR},
        {"download-ca", required_argument, NULL, OPT_DOWNLOAD_CA},
        {"memory-dir", required_argument, NULL, OPT_MEMORY_DIR},
        {"conversation", required_argument, NULL, OPT_CONVERSATION},
        {"conversation-name", required_argument, NULL, OPT_CONVERSATION_NAME},
        {"memory-list", no_argument, NULL, OPT_MEMORY_LIST},
        {"memory-import-legacy", no_argument, NULL, OPT_MEMORY_IMPORT},
        {"memory-summary", no_argument, NULL, OPT_MEMORY_SUMMARY},
        {"memory-turns", required_argument, NULL, OPT_MEMORY_TURNS},
        {"memory-bytes", required_argument, NULL, OPT_MEMORY_BYTES},
        {"context-bytes", required_argument, NULL, OPT_CONTEXT_BYTES},
        {"version", no_argument, NULL, 'v'},
        {"help", no_argument, NULL, OPT_HELP},
        {NULL, 0, NULL, 0}
    };

    ClientConnection *connection = &app->connection;
    bool udp_option = false, key_option = false, explicit_encryption = false;
    bool serial_option = false;
    int option;
    while ((option = getopt_long(argc, argv, "h:p:k:t:v", options, NULL)) != -1) {
        int color_result = 0;
        switch (option) {
        case 'h': connection->host = optarg; udp_option = true; break;
        case 'p': connection->port = optarg; udp_option = true; break;
        case 'k': connection->master_key = optarg; key_option = true; break;
        case 't':
            if (parse_timeout(optarg, &connection->timeout_seconds)) {
                aid_color_error(app, "Invalid timeout (1-3600 seconds).");
                return -1;
            }
            break;
        case 'v': printf("AID text client %s\n", AID_TEXT_CLIENT_VERSION); return 1;
        case OPT_HELP: print_usage(argv[0]); return 1;
        case OPT_LIST_COLORS: aid_colors_list(); return 1;
        case OPT_ENCRYPT: connection->encrypted = true; explicit_encryption = true; break;
        case OPT_PLAIN: connection->encrypted = false; explicit_encryption = false; break;
        case OPT_SERIAL: connection->serial.device = optarg; break;
        case OPT_BAUD: {
            size_t baud;
            if (aid_memory_parse_size(optarg, 1200, 230400, &baud)) {
                aid_color_error(app, "Invalid serial baud rate.");
                return -1;
            }
            connection->serial.baud = (int)baud;
            serial_option = true;
            break;
        }
        case OPT_DATA_BITS:
            if (strcmp(optarg, "7") && strcmp(optarg, "8")) {
                aid_color_error(app, "Invalid serial data bits.");
                return -1;
            }
            connection->serial.data_bits = optarg[0] - '0';
            serial_option = true;
            break;
        case OPT_STOP_BITS:
            if (strcmp(optarg, "1") && strcmp(optarg, "2")) {
                aid_color_error(app, "Invalid serial stop bits.");
                return -1;
            }
            connection->serial.stop_bits = optarg[0] - '0';
            serial_option = true;
            break;
        case OPT_PARITY:
            if (!strcmp(optarg, "none")) connection->serial.parity = 'N';
            else if (!strcmp(optarg, "even")) connection->serial.parity = 'E';
            else if (!strcmp(optarg, "odd")) connection->serial.parity = 'O';
            else {
                aid_color_error(app, "Invalid serial parity.");
                return -1;
            }
            serial_option = true;
            break;
        case OPT_SOCKET: connection->unix_path = optarg; break;
        case OPT_LEGACY_LDAP: connection->allow_legacy_ldap = true; break;
        case OPT_PROMPT_COLOR: case OPT_INPUT_COLOR: case OPT_OUTPUT_COLOR: case OPT_ERROR_COLOR:
            color_result = aid_color_set(app, (ColorRole)(option - OPT_PROMPT_COLOR), optarg);
            break;
        case OPT_COLOR_MODE: color_result = aid_color_mode_set(app, optarg); break;
        case OPT_MEMORY: app->memory.enabled = true; break;
        case OPT_MEMORY_SUMMARY: app->memory.enabled = true; app->memory.summary.automatic = true; break;
        case OPT_MEMORY_FILE: app->memory.enabled = true; app->memory.storage.file_path = optarg; break;
        case OPT_DOWNLOAD_DIR: app->downloads.directory = optarg; break;
        case OPT_DOWNLOAD_CA: app->downloads.ca_file = optarg; break;
        case OPT_MEMORY_DIR: app->memory.enabled = true; app->memory.storage.directory = optarg; break;
        case OPT_CONVERSATION: app->memory.storage.requested_uuid = optarg; break;
        case OPT_CONVERSATION_NAME: app->memory.storage.requested_title = optarg; break;
        case OPT_MEMORY_LIST: app->memory.storage.list_only = true; break;
        case OPT_MEMORY_IMPORT: app->memory.storage.import_legacy = true; break;
        case OPT_NO_MEMORY: app->memory.enabled = false; break;
        case OPT_MEMORY_TURNS: case OPT_MEMORY_BYTES: case OPT_CONTEXT_BYTES:
            if (aid_memory_parse_size(optarg, option == OPT_CONTEXT_BYTES ? 0 :
                    option == OPT_MEMORY_BYTES ? 1024 : 1,
                    option == OPT_CONTEXT_BYTES ? AID_MEMORY_CONTEXT_MAX :
                    option == OPT_MEMORY_BYTES ? MAX_INPUT_SIZE : 4096,
                    option == OPT_CONTEXT_BYTES ? &app->memory.context_bytes :
                    option == OPT_MEMORY_BYTES ? &app->memory.max_bytes : &app->memory.max_turns)) {
                aid_color_error(app, "Invalid memory limit; see --help.");
                return -1;
            }
            break;
        case OPT_NO_COLOR: app->colors.mode = COLOR_NEVER; break;
        default: print_usage(argv[0]); return -1;
        }
        if (color_result) {
            aid_color_error(app, "Invalid color or color mode; see --list-colors and --help.");
            return -1;
        }
    }
    if (optind != argc) {
        aid_color_error(app, "Unexpected positional argument.");
        return -1;
    }
    ClientMemoryStorage *storage = &app->memory.storage;
    bool persistent = storage->file_path || storage->directory;
    if ((storage->file_path && (!*storage->file_path || storage->directory)) ||
        (storage->directory && !*storage->directory) ||
        (storage->requested_uuid && !storage->directory) ||
        (storage->requested_title && (!persistent || !aid_client_memory_title_valid(storage->requested_title))) ||
        (storage->import_legacy && !storage->file_path) ||
        (storage->list_only && (!storage->directory || storage->requested_uuid || storage->requested_title)) ||
        (persistent && !app->memory.enabled)) {
        aid_color_error(app, "Invalid conversation storage options; see --help.");
        return -1;
    }
    if (storage->list_only) return 0; // Offline: no server or transport key needed.
    if ((serial_option && !connection->serial.device) ||
        (connection->serial.device && (connection->unix_path || udp_option ||
                                      !*connection->serial.device))) {
        aid_color_error(app, "Serial options require --serial and cannot be combined with --socket, --host or --port.");
        return -1;
    }
    if (connection->serial.device && (app->memory.enabled || app->downloads.directory || app->downloads.ca_file)) {
        aid_color_error(app, "Extended client memory and client TCP downloads are not yet supported over serial.");
        return -1;
    }
    if (persistent && !connection->unix_path && !connection->encrypted) {
        aid_color_error(app, "Saved conversational memory requires encrypted UDP or a local UNIX socket.");
        return -1;
    }
    if (connection->unix_path) {
        if (udp_option || key_option || explicit_encryption || connection->allow_legacy_ldap ||
            !*connection->unix_path) {
            aid_color_error(app, "--socket cannot be combined with UDP address, key, encryption or legacy LDAP options.");
            return -1;
        }
        connection->encrypted = false;
    } else if (connection->encrypted) {
        if (!connection->master_key || !*connection->master_key)
            connection->master_key = getenv("AID_MASTER_KEY");
        if (!connection->master_key || !*connection->master_key) {
            aid_color_error(app, "Encrypted mode requires --key or AID_MASTER_KEY.");
            return -1;
        }
    }
    if (connection->allow_legacy_ldap && !connection->encrypted) {
        aid_color_error(app, "--allow-legacy-ldap requires encrypted UDP or serial.");
        return -1;
    }
    return 0;
}

static char *command_text(char *input)
{
    char *command = input;
    while (isspace((unsigned char)*command)) ++command;
    if (*command != '/') return input;
    size_t length = strlen(command);
    while (length && isspace((unsigned char)command[length - 1])) command[--length] = '\0';
    return command;
}

static bool serial_reply_matches(const char *reply, const char *expected)
{
    if (!reply) return false;
    size_t length = strlen(reply);
    if (length && reply[length - 1] == '\n') --length;
    return length == strlen(expected) && !memcmp(reply, expected, length);
}

static void banner(AppContext *app)
{
    printf("AID text client %s\n", AID_TEXT_CLIENT_VERSION);
    if (app->connection.unix_path)
        printf("Socket: %s\nTransport: UNIX stream\n", app->connection.unix_path);
    else if (app->connection.serial.device)
        printf("Serial: %s (%d baud, %d%c%d)\nTransport: serial %s\n",
               app->connection.serial.device, app->connection.serial.baud,
               app->connection.serial.data_bits, app->connection.serial.parity,
               app->connection.serial.stop_bits,
               app->connection.encrypted ? "encrypted (AID1)" : "plaintext");
    else
        printf("Server: %s:%s\nTransport: UDP %s\n",
               app->connection.host, app->connection.port,
               app->connection.encrypted ? "encrypted (AID1)" : "plaintext");
    if (app->memory.storage.file_path)
        printf("Conversation UUID: %s\nTitle: %s\nStorage: AES-256-GCM\n",
               app->memory.storage.uuid, app->memory.storage.title);
    puts("Type /help for server and local commands, /colors for colors, /quit to exit.\n");
    if (app->connection.allow_legacy_ldap)
        aid_color_error(app, "Legacy AID1 authentication enabled: use only on an independently protected trusted link.");
}

int main(int argc, char **argv)
{
    AppContext app = {
        .connection = {
            .host = DEFAULT_HOST, .port = DEFAULT_PORT,
            .timeout_seconds = DEFAULT_TIMEOUT_SECONDS,
            .serial = { .baud = 115200, .data_bits = 8, .stop_bits = 1, .parity = 'N' },
            .encrypted = true
        }
    };
    aid_client_memory_init(&app);
    aid_colors_init(&app);
    if (aid_colors_environment(&app)) return EXIT_FAILURE;
    int option_result = parse_options(&app, argc, argv);
    if (option_result != 0) return option_result > 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    install_signal_handlers();
    if (aid_client_memory_storage_open(&app)) {
        aid_client_memory_shutdown(&app);
        return EXIT_FAILURE;
    }
    if (app.memory.storage.list_only) {
        int result = aid_client_memory_list(&app);
        aid_client_memory_shutdown(&app);
        return result ? EXIT_FAILURE : EXIT_SUCCESS;
    }
    if (aid_connection_open(&app)) { aid_client_memory_shutdown(&app); return EXIT_FAILURE; }
    /* The daemon identifies a serial session by listener, not by an OS
     * connection. Start in user mode with no inherited conversation. */
    if (app.connection.serial.device) {
        char *reply = aid_exchange(&app, "/disable");
        bool reset = serial_reply_matches(reply, "User mode.\nAID>") ||
                     serial_reply_matches(reply, "Already in user mode.\nAID>");
        aid_client_free_response(reply);
        if (reset) {
            reply = aid_exchange(&app, "/session memory clear");
            reset = serial_reply_matches(reply, "Session memory cleared.\nAID>");
            aid_client_free_response(reply);
        }
        if (!reset) {
            aid_color_error(&app, "Serial session reset failed; reset the daemon listener before reconnecting.");
            aid_connection_close(&app);
            aid_client_memory_shutdown(&app);
            return EXIT_FAILURE;
        }
    }
    banner(&app);
    if (aid_client_memory_negotiate(&app)) {
        aid_connection_close(&app);
        aid_client_memory_shutdown(&app);
        return EXIT_FAILURE;
    }

    int exit_status = EXIT_SUCCESS;
    while (!aid_stop_requested) {
        const char *prompt = app.session.privileged ? "AID# " : "AID> ";
        char *request = aid_read_line(&app, prompt, true);
        if (!request) break;
        size_t request_length = strlen(request);
        char *command = command_text(request);
        bool quitting = !strcmp(command, "/quit") || !strcmp(command, "/exit");
        if (quitting) {
            free(request);
            break;
        }

        int result = 0;
        int memory_command = aid_client_memory_command(&app, command);
        if (memory_command) {
            if (memory_command < 0) result = -1;
        } else if (!*command || aid_colors_command(&app, command)) {
            // Empty line or local color command.
        } else if (!strcmp(command, "/enable")) {
            result = aid_enable(&app);
        } else if (aid_sensitive_command(command) && strcmp(command, "/auth cancel")) {
            aid_color_error(&app, "Use /enable to enter credentials without terminal echo; raw credential commands are not sent.");
        } else if (aid_client_download_requested(command) && !aid_client_download_ready(&app)) {
            // No server approval consumed if the client cannot accept a file.
        } else {
            // Reject oversized transport input locally, before an exchange starts.
            size_t length = strlen(command);
            size_t wire_length = app.connection.encrypted
                ? 5 + 2 * (32 + (length / 16 + 1) * 16) : length;
            if (app.connection.serial.device && length > AID_CLIENT_MAX_SERIAL_REQUEST) {
                aid_color_error(&app, "Request exceeds the 1 MiB serial limit.");
            } else if (!app.connection.unix_path && !app.connection.serial.device && wire_length > MAX_UDP_PAYLOAD) {
                aid_color_error(&app, "Request is too large for one UDP datagram.");
            } else {
                char *response = aid_client_memory_exchange(&app, command);
                if (!response) result = -1;
                else {
                    if (aid_client_download_requested(command) && !strncmp(response, "AID-FILE1 ", 10))
                        aid_client_download_receive(&app, response);
                    else if (!strncmp(response, "AID-FILE1 ", 10))
                        aid_color_error(&app, "Unexpected file offer ignored.");
                    else aid_display_response(&app, response, *command == '/');
                    OPENSSL_cleanse(response, strlen(response));
                    free(response);
                    if (!strcmp(command, "/help")) {
                        aid_display_response(&app, client_help, false);
                        aid_display_response(&app, aid_client_memory_help, false);
                    }
                }
            }
        }

        OPENSSL_cleanse(request, request_length);
        free(request);
        if (result) {
            aid_color_error(&app, "Session closed to avoid reusing an uncertain response; reconnect to continue.");
            if (app.connection.serial.device)
                aid_color_error(&app, "Reset the daemon serial listener before reconnecting after an uncertain exchange.");
            app.session.privileged = false;
            exit_status = EXIT_FAILURE;
            break;
        }
    }
    if (app.session.privileged) {
        if (app.connection.serial.device) {
            char *reply = aid_exchange(&app, "/disable");
            if (!serial_reply_matches(reply, "User mode.\nAID>") &&
                !serial_reply_matches(reply, "Already in user mode.\nAID>")) {
                aid_color_error(&app, "Serial logout not acknowledged; reset the daemon serial listener.");
                exit_status = EXIT_FAILURE;
            }
            aid_client_free_response(reply);
        } else aid_connection_send(&app, "/disable");
    }
    if (app.memory.enabled && app.memory.negotiated && app.memory.storage.file_path &&
        exit_status == EXIT_SUCCESS && aid_client_memory_save(&app)) {
        aid_color_error(&app, "Could not save memory file.");
        exit_status = EXIT_FAILURE;
    }
    aid_client_memory_shutdown(&app);
    aid_line_editor_shutdown(&app);
    aid_connection_close(&app);
    fputs(aid_color_reset(&app, false), stdout);
    OPENSSL_cleanup();
    return exit_status;
}
