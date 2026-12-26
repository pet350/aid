/* TheMealDB official V1 meal-name search. Return metadata and source links,
 * not arbitrary external URLs, HTML, or recipe prose. */
#include "recipes.h"
#include <stdio.h>
#include <string.h>

static bool valid_meal_id(const char *id)
{
    if (!id || !*id || strlen(id) > 16 || id[0] == '0')
        return false;
    for (const char *cursor = id; *cursor; ++cursor)
        if (*cursor < '0' || *cursor > '9')
            return false;
    return true;
}

int recipes_mealdb_search(RecipesContext *context)
{
    char path[RECIPES_KEY_MAX + 64];
    snprintf(path, sizeof(path), "/api/json/v1/%s/search.php?s=",
             context->library->online.mealdb_key);
    struct json_object *document = recipes_http_get(context, "www.themealdb.com",
                                                    path, context->query, "mealdb");
    if (!document)
        return -1;

    int matches = 0;
    struct json_object *meals = NULL;
    if (!json_object_object_get_ex(document, "meals", &meals) ||
        (meals && !json_object_is_type(meals, json_type_array))) {
        snprintf(context->online_error, sizeof(context->online_error), "unexpected meal response");
        matches = -1;
        goto cleanup;
    }
    if (meals) {
        size_t total = json_object_array_length(meals);
        for (size_t index = 0; index < total && matches < (int)RECIPES_ONLINE_MAX; ++index) {
            struct json_object *meal = json_object_array_get_idx(meals, index);
            struct json_object *id_value = recipes_json_field(meal, "idMeal");
            const char *id = json_object_is_type(id_value, json_type_string) ?
                             json_object_get_string(id_value) : NULL;
            char title[161];
            if (!valid_meal_id(id) || strlen(id) != (size_t)json_object_get_string_len(id_value) ||
                !recipes_online_title(recipes_json_field(meal, "strMeal"), title, sizeof(title)))
                continue;
            if (!recipes_append(context, "- %s | https://www.themealdb.com/meal/%s\n", title, id)) {
                matches = -1;
                goto cleanup;
            }
            ++matches;
        }
        if (total && !matches) {
            snprintf(context->online_error, sizeof(context->online_error),
                     "no valid meal records in response");
            matches = -1;
        }
    }
cleanup:
    json_object_put(document);
    return matches;
}
