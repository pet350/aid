// Optional local plaintext conversation file. Never auto-load an implicit path.
// Owner-only regular files, bounded import, atomic replacement, no symlink following.
#include "memory_file.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MEMORY_FILE_HEADER "AID-MEMORY-FILE 1\n"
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
    char line[64];
    size_t total = 0, turns = 0;
    bool valid = fgets(line, sizeof(line), file) && !strcmp(line, MEMORY_FILE_HEADER);
    while (valid && fgets(line, sizeof(line), file)) {
        size_t length = 0, line_length = strlen(line);
        if (!line_length || line[line_length - 1] != '\n') { valid = false; break; }
        line[line_length - 1] = 0;
        if (++turns > MEMORY_FILE_MAX_TURNS ||
            aid_memory_parse_size(line, 1, MAX_INPUT_SIZE, &length) ||
            length > MEMORY_FILE_MAX - total) { valid = false; break; }
        total += length;
        char *text = malloc(length);
        if (!text) { valid = false; break; }
        if (fread(text, 1, length, file) != length || memchr(text, 0, length)) valid = false;
        else if (length + sizeof(AidConversationTurn) + 1 <= app->memory.max_bytes &&
                 !aid_conversation_import(&loaded, text, length, app->memory.max_bytes, app->memory.max_turns))
            valid = false;
        free(text);
    }
    if (ferror(file)) valid = false;
    if (fclose(file)) valid = false;
    if (!valid) { aid_conversation_clear(&loaded); return -1; }
    aid_conversation_clear(&app->memory.history);
    app->memory.history = loaded;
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
    bool valid = fchmod(descriptor, 0600) == 0 && fputs(MEMORY_FILE_HEADER, file) >= 0;
    for (const AidConversationTurn *turn = app->memory.history.oldest; valid && turn; turn = turn->next)
        valid = fprintf(file, "%zu\n", turn->length) > 0 &&
                fwrite(turn->text, 1, turn->length, file) == turn->length;
    if (fflush(file) || fsync(descriptor)) valid = false;
    if (fclose(file)) valid = false;
    if (valid && rename(temporary, path)) valid = false;
    if (!valid) unlink(temporary);
    free(temporary);
    return valid ? 0 : -1;
}
