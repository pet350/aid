/* Search the English Wikibooks Cookbook; display plaintext extracts when available. */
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
        char id[RECIPES_REMOTE_ID_MAX + 1];
        snprintf(id, sizeof(id), "%" PRId64, json_object_get_int64(page_value));
        if (!recipes_result_add(context, RECIPES_SOURCE_WIKIBOOKS, id, title)) {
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

bool recipes_wikibooks_detail(RecipesContext *context, const RecipesResult *result)
{
    struct json_object *document = recipes_http_get(context, "en.wikibooks.org",
        "/w/api.php?action=query&prop=extracts&explaintext=1&exsectionformat=plain&format=json&formatversion=2&pageids=",
        result->id, "wikibooks-detail");
    if (!recipes_append(context, "%s\nSource: Wikibooks contributors (CC BY-SA) | ", result->title) ||
        !recipes_result_link(context, result) ||
        !recipes_append(context, "\nLicense: https://creativecommons.org/licenses/by-sa/4.0/\n")) {
        if (document)
            json_object_put(document);
        return false;
    }
    bool success = false;
    bool try_source = document != NULL;
    if (document) {
        struct json_object *pages = recipes_json_field(recipes_json_field(document, "query"), "pages");
        struct json_object *page = json_object_is_type(pages, json_type_array) &&
            json_object_array_length(pages) == 1 ? json_object_array_get_idx(pages, 0) : NULL;
        struct json_object *page_id = recipes_json_field(page, "pageid");
        struct json_object *namespace_value = recipes_json_field(page, "ns");
        char id[RECIPES_REMOTE_ID_MAX + 1], extract[4001];
        bool truncated = false;
        snprintf(id, sizeof(id), "%" PRId64, json_object_get_int64(page_id));
        if (json_object_is_type(page_id, json_type_int) && !strcmp(id, result->id) &&
            json_object_is_type(namespace_value, json_type_int) &&
            json_object_get_int64(namespace_value) == 102 &&
            recipes_remote_text(recipes_json_field(page, "extract"), extract,
                                sizeof(extract), true, &truncated)) {
            success = recipes_append(context, "Cookbook plaintext extract (may be incomplete; source is authoritative):\n%s\n%s",
                extract, truncated ? "\nExtract truncated; open the source for the complete page.\n" : "");
        }
        json_object_put(document);
    }
    /* TextExtracts is optional. Fall back to the public revision API, not
     * HTML scraping, only after a successful HTTP/JSON response. */
    if (!success && !context->error && try_source) {
        document = recipes_http_get(context, "en.wikibooks.org",
            "/w/api.php?action=query&prop=revisions&rvprop=content&rvslots=main&format=json&formatversion=2&pageids=",
            result->id, "wikibooks-source");
        if (document) {
            struct json_object *pages = recipes_json_field(recipes_json_field(document, "query"), "pages");
            struct json_object *page = json_object_is_type(pages, json_type_array) &&
                json_object_array_length(pages) == 1 ? json_object_array_get_idx(pages, 0) : NULL;
            struct json_object *page_id = recipes_json_field(page, "pageid");
            struct json_object *namespace_value = recipes_json_field(page, "ns");
            struct json_object *revisions = recipes_json_field(page, "revisions");
            struct json_object *revision = json_object_is_type(revisions, json_type_array) &&
                json_object_array_length(revisions) == 1 ? json_object_array_get_idx(revisions, 0) : NULL;
            struct json_object *main_slot = recipes_json_field(recipes_json_field(revision, "slots"), "main");
            char id[RECIPES_REMOTE_ID_MAX + 1], source[4001];
            bool truncated = false;
            snprintf(id, sizeof(id), "%" PRId64, json_object_get_int64(page_id));
            if (json_object_is_type(page_id, json_type_int) && !strcmp(id, result->id) &&
                json_object_is_type(namespace_value, json_type_int) &&
                json_object_get_int64(namespace_value) == 102 &&
                recipes_remote_text(recipes_json_field(main_slot, "content"), source,
                                    sizeof(source), true, &truncated)) {
                success = recipes_append(context,
                    "Cookbook source markup (not rendered; source is authoritative):\n%s\n%s",
                    source, truncated ? "\nSource truncated; open the link for the complete page.\n" : "");
            }
            json_object_put(document);
        }
    }
    if (!success && !context->error) {
        if (!recipes_append(context, "Recipe text unavailable%s%s. Open the source link above.\n",
                            context->online_error[0] ? ": " : "", context->online_error))
            return false;
        return true;
    }
    return success;
}
