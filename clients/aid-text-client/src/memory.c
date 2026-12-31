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

const char aid_client_memory_help[] =
    "\nLOCAL CONVERSATION MEMORY\n"
    "-------------------------\n"
    "  /memory status        Show extended memory settings and current UUID\n"
    "  /memory on            Enable extended memory\n"
    "  /memory off           Disable and clear local RAM memory only\n"
    "  /memory clear         Clear local, saved and daemon conversation memory\n"
    "  /memory save          Save current conversation to its encrypted file\n"
    "  /memory restore       Reload the current UUID/file from disk\n"
    "  /memory restore UUID  Switch to a saved conversation by UUID\n"
    "  /memory restore TITLE Switch by exact unique saved title (spaces allowed)\n"
    "  /memory load [UUID|TITLE]  Alias for /memory restore\n"
    "  /memory uuid          Show conversation UUID and title\n"
    "  /memory name NAME     Set the encrypted conversation title\n"
    "  /memory list          List saved conversations in --memory-dir\n"
    "  /memory summary       Show local summary\n"
    "  /memory summarize     Explicitly summarize older turns (one AI call)\n"
    "  /memory remember TEXT Save an explicit fact\n"
    "  /memory forget ID     Remove a remembered fact\n"
    "  /memory search TEXT   Find remembered facts or recent transcript matches\n"
    "  /memory facts         List explicit facts\n"
    "  /memory --help        Show these local commands\n"
    "  Switching by UUID/title requires --memory-dir and user mode; outgoing work is saved.\n"
    "  Bare restore reloads the selected file and discards unsaved changes.";

void aid_client_memory_init(AppContext *app)
{
    app->memory.max_turns = 500;
    app->memory.max_bytes = 4U * 1024U * 1024U;
    app->memory.context_bytes = AID_MEMORY_CONTEXT_MAX;
    app->memory.facts.next_id = 1;
    app->memory.storage.lock_fd = -1;
}

int aid_client_memory_negotiate(AppContext *app)
{
    if (!app->memory.enabled || app->memory.negotiated) return 0;
    if (app->connection.serial.device) {
        aid_color_error(app, "Extended client memory is not yet supported over serial; using daemon history.");
        app->memory.enabled = false;
        return 0;
    }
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

// Terminal displays of persisted/provider text never pass escape/control bytes.
static void safe_print(const char *text, size_t maximum)
{
    size_t length = strnlen(text, maximum);
    for (size_t index = 0; index < length; ++index) {
        unsigned char ch = (unsigned char)text[index];
        if (ch >= 32 && ch != 127) putchar(ch);
        else if (ch == '\n' || ch == '\t') putchar(ch);
    }
    putchar('\n');
}

bool aid_client_fact_valid(const char *text)
{
    size_t length = strlen(text);
    if (!length || length > AID_FACT_TEXT_MAX) return false;
    bool visible = false;
    for (size_t index = 0; index < length; ++index) {
        unsigned char ch = (unsigned char)text[index];
        if (ch < 32 || ch == 127) return false;
        if (!isspace(ch)) visible = true;
    }
    return visible;
}

bool aid_client_summary_valid(const char *text)
{
    size_t length = strlen(text);
    if (!length || length > AID_CLIENT_SUMMARY_MAX) return false;
    bool visible = false;
    for (size_t index = 0; index < length; ++index) {
        unsigned char ch = (unsigned char)text[index];
        if ((ch < 32 && ch != '\n' && ch != '\r' && ch != '\t') || ch == 127) return false;
        if (!isspace(ch)) visible = true;
    }
    return visible;
}

static bool contains_case(const char *text, const char *needle)
{
    size_t length = strlen(needle);
    for (; *text; ++text) {
        size_t index = 0;
        while (index < length && text[index] &&
               tolower((unsigned char)text[index]) == tolower((unsigned char)needle[index])) ++index;
        if (index == length) return true;
    }
    return !length;
}

static bool fact_matches(const char *query, const char *fact)
{
    size_t length = strnlen(query, 2048);
    for (size_t offset = 0; offset < length;) {
        if (!isalnum((unsigned char)query[offset])) { ++offset; continue; }
        size_t start = offset;
        while (offset < length && isalnum((unsigned char)query[offset])) ++offset;
        size_t span = offset - start;
        if (span < 4 || span > 32) continue;
        char word[33];
        memcpy(word, query + start, span);
        word[span] = 0;
        if (contains_case(fact, word)) return true;
    }
    return false;
}

static void list_facts(AppContext *app, const char *query)
{
    size_t matched = 0;
    for (size_t index = 0; index < app->memory.facts.count; ++index) {
        ClientFact *fact = &app->memory.facts.entries[index];
        if (query && !contains_case(fact->text, query)) continue;
        printf("Fact %zu: ", fact->id);
        safe_print(fact->text, AID_FACT_TEXT_MAX);
        ++matched;
    }
    if (!matched) puts("No matching facts.");
}

static void search_memory(AppContext *app, const char *query)
{
    list_facts(app, query);
    if (app->memory.summary.text && contains_case(app->memory.summary.text, query)) {
        puts("Summary match:");
        safe_print(app->memory.summary.text, AID_CLIENT_SUMMARY_MAX);
    }
    size_t matches = 0;
    for (AidConversationTurn *turn = app->memory.history.newest; turn && matches < 10; turn = turn->previous) {
        if (!contains_case(turn->text, query)) continue;
        printf("Transcript match %zu (first 512 bytes):\n", ++matches);
        safe_print(turn->text, 512);
    }
    if (!matches) puts("No transcript matches.");
}

void aid_client_memory_clear(AppContext *app)
{
    aid_conversation_clear(&app->memory.history);
    free(app->memory.summary.text);
    app->memory.summary.text = NULL;
    app->memory.summary.last_attempt_turn = 0;
    memset(&app->memory.facts, 0, sizeof(app->memory.facts));
    app->memory.facts.next_id = 1;
}

// Only the user-controlled client can request this extra AI call. No chat
// frames are used; the response cannot enter raw history.
static int compact_memory(AppContext *app, bool manual)
{
    if (!app->memory.enabled || !app->memory.negotiated || app->session.privileged) {
        if (manual) aid_color_error(app, "Enable extended memory in user mode first.");
        return 0;
    }
    AidConversation *history = &app->memory.history;
    size_t threshold = app->memory.max_turns < 24 ? app->memory.max_turns : 24;
    uint64_t turns = history->count + history->evicted;
    if (!manual && (!app->memory.summary.automatic || history->count < 2 ||
        (history->count < threshold && history->bytes < app->memory.max_bytes * 3 / 4) ||
        (app->memory.summary.last_attempt_turn && turns - app->memory.summary.last_attempt_turn < 8))) return 0;
    if (history->count < 2) { if (manual) puts("Need at least two complete chat turns."); return 0; }
    const char *previous = app->memory.summary.text ? app->memory.summary.text : "";
    size_t selected = 0;
    char *prefix = aid_conversation_prefix(history, AID_MEMORY_CONTEXT_MAX - strlen(previous) - 64,
                                          history->count / 2, &selected);
    if (!prefix) return -1;
    if (!selected) { free(prefix); if (manual) puts("Oldest turn exceeds summary input budget."); return 0; }
    app->memory.summary.last_attempt_turn = turns;
    char *capability = aid_exchange(app, AID_SUMMARY_QUERY);
    if (!capability) { free(prefix); return -1; }
    size_t length = strlen(capability);
    while (length && isspace((unsigned char)capability[length - 1])) capability[--length] = 0;
    bool available = !strcmp(capability, AID_SUMMARY_CAPABILITY);
    free(capability);
    if (!available) { free(prefix); if (manual) puts("Server summarization is not enabled or supported."); return 0; }
    size_t input_size = strlen(previous) + strlen(prefix) + 64;
    char *input = malloc(input_size);
    if (!input) { free(prefix); return -1; }
    snprintf(input, input_size, "Previous summary:\n%s\nOlder complete turns:\n%s", previous, prefix);
    free(prefix);
    char *packet = aid_summary_encode(input);
    free(input);
    if (!packet) return -1;
    char *response = aid_exchange(app, packet);
    free(packet);
    if (!response) return -1;
    size_t header = strlen(AID_SUMMARY_OK);
    if (!strncmp(response, AID_SUMMARY_OK, header) && aid_client_summary_valid(response + header)) {
        char *summary = strdup(response + header);
        if (summary) {
            free(app->memory.summary.text);
            app->memory.summary.text = summary;
            aid_conversation_discard(history, selected);
            app->memory.summary.last_attempt_turn = 0;
            if (manual) printf("Summarized %zu older turns.\n", selected);
        }
    } else if (manual) puts("Summary unavailable; existing history retained.");
    free(response);
    return 0;
}

static void memory_status(AppContext *app)
{
    printf("Extended memory: %s\nServer protocol: %s\nTurns: %zu/%zu\nBytes: %zu/%zu\n"
           "Context limit per request: %zu bytes\nEvicted: %llu\nSkipped: %llu\n"
           "Summary: %zu/%u bytes (auto=%s)\nFacts: %zu/%u\n"
           "User chat only; persistence: %s.\n",
           app->memory.enabled ? "enabled" : "disabled",
           app->memory.negotiated ? "v1" : "not negotiated",
           app->memory.history.count, app->memory.max_turns,
           app->memory.history.bytes, app->memory.max_bytes, app->memory.context_bytes,
           (unsigned long long)app->memory.history.evicted,
           (unsigned long long)app->memory.history.skipped,
           app->memory.summary.text ? strlen(app->memory.summary.text) : 0, AID_CLIENT_SUMMARY_MAX,
           app->memory.summary.automatic ? "on" : "off", app->memory.facts.count, AID_FACT_MAX,
           app->memory.storage.file_path ? "AES-256-GCM encrypted file" : "RAM only");
    if (app->memory.storage.file_path)
        printf("Conversation UUID: %s\nTitle: %s\n", app->memory.storage.uuid, app->memory.storage.title);
}

int aid_client_memory_command(AppContext *app, const char *command)
{
    if (strcmp(command, "/memory") && strncmp(command, "/memory ", 8)) return 0;
    const char *restore_selector = NULL;
    bool restoring = !strcmp(command, "/memory load") || !strcmp(command, "/memory restore");
    if (!strncmp(command, "/memory load ", 13)) { restoring = true; restore_selector = command + 13; }
    else if (!strncmp(command, "/memory restore ", 16)) { restoring = true; restore_selector = command + 16; }
    if (restore_selector) {
        while (isspace((unsigned char)*restore_selector)) ++restore_selector;
    }
    if (!strcmp(command, "/memory --help") || !strcmp(command, "/memory help") ||
        !strcmp(command, "/memory save --help") ||
        (restoring && restore_selector && !strcmp(restore_selector, "--help"))) {
        aid_display_response(app, aid_client_memory_help, false);
        return 1;
    }
    if (!strcmp(command, "/memory") || !strcmp(command, "/memory status")) memory_status(app);
    else if (!strcmp(command, "/memory uuid")) {
        if (app->memory.storage.file_path)
            printf("Conversation UUID: %s\nTitle: %s\n", app->memory.storage.uuid, app->memory.storage.title);
        else puts("No persistent conversation selected.");
    } else if (!strncmp(command, "/memory name ", 13)) {
        if (!app->memory.storage.file_path || !app->memory.enabled || app->session.privileged)
            puts("Select persistent memory in user mode first.");
        else if (!aid_client_memory_title_valid(command + 13))
            puts("Title must contain 1-128 printable ASCII characters.");
        else {
            snprintf(app->memory.storage.title, sizeof(app->memory.storage.title), "%s", command + 13);
            puts("Conversation title set; save to persist.");
        }
    } else if (!strcmp(command, "/memory list")) {
        if (app->session.privileged || aid_client_memory_list(app))
            puts("Use --memory-dir in user mode to list saved conversations.");
    } else if (!strcmp(command, "/memory summary")) {
        safe_print(app->memory.summary.text ? app->memory.summary.text : "No conversation summary yet.", AID_CLIENT_SUMMARY_MAX);
    } else if (!strcmp(command, "/memory summarize")) {
        if (compact_memory(app, true)) return -1;
    } else if (!strcmp(command, "/memory facts")) {
        list_facts(app, NULL);
    } else if (!strncmp(command, "/memory search ", 15) && command[15]) {
        if (strlen(command + 15) > 128) puts("Search query limit: 128 bytes.");
        else search_memory(app, command + 15);
    } else if (!strncmp(command, "/memory remember ", 17)) {
        ClientFacts *facts = &app->memory.facts;
        const char *fact = command + 17;
        if (!app->memory.enabled || app->session.privileged) puts("Enable memory in user mode first.");
        else if (!aid_client_fact_valid(fact)) puts("Fact must contain 1-512 printable bytes.");
        else if (facts->count >= AID_FACT_MAX || facts->next_id >= AID_FACT_ID_MAX) puts("Fact limit reached; forget a fact or clear memory.");
        else {
            ClientFact *entry = &facts->entries[facts->count++];
            entry->id = facts->next_id++;
            memcpy(entry->text, fact, strlen(fact) + 1);
            printf("Remembered fact %zu.\n", entry->id);
        }
    } else if (!strncmp(command, "/memory forget ", 15)) {
        size_t id;
        ClientFacts *facts = &app->memory.facts;
        if (aid_memory_parse_size(command + 15, 1, AID_FACT_ID_MAX, &id)) puts("Usage: /memory forget ID");
        else {
            size_t index = 0;
            while (index < facts->count && facts->entries[index].id != id) ++index;
            if (index == facts->count) puts("Fact not found.");
            else {
                memmove(&facts->entries[index], &facts->entries[index + 1],
                        (facts->count - index - 1) * sizeof(ClientFact));
                memset(&facts->entries[--facts->count], 0, sizeof(ClientFact));
                printf("Forgot fact %zu.\n", id);
            }
        }
    } else if (!strcmp(command, "/memory on")) {
        if (app->session.privileged) aid_color_error(app, "Return to user mode before enabling extended memory.");
        else {
            app->memory.enabled = true;
            if (aid_client_memory_negotiate(app)) return -1;
            memory_status(app);
        }
    } else if (!strcmp(command, "/memory off")) {
        app->memory.enabled = false;
        aid_client_memory_clear(app);
        puts("Extended memory disabled and cleared.");
    } else if (!strcmp(command, "/memory clear")) {
        // Clear both layers, so the next normal request cannot restore old context.
        aid_client_memory_clear(app);
        if (app->memory.storage.file_path && aid_client_memory_save(app))
            aid_color_error(app, "Could not clear saved memory file.");
        char *response = aid_exchange(app, "/session memory clear");
        if (!response) return -1;
        aid_display_response(app, response, true);
        free(response);
    } else if (!strcmp(command, "/memory save") || restoring) {
        if (!app->memory.storage.file_path) aid_color_error(app, "Start with --memory-file PATH or --memory-dir DIR to enable persistence.");
        else if (app->session.privileged || !app->memory.enabled || !app->memory.negotiated) aid_color_error(app, "Enable negotiated memory in user mode first.");
        else if (!strcmp(command, "/memory save")) {
            if (aid_client_memory_save(app)) aid_color_error(app, "Memory save failed.");
            else puts("Memory saved.");
        } else {
            if (!aid_client_memory_restore(app, restore_selector)) {
                // Restoring a snapshot must not leave later turns in the daemon's
                // fallback history if the client subsequently disables memory.
                char *response = aid_exchange(app, "/session memory clear");
                if (!response) return -1;
                const char cleared[] = "Session memory cleared.";
                bool cleared_ok = !strncmp(response, cleared, sizeof(cleared) - 1);
                free(response);
                if (!cleared_ok) {
                    aid_color_error(app, "Daemon memory reset not acknowledged; reconnect to the saved conversation.");
                    return -1;
                }
                printf("Memory loaded.\nConversation UUID: %s\nTitle: %s\nTurns: %zu | Facts: %zu\n",
                       app->memory.storage.uuid, app->memory.storage.title,
                       app->memory.history.count, app->memory.facts.count);
            }
        }
    } else {
        aid_display_response(app, aid_client_memory_help, false);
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
    if (compact_memory(app, false)) return NULL;
    // Reserve at most half the wire budget for working memory and facts.
    char *context = malloc(context_limit + 1);
    if (!context) return NULL;
    size_t used = 0;
    const char *summary = app->memory.summary.text;
    const char summary_label[] = "Earlier summary (may be incomplete):\n";
    if (summary && strlen(summary) + sizeof(summary_label) <= context_limit / 2) {
        used = (size_t)snprintf(context, context_limit + 1, "%s%s\n", summary_label, summary);
    }
    // Facts are newest-first, with query matches taking priority. Bound size
    // independently of stored facts so recent conversation always has room.
    size_t facts_limit = context_limit / 2 - used, facts_used = 0;
    if (facts_limit > context_limit / 4) facts_limit = context_limit / 4;
    bool selected[AID_FACT_MAX] = {0};
    for (int pass = 0; pass < 2; ++pass) {
        for (size_t index = app->memory.facts.count; index > 0; --index) {
            ClientFact *fact = &app->memory.facts.entries[index - 1];
            if (selected[index - 1] || (!pass && !fact_matches(query, fact->text))) continue;
            size_t length = strlen(fact->text);
            const char label[] = "Remembered user fact: ";
            if (length + sizeof(label) > facts_limit - facts_used) continue;
            size_t written = (size_t)snprintf(context + used, context_limit + 1 - used, "%s%s\n", label, fact->text);
            used += written;
            facts_used += written;
            selected[index - 1] = true;
        }
    }
    char *recent = aid_conversation_recall(&app->memory.history, context_limit - used, query);
    if (!recent) { free(context); return NULL; }
    memcpy(context + used, recent, strlen(recent) + 1);
    free(recent);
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
    aid_client_memory_clear(app);
    aid_client_memory_storage_close(app);
}
