/* MediaWiki search restricted to the English Wikibooks Cookbook namespace. */
#include "recipes.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

int recipes_wikibooks_search(RecipesContext *context)
{
    struct json_object *document = recipes_http_get(
        context, "en.wikibooks.org",
        "/w/api.php?action=query&list=search&format=json&srnamespace=102&srlimit=5&srprop=&srsearch=",
        context->query, "wikibooks");
    if (!document)
        return -1;

    int matches = 0;
    struct json_object *results = recipes_json_field(
        recipes_json_field(document, "query"), "search");
    if (!json_object_is_type(results, json_type_array)) {
        snprintf(context->online_error, sizeof(context->online_error), "unexpected Cookbook response");
        matches = -1;
        goto cleanup;
    }
    size_t total = json_object_array_length(results);
    for (size_t index = 0; index < total && matches < (int)RECIPES_ONLINE_MAX; ++index) {
        struct json_object *entry = json_object_array_get_idx(results, index);
        struct json_object *namespace_value = recipes_json_field(entry, "ns");
        struct json_object *page_value = recipes_json_field(entry, "pageid");
        char title[161];
        if (!json_object_is_type(namespace_value, json_type_int) ||
            json_object_get_int64(namespace_value) != 102 ||
            !json_object_is_type(page_value, json_type_int) ||
            json_object_get_int64(page_value) <= 0 ||
            !recipes_online_title(recipes_json_field(entry, "title"), title, sizeof(title)) ||
            strncmp(title, "Cookbook:", 9) || !title[9])
            continue;
        if (!recipes_append(context, "- %s | https://en.wikibooks.org/?curid=%" PRId64 "\n",
                            title, json_object_get_int64(page_value))) {
            matches = -1;
            goto cleanup;
        }
        ++matches;
    }
    if (total && !matches) {
        snprintf(context->online_error, sizeof(context->online_error),
                 "no valid Cookbook records in response");
        matches = -1;
    }
cleanup:
    json_object_put(document);
    return matches;
}
