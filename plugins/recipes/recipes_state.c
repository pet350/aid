/* Bounded per-session search selections and shared persistent UUID bookmarks.
 * Only immutable result copies survive outside the state mutex. No HTTP is
 * performed with this mutex held. The administrator chooses the storage file. */
#define _GNU_SOURCE
#include "recipes.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static time_t monotonic_seconds(void)
{
    struct timespec now;
    return clock_gettime(CLOCK_MONOTONIC, &now) == 0 ? now.tv_sec : 0;
}

const char *recipes_source_name(RecipesSource source)
{
    return source == RECIPES_SOURCE_MEALDB ? "TheMealDB" : "Wikibooks Cookbook";
}

bool recipes_result_valid(const RecipesResult *result)
{
    if (result->source != RECIPES_SOURCE_MEALDB &&
        result->source != RECIPES_SOURCE_WIKIBOOKS)
        return false;
    size_t length = strlen(result->id);
    if (!length || length > (result->source == RECIPES_SOURCE_MEALDB ? 16u : 19u) ||
        result->id[0] == '0' ||
        !recipes_valid_text(result->title, sizeof(result->title) - 1, false))
        return false;
    for (size_t index = 0; index < length; ++index)
        if (result->id[index] < '0' || result->id[index] > '9')
            return false;
    return result->source != RECIPES_SOURCE_WIKIBOOKS ||
           (!strncmp(result->title, "Cookbook:", 9) && result->title[9]);
}

bool recipes_result_link(RecipesContext *context, const RecipesResult *result)
{
    return recipes_append(context, result->source == RECIPES_SOURCE_MEALDB ?
        "https://www.themealdb.com/meal/%s" : "https://en.wikibooks.org/?curid=%s", result->id);
}

static bool same_result(const RecipesResult *first, const RecipesResult *second)
{
    return first->source == second->source && !strcmp(first->id, second->id);
}

bool recipes_result_add(RecipesContext *context, RecipesSource source, const char *id,
                        const char *title)
{
    RecipesSessionResults *results = &context->results;
    if (results->count >= RECIPES_RESULT_MAX || strlen(id) > RECIPES_REMOTE_ID_MAX ||
        strlen(title) >= sizeof(results->entries[0].title))
        return false;
    RecipesResult result = {.source = source};
    snprintf(result.id, sizeof(result.id), "%s", id);
    snprintf(result.title, sizeof(result.title), "%s", title);
    if (!recipes_result_valid(&result))
        return false;
    for (size_t index = 0; index < results->count; ++index)
        if (same_result(&results->entries[index], &result))
            return true;
    if (!recipes_append(context, "- %zu. %s | ", results->count + 1, result.title) ||
        !recipes_result_link(context, &result) || !recipes_append(context, "\n"))
        return false;
    results->entries[results->count++] = result;
    return true;
}

void recipes_cache_clear(RecipesContext *context)
{
    RecipesState *state = &context->library->state;
    pthread_mutex_lock(&state->mutex);
    for (size_t index = 0; index < RECIPES_CACHE_MAX; ++index)
        if (state->sessions[index].session_id == context->io->session_id)
            state->sessions[index] = (RecipesSessionResults){0};
    pthread_mutex_unlock(&state->mutex);
}

void recipes_cache_store(RecipesContext *context)
{
    if (!context->io->session_id || !context->results.count)
        return;
    RecipesState *state = &context->library->state;
    time_t now = monotonic_seconds();
    pthread_mutex_lock(&state->mutex);
    size_t slot = 0;
    for (size_t index = 0; index < RECIPES_CACHE_MAX; ++index) {
        RecipesSessionResults *candidate = &state->sessions[index];
        if (candidate->session_id == context->io->session_id) {
            slot = index;
            break;
        }
        if (!candidate->session_id || candidate->updated < state->sessions[slot].updated)
            slot = index;
    }
    context->results.session_id = context->io->session_id;
    context->results.updated = now;
    state->sessions[slot] = context->results;
    pthread_mutex_unlock(&state->mutex);
}

static bool valid_uuid(const char *uuid)
{
    if (strlen(uuid) != RECIPES_UUID_LEN || uuid[14] != '4' ||
        !strchr("89ab", uuid[19]))
        return false;
    for (size_t index = 0; index < RECIPES_UUID_LEN; ++index)
        if (index == 8 || index == 13 || index == 18 || index == 23) {
            if (uuid[index] != '-')
                return false;
        } else if (!strchr("0123456789abcdef", uuid[index]))
            return false;
    return true;
}

static bool read_all(int descriptor, void *buffer, size_t size)
{
    size_t offset = 0;
    while (offset < size) {
        ssize_t count = read(descriptor, (char *)buffer + offset, size - offset);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        offset += (size_t)count;
    }
    return true;
}

static bool write_all(int descriptor, const char *buffer, size_t size)
{
    size_t offset = 0;
    while (offset < size) {
        ssize_t count = write(descriptor, buffer + offset, size - offset);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        offset += (size_t)count;
    }
    return true;
}

static bool make_uuid(char uuid[RECIPES_UUID_LEN + 1])
{
    unsigned char bytes[16];
    int descriptor = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (descriptor < 0)
        return false;
    bool success = read_all(descriptor, bytes, sizeof(bytes));
    close(descriptor);
    if (!success)
        return false;
    bytes[6] = (bytes[6] & 0x0f) | 0x40;
    bytes[8] = (bytes[8] & 0x3f) | 0x80;
    snprintf(uuid, RECIPES_UUID_LEN + 1,
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5],
             bytes[6], bytes[7], bytes[8], bytes[9], bytes[10], bytes[11],
             bytes[12], bytes[13], bytes[14], bytes[15]);
    return true;
}

static bool field_copy(struct json_object *object, const char *key, char *output, size_t capacity)
{
    struct json_object *value = recipes_json_field(object, key);
    if (!json_object_is_type(value, json_type_string))
        return false;
    const char *text = json_object_get_string(value);
    size_t length = (size_t)json_object_get_string_len(value);
    if (!text || length >= capacity || strlen(text) != length ||
        !recipes_valid_text(text, capacity - 1, false))
        return false;
    memcpy(output, text, length + 1);
    return true;
}

static bool load_bookmarks(RecipesState *state)
{
    int descriptor = openat(state->directory_fd, state->filename,
                            O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (descriptor < 0)
        return errno == ENOENT;
    struct stat metadata;
    char *buffer = NULL;
    struct json_object *document = NULL;
    bool success = false;
    if (fstat(descriptor, &metadata) < 0 || !S_ISREG(metadata.st_mode) ||
        metadata.st_uid != geteuid() || (metadata.st_mode & 077) ||
        metadata.st_size <= 0 || metadata.st_size > RECIPES_FILE_MAX)
        goto cleanup;
    size_t length = (size_t)metadata.st_size;
    buffer = malloc(length + 1);
    if (!buffer || !read_all(descriptor, buffer, length))
        goto cleanup;
    buffer[length] = '\0';
    document = recipes_parse_json(buffer, length);
    struct json_object *array = recipes_json_field(document, "bookmarks");
    if (!document || json_object_object_length(document) != 1 ||
        !json_object_is_type(array, json_type_array) ||
        json_object_array_length(array) > RECIPES_BOOKMARK_MAX)
        goto cleanup;
    for (size_t index = 0; index < json_object_array_length(array); ++index) {
        struct json_object *item = json_object_array_get_idx(array, index);
        RecipesBookmark *bookmark = &state->bookmarks[index];
        char source[16];
        if (!json_object_is_type(item, json_type_object) ||
            json_object_object_length(item) != 4 ||
            !field_copy(item, "uuid", bookmark->uuid, sizeof(bookmark->uuid)) ||
            !valid_uuid(bookmark->uuid) ||
            !field_copy(item, "source", source, sizeof(source)) ||
            !field_copy(item, "id", bookmark->result.id, sizeof(bookmark->result.id)) ||
            !field_copy(item, "title", bookmark->result.title, sizeof(bookmark->result.title)))
            goto cleanup;
        bookmark->result.source = !strcmp(source, "mealdb") ? RECIPES_SOURCE_MEALDB :
            !strcmp(source, "wikibooks") ? RECIPES_SOURCE_WIKIBOOKS : RECIPES_SOURCE_ALL;
        if (!recipes_result_valid(&bookmark->result))
            goto cleanup;
        for (size_t previous = 0; previous < index; ++previous)
            if (!strcmp(bookmark->uuid, state->bookmarks[previous].uuid) ||
                same_result(&bookmark->result, &state->bookmarks[previous].result))
                goto cleanup;
    }
    state->bookmark_count = json_object_array_length(array);
    success = true;
cleanup:
    close(descriptor);
    free(buffer);
    if (document)
        json_object_put(document);
    return success;
}

bool recipes_state_init(RecipeLibrary *library)
{
    RecipesState *state = &library->state;
    state->directory_fd = -1;
    if (pthread_mutex_init(&state->mutex, NULL))
        return false;
    const char *path = getenv("AID_RECIPES_BOOKMARK_FILE");
    if (!path || !*path)
        return true;
    char directory[1024];
    const char *basename = strrchr(path, '/');
    if (*path != '/' || !basename || !basename[1] ||
        !strcmp(basename + 1, ".") || !strcmp(basename + 1, "..") ||
        strlen(basename + 1) >= sizeof(state->filename) ||
        (size_t)(basename - path) >= sizeof(directory))
        goto invalid;
    size_t length = (size_t)(basename - path);
    if (!length)
        length = 1;
    memcpy(directory, path, length);
    directory[length] = '\0';
    snprintf(state->filename, sizeof(state->filename), "%s", basename + 1);
    state->directory_fd = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    struct stat metadata;
    if (state->directory_fd < 0 || fstat(state->directory_fd, &metadata) < 0 ||
        metadata.st_uid != geteuid() || (metadata.st_mode & 022) ||
        !load_bookmarks(state))
        goto invalid;
    return true;
invalid:
    fprintf(stderr, "[RECIPES] bookmark storage disabled: check absolute path, trusted directory and private JSON file\n");
    if (state->directory_fd >= 0)
        close(state->directory_fd);
    state->directory_fd = -1;
    state->bookmark_count = 0;
    return true;
}

void recipes_state_destroy(RecipeLibrary *library)
{
    if (library->state.directory_fd >= 0)
        close(library->state.directory_fd);
    pthread_mutex_destroy(&library->state.mutex);
}

static bool add_string(struct json_object *object, const char *key, const char *text)
{
    struct json_object *value = json_object_new_string(text);
    if (!value)
        return false;
    if (json_object_object_add(object, key, value)) {
        json_object_put(value);
        return false;
    }
    return true;
}

/* Called while holding state.mutex. Replace atomically in the pinned private
 * directory; no client can supply a storage pathname. A failed save leaves
 * the previous file and in-memory collection unchanged. */
static bool save_bookmarks(RecipesState *state)
{
    struct json_object *document = json_object_new_object();
    struct json_object *array = json_object_new_array();
    bool success = false;
    if (!document || !array) {
        if (array)
            json_object_put(array);
        goto cleanup;
    }
    if (json_object_object_add(document, "bookmarks", array)) {
        json_object_put(array);
        goto cleanup;
    }
    for (size_t index = 0; index < state->bookmark_count; ++index) {
        RecipesBookmark *bookmark = &state->bookmarks[index];
        struct json_object *item = json_object_new_object();
        if (!item)
            goto cleanup;
        if (!add_string(item, "uuid", bookmark->uuid) ||
            !add_string(item, "source", bookmark->result.source == RECIPES_SOURCE_MEALDB ? "mealdb" : "wikibooks") ||
            !add_string(item, "id", bookmark->result.id) ||
            !add_string(item, "title", bookmark->result.title) ||
            json_object_array_add(array, item)) {
            json_object_put(item);
            goto cleanup;
        }
    }
    const char *text = json_object_to_json_string_ext(document, JSON_C_TO_STRING_PRETTY);
    if (!text)
        goto cleanup;
    char uuid[RECIPES_UUID_LEN + 1], temporary[64];
    if (!make_uuid(uuid))
        goto cleanup;
    snprintf(temporary, sizeof(temporary), ".recipe-bookmarks-%s.tmp", uuid);
    int descriptor = openat(state->directory_fd, temporary,
                            O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (descriptor < 0)
        goto cleanup;
    bool ready = write_all(descriptor, text, strlen(text)) &&
                 write_all(descriptor, "\n", 1) && fsync(descriptor) == 0;
    if (close(descriptor) != 0)
        ready = false;
    success = ready && renameat(state->directory_fd, temporary,
                                state->directory_fd, state->filename) == 0;
    if (!success)
        unlinkat(state->directory_fd, temporary, 0);
    else if (fsync(state->directory_fd) != 0)
        fprintf(stderr, "[RECIPES] bookmark directory sync failed after atomic rename\n");
cleanup:
    if (document)
        json_object_put(document);
    return success;
}

bool recipes_select(RecipesContext *context, const char *selection, RecipesResult *result)
{
    RecipesState *state = &context->library->state;
    bool found = false;
    unsigned int number = 0;
    bool numeric = *selection != '\0';
    for (const char *cursor = selection; *cursor && numeric; ++cursor) {
        if (*cursor < '0' || *cursor > '9')
            numeric = false;
        else {
            number = number * 10 + (unsigned int)(*cursor - '0');
            if (number > RECIPES_RESULT_MAX)
                numeric = false;
        }
    }
    if (!numeric && !valid_uuid(selection)) {
        context->error = "select a result number (1-10) or bookmark UUID";
        return false;
    }
    pthread_mutex_lock(&state->mutex);
    if (numeric && number) {
        time_t now = monotonic_seconds();
        for (size_t index = 0; index < RECIPES_CACHE_MAX; ++index) {
            const RecipesSessionResults *session = &state->sessions[index];
            if (session->session_id && session->session_id == context->io->session_id &&
                now >= session->updated && now - session->updated <= RECIPES_CACHE_TTL &&
                number <= session->count) {
                *result = session->entries[number - 1];
                found = true;
                break;
            }
        }
    } else if (!numeric && state->directory_fd >= 0) {
        for (size_t index = 0; index < state->bookmark_count; ++index)
            if (!strcmp(selection, state->bookmarks[index].uuid)) {
                *result = state->bookmarks[index].result;
                found = true;
                break;
            }
    }
    pthread_mutex_unlock(&state->mutex);
    if (!found)
        context->error = numeric ? "no such result in this session; search online again" : "bookmark not found";
    return found;
}

static bool bookmark_allowed(RecipesContext *context)
{
    if (!context->io->privileged) {
        context->error = "bookmark changes require privileged mode (/enable)";
        return false;
    }
    if (context->library->state.directory_fd < 0) {
        context->error = "bookmark storage disabled; configure AID_RECIPES_BOOKMARK_FILE and restart";
        return false;
    }
    return true;
}

bool recipes_bookmark_add(RecipesContext *context, const char *selection)
{
    RecipesResult result;
    if (!bookmark_allowed(context) || !recipes_select(context, selection, &result))
        return false;
    RecipesState *state = &context->library->state;
    char uuid[RECIPES_UUID_LEN + 1];
    bool saved = false, existing = false;
    pthread_mutex_lock(&state->mutex);
    for (size_t index = 0; index < state->bookmark_count; ++index)
        if (same_result(&state->bookmarks[index].result, &result)) {
            memcpy(uuid, state->bookmarks[index].uuid, sizeof(uuid));
            saved = existing = true;
            break;
        }
    if (!existing) {
        if (state->bookmark_count >= RECIPES_BOOKMARK_MAX)
            context->error = "bookmark limit reached; remove an entry first";
        else if (!make_uuid(uuid))
            context->error = "UUID generation failed";
        else {
            RecipesBookmark *bookmark = &state->bookmarks[state->bookmark_count++];
            memcpy(bookmark->uuid, uuid, sizeof(uuid));
            bookmark->result = result;
            saved = save_bookmarks(state);
            if (!saved) {
                --state->bookmark_count;
                context->error = "could not persist bookmark";
            }
        }
    }
    pthread_mutex_unlock(&state->mutex);
    return saved && recipes_append(context, "%s: %s\nUUID: %s\nUse /recipes show %s\n",
        existing ? "Already bookmarked" : "Bookmarked", result.title, uuid, uuid);
}

bool recipes_bookmark_remove(RecipesContext *context, const char *uuid)
{
    if (!bookmark_allowed(context))
        return false;
    if (!valid_uuid(uuid)) {
        context->error = "provide a bookmark UUID";
        return false;
    }
    RecipesState *state = &context->library->state;
    bool saved = false;
    pthread_mutex_lock(&state->mutex);
    size_t index = 0;
    while (index < state->bookmark_count && strcmp(uuid, state->bookmarks[index].uuid))
        ++index;
    if (index == state->bookmark_count)
        context->error = "bookmark not found";
    else {
        RecipesBookmark removed = state->bookmarks[index];
        size_t remaining = state->bookmark_count - index - 1;
        memmove(&state->bookmarks[index], &state->bookmarks[index + 1],
                remaining * sizeof(removed));
        --state->bookmark_count;
        saved = save_bookmarks(state);
        if (!saved) {
            memmove(&state->bookmarks[index + 1], &state->bookmarks[index],
                    remaining * sizeof(removed));
            state->bookmarks[index] = removed;
            ++state->bookmark_count;
            context->error = "could not persist bookmark removal";
        }
    }
    pthread_mutex_unlock(&state->mutex);
    return saved && recipes_append(context, "Removed bookmark %s\n", uuid);
}

bool recipes_bookmark_list(RecipesContext *context, unsigned int page)
{
    RecipesState *state = &context->library->state;
    if (state->directory_fd < 0) {
        context->error = "bookmark storage disabled; configure AID_RECIPES_BOOKMARK_FILE";
        return false;
    }
    pthread_mutex_lock(&state->mutex);
    size_t total = state->bookmark_count;
    size_t pages = (total + RECIPES_BOOKMARK_PAGE - 1) / RECIPES_BOOKMARK_PAGE;
    if (!pages)
        pages = 1;
    bool success = false;
    if (!page || page > pages)
        context->error = "bookmark page out of range";
    else {
        success = recipes_append(context, "Shared recipe bookmarks (%zu total, page %u/%zu)\n",
                                 total, page, pages);
        size_t start = (page - 1) * RECIPES_BOOKMARK_PAGE;
        for (size_t index = start; success && index < total && index < start + RECIPES_BOOKMARK_PAGE; ++index) {
            const RecipesBookmark *bookmark = &state->bookmarks[index];
            success = recipes_append(context, "- %s | %s | %s\n", bookmark->uuid,
                                     recipes_source_name(bookmark->result.source), bookmark->result.title);
        }
        if (success)
            success = recipes_append(context, "Use /recipes show <UUID>.\n");
    }
    pthread_mutex_unlock(&state->mutex);
    return success;
}
