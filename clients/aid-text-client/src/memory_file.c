// Optional local plaintext conversation file. Never auto-load an implicit path.
// Owner-only regular files, bounded import, atomic replacement, no symlink following.
#include "memory_file.h"
#include "memory.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MEMORY_FILE_HEADER "AID-MEMORY-FILE 1\n"
#define MEMORY_FILE_HEADER_V2 "AID-MEMORY-FILE 2\n"
#include "../../../common/memory_protocol.h"
#define MEMORY_FILE_MAX (MAX_INPUT_SIZE + 128U * 1024U)
#define MEMORY_FILE_MAX_TURNS 4096U

static bool trusted_file(const struct stat *status)
{
    return S_ISREG(status->st_mode) && status->st_uid == geteuid() &&
           !(status->st_mode & 077) && status->st_nlink == 1;
}

int aid_client_memory_load(AppContext *app, bool missing_ok)
{
    if (!app->memory.file_path) return -1;
    int descriptor = open(app->memory.file_path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (descriptor < 0) return missing_ok && errno == ENOENT ? 0 : -1;
    struct stat status;
    if (fstat(descriptor, &status) || !trusted_file(&status) ||
        status.st_size < 0 || (uintmax_t)status.st_size > MEMORY_FILE_MAX) {
        close(descriptor);
        return -1;
    }
    FILE *file = fdopen(descriptor, "r");
    if (!file) { close(descriptor); return -1; }
    AidConversation loaded = {0};
    ClientFacts facts = {.next_id = 1};
    char *summary = NULL;
    char line[64];
    size_t total = 0, turns = 0, records = 0;
    bool header = fgets(line, sizeof(line), file) != NULL;
    bool version2 = header && !strcmp(line, MEMORY_FILE_HEADER_V2);
    bool valid = header && (version2 || !strcmp(line, MEMORY_FILE_HEADER));
    bool have_next_id = false;
    while (valid && fgets(line, sizeof(line), file)) {
        size_t length = 0, line_length = strlen(line), id = 0;
        if (!line_length || line[line_length - 1] != '\n' ||
            ++records > MEMORY_FILE_MAX_TURNS + AID_FACT_MAX + 2) { valid = false; break; }
        line[line_length - 1] = 0;
        char type = 'T';
        char *number = line;
        if (version2) {
            type = line[0];
            if (line[1] != ' ') { valid = false; break; }
            number = line + 2;
        }
        if (type == 'N') {
            if (have_next_id || aid_memory_parse_size(number, 1, AID_FACT_ID_MAX, &facts.next_id)) valid = false;
            have_next_id = true;
            continue;
        }
        size_t limit = MAX_INPUT_SIZE;
        if (type == 'F') {
            char *separator = strchr(number, ' ');
            if (!separator || facts.count >= AID_FACT_MAX) { valid = false; break; }
            *separator = 0;
            if (aid_memory_parse_size(number, 1, AID_FACT_ID_MAX - 1, &id) ||
                (facts.count && id <= facts.entries[facts.count - 1].id)) { valid = false; break; }
            number = separator + 1;
            limit = AID_FACT_TEXT_MAX;
        } else if (type == 'S') {
            if (summary) { valid = false; break; }
            limit = AID_CLIENT_SUMMARY_MAX;
        } else if (type != 'T' || ++turns > MEMORY_FILE_MAX_TURNS) { valid = false; break; }
        if (aid_memory_parse_size(number, 1, limit, &length) ||
            length > MEMORY_FILE_MAX - total) { valid = false; break; }
        total += length;
        char *text = malloc(length + 1);
        if (!text) { valid = false; break; }
        if (fread(text, 1, length, file) != length || memchr(text, 0, length)) valid = false;
        else {
            text[length] = 0;
            if (type == 'S') {
                if (!aid_client_summary_valid(text)) valid = false;
                else { summary = text; text = NULL; }
            } else if (type == 'F') {
                if (!aid_client_fact_valid(text)) valid = false;
                else {
                    ClientFact *fact = &facts.entries[facts.count++];
                    fact->id = id;
                    memcpy(fact->text, text, length + 1);
                }
            } else if (length + sizeof(AidConversationTurn) + 1 <= app->memory.max_bytes &&
                       !aid_conversation_import(&loaded, text, length, app->memory.max_bytes, app->memory.max_turns))
                valid = false;
        }
        free(text);
    }
    if (version2 && (!have_next_id || (facts.count && facts.next_id <= facts.entries[facts.count - 1].id))) valid = false;
    if (ferror(file)) valid = false;
    if (fclose(file)) valid = false;
    if (!valid) { aid_conversation_clear(&loaded); free(summary); return -1; }
    aid_client_memory_clear(app);
    app->memory.history = loaded;
    app->memory.summary.text = summary;
    app->memory.facts = facts;
    return 0;
}

int aid_client_memory_save(AppContext *app)
{
    const char *path = app->memory.file_path;
    if (!path) return -1;
    struct stat status;
    if (lstat(path, &status) == 0) {
        if (!trusted_file(&status)) return -1;
    } else if (errno != ENOENT) return -1;
    size_t length = strlen(path);
    char *temporary = malloc(length + sizeof(".tmp.XXXXXX"));
    if (!temporary) return -1;
    snprintf(temporary, length + sizeof(".tmp.XXXXXX"), "%s.tmp.XXXXXX", path);
    int descriptor = mkstemp(temporary);
    if (descriptor < 0) { free(temporary); return -1; }
    FILE *file = fdopen(descriptor, "w");
    if (!file) {
        close(descriptor); unlink(temporary); free(temporary); return -1;
    }
    bool version2 = app->memory.summary.text || app->memory.facts.count || app->memory.facts.next_id > 1;
    bool valid = fchmod(descriptor, 0600) == 0 &&
        fputs(version2 ? MEMORY_FILE_HEADER_V2 : MEMORY_FILE_HEADER, file) >= 0;
    if (valid && version2) {
        valid = fprintf(file, "N %zu\n", app->memory.facts.next_id) > 0;
        if (valid && app->memory.summary.text) {
            size_t size = strlen(app->memory.summary.text);
            valid = fprintf(file, "S %zu\n", size) > 0 && fwrite(app->memory.summary.text, 1, size, file) == size;
        }
        for (size_t index = 0; valid && index < app->memory.facts.count; ++index) {
            const ClientFact *fact = &app->memory.facts.entries[index];
            size_t size = strlen(fact->text);
            valid = fprintf(file, "F %zu %zu\n", fact->id, size) > 0 && fwrite(fact->text, 1, size, file) == size;
        }
    }
    for (const AidConversationTurn *turn = app->memory.history.oldest; valid && turn; turn = turn->next)
        valid = fprintf(file, version2 ? "T %zu\n" : "%zu\n", turn->length) > 0 &&
                fwrite(turn->text, 1, turn->length, file) == turn->length;
    if (fflush(file) || fsync(descriptor)) valid = false;
    if (fclose(file)) valid = false;
    if (valid && rename(temporary, path)) valid = false;
    if (!valid) unlink(temporary);
    free(temporary);
    return valid ? 0 : -1;
}
