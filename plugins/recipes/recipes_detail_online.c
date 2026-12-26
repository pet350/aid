/* Display bounded plain text from a selected remote recipe. No HTML parser,
 * unknown serving-count guesses, arbitrary URLs or terminal control bytes. */
#include "recipes.h"
#include <string.h>

bool recipes_remote_text(struct json_object *value, char *output, size_t capacity,
                         bool multiline, bool *truncated)
{
    *truncated = false;
    if (!json_object_is_type(value, json_type_string) || capacity < 2)
        return false;
    const char *source = json_object_get_string(value);
    size_t length = (size_t)json_object_get_string_len(value);
    if (!source || strlen(source) != length)
        return false;
    size_t written = 0;
    bool nonspace = false;
    for (size_t index = 0; index < length; ++index) {
        unsigned char character = (unsigned char)source[index];
        if (character == '\r')
            continue;
        if (character == '\n' || character == '\t')
            character = multiline && character == '\n' ? '\n' : ' ';
        else if (character < 32 || character == 127)
            return false;
        else if (character >= 128) {
            if ((character & 0xc0) == 0x80)
                continue;
            character = '?';
        }
        if (character != ' ' && character != '\n')
            nonspace = true;
        if (written >= capacity - 1) {
            *truncated = true;
            continue;
        }
        output[written++] = (char)character;
    }
    while (written && (output[written - 1] == ' ' || output[written - 1] == '\n'))
        --written;
    output[written] = '\0';
    return written > 0 && nonspace;
}

bool recipes_online_detail(RecipesContext *context, const char *selection)
{
    RecipesResult result;
    if (!recipes_select(context, selection, &result))
        return false;
    const RecipesOnlineSettings *settings = &context->library->online;
    if (!settings->enabled ||
        (result.source == RECIPES_SOURCE_MEALDB && !settings->mealdb_key[0]) ||
        (result.source == RECIPES_SOURCE_WIKIBOOKS && !settings->wikibooks_enabled)) {
        /* A saved UUID remains a useful link even when offline. */
        return recipes_append(context, "%s\nSource: %s | ", result.title,
                              recipes_source_name(result.source)) &&
               recipes_result_link(context, &result) &&
               recipes_append(context, "\nSource disabled; online detail not fetched.\n");
    }
    return result.source == RECIPES_SOURCE_MEALDB ?
        recipes_mealdb_detail(context, &result) : recipes_wikibooks_detail(context, &result);
}
