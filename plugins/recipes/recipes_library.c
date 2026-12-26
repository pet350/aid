/* Load an administrator-selected, immutable, bounded JSON library at startup. */
#define _GNU_SOURCE
#include "recipes.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

bool recipes_valid_text(const char *text, size_t maximum, bool allow_empty)
{
    if (!text)
        return false;
    size_t length = strlen(text);
    if (length > maximum || (!allow_empty && !length))
        return false;
    bool nonspace = false;
    for (size_t index = 0; index < length; ++index) {
        unsigned char byte = (unsigned char)text[index];
        if (byte < 32 || byte > 126)
            return false;
        if (byte != ' ')
            nonspace = true;
    }
    return allow_empty || nonspace;
}

bool recipes_valid_id(const char *id)
{
    if (!recipes_valid_text(id, RECIPES_ID_MAX, false))
        return false;
    if (id[0] == '-' || id[strlen(id) - 1] == '-')
        return false;
    for (const char *cursor = id; *cursor; ++cursor)
        if (!(*cursor >= 'a' && *cursor <= 'z') &&
            !(*cursor >= '0' && *cursor <= '9') && *cursor != '-')
            return false;
    return true;
}

struct json_object *recipes_parse_json(const char *input, size_t length)
{
    if (!input || !length || length > RECIPES_FILE_MAX || memchr(input, '\0', length))
        return NULL;
    struct json_tokener *parser = json_tokener_new_ex(16);
    if (!parser)
        return NULL;
    json_tokener_set_flags(parser, JSON_TOKENER_STRICT);
    struct json_object *document = json_tokener_parse_ex(parser, input, (int)length);
#if JSON_C_VERSION_NUM >= 0x000e00
    size_t consumed = json_tokener_get_parse_end(parser);
#else
    size_t consumed = (size_t)parser->char_offset;
#endif
    while (consumed < length && strchr(" \t\r\n", input[consumed]))
        ++consumed;
    bool valid = json_tokener_get_error(parser) == json_tokener_success &&
                 consumed == length && json_object_is_type(document, json_type_object);
    json_tokener_free(parser);
    if (!valid) {
        if (document)
            json_object_put(document);
        return NULL;
    }
    return document;
}

static struct json_object *field(struct json_object *object, const char *name)
{
    struct json_object *value = NULL;
    if (json_object_is_type(object, json_type_object))
        json_object_object_get_ex(object, name, &value);
    return value;
}

static const char *text_value(struct json_object *value, size_t limit, bool allow_empty)
{
    if (!json_object_is_type(value, json_type_string))
        return NULL;
    const char *text = json_object_get_string(value);
    if (!text || strlen(text) != (size_t)json_object_get_string_len(value) ||
        !recipes_valid_text(text, limit, allow_empty))
        return NULL;
    return text;
}

static bool integer_field(struct json_object *entry, const char *name,
                          unsigned int maximum, unsigned int *result)
{
    struct json_object *value = field(entry, name);
    if (!json_object_is_type(value, json_type_int))
        return false;
    int64_t number = json_object_get_int64(value);
    if (number < 1 || number > maximum)
        return false;
    *result = (unsigned int)number;
    return true;
}

static bool read_text_array(struct json_object *array, const char **destination,
                            size_t *count, size_t minimum, size_t maximum, size_t text_limit)
{
    if (!json_object_is_type(array, json_type_array))
        return false;
    *count = json_object_array_length(array);
    if (*count < minimum || *count > maximum)
        return false;
    for (size_t index = 0; index < *count; ++index) {
        destination[index] = text_value(json_object_array_get_idx(array, index), text_limit, false);
        if (!destination[index])
            return false;
    }
    return true;
}

static bool parse_ingredient(struct json_object *entry, RecipeIngredient *ingredient)
{
    /* All three keys are required. JSON null quantity means unmeasured. */
    if (!json_object_is_type(entry, json_type_object) ||
        json_object_object_length(entry) != 3)
        return false;
    ingredient->name = text_value(field(entry, "name"), 80, false);
    ingredient->unit = text_value(field(entry, "unit"), 16, true);
    struct json_object *quantity = NULL;
    if (!ingredient->name || !ingredient->unit ||
        !json_object_object_get_ex(entry, "quantity", &quantity))
        return false;
    if (json_object_is_type(quantity, json_type_null))
        return !*ingredient->unit;
    if (!json_object_is_type(quantity, json_type_int) &&
        !json_object_is_type(quantity, json_type_double))
        return false;
    ingredient->quantity = json_object_get_double(quantity);
    ingredient->measured = true;
    return isfinite(ingredient->quantity) && ingredient->quantity >= 0.000001 &&
           ingredient->quantity <= 100000;
}

static bool parse_recipe(struct json_object *entry, Recipe *recipe)
{
    /* Fixed, deliberately small schema; reject misspellings and extra fields. */
    if (!json_object_is_type(entry, json_type_object) ||
        json_object_object_length(entry) != 8)
        return false;
    recipe->id = text_value(field(entry, "id"), RECIPES_ID_MAX, false);
    recipe->title = text_value(field(entry, "title"), 96, false);
    recipe->summary = text_value(field(entry, "summary"), 160, false);
    if (!recipes_valid_id(recipe->id) || !recipe->title || !recipe->summary ||
        !integer_field(entry, "servings", RECIPES_SERVINGS_MAX, &recipe->servings) ||
        !integer_field(entry, "minutes", 1440, &recipe->minutes) ||
        !read_text_array(field(entry, "tags"), recipe->tags, &recipe->tag_count,
                         0, RECIPES_TAGS_MAX, 24) ||
        !read_text_array(field(entry, "steps"), recipe->steps, &recipe->step_count,
                         1, RECIPES_STEPS_MAX, 240))
        return false;
    struct json_object *ingredients = field(entry, "ingredients");
    if (!json_object_is_type(ingredients, json_type_array))
        return false;
    recipe->ingredient_count = json_object_array_length(ingredients);
    if (!recipe->ingredient_count || recipe->ingredient_count > RECIPES_INGREDIENTS_MAX)
        return false;
    for (size_t index = 0; index < recipe->ingredient_count; ++index)
        if (!parse_ingredient(json_object_array_get_idx(ingredients, index),
                              &recipe->ingredients[index]))
            return false;
    return true;
}

static char *read_library_file(const char *path, size_t *length)
{
    /* The path is chosen at startup, never by a client or AI request.
     * Refuse symlinks, pipes, devices and files writable by other users. */
    int file_descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (file_descriptor < 0)
        return NULL;
    struct stat metadata;
    if (fstat(file_descriptor, &metadata) < 0 || !S_ISREG(metadata.st_mode) ||
        (metadata.st_uid != 0 && metadata.st_uid != geteuid()) ||
        (metadata.st_mode & (S_IWGRP | S_IWOTH)) ||
        metadata.st_size <= 0 || metadata.st_size > (off_t)RECIPES_FILE_MAX) {
        close(file_descriptor);
        return NULL;
    }
    char *input = malloc(RECIPES_FILE_MAX + 1);
    if (!input) {
        close(file_descriptor);
        return NULL;
    }
    *length = 0;
    while (*length <= RECIPES_FILE_MAX) {
        ssize_t received = read(file_descriptor, input + *length,
                                RECIPES_FILE_MAX + 1 - *length);
        if (received < 0 && errno == EINTR)
            continue;
        if (received < 0) {
            free(input);
            input = NULL;
            break;
        }
        if (!received)
            break;
        *length += (size_t)received;
    }
    close(file_descriptor);
    if (!*length || *length > RECIPES_FILE_MAX) {
        free(input);
        return NULL;
    }
    return input;
}

void recipes_destroy_library(RecipeLibrary *library)
{
    free(library->owned_entries);
    if (library->document)
        json_object_put(library->document);
    *library = (RecipeLibrary){0};
}

bool recipes_load_library(RecipeLibrary *library, const char *path)
{
    if (!path || !*path) {
        library->entries = recipes_builtin;
        library->count = recipes_builtin_count;
        return true;
    }
    size_t length;
    char *input = read_library_file(path, &length);
    if (!input) {
        fprintf(stderr, "[RECIPES] cannot read trusted recipe library; check file permissions and size\n");
        return false;
    }
    library->document = recipes_parse_json(input, length);
    free(input);
    struct json_object *array = field(library->document, "recipes");
    if (!array || json_object_object_length(library->document) != 1 ||
        !json_object_is_type(array, json_type_array))
        goto invalid;
    library->count = json_object_array_length(array);
    if (!library->count || library->count > RECIPES_COUNT_MAX)
        goto invalid;
    library->owned_entries = calloc(library->count, sizeof(*library->owned_entries));
    if (!library->owned_entries)
        goto invalid;
    for (size_t index = 0; index < library->count; ++index) {
        Recipe *entry = &library->owned_entries[index];
        if (!parse_recipe(json_object_array_get_idx(array, index), entry))
            goto invalid;
        for (size_t previous = 0; previous < index; ++previous)
            if (!strcmp(entry->id, library->owned_entries[previous].id))
                goto invalid;
    }
    library->entries = library->owned_entries;
    return true;

invalid:
    fprintf(stderr, "[RECIPES] invalid recipe library; check schema, bounds and unique IDs\n");
    recipes_destroy_library(library);
    return false;
}
