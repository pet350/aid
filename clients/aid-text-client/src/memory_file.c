// Client-side, authenticated, owner-only conversation persistence.
// No plaintext temporary file; only decrypt and parse after GCM authentication.
#include "memory_file.h"
#include "memory_crypto.h"
#include "memory.h"
#include "line_editor.h"
#include "colors.h"
#include "../../../common/memory_protocol.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <openssl/crypto.h>
#include <openssl/rand.h>

#define MEMORY_FILE_HEADER "AID-MEMORY-FILE 1\n"
#define MEMORY_FILE_HEADER_V2 "AID-MEMORY-FILE 2\n"
#define MEMORY_FILE_HEADER_V3 "AID-MEMORY-FILE 3\n"
#define MEMORY_FILE_MAX (MAX_INPUT_SIZE + 128U * 1024U)
#define MEMORY_FILE_MAX_TURNS 4096U
#define MEMORY_LIST_MAX 32U
#define MEMORY_LIST_SCAN_MAX 4096U
#define MEMORY_SUFFIX ".aidmem"

static bool trusted_file(const struct stat *status)
{
    return S_ISREG(status->st_mode) && status->st_uid == geteuid() &&
           !(status->st_mode & 077) && status->st_nlink == 1;
}

static bool uuid_valid(const char *uuid)
{
    if (strlen(uuid) != AID_MEMORY_UUID_SIZE - 1 || uuid[14] != '4' ||
        !strchr("89ab", uuid[19])) return false;
    for (size_t index = 0; index < AID_MEMORY_UUID_SIZE - 1; ++index) {
        if (index == 8 || index == 13 || index == 18 || index == 23) {
            if (uuid[index] != '-') return false;
        } else if (!strchr("0123456789abcdef", uuid[index])) return false;
    }
    return true;
}

static int uuid_create(char uuid[AID_MEMORY_UUID_SIZE])
{
    unsigned char random_bytes[16];
    if (RAND_bytes(random_bytes, sizeof(random_bytes)) != 1) return -1;
    random_bytes[6] = (random_bytes[6] & 0x0f) | 0x40;
    random_bytes[8] = (random_bytes[8] & 0x3f) | 0x80;
    size_t offset = 0;
    for (size_t index = 0; index < sizeof(random_bytes); ++index) {
        if (index == 4 || index == 6 || index == 8 || index == 10) uuid[offset++] = '-';
        snprintf(uuid + offset, 3, "%02x", (unsigned)random_bytes[index]);
        offset += 2;
    }
    return 0;
}

bool aid_client_memory_title_valid(const char *title)
{
    size_t length = strlen(title);
    bool visible = false;
    if (!length || length > AID_MEMORY_TITLE_MAX) return false;
    for (size_t index = 0; index < length; ++index) {
        unsigned char character = (unsigned char)title[index];
        if (character < 32 || character > 126) return false;
        if (character != ' ') visible = true;
    }
    return visible;
}

static char *conversation_path(const char *directory, const char *uuid)
{
    size_t size = strlen(directory) + AID_MEMORY_UUID_SIZE + sizeof(MEMORY_SUFFIX) + 1;
    char *path = malloc(size);
    if (path) snprintf(path, size, "%s/%s%s", directory, uuid, MEMORY_SUFFIX);
    return path;
}

// A persistent sidecar lock protects concurrent writers, including atomic rename.
// Never unlink the lock file while other processes could open it.
static int lock_conversation(ClientMemoryStorage *storage)
{
    size_t size = strlen(storage->file_path) + sizeof(".lock");
    char *path = malloc(size);
    if (!path) return -1;
    snprintf(path, size, "%s.lock", storage->file_path);
    int descriptor = open(path, O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK, 0600);
    free(path);
    if (descriptor < 0) return -1;
    struct stat status;
    struct flock lock = {.l_type = F_WRLCK, .l_whence = SEEK_SET};
    if (fstat(descriptor, &status) || !trusted_file(&status) || fcntl(descriptor, F_SETLK, &lock) < 0) {
        close(descriptor);
        return -1;
    }
    storage->lock_fd = descriptor;
    return 0;
}

static int read_password(AppContext *app, bool confirm)
{
    ClientMemoryStorage *storage = &app->memory.storage;
    const char *environment_key = getenv("AID_MEMORY_KEY");
    if (environment_key) {
        size_t length = strlen(environment_key);
        if (!length || length > AID_MEMORY_PASSWORD_MAX) return -1;
        memcpy(storage->password, environment_key, length + 1);
        return 0;
    }
    if (aid_read_secret(app, "Memory passphrase: ", storage->password, sizeof(storage->password))) return -1;
    if (!confirm) return 0;
    char repeated[AID_MEMORY_PASSWORD_MAX + 1] = {0};
    int result = aid_read_secret(app, "Confirm memory passphrase: ", repeated, sizeof(repeated));
    if (!result && strcmp(repeated, storage->password)) result = -1;
    OPENSSL_cleanse(repeated, sizeof(repeated));
    return result;
}

// Tell the user exactly why a directory was refused. Never change the
// permissions of a pre-existing directory on the user's behalf.
static int storage_error(AppContext *app, const char *message)
{
    aid_color_error(app, message);
    return -1;
}

static int check_memory_directory(AppContext *app)
{
    ClientMemoryStorage *storage = &app->memory.storage;
    char *directory = strdup(storage->directory);
    if (!directory) return storage_error(app, "Cannot allocate memory directory path.");
    // A trailing slash makes lstat follow a final symlink on Linux.
    size_t length = strlen(directory);
    while (length > 1 && directory[length - 1] == '/') directory[--length] = 0;
    struct stat status;
    if (mkdir(directory, 0700) && errno != EEXIST) {
        char message[256];
        int error_number = errno;
        if (error_number == ENOENT)
            snprintf(message, sizeof(message), "Cannot create memory directory: parent directory does not exist. Create it with mkdir -p first.");
        else
            snprintf(message, sizeof(message), "Cannot create memory directory: %s.", strerror(error_number));
        free(directory);
        return storage_error(app, message);
    }
    int result = lstat(directory, &status);
    free(directory);
    if (result) return storage_error(app, "Cannot inspect memory directory.");
    if (!S_ISDIR(status.st_mode))
        return storage_error(app, "Memory directory must be a real directory, not a file or symbolic link.");
    if (status.st_uid != geteuid())
        return storage_error(app, "Memory directory must be owned by the current user.");
    mode_t required = storage->list_only ? 0500 : 0700;
    if ((status.st_mode & 077) || (status.st_mode & required) != required) {
        char message[256];
        snprintf(message, sizeof(message),
                 "Memory directory permissions are %04o; owner-only access is required. Run chmod 700 on the selected directory and retry.",
                 (unsigned)(status.st_mode & 0777));
        return storage_error(app, message);
    }
    return 0;
}

int aid_client_memory_storage_open(AppContext *app)
{
    ClientMemoryStorage *storage = &app->memory.storage;
    if (!storage->file_path && !storage->directory) return 0;
    if (storage->directory) {
        if (check_memory_directory(app)) return -1;
        if (storage->list_only) {
            if (read_password(app, false))
                return storage_error(app, "Memory passphrase missing, invalid or cancelled.");
            return 0;
        }
        if (storage->requested_uuid) {
            if (!uuid_valid(storage->requested_uuid))
                return storage_error(app, "Invalid conversation UUID. Use a UUID from --memory-list.");
            memcpy(storage->uuid, storage->requested_uuid, AID_MEMORY_UUID_SIZE);
        } else if (uuid_create(storage->uuid))
            return storage_error(app, "Could not generate conversation UUID.");
        storage->owned_path = conversation_path(storage->directory, storage->uuid);
        if (!storage->owned_path) return storage_error(app, "Cannot allocate conversation path.");
        storage->file_path = storage->owned_path;
    } else if (uuid_create(storage->uuid))
        return storage_error(app, "Could not generate conversation UUID.");
    snprintf(storage->title, sizeof(storage->title), "%s",
             storage->requested_title ? storage->requested_title : "Untitled conversation");
    if (!aid_client_memory_title_valid(storage->title))
        return storage_error(app, "Invalid conversation title.");
    if (lock_conversation(storage))
        return storage_error(app, "Cannot lock conversation (already open, unsafe lock file, or insufficient permissions).");
    struct stat status;
    bool exists = lstat(storage->file_path, &status) == 0;
    if (!exists && errno != ENOENT)
        return storage_error(app, "Cannot inspect conversation file.");
    if (exists && !trusted_file(&status))
        return storage_error(app, "Unsafe conversation file: use an owner-only regular file (chmod 600), without links.");
    if (storage->directory && exists != (storage->requested_uuid != NULL))
        return storage_error(app, exists ? "Conversation UUID already exists." : "Saved conversation UUID not found.");
    if (exists && storage->requested_title)
        return storage_error(app, "Conversation exists; rename with /memory name instead.");
    if (storage->import_legacy && !exists)
        return storage_error(app, "Legacy memory file not found.");
    if (read_password(app, !exists || storage->import_legacy))
        return storage_error(app, "Memory passphrase missing, invalid, mismatched or cancelled.");
    if (aid_client_memory_load(app, !exists))
        return storage_error(app, "Cannot load conversation (wrong passphrase, legacy/corrupt file, unsafe permissions or size). See --help.");
    return 0;
}

void aid_client_memory_storage_close(AppContext *app)
{
    ClientMemoryStorage *storage = &app->memory.storage;
    if (storage->lock_fd >= 0) close(storage->lock_fd);
    storage->lock_fd = -1;
    OPENSSL_cleanse(storage->password, sizeof(storage->password));
    free(storage->owned_path);
    storage->owned_path = NULL;
    storage->file_path = NULL;
}

static void release_buffer(unsigned char *buffer, size_t size)
{
    if (buffer) { OPENSSL_cleanse(buffer, size); free(buffer); }
}

// Returns 1 for missing, 0 for a verified/read payload, -1 for failure.
// Legacy plaintext is accepted only by an explicit, one-way migration option.
static int read_payload(ClientMemoryStorage *storage, const char *path, bool allow_legacy,
                        unsigned char **payload, size_t *length, bool *encrypted)
{
    int descriptor = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (descriptor < 0) return errno == ENOENT ? 1 : -1;
    struct stat status;
    if (fstat(descriptor, &status) || !trusted_file(&status) || status.st_size < 1 ||
        (uintmax_t)status.st_size > MEMORY_FILE_MAX + AID_MEMORY_HEADER_SIZE + AID_MEMORY_TAG_SIZE) {
        close(descriptor);
        return -1;
    }
    size_t size = (size_t)status.st_size;
    unsigned char *buffer = malloc(size);
    if (!buffer) { close(descriptor); return -1; }
    size_t offset = 0;
    while (offset < size) {
        ssize_t count = read(descriptor, buffer + offset, size - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        offset += (size_t)count;
    }
    unsigned char trailing;
    ssize_t extra = read(descriptor, &trailing, 1);
    close(descriptor);
    if (offset != size || extra != 0) { release_buffer(buffer, size); return -1; }
    *encrypted = size >= AID_MEMORY_MAGIC_SIZE && !memcmp(buffer, AID_MEMORY_MAGIC, AID_MEMORY_MAGIC_SIZE);
    if (*encrypted) {
        if (size <= AID_MEMORY_HEADER_SIZE + AID_MEMORY_TAG_SIZE) {
            release_buffer(buffer, size); return -1;
        }
        size_t data_length = size - AID_MEMORY_HEADER_SIZE - AID_MEMORY_TAG_SIZE;
        if (aid_memory_decrypt(buffer + AID_MEMORY_HEADER_SIZE, data_length, storage->password,
                               buffer, buffer + size - AID_MEMORY_TAG_SIZE)) {
            release_buffer(buffer, size); return -1;
        }
        memmove(buffer, buffer + AID_MEMORY_HEADER_SIZE, data_length);
        OPENSSL_cleanse(buffer + data_length, size - data_length);
        size = data_length;
    } else if (!allow_legacy || size > MEMORY_FILE_MAX) {
        release_buffer(buffer, size); return -1;
    }
    *payload = buffer;
    *length = size;
    return 0;
}

// v3 metadata is inside the authenticated ciphertext, not in the filename.
static bool read_metadata(FILE *file, char uuid[AID_MEMORY_UUID_SIZE],
                          char title[AID_MEMORY_TITLE_MAX + 1])
{
    char line[64];
    if (!fgets(line, sizeof(line), file) || strlen(line) != AID_MEMORY_UUID_SIZE + 2 ||
        strncmp(line, "U ", 2) || line[AID_MEMORY_UUID_SIZE + 1] != '\n') return false;
    line[AID_MEMORY_UUID_SIZE + 1] = 0;
    if (!uuid_valid(line + 2)) return false;
    memcpy(uuid, line + 2, AID_MEMORY_UUID_SIZE);
    if (!fgets(line, sizeof(line), file) || strncmp(line, "L ", 2)) return false;
    size_t length = strlen(line), title_length = 0;
    if (length < 4 || line[length - 1] != '\n') return false;
    line[length - 1] = 0;
    if (aid_memory_parse_size(line + 2, 1, AID_MEMORY_TITLE_MAX, &title_length) ||
        fread(title, 1, title_length, file) != title_length || memchr(title, 0, title_length)) return false;
    title[title_length] = 0;
    return aid_client_memory_title_valid(title);
}

int aid_client_memory_load(AppContext *app, bool missing_ok)
{
    ClientMemoryStorage *storage = &app->memory.storage;
    if (!storage->file_path || storage->lock_fd < 0) return -1;
    unsigned char *payload = NULL;
    size_t payload_length = 0;
    bool encrypted = false;
    int status = read_payload(storage, storage->file_path, storage->import_legacy, &payload, &payload_length, &encrypted);
    if (status) return status == 1 && missing_ok ? 0 : -1;
    FILE *file = fmemopen(payload, payload_length, "r");
    if (!file) { release_buffer(payload, payload_length); return -1; }
    AidConversation loaded = {0};
    ClientFacts facts = {.next_id = 1};
    char *summary = NULL;
    char line[64], uuid[AID_MEMORY_UUID_SIZE], title[AID_MEMORY_TITLE_MAX + 1];
    size_t total = 0, turns = 0, records = 0;
    bool header = fgets(line, sizeof(line), file) != NULL;
    bool version3 = header && encrypted && !strcmp(line, MEMORY_FILE_HEADER_V3);
    bool version2 = version3 || (header && !encrypted && !strcmp(line, MEMORY_FILE_HEADER_V2));
    bool valid = version3 || (!encrypted && header && (version2 || !strcmp(line, MEMORY_FILE_HEADER)));
    if (version3 && (!read_metadata(file, uuid, title) ||
                     (storage->directory && strcmp(uuid, storage->uuid)))) valid = false;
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
        if (text) { OPENSSL_cleanse(text, length + 1); free(text); }
    }
    if (version2 && (!have_next_id || (facts.count && facts.next_id <= facts.entries[facts.count - 1].id))) valid = false;
    if (ferror(file)) valid = false;
    if (fclose(file)) valid = false;
    release_buffer(payload, payload_length);
    if (!valid) {
        aid_conversation_clear(&loaded); free(summary);
        OPENSSL_cleanse(&facts, sizeof(facts));
        return -1;
    }
    aid_client_memory_clear(app);
    app->memory.history = loaded;
    app->memory.summary.text = summary;
    app->memory.facts = facts;
    OPENSSL_cleanse(&facts, sizeof(facts));
    if (version3) {
        memcpy(storage->uuid, uuid, sizeof(uuid));
        snprintf(storage->title, sizeof(storage->title), "%s", title);
        storage->import_legacy = false;
    }
    return 0;
}

static int serialize(AppContext *app, unsigned char **payload, size_t *length)
{
    char *buffer = NULL;
    FILE *file = open_memstream(&buffer, length);
    if (!file) return -1;
    ClientMemoryStorage *storage = &app->memory.storage;
    size_t title_length = strlen(storage->title);
    bool valid = fprintf(file, MEMORY_FILE_HEADER_V3 "U %s\nL %zu\n",
                         storage->uuid, title_length) > 0 &&
                 fwrite(storage->title, 1, title_length, file) == title_length &&
                 fprintf(file, "N %zu\n", app->memory.facts.next_id) > 0;
    if (valid && app->memory.summary.text) {
        size_t size = strlen(app->memory.summary.text);
        valid = fprintf(file, "S %zu\n", size) > 0 && fwrite(app->memory.summary.text, 1, size, file) == size;
    }
    for (size_t index = 0; valid && index < app->memory.facts.count; ++index) {
        const ClientFact *fact = &app->memory.facts.entries[index];
        size_t size = strlen(fact->text);
        valid = fprintf(file, "F %zu %zu\n", fact->id, size) > 0 && fwrite(fact->text, 1, size, file) == size;
    }
    for (const AidConversationTurn *turn = app->memory.history.oldest; valid && turn; turn = turn->next)
        valid = fprintf(file, "T %zu\n", turn->length) > 0 &&
                fwrite(turn->text, 1, turn->length, file) == turn->length;
    if (fclose(file)) valid = false;
    if (!valid || !buffer || *length > MEMORY_FILE_MAX) {
        release_buffer((unsigned char *)buffer, *length); return -1;
    }
    *payload = (unsigned char *)buffer;
    return 0;
}

int aid_client_memory_save(AppContext *app)
{
    ClientMemoryStorage *storage = &app->memory.storage;
    const char *path = storage->file_path;
    if (!path || storage->lock_fd < 0 || !storage->password[0] ||
        !uuid_valid(storage->uuid) || !aid_client_memory_title_valid(storage->title)) return -1;
    struct stat status;
    if (lstat(path, &status) == 0) {
        if (!trusted_file(&status)) return -1;
    } else if (errno != ENOENT) return -1;
    unsigned char *payload = NULL, header[AID_MEMORY_HEADER_SIZE], tag[AID_MEMORY_TAG_SIZE];
    size_t payload_length = 0;
    if (serialize(app, &payload, &payload_length)) return -1;
    if (aid_memory_encrypt(payload, payload_length, storage->password, header, tag)) {
        release_buffer(payload, payload_length); return -1;
    }
    size_t length = strlen(path);
    char *temporary = malloc(length + sizeof(".tmp.XXXXXX"));
    if (!temporary) { release_buffer(payload, payload_length); return -1; }
    snprintf(temporary, length + sizeof(".tmp.XXXXXX"), "%s.tmp.XXXXXX", path);
    int descriptor = mkstemp(temporary);
    bool valid = descriptor >= 0;
    if (valid) {
        FILE *file = fdopen(descriptor, "wb");
        if (!file) { close(descriptor); valid = false; }
        else {
            valid = !fchmod(descriptor, 0600) &&
                    fwrite(header, 1, sizeof(header), file) == sizeof(header) &&
                    fwrite(payload, 1, payload_length, file) == payload_length &&
                    fwrite(tag, 1, sizeof(tag), file) == sizeof(tag);
            if (fflush(file) || fsync(descriptor)) valid = false;
            if (fclose(file)) valid = false;
        }
        if (valid && rename(temporary, path)) valid = false;
        if (!valid) unlink(temporary);
    }
    release_buffer(payload, payload_length);
    free(temporary);
    if (valid) storage->import_legacy = false;
    return valid ? 0 : -1;
}

/* Only canonical UUID filenames are candidates; never use a title as a path. */
static bool entry_uuid(const char *name, char uuid[AID_MEMORY_UUID_SIZE])
{
    if (strlen(name) != AID_MEMORY_UUID_SIZE - 1 + strlen(MEMORY_SUFFIX) ||
        strcmp(name + AID_MEMORY_UUID_SIZE - 1, MEMORY_SUFFIX)) return false;
    memcpy(uuid, name, AID_MEMORY_UUID_SIZE - 1);
    uuid[AID_MEMORY_UUID_SIZE - 1] = 0;
    return uuid_valid(uuid);
}

static bool authenticated_title(ClientMemoryStorage *storage, const char *expected,
                                char title[AID_MEMORY_TITLE_MAX + 1])
{
    char *path = conversation_path(storage->directory, expected);
    unsigned char *payload = NULL;
    size_t length = 0;
    bool encrypted = false, valid = false;
    char uuid[AID_MEMORY_UUID_SIZE], line[64];
    if (path && !read_payload(storage, path, false, &payload, &length, &encrypted)) {
        FILE *file = fmemopen(payload, length, "r");
        if (file) {
            valid = encrypted && fgets(line, sizeof(line), file) && !strcmp(line, MEMORY_FILE_HEADER_V3) &&
                    read_metadata(file, uuid, title) && !strcmp(uuid, expected);
            fclose(file);
        }
    }
    release_buffer(payload, length);
    free(path);
    return valid;
}

/* Exact, case-sensitive titles only. Fail closed if we cannot establish
 * uniqueness within the bounded scan; direct UUIDs have no scan limit. */
static int find_title(AppContext *app, const char *selector, char uuid[AID_MEMORY_UUID_SIZE])
{
    ClientMemoryStorage *storage = &app->memory.storage;
    if (!aid_client_memory_title_valid(selector))
        return storage_error(app, "Invalid conversation UUID or title.");
    DIR *directory = opendir(storage->directory);
    if (!directory) return storage_error(app, "Cannot open memory directory.");
    size_t scanned = 0, candidates = 0, matches = 0;
    bool incomplete = false;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(directory);
        if (!entry) { incomplete = errno != 0; break; }
        if (++scanned > MEMORY_LIST_SCAN_MAX) { incomplete = true; break; }
        char expected[AID_MEMORY_UUID_SIZE], title[AID_MEMORY_TITLE_MAX + 1];
        if (!entry_uuid(entry->d_name, expected)) continue;
        if (++candidates > MEMORY_LIST_MAX) { incomplete = true; break; }
        if (authenticated_title(storage, expected, title) && !strcmp(title, selector)) {
            memcpy(uuid, expected, AID_MEMORY_UUID_SIZE);
            if (++matches > 1) break;
        }
    }
    closedir(directory);
    if (matches > 1) return storage_error(app, "Conversation title is ambiguous; restore by UUID instead.");
    if (incomplete) return storage_error(app, "Title lookup limit reached or directory read failed; restore by UUID instead.");
    if (!matches) return storage_error(app, "No authenticated saved conversation has that title. Use /memory list.");
    return 0;
}

/* Stage and authenticate an entire target before changing the active
 * conversation. Keep both nonblocking locks until the outgoing save succeeds.
 * Never lock the same file again in this process (fcntl locks are per-process). */
int aid_client_memory_restore(AppContext *app, const char *selector)
{
    ClientMemoryStorage *storage = &app->memory.storage;
    char selected_uuid[AID_MEMORY_UUID_SIZE];
    bool title_selector = selector && !uuid_valid(selector);
    if (selector) {
        if (!storage->directory)
            return storage_error(app, "Selecting another conversation requires --memory-dir; bare restore reloads --memory-file.");
        if (!title_selector) memcpy(selected_uuid, selector, sizeof(selected_uuid));
        else if (find_title(app, selector, selected_uuid)) return -1;
    }
    if (!selector || !strcmp(selected_uuid, storage->uuid)) {
        if (aid_client_memory_load(app, false))
            return storage_error(app, "Memory load failed; memory unchanged. Use /memory list and restore a saved UUID.");
        return 0;
    }

    AppContext *candidate = calloc(1, sizeof(*candidate));
    if (!candidate) return storage_error(app, "Cannot allocate conversation restore state.");
    ClientMemoryStorage *target = &candidate->memory.storage;
    target->lock_fd = -1;
    target->directory = storage->directory;
    candidate->memory.max_turns = app->memory.max_turns;
    candidate->memory.max_bytes = app->memory.max_bytes;
    memcpy(target->uuid, selected_uuid, sizeof(target->uuid));
    memcpy(target->password, storage->password, sizeof(target->password));
    target->owned_path = conversation_path(target->directory, target->uuid);
    target->file_path = target->owned_path;
    int result = -1;
    struct stat status;
    if (!target->file_path) {
        storage_error(app, "Cannot allocate target conversation path.");
    } else if (lstat(target->file_path, &status)) {
        storage_error(app, "Saved conversation not found or inaccessible; memory unchanged.");
    } else if (!trusted_file(&status)) {
        storage_error(app, "Unsafe conversation file; memory unchanged.");
    } else if (lock_conversation(target)) {
        storage_error(app, "Cannot lock target conversation (already open or unsafe lock); memory unchanged.");
    } else if (aid_client_memory_load(candidate, false)) {
        storage_error(app, "Memory load failed (wrong passphrase, corrupt file or UUID mismatch); memory unchanged.");
    } else if (title_selector && strcmp(target->title, selector)) {
        storage_error(app, "Saved title changed during selection; restore by UUID instead.");
    } else {
        /* Save outgoing work, but don't create a blank untitled file merely
         * because a new client was started to open an existing conversation. */
        bool save_current = app->memory.history.count || app->memory.summary.text ||
            app->memory.facts.count || strcmp(storage->title, "Untitled conversation");
        if (!save_current) {
            if (lstat(storage->file_path, &status) == 0 || errno != ENOENT) save_current = true;
        }
        if (save_current && aid_client_memory_save(app)) {
            storage_error(app, "Cannot save current conversation; switch cancelled, memory unchanged.");
        } else {
            aid_client_memory_clear(app);
            app->memory.history = candidate->memory.history;
            memset(&candidate->memory.history, 0, sizeof(candidate->memory.history));
            app->memory.summary.text = candidate->memory.summary.text;
            candidate->memory.summary.text = NULL;
            app->memory.facts = candidate->memory.facts;

            close(storage->lock_fd);
            free(storage->owned_path);
            storage->owned_path = target->owned_path;
            storage->file_path = target->file_path;
            storage->lock_fd = target->lock_fd;
            memcpy(storage->uuid, target->uuid, sizeof(storage->uuid));
            memcpy(storage->title, target->title, sizeof(storage->title));
            storage->import_legacy = false;
            target->owned_path = NULL;
            target->file_path = NULL;
            target->lock_fd = -1;
            result = 0;
        }
    }
    aid_client_memory_shutdown(candidate);
    OPENSSL_cleanse(candidate, sizeof(*candidate));
    free(candidate);
    return result;
}

int aid_client_memory_list(AppContext *app)
{
    ClientMemoryStorage *storage = &app->memory.storage;
    if (!storage->directory || !storage->password[0]) return -1;
    DIR *directory = opendir(storage->directory);
    if (!directory) return -1;
    printf("Saved conversations (UUID | title; up to %u authenticated files):\n", MEMORY_LIST_MAX);
    size_t scanned = 0, shown = 0;
    struct dirent *entry;
    while (shown < MEMORY_LIST_MAX && scanned < MEMORY_LIST_SCAN_MAX && (entry = readdir(directory))) {
        ++scanned;
        char expected[AID_MEMORY_UUID_SIZE], title[AID_MEMORY_TITLE_MAX + 1];
        if (!entry_uuid(entry->d_name, expected)) continue;
        ++shown;
        bool valid = authenticated_title(storage, expected, title);
        printf("%s | %s\n", expected, valid ? title : "(locked or invalid)");
    }
    if (!shown) puts("No saved conversations.");
    if (shown == MEMORY_LIST_MAX || scanned == MEMORY_LIST_SCAN_MAX) puts("List limit reached; open other conversations by UUID.");
    closedir(directory);
    return 0;
}
