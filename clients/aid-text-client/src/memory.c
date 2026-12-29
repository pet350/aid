// AID text client — bounded client-owned context, never authentication input.
#include "memory.h"
#include "memory_file.h"
#include "transport.h"
#include "colors.h"
#include "auth.h"
#include "../../../common/memory_protocol.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void aid_client_memory_init(AppContext *app)
{
    app->memory.max_turns = 500;
    app->memory.max_bytes = 4U * 1024U * 1024U;
    app->memory.context_bytes = AID_MEMORY_CONTEXT_MAX;
}

int aid_client_memory_negotiate(AppContext *app)
{
    if (!app->memory.enabled || app->memory.negotiated) return 0;
    if (!app->connection.unix_path && !app->connection.encrypted) {
        aid_color_error(app, "Extended memory requires encrypted UDP or a local UNIX socket.");
        app->memory.enabled = false;
        return 0;
    }
    char *response = aid_exchange(app, AID_MEMORY_QUERY);
    if (!response) return -1;
    // UNIX responses include the listener's newline terminator.
    size_t length = strlen(response);
    while (length && isspace((unsigned char)response[length - 1])) response[--length] = 0;
    app->memory.negotiated = !strcmp(response, AID_MEMORY_CAPABILITY);
    free(response);
    if (!app->memory.negotiated) {
        app->memory.enabled = false;
        aid_color_error(app, "Server does not support extended memory v1; using daemon history.");
    }
    return 0;
}

static void memory_status(AppContext *app)
{
    printf("Extended memory: %s\nServer protocol: %s\nTurns: %zu/%zu\nBytes: %zu/%zu\n"
           "Context limit per request: %zu bytes\nEvicted: %llu\nSkipped: %llu\n"
           "User chat only; persistence: %s.\n",
           app->memory.enabled ? "enabled" : "disabled",
           app->memory.negotiated ? "v1" : "not negotiated",
           app->memory.history.count, app->memory.max_turns,
           app->memory.history.bytes, app->memory.max_bytes, app->memory.context_bytes,
           (unsigned long long)app->memory.history.evicted,
           (unsigned long long)app->memory.history.skipped,
           app->memory.file_path ? "explicit plaintext file" : "RAM only");
}

int aid_client_memory_command(AppContext *app, const char *command)
{
    if (strcmp(command, "/memory") && strncmp(command, "/memory ", 8)) return 0;
    if (!strcmp(command, "/memory") || !strcmp(command, "/memory status")) memory_status(app);
    else if (!strcmp(command, "/memory on")) {
        if (app->session.privileged) aid_color_error(app, "Return to user mode before enabling extended memory.");
        else {
            app->memory.enabled = true;
            if (aid_client_memory_negotiate(app)) return -1;
            memory_status(app);
        }
    } else if (!strcmp(command, "/memory off")) {
        app->memory.enabled = false;
        aid_conversation_clear(&app->memory.history);
        puts("Extended memory disabled and cleared.");
    } else if (!strcmp(command, "/memory clear")) {
        // Clear both layers, so the next normal request cannot restore old context.
        aid_conversation_clear(&app->memory.history);
        if (app->memory.file_path && aid_client_memory_save(app))
            aid_color_error(app, "Could not clear saved memory file.");
        char *response = aid_exchange(app, "/session memory clear");
        if (!response) return -1;
        aid_display_response(app, response, true);
        free(response);
    } else if (!strcmp(command, "/memory save") || !strcmp(command, "/memory load")) {
        if (!app->memory.file_path) aid_color_error(app, "Start with --memory-file PATH to enable persistence.");
        else if (app->session.privileged) aid_color_error(app, "Return to user mode first.");
        else if (!strcmp(command, "/memory save")) {
            if (aid_client_memory_save(app)) aid_color_error(app, "Memory save failed.");
            else puts("Memory saved.");
        } else {
            if (aid_client_memory_load(app, false)) aid_color_error(app, "Memory load failed; memory unchanged.");
            else puts("Memory loaded.");
        }
    } else {
        puts("Usage: /memory [status|on|off|clear|save|load]");
    }
    return 1;
}

char *aid_client_memory_exchange(AppContext *app, const char *request)
{
    const char *query = request;
    while (isspace((unsigned char)*query)) ++query;
    if (!app->memory.enabled || !app->memory.negotiated || app->session.privileged ||
        !*query || *query == '/')
        return aid_exchange(app, request);
    // Bound the wire datagram too, accounting for AID1 encryption/hex overhead.
    size_t request_length = strlen(query);
    size_t context_limit = app->memory.context_bytes;
    if (!app->connection.unix_path) {
        const size_t max_plaintext = 32640;
        if (request_length + strlen(AID_MEMORY_PREFIX) + 3 > max_plaintext)
            return aid_exchange(app, request);
        size_t room = max_plaintext - request_length - strlen(AID_MEMORY_PREFIX) - 3;
        size_t context_room = (room / 4) * 3;
        if (context_limit > context_room) context_limit = context_room;
    }
    char *context = aid_conversation_recall(&app->memory.history, context_limit, query);
    if (!context) return NULL;
    char *packet = aid_memory_encode(context, query);
    free(context);
    if (!packet) return NULL;
    char *response = aid_exchange(app, packet);
    free(packet);
    if (!response) return NULL;
    if (!strncmp(response, AID_MEMORY_OK, strlen(AID_MEMORY_OK))) {
        size_t prefix_length = strlen(AID_MEMORY_OK);
        memmove(response, response + prefix_length, strlen(response + prefix_length) + 1);
        // Only server-framed successful, non-restricted responses are retained.
        aid_conversation_append(&app->memory.history, query, response,
                                app->memory.max_bytes, app->memory.max_turns);
    }
    return response;
}

void aid_client_memory_shutdown(AppContext *app)
{
    aid_conversation_clear(&app->memory.history);
}
